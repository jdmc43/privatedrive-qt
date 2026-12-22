//! # sd-luks
//!
//! Opens LUKS1 and LUKS2 volumes, the encryption Linux uses for disks, and
//! reads and writes their decrypted bytes in this process: nothing is
//! mounted, no device mapper or driver is involved, so it works the same
//! on macOS, Windows and Linux. Written from cryptsetup's published on-disk
//! format specifications; checked against volumes cryptsetup makes, and by
//! cryptsetup reading volumes written here.
//!
//! Supported: keyslots derived with PBKDF2 (SHA-1, SHA-2, Whirlpool) or
//! Argon2i/Argon2id; data in AES, Serpent or Twofish, in XTS or CBC, with
//! plain, plain64, plain64be or ESSIV IVs (ESSIV with CBC); LUKS2 sector
//! sizes 512 to 4096. Not supported: volumes in the middle of
//! reencryption, with dm-integrity, or opened by a token (a TPM, a FIDO2
//! key) rather than a password.

mod crypto;
mod header;

use std::io;

pub use crypto::Hash;
pub use header::Info;
pub use sd_veracrypt::BlockSource;
use zeroize::Zeroize;

use crate::crypto::SectorCipher;

#[derive(Debug, thiserror::Error)]
pub enum Error {
	#[error("wrong password")]
	WrongPassword,
	#[error("not a LUKS volume")]
	NotLuks,
	#[error("PrivateDrive can't open {0} yet")]
	Unsupported(String),
	#[error("the LUKS volume is damaged: {0}")]
	Damaged(String),
	#[error("outside the volume")]
	OutOfBounds,
	#[error("the volume is open read-only")]
	ReadOnly,
	#[error(transparent)]
	Io(#[from] io::Error),
}

/// Whether `source` starts with a LUKS header.
pub fn is_luks(source: &dyn BlockSource) -> bool {
	let mut magic = [0u8; 6];
	source.read_at(0, &mut magic).is_ok() && &magic == header::LUKS_MAGIC
}

/// An opened LUKS volume: its decrypted data, read and written by offset.
pub struct Volume<S: BlockSource> {
	source: S,
	cipher: SectorCipher,
	key: zeroize::Zeroizing<Vec<u8>>,
	data_offset: u64,
	len: u64,
	sector_size: usize,
	iv_tweak: u64,
	read_only: bool,
	info: Info,
}

impl<S: BlockSource> Volume<S> {
	/// Open with a password (a passphrase, or a key file's bytes).
	pub fn open(source: S, password: &[u8], read_only: bool) -> Result<Self, Error> {
		let opened = header::open(&source, password)?;
		let device_len = source.len()?;
		let len = match opened.data_size {
			Some(size) => size,
			None => device_len.saturating_sub(opened.data_offset),
		};
		let len = len / opened.sector_size as u64 * opened.sector_size as u64;
		Ok(Self {
			cipher: SectorCipher::new(&opened.cipher, &opened.key)?,
			key: opened.key,
			source,
			data_offset: opened.data_offset,
			len,
			sector_size: opened.sector_size,
			iv_tweak: opened.iv_tweak,
			read_only,
			info: opened.info,
		})
	}

	pub fn info(&self) -> &Info {
		&self.info
	}

	/// Where the encrypted data starts in the source; everything before it
	/// is the header and keyslots, which are only ever read.
	pub fn data_offset(&self) -> u64 {
		self.data_offset
	}

	/// These bytes of the decrypted data will be read soon.
	pub fn prefetch(&self, offset: u64, len: u64) {
		let len = len.min(self.len.saturating_sub(offset));
		if len > 0 {
			self.source.prefetch(self.data_offset + offset, len);
		}
	}

	/// The decrypted data's size.
	pub fn len(&self) -> u64 {
		self.len
	}

	pub fn is_empty(&self) -> bool {
		self.len == 0
	}

	pub fn is_read_only(&self) -> bool {
		self.read_only
	}

	pub fn flush(&self) -> Result<(), Error> {
		Ok(self.source.flush()?)
	}

	/// The volume key, for tests that compare with cryptsetup.
	#[doc(hidden)]
	pub fn volume_key(&self) -> &[u8] {
		&self.key
	}

	/// The whole sectors covering `offset..offset + len`.
	fn span(&self, offset: u64, len: usize) -> Result<(u64, u64), Error> {
		let end = offset.checked_add(len as u64).ok_or(Error::OutOfBounds)?;
		if end > self.len {
			return Err(Error::OutOfBounds);
		}
		let sector = self.sector_size as u64;
		Ok((offset / sector * sector, end.div_ceil(sector) * sector))
	}

	/// The IV number of the sector at `start` in the data, and the step
	/// between sectors: dm-crypt counts IVs in 512-byte units whatever the
	/// sector size.
	fn ivs(&self, start: u64) -> (u64, u64) {
		(self.iv_tweak + start / 512, self.sector_size as u64 / 512)
	}

	/// Read decrypted bytes at `offset` in the volume's data.
	pub fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<(), Error> {
		if buf.is_empty() {
			return Ok(());
		}
		let (start, end) = self.span(offset, buf.len())?;
		let mut span = vec![0u8; (end - start) as usize];
		self.source.read_at(self.data_offset + start, &mut span)?;
		let (first, step) = self.ivs(start);
		self.cipher.decrypt(&mut span, self.sector_size, first, step);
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
		let (first, step) = self.ivs(start);
		let mut span = vec![0u8; (end - start) as usize];
		let skip = (offset - start) as usize;
		if skip != 0 || skip + data.len() != span.len() {
			self.source.read_at(self.data_offset + start, &mut span)?;
			self.cipher.decrypt(&mut span, self.sector_size, first, step);
		}
		span[skip..skip + data.len()].copy_from_slice(data);
		self.cipher.encrypt(&mut span, self.sector_size, first, step);
		self.source.write_at(self.data_offset + start, &span)?;
		Ok(())
	}
}
