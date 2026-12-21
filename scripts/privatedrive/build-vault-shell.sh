#!/usr/bin/env bash
# Build the private terminal's shell for opened drives (crates/vault-shell)
# and fetch its WebAssembly tools.
#
#   scripts/privatedrive/build-vault-shell.sh [target-triple]
#
# Produces target/release/sd-vault-shell-<triple> (an externalBin, beside
# the app's binaries) and a copy in target/debug for development. The tools
# go to target/toolbox/resources/wasm, bundled as toolbox/wasm.
#
# The crate is its own Cargo workspace (wasmer's dependencies don't resolve
# with the main one's) and builds in target/vault-shell.
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
host="$(rustc -vV | sed -n 's/^host: //p')"
triple="${1:-$host}"
target_dir="$repo/target"
build_dir="$target_dir/vault-shell"
manifest="$repo/crates/vault-shell/Cargo.toml"

"$repo/scripts/privatedrive/fetch-wasm-tools.sh" >/dev/null

# The host build skips --target, so it shares the folder of plain
# `cargo build` runs in the crate.
build() {
	if [ "$1" = "$host" ]; then
		CARGO_TARGET_DIR="$build_dir" cargo build --release --locked --manifest-path "$manifest" >&2
		echo "$build_dir/release/sd-vault-shell"
	else
		CARGO_TARGET_DIR="$build_dir" cargo build --release --locked --manifest-path "$manifest" --target "$1" >&2
		echo "$build_dir/$1/release/sd-vault-shell"
	fi
}

mkdir -p "$target_dir/release" "$target_dir/debug"
out="$target_dir/release/sd-vault-shell-$triple"
if [ "$triple" = universal-apple-darwin ]; then
	lipo -create -output "$out" "$(build aarch64-apple-darwin)" "$(build x86_64-apple-darwin)"
else
	cp "$(build "$triple")" "$out"
fi
if [ "$triple" = "$host" ] || [ "$triple" = universal-apple-darwin ]; then
	rm -f "$target_dir/debug/sd-vault-shell"
	cp "$out" "$target_dir/debug/sd-vault-shell"
fi
echo "vault shell ready: $out"
