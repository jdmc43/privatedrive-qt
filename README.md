# PrivateDrive

A file manager for your computer and your encrypted drives that keeps what it
learns about your files to itself.

- **Nothing about your files on disk.** Listings, previews, thumbnails,
  settings and keys stay in memory and go when PrivateDrive quits. It makes no
  data folder, no cache and no log file, only private sockets. (macOS itself
  keeps a small window-state file and compiled drawing code for the app, as it
  does for every app.)
- **Encrypted drives.** A drive is a folder on a disk, a server (SFTP, SSH,
  WebDAV, S3) or a cloud drive (Google Drive, Dropbox) holding an
  [rclone crypt](https://rclone.org/crypt/) vault: encrypted on your computer
  before anything is stored. Its key or passphrase is never stored.
  Opened, a drive is readable in PrivateDrive alone; Mount for Other Apps
  shows it to every program, after a warning.
- **Encrypted containers.** VeraCrypt volumes and LUKS volumes (files, disks
  and partitions), decrypted inside PrivateDrive: nothing is mounted. One
  kept in a drive opens there too, read only: only the parts needed are
  fetched, never the whole container.
- **Zip archives and mailboxes, browsed in place.** A zip in a drive opens as a
  folder, and a mailbox (mbox, as Google Takeout, Thunderbird and Apple Mail
  make) as its messages: only what you look at is fetched and unpacked, in
  memory. Pictures a message links to on the internet are never loaded.
- **No telemetry, no accounts, no AI.** PrivateDrive talks to the network only
  for the storage you add.
- **Kept from other apps.** Apps with accessibility access can't read its
  windows, and on macOS they're left out of screenshots and screen sharing.

See [PRIVACY.md](PRIVACY.md).

## Download

From [Releases](https://github.com/jdmc43/privatedrive-qt/releases). This is a
beta: keep another copy of anything you put in it.

**Fedora (x86_64).** Take the package for your version, then:

```sh
sudo dnf install qt6-qtbase qt6-qtsvg qt6-qtimageformats qt6-qtmultimedia qt6-qtpdf
tar -xzf privatedrive-*.tar.gz
privatedrive/privatedrive
```

**Debian (x86_64).** Debian 12 or later, Ubuntu 24.04 or later:

```sh
sudo apt install ./privatedrive_*_amd64.deb
privatedrive
```

**Portable, for any recent Linux (x86_64).** One file, nothing to install
(glibc 2.36 or later: Debian 12, Ubuntu 24.04, Fedora 37 and newer):

```sh
chmod +x PrivateDrive-*-x86_64.AppImage
./PrivateDrive-*-x86_64.AppImage
```

**macOS.** Apple Silicon, macOS 14 or later: open the disk image and drag
PrivateDrive to Applications.

## How it's made

| Part | What it is |
| --- | --- |
| `apps/qt` | The app: Qt Widgets (C++). |
| `service` | Its background service (Go): files, jobs, drives, containers, on a socket only the app reaches. |
| `crates/containers-helper` | `sd-containers` (Rust): VeraCrypt and LUKS opened and served for the service. |
| `crates/archives` | Zip archives and mailboxes as read-only folders, for `sd-containers`. |
| `crates/veracrypt`, `luks`, `diskfs`, `disks` | VeraCrypt and LUKS volumes, the filesystems inside them, and disks: in process, nothing mounted. |
| `crates/private-terminal`, `vault-shell`, `vault-client` | The private terminal (macOS): a sandboxed shell for a folder, and a WebAssembly shell (bash, vim, coreutils) for a drive. |
| `scripts/privatedrive` | Builds: rclone (patched: no temporary files, keys on pipes), the terminal's tools, signing, the release. |

Drives are served by [rclone](https://rclone.org), bundled and patched
(`scripts/privatedrive/rclone-privatedrive.patch`), run in a sandbox on macOS.

## Building (macOS)

Needs Xcode's command line tools, Rust (`rust-toolchain.toml`), Go 1.26 and
Qt 6.9 or later.

```sh
scripts/privatedrive/dev-sidecars.sh          # the service, helpers, rclone, tools
cmake -S apps/qt -B target/qt -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH=$HOME/Qt/6.11.3/macos
cmake --build target/qt
open target/qt/privatedrive-qt.app
apps/qt/tests/suite.sh                         # the app's checks
scripts/privatedrive/build-qt-release.sh       # a signed app and disk image
```

## Building (Fedora)

Needs Rust (`rust-toolchain.toml`), Go 1.26 and Fedora's Qt:

```sh
sudo dnf install gcc-c++ cmake ninja-build patch perl-Digest-SHA \
  qt6-qtbase-devel qt6-qtsvg-devel qt6-qtimageformats qt6-qtmultimedia-devel qt6-qtpdf-devel
scripts/privatedrive/build-linux.sh fedora     # dist/privatedrive and a tarball of it
dist/privatedrive/privatedrive
```

`scripts/privatedrive/build-linux-bundle.sh` makes the Debian package and the
AppImage, with a Qt of their own (build on Debian 12).

Drives' settings go in your keyring (GNOME Keyring or KWallet). Mounting a
drive for other apps needs `fuse3`. The private terminal is macOS's for now.
The app's checks run in a throwaway container (they add a test drive to its
keyring): `apps/qt/tests/linux-container.sh`, as in
`.github/workflows/build.yml`.

## License

Apache License 2.0 (see [LICENSE](LICENSE) and [NOTICE](NOTICE)).
PrivateDrive began as a fork of [Spacedrive](https://github.com/spacedriveapp/spacedrive);
its file-kind icons come from there.
