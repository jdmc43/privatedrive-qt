#!/usr/bin/env bash
# Sign development builds with one stable identity, so macOS treats every
# rebuild as the same program: the Keychain lets it read the drive list it
# wrote instead of prompting (and failing) after each build, and access
# granted to the app (Files and Folders: Desktop, Documents, Downloads)
# holds across rebuilds instead of going with each build's ad-hoc signature.
#
#   scripts/privatedrive/dev-sign.sh <binary or .app>...
#
# The identity is the SHA-1 of a code-signing certificate in your keychain
# (security find-identity -v -p codesigning), from $PRIVATEDRIVE_CODESIGN_IDENTITY
# or the untracked file scripts/privatedrive/.dev-signing. Without one this
# does nothing. Machine-local: never commit an identity.
set -euo pipefail

[ "$(uname)" = Darwin ] || exit 0
here="$(cd "$(dirname "$0")" && pwd)"
identity="${PRIVATEDRIVE_CODESIGN_IDENTITY:-}"
if [ -z "$identity" ] && [ -f "$here/.dev-signing" ]; then
	identity="$(tr -d '[:space:]' < "$here/.dev-signing")"
fi
[ -n "$identity" ] || exit 0

for binary in "$@"; do
	# An app bundle: signed whole, as its bundle identifier (the release
	# build's, com.privatedrive.qt, so both are one app to macOS).
	if [ -d "$binary" ] && [ "${binary%.app}" != "$binary" ]; then
		id="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$binary/Contents/Info.plist")"
		codesign --force --sign "$identity" --identifier "$id" "$binary" 2>/dev/null
		continue
	fi
	[ -f "$binary" ] || continue
	name="$(basename "$binary")"
	# One identifier per program, whatever cargo named the build.
	case "$name" in
		sd-daemon*) id=com.privatedrive.daemon ;;
		sd-cli*) id=com.privatedrive.cli ;;
		*) id="com.privatedrive.$name" ;;
	esac
	codesign --force --sign "$identity" --identifier "$id" "$binary" 2>/dev/null
done
