//! # Encrypted containers opened in PrivateDrive
//!
//! A VeraCrypt container or a LUKS volume (a file, or a partition or disk,
//! see [`sd_disks`]) opened with its password: decrypted in this process
//! (sd-veracrypt, sd-luks), its filesystem read and written in this process
//! (sd-diskfs: FAT and ext4 read-write, NTFS and exFAT read-only), and
//! served to PrivateDrive on a private socket exactly as an opened drive is.
//! Nothing is mounted: no other program sees the files.

use std::{
	collections::HashMap,
	io,
	path::{Path, PathBuf},
	sync::{atomic::Ordering, Arc},
};

use base64::Engine as _;
use sd_diskfs::{Device, Filesystem};
use sd_disks::DiskCandidate;
use sd_veracrypt::{BlockSource, OpenOptions, Volume};
use serde::Serialize;
use uuid::Uuid;

use crate::{
	remote::{Inside, Opening, Remote},
	webdav,
};

/// An opened container, as the app sees it.
#[derive(Debug, Clone, Serialize)]
pub struct Summary {
	/// Stable for a container while PrivateDrive runs.
	pub id: Uuid,
	/// The container file's name, or the disk's.
	pub name: String,
	/// Where the container file is, or the disk's device: `/dev/disk4s2`.
	pub path: String,
	/// VeraCrypt, LUKS1 or LUKS2.
	pub format: String,
	/// FAT, ext4, NTFS or exFAT.
	pub filesystem: String,
	pub writable: bool,
	/// `AES`, `Serpent(Twofish(AES))`, `aes-xts-plain64`…
	pub encryption: String,
	/// How the password became the key: `SHA-512`, `argon2id`.
	pub hash: String,
	/// Whether the password opened a hidden volume.
	pub hidden: bool,
	/// A partition or disk rather than a file.
	pub disk: bool,
	/// The opened drive (or container) it's in; `path` is then its path
	/// there.
	#[serde(skip_serializing_if = "Option::is_none")]
	pub drive: Option<String>,
	/// A zip archive or a mailbox: browsed, not decrypted.
	pub archive: bool,
	/// While a mailbox is still being read, how much of it has been.
	#[serde(skip_serializing_if = "Option::is_none")]
	pub reading: Option<f64>,
	/// Its size, to tell how long reading it will take.
	#[serde(skip_serializing_if = "Option::is_none")]
	pub size: Option<u64>,
	/// Reading it stopped before its end.
	pub incomplete: bool,
	/// Its socket, and what a client presents there: for PrivateDrive's
	/// service, which hands them only to PrivateDrive's own processes.
	#[serde(skip_serializing_if = "Option::is_none")]
	pub socket: Option<String>,
	#[serde(skip_serializing_if = "Option::is_none")]
	pub authorization: Option<String>,
}

#[derive(Debug)]
pub enum Error {
	Invalid(String),
	Volume(sd_veracrypt::Error),
	Luks(sd_luks::Error),
	Io(io::Error),
}

impl std::fmt::Display for Error {
	fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
		match self {
			Self::Invalid(message) => write!(f, "{message}"),
			Self::Volume(error) => write!(f, "{error}"),
			Self::Luks(error) => write!(f, "{error}"),
			Self::Io(error) => write!(f, "{error}"),
		}
	}
}

impl From<sd_veracrypt::Error> for Error {
	fn from(error: sd_veracrypt::Error) -> Self {
		Self::Volume(error)
	}
}
impl From<sd_luks::Error> for Error {
	fn from(error: sd_luks::Error) -> Self {
		Self::Luks(error)
	}
}
impl From<io::Error> for Error {
	fn from(error: io::Error) -> Self {
		Self::Io(error)
	}
}

pub type Result<T> = std::result::Result<T, Error>;

struct Opened {
	summary: Summary,
	/// For a disk, the system's name for it, to notice it going away.
	device: Option<String>,
	fs: Arc<dyn Filesystem>,
	server: webdav::Server,
	dir: PathBuf,
	progress: Option<Arc<sd_archives::Progress>>,
	/// Counts what its drive sends.
	opening: Arc<Opening>,
}

impl Opened {
	fn summary(&self) -> Summary {
		let mut summary = self.summary.clone();
		if let Some(progress) = &self.progress {
			summary.reading = progress.reading();
			summary.size = Some(progress.size());
			summary.incomplete = progress.failed();
		}
		summary
	}
}

/// A container's decrypted bytes as the device its filesystem is read from.
enum VolumeDevice {
	VeraCrypt(Volume<Box<dyn BlockSource>>),
	Luks(sd_luks::Volume<Box<dyn BlockSource>>),
}

fn veracrypt_io(error: sd_veracrypt::Error) -> io::Error {
	match error {
		sd_veracrypt::Error::Io(error) => error,
		sd_veracrypt::Error::ReadOnly => io::ErrorKind::ReadOnlyFilesystem.into(),
		other => io::Error::other(other),
	}
}

fn luks_io(error: sd_luks::Error) -> io::Error {
	match error {
		sd_luks::Error::Io(error) => error,
		sd_luks::Error::ReadOnly => io::ErrorKind::ReadOnlyFilesystem.into(),
		other => io::Error::other(other),
	}
}

impl Device for VolumeDevice {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		match self {
			Self::VeraCrypt(volume) => volume.read_at(offset, buf).map_err(veracrypt_io),
			Self::Luks(volume) => volume.read_at(offset, buf).map_err(luks_io),
		}
	}

	fn write_at(&self, offset: u64, data: &[u8]) -> io::Result<()> {
		match self {
			Self::VeraCrypt(volume) => volume.write_at(offset, data).map_err(veracrypt_io),
			Self::Luks(volume) => volume.write_at(offset, data).map_err(luks_io),
		}
	}

	fn len(&self) -> u64 {
		match self {
			Self::VeraCrypt(volume) => volume.len(),
			Self::Luks(volume) => volume.len(),
		}
	}

	fn is_writable(&self) -> bool {
		match self {
			Self::VeraCrypt(volume) => !volume.is_read_only(),
			Self::Luks(volume) => !volume.is_read_only(),
		}
	}

	fn flush(&self) -> io::Result<()> {
		match self {
			Self::VeraCrypt(volume) => volume.flush().map_err(veracrypt_io),
			Self::Luks(volume) => volume.flush().map_err(luks_io),
		}
	}

	fn prefetch(&self, offset: u64, len: u64) {
		match self {
			Self::VeraCrypt(volume) => volume.prefetch(offset, len),
			Self::Luks(volume) => volume.prefetch(offset, len),
		}
	}
}

/// The same id for the same file each time it's opened in this run.
fn id_for(path: &Path) -> Uuid {
	const NAMESPACE: Uuid = Uuid::from_u128(0x5d2c_8c6b_6f4b_4a0e_9a3c_7d1e_2b9f_4c11);
	Uuid::new_v5(&NAMESPACE, path.to_string_lossy().as_bytes())
}

/// What's opened: a container file, a partition or disk, or a container
/// file in a drive.
pub enum Target {
	File(PathBuf),
	Disk(String),
	/// A file in an opened drive, read through the drive's socket.
	InDrive { drive: String, socket: PathBuf, authorization: String, path: String },
}

/// Where a volume's encrypted bytes come from, before it's opened.
enum Origin {
	File(PathBuf),
	Disk(DiskCandidate),
	Drive(sd_vault_client::VaultClient, String),
	/// In a container this process has open.
	Inside(Arc<dyn Filesystem>, String),
}

/// The volume in `source`: LUKS has a header anyone can recognise;
/// VeraCrypt looks random.
fn open_volume(
	source: Box<dyn BlockSource>,
	password: &[u8],
	pim: u32,
	read_only: bool,
) -> Result<(VolumeDevice, (String, String, String, bool))> {
	if sd_luks::is_luks(&*source) {
		let volume = sd_luks::Volume::open(source, password, read_only)?;
		let info = volume.info();
		let info = (format!("LUKS{}", info.version), info.cipher.clone(), info.kdf.clone(), false);
		return Ok((VolumeDevice::Luks(volume), info));
	}
	let volume = Volume::open(source, password, &OpenOptions { pim, hash: None, read_only })?;
	let info = (
		"VeraCrypt".to_string(),
		volume.encryption_name().to_string(),
		volume.hash().name().to_string(),
		volume.is_hidden(),
	);
	Ok((VolumeDevice::VeraCrypt(volume), info))
}

/// 256 random bits, as text.
fn random_password() -> String {
	let bytes: [u8; 32] = rand::random();
	base64::engine::general_purpose::URL_SAFE_NO_PAD.encode(bytes)
}

#[derive(Default)]
pub struct Containers {
	open: HashMap<Uuid, Opened>,
}

impl Containers {
	/// Open `target` with its password and serve its files on a socket in
	/// `dir` (a private folder the service made for it).
	/// An archive has no password, and is read only.
	pub async fn open(
		&mut self,
		target: Target,
		password: String,
		pim: u32,
		read_only: bool,
		dir: PathBuf,
		archive: bool,
		opening: Arc<Opening>,
	) -> Result<Summary> {
		let read_only = read_only || archive;
		let (path, name, device, drive, from) = match &target {
			Target::File(path) => {
				let path = std::fs::canonicalize(path)?;
				if !path.is_file() {
					return Err(Error::Invalid(format!("{} is not a file", path.display())));
				}
				let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
				(path.to_string_lossy().into_owned(), name, None, None, Origin::File(path))
			}
			Target::Disk(device) => {
				let wanted = device.clone();
				let candidate = tokio::task::spawn_blocking(sd_disks::list)
					.await
					.map_err(|e| Error::Invalid(e.to_string()))??
					.into_iter()
					.find(|disk| disk.device == wanted)
					.ok_or_else(|| Error::Invalid(format!("{device} isn't a disk PrivateDrive can open")))?;
				(candidate.path(), candidate.name.clone(), Some(candidate.device.clone()), None, Origin::Disk(candidate))
			}
			Target::InDrive { drive, socket, authorization, path } => {
				let client = sd_vault_client::VaultClient::with_authorization(socket.clone(), authorization);
				let path = sd_vault_client::normalize(path);
				let name = path.rsplit('/').next().unwrap_or_default().to_string();
				let origin = match Uuid::parse_str(drive).ok().and_then(|id| self.open.get(&id)) {
					Some(outer) => {
						let before = outer.opening.sent();
						*opening.through.lock().unwrap_or_else(|poisoned| poisoned.into_inner()) = Some((outer.opening.clone(), before));
						Origin::Inside(outer.fs.clone(), path.clone())
					}
					None => Origin::Drive(client, path.clone()),
				};
				(path, name, None, Some(drive.clone()), origin)
			}
		};
		let id = match &drive {
			Some(drive) => id_for(Path::new(&format!("drive:{drive}:{path}"))),
			None => id_for(Path::new(&path)),
		};
		if let Some(opened) = self.open.get(&id) {
			let _ = std::fs::remove_dir(&dir);
			return Ok(opened.summary());
		}
		// Key derivation and the filesystem's first reads are blocking work.
		let runtime = tokio::runtime::Handle::current();
		let file_name = name.clone();
		let counted = opening.clone();
		let (fs, volume_info, progress) = tokio::task::spawn_blocking(move || -> Result<_> {
			let (source, writable): (Box<dyn BlockSource>, bool) = match from {
				Origin::File(path) => {
					let writable = !read_only && std::fs::OpenOptions::new().write(true).open(&path).is_ok();
					let file = std::fs::File::options().read(true).write(writable).open(&path)?;
					(Box::new(file), writable)
				}
				Origin::Drive(client, path) => (Box::new(Remote::open(client, &path, runtime, opening.clone())?), false),
				Origin::Inside(fs, path) => {
					let entry = fs.stat(&path)?;
					if entry.is_dir {
						return Err(Error::Invalid(format!("{path} is a folder")));
					}
					(Box::new(Inside { fs, path, len: entry.size, opening: opening.clone() }), false)
				}
				Origin::Disk(candidate) => match sd_disks::open(&candidate, !read_only) {
					Ok(source) => (source, !read_only),
					// A write-protected card or disk: read it.
					Err(error) if !read_only && error.kind() == io::ErrorKind::ReadOnlyFilesystem => {
						(sd_disks::open(&candidate, false)?, false)
					}
					Err(error) => return Err(error.into()),
				},
			};
			if archive {
				let opened = sd_archives::open(source, &file_name, &|done, total| {
					opening.done.store(done, Ordering::Relaxed);
					opening.total.store(total, Ordering::Relaxed);
				})?;
				let format = if opened.fs.kind() == sd_diskfs::Kind::Mail { "Mailbox" } else { "Zip archive" };
				return Ok((opened.fs, (format.into(), String::new(), String::new(), false), opened.progress));
			}
			let opened = open_volume(source, password.as_bytes(), pim, !writable);
			drop(password);
			let (device, info) = opened?;
			let fs = sd_diskfs::open(Arc::new(device))?;
			Ok((fs, info, None))
		})
		.await
		.map_err(|e| Error::Invalid(e.to_string()))??;
		let socket = dir.join("vault.sock");
		let _ = tokio::fs::remove_file(&socket).await;
		// The decrypted files go only to who presents this.
		let authorization = format!(
			"Basic {}",
			base64::engine::general_purpose::STANDARD.encode(format!("privatedrive:{}", random_password()))
		);
		let server = webdav::serve(&socket, fs.clone(), authorization.clone())?;
		let (format, encryption, hash, hidden) = volume_info;
		let summary = Summary {
			id,
			name,
			path,
			format,
			filesystem: fs.kind().name().to_string(),
			writable: fs.is_writable(),
			encryption,
			hash,
			hidden,
			disk: device.is_some(),
			drive,
			archive,
			reading: None,
			size: None,
			incomplete: false,
			socket: Some(socket.to_string_lossy().into_owned()),
			authorization: Some(authorization),
		};
		let opened = Opened { summary, device, fs, server, dir, progress, opening: counted };
		let summary = opened.summary();
		self.open.insert(id, opened);
		Ok(summary)
	}

	/// The partitions and disks that may be encrypted, but aren't open.
	pub async fn disks(&self) -> Result<Vec<DiskCandidate>> {
		let found = tokio::task::spawn_blocking(sd_disks::list)
			.await
			.map_err(|e| Error::Invalid(e.to_string()))??;
		Ok(found
			.into_iter()
			.filter(|disk| !self.open.contains_key(&id_for(Path::new(&disk.path()))))
			.collect())
	}

	/// The open containers. A disk that's gone (unplugged) is forgotten:
	/// there's nothing left to write to.
	pub async fn list(&mut self) -> Vec<Summary> {
		let gone: Vec<Uuid> = self
			.open
			.values()
			.filter(|o| o.device.as_deref().is_some_and(|device| !sd_disks::is_present(device)))
			.map(|o| o.summary.id)
			.collect();
		for id in gone {
			if let Some(opened) = self.open.remove(&id) {
				let _ = finish(opened).await;
			}
		}
		let mut open: Vec<_> = self.open.values().map(Opened::summary).collect();
		open.sort_by(|a, b| a.name.cmp(&b.name));
		open
	}

	/// Close a container: its server stops and every connection ends, then
	/// its filesystem is unmounted (marked clean, the journal checkpointed,
	/// the device flushed), and its socket goes. Once this returns, nothing
	/// more is written: a disk can be unplugged.
	pub async fn close(&mut self, id: Uuid) -> Result<()> {
		match self.open.remove(&id) {
			Some(opened) => finish(opened).await,
			None => Ok(()),
		}
	}

	pub async fn close_all(&mut self) {
		for (_, opened) in self.open.drain() {
			let _ = finish(opened).await;
		}
	}
}

async fn finish(opened: Opened) -> Result<()> {
	opened.server.stop().await;
	let fs = opened.fs;
	let closed = tokio::task::spawn_blocking(move || fs.close()).await.map_err(|e| Error::Invalid(e.to_string()));
	let _ = tokio::fs::remove_dir_all(&opened.dir).await;
	closed??;
	Ok(())
}
