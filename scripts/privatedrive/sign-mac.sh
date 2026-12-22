#!/usr/bin/env bash
# Sign a release app and put it in a disk image; with a Developer ID, have
# Apple notarize it too, so other Macs open it without a warning.
#
#   scripts/privatedrive/sign-mac.sh <PrivateDrive.app> <image.dmg>
#
# The identity: PRIVATEDRIVE_RELEASE_IDENTITY (for copies given to others, a
# "Developer ID Application: …" one, or "-" for none), otherwise the
# development identity (for this Mac only).
# Notarizing needs an App Store Connect API key, in PRIVATEDRIVE_NOTARY_KEY
# (its .p8 file), PRIVATEDRIVE_NOTARY_KEY_ID and PRIVATEDRIVE_NOTARY_ISSUER.
set -euo pipefail
app="${1:?an app}"
dmg="${2:?a disk image to make}"
here="$(cd "$(dirname "$0")" && pwd)"
macos="$app/Contents/MacOS"

identity="${PRIVATEDRIVE_RELEASE_IDENTITY:-${PRIVATEDRIVE_CODESIGN_IDENTITY:-}}"
if [ -z "$identity" ] && [ -f "$here/.dev-signing" ]; then
	identity="$(tr -d '[:space:]' < "$here/.dev-signing")"
	echo "Note: signed with the development identity, for this Mac only (it names its certificate's owner)."
fi
identity="${identity:--}"
case "$identity" in
	# The hardened runtime loads only libraries of the app's own team, and an
	# unsigned app has none: with it, one wouldn't open.
	-) options=(--timestamp=none) ;;
	# Apple notarizes only what has the hardened runtime and its own time stamp.
	"Developer ID"*) options=(--timestamp --options runtime) ;;
	*) options=(--timestamp=none --options runtime) ;;
esac
sign() { codesign --force "${options[@]}" --sign "$identity" "$@" 2>&1 | { grep -v 'replacing existing signature' || true; }; }

# Inside out: libraries and plugins, frameworks, helpers, then the app.
find "$app/Contents/Frameworks" "$app/Contents/PlugIns" -type f \( -name "*.dylib" -o -perm -u+x \) ! -path "*.framework/*" -print0 2>/dev/null |
	while IFS= read -r -d '' file; do sign "$file"; done
for framework in "$app"/Contents/Frameworks/*.framework; do sign "$framework"; done
for tool in "$app"/Contents/Helpers/toolbox/*; do sign --identifier "com.privatedrive.tool.$(basename "$tool")" "$tool"; done
sign --identifier com.privatedrive.daemon "$macos/sd-daemon"
for program in rclone sd-containers sd-private-terminal; do
	sign --identifier "com.privatedrive.$program" "$macos/$program"
done
sign --identifier com.privatedrive.sd-vault-shell --entitlements "$here/vault-shell.entitlements" "$macos/sd-vault-shell"
sign --identifier com.privatedrive.qt "$app"
codesign --verify --deep --strict "$app"

# It loads: started with no way to draw, the app gets as far as Qt saying so
# (and no further: it starts nothing and reads nothing).
said="$(QT_QPA_PLATFORM=none-such "$macos/privatedrive-qt" 2>&1 || true)"
if grep -q 'Library not loaded' <<<"$said"; then
	echo "Not released: the app doesn't open:" >&2
	head -3 <<<"$said" >&2
	exit 1
fi

# Nothing in a copy for others names whoever built it: their home folder, or
# the owner of a development certificate (from an earlier signature: signed
# again, a file can keep bytes of it).
if [ -n "${PRIVATEDRIVE_RELEASE_IDENTITY:-}" ]; then
	owners="$(security find-identity -v -p codesigning | sed -nE 's/.*"Apple Development: (.*)"$/\1/p')"
	# A GitHub runner's home folder names nobody, and tools others built
	# there hold it.
	home="$HOME"
	[ "$home" = /Users/runner ] && home=""
	names="$(printf '%s\n' "$home" "$(sed -E 's/ \([A-Z0-9]+\)$//' <<<"$owners")" \
		"$(sed -E 's/.*\(([A-Z0-9]+)\)$/\1/' <<<"$owners")" | grep -vx -e 'Created via API' -e '' || true)"
	if [ -n "$names" ] && found="$(LC_ALL=C grep -rlaF "$names" "$app")"; then
		echo "Not released: these name whoever built them:" >&2
		echo "$found" >&2
		exit 1
	fi
fi

echo "== Disk image"
staging="$(mktemp -d)"
trap 'rm -rf "$staging"' EXIT
cp -R "$app" "$staging/"
ln -s /Applications "$staging/Applications"
rm -f "$dmg"
hdiutil create -volname PrivateDrive -srcfolder "$staging" -ov -format UDZO "$dmg" >/dev/null
if [[ "$identity" == "Developer ID"* ]]; then
	codesign --force --timestamp --sign "$identity" "$dmg"
	if [ -n "${PRIVATEDRIVE_NOTARY_KEY:-}" ]; then
		echo "== Notarize"
		xcrun notarytool submit "$dmg" --wait --key "$PRIVATEDRIVE_NOTARY_KEY" \
			--key-id "$PRIVATEDRIVE_NOTARY_KEY_ID" --issuer "$PRIVATEDRIVE_NOTARY_ISSUER"
		xcrun stapler staple "$dmg"
		spctl --assess --type open --context context:primary-signature --verbose "$dmg"
	else
		echo "Not notarized (no PRIVATEDRIVE_NOTARY_KEY): other Macs will warn about it."
	fi
fi
echo "Built $app"
echo "      $dmg"
