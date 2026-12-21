//! # XTS
//!
//! The disk-encryption mode of IEEE 1619 that VeraCrypt uses for every
//! cipher. A data unit (a 512-byte sector, or the 448 encrypted bytes of a
//! header) is encrypted on its own: its number, encrypted with the second
//! key, is the tweak; each 16-byte block is XORed with the tweak, encrypted
//! with the first key and XORed again, and the tweak is multiplied by x in
//! GF(2^128) for the next block. Units are always whole blocks here, so
//! there's no ciphertext stealing.

use crate::algorithms::{Block128, Cipher, Encryption};

/// One cipher in XTS mode, with its data key and tweak key.
pub(crate) struct Xts {
	data: Box<dyn Block128>,
	tweak: Box<dyn Block128>,
}

impl Xts {
	pub(crate) fn new(cipher: Cipher, data_key: &[u8], tweak_key: &[u8]) -> Self {
		Self {
			data: cipher.keyed(data_key),
			tweak: cipher.keyed(tweak_key),
		}
	}

	fn start(&self, unit: u64) -> [u8; 16] {
		let mut tweak = [0u8; 16];
		tweak[..8].copy_from_slice(&unit.to_le_bytes());
		self.tweak.encrypt(&mut tweak);
		tweak
	}

	pub(crate) fn encrypt(&self, buf: &mut [u8], unit: u64) {
		let mut tweak = self.start(unit);
		for block in buf.chunks_exact_mut(16) {
			let block: &mut [u8; 16] = block.try_into().expect("16-byte chunk");
			xor(block, &tweak);
			self.data.encrypt(block);
			xor(block, &tweak);
			times_x(&mut tweak);
		}
	}

	pub(crate) fn decrypt(&self, buf: &mut [u8], unit: u64) {
		let mut tweak = self.start(unit);
		for block in buf.chunks_exact_mut(16) {
			let block: &mut [u8; 16] = block.try_into().expect("16-byte chunk");
			xor(block, &tweak);
			self.data.decrypt(block);
			xor(block, &tweak);
			times_x(&mut tweak);
		}
	}
}

fn xor(block: &mut [u8; 16], tweak: &[u8; 16]) {
	for (byte, t) in block.iter_mut().zip(tweak) {
		*byte ^= t;
	}
}

/// The tweak times x in GF(2^128), little-endian, modulo x^128 + x^7 + x^2
/// + x + 1.
fn times_x(tweak: &mut [u8; 16]) {
	let carry = tweak[15] >> 7;
	for i in (1..16).rev() {
		tweak[i] = (tweak[i] << 1) | (tweak[i - 1] >> 7);
	}
	tweak[0] = (tweak[0] << 1) ^ (0x87 * carry);
}

/// An encryption algorithm keyed: its ciphers in XTS mode, applied in turn.
pub struct SectorCipher {
	pub encryption: &'static Encryption,
	layers: Vec<Xts>,
}

impl SectorCipher {
	/// Keys as VeraCrypt lays them out: the primary keys of every cipher in
	/// the order they encrypt, innermost first (for `AES(Twofish)`, Twofish's
	/// then AES's), then their secondary (tweak) keys in the same order.
	pub(crate) fn new(encryption: &'static Encryption, keys: &[u8]) -> Self {
		let count = encryption.ciphers.len();
		let layers = encryption
			.ciphers
			.iter()
			.enumerate()
			.map(|(outer, cipher)| {
				let i = count - 1 - outer;
				let primary = &keys[i * 32..(i + 1) * 32];
				let secondary = &keys[(count + i) * 32..(count + i + 1) * 32];
				Xts::new(*cipher, primary, secondary)
			})
			.collect();
		Self { encryption, layers }
	}

	/// Encrypt one data unit: the innermost cipher first.
	pub fn encrypt_unit(&self, buf: &mut [u8], unit: u64) {
		for layer in self.layers.iter().rev() {
			layer.encrypt(buf, unit);
		}
	}

	pub fn decrypt_unit(&self, buf: &mut [u8], unit: u64) {
		for layer in &self.layers {
			layer.decrypt(buf, unit);
		}
	}

	/// Encrypt consecutive 512-byte sectors, the first being `first_unit`.
	pub fn encrypt_sectors(&self, buf: &mut [u8], first_unit: u64) {
		for (i, sector) in buf.chunks_exact_mut(crate::SECTOR).enumerate() {
			self.encrypt_unit(sector, first_unit + i as u64);
		}
	}

	pub fn decrypt_sectors(&self, buf: &mut [u8], first_unit: u64) {
		for (i, sector) in buf.chunks_exact_mut(crate::SECTOR).enumerate() {
			self.decrypt_unit(sector, first_unit + i as u64);
		}
	}
}

#[cfg(test)]
mod tests {
	use super::*;

	fn hex(text: &str) -> Vec<u8> {
		(0..text.len())
			.step_by(2)
			.map(|i| u8::from_str_radix(&text[i..i + 2], 16).unwrap())
			.collect()
	}

	/// NIST's XTS-AES-256 vectors, both directions, for units of whole
	/// blocks (the key is the data key, then the tweak key).
	#[test]
	fn matches_nist_xts_aes256_vectors() {
		let vectors = include_str!("../tests/vectors/xts-aes256.txt");
		let mut checked = 0;
		for line in vectors.lines().filter(|l| !l.starts_with('#') && !l.trim().is_empty()) {
			let [_, key, unit, plain, cipher] = line.split_whitespace().collect::<Vec<_>>()[..] else {
				panic!("malformed vector: {line}");
			};
			let key = hex(key);
			let unit: u64 = unit.parse().unwrap();
			let xts = Xts::new(Cipher::Aes, &key[..32], &key[32..]);
			let mut buf = hex(plain);
			xts.encrypt(&mut buf, unit);
			assert_eq!(buf, hex(cipher), "encrypting {line}");
			xts.decrypt(&mut buf, unit);
			assert_eq!(buf, hex(plain), "decrypting {line}");
			checked += 1;
		}
		assert_eq!(checked, 600);
	}

	#[test]
	fn a_cascade_round_trips_and_differs_by_unit() {
		let encryption = crate::algorithms::encryption("Serpent(Twofish(AES))").unwrap();
		let keys: Vec<u8> = (0..encryption.key_size()).map(|i| i as u8).collect();
		let cipher = SectorCipher::new(encryption, &keys);
		let plain = [0x5au8; crate::SECTOR];
		let (mut a, mut b) = (plain, plain);
		cipher.encrypt_unit(&mut a, 7);
		cipher.encrypt_unit(&mut b, 8);
		assert_ne!(a, b);
		cipher.decrypt_unit(&mut a, 7);
		assert_eq!(a, plain);
	}
}
