//! Build time only (scripts/privatedrive/build-wasm-vim.sh): a `wasmer.toml`
//! and the files it names, packed into one `.webc` file the shell loads.
//! Every file the manifest names must be there.
//!
//! usage: cargo run --example pack-webc -- <wasmer.toml> <out.webc>

use anyhow::{Context as _, Result};
use wasmer_package::package::{include_everything_walker, Package, Strictness};

fn main() -> Result<()> {
	let mut args = std::env::args().skip(1);
	let (Some(manifest), Some(out)) = (args.next(), args.next()) else {
		anyhow::bail!("usage: pack-webc <wasmer.toml> <out.webc>");
	};
	let package = Package::from_manifest_with_strictness(
		&manifest,
		Strictness::Strict,
		include_everything_walker(),
	)
	.with_context(|| format!("reading {manifest}"))?;
	let bytes = package.serialize().context("packing")?;
	std::fs::write(&out, &bytes).with_context(|| format!("writing {out}"))?;
	Ok(())
}
