//! Deflated bytes read from any place in them. Inflating goes only forward,
//! so it stops now and then to copy its state (some 45 KB): a later read
//! goes on from the nearest copy before it, not from the beginning.

use std::{io, sync::Mutex};

use miniz_oxide::inflate::{
	core::{decompress, inflate_flags::TINFL_FLAG_HAS_MORE_INPUT, DecompressorOxide},
	TINFLStatus,
};
use sd_veracrypt::BlockSource;

use crate::invalid;

const WINDOW: usize = 32 * 1024;
const INPUT: usize = 256 * 1024;
/// Copies are at least this far apart, and at most [`POINTS`] for one file.
const SPACING: u64 = 8 << 20;
const POINTS: u64 = 256;
/// Places reading stopped at, to go on from: a few readers of one file.
const PLACES: usize = 4;

/// Where a file's deflated bytes are, and what they hold.
#[derive(Clone, Copy)]
pub(crate) struct Deflated {
	pub start: u64,
	pub packed: u64,
	pub size: u64,
	pub crc: u32,
}

#[derive(Clone)]
struct State {
	inflater: Box<DecompressorOxide>,
	window: Vec<u8>,
	read: u64,
	made: u64,
	crc: crc32fast::Hasher,
	ended: bool,
}

impl State {
	fn new() -> Self {
		Self {
			inflater: Box::default(),
			window: vec![0; WINDOW],
			read: 0,
			made: 0,
			crc: crc32fast::Hasher::new(),
			ended: false,
		}
	}
}

#[derive(Default)]
pub(crate) struct Inflating {
	kept: Mutex<Kept>,
}

#[derive(Default)]
struct Kept {
	points: Vec<State>,
	places: Vec<State>,
}

impl Inflating {
	pub(crate) fn read(&self, source: &dyn BlockSource, file: Deflated, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
		if offset >= file.size || buf.is_empty() {
			return Ok(0);
		}
		let want = (buf.len() as u64).min(file.size - offset) as usize;
		let mut state = self.nearest(offset);
		let spacing = SPACING.max(file.size / POINTS);
		let mut input = Vec::new();
		let mut used = 0;
		let mut done = 0;
		while done < want {
			if state.ended {
				return Err(invalid("this file is damaged in its archive: it ends early"));
			}
			if used == input.len() {
				let count = (file.packed - state.read).min(INPUT as u64) as usize;
				input.resize(count, 0);
				source.read_at(file.start + state.read, &mut input)?;
				used = 0;
			}
			let more = state.read + ((input.len() - used) as u64) < file.packed;
			let from = (state.made % WINDOW as u64) as usize;
			let flags = if more { TINFL_FLAG_HAS_MORE_INPUT } else { 0 };
			let (status, took, made) = decompress(&mut state.inflater, &input[used..], &mut state.window, from, flags);
			used += took;
			state.read += took as u64;
			let bytes = &state.window[from..from + made];
			state.crc.update(bytes);
			// The part of it that was asked for.
			let (first, last) = (state.made, state.made + made as u64);
			let (a, b) = (first.max(offset + done as u64), last.min(offset + want as u64));
			if a < b {
				buf[done..done + (b - a) as usize].copy_from_slice(&bytes[(a - first) as usize..(b - first) as usize]);
				done += (b - a) as usize;
			}
			state.made = last;
			match status {
				TINFLStatus::Done => state.ended = true,
				TINFLStatus::HasMoreOutput => {}
				TINFLStatus::NeedsMoreInput if more || used < input.len() => {}
				_ => return Err(invalid("this file is damaged in its archive")),
			}
			if state.made > file.size || (state.ended && state.made != file.size) {
				return Err(invalid("this file is damaged in its archive: its size is wrong"));
			}
			if state.made == file.size && state.crc.clone().finalize() != file.crc {
				return Err(invalid("this file is damaged in its archive: its checksum is wrong"));
			}
			self.keep_point(&state, spacing, file.size);
		}
		self.keep_place(state);
		Ok(done)
	}

	fn kept(&self) -> std::sync::MutexGuard<'_, Kept> {
		self.kept.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
	}

	fn nearest(&self, offset: u64) -> State {
		let mut kept = self.kept();
		let at = |states: &[State]| {
			states.iter().enumerate().filter(|(_, s)| s.made <= offset).max_by_key(|(_, s)| s.made).map(|(i, s)| (i, s.made))
		};
		match (at(&kept.places), at(&kept.points)) {
			(Some((place, made)), point) if point.is_none_or(|(_, other)| made >= other) => kept.places.remove(place),
			(_, Some((point, _))) => kept.points[point].clone(),
			_ => State::new(),
		}
	}

	fn keep_point(&self, state: &State, spacing: u64, size: u64) {
		if state.made < spacing || state.ended || state.made >= size {
			return;
		}
		let mut kept = self.kept();
		if kept.points.iter().all(|point| point.made.abs_diff(state.made) >= spacing) {
			kept.points.push(state.clone());
		}
	}

	fn keep_place(&self, state: State) {
		if state.ended {
			return;
		}
		let mut kept = self.kept();
		if kept.places.len() == PLACES {
			kept.places.remove(0);
		}
		kept.places.push(state);
	}
}
