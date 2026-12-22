//! # Filesystems inside encrypted containers
//!
//! One interface over the filesystems found inside an encrypted container
//! (a VeraCrypt volume, later a LUKS one), read and written in-process on
//! the container's decrypted bytes: nothing is mounted. [`open`] looks at
//! the volume and picks the filesystem:
//!
//! - FAT12/16/32: read and write ([`fatfs`], patched in third_party/fatfs);
//! - ext2/3/4: read and write, journaled (rust-fs-ext4);
//! - NTFS: read only (the ntfs crate);
//! - exFAT: read only (our own reader, from Microsoft's specification).
//!
//! Paths are `/`-separated from the volume's root (`/` is the root).

mod direct;
mod exfat;
mod ext4;
mod fat;
mod ntfs;
mod paged;

use std::{
	io::{self, Read, Seek, SeekFrom, Write},
	sync::Arc,
	time::SystemTime,
};

/// The decrypted bytes of a volume: what a filesystem is read from.
pub trait Device: Send + Sync {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()>;
	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()>;
	fn len(&self) -> u64;
	fn is_writable(&self) -> bool;
	fn flush(&self) -> io::Result<()> {
		Ok(())
	}
	/// These bytes will be read soon: a far device starts fetching them.
	fn prefetch(&self, _offset: u64, _len: u64) {}
}

/// A device as a seekable stream, for filesystem libraries.
pub(crate) struct DeviceIo {
	pub(crate) device: Arc<dyn Device>,
	pub(crate) position: u64,
}

impl Read for DeviceIo {
	fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
		let count = (buf.len() as u64).min(self.device.len().saturating_sub(self.position)) as usize;
		self.device.read_at(self.position, &mut buf[..count])?;
		self.position += count as u64;
		Ok(count)
	}
}

impl Write for DeviceIo {
	fn write(&mut self, data: &[u8]) -> io::Result<usize> {
		if !self.device.is_writable() {
			return Err(io::ErrorKind::ReadOnlyFilesystem.into());
		}
		self.device.write_at(self.position, data)?;
		self.position += data.len() as u64;
		Ok(data.len())
	}

	fn flush(&mut self) -> io::Result<()> {
		self.device.flush()
	}
}

impl Seek for DeviceIo {
	fn seek(&mut self, to: SeekFrom) -> io::Result<u64> {
		let position = match to {
			SeekFrom::Start(at) => Some(at),
			SeekFrom::End(delta) => self.device.len().checked_add_signed(delta),
			SeekFrom::Current(delta) => self.position.checked_add_signed(delta),
		};
		self.position = position.ok_or(io::ErrorKind::InvalidInput)?;
		Ok(self.position)
	}
}

/// A file or folder.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
	pub name: String,
	pub is_dir: bool,
	pub size: u64,
	pub modified: Option<SystemTime>,
}

/// A piece of a file: `len` bytes `at` in it, `device` bytes into the device,
/// or nowhere there (they're zeros).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Extent {
	pub at: u64,
	pub device: Option<u64>,
	pub len: u64,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
	Fat,
	Ext4,
	Ntfs,
	ExFat,
	/// Archives browsed as folders (crates/archives).
	Zip,
	Mail,
}

impl Kind {
	pub fn name(self) -> &'static str {
		match self {
			Kind::Fat => "FAT",
			Kind::Ext4 => "ext4",
			Kind::Ntfs => "NTFS",
			Kind::ExFat => "exFAT",
			Kind::Zip => "zip",
			Kind::Mail => "mail",
		}
	}
}

/// A filesystem on a volume. Every call is safe from any thread.
pub trait Filesystem: Send + Sync {
	fn kind(&self) -> Kind;
	fn is_writable(&self) -> bool;
	/// A folder's entries, without `.` and `..`.
	fn list(&self, path: &str) -> io::Result<Vec<Entry>>;
	fn stat(&self, path: &str) -> io::Result<Entry>;
	/// Bytes read at `offset`; fewer than asked at the end of the file.
	fn read(&self, path: &str, offset: u64, buf: &mut [u8]) -> io::Result<usize>;
	/// Where a file's bytes are on the device, in order, when that's all it
	/// takes to read them.
	fn extents(&self, _path: &str) -> io::Result<Option<Vec<Extent>>> {
		Ok(None)
	}
	/// These bytes of a file will be read soon.
	fn prefetch(&self, _path: &str, _offset: u64, _len: u64) {}
	/// Write at `offset`, extending the file (with zeros if past its end).
	fn write(&self, path: &str, offset: u64, data: &[u8]) -> io::Result<()>;
	/// A new empty file; `AlreadyExists` if there's one.
	fn create(&self, path: &str) -> io::Result<()>;
	fn truncate(&self, path: &str, size: u64) -> io::Result<()>;
	fn mkdir(&self, path: &str) -> io::Result<()>;
	fn remove_file(&self, path: &str) -> io::Result<()>;
	/// Remove an empty folder.
	fn remove_dir(&self, path: &str) -> io::Result<()>;
	/// Move a file or folder; with `replace`, over a file already there.
	fn rename(&self, from: &str, to: &str, replace: bool) -> io::Result<()>;
	/// Make everything written so far durable on the volume.
	fn flush(&self) -> io::Result<()>;
	/// Unmount: everything written made durable and the volume marked
	/// clean (FAT's dirty flag cleared, ext4's journal checkpointed), with
	/// any failure reported. Every call after this one fails.
	fn close(&self) -> io::Result<()> {
		self.flush()
	}
}

/// The filesystem on a volume, or why it can't be read.
pub fn open(device: Arc<dyn Device>) -> io::Result<Arc<dyn Filesystem>> {
	let mut head = vec![0u8; 2048.min(device.len() as usize)];
	device.read_at(0, &mut head)?;
	let straight = device.clone();
	let fs: Arc<dyn Filesystem> = match detect(&head) {
		Some(Detected::Ext) => Arc::new(ext4::Ext4::open(device)?),
		Some(Detected::Fat) => Arc::new(fat::Fat::open(device)?),
		Some(Detected::Ntfs) => Arc::new(ntfs::Ntfs::open(device)?),
		Some(Detected::ExFat) => Arc::new(exfat::ExFat::open(device)?),
		None => return Err(unsupported("no filesystem PrivateDrive knows on this volume")),
	};
	Ok(if fs.is_writable() { fs } else { Arc::new(direct::Direct::new(fs, straight)) })
}

fn unsupported(message: &str) -> io::Error {
	io::Error::new(io::ErrorKind::Unsupported, message.to_string())
}

enum Detected {
	Fat,
	Ext,
	Ntfs,
	ExFat,
}

fn detect(head: &[u8]) -> Option<Detected> {
	if head.len() >= 1024 + 58 && head[1024 + 56..1024 + 58] == [0x53, 0xef] {
		return Some(Detected::Ext);
	}
	if head.len() < 512 {
		return None;
	}
	if &head[3..11] == b"NTFS    " {
		return Some(Detected::Ntfs);
	}
	if &head[3..11] == b"EXFAT   " {
		return Some(Detected::ExFat);
	}
	let signed = head[510..512] == [0x55, 0xaa];
	let named = &head[54..57] == b"FAT" || &head[82..87] == b"FAT32";
	(signed && named).then_some(Detected::Fat)
}

/// Path components, without empty ones: `/a//b/` is `["a", "b"]`.
pub(crate) fn components(path: &str) -> Vec<&str> {
	path.split('/').filter(|part| !part.is_empty() && *part != ".").collect()
}

/// The folder a path is in, and its last component.
pub(crate) fn split(path: &str) -> io::Result<(String, String)> {
	let mut parts = components(path);
	let name = parts.pop().ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "the root has no parent"))?;
	if name == ".." || parts.contains(&"..") {
		return Err(io::Error::new(io::ErrorKind::InvalidInput, "paths may not contain .."));
	}
	Ok((parts.join("/"), name.to_string()))
}

/// A plain file as a device (tests, and disk images).
pub struct FileDevice {
	file: std::fs::File,
	len: u64,
	writable: bool,
}

impl FileDevice {
	pub fn open(path: &std::path::Path, writable: bool) -> io::Result<Self> {
		let file = std::fs::File::options().read(true).write(writable).open(path)?;
		let len = file.metadata()?.len();
		Ok(Self { file, len, writable })
	}
}

impl Device for FileDevice {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		#[cfg(unix)]
		return std::os::unix::fs::FileExt::read_exact_at(&self.file, buf, offset);
		#[cfg(windows)]
		{
			let mut done = 0;
			while done < buf.len() {
				let n = std::os::windows::fs::FileExt::seek_read(&self.file, &mut buf[done..], offset + done as u64)?;
				if n == 0 {
					return Err(io::ErrorKind::UnexpectedEof.into());
				}
				done += n;
			}
			Ok(())
		}
	}

	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		#[cfg(unix)]
		return std::os::unix::fs::FileExt::write_all_at(&self.file, data, offset);
		#[cfg(windows)]
		{
			let mut done = 0;
			while done < data.len() {
				done += std::os::windows::fs::FileExt::seek_write(&self.file, &data[done..], offset + done as u64)?;
			}
			Ok(())
		}
	}

	fn len(&self) -> u64 {
		self.len
	}

	fn is_writable(&self) -> bool {
		self.writable
	}

	fn flush(&self) -> io::Result<()> {
		self.file.sync_data()
	}
}
