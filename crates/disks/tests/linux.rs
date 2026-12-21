//! On Linux, as root (in a container: crates/disks/tests/linux-in-docker.sh):
//! a GPT disk made by cryptsetup, attached as a loop device with its
//! partitions, the way a USB disk appears.
#![cfg(target_os = "linux")]

use std::{
	io,
	path::{Path, PathBuf},
	process::Command,
	sync::Arc,
};

use sd_disks::BlockSource;

const PASSWORD: &str = "correct horse battery staple violet";

fn script() -> PathBuf {
	Path::new(env!("CARGO_MANIFEST_DIR")).join("../luks/tests/linux-disk.sh")
}

fn linux_disk(mode: &str, folder: &Path) -> String {
	let out = Command::new("sh").arg(script()).arg(mode).arg(folder).env("PD_NATIVE", "1").output().unwrap();
	assert!(out.status.success(), "linux-disk {mode}: {}", String::from_utf8_lossy(&out.stderr));
	String::from_utf8(out.stdout).unwrap()
}

fn run(program: &str, args: &[&str]) -> (bool, String) {
	let out = Command::new(program).args(args).output().unwrap();
	(out.status.success(), String::from_utf8_lossy(&out.stdout).into_owned() + &String::from_utf8_lossy(&out.stderr))
}

/// Part of a file as a volume's source, read only.
struct Window {
	file: std::fs::File,
	start: u64,
	len: u64,
}

impl BlockSource for Window {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		std::os::unix::fs::FileExt::read_exact_at(&self.file, buf, self.start + offset)
	}

	fn write_at(&self, _: u64, _: &[u8]) -> io::Result<()> {
		Err(io::ErrorKind::ReadOnlyFilesystem.into())
	}

	fn len(&self) -> io::Result<u64> {
		Ok(self.len)
	}
}

/// The image attached with its partitions; detached (only this one) and
/// the partition nodes made here removed, whatever happens.
struct Loop {
	device: String,
	made: Vec<PathBuf>,
}

impl Loop {
	fn attach(image: &Path) -> Self {
		// A container sees only the loop nodes that existed when it started.
		let (ok, free) = run("losetup", &["-f"]);
		assert!(ok, "losetup -f: {free}");
		let free = free.trim().to_string();
		if !Path::new(&free).exists() {
			let (ok, out) = run("mknod", &[&free, "b", "7", free.trim_start_matches("/dev/loop")]);
			assert!(ok, "mknod: {out}");
		}
		let (ok, out) = run("losetup", &["--show", "-P", &free, image.to_str().unwrap()]);
		assert!(ok, "losetup: {out}");
		let device = out.trim().trim_start_matches("/dev/").to_string();
		let mut attached = Self { device, made: Vec::new() };
		// A container has no udev: make the partition nodes from sysfs.
		for n in 1..=3 {
			let name = format!("{}p{n}", attached.device);
			let node = PathBuf::from(format!("/dev/{name}"));
			let numbers = (0..50)
				.find_map(|_| {
					let found = std::fs::read_to_string(format!("/sys/block/{}/{name}/dev", attached.device)).ok();
					if found.is_none() {
						std::thread::sleep(std::time::Duration::from_millis(100));
					}
					found
				})
				.unwrap_or_else(|| panic!("no partition {name}"));
			if !node.exists() {
				let (major, minor) = numbers.trim().split_once(':').unwrap();
				let (ok, out) = run("mknod", &[node.to_str().unwrap(), "b", major, minor]);
				assert!(ok, "mknod: {out}");
				attached.made.push(node);
			}
		}
		attached
	}

	fn part(&self, n: u32) -> String {
		format!("{}p{n}", self.device)
	}
}

impl Drop for Loop {
	fn drop(&mut self) {
		let _ = run("losetup", &["-d", &format!("/dev/{}", self.device)]);
		for node in &self.made {
			let _ = std::fs::remove_file(node);
		}
	}
}

fn sha256(data: &[u8]) -> String {
	let out = Command::new("sha256sum")
		.stdin(std::process::Stdio::piped())
		.stdout(std::process::Stdio::piped())
		.spawn()
		.and_then(|mut child| {
			use std::io::Write;
			child.stdin.take().unwrap().write_all(data)?;
			child.wait_with_output()
		})
		.unwrap();
	String::from_utf8(out.stdout).unwrap()[..64].to_string()
}

#[test]
#[ignore = "Linux as root, with cryptsetup and loop devices: run linux-in-docker.sh"]
fn a_linux_disk_is_listed_opened_exclusively_and_written() {
	let work = tempfile::Builder::new().prefix("pd-disk").tempdir_in(env!("CARGO_TARGET_TMPDIR")).unwrap();
	let parts: Vec<(u64, u64)> = linux_disk("make", work.path())
		.lines()
		.filter_map(|line| line.strip_prefix("part "))
		.map(|line| {
			let fields: Vec<u64> = line.split_whitespace().map(|f| f.parse().unwrap()).collect();
			(fields[1], fields[2])
		})
		.collect();
	assert_eq!(parts.len(), 3);
	let image = work.path().join("disk.img");

	// The encrypted data areas: the only bytes allowed to change.
	let data_areas: Vec<(u64, u64)> = [parts[0], parts[2]]
		.iter()
		.map(|&(start, len)| {
			let file = std::fs::File::open(&image).unwrap();
			let volume = sd_luks::Volume::open(Window { file, start, len }, PASSWORD.as_bytes(), true).unwrap();
			(start + volume.data_offset(), start + len)
		})
		.collect();
	let before = std::fs::read(&image).unwrap();
	let big: Vec<u8> = (0..3_000_001u32).map(|i| (i.wrapping_mul(2_654_435_761) >> 11) as u8).collect();

	{
		let disk = Loop::attach(&image);
		let listed = sd_disks::list().unwrap();
		let mine: Vec<(String, &str, &str)> = listed
			.iter()
			.filter(|d| d.device.starts_with(&disk.device))
			.map(|d| (d.device.trim_start_matches(&disk.device).to_string(), d.name.as_str(), d.kind.as_str()))
			.collect();
		assert_eq!(mine, [("p1".to_string(), "linux-luks2", "LUKS"), ("p3".to_string(), "linux-luks1", "LUKS")]);
		let candidate = |n: u32| listed.iter().find(|d| d.device == disk.part(n)).unwrap().clone();
		let (p1, p3) = (candidate(1), candidate(3));

		// Unlocked by the system: not listed, and not opened.
		let (ok, out) = run("sh", &["-c", &format!("printf %s '{PASSWORD}' | cryptsetup open --key-file=- /dev/{} pdsystem", disk.part(3))]);
		assert!(ok, "cryptsetup open: {out}");
		assert!(sd_disks::list().unwrap().iter().all(|d| d.device != disk.part(3)), "a partition the system unlocked is listed");
		let refused = sd_disks::open(&p3, true).err().expect("opened a partition the system has unlocked");
		assert_eq!(refused.kind(), io::ErrorKind::ResourceBusy, "{refused}");
		assert!(run("cryptsetup", &["close", "pdsystem"]).0);

		for (candidate, fs_kind) in [(&p1, sd_diskfs::Kind::Ext4), (&p3, sd_diskfs::Kind::Fat)] {
			let source = sd_disks::open(candidate, true).unwrap();
			// Held exclusively: the system can't unlock it meanwhile.
			let (ok, _) = run("sh", &["-c", &format!("printf %s '{PASSWORD}' | cryptsetup open --key-file=- /dev/{} pdsystem", candidate.device)]);
			assert!(!ok, "the system unlocked a partition PrivateDrive holds");
			assert!(sd_disks::open(candidate, true).is_err(), "opened twice");

			assert!(sd_luks::Volume::open(&*source, b"wrong", false).is_err());
			let volume = sd_luks::Volume::open(source, PASSWORD.as_bytes(), false).unwrap();
			let fs = sd_diskfs::open(Arc::new(Device(volume))).unwrap();
			assert_eq!(fs.kind(), fs_kind);
			fs.mkdir("/written").unwrap();
			fs.create("/written/big.bin").unwrap();
			for (i, piece) in big.chunks(250_000).enumerate() {
				fs.write("/written/big.bin", (i * 250_000) as u64, piece).unwrap();
			}
			fs.create("/written/note.txt").unwrap();
			fs.write("/written/note.txt", 0, b"written by PrivateDrive on a disk\n").unwrap();
			fs.rename("/hello.txt", "/hello-renamed.txt", false).unwrap();
			fs.remove_file("/docs/note.txt").unwrap();
			fs.remove_dir("/docs").unwrap();
			fs.close().unwrap();
		}
	}

	let after = std::fs::read(&image).unwrap();
	let mut at = 0usize;
	for &(start, end) in &data_areas {
		assert!(before[at..start as usize] == after[at..start as usize], "bytes {at}..{start} changed");
		at = end as usize;
	}
	assert!(before[at..] == after[at..], "bytes after {at} changed");
	assert!(before != after, "nothing was written");

	let report = linux_disk("check", work.path());
	for part in ["part1", "part3"] {
		assert!(report.contains(&format!("{part} fsck clean")), "{part}:\n{report}");
		let mut files: Vec<(String, String)> = report
			.lines()
			.filter_map(|line| line.strip_prefix(&format!("{part} ")))
			.filter_map(|line| line.split_once(' '))
			.filter(|(hash, _)| hash.len() == 64)
			.map(|(hash, path)| (path.to_string(), hash.to_string()))
			.collect();
		files.sort();
		let seq: String = (1..=20000).map(|n| format!("{n}\n")).collect();
		let expected = vec![
			("./big.txt".to_string(), sha256(seq.as_bytes())),
			("./hello-renamed.txt".to_string(), sha256(b"hello from Linux\n")),
			("./written/big.bin".to_string(), sha256(&big)),
			("./written/note.txt".to_string(), sha256(b"written by PrivateDrive on a disk\n")),
		];
		assert_eq!(files, expected, "{part}:\n{report}");
	}
}

/// A volume as a device for sd-diskfs.
struct Device(sd_luks::Volume<Box<dyn BlockSource>>);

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
