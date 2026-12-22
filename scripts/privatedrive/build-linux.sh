#!/usr/bin/env bash
# Build PrivateDrive for Linux into dist/privatedrive and a tarball beside
# it: the app (against the system's Qt 6), its service (Go, static), its
# container helper (Rust) and rclone (patched), found beside each other.
#
#   scripts/privatedrive/build-linux.sh [label]      (e.g. fedora43)
#
# Needs: a C++ compiler, CMake, Ninja, Qt 6.9+ development packages (base,
# svg, multimedia, pdf), Go 1.26+, Rust (rust-toolchain.toml), curl, patch,
# shasum.
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$repo"
label="${1:-linux}"
case "$(uname -m)" in
	x86_64) triple=x86_64-unknown-linux-gnu arch=x86_64 ;;
	aarch64 | arm64) triple=aarch64-unknown-linux-gnu arch=aarch64 ;;
	*) echo "No Linux build for $(uname -m)" >&2; exit 1 ;;
esac
version="$(tr -d '[:space:]' < VERSION)"
out="$repo/dist/privatedrive"
rm -rf "$out"
mkdir -p "$out"

echo "== Service (Go)"
(cd service && go vet ./... && CGO_ENABLED=0 go build -trimpath -buildvcs=false -ldflags "-s -w" -o "$out/sd-daemon" .)

echo "== rclone (patched)"
scripts/privatedrive/fetch-rclone.sh "$triple" >/dev/null
cp "target/release/rclone-$triple" "$out/rclone"

echo "== Container helper (Rust)"
RUSTFLAGS="${RUSTFLAGS:-} --remap-path-prefix=$repo=. --remap-path-prefix=$HOME=~" \
	cargo build --release --locked --bin sd-containers
cp target/release/sd-containers "$out/"

echo "== App (Qt)"
# CMAKE_PREFIX_PATH: another Qt than the system's (build-linux-bundle.sh).
build="${BUILD_DIR:-target/qt-linux}"
cmake -S apps/qt -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$build"
cp "$build/privatedrive-qt" "$out/privatedrive"

echo "== Package"
cp LICENSE NOTICE PRIVACY.md "$out/"
cat > "$out/README.txt" <<'TEXT'
PrivateDrive for Linux

Needs the system's Qt 6 libraries. On Fedora:

  sudo dnf install qt6-qtbase qt6-qtsvg qt6-qtimageformats qt6-qtmultimedia qt6-qtpdf

Then run ./privatedrive from this folder: its service, container helper
and rclone are found beside it.

Drives' settings go in your keyring (GNOME Keyring or KWallet, through the
Secret Service). Mounting a drive for other apps needs fuse3. The private
terminal isn't available on Linux yet.
TEXT
archive="privatedrive-$version-$label-$arch.tar.gz"
tar -C "$repo/dist" -czf "$repo/dist/$archive" privatedrive
echo "Built dist/$archive"
