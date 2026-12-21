//! `disk list`: the partitions and disks that may be encrypted.
//! `disk open <device>`: open one for writing as PrivateDrive would
//! (directly, or with the system's approval) and say what's at its start.
fn main() {
	let args: Vec<String> = std::env::args().collect();
	match args.get(1).map(String::as_str) {
		Some("list") => match sd_disks::list() {
			Ok(disks) => disks.iter().for_each(|d| println!("{} {:?} {} bytes, {}, external {}", d.device, d.name, d.size, d.kind, d.external)),
			Err(error) => println!("list failed: {error}"),
		},
		Some("open") => {
			let device = args.get(2).expect("disk open <device>");
			let Some(candidate) = sd_disks::list().unwrap().into_iter().find(|d| &d.device == device) else {
				println!("{device} isn't listed");
				return;
			};
			match sd_disks::open(&candidate, true) {
				Ok(source) => {
					let mut start = [0u8; 6];
					source.read_at(0, &mut start).unwrap();
					println!("opened {device} ({} bytes): {}", source.len().unwrap(), if &start == b"LUKS\xba\xbe" { "LUKS header" } else { "no LUKS header" });
				}
				Err(error) => println!("open failed ({:?}): {error}", error.kind()),
			}
		}
		_ => println!("disk list | disk open <device>"),
	}
}
