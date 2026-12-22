#!/usr/bin/env bash
# Build PrivateDrive's Qt app for release (macOS): the app bundle with
# everything it runs inside it, signed, and a disk image.
#
#   scripts/privatedrive/build-qt-release.sh [new-output-directory]
#
# - The service built with Go (service/, -trimpath); Rust programs built
#   --release with this Mac's paths taken out of them (--remap-path-prefix):
#   the container helper, the private terminal and its drive shell; patched
#   rclone built with Go; terminal tools fetched.
# - The Qt app built Release (no development hooks, no repository paths)
#   and its Qt frameworks and plugins bundled (macdeployqt).
# - Signed inside out with hardened runtime, with the identity in
#   $PRIVATEDRIVE_RELEASE_IDENTITY (a Developer ID, for copies given to
#   others), else $PRIVATEDRIVE_CODESIGN_IDENTITY or
#   scripts/privatedrive/.dev-signing (the
#   one development builds use, so the Keychain trusts the daemon with the
#   drive list). Without one, ad hoc. Distributing to other Macs needs a
#   Developer ID identity and notarization (not done here).
#
# Out: target/qt-release/dist/PrivateDrive.app and PrivateDrive-<version>.dmg
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$repo"
triple="$(rustc -vV | sed -n 's/^host: //p')"
qt="${QT_DIR:-$HOME/Qt/6.11.3/macos}"
build="$repo/target/qt-release"
dist="${1:-$build/dist}"
if [[ $# -gt 0 && -e "$dist" ]]; then
	echo "Choose a new output directory: $dist already exists" >&2
	exit 1
fi
version="$(tr -d '[:space:]' < VERSION)"
# The oldest macOS it runs on: what the bundled jq needs (Qt needs 13).
export MACOSX_DEPLOYMENT_TARGET=14.0
# Go's build cache doesn't tell deployment targets apart; its C flags it does.
export CGO_CFLAGS="-O2 -g -mmacosx-version-min=$MACOSX_DEPLOYMENT_TARGET"
export CGO_LDFLAGS="-mmacosx-version-min=$MACOSX_DEPLOYMENT_TARGET"

echo "== Rust programs (release)"
export RUSTFLAGS="${RUSTFLAGS:-} --remap-path-prefix=$repo=. --remap-path-prefix=$HOME/.cargo=~/.cargo --remap-path-prefix=$HOME/.rustup=~/.rustup --remap-path-prefix=$HOME=~"
export CARGO_TARGET_DIR="$build/cargo"
cargo build --release --locked --bin sd-containers --bin sd-private-terminal
CARGO_TARGET_DIR="$build/vault-shell" cargo build --release --locked --manifest-path crates/vault-shell/Cargo.toml
unset CARGO_TARGET_DIR
echo "== Service (Go)"
(cd service && go build -trimpath -buildvcs=false -ldflags "-s -w" -o "$build/sd-daemon" .)
scripts/privatedrive/fetch-rclone.sh "$triple" >/dev/null
scripts/privatedrive/fetch-toolbox.sh "$triple" >/dev/null
scripts/privatedrive/fetch-wasm-tools.sh >/dev/null

echo "== Qt app (Release)"
cmake -S apps/qt -B "$build/qt" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$qt" \
	-DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" >/dev/null
cmake --build "$build/qt"

echo "== Bundle"
app="$dist/PrivateDrive.app"
if [[ $# -eq 0 ]]; then rm -rf "$dist"; fi
mkdir -p "$dist"
cp -R "$build/qt/privatedrive-qt.app" "$app"
macos="$app/Contents/MacOS"
cp "$build/sd-daemon" "$macos/sd-daemon"
cp "$build/cargo/release/sd-containers" "$macos/sd-containers"
cp "$build/cargo/release/sd-private-terminal" "$macos/sd-private-terminal"
cp "$build/vault-shell/release/sd-vault-shell" "$macos/sd-vault-shell"
cp "target/release/rclone-$triple" "$macos/rclone"
mkdir -p "$app/Contents/Helpers/toolbox" "$app/Contents/Resources"
cp target/toolbox/"$triple"/bin/* "$app/Contents/Helpers/toolbox/"
cp -R target/toolbox/resources/vim target/toolbox/resources/wasm target/toolbox/resources/licenses "$app/Contents/Resources/"
# What the private terminal reads when it opens: links to the toolbox in
# the bundle, and zsh's startup file.
"$build/cargo/release/sd-private-terminal" layout --tools "$app/Contents/Helpers/toolbox" --into "$app/Contents/Resources/terminal"
"$qt/bin/macdeployqt" "$app" -always-overwrite >/dev/null

echo "== Sign"
# For copies given to others, a Developer ID (PRIVATEDRIVE_RELEASE_IDENTITY):
# a development certificate names the person it was issued to, and other
# Macs refuse what it signs.
identity="${PRIVATEDRIVE_RELEASE_IDENTITY:-${PRIVATEDRIVE_CODESIGN_IDENTITY:-}}"
if [ -z "$identity" ] && [ -f scripts/privatedrive/.dev-signing ]; then
	identity="$(tr -d '[:space:]' < scripts/privatedrive/.dev-signing)"
	echo "Note: signed with the development identity, for this Mac only (it names its certificate's owner)."
fi
identity="${identity:--}"
sign() { codesign --force --timestamp=none --options runtime --sign "$identity" "$@"; }
# Inside out: libraries and plugins, frameworks, helpers, then the app.
find "$app/Contents/Frameworks" "$app/Contents/PlugIns" -type f \( -name "*.dylib" -o -perm -u+x \) ! -path "*.framework/*" -print0 2>/dev/null |
	while IFS= read -r -d '' file; do sign "$file" >/dev/null; done
for framework in "$app"/Contents/Frameworks/*.framework; do sign "$framework" >/dev/null; done
for tool in "$app"/Contents/Helpers/toolbox/*; do sign --identifier "com.privatedrive.tool.$(basename "$tool")" "$tool" >/dev/null; done
sign --identifier com.privatedrive.daemon "$macos/sd-daemon"
sign --identifier com.privatedrive.rclone "$macos/rclone"
sign --identifier com.privatedrive.sd-containers "$macos/sd-containers"
sign --identifier com.privatedrive.sd-private-terminal "$macos/sd-private-terminal"
sign --identifier com.privatedrive.sd-vault-shell "$macos/sd-vault-shell"
sign --identifier com.privatedrive.qt "$app"
codesign --verify --deep --strict "$app"
# Nothing in it names whoever built it: their home folder, or the owner of a
# development certificate (from an earlier signature, or this one).
owners="$(security find-identity -v -p codesigning | sed -nE 's/.*"Apple Development: (.*)"$/\1/p')"
names="$(printf '%s\n' "$HOME" "$(sed -E 's/ \([A-Z0-9]+\)$//' <<<"$owners")" \
	"$(sed -E 's/.*\(([A-Z0-9]+)\)$/\1/' <<<"$owners")" | grep -vx -e 'Created via API' -e '')"
if found="$(LC_ALL=C grep -rlaF "$names" "$app")"; then
	if [ "$identity" = "-" ] || [ -n "${PRIVATEDRIVE_RELEASE_IDENTITY:-}" ]; then
		echo "Not released: these name whoever built them:" >&2
		echo "$found" >&2
		exit 1
	fi
fi

echo "== Disk image"
dmg="$dist/PrivateDrive-$version.dmg"
hdiutil create -volname PrivateDrive -srcfolder "$app" -ov -format UDZO "$dmg" >/dev/null
echo "Built $app"
echo "      $dmg"
