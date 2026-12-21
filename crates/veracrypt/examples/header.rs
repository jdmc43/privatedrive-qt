//! Print a container's decrypted header fields (password on stdin):
//!   cargo run --release -p sd-veracrypt --example header -- <file> [pim]

use std::io::BufRead;

use sd_veracrypt::{OpenOptions, Volume};

fn main() {
	let mut args = std::env::args().skip(1);
	let path = args.next().expect("a container file");
	let pim = args.next().map(|p| p.parse().unwrap()).unwrap_or(0);
	let mut password = String::new();
	std::io::stdin().lock().read_line(&mut password).unwrap();
	let file = std::fs::File::open(&path).unwrap();
	let size = file.metadata().unwrap().len();
	let volume = Volume::open(file, password.trim_end_matches('\n').as_bytes(), &OpenOptions { pim, ..Default::default() }).unwrap();
	println!("file size {size}\n{:#?}", volume.header());
}
