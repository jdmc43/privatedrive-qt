//! `sd-private-terminal`: starts the private terminal in the
//! pseudo-terminal it was started in, for apps that can't link the Rust
//! code (the Qt app). It builds the sandboxed command as the library does
//! and becomes it; nothing is inherited but what the command sets.
//!
//! ```text
//! sd-private-terminal folder --cwd <folder> --data <memory dir> --tools <dir> --vim-runtime <dir>
//! sd-private-terminal folder --cwd <folder> --terminal <laid-out dir> --tools <dir> --vim-runtime <dir>
//! sd-private-terminal drive --socket <drive socket> --path </in/the/drive> --bundled <dir> --packages <dir>
//! sd-private-terminal layout --tools <dir> --into <dir>
//! ```
//!
//! With `--terminal` instead of `--data` the terminal writes nothing when it
//! opens: it reads the commands and startup file `layout` laid out when the
//! app was built.
//!
//! A drive's terminal reads the drive's password as its first line: the
//! app types it into the pseudo-terminal with echo off, never as an
//! argument or in the environment, which other programs can read.

use std::{collections::HashMap, path::PathBuf, process::ExitCode};

fn main() -> ExitCode {
	let mut args = std::env::args().skip(1);
	let Some(kind) = args.next() else {
		return usage();
	};
	let mut options: HashMap<String, String> = HashMap::new();
	while let Some(flag) = args.next() {
		let Some(name) = flag.strip_prefix("--") else {
			return usage();
		};
		let Some(value) = args.next() else {
			return usage();
		};
		options.insert(name.to_string(), value);
	}
	let path = |name: &str| options.get(name).map(PathBuf::from);
	let launch = match kind.as_str() {
		"folder" => match (path("cwd"), path("tools"), path("vim-runtime")) {
			(Some(cwd), Some(tools), Some(runtime)) => {
				if !cwd.is_dir() {
					return fail(&format!("{} is not a folder", cwd.display()));
				}
				match (path("data"), path("terminal")) {
					(Some(data), None) => sd_private_terminal::shell_command(&cwd, &data, &tools, &runtime),
					(None, Some(terminal)) => {
						sd_private_terminal::shell_command_in_memory(&cwd, &terminal, &tools, &runtime)
					}
					_ => return usage(),
				}
			}
			_ => return usage(),
		},
		"layout" => match (path("tools"), path("into")) {
			(Some(tools), Some(into)) => {
				return match sd_private_terminal::layout(&tools, &into) {
					Ok(()) => ExitCode::SUCCESS,
					Err(error) => fail(&error),
				}
			}
			_ => return usage(),
		},
		"drive" => match (path("socket"), options.get("path"), path("bundled"), path("packages")) {
			(Some(socket), Some(inside), Some(bundled), Some(packages)) => {
				if !socket.exists() {
					return fail("Open the drive first.");
				}
				sd_private_terminal::vault_shell_command(&socket, inside, &bundled, &packages)
			}
			_ => return usage(),
		},
		_ => return usage(),
	};
	match launch {
		#[cfg(unix)]
		Ok(launch) => {
			use std::os::unix::process::CommandExt;
			let error = launch.command().exec();
			fail(&error.to_string())
		}
		#[cfg(not(unix))]
		Ok(_) => fail("The private terminal isn't available on this platform yet."),
		Err(error) => fail(&error),
	}
}

fn fail(message: &str) -> ExitCode {
	eprintln!("{message}");
	ExitCode::FAILURE
}

fn usage() -> ExitCode {
	fail("usage: sd-private-terminal folder --cwd <folder> (--data <dir> | --terminal <dir>) --tools <dir> --vim-runtime <dir>\n       sd-private-terminal drive --socket <path> --path <path> --bundled <dir> --packages <dir>\n       sd-private-terminal layout --tools <dir> --into <dir>")
}
