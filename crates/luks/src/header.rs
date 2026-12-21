//! # Headers and keyslots
//!
//! LUKS1: one binary header of fixed fields and eight keyslots, from
//! cryptsetup's "LUKS On-Disk Format Specification" 1.2.3. LUKS2: two
//! copies of a binary header followed by JSON describing keyslots, digests
//! and data segments, from "LUKS2 On-Disk Format Specification" 1.1.x; the
//! valid copy with the highest sequence number counts.
//!
//! A keyslot opens with a key derived from the password (PBKDF2, or Argon2
//! in LUKS2) that decrypts the slot's key material; the anti-forensic
//! splitter's stripes merge into the volume key, which the digest confirms.

use std::collections::BTreeMap;

use base64::Engine;
use sd_veracrypt::BlockSource;
use serde::Deserialize;
use zeroize::Zeroizing;

use crate::{
	crypto::{af_merge, Hash, SectorCipher},
	Error,
};

pub(crate) const LUKS_MAGIC: &[u8; 6] = b"LUKS\xba\xbe";
const LUKS2_SECONDARY_MAGIC: &[u8; 6] = b"SKUL\xba\xbe";
const SECTOR: u64 = 512;

/// The data area of an opened volume, and how it's encrypted.
pub(crate) struct Opened {
	pub key: Zeroizing<Vec<u8>>,
	pub cipher: String,
	pub data_offset: u64,
	/// None: to the end of the device.
	pub data_size: Option<u64>,
	pub sector_size: usize,
	/// Added to sector numbers (in 512-byte units) to make IVs.
	pub iv_tweak: u64,
	pub info: Info,
}

/// What an opened volume is.
#[derive(Clone, Debug)]
pub struct Info {
	/// 1 or 2.
	pub version: u8,
	/// The data's encryption, as cryptsetup names it: `aes-xts-plain64`.
	pub cipher: String,
	pub key_bits: usize,
	/// How the password became the slot's key: `argon2id`, `pbkdf2-sha256`.
	pub kdf: String,
	pub keyslot: usize,
	pub sector_size: usize,
	pub uuid: String,
	/// LUKS2's label; empty for LUKS1.
	pub label: String,
}

fn text(field: &[u8]) -> String {
	let end = field.iter().position(|&b| b == 0).unwrap_or(field.len());
	String::from_utf8_lossy(&field[..end]).into_owned()
}

fn be32(b: &[u8]) -> u32 {
	u32::from_be_bytes(b[..4].try_into().unwrap())
}

fn be64(b: &[u8]) -> u64 {
	u64::from_be_bytes(b[..8].try_into().unwrap())
}

/// Read a keyslot's key material and decrypt it as 512-byte sectors.
fn key_material(
	source: &dyn BlockSource,
	offset: u64,
	len: usize,
	spec: &str,
	key: &[u8],
	device_len: u64,
) -> Result<Zeroizing<Vec<u8>>, Error> {
	let padded = (len as u64).div_ceil(SECTOR) * SECTOR;
	if offset.checked_add(padded).is_none_or(|end| end > device_len) {
		return Err(Error::Damaged("a keyslot lies outside the device".into()));
	}
	let mut material = Zeroizing::new(vec![0u8; padded as usize]);
	source.read_at(offset, &mut material)?;
	SectorCipher::new(spec, key)?.decrypt(&mut material, SECTOR as usize, 0, 1);
	material.truncate(len);
	Ok(material)
}

/// Open a volume with `password`, or say why not.
pub(crate) fn open(source: &dyn BlockSource, password: &[u8]) -> Result<Opened, Error> {
	let mut start = [0u8; 4096];
	let len = source.len()?;
	if len < 4096 {
		return Err(Error::NotLuks);
	}
	source.read_at(0, &mut start)?;
	if &start[..6] != LUKS_MAGIC {
		return Err(Error::NotLuks);
	}
	match u16::from_be_bytes([start[6], start[7]]) {
		1 => luks1(source, &start, password, len),
		2 => luks2(source, password, len),
		version => Err(Error::Unsupported(format!("LUKS version {version}"))),
	}
}

fn luks1(source: &dyn BlockSource, h: &[u8], password: &[u8], len: u64) -> Result<Opened, Error> {
	let cipher = format!("{}-{}", text(&h[8..40]), text(&h[40..72]));
	let hash = Hash::from_name(&text(&h[72..104]))?;
	let payload = be32(&h[104..]) as u64 * SECTOR;
	let key_bytes = be32(&h[108..]) as usize;
	let digest = &h[112..132];
	let digest_salt = &h[132..164];
	let digest_iterations = be32(&h[164..]);
	if !(16..=128).contains(&key_bytes) || payload > len {
		return Err(Error::Damaged("the header's sizes are impossible".into()));
	}
	// Fail early on an encryption we can't do, rather than as a wrong password.
	SectorCipher::new(&cipher, &vec![0u8; key_bytes])?;

	for slot in 0..8 {
		let s = &h[208 + 48 * slot..208 + 48 * (slot + 1)];
		if be32(s) != 0x00AC_71F3 {
			continue;
		}
		let iterations = be32(&s[4..]);
		let salt = &s[8..40];
		let material_offset = be32(&s[40..]) as u64 * SECTOR;
		let stripes = be32(&s[44..]) as usize;
		if stripes == 0 || stripes > 100_000 {
			return Err(Error::Damaged(format!("keyslot {slot} is damaged")));
		}
		let mut slot_key = Zeroizing::new(vec![0u8; key_bytes]);
		hash.pbkdf2(password, salt, iterations, &mut slot_key);
		let material = key_material(source, material_offset, key_bytes * stripes, &cipher, &slot_key, len)?;
		let key = af_merge(hash, &material, key_bytes, stripes);
		let mut check = [0u8; 20];
		hash.pbkdf2(&key, digest_salt, digest_iterations, &mut check);
		if check == digest {
			return Ok(Opened {
				key,
				cipher: cipher.clone(),
				data_offset: payload,
				data_size: None,
				sector_size: SECTOR as usize,
				iv_tweak: 0,
				info: Info {
					version: 1,
					cipher,
					key_bits: key_bytes * 8,
					kdf: format!("pbkdf2-{}", hash.name()),
					keyslot: slot,
					sector_size: SECTOR as usize,
					uuid: text(&h[168..208]),
					label: String::new(),
				},
			});
		}
	}
	Err(Error::WrongPassword)
}

// LUKS2's JSON metadata, the parts needed to open a volume. Numbers that
// may exceed 2^53 are strings.

#[derive(Deserialize)]
struct Metadata {
	keyslots: BTreeMap<String, Keyslot>,
	segments: BTreeMap<String, Segment>,
	digests: BTreeMap<String, Digest>,
	#[serde(default)]
	config: Config,
}

#[derive(Deserialize, Default)]
struct Config {
	#[serde(default)]
	requirements: Requirements,
}

#[derive(Deserialize, Default)]
struct Requirements {
	#[serde(default)]
	mandatory: Vec<String>,
}

#[derive(Deserialize)]
struct Keyslot {
	#[serde(rename = "type")]
	kind: String,
	key_size: usize,
	#[serde(default)]
	priority: Option<u8>,
	af: Option<Af>,
	area: Option<Area>,
	kdf: Option<Kdf>,
}

#[derive(Deserialize)]
struct Af {
	#[serde(rename = "type")]
	kind: String,
	stripes: usize,
	hash: String,
}

#[derive(Deserialize)]
struct Area {
	#[serde(rename = "type")]
	kind: String,
	offset: String,
	size: String,
	encryption: Option<String>,
	key_size: Option<usize>,
}

#[derive(Deserialize)]
struct Kdf {
	#[serde(rename = "type")]
	kind: String,
	salt: String,
	hash: Option<String>,
	iterations: Option<u32>,
	time: Option<u32>,
	memory: Option<u32>,
	cpus: Option<u32>,
}

#[derive(Deserialize)]
struct Segment {
	#[serde(rename = "type")]
	kind: String,
	offset: String,
	size: String,
	iv_tweak: Option<String>,
	encryption: Option<String>,
	sector_size: Option<usize>,
	integrity: Option<serde_json::Value>,
}

#[derive(Deserialize)]
struct Digest {
	#[serde(rename = "type")]
	kind: String,
	keyslots: Vec<String>,
	segments: Vec<String>,
	hash: Option<String>,
	iterations: Option<u32>,
	salt: String,
	digest: String,
}

fn number(value: &str, what: &str) -> Result<u64, Error> {
	value
		.parse()
		.map_err(|_| Error::Damaged(format!("the header's {what} isn't a number")))
}

fn base64(value: &str) -> Result<Vec<u8>, Error> {
	base64::engine::general_purpose::STANDARD
		.decode(value)
		.map_err(|_| Error::Damaged("the header has bad base64".into()))
}

/// The binary header and JSON at `offset` when their checksum is right:
/// (sequence number, label, uuid, JSON).
fn luks2_copy(source: &dyn BlockSource, offset: u64, len: u64) -> Option<(u64, String, String, Vec<u8>)> {
	let mut binary = [0u8; 4096];
	if offset + 4096 > len || source.read_at(offset, &mut binary).is_err() {
		return None;
	}
	let magic = if offset == 0 { LUKS_MAGIC } else { LUKS2_SECONDARY_MAGIC };
	if &binary[..6] != magic || u16::from_be_bytes([binary[6], binary[7]]) != 2 {
		return None;
	}
	let size = be64(&binary[8..]);
	if !(16_384..=4 << 20).contains(&size) || be64(&binary[256..]) != offset || offset + size > len {
		return None;
	}
	let mut whole = vec![0u8; size as usize];
	source.read_at(offset, &mut whole).ok()?;
	let hash = Hash::from_name(&text(&binary[72..104])).ok()?;
	let stored = whole[448..512].to_vec();
	whole[448..512].fill(0);
	let sum = hash.digest(&[&whole]);
	if stored[..sum.len()] != sum[..] {
		return None;
	}
	let json = whole[4096..].split(|&b| b == 0).next().unwrap_or(&[]).to_vec();
	Some((be64(&binary[16..]), text(&binary[24..72]), text(&binary[168..208]), json))
}

fn luks2(source: &dyn BlockSource, password: &[u8], len: u64) -> Result<Opened, Error> {
	// Both copies: the secondary is at one of the offsets cryptsetup uses.
	let primary = luks2_copy(source, 0, len);
	let secondary = (14..=22)
		.map(|shift| 1u64 << shift)
		.find_map(|offset| luks2_copy(source, offset, len));
	let (_, label, uuid, json) = [primary, secondary]
		.into_iter()
		.flatten()
		.max_by_key(|copy| copy.0)
		.ok_or_else(|| Error::Damaged("neither copy of the LUKS2 header is intact".into()))?;
	let metadata: Metadata = serde_json::from_slice(&json)
		.map_err(|error| Error::Damaged(format!("the LUKS2 metadata is unreadable: {error}")))?;

	if let Some(requirement) = metadata.config.requirements.mandatory.first() {
		return Err(Error::Unsupported(format!(
			"volumes that require “{requirement}” (finish it with cryptsetup on Linux first)"
		)));
	}
	if metadata.segments.len() != 1 {
		return Err(Error::Unsupported(
			"a volume in the middle of reencryption (finish it with cryptsetup on Linux first)".into(),
		));
	}
	let (segment_id, segment) = metadata.segments.iter().next().unwrap();
	if segment.kind != "crypt" {
		return Err(Error::Unsupported(format!("the data segment type {}", segment.kind)));
	}
	if segment.integrity.is_some() {
		return Err(Error::Unsupported("volumes with integrity protection (dm-integrity)".into()));
	}
	let cipher = segment.encryption.clone().unwrap_or_default();
	let sector_size = segment.sector_size.unwrap_or(512);
	if !matches!(sector_size, 512 | 1024 | 2048 | 4096) {
		return Err(Error::Damaged("the data segment's sector size is impossible".into()));
	}
	let data_offset = number(&segment.offset, "segment offset")?;
	let data_size = match segment.size.as_str() {
		"dynamic" => None,
		size => Some(number(size, "segment size")?),
	};
	if data_offset + data_size.unwrap_or(0) > len {
		return Err(Error::Damaged("the data lies outside the device".into()));
	}
	let iv_tweak = segment.iv_tweak.as_deref().map(|t| number(t, "IV tweak")).transpose()?.unwrap_or(0);

	let digest = metadata
		.digests
		.values()
		.find(|digest| digest.segments.contains(segment_id))
		.ok_or_else(|| Error::Damaged("no digest covers the data segment".into()))?;
	if digest.kind != "pbkdf2" {
		return Err(Error::Unsupported(format!("the digest type {}", digest.kind)));
	}
	let digest_hash = Hash::from_name(digest.hash.as_deref().unwrap_or("sha256"))?;
	let digest_salt = base64(&digest.salt)?;
	let digest_value = base64(&digest.digest)?;

	// Slots of high priority first; slots set to be ignored aren't tried.
	let mut slots: Vec<(&String, &Keyslot)> = metadata
		.keyslots
		.iter()
		.filter(|(id, slot)| slot.kind == "luks2" && digest.keyslots.contains(id) && slot.priority != Some(0))
		.collect();
	slots.sort_by_key(|(_, slot)| std::cmp::Reverse(slot.priority.unwrap_or(1)));
	if slots.is_empty() {
		return Err(Error::Unsupported("a volume with no password keyslot".into()));
	}

	let mut unsupported = None;
	let mut tried = false;
	for (id, slot) in slots {
		let opened = (|| {
			let (Some(af), Some(area), Some(kdf)) = (&slot.af, &slot.area, &slot.kdf) else {
				return Err(Error::Damaged(format!("keyslot {id} is incomplete")));
			};
			if af.kind != "luks1" || area.kind != "raw" {
				return Err(Error::Unsupported(format!("keyslot {id}'s format")));
			}
			let area_key_size = area.key_size.unwrap_or(slot.key_size);
			let spec = area.encryption.as_deref().unwrap_or_default();
			SectorCipher::new(spec, &vec![0u8; area_key_size])?;
			let af_hash = Hash::from_name(&af.hash)?;
			let salt = base64(&kdf.salt)?;
			let mut slot_key = Zeroizing::new(vec![0u8; area_key_size]);
			let kdf_name = match kdf.kind.as_str() {
				"pbkdf2" => {
					let hash = Hash::from_name(kdf.hash.as_deref().unwrap_or("sha256"))?;
					hash.pbkdf2(password, &salt, kdf.iterations.unwrap_or(0).max(1), &mut slot_key);
					format!("pbkdf2-{}", hash.name())
				}
				kind @ ("argon2i" | "argon2id") => {
					let algorithm = if kind == "argon2i" {
						argon2::Algorithm::Argon2i
					} else {
						argon2::Algorithm::Argon2id
					};
					let params = argon2::Params::new(
						kdf.memory.unwrap_or(0),
						kdf.time.unwrap_or(0),
						kdf.cpus.unwrap_or(1),
						Some(area_key_size),
					)
					.map_err(|error| Error::Damaged(format!("keyslot {id}'s Argon2 settings: {error}")))?;
					argon2::Argon2::new(algorithm, argon2::Version::V0x13, params)
						.hash_password_into(password, &salt, &mut slot_key)
						.map_err(|error| Error::Damaged(format!("keyslot {id}'s Argon2: {error}")))?;
					kind.to_string()
				}
				other => return Err(Error::Unsupported(format!("the key derivation {other}"))),
			};
			let stripes = af.stripes;
			let area_offset = number(&area.offset, "keyslot offset")?;
			let area_size = number(&area.size, "keyslot size")?;
			if stripes == 0 || (slot.key_size * stripes) as u64 > area_size {
				return Err(Error::Damaged(format!("keyslot {id} is damaged")));
			}
			let material = key_material(source, area_offset, slot.key_size * stripes, spec, &slot_key, len)?;
			let key = af_merge(af_hash, &material, slot.key_size, stripes);
			let mut check = vec![0u8; digest_value.len()];
			digest_hash.pbkdf2(&key, &digest_salt, digest.iterations.unwrap_or(1), &mut check);
			Ok((check == digest_value).then_some((key, kdf_name)))
		})();
		match opened {
			Ok(Some((key, kdf))) => {
				SectorCipher::new(&cipher, &key)?;
				return Ok(Opened {
					info: Info {
						version: 2,
						cipher: cipher.clone(),
						key_bits: key.len() * 8,
						kdf,
						keyslot: id.parse().unwrap_or(0),
						sector_size,
						uuid,
						label,
					},
					key,
					cipher,
					data_offset,
					data_size,
					sector_size,
					iv_tweak,
				});
			}
			Ok(None) => tried = true,
			// A slot we can't open shouldn't hide another that we can.
			Err(error @ (Error::Unsupported(_) | Error::Damaged(_))) => unsupported = Some(error),
			Err(error) => return Err(error),
		}
	}
	match unsupported {
		Some(error) if !tried => Err(error),
		_ => Err(Error::WrongPassword),
	}
}
