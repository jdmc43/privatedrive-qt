//! # The vault as the shell's file system
//!
//! [`VaultFs`] is what the shell sees at `/vault`: an opened drive, read and
//! written through its vault client. Nothing is mounted and nothing touches
//! the disk: reads fetch byte ranges as they're needed, and a file being
//! written is kept in memory and uploaded when it's flushed or closed.
//!
//! The file-system interface is synchronous and the client isn't, so every
//! call is handed to a small runtime of its own and waited for.

use std::{
	future::Future,
	io,
	path::{Path, PathBuf},
	pin::Pin,
	sync::Arc,
	task::{Context, Poll},
};

use bytes::Bytes;
use futures::future::BoxFuture;
use sd_vault_client::{VaultClient, VaultEntry, VaultError};
use tokio::io::{AsyncRead, AsyncSeek, AsyncWrite, ReadBuf};
use virtual_fs::{
	DirEntry, FileOpener, FileSystem, FileType, FsError, Metadata, OpenOptions, OpenOptionsConfig,
	ReadDir, VirtualFile,
};

/// How much a read fetches at once.
const CHUNK: u64 = 1024 * 1024;
/// The marker every vault holds at its root; not a file anyone made.
const MARKER: &str = ".privatedrive-vault";

/// Runs the client's calls for code that can't await them.
#[derive(Debug)]
struct Bridge {
	runtime: tokio::runtime::Runtime,
}

impl Bridge {
	fn new() -> Self {
		Self {
			runtime: tokio::runtime::Builder::new_multi_thread()
				.worker_threads(2)
				.thread_name("vault-fs")
				.enable_all()
				.build()
				.expect("a runtime for the vault file system"),
		}
	}

	fn run<F>(&self, future: F) -> F::Output
	where
		F: Future + Send + 'static,
		F::Output: Send + 'static,
	{
		let (sender, receiver) = std::sync::mpsc::channel();
		self.runtime.spawn(async move {
			let _ = sender.send(future.await);
		});
		receiver.recv().expect("the vault file system's runtime stopped")
	}
}

/// An opened drive as a file system.
#[derive(Debug, Clone)]
pub struct VaultFs {
	client: VaultClient,
	bridge: Arc<Bridge>,
}

impl VaultFs {
	pub fn new(client: VaultClient) -> Self {
		Self {
			client,
			bridge: Arc::new(Bridge::new()),
		}
	}

	fn stat(&self, path: &Path) -> Result<Option<VaultEntry>, FsError> {
		let client = self.client.clone();
		let path = vault_path(path);
		self.bridge
			.run(async move { client.stat(&path).await })
			.map_err(fs_error)
	}
}

/// A path the shell gives, relative to the mount, as a vault path.
fn vault_path(path: &Path) -> String {
	sd_vault_client::normalize(&path.to_string_lossy())
}

fn fs_error(error: VaultError) -> FsError {
	match error {
		VaultError::NotFound(_) => FsError::EntryNotFound,
		VaultError::Exists(_) => FsError::AlreadyExists,
		VaultError::Connection(_) => FsError::NotConnected,
		VaultError::Status { status: 403, .. } => FsError::PermissionDenied,
		_ => FsError::IOError,
	}
}

fn nanos(entry: &VaultEntry) -> u64 {
	entry
		.modified
		.and_then(|time| time.timestamp_nanos_opt())
		.map(|n| n.max(0) as u64)
		.unwrap_or(0)
}

fn metadata(entry: &VaultEntry) -> Metadata {
	let time = nanos(entry);
	Metadata {
		ft: FileType {
			dir: entry.is_dir,
			file: !entry.is_dir,
			..Default::default()
		},
		accessed: time,
		created: time,
		modified: time,
		len: entry.size,
	}
}

fn root_metadata() -> Metadata {
	Metadata {
		ft: FileType {
			dir: true,
			..Default::default()
		},
		accessed: 0,
		created: 0,
		modified: 0,
		len: 0,
	}
}

impl FileSystem for VaultFs {
	fn readlink(&self, _path: &Path) -> virtual_fs::Result<PathBuf> {
		Err(FsError::InvalidInput)
	}

	fn read_dir(&self, path: &Path) -> virtual_fs::Result<ReadDir> {
		let client = self.client.clone();
		let dir = vault_path(path);
		let listed = self
			.bridge
			.run(async move { client.list(&dir).await })
			.map_err(fs_error)?;
		let at_root = vault_path(path) == "/";
		let entries = listed
			.iter()
			.filter(|entry| !(at_root && entry.name == MARKER))
			.map(|entry| DirEntry {
				path: path.join(&entry.name),
				metadata: Ok(metadata(entry)),
			})
			.collect();
		Ok(ReadDir::new(entries))
	}

	fn create_dir(&self, path: &Path) -> virtual_fs::Result<()> {
		let client = self.client.clone();
		let dir = vault_path(path);
		self.bridge
			.run(async move { client.mkdir(&dir).await })
			.map_err(fs_error)
	}

	fn remove_dir(&self, path: &Path) -> virtual_fs::Result<()> {
		let client = self.client.clone();
		let dir = vault_path(path);
		if dir == "/" {
			return Err(FsError::PermissionDenied);
		}
		self.bridge
			.run(async move {
				let entry = client.stat(&dir).await?;
				match entry {
					None => Err(VaultError::NotFound(dir)),
					Some(entry) if !entry.is_dir => Err(VaultError::Protocol("not a folder".into())),
					Some(_) if !client.list(&dir).await?.is_empty() => {
						Err(VaultError::Status { status: 409, what: dir })
					}
					Some(_) => client.delete(&dir).await,
				}
			})
			.map_err(|error| match error {
				VaultError::Status { status: 409, .. } => FsError::DirectoryNotEmpty,
				VaultError::Protocol(_) => FsError::BaseNotDirectory,
				other => fs_error(other),
			})
	}

	fn rename<'a>(&'a self, from: &'a Path, to: &'a Path) -> BoxFuture<'a, virtual_fs::Result<()>> {
		let client = self.client.clone();
		let (from, to) = (vault_path(from), vault_path(to));
		Box::pin(async move {
			// POSIX rename replaces what's at the destination.
			client.rename(&from, &to, true).await.map_err(fs_error)
		})
	}

	fn metadata(&self, path: &Path) -> virtual_fs::Result<Metadata> {
		if vault_path(path) == "/" {
			return Ok(root_metadata());
		}
		self.stat(path)?
			.map(|entry| metadata(&entry))
			.ok_or(FsError::EntryNotFound)
	}

	fn symlink_metadata(&self, path: &Path) -> virtual_fs::Result<Metadata> {
		self.metadata(path)
	}

	fn remove_file(&self, path: &Path) -> virtual_fs::Result<()> {
		let entry = self.stat(path)?.ok_or(FsError::EntryNotFound)?;
		if entry.is_dir {
			return Err(FsError::NotAFile);
		}
		let client = self.client.clone();
		self.bridge
			.run(async move { client.delete(&entry.path).await })
			.map_err(fs_error)
	}

	fn new_open_options(&self) -> OpenOptions<'_> {
		OpenOptions::new(self)
	}
}

impl FileOpener for VaultFs {
	fn open(
		&self,
		path: &Path,
		conf: &OpenOptionsConfig,
	) -> virtual_fs::Result<Box<dyn VirtualFile + Send + Sync + 'static>> {
		let existing = self.stat(path)?;
		if let Some(entry) = &existing {
			if entry.is_dir {
				return Err(FsError::NotAFile);
			}
			if conf.create_new {
				return Err(FsError::AlreadyExists);
			}
		} else if !(conf.create || conf.create_new) {
			return Err(FsError::EntryNotFound);
		}

		let replacing = existing.is_none() || conf.truncate;
		let file = VaultFile {
			fs: self.clone(),
			path: vault_path(path),
			size: if replacing { 0 } else { existing.as_ref().map(|e| e.size).unwrap_or(0) },
			modified: existing.as_ref().map(nanos).unwrap_or(0),
			position: 0,
			append: conf.append,
			writable: conf.write || conf.append || conf.truncate || existing.is_none(),
			chunk: None,
			// A new or truncated file starts empty (and is saved even if
			// nothing is written, as `touch` and `> file` expect). An existing
			// one is loaded only when first written: tools open files for
			// writing that they only read.
			buffer: replacing.then(Vec::new),
			dirty: replacing,
		};
		Ok(Box::new(file))
	}
}

/// An open file in the vault.
#[derive(Debug)]
struct VaultFile {
	fs: VaultFs,
	path: String,
	size: u64,
	modified: u64,
	position: u64,
	append: bool,
	writable: bool,
	/// The range last fetched, while reading.
	chunk: Option<(u64, Bytes)>,
	/// The whole file, once it's being written.
	buffer: Option<Vec<u8>>,
	dirty: bool,
}

impl VaultFile {
	/// The file's contents in memory, to write into.
	fn buffer(&mut self) -> io::Result<&mut Vec<u8>> {
		if !self.writable {
			return Err(io::Error::from(io::ErrorKind::PermissionDenied));
		}
		if self.buffer.is_none() {
			let client = self.fs.client.clone();
			let path = self.path.clone();
			let contents = self
				.fs
				.bridge
				.run(async move { client.read(&path, None).await })
				.map_err(|e| io::Error::other(e.to_string()))?;
			self.size = contents.len() as u64;
			self.buffer = Some(contents.to_vec());
			self.chunk = None;
		}
		Ok(self.buffer.as_mut().expect("loaded above"))
	}

	fn upload(&mut self) -> io::Result<()> {
		if !self.dirty {
			return Ok(());
		}
		let Some(buffer) = &self.buffer else {
			return Ok(());
		};
		let client = self.fs.client.clone();
		let (path, contents) = (self.path.clone(), buffer.clone());
		self.fs
			.bridge
			.run(async move { client.write(&path, contents).await })
			.map_err(|e| io::Error::other(e.to_string()))?;
		self.dirty = false;
		Ok(())
	}
}

impl Drop for VaultFile {
	fn drop(&mut self) {
		if let Err(error) = self.upload() {
			tracing::warn!(%error, "a file written in the vault shell was not saved");
		}
	}
}

impl AsyncRead for VaultFile {
	fn poll_read(
		mut self: Pin<&mut Self>,
		_cx: &mut Context<'_>,
		out: &mut ReadBuf<'_>,
	) -> Poll<io::Result<()>> {
		let this = &mut *self;
		if let Some(buffer) = &this.buffer {
			let start = (this.position as usize).min(buffer.len());
			let count = out.remaining().min(buffer.len() - start);
			out.put_slice(&buffer[start..start + count]);
			this.position += count as u64;
			return Poll::Ready(Ok(()));
		}
		if this.position >= this.size || out.remaining() == 0 {
			return Poll::Ready(Ok(()));
		}
		let cached = this
			.chunk
			.as_ref()
			.is_some_and(|(start, bytes)| this.position >= *start && this.position < start + bytes.len() as u64);
		if !cached {
			let end = (this.position + CHUNK).min(this.size);
			let client = this.fs.client.clone();
			let (path, start) = (this.path.clone(), this.position);
			let bytes = this
				.fs
				.bridge
				.run(async move { client.read(&path, Some(start..end)).await })
				.map_err(|e| io::Error::other(e.to_string()))?;
			this.chunk = Some((start, bytes));
		}
		let (start, bytes) = this.chunk.as_ref().expect("fetched above");
		let offset = (this.position - start) as usize;
		let count = out.remaining().min(bytes.len() - offset);
		out.put_slice(&bytes[offset..offset + count]);
		this.position += count as u64;
		Poll::Ready(Ok(()))
	}
}

impl AsyncWrite for VaultFile {
	fn poll_write(mut self: Pin<&mut Self>, _cx: &mut Context<'_>, data: &[u8]) -> Poll<io::Result<usize>> {
		let this = &mut *self;
		let (append, position) = (this.append, this.position as usize);
		let buffer = match this.buffer() {
			Ok(buffer) => buffer,
			Err(error) => return Poll::Ready(Err(error)),
		};
		let start = if append { buffer.len() } else { position };
		if buffer.len() < start {
			buffer.resize(start, 0);
		}
		let overlap = (buffer.len() - start).min(data.len());
		buffer[start..start + overlap].copy_from_slice(&data[..overlap]);
		buffer.extend_from_slice(&data[overlap..]);
		let end = (start + data.len()) as u64;
		this.size = buffer.len() as u64;
		this.position = end;
		this.dirty = true;
		Poll::Ready(Ok(data.len()))
	}

	fn poll_flush(mut self: Pin<&mut Self>, _cx: &mut Context<'_>) -> Poll<io::Result<()>> {
		Poll::Ready(self.upload())
	}

	fn poll_shutdown(mut self: Pin<&mut Self>, _cx: &mut Context<'_>) -> Poll<io::Result<()>> {
		Poll::Ready(self.upload())
	}
}

impl AsyncSeek for VaultFile {
	fn start_seek(mut self: Pin<&mut Self>, position: io::SeekFrom) -> io::Result<()> {
		let target = match position {
			io::SeekFrom::Start(offset) => offset as i64,
			io::SeekFrom::End(offset) => self.size as i64 + offset,
			io::SeekFrom::Current(offset) => self.position as i64 + offset,
		};
		if target < 0 {
			return Err(io::Error::from(io::ErrorKind::InvalidInput));
		}
		self.position = target as u64;
		Ok(())
	}

	fn poll_complete(self: Pin<&mut Self>, _cx: &mut Context<'_>) -> Poll<io::Result<u64>> {
		Poll::Ready(Ok(self.position))
	}
}

impl VirtualFile for VaultFile {
	fn last_accessed(&self) -> u64 {
		self.modified
	}

	fn last_modified(&self) -> u64 {
		self.modified
	}

	fn created_time(&self) -> u64 {
		self.modified
	}

	fn size(&self) -> u64 {
		self.size
	}

	fn set_len(&mut self, new_size: u64) -> virtual_fs::Result<()> {
		let buffer = self.buffer().map_err(|_| FsError::PermissionDenied)?;
		buffer.resize(new_size as usize, 0);
		self.size = new_size;
		self.dirty = true;
		Ok(())
	}

	fn unlink(&mut self) -> virtual_fs::Result<()> {
		self.dirty = false;
		self.buffer = None;
		let client = self.fs.client.clone();
		let path = self.path.clone();
		self.fs
			.bridge
			.run(async move { client.delete(&path).await })
			.map_err(fs_error)
	}

	fn poll_read_ready(self: Pin<&mut Self>, _cx: &mut Context<'_>) -> Poll<io::Result<usize>> {
		let remaining = match &self.buffer {
			Some(buffer) => (buffer.len() as u64).saturating_sub(self.position),
			None => self.size.saturating_sub(self.position),
		};
		Poll::Ready(Ok(remaining as usize))
	}

	fn poll_write_ready(self: Pin<&mut Self>, _cx: &mut Context<'_>) -> Poll<io::Result<usize>> {
		Poll::Ready(Ok(64 * 1024))
	}
}
