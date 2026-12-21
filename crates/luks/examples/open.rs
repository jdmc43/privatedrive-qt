//! Open a LUKS volume: `open <file> [keyfile]`, else the password on
//! standard input. Prints what it is and the first bytes of its data.
use std::io::BufRead;

fn main() {
	let path = std::env::args().nth(1).expect("open <file> [keyfile]");
	let password = match std::env::args().nth(2) {
		Some(keyfile) => std::fs::read(keyfile).unwrap(),
		None => {
			let mut line = String::new();
			std::io::stdin().lock().read_line(&mut line).unwrap();
			line.trim_end_matches('\n').as_bytes().to_vec()
		}
	};
	let file = std::fs::File::open(path).unwrap();
	let started = std::time::Instant::now();
	match sd_luks::Volume::open(file, &password, true) {
		Ok(volume) => {
			let mut start = [0u8; 96];
			volume.read_at(0, &mut start).unwrap();
			println!("opened in {:.2?}: {:?}, {} bytes", started.elapsed(), volume.info(), volume.len());
			let mut boot = [0u8; 2];
			volume.read_at(510, &mut boot).unwrap();
			let mut ext = [0u8; 2];
			let _ = volume.read_at(1080, &mut ext);
			println!("first bytes {:02x?}\nboot signature {:02x?}, ext magic {:02x?}", &start[..16], boot, ext);
			let mut serial = [0u8; 4];
			volume.read_at(0x27, &mut serial).unwrap();
			let mut serial32 = [0u8; 4];
			volume.read_at(0x43, &mut serial32).unwrap();
			println!("FAT serial (FAT16 at 0x27) {:08X}, (FAT32 at 0x43) {:08X}", u32::from_le_bytes(serial), u32::from_le_bytes(serial32));
		}
		Err(error) => println!("failed after {:.2?}: {error}", started.elapsed()),
	}
}
