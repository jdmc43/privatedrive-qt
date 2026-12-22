//! # sd-containers
//!
//! PrivateDrive's service runs this to open encrypted containers (VeraCrypt
//! volumes, LUKS volumes and disks): PrivateDrive's own Rust code for them,
//! kept apart from the service. Requests come one JSON line at a time on
//! standard input, answers go one line each on standard output: pipes only
//! the service holds, so passwords are never in an argument or a file.
//!
//! - `{"op":"open","path":…,"password":…,"pim":…,"read_only":…,"dir":…}`
//! - `{"op":"open_disk","device":…, (the same) }`
//! - `{"op":"open_in_drive","drive":…,"drive_socket":…,
//!   "drive_authorization":…,"path":…, (the same) }`: a container in an
//!   opened drive, read through its socket; always read only
//! - any of these with `"archive":true` and no password: a zip archive or a
//!   mailbox, browsed read only
//! - `{"op":"list"}`, `{"op":"disks"}`, `{"op":"close","id":…}`
//!
//! Each answer is `{"ok": …}` or `{"error": "…"}`. When standard input
//! closes (the service is gone, however it ended), every container is closed
//! (flushed, its filesystem marked clean) and this program ends.

mod containers;
mod remote;
mod webdav;

use std::path::PathBuf;

use serde::Deserialize;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};

#[derive(Deserialize)]
struct Request {
	op: String,
	#[serde(default)]
	path: Option<String>,
	#[serde(default)]
	device: Option<String>,
	#[serde(default)]
	password: Option<String>,
	#[serde(default)]
	pim: u32,
	#[serde(default)]
	read_only: bool,
	#[serde(default)]
	dir: Option<String>,
	#[serde(default)]
	id: Option<uuid::Uuid>,
	#[serde(default)]
	archive: bool,
	#[serde(default)]
	drive: Option<String>,
	#[serde(default)]
	drive_socket: Option<String>,
	#[serde(default)]
	drive_authorization: Option<String>,
}

#[tokio::main]
async fn main() {
	let mut containers = containers::Containers::default();
	let mut lines = BufReader::new(tokio::io::stdin()).lines();
	let mut out = tokio::io::stdout();
	while let Ok(Some(line)) = lines.next_line().await {
		let answer = match serde_json::from_str::<Request>(&line) {
			Ok(request) => answer(&mut containers, request).await,
			Err(error) => serde_json::json!({ "error": format!("unreadable request: {error}") }),
		};
		let mut text = answer.to_string();
		text.push('\n');
		if out.write_all(text.as_bytes()).await.is_err() || out.flush().await.is_err() {
			break;
		}
	}
	containers.close_all().await;
}

async fn answer(containers: &mut containers::Containers, request: Request) -> serde_json::Value {
	let result: Result<serde_json::Value, String> = match request.op.as_str() {
		"open" | "open_disk" | "open_in_drive" => {
			let target = match (request.op.as_str(), request.path, request.device) {
				("open", Some(path), _) => Some(containers::Target::File(PathBuf::from(path))),
				("open_disk", _, Some(device)) => Some(containers::Target::Disk(device)),
				("open_in_drive", Some(path), _) => match (request.drive, request.drive_socket, request.drive_authorization) {
					(Some(drive), Some(socket), Some(authorization)) => {
						Some(containers::Target::InDrive { drive, socket: socket.into(), authorization, path })
					}
					_ => None,
				},
				_ => None,
			};
			let password = if request.archive { Some(String::new()) } else { request.password };
			match (target, password, request.dir) {
				(Some(target), Some(password), Some(dir)) => containers
					.open(target, password, request.pim, request.read_only, PathBuf::from(dir), request.archive)
					.await
					.map(|summary| serde_json::to_value(summary).unwrap_or_default())
					.map_err(|e| e.to_string()),
				_ => Err("an open needs a container, its password and a folder".into()),
			}
		}
		"list" => Ok(serde_json::to_value(containers.list().await).unwrap_or_default()),
		"disks" => containers
			.disks()
			.await
			.map(|disks| serde_json::to_value(disks).unwrap_or_default())
			.map_err(|e| e.to_string()),
		"close" => match request.id {
			Some(id) => containers.close(id).await.map(|_| serde_json::json!({})).map_err(|e| e.to_string()),
			None => Err("close needs an id".into()),
		},
		other => Err(format!("unknown request {other}")),
	};
	match result {
		Ok(value) => serde_json::json!({ "ok": value }),
		Err(error) => serde_json::json!({ "error": error }),
	}
}
