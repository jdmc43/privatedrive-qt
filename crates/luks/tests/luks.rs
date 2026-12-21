//! LUKS volumes made by Linux's cryptsetup (tests/vectors/make-luks.sh),
//! opened and read here; and volumes written here that cryptsetup opens
//! and checks (tests/linux-check.sh, with Docker).

use std::{
	fs::File,
	io,
	path::{Path, PathBuf},
	process::Command,
	sync::Arc,
};

use sd_luks::{Error, Volume};
use sha2::Digest;

const PASSWORD: &[u8] = b"correct horse battery staple violet";

fn vectors() -> PathBuf {
	Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/vectors")
}

/// A compressed test vector, decompressed into a temporary file.
fn unpack(name: &str) -> tempfile::NamedTempFile {
	let mut out = tempfile::NamedTempFile::new().unwrap();
	let mut reader = xz2::read::XzDecoder::new(File::open(vectors().join(name)).unwrap());
	io::copy(&mut reader, &mut out).unwrap();
	out
}

fn open(path: &Path, password: &[u8], read_only: bool) -> Result<Volume<File>, Error> {
	let file = File::options().read(true).write(!read_only).open(path).unwrap();
	Volume::open(file, password, read_only)
}

/// A volume as a device for the filesystems in sd-diskfs.
struct Device(Volume<File>);

impl sd_diskfs::Device for Device {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		self.0.read_at(offset, buf).map_err(io::Error::other)
	}

	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		self.0.write_at(offset, data).map_err(io::Error::other)
	}

	fn len(&self) -> u64 {
		self.0.len()
	}

	fn is_writable(&self) -> bool {
		!self.0.is_read_only()
	}

	fn flush(&self) -> io::Result<()> {
		self.0.flush().map_err(io::Error::other)
	}
}

fn filesystem(volume: Volume<File>) -> Arc<dyn sd_diskfs::Filesystem> {
	sd_diskfs::open(Arc::new(Device(volume))).unwrap()
}

fn read_file(fs: &dyn sd_diskfs::Filesystem, path: &str) -> Vec<u8> {
	let size = fs.stat(path).unwrap().size as usize;
	let mut data = vec![0u8; size];
	assert_eq!(fs.read(path, 0, &mut data).unwrap(), size);
	data
}

fn seq(to: u32) -> Vec<u8> {
	(1..=to).map(|n| format!("{n}\n")).collect::<String>().into_bytes()
}

#[test]
fn linux_made_luks1_volumes_read() {
	for (name, cipher, key_bits, kdf) in [
		("luks1-aes-xts-plain64-sha256", "aes-xts-plain64", 256, "pbkdf2-sha256"),
		("luks1-aes-cbc-essiv-sha1", "aes-cbc-essiv:sha256", 128, "pbkdf2-sha1"),
		("luks1-serpent-cbc-plain64-sha512", "serpent-cbc-plain64", 256, "pbkdf2-sha512"),
		("luks1-twofish-xts-plain-sha1", "twofish-xts-plain", 256, "pbkdf2-sha1"),
	] {
		let file = unpack(&format!("{name}.img.xz"));
		let volume = open(file.path(), PASSWORD, true).unwrap();
		let info = volume.info();
		assert_eq!((info.version, info.cipher.as_str(), info.key_bits, info.kdf.as_str()), (1, cipher, key_bits, kdf));
		let fs = filesystem(volume);
		assert_eq!(read_file(&*fs, "/hello.txt"), b"hello from Linux\n", "{name}");
		assert_eq!(read_file(&*fs, "/Ünïcødé.txt"), b"unicode name\n", "{name}");
		assert_eq!(read_file(&*fs, "/big.txt"), seq(3000), "{name}");
		assert!(matches!(open(file.path(), b"correct horse battery staple violeT", true), Err(Error::WrongPassword)));
	}
}

#[test]
fn linux_made_luks2_volumes_read() {
	for (name, cipher, sector, kind) in [
		("luks2-argon2id-aes-xts-4k-ext4.img.xz", "aes-xts-plain64", 4096, sd_diskfs::Kind::Ext4),
		("luks2-pbkdf2-serpent-xts-512-vfat.img.xz", "serpent-xts-plain64", 512, sd_diskfs::Kind::Fat),
	] {
		let file = unpack(name);
		let volume = open(file.path(), PASSWORD, true).unwrap();
		assert_eq!((volume.info().cipher.as_str(), volume.info().sector_size), (cipher, sector));
		let fs = filesystem(volume);
		assert_eq!(fs.kind(), kind);
		assert_eq!(read_file(&*fs, "/hello.txt"), b"hello from Linux\n");
		assert_eq!(read_file(&*fs, "/docs/nested/deep.txt"), b"deep inside\n");
		assert_eq!(read_file(&*fs, "/Ünïcødé.txt"), b"unicode name\n");
		// Many sectors in, where the IV numbering shows.
		assert_eq!(read_file(&*fs, "/big.txt"), seq(20000), "{name}");
	}

	let file = unpack("luks2-argon2id-aes-xts-4k-ext4.img.xz");
	let volume = open(file.path(), PASSWORD, true).unwrap();
	assert_eq!((volume.info().kdf.as_str(), volume.info().keyslot), ("argon2id", 0));
	assert_eq!(volume.info().label, "PrivateDriveTest");
	let second = open(file.path(), b"second password for slot one", true).unwrap();
	assert_eq!((second.info().kdf.as_str(), second.info().keyslot), ("pbkdf2-sha256", 1));
	assert_eq!(second.volume_key(), volume.volume_key());
	assert!(matches!(open(file.path(), b"wrong", true), Err(Error::WrongPassword)));
}

#[test]
fn writes_are_read_back_and_read_only_refuses() {
	let file = unpack("luks2-argon2id-aes-xts-4k-ext4.img.xz");
	let big: Vec<u8> = (0..700_001u32).map(|i| (i * 7 % 253) as u8).collect();
	{
		let fs = filesystem(open(file.path(), PASSWORD, false).unwrap());
		fs.mkdir("/written").unwrap();
		fs.create("/written/big.bin").unwrap();
		fs.write("/written/big.bin", 0, &big).unwrap();
		// Unaligned, across sector boundaries.
		fs.write("/hello.txt", 5, b", rewritten").unwrap();
		fs.flush().unwrap();
	}
	let fs = filesystem(open(file.path(), PASSWORD, true).unwrap());
	assert_eq!(read_file(&*fs, "/written/big.bin"), big);
	assert_eq!(read_file(&*fs, "/hello.txt"), b"hello, rewritten\n");
	assert_eq!(read_file(&*fs, "/big.txt"), seq(20000));
	assert!(fs.create("/nope").is_err());
	let volume = open(file.path(), PASSWORD, true).unwrap();
	assert!(matches!(volume.write_at(0, b"x"), Err(Error::ReadOnly)));
	assert!(matches!(volume.read_at(volume.len() - 1, &mut [0u8; 2]), Err(Error::OutOfBounds)));
}

/// Thousands of writes and reads at random offsets and lengths, crossing
/// sector boundaries, checked against a plain copy of the decrypted data;
/// reopened and compared whole. The copy's SHA-256, for dm-crypt to match.
fn random_writes(path: &Path) -> String {
	let volume = open(path, PASSWORD, false).unwrap();
	let len = volume.len() as usize;
	let mut model = vec![0u8; len];
	volume.read_at(0, &mut model).unwrap();
	let mut seed = 0x2545_F491_4F6C_DD1Du64 ^ len as u64;
	let mut next = |limit: usize| {
		seed ^= seed << 13;
		seed ^= seed >> 7;
		seed ^= seed << 17;
		(seed % limit as u64) as usize
	};
	for round in 0..4000usize {
		let offset = next(len);
		let size = (1 + next(if round % 10 == 0 { 70_000 } else { 9000 })).min(len - offset);
		if round % 3 == 2 {
			let mut buf = vec![0u8; size];
			volume.read_at(offset as u64, &mut buf).unwrap();
			assert!(buf == model[offset..offset + size], "read at {offset}+{size}, round {round}");
		} else {
			let data: Vec<u8> = (0..size).map(|i| (i ^ offset ^ round) as u8).collect();
			volume.write_at(offset as u64, &data).unwrap();
			model[offset..offset + size].copy_from_slice(&data);
		}
	}
	volume.flush().unwrap();
	drop(volume);
	let volume = open(path, PASSWORD, true).unwrap();
	let mut whole = vec![0u8; len];
	volume.read_at(0, &mut whole).unwrap();
	assert!(whole == model, "reopened");
	sha256(&model)
}

fn docker_ready() -> bool {
	Command::new("docker").arg("info").output().is_ok_and(|out| out.status.success())
}

fn linux(mode: &str, folder: &Path) -> String {
	let script = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/linux-check.sh");
	let out = Command::new("sh").arg(script).arg(mode).arg(folder).output().unwrap();
	assert!(out.status.success(), "linux-check {mode}: {}", String::from_utf8_lossy(&out.stderr));
	String::from_utf8(out.stdout).unwrap()
}

fn sha256(data: &[u8]) -> String {
	sha2::Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect()
}

/// Volumes made by cryptsetup on Linux (LUKS1 and LUKS2; 512, 2048 and
/// 4096-byte sectors; AES, Serpent and Twofish; XTS, CBC-ESSIV and
/// CBC-plain64; ext4 with its journal, FAT, and no filesystem), written
/// here, then opened by cryptsetup again: each filesystem checks clean and
/// holds exactly what was written, and after thousands of random writes
/// the raw ones decrypt to exactly the bytes expected. Needs Docker; run
/// with `--ignored`.
#[test]
#[ignore = "needs Docker with privileged containers"]
fn linux_reads_what_privatedrive_writes() {
	assert!(docker_ready(), "Docker isn't running");
	let dir = tempfile::Builder::new().prefix("luks-check").tempdir_in(env!("CARGO_TARGET_TMPDIR")).unwrap();
	linux("make", dir.path());

	let big: Vec<u8> = (0..1_234_567u32).map(|i| (i.wrapping_mul(2_654_435_761) >> 13) as u8).collect();
	let mut names = Vec::new();
	let mut raw = Vec::new();
	for entry in std::fs::read_dir(dir.path()).unwrap() {
		let path = entry.unwrap().path();
		let name = path.file_name().unwrap().to_string_lossy().into_owned();
		if name.ends_with("-raw.img") {
			raw.push((name, random_writes(&path)));
			continue;
		}
		let fs = filesystem(open(&path, PASSWORD, false).unwrap());
		fs.mkdir("/written").unwrap();
		fs.create("/written/from-privatedrive.txt").unwrap();
		fs.write("/written/from-privatedrive.txt", 0, b"written by PrivateDrive\n").unwrap();
		fs.create("/written/big.bin").unwrap();
		for (i, piece) in big.chunks(100_000).enumerate() {
			fs.write("/written/big.bin", (i * 100_000) as u64, piece).unwrap();
		}
		fs.rename("/hello.txt", "/hello-renamed.txt", false).unwrap();
		fs.remove_file("/docs/nested/deep.txt").unwrap();
		fs.write("/big.txt", seq(20000).len() as u64, b"20001\n").unwrap();
		fs.flush().unwrap();
		names.push(path.file_name().unwrap().to_string_lossy().into_owned());
	}
	assert_eq!((names.len(), raw.len()), (4, 3));

	let report = linux("check", dir.path());
	for (name, hash) in &raw {
		assert!(report.contains(&format!("{name} raw {hash}")), "{name}: dm-crypt reads other bytes\n{report}");
	}
	for name in &names {
		assert!(report.contains(&format!("{name} fsck clean")), "{name}:\n{report}");
		let files: Vec<(&str, &str)> = report
			.lines()
			.filter_map(|line| line.strip_prefix(&format!("{name} ")))
			.filter_map(|line| line.split_once(' '))
			.filter(|(hash, _)| hash.len() == 64)
			.map(|(hash, path)| (path, hash))
			.collect();
		let mut expected = vec![
			("./big.txt", sha256(&seq(20001))),
			("./hello-renamed.txt", sha256(b"hello from Linux\n")),
			("./written/big.bin", sha256(&big)),
			("./written/from-privatedrive.txt", sha256(b"written by PrivateDrive\n")),
		];
		expected.sort();
		let mut files: Vec<(&str, String)> = files.into_iter().map(|(p, h)| (p, h.to_string())).collect();
		files.sort();
		assert_eq!(files, expected, "{name}:\n{report}");
	}
}
