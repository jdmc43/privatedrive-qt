//! Mailboxes (mbox: Thunderbird's, Apple Mail's, Google Takeout's) and
//! single messages (.eml) as folders of messages.
//!
//! A mailbox has no list of its messages, so it's read through once, its
//! messages appearing as they're found; only where each is, who from, about
//! what and when are kept. A small one is a single folder; a large one is
//! in folders by year and month (`2024/2024-03`), those of no known date in
//! `Undated`.
//!
//! What the app shows of a message, `<message>.eml`, is beside it though not
//! listed: `<message>.eml/.view` (JSON: headers, text, HTML, attachments)
//! and each attachment, decoded, at `<message>.eml/.parts/<n>/<name>`.

use std::{
	collections::{BTreeMap, HashSet},
	hash::{DefaultHasher, Hash, Hasher},
	io,
	sync::{
		atomic::{AtomicBool, Ordering},
		Arc, Mutex, MutexGuard,
	},
	time::{Duration, SystemTime, UNIX_EPOCH},
};

use chrono::Datelike;
use mail_parser::{Address, Message, MessageParser, MimeHeaders, PartType};
use sd_diskfs::{Entry, Filesystem, Kind};
use sd_veracrypt::BlockSource;

use crate::{invalid, normalize, Progress};

const PIECE: usize = 1 << 20;
/// Read whole before it's shown, up to this size.
const SMALL: u64 = 32 << 20;
/// In one folder, up to this many.
const ONE_FOLDER: usize = 2000;
/// Of a message's headers, this much is looked at for the list.
const HEAD: usize = 64 * 1024;
const LARGEST_MESSAGE: u64 = 200 << 20;
/// Of a message's text shown.
const LARGEST_TEXT: usize = 4 << 20;
const UNDATED: &str = "Undated";

pub(crate) struct Mail {
	shared: Arc<Shared>,
	/// The message looked at last: its view and its attachments.
	parsed: Mutex<Option<(u64, Arc<Parsed>)>>,
}

struct Shared {
	source: Arc<dyn BlockSource>,
	index: Mutex<Index>,
	progress: Arc<Progress>,
	closed: AtomicBool,
}

struct Found {
	start: u64,
	end: u64,
	date: Option<i64>,
	name: String,
}

#[derive(Default)]
struct Index {
	/// By year and month.
	grouped: bool,
	/// Folder (`2024/2024-03`, or none) to its messages.
	folders: BTreeMap<String, Vec<Found>>,
	names: HashSet<u64>,
}

struct Parsed {
	view: Vec<u8>,
	parts: Vec<(String, Vec<u8>)>,
}

impl Drop for Mail {
	fn drop(&mut self) {
		self.shared.closed.store(true, Ordering::Relaxed);
	}
}

/// Text fit for a file's name, of at most `most` characters.
fn tidy(text: &str, most: usize) -> String {
	let text: String = text
		.chars()
		.map(|c| match c {
			'/' | '\\' => '-',
			':' => '\u{2236}',
			c if c.is_control() => ' ',
			// Marks that reorder text could dress a name up as another.
			'\u{200e}' | '\u{200f}' | '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}' => ' ',
			c => c,
		})
		.collect();
	let text = text.split_whitespace().collect::<Vec<_>>().join(" ");
	let mut short: String = text.chars().take(most).collect();
	if short.len() < text.len() {
		short = short.trim_end().to_string() + "…";
	}
	short.trim_start_matches('.').to_string()
}

fn people(address: Option<&Address<'_>>) -> String {
	let one = |a: &mail_parser::Addr<'_>| match (a.name.as_deref().filter(|n| !n.trim().is_empty()), a.address.as_deref()) {
		(Some(name), Some(address)) if name != address => format!("{name} <{address}>"),
		(Some(name), _) => name.to_string(),
		(None, Some(address)) => address.to_string(),
		(None, None) => String::new(),
	};
	address.map(|a| a.iter().map(one).filter(|s| !s.is_empty()).collect::<Vec<_>>().join(", ")).unwrap_or_default()
}

impl Index {
	fn add(&mut self, start: u64, end: u64, head: &[u8]) {
		let message = MessageParser::default().parse_headers(head);
		let subject = message.as_ref().and_then(|m| m.subject()).map(|s| tidy(s, 100)).filter(|s| !s.is_empty());
		let from = message.as_ref().and_then(|m| m.from()).and_then(|a| a.first()).and_then(|a| {
			a.name.as_deref().filter(|n| !n.trim().is_empty()).or(a.address.as_deref()).map(|s| tidy(s, 40))
		});
		let date = message.as_ref().and_then(|m| m.date()).filter(|d| (1970..=2200).contains(&d.year)).map(|d| d.to_timestamp());
		let mut name = subject.unwrap_or_else(|| "No subject".into());
		if let Some(from) = from.filter(|f| !f.is_empty()) {
			name = format!("{name} — {from}");
		}
		let folder = if self.grouped { folder_of(date) } else { String::new() };
		self.put(folder, Found { start, end, date, name });
	}

	fn put(&mut self, folder: String, mut found: Found) {
		let plain = found.name.trim_end_matches(".eml").to_string();
		let mut same = 1;
		loop {
			found.name = if same == 1 { format!("{plain}.eml") } else { format!("{plain} ({same}).eml") };
			let mut hasher = DefaultHasher::new();
			(&folder, &found.name).hash(&mut hasher);
			if self.names.insert(hasher.finish()) {
				break;
			}
			// Many alike ("No subject"): not counted through each time.
			same = if same < 20 { same + 1 } else { found.start + 1 };
		}
		self.folders.entry(folder).or_default().push(found);
	}

	fn group(&mut self) {
		self.grouped = true;
		self.names.clear();
		for found in std::mem::take(&mut self.folders).into_values().flatten() {
			let folder = folder_of(found.date);
			// "(2)" given in the one folder goes with it.
			self.put(folder, found);
		}
	}
}

fn folder_of(date: Option<i64>) -> String {
	match date.and_then(|d| chrono::DateTime::from_timestamp(d, 0)) {
		Some(date) => format!("{0}/{0}-{1:02}", date.year(), date.month()),
		None => UNDATED.into(),
	}
}

/// Whether a line starting "From " starts a message: it has a time in it.
fn starts_message(line: &[u8]) -> bool {
	line.windows(5).any(|w| w[0].is_ascii_digit() && w[1].is_ascii_digit() && w[2] == b':' && w[3].is_ascii_digit() && w[4].is_ascii_digit())
}

/// Reads a mailbox through, telling where each message is.
struct Scan {
	kept: Vec<u8>,
	/// Where `kept` starts in the file.
	at: u64,
	/// Up to where in `kept` it's been looked through.
	seen: usize,
	message: Option<(u64, Vec<u8>, bool)>,
}

impl Scan {
	fn new() -> Self {
		Self { kept: Vec::new(), at: 0, seen: 0, message: None }
	}

	/// The message's headers, from what goes by.
	fn take(&mut self, to: usize) {
		if let Some((_, head, open)) = &mut self.message {
			if *open {
				let before = head.len().saturating_sub(3);
				head.extend_from_slice(&self.kept[self.seen..to]);
				let blank = [&b"\n\n"[..], b"\n\r\n"].iter().filter_map(|b| memchr::memmem::find(&head[before..], b)).min();
				if let Some(blank) = blank {
					head.truncate(before + blank + 1);
					*open = false;
				} else if head.len() >= HEAD {
					head.truncate(HEAD);
					*open = false;
				}
			}
		}
		self.seen = to;
	}

	/// More of the file; `last` when there's no more after.
	fn add(&mut self, piece: &[u8], last: bool, found: &mut impl FnMut(u64, u64, &[u8])) {
		self.kept.extend_from_slice(piece);
		let mut look = self.seen;
		while let Some(hit) = memchr::memmem::find(&self.kept[look..], b"From ").map(|hit| look + hit) {
			let place = self.at + hit as u64;
			let blank_before = place == 0 || (hit >= 2 && (self.kept[..hit].ends_with(b"\n\n") || self.kept[..hit].ends_with(b"\n\r\n")));
			look = hit + 5;
			if !blank_before {
				continue;
			}
			let line_end = memchr::memchr(b'\n', &self.kept[hit..]).map(|n| hit + n + 1);
			let line_end = match line_end {
				Some(end) => end,
				None if last || self.kept.len() - hit > 1000 => continue,
				// The rest of the line is in the next piece.
				None => {
					self.take(hit.max(self.seen));
					return self.forget();
				}
			};
			if line_end - hit > 1000 || !starts_message(&self.kept[hit..line_end]) {
				continue;
			}
			self.take(hit.max(self.seen));
			if let Some((start, head, _)) = self.message.take() {
				found(start, place, &head);
			}
			self.message = Some((self.at + line_end as u64, Vec::new(), true));
			self.seen = line_end;
			look = line_end;
		}
		// "From " may be cut in two.
		let to = if last { self.kept.len() } else { self.kept.len().saturating_sub(5) };
		self.take(to.max(self.seen));
		if last {
			if let Some((start, head, _)) = self.message.take() {
				found(start, self.at + self.kept.len() as u64, &head);
			}
		}
		self.forget();
	}

	/// All but the last few bytes seen, needed to know a blank line.
	fn forget(&mut self) {
		let gone = self.seen.saturating_sub(4);
		self.kept.drain(..gone);
		self.at += gone as u64;
		self.seen -= gone;
	}
}

impl Shared {
	fn index(&self) -> MutexGuard<'_, Index> {
		self.index.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
	}

	fn scan(&self, len: u64, told: &dyn Fn(u64, u64)) -> io::Result<()> {
		let mut scan = Scan::new();
		let mut piece = vec![0; PIECE];
		let mut at = 0;
		while at < len && !self.closed.load(Ordering::Relaxed) {
			let count = (len - at).min(PIECE as u64) as usize;
			self.source.prefetch(at, (len - at).min(16 * PIECE as u64));
			self.source.read_at(at, &mut piece[..count])?;
			at += count as u64;
			scan.add(&piece[..count], at == len, &mut |start, end, head| self.index().add(start, end, head));
			self.progress.read.store(at, Ordering::Relaxed);
			told(at, len);
		}
		Ok(())
	}
}

impl Mail {
	/// `single`: the file is one message.
	pub(crate) fn open(source: Arc<dyn BlockSource>, single: bool, told: &dyn Fn(u64, u64)) -> io::Result<(Arc<dyn Filesystem>, Arc<Progress>)> {
		let len = source.len()?;
		let progress = Arc::new(Progress::default());
		progress.total.store(len, Ordering::Relaxed);
		let shared = Arc::new(Shared {
			source,
			index: Mutex::new(Index { grouped: !single && len > SMALL, ..Index::default() }),
			progress: progress.clone(),
			closed: AtomicBool::new(false),
		});
		if single {
			let mut head = vec![0; len.min(HEAD as u64) as usize];
			shared.source.read_at(0, &mut head)?;
			shared.index().add(0, len, &head);
			progress.finished.store(true, Ordering::Release);
		} else if len <= SMALL {
			shared.scan(len, told)?;
			let mut index = shared.index();
			if index.folders.values().map(Vec::len).sum::<usize>() > ONE_FOLDER {
				index.group();
			}
			progress.finished.store(true, Ordering::Release);
		} else {
			let shared = shared.clone();
			std::thread::Builder::new().name("mailbox".into()).spawn(move || {
				if shared.scan(len, &|_, _| {}).is_err() {
					shared.progress.failed.store(true, Ordering::Release);
				}
				shared.progress.finished.store(true, Ordering::Release);
			})?;
		}
		Ok((Arc::new(Self { shared, parsed: Mutex::new(None) }), progress))
	}

	/// The message at `path`, and what of it: nothing, `.view`, `.parts/…`.
	fn find(&self, path: &str) -> io::Result<(u64, u64, Option<i64>, String, String)> {
		let path = normalize(path);
		let index = self.shared.index();
		let mut rest = path.trim_start_matches('/');
		let mut folder = "";
		if index.grouped {
			let depth = if rest.split('/').next() == Some(UNDATED) { 1 } else { 2 };
			let cut = rest.match_indices('/').nth(depth - 1).map(|(at, _)| at).ok_or(io::ErrorKind::NotFound)?;
			(folder, rest) = (&rest[..cut], &rest[cut + 1..]);
		}
		let (name, part) = rest.split_once('/').unwrap_or((rest, ""));
		let found = index.folders.get(folder).and_then(|all| all.iter().find(|f| f.name == name)).ok_or(io::ErrorKind::NotFound)?;
		Ok((found.start, found.end, found.date, found.name.clone(), part.to_string()))
	}

	fn parsed(&self, start: u64, end: u64) -> io::Result<Arc<Parsed>> {
		let mut last = self.parsed.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
		if let Some((of, parsed)) = &*last {
			if *of == start {
				return Ok(parsed.clone());
			}
		}
		*last = None;
		if end - start > LARGEST_MESSAGE {
			return Err(invalid("this message is too large to show"));
		}
		let mut raw = vec![0; (end - start) as usize];
		self.shared.source.read_at(start, &mut raw)?;
		let raw = unquoted(raw);
		let message = MessageParser::default().parse(&raw).ok_or_else(|| invalid("this message can't be read"))?;
		let parsed = Arc::new(parse(&message));
		*last = Some((start, parsed.clone()));
		Ok(parsed)
	}

	/// A part of a message: its name and contents.
	fn part(parsed: &Parsed, part: &str) -> io::Result<(String, Vec<u8>)> {
		if part == ".view" {
			return Ok((".view".into(), parsed.view.clone()));
		}
		let number = part.strip_prefix(".parts/").and_then(|p| p.split('/').next()).and_then(|n| n.parse::<usize>().ok());
		number.and_then(|n| parsed.parts.get(n)).cloned().ok_or_else(|| io::ErrorKind::NotFound.into())
	}
}

/// Lines a mailbox kept from looking like a new message (">From …"), as
/// they were.
fn unquoted(raw: Vec<u8>) -> Vec<u8> {
	if memchr::memmem::find(&raw, b"\n>").is_none() {
		return raw;
	}
	let mut out = Vec::with_capacity(raw.len());
	for line in raw.split_inclusive(|b| *b == b'\n') {
		let quotes = line.iter().take_while(|b| **b == b'>').count();
		out.extend_from_slice(if quotes > 0 && line[quotes..].starts_with(b"From ") { &line[1..] } else { line });
	}
	out
}

fn shortened(text: &str) -> &str {
	let mut end = text.len().min(LARGEST_TEXT);
	while !text.is_char_boundary(end) {
		end -= 1;
	}
	&text[..end]
}

fn parse(message: &Message<'_>) -> Parsed {
	let html = message.html_part(0).and_then(|part| match &part.body {
		PartType::Html(html) => Some(html.as_ref()),
		_ => None,
	});
	let text = message.body_text(0).unwrap_or_default();
	let mut parts = Vec::new();
	let mut listed = Vec::new();
	for (number, part) in message.attachments().enumerate() {
		let kind = part.content_type().map(|t| format!("{}/{}", t.ctype(), t.subtype().unwrap_or("octet-stream"))).unwrap_or_default();
		let name = part.attachment_name().map(|n| tidy(n, 120)).filter(|n| !n.is_empty()).unwrap_or_else(|| {
			let extension = match kind.as_str() {
				"message/rfc822" => "eml",
				"text/html" => "html",
				"text/calendar" => "ics",
				"text/plain" => "txt",
				"image/jpeg" => "jpg",
				"image/svg+xml" => "svg",
				other => other.strip_prefix("image/").unwrap_or("bin"),
			};
			format!("Attachment {}.{extension}", number + 1)
		});
		let contents = part.contents().to_vec();
		listed.push(serde_json::json!({
			"name": name,
			"size": contents.len(),
			"type": kind,
			"cid": part.content_id().unwrap_or_default().trim_matches(['<', '>']),
			"path": format!(".parts/{number}/{name}"),
		}));
		parts.push((name, contents));
	}
	let view = serde_json::json!({
		"from": people(message.from()),
		"to": people(message.to()),
		"cc": people(message.cc()),
		"subject": message.subject().unwrap_or_default(),
		"date": message.date().map(|d| d.to_timestamp()),
		"text": shortened(&text),
		"html": html.map(shortened),
		"shortened": text.len() > LARGEST_TEXT || html.is_some_and(|h| h.len() > LARGEST_TEXT),
		"attachments": listed,
	});
	Parsed { view: view.to_string().into_bytes(), parts }
}

fn time(date: Option<i64>) -> Option<SystemTime> {
	date.and_then(|d| u64::try_from(d).ok()).map(|d| UNIX_EPOCH + Duration::from_secs(d))
}

impl Filesystem for Mail {
	fn kind(&self) -> Kind {
		Kind::Mail
	}

	fn list(&self, path: &str) -> io::Result<Vec<Entry>> {
		let path = normalize(path);
		let folder = path.trim_start_matches('/');
		let index = self.shared.index();
		if let Some(messages) = index.folders.get(folder) {
			let entry = |f: &Found| Entry { name: f.name.clone(), is_dir: false, size: f.end - f.start, modified: time(f.date) };
			return Ok(messages.iter().map(entry).collect());
		}
		let inside = if folder.is_empty() { String::new() } else { format!("{folder}/") };
		let mut names: Vec<&str> =
			index.folders.keys().filter_map(|f| f.strip_prefix(&inside)).filter_map(|f| f.split('/').next()).collect();
		names.dedup();
		if names.is_empty() && !folder.is_empty() {
			return Err(io::ErrorKind::NotFound.into());
		}
		Ok(names.into_iter().map(|name| Entry { name: name.into(), is_dir: true, size: 0, modified: None }).collect())
	}

	fn stat(&self, path: &str) -> io::Result<Entry> {
		if let Ok((start, end, date, name, part)) = self.find(path) {
			if part.is_empty() {
				return Ok(Entry { name, is_dir: false, size: end - start, modified: time(date) });
			}
			let (name, contents) = Self::part(&*self.parsed(start, end)?, &part)?;
			return Ok(Entry { name, is_dir: false, size: contents.len() as u64, modified: time(date) });
		}
		let path = normalize(path);
		self.list(&path)?;
		Ok(Entry { name: path.rsplit('/').next().unwrap_or_default().into(), is_dir: true, size: 0, modified: None })
	}

	fn read(&self, path: &str, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
		let (start, end, _, _, part) = self.find(path)?;
		if part.is_empty() {
			let left = (end - start).saturating_sub(offset);
			let count = left.min(buf.len() as u64) as usize;
			self.shared.source.read_at(start + offset, &mut buf[..count])?;
			return Ok(count);
		}
		let parsed = self.parsed(start, end)?;
		let number = part.strip_prefix(".parts/").and_then(|p| p.split('/').next()).and_then(|n| n.parse::<usize>().ok());
		let contents = match number {
			Some(number) => &parsed.parts.get(number).ok_or(io::ErrorKind::NotFound)?.1,
			None if part == ".view" => &parsed.view,
			None => return Err(io::ErrorKind::NotFound.into()),
		};
		let from = contents.get((offset as usize).min(contents.len())..).unwrap_or_default();
		let count = from.len().min(buf.len());
		buf[..count].copy_from_slice(&from[..count]);
		Ok(count)
	}

	crate::read_only!();
}
