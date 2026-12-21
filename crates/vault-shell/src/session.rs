//! # Shell sessions
//!
//! A [`Toolbox`] holds the shell and its tools, loaded once from the bundled
//! WebAssembly packages; each [`Session`] is one interactive bash on a
//! software terminal, with an opened drive mounted at `/vault`. The shell's
//! home and everything else it sees is in memory, history is never saved,
//! and there's no network: the runtime has none to give.

use std::{collections::HashMap, path::Path, sync::Arc};

use anyhow::{Context as _, Result};
use virtual_fs::FileSystem;
use wasmer_wasix::{
	bin_factory::{spawn_exec, BinaryPackage},
	os::{task::TaskJoinHandle, InputEvent, Tty, TtyBridge, TtyOptions},
	runners::wasi::{PackageOrHash, RuntimeOrEngine, WasiRunner},
	runtime::{
		package_loader::{load_package_tree, PackageLoader},
		resolver::{InMemorySource, PackageSummary, Resolution, WebcHash},
		task_manager::tokio::TokioTaskManager,
		PluggableRuntime,
	},
	Pipe, Runtime, WasiTtyState,
};
use wasmer_wasix::wasmer_wasix_types::wasi::Signal;
use webc::Container;

/// The bundled packages, the name and version each answers to (these images
/// carry only a hash, and bash depends on coreutils by name), and whether
/// it's a tool the shell can run.
pub const PACKAGES: &[(&str, &str, &str)] = &[
	("wasmer-bash.webc", "wasmer/bash", "1.0.25"),
	("wasmer-coreutils.webc", "wasmer/coreutils", "1.0.27"),
	("wasmer-grep.webc", "wasmer/grep", "3.12.0"),
	("wasmer-sed.webc", "wasmer/sed", "4.9.0"),
	("wasmer-findutils.webc", "wasmer/findutils", "0.10.1"),
	("wasmer-ripgrep.webc", "wasmer/ripgrep", "15.2.1"),
	("wasmer-less.webc", "wasmer/less", "685.0.1"),
	("wasmer-nano.webc", "wasmer/nano", "8.7.1"),
	// Built here (scripts/privatedrive/build-wasm-vim.sh): vim, vi, view,
	// vimdiff and xxd, with vim's runtime and a system vimrc.
	("privatedrive-vim.webc", "privatedrive/vim", "9.2.1514"),
];

/// bash's startup file, in the in-memory home.
const BASHRC: &str = r#"# PrivateDrive private terminal: in memory, nothing is saved.
HISTFILE=
HISTSIZE=10000
alias ls='ls --color=auto'
clear() { printf '\e[H\e[2J\e[3J'; }
tools() {
	echo "Tools available in the private terminal:"
	ls /bin | grep -vx -e wasmer -e coreutils -e '\[' -e sh | paste - - - - - - - -
	echo "Edit files with vim or nano, or open them in PrivateDrive's editor."
}
command_not_found_handle() {
	echo "$1 isn't available in the private terminal. Type 'tools' to see what is." >&2
	return 127
}
echo "Private terminal on this drive: nothing is mounted, saved or sent. Type 'tools' to list the commands; edit files with vim or nano."
"#;

/// The terminal's description for bash's line editor, which reads
/// /etc/termcap (there's no terminfo database). Without it, long command
/// lines scroll sideways instead of wrapping. From macOS's
/// `infocmp -Cr xterm-256color`, without the init string and visual bell.
const TERMCAP: &str = r#"xterm-256color|xterm with 256 colors:am:bs:km:mi:ms:xn:co#80:it#8:li#24:AL=\E[%dL:DC=\E[%dP:DL=\E[%dM:DO=\E[%dB:IC=\E[%d@:K2=\EOE:LE=\E[%dD:RI=\E[%dC:SF=\E[%dS:SR=\E[%dT:UP=\E[%dA:ae=\E(B:al=\E[L:as=\E(0:bl=^G:bt=\E[Z:cd=\E[J:ce=\E[K:cl=\E[H\E[2J:cm=\E[%i%d;%dH:cr=\r:cs=\E[%i%d;%dr:ct=\E[3g:dc=\E[P:dl=\E[M:do=\n:ec=\E[%dX:ei=\E[4l:ho=\E[H:im=\E[4h:k1=\EOP:k2=\EOQ:k3=\EOR:k4=\EOS:k5=\E[15~:k6=\E[17~:k7=\E[18~:k8=\E[19~:k9=\E[20~:kD=\E[3~:kI=\E[2~:kN=\E[6~:kP=\E[5~:kb=^H:kd=\EOB:ke=\E[?1l\E>:kh=\EOH:kl=\EOD:kr=\EOC:ks=\E[?1h\E=:ku=\EOA:le=^H:mb=\E[5m:md=\E[1m:me=\E[0m:mh=\E[2m:mm=\E[?1034h:mo=\E[?1034l:mr=\E[7m:nd=\E[C:rc=\E8:sc=\E7:se=\E[27m:sf=\n:so=\E[7m:sr=\EM:st=\EH:ta=^I:te=\E[?1049l:ti=\E[?1049h:ue=\E[24m:up=\E[A:us=\E[4m:ve=\E[?12l\E[?25h:vi=\E[?25l:vs=\E[?12;25h:
"#;

/// Packages served from memory, by their SHA-256. Nothing is fetched.
#[derive(Debug, Default)]
struct LocalPackages {
	by_hash: HashMap<WebcHash, Container>,
}

#[async_trait::async_trait]
impl PackageLoader for LocalPackages {
	async fn load(&self, summary: &PackageSummary) -> Result<Container> {
		self.by_hash
			.get(&summary.dist.webc_sha256)
			.cloned()
			.with_context(|| format!("package {} isn't bundled", summary.pkg.id))
	}

	async fn load_package_tree(
		&self,
		root: &Container,
		resolution: &Resolution,
		root_is_local_dir: bool,
	) -> Result<BinaryPackage> {
		load_package_tree(root, self, resolution, root_is_local_dir).await
	}
}

/// The shell and its tools, ready to start sessions.
#[derive(Clone)]
pub struct Toolbox {
	runtime: PluggableRuntime,
	bash: BinaryPackage,
	tools: Vec<BinaryPackage>,
	tokio: tokio::runtime::Handle,
}

impl Toolbox {
	/// Load the packages from `dir`. Compiling them happens as each command
	/// first runs, and stays in memory.
	pub fn load(dir: &Path, tokio: tokio::runtime::Handle) -> Result<Self> {
		let _guard = tokio.enter();
		let mut source = InMemorySource::new();
		let mut loader = LocalPackages::default();
		let mut bash = None;
		let mut tool_containers = Vec::new();
		for (file, name, version) in PACKAGES {
			let path = dir.join(file);
			let bytes = std::fs::read(&path).with_context(|| format!("reading {}", path.display()))?;
			let hash = WebcHash::sha256(&bytes);
			let format = webc::detect(bytes.as_slice())?;
			let container = Container::from_bytes_and_version(bytes.into(), format)?;
			let mut summary = PackageSummary::from_webc_file(&path)?;
			summary.pkg.id =
				wasmer_config::package::PackageId::new_named(*name, semver::Version::parse(version)?);
			source.add(summary);
			match *name {
				"wasmer/bash" => bash = Some(container.clone()),
				"wasmer/coreutils" => {}
				_ => tool_containers.push(container.clone()),
			}
			loader.by_hash.insert(hash, container);
		}

		let tasks = Arc::new(TokioTaskManager::new(tokio.clone()));
		let mut runtime = PluggableRuntime::new(tasks);
		runtime.set_source(source);
		runtime.set_package_loader(loader);
		let shared: Arc<dyn Runtime + Send + Sync> = Arc::new(runtime.clone());
		let bash = tokio.block_on(BinaryPackage::from_webc(
			&bash.context("bash isn't bundled")?,
			shared.as_ref(),
		))?;
		let tools = tool_containers
			.iter()
			.map(|c| tokio.block_on(BinaryPackage::from_webc(c, shared.as_ref())))
			.collect::<Result<_>>()?;
		Ok(Self {
			runtime,
			bash,
			tools,
			tokio,
		})
	}

	/// A folder in memory holding `files`.
	fn memory_dir(&self, files: &[(&str, &str)]) -> Result<Arc<dyn FileSystem + Send + Sync>> {
		use tokio::io::AsyncWriteExt;
		let dir = virtual_fs::mem_fs::FileSystem::default();
		for (name, contents) in files {
			let mut file = dir
				.new_open_options()
				.create(true)
				.write(true)
				.open(name)?;
			self.tokio.block_on(file.write_all(contents.as_bytes()))?;
		}
		Ok(Arc::new(dir))
	}

	/// An interactive shell in `cwd` (a path under `/vault`), with `fs` as
	/// `/vault`.
	pub fn start(
		&self,
		fs: Arc<dyn FileSystem + Send + Sync>,
		cwd: &str,
		cols: u16,
		rows: u16,
	) -> Result<Session> {
		let _guard = self.tokio.enter();
		let options = TtyOptions::default();
		options.set_cols(cols.into());
		options.set_rows(rows.into());
		let mut runtime = self.runtime.clone();
		runtime.set_tty(Arc::new(OptionsBridge(options.clone())));
		let runtime: Arc<dyn Runtime + Send + Sync> = Arc::new(runtime);

		// Keys go in at one end, the shell reads the other; the shell writes
		// its output to the second pair, which the terminal reads.
		let (keys, shell_in) = Pipe::channel();
		let (screen, shell_out) = Pipe::channel();

		let mut runner = WasiRunner::new();
		runner
			.with_args(["-i"])
			.with_envs([
				("TERM", "xterm-256color"),
				("PS1", "\\[\\e[35m\\]private\\[\\e[0m\\] \\[\\e[36m\\]\\W\\[\\e[0m\\] $ "),
				// Home is in memory; history stays in memory and is never saved.
				("HOME", "/home"),
				("HISTFILE", ""),
				("LESSHISTFILE", "-"),
				("EDITOR", "vim"),
			])
			.with_mount("/vault".to_string(), fs)
			.with_mount("/home".to_string(), self.memory_dir(&[("/.bashrc", BASHRC)])?)
			.with_mount("/etc".to_string(), self.memory_dir(&[("/termcap", TERMCAP)])?)
			.with_current_dir(cwd)
			.with_injected_packages(self.tools.clone())
			.with_stdin(Box::new(shell_in))
			.with_stdout(Box::new(shell_out.clone()))
			.with_stderr(Box::new(shell_out.clone()));
		let wasi = webc::metadata::annotations::Wasi::new("bash");
		let env = runner
			.prepare_webc_env(
				"bash",
				&wasi,
				PackageOrHash::Package(&self.bash),
				RuntimeOrEngine::Runtime(runtime.clone()),
				None,
			)?
			.build()?;
		let process = env.process.clone();
		let handle = self
			.tokio
			.block_on(spawn_exec(self.bash.clone(), "bash", env, &runtime))?;

		let mut tty = Tty::new(Box::new(keys), Box::new(shell_out), false, options.clone());
		tty.set_signaler(Box::new(process.clone()));
		Ok(Session {
			tty: std::sync::Mutex::new(Some(tty)),
			options,
			screen: Some(screen),
			handle: Some(handle),
			process,
			tokio: self.tokio.clone(),
		})
	}
}

/// One running shell.
pub struct Session {
	tty: std::sync::Mutex<Option<Tty>>,
	options: TtyOptions,
	screen: Option<Pipe>,
	handle: Option<TaskJoinHandle>,
	process: wasmer_wasix::WasiProcess,
	tokio: tokio::runtime::Handle,
}

impl Session {
	/// Keys typed into the terminal; the line discipline echoes and buffers
	/// them as the shell asked.
	pub fn input(&self, bytes: &[u8]) {
		let mut slot = self.tty.lock().unwrap();
		if let Some(tty) = slot.take() {
			*slot = Some(self.tokio.block_on(tty.on_event(InputEvent::Raw(bytes.to_vec()))));
		}
	}

	pub fn resize(&self, cols: u16, rows: u16) {
		self.options.set_cols(cols.into());
		self.options.set_rows(rows.into());
		// The shell and what it runs: vim or less in front redraws at the
		// new size (a program without a handler ignores it).
		signal_all(&self.process, Signal::Sigwinch);
	}

	/// What the shell prints, to read from (once).
	pub fn take_screen(&mut self) -> Option<Pipe> {
		self.screen.take()
	}

	/// Resolves when the shell exits (once).
	pub fn take_exit(&mut self) -> Option<TaskJoinHandle> {
		self.handle.take()
	}

	/// End the shell and anything it runs.
	pub fn kill(&self) {
		signal_all(&self.process, Signal::Sigkill);
	}
}

/// `signal` to a process and every process it started, theirs too.
fn signal_all(process: &wasmer_wasix::WasiProcess, signal: Signal) {
	let children = process.lock().children.clone();
	for child in &children {
		signal_all(child, signal);
	}
	process.signal_process(signal);
}

impl Drop for Session {
	fn drop(&mut self) {
		self.kill();
	}
}

/// The terminal's mode, shared between the shell (which sets it through the
/// runtime) and the line discipline in front of its input.
#[derive(Debug)]
struct OptionsBridge(TtyOptions);

impl TtyBridge for OptionsBridge {
	fn reset(&self) {
		self.0.set_echo(true);
		self.0.set_line_buffering(true);
		self.0.set_line_feeds(true);
	}

	fn tty_get(&self) -> WasiTtyState {
		WasiTtyState {
			cols: self.0.cols(),
			rows: self.0.rows(),
			width: 800,
			height: 600,
			stdin_tty: true,
			stdout_tty: true,
			stderr_tty: true,
			echo: self.0.echo(),
			line_buffered: self.0.line_buffering(),
			line_feeds: self.0.line_feeds(),
		}
	}

	fn tty_set(&self, state: WasiTtyState) {
		self.0.set_cols(state.cols);
		self.0.set_rows(state.rows);
		self.0.set_echo(state.echo);
		self.0.set_line_buffering(state.line_buffered);
		self.0.set_line_feeds(state.line_feeds);
	}
}
