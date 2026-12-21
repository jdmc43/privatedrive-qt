//! # Volume headers
//!
//! A header is 512 bytes: a 64-byte random salt in the clear, then 448
//! bytes encrypted as XTS data unit 0 with keys derived from the password
//! (PBKDF2 over the salt). Decrypted, it starts with `VERA` and holds two
//! CRC-32 checksums, the volume's master keys and where its data is.
//! Integers are big-endian.
//!
//! Nothing in a header says which hash or encryption algorithm it uses, so
//! opening tries them all, as VeraCrypt does: the hashes in parallel, and
//! for each, the single ciphers first (they need the least key material),
//! then the cascades of two and of three.

use std::sync::atomic::{AtomicBool, Ordering};

use zeroize::{Zeroize, Zeroizing};

use crate::{
	algorithms::{KeyHash, ENCRYPTIONS},
	xts::SectorCipher,
};

pub const HEADER_SIZE: usize = 512;
const SALT_SIZE: usize = 64;
const MAGIC: &[u8; 4] = b"VERA";
/// The longest password VeraCrypt takes, in bytes.
pub const MAX_PASSWORD: usize = 128;

/// What a decrypted header says about its volume.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Header {
	pub format_version: u16,
	/// The oldest VeraCrypt that opens it, e.g. 0x010b for 1.11.
	pub min_program_version: u16,
	/// For an outer volume holding a hidden one, its size; otherwise 0.
	pub hidden_volume_size: u64,
	pub volume_size: u64,
	/// Where the encrypted data starts in the file, in bytes.
	pub data_start: u64,
	pub data_size: u64,
	pub flags: u32,
	pub sector_size: u32,
}

/// A header opened by a password.
pub(crate) struct Unlocked {
	pub header: Header,
	pub hash: KeyHash,
	/// The volume's data cipher, keyed with its master keys.
	pub cipher: SectorCipher,
	/// Which of the headers tried opened.
	pub which: usize,
}

/// Try each header (512 raw bytes each, e.g. the normal and the hidden
/// volume's) with the password, every hash in `hashes` and every encryption
/// algorithm. All the derivations run at once; the first success stops the
/// rest.
pub(crate) fn unlock(
	headers: &[[u8; HEADER_SIZE]],
	password: &[u8],
	pim: u32,
	hashes: &[KeyHash],
) -> Option<Unlocked> {
	let stop = AtomicBool::new(false);
	let stop = &stop;
	std::thread::scope(|scope| {
		let attempts: Vec<_> = headers
			.iter()
			.enumerate()
			.flat_map(|(which, raw)| {
				hashes.iter().map(move |&hash| (which, raw, hash))
			})
			.map(|(which, raw, hash)| {
				scope.spawn(move || try_hash(raw, password, pim, hash, stop).map(|mut found| {
					found.which = which;
					found
				}))
			})
			.collect();
		let mut found = None;
		for attempt in attempts {
			if let Some(unlocked) = attempt.join().expect("a key derivation panicked") {
				found.get_or_insert(unlocked);
			}
		}
		found
	})
}

fn try_hash(
	raw: &[u8; HEADER_SIZE],
	password: &[u8],
	pim: u32,
	hash: KeyHash,
	stop: &AtomicBool,
) -> Option<Unlocked> {
	let salt = &raw[..SALT_SIZE];
	let iterations = hash.iterations(pim);
	let block = hash.block_size();
	let mut keys = Zeroizing::new(Vec::with_capacity(3 * 64 + block));
	for count in 1..=3 {
		let needed = count * 64;
		if keys.len() < needed {
			let first = (keys.len() / block) as u32;
			let more = (needed - keys.len()).div_ceil(block) as u32;
			let blocks = hash.pbkdf2_blocks(password, salt, iterations, first, more, stop)?;
			keys.extend_from_slice(&blocks);
		}
		for encryption in ENCRYPTIONS.iter().filter(|e| e.ciphers.len() == count) {
			if stop.load(Ordering::Relaxed) {
				return None;
			}
			let header_cipher = SectorCipher::new(encryption, &keys[..encryption.key_size()]);
			let mut plain = *raw;
			header_cipher.decrypt_unit(&mut plain[SALT_SIZE..], 0);
			if let Some(header) = parse(&plain) {
				stop.store(true, Ordering::Relaxed);
				let master = &plain[256..256 + encryption.key_size()];
				let cipher = SectorCipher::new(encryption, master);
				plain.zeroize();
				return Some(Unlocked {
					header,
					hash,
					cipher,
					which: 0,
				});
			}
			plain.zeroize();
		}
	}
	None
}

/// The header in a decrypted one, if its magic and both checksums are right.
fn parse(plain: &[u8; HEADER_SIZE]) -> Option<Header> {
	if &plain[64..68] != MAGIC {
		return None;
	}
	let be16 = |at: usize| u16::from_be_bytes(plain[at..at + 2].try_into().unwrap());
	let be32 = |at: usize| u32::from_be_bytes(plain[at..at + 4].try_into().unwrap());
	let be64 = |at: usize| u64::from_be_bytes(plain[at..at + 8].try_into().unwrap());
	if crc32fast::hash(&plain[256..512]) != be32(72) || crc32fast::hash(&plain[64..252]) != be32(252) {
		return None;
	}
	let sector_size = match be32(128) {
		// Headers before format version 5 have no sector size: 512.
		0 => 512,
		size => size,
	};
	Some(Header {
		format_version: be16(68),
		min_program_version: be16(70),
		hidden_volume_size: be64(92),
		volume_size: be64(100),
		data_start: be64(108),
		data_size: be64(116),
		flags: be32(124),
		sector_size,
	})
}

