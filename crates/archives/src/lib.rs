//! # Archives browsed in place
//!
//! A zip archive or a mailbox shown as folders and files, read-only: only
//! the parts looked at are read from where it is (a file here, or in a
//! drive) and unpacked, in this process's memory.

mod inflate;
mod mail;
mod zip;

use std::{
	io,
	sync::{
		atomic::{AtomicBool, AtomicU64, Ordering},
		Arc,
	},
};

use sd_diskfs::Filesystem;
use sd_veracrypt::BlockSource;

/// How far a mailbox has been read: its messages appear as they're found.
#[derive(Default)]
pub struct Progress {
	pub(crate) read: AtomicU64,
	pub(crate) total: AtomicU64,
	pub(crate) finished: AtomicBool,
	pub(crate) failed: AtomicBool,
}

impl Progress {
	/// The part read, 0 to 1, while it's being read.
	pub fn reading(&self) -> Option<f64> {
		(!self.finished.load(Ordering::Acquire))
			.then(|| self.read.load(Ordering::Relaxed) as f64 / self.total.load(Ordering::Relaxed).max(1) as f64)
	}

	pub fn size(&self) -> u64 {
		self.total.load(Ordering::Relaxed)
	}

	/// Whether reading stopped before the end.
	pub fn failed(&self) -> bool {
		self.failed.load(Ordering::Acquire)
	}
}

pub struct Opened {
	pub fs: Arc<dyn Filesystem>,
	pub progress: Option<Arc<Progress>>,
}

/// The archive in `source`, by what it is; `name` is its file's.
/// `told` hears how much of its list of files (or its messages) has been read: (so far, all).
pub fn open(source: Box<dyn BlockSource>, name: &str, told: &dyn Fn(u64, u64)) -> io::Result<Opened> {
	let source: Arc<dyn BlockSource> = Arc::from(source);
	let mut head = vec![0; 8.min(source.len()?) as usize];
	source.read_at(0, &mut head)?;
	let name = name.to_ascii_lowercase();
	if name.ends_with(".eml") || head.starts_with(b"From ") {
		let (fs, progress) = mail::Mail::open(source, name.ends_with(".eml") && !head.starts_with(b"From "), told)?;
		return Ok(Opened { fs, progress: Some(progress) });
	}
	if name.ends_with(".mbox") || name.ends_with(".mbx") || name == "mbox" {
		return Err(invalid(if head.is_empty() { "this mailbox is empty" } else { "this isn't a mailbox PrivateDrive can read (mbox)" }));
	}
	Ok(Opened { fs: Arc::new(zip::Zip::open(source, told)?), progress: None })
}

pub(crate) fn invalid(message: impl Into<String>) -> io::Error {
	io::Error::new(io::ErrorKind::InvalidData, message.into())
}

/// `/a/b` from `a//b/`.
pub(crate) fn normalize(path: &str) -> String {
	let parts: Vec<&str> = path.split('/').filter(|part| !part.is_empty() && *part != ".").collect();
	format!("/{}", parts.join("/"))
}

/// What a read-only filesystem answers to every change.
macro_rules! read_only {
	() => {
		fn is_writable(&self) -> bool {
			false
		}
		fn write(&self, _: &str, _: u64, _: &[u8]) -> std::io::Result<()> {
			Err(std::io::ErrorKind::ReadOnlyFilesystem.into())
		}
		fn create(&self, _: &str) -> std::io::Result<()> {
			Err(std::io::ErrorKind::ReadOnlyFilesystem.into())
		}
		fn truncate(&self, _: &str, _: u64) -> std::io::Result<()> {
			Err(std::io::ErrorKind::ReadOnlyFilesystem.into())
		}
		fn mkdir(&self, _: &str) -> std::io::Result<()> {
			Err(std::io::ErrorKind::ReadOnlyFilesystem.into())
		}
		fn remove_file(&self, _: &str) -> std::io::Result<()> {
			Err(std::io::ErrorKind::ReadOnlyFilesystem.into())
		}
		fn remove_dir(&self, _: &str) -> std::io::Result<()> {
			Err(std::io::ErrorKind::ReadOnlyFilesystem.into())
		}
		fn rename(&self, _: &str, _: &str, _: bool) -> std::io::Result<()> {
			Err(std::io::ErrorKind::ReadOnlyFilesystem.into())
		}
		fn flush(&self) -> std::io::Result<()> {
			Ok(())
		}
	};
}
pub(crate) use read_only;
