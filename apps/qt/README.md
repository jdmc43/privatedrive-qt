# PrivateDrive (Qt)

The app, in Qt Widgets. It starts its service (`service/`, Go), hands it a
fresh secret over standard input and keeps that pipe open, so the service
stops with the app; every request checks the socket is served by that
service.

The service keeps nothing on any disk (`sd-daemon --memory-session`): no data
directory and no memory disk. Its jobs, settings and drives' state are in
memory; its sockets, the only things it creates, are in a private folder the
app makes in the user's temporary folder and removes on quitting. The private
terminal writes nothing when it opens either, so what needs a temporary file
(here-documents, a sort too large for memory) fails there. Only Mount for
Other Apps makes a memory disk, for that mount's cache, while it's mounted.

What the app holds beyond the files shown is bounded (see `Memory`): reads
and decodes share a 128 MiB budget, thumbnails keep 24 MiB, a picture too
large to decode within the budget says so, and reads from a drive keep to
their limits. The status bar's memory counts every process PrivateDrive
runs. Settings › About › Diagnostics shows the background service's recent
warnings and errors, which it keeps in memory instead of a log file.

Tabs, a column view and in-place renaming work as in Finder. Search looks in
the folder shown, inside it (its subfolders too), or everywhere (the home
folder and every open drive and container) by walking the folders as it
goes: nothing is indexed or saved, and results are kept only while the
search is open, up to 2,000 of them. It doesn't follow links or go into apps,
packages or other apps' data folders, so macOS asks no questions. Pictures,
videos (a frame at one second) and PDFs (the first page) get thumbnails,
drives' too, made in memory.

The private terminal has vim (and nano on drives) for editing in place. On a
drive, vim is built here as WebAssembly (`scripts/privatedrive/build-wasm-vim.sh`)
and keeps no history, swap files or backups; like rvim, it runs no shell
commands. Right-click › New Text File makes an empty `untitled.txt` (numbered
if taken), its name ready to type over.

## Build

Qt 6.11 from the official builds (installed with `aqtinstall` into `~/Qt`).
The sidecar build also needs Go 1.26+ to build the bundled rclone with
PrivateDrive's no-spool WebDAV patch:

```sh
scripts/privatedrive/dev-sidecars.sh   # the daemon (signed), sd-private-terminal, the toolbox
cmake -S apps/qt -B target/qt -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH=$HOME/Qt/6.11.3/macos
cmake --build target/qt
target/qt/privatedrive-qt.app/Contents/MacOS/privatedrive-qt
```

Debug builds find the sidecars in this repository's `target/` folder.
On macOS, `scripts/privatedrive/build-qt-release.sh` creates a self-contained
app and disk image. Pass a new output directory to leave an existing release
undisturbed.

In Debug builds, `PRIVATEDRIVE_QT_START=<folder>` opens a folder other than
home and `PRIVATEDRIVE_QT_INSTANCE=<name>` runs a separate copy (the tests
use `test`); `PRIVATEDRIVE_DAEMON=<path>` runs another daemon build.

## Test

`apps/qt/tests/suite.sh` runs the UI scenarios (navigation, views,
appearance, file operations, media, adding drives, containers, the private
terminal, a drive, stopping a job) in test copies of the app drawn
offscreen, on a fixture made fresh in a temporary folder. The script
language is described in `src/DevScript.cpp` (Debug builds only).

The drive scenarios need a test drive, never a real one:
`PD_QT_TEST_DRIVE=<id> PD_QT_TEST_DRIVE_KEY_FILE=<keys.json> apps/qt/tests/suite.sh`.

## Third party

- Qt 6, under the GNU LGPL v3, linked dynamically.
- libvterm 0.3.3 (MIT), in `third_party/libvterm`.
- Icons from `apps/native/crates/theme/assets/icons` and `packages/assets`.
- The EFF large wordlist (CC BY 3.0 US), taken at build time from
  `packages/interface/src/components/Drives/effWordlist.ts`.
