#!/usr/bin/env bash
# Build the bundled rclone with PrivateDrive's patch: WebDAV uploads stream
# without spool files, and password hashes given as an inherited descriptor
# (/dev/fd/N, a pipe) are read once, so none is ever a file; and rclone stops
# when the daemon that started it does (PRIVATEDRIVE_LIFELINE_FD), uploading
# what a mount's cache still holds before it exits (PRIVATEDRIVE_FLUSH_ON_EXIT).
# Requires Go 1.26+, curl, patch and shasum; Go verifies downloaded modules.
#   scripts/privatedrive/fetch-rclone.sh [target-triple]
set -euo pipefail

version=1.76.0
source_sha=8cb7e5d576fe9a3aef8b1a0785e2ffc6c1953f8ed109f42000b0b86718f6628b
triple="${1:-$(rustc -vV | awk '/^host:/{print $2}')}"
ext=""
tags=()
case "$triple" in
	aarch64-apple-darwin) os=darwin arch=arm64 ;;
	x86_64-apple-darwin) os=darwin arch=amd64 ;;
	x86_64-unknown-linux-gnu) os=linux arch=amd64 ;;
	aarch64-unknown-linux-gnu) os=linux arch=arm64 ;;
	x86_64-pc-windows-msvc) os=windows arch=amd64 ext=.exe tags=(-tags cmount) ;;
	*) echo "No bundled rclone build for $triple" >&2; exit 1 ;;
esac

repo="$(cd "$(dirname "$0")/../.." && pwd)"
target_dir="${CARGO_TARGET_DIR:-$repo/target}"
mkdir -p "$target_dir/release" "$target_dir/debug"
target_dir="$(cd "$target_dir" && pwd)"
release_bin="$target_dir/release/rclone-$triple$ext"
debug_bin="$target_dir/debug/rclone$ext"
patch="$repo/scripts/privatedrive/rclone-privatedrive.patch"
build_id="$( { printf '%s\n' "$source_sha"; shasum -a 256 "$patch" "$0" | awk '{print $1}'; } | shasum -a 256 | cut -c1-16)"

# Replace binaries atomically rather than writing over a running macOS
# executable, which can be killed if it no longer matches its cached signature.
publish() {
	local new
	new="$(mktemp "$2.new.XXXXXX")"
	cp "$1" "$new" && chmod 0755 "$new" && mv -f "$new" "$2"
}

if [[ ! -x "$release_bin" || ! -f "$release_bin.build-id" ]] || [[ "$(<"$release_bin.build-id")" != "$build_id" ]]; then
	command -v go >/dev/null || { echo 'Go 1.26+ is required to build PrivateDrive’s rclone' >&2; exit 1; }
	export GOWORK=off GOTOOLCHAIN=local
	work="$(mktemp -d "$target_dir/.rclone-build.XXXXXX")"
	trap 'rm -rf "$work"' EXIT
	curl -fsSL --retry 2 -o "$work/source.tar.gz" "https://codeload.github.com/rclone/rclone/tar.gz/refs/tags/v$version"
	echo "$source_sha  $work/source.tar.gz" | shasum -a 256 -c - >/dev/null
	tar -xzf "$work/source.tar.gz" -C "$work"
	mv "$work/rclone-$version" "$work/rclone"
	(
		cd "$work/rclone"
		go mod download golang.org/x/net
		net="$(go list -m -f '{{.Dir}}' golang.org/x/net)"
		cp -R "$net" "$work/x-net"
		chmod -R u+w "$work/x-net"
		go mod edit -replace=golang.org/x/net=../x-net
	)
	patch -d "$work" -p1 -f < "$patch"
	(
		cd "$work/rclone"
		# The local x/net replacement can add transitive go.mod checksums.
		GOOS="$os" GOARCH="$arch" CGO_ENABLED=0 go build -mod=mod -trimpath -buildvcs=false \
			${tags[@]+"${tags[@]}"} -ldflags "-s -w -X github.com/rclone/rclone/fs.Version=v$version-privatedrive" \
			-o "$work/rclone-built$ext" .
	)
	publish "$work/rclone-built$ext" "$release_bin"
	printf '%s\n' "$build_id" > "$release_bin.build-id"
fi

if ! cmp -s "$release_bin" "$debug_bin"; then
	publish "$release_bin" "$debug_bin"
fi
echo "PrivateDrive rclone v$version: $release_bin"
