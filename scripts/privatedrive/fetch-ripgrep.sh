#!/usr/bin/env bash
# Fetch the ripgrep PrivateDrive bundles for its private terminal.
#
#   scripts/privatedrive/fetch-ripgrep.sh [target-triple]
#
# Writes target/release/rg-<triple> (Tauri's externalBin) and target/debug/rg.
# Version and checksums are pinned from the .sha256 files of the GitHub
# release; bumping the version means pinning the new ones.
set -euo pipefail

version=16.0.0
host="$(rustc -vV | sed -n 's/^host: //p')"
triple="${1:-$host}"

case "$triple" in
	aarch64-apple-darwin) asset=aarch64-apple-darwin sha=5a145656d5067144001bfce6648767fd3254599aa736f1ffdb7fb907760b8ca1 ;;
	x86_64-apple-darwin) asset=x86_64-apple-darwin sha=aa9183b0e0bfac03c5818895ad18b75001c402d230063898abfe5a58cd413caa ;;
	x86_64-unknown-linux-gnu) asset=x86_64-unknown-linux-musl sha=54268ab4643c00a290a29b0086066d64b3f56236dd805ec64629a86f9bd29fd0 ;;
	aarch64-unknown-linux-gnu) asset=aarch64-unknown-linux-gnu sha=0b0bddcfaf42be1f3c56bf929d70defd1a2d96f2577aecbd7029a3734ddb4740 ;;
	x86_64-pc-windows-msvc) asset=x86_64-pc-windows-msvc sha=f418ae83e63046a94a7b5f3a44bf3a169f66e689164856ecee02547131c73931 ;;
	*) echo "No pinned ripgrep build for $triple" >&2; exit 1 ;;
esac

ext="" archive=tar.gz
case "$triple" in *windows*) ext=".exe" archive=zip ;; esac

repo="$(cd "$(dirname "$0")/../.." && pwd)"
target_dir="${CARGO_TARGET_DIR:-$repo/target}"
release_bin="$target_dir/release/rg-$triple$ext"
# Development runs the host's build; other triples are only for bundling.
debug_bin="$target_dir/debug/rg$ext"
[ "$triple" = "$host" ] || debug_bin="$(mktemp -d)/rg$ext"

if [ -x "$release_bin" ] && "$release_bin" --version 2>/dev/null | grep -q "^ripgrep $version"; then
	mkdir -p "$(dirname "$debug_bin")"
	rm -f "$debug_bin"; cp "$release_bin" "$debug_bin"
	exit 0
fi

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
name="ripgrep-$version-$asset"
echo "Downloading $name.$archive"
curl -fsSL -o "$work/$name.$archive" "https://github.com/BurntSushi/ripgrep/releases/download/$version/$name.$archive"
echo "$sha  $work/$name.$archive" | shasum -a 256 -c - >/dev/null
case "$archive" in
	zip) unzip -q "$work/$name.$archive" -d "$work" ;;
	*) tar -xzf "$work/$name.$archive" -C "$work" ;;
esac

mkdir -p "$(dirname "$release_bin")" "$(dirname "$debug_bin")"
rm -f "$release_bin" "$debug_bin"
cp "$work/$name/rg$ext" "$release_bin"
cp "$work/$name/rg$ext" "$debug_bin"
chmod +x "$release_bin" "$debug_bin"
echo "ripgrep $version for $triple: $release_bin"
