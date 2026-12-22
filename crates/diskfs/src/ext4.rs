//! ext2/3/4 through rust-fs-ext4: writes are journaled (JBD2), and a
//! journal left by a crash is replayed when the volume is opened. New files
//! and folders take the owner of the folder they're made in, so a Linux
//! user who owns the volume's folders owns what's added to them.

use std::{
	io,
	sync::{Arc, Mutex},
	time::{Duration, SystemTime, UNIX_EPOCH},
};

use fs_ext4::{block_io::BlockDevice, Error as Ext4Error, Filesystem as Ext4Fs, InodeRef};

use crate::{components, split, Device, Entry, Extent, Filesystem, Kind};

struct Ext4Device(Arc<dyn Device>);

impl BlockDevice for Ext4Device {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> fs_ext4::Result<()> {
		self.0.read_at(offset, buf).map_err(Ext4Error::Io)
	}

	fn size_bytes(&self) -> u64 {
		self.0.len()
	}

	fn write_at(&self, offset: u64, buf: &[u8]) -> fs_ext4::Result<()> {
		self.0.write_at(offset, buf).map_err(Ext4Error::Io)
	}

	fn flush(&self) -> fs_ext4::Result<()> {
		self.0.flush().map_err(Ext4Error::Io)
	}

	fn is_writable(&self) -> bool {
		self.0.is_writable()
	}
}

/// Finished (its journal checkpointed) when closed or dropped.
pub(crate) struct Ext4 {
	fs: Mutex<Option<Ext4Fs>>,
	device: Arc<dyn Device>,
	writable: bool,
}

fn error(error: Ext4Error) -> io::Error {
	use io::ErrorKind::*;
	let kind = match &error {
		Ext4Error::Io(_) => return match error {
			Ext4Error::Io(inner) => inner,
			_ => unreachable!(),
		},
		Ext4Error::NotFound => NotFound,
		Ext4Error::NotADirectory => NotADirectory,
		Ext4Error::IsADirectory => IsADirectory,
		Ext4Error::AlreadyExists => AlreadyExists,
		Ext4Error::DirectoryNotEmpty => DirectoryNotEmpty,
		Ext4Error::ReadOnly => ReadOnlyFilesystem,
		Ext4Error::NoSpaceLeftOnDevice => StorageFull,
		Ext4Error::InvalidArgument(_) => InvalidInput,
		_ => Other,
	};
	io::Error::new(kind, error.to_string())
}

fn absolute(path: &str) -> String {
	format!("/{}", components(path).join("/"))
}

fn time(seconds: i64, nanos: u32) -> Option<SystemTime> {
	u64::try_from(seconds)
		.ok()
		.map(|s| UNIX_EPOCH + Duration::new(s, nanos.min(999_999_999)))
}

impl Ext4 {
	pub(crate) fn open(device: Arc<dyn Device>) -> io::Result<Self> {
		let writable = device.is_writable();
		let fs = Ext4Fs::mount(Arc::new(Ext4Device(device.clone()))).map_err(error)?;
		Ok(Self {
			fs: Mutex::new(Some(fs)),
			device,
			writable,
		})
	}

	fn with<T>(&self, f: impl FnOnce(&Ext4Fs) -> fs_ext4::Result<T>) -> io::Result<T> {
		let fs = self.fs.lock().map_err(|_| io::Error::other("the filesystem is unusable after a failure"))?;
		let fs = fs.as_ref().ok_or_else(|| io::Error::other("the filesystem is closed"))?;
		f(fs).map_err(error)
	}

	fn check_writable(&self) -> io::Result<()> {
		if self.writable {
			Ok(())
		} else {
			Err(io::ErrorKind::ReadOnlyFilesystem.into())
		}
	}

	/// After making `path`, give it the owner of its folder.
	fn inherit_owner(fs: &Ext4Fs, path: &str) -> fs_ext4::Result<()> {
		let (parent, _) = split(path).map_err(|_| Ext4Error::InvalidArgument("path"))?;
		let parent = fs.stat_ino(fs.lookup_path_bytes(absolute(&parent).as_bytes())?)?;
		fs.apply_chown(&absolute(path), parent.uid, parent.gid)
	}
}

impl Drop for Ext4 {
	fn drop(&mut self) {
		if let Ok(mut fs) = self.fs.lock() {
			if let Some(fs) = fs.take() {
				let _ = fs.finish();
			}
		}
	}
}

impl Filesystem for Ext4 {
	fn kind(&self) -> Kind {
		Kind::Ext4
	}

	fn is_writable(&self) -> bool {
		self.writable
	}

	fn list(&self, path: &str) -> io::Result<Vec<Entry>> {
		self.with(|fs| {
			let dir = fs.lookup_path_bytes(absolute(path).as_bytes())?;
			let mut out = Vec::new();
			for found in fs.read_dir_ino(dir)? {
				if found.name == b"." || found.name == b".." {
					continue;
				}
				let inode = fs.stat_ino(found.inode)?;
				out.push(Entry {
					name: String::from_utf8_lossy(&found.name).into_owned(),
					is_dir: inode.is_dir(),
					size: if inode.is_dir() { 0 } else { inode.size },
					modified: time(inode.mtime, inode.mtime_nsec),
				});
			}
			Ok(out)
		})
	}

	fn stat(&self, path: &str) -> io::Result<Entry> {
		self.with(|fs| {
			let inode = fs.stat_ino(fs.lookup_path_bytes(absolute(path).as_bytes())?)?;
			Ok(Entry {
				name: components(path).last().map(|n| n.to_string()).unwrap_or_default(),
				is_dir: inode.is_dir(),
				size: if inode.is_dir() { 0 } else { inode.size },
				modified: time(inode.mtime, inode.mtime_nsec),
			})
		})
	}

	fn extents(&self, path: &str) -> io::Result<Option<Vec<Extent>>> {
		self.with(|fs| {
			let number = fs.lookup_path_bytes(absolute(path).as_bytes())?;
			let (inode, _) = fs.read_inode_verified(number)?;
			// Only plain files kept in extents, unencrypted and unjournaled.
			if !inode.is_file() || !inode.has_extents() || inode.has_inline_data() || inode.flags & 0x4804 != 0 {
				return Ok(None);
			}
			// Not closed cleanly: some of it is only in the journal, which was
			// read into the filesystem's own memory.
			if fs.sb.feature_incompat & 0x4 != 0 {
				return Ok(None);
			}
			let size = u64::from(fs.sb.block_size());
			let mut extents = fs_ext4::extent::collect_all(&inode.block, &*fs.dev, fs.sb.block_size())?;
			extents.sort_by_key(|e| e.logical_block);
			let extents = extents.into_iter().map(|e| Extent {
				at: u64::from(e.logical_block) * size,
				device: (!e.uninitialized).then_some(e.physical_block * size),
				len: u64::from(e.length) * size,
			});
			Ok(Some(extents.collect()))
		})
	}

	fn read(&self, path: &str, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
		self.with(|fs| {
			let ino = fs.lookup_path_bytes(absolute(path).as_bytes())?;
			let mut done = 0;
			while done < buf.len() {
				let n = fs.read_ino(InodeRef::from(ino), offset + done as u64, &mut buf[done..])?;
				if n == 0 {
					break;
				}
				done += n;
			}
			Ok(done)
		})
	}

	fn write(&self, path: &str, offset: u64, data: &[u8]) -> io::Result<()> {
		self.check_writable()?;
		if data.is_empty() {
			let size = self.stat(path)?.size;
			return if offset > size { self.truncate(path, offset) } else { Ok(()) };
		}
		self.with(|fs| fs.apply_pwrite(&absolute(path), offset, data).map(|_| ()))
	}

	fn create(&self, path: &str) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| {
			fs.apply_create(&absolute(path), 0o644)?;
			Self::inherit_owner(fs, path)
		})
	}

	fn truncate(&self, path: &str, size: u64) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| fs.apply_truncate_ino(fs.lookup_path_bytes(absolute(path).as_bytes())?, size))
	}

	fn mkdir(&self, path: &str) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| {
			fs.apply_mkdir(&absolute(path), 0o755)?;
			Self::inherit_owner(fs, path)
		})
	}

	fn remove_file(&self, path: &str) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| fs.apply_unlink(&absolute(path)))
	}

	fn remove_dir(&self, path: &str) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| fs.apply_rmdir(&absolute(path)))
	}

	fn rename(&self, from: &str, to: &str, replace: bool) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| fs.apply_rename(&absolute(from), &absolute(to), replace))
	}

	fn flush(&self) -> io::Result<()> {
		self.with(|fs| fs.flush())
	}

	fn close(&self) -> io::Result<()> {
		let fs = self.fs.lock().map_err(|_| io::Error::other("the filesystem is unusable after a failure"))?.take();
		if let Some(fs) = fs {
			fs.finish().map_err(error)?;
		}
		// What finish wrote last, the cleared recovery marker, durable too.
		self.device.flush()
	}
}
