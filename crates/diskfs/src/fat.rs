//! FAT12/16/32 through fatfs. fatfs works on a stream it owns and hands
//! out borrowed folder and file handles, so the filesystem sits behind a
//! mutex and each call opens what it needs from the root.

use std::{
	io::{self, Read, Seek, SeekFrom, Write},
	sync::{Arc, Mutex},
	time::SystemTime,
};

use crate::{components, paged::Paged, split, Device, DeviceIo, Entry, Extent, Filesystem, Kind};

type FatFs = fatfs::FileSystem<DeviceIo>;

/// Closing (or dropping) it unmounts fatfs, which marks the volume clean
/// again.
pub(crate) struct Fat {
	fs: Mutex<Option<FatFs>>,
	device: Arc<dyn Device>,
	writable: bool,
}

impl Fat {
	pub(crate) fn open(device: Arc<dyn Device>) -> io::Result<Self> {
		let writable = device.is_writable();
		let io = DeviceIo { device: Arc::new(Paged::new(device.clone())), position: 0 };
		let fs = fatfs::FileSystem::new(io, fatfs::FsOptions::new())?;
		Ok(Self { fs: Mutex::new(Some(fs)), device, writable })
	}

	fn with<T>(&self, f: impl FnOnce(&FatFs) -> io::Result<T>) -> io::Result<T> {
		let fs = self.fs.lock().map_err(|_| io::Error::other("the filesystem is unusable after a failure"))?;
		f(fs.as_ref().ok_or_else(|| io::Error::other("the filesystem is closed"))?)
	}

	fn check_writable(&self) -> io::Result<()> {
		if self.writable {
			Ok(())
		} else {
			Err(io::ErrorKind::ReadOnlyFilesystem.into())
		}
	}
}

fn relative(path: &str) -> String {
	components(path).join("/")
}

fn modified(entry: &fatfs::DirEntry<'_, DeviceIo>) -> Option<SystemTime> {
	let local: chrono::DateTime<chrono::Local> = entry.modified().into();
	Some(local.into())
}

fn entry(entry: &fatfs::DirEntry<'_, DeviceIo>) -> Entry {
	Entry {
		name: entry.file_name(),
		is_dir: entry.is_dir(),
		size: if entry.is_dir() { 0 } else { entry.len() },
		modified: modified(entry),
	}
}

/// The entry for `path` in its folder (FAT names don't care about case).
fn find(fs: &FatFs, path: &str) -> io::Result<Entry> {
	let (parent, name) = split(path)?;
	let dir = if parent.is_empty() { fs.root_dir() } else { fs.root_dir().open_dir(&parent)? };
	for found in dir.iter() {
		let found = found?;
		if found.file_name().eq_ignore_ascii_case(&name) {
			return Ok(entry(&found));
		}
	}
	Err(io::ErrorKind::NotFound.into())
}

impl Filesystem for Fat {
	fn kind(&self) -> Kind {
		Kind::Fat
	}

	fn is_writable(&self) -> bool {
		self.writable
	}

	fn list(&self, path: &str) -> io::Result<Vec<Entry>> {
		self.with(|fs| {
			let path = relative(path);
			let dir = if path.is_empty() { fs.root_dir() } else { fs.root_dir().open_dir(&path)? };
			let mut out = Vec::new();
			for found in dir.iter() {
				let found = found?;
				let name = found.file_name();
				if name != "." && name != ".." {
					out.push(entry(&found));
				}
			}
			Ok(out)
		})
	}

	fn stat(&self, path: &str) -> io::Result<Entry> {
		if components(path).is_empty() {
			return Ok(Entry { name: String::new(), is_dir: true, size: 0, modified: None });
		}
		self.with(|fs| find(fs, path))
	}

	fn extents(&self, path: &str) -> io::Result<Option<Vec<Extent>>> {
		self.with(|fs| {
			let extents = fs.root_dir().open_file(&relative(path))?.extents()?;
			Ok(Some(extents.into_iter().map(|(at, device, len)| Extent { at, device: Some(device), len }).collect()))
		})
	}

	fn read(&self, path: &str, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
		self.with(|fs| {
			let mut file = fs.root_dir().open_file(&relative(path))?;
			let len = file.seek(SeekFrom::End(0))?;
			if offset >= len {
				return Ok(0);
			}
			file.seek(SeekFrom::Start(offset))?;
			let mut done = 0;
			while done < buf.len() {
				let n = file.read(&mut buf[done..])?;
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
		self.with(|fs| {
			let mut file = fs.root_dir().open_file(&relative(path))?;
			let len = file.seek(SeekFrom::End(0))?;
			if offset > len {
				// fatfs doesn't seek past the end: fill the gap.
				let zeros = vec![0u8; 64 * 1024];
				let mut gap = offset - len;
				while gap > 0 {
					let n = gap.min(zeros.len() as u64) as usize;
					file.write_all(&zeros[..n])?;
					gap -= n as u64;
				}
			} else {
				file.seek(SeekFrom::Start(offset))?;
			}
			file.write_all(data)?;
			file.flush()
		})
	}

	fn create(&self, path: &str) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| {
			if find(fs, path).is_ok() {
				return Err(io::ErrorKind::AlreadyExists.into());
			}
			fs.root_dir().create_file(&relative(path)).map(|_| ())
		})
	}

	fn truncate(&self, path: &str, size: u64) -> io::Result<()> {
		self.check_writable()?;
		let len = self.stat(path)?.size;
		if size > len {
			return self.write(path, size, &[]);
		}
		self.with(|fs| {
			let mut file = fs.root_dir().open_file(&relative(path))?;
			file.seek(SeekFrom::Start(size))?;
			file.truncate()?;
			file.flush()
		})
	}

	fn mkdir(&self, path: &str) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| {
			if find(fs, path).is_ok() {
				return Err(io::ErrorKind::AlreadyExists.into());
			}
			fs.root_dir().create_dir(&relative(path)).map(|_| ())
		})
	}

	fn remove_file(&self, path: &str) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| {
			if find(fs, path)?.is_dir {
				return Err(io::ErrorKind::IsADirectory.into());
			}
			fs.root_dir().remove(&relative(path))
		})
	}

	fn remove_dir(&self, path: &str) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| {
			if !find(fs, path)?.is_dir {
				return Err(io::ErrorKind::NotADirectory.into());
			}
			fs.root_dir().remove(&relative(path))
		})
	}

	fn rename(&self, from: &str, to: &str, replace: bool) -> io::Result<()> {
		self.check_writable()?;
		self.with(|fs| {
			let root = fs.root_dir();
			if let Ok(existing) = find(fs, to) {
				if !replace || existing.is_dir {
					return Err(io::ErrorKind::AlreadyExists.into());
				}
				root.remove(&relative(to))?;
			}
			root.rename(&relative(from), &root, &relative(to))
		})
	}

	fn flush(&self) -> io::Result<()> {
		// fatfs writes straight through; what's left is the device.
		self.device.flush()
	}

	fn close(&self) -> io::Result<()> {
		let fs = self.fs.lock().map_err(|_| io::Error::other("the filesystem is unusable after a failure"))?.take();
		if let Some(fs) = fs {
			// Writes the free-cluster count and clears the dirty flag.
			fs.unmount()?;
		}
		self.device.flush()
	}
}
