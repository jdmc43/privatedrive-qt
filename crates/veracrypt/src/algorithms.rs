//! # The ciphers and hashes VeraCrypt uses
//!
//! Five 128-bit block ciphers keyed with 256 bits, alone or in cascades of
//! two or three, and five hashes for deriving keys from a password with
//! PBKDF2-HMAC. Every one comes from RustCrypto; this module only puts them
//! behind one interface and lists them the way VeraCrypt does.

use std::sync::atomic::{AtomicBool, Ordering};

use cipher::{BlockDecrypt, BlockEncrypt, KeyInit};
use digest::{Mac, OutputSizeUser};
use zeroize::Zeroizing;

/// A 128-bit block cipher with its key set.
pub(crate) trait Block128: Send + Sync {
	fn encrypt(&self, block: &mut [u8; 16]);
	fn decrypt(&self, block: &mut [u8; 16]);
}

struct Keyed<C>(C);

impl<C> Block128 for Keyed<C>
where
	C: BlockEncrypt + BlockDecrypt + Send + Sync,
{
	fn encrypt(&self, block: &mut [u8; 16]) {
		let mut working = cipher::Block::<C>::default();
		working.copy_from_slice(block);
		self.0.encrypt_block(&mut working);
		block.copy_from_slice(&working);
	}

	fn decrypt(&self, block: &mut [u8; 16]) {
		let mut working = cipher::Block::<C>::default();
		working.copy_from_slice(block);
		self.0.decrypt_block(&mut working);
		block.copy_from_slice(&working);
	}
}

/// One block cipher.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Cipher {
	Aes,
	Serpent,
	Twofish,
	Camellia,
	Kuznyechik,
}

impl Cipher {
	pub fn name(self) -> &'static str {
		match self {
			Cipher::Aes => "AES",
			Cipher::Serpent => "Serpent",
			Cipher::Twofish => "Twofish",
			Cipher::Camellia => "Camellia",
			Cipher::Kuznyechik => "Kuznyechik",
		}
	}

	/// The cipher with a 256-bit key.
	pub(crate) fn keyed(self, key: &[u8]) -> Box<dyn Block128> {
		const KEY: &str = "every VeraCrypt cipher takes a 256-bit key";
		match self {
			Cipher::Aes => Box::new(Keyed(aes::Aes256::new_from_slice(key).expect(KEY))),
			Cipher::Serpent => Box::new(Keyed(serpent::Serpent::new_from_slice(key).expect(KEY))),
			Cipher::Twofish => Box::new(Keyed(twofish::Twofish::new_from_slice(key).expect(KEY))),
			Cipher::Camellia => Box::new(Keyed(camellia::Camellia256::new_from_slice(key).expect(KEY))),
			Cipher::Kuznyechik => {
				Box::new(Keyed(kuznyechik::Kuznyechik::new_from_slice(key).expect(KEY)))
			}
		}
	}
}

/// An encryption algorithm as VeraCrypt offers it: one cipher or a
/// cascade. `AES(Twofish(Serpent))` encrypts with Serpent, then Twofish,
/// then AES, each in XTS mode with its own keys; `ciphers` lists them as
/// the name does, outermost first.
#[derive(Debug, PartialEq, Eq, Hash)]
pub struct Encryption {
	pub name: &'static str,
	pub ciphers: &'static [Cipher],
}

impl Encryption {
	/// Bytes of key material: a primary and a secondary (tweak) key of 32
	/// bytes for each cipher.
	pub fn key_size(&self) -> usize {
		self.ciphers.len() * 64
	}
}

use Cipher::*;

/// Every encryption algorithm VeraCrypt 1.26 offers, in its order.
pub static ENCRYPTIONS: [Encryption; 15] = [
	Encryption { name: "AES", ciphers: &[Aes] },
	Encryption { name: "Serpent", ciphers: &[Serpent] },
	Encryption { name: "Twofish", ciphers: &[Twofish] },
	Encryption { name: "Camellia", ciphers: &[Camellia] },
	Encryption { name: "Kuznyechik", ciphers: &[Kuznyechik] },
	Encryption { name: "AES(Twofish)", ciphers: &[Aes, Twofish] },
	Encryption { name: "AES(Twofish(Serpent))", ciphers: &[Aes, Twofish, Serpent] },
	Encryption { name: "Camellia(Kuznyechik)", ciphers: &[Camellia, Kuznyechik] },
	Encryption { name: "Camellia(Serpent)", ciphers: &[Camellia, Serpent] },
	Encryption { name: "Kuznyechik(AES)", ciphers: &[Kuznyechik, Aes] },
	Encryption {
		name: "Kuznyechik(Serpent(Camellia))",
		ciphers: &[Kuznyechik, Serpent, Camellia],
	},
	Encryption { name: "Kuznyechik(Twofish)", ciphers: &[Kuznyechik, Twofish] },
	Encryption { name: "Serpent(AES)", ciphers: &[Serpent, Aes] },
	Encryption { name: "Serpent(Twofish(AES))", ciphers: &[Serpent, Twofish, Aes] },
	Encryption { name: "Twofish(Serpent)", ciphers: &[Twofish, Serpent] },
];

/// The encryption algorithm with this name, as VeraCrypt writes it.
pub fn encryption(name: &str) -> Option<&'static Encryption> {
	ENCRYPTIONS.iter().find(|e| e.name.eq_ignore_ascii_case(name))
}

/// A hash for deriving keys from a password (PBKDF2's PRF is its HMAC).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum KeyHash {
	Sha512,
	Sha256,
	Blake2s,
	Whirlpool,
	Streebog,
}

/// Every hash VeraCrypt 1.26 offers, in its order.
pub const KEY_HASHES: [KeyHash; 5] = [
	KeyHash::Sha512,
	KeyHash::Sha256,
	KeyHash::Blake2s,
	KeyHash::Whirlpool,
	KeyHash::Streebog,
];

impl KeyHash {
	pub fn name(self) -> &'static str {
		match self {
			KeyHash::Sha512 => "SHA-512",
			KeyHash::Sha256 => "SHA-256",
			KeyHash::Blake2s => "BLAKE2s-256",
			KeyHash::Whirlpool => "Whirlpool",
			KeyHash::Streebog => "Streebog",
		}
	}

	pub fn from_name(name: &str) -> Option<Self> {
		KEY_HASHES.into_iter().find(|h| h.name().eq_ignore_ascii_case(name))
	}

	/// PBKDF2 rounds for a volume that isn't a system drive: 500,000 with
	/// no PIM, otherwise 15,000 + PIM × 1,000.
	pub fn iterations(self, pim: u32) -> u32 {
		if pim == 0 {
			500_000
		} else {
			15_000 + pim.saturating_mul(1_000)
		}
	}

	/// Bytes in one PBKDF2 block: the hash's output size.
	pub(crate) fn block_size(self) -> usize {
		match self {
			KeyHash::Sha512 | KeyHash::Whirlpool | KeyHash::Streebog => 64,
			KeyHash::Sha256 | KeyHash::Blake2s => 32,
		}
	}

	/// PBKDF2 blocks `first..first + count` (numbered from 0).
	pub(crate) fn pbkdf2_blocks(
		self,
		password: &[u8],
		salt: &[u8],
		iterations: u32,
		first: u32,
		count: u32,
		stop: &AtomicBool,
	) -> Option<Zeroizing<Vec<u8>>> {
		type H<D> = hmac::SimpleHmac<D>;
		match self {
			KeyHash::Sha512 => pbkdf2::<hmac::Hmac<sha2::Sha512>>(password, salt, iterations, first, count, stop),
			KeyHash::Sha256 => pbkdf2::<hmac::Hmac<sha2::Sha256>>(password, salt, iterations, first, count, stop),
			KeyHash::Blake2s => pbkdf2::<H<blake2::Blake2s256>>(password, salt, iterations, first, count, stop),
			KeyHash::Whirlpool => pbkdf2::<H<whirlpool::Whirlpool>>(password, salt, iterations, first, count, stop),
			KeyHash::Streebog => pbkdf2::<H<streebog::Streebog512>>(password, salt, iterations, first, count, stop),
		}
	}
}

/// PBKDF2 (RFC 8018), block by block, so a caller can derive only the key
/// bytes it needs and add more later. Gives up, answering None, once `stop`
/// is set: another hash found the key.
fn pbkdf2<M>(
	password: &[u8],
	salt: &[u8],
	iterations: u32,
	first: u32,
	count: u32,
	stop: &AtomicBool,
) -> Option<Zeroizing<Vec<u8>>>
where
	M: Mac + digest::KeyInit + Clone,
{
	let block = <M as OutputSizeUser>::output_size();
	let keyed = <M as digest::KeyInit>::new_from_slice(password).expect("HMAC takes a key of any length");
	let mut out = Zeroizing::new(Vec::with_capacity(block * count as usize));
	for index in first..first + count {
		let mut mac = keyed.clone();
		mac.update(salt);
		mac.update(&(index + 1).to_be_bytes());
		let mut u = Zeroizing::new(mac.finalize().into_bytes().to_vec());
		let mut t = u.clone();
		for round in 1..iterations {
			if round % 4096 == 0 && stop.load(Ordering::Relaxed) {
				return None;
			}
			let mut mac = keyed.clone();
			mac.update(&u);
			u.copy_from_slice(&mac.finalize().into_bytes());
			for (acc, byte) in t.iter_mut().zip(u.iter()) {
				*acc ^= byte;
			}
		}
		out.extend_from_slice(&t);
	}
	Some(out)
}

#[cfg(test)]
mod tests {
	use super::*;

	/// Our block-by-block PBKDF2 against the pbkdf2 crate, for every hash,
	/// including a derivation started at a later block.
	#[test]
	fn pbkdf2_matches_the_reference_for_every_hash() {
		let stop = AtomicBool::new(false);
		let (password, salt, rounds) = (b"pass word".as_slice(), [7u8; 64], 1000);
		for hash in KEY_HASHES {
			let size = hash.block_size();
			let mut expected = vec![0u8; size * 3];
			match hash {
				KeyHash::Sha512 => pbkdf2::pbkdf2_hmac::<sha2::Sha512>(password, &salt, rounds, &mut expected),
				KeyHash::Sha256 => pbkdf2::pbkdf2_hmac::<sha2::Sha256>(password, &salt, rounds, &mut expected),
				KeyHash::Blake2s => pbkdf2::pbkdf2::<hmac::SimpleHmac<blake2::Blake2s256>>(password, &salt, rounds, &mut expected).unwrap(),
				KeyHash::Whirlpool => pbkdf2::pbkdf2::<hmac::SimpleHmac<whirlpool::Whirlpool>>(password, &salt, rounds, &mut expected).unwrap(),
				KeyHash::Streebog => pbkdf2::pbkdf2::<hmac::SimpleHmac<streebog::Streebog512>>(password, &salt, rounds, &mut expected).unwrap(),
			}
			let whole = hash.pbkdf2_blocks(password, &salt, rounds, 0, 3, &stop).unwrap();
			assert_eq!(&whole[..], &expected[..], "{}", hash.name());
			let tail = hash.pbkdf2_blocks(password, &salt, rounds, 1, 2, &stop).unwrap();
			assert_eq!(&tail[..], &expected[size..], "{} from block 1", hash.name());
		}
	}

	#[test]
	fn every_cipher_round_trips() {
		for cipher in [Aes, Serpent, Twofish, Camellia, Kuznyechik] {
			let keyed = cipher.keyed(&[0x42; 32]);
			let mut block = *b"sixteen bytes!!!";
			keyed.encrypt(&mut block);
			assert_ne!(&block, b"sixteen bytes!!!", "{}", cipher.name());
			keyed.decrypt(&mut block);
			assert_eq!(&block, b"sixteen bytes!!!", "{}", cipher.name());
		}
	}
}
