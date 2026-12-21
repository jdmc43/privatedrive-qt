//! NTFS, read only, through the ntfs crate. Names are looked up the way
//! Windows does (case-insensitively, with the volume's upcase table); the
//! DOS 8.3 aliases and the system files at the root ($MFT and the like)
//! aren't listed.

use std::{
	io::{self, BufReader, SeekFrom},
	sync::{Arc, Mutex},
	time::{Duration, SystemTime, UNIX_EPOCH},
};

use ntfs::{
	indexes::NtfsFileNameIndex, structured_values::NtfsFileNamespace, Ntfs as NtfsVolume, NtfsFile,
	NtfsReadSeek, NtfsTime,
};

use crate::{components, Device, DeviceIo, Entry, Filesystem, Kind};

type Reader = BufReader<DeviceIo>;

pub(crate) struct Ntfs {
	inner: Mutex<(NtfsVolume, Reader)>,
}

fn error(error: ntfs::NtfsError) -> io::Error {
	io::Error::new(io::ErrorKind::InvalidData, error.to_string())
}

/// 100-nanosecond intervals since 1601.
fn time(time: NtfsTime) -> Option<SystemTime> {
	const TO_UNIX: u64 = 116_444_736_000_000_000;
	let ticks = time.nt_timestamp().checked_sub(TO_UNIX)?;
	Some(UNIX_EPOCH + Duration::from_nanos(ticks.saturating_mul(100)))
}

fn read_only() -> io::Error {
	io::Error::new(io::ErrorKind::ReadOnlyFilesystem, "NTFS is read only in PrivateDrive")
}

impl Ntfs {
	pub(crate) fn open(device: Arc<dyn Device>) -> io::Result<Self> {
		let mut reader = BufReader::with_capacity(64 * 1024, DeviceIo { device, position: 0 });
		let mut volume = NtfsVolume::new(&mut reader).map_err(error)?;
		volume.read_upcase_table(&mut reader).map_err(error)?;
		Ok(Self { inner: Mutex::new((volume, reader)) })
	}

	fn with<T>(&self, f: impl FnOnce(&NtfsVolume, &mut Reader) -> io::Result<T>) -> io::Result<T> {
		let mut inner = self.inner.lock().map_err(|_| io::Error::other("the filesystem is unusable after a failure"))?;
		let (volume, reader) = &mut *inner;
		f(volume, reader)
	}
}

/// The file at `path`, walking from the root.
fn walk<'n>(volume: &'n NtfsVolume, reader: &mut Reader, path: &str) -> io::Result<NtfsFile<'n>> {
	let mut file = volume.root_directory(reader).map_err(error)?;
	for name in components(path) {
		let index = file.directory_index(reader).map_err(|_| io::Error::from(io::ErrorKind::NotADirectory))?;
		let mut finder = index.finder();
		let entry = NtfsFileNameIndex::find(&mut finder, volume, reader, name)
			.ok_or(io::ErrorKind::NotFound)?
			.map_err(error)?;
		file = entry.to_file(volume, reader).map_err(error)?;
	}
	Ok(file)
}

fn data_len(file: &NtfsFile<'_>, reader: &mut Reader) -> io::Result<u64> {
	match file.data(reader, "") {
		Some(item) => Ok(item.map_err(error)?.to_attribute().map_err(error)?.value_length()),
		None => Ok(0),
	}
}

impl Filesystem for Ntfs {
	fn kind(&self) -> Kind {
		Kind::Ntfs
	}

	fn is_writable(&self) -> bool {
		false
	}

	fn list(&self, path: &str) -> io::Result<Vec<Entry>> {
		let at_root = components(path).is_empty();
		self.with(|volume, reader| {
			let dir = walk(volume, reader, path)?;
			let index = dir.directory_index(reader).map_err(|_| io::Error::from(io::ErrorKind::NotADirectory))?;
			let mut entries = index.entries();
			let mut out = Vec::new();
			while let Some(entry) = entries.next(reader) {
				let entry = entry.map_err(error)?;
				let Some(name) = entry.key() else { continue };
				let name = name.map_err(error)?;
				if name.namespace() == NtfsFileNamespace::Dos {
					continue;
				}
				let text = name.name().to_string_lossy();
				if text == "." || (at_root && text.starts_with('$')) {
					continue;
				}
				let is_dir = name.is_directory();
				let size = if is_dir {
					0
				} else {
					let file = entry.to_file(volume, reader).map_err(error)?;
					data_len(&file, reader)?
				};
				out.push(Entry {
					name: text,
					is_dir,
					size,
					modified: time(name.modification_time()),
				});
			}
			Ok(out)
		})
	}

	fn stat(&self, path: &str) -> io::Result<Entry> {
		self.with(|volume, reader| {
			let file = walk(volume, reader, path)?;
			let is_dir = file.is_directory();
			let info = file.info().map_err(error)?;
			Ok(Entry {
				name: components(path).last().map(|n| n.to_string()).unwrap_or_default(),
				is_dir,
				size: if is_dir { 0 } else { data_len(&file, reader)? },
				modified: time(info.modification_time()),
			})
		})
	}

	fn read(&self, path: &str, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
		self.with(|volume, reader| {
			let file = walk(volume, reader, path)?;
			if file.is_directory() {
				return Err(io::ErrorKind::IsADirectory.into());
			}
			let Some(item) = file.data(reader, "") else { return Ok(0) };
			let item = item.map_err(error)?;
			let attribute = item.to_attribute().map_err(error)?;
			let mut value = attribute.value(reader).map_err(error)?;
			if offset >= value.len() {
				return Ok(0);
			}
			value.seek(reader, SeekFrom::Start(offset)).map_err(error)?;
			let mut done = 0;
			while done < buf.len() {
				let n = value.read(reader, &mut buf[done..]).map_err(error)?;
				if n == 0 {
					break;
				}
				done += n;
			}
			Ok(done)
		})
	}

	fn write(&self, _: &str, _: u64, _: &[u8]) -> io::Result<()> {
		Err(read_only())
	}
	fn create(&self, _: &str) -> io::Result<()> {
		Err(read_only())
	}
	fn truncate(&self, _: &str, _: u64) -> io::Result<()> {
		Err(read_only())
	}
	fn mkdir(&self, _: &str) -> io::Result<()> {
		Err(read_only())
	}
	fn remove_file(&self, _: &str) -> io::Result<()> {
		Err(read_only())
	}
	fn remove_dir(&self, _: &str) -> io::Result<()> {
		Err(read_only())
	}
	fn rename(&self, _: &str, _: &str, _: bool) -> io::Result<()> {
		Err(read_only())
	}
	fn flush(&self) -> io::Result<()> {
		Ok(())
	}
}
