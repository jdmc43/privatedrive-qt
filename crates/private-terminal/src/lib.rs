//! # Private terminal
//!
//! A shell opened in a folder of the explorer (usually a mounted encrypted
//! drive) that can only run PrivateDrive's own toolbox: tools that read,
//! search, edit and manage files and keep no history, caches or connections.
//! Anything else (interpreters, git, curl, agents, the system's own tools)
//! belongs in a normal terminal opened on the mount.
//!
//! The toolbox ships beside the app's binaries (built by
//! scripts/privatedrive/fetch-toolbox.sh): uutils coreutils, findutils,
//! diffutils and sed, ripgrep, fd, jq, goawk, ouch, less built in secure
//! mode, GNU grep, and vim built without viminfo or persistent undo.
//!
//! Two layers keep it that way:
//! - **PATH** is a folder of links to the toolbox, so other commands are
//!   simply not available, with a message saying so.
//! - **A macOS sandbox**, enforced by the kernel for the shell and everything
//!   it starts:
//!   - only the toolbox and the shell can run, also through `find -exec`,
//!     `xargs`, `env`, vim's `:!` or a full path;
//!   - files can be written only inside the folder the terminal opened in and
//!     the terminal's temporary folder in the memory data directory;
//!   - there is no network access.
//!
//!   Denials are not logged, because the system log is kept on disk and
//!   would record the paths involved.
//!
//! zsh starts with `-d`, skipping /etc/zprofile and /etc/zshrc (the latter
//! sets a history file), and reads its startup file from the memory data
//! directory. History is kept in memory for the up arrow and never saved.
//! vim starts with PrivateDrive's settings instead of the user's: swap files
//! and temporary backups go to the terminal's temporary folder, and plugins
//! and modelines are off. Output reaches the webview over a channel;
//! scrollback lives only there.
//!
//! Other platforms refuse to open the terminal until they have an equivalent
//! sandbox and toolbox.
//!
//! ## On an opened drive
//!
//! An opened drive isn't mounted, so no native tool can reach it. Its
//! terminal is `sd-vault-shell` (crates/vault-shell): bash and its tools
//! compiled to WebAssembly, run by PrivateDrive with the drive (read through
//! its private socket) as `/vault` and an in-memory home and `/tmp`.
//! WebAssembly can only reach what the runtime hands it, so the tools see
//! nothing of the Mac and have no network. The same kind of kernel sandbox
//! surrounds the program as well: it can connect only to that drive's
//! socket, write no files, and start no other program.

//!
//! The commands are built here for every app: the Tauri app runs them in
//! its own pseudo-terminal, and the native apps through the
//! `sd-private-terminal` program, which builds one and becomes it.

use std::{
	ffi::OsString,
	io::Read,
	path::{Path, PathBuf},
};

/// A program to start, with exactly these arguments, environment (nothing
/// else is inherited) and folder.
#[derive(Debug, Clone)]
pub struct Launch {
	pub program: PathBuf,
	pub args: Vec<OsString>,
	pub env: Vec<(OsString, OsString)>,
	pub cwd: PathBuf,
}

impl Launch {
	fn new(program: impl Into<PathBuf>) -> Self {
		Self { program: program.into(), args: Vec::new(), env: Vec::new(), cwd: PathBuf::from("/") }
	}
	fn arg(&mut self, arg: impl Into<OsString>) {
		self.args.push(arg.into());
	}
	fn args<I: IntoIterator<Item = S>, S: Into<OsString>>(&mut self, args: I) {
		self.args.extend(args.into_iter().map(Into::into));
	}
	fn env(&mut self, key: impl Into<OsString>, value: impl Into<OsString>) {
		self.env.push((key.into(), value.into()));
	}
	fn cwd(&mut self, cwd: impl Into<PathBuf>) {
		self.cwd = cwd.into();
	}

	/// As a std command with a cleared environment.
	pub fn command(&self) -> std::process::Command {
		let mut command = std::process::Command::new(&self.program);
		command.args(&self.args).env_clear().envs(self.env.iter().cloned()).current_dir(&self.cwd);
		command
	}
}

/// The coreutils tools, all in one binary that picks the tool from the name
/// it runs as. Must match the list in fetch-toolbox.sh.
#[rustfmt::skip]
const COREUTILS: &[&str] = &[
	"base64", "basename", "cat", "cksum", "b2sum", "md5sum", "sha1sum", "sha256sum", "sha512sum",
	"comm", "cp", "csplit", "cut", "date", "df", "dirname", "du", "echo", "env", "expand", "expr",
	"false", "fmt", "fold", "head", "join", "ln", "ls", "mkdir", "mktemp", "mv", "nl", "numfmt",
	"od", "paste", "printf", "pwd", "readlink", "realpath", "rm", "rmdir", "seq", "shuf", "sleep",
	"sort", "split", "stat", "tac", "tail", "tee", "touch", "tr", "true", "truncate", "unexpand",
	"uniq", "wc", "chmod",
];

/// Other commands and the toolbox binary each runs.
#[rustfmt::skip]
const COMMANDS: &[(&str, &str)] = &[
	("find", "find"), ("xargs", "xargs"),
	("diff", "diffutils"), ("cmp", "diffutils"),
	("sed", "sed"), ("grep", "grep"), ("rg", "rg"), ("fd", "fd"), ("jq", "jq"), ("awk", "goawk"),
	("ouch", "ouch"), ("less", "less"), ("xxd", "xxd"),
	("vim", "vim"), ("vi", "vim"), ("view", "vim"), ("vimdiff", "vim"),
];

const SHELL: &str = "/bin/zsh";

/// zsh startup file. The tools folder is the one entry in `PATH`.
const ZSHRC: &str = r#"# PrivateDrive private terminal: its own tools only, nothing is saved.
HISTFILE=/dev/null
HISTSIZE=10000
SAVEHIST=0
unsetopt SHARE_HISTORY APPEND_HISTORY INC_APPEND_HISTORY
setopt PROMPT_SUBST
PROMPT='%F{magenta}private%f %F{cyan}%1~%f %# '
alias ls='ls --color=auto' grep='grep --color=auto' egrep='grep -E' fgrep='grep -F'
clear() { print -n '\e[H\e[2J\e[3J' }
tools() {
	print 'Tools available in the private terminal:'
	print -rC6 -- $path[1]/*(N:t)
	print 'For anything else, open this folder in your usual terminal.'
}
command_not_found_handler() {
	print -u2 -- "$1 isn't available in the private terminal. Type 'tools' to see what is, or open this folder in your usual terminal."
	return 127
}
print "Private terminal: no history, no network. Type 'tools' to see the commands; edit files with vim."
"#;

/// vim startup file, used instead of the user's vimrc and plugins.
const VIMRC: &str = r#"" PrivateDrive private terminal. This vim is built without viminfo
" (history, marks, registers) and persistent undo, so neither is ever saved.
set nocompatible
set runtimepath=$VIMRUNTIME packpath=
set noloadplugins nomodeline noexrc
source $VIMRUNTIME/defaults.vim
" Swap files and the temporary backup made while saving stay in memory, in
" the terminal's temporary folder. Saving overwrites the file in place, which
" suits network drives.
let &directory = $TMPDIR . '//'
let &backupdir = $TMPDIR . '//'
let &viewdir = $TMPDIR . '/view'
set nobackup writebackup backupcopy=yes
set spellfile=
"#;

/// The app's own folder, holding the toolbox binaries.
pub fn bundled_dir() -> Option<PathBuf> {
	let exe = std::env::current_exe().ok()?;
	let exe = std::fs::canonicalize(&exe).unwrap_or(exe);
	exe.parent().map(Path::to_path_buf)
}

/// A native executable, not a script: a script would need an interpreter,
/// which the sandbox doesn't allow.
pub fn is_native_executable(path: &Path) -> bool {
	use std::os::unix::fs::PermissionsExt;
	let Ok(meta) = std::fs::metadata(path) else {
		return false;
	};
	if !meta.is_file() || meta.permissions().mode() & 0o111 == 0 {
		return false;
	}
	let mut magic = [0u8; 2];
	std::fs::File::open(path)
		.and_then(|mut file| file.read_exact(&mut magic))
		.map(|()| &magic != b"#!")
		.unwrap_or(false)
}

/// Every command and the real location of the toolbox binary it runs
/// (symlinks resolved, since the sandbox checks the real file).
fn resolve_tools(tools_dir: &Path) -> Result<Vec<(&'static str, PathBuf)>, String> {
	let commands = COREUTILS
		.iter()
		.map(|&name| (name, "coreutils"))
		.chain(COMMANDS.iter().copied());
	commands
		.map(|(name, binary)| {
			let path = tools_dir.join(binary);
			if !is_native_executable(&path) {
				return Err(format!(
					"This build of PrivateDrive is missing the private terminal's {binary} tool."
				));
			}
			let real = std::fs::canonicalize(&path).map_err(|e| e.to_string())?;
			Ok((name, real))
		})
		.collect()
}

/// Both macOS spellings of a path: `/Users/…` and `/System/Volumes/Data/Users/…`.
fn spellings(path: &Path) -> Vec<PathBuf> {
	const DATA: &str = "/System/Volumes/Data";
	let mut paths = vec![path.to_path_buf()];
	if let Ok(real) = std::fs::canonicalize(path) {
		paths.push(real);
	}
	for path in paths.clone() {
		match path.strip_prefix(DATA) {
			Ok(rest) => paths.push(Path::new("/").join(rest)),
			Err(_) => paths.push(Path::new(DATA).join(path.strip_prefix("/").unwrap_or(&path))),
		}
	}
	paths.sort();
	paths.dedup();
	paths
}

/// A path as a sandbox profile string literal.
fn sbpl_string(path: &Path) -> Result<String, String> {
	let text = path
		.to_str()
		.ok_or_else(|| format!("{} is not a valid UTF-8 path", path.display()))?;
	Ok(format!(
		"\"{}\"",
		text.replace('\\', "\\\\").replace('"', "\\\"")
	))
}

/// The sandbox: writes only inside `writable`, only `tools` (and the shell)
/// can run, no network. Denials are never logged.
fn sandbox_profile(writable: &[PathBuf], tools: &[PathBuf]) -> Result<String, String> {
	let mut profile = String::from(
		"(version 1)\n\
		 (allow default)\n\
		 (deny network* (with no-log))\n\
		 (deny file-write* (with no-log))\n\
		 (allow file-write*\n  \
		 (literal \"/dev/null\")\n  \
		 (regex #\"^/dev/tty\")\n  \
		 (regex #\"^/dev/fd/\")",
	);
	for dir in writable.iter().flat_map(|dir| spellings(dir)) {
		profile += &format!("\n  (subpath {})", sbpl_string(&dir)?);
	}
	profile += ")\n(deny process-exec* (with no-log))\n(allow process-exec*";
	let mut executables: Vec<&Path> = std::iter::once(Path::new(SHELL))
		.chain(tools.iter().map(PathBuf::as_path))
		.collect();
	executables.sort();
	executables.dedup();
	for tool in executables {
		profile += &format!("\n  (literal {})", sbpl_string(tool)?);
	}
	profile += ")\n";
	Ok(profile)
}

/// vim's `:source` argument for a path, with spaces and backslashes escaped.
fn vim_path(path: &Path) -> Result<String, String> {
	let text = path
		.to_str()
		.ok_or("the data directory is not a valid UTF-8 path")?;
	Ok(text.replace('\\', "\\\\").replace(' ', "\\ "))
}

/// The sandboxed shell in `cwd`, running the toolbox in `tools_dir` with
/// vim's runtime in `vim_runtime`. Its startup files, tools folder and
/// temporary folder live under `data/terminal`.
pub fn shell_command(
	cwd: &Path,
	data: &Path,
	tools_dir: &Path,
	vim_runtime: &Path,
) -> Result<Launch, String> {
	if !cfg!(target_os = "macos") {
		return Err("The private terminal isn't available on this platform yet.".into());
	}
	let tools = resolve_tools(tools_dir)?;
	let io = |e: std::io::Error| e.to_string();
	let dir = data.join("terminal");
	let bin = dir.join("bin");
	let tmp = dir.join("tmp");
	if bin.exists() {
		std::fs::remove_dir_all(&bin).map_err(io)?;
	}
	std::fs::create_dir_all(&bin).map_err(io)?;
	std::fs::create_dir_all(&tmp).map_err(io)?;
	for (name, path) in &tools {
		std::os::unix::fs::symlink(path, bin.join(name)).map_err(io)?;
	}
	std::fs::write(dir.join(".zshrc"), ZSHRC).map_err(io)?;
	let vimrc = dir.join("vimrc");
	std::fs::write(&vimrc, VIMRC).map_err(io)?;

	let tool_paths: Vec<PathBuf> = tools.into_iter().map(|(_, path)| path).collect();
	let profile = sandbox_profile(&[cwd.to_path_buf(), tmp.clone()], &tool_paths)?;

	let mut command = Launch::new("/usr/bin/sandbox-exec");
	command.args(["-p", profile.as_str(), SHELL, "-d", "-i"]);
	command.cwd(cwd);
	// Only what the shell needs; nothing from the app's own environment.
	let home = std::env::var_os("HOME").unwrap_or_else(|| "/".into());
	command.env("HOME", home);
	for key in ["USER", "LOGNAME"] {
		if let Some(value) = std::env::var_os(key) {
			command.env(key, value);
		}
	}
	command.env("SHELL", SHELL);
	command.env("PATH", &bin);
	command.env("ZDOTDIR", &dir);
	command.env("TMPDIR", &tmp);
	command.env("TMPPREFIX", tmp.join("zsh"));
	command.env("HISTFILE", "/dev/null");
	command.env("LESSHISTFILE", "-");
	command.env("LESSSECURE", "1");
	command.env("VIMRUNTIME", vim_runtime);
	command.env("VIMINIT", format!("source {}", vim_path(&vimrc)?));
	command.env("EDITOR", "vim");
	command.env("VISUAL", "vim");
	command.env("PAGER", "less");
	command.env("SHELL_SESSIONS_DISABLE", "1");
	command.env("TERM", "xterm-256color");
	command.env("COLORTERM", "truecolor");
	command.env("TERM_PROGRAM", "PrivateDrive");
	command.env(
		"LANG",
		std::env::var("LANG").unwrap_or_else(|_| "en_US.UTF-8".into()),
	);
	Ok(command)
}

/// vim's settings for a terminal that keeps nothing on any disk: no swap
/// file and no backup while saving (saving overwrites the file in place), so
/// vim writes only the files being edited.
const VIMINIT_IN_MEMORY: &str = "set nocompatible | set runtimepath=$VIMRUNTIME packpath= \
	| set noloadplugins nomodeline noexrc \
	| exe 'source' fnameescape($VIMRUNTIME . '/defaults.vim') \
	| set noswapfile nobackup nowritebackup backupcopy=yes viewdir=/dev/null/privatedrive spellfile=";

/// A temporary folder nothing can be created in: `/dev/null` isn't a folder.
/// What would write temporary files (zsh's here-documents, a large `sort`)
/// fails instead.
const NO_TEMPORARY_FOLDER: &str = "/dev/null/privatedrive";

/// Lay out, in `into`, what a terminal that keeps nothing on any disk reads
/// at start (see [`shell_command_in_memory`]): `commands/`, a link per
/// command to its toolbox binary in `tools_dir` (relative, so a signed app
/// bundle can hold them), and `zsh/.zshrc`. Done once, when the app is
/// built: nothing is written when a terminal opens.
pub fn layout(tools_dir: &Path, into: &Path) -> Result<(), String> {
	let io = |e: std::io::Error| e.to_string();
	let tools = resolve_tools(tools_dir)?;
	if into.exists() {
		std::fs::remove_dir_all(into).map_err(io)?;
	}
	let commands = into.join("commands");
	std::fs::create_dir_all(&commands).map_err(io)?;
	std::fs::create_dir_all(into.join("zsh")).map_err(io)?;
	let from = std::fs::canonicalize(&commands).map_err(io)?;
	for (name, real) in &tools {
		std::os::unix::fs::symlink(relative(&from, real), commands.join(name)).map_err(io)?;
	}
	std::fs::write(into.join("zsh/.zshrc"), ZSHRC).map_err(io)?;
	Ok(())
}

/// `to` as seen from the folder `from` (both absolute and resolved).
fn relative(from: &Path, to: &Path) -> PathBuf {
	let from: Vec<_> = from.components().collect();
	let to: Vec<_> = to.components().collect();
	let shared = from.iter().zip(&to).take_while(|(a, b)| a == b).count();
	let mut path = PathBuf::new();
	for _ in shared..from.len() {
		path.push("..");
	}
	for part in &to[shared..] {
		path.push(part);
	}
	path
}

/// The sandboxed shell in `cwd` for a session that keeps nothing on any
/// disk: no startup files, links or temporary folder are written. It reads
/// what [`layout`] laid out in `terminal` (its commands and zsh's startup
/// file) and runs the toolbox in `tools_dir`, with vim's runtime in
/// `vim_runtime`. It can write only inside `cwd`; with no temporary folder,
/// what needs one (here-documents, a sort too large for memory) fails.
pub fn shell_command_in_memory(
	cwd: &Path,
	terminal: &Path,
	tools_dir: &Path,
	vim_runtime: &Path,
) -> Result<Launch, String> {
	if !cfg!(target_os = "macos") {
		return Err("The private terminal isn't available on this platform yet.".into());
	}
	let tools = resolve_tools(tools_dir)?;
	let commands = terminal.join("commands");
	let zdotdir = terminal.join("zsh");
	// Every command is a link to its own toolbox binary, and nothing else is
	// there: what the sandbox lets run is the toolbox alone either way.
	let missing = || "This build of PrivateDrive is missing the private terminal's commands.".to_string();
	for (name, real) in &tools {
		let linked = std::fs::canonicalize(commands.join(name)).map_err(|_| missing())?;
		if &linked != real {
			return Err(missing());
		}
	}
	let listed = std::fs::read_dir(&commands).map_err(|_| missing())?.count();
	if listed != tools.len() || !zdotdir.join(".zshrc").is_file() {
		return Err(missing());
	}

	let tool_paths: Vec<PathBuf> = tools.into_iter().map(|(_, path)| path).collect();
	let profile = sandbox_profile(&[cwd.to_path_buf()], &tool_paths)?;

	let mut command = Launch::new("/usr/bin/sandbox-exec");
	command.args(["-p", profile.as_str(), SHELL, "-d", "-i"]);
	command.cwd(cwd);
	let home = std::env::var_os("HOME").unwrap_or_else(|| "/".into());
	command.env("HOME", home);
	for key in ["USER", "LOGNAME"] {
		if let Some(value) = std::env::var_os(key) {
			command.env(key, value);
		}
	}
	command.env("SHELL", SHELL);
	command.env("PATH", &commands);
	command.env("ZDOTDIR", &zdotdir);
	command.env("TMPDIR", NO_TEMPORARY_FOLDER);
	command.env("TMPPREFIX", format!("{NO_TEMPORARY_FOLDER}/zsh"));
	command.env("HISTFILE", "/dev/null");
	command.env("LESSHISTFILE", "-");
	command.env("LESSSECURE", "1");
	command.env("VIMRUNTIME", vim_runtime);
	command.env("VIMINIT", VIMINIT_IN_MEMORY);
	command.env("EDITOR", "vim");
	command.env("VISUAL", "vim");
	command.env("PAGER", "less");
	command.env("SHELL_SESSIONS_DISABLE", "1");
	command.env("TERM", "xterm-256color");
	command.env("COLORTERM", "truecolor");
	command.env("TERM_PROGRAM", "PrivateDrive");
	command.env(
		"LANG",
		std::env::var("LANG").unwrap_or_else(|_| "en_US.UTF-8".into()),
	);
	Ok(command)
}

/// The program running the terminal of an opened drive.
pub const VAULT_SHELL: &str = "sd-vault-shell";

/// The sandbox around the drive's shell: it may connect only to `socket`,
/// write nothing, and run nothing but itself. Denials are never logged.
fn vault_sandbox_profile(socket: &Path, shell: &Path) -> Result<String, String> {
	let mut profile = String::from(
		"(version 1)\n\
		 (allow default)\n\
		 (deny network* (with no-log))\n\
		 (allow network-outbound",
	);
	for path in spellings(socket) {
		profile += &format!("\n  (remote unix-socket (path-literal {}))", sbpl_string(&path)?);
	}
	profile += ")\n\
		 (deny file-write* (with no-log))\n\
		 (allow file-write*\n  \
		 (literal \"/dev/null\")\n  \
		 (regex #\"^/dev/tty\")\n  \
		 (regex #\"^/dev/fd/\"))\n\
		 (deny process-exec* (with no-log))\n";
	profile += &format!("(allow process-exec* (literal {}))\n", sbpl_string(shell)?);
	Ok(profile)
}

/// The shell of an opened drive whose socket is `socket`, starting in
/// `path` in the drive, with its WebAssembly packages in `packages`.
pub fn vault_shell_command(
	socket: &Path,
	path: &str,
	bundled: &Path,
	packages: &Path,
) -> Result<Launch, String> {
	if !cfg!(target_os = "macos") {
		return Err("The private terminal isn't available on this platform yet.".into());
	}
	let shell = bundled.join(VAULT_SHELL);
	if !is_native_executable(&shell) {
		return Err("This build of PrivateDrive is missing the private terminal for drives.".into());
	}
	let shell = std::fs::canonicalize(&shell).map_err(|e| e.to_string())?;
	let profile = vault_sandbox_profile(socket, &shell)?;
	let cwd = format!("/vault{}", sd_vault_client::normalize(path)).trim_end_matches('/').to_string();
	let cwd = if cwd.is_empty() { "/vault".to_string() } else { cwd };

	let mut command = Launch::new("/usr/bin/sandbox-exec");
	command.arg("-p");
	command.arg(&profile);
	command.arg(&shell);
	command.arg("--socket");
	command.arg(socket);
	command.arg("--packages");
	command.arg(packages);
	command.arg("--cwd");
	command.arg(&cwd);
	// Its own folder: nothing it could write there anyway.
	command.cwd("/");
	command.env("TERM", "xterm-256color");
	command.env(
		"LANG",
		std::env::var("LANG").unwrap_or_else(|_| "en_US.UTF-8".into()),
	);
	Ok(command)
}


#[cfg(all(test, target_os = "macos"))]
mod tests {
	use super::*;
	use portable_pty::{native_pty_system, CommandBuilder, PtySize};
	use std::io::Write;

	fn pty_command(launch: Launch) -> CommandBuilder {
		let mut command = CommandBuilder::new(&launch.program);
		command.args(&launch.args);
		command.env_clear();
		for (key, value) in &launch.env {
			command.env(key, value);
		}
		command.cwd(&launch.cwd);
		command
	}

	/// The toolbox fetch-toolbox.sh built for this machine.
	fn toolbox() -> (PathBuf, PathBuf) {
		let target = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/toolbox");
		let bin = target.join(format!("{}-apple-darwin/bin", std::env::consts::ARCH));
		assert!(
			bin.join("vim").exists(),
			"run scripts/privatedrive/fetch-toolbox.sh first"
		);
		(bin, target.join("resources/vim"))
	}

	/// A fresh folder for the terminal to open in: a temporary one, or one
	/// inside PD_TERMINAL_TEST_DIR (for example a mounted drive).
	fn work_dir() -> tempfile::TempDir {
		match std::env::var_os("PD_TERMINAL_TEST_DIR") {
			Some(base) => tempfile::tempdir_in(base).unwrap(),
			None => tempfile::tempdir().unwrap(),
		}
	}

	/// Runs `steps` in the real sandboxed shell, as typed into the terminal,
	/// pausing between steps, and returns everything it printed.
	fn run(cwd: &Path, data: &Path, steps: &[&str]) -> String {
		let (tools, runtime) = toolbox();
		run_launch(shell_command(cwd, data, &tools, &runtime).unwrap(), steps)
	}

	/// The terminal that writes nothing when it opens, laid out in `terminal`.
	fn run_in_memory(cwd: &Path, terminal: &Path, steps: &[&str]) -> String {
		let (tools, runtime) = toolbox();
		run_launch(shell_command_in_memory(cwd, terminal, &tools, &runtime).unwrap(), steps)
	}

	fn run_launch(launch: Launch, steps: &[&str]) -> String {
		let pair = native_pty_system()
			.openpty(PtySize {
				rows: 50,
				cols: 200,
				pixel_width: 0,
				pixel_height: 0,
			})
			.unwrap();
		let mut child = pair
			.slave
			.spawn_command(pty_command(launch))
			.unwrap();
		drop(pair.slave);
		let mut reader = pair.master.try_clone_reader().unwrap();
		let mut writer = pair.master.take_writer().unwrap();
		let output = std::thread::spawn(move || {
			let mut output = Vec::new();
			let _ = reader.read_to_end(&mut output);
			String::from_utf8_lossy(&output).into_owned()
		});
		for step in steps {
			writer.write_all(step.as_bytes()).unwrap();
			std::thread::sleep(std::time::Duration::from_millis(500));
		}
		writer.write_all(b"exit\n").unwrap();
		child.wait().unwrap();
		drop(pair.master);
		output.join().unwrap()
	}

	// Markers are printed as `OK-$((1+1))` so the typed (echoed) command
	// doesn't contain the expected output.
	#[test]
	fn private_terminal_runs_only_its_toolbox_and_writes_only_in_its_folder() {
		let cwd = work_dir();
		let outside = tempfile::tempdir().unwrap();
		let data = tempfile::tempdir().unwrap();
		let out = outside.path().display();
		let script = format!(
			"touch inside.txt && mkdir sub && echo WROTE-$((1+1))\n\
			 cat <<EOF\nHEREDOC-$((2+2))\nEOF\n\
			 ls | sort | tr a-z A-Z\n\
			 ls --version\n\
			 echo 'a b' | awk '{{print $2 \"-\" 21*2}}' | sed 's/b/B/'\n\
			 printf 'x\\n' | grep -c x | xargs echo GREP\n\
			 touch {out}/escaped.txt || echo NOWRITE-$((3+3))\n\
			 echo x > {out}/redirect.txt || echo NOREDIRECT-$((4+4))\n\
			 python3 || echo NOPYTHON-$((5+5))\n\
			 /usr/bin/python3 -c 1 || echo NOSYSPYTHON-$((6+6))\n\
			 /bin/ls || echo NOSYSLS-$((7+7))\n\
			 find . -maxdepth 0 -exec /bin/sh -c 'echo ESCAPED' \\; ; echo FINDDONE-$((8+8))\n\
			 echo . | xargs /usr/bin/git status || echo NOXARGS-$((9+9))\n\
			 zmodload zsh/net/tcp && ztcp 1.1.1.1 80 || echo NONET-$((10+10))\n\
			 fc -W {out}/history.txt; echo FC-$((11+11))\n\
			 tools\n"
		);
		let output = run(cwd.path(), data.path(), &[&script]);

		for marker in [
			"WROTE-2",
			"HEREDOC-4",
			"INSIDE.TXT",
			"(uutils coreutils)",
			"B-42",
			"GREP 1",
			"NOWRITE-6",
			"NOREDIRECT-8",
			"isn't available in the private terminal",
			"NOPYTHON-10",
			"NOSYSPYTHON-12",
			"NOSYSLS-14",
			"FINDDONE-16",
			"NOXARGS-18",
			"NONET-20",
			"FC-22",
			"Tools available in the private terminal",
		] {
			assert!(output.contains(marker), "missing {marker:?} in:\n{output}");
		}
		assert!(
			!output.contains("\nESCAPED"),
			"find -exec ran /bin/sh:\n{output}"
		);
		assert!(cwd.path().join("inside.txt").exists());
		assert_eq!(
			std::fs::read_dir(outside.path()).unwrap().count(),
			0,
			"something was written outside the terminal's folder"
		);
	}

	#[test]
	fn vim_edits_in_place_and_keeps_nothing() {
		let cwd = work_dir();
		let data = tempfile::tempdir().unwrap();
		std::fs::write(cwd.path().join("note.txt"), "first\n").unwrap();
		let settings = "[&directory, &backupdir, &backupcopy, &loadplugins, &modeline, \
			has('viminfo'), has('persistent_undo'), exists('+undofile'), has('clipboard'), \
			&runtimepath]";
		let output = run(
			cwd.path(),
			data.path(),
			&[
				"vim note.txt\n",
				"Gosecond\x1b",
				&format!(":call writefile(map({settings}, 'string(v:val)'), 'settings.txt')\r"),
				":wq\r",
				"cat note.txt; ls -A | tr '\\n' ' '; echo LISTED-$((1+1))\n",
			],
		);

		assert_eq!(
			std::fs::read_to_string(cwd.path().join("note.txt")).unwrap(),
			"first\nsecond\n",
			"{output}"
		);
		let mut files: Vec<String> = std::fs::read_dir(cwd.path())
			.unwrap()
			.map(|entry| entry.unwrap().file_name().to_string_lossy().into_owned())
			.collect();
		files.sort();
		assert_eq!(
			files,
			["note.txt", "settings.txt"],
			"swap or backup files left behind"
		);

		let settings = std::fs::read_to_string(cwd.path().join("settings.txt")).unwrap();
		let lines: Vec<&str> = settings.lines().collect();
		let tmp = data.path().join("terminal/tmp");
		let tmp = tmp.to_str().unwrap();
		assert_eq!(lines[0], format!("'{tmp}//'"), "swap directory");
		assert_eq!(lines[1], format!("'{tmp}//'"), "backup directory");
		assert_eq!(lines[2], "'yes'", "backupcopy");
		assert_eq!(&lines[3..9], ["0", "0", "0", "0", "0", "0"], "{settings}");
		let (_, runtime) = toolbox();
		assert_eq!(lines[9], format!("'{}'", runtime.display()), "runtimepath");
	}

	/// Every file in `dir` and below, with what each is (to see that nothing
	/// changed there).
	fn tree(dir: &Path) -> Vec<(PathBuf, bool, u64)> {
		let mut found = Vec::new();
		for entry in std::fs::read_dir(dir).unwrap().flatten() {
			let meta = std::fs::symlink_metadata(entry.path()).unwrap();
			found.push((entry.path(), meta.is_symlink(), meta.len()));
			if meta.is_dir() {
				found.extend(tree(&entry.path()));
			}
		}
		found.sort();
		found
	}

	/// With nothing written when it opens: the toolbox runs, writes land in
	/// its folder alone, vim edits in place with no swap file, and what needs
	/// a temporary file fails rather than write one somewhere.
	#[test]
	fn a_terminal_in_memory_writes_only_what_is_asked_in_its_folder() {
		let cwd = work_dir();
		let outside = tempfile::tempdir().unwrap();
		let terminal = tempfile::tempdir().unwrap();
		let laid = terminal.path().join("terminal");
		std::fs::write(cwd.path().join("note.txt"), "first\n").unwrap();
		let out = outside.path().display();
		let script = format!(
			"touch inside.txt && echo WROTE-$((1+1))\n\
			 ls | sort | tr a-z A-Z\n\
			 echo 'a b' | awk '{{print $2 \"-\" 21*2}}' | sed 's/b/B/'\n\
			 printf 'x\\n' | grep -c x | xargs echo GREP\n\
			 touch {out}/escaped.txt || echo NOWRITE-$((3+3))\n\
			 cat <<EOF || echo NOHEREDOC-$((4+4))\nHEREDOC-$((2+2))\nEOF\n\
			 /bin/ls || echo NOSYSLS-$((7+7))\n\
			 echo $TMPDIR-$((5+5))\n\
			 tools\n"
		);
		layout(&toolbox().0, &laid).unwrap();
		let before = tree(&laid);
		let settings = "[&swapfile, &backup, &writebackup, &loadplugins, &modeline, \
			has('viminfo'), has('persistent_undo')]";
		let output = run_in_memory(
			cwd.path(),
			&laid,
			&[
				&script,
				"vim note.txt\n",
				"Gosecond\x1b",
				&format!(":call writefile(map({settings}, 'string(v:val)'), 'settings.txt')\r"),
				":wq\r",
				"cat note.txt; echo EDITED-$((6+6))\n",
			],
		);
		for marker in [
			"WROTE-2",
			"INSIDE.TXT",
			"B-42",
			"GREP 1",
			"NOWRITE-6",
			"NOHEREDOC-8",
			"NOSYSLS-14",
			"/dev/null/privatedrive-10",
			"Tools available in the private terminal",
			"EDITED-12",
		] {
			assert!(output.contains(marker), "missing {marker:?} in:\n{output}");
		}
		assert!(!output.contains("\nHEREDOC-4"), "a here-document was written somewhere:\n{output}");
		assert_eq!(std::fs::read_to_string(cwd.path().join("note.txt")).unwrap(), "first\nsecond\n");
		let settings = std::fs::read_to_string(cwd.path().join("settings.txt")).unwrap();
		assert_eq!(settings.lines().collect::<Vec<_>>(), ["0", "0", "0", "0", "0", "0", "0"]);
		let mut files: Vec<String> = std::fs::read_dir(cwd.path())
			.unwrap()
			.map(|entry| entry.unwrap().file_name().to_string_lossy().into_owned())
			.collect();
		files.sort();
		assert_eq!(files, ["inside.txt", "note.txt", "settings.txt"], "swap or other files left behind");
		assert_eq!(std::fs::read_dir(outside.path()).unwrap().count(), 0);
		assert_eq!(tree(&laid), before, "the terminal wrote where it starts from");
	}

	#[test]
	fn a_terminal_in_memory_needs_its_layout_intact() {
		let (tools, runtime) = toolbox();
		let terminal = tempfile::tempdir().unwrap();
		let laid = terminal.path().join("terminal");
		layout(&tools, &laid).unwrap();
		let cwd = work_dir();
		assert!(shell_command_in_memory(cwd.path(), &laid, &tools, &runtime).is_ok());
		// A command pointing elsewhere, or one more command, is refused.
		std::fs::remove_file(laid.join("commands/ls")).unwrap();
		std::os::unix::fs::symlink("/bin/ls", laid.join("commands/ls")).unwrap();
		assert!(shell_command_in_memory(cwd.path(), &laid, &tools, &runtime).is_err());
		layout(&tools, &laid).unwrap();
		std::os::unix::fs::symlink("/bin/sh", laid.join("commands/sh")).unwrap();
		assert!(shell_command_in_memory(cwd.path(), &laid, &tools, &runtime).is_err());
	}

	#[test]
	fn relative_links_climb_to_the_shared_folder() {
		assert_eq!(
			relative(Path::new("/a/b/Resources/terminal/commands"), Path::new("/a/b/Helpers/toolbox/ls")),
			PathBuf::from("../../../Helpers/toolbox/ls")
		);
	}

	#[test]
	fn every_coreutils_command_is_in_the_build() {
		let (tools, _) = toolbox();
		let list = std::process::Command::new(tools.join("coreutils"))
			.arg("--list")
			.output()
			.unwrap();
		let built = String::from_utf8_lossy(&list.stdout);
		let built: Vec<&str> = built.lines().map(str::trim).collect();
		for name in COREUTILS {
			assert!(built.contains(name), "coreutils was built without {name}");
		}
	}

	#[test]
	fn drive_profile_allows_only_its_socket_and_itself() {
		let profile = vault_sandbox_profile(
			Path::new("/Users/x/.privatedrive/vaults/ab/vault.sock"),
			Path::new("/Applications/PrivateDrive.app/Contents/MacOS/sd-vault-shell"),
		)
		.unwrap();
		assert!(profile.contains("(deny network* (with no-log))"));
		assert!(profile.contains(
			"(remote unix-socket (path-literal \"/Users/x/.privatedrive/vaults/ab/vault.sock\"))"
		));
		assert!(profile.contains(
			"(remote unix-socket (path-literal \"/System/Volumes/Data/Users/x/.privatedrive/vaults/ab/vault.sock\"))"
		));
		assert!(profile.contains("(deny file-write* (with no-log))"));
		assert!(profile.contains(
			"(allow process-exec* (literal \"/Applications/PrivateDrive.app/Contents/MacOS/sd-vault-shell\"))"
		));
		// The profile parses: sandbox-exec runs a command under it.
		let status = std::process::Command::new("/usr/bin/sandbox-exec")
			.args(["-p", &profile.replace(
				"/Applications/PrivateDrive.app/Contents/MacOS/sd-vault-shell",
				"/usr/bin/true",
			), "/usr/bin/true"])
			.status()
			.unwrap();
		assert!(status.success());
	}

	#[test]
	fn profile_escapes_paths_and_covers_both_spellings() {
		let profile = sandbox_profile(
			&[PathBuf::from("/Users/someone/a \"b\"")],
			&[PathBuf::from("/bin/ls"), PathBuf::from("/bin/ls")],
		)
		.unwrap();
		assert!(profile.contains(r#"(subpath "/Users/someone/a \"b\"")"#));
		assert!(profile.contains(r#"(subpath "/System/Volumes/Data/Users/someone/a \"b\"")"#));
		assert!(profile.contains(r#"(literal "/bin/zsh")"#));
		assert_eq!(profile.matches(r#"(literal "/bin/ls")"#).count(), 1);
		assert!(profile.contains("(deny file-write* (with no-log))"));
		assert!(profile.contains("(deny process-exec* (with no-log))"));
		assert!(profile.contains("(deny network* (with no-log))"));
	}
}
