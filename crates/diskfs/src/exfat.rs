//! exFAT, read only, from Microsoft's published specification ("exFAT
//! file system specification", 2019).
//!
//! The volume is the boot sector's geometry, a FAT of 32-bit entries, and
//! a heap of clusters numbered from 2. A folder is a run of 32-byte
//! entries: each file is a set of a File entry (0x85, attributes and
//! times), a Stream Extension (0xC0, first cluster, lengths, whether its
//! clusters are contiguous) and File Name entries (0xC1, 15 UTF-16 code
//! units each), guarded by a checksum. A file's clusters are a FAT chain,
//! or simply consecutive when the stream says NoFatChain; bytes past its
//! valid data length read as zeros.

use std::{
	io,
	sync::Arc,
	time::{Duration, SystemTime, UNIX_EPOCH},
};

use crate::{components, paged::Paged, Device, Entry, Extent, Filesystem, Kind};

const END_OF_CHAIN: u32 = 0xffff_ffff;
const DIRECTORY: u16 = 0x10;

pub(crate) struct ExFat {
	device: Arc<dyn Device>,
	cluster_size: u64,
	fat_start: u64,
	heap_start: u64,
	cluster_count: u32,
	root_cluster: u32,
}

/// Where a file's or folder's bytes are.
#[derive(Clone, Copy, Debug)]
struct Stream {
	first_cluster: u32,
	contiguous: bool,
	valid: u64,
	length: u64,
}

#[derive(Clone, Debug)]
struct Found {
	name: String,
	is_dir: bool,
	stream: Stream,
	modified: Option<SystemTime>,
}

fn invalid(message: &str) -> io::Error {
	io::Error::new(io::ErrorKind::InvalidData, format!("exFAT: {message}"))
}

fn read_only() -> io::Error {
	io::Error::new(io::ErrorKind::ReadOnlyFilesystem, "exFAT is read only in PrivateDrive")
}

fn le16(b: &[u8], at: usize) -> u16 {
	u16::from_le_bytes([b[at], b[at + 1]])
}
fn le32(b: &[u8], at: usize) -> u32 {
	u32::from_le_bytes(b[at..at + 4].try_into().unwrap())
}
fn le64(b: &[u8], at: usize) -> u64 {
	u64::from_le_bytes(b[at..at + 8].try_into().unwrap())
}

/// An entry set's checksum: every byte but the checksum's own two.
fn set_checksum(entries: &[u8]) -> u16 {
	let mut sum: u16 = 0;
	for (i, byte) in entries.iter().enumerate() {
		if i == 2 || i == 3 {
			continue;
		}
		sum = sum.rotate_right(1).wrapping_add(*byte as u16);
	}
	sum
}

/// A timestamp: local date and time in DOS form, hundredths over the
/// second, and the offset from UTC in 15-minute steps when it's recorded.
fn timestamp(stamp: u32, hundredths: u8, utc_offset: u8) -> Option<SystemTime> {
	let year = 1980 + (stamp >> 25) as i32;
	let month = (stamp >> 21) & 0xf;
	let day = (stamp >> 16) & 0x1f;
	let hour = (stamp >> 11) & 0x1f;
	let minute = (stamp >> 5) & 0x3f;
	let second = (stamp & 0x1f) * 2;
	let date = chrono::NaiveDate::from_ymd_opt(year, month, day)?;
	let local = date.and_hms_milli_opt(hour, minute, second, (hundredths as u32).min(199) * 10)?;
	let offset_minutes = if utc_offset & 0x80 != 0 {
		// Seven-bit two's complement.
		let steps = ((utc_offset << 1) as i8) >> 1;
		steps as i64 * 15
	} else {
		0
	};
	let utc = local - chrono::Duration::minutes(offset_minutes);
	let seconds = utc.and_utc().timestamp();
	let nanos = utc.and_utc().timestamp_subsec_nanos();
	u64::try_from(seconds).ok().map(|s| UNIX_EPOCH + Duration::new(s, nanos))
}

impl ExFat {
	pub(crate) fn open(device: Arc<dyn Device>) -> io::Result<Self> {
		// The allocation table is read four bytes at a time.
		let device: Arc<dyn Device> = Arc::new(Paged::new(device));
		let mut boot = [0u8; 512];
		device.read_at(0, &mut boot)?;
		if &boot[3..11] != b"EXFAT   " || boot[510..512] != [0x55, 0xaa] {
			return Err(invalid("not an exFAT boot sector"));
		}
		let sector_shift = boot[108];
		let cluster_shift = boot[109];
		if !(9..=12).contains(&sector_shift) || sector_shift as u32 + cluster_shift as u32 > 25 {
			return Err(invalid("impossible geometry"));
		}
		let bytes_per_sector = 1u64 << sector_shift;
		let fs = Self {
			cluster_size: bytes_per_sector << cluster_shift,
			fat_start: le32(&boot, 80) as u64 * bytes_per_sector,
			heap_start: le32(&boot, 88) as u64 * bytes_per_sector,
			cluster_count: le32(&boot, 92),
			root_cluster: le32(&boot, 96),
			device,
		};
		if !fs.valid_cluster(fs.root_cluster) {
			return Err(invalid("the root folder is outside the volume"));
		}
		Ok(fs)
	}

	fn valid_cluster(&self, cluster: u32) -> bool {
		cluster >= 2 && cluster - 2 < self.cluster_count
	}

	fn next_cluster(&self, cluster: u32) -> io::Result<u32> {
		let mut entry = [0u8; 4];
		self.device.read_at(self.fat_start + cluster as u64 * 4, &mut entry)?;
		Ok(u32::from_le_bytes(entry))
	}

	/// The clusters of a stream, in order: `count` of them, or to the end of
	/// its FAT chain when `count` is None.
	fn clusters(&self, stream: &Stream, count: Option<u64>) -> io::Result<Vec<u32>> {
		let mut out = Vec::new();
		if stream.first_cluster == 0 {
			return Ok(out);
		}
		let limit = count.unwrap_or(self.cluster_count as u64);
		let mut cluster = stream.first_cluster;
		while (out.len() as u64) < limit {
			if !self.valid_cluster(cluster) {
				return Err(invalid("a cluster chain leaves the volume"));
			}
			out.push(cluster);
			if stream.contiguous {
				cluster += 1;
			} else {
				cluster = self.next_cluster(cluster)?;
				if cluster == END_OF_CHAIN {
					break;
				}
			}
			if out.len() as u32 > self.cluster_count {
				return Err(invalid("a cluster chain loops"));
			}
		}
		Ok(out)
	}

	fn cluster_offset(&self, cluster: u32) -> u64 {
		self.heap_start + (cluster as u64 - 2) * self.cluster_size
	}

	/// A folder's raw entries.
	fn dir_bytes(&self, stream: &Stream) -> io::Result<Vec<u8>> {
		let count = (stream.length > 0).then(|| stream.length.div_ceil(self.cluster_size));
		let clusters = self.clusters(stream, count)?;
		let mut out = vec![0u8; clusters.len() * self.cluster_size as usize];
		for (i, cluster) in clusters.iter().enumerate() {
			let at = i * self.cluster_size as usize;
			self.device.read_at(self.cluster_offset(*cluster), &mut out[at..at + self.cluster_size as usize])?;
		}
		Ok(out)
	}

	fn root(&self) -> Stream {
		Stream {
			first_cluster: self.root_cluster,
			contiguous: false,
			valid: 0,
			length: 0,
		}
	}

	/// The files in a folder.
	fn entries(&self, dir: &Stream) -> io::Result<Vec<Found>> {
		let bytes = self.dir_bytes(dir)?;
		let records = bytes.len() / 32;
		let mut out = Vec::new();
		let mut i = 0;
		while i < records {
			let record = &bytes[i * 32..i * 32 + 32];
			let kind = record[0];
			if kind == 0x00 {
				break;
			}
			if kind != 0x85 {
				i += 1;
				continue;
			}
			let secondary = record[1] as usize;
			if secondary < 2 || i + 1 + secondary > records {
				i += 1;
				continue;
			}
			let set = &bytes[i * 32..(i + 1 + secondary) * 32];
			i += 1 + secondary;
			if set_checksum(set) != le16(set, 2) || set[32] != 0xc0 {
				continue;
			}
			let stream_entry = &set[32..64];
			let name_length = stream_entry[3] as usize;
			let mut units: Vec<u16> = Vec::with_capacity(name_length);
			for name_entry in set[64..].chunks(32) {
				if name_entry[0] != 0xc1 {
					break;
				}
				for unit in name_entry[2..32].chunks(2) {
					units.push(u16::from_le_bytes([unit[0], unit[1]]));
				}
			}
			units.truncate(name_length);
			out.push(Found {
				name: String::from_utf16_lossy(&units),
				is_dir: le16(set, 4) & DIRECTORY != 0,
				stream: Stream {
					first_cluster: le32(stream_entry, 20),
					contiguous: stream_entry[1] & 0x02 != 0,
					valid: le64(stream_entry, 8),
					length: le64(stream_entry, 24),
				},
				modified: timestamp(le32(set, 12), set[21], set[23]),
			});
		}
		Ok(out)
	}

	/// The file or folder at `path`; None for the root.
	fn find(&self, path: &str) -> io::Result<Option<Found>> {
		let mut dir = self.root();
		let mut found = None;
		for name in components(path) {
			if found.as_ref().is_some_and(|f: &Found| !f.is_dir) {
				return Err(io::ErrorKind::NotADirectory.into());
			}
			let wanted = name.to_uppercase();
			let next = self
				.entries(&dir)?
				.into_iter()
				.find(|entry| entry.name.to_uppercase() == wanted)
				.ok_or(io::ErrorKind::NotFound)?;
			dir = next.stream;
			found = Some(next);
		}
		Ok(found)
	}
}

impl Filesystem for ExFat {
	fn kind(&self) -> Kind {
		Kind::ExFat
	}

	fn is_writable(&self) -> bool {
		false
	}

	fn list(&self, path: &str) -> io::Result<Vec<Entry>> {
		let dir = match self.find(path)? {
			None => self.root(),
			Some(found) if found.is_dir => found.stream,
			Some(_) => return Err(io::ErrorKind::NotADirectory.into()),
		};
		Ok(self
			.entries(&dir)?
			.into_iter()
			.map(|found| Entry {
				size: if found.is_dir { 0 } else { found.stream.length },
				name: found.name,
				is_dir: found.is_dir,
				modified: found.modified,
			})
			.collect())
	}

	fn stat(&self, path: &str) -> io::Result<Entry> {
		Ok(match self.find(path)? {
			None => Entry { name: String::new(), is_dir: true, size: 0, modified: None },
			Some(found) => Entry {
				size: if found.is_dir { 0 } else { found.stream.length },
				name: found.name,
				is_dir: found.is_dir,
				modified: found.modified,
			},
		})
	}

	fn extents(&self, path: &str) -> io::Result<Option<Vec<Extent>>> {
		let found = self.find(path)?.ok_or(io::ErrorKind::IsADirectory)?;
		if found.is_dir {
			return Err(io::ErrorKind::IsADirectory.into());
		}
		let stream = found.stream;
		// Past the valid length, zeros: read as before.
		if stream.valid < stream.length {
			return Ok(None);
		}
		let count = stream.length.div_ceil(self.cluster_size);
		if stream.length > 0 && stream.contiguous && self.valid_cluster(stream.first_cluster) {
			if u64::from(stream.first_cluster) + count > u64::from(self.cluster_count) + 2 {
				return Err(invalid("a cluster chain leaves the volume"));
			}
			return Ok(Some(vec![Extent { at: 0, device: Some(self.cluster_offset(stream.first_cluster)), len: count * self.cluster_size }]));
		}
		let clusters = self.clusters(&stream, Some(count))?;
		if (clusters.len() as u64) < count {
			return Err(invalid("a file is shorter than its length"));
		}
		let mut out: Vec<Extent> = Vec::new();
		for (index, cluster) in clusters.into_iter().enumerate() {
			let device = self.cluster_offset(cluster);
			match out.last_mut() {
				Some(last) if last.device == Some(device.wrapping_sub(last.len)) => last.len += self.cluster_size,
				_ => out.push(Extent { at: index as u64 * self.cluster_size, device: Some(device), len: self.cluster_size }),
			}
		}
		Ok(Some(out))
	}

	fn read(&self, path: &str, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
		let found = self.find(path)?.ok_or(io::ErrorKind::IsADirectory)?;
		if found.is_dir {
			return Err(io::ErrorKind::IsADirectory.into());
		}
		let stream = found.stream;
		if offset >= stream.length {
			return Ok(0);
		}
		let count = (buf.len() as u64).min(stream.length - offset) as usize;
		let end = offset + count as u64;
		let clusters = self.clusters(&stream, Some(end.div_ceil(self.cluster_size)))?;
		let mut done = 0usize;
		while done < count {
			let at = offset + done as u64;
			let index = (at / self.cluster_size) as usize;
			let within = at % self.cluster_size;
			let take = ((self.cluster_size - within) as usize).min(count - done);
			let out = &mut buf[done..done + take];
			if at >= stream.valid {
				out.fill(0);
			} else {
				let cluster = *clusters.get(index).ok_or_else(|| invalid("a file is shorter than its length"))?;
				self.device.read_at(self.cluster_offset(cluster) + within, out)?;
				// Past the valid data length within this piece: zeros.
				let valid_here = (stream.valid - at).min(take as u64) as usize;
				out[valid_here..].fill(0);
			}
			done += take;
		}
		Ok(count)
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

#[cfg(test)]
mod tests {
	#[test]
	fn offsets_from_utc_are_signed_quarter_hours() {
		// 2024-02-29 12:34:56 local, recorded at UTC−5 (−20 quarters).
		let stamp = ((2024 - 1980) << 25) | (2 << 21) | (29 << 16) | (12 << 11) | (34 << 5) | (56 / 2);
		let minus_five = 0x80 | ((-20i8 as u8) & 0x7f);
		let time = super::timestamp(stamp, 0, minus_five).unwrap();
		let utc = chrono::DateTime::<chrono::Utc>::from(time);
		assert_eq!(utc.to_rfc3339(), "2024-02-29T17:34:56+00:00");
	}
}
