package main

// # What rclone may do
//
// rclone holds an opened drive's keys and sees its files decrypted, so it
// runs with as little as it needs:
//
//   - Its environment is chosen, not inherited: rclone reads settings from
//     RCLONE_* variables and Go reads certificates from SSL_CERT_FILE, and
//     anything that set those could change what it does with a drive.
//   - On macOS, a sandbox: no listening on the network, writes only where
//     its drive needs, no other program run, nothing in the home folder
//     read but what its drive names, and a drive on this Mac reaches no
//     network. Denials aren't logged. A drive over SSH runs the system's
//     ssh with the person's SSH configuration, so it may read the home
//     folder and run what that runs.
//
// Mounting for other apps runs the system's NFS mount, so it runs with the
// chosen environment only.

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
)

type Limits struct {
	// Folders it may write in (and read).
	Writable []string
	// Files or folders in the home folder it may read.
	Readable []string
	// Whether it may reach the network (storage elsewhere).
	Network bool
	// Run through the system's ssh.
	SSH bool
}

var keptEnvironment = []string{
	"PATH", "HOME", "USER", "LOGNAME", "LANG", "LC_ALL", "LC_CTYPE", "TZ", "SSH_AUTH_SOCK",
	"HTTP_PROXY", "HTTPS_PROXY", "NO_PROXY", "ALL_PROXY", "http_proxy", "https_proxy", "no_proxy", "all_proxy",
	"DBUS_SESSION_BUS_ADDRESS", "XDG_RUNTIME_DIR",
	// macOS's allocator giving back what's freed (see the app's Info.plist).
	"MallocLargeCache",
	// The tests' far drive (only a debug sd-containers heeds it).
	"PRIVATEDRIVE_TEST_LATENCY_MS",
}

func chosenEnvironment() []string {
	var env []string
	for _, name := range keptEnvironment {
		if value, ok := os.LookupEnv(name); ok {
			env = append(env, name+"="+value)
		}
	}
	// No temporary folder: one nothing can be created in, rather than the
	// system's on disk.
	for _, name := range []string{"TMPDIR", "TMP", "TEMP"} {
		env = append(env, name+"="+sessionDataDir)
	}
	// rclone's garbage collected at a quarter more than what's in use, not
	// twice it: some 10 MB less for each drive, at no speed measured.
	return append(env, "GOGC=25")
}

// rclone at `binary` with only the chosen environment, unsandboxed: for
// signing in (the browser, a port of its own) and mounting.
func unsandboxed(binary string, args ...string) *exec.Cmd {
	cmd := exec.Command(binary, args...)
	cmd.Env = chosenEnvironment()
	return cmd
}

// rclone at `binary`, confined to `limits`.
func confined(binary string, limits Limits, args ...string) *exec.Cmd {
	if runtime.GOOS == "darwin" {
		if _, err := os.Stat("/usr/bin/sandbox-exec"); err == nil {
			profile, err := sandboxProfile(binary, limits)
			if err == nil {
				cmd := exec.Command("/usr/bin/sandbox-exec", append([]string{"-p", profile, binary}, args...)...)
				cmd.Env = chosenEnvironment()
				return cmd
			}
			logf(warn, "rclone runs without its sandbox: %v", err)
		}
	}
	return unsandboxed(binary, args...)
}

func sbplString(p string) (string, error) {
	if strings.ContainsAny(p, "\x00\n") {
		return "", fmt.Errorf("%q can't be in a sandbox profile", p)
	}
	return `"` + strings.ReplaceAll(strings.ReplaceAll(p, `\`, `\\`), `"`, `\"`) + `"`, nil
}

func sandboxProfile(binary string, limits Limits) (string, error) {
	home, err := os.UserHomeDir()
	if err != nil {
		return "", err
	}
	var b strings.Builder
	b.WriteString("(version 1)\n(allow default)\n(deny network-bind (local ip) (with no-log))\n(deny network-inbound (local ip) (with no-log))\n")
	if !limits.Network {
		b.WriteString("(deny network-outbound (remote ip) (with no-log))\n")
	}
	b.WriteString("(deny file-write* (with no-log))\n(allow file-write*\n  (literal \"/dev/null\")\n  (literal \"/dev/dtracehelper\")\n  (regex #\"^/dev/fd/\")\n  (regex #\"^/dev/tty\")")
	writable := append([]string{}, limits.Writable...)
	if limits.SSH {
		writable = append(writable, filepath.Join(home, ".ssh"))
	}
	add := func(kind string, paths []string) error {
		for _, p := range paths {
			for _, spelling := range spellings(p) {
				quoted, err := sbplString(spelling)
				if err != nil {
					return err
				}
				fmt.Fprintf(&b, "\n  (%s %s)", kind, quoted)
			}
		}
		return nil
	}
	if err := add("subpath", writable); err != nil {
		return "", err
	}
	b.WriteString(")\n")
	if limits.SSH {
		return b.String(), nil
	}
	b.WriteString("(deny process-exec* (with no-log))\n(allow process-exec*")
	if err := add("literal", []string{binary}); err != nil {
		return "", err
	}
	b.WriteString(")\n(deny file-read* (with no-log)")
	if err := add("subpath", []string{home}); err != nil {
		return "", err
	}
	// The home folder itself (Go looks at it), rclone and the folder it's in
	// (the system's certificate checks look there for its bundle), and what
	// it was given.
	b.WriteString(")\n(allow file-read*")
	if err := add("literal", []string{home, binary, filepath.Dir(binary)}); err != nil {
		return "", err
	}
	if err := add("subpath", append(writable, limits.Readable...)); err != nil {
		return "", err
	}
	b.WriteString(")\n")
	return b.String(), nil
}

// Absolute paths among a storage's settings (a key file, known hosts).
func namedPaths(values map[string]string) []string {
	var out []string
	for _, value := range values {
		value = strings.TrimSpace(value)
		if filepath.IsAbs(value) {
			if _, err := os.Stat(value); err == nil {
				out = append(out, value)
			}
		}
	}
	return out
}

// The SSH agent's socket, which rclone's SFTP may use.
func agentSocket() []string {
	if socket := os.Getenv("SSH_AUTH_SOCK"); filepath.IsAbs(socket) {
		return []string{socket}
	}
	return nil
}
