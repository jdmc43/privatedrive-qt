# PrivateDrive service (Go)

The background service the Qt app starts (`sd-daemon --memory-session
<folder> --rpc-secret-stdin`): folders and files, jobs, drives and encrypted
containers, on a private socket only the app reaches. It keeps nothing on any
disk; its state is in memory and goes with it.

- `rpc.go`: the socket (the app alone: its process, its secret), requests,
  events.
- `files.go`, `watch*.go`, `platform_*.go`: folders listed and watched, file
  operations, the Trash.
- `jobs.go`: copies, transfers and deletes as jobs with progress.
- `drives.go`, `rclone.go`, `confine.go`, `keychain_*.go`: drives through the
  bundled rclone (sandboxed on macOS), their definitions in the Keychain.
- `vault.go`, `transfer.go`: an opened drive's files (WebDAV on its socket),
  copies and moves with drives.
- `containers.go`: VeraCrypt and LUKS through `sd-containers`
  (`crates/containers-helper`, PrivateDrive's Rust code), over pipes.

Build: `go build -trimpath -o ../target/debug/sd-daemon-go .` (Go 1.26), then
`scripts/privatedrive/dev-sign.sh` it. A Debug build of the Qt app uses it with
`PRIVATEDRIVE_DAEMON=<path>`; `apps/qt/tests/suite.sh` runs the app's checks.
