//! # Windows: the disk's own partition table lists, a UAC helper opens
//!
//! Listing needs no administrator: `\\.\PhysicalDriveN` opened without
//! access rights answers its partition layout and description. Candidates
//! are Linux partitions (GPT Linux types, MBR 0x83) and removable disks
//! with no partition table: LUKS made on Linux.
//!
//! Opening a physical disk for reading and writing needs an administrator.
//! When PrivateDrive isn't one, it starts itself elevated (a UAC prompt) as
//! a helper ([`helper`]) that opens the disk and duplicates the handle into
//! the PrivateDrive process asking; the handle's value comes back as the
//! helper's exit code, and is checked to be a disk before it's used. No
//! process stays elevated.
//!
//! A partition is read and written at its offset in the whole disk, in
//! whole sectors, through sector-aligned buffers (Windows reads and writes
//! disks unbuffered).

use std::{
	alloc::{alloc_zeroed, dealloc, Layout},
	fs::File,
	io,
	mem::{size_of, zeroed},
	os::windows::{
		ffi::OsStrExt,
		fs::FileExt,
		io::{AsRawHandle, FromRawHandle, RawHandle},
	},
	ptr::{null, null_mut},
};

use windows_sys::{
	core::GUID,
	Win32::{
		Foundation::{
			CloseHandle, DuplicateHandle, GetLastError, DUPLICATE_SAME_ACCESS, ERROR_ACCESS_DENIED,
			ERROR_CANCELLED, ERROR_INSUFFICIENT_BUFFER, GENERIC_READ, GENERIC_WRITE, HANDLE,
			INVALID_HANDLE_VALUE,
		},
		Storage::FileSystem::{CreateFileW, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING},
		System::{
			Ioctl::{
				PropertyStandardQuery, StorageDeviceProperty, DISK_GEOMETRY_EX,
				DRIVE_LAYOUT_INFORMATION_EX, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
				IOCTL_DISK_GET_DRIVE_LAYOUT_EX, IOCTL_STORAGE_QUERY_PROPERTY, PARTITION_INFORMATION_EX,
				PARTITION_STYLE_GPT, PARTITION_STYLE_MBR, PARTITION_STYLE_RAW, STORAGE_DEVICE_DESCRIPTOR,
				STORAGE_PROPERTY_QUERY,
			},
			Threading::{
				GetCurrentProcess, GetExitCodeProcess, OpenProcess, WaitForSingleObject, INFINITE,
				PROCESS_DUP_HANDLE,
			},
			IO::DeviceIoControl,
		},
		UI::{
			Shell::{ShellExecuteExW, SEE_MASK_NOCLOSEPROCESS, SHELLEXECUTEINFOW},
			WindowsAndMessaging::SW_HIDE,
		},
	},
};

use crate::{Aligned, BlockSource, DiskCandidate, RawDevice};

/// The argument the elevated helper is started with.
const HELPER_ARG: &str = "--privatedrive-open-disk";
/// Exit codes with this bit are errors (a Windows error code below it);
/// without it, a handle value, which is a nonzero multiple of 4.
const HELPER_ERROR: u32 = 0x8000_0000;

/// GPT partition types Linux uses, and MBR's Linux type.
const LINUX_GPT: &[u128] = &[
	0x0FC63DAF_8483_4772_8E79_3D69D8477DE4, // Linux filesystem
	0xCA7D7CCB_63ED_4C53_861C_1742536059CC, // LUKS
	0x933AC7E1_2EB4_4F13_B844_0E14E2AEF915, // home
	0x4F68BCE3_E8CD_4DB1_96E7_FBCAF984B709, // root, x86-64
	0xB921B045_1DF0_41C3_AF44_4C6F280D3FAE, // root, arm64
];
const LINUX_MBR: u8 = 0x83;
/// STORAGE_BUS_TYPE's BusTypeUsb.
const BUS_TYPE_USB: i32 = 7;

fn guid_value(guid: &GUID) -> u128 {
	((guid.data1 as u128) << 96)
		| ((guid.data2 as u128) << 80)
		| ((guid.data3 as u128) << 64)
		| u64::from_be_bytes(guid.data4) as u128
}

fn wide(text: &str) -> Vec<u16> {
	std::ffi::OsStr::new(text).encode_wide().chain(Some(0)).collect()
}

/// `PhysicalDrive2p3` → (2, Some(3)); `PhysicalDrive2` → (2, None).
fn parse_device(device: &str) -> io::Result<(u32, Option<u32>)> {
	let invalid = || io::Error::new(io::ErrorKind::InvalidInput, "not a disk name");
	let rest = device.strip_prefix("PhysicalDrive").ok_or_else(invalid)?;
	let (disk, part) = match rest.split_once('p') {
		Some((disk, part)) => (disk, Some(part.parse().map_err(|_| invalid())?)),
		None => (rest, None),
	};
	let disk: u32 = disk.parse().map_err(|_| invalid())?;
	if disk > 999 {
		return Err(invalid());
	}
	Ok((disk, part))
}

fn disk_path(disk: u32) -> String {
	format!("\\\\.\\PhysicalDrive{disk}")
}

pub(crate) fn path_of(device: &str) -> String {
	match parse_device(device) {
		Ok((disk, Some(part))) => format!("{} partition {part}", disk_path(disk)),
		Ok((disk, None)) => disk_path(disk),
		Err(_) => device.to_string(),
	}
}

/// A handle closed when dropped.
struct Handle(HANDLE);

impl Drop for Handle {
	fn drop(&mut self) {
		// SAFETY: a handle we own.
		unsafe { CloseHandle(self.0) };
	}
}

fn open_disk_handle(disk: u32, access: u32) -> io::Result<Handle> {
	let path = wide(&disk_path(disk));
	// SAFETY: a NUL-terminated path; no security attributes or template.
	let handle = unsafe {
		CreateFileW(path.as_ptr(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, null(), OPEN_EXISTING, 0, 0)
	};
	if handle == INVALID_HANDLE_VALUE {
		return Err(io::Error::last_os_error());
	}
	Ok(Handle(handle))
}

pub(crate) fn is_present(device: &str) -> bool {
	parse_device(device).is_ok_and(|(disk, _)| open_disk_handle(disk, 0).is_ok())
}

/// An IOCTL's answer, the buffer grown until it fits.
fn ioctl(handle: HANDLE, code: u32, input: &[u8]) -> io::Result<Vec<u8>> {
	let mut size = 4096usize;
	loop {
		// u64s, for the structures' alignment.
		let mut out = vec![0u64; size / 8];
		let mut returned = 0u32;
		// SAFETY: buffers of the sizes given; synchronous call.
		let ok = unsafe {
			DeviceIoControl(
				handle,
				code,
				input.as_ptr().cast(),
				input.len() as u32,
				out.as_mut_ptr().cast(),
				(out.len() * 8) as u32,
				&mut returned,
				null_mut(),
			)
		};
		if ok != 0 {
			let mut bytes: Vec<u8> = out.iter().flat_map(|w| w.to_ne_bytes()).collect();
			bytes.truncate(returned as usize);
			return Ok(bytes);
		}
		// SAFETY: no arguments.
		let error = unsafe { GetLastError() };
		if (error == ERROR_INSUFFICIENT_BUFFER || error == 234 /* ERROR_MORE_DATA */) && size < 1 << 20 {
			size *= 4;
			continue;
		}
		return Err(io::Error::from_raw_os_error(error as i32));
	}
}

/// Read a structure out of an IOCTL's bytes.
fn read<T>(bytes: &[u8], offset: usize) -> io::Result<T> {
	if offset + size_of::<T>() > bytes.len() {
		return Err(io::Error::other("a short answer from the disk"));
	}
	// SAFETY: in bounds; read_unaligned copes with any alignment; the
	// structures are plain data.
	Ok(unsafe { std::ptr::read_unaligned(bytes.as_ptr().add(offset).cast::<T>()) })
}

struct Partition {
	number: u32,
	offset: u64,
	len: u64,
	linux: bool,
	name: String,
}

/// The disk's partition style and partitions.
fn layout(handle: HANDLE) -> io::Result<(u32, Vec<Partition>)> {
	let bytes = ioctl(handle, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, &[])?;
	let head: DRIVE_LAYOUT_INFORMATION_EX = read(&bytes, 0)?;
	let first = std::mem::offset_of!(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry);
	let mut partitions = Vec::new();
	for i in 0..head.PartitionCount as usize {
		let entry: PARTITION_INFORMATION_EX = read(&bytes, first + i * size_of::<PARTITION_INFORMATION_EX>())?;
		// MBR layouts list empty slots as partition 0.
		if entry.PartitionNumber == 0 || entry.PartitionLength <= 0 {
			continue;
		}
		// SAFETY: the union member the partition style says.
		let (linux, name) = unsafe {
			match entry.PartitionStyle {
				PARTITION_STYLE_GPT => {
					let gpt = entry.Anonymous.Gpt;
					let end = gpt.Name.iter().position(|&c| c == 0).unwrap_or(gpt.Name.len());
					(LINUX_GPT.contains(&guid_value(&gpt.PartitionType)), String::from_utf16_lossy(&gpt.Name[..end]))
				}
				PARTITION_STYLE_MBR => (entry.Anonymous.Mbr.PartitionType == LINUX_MBR, String::new()),
				_ => (false, String::new()),
			}
		};
		partitions.push(Partition {
			number: entry.PartitionNumber,
			offset: entry.StartingOffset as u64,
			len: entry.PartitionLength as u64,
			linux,
			name: name.trim().to_string(),
		});
	}
	Ok((head.PartitionStyle as u32, partitions))
}

/// Sector size and whole size.
fn geometry(handle: HANDLE) -> io::Result<(u64, u64)> {
	let bytes = ioctl(handle, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, &[])?;
	let geometry: DISK_GEOMETRY_EX = read(&bytes, 0)?;
	Ok((geometry.Geometry.BytesPerSector as u64, geometry.DiskSize as u64))
}

/// Removable (or on USB), and the product's name.
fn description(handle: HANDLE) -> (bool, String) {
	// SAFETY: a plain-data query.
	let mut query: STORAGE_PROPERTY_QUERY = unsafe { zeroed() };
	query.PropertyId = StorageDeviceProperty;
	query.QueryType = PropertyStandardQuery;
	// SAFETY: viewing the query as its bytes.
	let input = unsafe { std::slice::from_raw_parts((&query as *const STORAGE_PROPERTY_QUERY).cast::<u8>(), size_of::<STORAGE_PROPERTY_QUERY>()) };
	let Ok(bytes) = ioctl(handle, IOCTL_STORAGE_QUERY_PROPERTY, input) else {
		return (false, String::new());
	};
	let Ok(descriptor) = read::<STORAGE_DEVICE_DESCRIPTOR>(&bytes, 0) else {
		return (false, String::new());
	};
	let at = descriptor.ProductIdOffset as usize;
	let product = if at > 0 && at < bytes.len() {
		let end = bytes[at..].iter().position(|&b| b == 0).map_or(bytes.len(), |e| at + e);
		String::from_utf8_lossy(&bytes[at..end]).trim().to_string()
	} else {
		String::new()
	};
	(descriptor.RemovableMedia != 0 || descriptor.BusType as i32 == BUS_TYPE_USB, product)
}

pub(crate) fn list() -> io::Result<Vec<DiskCandidate>> {
	let mut found = Vec::new();
	for disk in 0..64u32 {
		let Ok(handle) = open_disk_handle(disk, 0) else {
			continue;
		};
		let Ok((style, partitions)) = layout(handle.0) else {
			continue;
		};
		let (external, product) = description(handle.0);
		let model = if product.is_empty() { format!("Disk {disk}") } else { product };
		if style == PARTITION_STYLE_RAW as u32 && external {
			// No partition table: maybe LUKS on the whole disk.
			if let Ok((_, size)) = geometry(handle.0) {
				found.push(DiskCandidate {
					device: format!("PhysicalDrive{disk}"),
					name: model.clone(),
					size,
					kind: "No partition table".into(),
					external,
				});
			}
			continue;
		}
		for part in partitions.into_iter().filter(|p| p.linux) {
			found.push(DiskCandidate {
				device: format!("PhysicalDrive{disk}p{}", part.number),
				name: if part.name.is_empty() { format!("{model} partition {}", part.number) } else { part.name },
				size: part.len,
				kind: "Linux".into(),
				external,
			});
		}
	}
	Ok(found)
}

/// Part of a disk, read and written through sector-aligned buffers.
struct Window {
	file: File,
	base: u64,
	block: usize,
}

/// A zeroed buffer aligned to the sector size.
struct AlignedBuf {
	ptr: *mut u8,
	layout: Layout,
}

impl AlignedBuf {
	fn new(len: usize, align: usize) -> io::Result<Self> {
		let layout = Layout::from_size_align(len.max(1), align.max(512)).map_err(io::Error::other)?;
		// SAFETY: a nonzero size.
		let ptr = unsafe { alloc_zeroed(layout) };
		if ptr.is_null() {
			return Err(io::ErrorKind::OutOfMemory.into());
		}
		Ok(Self { ptr, layout })
	}

	fn bytes(&mut self, len: usize) -> &mut [u8] {
		// SAFETY: len is at most the allocation's size.
		unsafe { std::slice::from_raw_parts_mut(self.ptr, len.min(self.layout.size())) }
	}
}

impl Drop for AlignedBuf {
	fn drop(&mut self) {
		// SAFETY: allocated with this layout.
		unsafe { dealloc(self.ptr, self.layout) };
	}
}

impl RawDevice for Window {
	fn read_blocks(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		let mut aligned = AlignedBuf::new(buf.len(), self.block)?;
		let bytes = aligned.bytes(buf.len());
		let mut done = 0;
		while done < bytes.len() {
			let read = self.file.seek_read(&mut bytes[done..], self.base + offset + done as u64)?;
			if read == 0 {
				return Err(io::ErrorKind::UnexpectedEof.into());
			}
			done += read;
		}
		buf.copy_from_slice(bytes);
		Ok(())
	}

	fn write_blocks(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		let mut aligned = AlignedBuf::new(data.len(), self.block)?;
		let bytes = aligned.bytes(data.len());
		bytes.copy_from_slice(data);
		let mut done = 0;
		while done < bytes.len() {
			let written = self.file.seek_write(&bytes[done..], self.base + offset + done as u64)?;
			if written == 0 {
				return Err(io::ErrorKind::WriteZero.into());
			}
			done += written;
		}
		Ok(())
	}

	fn sync(&self) -> io::Result<()> {
		self.file.sync_all()
	}
}

pub(crate) fn open(device: &str, writable: bool) -> io::Result<Box<dyn BlockSource>> {
	let (disk, part) = parse_device(device)?;
	// Where the partition is, from the disk itself (not from the caller).
	let query = open_disk_handle(disk, 0)?;
	let (block, size) = geometry(query.0)?;
	let (offset, len) = match part {
		Some(number) => {
			let (_, partitions) = layout(query.0)?;
			let part = partitions
				.into_iter()
				.find(|p| p.number == number)
				.ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "no such partition"))?;
			(part.offset, part.len)
		}
		None => (0, size),
	};
	drop(query);
	let access = if writable { GENERIC_READ | GENERIC_WRITE } else { GENERIC_READ };
	let file = match open_disk_handle(disk, access) {
		// SAFETY: a handle we own, given to the File.
		Ok(handle) => unsafe { File::from_raw_handle(std::mem::ManuallyDrop::new(handle).0 as RawHandle) },
		Err(error) if error.raw_os_error() == Some(ERROR_ACCESS_DENIED as i32) => elevated_open(disk, writable)?,
		Err(error) => return Err(error),
	};
	Ok(Box::new(Aligned::new(Window { file, base: offset, block: block as usize }, block, len / block * block)?))
}

/// Start this program elevated (the UAC prompt) as the helper, and take
/// the disk handle it duplicates into this process.
fn elevated_open(disk: u32, writable: bool) -> io::Result<File> {
	let exe = std::env::current_exe()?;
	let exe = wide(&exe.to_string_lossy());
	let verb = wide("runas");
	let params = wide(&format!("{HELPER_ARG} {disk} {} {}", std::process::id(), if writable { "rw" } else { "r" }));
	// SAFETY: a plain-data structure, filled below.
	let mut info: SHELLEXECUTEINFOW = unsafe { zeroed() };
	info.cbSize = size_of::<SHELLEXECUTEINFOW>() as u32;
	info.fMask = SEE_MASK_NOCLOSEPROCESS;
	info.lpVerb = verb.as_ptr();
	info.lpFile = exe.as_ptr();
	info.lpParameters = params.as_ptr();
	info.nShow = SW_HIDE as i32;
	// SAFETY: the strings outlive the call.
	if unsafe { ShellExecuteExW(&mut info) } == 0 {
		// SAFETY: no arguments.
		let error = unsafe { GetLastError() };
		return Err(if error == ERROR_CANCELLED {
			io::Error::new(io::ErrorKind::PermissionDenied, "Windows didn't allow PrivateDrive to open the disk")
		} else {
			io::Error::from_raw_os_error(error as i32)
		});
	}
	let process = Handle(info.hProcess);
	let mut code = 0u32;
	// SAFETY: the helper's process handle, which we own.
	unsafe {
		WaitForSingleObject(process.0, INFINITE);
		if GetExitCodeProcess(process.0, &mut code) == 0 {
			return Err(io::Error::last_os_error());
		}
	}
	if code & HELPER_ERROR != 0 {
		return Err(io::Error::from_raw_os_error((code & !HELPER_ERROR) as i32));
	}
	if code == 0 || code % 4 != 0 {
		return Err(io::Error::other(format!("the disk helper ended with {code}")));
	}
	// SAFETY: the helper duplicated this handle into this process for us.
	let file = unsafe { File::from_raw_handle(code as usize as RawHandle) };
	// Only a disk answers its geometry: anything else isn't what we asked for.
	geometry(file.as_raw_handle() as HANDLE)?;
	Ok(file)
}

/// The elevated helper: `--privatedrive-open-disk <disk> <pid> <r|rw>`.
/// Opens the disk and duplicates the handle into process `pid`; the exit
/// code is the handle's value there, or HELPER_ERROR with the error.
pub(crate) fn helper() -> Option<i32> {
	let args: Vec<String> = std::env::args().collect();
	if args.get(1).map(String::as_str) != Some(HELPER_ARG) || args.len() != 5 {
		return None;
	}
	let fail = |error: u32| Some((HELPER_ERROR | (error & !HELPER_ERROR)) as i32);
	let (Ok(disk), Ok(pid)) = (args[2].parse::<u32>(), args[3].parse::<u32>()) else {
		return fail(87); // ERROR_INVALID_PARAMETER
	};
	if disk > 999 {
		return fail(87);
	}
	let access = if args[4] == "rw" { GENERIC_READ | GENERIC_WRITE } else { GENERIC_READ };
	let handle = match open_disk_handle(disk, access) {
		Ok(handle) => handle,
		Err(error) => return fail(error.raw_os_error().unwrap_or(1) as u32),
	};
	// SAFETY: plain calls with handles we own; the target gets its own
	// duplicate, ours closes when this ends.
	unsafe {
		let target = OpenProcess(PROCESS_DUP_HANDLE, 0, pid);
		if target == 0 {
			return fail(GetLastError());
		}
		let target = Handle(target);
		let mut duplicate: HANDLE = 0;
		if DuplicateHandle(GetCurrentProcess(), handle.0, target.0, &mut duplicate, 0, 0, DUPLICATE_SAME_ACCESS) == 0 {
			return fail(GetLastError());
		}
		Some(duplicate as u32 as i32)
	}
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn device_names() {
		assert_eq!(parse_device("PhysicalDrive2p3").unwrap(), (2, Some(3)));
		assert_eq!(parse_device("PhysicalDrive0").unwrap(), (0, None));
		for bad in ["", "PhysicalDrive", "PhysicalDrivex", "PhysicalDrive2p", "C:", "PhysicalDrive1000"] {
			assert!(parse_device(bad).is_err(), "{bad}");
		}
		assert_eq!(path_of("PhysicalDrive2p3"), "\\\\.\\PhysicalDrive2 partition 3");
	}

	#[test]
	fn guids() {
		let luks = GUID { data1: 0xCA7D7CCB, data2: 0x63ED, data3: 0x4C53, data4: [0x86, 0x1C, 0x17, 0x42, 0x53, 0x60, 0x59, 0xCC] };
		assert_eq!(guid_value(&luks), 0xCA7D7CCB_63ED_4C53_861C_1742536059CC);
	}
}
