//! # sd-vault-shell
//!
//! The private terminal for an opened drive, as its own program: the app
//! starts it in a pseudo-terminal (like a shell), and it runs bash and its
//! tools as WebAssembly with the drive as their file system.
//!
//!   sd-vault-shell --socket <drive socket> --packages <dir> [--cwd /vault/sub]
//!
//! Its terminal goes into raw mode: keys pass to the shell's own line
//! discipline, and window size changes follow the terminal (SIGWINCH).

use std::{
	io::{Read, Write},
	path::PathBuf,
	sync::Arc,
};

use anyhow::{bail, Context, Result};
use sd_vault_client::VaultClient;
use sd_vault_shell::{Toolbox, VaultFs};
use tokio::io::AsyncReadExt;

struct Args {
	socket: PathBuf,
	packages: PathBuf,
	cwd: String,
}

fn args() -> Result<Args> {
	let mut socket = None;
	let mut packages = None;
	let mut cwd = "/vault".to_string();
	let mut args = std::env::args().skip(1);
	while let Some(arg) = args.next() {
		match arg.as_str() {
			"--socket" => socket = args.next().map(PathBuf::from),
			"--packages" => packages = args.next().map(PathBuf::from),
			"--cwd" => cwd = args.next().context("--cwd needs a path")?,
			other => bail!("unknown argument {other}"),
		}
	}
	if !cwd.starts_with("/vault") {
		bail!("--cwd must be under /vault");
	}
	Ok(Args {
		socket: socket.context("--socket is required")?,
		packages: packages.context("--packages is required")?,
		cwd,
	})
}

/// The terminal's size, if stdin is one.
fn window_size() -> Option<(u16, u16)> {
	let mut size: libc::winsize = unsafe { std::mem::zeroed() };
	let ok = unsafe { libc::ioctl(libc::STDIN_FILENO, libc::TIOCGWINSZ, &mut size) } == 0;
	(ok && size.ws_col > 0).then_some((size.ws_col, size.ws_row))
}

/// Raw mode for the terminal, restored when dropped.
struct RawMode(Option<libc::termios>);

impl RawMode {
	fn enable() -> Self {
		unsafe {
			if libc::isatty(libc::STDIN_FILENO) == 0 {
				return Self(None);
			}
			let mut original: libc::termios = std::mem::zeroed();
			if libc::tcgetattr(libc::STDIN_FILENO, &mut original) != 0 {
				return Self(None);
			}
			let mut raw = original;
			libc::cfmakeraw(&mut raw);
			// bash and the tools print bare line feeds, as on any terminal
			// whose driver turns them into CR LF.
			raw.c_oflag |= libc::OPOST | libc::ONLCR;
			libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, &raw);
			Self(Some(original))
		}
	}
}

impl Drop for RawMode {
	fn drop(&mut self) {
		if let Some(original) = self.0 {
			unsafe {
				libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, &original);
			}
		}
	}
}

/// The drive's password: the first line on the terminal, typed by the app
/// with echo off (arguments and environment are readable by other
/// programs). Echo comes back on after it.
fn read_authorization() -> Result<String> {
	let mut line = String::new();
	std::io::stdin().read_line(&mut line)?;
	unsafe {
		let mut settings: libc::termios = std::mem::zeroed();
		if libc::tcgetattr(libc::STDIN_FILENO, &mut settings) == 0 {
			settings.c_lflag |= libc::ECHO;
			libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, &settings);
		}
	}
	let authorization = line.trim().to_string();
	anyhow::ensure!(!authorization.is_empty(), "no password for the drive");
	Ok(authorization)
}

fn main() -> Result<()> {
	let args = args()?;
	let authorization = read_authorization()?;
	let tokio = tokio::runtime::Builder::new_multi_thread().enable_all().build()?;
	let toolbox = Toolbox::load(&args.packages, tokio.handle().clone())?;
	let fs = Arc::new(VaultFs::new(VaultClient::with_authorization(args.socket, &authorization)));
	let (cols, rows) = window_size().unwrap_or((100, 30));
	let _raw = RawMode::enable();
	let session = Arc::new(std::sync::Mutex::new(toolbox.start(fs, &args.cwd, cols, rows)?));

	let mut screen = session.lock().unwrap().take_screen().context("no screen")?;
	let mut exit = session.lock().unwrap().take_exit().context("no exit")?;

	// What the shell prints goes to the terminal.
	let printing = tokio.spawn(async move {
		let mut buffer = vec![0u8; 64 * 1024];
		let mut stdout = std::io::stdout();
		loop {
			match AsyncReadExt::read(&mut screen, &mut buffer).await {
				Ok(0) | Err(_) => break,
				Ok(read) => {
					if stdout.write_all(&buffer[..read]).and_then(|_| stdout.flush()).is_err() {
						break;
					}
				}
			}
		}
	});

	// Keys typed go to the shell.
	{
		let session = session.clone();
		std::thread::spawn(move || {
			let mut stdin = std::io::stdin();
			let mut buffer = [0u8; 4096];
			while let Ok(read) = stdin.read(&mut buffer) {
				if read == 0 {
					break;
				}
				session.lock().unwrap().input(&buffer[..read]);
			}
			// The terminal went away: end the shell.
			session.lock().unwrap().kill();
		});
	}

	// Resizes follow the terminal.
	{
		let session = session.clone();
		tokio.spawn(async move {
			let Ok(mut changes) =
				tokio::signal::unix::signal(tokio::signal::unix::SignalKind::window_change())
			else {
				return;
			};
			while changes.recv().await.is_some() {
				if let Some((cols, rows)) = window_size() {
					session.lock().unwrap().resize(cols, rows);
				}
			}
		});
	}

	let code = tokio.block_on(exit.wait_finished());
	// Let the last output through.
	tokio.block_on(async {
		let _ = tokio::time::timeout(std::time::Duration::from_millis(200), printing).await;
	});
	drop(_raw);
	std::process::exit(match code {
		Ok(code) => code.raw(),
		Err(_) => 1,
	});
}
