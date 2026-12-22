#!/bin/bash
# The whole suite (see suite.sh) with its scenarios side by side: in a
# fraction of the time. Those that change the drive list, or work in the
# same test drive, take turns.
#
# usage: suite-parallel.sh [how many at once, 6 unless told]
here="$(cd "$(dirname "$0")" && pwd)"
out="$(mktemp -d /tmp/pd-suite.XXXXXX)"
trap 'rm -rf "$out"' EXIT
one() { "$here/suite.sh" "$1" >"$out/$1" 2>&1; }
export -f one; export here out
# One lane for the drive list and the test drive, the rest as they come.
(for s in drives plain drive inside archives cancel mount; do one $s; done) &
printf '%s\n' containers nav stream denied memory media privacy tabs editing intake files columns search terminal newfile view look |
	xargs -P "${1:-6}" -I{} bash -c 'one {}'
wait
cat "$out"/* | grep -vE '^(---|[0-9]+ of [0-9]+ checks passed)$'
awk '/checks passed$/ {passed += $1; total += $3} END {print "---"; print passed " of " total " checks passed"; exit passed != total}' "$out"/*
