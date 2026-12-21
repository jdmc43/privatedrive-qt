//! Type into a shell running on an opened drive and print the screen.
//!
//!   cargo run --release -p sd-vault-shell --example drive -- \
//!       ~/.privatedrive/vaults/<id>/vault.sock 'ls\r' 'exit\r'

use std::{sync::Arc, time::Duration};

use sd_vault_client::VaultClient;
use sd_vault_shell::{Toolbox, VaultFs};

fn main() -> anyhow::Result<()> {
	let mut args = std::env::args().skip(1);
	let socket = args.next().expect("the drive's socket");
	let keys: Vec<String> = args.collect();

	let tokio = tokio::runtime::Builder::new_multi_thread().enable_all().build()?;
	let packages = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/toolbox/resources/wasm");
	let started = std::time::Instant::now();
	let toolbox = Toolbox::load(&packages, tokio.handle().clone())?;
	let fs = Arc::new(VaultFs::new(VaultClient::new(socket.into())));
	let mut session = toolbox.start(fs, "/vault", 100, 30)?;
	eprintln!("[started in {:?}]", started.elapsed());
	let mut screen = session.take_screen().unwrap();
	let mut shown = Vec::new();
	let mut drain = |shown: &mut Vec<u8>| {
		let mut buffer = [0u8; 65536];
		while let Some(read) = screen.try_read(&mut buffer) {
			if read == 0 {
				break;
			}
			shown.extend_from_slice(&buffer[..read]);
		}
	};
	std::thread::sleep(Duration::from_millis(1500));
	for key in keys {
		session.input(&unescape(&key));
		std::thread::sleep(Duration::from_millis(800));
		drain(&mut shown);
	}
	std::thread::sleep(Duration::from_millis(500));
	drain(&mut shown);
	println!("{}", String::from_utf8_lossy(&shown));
	Ok(())
}

/// `\r`, `\t` and `\xNN` in a typed key sequence.
fn unescape(key: &str) -> Vec<u8> {
	let mut out = Vec::new();
	let bytes = key.as_bytes();
	let mut i = 0;
	while i < bytes.len() {
		if bytes[i] == b'\\' && i + 1 < bytes.len() {
			match bytes[i + 1] {
				b'r' => {
					out.push(b'\r');
					i += 2;
					continue;
				}
				b'x' if i + 3 < bytes.len() => {
					if let Ok(v) = u8::from_str_radix(&key[i + 2..i + 4], 16) {
						out.push(v);
						i += 4;
						continue;
					}
				}
				_ => {}
			}
		}
		out.push(bytes[i]);
		i += 1;
	}
	out
}
