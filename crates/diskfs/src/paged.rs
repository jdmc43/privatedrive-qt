//! A device whose small reads come from memory. fatfs finds a place in a
//! file by following its clusters through the allocation table from the
//! first one, four bytes at a time, at every read and write: from the device
//! each step decrypts a sector, and a large file took longer the further in
//! it was read. Everything written goes to the device at once.

use std::{
	collections::HashMap,
	io,
	sync::{Arc, Mutex},
};

use zeroize::Zeroizing;

use crate::Device;

const PAGE: u64 = 16 * 1024;
/// 1 MiB: the table for a gigabyte or more of one file.
const PAGES: usize = 64;
/// Reads smaller than a sector: the table, folder entries. File contents
/// are read a cluster at a time, and aren't kept.
const SMALL: usize = 512;

pub(crate) struct Paged {
	device: Arc<dyn Device>,
	pages: Mutex<Pages>,
}

#[derive(Default)]
struct Pages {
	kept: HashMap<u64, Page>,
	clock: u64,
}

struct Page {
	bytes: Zeroizing<Vec<u8>>,
	used: u64,
}

impl Paged {
	pub(crate) fn new(device: Arc<dyn Device>) -> Self {
		Self { device, pages: Mutex::default() }
	}

	fn pages(&self) -> std::sync::MutexGuard<'_, Pages> {
		self.pages.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
	}
}

impl Device for Paged {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		let len = self.device.len();
		let end = offset.checked_add(buf.len() as u64).filter(|end| *end <= len);
		// What's past the end is the device's to refuse.
		let (Some(end), true) = (end, buf.len() < SMALL) else { return self.device.read_at(offset, buf) };
		let mut pages = self.pages();
		let mut at = offset;
		while at < end {
			let index = at / PAGE;
			let start = index * PAGE;
			pages.clock += 1;
			let now = pages.clock;
			if !pages.kept.contains_key(&index) {
				let mut bytes = Zeroizing::new(vec![0u8; PAGE.min(len - start) as usize]);
				self.device.read_at(start, &mut bytes)?;
				if pages.kept.len() >= PAGES {
					if let Some(oldest) = pages.kept.iter().min_by_key(|(_, page)| page.used).map(|(index, _)| *index) {
						pages.kept.remove(&oldest);
					}
				}
				pages.kept.insert(index, Page { bytes, used: now });
			}
			let page = pages.kept.get_mut(&index).expect("just read");
			page.used = now;
			let from = (at - start) as usize;
			let count = (page.bytes.len() - from).min((end - at) as usize);
			let to = (at - offset) as usize;
			buf[to..to + count].copy_from_slice(&page.bytes[from..from + count]);
			at += count as u64;
		}
		Ok(())
	}

	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		if data.is_empty() {
			return self.device.write_at(offset, data);
		}
		// Held throughout: no read keeps a page as it was before this.
		let mut pages = self.pages();
		let written = self.device.write_at(offset, data);
		let end = offset.saturating_add(data.len() as u64);
		pages.kept.retain(|index, page| {
			let start = index * PAGE;
			let (from, to) = (offset.max(start), end.min(start + page.bytes.len() as u64));
			if from >= to {
				return true;
			}
			if written.is_err() {
				// What's there now isn't known: it's read again.
				return false;
			}
			page.bytes[(from - start) as usize..(to - start) as usize]
				.copy_from_slice(&data[(from - offset) as usize..(to - offset) as usize]);
			true
		});
		written
	}

	fn len(&self) -> u64 {
		self.device.len()
	}

	fn is_writable(&self) -> bool {
		self.device.is_writable()
	}

	fn flush(&self) -> io::Result<()> {
		self.device.flush()
	}

	fn prefetch(&self, offset: u64, len: u64) {
		self.device.prefetch(offset, len)
	}
}

#[cfg(test)]
mod tests {
	use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};

	use super::*;

	struct Memory {
		bytes: Mutex<Vec<u8>>,
		reads: AtomicUsize,
		failing: AtomicBool,
	}

	impl Device for Memory {
		fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
			self.reads.fetch_add(1, Ordering::Relaxed);
			let bytes = self.bytes.lock().unwrap();
			let from = bytes.get(offset as usize..offset as usize + buf.len()).ok_or(io::ErrorKind::UnexpectedEof)?;
			buf.copy_from_slice(from);
			Ok(())
		}
		fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
			let mut bytes = self.bytes.lock().unwrap();
			if self.failing.load(Ordering::Relaxed) {
				// Half of it arrived.
				let half = data.len() / 2;
				bytes[offset as usize..offset as usize + half].copy_from_slice(&data[..half]);
				return Err(io::Error::other("a bad disk"));
			}
			bytes[offset as usize..offset as usize + data.len()].copy_from_slice(data);
			Ok(())
		}
		fn len(&self) -> u64 {
			self.bytes.lock().unwrap().len() as u64
		}
		fn is_writable(&self) -> bool {
			true
		}
	}

	fn memory(len: usize) -> Arc<Memory> {
		Arc::new(Memory {
			bytes: Mutex::new((0..len).map(|n| (n * 31 % 251) as u8).collect()),
			reads: AtomicUsize::new(0),
			failing: AtomicBool::new(false),
		})
	}

	#[test]
	fn reads_are_always_what_the_device_holds() {
		let len = 3 * 1024 * 1024 + 1234;
		let device = memory(len);
		let paged = Paged::new(device.clone());
		let mut x = 1u64;
		let mut next = |below: u64| {
			x = x.wrapping_mul(6_364_136_223_846_793_005).wrapping_add(1_442_695_040_888_963_407);
			(x >> 33) % below
		};
		for step in 0..60_000u64 {
			let count = if next(10) == 0 { next(40_000) } else { next(600) } as usize;
			let offset = next((len - count) as u64);
			if next(3) == 0 {
				device.failing.store(next(20) == 0, Ordering::Relaxed);
				let data: Vec<u8> = (0..count).map(|n| (n as u64 + step) as u8).collect();
				let _ = paged.write_at(offset, &data);
			}
			let mut buf = vec![0; count];
			paged.read_at(offset, &mut buf).unwrap();
			assert!(buf == device.bytes.lock().unwrap()[offset as usize..offset as usize + count], "step {step}");
			assert!(paged.pages().kept.len() <= PAGES);
		}
		// The last, shorter page, and past the end.
		let mut buf = [0; 100];
		paged.read_at(len as u64 - 100, &mut buf).unwrap();
		assert_eq!(buf[..], device.bytes.lock().unwrap()[len - 100..]);
		assert!(paged.read_at(len as u64 - 99, &mut buf).is_err());
	}

	#[test]
	fn small_reads_near_each_other_are_one() {
		let device = memory(1024 * 1024);
		let paged = Paged::new(device.clone());
		for entry in 0..PAGE / 4 {
			paged.read_at(entry * 4, &mut [0; 4]).unwrap();
		}
		assert_eq!(device.reads.load(Ordering::Relaxed), 1);
	}
}
