//! # Creating volumes
//!
//! A new container laid out as VeraCrypt 1.26 lays one out, so VeraCrypt
//! opens it and nothing tells it apart from one VeraCrypt made:
//!
//! - 0: the header (its own random salt; the rest of the 64 KiB random);
//! - 64 KiB: random, where a hidden volume's header would go;
//! - 128 KiB: the data, encrypted (zeros encrypted with the volume's keys,
//!   which look random), then a filesystem;
//! - size − 128 KiB: the backup header (another random salt), then random.
//!
//! Master keys and salts come from the operating system's secure random
//! source. Keys and the decrypted header are wiped once written.

use std::{fs::File, io, path::Path};

use zeroize::{Zeroize, Zeroizing};

use crate::{
	algorithms::{Encryption, KeyHash},
	header::{HEADER_SIZE, MAX_PASSWORD},
	volume::{BlockSource, Error, Volume},
	xts::SectorCipher,
	SECTOR,
};

/// Where the data starts, and how much the backup headers take at the end.
const DATA_START: u64 = 131_072;
const BACKUP_AREA: u64 = 131_072;
/// The smallest volume made: room for a FAT filesystem.
pub const MIN_SIZE: u64 = 1024 * 1024;
/// VeraCrypt asks for a password of at least 20 bytes with a PIM below 485.
const SHORT_PIM_MIN_PASSWORD: usize = 20;

/// The filesystem put in a new volume.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Filesystem {
	/// FAT12, FAT16 or FAT32, by size.
	Fat,
	/// None: the data area stays as it was encrypted.
	None,
}

#[derive(Clone, Debug)]
pub struct CreateOptions {
	/// The container's size in bytes, headers included (rounded down to
	/// whole sectors).
	pub size: u64,
	pub encryption: &'static Encryption,
	pub hash: KeyHash,
	/// 0 for the default number of rounds.
	pub pim: u32,
	pub filesystem: Filesystem,
	/// Skip encrypting the data area first. Quicker, but the untouched space
	/// stays zeros, which shows how much of the volume was ever written.
	pub quick: bool,
}

fn random(buf: &mut [u8]) -> Result<(), Error> {
	getrandom::fill(buf).map_err(|e| Error::Io(io::Error::other(format!("no secure random numbers: {e}"))))
}

/// Make a new VeraCrypt container at `path`, which must not exist.
/// `progress` hears bytes of the data area done, of the total.
pub fn create(
	path: &Path,
	password: &[u8],
	options: &CreateOptions,
	mut progress: impl FnMut(u64, u64),
) -> Result<(), Error> {
	if password.len() > MAX_PASSWORD {
		return Err(Error::PasswordTooLong);
	}
	if options.pim > 0 && options.pim < 485 && password.len() < SHORT_PIM_MIN_PASSWORD {
		return Err(Error::Invalid(format!(
			"a PIM below 485 needs a password of at least {SHORT_PIM_MIN_PASSWORD} characters"
		)));
	}
	let size = options.size / SECTOR as u64 * SECTOR as u64;
	if size < MIN_SIZE {
		return Err(Error::Invalid(format!("a volume is at least {} MiB", MIN_SIZE >> 20)));
	}
	let file = File::options().read(true).write(true).create_new(true).open(path)?;
	let made = (|| {
		file.set_len(size)?;
		write_volume(&file, size, password, options, &mut progress)
	})();
	if made.is_err() {
		drop(file);
		let _ = std::fs::remove_file(path);
	}
	made
}

fn write_volume(
	file: &File,
	size: u64,
	password: &[u8],
	options: &CreateOptions,
	progress: &mut impl FnMut(u64, u64),
) -> Result<(), Error> {
	let data_size = size - DATA_START - BACKUP_AREA;
	let encryption = options.encryption;

	// The decrypted header: fields, then the master keys (the whole 256-byte
	// area random; the algorithm uses the start of it).
	let mut plain = Zeroizing::new([0u8; HEADER_SIZE]);
	random(&mut plain[256..])?;
	plain[64..68].copy_from_slice(b"VERA");
	plain[68..70].copy_from_slice(&5u16.to_be_bytes());
	plain[70..72].copy_from_slice(&0x010bu16.to_be_bytes());
	let keys_crc = crc32fast::hash(&plain[256..]);
	plain[72..76].copy_from_slice(&keys_crc.to_be_bytes());
	plain[100..108].copy_from_slice(&data_size.to_be_bytes());
	plain[108..116].copy_from_slice(&DATA_START.to_be_bytes());
	plain[116..124].copy_from_slice(&data_size.to_be_bytes());
	plain[128..132].copy_from_slice(&(SECTOR as u32).to_be_bytes());
	let fields_crc = crc32fast::hash(&plain[64..252]);
	plain[252..256].copy_from_slice(&fields_crc.to_be_bytes());

	// The header and its backup, each under its own salt.
	for at in [0, size - BACKUP_AREA] {
		let mut header = encrypt_header(&plain, password, options)?;
		file.write_at(at, &header[..])?;
		header.zeroize();
	}
	// Random where a hidden volume's header would be, and in the rest of the
	// header areas.
	for (from, to) in [
		(HEADER_SIZE as u64, DATA_START),
		(size - BACKUP_AREA + HEADER_SIZE as u64, size),
	] {
		let mut noise = vec![0u8; (to - from) as usize];
		random(&mut noise)?;
		file.write_at(from, &noise)?;
	}

	let cipher = SectorCipher::new(encryption, &plain[256..256 + encryption.key_size()]);
	if !options.quick {
		const CHUNK: usize = 1 << 20;
		let mut done = 0u64;
		let mut buf = vec![0u8; CHUNK];
		while done < data_size {
			let len = (data_size - done).min(CHUNK as u64) as usize;
			let chunk = &mut buf[..len];
			chunk.fill(0);
			let at = DATA_START + done;
			cipher.encrypt_sectors(chunk, at / SECTOR as u64);
			file.write_at(at, chunk)?;
			done += len as u64;
			progress(done, data_size);
		}
	}
	file.sync_data()?;

	if options.filesystem == Filesystem::Fat {
		let volume = Volume::from_parts(file, cipher, options.hash, data_size)?;
		fatfs::format_volume(&mut volume.io(), fatfs::FormatVolumeOptions::new())?;
	}
	file.sync_all()?;
	Ok(())
}

/// The header encrypted under a fresh salt: the salt, then the 448 bytes
/// as XTS data unit 0 with keys derived from the password.
fn encrypt_header(
	plain: &[u8; HEADER_SIZE],
	password: &[u8],
	options: &CreateOptions,
) -> Result<Zeroizing<[u8; HEADER_SIZE]>, Error> {
	let mut header = Zeroizing::new(*plain);
	random(&mut header[..64])?;
	let block = options.hash.block_size();
	let key_size = options.encryption.key_size();
	let stop = std::sync::atomic::AtomicBool::new(false);
	let keys = options
		.hash
		.pbkdf2_blocks(
			password,
			&header[..64],
			options.hash.iterations(options.pim),
			0,
			key_size.div_ceil(block) as u32,
			&stop,
		)
		.expect("nothing stops this derivation");
	SectorCipher::new(options.encryption, &keys[..key_size]).encrypt_unit(&mut header[64..], 0);
	Ok(header)
}
