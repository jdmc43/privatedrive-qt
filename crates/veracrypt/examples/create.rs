//! Make a VeraCrypt container (AES, SHA-512, FAT) for tests, where the
//! veracrypt program isn't installed:
//!   cargo run --release -p sd-veracrypt --example create -- <file> <MiB>
//! The password is read from standard input.

use std::io::BufRead;

use sd_veracrypt::{create, CreateOptions, Filesystem, KeyHash};

fn main() {
	let mut args = std::env::args().skip(1);
	let path = args.next().expect("a file to make");
	let mib: u64 = args.next().map(|m| m.parse().expect("a size in MiB")).unwrap_or(2);
	let mut password = String::new();
	std::io::stdin().lock().read_line(&mut password).unwrap();
	let password = password.trim_end_matches(['\n', '\r']);
	let options = CreateOptions {
		size: mib << 20,
		encryption: sd_veracrypt::encryption("AES").unwrap(),
		hash: KeyHash::Sha512,
		pim: 0,
		filesystem: Filesystem::Fat,
		quick: false,
	};
	if let Err(error) = create(path.as_ref(), password.as_bytes(), &options, |_, _| {}) {
		eprintln!("not made: {error}");
		std::process::exit(1);
	}
}
