# fatfs 0.3.6, patched for PrivateDrive

The published fatfs 0.3.6 (MIT, https://github.com/rafalh/rust-fatfs),
unchanged except:

- `Dir::create_dir` writes the `.` and `..` entries as plain short entries
  (`write_dot_entry`). 0.3.6 wrote a long-name entry before each, so macOS's
  `fsck_msdos` reported every new directory as "does not appear to be a
  subdirectory" and macOS's FAT12 driver listed it as a file.
- `TimeProvider` and `OemCpConverter` require `Sync`, so a `FileSystem`
  (which keeps `&'static` references to them) can be used behind a mutex
  from any thread. Its own implementations are stateless and already are.
- `File::extents` tells where a file's clusters are, so that its contents
  can be read from the device directly.
- `#![allow(deprecated)]` in lib.rs: its use of chrono's deprecated `Date`
  type warned on every build.

Used by sd-veracrypt for the FAT filesystems inside VeraCrypt volumes;
wired in with `[patch.crates-io]` in the workspace Cargo.toml.
