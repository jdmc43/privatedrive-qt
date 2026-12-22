//! # A container's files over WebDAV, on its private socket
//!
//! The subset of WebDAV the vault client speaks (the same one rclone's
//! `serve webdav` answers for opened drives), over an opened container's
//! filesystem: PROPFIND (depth 0 and 1), GET and HEAD with ranges, PUT,
//! DELETE (folders with what's in them), MKCOL, MOVE and COPY with
//! Overwrite, OPTIONS. Filesystem calls block, so each runs on the
//! blocking pool. Large reads and writes stream in 1 MiB pieces.

use std::{io, path::Path, sync::Arc};

use axum::body::Body;
use bytes::Bytes;
use futures::StreamExt;
use hyper::{body::Incoming, header, Method, Request, Response, StatusCode};
use percent_encoding::{percent_decode_str, utf8_percent_encode, AsciiSet, CONTROLS};
use sd_diskfs::{Entry, Filesystem};
use tokio::net::UnixListener;

const CHUNK: u64 = 1024 * 1024;
/// Of a file being sent, asked for this far ahead.
const AHEAD: u64 = 8 << 20;

/// Characters escaped in an href path segment.
const SEGMENT: &AsciiSet = &CONTROLS
	.add(b' ')
	.add(b'"')
	.add(b'#')
	.add(b'%')
	.add(b'<')
	.add(b'>')
	.add(b'?')
	.add(b'`')
	.add(b'{')
	.add(b'}')
	.add(b'/')
	.add(b'&');

/// A running server: stop it to end every connection.
pub(crate) struct Server {
	stop: tokio::sync::watch::Sender<bool>,
	task: tokio::task::JoinHandle<()>,
}

impl Server {
	/// Stop accepting, end every connection, and wait until they've all
	/// ended. A filesystem call already running finishes; the filesystem's
	/// own lock orders it before the close that follows.
	pub(crate) async fn stop(self) {
		let _ = self.stop.send(true);
		let _ = self.task.await;
	}
}

/// Serve `fs` on a Unix socket at `socket` until stopped, answering only
/// requests that present `authorization` (an `Authorization` header).
pub(crate) fn serve(socket: &Path, fs: Arc<dyn Filesystem>, authorization: String) -> io::Result<Server> {
	let listener = UnixListener::bind(socket)?;
	#[cfg(unix)]
	{
		use std::os::unix::fs::PermissionsExt;
		std::fs::set_permissions(socket, std::fs::Permissions::from_mode(0o600))?;
	}
	let expected: Arc<[u8; 32]> = Arc::new(digest(authorization.as_bytes()));
	let (stop, stopped) = tokio::sync::watch::channel(false);
	let task = tokio::spawn(async move {
		let mut connections = tokio::task::JoinSet::new();
		let mut stopping = stopped.clone();
		loop {
			tokio::select! {
				_ = stopping.changed() => break,
				Some(_) = connections.join_next(), if !connections.is_empty() => {}
				accepted = listener.accept() => {
					let Ok((stream, _)) = accepted else {
						continue;
					};
					let fs = fs.clone();
					let expected = expected.clone();
					let mut stopping = stopped.clone();
					connections.spawn(async move {
						let service = hyper::service::service_fn(move |request: Request<Incoming>| {
							let fs = fs.clone();
							let allowed = request
								.headers()
								.get(header::AUTHORIZATION)
								.is_some_and(|presented| same(&digest(presented.as_bytes()), &expected));
							async move {
								if !allowed {
									return Ok::<_, std::convert::Infallible>(unauthorized());
								}
								Ok(handle(fs, request).await)
							}
						});
						let builder = hyper_util::server::conn::auto::Builder::new(hyper_util::rt::TokioExecutor::new());
						let connection = builder.serve_connection(hyper_util::rt::TokioIo::new(stream), service);
						tokio::select! {
							_ = connection => {}
							_ = stopping.changed() => {}
						}
					});
				}
			}
		}
		drop(listener);
		connections.abort_all();
		while connections.join_next().await.is_some() {}
	});
	Ok(Server { stop, task })
}

fn digest(bytes: &[u8]) -> [u8; 32] {
	use sha2::Digest;
	sha2::Sha256::digest(bytes).into()
}

/// Equal, compared in the same time whatever the bytes.
fn same(a: &[u8; 32], b: &[u8; 32]) -> bool {
	a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

fn unauthorized() -> Response<Body> {
	Response::builder()
		.status(StatusCode::UNAUTHORIZED)
		.body(Body::empty())
		.expect("an empty response")
}

fn normalize(path: &str) -> String {
	format!("/{}", sd_diskfs_path(path))
}

fn sd_diskfs_path(path: &str) -> String {
	path.split('/').filter(|s| !s.is_empty() && *s != ".").collect::<Vec<_>>().join("/")
}

fn decode(raw: &str) -> Option<String> {
	percent_decode_str(raw).decode_utf8().ok().map(|path| normalize(&path))
}

fn href(path: &str, is_dir: bool) -> String {
	let encoded: Vec<String> = path
		.split('/')
		.filter(|s| !s.is_empty())
		.map(|segment| utf8_percent_encode(segment, SEGMENT).to_string())
		.collect();
	let mut href = format!("/{}", encoded.join("/"));
	if is_dir && href != "/" {
		href.push('/');
	}
	href
}

fn status(code: StatusCode) -> Response<Body> {
	Response::builder().status(code).body(Body::empty()).unwrap()
}

fn failure(error: io::Error) -> Response<Body> {
	use io::ErrorKind::*;
	let code = match error.kind() {
		NotFound => StatusCode::NOT_FOUND,
		AlreadyExists => StatusCode::PRECONDITION_FAILED,
		PermissionDenied | ReadOnlyFilesystem => StatusCode::FORBIDDEN,
		DirectoryNotEmpty => StatusCode::CONFLICT,
		IsADirectory | NotADirectory | InvalidInput => StatusCode::CONFLICT,
		StorageFull => StatusCode::INSUFFICIENT_STORAGE,
		_ => StatusCode::INTERNAL_SERVER_ERROR,
	};
	Response::builder().status(code).body(Body::from(error.to_string())).unwrap()
}

/// Run a filesystem call on the blocking pool.
async fn blocking<T: Send + 'static>(
	fs: &Arc<dyn Filesystem>,
	f: impl FnOnce(&dyn Filesystem) -> io::Result<T> + Send + 'static,
) -> io::Result<T> {
	let fs = fs.clone();
	tokio::task::spawn_blocking(move || f(fs.as_ref()))
		.await
		.map_err(|e| io::Error::other(e.to_string()))?
}

async fn handle(fs: Arc<dyn Filesystem>, request: Request<Incoming>) -> Response<Body> {
	let Some(path) = decode(request.uri().path()) else {
		return status(StatusCode::BAD_REQUEST);
	};
	let method = request.method().clone();
	let result = match method.as_str() {
		"OPTIONS" => Ok(Response::builder()
			.status(StatusCode::OK)
			.header("DAV", "1")
			.header(header::ALLOW, "OPTIONS, PROPFIND, GET, HEAD, PUT, DELETE, MKCOL, MOVE, COPY")
			.body(Body::empty())
			.unwrap()),
		"PROPFIND" => propfind(&fs, &path, request.headers()).await,
		"GET" | "HEAD" => get(&fs, &path, request.headers(), method == Method::HEAD).await,
		"PUT" => put(&fs, &path, request).await,
		"DELETE" => delete(&fs, &path).await,
		"MKCOL" => mkcol(&fs, &path).await,
		"MOVE" | "COPY" => transfer(&fs, &path, request.headers(), method.as_str() == "MOVE").await,
		_ => Ok(status(StatusCode::METHOD_NOT_ALLOWED)),
	};
	result.unwrap_or_else(failure)
}

fn response_xml(path: &str, entry: &Entry) -> String {
	let modified = entry
		.modified
		.map(|time| chrono::DateTime::<chrono::Utc>::from(time).to_rfc2822())
		.unwrap_or_default();
	let name = xml_escape(&entry.name);
	let kind = if entry.is_dir { "<D:resourcetype><D:collection/></D:resourcetype>".to_string() } else {
		format!("<D:resourcetype/><D:getcontentlength>{}</D:getcontentlength>", entry.size)
	};
	format!(
		"<D:response><D:href>{}</D:href><D:propstat><D:prop><D:displayname>{name}</D:displayname>{kind}<D:getlastmodified>{modified}</D:getlastmodified></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>",
		xml_escape(&href(path, entry.is_dir))
	)
}

fn xml_escape(text: &str) -> String {
	text.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;").replace('"', "&quot;")
}

async fn propfind(fs: &Arc<dyn Filesystem>, path: &str, headers: &header::HeaderMap) -> io::Result<Response<Body>> {
	let depth_one = headers.get("Depth").and_then(|d| d.to_str().ok()).map(|d| d.trim() != "0").unwrap_or(true);
	let at = path.to_string();
	let (entry, children) = blocking(fs, move |fs| {
		let entry = fs.stat(&at)?;
		let children = if depth_one && entry.is_dir { fs.list(&at)? } else { Vec::new() };
		Ok((entry, children))
	})
	.await?;
	let mut xml = String::from("<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">");
	xml.push_str(&response_xml(path, &entry));
	for child in &children {
		let child_path = if path == "/" { format!("/{}", child.name) } else { format!("{path}/{}", child.name) };
		xml.push_str(&response_xml(&child_path, child));
	}
	xml.push_str("</D:multistatus>");
	Ok(Response::builder()
		.status(StatusCode::MULTI_STATUS)
		.header(header::CONTENT_TYPE, "application/xml; charset=utf-8")
		.body(Body::from(xml))
		.unwrap())
}

/// `bytes=a-b` or `bytes=a-` or `bytes=-n` within `size`.
fn range(headers: &header::HeaderMap, size: u64) -> Option<Option<(u64, u64)>> {
	let value = headers.get(header::RANGE)?.to_str().ok()?;
	let spec = value.strip_prefix("bytes=")?.split(',').next()?.trim();
	let (start, end) = spec.split_once('-')?;
	let (start, end) = match (start.trim(), end.trim()) {
		("", suffix) => {
			let n: u64 = suffix.parse().ok()?;
			(size.saturating_sub(n), size.saturating_sub(1))
		}
		(start, "") => (start.parse().ok()?, size.saturating_sub(1)),
		(start, end) => (start.parse().ok()?, end.parse::<u64>().ok()?.min(size.saturating_sub(1))),
	};
	Some((start <= end && start < size).then_some((start, end)))
}

async fn get(fs: &Arc<dyn Filesystem>, path: &str, headers: &header::HeaderMap, head: bool) -> io::Result<Response<Body>> {
	let at = path.to_string();
	let entry = blocking(fs, move |fs| fs.stat(&at)).await?;
	if entry.is_dir {
		return Ok(status(StatusCode::METHOD_NOT_ALLOWED));
	}
	let size = entry.size;
	let (start, end, code) = match range(headers, size) {
		Some(Some((start, end))) => (start, end + 1, StatusCode::PARTIAL_CONTENT),
		Some(None) => {
			return Ok(Response::builder()
				.status(StatusCode::RANGE_NOT_SATISFIABLE)
				.header(header::CONTENT_RANGE, format!("bytes */{size}"))
				.body(Body::empty())
				.unwrap())
		}
		None => (0, size, StatusCode::OK),
	};
	let mut builder = Response::builder()
		.status(code)
		.header(header::CONTENT_LENGTH, end - start)
		.header(header::ACCEPT_RANGES, "bytes")
		.header(header::CONTENT_TYPE, "application/octet-stream");
	if code == StatusCode::PARTIAL_CONTENT {
		builder = builder.header(header::CONTENT_RANGE, format!("bytes {start}-{}/{size}", end - 1));
	}
	if head || start == end {
		return Ok(builder.body(Body::empty()).unwrap());
	}
	// The first piece before the headers: a file that can't be read (damaged,
	// or its drive gone) is answered with why, not with a cut connection.
	let at = path.to_string();
	let first = blocking(fs, move |fs| {
		fs.prefetch(&at, start, (end - start).min(AHEAD));
		let mut buf = vec![0u8; (end - start).min(CHUNK) as usize];
		let n = fs.read(&at, start, &mut buf)?;
		buf.truncate(n);
		Ok(buf)
	})
	.await?;
	let next = if first.is_empty() { end } else { start + first.len() as u64 };
	let first = futures::stream::iter([Ok::<_, io::Error>(Bytes::from(first))]);
	let fs = fs.clone();
	let path = path.to_string();
	let pieces = futures::stream::unfold(next, move |at| {
		let fs = fs.clone();
		let path = path.clone();
		async move {
			if at >= end {
				return None;
			}
			let len = (end - at).min(CHUNK) as usize;
			let piece = blocking(&fs, move |fs| {
				fs.prefetch(&path, at, (end - at).min(AHEAD));
				let mut buf = vec![0u8; len];
				let n = fs.read(&path, at, &mut buf)?;
				buf.truncate(n);
				Ok(buf)
			})
			.await;
			match piece {
				Ok(buf) if buf.is_empty() => None,
				Ok(buf) => {
					let next = at + buf.len() as u64;
					Some((Ok::<_, io::Error>(Bytes::from(buf)), next))
				}
				Err(error) => Some((Err(error), end)),
			}
		}
	});
	Ok(builder.body(Body::from_stream(futures::StreamExt::chain(first, pieces))).unwrap())
}

async fn put(fs: &Arc<dyn Filesystem>, path: &str, request: Request<Incoming>) -> io::Result<Response<Body>> {
	let at = path.to_string();
	let created = blocking(fs, move |fs| match fs.stat(&at) {
		Ok(entry) if entry.is_dir => Err(io::ErrorKind::IsADirectory.into()),
		Ok(_) => fs.truncate(&at, 0).map(|()| false),
		Err(e) if e.kind() == io::ErrorKind::NotFound => fs.create(&at).map(|()| true),
		Err(e) => Err(e),
	})
	.await?;
	let mut body = Body::new(request.into_body()).into_data_stream();
	let mut offset = 0u64;
	let mut pending: Vec<u8> = Vec::with_capacity(CHUNK as usize);
	loop {
		let next = body.next().await;
		if let Some(piece) = &next {
			let piece = piece.as_ref().map_err(|e| io::Error::other(e.to_string()))?;
			pending.extend_from_slice(piece);
		}
		if pending.len() as u64 >= CHUNK || (next.is_none() && !pending.is_empty()) {
			let data = std::mem::take(&mut pending);
			let at = path.to_string();
			let len = data.len() as u64;
			blocking(fs, move |fs| fs.write(&at, offset, &data)).await?;
			offset += len;
		}
		if next.is_none() {
			break;
		}
	}
	blocking(fs, |fs| fs.flush()).await?;
	Ok(status(if created { StatusCode::CREATED } else { StatusCode::NO_CONTENT }))
}

/// Remove a file, or a folder with everything in it.
fn remove_all(fs: &dyn Filesystem, path: &str) -> io::Result<()> {
	if fs.stat(path)?.is_dir {
		for child in fs.list(path)? {
			remove_all(fs, &format!("{}/{}", path.trim_end_matches('/'), child.name))?;
		}
		fs.remove_dir(path)
	} else {
		fs.remove_file(path)
	}
}

fn copy_all(fs: &dyn Filesystem, from: &str, to: &str) -> io::Result<()> {
	let entry = fs.stat(from)?;
	if entry.is_dir {
		fs.mkdir(to)?;
		for child in fs.list(from)? {
			copy_all(fs, &format!("{from}/{}", child.name), &format!("{to}/{}", child.name))?;
		}
		return Ok(());
	}
	fs.create(to)?;
	let mut buf = vec![0u8; CHUNK as usize];
	let mut at = 0u64;
	loop {
		let n = fs.read(from, at, &mut buf)?;
		if n == 0 {
			break;
		}
		fs.write(to, at, &buf[..n])?;
		at += n as u64;
	}
	Ok(())
}

async fn delete(fs: &Arc<dyn Filesystem>, path: &str) -> io::Result<Response<Body>> {
	if path == "/" {
		return Ok(status(StatusCode::FORBIDDEN));
	}
	let at = path.to_string();
	blocking(fs, move |fs| {
		remove_all(fs, &at)?;
		fs.flush()
	})
	.await?;
	Ok(status(StatusCode::NO_CONTENT))
}

async fn mkcol(fs: &Arc<dyn Filesystem>, path: &str) -> io::Result<Response<Body>> {
	let at = path.to_string();
	match blocking(fs, move |fs| fs.mkdir(&at)).await {
		Ok(()) => Ok(status(StatusCode::CREATED)),
		Err(e) if e.kind() == io::ErrorKind::AlreadyExists => Ok(status(StatusCode::METHOD_NOT_ALLOWED)),
		Err(e) => Err(e),
	}
}

async fn transfer(fs: &Arc<dyn Filesystem>, from: &str, headers: &header::HeaderMap, moving: bool) -> io::Result<Response<Body>> {
	let Some(destination) = headers.get("Destination").and_then(|d| d.to_str().ok()) else {
		return Ok(status(StatusCode::BAD_REQUEST));
	};
	// A full URL or a path.
	let destination = match destination.find("://") {
		Some(scheme) => destination[scheme + 3..].find('/').map(|slash| &destination[scheme + 3 + slash..]).unwrap_or("/"),
		None => destination,
	};
	let Some(to) = decode(destination) else {
		return Ok(status(StatusCode::BAD_REQUEST));
	};
	let overwrite = headers.get("Overwrite").and_then(|o| o.to_str().ok()).map(|o| !o.eq_ignore_ascii_case("F")).unwrap_or(true);
	if to == from || to.starts_with(&format!("{from}/")) || from == "/" {
		return Ok(status(StatusCode::FORBIDDEN));
	}
	let (from, target) = (from.to_string(), to.clone());
	let existed = blocking(fs, move |fs| {
		let existed = fs.stat(&target).is_ok();
		if existed {
			if !overwrite {
				return Err(io::ErrorKind::AlreadyExists.into());
			}
			remove_all(fs, &target)?;
		}
		if moving {
			fs.rename(&from, &target, false)?;
		} else {
			copy_all(fs, &from, &target)?;
		}
		fs.flush()?;
		Ok(existed)
	})
	.await?;
	Ok(status(if existed { StatusCode::NO_CONTENT } else { StatusCode::CREATED }))
}
