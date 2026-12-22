#!/bin/bash
# A packaged PrivateDrive on a clean system, in a throwaway container only:
# every library it and its plugins need is there, it starts, runs its
# service, and quits on SIGTERM leaving no process or folder.
#
#   dbus-run-session -- apps/qt/tests/smoke-linux.sh <program> [its folder]
#
# <its folder>: where its plugins are, when they're its own.
set -u
program="${1:?the program}"
folder="${2:-}"
failed=0
fail() { echo "FAIL  $*"; failed=1; }
w="$(mktemp -d /tmp/pd-smoke.XXXXXX)"
export XDG_DATA_HOME="$w/data" XDG_RUNTIME_DIR="$w/run" HOME="$w/home"
mkdir -m 0700 "$w/data" "$w/run" "$w/home"
head -c 16 /dev/urandom | base64 | tr -d '\n' | gnome-keyring-daemon --unlock --components=secrets >/dev/null 2>&1
if [ -n "$folder" ]; then
	missing="$(find "$folder" -type f \( -name '*.so*' -o -name privatedrive -o -name sd-containers \) -exec ldd {} \; 2>/dev/null | grep 'not found' | sort -u)"
	[ -z "$missing" ] || fail "libraries missing: $missing"
	for plugin in platforms/libqxcb.so platforms/libqwayland.so imageformats/libqwebp.so multimedia/libffmpegmediaplugin.so; do
		[ -f "$folder/plugins/$plugin" ] || fail "no $plugin"
	done
fi
running() {
	for p in /proc/[0-9]*; do
		case "$(readlink "$p/exe" 2>/dev/null)" in
		*/privatedrive | */sd-daemon | */sd-containers | */rclone) basename "$(readlink "$p/exe")" ;;
		esac
	done | sort | tr '\n' ' '
}
QT_QPA_PLATFORM=offscreen "$program" >"$w/out" 2>&1 &
app=$!
for _ in $(seq 1 40); do
	[[ "$(running)" == *sd-containers*sd-daemon* ]] && break
	sleep 0.5
done
echo "running: $(running)"
[[ "$(running)" == *privatedrive*sd-containers*sd-daemon* ]] || fail "not all of it started"
kill -TERM "$(for p in /proc/[0-9]*; do case "$(readlink "$p/exe" 2>/dev/null)" in */privatedrive) basename "$p" ;; esac; done | head -1)"
wait "$app"
status=$?
[ "$status" = 0 ] || fail "it ended with status $status"
sleep 1
[ -z "$(running)" ] || fail "still running: $(running)"
left="$(ls -d /tmp/pd-* 2>/dev/null | grep -v "^$w$")"
[ -z "$left" ] || fail "folders left: $left"
[ -z "$(find "$w/home" -type f)" ] || fail "files left in the home folder: $(find "$w/home" -type f)"
[ -s "$w/out" ] && head -5 "$w/out"
rm -rf "$w"
[ "$failed" = 0 ] && echo "ok    it starts, runs and quits"
exit "$failed"
