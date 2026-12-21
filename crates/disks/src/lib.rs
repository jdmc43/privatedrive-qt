//! # sd-disks
//!
//! Partitions, or whole disks, that may hold a LUKS volume or a VeraCrypt
//! partition, such as a USB drive formatted on Linux: listed, and opened
//! as raw devices, read and written in whole device blocks, never past the
//! device's (or partition's) end. Nothing is mounted. What's above (the
//! volume) only ever writes inside its own data area.
//!
//! Opening a physical disk needs the system's approval, and gets it
//! without running PrivateDrive as an administrator:
//! - macOS: `authopen` asks an administrator and hands back that one disk.
//! - Linux: opened directly when this user may (the disk group), else
//!   udisks2 hands it over with polkit's approval. Opened exclusively: the
//!   kernel refuses a partition the system has mounted or unlocked.
//! - Windows: a UAC prompt starts a helper that opens the disk and hands
//!   the handle to this process ([`windows_helper`]).

#[cfg(target_os = "linux")]
mod linux;
#[cfg(target_os = "macos")]
mod macos;
#[cfg(windows)]
mod windows;

use std::{io, sync::Mutex};

pub use sd_veracrypt::BlockSource;
use serde::{Deserialize, Serialize};

/// A partition or disk that may be encrypted.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct DiskCandidate {
	/// The system's name for it: `disk4s2` (macOS), `sdb1` (Linux),
	/// `PhysicalDrive2p3` (Windows: disk 2, partition 3).
	pub device: String,
	/// Its partition name, else the disk's and the partition's number.
	pub name: String,
	pub size: u64,
	/// The partition type, as the system names it: `Linux Filesystem`.
	pub kind: String,
	/// Whether it's on an external or removable disk, or a disk image.
	pub external: bool,
}

impl DiskCandidate {
	/// How people and logs name it: `/dev/disk4s2`, `/dev/sdb1`,
	/// `\\.\PhysicalDrive2 partition 3`.
	pub fn path(&self) -> String {
		path_of(&self.device)
	}
}

/// The path for a device name.
pub fn path_of(device: &str) -> String {
	#[cfg(windows)]
	{
		windows::path_of(device)
	}
	#[cfg(not(windows))]
	{
		format!("/dev/{device}")
	}
}

/// Whether the device named is still attached.
pub fn is_present(device: &str) -> bool {
	#[cfg(windows)]
	{
		windows::is_present(device)
	}
	#[cfg(not(windows))]
	{
		std::path::Path::new(&path_of(device)).exists()
	}
}

/// Positional reads and writes of whole device blocks.
pub trait RawDevice: Send + Sync {
	fn read_blocks(&self, offset: u64, buf: &mut [u8]) -> io::Result<()>;
	fn write_blocks(&self, offset: u64, data: &[u8]) -> io::Result<()>;
	/// Make written blocks durable, past the drive's own cache.
	fn sync(&self) -> io::Result<()>;
}

/// A raw device as a volume's source: any offset and length, done as
/// whole blocks; a write covering part of a block reads it first. Writes
/// are serialised, so two partial writes to one block can't lose either.
pub struct Aligned<R: RawDevice> {
	raw: R,
	block: u64,
	len: u64,
	writes: Mutex<()>,
}

impl<R: RawDevice> Aligned<R> {
	pub fn new(raw: R, block: u64, len: u64) -> io::Result<Self> {
		if block == 0 || !block.is_power_of_two() || len % block != 0 {
			return Err(io::Error::other(format!("a disk with {block}-byte blocks and {len} bytes")));
		}
		Ok(Self {
			raw,
			block,
			len,
			writes: Mutex::new(()),
		})
	}

	fn span(&self, offset: u64, len: usize) -> io::Result<(u64, u64)> {
		let end = offset
			.checked_add(len as u64)
			.filter(|&end| end <= self.len)
			.ok_or_else(|| io::Error::new(io::ErrorKind::UnexpectedEof, "past the end of the disk"))?;
		Ok((offset / self.block * self.block, end.div_ceil(self.block) * self.block))
	}
}

impl<R: RawDevice> BlockSource for Aligned<R> {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		if buf.is_empty() {
			return Ok(());
		}
		let (start, end) = self.span(offset, buf.len())?;
		if start == offset && end == offset + buf.len() as u64 {
			return self.raw.read_blocks(offset, buf);
		}
		let mut blocks = vec![0u8; (end - start) as usize];
		self.raw.read_blocks(start, &mut blocks)?;
		let skip = (offset - start) as usize;
		buf.copy_from_slice(&blocks[skip..skip + buf.len()]);
		Ok(())
	}

	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		if data.is_empty() {
			return Ok(());
		}
		let (start, end) = self.span(offset, data.len())?;
		let _writing = self.writes.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
		if start == offset && end == offset + data.len() as u64 {
			return self.raw.write_blocks(offset, data);
		}
		let mut blocks = vec![0u8; (end - start) as usize];
		// Only the first and last blocks can be partly covered.
		let block = self.block as usize;
		self.raw.read_blocks(start, &mut blocks[..block])?;
		if blocks.len() > block {
			let last = blocks.len() - block;
			self.raw.read_blocks(end - self.block, &mut blocks[last..])?;
		}
		let skip = (offset - start) as usize;
		blocks[skip..skip + data.len()].copy_from_slice(data);
		self.raw.write_blocks(start, &blocks)
	}

	fn len(&self) -> io::Result<u64> {
		Ok(self.len)
	}

	fn flush(&self) -> io::Result<()> {
		self.raw.sync()
	}
}

/// Open a disk for a volume: directly when this user may, else with the
/// system's approval (see the crate's documentation).
pub fn open(candidate: &DiskCandidate, writable: bool) -> io::Result<Box<dyn BlockSource>> {
	#[cfg(target_os = "macos")]
	{
		macos::open(&format!("/dev/r{}", candidate.device), writable)
	}
	#[cfg(target_os = "linux")]
	{
		linux::open(&candidate.device, writable)
	}
	#[cfg(windows)]
	{
		windows::open(&candidate.device, writable)
	}
	#[cfg(not(any(target_os = "macos", target_os = "linux", windows)))]
	{
		let _ = (candidate, writable);
		Err(io::Error::new(io::ErrorKind::Unsupported, "opening disks isn't supported on this system"))
	}
}

/// The partitions and disks that may be encrypted: not mounted, no
/// filesystem the system recognises (or a LUKS header), not in use.
pub fn list() -> io::Result<Vec<DiskCandidate>> {
	#[cfg(target_os = "macos")]
	{
		macos::list()
	}
	#[cfg(target_os = "linux")]
	{
		linux::list()
	}
	#[cfg(windows)]
	{
		windows::list()
	}
	#[cfg(not(any(target_os = "macos", target_os = "linux", windows)))]
	{
		Ok(Vec::new())
	}
}

/// Windows: if this process was started as the elevated helper that opens
/// a disk for PrivateDrive, do that and return the exit code to end with.
/// Call first thing in `main`. Elsewhere, and otherwise, None.
pub fn windows_helper() -> Option<i32> {
	#[cfg(windows)]
	{
		windows::helper()
	}
	#[cfg(not(windows))]
	{
		None
	}
}

#[cfg(test)]
mod tests {
	use std::sync::Arc;

	use super::*;

	/// A device that refuses anything but whole blocks, as raw disks do,
	/// and counts what it's asked.
	struct Strict {
		block: usize,
		bytes: Mutex<Vec<u8>>,
		calls: Mutex<Vec<(&'static str, u64, usize)>>,
	}

	impl RawDevice for Arc<Strict> {
		fn read_blocks(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
			assert_eq!(offset as usize % self.block, 0, "unaligned read at {offset}");
			assert_eq!(buf.len() % self.block, 0, "partial-block read of {}", buf.len());
			self.calls.lock().unwrap().push(("read", offset, buf.len()));
			let bytes = self.bytes.lock().unwrap();
			buf.copy_from_slice(&bytes[offset as usize..offset as usize + buf.len()]);
			Ok(())
		}

		fn write_blocks(&self, offset: u64, data: &[u8]) -> io::Result<()> {
			assert_eq!(offset as usize % self.block, 0, "unaligned write at {offset}");
			assert_eq!(data.len() % self.block, 0, "partial-block write of {}", data.len());
			self.calls.lock().unwrap().push(("write", offset, data.len()));
			self.bytes.lock().unwrap()[offset as usize..offset as usize + data.len()].copy_from_slice(data);
			Ok(())
		}

		fn sync(&self) -> io::Result<()> {
			Ok(())
		}
	}

	fn strict(block: usize, blocks: usize) -> Arc<Strict> {
		Arc::new(Strict {
			block,
			bytes: Mutex::new((0..block * blocks).map(|i| (i % 249) as u8).collect()),
			calls: Mutex::default(),
		})
	}

	/// Random reads and writes of any offset and length match a plain copy,
	/// on 512 and 4096-byte-block devices; nothing outside what's written
	/// changes; the end of the disk is a hard limit.
	#[test]
	fn any_access_becomes_whole_blocks_and_changes_only_its_bytes() {
		for block in [512usize, 4096] {
			let device = strict(block, 64);
			let model = Mutex::new(device.bytes.lock().unwrap().clone());
			let len = (block * 64) as u64;
			let aligned = Aligned::new(device.clone(), block as u64, len).unwrap();
			let mut seed = 0x9E37_79B9_7F4A_7C15u64 ^ block as u64;
			let mut next = |limit: u64| {
				seed ^= seed << 13;
				seed ^= seed >> 7;
				seed ^= seed << 17;
				seed % limit
			};
			for round in 0..3000 {
				let offset = next(len);
				let size = (next(3 * block as u64 + 2) as usize).min((len - offset) as usize);
				if round % 2 == 0 {
					let data: Vec<u8> = (0..size).map(|i| (i as u64 ^ offset ^ round) as u8).collect();
					aligned.write_at(offset, &data).unwrap();
					model.lock().unwrap()[offset as usize..offset as usize + size].copy_from_slice(&data);
				} else {
					let mut buf = vec![0u8; size];
					aligned.read_at(offset, &mut buf).unwrap();
					assert_eq!(buf, model.lock().unwrap()[offset as usize..offset as usize + size], "round {round}");
				}
			}
			assert!(*device.bytes.lock().unwrap() == *model.lock().unwrap(), "{block}-byte blocks");

			let calls = device.calls.lock().unwrap().len();
			// A partial write touches at most the two blocks at its ends.
			aligned.write_at(block as u64 * 3 + 7, &vec![1u8; block * 2]).unwrap();
			let new: Vec<_> = device.calls.lock().unwrap()[calls..].to_vec();
			assert_eq!(new, [("read", block as u64 * 3, block), ("read", block as u64 * 5, block), ("write", block as u64 * 3, block * 3)]);

			assert!(aligned.read_at(len - 1, &mut [0u8; 2]).is_err());
			assert!(aligned.write_at(len, &[0u8]).is_err());
			assert!(aligned.write_at(u64::MAX, &[0u8]).is_err());
			aligned.read_at(len - 1, &mut [0u8; 1]).unwrap();
		}
		assert!(Aligned::new(strict(512, 1), 0, 512).is_err());
		assert!(Aligned::new(strict(512, 1), 512, 700).is_err());
	}

	/// Partial writes to the same block from several threads all land.
	#[test]
	fn concurrent_partial_writes_to_one_block_all_land() {
		let device = strict(4096, 4);
		let aligned = Arc::new(Aligned::new(device.clone(), 4096, 4 * 4096).unwrap());
		std::thread::scope(|scope| {
			for thread in 0..8u8 {
				let aligned = aligned.clone();
				scope.spawn(move || {
					for i in 0..64u64 {
						let offset = 4096 + (thread as u64 * 64 + i) * 8;
						aligned.write_at(offset, &[thread + 1; 8]).unwrap();
					}
				});
			}
		});
		let bytes = device.bytes.lock().unwrap();
		for thread in 0..8usize {
			let start = 4096 + thread * 512;
			assert!(bytes[start..start + 512].iter().all(|&b| b == thread as u8 + 1), "thread {thread}");
		}
	}
}
