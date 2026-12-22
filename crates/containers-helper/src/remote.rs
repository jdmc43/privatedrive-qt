//! # A container kept in a drive
//!
//! A container file in an opened drive, read through that drive's private
//! socket as the app reads its files: only the parts wanted, still encrypted
//! with the container's own encryption. They stay in this process's memory,
//! at most [`KEPT`] blocks, and go to no disk.
//!
//! Every fetch waits for the drive to answer, so parts next to each other
//! are fetched as one, several fetches run at once, and what's known to be
//! needed soon ([`BlockSource::prefetch`]) is asked for ahead. When nothing's
//! known, reading on from where the last read ended asks for more each time.
//!
//! Read only. Storage behind a drive can't change the middle of a file, so
//! a write would send the whole container again.
//!
//! The container is one file as it was when opened: should it change in the
//! drive meanwhile, reads fail rather than mix the two.

use std::{
	collections::HashMap,
	io,
	ops::Range,
	sync::{
		atomic::{AtomicBool, AtomicU64, Ordering},
		Arc, Condvar, Mutex, MutexGuard, Weak,
	},
	time::{Duration, Instant},
};

use bytes::{Bytes, BytesMut};
use sd_diskfs::Filesystem;
use sd_vault_client::VaultClient;
use sd_veracrypt::BlockSource;
use tokio::{runtime::Handle, sync::Semaphore};

const BLOCK: u64 = 128 * 1024;
/// Blocks kept, 24 MiB: several streams' read-ahead, and the filesystem's
/// own structures.
const KEPT: usize = 192;
/// Kept once nothing has been read for [`IDLE`]: enough that looking around
/// again needn't fetch the folders it starts from.
const KEPT_IDLE: usize = 32;
const IDLE: Duration = Duration::from_secs(30);
/// Fetched where a read begins somewhere new: little more than it asks for.
const LEAST: u64 = 2;
/// One fetch, at most (4 MiB): its blocks are used as they arrive.
const FETCH: u64 = 32;
/// Ahead of a file being read through, at most (12 MiB).
const AHEAD: u64 = 96;
/// Asked for and not here yet, at most (16 MiB).
const COMING: usize = 128;
/// Fetches at once: a folder's thumbnails, a film read ahead.
const AT_ONCE: usize = 10;
const TRIES: u32 = 3;
/// For an answer, or more of one, over a slow connection.
const PATIENCE: Duration = Duration::from_secs(45);

/// How opening is going, for who's waiting; and whether they still are.
#[derive(Default)]
pub struct Opening {
	/// Bytes the drive has sent.
	pub fetched: AtomicU64,
	/// Of the archive's list, or nothing known.
	pub done: AtomicU64,
	pub total: AtomicU64,
	pub cancelled: AtomicBool,
	/// While it's being opened: cancelling ends what's being read.
	pub opened: AtomicBool,
	/// The container it's in, and what the drive had sent for that before.
	pub through: Mutex<Option<(Arc<Opening>, u64)>>,
}

impl Opening {
	/// Bytes the drive has sent for this.
	pub fn sent(&self) -> u64 {
		let through = self.through.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
		match &*through {
			Some((outer, before)) => outer.sent().saturating_sub(*before),
			None => self.fetched.load(Ordering::Relaxed),
		}
	}

	fn over(&self) -> bool {
		self.cancelled.load(Ordering::Relaxed) && !self.opened.load(Ordering::Relaxed)
	}
}

/// An archive in a container opened by this same process: read from its
/// filesystem, with no socket between.
pub struct Inside {
	pub fs: Arc<dyn Filesystem>,
	pub path: String,
	pub len: u64,
	pub opening: Arc<Opening>,
}

impl BlockSource for Inside {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		let mut done = 0;
		while done < buf.len() {
			if self.opening.over() {
				return Err(io::Error::new(io::ErrorKind::Interrupted, "cancelled"));
			}
			match self.fs.read(&self.path, offset + done as u64, &mut buf[done..])? {
				0 => return Err(io::ErrorKind::UnexpectedEof.into()),
				count => done += count,
			}
		}
		Ok(())
	}
	fn write_at(&self, _: u64, _: &[u8]) -> io::Result<()> {
		Err(io::ErrorKind::ReadOnlyFilesystem.into())
	}
	fn len(&self) -> io::Result<u64> {
		Ok(self.len)
	}
	fn prefetch(&self, offset: u64, len: u64) {
		self.fs.prefetch(&self.path, offset, len)
	}
}

pub struct Remote {
	shared: Arc<Shared>,
}

struct Shared {
	client: VaultClient,
	path: String,
	len: u64,
	runtime: Handle,
	fetching: Semaphore,
	closed: AtomicBool,
	opening: Arc<Opening>,
	clock: AtomicU64,
	state: Mutex<State>,
	changed: Condvar,
}

struct State {
	blocks: HashMap<u64, Block>,
	coming: usize,
	/// Places being read on from: where the last read was, how far has been
	/// asked for, and by how much more next time.
	streams: Vec<Stream>,
	/// The file's version, as the drive names it (its ETag).
	version: Option<Vec<u8>>,
	last_read: Instant,
}

struct Stream {
	at: u64,
	asked: u64,
	more: u64,
}

enum Block {
	Fetching,
	Ready { bytes: Bytes, used: u64 },
	Failed(String),
}

impl Remote {
	/// The file at `path` in the drive served at `client`'s socket. Blocks:
	/// call it off the async threads.
	pub fn open(client: VaultClient, path: &str, runtime: Handle, opening: Arc<Opening>) -> io::Result<Self> {
		let entry = runtime
			.block_on(async { tokio::time::timeout(PATIENCE, client.stat(path)).await })
			.map_err(|_| io::Error::new(io::ErrorKind::TimedOut, "the drive didn't answer"))?
			.map_err(|e| io::Error::other(e.to_string()))?
			.ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "the file is no longer in its drive"))?;
		if entry.is_dir {
			return Err(io::Error::new(io::ErrorKind::IsADirectory, "a folder can't be opened as one"));
		}
		let shared = Arc::new(Shared {
			client,
			path: entry.path,
			len: entry.size,
			fetching: Semaphore::new(AT_ONCE),
			closed: AtomicBool::new(false),
			opening,
			clock: AtomicU64::new(0),
			state: Mutex::new(State {
				blocks: HashMap::new(),
				coming: 0,
				streams: Vec::new(),
				version: None,
				last_read: Instant::now(),
			}),
			changed: Condvar::new(),
			runtime: runtime.clone(),
		});
		runtime.spawn(rest(Arc::downgrade(&shared)));
		Ok(Self { shared })
	}
}

impl Drop for Remote {
	fn drop(&mut self) {
		self.shared.closed.store(true, Ordering::Relaxed);
		self.shared.state().blocks.clear();
	}
}

/// Lets most blocks go when nothing's been read for a while.
async fn rest(shared: Weak<Shared>) {
	loop {
		tokio::time::sleep(IDLE / 2).await;
		let Some(shared) = shared.upgrade() else { return };
		let mut state = shared.state();
		if state.last_read.elapsed() >= IDLE {
			state.keep(KEPT_IDLE);
			state.streams.clear();
		}
	}
}

impl State {
	/// At most `kept` blocks, the least recently used going first.
	fn keep(&mut self, kept: usize) {
		let mut ready: Vec<(u64, u64)> = self
			.blocks
			.iter()
			.filter_map(|(index, block)| match block {
				Block::Ready { used, .. } => Some((*used, *index)),
				_ => None,
			})
			.collect();
		if ready.len() <= kept {
			return;
		}
		ready.sort_unstable();
		for (_, index) in &ready[..ready.len() - kept] {
			self.blocks.remove(index);
		}
	}

	/// How far to ask for when `wanted` is read: a little where it's new,
	/// more and more when it goes on from an earlier read.
	fn follow(&mut self, wanted: &Range<u64>) -> u64 {
		if let Some(place) = self.streams.iter().position(|s| wanted.start >= s.at && wanted.start <= s.asked) {
			let mut stream = self.streams.remove(place);
			stream.at = wanted.start;
			// Half of what was asked for is behind: more.
			if wanted.end + stream.more / 2 > stream.asked {
				stream.more = (stream.more * 2).min(AHEAD);
				stream.asked = wanted.end.max(stream.asked) + stream.more;
			}
			let asked = stream.asked;
			self.streams.push(stream);
			return asked;
		}
		if self.streams.len() == 12 {
			self.streams.remove(0);
		}
		let asked = wanted.end.max(wanted.start + LEAST);
		self.streams.push(Stream { at: wanted.start, asked, more: LEAST });
		asked
	}
}

impl Shared {
	fn state(&self) -> MutexGuard<'_, State> {
		self.state.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
	}

	fn tick(&self) -> u64 {
		self.clock.fetch_add(1, Ordering::Relaxed)
	}

	fn blocks(&self) -> u64 {
		self.len.div_ceil(BLOCK)
	}

	/// Start fetching those blocks that aren't here or on their way.
	fn want(self: &Arc<Self>, state: &mut State, blocks: Range<u64>, waited: bool) {
		let end = blocks.end.min(self.blocks());
		let mut index = blocks.start;
		while index < end {
			if state.blocks.contains_key(&index) {
				index += 1;
				continue;
			}
			if !waited && state.coming >= COMING {
				return;
			}
			let first = index;
			while index < end && index - first < FETCH && !state.blocks.contains_key(&index) {
				state.blocks.insert(index, Block::Fetching);
				index += 1;
			}
			let run = first..index;
			state.coming += (index - first) as usize;
			let shared = self.clone();
			self.runtime.spawn(async move {
				let mut next = run.start;
				if let Err(error) = shared.fetch(&mut next, run.end).await {
					let mut state = shared.state();
					state.coming -= (run.end - next) as usize;
					if !shared.closed.load(Ordering::Relaxed) {
						for index in next..run.end {
							state.blocks.insert(index, Block::Failed(error.clone()));
						}
					}
					drop(state);
					shared.changed.notify_all();
				}
			});
		}
	}

	/// A block's bytes, waiting for them.
	fn block(self: &Arc<Self>, mut state: MutexGuard<'_, State>, index: u64) -> io::Result<Bytes> {
		loop {
			let used = self.tick();
			match state.blocks.get_mut(&index) {
				Some(Block::Ready { bytes, used: when }) => {
					*when = used;
					return Ok(bytes.clone());
				}
				Some(Block::Failed(_)) => {
					// Said once; the next read of it tries again.
					let Some(Block::Failed(error)) = state.blocks.remove(&index) else { unreachable!() };
					return Err(io::Error::other(error));
				}
				Some(Block::Fetching) => {}
				None => self.want(&mut state, index..index + 1, true),
			}
			if self.opening.over() {
				return Err(io::Error::new(io::ErrorKind::Interrupted, "cancelled"));
			}
			state = self
				.changed
				.wait_timeout(state, Duration::from_millis(250))
				.unwrap_or_else(|poisoned| poisoned.into_inner())
				.0;
		}
	}

	/// A block that came.
	fn arrived(&self, index: u64, bytes: Bytes) {
		let mut state = self.state();
		state.coming -= 1;
		if !self.closed.load(Ordering::Relaxed) {
			let used = self.tick();
			state.blocks.insert(index, Block::Ready { bytes, used });
			state.keep(KEPT);
		}
		drop(state);
		self.changed.notify_all();
	}

	/// Blocks `next..end`, `next` going on as each comes. An answer cut short
	/// is taken up again from where it stopped.
	async fn fetch(&self, next: &mut u64, end: u64) -> Result<(), String> {
		let _turn = self.fetching.acquire().await.map_err(|e| e.to_string())?;
		let mut tried = 0;
		loop {
			if self.closed.load(Ordering::Relaxed) || self.opening.over() {
				return Err("closed".into());
			}
			let before = *next;
			let error = match self.fetch_once(next, end).await {
				Ok(()) => return Ok(()),
				Err(Fetch::Final(error)) => return Err(error),
				Err(Fetch::Passing(error)) => error,
			};
			tried = if *next > before { 1 } else { tried + 1 };
			if tried == TRIES {
				return Err(format!("the container couldn't be read from its drive: {error}"));
			}
			tokio::time::sleep(Duration::from_millis(400 * u64::from(tried))).await;
		}
	}

	async fn fetch_once(&self, next: &mut u64, end: u64) -> Result<(), Fetch> {
		// A far drive, for the app's tests.
		#[cfg(debug_assertions)]
		if let Some(late) = std::env::var("PRIVATEDRIVE_TEST_LATENCY_MS").ok().and_then(|ms| ms.parse().ok()) {
			tokio::time::sleep(Duration::from_millis(late)).await;
		}
		let late = |_| Fetch::Passing("the drive didn't answer in time".into());
		let from = *next * BLOCK;
		let to = (end * BLOCK).min(self.len);
		let mut left = to - from;
		let mut response = match tokio::time::timeout(PATIENCE, self.client.get(&self.path, Some(from..to))).await.map_err(late)? {
			Ok(response) => response,
			Err(sd_vault_client::VaultError::NotFound(_)) => {
				return Err(Fetch::Final("the container is no longer in its drive".into()))
			}
			Err(sd_vault_client::VaultError::Status { status: 416, .. }) => return Err(changed()),
			Err(error) => return Err(Fetch::Passing(error.to_string())),
		};
		if response.status().as_u16() != 206 {
			return Err(Fetch::Final("the drive can't read parts of a file".into()));
		}
		// Which bytes these are, and of how large a file.
		let expected = format!("bytes {from}-{}/{}", to - 1, self.len);
		if response.headers().get("content-range").is_some_and(|range| range.as_bytes() != expected.as_bytes()) {
			return Err(changed());
		}
		let version = response.headers().get("etag").or_else(|| response.headers().get("last-modified")).map(|v| v.as_bytes().to_vec());
		if let Some(version) = version {
			let mut state = self.state();
			match &state.version {
				Some(opened) if *opened != version => return Err(changed()),
				Some(_) => {}
				None => state.version = Some(version),
			}
		}
		let size = |index: u64| BLOCK.min(self.len - index * BLOCK) as usize;
		let mut block = BytesMut::with_capacity(size(*next));
		while left > 0 {
			let piece = tokio::time::timeout(PATIENCE, response.chunk()).await.map_err(late)?;
			let Some(mut piece) = piece.map_err(|e| Fetch::Passing(e.to_string()))? else {
				return Err(Fetch::Passing("the drive sent less than was asked for".into()));
			};
			if piece.len() as u64 > left {
				return Err(Fetch::Final("the drive sent more than was asked for".into()));
			}
			left -= piece.len() as u64;
			self.opening.fetched.fetch_add(piece.len() as u64, Ordering::Relaxed);
			while !piece.is_empty() {
				let part = piece.split_to(piece.len().min(size(*next) - block.len()));
				block.extend_from_slice(&part);
				if block.len() == size(*next) {
					self.arrived(*next, block.split().freeze());
					*next += 1;
					if *next < end {
						block = BytesMut::with_capacity(size(*next));
					}
				}
			}
		}
		Ok(())
	}
}

enum Fetch {
	/// Worth another try.
	Passing(String),
	Final(String),
}

fn changed() -> Fetch {
	Fetch::Final("the container changed in its drive since it was opened: close it and open it again".into())
}

impl BlockSource for Remote {
	fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
		let end = offset.checked_add(buf.len() as u64).filter(|end| *end <= self.shared.len);
		let Some(end) = end else { return Err(io::ErrorKind::UnexpectedEof.into()) };
		if buf.is_empty() {
			return Ok(());
		}
		let wanted = offset / BLOCK..end.div_ceil(BLOCK);
		{
			let mut state = self.shared.state();
			state.last_read = Instant::now();
			let asked = state.follow(&wanted);
			self.shared.want(&mut state, wanted.start..wanted.end.max(asked.min(wanted.start + LEAST)), true);
			self.shared.want(&mut state, wanted.end..asked, false);
		}
		let mut at = offset;
		while at < end {
			let index = at / BLOCK;
			let block = self.shared.block(self.shared.state(), index)?;
			let from = (at - index * BLOCK) as usize;
			let count = (block.len() - from).min((end - at) as usize);
			let to = (at - offset) as usize;
			buf[to..to + count].copy_from_slice(&block[from..from + count]);
			at += count as u64;
		}
		Ok(())
	}

	fn prefetch(&self, offset: u64, len: u64) {
		let end = offset.saturating_add(len).min(self.shared.len);
		if offset < end {
			let mut state = self.shared.state();
			self.shared.want(&mut state, offset / BLOCK..end.div_ceil(BLOCK), false);
		}
	}

	fn write_at(&self, _: u64, _: &[u8]) -> io::Result<()> {
		Err(io::ErrorKind::ReadOnlyFilesystem.into())
	}

	fn len(&self) -> io::Result<u64> {
		Ok(self.shared.len)
	}
}

#[cfg(test)]
mod tests {
	use std::sync::atomic::AtomicUsize;

	use tokio::io::{AsyncReadExt, AsyncWriteExt};

	use super::*;

	/// The tests count in megabytes.
	const BLOCK: u64 = 1 << 20;

	/// A drive with one file, `/box.hc`, that can be made to misbehave.
	struct Drive {
		contents: Mutex<Vec<u8>>,
		version: Mutex<String>,
		reads: AtomicUsize,
		together: AtomicUsize,
		most_together: AtomicUsize,
		/// The next this many reads fail, or send half of what's asked.
		failing: AtomicUsize,
		short: AtomicUsize,
		delay: Duration,
	}

	fn take(count: &AtomicUsize) -> bool {
		count.fetch_update(Ordering::SeqCst, Ordering::SeqCst, |n| n.checked_sub(1)).is_ok()
	}

	fn bytes(len: usize) -> Vec<u8> {
		let mut x = 0x9e37_79b9_7f4a_7c15u64;
		(0..len)
			.map(|_| {
				x ^= x << 13;
				x ^= x >> 7;
				x ^= x << 17;
				x as u8
			})
			.collect()
	}

	async fn serve(drive: Arc<Drive>, mut stream: tokio::net::UnixStream) {
		let mut request = Vec::new();
		let mut byte = [0u8];
		while !request.ends_with(b"\r\n\r\n") {
			if stream.read(&mut byte).await.unwrap_or(0) == 0 {
				return;
			}
			request.push(byte[0]);
		}
		let request = String::from_utf8(request).unwrap();
		let contents = drive.contents.lock().unwrap().clone();
		let answer = |status: &str, headers: &str, body: &[u8], claimed: usize| {
			let mut out = format!("HTTP/1.1 {status}\r\nContent-Length: {claimed}\r\nConnection: close\r\n{headers}\r\n").into_bytes();
			out.extend_from_slice(body);
			out
		};
		let reply = if !request.contains("Basic secret") {
			answer("401 Unauthorized", "", b"", 0)
		} else if !request.split(' ').nth(1).unwrap().ends_with("/box.hc") {
			answer("404 Not Found", "", b"", 0)
		} else if request.starts_with("PROPFIND") {
			let xml = format!(
				"<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/box.hc</D:href><D:propstat><D:prop><D:getcontentlength>{}</D:getcontentlength></D:prop></D:propstat></D:response></D:multistatus>",
				contents.len()
			);
			answer("207 Multi-Status", "", xml.as_bytes(), xml.len())
		} else {
			drive.reads.fetch_add(1, Ordering::SeqCst);
			let now = drive.together.fetch_add(1, Ordering::SeqCst) + 1;
			drive.most_together.fetch_max(now, Ordering::SeqCst);
			tokio::time::sleep(drive.delay).await;
			drive.together.fetch_sub(1, Ordering::SeqCst);
			let range = request.lines().find_map(|l| l.to_ascii_lowercase().strip_prefix("range: bytes=").map(str::to_string)).unwrap();
			let (start, end) = range.trim().split_once('-').unwrap();
			let (start, end): (usize, usize) = (start.parse().unwrap(), end.parse::<usize>().unwrap() + 1);
			let version = drive.version.lock().unwrap().clone();
			if take(&drive.failing) {
				answer("502 Bad Gateway", "", b"", 0)
			} else if start >= contents.len() {
				answer("416 Range Not Satisfiable", "", b"", 0)
			} else {
				let end = end.min(contents.len());
				let headers = format!("ETag: \"{version}\"\r\nContent-Range: bytes {start}-{}/{}\r\n", end - 1, contents.len());
				let sent = if take(&drive.short) { (end - start) / 2 } else { end - start };
				answer("206 Partial Content", &headers, &contents[start..start + sent], end - start)
			}
		};
		let _ = stream.write_all(&reply).await;
		let _ = stream.shutdown().await;
	}

	struct Setup {
		drive: Arc<Drive>,
		client: VaultClient,
		dir: std::path::PathBuf,
		runtime: tokio::runtime::Runtime,
	}

	impl Drop for Setup {
		fn drop(&mut self) {
			let _ = std::fs::remove_dir_all(&self.dir);
		}
	}

	fn setup(len: usize, delay: u64) -> Setup {
		let runtime = tokio::runtime::Runtime::new().unwrap();
		let dir = std::path::PathBuf::from(format!("/tmp/pd-remote-{}", rand::random::<u64>()));
		std::fs::create_dir(&dir).unwrap();
		let socket = dir.join("s");
		let drive = Arc::new(Drive {
			contents: Mutex::new(bytes(len)),
			version: Mutex::new("one".into()),
			reads: AtomicUsize::new(0),
			together: AtomicUsize::new(0),
			most_together: AtomicUsize::new(0),
			failing: AtomicUsize::new(0),
			short: AtomicUsize::new(0),
			delay: Duration::from_millis(delay),
		});
		let served = drive.clone();
		let listener = runtime.block_on(async { tokio::net::UnixListener::bind(&socket).unwrap() });
		runtime.spawn(async move {
			while let Ok((stream, _)) = listener.accept().await {
				tokio::spawn(serve(served.clone(), stream));
			}
		});
		let client = VaultClient::with_authorization(socket, "Basic secret");
		Setup { drive, client, dir, runtime }
	}

	impl Setup {
		fn open(&self) -> io::Result<Remote> {
			Remote::open(self.client.clone(), "/box.hc", self.runtime.handle().clone(), Arc::default())
		}
	}

	fn read(remote: &Remote, offset: u64, len: usize) -> io::Result<Vec<u8>> {
		let mut buf = vec![0; len];
		remote.read_at(offset, &mut buf).map(|()| buf)
	}

	#[test]
	fn any_part_reads_as_it_is_in_the_drive() {
		let len = 5 * BLOCK as usize + 777;
		let setup = setup(len, 0);
		let remote = setup.open().unwrap();
		let whole = setup.drive.contents.lock().unwrap().clone();
		assert_eq!(remote.len().unwrap(), len as u64);
		let mut at = 7u64;
		for step in 0..200u64 {
			at = (at * 6_364_136_223 + step) % len as u64;
			let count = ((at as usize * 31) % (2 * BLOCK as usize)).min(len - at as usize);
			assert_eq!(read(&remote, at, count).unwrap(), whole[at as usize..at as usize + count]);
		}
		// To its end and not past it.
		assert_eq!(read(&remote, len as u64 - 10, 10).unwrap(), whole[len - 10..]);
		assert_eq!(read(&remote, len as u64 - 10, 11).unwrap_err().kind(), io::ErrorKind::UnexpectedEof);
		assert_eq!(read(&remote, u64::MAX - 1, 8).unwrap_err().kind(), io::ErrorKind::UnexpectedEof);
	}

	#[test]
	fn it_is_never_written() {
		let setup = setup(BLOCK as usize, 0);
		let remote = setup.open().unwrap();
		assert_eq!(remote.write_at(0, b"x").unwrap_err().kind(), io::ErrorKind::ReadOnlyFilesystem);
	}

	#[test]
	fn only_the_parts_wanted_are_fetched_and_few_are_kept() {
		let setup = setup(60 * BLOCK as usize, 0);
		let remote = setup.open().unwrap();
		let fetched = || remote.shared.opening.fetched.load(Ordering::SeqCst);
		// Far apart: one small fetch each.
		for index in [0u64, 40, 20, 50] {
			read(&remote, index * BLOCK + 5, 100).unwrap();
			read(&remote, index * BLOCK + 9000, 100).unwrap();
		}
		assert_eq!(setup.drive.reads.load(Ordering::SeqCst), 4);
		assert!(fetched() <= BLOCK, "{}", fetched());
		// All of a large read is asked for at once.
		read(&remote, 30 * BLOCK, 4 * BLOCK as usize).unwrap();
		assert_eq!(setup.drive.reads.load(Ordering::SeqCst), 5);
		// Read through: all of it once, and no more kept than the limit.
		let before = fetched();
		for index in 0..60 * 16 {
			read(&remote, index * BLOCK / 16, BLOCK as usize / 16).unwrap();
			assert!(remote.shared.state().blocks.len() <= KEPT + COMING + FETCH as usize);
		}
		assert!(fetched() - before <= 62 * BLOCK, "{}", fetched() - before);
		assert!(setup.drive.most_together.load(Ordering::SeqCst) <= AT_ONCE);
	}

	#[test]
	fn what_is_told_to_come_is_there() {
		let setup = setup(30 * BLOCK as usize, 150);
		let remote = setup.open().unwrap();
		let started = Instant::now();
		for place in 0..8u64 {
			remote.prefetch(place * 3 * BLOCK, 100_000);
		}
		for place in 0..8u64 {
			read(&remote, place * 3 * BLOCK, 100_000).unwrap();
		}
		// Four at once, not one after another (1.2 s).
		assert!(started.elapsed() < Duration::from_millis(700), "{:?}", started.elapsed());
	}

	#[test]
	fn a_cancelled_opening_stops_waiting() {
		let setup = setup(8 * BLOCK as usize, 5000);
		let remote = setup.open().unwrap();
		let opening = remote.shared.opening.clone();
		std::thread::spawn(move || {
			std::thread::sleep(Duration::from_millis(200));
			opening.cancelled.store(true, Ordering::Relaxed);
		});
		let started = Instant::now();
		assert_eq!(read(&remote, 0, 50).unwrap_err().kind(), io::ErrorKind::Interrupted);
		assert!(started.elapsed() < Duration::from_millis(1500));
	}

	#[test]
	fn reading_through_a_far_drive_does_not_wait_for_each_block() {
		let setup = setup(25 * BLOCK as usize, 200);
		let remote = setup.open().unwrap();
		let started = Instant::now();
		for index in 0..25 * 32 {
			read(&remote, index * BLOCK / 32, BLOCK as usize / 32).unwrap();
		}
		// A megabyte at a time it would take 5 s.
		assert!(started.elapsed() < Duration::from_millis(3000), "{:?}", started.elapsed());
	}

	#[test]
	fn passing_failures_are_tried_again_and_lasting_ones_told() {
		let setup = setup(18 * BLOCK as usize, 0);
		let remote = setup.open().unwrap();
		let whole = setup.drive.contents.lock().unwrap().clone();
		// Blocks apart from each other: none is fetched ahead.
		setup.drive.failing.store(2, Ordering::SeqCst);
		assert_eq!(read(&remote, 0, 50).unwrap(), whole[..50]);
		setup.drive.short.store(1, Ordering::SeqCst);
		// Cut short, it's taken up again from there.
		assert_eq!(read(&remote, 4 * BLOCK, 200_000).unwrap(), whole[4 * BLOCK as usize..4 * BLOCK as usize + 200_000]);
		setup.drive.failing.store(TRIES as usize, Ordering::SeqCst);
		assert!(read(&remote, 8 * BLOCK, 50).unwrap_err().to_string().contains("couldn't be read from its drive"));
		// Back again: read, not failed for good.
		assert_eq!(read(&remote, 8 * BLOCK, 50).unwrap(), whole[8 * BLOCK as usize..8 * BLOCK as usize + 50]);
	}

	#[test]
	fn a_container_changed_or_gone_meanwhile_is_not_read_on() {
		let setup = setup(4 * BLOCK as usize, 0);
		let remote = setup.open().unwrap();
		read(&remote, 0, 50).unwrap();
		*setup.drive.version.lock().unwrap() = "two".into();
		assert!(read(&remote, 2 * BLOCK, 50).unwrap_err().to_string().contains("changed in its drive"));
		*setup.drive.version.lock().unwrap() = "one".into();
		setup.drive.contents.lock().unwrap().push(0);
		assert!(read(&remote, 3 * BLOCK, 50).unwrap_err().to_string().contains("changed in its drive"));
		assert_eq!(
			Remote::open(setup.client.clone(), "/other.hc", setup.runtime.handle().clone(), Arc::default()).err().unwrap().kind(),
			io::ErrorKind::NotFound
		);
	}

	/// Every file under `at`, read whole.
	fn files(fs: &dyn sd_diskfs::Filesystem, at: &str, out: &mut std::collections::BTreeMap<String, Vec<u8>>) {
		let entries = match fs.list(at) {
			Ok(entries) => entries,
			// The NTFS image has 512-byte clusters, smaller than its file
			// records; one lies in two places, which isn't read anywhere.
			Err(error) => {
				out.insert(at.to_string(), error.to_string().into_bytes());
				return;
			}
		};
		for entry in entries {
			let path = format!("{}/{}", at.trim_end_matches('/'), entry.name);
			if entry.is_dir {
				files(fs, &path, out);
				continue;
			}
			let mut contents = vec![0; entry.size as usize];
			let mut done = 0;
			while done < contents.len() {
				let count = fs.read(&path, done as u64, &mut contents[done..]).unwrap();
				assert!(count > 0, "{path} ends early");
				done += count;
			}
			out.insert(path, contents);
		}
	}

	struct InsideOf(sd_veracrypt::Volume<Remote>);

	impl sd_diskfs::Device for InsideOf {
		fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
			self.0.read_at(offset, buf).map_err(|e| io::Error::other(e.to_string()))
		}
		fn write_at(&self, _: u64, _: &[u8]) -> io::Result<()> {
			Err(io::ErrorKind::ReadOnlyFilesystem.into())
		}
		fn len(&self) -> u64 {
			self.0.len()
		}
		fn is_writable(&self) -> bool {
			false
		}
	}

	/// exFAT and NTFS volumes (made by those systems' own tools) in a
	/// VeraCrypt container in a drive hold the files they do locally.
	#[test]
	fn exfat_and_ntfs_containers_read_from_a_drive() {
		use sd_veracrypt::{create, encryption, CreateOptions, Filesystem, KeyHash, OpenOptions, Volume};
		for (name, kind) in [("exfat.img", "exFAT"), ("ntfs-testfs1.img", "NTFS")] {
			let vector = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../diskfs/tests/vectors").join(name);
			let image = std::fs::read(&vector).unwrap();
			let setup = setup(1, 5);
			let path = setup.dir.join("box.hc");
			let options = CreateOptions {
				size: image.len() as u64 + (1 << 20),
				encryption: encryption("AES").unwrap(),
				hash: KeyHash::Sha512,
				pim: 1,
				filesystem: Filesystem::None,
				quick: true,
			};
			let password = b"a password of twenty or more";
			create(&path, password, &options, |_, _| {}).unwrap();
			let how = |read_only| OpenOptions { pim: 1, hash: Some(KeyHash::Sha512), read_only };
			let file = std::fs::File::options().read(true).write(true).open(&path).unwrap();
			Volume::open(file, password, &how(false)).unwrap().write_at(0, &image).unwrap();
			*setup.drive.contents.lock().unwrap() = std::fs::read(&path).unwrap();

			let volume = Volume::open(setup.open().unwrap(), password, &how(true)).unwrap();
			let inside = sd_diskfs::open(Arc::new(InsideOf(volume))).unwrap();
			assert_eq!(inside.kind().name(), kind);
			let local = sd_diskfs::open(Arc::new(sd_diskfs::FileDevice::open(&vector, false).unwrap())).unwrap();
			let (mut there, mut here) = Default::default();
			files(&*local, "/", &mut here);
			files(&*inside, "/", &mut there);
			assert!(!here.is_empty() && there == here, "{name}");
			println!("{kind}: {} files, {} bytes, the same", there.len(), there.values().map(Vec::len).sum::<usize>());
		}
	}

	#[test]
	fn the_drives_password_is_needed() {
		let setup = setup(BLOCK as usize, 0);
		let client = VaultClient::with_authorization(setup.dir.join("s"), "Basic wrong");
		assert!(Remote::open(client, "/box.hc", setup.runtime.handle().clone(), Arc::default()).is_err());
	}

	#[test]
	fn many_readers_get_what_they_asked_for() {
		let setup = setup(40 * BLOCK as usize + 5, 2);
		let remote = Arc::new(setup.open().unwrap());
		let whole = Arc::new(setup.drive.contents.lock().unwrap().clone());
		let readers: Vec<_> = (0..8u64)
			.map(|reader| {
				let (remote, whole) = (remote.clone(), whole.clone());
				std::thread::spawn(move || {
					for step in 0..60u64 {
						let at = (reader * 5 * BLOCK + step * 700_001) % (whole.len() as u64 - 300_000);
						assert!(read(&remote, at, 300_000).unwrap() == whole[at as usize..at as usize + 300_000]);
					}
				})
			})
			.collect();
		for reader in readers {
			reader.join().unwrap();
		}
	}
}
