#!/bin/bash
# The Qt app's UI suite: navigation, views, appearance, file operations,
# drives and stopping a job, each in its own test copy (see run.sh), on a
# fixture made fresh in a temporary folder.
#
# Adding drives writes them to PrivateDrive's drive list (the Keychain) and
# removes them again; they're all named "QtSuite …".
#
# A drive closed mid-run ends its terminal; opened again, it gets new
# access, and its thumbnails and previews work as before.
# Drive scenarios need a test drive (never a real one: they write and
# delete in it): PD_QT_TEST_DRIVE=<drive id> and PD_QT_TEST_DRIVE_KEY_FILE=
# <a JSON file with its "password" and "salt">. Without them they're skipped.
#
# usage: suite.sh [scenario]   (nav, view, look, files, denied, newfile, tabs, columns, search, media, memory, editing,
#                               intake, drives, plain, privacy, containers, terminal, drive,
#                               stream,
#                               cancel, inside, archives, mount)
here="$(cd "$(dirname "$0")" && pwd)"
# This computer and a folder on a disk, as the app names them (Platform.h).
if [ "$(uname)" = Darwin ]; then
	THIS_COMPUTER="This Mac" DISK_FOLDER="/Volumes/External/Vault"
else
	THIS_COMPUTER="This Computer" DISK_FOLDER="/mnt/External/Vault"
fi
# The app keeps nothing on any disk (no memory disk either); what a test
# prints stays in memory (see run.sh). The fixture is a temporary folder.
base="$(mktemp -d "${TMPDIR:-/tmp}/pd-qt-suite.XXXXXX")"
T="$base/files"; E="$base/edge"
total=0; failed=0
trap '[ -d "$base" ] && chmod -R u+rwx "$base" && rm -rf "$base"' EXIT

run() {
	local name=$1 limit=$2 script=$3
	"$here/fixture.sh" "$base"
	[ -n "$PRE" ] && eval "$PRE"
	out=$(START="$T" "$here/run.sh" "$name" "$limit" "$script")
	local passes fails
	passes=$(grep -c "\[check\] PASS" <<<"$out"); fails=$(grep -c "\[check\] FAIL" <<<"$out")
	total=$((total + passes + fails)); failed=$((failed + fails))
	if grep -q "\[check\] finished" <<<"$out" && [ "$fails" = 0 ]; then
		echo "ok    $name ($passes checks)"
	else
		echo "FAIL  $name ($passes passed, $fails failed)"
		grep -E "FAIL|failed:|TIMED|no finish|^---" <<<"$out" | grep -v "finished:" | sed 's/^/        /' | tail -12
		failed=$((failed + 1))
	fi
}
want() { [ "${only:-all}" = all ] || [ "$only" = "$1" ]; }
only=$1

# An app bundle is one item on macOS (it isn't opened as a folder); anywhere
# else a folder named so is a folder.
if [ "$(uname)" = Darwin ]; then
	package="dblclick:Fake.app;expect:location=edge"
else
	package="dblclick:Fake.app;expect:location=Fake.app;action:Back;expect:location=edge"
fi
want nav && run nav 200 "expect:location=files;expect:protection~topProtection: Not encrypted;expect:count=9;expect:selected=;expect:nonote;dblclick:Folder A;expect:location=Folder A;expect:count=1;expect:selected=;action:Back;expect:location=files;expect:selected=Folder A;action:Forward;expect:location=Folder A;action:Enclosing Folder;expect:selected=Folder A;button:Show as a list, icons or columns;expect:view=icons;dblclick:Folder B;expect:note~This folder is empty;button:Back;expect:selected=Folder B;key:Ctrl+1;expect:view=list;key:Ctrl+2;expect:view=icons;action:as List;expect:view=list;select:Folder A;key:Ctrl+Down;expect:location=Folder A;key:Ctrl+Up;expect:location=files;go:$E/Deep/a/b;button:Enclosing folders;menu:edge;expect:location=edge;expect:selected=Deep;expect:count=13;dblclick:Link to folder;expect:has=inside.txt;action:Back;$package;dblclick:Locked;expect:state=Failed: You don't have permission;expect:note~You don't have permission;action:Back;expect:state=Ready;go:$T/gone;expect:note~no longer exists;action:Back;expect:location=edge;expect:nonote"

want view && run view 200 "button:View options;menu:Sort By>Size;expect:order=Folder A|Folder B|notes.txt|report.pdf|photo.png|forest.png|sunset.png|ocean.png|archive.zip;button:View options;menu:Sort By>Descending;expect:first=Folder B;button:View options;menu:Keep Folders on Top;expect:first=archive.zip;button:View options;menu:Keep Folders on Top;button:View options;menu:Sort By>Name;button:View options;menu:Sort By>Ascending;expect:order=Folder A|Folder B|archive.zip|forest.png|notes.txt|ocean.png|photo.png|report.pdf|sunset.png;key:Ctrl+Shift+.;expect:has=.hidden-test;button:View options;menu:Show Hidden Files;expect:lacks=.hidden-test;search:o;expect:count=7;expect:status~found;search:zzz;expect:count=0;expect:note~No matches;search:;expect:count=9;expect:nonote;key:Ctrl+I;expect:inspector=hidden;button:Inspector;expect:inspector=shown;select:notes.txt;expect:inspected~notes.txt;expect:inspected~Text;button:Picture;button:Details;select:Folder A|notes.txt;expect:inspected~2 items selected;action:Select All;expect:selected=Folder A|Folder B|archive.zip|forest.png|notes.txt|ocean.png|photo.png|report.pdf|sunset.png"

want look && run look 200 "expect:kinds=drawn;button:More;menu:Appearance>Light;expect:theme=light;button:More;menu:Appearance>Dark;expect:theme=dark;button:Settings;expect:settings~general:;expect:settings~Show Hidden Files;check:Show Hidden Files;expect:has=.hidden-test;check:Show Hidden Files;expect:lacks=.hidden-test;settings:appearance;sheetclick:Light;expect:theme=light;sheetclick:Dark;expect:theme=dark;sheetclick:System;settings:privacy;expect:settings~What's Encrypted;settingsclose;expect:nosettings;button:More;menu:About PrivateDrive;expect:settings~about:;expect:settings~A private file explorer;key:Ctrl+,;expect:settings~general:;settingsclose;expect:nosettings;button:Jobs;expect:popup~Jobs;button:Library;menu:Refresh Drives;expect:location=files"

want files && run files 300 "dropfiles:here:$T/notes.txt;expect:count=9;select:notes.txt;dropon:Folder A;expect:lacks=notes.txt;dblclick:Folder A;select:notes.txt;action:Cut;action:Back;action:Paste;expect:has=notes.txt;select:notes.txt;action:Copy;action:Paste;expect:has=notes (1).txt;expect:selected=notes.txt;select:notes (1).txt;dropon:Folder B;expect:lacks=notes (1).txt;expect:file=$T/Folder B/notes (1).txt;action:New Folder…;sheet:Made By Test;expect:has=Made By Test;select:Made By Test;key:Return;expect:renaming=Made By Test;inline:Renamed By Test;expect:has=Renamed By Test;expect:lacks=Made By Test;select:Renamed By Test;action:Cut;dblclick:Folder A;action:Paste;expect:has=Renamed By Test;action:Back;expect:lacks=Renamed By Test;rightclick:notes.txt;menu:Copy;rightclickground;menu:Paste;expect:has=notes (1).txt;rightclick:notes (1).txt;menu:Rename…;expect:renaming=notes (1);inlinecancel;expect:notrenaming;expect:has=notes (1).txt;dropfiles:row=Folder B:$T/notes.txt;expect:file=$T/Folder B/notes.txt;expect:file=$T/notes.txt;select:Folder B;action:Open;expect:has=notes.txt;expect:has=notes (1).txt;action:Back;select:notes.txt;key:Space;expect:preview=shown;button:Next;button:Close;expect:preview=hidden;button:This folder;menu:New Folder…;sheetcancel;expect:lacks=untitled folder"

# New Text File: an empty untitled.txt (numbered when taken), its name
# ready to type over, from the folder's menu, a file's menu or ⌘⌥N.
want newfile && run newfile 200 "button:This folder;menu:New Text File;expect:renaming=untitled;inline:todo.txt;expect:file=$T/todo.txt;expect:has=todo.txt;expect:selected=todo.txt;key:Ctrl+Alt+N;expect:renaming=untitled;inlinecancel;expect:file=$T/untitled.txt;rightclick:notes.txt;menu:New Text File;expect:renaming=untitled 2;inlinecancel;expect:file=$T/untitled 2.txt;expect:has=untitled 2.txt;dblclick:Folder B;key:Ctrl+3;button:This folder;menu:New Text File;expect:renaming=untitled;inline:in-b.txt;expect:file=$T/Folder B/in-b.txt;expect:selected=in-b.txt;expect:columns=Folder B;key:Ctrl+1"

# A folder macOS's privacy protection keeps PrivateDrive out of (here a
# sandbox refusing its contents, as macOS does Desktop or Documents until
# allowed): says so, with the way to Privacy & Security; the rest browses
# as before.
if want denied && [ "$(uname)" = Darwin ]; then
	guarded="$(cd "$base" && pwd -P)/files/Folder A/Guarded"
	PRE='mkdir -p "$guarded" && echo kept >"$guarded/kept.txt"' \
		SANDBOX_PROFILE="(version 1)(allow default)(deny file-read-data (subpath \"$guarded\") (with no-log))" \
		run denied 200 "dblclick:Folder A;expect:has=Guarded;dblclick:Guarded;expect:note~isn't allowed to open this folder;expect:note~Open Privacy & Security Settings;expect:noteclicks=yes;action:Back;expect:has=inside.txt;expect:nonote;expect:noteclicks=no;dblclick:Guarded;expect:note~Privacy & Security;go:$T/Folder B;expect:note~This folder is empty;expect:noteclicks=no"
fi

# Tabs: each its own place and history; the bar shows with two or more;
# ⌘T, ⌘W, ⌘⇧[ and ⌘⇧] and Open in New Tab.
want tabs && run tabs 200 "expect:tabs=(one tab);key:Ctrl+T;expect:tabs=files|*files;dblclick:Folder A;expect:tabs=files|*Folder A;key:Ctrl+Shift+[;expect:tabs=*files|Folder A;expect:location=files;key:Ctrl+Shift+];expect:location=Folder A;action:Back;rightclick:Folder B;menu:Open in New Tab;expect:tabs=files|files|*Folder B;expect:location=Folder B;key:Ctrl+W;expect:tabs=files|*files;key:Ctrl+W;expect:tabs=(one tab);expect:location=files"

# Columns: a folder clicked opens as the next column; a click in an earlier
# column goes back there; names are renamed in place here too.
want columns && run columns 200 "key:Ctrl+3;expect:view=columns;expect:columns=files;columnclick:0:Folder B;expect:location=Folder B;expect:columns=Folder B|Folder B;columnclick:0:notes.txt;expect:location=files;expect:selected=notes.txt;expect:columns=files;columnclick:0:Folder A;expect:columns=Folder A|Folder A;columnclick:0:Folder B;expect:columns=Folder B|Folder B;columnclick:0:sunset.png;expect:location=files;expect:selected=sunset.png;key:Return;expect:renaming=sunset;inlinecancel;go:$E;expect:columns=edge;key:Ctrl+1;expect:view=list"

# Search below the folder, and everywhere (here a stand-in home folder:
# the fixture): results come with where they are, open, and go when the
# search ends; renaming a result shows in the results.
want search && HOME="$base" run search 300 "button:Search;type:Search this folder=note;expect:has=notes.txt;expect:lacks=inside.txt;button:Where to search;menu:Inside This Folder;type:Search inside this folder=inside;wait:1500;expect:has=inside.txt;expect:where=inside.txt~files/Folder A;expect:status~1 found;expect:lacks=notes.txt;select:inside.txt;key:Return;inline:inside-renamed.txt;expect:file=$T/Folder A/inside-renamed.txt;wait:2000;expect:has=inside-renamed.txt;button:Where to search;menu:Everywhere;type:Search everywhere=paper;wait:2000;expect:where=paper.pdf~Home/docs;dblclick:paper.pdf;expect:preview=shown;button:Close;button:Search;expect:has=notes.txt;expect:lacks=paper.pdf;key:Ctrl+3;button:Search;button:Where to search;menu:Inside This Folder;type:Search inside this folder=folder;wait:1500;expect:has=Folder B;expect:lacks=deep.txt;dblclick:Folder A;expect:location=Folder A;expect:columns=Folder A|Folder A;key:Ctrl+1"

# Media opens inside the app, never in another one; films and PDFs show a
# thumbnail (a frame, the first page). Needs ffmpeg to make the test film.
want media && PRE='ffmpeg -loglevel error -f lavfi -i testsrc=duration=3:size=320x240:rate=10 -pix_fmt yuv420p "$T/Folder A/clip.mp4"' \
	run media 200 "dblclick:Folder A;wait:3000;expect:thumbnail=clip.mp4;dblclick:clip.mp4;wait:1800;expect:media=1;button:Close;wait:2500;expect:noplayer;dblclick:clip.mp4;wait:1800;expect:media=1;button:Close;action:Back;dblclick:forest.png;expect:preview=shown;expect:inspected~;button:Close;dblclick:notes.txt;expect:preview=shown;button:Next;button:Close;dblclick:report.pdf;expect:preview=shown;button:Close;expect:preview=hidden;dblclick:forest.png;expect:zoom~Fit;button:Zoom In;expect:zoom~%;button:Fit;expect:zoom~Fit;button:Close;go:$base/docs;wait:2000;expect:thumbnail=paper.pdf;dblclick:paper.pdf;expect:zoom~Fit;expect:zoom~pdf fit;button:Zoom In;expect:zoom~pdf custom;button:Zoom In;button:Zoom Out;button:Zoom Out;button:Zoom Out;expect:zoom~pdf custom;key:Ctrl+=;key:Ctrl+=;expect:zoom~pdf custom;key:Ctrl+0;expect:zoom~pdf fit;button:Close;expect:preview=hidden"

# What the app takes in memory stays within its budgets: a picture claiming
# enormous dimensions is refused, a 63-megapixel PNG is too large to show,
# the same picture as JPEG shows decoded smaller, many thumbnails stay
# within their share, and reads from a drive keep to their limits.
want memory && PRE='python3 "$here/pictures.py" "$T/Folder B"' \
	run memory 300 "dblclick:Folder B;dblclick:bomb.png;expect:preview=shown;expect:previewnote~Too large to show here (60000 × 60000;button:Close;dblclick:big.png;expect:previewnote~Too large to show here (9000 × 7000;button:Close;dblclick:big.jpg;expect:zoom~Fit;button:Close;expect:preview=hidden;expect:nopicture;button:View options;menu:as Icons;wait:3000;expect:thumbnail=small-01.png;expect:thumbnail=small-40.png;expect:budget=idle;expect:vaultreplies;expect:memory~Background service;expect:memory~Thumbnails;settings:about;sheetclick:Diagnostics;wait:500;expect:diagnostics=read;settingsclose"

# Text edits in Quick Preview and saves with Command-S: line endings kept,
# asking before overwriting a file changed meanwhile or leaving unsaved
# text; files too large or not UTF-8 show read only.
want editing && PRE='printf "one\r\ntwo\r\n" >"$T/Folder B/windows.txt"; printf "\377\376 latin\n" >"$T/Folder B/latin.txt"; head -c 34000000 /dev/zero | tr "\0" "a" >"$T/Folder B/huge.txt"' \
	run editing 300 "dblclick:notes.txt;expect:preview=shown;expect:editor~hello;expect:privacy~learnable fields 0;edittext:added line;key:Ctrl+S;expect:filetext=$T/notes.txt~added line;button:Close;expect:preview=hidden;dblclick:Folder B;dblclick:windows.txt;edittext:three;key:Ctrl+S;expect:filetext=$T/Folder B/windows.txt~CRLF;expect:filetext=$T/Folder B/windows.txt~three;button:Close;dblclick:latin.txt;expect:editor~(read only);button:Close;dblclick:huge.txt;expect:editor~(read only);button:Close;action:Back;dblclick:notes.txt;edittext: unsaved;button:Close;expect:sheet~Discard your changes;sheetcancel;expect:preview=shown;writefile:$T/notes.txt=changed elsewhere;wait:1200;key:Ctrl+S;expect:sheet~changed since you opened it;sheetclick:Replace;expect:filetext=$T/notes.txt~unsaved;button:Close;expect:preview=hidden;dblclick:notes.txt;edittext: dropped;go:$T/Folder A;expect:sheet~Discard;sheet;expect:location=Folder A"

# Paste and drop from other apps (the test's own pasteboard, never the
# person's clipboard): a web browser's image, link, text and page saved as
# files, never over one; files copied in the Finder; PrivateDrive's own copy
# until something newer is copied elsewhere; Chrome's promised images.
# Promised files (Photos, Mail) are macOS's.
promised=""
[ "$(uname)" = Darwin ] && promised=";pasteboard:promised=;dropapp:here;expect:status~Copy Image"
want intake && run intake 300 "pasteboard:text=hello from a browser;action:Paste;expect:status~Saved “Pasted text;expect:count=10;pasteboard:image=$T/forest.png|https://example.com/pics/cat.png;action:Paste;expect:has=cat.png;expect:filetext=$T/cat.png~PNG;action:Paste;expect:has=cat 2.png;pasteboard:link=https://example.com/page|Example: A Page;action:Paste;expect:has=Example - A Page.url;expect:filetext=$T/Example - A Page.url~URL=https://example.com/page;pasteboard:html=<b>bold</b>;action:Paste;expect:status~Saved “Pasted page;pasteboard:tiff=$T/forest.png;action:Paste;expect:status~Saved “Pasted image;pasteboard:text=https://example.com/only-an-address;action:Paste;expect:has=example.com.url;pasteboard:files=$T/Folder A/inside.txt;action:Paste;expect:has=inside.txt;expect:file=$T/Folder A/inside.txt;select:notes.txt;action:Copy;dblclick:Folder B;action:Paste;expect:has=notes.txt;action:Back;select:report.pdf;action:Copy;pasteboard:text=copied later elsewhere;dblclick:Folder B;action:Paste;expect:lacks=report.pdf;expect:status~Pasted text;action:Back;pasteboard:image=$T/forest.png|https://example.com/x/dropped.png;dropapp:here;expect:has=dropped.png;dropapp:row=Folder A;expect:file=$T/Folder A/dropped.png;pasteboard:link=https://example.com/a|Linked;dropapp:row=Folder B;expect:file=$T/Folder B/Linked.url$promised"

# Adding drives on this computer (test folders only): a passphrase vault opened,
# written, closed and removed; a generated key shown once; an existing vault
# added back; the sign-in steps of Google Drive (not started: that opens
# the browser).
P="correct horse battery staple violet orbit"
want drives && run drives 400 "button:Add a drive;expect:sheet~Files as they are;sheetclick:$THIS_COMPUTER;expect:disabled=Create vault;type:e.g. Photos=QtSuite Vault;type:$DISK_FOLDER=$base/vault;expect:enabled=Create vault;sheetclick:Passphrase;expect:disabled=Create vault;type:Generate one, or type your own=tiny;expect:sheet~Too weak;type:Generate one, or type your own=$P;type:The same passphrase=$P x;expect:sheet~Doesn’t match;type:The same passphrase=$P;expect:enabled=Create vault;sheetclick:Create vault;expect:nosheet;expect:sidebar=QtSuite Vault;expect:status~is ready;sidebar:QtSuite Vault;expect:sheet~Open “QtSuite Vault”;sheet:wrong;expect:sheet~doesn’t open this drive;sheet:$P;expect:nosheet;expect:location=QtSuite Vault;dropfiles:here:$T/notes.txt;expect:has=notes.txt;sidebarmenu:QtSuite Vault;menu:Close;expect:location=files;sidebarmenu:QtSuite Vault;menu:Remove…;sheet;expect:nosidebar=QtSuite Vault;button:Add a drive;sheetclick:$THIS_COMPUTER;type:e.g. Photos=QtSuite Again;type:$DISK_FOLDER=$base/vault;sheetclick:Existing vault;expect:disabled=Open vault;type:Paste from your password manager=$P;sheetclick:Open vault;expect:nosheet;expect:sidebar=QtSuite Again;sidebar:QtSuite Again;sheet:$P;expect:has=notes.txt;sidebarmenu:QtSuite Again;menu:Remove…;sheet;expect:nosidebar=QtSuite Again;button:Add a drive;sheetclick:$THIS_COMPUTER;type:e.g. Photos=QtSuite Key;type:$DISK_FOLDER=$base/vault-key;sheetclick:Create vault;expect:sheet~This key is shown once;sheet;expect:nosheet;expect:sidebar=QtSuite Key;sidebarmenu:QtSuite Key;menu:Remove…;sheet;expect:nosidebar=QtSuite Key;button:Add a drive;sheetclick:Google Drive;expect:sheet~Opens Google’s sign-in page;expect:enabled=Sign in with Google;?check:Sign in with your;check:Use your own Google Cloud app;expect:disabled=Sign in with Google;type:Client ID=id;type:Client secret=secret;expect:enabled=Sign in with Google;expect:disabled=Create vault;sheetclick:Back;expect:sheet~Files as they are;sheetcancel;expect:nosheet"

# Privacy: hidden from capture and accessibility apps from the start, each
# switch working both ways; windows covered while PrivateDrive isn't in front
# (a sheet opened meanwhile too); the in-window file picker.
# Leaving windows out of screenshots is macOS's and Windows'; Linux has no
# such setting (the screen belongs to the display server).
if [ "$(uname)" = Darwin ]; then
	capture_start="expect:privacy~capture hidden"
	capture_settings="expect:settings~Screen Capture;check:Hide from Screenshots;expect:privacy~capture shown;check:Hide from Screenshots;expect:privacy~capture hidden;"
else
	capture_start="expect:privacy~capture shown"
	capture_settings=""
fi
want privacy && run privacy 200 "$capture_start;expect:privacy~learnable fields 0;expect:privacy~accessibility hidden;expect:privacy~cover off;settings:privacy;${capture_settings}check:Hide from Accessibility Apps;expect:privacy~accessibility shown;expect:privacy~read \"9 items\";check:Hide from Accessibility Apps;expect:privacy~accessibility hidden;expect:privacy~read \"\";appstate:inactive;wait:400;expect:privacy~covered no;check:Hide When PrivateDrive;expect:privacy~cover on;expect:privacy~covered no;settingsclose;appstate:inactive;wait:400;expect:privacy~covered yes (panel showing);appstate:active;expect:privacy~covered no (panel none);appstate:inactive;appstate:active;wait:400;expect:privacy~covered no;button:Add a drive;appstate:inactive;wait:400;expect:privacy~covered yes;appstate:active;sheetclick:$THIS_COMPUTER;expect:privacy~learnable fields 0;sheetclick:Choose…;expect:sheet~Folder for the vault;sheet:$T/notes.txt;expect:sheet~not a folder;sheet:$T/Folder A;expect:sheet~Encrypted drive on $THIS_COMPUTER;expect:sheet~/files/Folder A];sheetclick:Choose…;expect:sheet~/files/Folder A];sheet:$T/Folder B/new vault;expect:sheet~/files/Folder B/new vault];sheetcancel;expect:nosheet"

# A drive that isn't encrypted (in development builds a folder here stands
# in for another computer): added without a key, connected with a click,
# said not encrypted, written to, disconnected and removed.
want plain && run plain 300 "?sidebarmenu:QtSuite Plain;?menu:Remove…;?sheet;button:Add a drive;sheetclick:Files as they are;expect:sheet~encrypts nothing;sheetclick:$THIS_COMPUTER;expect:sheet~not encrypted;type:e.g. Photos=QtSuite Plain;type:Empty for everything, or a folder=$T/Folder A;sheetclick:Add Drive;expect:nosheet;expect:sidebar=QtSuite Plain;sidebar:QtSuite Plain;expect:nosheet;expect:has=inside.txt;expect:protection~topProtection: Not encrypted;expect:protection~not encrypted;select:inside.txt;expect:protection~inspectorProtection: Not encrypted;expect:inspected~Folder A;pasteboard:text=into the plain drive;action:Paste;expect:status~Saved;expect:count=2;select:inside.txt;action:Copy;go:$T/Folder B;action:Paste;expect:nosheet;expect:has=inside.txt;sidebarmenu:QtSuite Plain;menu:Disconnect;sidebarmenu:QtSuite Plain;menu:Remove…;sheet;expect:nosidebar=QtSuite Plain"

# Containers: a VeraCrypt one made here (with VeraCrypt installed).
# The container is made by VeraCrypt when it's installed, else by
# PrivateDrive's own code (whose containers VeraCrypt opens: see
# crates/veracrypt/tests).
make_container=""
if command -v veracrypt >/dev/null; then
	make_container='veracrypt --text --create "$T/Folder B/suite.hc" --size=2M --volume-type=normal --encryption=AES --hash=SHA-512 --filesystem=FAT --password="correct horse battery staple violet" --pim=0 --keyfiles= --random-source=/dev/urandom --non-interactive >/dev/null'
elif { want containers || want inside; } && command -v cargo >/dev/null &&
	(cd "$here/../../.." && cargo build -q --release -p sd-veracrypt --example create); then
	vc_create="$(cd "$here/../../.." && pwd)/target/release/examples/create"
	make_container='echo "correct horse battery staple violet" | "'"$vc_create"'" "$T/Folder B/suite.hc" 2'
fi
if [ -n "$make_container" ]; then
	want containers && PRE="$make_container" \
		run containers 300 "dblclick:Folder B;dblclick:suite.hc;expect:sheet~Open encrypted container;sheet:wrong password here;expect:sheet~Wrong password;sheet:correct horse battery staple violet;expect:nosheet;expect:location=suite.hc;expect:sidebar=suite.hc;expect:note~This folder is empty;dropfiles:here:$T/notes.txt;expect:has=notes.txt;sidebarmenu:suite.hc;menu:Close Container;expect:nosidebar=suite.hc;expect:location=Folder B;rightclick:suite.hc;menu:Open as Encrypted Container…;sheetclick:Uses a PIM?;check:Open read only;sheet:correct horse battery staple violet;expect:status~read only;expect:has=notes.txt;sidebarmenu:suite.hc;menu:Close Container;expect:nosidebar=suite.hc"
else
	want containers && echo "skip  containers (neither veracrypt nor cargo to make one)"
fi

# The private terminal: sandboxed in a folder here; vim edits in place.
# The private terminal's sandbox is macOS's; elsewhere the app doesn't offer
# it (its menu item isn't there).
if [ "$(uname)" != Darwin ]; then
	want terminal && run terminal 60 "expect:nomenuitem=Private Terminal;expect:menuitem=Refresh;button:This folder;expect:menuitem=Refresh;expect:nomenuitem=Open in Private Terminal"
else
want terminal && run terminal 200 "button:This folder;menu:Open in Private Terminal;wait:2500;expect:terminal~Private terminal;expect:privacy~learnable fields 0;termtype:ls;expect:terminal~notes.txt;termtype:echo made-here > made.txt;expect:file=$T/made.txt;termtype:python3;expect:terminal~isn't available;termtype:touch $base/outside.txt || echo BLOCKED-\$((1+1));expect:terminal~BLOCKED-2;expect:nofile=$base/outside.txt;termtype:vim notes.txt;wait:1500;termkey:G;termkey:o;termkey:second line;termkey:Escape;termtype::wq;termtype:cat notes.txt;expect:terminal~second line;button:Close Terminal;expect:noterminal;key:Ctrl+Alt+T;wait:2500;expect:terminal~Private terminal;key:Ctrl+Alt+T;expect:noterminal"
fi

if [ -n "$PD_QT_TEST_DRIVE" ] && [ -f "$PD_QT_TEST_DRIVE_KEY_FILE" ]; then
	D=$PD_QT_TEST_DRIVE
	KEY=$(python3 -c "import json,sys; k=json.load(open(sys.argv[1])); print(k['password'] + ':' + k['salt'])" "$PD_QT_TEST_DRIVE_KEY_FILE")
	# The drive's own terminal (macOS's: see the terminal scenario).
	if [ "$(uname)" = Darwin ]; then
		drive_terminal='go:drive:'"$D"';button:This folder;menu:Open in Private Terminal;wait:6000;expect:terminal~vault;termtype:ls QtSuite;expect:terminal~renamed.txt;termtype:echo from-the-terminal > QtSuite/term.txt;wait:1500;dblclick:QtSuite;expect:has=term.txt;termtype:cat /etc/passwd;expect:terminal~No such file;termtype:vim QtSuite/term.txt;wait:2500;expect:terminal~from-the-terminal;termkey:G;termkey:o;termkey:vim on the drive;termkey:Escape;termtype::wq;termtype:cat QtSuite/term.txt;expect:terminal~vim on the drive;termtype:ls -a QtSuite | grep -c swp;expect:terminal~0;'
	else
		drive_terminal="go:drive:$D;dblclick:QtSuite;"
	fi
	want drive && run drive 400 "?sidebarmenu:QtSuite Stream;?menu:Remove…;?sheet;go:drive:$D;sheet:not-the-key;expect:sheet~doesn’t open this drive;sheet:$KEY;expect:nosheet;expect:protection~topProtection: Encrypted;expect:protection~Stored at;wait:4000;expect:thumbnail=clip.mp4;button:Search;button:Where to search;menu:Inside This Folder;type:Search inside this folder=clip;wait:3000;expect:where=clip.mp4~LocalTest;button:Search;expect:has=big.mp4;?select:QtSuite;?action:Delete…;?sheet;expect:lacks=QtSuite;action:New Folder…;sheet:QtSuite;expect:has=QtSuite;dblclick:QtSuite;expect:note~This folder is empty;action:New Folder…;sheet:Inner;dblclick:Inner;expect:note~This folder is empty;button:This folder;menu:New Text File;expect:renaming=untitled;inline:drive-note.txt;wait:1500;expect:has=drive-note.txt;expect:notrenaming;action:Back;expect:selected=Inner;dropfiles:here:$T/notes.txt|$T/forest.png;expect:has=notes.txt;expect:has=forest.png;expect:file=$T/notes.txt;select:notes.txt;key:Return;expect:renaming=notes;inline:renamed.txt;expect:has=renamed.txt;select:renamed.txt;key:Space;expect:preview=shown;button:Close;select:renamed.txt|forest.png;action:Copy;dblclick:Inner;action:Paste;expect:count=3;go:$T/Folder B;action:Paste;expect:sheet~out of the encrypted drive;sheetcancel;expect:lacks=renamed.txt;action:Paste;expect:sheet~stored decrypted;sheet;expect:has=renamed.txt;expect:protection~topProtection: Not encrypted;expect:file=$T/Folder B/forest.png;go:drive:$D/QtSuite;wait:2500;expect:thumbnail=forest.png;pasteboard:image=$T/forest.png|https://example.com/in-drive.png;action:Paste;expect:has=in-drive.png;action:Paste;expect:has=in-drive 2.png;pasteboard:text=secret note;dropapp:here;expect:status~Saved “Dropped text;pasteboard:files=$T/Folder A/inside.txt;action:Paste;expect:has=inside.txt;select:renamed.txt;key:Space;expect:editor~hello;edittext:edited in the drive;key:Ctrl+S;wait:1500;button:Close;key:Space;expect:editor~edited in the drive;button:Close;button:Add a drive;sheetclick:Files as they are;sheetclick:$THIS_COMPUTER;type:e.g. Photos=QtSuite Stream;type:Empty for everything, or a folder=$T/Folder A;sheetclick:Add Drive;expect:nosheet;go:drive:$D/QtSuite;select:renamed.txt;action:Copy;sidebar:QtSuite Stream;expect:location=QtSuite Stream;action:Paste;expect:sheet~out of the encrypted drive;expect:sheet~not encrypted;sheet;expect:has=renamed.txt;expect:filetext=$T/Folder A/renamed.txt~edited in the drive;select:inside.txt;action:Copy;go:drive:$D/QtSuite/Inner;action:Paste;expect:nosheet;expect:has=inside.txt;sidebarmenu:QtSuite Stream;menu:Disconnect;sidebarmenu:QtSuite Stream;menu:Remove…;sheet;expect:nosidebar=QtSuite Stream;${drive_terminal}key:Ctrl+T;expect:tabs=QtSuite|*QtSuite;key:Ctrl+Shift+[;sidebarmenu:LocalTest;menu:Close;expect:noterminal;expect:tabs=*files|files;expect:location=files;key:Ctrl+W;expect:tabs=(one tab);go:drive:$D;sheet:$KEY;expect:nosheet;dblclick:QtSuite;wait:2500;expect:thumbnail=forest.png;select:renamed.txt;key:Space;expect:editor~edited in the drive;button:Close;go:drive:$D;select:QtSuite;action:Delete…;expect:sheet~permanently;sheet;expect:lacks=QtSuite;expect:state=Ready"
	# Video streamed from the drive plays and seeks, also as slow as a far
	# network (every request to the drive 800 ms late).
	for latency in 0 800; do
		want stream && PRIVATEDRIVE_QT_TEST_LATENCY_MS=$latency run "stream-$latency" 200 "go:drive:$D;sheet:$KEY;expect:has=big.mp4;select:big.mp4;key:Space;expect:preview=shown;wait:6000;expect:media=3;seek:40;wait:5000;expect:media=42;key:Space;expect:media~paused;key:Space;expect:media~playing;key:Left;expect:media~playing;button:Close;select:clip.mp4;key:Space;wait:4000;expect:media=2;button:Close"
	done
	want cancel && PRE='head -c 419430400 /dev/zero >"$T/Folder B/big-test.bin"' run cancel 300 "go:drive:$D;sheet:$KEY;?select:QtSuiteCancel;?action:Delete…;?sheet;action:New Folder…;sheet:QtSuiteCancel;go:$T/Folder B;select:big-test.bin;action:Copy;go:drive:$D/QtSuiteCancel;!action:Paste;!wait:200;!button:Jobs;!expect:popup~Uploading;!button:Stop;wait:4000;expect:lacks=big-test.bin;expect:count=0;button:Jobs;expect:popup~Stopped;go:drive:$D;select:QtSuiteCancel;action:Delete…;sheet;expect:lacks=QtSuiteCancel"
	# A container kept in the drive, opened there: read only, a piece at a
	# time, and closed with its drive.
	PW="correct horse battery staple violet"
	if [ -n "$make_container" ]; then
		want inside && PRE="$make_container"'; ffmpeg -loglevel error -f lavfi -i testsrc=duration=3:size=320x240:rate=10 -pix_fmt yuv420p "$T/clip.mp4"' \
			run inside 400 "dblclick:Folder B;dblclick:suite.hc;expect:sheet~decrypted inside PrivateDrive;sheet:$PW;expect:nosheet;expect:location=suite.hc;dropfiles:here:$T/notes.txt|$T/clip.mp4;expect:has=notes.txt;expect:has=clip.mp4;wait:1000;sidebarmenu:suite.hc;menu:Close Container;expect:nosidebar=suite.hc;go:drive:$D;sheet:$KEY;expect:nosheet;?select:QtSuiteBox;?action:Delete…;?sheet;expect:lacks=QtSuiteBox;action:New Folder…;sheet:QtSuiteBox;dblclick:QtSuiteBox;expect:note~This folder is empty;dropfiles:here:$T/Folder B/suite.hc;expect:has=suite.hc;wait:1500;dblclick:suite.hc;expect:sheet~kept in a drive;expect:sheet~Read only;sheet:wrong password here;expect:sheet~Wrong password;sheet:$PW;expect:nosheet;expect:location=suite.hc;expect:status~read only;expect:sidebar=suite.hc;expect:has=notes.txt;expect:protection~LocalTest;select:notes.txt;key:Space;expect:editor~hello;button:Close;select:clip.mp4;key:Space;wait:2000;expect:media=1;button:Close;dropfiles:here:$T/forest.png;expect:status~is read only, as it's in a drive;expect:lacks=forest.png;select:notes.txt;action:Copy;go:$T/Folder A;action:Paste;expect:sheet~stored decrypted;sheet;expect:has=notes.txt;expect:filetext=$T/Folder A/notes.txt~hello;sidebar:suite.hc;expect:has=notes.txt;sidebarmenu:suite.hc;menu:Close Container;expect:nosidebar=suite.hc;expect:location=QtSuiteBox;rightclick:suite.hc;menu:Open as Encrypted Container…;sheet:$PW;expect:nosheet;expect:has=clip.mp4;sidebarmenu:LocalTest;menu:Close;expect:nosidebar=suite.hc;expect:location=files;go:drive:$D;sheet:$KEY;expect:nosheet;select:QtSuiteBox;action:Delete…;sheet;expect:lacks=QtSuiteBox"
	else
		want inside && echo "skip  inside (neither veracrypt nor cargo to make a container)"
	fi
	# A zip archive and a mailbox, browsed where they are: in a folder here,
	# in the drive, and one in the other.
	want archives && PRE='ffmpeg -loglevel error -f lavfi -i testsrc=duration=3:size=320x240:rate=10 -pix_fmt yuv420p "$T/clip.mp4" && python3 "$here/archives.py" "$T"' \
		run archives 400 "dblclick:Inbox.mbox;expect:location=Inbox.mbox;expect:count=2;expect:sidebar=Inbox.mbox;expect:protection~Not encrypted;dblclick:The menu — Zoë.eml;expect:message~The menu;expect:message~From Zoë <zoe@example.com>;expect:message~Have a look.;expect:message~Pictures from the internet aren’t loaded;button:Show “menu.pdf”;expect:zoom~pdf fit;button:Close;expect:message~The menu;button:Previous;expect:message~Only text here;button:Close;expect:preview=hidden;sidebarmenu:Inbox.mbox;menu:Close;expect:nosidebar=Inbox.mbox;expect:location=files;go:drive:$D;sheet:$KEY;expect:nosheet;?select:QtSuiteZip;?action:Delete…;?sheet;expect:lacks=QtSuiteZip;action:New Folder…;sheet:QtSuiteZip;dblclick:QtSuiteZip;expect:note~This folder is empty;dropfiles:here:$T/Takeout.zip;expect:has=Takeout.zip;wait:1500;select:Takeout.zip;key:Space;expect:location=Takeout.zip;expect:has=read me.txt;expect:has=Photos;expect:protection~topProtection: Encrypted;select:read me.txt;key:Space;expect:editor~inside the zip;button:Close;dropfiles:here:$T/notes.txt;expect:status~not changed in it;expect:lacks=notes.txt;dblclick:Photos;expect:has=forest.png;button:Show as a list, icons or columns;expect:view=icons;wait:2500;expect:thumbnail=forest.png;select:clip.mp4;key:Space;wait:2000;expect:media=1;button:Close;select:forest.png;action:Copy;go:$T/Folder A;action:Paste;expect:sheet~stored decrypted;sheet;expect:has=forest.png;sidebar:Takeout.zip;expect:has=Mail;dblclick:Mail;dblclick:All.mbox;expect:location=All.mbox;expect:count=2;expect:protection~topProtection: Encrypted;dblclick:The menu — Zoë.eml;expect:message~Have a look.;button:Copy “menu.pdf”;expect:status~menu.pdf;button:Close;go:$T/Folder B;action:Paste;expect:sheet~stored decrypted;sheet;expect:has=menu.pdf;expect:file=$T/Folder B/menu.pdf;sidebarmenu:LocalTest;menu:Close;expect:nosidebar=Takeout.zip;expect:nosidebar=All.mbox;go:drive:$D;sheet:$KEY;expect:nosheet;select:QtSuiteZip;action:Delete…;sheet;expect:lacks=QtSuiteZip"
	# (Several short waits: a drive's folder refreshing ends one.)
	far=$(printf 'wait:500;%.0s' $(seq 1 16))
	# The same in a far drive: opening shows how it's going, and stops when
	# it's cancelled; what can't be read says why.
	want archives && PRE='cp "$T/ocean.png" "$T/clip.mp4" && python3 "$here/archives.py" "$T"' PRIVATEDRIVE_TEST_LATENCY_MS=2500 \
		run archives-far 400 "go:drive:$D;sheet:$KEY;expect:nosheet;?select:QtSuiteFar;?action:Delete…;?sheet;expect:lacks=QtSuiteFar;action:New Folder…;sheet:QtSuiteFar;dblclick:QtSuiteFar;dropfiles:here:$T/Takeout.zip|$T/archive.zip;expect:has=Takeout.zip;expect:has=archive.zip;wait:1500;dblclick:Takeout.zip;wait:500;wait:500;expect:sheet~Opening “Takeout.zip”;sheetcancel;${far}expect:nosheet;expect:location=QtSuiteFar;dblclick:Takeout.zip;${far}${far}expect:location=Takeout.zip;expect:nosheet;expect:has=read me.txt;go:drive:$D/QtSuiteFar;expect:has=archive.zip;dblclick:archive.zip;${far}${far}expect:sheet~isn't a zip archive;sheet;expect:nosheet;go:drive:$D;select:QtSuiteFar;action:Delete…;sheet;expect:lacks=QtSuiteFar"
	# Mounted for other apps (a real mount, in ~/PrivateDrive: so only where
	# PD_QT_TEST_MOUNT=1 says the home folder is a test one, as in
	# linux-container.sh): its files read and written by the system, then
	# what was written found in the drive once it's unmounted.
	if [ "$(uname)" = Darwin ]; then
		mount_note="program in another account"
	else
		mount_note="Other accounts on this computer can’t reach it"
	fi
	if [ "${PD_QT_TEST_MOUNT:-}" = 1 ]; then
		M="$HOME/PrivateDrive/LocalTest"
		want mount && run mount 300 "sidebarmenu:LocalTest;menu:Mount for Other Apps…;expect:sheet~$mount_note;sheet:$KEY;expect:nosheet;wait:3000;expect:location=LocalTest;expect:has=big.mp4;expect:file=$M/clip.mp4;?select:mounted-note.txt;?action:Delete…;?sheet;dropfiles:here:$T/notes.txt;expect:has=notes.txt;expect:filetext=$M/notes.txt~hello;select:notes.txt;key:Return;inline:mounted-note.txt;expect:has=mounted-note.txt;sidebarmenu:LocalTest;menu:Unmount;wait:8000;expect:nofile=$M/clip.mp4;go:drive:$D;sheet:$KEY;expect:has=mounted-note.txt;select:mounted-note.txt;key:Space;expect:editor~hello;button:Close;action:Delete…;sheet;expect:lacks=mounted-note.txt"
	else
		want mount && echo "skip  mount (a real mount: only with PD_QT_TEST_MOUNT=1, in a test home folder)"
	fi
else
	want drive && echo "skip  drive (set PD_QT_TEST_DRIVE and PD_QT_TEST_DRIVE_KEY_FILE)"
fi

echo "---"; echo "$((total - failed)) of $total checks passed"
[ "$failed" = 0 ]
