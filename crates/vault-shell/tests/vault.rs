//! The shell's file system and a whole session, on a throwaway folder served
//! the way the daemon serves an opened drive: `rclone serve webdav` on a Unix
//! socket. Needs rclone in target/debug (scripts/privatedrive/fetch-rclone.sh)
//! and, for the session, the packages in target/toolbox/resources/wasm
//! (scripts/privatedrive/fetch-wasm-tools.sh); skips what's missing.

use std::{
	io::SeekFrom,
	path::{Path, PathBuf},
	process::{Child, Command, Stdio},
	sync::Arc,
	time::{Duration, Instant},
};

use sd_vault_client::VaultClient;
use sd_vault_shell::{Toolbox, VaultFs};
use tokio::io::{AsyncReadExt, AsyncSeekExt, AsyncWriteExt};
use virtual_fs::{FileSystem, FsError};

fn repo() -> PathBuf {
	Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
}

/// A folder served over WebDAV on a socket, stopped when dropped.
struct Served {
	_dir: tempfile::TempDir,
	root: PathBuf,
	socket: PathBuf,
	child: Child,
}

impl Drop for Served {
	fn drop(&mut self) {
		let _ = self.child.kill();
		let _ = self.child.wait();
		let _ = std::fs::remove_file(&self.socket);
	}
}

fn serve() -> Option<Served> {
	let rclone = repo().join("target/debug/rclone");
	if !rclone.exists() {
		eprintln!("skipped: no rclone at {}", rclone.display());
		return None;
	}
	let dir = tempfile::tempdir().unwrap();
	let root = dir.path().join("root");
	std::fs::create_dir(&root).unwrap();
	std::fs::write(root.join(".privatedrive-vault"), "").unwrap();
	// Socket paths are short on macOS; the folder's own path may be too long.
	let socket = std::env::temp_dir().join(format!("vsh-{}-{}.sock", std::process::id(), rand_suffix()));
	let child = Command::new(rclone)
		.args(["serve", "webdav"])
		.arg(&root)
		.arg("--addr")
		.arg(format!("unix://{}", socket.display()))
		.args(["--vfs-cache-mode", "off", "--dir-cache-time", "0s"])
		.args(["--config", "/dev/null", "--log-level", "ERROR"])
		.stdout(Stdio::null())
		.spawn()
		.unwrap();
	let deadline = Instant::now() + Duration::from_secs(10);
	while !socket.exists() {
		assert!(Instant::now() < deadline, "rclone didn't start serving");
		std::thread::sleep(Duration::from_millis(50));
	}
	Some(Served {
		_dir: dir,
		root,
		socket,
		child,
	})
}

fn rand_suffix() -> u32 {
	std::time::SystemTime::now()
		.duration_since(std::time::UNIX_EPOCH)
		.unwrap()
		.subsec_nanos()
}

#[test]
fn files_are_read_and_written_through_the_drive() {
	let Some(served) = serve() else { return };
	let fs = VaultFs::new(VaultClient::new(served.socket.clone()));
	let rt = tokio::runtime::Runtime::new().unwrap();

	// The root lists what's there, but not the drive's marker.
	std::fs::write(served.root.join("a.txt"), "0123456789").unwrap();
	let names: Vec<_> = fs
		.read_dir(Path::new("/"))
		.unwrap()
		.map(|entry| entry.unwrap().path.file_name().unwrap().to_owned())
		.collect();
	assert_eq!(names, vec!["a.txt"]);
	assert!(fs.metadata(Path::new("/")).unwrap().is_dir());
	assert_eq!(fs.metadata(Path::new("/a.txt")).unwrap().len(), 10);
	assert!(matches!(fs.metadata(Path::new("/nope")), Err(FsError::EntryNotFound)));

	// Reads fetch what's asked for, from where the file is positioned.
	let mut file = fs.new_open_options().read(true).write(true).open("/a.txt").unwrap();
	let mut tail = String::new();
	rt.block_on(async {
		file.seek(SeekFrom::Start(6)).await.unwrap();
		file.read_to_string(&mut tail).await.unwrap();
	});
	assert_eq!(tail, "6789");
	drop(file);
	// Opened for writing but only read: left as it was.
	assert_eq!(std::fs::read_to_string(served.root.join("a.txt")).unwrap(), "0123456789");

	// Writing into the middle keeps the rest; it's saved on close.
	let mut file = fs.new_open_options().write(true).open("/a.txt").unwrap();
	rt.block_on(async {
		file.seek(SeekFrom::Start(2)).await.unwrap();
		file.write_all(b"ab").await.unwrap();
	});
	drop(file);
	assert_eq!(std::fs::read_to_string(served.root.join("a.txt")).unwrap(), "01ab456789");

	// Appending, truncating, creating.
	let mut file = fs.new_open_options().append(true).open("/a.txt").unwrap();
	rt.block_on(file.write_all(b"!")).unwrap();
	drop(file);
	assert_eq!(std::fs::read_to_string(served.root.join("a.txt")).unwrap(), "01ab456789!");
	let file = fs.new_open_options().write(true).truncate(true).open("/a.txt").unwrap();
	drop(file);
	assert_eq!(std::fs::read(served.root.join("a.txt")).unwrap(), b"");
	fs.create_dir(Path::new("/sub")).unwrap();
	let mut file = fs
		.new_open_options()
		.write(true)
		.create_new(true)
		.open("/sub/new.txt")
		.unwrap();
	rt.block_on(file.write_all(b"new")).unwrap();
	drop(file);
	assert_eq!(std::fs::read_to_string(served.root.join("sub/new.txt")).unwrap(), "new");
	assert!(matches!(
		fs.new_open_options().write(true).create_new(true).open("/sub/new.txt"),
		Err(FsError::AlreadyExists)
	));
	assert!(matches!(
		fs.new_open_options().read(true).open("/sub/missing.txt"),
		Err(FsError::EntryNotFound)
	));

	// Renames replace what's at the destination, as on any file system.
	std::fs::write(served.root.join("b.txt"), "b").unwrap();
	rt.block_on(fs.rename(Path::new("/sub/new.txt"), Path::new("/b.txt"))).unwrap();
	assert_eq!(std::fs::read_to_string(served.root.join("b.txt")).unwrap(), "new");
	assert!(!served.root.join("sub/new.txt").exists());

	// A folder with something in it isn't removed as an empty one.
	std::fs::write(served.root.join("sub/keep.txt"), "k").unwrap();
	assert!(matches!(fs.remove_dir(Path::new("/sub")), Err(FsError::DirectoryNotEmpty)));
	fs.remove_file(Path::new("/sub/keep.txt")).unwrap();
	fs.remove_dir(Path::new("/sub")).unwrap();
	assert!(!served.root.join("sub").exists());
	assert!(matches!(fs.remove_dir(Path::new("/")), Err(FsError::PermissionDenied)));
}

#[test]
fn a_session_works_on_the_drive_and_keeps_its_home_in_memory() {
	let Some(served) = serve() else { return };
	let packages = repo().join("target/toolbox/resources/wasm");
	if !packages.join("wasmer-bash.webc").exists() {
		eprintln!("skipped: no packages in {}", packages.display());
		return;
	}
	std::fs::create_dir(served.root.join("docs")).unwrap();
	std::fs::write(served.root.join("docs/b.txt"), "find the secret here\n").unwrap();

	let rt = tokio::runtime::Runtime::new().unwrap();
	let toolbox = Toolbox::load(&packages, rt.handle().clone()).unwrap();
	let fs = Arc::new(VaultFs::new(VaultClient::new(served.socket.clone())));
	let mut session = toolbox.start(fs, "/vault/docs", 100, 30).unwrap();
	let mut screen = session.take_screen().unwrap();
	let mut exit = session.take_exit().unwrap();

	session.input(
		b"pwd; grep -l secret *; echo made > made.txt; echo $HISTFILE.; echo x > ~/h; ls ~; exit 3\r",
	);
	let code = rt
		.block_on(async { tokio::time::timeout(Duration::from_secs(60), exit.wait_finished()).await })
		.expect("the shell didn't exit")
		.unwrap();
	assert_eq!(code.raw(), 3);
	let mut shown = Vec::new();
	rt.block_on(async {
		let mut buffer = vec![0u8; 65536];
		while let Ok(Ok(read)) =
			tokio::time::timeout(Duration::from_millis(500), screen.read(&mut buffer)).await
		{
			if read == 0 {
				break;
			}
			shown.extend_from_slice(&buffer[..read]);
		}
	});
	let shown = String::from_utf8_lossy(&shown);
	for expected in ["/vault/docs\n", "\nb.txt\n", "\n.\n", "\nh\n"] {
		assert!(shown.contains(expected), "{expected:?} not in {shown:?}");
	}
	assert_eq!(std::fs::read_to_string(served.root.join("docs/made.txt")).unwrap(), "made\n");
	// The home folder is in memory: nothing of it reached the drive or the disk.
	let mut on_drive: Vec<_> = walk(&served.root);
	on_drive.sort();
	assert_eq!(on_drive, vec![".privatedrive-vault", "docs", "docs/b.txt", "docs/made.txt"]);
}

/// What a session shows, gathered as it comes.
struct Screen {
	shown: Arc<std::sync::Mutex<Vec<u8>>>,
}

impl Screen {
	fn follow(rt: &tokio::runtime::Runtime, mut pipe: wasmer_wasix::Pipe) -> Self {
		let shown = Arc::new(std::sync::Mutex::new(Vec::new()));
		let gathered = shown.clone();
		rt.spawn(async move {
			let mut buffer = vec![0u8; 65536];
			while let Ok(read) = pipe.read(&mut buffer).await {
				if read == 0 {
					break;
				}
				gathered.lock().unwrap().extend_from_slice(&buffer[..read]);
			}
		});
		Self { shown }
	}

	fn text(&self) -> String {
		String::from_utf8_lossy(&self.shown.lock().unwrap()).into_owned()
	}

	/// Waits until `text` has been shown after `from` (a length of what was
	/// shown); returns where it ends.
	fn wait_for(&self, text: &str, from: usize) -> usize {
		let deadline = Instant::now() + Duration::from_secs(60);
		loop {
			let shown = self.text();
			if let Some(at) = shown.get(from..).and_then(|rest| rest.find(text)) {
				return from + at + text.len();
			}
			assert!(
				Instant::now() < deadline,
				"{text:?} wasn't shown; the screen: {:?}",
				&shown[from.min(shown.len())..]
			);
			std::thread::sleep(Duration::from_millis(50));
		}
	}
}

#[test]
fn vim_edits_a_file_on_the_drive_and_keeps_nothing_beside_it() {
	let Some(served) = serve() else { return };
	let packages = repo().join("target/toolbox/resources/wasm");
	if !packages.join("privatedrive-vim.webc").exists() {
		eprintln!("skipped: no vim package in {}", packages.display());
		return;
	}
	std::fs::write(served.root.join("notes.txt"), "first line\n").unwrap();

	let rt = tokio::runtime::Runtime::new().unwrap();
	let toolbox = Toolbox::load(&packages, rt.handle().clone()).unwrap();
	let fs = Arc::new(VaultFs::new(VaultClient::new(served.socket.clone())));
	let mut session = toolbox.start(fs, "/vault", 100, 30).unwrap();
	let screen = Screen::follow(&rt, session.take_screen().unwrap());
	let mut exit = session.take_exit().unwrap();
	let mut at = screen.wait_for("$ ", 0);

	// Edited and written: the line is on the drive; while it was open, no
	// swap file was beside it.
	session.input(b"vim notes.txt\r");
	at = screen.wait_for("first line", at);
	std::thread::sleep(Duration::from_millis(500));
	session.input(b"Gosecond line\x1b");
	at = screen.wait_for("second line", at);
	// Resized, vim redraws to fit: its ruler moves to the new last row.
	session.resize(72, 20);
	at = screen.wait_for("\x1b[20;", at);
	let beside: Vec<_> = walk(&served.root);
	assert!(
		!beside.iter().any(|name| name.ends_with(".swp")),
		"a swap file on the drive: {beside:?}"
	);
	// Restricted: no shell commands from inside vim.
	session.input(b":!ls\r");
	at = screen.wait_for("E145", at);
	session.input(b":wq\r");
	at = screen.wait_for("$ ", at);
	assert_eq!(
		std::fs::read_to_string(served.root.join("notes.txt")).unwrap(),
		"first line\nsecond line\n"
	);

	// Built without viminfo and persistent undo.
	session.input(
		b"vim --version | grep -o -e -viminfo -e -persistent_undo | sort | tr '\\n' ' '; echo\r",
	);
	at = screen.wait_for("-persistent_undo -viminfo", at);
	// xxd comes with it.
	session.input(b"xxd -R never notes.txt | head -1\r");
	screen.wait_for("6669 7273 7420", at);
	session.input(b"exit 5\r");
	let code = rt
		.block_on(async {
			tokio::time::timeout(Duration::from_secs(60), exit.wait_finished()).await
		})
		.expect("the shell didn't exit")
		.unwrap();
	assert_eq!(code.raw(), 5);
	let mut on_drive: Vec<_> = walk(&served.root);
	on_drive.sort();
	assert_eq!(
		on_drive,
		vec![".privatedrive-vault", "notes.txt"],
		"the screen: {}",
		screen.text()
	);
}

fn walk(root: &Path) -> Vec<String> {
	let mut out = Vec::new();
	for entry in std::fs::read_dir(root).unwrap() {
		let path = entry.unwrap().path();
		let name = path.strip_prefix(root).unwrap().to_string_lossy().into_owned();
		if path.is_dir() {
			out.extend(walk(&path).into_iter().map(|child| format!("{name}/{child}")));
		}
		out.push(name);
	}
	out
}
