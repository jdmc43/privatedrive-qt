#!/bin/bash
# The Qt suite on Linux, in a throwaway container only: it starts a D-Bus
# session and a keyring of its own, and adds a test drive to that keyring,
# made fresh in a temporary folder with a random key that is never shown.
# Run it as an ordinary user (the suite checks folders it may not open).
#
#   apps/qt/tests/linux-container.sh [scenario]
#
# Needs dbus-daemon, gnome-keyring, secret-tool (libsecret), ffmpeg,
# python3 and perl, and target/debug/{sd-daemon,sd-containers,rclone} and
# target/qt/privatedrive-qt built (scripts/privatedrive/build-linux.sh
# builds the release ones; see .github/workflows/build.yml).
set -euo pipefail
if [ ! -e /.dockerenv ] && [ ! -e /run/.containerenv ]; then
	echo "Run this only in a throwaway container: it adds a test drive to the keyring." >&2
	exit 1
fi
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
if [ -z "${PD_IN_TEST_SESSION:-}" ]; then
	export PD_IN_TEST_SESSION=1
	exec dbus-run-session -- "$0" "$@"
fi

work="$(mktemp -d /tmp/pd-drive.XXXXXX)"
export XDG_RUNTIME_DIR="$work/runtime"
mkdir -m 0700 "$XDG_RUNTIME_DIR"
trap 'rm -rf "$work"' EXIT
# A keyring of this run's own (in its folder, removed after), unlocked with
# a password nobody needs again.
export XDG_DATA_HOME="$work/data"
mkdir -p "$XDG_DATA_HOME"
head -c 24 /dev/urandom | base64 | tr -d '\n' | gnome-keyring-daemon --unlock --components=secrets >/dev/null

# The test drive: a folder encrypted by rclone as PrivateDrive's vaults are,
# holding the videos the stream scenarios play.
rclone="$repo/target/debug/rclone"
storage="$work/storage"
media="$work/media"
mkdir -p "$storage" "$media"
key() { head -c 24 /dev/urandom | base64 | tr -d '/+=\n'; }
password="$(key)"
salt="$(key)"
PD_P="$password" PD_S="$salt" python3 -c 'import json, os, sys
json.dump({"password": os.environ["PD_P"], "salt": os.environ["PD_S"]}, open(sys.argv[1], "w"))' "$work/keys"
ffmpeg -loglevel error -f lavfi -i testsrc=duration=50:size=640x360:rate=25 -pix_fmt yuv420p -b:v 2M "$media/big.mp4"
ffmpeg -loglevel error -f lavfi -i testsrc=duration=3:size=320x240:rate=10 -pix_fmt yuv420p "$media/clip.mp4"
: >"$media/.privatedrive-vault"
RCLONE_CONFIG_PDTEST_TYPE=crypt RCLONE_CONFIG_PDTEST_REMOTE="$storage" \
	RCLONE_CONFIG_PDTEST_PASSWORD="$(printf %s "$password" | "$rclone" --config /dev/null obscure -)" \
	RCLONE_CONFIG_PDTEST_PASSWORD2="$(printf %s "$salt" | "$rclone" --config /dev/null obscure -)" \
	"$rclone" --config /dev/null copy "$media" PDTEST:
rm -rf "$media"

# Into PrivateDrive's drive list, as the app adds a drive on this computer
# (named as the suite expects).
id="$(python3 -c 'import uuid; print(uuid.uuid4())')"
list() { secret-tool lookup service PrivateDrive username drives-v2 2>/dev/null || true; }
store() { secret-tool store --label="Password for 'drives-v2' on 'PrivateDrive'" service PrivateDrive username drives-v2; }
list | PD_ID="$id" PD_STORAGE="$storage" python3 -c 'import json, os, sys
text = sys.stdin.read().strip()
drives = json.loads(text) if text else []
drives.append({"id": os.environ["PD_ID"], "name": "LocalTest",
	"storage": {"backend": "local", "options": {}, "path": os.environ["PD_STORAGE"]}})
sys.stdout.write(json.dumps(drives))' | store

# Mounting for other apps is tested where FUSE is there (a container run
# with --device /dev/fuse --cap-add SYS_ADMIN); the home folder is the
# container's.
[ -w /dev/fuse ] && command -v fusermount3 >/dev/null && export PD_QT_TEST_MOUNT=1

status=0
PD_QT_TEST_DRIVE="$id" PD_QT_TEST_DRIVE_KEY_FILE="$work/keys" "$here/suite.sh" "$@" || status=$?

# The test drive out of the list again.
list | PD_ID="$id" python3 -c 'import json, os, sys
drives = [d for d in json.loads(sys.stdin.read() or "[]") if d.get("id") != os.environ["PD_ID"]]
sys.stdout.write(json.dumps(drives))' | store
exit "$status"
