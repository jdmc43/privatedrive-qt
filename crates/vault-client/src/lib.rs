//! # Vault client
//!
//! Talks to an opened drive: rclone serving the decrypted vault over WebDAV
//! on a Unix socket in a private directory of the memory data directory
//! (see `sd_core::service::drives::open`). Nothing is mounted, so Finder, Spotlight and other
//! apps never see the files; PrivateDrive reads and writes them through
//! this client.
//!
//! Paths are vault-relative and absolute: `/`, `/docs/notes.txt`.

use std::{ops::Range, path::PathBuf};

use bytes::Bytes;
use chrono::{DateTime, Utc};
use percent_encoding::{percent_decode_str, utf8_percent_encode, AsciiSet, CONTROLS};
use reqwest::{header::CONTENT_LENGTH, Method, StatusCode};

/// The socket an opened drive is served on, under the data directory.
pub fn socket_path(data_dir: &std::path::Path, drive_simple_id: &str) -> PathBuf {
	data_dir.join("vaults").join(drive_simple_id).join("vault.sock")
}

/// What a path segment can't hold unescaped in a URL.
const SEGMENT: &AsciiSet = &CONTROLS
	.add(b' ')
	.add(b'"')
	.add(b'#')
	.add(b'%')
	.add(b'/')
	.add(b'<')
	.add(b'>')
	.add(b'?')
	.add(b'[')
	.add(b'\\')
	.add(b']')
	.add(b'^')
	.add(b'`')
	.add(b'{')
	.add(b'|')
	.add(b'}');

/// The host part of every URL; the socket decides where it goes.
const ORIGIN: &str = "http://vault";

#[derive(Debug, thiserror::Error)]
pub enum VaultError {
	#[error("not found: {0}")]
	NotFound(String),
	#[error("already exists: {0}")]
	Exists(String),
	#[error("the vault answered {status} for {what}")]
	Status { status: u16, what: String },
	#[error("the vault isn't reachable: {0}")]
	Connection(String),
	#[error("unreadable answer from the vault: {0}")]
	Protocol(String),
}

pub type Result<T> = std::result::Result<T, VaultError>;

/// A file or folder in a vault.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct VaultEntry {
	/// Vault-relative, starting with `/`; folders without a trailing `/`.
	pub path: String,
	pub name: String,
	pub is_dir: bool,
	pub size: u64,
	pub modified: Option<DateTime<Utc>>,
}

#[derive(Debug, Clone)]
pub struct VaultClient {
	http: reqwest::Client,
	socket: PathBuf,
	control: Option<std::sync::Arc<Control>>,
}

/// rclone's remote control, when the server is rclone and offers it: it
/// deletes a whole folder with the storage's own purge (one request to
/// Google Drive, Dropbox, OneDrive or Box; many at once elsewhere) where
/// WebDAV removes every file and folder one by one.
#[derive(Debug)]
struct Control {
	remote: RemoteControl,
	/// The served remote, as rclone names it (`name:`).
	fs: String,
}

impl Control {
	async fn call(&self, method: &str, input: serde_json::Value) -> Result<()> {
		self.remote.call(method, input).await.map(drop)
	}
}

/// rclone's remote control on its socket, answering to the password whose
/// `Authorization` header is given.
#[derive(Debug, Clone)]
pub struct RemoteControl {
	http: reqwest::Client,
	authorization: String,
}

impl RemoteControl {
	pub fn new(socket: PathBuf, authorization: String) -> Self {
		let http = reqwest::Client::builder()
			.unix_socket(socket)
			.build()
			.expect("an HTTP client for a Unix socket");
		Self { http, authorization }
	}

	/// Call `method` (as `vfs/stats`) with `input`, for its answer.
	pub async fn call(&self, method: &str, input: serde_json::Value) -> Result<serde_json::Value> {
		let response = self
			.http
			.post(format!("http://localhost/{method}"))
			.header("Content-Type", "application/json")
			.header("Authorization", &self.authorization)
			.body(input.to_string())
			.send()
			.await
			.map_err(|e| VaultError::Connection(format!("{method}: {e}")))?;
		if response.status().is_success() {
			let body = response.text().await.map_err(|e| VaultError::Connection(e.to_string()))?;
			return Ok(serde_json::from_str(&body).unwrap_or(serde_json::Value::Null));
		}
		let status = response.status().as_u16();
		let body = response.text().await.unwrap_or_default();
		let error = serde_json::from_str::<serde_json::Value>(&body)
			.ok()
			.and_then(|v| v.get("error").and_then(|e| e.as_str()).map(str::to_string))
			.unwrap_or(body);
		Err(VaultError::Status { status, what: format!("{method}: {error}") })
	}
}

impl VaultClient {
	pub fn new(socket: PathBuf) -> Self {
		let http = reqwest::Client::builder()
			.unix_socket(socket.clone())
			.build()
			.expect("an HTTP client for a Unix socket");
		Self { http, socket, control: None }
	}

	/// Also reach rclone's remote control at `socket`, serving remote `fs`,
	/// presenting `authorization` (its `Authorization` header): deletes then
	/// run on rclone's side.
	pub fn with_control(mut self, socket: PathBuf, fs: String, authorization: String) -> Self {
		let remote = RemoteControl::new(socket, authorization);
		self.control = Some(std::sync::Arc::new(Control { remote, fs }));
		self
	}

	/// A client for a server that wants a password: `authorization` is the
	/// `Authorization` header it makes, sent with every request.
	pub fn with_authorization(socket: PathBuf, authorization: &str) -> Self {
		let mut headers = reqwest::header::HeaderMap::new();
		let mut value = reqwest::header::HeaderValue::from_str(authorization)
			.expect("an Authorization header of plain text");
		value.set_sensitive(true);
		headers.insert(reqwest::header::AUTHORIZATION, value);
		let http = reqwest::Client::builder()
			.unix_socket(socket.clone())
			.default_headers(headers)
			.build()
			.expect("an HTTP client for a Unix socket");
		Self { http, socket, control: None }
	}

	pub fn socket(&self) -> &std::path::Path {
		&self.socket
	}

	/// The entries directly inside `dir`.
	pub async fn list(&self, dir: &str) -> Result<Vec<VaultEntry>> {
		let dir = normalize(dir);
		let mut entries = self.propfind(&dir, "1").await?;
		entries.retain(|entry| entry.path != dir);
		entries.sort_by(|a, b| a.name.cmp(&b.name));
		Ok(entries)
	}

	/// One entry, or `None` when nothing is there.
	pub async fn stat(&self, path: &str) -> Result<Option<VaultEntry>> {
		let path = normalize(path);
		match self.propfind(&path, "0").await {
			Ok(mut entries) => Ok(entries.pop()),
			Err(VaultError::NotFound(_)) => Ok(None),
			Err(error) => Err(error),
		}
	}

	/// A file's contents, or the bytes in `range`.
	pub async fn read(&self, path: &str, range: Option<Range<u64>>) -> Result<Bytes> {
		let response = self.get(path, range).await?;
		response
			.bytes()
			.await
			.map_err(|e| VaultError::Connection(e.to_string()))
	}

	/// A file's contents as they arrive, for streaming to a viewer.
	pub async fn get(&self, path: &str, range: Option<Range<u64>>) -> Result<reqwest::Response> {
		let path = normalize(path);
		let mut request = self.http.get(url(&path));
		if let Some(range) = range {
			if range.end <= range.start {
				return Err(VaultError::Protocol("empty range".into()));
			}
			request = request.header("Range", format!("bytes={}-{}", range.start, range.end - 1));
		}
		let response = send(request, &path).await?;
		check(response, &path).await
	}

	/// Write a whole file, replacing what's there.
	pub async fn write(&self, path: &str, body: impl Into<reqwest::Body>) -> Result<()> {
		let path = normalize(path);
		let response = send(self.http.put(url(&path)).body(body), &path).await?;
		check(response, &path).await.map(drop)
	}

	/// Upload a local file, streamed. Returns the bytes sent.
	pub async fn upload(&self, path: &str, local: &std::path::Path) -> Result<u64> {
		self.upload_with_progress(path, local, Progress::none()).await
	}

	/// [`upload`](Self::upload), telling `progress` how many bytes each
	/// piece read and sent on holds.
	pub async fn upload_with_progress(&self, path: &str, local: &std::path::Path, progress: Progress) -> Result<u64> {
		use futures_util::StreamExt;
		let file = tokio::fs::File::open(local)
			.await
			.map_err(|e| VaultError::Connection(format!("{}: {e}", local.display())))?;
		let metadata = file.metadata().await
			.map_err(|e| VaultError::Connection(format!("{}: {e}", local.display())))?;
		if !metadata.is_file() {
			return Err(VaultError::Protocol(format!("{} is not a regular file", local.display())));
		}
		let size = metadata.len();
		use tokio::io::AsyncReadExt;
		let stream = tokio_util::io::ReaderStream::new(file.take(size)).inspect(move |chunk| {
			if let Ok(chunk) = chunk {
				progress(chunk.len() as u64);
			}
		});
		self.write_stream(path, size, reqwest::Body::wrap_stream(stream)).await?;
		Ok(size)
	}

	/// Download a file to a local path, streamed: written beside it and
	/// renamed into place once complete. Returns the bytes received.
	pub async fn download(&self, path: &str, local: &std::path::Path) -> Result<u64> {
		self.download_with_progress(path, local, Progress::none()).await
	}

	/// [`download`](Self::download), telling `progress` how many bytes
	/// each piece written holds.
	pub async fn download_with_progress(&self, path: &str, local: &std::path::Path, progress: Progress) -> Result<u64> {
		use futures_util::StreamExt;
		use tokio::io::AsyncWriteExt;
		let local_error = |e: std::io::Error| VaultError::Connection(format!("{}: {e}", local.display()));
		let response = self.get(path, None).await?;
		let partial = local.with_file_name(format!(
			".sd-{}.sdpart",
			local.file_name().and_then(|n| n.to_str()).unwrap_or("download")
		));
		let mut file = tokio::fs::OpenOptions::new()
			.write(true)
			.create_new(true)
			.open(&partial)
			.await
			.map_err(local_error)?;
		let mut stream = response.bytes_stream();
		let mut total = 0u64;
		let result: Result<()> = async {
			while let Some(chunk) = stream.next().await {
				let chunk = chunk.map_err(|e| VaultError::Connection(e.to_string()))?;
				file.write_all(&chunk).await.map_err(local_error)?;
				total += chunk.len() as u64;
				progress(chunk.len() as u64);
			}
			file.flush().await.map_err(local_error)?;
			file.sync_all().await.map_err(local_error)?;
			tokio::fs::rename(&partial, local).await.map_err(local_error)
		}
		.await;
		if result.is_err() {
			let _ = tokio::fs::remove_file(&partial).await;
		}
		result.map(|()| total)
	}

	/// Copy a file from this vault to `path` in `other`, streamed.
	pub async fn send_to(&self, path: &str, other: &VaultClient, to: &str) -> Result<u64> {
		self.send_to_with_progress(path, other, to, Progress::none()).await
	}

	/// [`send_to`](Self::send_to), telling `progress` how many bytes each
	/// piece passed on holds.
	pub async fn send_to_with_progress(&self, path: &str, other: &VaultClient, to: &str, progress: Progress) -> Result<u64> {
		use futures_util::StreamExt;
		let response = self.get(path, None).await?;
		let size = match response.content_length() {
			Some(size) => size,
			// A server may send a chunked GET despite knowing the file size.
			None => self.stat(path).await?
				.filter(|entry| !entry.is_dir)
				.ok_or_else(|| VaultError::NotFound(path.to_string()))?.size,
		};
		let stream = response.bytes_stream().inspect(move |chunk| {
			if let Ok(chunk) = chunk {
				progress(chunk.len() as u64);
			}
		});
		other.write_stream(to, size, reqwest::Body::wrap_stream(stream)).await?;
		Ok(size)
	}

	/// A length tells WebDAV it can stream straight to a backend that needs
	/// the file size up front. Passing a stream alone uses chunked encoding.
	async fn write_stream(&self, path: &str, size: u64, body: reqwest::Body) -> Result<()> {
		let path = normalize(path);
		let request = self.http.put(url(&path)).header(CONTENT_LENGTH, size)
			.body(if size == 0 { reqwest::Body::from(Bytes::new()) } else { body });
		check(send(request, &path).await?, &path).await.map(drop)
	}

	/// Every file and folder under `dir`, folders first.
	pub async fn walk(&self, dir: &str) -> Result<Vec<VaultEntry>> {
		let mut found = Vec::new();
		let mut pending = vec![normalize(dir)];
		while let Some(dir) = pending.pop() {
			for entry in self.list(&dir).await? {
				if entry.is_dir {
					pending.push(entry.path.clone());
				}
				found.push(entry);
			}
		}
		found.sort_by_key(|entry| (!entry.is_dir, entry.path.matches('/').count()));
		Ok(found)
	}

	/// Make a folder; one that's already there is [`VaultError::Exists`]
	/// (rclone itself answers success for it).
	pub async fn mkdir(&self, path: &str) -> Result<()> {
		let path = normalize(path);
		if self.stat(&path).await?.is_some() {
			return Err(VaultError::Exists(path));
		}
		let response = send(self.http.request(method("MKCOL"), url(&path)), &path).await?;
		if response.status() == StatusCode::METHOD_NOT_ALLOWED {
			return Err(VaultError::Exists(path));
		}
		check(response, &path).await.map(drop)
	}

	/// Delete a file, or a folder with everything in it.
	pub async fn delete(&self, path: &str) -> Result<()> {
		let path = normalize(path);
		if path == "/" {
			return Err(VaultError::Protocol("the vault's root can't be deleted".into()));
		}
		if let Some(control) = &self.control {
			let entry = self.stat(&path).await?.ok_or_else(|| VaultError::NotFound(path.clone()))?;
			let remote = path.trim_start_matches('/');
			let (method, kind) = if entry.is_dir {
				("operations/purge", "dir")
			} else {
				("operations/deletefile", "file")
			};
			match control.call(method, serde_json::json!({ "fs": control.fs, "remote": remote })).await {
				Ok(()) => {
					// The served listing drops it now, not when its cache ages.
					let _ = control.call("vfs/forget", serde_json::json!({ kind: remote })).await;
					return Ok(());
				}
				// No remote control to reach: WebDAV deletes it instead.
				Err(VaultError::Connection(_)) => {}
				Err(error) => return Err(error),
			}
		}
		let response = send(self.http.delete(url(&path)), &path).await?;
		check(response, &path).await.map(drop)
	}

	/// Move or rename. Refuses to replace something unless `overwrite`.
	pub async fn rename(&self, from: &str, to: &str, overwrite: bool) -> Result<()> {
		self.transfer("MOVE", from, to, overwrite).await
	}

	pub async fn copy(&self, from: &str, to: &str, overwrite: bool) -> Result<()> {
		self.transfer("COPY", from, to, overwrite).await
	}

	async fn transfer(&self, verb: &str, from: &str, to: &str, overwrite: bool) -> Result<()> {
		let (from, to) = (normalize(from), normalize(to));
		let request = self
			.http
			.request(method(verb), url(&from))
			.header("Destination", url(&to))
			.header("Overwrite", if overwrite { "T" } else { "F" });
		let response = send(request, &from).await?;
		if response.status() == StatusCode::PRECONDITION_FAILED {
			return Err(VaultError::Exists(to));
		}
		check(response, &from).await.map(drop)
	}

	async fn propfind(&self, path: &str, depth: &str) -> Result<Vec<VaultEntry>> {
		let request = self
			.http
			.request(method("PROPFIND"), url(path))
			.header("Depth", depth);
		let response = check(send(request, path).await?, path).await?;
		let body = response
			.text()
			.await
			.map_err(|e| VaultError::Connection(e.to_string()))?;
		parse_multistatus(&body)
	}
}

fn method(name: &str) -> Method {
	Method::from_bytes(name.as_bytes()).expect("a WebDAV method")
}

async fn send(request: reqwest::RequestBuilder, path: &str) -> Result<reqwest::Response> {
	request
		.send()
		.await
		.map_err(|e| VaultError::Connection(format!("{path}: {e}")))
}

async fn check(response: reqwest::Response, path: &str) -> Result<reqwest::Response> {
	let status = response.status();
	if status.is_success() {
		return Ok(response);
	}
	Err(match status {
		StatusCode::NOT_FOUND => VaultError::NotFound(path.to_string()),
		_ => VaultError::Status {
			status: status.as_u16(),
			what: path.to_string(),
		},
	})
}

/// `/a/b` from `a/b`, `/a/b/` or `/a//b`.
pub fn normalize(path: &str) -> String {
	let segments: Vec<&str> = path.split('/').filter(|s| !s.is_empty() && *s != ".").collect();
	format!("/{}", segments.join("/"))
}

fn url(path: &str) -> String {
	let encoded: Vec<String> = path
		.split('/')
		.filter(|s| !s.is_empty())
		.map(|segment| utf8_percent_encode(segment, SEGMENT).to_string())
		.collect();
	format!("{ORIGIN}/{}", encoded.join("/"))
}

/// The entries of a WebDAV multistatus answer.
fn parse_multistatus(xml: &str) -> Result<Vec<VaultEntry>> {
	use quick_xml::events::Event;

	#[derive(Default)]
	struct Partial {
		href: String,
		size: u64,
		modified: Option<DateTime<Utc>>,
		is_dir: bool,
	}

	let mut reader = quick_xml::Reader::from_str(xml);
	let mut entries = Vec::new();
	let mut current: Option<Partial> = None;
	let mut field: Option<Vec<u8>> = None;
	loop {
		match reader.read_event() {
			Ok(Event::Start(element)) => {
				let name = element.local_name().as_ref().to_vec();
				match name.as_slice() {
					b"response" => current = Some(Partial::default()),
					b"collection" => {
						if let Some(entry) = current.as_mut() {
							entry.is_dir = true;
						}
					}
					_ => field = Some(name),
				}
			}
			Ok(Event::Empty(element)) => {
				if element.local_name().as_ref() == b"collection" {
					if let Some(entry) = current.as_mut() {
						entry.is_dir = true;
					}
				}
			}
			Ok(Event::Text(text)) => {
				let (Some(entry), Some(name)) = (current.as_mut(), field.as_deref()) else {
					continue;
				};
				let text = text
					.decode()
					.map_err(|e| VaultError::Protocol(e.to_string()))?
					.into_owned();
				match name {
					b"href" => entry.href.push_str(&text),
					b"getcontentlength" => entry.size = text.trim().parse().unwrap_or(0),
					b"getlastmodified" => {
						entry.modified = DateTime::parse_from_rfc2822(text.trim())
							.ok()
							.map(|time| time.with_timezone(&Utc));
					}
					_ => {}
				}
			}
			Ok(Event::End(element)) => {
				if element.local_name().as_ref() == b"response" {
					if let Some(entry) = current.take() {
						let decoded = percent_decode_str(&entry.href)
							.decode_utf8()
							.map_err(|e| VaultError::Protocol(e.to_string()))?;
						// The href may be a full URL or just the path.
						let path = decoded
							.strip_prefix(ORIGIN)
							.or_else(|| decoded.strip_prefix("http://localhost"))
							.unwrap_or(&decoded);
						let path = normalize(path);
						let name = path.rsplit('/').next().unwrap_or("").to_string();
						entries.push(VaultEntry {
							path,
							name,
							is_dir: entry.is_dir,
							size: if entry.is_dir { 0 } else { entry.size },
							modified: entry.modified,
						});
					}
				}
				field = None;
			}
			Ok(Event::Eof) => break,
			Err(error) => return Err(VaultError::Protocol(error.to_string())),
			_ => {}
		}
	}
	Ok(entries)
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn paths_are_normalized_and_encoded() {
		assert_eq!(normalize(""), "/");
		assert_eq!(normalize("a//b/./c/"), "/a/b/c");
		assert_eq!(url("/"), "http://vault/");
		assert_eq!(url("/my notes/50% #1.txt"), "http://vault/my%20notes/50%25%20%231.txt");
	}

	#[test]
	fn a_multistatus_answer_becomes_entries() {
		let xml = r#"<?xml version="1.0" encoding="UTF-8"?>
<D:multistatus xmlns:D="DAV:">
<D:response><D:href>/docs/</D:href><D:propstat><D:prop><D:resourcetype><D:collection xmlns:D="DAV:"/></D:resourcetype><D:getlastmodified>Sat, 12 Dec 2026 18:00:00 GMT</D:getlastmodified></D:prop></D:propstat></D:response>
<D:response><D:href>/docs/my%20notes.txt</D:href><D:propstat><D:prop><D:resourcetype></D:resourcetype><D:getcontentlength>42</D:getcontentlength><D:getlastmodified>Sat, 12 Dec 2026 18:01:02 GMT</D:getlastmodified></D:prop></D:propstat></D:response>
</D:multistatus>"#;
		let entries = parse_multistatus(xml).unwrap();
		assert_eq!(entries.len(), 2);
		assert_eq!(entries[0].path, "/docs");
		assert!(entries[0].is_dir);
		assert_eq!(entries[1].path, "/docs/my notes.txt");
		assert_eq!(entries[1].name, "my notes.txt");
		assert_eq!(entries[1].size, 42);
		assert_eq!(
			entries[1].modified.unwrap().to_rfc3339(),
			"2026-12-12T18:01:02+00:00"
		);
	}
}

/// Told the size of each piece of a transfer as it passes. Shared, as a
/// request body's stream outlives the call that makes it.
pub type Progress = std::sync::Arc<dyn Fn(u64) + Send + Sync>;

trait NoProgress {
	fn none() -> Self;
}

impl NoProgress for Progress {
	fn none() -> Self {
		std::sync::Arc::new(|_| {})
	}
}
