//! The same workload through the common interface on FAT and on ext4, each
//! checked against a model, reopened and checked again, then judged by the
//! platform's checker: fsck_msdos (macOS) for FAT, e2fsck for ext4 (needs
//! e2fsprogs: mkfs.ext4 and e2fsck on PATH, in /opt/homebrew/opt/e2fsprogs,
//! or E2FSPROGS=dir; skipped without it).

use std::{collections::BTreeMap, io, path::{Path, PathBuf}, process::Command, sync::Arc};

use sd_diskfs::{open, FileDevice, Filesystem, Kind};

fn pseudo(n: usize, seed: u64) -> Vec<u8> {
	let mut s = seed | 1;
	(0..n).map(|_| { s ^= s << 13; s ^= s >> 7; s ^= s << 17; s as u8 }).collect()
}

fn mount(path: &Path) -> Arc<dyn Filesystem> {
	open(Arc::new(FileDevice::open(path, true).unwrap())).unwrap()
}

fn check(fs: &dyn Filesystem, model: &BTreeMap<String, Vec<u8>>, what: &str) {
	for (path, want) in model {
		let entry = fs.stat(path).unwrap_or_else(|e| panic!("{what}: stat {path}: {e}"));
		assert_eq!(entry.size, want.len() as u64, "{what}: size of {path}");
		let mut got = vec![0u8; want.len()];
		assert_eq!(fs.read(path, 0, &mut got).unwrap(), want.len(), "{what}: read {path}");
		assert!(&got == want, "{what}: contents of {path}");
	}
}

/// Every operation, recorded in the model as it should come out.
fn workload(fs: &dyn Filesystem) -> BTreeMap<String, Vec<u8>> {
	let mut model = BTreeMap::new();
	fs.mkdir("/docs").unwrap();
	assert_eq!(fs.mkdir("/docs").unwrap_err().kind(), io::ErrorKind::AlreadyExists);
	fs.create("/docs/hello.txt").unwrap();
	assert_eq!(fs.create("/docs/hello.txt").unwrap_err().kind(), io::ErrorKind::AlreadyExists);
	fs.write("/docs/hello.txt", 0, b"hello from PrivateDrive\n").unwrap();
	model.insert("/docs/hello.txt".to_string(), b"hello from PrivateDrive\n".to_vec());

	let mut big = pseudo(700_000, 7);
	fs.create("/big.bin").unwrap();
	for (i, chunk) in big.chunks(40_961).enumerate() {
		fs.write("/big.bin", (i * 40_961) as u64, chunk).unwrap();
	}
	let patch = pseudo(30_001, 9);
	fs.write("/big.bin", 200_003, &patch).unwrap();
	big[200_003..230_004].copy_from_slice(&patch);
	model.insert("/big.bin".to_string(), big);

	// Past the end: a gap of zeros.
	fs.create("/gap.bin").unwrap();
	fs.write("/gap.bin", 5_000, b"after a gap").unwrap();
	let mut gap = vec![0u8; 5_000];
	gap.extend_from_slice(b"after a gap");
	model.insert("/gap.bin".to_string(), gap);

	fs.create("/trunc.bin").unwrap();
	let t = pseudo(90_000, 3);
	fs.write("/trunc.bin", 0, &t).unwrap();
	fs.truncate("/trunc.bin", 12_345).unwrap();
	model.insert("/trunc.bin".to_string(), t[..12_345].to_vec());

	fs.mkdir("/many").unwrap();
	for i in 0..150 {
		let p = format!("/many/a-file-with-a-longer-name-{i:03}.txt");
		fs.create(&p).unwrap();
		fs.write(&p, 0, p.as_bytes()).unwrap();
		if i % 3 == 0 {
			fs.remove_file(&p).unwrap();
		} else {
			model.insert(p.clone(), p.into_bytes());
		}
	}
	assert_eq!(fs.list("/many").unwrap().len(), 100);

	fs.rename("/docs/hello.txt", "/docs/renamed.txt", false).unwrap();
	let v = model.remove("/docs/hello.txt").unwrap();
	model.insert("/docs/renamed.txt".to_string(), v);
	// Over an existing file only when asked.
	assert!(fs.rename("/gap.bin", "/trunc.bin", false).is_err());
	fs.rename("/gap.bin", "/trunc.bin", true).unwrap();
	let v = model.remove("/gap.bin").unwrap();
	model.insert("/trunc.bin".to_string(), v);

	fs.mkdir("/gone").unwrap();
	fs.create("/gone/x").unwrap();
	assert!(fs.remove_dir("/gone").is_err(), "not empty");
	fs.remove_file("/gone/x").unwrap();
	fs.remove_dir("/gone").unwrap();
	assert_eq!(fs.stat("/gone").unwrap_err().kind(), io::ErrorKind::NotFound);
	fs.flush().unwrap();
	model
}

/// The workload, checked, closed, reopened and checked again; then closed
/// and returned still referenced, so the checker that follows sees what
/// close left, not what dropping the last reference would.
fn run(path: &Path, kind: Kind) -> Arc<dyn Filesystem> {
	let fs = mount(path);
	assert_eq!(fs.kind(), kind);
	let model = workload(fs.as_ref());
	check(fs.as_ref(), &model, kind.name());
	fs.close().unwrap();
	drop(fs);
	let fs = mount(path);
	check(fs.as_ref(), &model, &format!("{} reopened", kind.name()));
	let root: Vec<String> = fs.list("/").unwrap().into_iter().map(|e| e.name).collect();
	for name in ["big.bin", "docs", "many", "trunc.bin"] {
		assert!(root.iter().any(|n| n == name), "{}: {name} in {root:?}", kind.name());
	}
	fs.write("/after-reopen.txt", 0, b"x").ok();
	fs.create("/after-reopen.txt").ok();
	fs.close().unwrap();
	// Closed means closed: nothing reads or writes any more.
	assert!(fs.list("/").is_err() && fs.create("/late.txt").is_err() && fs.mkdir("/late").is_err());
	fs.close().unwrap();
	// Read only, files are read straight from where they are: the same.
	let straight = open(Arc::new(FileDevice::open(path, false).unwrap())).unwrap();
	check(straight.as_ref(), &model, &format!("{} read only", kind.name()));
	for (path, want) in model.iter().filter(|(_, want)| want.len() > 100) {
		for step in 0..200u64 {
			let at = (step * 7_919_993) % want.len() as u64;
			let mut piece = vec![0u8; (step as usize * 517) % 60_000 + 1];
			let count = straight.read(path, at, &mut piece).unwrap();
			assert!(piece[..count] == want[at as usize..(at as usize + piece.len()).min(want.len())], "{path} at {at}");
			straight.prefetch(path, at, u64::MAX);
		}
	}
	assert!(straight.create("/x").is_err());
	fs
}

#[test]
fn fat() {
	let dir = tempfile::tempdir().unwrap();
	let path = dir.path().join("fat.img");
	let mut file = std::fs::File::options().read(true).write(true).create(true).open(&path).unwrap();
	file.set_len(32 << 20).unwrap();
	fatfs::format_volume(&mut file, fatfs::FormatVolumeOptions::new()).unwrap();
	drop(file);
	let _open = run(&path, Kind::Fat);
	// Closed means unmounted: the dirty bit (bit 0 of the boot sector's
	// state byte, which fsck_msdos -n doesn't report) is clear.
	let boot = std::fs::read(&path).unwrap();
	let fat32 = u16::from_le_bytes([boot[0x16], boot[0x17]]) == 0;
	assert_eq!(boot[if fat32 { 0x41 } else { 0x25 }] & 1, 0, "the FAT is still marked dirty");
	if cfg!(target_os = "macos") {
		let check = Command::new("fsck_msdos").arg("-n").arg(&path).output().unwrap();
		let report = String::from_utf8_lossy(&check.stdout).into_owned() + &String::from_utf8_lossy(&check.stderr);
		assert!(check.status.success(), "fsck_msdos: {report}");
		assert!(!report.contains("Correct?") && !report.contains("Warning: Item"), "fsck_msdos: {report}");
	}
}

fn e2fsprogs() -> Option<PathBuf> {
	[std::env::var_os("E2FSPROGS").map(PathBuf::from), Some("/opt/homebrew/opt/e2fsprogs/sbin".into()), Some("/usr/sbin".into()), Some("/sbin".into())]
		.into_iter()
		.flatten()
		.find(|dir| dir.join("mkfs.ext4").is_file() && dir.join("e2fsck").is_file())
}

#[test]
fn ext4() {
	let Some(tools) = e2fsprogs() else {
		eprintln!("skipped: e2fsprogs isn't installed");
		return;
	};
	let dir = tempfile::tempdir().unwrap();
	for (name, args) in [("1k", &["-q", "-F"][..]), ("4k", &["-q", "-F", "-b", "4096"][..])] {
		let path = dir.path().join(format!("ext4-{name}.img"));
		let made = Command::new(tools.join("mkfs.ext4")).args(args).arg(&path).arg("64M").status().unwrap();
		assert!(made.success());
		let _open = run(&path, Kind::Ext4);
		let check = Command::new(tools.join("e2fsck")).arg("-fn").arg(&path).output().unwrap();
		assert!(check.status.success(), "e2fsck ({name}): {}", String::from_utf8_lossy(&check.stdout));
	}
}

/// The ntfs crate's test image (made with mkntfs and ntfs-3g; how, in
/// tests/vectors/ntfs-testfs1.sh), read through the common interface.
#[test]
fn ntfs_reads() {
	let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/vectors/ntfs-testfs1.img");
	let fs = open(Arc::new(FileDevice::open(&path, false).unwrap())).unwrap();
	assert_eq!((fs.kind(), fs.is_writable()), (Kind::Ntfs, false));
	let mut names: Vec<String> = fs.list("/").unwrap().into_iter().map(|e| e.name).collect();
	names.sort();
	assert_eq!(names, ["1000-bytes-file", "empty-file", "file-with-12345", "many_subdirs", "sparse-file"]);

	let mut buf = [0u8; 16];
	assert_eq!(fs.read("/file-with-12345", 0, &mut buf).unwrap(), 5);
	assert_eq!(&buf[..5], b"12345");
	let thousand = fs.stat("/1000-bytes-file").unwrap();
	assert_eq!((thousand.size, thousand.is_dir), (1000, false));
	let mut all = vec![0u8; 1000];
	assert_eq!(fs.read("/1000-bytes-file", 0, &mut all).unwrap(), 1000);
	assert!(all.chunks(5).all(|c| c == b"12345"));
	// Read from the middle, and names don't care about case.
	assert_eq!(fs.read("/1000-BYTES-FILE", 997, &mut buf).unwrap(), 3);
	assert_eq!(&buf[..3], b"345");

	// A sparse file: data at the start and the end, zeros between.
	let sparse = fs.stat("/sparse-file").unwrap();
	assert_eq!(sparse.size, 500_005);
	let mut tail = [0u8; 10];
	fs.read("/sparse-file", 499_995, &mut tail).unwrap();
	assert_eq!(&tail, b"\0\0\0\0\011111");

	// Enough subfolders for an INDEX_ALLOCATION.
	let subdirs = fs.list("/many_subdirs").unwrap();
	assert_eq!(subdirs.len(), 512);
	assert!(subdirs.iter().all(|e| e.is_dir));
	assert!(fs.stat("/many_subdirs/300").unwrap().is_dir);

	// The modification time touch set: 2021-01-01 13:37 (local time on the
	// machine that made it), so check the day only.
	let modified = fs.stat("/empty-file").unwrap().modified.unwrap();
	let days = modified.duration_since(std::time::UNIX_EPOCH).unwrap().as_secs() / 86_400;
	assert!((18_627..=18_629).contains(&days), "{days}");

	assert_eq!(fs.create("/new").unwrap_err().kind(), io::ErrorKind::ReadOnlyFilesystem);
}

/// An exFAT volume macOS made (tests/vectors/exfat.sh): its files read back
/// exactly, including a file in two pieces (a FAT chain) and Unicode names.
#[test]
fn exfat_reads() {
	let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/vectors/exfat.img");
	let fs = open(Arc::new(FileDevice::open(&path, false).unwrap())).unwrap();
	assert_eq!((fs.kind(), fs.is_writable()), (Kind::ExFat, false));
	// macOS also left its own ._ (extended attributes) and .fseventsd there.
	let mut names: Vec<String> = fs.list("/").unwrap().into_iter().map(|e| e.name).filter(|n| !n.starts_with('.')).collect();
	names.sort();
	assert_eq!(names, ["big.bin", "docs", "empty.txt", "frag.bin", "many", "Ünïcødé folder"]);

	let read_all = |path: &str| {
		let size = fs.stat(path).unwrap().size as usize;
		let mut buf = vec![0u8; size];
		assert_eq!(fs.read(path, 0, &mut buf).unwrap(), size, "{path}");
		buf
	};
	assert_eq!(read_all("/docs/hello.txt"), b"hello from macOS exFAT\n");
	assert_eq!(read_all("/DOCS/Nested/deep.txt"), b"deep\n", "names don't care about case");
	assert_eq!(read_all("/Ünïcødé folder/naïve café.txt"), b"unicode\n");
	assert!(read_all("/empty.txt").is_empty());

	// 400,000 bytes of Python's Random(7).getrandbits(8): checked by digest.
	let big = read_all("/big.bin");
	assert_eq!(big.len(), 400_000);
	use sha2::Digest;
	assert_eq!(
		format!("{:x}", sha2::Sha256::digest(&big)),
		"7d67c7f89862c3379b178f5efa34a0c1c4bb9beaa289cfada29037a387882d6b"
	);
	// A fragmented file: two writes with 300 files between them.
	let frag = read_all("/frag.bin");
	let want: Vec<u8> = (0..100_000).map(|i| (i % 251) as u8).chain((0..100_000).map(|i| ((i * 7) % 253) as u8)).collect();
	assert!(frag == want, "frag.bin");
	// From the middle, across a cluster boundary.
	let mut piece = [0u8; 10_000];
	fs.read("/frag.bin", 95_000, &mut piece).unwrap();
	assert!(piece[..] == want[95_000..105_000]);

	let many: Vec<_> = fs.list("/many").unwrap().into_iter().filter(|e| !e.name.starts_with('.')).collect();
	assert_eq!(many.len(), 300);
	let mut text = [0u8; 8];
	fs.read("/many/file-123.txt", 0, &mut text).unwrap();
	assert_eq!(&text, b"file 123");

	// touch -t 202402291234.56, in the local time of the machine that made
	// it: the day is enough.
	let modified = fs.stat("/docs/hello.txt").unwrap().modified.unwrap();
	let days = modified.duration_since(std::time::UNIX_EPOCH).unwrap().as_secs() / 86_400;
	assert!((19_781..=19_783).contains(&days), "{days}");
	assert_eq!(fs.mkdir("/new").unwrap_err().kind(), io::ErrorKind::ReadOnlyFilesystem);
}
