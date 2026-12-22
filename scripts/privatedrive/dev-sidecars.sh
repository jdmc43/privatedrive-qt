#!/usr/bin/env bash
# Build the dev daemon and CLI and refresh the sidecar copies Tauri bundles.
#
# Tauri's build script copies target/release/<sidecar>-<triple> into
# target/debug/<sidecar> whenever the desktop crate is built or checked. A
# stale release copy therefore replaces a fresh debug daemon. Run this
# instead of a bare `cargo build --bin sd-daemon` during development.
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$repo"
triple="$(rustc -vV | sed -n 's/^host: //p')"

# The service (Go, service/) and the container helper (Rust); the app runs
# the service as sd-daemon, and the service finds the helper and rclone
# beside it.
(cd service && go build -trimpath -buildvcs=false -o ../target/debug/sd-daemon-go .)
cargo build --bin sd-private-terminal --bin sd-containers
scripts/privatedrive/dev-sign.sh target/debug/sd-daemon-go target/debug/sd-containers
mkdir -p target/release
for place in "target/debug/sd-daemon-$triple" "target/release/sd-daemon-$triple"; do
	# A new file, not one rewritten in place: macOS kills a program whose
	# file changed under its cached signature ("Killed: 9").
	cp target/debug/sd-daemon-go "$place.new"
	mv "$place.new" "$place"
done
scripts/privatedrive/fetch-rclone.sh "$triple"
scripts/privatedrive/fetch-ripgrep.sh "$triple"
scripts/privatedrive/fetch-toolbox.sh "$triple"
# What the private terminal reads when it opens, laid out once: it writes
# nothing then (the commands, as links to the toolbox, and zsh's startup).
target/debug/sd-private-terminal layout --tools "target/toolbox/$triple/bin" --into target/toolbox/resources/terminal
scripts/privatedrive/build-vault-shell.sh "$triple"
echo "dev sidecars ready for $triple"
