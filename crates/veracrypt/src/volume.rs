//! # Volumes
//!
//! An opened volume reads and writes its decrypted bytes by offset: each
//! access covers whole 512-byte sectors of the file, decrypted or encrypted
//! as XTS data units numbered by their offset in the file. Nothing is
//! mounted and nothing decrypted is written anywhere; what's read is in the
//! caller's buffer only.

use std::io;

use zeroize::Zeroize;

use crate::{
	algorithms::{KeyHash, KEY_HASHES},
	header::{self, Header, HEADER_SIZE, MAX_PASSWORD},
	xts::SectorCipher,
	SECTOR,
};

/// Where a volume's encrypted bytes are: a file today; later perhaps a set
/// of chunks in cloud storage.
pub trait BlockSource: Send + Sync {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()>;
	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()>;
	fn len(&self) -> io::Result<u64>;
	/// Make what's written durable.
	fn flush(&self) -> io::Result<()> {
		Ok(())
	}
	/// These bytes will be read soon: a far source starts fetching them.
	fn prefetch(&self, _offset: u64, _len: u64) {}
}

impl<T: BlockSource + ?Sized> BlockSource for &T {
	fn prefetch(&self, offset: u64, len: u64) {
		(**self).prefetch(offset, len)
	}

	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		(**self).read_at(offset, buf)
	}

	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		(**self).write_at(offset, data)
	}

	fn len(&self) -> io::Result<u64> {
		(**self).len()
	}

	fn flush(&self) -> io::Result<()> {
		(**self).flush()
	}
}

impl<T: BlockSource + ?Sized> BlockSource for Box<T> {
	fn prefetch(&self, offset: u64, len: u64) {
		(**self).prefetch(offset, len)
	}

	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		(**self).read_at(offset, buf)
	}

	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		(**self).write_at(offset, data)
	}

	fn len(&self) -> io::Result<u64> {
		(**self).len()
	}

	fn flush(&self) -> io::Result<()> {
		(**self).flush()
	}
}

impl BlockSource for std::fs::File {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		#[cfg(unix)]
		{
			std::os::unix::fs::FileExt::read_exact_at(self, buf, offset)
		}
		#[cfg(windows)]
		{
			let mut done = 0;
			while done < buf.len() {
				let read = std::os::windows::fs::FileExt::seek_read(self, &mut buf[done..], offset + done as u64)?;
				if read == 0 {
					return Err(io::ErrorKind::UnexpectedEof.into());
				}
				done += read;
			}
			Ok(())
		}
	}

	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		#[cfg(unix)]
		{
			std::os::unix::fs::FileExt::write_all_at(self, data, offset)
		}
		#[cfg(windows)]
		{
			let mut done = 0;
			while done < data.len() {
				done += std::os::windows::fs::FileExt::seek_write(self, &data[done..], offset + done as u64)?;
			}
			Ok(())
		}
	}

	fn len(&self) -> io::Result<u64> {
		Ok(self.metadata()?.len())
	}

	fn flush(&self) -> io::Result<()> {
		self.sync_data()
	}
}

/// Offset of the normal volume's header, and of the hidden volume's.
const NORMAL_HEADER: u64 = 0;
const HIDDEN_HEADER: u64 = 65_536;
/// The smallest file that holds a volume: the header area at the start and
/// the backup headers at the end, 128 KiB each.
const MIN_FILE: u64 = 4 * 65_536;

#[derive(Debug, thiserror::Error)]
pub enum Error {
	#[error("wrong password, PIM or keyfiles, or not a VeraCrypt volume")]
	WrongPassword,
	#[error("a VeraCrypt password is at most {MAX_PASSWORD} bytes")]
	PasswordTooLong,
	#[error("the file is too small to be a VeraCrypt volume")]
	TooSmall,
	#[error("the volume's header describes data outside its file")]
	Damaged,
	#[error("outside the volume")]
	OutOfBounds,
	#[error("the volume is open read-only")]
	ReadOnly,
	#[error("{0}")]
	Invalid(String),
	#[error(transparent)]
	Io(#[from] io::Error),
}

/// How to open a volume.
#[derive(Debug, Clone, Default)]
pub struct OpenOptions {
	/// VeraCrypt's PIM; 0 for the default number of rounds.
	pub pim: u32,
	/// The hash, when known: opening is quicker than trying all five.
	pub hash: Option<KeyHash>,
	pub read_only: bool,
}

/// An opened VeraCrypt volume.
pub struct Volume<S: BlockSource> {
	source: S,
	cipher: SectorCipher,
	header: Header,
	hash: KeyHash,
	hidden: bool,
	read_only: bool,
}

impl<S: BlockSource> Volume<S> {
	/// Open the volume in `source` with a password: the normal volume, or the
	/// hidden one if the password is its.
	pub fn open(source: S, password: &[u8], options: &OpenOptions) -> Result<Self, Error> {
		if password.len() > MAX_PASSWORD {
			return Err(Error::PasswordTooLong);
		}
		let file_len = source.len()?;
		if file_len < MIN_FILE {
			return Err(Error::TooSmall);
		}
		let mut headers = [[0u8; HEADER_SIZE]; 2];
		source.read_at(NORMAL_HEADER, &mut headers[0])?;
		source.read_at(HIDDEN_HEADER, &mut headers[1])?;
		let hashes = match options.hash {
			Some(hash) => vec![hash],
			None => KEY_HASHES.to_vec(),
		};
		let unlocked =
			header::unlock(&headers, password, options.pim, &hashes).ok_or(Error::WrongPassword)?;
		let header = unlocked.header;
		let end = header.data_start.checked_add(header.data_size);
		if header.data_start % SECTOR as u64 != 0 || end.is_none_or(|end| end > file_len) {
			return Err(Error::Damaged);
		}
		Ok(Self {
			source,
			cipher: unlocked.cipher,
			header,
			hash: unlocked.hash,
			hidden: unlocked.which == 1,
			read_only: options.read_only,
		})
	}

	/// A volume just made (see [`crate::create`]): its data at 128 KiB.
	pub(crate) fn from_parts(source: S, cipher: SectorCipher, hash: KeyHash, data_size: u64) -> Result<Self, Error> {
		Ok(Self {
			source,
			cipher,
			header: Header {
				format_version: 5,
				min_program_version: 0x010b,
				hidden_volume_size: 0,
				volume_size: data_size,
				data_start: 131_072,
				data_size,
				flags: 0,
				sector_size: SECTOR as u32,
			},
			hash,
			hidden: false,
			read_only: false,
		})
	}

	pub fn header(&self) -> &Header {
		&self.header
	}

	pub fn hash(&self) -> KeyHash {
		self.hash
	}

	pub fn encryption_name(&self) -> &'static str {
		self.cipher.encryption.name
	}

	pub fn is_read_only(&self) -> bool {
		self.read_only
	}

	/// Make everything written durable in the container file.
	pub fn flush(&self) -> Result<(), Error> {
		Ok(self.source.flush()?)
	}

	/// Whether the password opened the hidden volume.
	pub fn is_hidden(&self) -> bool {
		self.hidden
	}

	/// Bytes of decrypted data.
	pub fn len(&self) -> u64 {
		self.header.data_size
	}

	pub fn is_empty(&self) -> bool {
		self.len() == 0
	}

	/// The whole sectors covering `offset..offset + len`, as offsets in the
	/// volume's data.
	fn span(&self, offset: u64, len: usize) -> Result<(u64, u64), Error> {
		let end = offset.checked_add(len as u64).ok_or(Error::OutOfBounds)?;
		if end > self.len() {
			return Err(Error::OutOfBounds);
		}
		let sector = SECTOR as u64;
		Ok((offset / sector * sector, end.div_ceil(sector) * sector))
	}

	/// These bytes of the volume's data will be read soon.
	pub fn prefetch(&self, offset: u64, len: u64) {
		let len = len.min(self.len().saturating_sub(offset));
		if len > 0 {
			self.source.prefetch(self.header.data_start + offset, len);
		}
	}

	/// Read decrypted bytes at `offset` in the volume's data.
	pub fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<(), Error> {
		if buf.is_empty() {
			return Ok(());
		}
		let (start, end) = self.span(offset, buf.len())?;
		let mut span = vec![0u8; (end - start) as usize];
		let at = self.header.data_start + start;
		self.source.read_at(at, &mut span)?;
		self.cipher.decrypt_sectors(&mut span, at / SECTOR as u64);
		let skip = (offset - start) as usize;
		buf.copy_from_slice(&span[skip..skip + buf.len()]);
		span.zeroize();
		Ok(())
	}

	/// Write bytes at `offset` in the volume's data, encrypted. A write that
	/// covers part of a sector reads that sector first.
	pub fn write_at(&self, offset: u64, data: &[u8]) -> Result<(), Error> {
		if self.read_only {
			return Err(Error::ReadOnly);
		}
		if data.is_empty() {
			return Ok(());
		}
		let (start, end) = self.span(offset, data.len())?;
		let at = self.header.data_start + start;
		let first_unit = at / SECTOR as u64;
		let mut span = vec![0u8; (end - start) as usize];
		let skip = (offset - start) as usize;
		if skip != 0 || skip + data.len() != span.len() {
			self.source.read_at(at, &mut span)?;
			self.cipher.decrypt_sectors(&mut span, first_unit);
		}
		span[skip..skip + data.len()].copy_from_slice(data);
		self.cipher.encrypt_sectors(&mut span, first_unit);
		self.source.write_at(at, &span)?;
		Ok(())
	}

	/// The volume as a seekable stream of its decrypted bytes, for a
	/// filesystem library.
	pub fn io(&self) -> VolumeIo<'_, S> {
		VolumeIo {
			volume: self,
			position: 0,
		}
	}
}

/// A cursor over a volume's decrypted bytes.
pub struct VolumeIo<'a, S: BlockSource> {
	volume: &'a Volume<S>,
	position: u64,
}

fn io_error(error: Error) -> io::Error {
	match error {
		Error::Io(error) => error,
		Error::ReadOnly => io::Error::new(io::ErrorKind::PermissionDenied, error),
		other => io::Error::other(other),
	}
}

impl<S: BlockSource> io::Read for VolumeIo<'_, S> {
	fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
		let left = self.volume.len().saturating_sub(self.position);
		let count = (buf.len() as u64).min(left) as usize;
		self.volume
			.read_at(self.position, &mut buf[..count])
			.map_err(io_error)?;
		self.position += count as u64;
		Ok(count)
	}
}

impl<S: BlockSource> io::Write for VolumeIo<'_, S> {
	fn write(&mut self, data: &[u8]) -> io::Result<usize> {
		self.volume.write_at(self.position, data).map_err(io_error)?;
		self.position += data.len() as u64;
		Ok(data.len())
	}

	fn flush(&mut self) -> io::Result<()> {
		Ok(())
	}
}

impl<S: BlockSource> io::Seek for VolumeIo<'_, S> {
	fn seek(&mut self, to: io::SeekFrom) -> io::Result<u64> {
		let position = match to {
			io::SeekFrom::Start(at) => Some(at),
			io::SeekFrom::End(delta) => self.volume.len().checked_add_signed(delta),
			io::SeekFrom::Current(delta) => self.position.checked_add_signed(delta),
		};
		self.position = position.ok_or_else(|| io::Error::from(io::ErrorKind::InvalidInput))?;
		Ok(self.position)
	}
}
