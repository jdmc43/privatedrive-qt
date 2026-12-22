//! Archives made by the tools people use, read back by this crate.
use std::{collections::BTreeMap, io, path::Path, process::Command, sync::Arc, time::{Duration, Instant}};

use sd_archives::open;
use sd_diskfs::Filesystem;

fn pseudo(len: usize, seed: u64) -> Vec<u8> {
	let mut x = seed | 1;
	(0..len).map(|_| { x ^= x << 13; x ^= x >> 7; x ^= x << 17; x as u8 }).collect()
}

/// Bytes that deflate, and differ all along.
fn wordy(len: usize) -> Vec<u8> {
	let mut out = Vec::with_capacity(len + 40);
	let mut n = 0u64;
	while out.len() < len {
		out.extend_from_slice(format!("line {n} says {}\n", n.wrapping_mul(2_654_435_761) % 9973).as_bytes());
		n += 1;
	}
	out.truncate(len);
	out
}

fn mount(path: &Path) -> io::Result<sd_archives::Opened> {
	open(Box::new(std::fs::File::open(path)?), path.file_name().unwrap().to_str().unwrap(), &|_, _| {})
}

fn read(fs: &dyn Filesystem, path: &str) -> io::Result<Vec<u8>> {
	let mut out = vec![0; fs.stat(path)?.size as usize];
	let mut done = 0;
	while done < out.len() {
		let piece = (done + 300_000).min(out.len());
		let count = fs.read(path, done as u64, &mut out[done..piece])?;
		assert!(count > 0);
		done += count;
	}
	Ok(out)
}

fn walk(fs: &dyn Filesystem, at: &str, out: &mut BTreeMap<String, Vec<u8>>) {
	for entry in fs.list(at).unwrap() {
		let path = format!("{}/{}", at.trim_end_matches('/'), entry.name);
		assert_eq!(fs.stat(&path).unwrap().is_dir, entry.is_dir);
		if entry.is_dir { walk(fs, &path, out) } else { out.insert(path.clone(), read(fs, &path).unwrap()); }
	}
}

fn python(code: &str, args: &[&Path]) {
	assert!(Command::new("python3").arg("-c").arg(code).args(args).status().unwrap().success());
}

#[test]
fn a_zip_holds_what_went_in() {
	let dir = tempfile::tempdir().unwrap();
	let files: BTreeMap<String, Vec<u8>> = BTreeMap::from([
		("/a.txt".into(), b"hello".to_vec()),
		("/empty".into(), vec![]),
		("/deep/er/words.txt".into(), wordy(3_000_000)),
		("/deep/noise.bin".into(), pseudo(700_000, 3)),
		("/Ünïcødé/naïve.txt".into(), b"unicode".to_vec()),
	]);
	let from = dir.path().join("from");
	for (path, contents) in &files {
		let to = from.join(&path[1..]);
		std::fs::create_dir_all(to.parent().unwrap()).unwrap();
		std::fs::write(to, contents).unwrap();
	}
	std::fs::create_dir(from.join("nothing here")).unwrap();
	let made = dir.path().join("made.zip");
	python("import sys,os,zipfile\nz=zipfile.ZipFile(sys.argv[1],'w')\nfor r,ds,fs in os.walk(sys.argv[2]):\n  for d in ds: z.write(os.path.join(r,d),os.path.relpath(os.path.join(r,d),sys.argv[2]))\n  for f in fs:\n    p=os.path.join(r,f); z.write(p,os.path.relpath(p,sys.argv[2]),zipfile.ZIP_STORED if f.endswith('bin') else zipfile.ZIP_DEFLATED)\nz.comment=b'a comment with PK\\x05\\x06 in it'\nz.close()", &[&made, &from]);
	// As it is, and with something before it (a self-extracting one).
	let moved = dir.path().join("moved.zip");
	std::fs::write(&moved, [pseudo(12_345, 9), std::fs::read(&made).unwrap()].concat()).unwrap();
	for path in [&made, &moved] {
		let zip = mount(path).unwrap();
		let mut found = BTreeMap::new();
		walk(&*zip.fs, "/", &mut found);
		assert!(found == files, "{path:?}: {:?}", found.keys());
		assert!(zip.fs.stat("/nothing here").unwrap().is_dir);
		assert_eq!(zip.fs.list("/nothing here").unwrap().len(), 0);
		assert_eq!(zip.fs.create("/x").unwrap_err().kind(), io::ErrorKind::ReadOnlyFilesystem);
		assert_eq!(zip.fs.stat("/none").unwrap_err().kind(), io::ErrorKind::NotFound);
	}
}

#[test]
fn any_part_of_a_deflated_file_reads_soon() {
	let dir = tempfile::tempdir().unwrap();
	let words = wordy(60_000_000);
	std::fs::write(dir.path().join("words"), &words).unwrap();
	let made = dir.path().join("made.zip");
	python("import sys,zipfile\nz=zipfile.ZipFile(sys.argv[1],'w',zipfile.ZIP_DEFLATED); z.write(sys.argv[2],'words'); z.close()", &[&made, &dir.path().join("words")]);
	let zip = mount(&made).unwrap();
	let mut at = 11u64;
	for step in 0..120u64 {
		at = (at * 6_364_136_223 + step) % (words.len() as u64 - 100_000);
		let mut buf = vec![0; 100_000];
		assert_eq!(zip.fs.read("/words", at, &mut buf).unwrap(), buf.len());
		assert!(buf == words[at as usize..at as usize + buf.len()], "at {at}");
	}
	assert!(read(&*zip.fs, "/words").unwrap() == words);
}

#[test]
fn bad_zips_are_refused_not_believed() {
	let dir = tempfile::tempdir().unwrap();
	let made = dir.path().join("made.zip");
	python("import sys,zipfile\nz=zipfile.ZipFile(sys.argv[1],'w',zipfile.ZIP_DEFLATED); z.writestr('../../up','x'); z.writestr('/top','top'); z.writestr('w', 'words '*50000); z.close()", &[&made]);
	let good = std::fs::read(&made).unwrap();
	let zip = mount(&made).unwrap();
	let mut names: Vec<_> = zip.fs.list("/").unwrap().into_iter().map(|e| e.name).collect();
	names.sort();
	assert_eq!(names, ["top", "w"]);
	let broken = dir.path().join("broken.zip");
	// Cut short, or not a zip.
	for bytes in [&good[..good.len() - 30], &good[..10], b"", b"not a zip at all, nor anything like one"] {
		std::fs::write(&broken, bytes).unwrap();
		assert!(mount(&broken).is_err());
	}
	// Any byte changed: an error, or right, never a crash.
	for at in 0..good.len() {
		let mut bytes = good.clone();
		bytes[at] ^= 0x55;
		std::fs::write(&broken, &bytes).unwrap();
		if let Ok(zip) = mount(&broken) {
			for name in ["/w", "/top"] {
				if let Ok(contents) = read_quietly(&*zip.fs, name) {
					let right: &[u8] = if name == "/w" { &b"words ".repeat(50_000) } else { b"top" };
					assert!(contents == right || contents.len() < right.len(), "byte {at}: {name} read wrong");
				}
			}
		}
	}
}

fn read_quietly(fs: &dyn Filesystem, path: &str) -> io::Result<Vec<u8>> {
	let size = fs.stat(path)?.size;
	if size > 10_000_000 {
		return Err(io::Error::other("a size changed"));
	}
	read(fs, path)
}

const MAIL: &str = "From 1@xxx Tue Mar 05 10:00:00 +0000 2024\r\nFrom: =?UTF-8?Q?Zo=C3=AB?= <zoe@example.com>\r\nTo: Me <me@example.com>, you@example.com\r\nSubject: Lunch / plans\r\nDate: Tue, 5 Mar 2024 10:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: multipart/alternative; boundary=c\r\n\r\n--c\r\nContent-Type: text/plain; charset=utf-8\r\n\r\nSee you.\r\n\r\n>From here it is easy.\r\n--c\r\nContent-Type: text/html\r\n\r\n<p>See <b>you</b><img src=\"https://track.example/x.gif\"></p>\r\n--c--\r\n--b\r\nContent-Type: application/pdf; name=\"menu.pdf\"\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment; filename=\"menu.pdf\"\r\n\r\nJVBERi0xLjQ=\r\n--b--\r\n\r\nFrom 2@xxx Wed Apr 10 09:30:00 +0000 2024\r\nFrom: bob@example.com\r\nSubject: Lunch / plans\r\nDate: Wed, 10 Apr 2024 09:30:00 +0000\r\n\r\nFrom now on: a line like a separator, but not one.\r\n\r\nFrom my side, fine too.\r\n\r\nFrom 3@xxx Wed Apr 10 09:31:00 +0000 2024\r\nSubject: Lunch / plans\r\nFrom: bob@example.com\r\n\r\nno date\r\n";

fn view(fs: &dyn Filesystem, message: &str) -> serde_json::Value {
	serde_json::from_slice(&read(fs, &format!("{message}/.view")).unwrap()).unwrap()
}

#[test]
fn a_mailbox_is_its_messages() {
	let dir = tempfile::tempdir().unwrap();
	let path = dir.path().join("Inbox.mbox");
	for text in [MAIL.to_string(), MAIL.replace("\r\n", "\n")] {
		std::fs::write(&path, &text).unwrap();
		let mail = mount(&path).unwrap();
		assert_eq!(mail.progress.as_ref().unwrap().reading(), None);
		let names: Vec<_> = mail.fs.list("/").unwrap().into_iter().map(|e| e.name).collect();
		assert_eq!(names, ["Lunch - plans — Zoë.eml", "Lunch - plans — bob@example.com.eml", "Lunch - plans — bob@example.com (2).eml"]);
		let first = view(&*mail.fs, "/Lunch - plans — Zoë.eml");
		assert_eq!(first["from"], "Zoë <zoe@example.com>");
		assert_eq!(first["to"], "Me <me@example.com>, you@example.com");
		assert_eq!(first["subject"], "Lunch / plans");
		assert_eq!(first["date"], 1_709_632_800);
		assert!(first["text"].as_str().unwrap().contains("\nFrom here it is easy."), "{first}");
		assert!(first["html"].as_str().unwrap().contains("<b>you</b>"));
		let part = first["attachments"][0].clone();
		assert_eq!((part["name"].as_str(), part["size"].as_u64()), (Some("menu.pdf"), Some(8)));
		let at = format!("/Lunch - plans — Zoë.eml/{}", part["path"].as_str().unwrap());
		assert_eq!(read(&*mail.fs, &at).unwrap(), b"%PDF-1.4");
		assert!(mail.fs.read(&at.replace("/0/", "/7/"), 0, &mut [0; 4]).is_err());
		let second = view(&*mail.fs, "/Lunch - plans — bob@example.com.eml");
		assert!(second["text"].as_str().unwrap().contains("From my side, fine too."), "{second}");
		assert_eq!(second["html"], serde_json::Value::Null);
	}
	// One message on its own.
	let one = dir.path().join("one.eml");
	std::fs::write(&one, MAIL.split_once("\r\n").unwrap().1.split("\r\nFrom 2@").next().unwrap()).unwrap();
	let mail = mount(&one).unwrap();
	assert_eq!(mail.fs.list("/").unwrap().len(), 1);
	assert_eq!(view(&*mail.fs, "/Lunch - plans — Zoë.eml")["attachments"].as_array().unwrap().len(), 1);
	std::fs::write(&path, "nothing of the kind").unwrap();
	assert!(mount(&path).is_err());
}

#[test]
fn a_large_mailbox_is_by_month_and_appears_as_its_read() {
	let dir = tempfile::tempdir().unwrap();
	let path = dir.path().join("All mail.mbox");
	let mut text = String::new();
	for n in 0..30_000u32 {
		let (year, month) = (2015 + n % 10, 1 + n % 12);
		text.push_str(&format!("From {n}@xxx Thu Jan 01 10:00:00 +0000 2015\r\nFrom: p{}@example.com\r\nSubject: Number {n}\r\nDate: {}, 0{} {} {year} 10:00:00 +0000\r\n\r\n{}\r\n\r\n", n % 7, "Mon", 1 + n % 9, ["Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"][month as usize - 1], "words and words ".repeat(80 + (n % 13) as usize)));
	}
	std::fs::write(&path, &text).unwrap();
	let mail = mount(&path).unwrap();
	let started = Instant::now();
	while mail.progress.as_ref().unwrap().reading().is_some() {
		assert!(started.elapsed() < Duration::from_secs(60));
		std::thread::sleep(Duration::from_millis(5));
	}
	assert!(!mail.progress.as_ref().unwrap().failed());
	let mut count = 0;
	for year in mail.fs.list("/").unwrap() {
		for month in mail.fs.list(&year.name).unwrap() {
			assert!(month.name.starts_with(&year.name));
			for message in mail.fs.list(&format!("{}/{}", year.name, month.name)).unwrap() {
				let at = format!("/{}/{}/{}", year.name, month.name, message.name);
				if count % 997 == 0 {
					assert!(message.name.contains(view(&*mail.fs, &at)["subject"].as_str().unwrap()));
				}
				count += 1;
			}
		}
	}
	assert_eq!(count, 30_000);
	assert_eq!(mail.fs.list("/2019/2019-13").unwrap_err().kind(), io::ErrorKind::NotFound);
	let _: Arc<dyn Filesystem> = mail.fs;
}
