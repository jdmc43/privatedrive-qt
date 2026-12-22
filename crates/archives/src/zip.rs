//! Zip archives (and zip64): their folder read from the end of the file,
//! their files stored or deflated, each read on its own.

use std::{
	collections::{BTreeMap, HashMap},
	io,
	sync::{Arc, Mutex},
	time::{Duration, SystemTime, UNIX_EPOCH},
};

use sd_diskfs::{Entry, Filesystem, Kind};
use sd_veracrypt::BlockSource;

use crate::{
	inflate::{Deflated, Inflating},
	invalid, normalize,
};

/// The folder of an archive with a million files is some 100 MB.
const TAIL: u64 = 512 * 1024;
const LARGEST_FOLDER: u64 = 256 << 20;
/// Files whose inflating is remembered (see inflate.rs).
const REMEMBERED: usize = 6;

pub(crate) struct Zip {
	source: Arc<dyn BlockSource>,
	files: HashMap<String, File>,
	folders: BTreeMap<String, Vec<Entry>>,
	inflating: Mutex<Vec<(String, Arc<Inflating>)>>,
}

#[derive(Clone, Copy)]
struct File {
	header: u64,
	packed: u64,
	size: u64,
	crc: u32,
	method: u16,
	locked: bool,
	modified: Option<SystemTime>,
}

fn u16_at(bytes: &[u8], at: usize) -> u64 {
	bytes.get(at..at + 2).map_or(0, |b| u64::from(u16::from_le_bytes(b.try_into().unwrap())))
}
fn u32_at(bytes: &[u8], at: usize) -> u64 {
	bytes.get(at..at + 4).map_or(0, |b| u64::from(u32::from_le_bytes(b.try_into().unwrap())))
}
fn u64_at(bytes: &[u8], at: usize) -> Option<u64> {
	bytes.get(at..at + 8).map(|b| u64::from_le_bytes(b.try_into().unwrap()))
}

/// The "extra" fields of an entry: (id, contents).
fn extras(mut bytes: &[u8]) -> impl Iterator<Item = (u64, &[u8])> {
	std::iter::from_fn(move || {
		let len = u16_at(bytes, 2) as usize;
		let field = bytes.get(4..4 + len)?;
		let id = u16_at(bytes, 0);
		bytes = &bytes[4 + len..];
		Some((id, field))
	})
}

/// A name in the encoding DOS used, when it isn't UTF-8.
fn dos_text(bytes: &[u8]) -> String {
	const HIGH: &str = "ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒáíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u{a0}";
	let high: Vec<char> = HIGH.chars().collect();
	bytes.iter().map(|b| if *b < 128 { char::from(*b) } else { high[usize::from(*b) - 128] }).collect()
}

fn dos_time(date: u64, time: u64) -> Option<SystemTime> {
	use chrono::TimeZone;
	let day = chrono::NaiveDate::from_ymd_opt(1980 + (date >> 9) as i32, (date >> 5 & 15) as u32, (date & 31) as u32)?;
	let at = day.and_hms_opt((time >> 11) as u32, (time >> 5 & 63) as u32, ((time & 31) * 2).min(59) as u32)?;
	Some(chrono::Local.from_local_datetime(&at).earliest()?.into())
}

/// Where the archive's folder is: its offset, its length, and how far
/// everything is from where it says (something was put before the archive).
fn folder(source: &dyn BlockSource, len: u64) -> io::Result<(u64, u64, u64, Vec<u8>)> {
	const NOT_ZIP: &str = "this isn't a zip archive, or it's incomplete";
	// Its end, before a comment of up to 64 KB; with more than that, often
	// the whole list, in one read.
	let tail_len = len.min(TAIL);
	let mut tail = vec![0; tail_len as usize];
	source.read_at(len - tail_len, &mut tail)?;
	let end = (0..tail.len().saturating_sub(21))
		.rev()
		.find(|at| tail[*at..].starts_with(b"PK\x05\x06") && at + 22 + u16_at(&tail, at + 20) as usize <= tail.len())
		.ok_or_else(|| invalid(NOT_ZIP))?;
	let (mut size, mut offset) = (u32_at(&tail, end + 12), u32_at(&tail, end + 16));
	let (mut disk, mut folder_end) = (u16_at(&tail, end + 4), len - tail_len + end as u64);
	// zip64: a locator just before it, to a larger record.
	if end >= 20 && tail[end - 20..].starts_with(b"PK\x06\x07") {
		let locator = u64_at(&tail, end - 12).ok_or_else(|| invalid(NOT_ZIP))?;
		let mut record = [0; 56];
		// Where it says, or just before the locator if the archive moved.
		let near = (len - tail_len + end as u64 - 20).saturating_sub(56);
		let mut found = None;
		for at in [locator, near] {
			if at.checked_add(56).is_some_and(|end| end <= len) {
				source.read_at(at, &mut record)?;
				if record.starts_with(b"PK\x06\x06") {
					found = Some(at);
					break;
				}
			}
		}
		folder_end = found.ok_or_else(|| invalid(NOT_ZIP))?;
		disk = u32_at(&record, 16);
		size = u64_at(&record, 40).unwrap_or(0);
		offset = u64_at(&record, 48).unwrap_or(0);
	}
	if disk != 0 && disk != 0xffff {
		return Err(invalid("this archive is in several parts, which PrivateDrive can't put together"));
	}
	let start = folder_end.checked_sub(size).ok_or_else(|| invalid(NOT_ZIP))?;
	let shift = start.checked_sub(offset).ok_or_else(|| invalid(NOT_ZIP))?;
	Ok((start, size, shift, tail))
}

impl Zip {
	pub(crate) fn open(source: Arc<dyn BlockSource>, told: &dyn Fn(u64, u64)) -> io::Result<Self> {
		let len = source.len()?;
		let (start, size, shift, tail) = folder(&*source, len)?;
		if size > LARGEST_FOLDER {
			return Err(invalid("this archive holds too many files to show"));
		}
		let mut listed = vec![0; size as usize];
		// What isn't in the tail read already, a piece at a time.
		let tail_start = len - tail.len() as u64;
		let missing = tail_start.saturating_sub(start).min(size) as usize;
		source.prefetch(start, missing as u64);
		for piece in (0..missing).step_by(256 * 1024) {
			told(piece as u64, size);
			let end = (piece + 256 * 1024).min(missing);
			source.read_at(start + piece as u64, &mut listed[piece..end])?;
		}
		let from = (start + missing as u64 - tail_start) as usize;
		let rest = listed.len() - missing;
		listed[missing..].copy_from_slice(tail.get(from..from + rest).ok_or_else(|| invalid("this archive's folder is damaged"))?);
		told(size, size);
		let mut files = HashMap::new();
		let mut empty = Vec::new();
		let mut at = 0;
		while listed[at..].starts_with(b"PK\x01\x02") && listed.len() - at >= 46 {
			let entry = &listed[at..];
			let (name_len, extra_len, comment) =
				(u16_at(entry, 28) as usize, u16_at(entry, 30) as usize, u16_at(entry, 32) as usize);
			let Some(rest) = entry.get(46..46 + name_len + extra_len + comment) else { break };
			at += 46 + rest.len();
			let (name, extra) = (&rest[..name_len], &rest[name_len..name_len + extra_len]);
			let flags = u16_at(entry, 8);
			let mut file = File {
				header: u32_at(entry, 42),
				packed: u32_at(entry, 20),
				size: u32_at(entry, 24),
				crc: u32_at(entry, 16) as u32,
				method: u16_at(entry, 10) as u16,
				locked: flags & 1 != 0,
				modified: dos_time(u16_at(entry, 14), u16_at(entry, 12)),
			};
			let mut unicode = None;
			for (id, field) in extras(extra) {
				match id {
					// zip64: those that didn't fit, in this order.
					1 => {
						let mut next = (0..).step_by(8).map_while(|at| u64_at(field, at));
						for value in [&mut file.size, &mut file.packed, &mut file.header] {
							if *value == 0xffff_ffff {
								*value = next.next().ok_or_else(|| invalid("this archive's folder is damaged"))?;
							}
						}
					}
					0x5455 if field.first().is_some_and(|flags| flags & 1 != 0) && field.len() >= 5 => {
						let seconds = u32_at(field, 1) as u32 as i32;
						file.modified = u64::try_from(seconds).ok().map(|s| UNIX_EPOCH + Duration::from_secs(s));
					}
					0x7075 if field.len() > 5 && field[0] == 1 && u32_at(field, 1) as u32 == crc32fast::hash(name) => {
						unicode = std::str::from_utf8(&field[5..]).ok();
					}
					_ => {}
				}
			}
			let name = match (unicode, std::str::from_utf8(name)) {
				(Some(name), _) | (None, Ok(name)) => name.to_string(),
				_ => dos_text(name),
			};
			// Windows programs have written their own separators.
			let name = if name.contains('/') { name } else { name.replace('\\', "/") };
			let is_dir = name.ends_with('/');
			let path = normalize(&name);
			if path == "/" || path.split('/').any(|part| part == "..") || path.contains('\0') {
				continue;
			}
			if is_dir {
				empty.push((path, file.modified));
				continue;
			}
			file.header = file.header.checked_add(shift).ok_or_else(|| invalid("this archive's folder is damaged"))?;
			files.insert(path, file);
		}
		if at != listed.len() && files.is_empty() && empty.is_empty() {
			return Err(invalid("this archive's folder is damaged"));
		}
		let mut folders: BTreeMap<String, Vec<Entry>> = BTreeMap::from([("/".to_string(), Vec::new())]);
		// Every folder on the way to `path` is there, listed in the one above.
		fn reach(folders: &mut BTreeMap<String, Vec<Entry>>, path: &str, modified: Option<SystemTime>) {
			if folders.contains_key(path) {
				return;
			}
			folders.insert(path.to_string(), Vec::new());
			let (above, name) = path.rsplit_once('/').expect("a path starts with /");
			let above = if above.is_empty() { "/" } else { above };
			reach(folders, above, None);
			let entry = Entry { name: name.to_string(), is_dir: true, size: 0, modified };
			folders.get_mut(above).expect("just reached").push(entry);
		}
		for (path, modified) in empty {
			if !files.contains_key(&path) {
				reach(&mut folders, &path, modified);
			}
		}
		// A name can't be a file and a folder: the folder stays.
		let mut paths: Vec<String> = files.keys().cloned().collect();
		paths.sort();
		for path in &paths {
			let above = path.rsplit_once('/').map_or("/", |(above, _)| if above.is_empty() { "/" } else { above });
			reach(&mut folders, above, None);
		}
		files.retain(|path, _| !folders.contains_key(path));
		for path in paths {
			let Some(file) = files.get(&path) else { continue };
			let (above, name) = path.rsplit_once('/').expect("a path starts with /");
			let above = if above.is_empty() { "/" } else { above };
			let entry = Entry { name: name.to_string(), is_dir: false, size: file.size, modified: file.modified };
			folders.get_mut(above).expect("reached").push(entry);
		}
		Ok(Self { source, files, folders, inflating: Mutex::default() })
	}

	fn inflating(&self, path: &str) -> Arc<Inflating> {
		let mut kept = self.inflating.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
		let found = match kept.iter().position(|(of, _)| of == path) {
			Some(at) => kept.remove(at),
			None => (path.to_string(), Arc::default()),
		};
		if kept.len() == REMEMBERED {
			kept.remove(0);
		}
		kept.push(found.clone());
		found.1
	}
}

impl Filesystem for Zip {
	fn kind(&self) -> Kind {
		Kind::Zip
	}

	fn list(&self, path: &str) -> io::Result<Vec<Entry>> {
		let path = normalize(path);
		match self.folders.get(&path) {
			Some(entries) => Ok(entries.clone()),
			None if self.files.contains_key(&path) => Err(io::ErrorKind::NotADirectory.into()),
			None => Err(io::ErrorKind::NotFound.into()),
		}
	}

	fn stat(&self, path: &str) -> io::Result<Entry> {
		let path = normalize(path);
		let name = path.rsplit('/').next().unwrap_or_default().to_string();
		if let Some(file) = self.files.get(&path) {
			return Ok(Entry { name, is_dir: false, size: file.size, modified: file.modified });
		}
		if self.folders.contains_key(&path) {
			return Ok(Entry { name, is_dir: true, size: 0, modified: None });
		}
		Err(io::ErrorKind::NotFound.into())
	}

	fn read(&self, path: &str, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
		let path = normalize(path);
		let file = *self.files.get(&path).ok_or(io::ErrorKind::NotFound)?;
		if file.locked {
			return Err(invalid("this file is locked with a password in its zip archive, which PrivateDrive can't open yet"));
		}
		if offset >= file.size {
			return Ok(0);
		}
		let mut header = [0; 30];
		self.source.read_at(file.header, &mut header)?;
		if !header.starts_with(b"PK\x03\x04") {
			return Err(invalid("this file is damaged in its archive"));
		}
		let start = file.header + 30 + u16_at(&header, 26) + u16_at(&header, 28);
		match file.method {
			0 => {
				if file.packed != file.size {
					return Err(invalid("this file is damaged in its archive"));
				}
				let count = (buf.len() as u64).min(file.size - offset) as usize;
				self.source.read_at(start + offset, &mut buf[..count])?;
				Ok(count)
			}
			8 => {
				let packed = Deflated { start, packed: file.packed, size: file.size, crc: file.crc };
				self.inflating(&path).read(&*self.source, packed, offset, buf)
			}
			other => {
				let method = match other {
					9 => "Deflate64",
					12 => "bzip2",
					14 => "LZMA",
					93 => "Zstandard",
					95 => "XZ",
					_ => "another way",
				};
				Err(invalid(format!("this file is compressed with {method} in its archive, which PrivateDrive can't read yet")))
			}
		}
	}

	fn prefetch(&self, path: &str, offset: u64, len: u64) {
		let Some(file) = self.files.get(&normalize(path)) else { return };
		if file.locked || offset >= file.size {
			return;
		}
		// Its own header, then its bytes; of a deflated file, about the part
		// that holds them.
		let (from, len) = match file.method {
			0 => (offset, len.min(file.size - offset)),
			_ => {
				let part = |at: u64| (u128::from(at) * u128::from(file.packed) / u128::from(file.size)) as u64;
				let from = part(offset);
				(from, part(offset.saturating_add(len).min(file.size)) - from)
			}
		};
		if offset == 0 {
			self.source.prefetch(file.header, 30 + 200 + len);
		} else {
			self.source.prefetch(file.header + 30 + from, len + 200);
		}
	}

	crate::read_only!();
}
