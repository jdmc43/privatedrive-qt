//! Containers made by VeraCrypt itself, opened here: every encryption
//! algorithm with every hash, PIMs, detection of the hash, wrong passwords
//! and hidden volumes. Needs the `veracrypt` command (VeraCrypt installed;
//! or VERACRYPT=/path/to/veracrypt); skipped without it.

use std::{
	path::{Path, PathBuf},
	process::Command,
};

use sd_veracrypt::{create as create_volume, CreateOptions, Error, Filesystem, KeyHash, OpenOptions, Volume, ENCRYPTIONS, KEY_HASHES};

/// At least 20 characters: VeraCrypt requires that for a PIM below 485.
const PASSWORD: &str = "correct horse battery staple violet";

fn veracrypt() -> Option<PathBuf> {
	let candidates = [
		std::env::var_os("VERACRYPT").map(PathBuf::from),
		Some(PathBuf::from("/usr/local/bin/veracrypt")),
		Some(PathBuf::from("/usr/bin/veracrypt")),
		Some(PathBuf::from(
			"/Applications/VeraCrypt.app/Contents/MacOS/VeraCrypt",
		)),
	];
	candidates.into_iter().flatten().find(|path| path.is_file())
}

/// A FAT container made by VeraCrypt, with nothing mounted.
fn create(
	veracrypt: &Path,
	path: &Path,
	encryption: &str,
	hash: &str,
	password: &str,
	pim: u32,
	volume_type: &str,
) {
	let output = Command::new(veracrypt)
		.args(["--text", "--create"])
		.arg(path)
		.arg("--size=1M")
		.arg(format!("--volume-type={volume_type}"))
		.arg(format!("--encryption={encryption}"))
		.arg(format!("--hash={hash}"))
		.arg("--filesystem=FAT")
		.arg(format!("--password={password}"))
		.arg(format!("--pim={pim}"))
		.args(["--keyfiles=", "--random-source=/dev/urandom", "--non-interactive"])
		.output()
		.expect("running veracrypt");
	assert!(
		output.status.success() && path.is_file(),
		"veracrypt --create {encryption} {hash}: {}",
		String::from_utf8_lossy(&output.stderr)
	);
}

/// The decrypted volume holds a FAT filesystem that a FAT library reads.
fn assert_fat(volume: &Volume<std::fs::File>, what: &str) {
	let mut boot = [0u8; 512];
	volume.read_at(0, &mut boot).unwrap();
	assert_eq!(&boot[510..], &[0x55, 0xaa], "{what}: no boot sector signature");
	let fs = fatfs::FileSystem::new(volume.io(), fatfs::FsOptions::new())
		.unwrap_or_else(|e| panic!("{what}: not a FAT filesystem: {e}"));
	assert_eq!(fs.root_dir().iter().count(), 0, "{what}: a new volume is empty");
}

fn open(path: &Path, password: &str, pim: u32, hash: Option<KeyHash>) -> Result<Volume<std::fs::File>, Error> {
	let file = std::fs::File::open(path).unwrap();
	Volume::open(
		file,
		password.as_bytes(),
		&OpenOptions {
			pim,
			hash,
			read_only: true,
		},
	)
}

/// Containers made here open here, hold FAT, and keep what's written.
#[test]
fn containers_made_here_open_here() {
	use std::io::{Read, Write};
	let dir = tempfile::tempdir().unwrap();
	for (encryption, hash) in [("AES", KeyHash::Sha512), ("Kuznyechik(Serpent(Camellia))", KeyHash::Streebog), ("Twofish(Serpent)", KeyHash::Blake2s)] {
		let path = dir.path().join(format!("{encryption}.hc"));
		let options = CreateOptions {
			size: 3 * 1024 * 1024,
			encryption: sd_veracrypt::encryption(encryption).unwrap(),
			hash,
			pim: 1,
			filesystem: Filesystem::Fat,
			quick: false,
		};
		let mut last = (0, 0);
		create_volume(&path, PASSWORD.as_bytes(), &options, |done, total| last = (done, total)).unwrap();
		assert_eq!(last.0, last.1, "{encryption}: progress reached the end");
		assert_eq!(std::fs::metadata(&path).unwrap().len(), 3 * 1024 * 1024);
		let file = std::fs::OpenOptions::new().read(true).write(true).open(&path).unwrap();
		let volume = Volume::open(file, PASSWORD.as_bytes(), &OpenOptions { pim: 1, hash: None, read_only: false }).unwrap();
		assert_eq!((volume.encryption_name(), volume.hash()), (encryption, hash));
		assert_fat_rw(&volume, encryption);
	}
	// It doesn't overwrite.
	let options = CreateOptions { size: 2 << 20, encryption: &ENCRYPTIONS[0], hash: KeyHash::Sha512, pim: 1, filesystem: Filesystem::Fat, quick: true };
	assert!(create_volume(&dir.path().join("AES.hc"), PASSWORD.as_bytes(), &options, |_, _| {}).is_err());

	fn assert_fat_rw(volume: &Volume<std::fs::File>, what: &str) {
		let fs = fatfs::FileSystem::new(volume.io(), fatfs::FsOptions::new()).unwrap();
		fs.root_dir().create_file("note.txt").unwrap().write_all(b"kept").unwrap();
		let mut text = String::new();
		fs.root_dir().open_file("note.txt").unwrap().read_to_string(&mut text).unwrap();
		assert_eq!(text, "kept", "{what}");
	}
}

#[test]
fn every_encryption_with_every_hash_opens() {
	let Some(veracrypt) = veracrypt() else {
		eprintln!("skipped: VeraCrypt isn't installed");
		return;
	};
	let dir = tempfile::tempdir().unwrap();
	let mut opened = 0;
	for encryption in &ENCRYPTIONS {
		for hash in KEY_HASHES {
			// VeraCrypt names cascades with dashes on its command line.
			let vc_name = encryption.name.replace(['(', ')'], " ").split_whitespace().collect::<Vec<_>>().join("-");
			let path = dir.path().join(format!("{vc_name}-{}.hc", hash.name()));
			create(&veracrypt, &path, &vc_name, hash.name(), PASSWORD, 1, "normal");
			let what = format!("{} with {}", encryption.name, hash.name());
			let volume = open(&path, PASSWORD, 1, Some(hash)).unwrap_or_else(|e| panic!("{what}: {e}"));
			assert_eq!(volume.encryption_name(), encryption.name, "{what}");
			assert!(!volume.is_hidden());
			assert_fat(&volume, &what);
			opened += 1;
		}
	}
	assert_eq!(opened, 75);
}

#[test]
fn the_default_rounds_detection_and_wrong_passwords() {
	let Some(veracrypt) = veracrypt() else {
		eprintln!("skipped: VeraCrypt isn't installed");
		return;
	};
	let dir = tempfile::tempdir().unwrap();
	let path = dir.path().join("default.hc");
	create(&veracrypt, &path, "AES", "SHA-512", PASSWORD, 0, "normal");
	// No hash given: all five are tried.
	let volume = open(&path, PASSWORD, 0, None).unwrap();
	assert_eq!((volume.encryption_name(), volume.hash()), ("AES", KeyHash::Sha512));
	assert_fat(&volume, "AES with SHA-512, 500,000 rounds");

	let path = dir.path().join("cascade.hc");
	create(&veracrypt, &path, "Serpent-Twofish-AES", "Whirlpool", PASSWORD, 7, "normal");
	let volume = open(&path, PASSWORD, 7, None).unwrap();
	assert_eq!((volume.encryption_name(), volume.hash()), ("Serpent(Twofish(AES))", KeyHash::Whirlpool));

	assert!(matches!(open(&path, "not the password at all, no", 7, None), Err(Error::WrongPassword)));
	assert!(matches!(open(&path, PASSWORD, 8, None), Err(Error::WrongPassword)), "a wrong PIM");
}

#[test]
fn a_hidden_volume_opens_with_its_own_password() {
	let Some(veracrypt) = veracrypt() else {
		eprintln!("skipped: VeraCrypt isn't installed");
		return;
	};
	let dir = tempfile::tempdir().unwrap();
	let path = dir.path().join("outer.hc");
	let hidden_password = "a different and also long hidden password";
	create(&veracrypt, &path, "AES", "SHA-512", PASSWORD, 1, "normal");
	// VeraCrypt puts a hidden volume inside an existing outer one.
	let output = Command::new(&veracrypt)
		.args(["--text", "--create"])
		.arg(&path)
		.args(["--size=300K", "--volume-type=hidden", "--encryption=Twofish", "--hash=SHA-256", "--filesystem=FAT"])
		.arg(format!("--password={hidden_password}"))
		.args(["--pim=1", "--keyfiles=", "--random-source=/dev/urandom", "--non-interactive"])
		.output()
		.unwrap();
	assert!(output.status.success(), "hidden volume: {}", String::from_utf8_lossy(&output.stderr));

	let outer = open(&path, PASSWORD, 1, None).unwrap();
	assert!(!outer.is_hidden());
	let hidden = open(&path, hidden_password, 1, None).unwrap();
	assert!(hidden.is_hidden());
	assert_eq!(hidden.encryption_name(), "Twofish");
	assert_fat(&hidden, "the hidden volume");
	assert!(hidden.len() < outer.len());
}

/// Files written here, read back by VeraCrypt itself, and the reverse, on
/// FAT12 (a 4 MB volume) and FAT16 (40 MB). On macOS, fsck_msdos checks
/// what was written first. It attaches and mounts the test containers with
/// VeraCrypt (visible to the system for the moment), so it runs only when
/// asked: `cargo test -p sd-veracrypt -- --ignored`.
#[test]
#[ignore]
fn files_written_here_read_back_in_veracrypt() {
	let Some(veracrypt) = veracrypt() else {
		eprintln!("skipped: VeraCrypt isn't installed");
		return;
	};
	for size in ["4M", "40M"] {
		write_and_read_back(&veracrypt, size);
	}
}

fn write_and_read_back(veracrypt: &Path, size: &str) {
	use std::io::{Read, Write};

	let dir = tempfile::tempdir().unwrap();
	let path = dir.path().join("written.hc");
	let output = Command::new(veracrypt)
		.args(["--text", "--create"])
		.arg(&path)
		.arg(format!("--size={size}"))
		.args(["--volume-type=normal", "--encryption=Serpent-AES", "--hash=SHA-256", "--filesystem=FAT"])
		.arg(format!("--password={PASSWORD}"))
		.args(["--pim=1", "--keyfiles=", "--random-source=/dev/urandom", "--non-interactive"])
		.output()
		.unwrap();
	assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));

	// Pseudo-random bytes, so a misplaced sector can't go unnoticed.
	let mut state = 0x9e3779b97f4a7c15u64;
	let big: Vec<u8> = (0..300_000)
		.map(|_| {
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			state as u8
		})
		.collect();
	{
		let file = std::fs::OpenOptions::new().read(true).write(true).open(&path).unwrap();
		let volume = Volume::open(file, PASSWORD.as_bytes(), &OpenOptions { pim: 1, hash: None, read_only: false }).unwrap();
		let fs = fatfs::FileSystem::new(volume.io(), fatfs::FsOptions::new()).unwrap();
		{
			let root = fs.root_dir();
			let docs = root.create_dir("docs").unwrap();
			docs.create_file("hello.txt").unwrap().write_all(b"written by PrivateDrive\n").unwrap();
			let mut file = root.create_file("big.bin").unwrap();
			// Odd-sized writes, so sectors are written in part.
			for chunk in big.chunks(4099) {
				file.write_all(chunk).unwrap();
			}
		}
		fs.unmount().unwrap();
	}

	let run = |args: &[&str]| {
		let output = Command::new(veracrypt)
			.args(["--text"])
			.args(args)
			.arg(format!("--password={PASSWORD}"))
			.args(["--pim=1", "--keyfiles=", "--protect-hidden=no", "--non-interactive"])
			.output()
			.unwrap();
		assert!(output.status.success(), "{args:?}: {}", String::from_utf8_lossy(&output.stderr));
	};
	let unmount = || {
		let output = Command::new(veracrypt).args(["--text", "--unmount"]).arg(&path).output().unwrap();
		assert!(output.status.success(), "unmount: {}", String::from_utf8_lossy(&output.stderr));
	};

	// macOS's own FAT checker on what was written.
	if cfg!(target_os = "macos") {
		run(&["--mount", path.to_str().unwrap(), "--filesystem=none"]);
		let list = Command::new(veracrypt).args(["--text", "--list"]).output().unwrap();
		let device = String::from_utf8_lossy(&list.stdout)
			.lines()
			.find(|line| line.contains(path.to_str().unwrap()))
			.and_then(|line| line.split_whitespace().nth(2))
			.map(str::to_string);
		let check = device.map(|device| Command::new("fsck_msdos").arg("-n").arg(device).output().unwrap());
		unmount();
		let check = check.expect("VeraCrypt lists the attached volume");
		let report = String::from_utf8_lossy(&check.stdout).into_owned() + &String::from_utf8_lossy(&check.stderr);
		assert!(!report.contains("Correct?") && !report.contains("Warning: Item"), "{size}: fsck_msdos: {report}");
	}

	let mount = dir.path().join("mnt");
	std::fs::create_dir(&mount).unwrap();
	run(&["--mount", path.to_str().unwrap(), mount.to_str().unwrap()]);
	let hello = std::fs::read_to_string(mount.join("docs/hello.txt"));
	let read_big = std::fs::read(mount.join("big.bin"));
	// And VeraCrypt writes a file for us to read.
	let wrote = std::fs::write(mount.join("from-veracrypt.txt"), b"written by VeraCrypt\n");
	unmount();
	assert_eq!(hello.unwrap(), "written by PrivateDrive\n", "{size}");
	assert!(read_big.unwrap() == big, "{size}: VeraCrypt read the big file differently");
	wrote.unwrap();

	let file = std::fs::File::open(&path).unwrap();
	let volume = Volume::open(file, PASSWORD.as_bytes(), &OpenOptions { pim: 1, hash: None, read_only: true }).unwrap();
	let fs = fatfs::FileSystem::new(volume.io(), fatfs::FsOptions::new()).unwrap();
	let mut text = String::new();
	fs.root_dir().open_file("from-veracrypt.txt").unwrap().read_to_string(&mut text).unwrap();
	assert_eq!(text, "written by VeraCrypt\n", "{size}");
	let mut again = Vec::new();
	fs.root_dir().open_file("big.bin").unwrap().read_to_end(&mut again).unwrap();
	assert!(again == big, "{size}");
}

/// Containers made here, opened by VeraCrypt: every encryption algorithm,
/// the hashes in turn, and the default rounds once. VeraCrypt mounts each
/// and reads a file written here; on macOS fsck_msdos checks the filesystem
/// made here. Mounts, so it runs only when asked.
#[test]
#[ignore]
fn veracrypt_opens_containers_made_here() {
	use std::io::Write;

	let Some(veracrypt) = veracrypt() else {
		eprintln!("skipped: VeraCrypt isn't installed");
		return;
	};
	let dir = tempfile::tempdir().unwrap();
	let mut cases: Vec<(usize, KeyHash, u32)> = (0..ENCRYPTIONS.len()).map(|i| (i, KEY_HASHES[i % 5], 1)).collect();
	cases.push((0, KeyHash::Sha512, 0));
	for (index, hash, pim) in cases {
		let encryption = &ENCRYPTIONS[index];
		let what = format!("{} with {} (PIM {pim})", encryption.name, hash.name());
		let path = dir.path().join(format!("made-{index}-{pim}.hc"));
		let options = CreateOptions { size: 2 << 20, encryption, hash, pim, filesystem: Filesystem::Fat, quick: false };
		create_volume(&path, PASSWORD.as_bytes(), &options, |_, _| {}).unwrap();
		{
			let file = std::fs::OpenOptions::new().read(true).write(true).open(&path).unwrap();
			let volume = Volume::open(file, PASSWORD.as_bytes(), &OpenOptions { pim, hash: Some(hash), read_only: false }).unwrap();
			let fs = fatfs::FileSystem::new(volume.io(), fatfs::FsOptions::new()).unwrap();
			fs.root_dir().create_dir("docs").unwrap().create_file("made.txt").unwrap().write_all(what.as_bytes()).unwrap();
			fs.unmount().unwrap();
		}
		let veracrypt_args = |extra: &[&str]| {
			let mut command = Command::new(&veracrypt);
			command.args(["--text"]).args(extra).arg(format!("--password={PASSWORD}"))
				.arg(format!("--pim={pim}")).args(["--keyfiles=", "--protect-hidden=no", "--non-interactive"]);
			let output = command.output().unwrap();
			assert!(output.status.success(), "{what}: veracrypt {extra:?}: {}", String::from_utf8_lossy(&output.stderr));
		};
		let unmount = || {
			let output = Command::new(&veracrypt).args(["--text", "--unmount"]).arg(&path).output().unwrap();
			assert!(output.status.success(), "{what}: unmount");
		};
		if cfg!(target_os = "macos") {
			veracrypt_args(&["--mount", path.to_str().unwrap(), "--filesystem=none"]);
			let list = Command::new(&veracrypt).args(["--text", "--list"]).output().unwrap();
			let device = String::from_utf8_lossy(&list.stdout).lines().find(|l| l.contains(path.to_str().unwrap())).and_then(|l| l.split_whitespace().nth(2)).map(str::to_string);
			let check = device.map(|device| Command::new("fsck_msdos").arg("-n").arg(device).output().unwrap());
			unmount();
			let check = check.expect("VeraCrypt lists the attached volume");
			let report = String::from_utf8_lossy(&check.stdout).into_owned() + &String::from_utf8_lossy(&check.stderr);
			assert!(!report.contains("Correct?") && !report.contains("Warning: Item"), "{what}: fsck_msdos: {report}");
		}
		let mount = dir.path().join(format!("mnt-{index}-{pim}"));
		std::fs::create_dir(&mount).unwrap();
		veracrypt_args(&["--mount", path.to_str().unwrap(), mount.to_str().unwrap()]);
		let read = std::fs::read_to_string(mount.join("docs/made.txt"));
		unmount();
		assert_eq!(read.unwrap_or_else(|e| panic!("{what}: {e}")), what);
	}
}
