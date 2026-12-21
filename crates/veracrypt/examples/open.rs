//! Open a VeraCrypt container and say what it is:
//!   cargo run --release -p sd-veracrypt --example open -- <file> [pim] [hash]
//! The password is read from standard input.

use std::{io::BufRead, time::Instant};

use sd_veracrypt::{KeyHash, OpenOptions, Volume};

fn main() {
	let mut args = std::env::args().skip(1);
	let path = args.next().expect("a container file");
	let pim = args.next().map(|p| p.parse().expect("a number")).unwrap_or(0);
	let hash = args.next().map(|h| KeyHash::from_name(&h).expect("a VeraCrypt hash name"));
	let mut password = String::new();
	std::io::stdin().lock().read_line(&mut password).unwrap();
	let password = password.trim_end_matches(['\n', '\r']);
	let started = Instant::now();
	let file = std::fs::File::open(&path).expect("readable");
	match Volume::open(file, password.as_bytes(), &OpenOptions { pim, hash, read_only: true }) {
		Ok(volume) => println!(
			"opened in {:.2?}: {} with {}, {} bytes{}",
			started.elapsed(),
			volume.encryption_name(),
			volume.hash().name(),
			volume.len(),
			if volume.is_hidden() { ", hidden volume" } else { "" }
		),
		Err(error) => println!("not opened after {:.2?}: {error}", started.elapsed()),
	}
}
