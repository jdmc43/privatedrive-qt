//! # Linux: lsblk lists, the disk itself or udisks2 opens
//!
//! lsblk reports a LUKS header by name (`crypto_LUKS`, from the udev
//! database, readable by anyone), so LUKS partitions are listed for what
//! they are; partitions with no filesystem on removable disks may be
//! VeraCrypt. A partition the system has unlocked (it has a `crypt` child)
//! or mounted is left alone.
//!
//! Opening is exclusive (`O_EXCL` on a block device): the kernel refuses
//! while anything else, a mount or a dm-crypt mapping, holds it, and keeps
//! others from taking it while PrivateDrive has it. Directly when this
//! user may; otherwise udisks2's `OpenDevice`, which asks polkit (an
//! administrator's password, or nothing on some desktops for removable
//! disks) and hands back the descriptor.

use std::{
	collections::HashMap,
	fs::File,
	io,
	os::{
		fd::{AsRawFd, OwnedFd},
		unix::fs::{FileExt, OpenOptionsExt},
	},
	process::{Command, Stdio},
};

use serde_json::Value;

use crate::{Aligned, BlockSource, DiskCandidate, RawDevice};

// From <linux/fs.h>.
const BLKGETSIZE64: libc::c_ulong = 0x8008_1272;
const BLKSSZGET: libc::c_ulong = 0x1268;

struct Disk(File);

impl RawDevice for Disk {
	fn read_blocks(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		self.0.read_exact_at(buf, offset)
	}

	fn write_blocks(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		self.0.write_all_at(data, offset)
	}

	fn sync(&self) -> io::Result<()> {
		// On a block device, also a cache flush to the drive.
		self.0.sync_all()
	}
}

/// A device name lsblk listed: letters, digits, `-`, `_`; nothing that
/// leaves /dev.
fn valid(device: &str) -> bool {
	!device.is_empty() && device.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
}

pub(crate) fn open(device: &str, writable: bool) -> io::Result<Box<dyn BlockSource>> {
	if !valid(device) {
		return Err(io::Error::new(io::ErrorKind::InvalidInput, "not a disk name"));
	}
	let path = format!("/dev/{device}");
	let direct = File::options()
		.read(true)
		.write(writable)
		.custom_flags(libc::O_EXCL | libc::O_CLOEXEC)
		.open(&path);
	let file = match direct {
		Ok(file) => file,
		Err(error) if error.kind() == io::ErrorKind::PermissionDenied => udisks_open(device, writable)?,
		Err(error) => return Err(in_use(error)),
	};
	disk(file)
}

/// EBUSY from an exclusive open: something else has the partition.
fn in_use(error: io::Error) -> io::Error {
	if error.raw_os_error() == Some(libc::EBUSY) {
		io::Error::new(
			io::ErrorKind::ResourceBusy,
			"the system is using this disk (it's mounted or unlocked); close it there first",
		)
	} else {
		error
	}
}

fn disk(file: File) -> io::Result<Box<dyn BlockSource>> {
	let fd = file.as_raw_fd();
	let mut len: u64 = 0;
	let mut block: libc::c_int = 0;
	// SAFETY: each ioctl writes one value of the type <linux/fs.h> gives.
	unsafe {
		if libc::ioctl(fd, BLKGETSIZE64, &mut len) == -1 || libc::ioctl(fd, BLKSSZGET, &mut block) == -1 {
			return Err(io::Error::last_os_error());
		}
	}
	Ok(Box::new(Aligned::new(Disk(file), block as u64, len)?))
}

/// udisks2's OpenDevice: polkit decides; the descriptor comes back over
/// D-Bus. Exclusive, like a direct open.
fn udisks_open(device: &str, writable: bool) -> io::Result<File> {
	let call = async move {
		let connection = zbus::Connection::system().await.map_err(dbus_error)?;
		// udisks writes other characters as _ and two hex digits.
		let escaped: String = device
			.chars()
			.map(|c| if c.is_ascii_alphanumeric() { c.to_string() } else { format!("_{:02x}", c as u32) })
			.collect();
		let path = format!("/org/freedesktop/UDisks2/block_devices/{escaped}");
		let mut options: HashMap<&str, zbus::zvariant::Value<'_>> = HashMap::new();
		options.insert("flags", zbus::zvariant::Value::I32(libc::O_EXCL | libc::O_CLOEXEC));
		let reply = connection
			.call_method(
				Some("org.freedesktop.UDisks2"),
				path.as_str(),
				Some("org.freedesktop.UDisks2.Block"),
				"OpenDevice",
				&(if writable { "rw" } else { "r" }, options),
			)
			.await
			.map_err(dbus_error)?;
		let fd: zbus::zvariant::OwnedFd = reply.body().deserialize().map_err(dbus_error)?;
		Ok::<_, io::Error>(OwnedFd::from(fd))
	};
	// From a blocking thread of the app's runtime, or (tests, tools) one of
	// our own.
	let fd = match tokio::runtime::Handle::try_current() {
		Ok(handle) => handle.block_on(call)?,
		Err(_) => tokio::runtime::Builder::new_current_thread().enable_all().build()?.block_on(call)?,
	};
	Ok(File::from(fd))
}

fn dbus_error(error: zbus::Error) -> io::Error {
	let text = error.to_string();
	if text.contains("NotAuthorized") || text.contains("not authorized") || text.contains("Dismissed") {
		io::Error::new(io::ErrorKind::PermissionDenied, "the system didn't allow PrivateDrive to open the disk")
	} else if text.contains("EBUSY") || text.contains("Device or resource busy") {
		io::Error::new(
			io::ErrorKind::ResourceBusy,
			"the system is using this disk (it's mounted or unlocked); close it there first",
		)
	} else {
		io::Error::other(format!("udisks: {text}"))
	}
}

/// Partition types that are never encrypted volumes.
const NOT_ENCRYPTED: &[&str] = &[
	"21686148-6449-6e6f-744e-656564454649", // BIOS boot
	"e3c9e316-0b5c-4db8-817d-f92df00215ae", // Microsoft reserved
	"c12a7328-f81f-11d2-ba4b-00a0c93ec93b", // EFI system
	"0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", // Linux swap
	"0xef",
	"0x82",
	"0x5",
	"0xf",
];

fn text(node: &Value, key: &str) -> String {
	match node.get(key) {
		Some(Value::String(s)) => s.trim().to_string(),
		Some(Value::Number(n)) => n.to_string(),
		_ => String::new(),
	}
}

/// lsblk's booleans are true/false, or "0"/"1" in older versions.
fn flag(node: &Value, key: &str) -> bool {
	match node.get(key) {
		Some(Value::Bool(b)) => *b,
		Some(Value::String(s)) => s == "1",
		Some(Value::Number(n)) => n.as_u64() == Some(1),
		_ => false,
	}
}

fn number(node: &Value, key: &str) -> u64 {
	match node.get(key) {
		Some(Value::Number(n)) => n.as_u64().unwrap_or(0),
		Some(Value::String(s)) => s.parse().unwrap_or(0),
		_ => 0,
	}
}

pub(crate) fn list() -> io::Result<Vec<DiskCandidate>> {
	let out = Command::new("lsblk")
		.args(["-J", "-b", "-o", "NAME,TYPE,SIZE,FSTYPE,MOUNTPOINT,PARTTYPE,PARTTYPENAME,PARTLABEL,LABEL,RM,HOTPLUG,MODEL,TRAN"])
		.stdin(Stdio::null())
		.stderr(Stdio::null())
		.output()?;
	if !out.status.success() {
		return Err(io::Error::other("lsblk failed"));
	}
	let mut tree: Value = serde_json::from_slice(&out.stdout).map_err(io::Error::other)?;
	if let Some(disks) = tree.get_mut("blockdevices").and_then(Value::as_array_mut) {
		for disk in disks {
			probe_missing(disk);
		}
	}
	parse(&serde_json::to_vec(&tree)?)
}

/// lsblk takes filesystem types and partition names from udev's database.
/// Where there's none (a container, a minimal system), ask blkid to probe
/// the device itself, as udev would, when this user can read it.
fn probe_missing(node: &mut Value) {
	if let Some(children) = node.get_mut("children").and_then(Value::as_array_mut) {
		for child in children {
			probe_missing(child);
		}
		return;
	}
	let device = text(node, "name");
	if !text(node, "fstype").is_empty() || !valid(&device) {
		return;
	}
	let Ok(out) = Command::new("blkid")
		.args(["-p", "-o", "export", &format!("/dev/{device}")])
		.stdin(Stdio::null())
		.stderr(Stdio::null())
		.output()
	else {
		return;
	};
	let found: HashMap<String, String> = String::from_utf8_lossy(&out.stdout)
		.lines()
		.filter_map(|line| line.split_once('='))
		.map(|(key, value)| (key.to_string(), value.to_string()))
		.collect();
	for (from, to) in [("TYPE", "fstype"), ("LABEL", "label"), ("PART_ENTRY_NAME", "partlabel"), ("PART_ENTRY_TYPE", "parttype")] {
		if let (Some(value), Some(fields)) = (found.get(from), node.as_object_mut()) {
			if fields.get(to).is_none_or(Value::is_null) {
				fields.insert(to.into(), Value::String(value.clone()));
			}
		}
	}
}

/// The candidates in lsblk's JSON.
pub(crate) fn parse(json: &[u8]) -> io::Result<Vec<DiskCandidate>> {
	let tree: Value = serde_json::from_slice(json).map_err(io::Error::other)?;
	let mut found = Vec::new();
	for disk in tree.get("blockdevices").and_then(Value::as_array).into_iter().flatten() {
		let external = flag(disk, "rm") || flag(disk, "hotplug") || text(disk, "tran") == "usb";
		let model = text(disk, "model");
		match disk.get("children").and_then(Value::as_array) {
			// Partitions; or a disk unlocked or used whole by the system.
			Some(children) if children.iter().all(|c| text(c, "type") == "part") => {
				for part in children {
					consider(part, &model, external, &mut found);
				}
			}
			Some(_) => {}
			// LUKS on the whole disk (or a whole loop device).
			None => consider(disk, &model, external, &mut found),
		}
	}
	Ok(found)
}

fn consider(node: &Value, model: &str, external: bool, found: &mut Vec<DiskCandidate>) {
	let kind = text(node, "type");
	let fstype = text(node, "fstype");
	let parttype = text(node, "parttype").to_ascii_lowercase();
	let in_use = node.get("children").is_some() || !text(node, "mountpoint").is_empty();
	let luks = fstype == "crypto_LUKS";
	// No filesystem the system knows, on a removable disk: maybe VeraCrypt.
	let maybe = fstype.is_empty() && external && kind != "loop" && !NOT_ENCRYPTED.contains(&parttype.as_str());
	if !matches!(kind.as_str(), "part" | "disk" | "loop") || in_use || !(luks || maybe) {
		return;
	}
	let device = text(node, "name");
	if !valid(&device) {
		return;
	}
	let label = [text(node, "partlabel"), text(node, "label")].into_iter().find(|l| !l.is_empty());
	let name = label.unwrap_or_else(|| match (model, kind.as_str()) {
		("", _) => device.clone(),
		(model, "part") => format!("{model} partition {}", device.rsplit(|c: char| !c.is_ascii_digit()).next().unwrap_or("")),
		(model, _) => model.to_string(),
	});
	let part_kind = text(node, "parttypename");
	found.push(DiskCandidate {
		device,
		name,
		size: number(node, "size"),
		kind: if luks { "LUKS".into() } else if part_kind.is_empty() { "No filesystem".into() } else { part_kind },
		external: external || kind == "loop",
	});
}

#[cfg(test)]
mod tests {
	use super::*;

	/// lsblk's JSON from a machine with an internal NVMe disk, a USB disk
	/// with a LUKS partition, a FAT partition and an unknown one, a LUKS
	/// partition the system has unlocked, and a LUKS image on a loop device.
	#[test]
	fn lists_luks_and_maybe_veracrypt_and_nothing_in_use() {
		let json = br#"{"blockdevices": [
			{"name":"nvme0n1","type":"disk","size":512110190592,"fstype":null,"mountpoint":null,"rm":false,"hotplug":false,"model":"Samsung SSD","tran":"nvme","children":[
				{"name":"nvme0n1p1","type":"part","size":1073741824,"fstype":"vfat","mountpoint":"/boot/efi","parttype":"c12a7328-f81f-11d2-ba4b-00a0c93ec93b","rm":false,"hotplug":false},
				{"name":"nvme0n1p2","type":"part","size":500000000000,"fstype":"crypto_LUKS","mountpoint":null,"parttype":"0fc63daf-8483-4772-8e79-3d69d8477de4","rm":false,"hotplug":false,"children":[
					{"name":"luks-root","type":"crypt","size":499983222784,"fstype":"ext4","mountpoint":"/"}]},
				{"name":"nvme0n1p3","type":"part","size":4000000000,"fstype":"crypto_LUKS","mountpoint":null,"partlabel":"backup","rm":false,"hotplug":false}]},
			{"name":"sdb","type":"disk","size":32010928128,"fstype":null,"mountpoint":null,"rm":true,"hotplug":true,"model":"Ultra USB 3.0","tran":"usb","children":[
				{"name":"sdb1","type":"part","size":16000000000,"fstype":"crypto_LUKS","mountpoint":null,"parttype":"ca7d7ccb-63ed-4c53-861c-1742536059cc","partlabel":"","label":"secrets","rm":true,"hotplug":true},
				{"name":"sdb2","type":"part","size":8000000000,"fstype":"vfat","mountpoint":null,"rm":true,"hotplug":true},
				{"name":"sdb3","type":"part","size":8000000000,"fstype":null,"mountpoint":null,"parttype":"ebd0a0a2-b9e5-4433-87c0-68b6b72699c7","parttypename":"Microsoft basic data","rm":true,"hotplug":true}]},
			{"name":"sdc","type":"disk","size":"64000000000","fstype":"crypto_LUKS","mountpoint":null,"rm":"1","hotplug":"1","model":"Portable SSD","tran":"usb"},
			{"name":"loop7","type":"loop","size":24117248,"fstype":"crypto_LUKS","mountpoint":null,"rm":false,"hotplug":false},
			{"name":"loop3","type":"loop","size":11900000,"fstype":"squashfs","mountpoint":"/snap/core/1","rm":false,"hotplug":false},
			{"name":"sr0","type":"rom","size":1073741312,"fstype":null,"mountpoint":null,"rm":true,"hotplug":true}
		]}"#;
		let found = parse(json).unwrap();
		let summary: Vec<(&str, &str, &str, bool)> =
			found.iter().map(|d| (d.device.as_str(), d.name.as_str(), d.kind.as_str(), d.external)).collect();
		assert_eq!(
			summary,
			[
				("nvme0n1p3", "backup", "LUKS", false),
				("sdb1", "secrets", "LUKS", true),
				("sdb3", "Ultra USB 3.0 partition 3", "Microsoft basic data", true),
				("sdc", "Portable SSD", "LUKS", true),
				("loop7", "loop7", "LUKS", true),
			]
		);
		assert_eq!(found[3].size, 64_000_000_000);
	}

	#[test]
	fn device_names_stay_in_dev() {
		assert!(valid("sdb1") && valid("nvme0n1p2") && valid("loop7") && valid("mmcblk0p1"));
		for bad in ["", "../sda", "sdb/1", "sd b", ".."] {
			assert!(!valid(bad), "{bad}");
		}
	}
}
