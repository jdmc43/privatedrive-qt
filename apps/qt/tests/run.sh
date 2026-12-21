#!/bin/bash
# Run one scripted test of the Qt app (a Debug build): its own daemon, which
# keeps nothing on any disk, drawn offscreen unless SHOW=1. What it prints
# is kept in this script's memory, never in a file. Stops only the process it
# started. DAEMON_TRACE=1 adds the daemon's own output. SANDBOX_PROFILE runs
# it (and its daemon) under that sandbox profile, to refuse what macOS's
# privacy protection would.
# usage: run.sh <name> <timeout-seconds> '<script>'   (see src/DevScript.cpp)
name=$1; limit=$2; script=$3
repo="$(cd "$(dirname "$0")/../../.." && pwd)"
app="$repo/target/qt/privatedrive-qt.app/Contents/MacOS/privatedrive-qt"
[ "$(uname)" = Darwin ] || app="$repo/target/qt/privatedrive-qt"
app="${PD_QT_APP:-$app}" # another build of it, to compare
# Never the person's own folders: without START, an empty folder of its own.
made_start=""
if [ -z "$START" ]; then
	START="$(mktemp -d "${TMPDIR:-/tmp}/pd-qt-run.XXXXXX")"
	made_start=1
fi
# Its temporary folder (where the app makes its sockets' folder) is one of
# its own, removed here: a copy ended at the time limit can't clean up.
# Under /tmp, as socket paths are short.
scratch="$(mktemp -d /tmp/pd-r.XXXXXX)"
trap 'rm -rf "$scratch"; [ -n "$made_start" ] && rm -rf "$START"' EXIT
platform=offscreen; [ -n "$SHOW" ] && platform=""
# Its own pasteboard, never the person's clipboard (see Intake). An alarm
# ends the app at the time limit; its daemon goes with it.
out=$(env ${platform:+QT_QPA_PLATFORM=$platform} TMPDIR="$scratch" PRIVATEDRIVE_QT_INSTANCE=test PRIVATEDRIVE_QT_TRACE=1 \
	${DAEMON_TRACE:+PRIVATEDRIVE_QT_TRACE_DAEMON=1} \
	PRIVATEDRIVE_QT_TEST_PASTEBOARD="pd-qt-test-$$" MallocLargeCache=0 \
	PRIVATEDRIVE_QT_START="$START" PRIVATEDRIVE_QT_SCRIPT="$script" \
	perl -e 'alarm shift; exec @ARGV' "$limit" ${SANDBOX_PROFILE:+/usr/bin/sandbox-exec -p "$SANDBOX_PROFILE"} "$app" 2>&1)
status=$?
[ "$status" = 142 ] && echo "TIMED OUT after ${limit}s"
grep -E "^\[check\]|failed:|Fatal|ASSERT" <<<"$out" | sed "s#$HOME#~#g"
grep -q "\[check\] finished" <<<"$out" || { echo "--- no finish line; last lines:"; tail -${TRACE_LINES:-5} <<<"$out" | sed "s#$HOME#~#g"; }
exit 0
