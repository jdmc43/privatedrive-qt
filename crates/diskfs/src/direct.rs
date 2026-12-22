//! A read-only filesystem's files read straight from the device: where each
//! is on it is worked out once, and its bytes then need no lock and no walk
//! through the filesystem. From a drive far away that's one fetch of just
//! those bytes, and several files at once.

use std::{
	io,
	sync::{Arc, Mutex},
};

use crate::{components, Device, Entry, Extent, Filesystem, Kind};

/// Files whose places are remembered.
const MAPS: usize = 256;

pub(crate) struct Direct {
	fs: Arc<dyn Filesystem>,
	device: Arc<dyn Device>,
	maps: Mutex<Vec<(String, Option<Arc<Map>>)>>,
}

struct Map {
	size: u64,
	extents: Vec<Extent>,
}

impl Map {
	/// The pieces of `offset..end`: (from there in it, where, length).
	fn pieces(&self, offset: u64, end: u64) -> impl Iterator<Item = (u64, Option<u64>, u64)> + '_ {
		let mut at = offset;
		let mut next = self.extents.partition_point(|e| e.at + e.len <= offset);
		std::iter::from_fn(move || {
			if at >= end {
				return None;
			}
			let from = at;
			let (device, until) = match self.extents.get(next) {
				Some(e) if e.at <= at => {
					next += 1;
					(e.device.map(|d| d + (at - e.at)), e.at + e.len)
				}
				// Between them, nothing's stored: zeros.
				Some(e) => (None, e.at),
				None => (None, end),
			};
			at = until.min(end);
			Some((from - offset, device, at - from))
		})
	}
}

impl Direct {
	pub(crate) fn new(fs: Arc<dyn Filesystem>, device: Arc<dyn Device>) -> Self {
		Self { fs, device, maps: Mutex::default() }
	}

	fn map(&self, path: &str) -> io::Result<Option<Arc<Map>>> {
		let path = components(path).join("/");
		let lock = || self.maps.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
		{
			let mut maps = lock();
			if let Some(at) = maps.iter().position(|(of, _)| *of == path) {
				let found = maps.remove(at);
				let map = found.1.clone();
				maps.push(found);
				return Ok(map);
			}
		}
		let map = match self.fs.extents(&path)? {
			Some(extents) => Some(Arc::new(Map { size: self.fs.stat(&path)?.size, extents })),
			None => None,
		};
		let mut maps = lock();
		if maps.len() >= MAPS {
			maps.remove(0);
		}
		maps.push((path, map.clone()));
		Ok(map)
	}
}

impl Filesystem for Direct {
	fn kind(&self) -> Kind {
		self.fs.kind()
	}
	fn is_writable(&self) -> bool {
		false
	}
	fn list(&self, path: &str) -> io::Result<Vec<Entry>> {
		self.fs.list(path)
	}
	fn stat(&self, path: &str) -> io::Result<Entry> {
		self.fs.stat(path)
	}
	fn read(&self, path: &str, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
		let Some(map) = self.map(path)? else { return self.fs.read(path, offset, buf) };
		let end = map.size.min(offset.saturating_add(buf.len() as u64));
		if offset >= end {
			return Ok(0);
		}
		// All of it on its way at once, when it's in several places.
		let pieces: Vec<_> = map.pieces(offset, end).collect();
		if pieces.len() > 1 {
			for (_, device, len) in &pieces {
				if let Some(device) = device {
					self.device.prefetch(*device, *len);
				}
			}
		}
		for (from, device, len) in pieces {
			let out = &mut buf[from as usize..(from + len) as usize];
			match device {
				Some(device) => self.device.read_at(device, out)?,
				None => out.fill(0),
			}
		}
		Ok((end - offset) as usize)
	}
	fn prefetch(&self, path: &str, offset: u64, len: u64) {
		let Ok(Some(map)) = self.map(path) else { return };
		for (_, device, len) in map.pieces(offset, map.size.min(offset.saturating_add(len))) {
			if let Some(device) = device {
				self.device.prefetch(device, len);
			}
		}
	}
	fn write(&self, path: &str, offset: u64, data: &[u8]) -> io::Result<()> {
		self.fs.write(path, offset, data)
	}
	fn create(&self, path: &str) -> io::Result<()> {
		self.fs.create(path)
	}
	fn truncate(&self, path: &str, size: u64) -> io::Result<()> {
		self.fs.truncate(path, size)
	}
	fn mkdir(&self, path: &str) -> io::Result<()> {
		self.fs.mkdir(path)
	}
	fn remove_file(&self, path: &str) -> io::Result<()> {
		self.fs.remove_file(path)
	}
	fn remove_dir(&self, path: &str) -> io::Result<()> {
		self.fs.remove_dir(path)
	}
	fn rename(&self, from: &str, to: &str, replace: bool) -> io::Result<()> {
		self.fs.rename(from, to, replace)
	}
	fn flush(&self) -> io::Result<()> {
		self.fs.flush()
	}
	fn close(&self) -> io::Result<()> {
		self.fs.close()
	}
}
