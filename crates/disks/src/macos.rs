//! # macOS: diskutil lists, authopen opens

use std::{
	collections::HashMap,
	os::{
		fd::{AsRawFd, FromRawFd, OwnedFd},
		unix::{fs::FileExt, net::UnixStream},
	},
	process::{Command, Stdio},
};

use std::{fs::File, io};

use crate::{Aligned, BlockSource, DiskCandidate, RawDevice};

// From <sys/disk.h>.
const DKIOCGETBLOCKSIZE: libc::c_ulong = 0x4004_6418;
const DKIOCGETBLOCKCOUNT: libc::c_ulong = 0x4008_6419;
const DKIOCSYNCHRONIZECACHE: libc::c_ulong = 0x2000_6416;

struct Disk(File);

impl RawDevice for Disk {
	fn read_blocks(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		self.0.read_exact_at(buf, offset)
	}

	fn write_blocks(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		self.0.write_all_at(data, offset)
	}

	fn sync(&self) -> io::Result<()> {
		// SAFETY: an ioctl without arguments on a descriptor we own.
		if unsafe { libc::ioctl(self.0.as_raw_fd(), DKIOCSYNCHRONIZECACHE) } == -1 {
			return Err(io::Error::last_os_error());
		}
		Ok(())
	}
}

pub(crate) fn open(path: &str, writable: bool) -> io::Result<Box<dyn BlockSource>> {
	let file = match File::options().read(true).write(writable).open(path) {
		Ok(file) => file,
		Err(error) if error.kind() == io::ErrorKind::PermissionDenied => authopen(path, writable)?,
		Err(error) => return Err(error),
	};
	let fd = file.as_raw_fd();
	let mut block: u32 = 0;
	let mut count: u64 = 0;
	// SAFETY: each ioctl writes one value of the type <sys/disk.h> gives.
	unsafe {
		if libc::ioctl(fd, DKIOCGETBLOCKSIZE, &mut block) == -1
			|| libc::ioctl(fd, DKIOCGETBLOCKCOUNT, &mut count) == -1
		{
			return Err(io::Error::last_os_error());
		}
	}
	let block = block as u64;
	let len = count
		.checked_mul(block)
		.ok_or_else(|| io::Error::other("the disk reports an impossible size"))?;
	Ok(Box::new(Aligned::new(Disk(file), block, len)?))
}

/// Ask macOS to open `path`: it asks for an administrator's approval,
/// then passes the open descriptor back over a socket. Read-write is
/// `-o O_RDWR`; never `-w`, which truncates.
fn authopen(path: &str, writable: bool) -> io::Result<File> {
	let (ours, theirs) = UnixStream::pair()?;
	let flags = if writable { libc::O_RDWR } else { libc::O_RDONLY };
	let mut child = {
		let mut command = Command::new("/usr/libexec/authopen");
		command
			.args(["-stdoutpipe", "-o", &flags.to_string(), path])
			.stdin(Stdio::null())
			.stdout(Stdio::from(OwnedFd::from(theirs)))
			.stderr(Stdio::null());
		command.spawn()?
		// The command, with our copy of its end, goes here: if authopen
		// exits without a descriptor, our read ends.
	};
	let received = receive_fd(&ours);
	let _ = child.wait();
	let fd = received?.ok_or_else(|| {
		io::Error::new(
			io::ErrorKind::PermissionDenied,
			"macOS didn't allow PrivateDrive to open the disk",
		)
	})?;
	let file = File::from(fd);
	// SAFETY: F_GETFL on a descriptor we own.
	let mode = unsafe { libc::fcntl(file.as_raw_fd(), libc::F_GETFL) } & libc::O_ACCMODE;
	if writable && mode != libc::O_RDWR {
		return Err(io::Error::new(io::ErrorKind::PermissionDenied, "the disk was opened read only"));
	}
	Ok(file)
}

/// One descriptor sent with SCM_RIGHTS, or None if the sender closed.
fn receive_fd(socket: &UnixStream) -> io::Result<Option<OwnedFd>> {
	let mut data = [0u8; 64];
	let mut iov = libc::iovec {
		iov_base: data.as_mut_ptr().cast(),
		iov_len: data.len(),
	};
	// Aligned for cmsghdr; room for a few descriptors.
	let mut control = [0u64; 16];
	// SAFETY: a zeroed msghdr is valid; its buffers outlive the call.
	let mut message: libc::msghdr = unsafe { std::mem::zeroed() };
	message.msg_iov = &mut iov;
	message.msg_iovlen = 1;
	message.msg_control = control.as_mut_ptr().cast();
	message.msg_controllen = std::mem::size_of_val(&control) as _;
	let read = loop {
		// SAFETY: as above.
		let read = unsafe { libc::recvmsg(socket.as_raw_fd(), &mut message, 0) };
		if read >= 0 || io::Error::last_os_error().kind() != io::ErrorKind::Interrupted {
			break read;
		}
	};
	if read < 0 {
		return Err(io::Error::last_os_error());
	}
	let mut found = None;
	// SAFETY: walking the control messages recvmsg filled in.
	unsafe {
		let mut header = libc::CMSG_FIRSTHDR(&message);
		while !header.is_null() {
			if (*header).cmsg_level == libc::SOL_SOCKET && (*header).cmsg_type == libc::SCM_RIGHTS {
				let count = ((*header).cmsg_len as usize - libc::CMSG_LEN(0) as usize) / size_of::<libc::c_int>();
				let fds = libc::CMSG_DATA(header) as *const libc::c_int;
				for i in 0..count {
					let fd = OwnedFd::from_raw_fd(std::ptr::read_unaligned(fds.add(i)));
					// The first is the disk; any other is closed.
					if found.is_none() {
						found = Some(fd);
					}
				}
			}
			header = libc::CMSG_NXTHDR(&message, header);
		}
	}
	Ok(found)
}

/// Partition types that are never encrypted volumes: system, boot and
/// filesystem containers macOS knows.
const NOT_ENCRYPTED: &[&str] = &[
	"EFI",
	"Apple_APFS",
	"Apple_APFS_ISC",
	"Apple_APFS_Recovery",
	"Apple_Boot",
	"Apple_CoreStorage",
	"Apple_Free",
	"Apple_HFS",
	"Apple_HFSX",
	"Apple_KernelCoreDump",
	"Apple_partition_map",
	"Apple_partition_scheme",
	"Bios Boot Partition",
	"Linux Swap",
	"Microsoft Reserved",
	"FDisk_partition_scheme",
	"GUID_partition_scheme",
	"21686148-6449-6E6F-744E-656564454649",
	"0657FD6D-A4AB-43C4-84E5-0933C84B4F4F",
	"EF57347C-0000-11AA-AA11-00306543ECAC",
];

/// Partition types Linux uses for LUKS: the only ones considered on an
/// internal disk.
const LINUX: &[&str] = &[
	"Linux Filesystem",
	"Linux",
	"Linux LUKS",
	"CA7D7CCB-63ED-4C53-861C-1742536059CC",
	"933AC7E1-2EB4-4F13-B844-0E14E2AEF915",
	"4F68BCE3-E8CD-4DB1-96E7-FBCAF984B709",
	"B921B045-1DF0-41C3-AF44-4C6F280D3FAE",
];

/// Names for partition types diskutil shows as GUIDs.
fn kind_name(kind: &str) -> &str {
	match kind {
		"CA7D7CCB-63ED-4C53-861C-1742536059CC" => "Linux LUKS",
		"933AC7E1-2EB4-4F13-B844-0E14E2AEF915" => "Linux home",
		"4F68BCE3-E8CD-4DB1-96E7-FBCAF984B709" | "B921B045-1DF0-41C3-AF44-4C6F280D3FAE" => "Linux root",
		"" => "No partition table",
		other => other,
	}
}

fn diskutil(args: &[&str]) -> io::Result<plist::Dictionary> {
	let out = Command::new("/usr/sbin/diskutil").args(args).stdin(Stdio::null()).stderr(Stdio::null()).output()?;
	if !out.status.success() {
		return Err(io::Error::other(format!("diskutil {} failed", args.join(" "))));
	}
	plist::from_bytes(&out.stdout).map_err(io::Error::other)
}

fn text<'a>(dict: &'a plist::Dictionary, key: &str) -> &'a str {
	dict.get(key).and_then(|v| v.as_string()).unwrap_or("")
}

pub(crate) fn list() -> io::Result<Vec<DiskCandidate>> {
	let all = diskutil(&["list", "-plist"])?;
	let disks = all.get("AllDisksAndPartitions").and_then(|v| v.as_array()).cloned().unwrap_or_default();
	let mut external: HashMap<String, (bool, String)> = HashMap::new();
	let mut found = Vec::new();
	for disk in disks.iter().filter_map(|d| d.as_dictionary()) {
		let whole = text(disk, "DeviceIdentifier").to_string();
		// APFS containers' synthesized disks hold APFS volumes.
		if whole.is_empty() || disk.contains_key("APFSVolumes") {
			continue;
		}
		let partitions: Vec<&plist::Dictionary> = disk
			.get("Partitions")
			.and_then(|v| v.as_array())
			.map(|p| p.iter().filter_map(|p| p.as_dictionary()).collect())
			.unwrap_or_default();
		// A disk with no partition table may be encrypted as a whole.
		let candidates: Vec<&plist::Dictionary> = if partitions.is_empty() { vec![disk] } else { partitions };
		for part in candidates {
			let kind = text(part, "Content");
			let mounted = !text(part, "MountPoint").is_empty();
			// A volume name or UUID: macOS recognised a filesystem.
			let recognised = part.contains_key("VolumeName") || part.contains_key("VolumeUUID");
			if mounted || recognised || NOT_ENCRYPTED.contains(&kind) {
				continue;
			}
			let (is_external, media) = match external.get(&whole) {
				Some(known) => known.clone(),
				None => {
					let info = diskutil(&["info", "-plist", &whole]).unwrap_or_default();
					let is_external = !info.get("Internal").and_then(|v| v.as_boolean()).unwrap_or(true)
						|| info.get("RemovableMedia").and_then(|v| v.as_boolean()).unwrap_or(false)
						|| text(&info, "BusProtocol") == "Disk Image";
					let known = (is_external, text(&info, "MediaName").trim().to_string());
					external.insert(whole.clone(), known.clone());
					known
				}
			};
			if !is_external && !LINUX.contains(&kind) {
				continue;
			}
			let device = text(part, "DeviceIdentifier").to_string();
			let label = diskutil(&["info", "-plist", &device])
				.map(|info| text(&info, "IORegistryEntryName").trim().to_string())
				.unwrap_or_default();
			let number = device.rsplit_once('s').map(|(_, n)| n.to_string()).filter(|_| device != whole);
			let name = match (label.as_str(), number) {
				(label, _) if !label.is_empty() && !label.contains("Media") => label.to_string(),
				(_, Some(number)) => format!("{} partition {number}", if media.is_empty() { "Disk" } else { &media }),
				(_, None) => if media.is_empty() { "Disk".to_string() } else { media.clone() },
			};
			found.push(DiskCandidate {
				device,
				name,
				size: part.get("Size").and_then(|v| v.as_unsigned_integer()).unwrap_or(0),
				kind: kind_name(kind).to_string(),
				external: is_external,
			});
		}
	}
	Ok(found)
}
