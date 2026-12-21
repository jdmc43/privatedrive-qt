//! # Ciphers, modes and hashes
//!
//! What a LUKS header names: a cipher spec such as `aes-xts-plain64`
//! (cipher, mode, IV generator) and hashes such as `sha256`. Each sector is
//! encrypted on its own, as Linux's dm-crypt does it: in XTS the IV is the
//! tweak; in CBC it's the first block's chaining value.

use cipher::{BlockDecrypt, BlockEncrypt, KeyInit};
use digest::Digest;
use zeroize::Zeroizing;

use crate::Error;

/// A 128-bit block cipher with its key set.
pub(crate) trait Block128: Send + Sync {
	fn encrypt(&self, block: &mut [u8; 16]);
	fn decrypt(&self, block: &mut [u8; 16]);
}

struct Keyed<C>(C);

impl<C: BlockEncrypt + BlockDecrypt + Send + Sync> Block128 for Keyed<C> {
	fn encrypt(&self, block: &mut [u8; 16]) {
		self.0.encrypt_block(cipher::Block::<C>::from_mut_slice(block));
	}

	fn decrypt(&self, block: &mut [u8; 16]) {
		self.0.decrypt_block(cipher::Block::<C>::from_mut_slice(block));
	}
}

fn keyed<C: KeyInit + BlockEncrypt + BlockDecrypt + Send + Sync + 'static>(
	key: &[u8],
) -> Option<Box<dyn Block128>> {
	C::new_from_slice(key).ok().map(|c| Box::new(Keyed(c)) as Box<dyn Block128>)
}

/// A block cipher by its Linux name, keyed with 128, 192 or 256 bits.
fn block_cipher(name: &str, key: &[u8]) -> Result<Box<dyn Block128>, Error> {
	let cipher = match (name, key.len()) {
		("aes", 16) => keyed::<aes::Aes128>(key),
		("aes", 24) => keyed::<aes::Aes192>(key),
		("aes", 32) => keyed::<aes::Aes256>(key),
		("serpent", 16 | 24 | 32) => keyed::<serpent::Serpent>(key),
		("twofish", 16 | 24 | 32) => keyed::<twofish::Twofish>(key),
		_ => None,
	};
	cipher.ok_or_else(|| Error::Unsupported(format!("the cipher {name} with a {}-bit key", key.len() * 8)))
}

/// A hash LUKS uses for key derivation, the anti-forensic splitter and
/// digests.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Hash {
	Sha1,
	Sha224,
	Sha256,
	Sha384,
	Sha512,
	Whirlpool,
}

impl Hash {
	pub fn from_name(name: &str) -> Result<Self, Error> {
		Ok(match name.to_ascii_lowercase().as_str() {
			"sha1" => Self::Sha1,
			"sha224" => Self::Sha224,
			"sha256" => Self::Sha256,
			"sha384" => Self::Sha384,
			"sha512" => Self::Sha512,
			"whirlpool" => Self::Whirlpool,
			_ => return Err(Error::Unsupported(format!("the hash {name}"))),
		})
	}

	pub fn name(self) -> &'static str {
		match self {
			Self::Sha1 => "sha1",
			Self::Sha224 => "sha224",
			Self::Sha256 => "sha256",
			Self::Sha384 => "sha384",
			Self::Sha512 => "sha512",
			Self::Whirlpool => "whirlpool",
		}
	}

	fn size(self) -> usize {
		match self {
			Self::Sha1 => 20,
			Self::Sha224 => 28,
			Self::Sha256 => 32,
			Self::Sha384 => 48,
			Self::Sha512 | Self::Whirlpool => 64,
		}
	}

	/// The hash of `parts` joined.
	pub(crate) fn digest(self, parts: &[&[u8]]) -> Zeroizing<Vec<u8>> {
		fn run<D: Digest>(parts: &[&[u8]]) -> Zeroizing<Vec<u8>> {
			let mut hasher = D::new();
			for part in parts {
				hasher.update(part);
			}
			Zeroizing::new(hasher.finalize().to_vec())
		}
		match self {
			Self::Sha1 => run::<sha1::Sha1>(parts),
			Self::Sha224 => run::<sha2::Sha224>(parts),
			Self::Sha256 => run::<sha2::Sha256>(parts),
			Self::Sha384 => run::<sha2::Sha384>(parts),
			Self::Sha512 => run::<sha2::Sha512>(parts),
			Self::Whirlpool => run::<whirlpool::Whirlpool>(parts),
		}
	}

	/// PBKDF2 with HMAC of this hash, filling `out`.
	pub(crate) fn pbkdf2(self, password: &[u8], salt: &[u8], rounds: u32, out: &mut [u8]) {
		use pbkdf2::pbkdf2_hmac;
		match self {
			Self::Sha1 => pbkdf2_hmac::<sha1::Sha1>(password, salt, rounds, out),
			Self::Sha224 => pbkdf2_hmac::<sha2::Sha224>(password, salt, rounds, out),
			Self::Sha256 => pbkdf2_hmac::<sha2::Sha256>(password, salt, rounds, out),
			Self::Sha384 => pbkdf2_hmac::<sha2::Sha384>(password, salt, rounds, out),
			Self::Sha512 => pbkdf2_hmac::<sha2::Sha512>(password, salt, rounds, out),
			Self::Whirlpool => pbkdf2_hmac::<whirlpool::Whirlpool>(password, salt, rounds, out),
		}
	}
}

/// Merge the stripes of a key split by LUKS's anti-forensic splitter: each
/// stripe but the last is XORed in and the result diffused with the hash;
/// the last is XORed in at the end.
pub(crate) fn af_merge(hash: Hash, material: &[u8], key_size: usize, stripes: usize) -> Zeroizing<Vec<u8>> {
	let mut key = Zeroizing::new(vec![0u8; key_size]);
	for stripe in material.chunks_exact(key_size).take(stripes - 1) {
		xor(&mut key, stripe);
		diffuse(hash, &mut key);
	}
	xor(&mut key, &material[(stripes - 1) * key_size..stripes * key_size]);
	key
}

/// Each hash-sized piece replaced by the hash of its index (big-endian)
/// and itself, cut to its length.
fn diffuse(hash: Hash, buf: &mut [u8]) {
	for (index, piece) in buf.chunks_mut(hash.size()).enumerate() {
		let hashed = hash.digest(&[&(index as u32).to_be_bytes(), piece]);
		let len = piece.len();
		piece.copy_from_slice(&hashed[..len]);
	}
}

fn xor(into: &mut [u8], from: &[u8]) {
	for (a, b) in into.iter_mut().zip(from) {
		*a ^= b;
	}
}

/// How a sector's number becomes its IV.
enum Iv {
	/// The low 32 bits, little-endian.
	Plain,
	/// All 64 bits, little-endian.
	Plain64,
	/// All 64 bits, big-endian, at the end of the IV.
	Plain64Be,
	/// The 64-bit number encrypted with a key that's the hash of the
	/// volume key.
	Essiv(Box<dyn Block128>),
	Null,
}

impl Iv {
	fn for_sector(&self, sector: u64) -> [u8; 16] {
		let mut iv = [0u8; 16];
		match self {
			Self::Plain => iv[..4].copy_from_slice(&(sector as u32).to_le_bytes()),
			Self::Plain64 => iv[..8].copy_from_slice(&sector.to_le_bytes()),
			Self::Plain64Be => iv[8..].copy_from_slice(&sector.to_be_bytes()),
			Self::Essiv(cipher) => {
				iv[..8].copy_from_slice(&sector.to_le_bytes());
				cipher.encrypt(&mut iv);
			}
			Self::Null => {}
		}
		iv
	}
}

enum Mode {
	Xts { data: Box<dyn Block128>, tweak: Box<dyn Block128> },
	Cbc(Box<dyn Block128>),
}

/// A cipher spec keyed: encrypts and decrypts whole sectors by number.
pub(crate) struct SectorCipher {
	mode: Mode,
	iv: Iv,
}

impl SectorCipher {
	/// From a spec such as `aes-xts-plain64` or `aes-cbc-essiv:sha256`.
	pub(crate) fn new(spec: &str, key: &[u8]) -> Result<Self, Error> {
		let unsupported = || Error::Unsupported(format!("the encryption {spec}"));
		let mut parts = spec.splitn(3, '-');
		let (cipher, mode, iv) = match (parts.next(), parts.next(), parts.next()) {
			(Some(cipher), Some(mode), Some(iv)) => (cipher, mode, iv),
			_ => return Err(unsupported()),
		};
		let (mode, iv) = match mode {
			"xts" => {
				if key.len() % 2 != 0 {
					return Err(unsupported());
				}
				let (data, tweak) = key.split_at(key.len() / 2);
				let mode = Mode::Xts {
					data: block_cipher(cipher, data)?,
					tweak: block_cipher(cipher, tweak)?,
				};
				(mode, iv)
			}
			"cbc" => (Mode::Cbc(block_cipher(cipher, key)?), iv),
			_ => return Err(unsupported()),
		};
		let iv = match iv.split_once(':') {
			None if iv == "plain" => Iv::Plain,
			None if iv == "plain64" => Iv::Plain64,
			None if iv == "plain64be" => Iv::Plain64Be,
			None if iv == "null" => Iv::Null,
			// ESSIV only with CBC: with XTS, newer kernels hash a different key.
			Some(("essiv", hash)) if matches!(mode, Mode::Cbc(_)) => {
				let salt = Hash::from_name(hash)?.digest(&[key]);
				Iv::Essiv(block_cipher(cipher, &salt)?)
			}
			_ => return Err(unsupported()),
		};
		Ok(Self { mode, iv })
	}

	/// Encrypt `buf`, whole units of `unit` bytes; the first has IV number
	/// `first`, each next one `step` more.
	pub(crate) fn encrypt(&self, buf: &mut [u8], unit: usize, first: u64, step: u64) {
		for (index, sector) in buf.chunks_exact_mut(unit).enumerate() {
			let mut iv = self.iv.for_sector(first + index as u64 * step);
			match &self.mode {
				Mode::Xts { data, tweak } => {
					tweak.encrypt(&mut iv);
					for block in blocks(sector) {
						xor(block, &iv);
						data.encrypt(block);
						xor(block, &iv);
						times_x(&mut iv);
					}
				}
				Mode::Cbc(cipher) => {
					for block in blocks(sector) {
						xor(block, &iv);
						cipher.encrypt(block);
						iv = *block;
					}
				}
			}
		}
	}

	pub(crate) fn decrypt(&self, buf: &mut [u8], unit: usize, first: u64, step: u64) {
		for (index, sector) in buf.chunks_exact_mut(unit).enumerate() {
			let mut iv = self.iv.for_sector(first + index as u64 * step);
			match &self.mode {
				Mode::Xts { data, tweak } => {
					tweak.encrypt(&mut iv);
					for block in blocks(sector) {
						xor(block, &iv);
						data.decrypt(block);
						xor(block, &iv);
						times_x(&mut iv);
					}
				}
				Mode::Cbc(cipher) => {
					for block in blocks(sector) {
						let next = *block;
						cipher.decrypt(block);
						xor(block, &iv);
						iv = next;
					}
				}
			}
		}
	}
}

fn blocks(sector: &mut [u8]) -> impl Iterator<Item = &mut [u8; 16]> {
	sector
		.chunks_exact_mut(16)
		.map(|block| <&mut [u8; 16]>::try_from(block).expect("16-byte block"))
}

/// Multiply an XTS tweak by x in GF(2^128), little-endian.
fn times_x(tweak: &mut [u8; 16]) {
	let mut carry = 0;
	for byte in tweak.iter_mut() {
		let next = *byte >> 7;
		*byte = (*byte << 1) | carry;
		carry = next;
	}
	tweak[0] ^= 0x87 * carry;
}

#[cfg(test)]
mod tests {
	use super::*;

	/// IEEE 1619 XTS-AES-128 vector 4 (sector 0, from its 512-byte data).
	#[test]
	fn xts_matches_ieee_1619() {
		let key: Vec<u8> = [
			"27182818284590452353602874713526",
			"31415926535897932384626433832795",
		]
		.iter()
		.flat_map(|h| hex(h))
		.collect();
		let cipher = SectorCipher::new("aes-xts-plain64", &key).unwrap();
		let mut data: Vec<u8> = (0..512).map(|i| i as u8).collect();
		cipher.encrypt(&mut data, 512, 0, 1);
		assert_eq!(&data[..16], &hex("27a7479befa1d476489f308cd4cfa6e2")[..]);
		cipher.decrypt(&mut data, 512, 0, 1);
		assert!(data.iter().enumerate().all(|(i, b)| *b == i as u8));
	}

	/// The splitter's inverse: four stripes of a 20-byte key merge to it.
	#[test]
	fn af_merge_inverts_a_split() {
		let key = [7u8; 20];
		let stripes = 4;
		let random: Vec<u8> = (0..20 * (stripes - 1)).map(|i| (i * 31 + 5) as u8).collect();
		let mut material = random.clone();
		let mut d = vec![0u8; 20];
		for stripe in random.chunks_exact(20) {
			xor(&mut d, stripe);
			diffuse(Hash::Sha256, &mut d);
		}
		xor(&mut d, &key);
		material.extend_from_slice(&d);
		assert_eq!(&af_merge(Hash::Sha256, &material, 20, stripes)[..], &key);
	}

	fn hex(s: &str) -> Vec<u8> {
		(0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
	}
}
