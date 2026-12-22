package main

import (
	"bytes"
	"context"
	"crypto/rand"
	"crypto/sha1"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

// rclone beside this program, where the app bundles it.
func bundledRclone() (string, error) {
	exe, err := os.Executable()
	if err != nil {
		return "", err
	}
	if real, err := filepath.EvalSymlinks(exe); err == nil {
		exe = real
	}
	candidate := filepath.Join(filepath.Dir(exe), "rclone")
	if info, err := os.Stat(candidate); err == nil && info.Mode().IsRegular() {
		return candidate, nil
	}
	return "", fmt.Errorf("the bundled rclone is missing; run scripts/privatedrive/fetch-rclone.sh")
}

// One drive's remotes for the bundled rclone. The configuration, secrets
// included, reaches rclone on standard input: in no file, process argument
// or environment variable another process could read.
type Rclone struct {
	binary string
	config string
	limits Limits
}

const rcloneCheckTimeout = 45 * time.Second

// The drive's storage, and its vault when `keys` are given.
func rcloneFor(drive Drive, keys *VaultKeys) (*Rclone, error) {
	if keys != nil && drive.PassphraseSalt != nil {
		resolved := keys.withPassphraseSalt(*drive.PassphraseSalt)
		keys = &resolved
	}
	binary, err := bundledRclone()
	if err != nil {
		return nil, err
	}
	backend, options, err := rcloneStorage(drive.Storage)
	if err != nil {
		return nil, err
	}
	secret, err := passwordOptions(binary, backend)
	if err != nil {
		return nil, err
	}
	names := make([]string, 0, len(options))
	for name := range options {
		names = append(names, name)
	}
	sort.Strings(names)
	type pair struct{ key, value string }
	var values []pair
	for _, name := range names {
		value := options[name]
		if secret[name] {
			if value, err = obscure(binary, value); err != nil {
				return nil, err
			}
		}
		if err := iniKey(name); err != nil {
			return nil, err
		}
		if err := iniValue(value); err != nil {
			return nil, err
		}
		values = append(values, pair{name, value})
	}
	var config strings.Builder
	if _, signedIn := options["token"]; signedIn {
		// A signed-in storage's token is refreshed hourly; rclone saves a
		// refreshed token into its configuration, which is stdin here, and
		// failed for seconds on every listing. Behind an alias it's an
		// on-the-fly remote, whose token rclone keeps in memory.
		remote := ":" + backend
		for _, p := range values {
			remote += fmt.Sprintf(",%s='%s'", p.key, strings.ReplaceAll(p.value, "'", "''"))
		}
		fmt.Fprintf(&config, "[%s]\ntype = alias\nremote = %s:\n", storageName(drive), remote)
	} else {
		fmt.Fprintf(&config, "[%s]\ntype = %s\n", storageName(drive), backend)
		for _, p := range values {
			fmt.Fprintf(&config, "%s = %s\n", p.key, p.value)
		}
	}
	if keys != nil {
		password, err := obscure(binary, keys.Password)
		if err != nil {
			return nil, err
		}
		fmt.Fprintf(&config, "[%s]\ntype = crypt\nremote = %s\npassword = %s\n", vaultName(drive), storageRemote(drive), password)
		if keys.Salt != "" {
			salt, err := obscure(binary, keys.Salt)
			if err != nil {
				return nil, err
			}
			fmt.Fprintf(&config, "password2 = %s\n", salt)
		}
	}
	limits := Limits{
		Network:  drive.Storage.Backend != "local",
		SSH:      drive.Storage.Backend == "ssh",
		Readable: append(namedPaths(options), agentSocket()...),
	}
	if drive.Storage.Backend == "local" {
		limits.Writable = append(limits.Writable, drive.Storage.Path)
	}
	return &Rclone{binary: binary, config: config.String(), limits: limits}, nil
}

// Serving from `folder` (its sockets, or a mount's cache): it may write
// there.
func (r *Rclone) writingIn(folder string) *Rclone {
	copy := *r
	copy.limits.Writable = append(append([]string{}, r.limits.Writable...), folder)
	return &copy
}

// rclone, confined, reading this configuration on stdin.
func (r *Rclone) command(args ...string) *exec.Cmd {
	cmd := confined(r.binary, r.limits, append([]string{"--config", "/dev/stdin"}, args...)...)
	cmd.Stdin = strings.NewReader(r.config)
	return cmd
}

func (r *Rclone) run(args ...string) (string, error) {
	ctx, cancel := context.WithTimeout(context.Background(), rcloneCheckTimeout)
	defer cancel()
	// One attempt: a check that retries an unreachable host ten times
	// takes minutes to say so.
	cmd := r.command(append([]string{"--low-level-retries", "1"}, args...)...)
	var stdout, stderr bytes.Buffer
	cmd.Stdout, cmd.Stderr = &stdout, &stderr
	if err := cmd.Start(); err != nil {
		return "", err
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	select {
	case err := <-done:
		if err != nil {
			return "", rcloneFailure(rcloneErrors(stderr.String()))
		}
		return stdout.String(), nil
	case <-ctx.Done():
		_ = cmd.Process.Kill()
		<-done
		return "", fmt.Errorf("the storage didn't answer within %d seconds; is it reachable?", int(rcloneCheckTimeout.Seconds()))
	}
}

// Names at the top of a remote; a folder that does not exist is empty.
func (r *Rclone) list(remote string) ([]string, error) {
	out, err := r.run("lsf", "--max-depth", "1", remote)
	if err != nil {
		if strings.Contains(err.Error(), "directory not found") {
			return nil, nil
		}
		return nil, err
	}
	var names []string
	for _, line := range strings.Split(out, "\n") {
		if line != "" {
			names = append(names, line)
		}
	}
	return names, nil
}

// rclone's errors, without its complaint that the configuration on stdin
// can't be read twice.
func rcloneErrors(stderr string) string {
	var kept []string
	for _, line := range strings.Split(stderr, "\n") {
		if !strings.Contains(line, "Failed to read config file") {
			kept = append(kept, line)
		}
	}
	return strings.TrimSpace(strings.Join(kept, "\n"))
}

const signedOut = "the storage no longer accepts this drive's sign-in; use Sign In Again in the drive's menu"

// An rclone failure, said plainly when it's an ended sign-in.
func rcloneFailure(message string) error {
	lower := strings.ToLower(message)
	for _, sign := range []string{"invalid_grant", "token has been expired or revoked", "expired_access_token", "invalid_access_token", "oauth2: cannot fetch token"} {
		if strings.Contains(lower, sign) {
			return fail(signedOut)
		}
	}
	return fmt.Errorf("rclone: %s", message)
}

func iniValue(value string) error {
	if strings.ContainsAny(value, "\r\n") {
		return fail("a drive setting cannot span lines")
	}
	return nil
}

func iniKey(key string) error {
	if key == "" {
		return fail("'' is not an rclone option")
	}
	for _, c := range key {
		if !(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '_') {
			return fail("'%s' is not an rclone option", key)
		}
	}
	return nil
}

// Key exchanges a connection to an SSH host must use: hybrids with a
// post-quantum half.
const postQuantumKex = "mlkem768x25519-sha256,sntrup761x25519-sha512,sntrup761x25519-sha512@openssh.com"

// Google Drive access limited to the files PrivateDrive itself makes.
const googleDriveScope = "drive.file"

func sftpDefaults() map[string]string {
	return map[string]string{"shell_type": "unix", "md5sum_command": "none", "sha1sum_command": "none"}
}

// The rclone backend and options for a storage. An `ssh` storage drives
// the system's OpenSSH (the host's entry in ~/.ssh/config, its keys, agent
// and jump hosts), which checks the host key and never prompts.
func rcloneStorage(storage Storage) (string, map[string]string, error) {
	options := map[string]string{}
	switch storage.Backend {
	case "sftp":
		for k, v := range sftpDefaults() {
			options[k] = v
		}
		if home, err := os.UserHomeDir(); err == nil {
			options["known_hosts_file"] = filepath.Join(home, ".ssh", "known_hosts")
		}
		for k, v := range storage.Options {
			options[k] = v
		}
		return "sftp", options, nil
	case "drive":
		for k, v := range storage.Options {
			options[k] = v
		}
		if _, ok := options["scope"]; !ok {
			options["scope"] = googleDriveScope
		}
		return "drive", options, nil
	case "ssh":
	default:
		for k, v := range storage.Options {
			options[k] = v
		}
		return storage.Backend, options, nil
	}
	host := strings.TrimSpace(storage.Options["host"])
	plain := host != "" && !strings.HasPrefix(host, "-")
	for _, c := range host {
		if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || strings.ContainsRune("._-@", c)) {
			plain = false
		}
	}
	if !plain {
		return "", nil, fail("'%s' is not an SSH host name from ~/.ssh/config", host)
	}
	for k, v := range sftpDefaults() {
		options[k] = v
	}
	options["ssh"] = fmt.Sprintf("ssh -o BatchMode=yes -o StrictHostKeyChecking=yes -o KexAlgorithms=%s -o ConnectTimeout=15 -o ServerAliveInterval=15 -o ServerAliveCountMax=2 %s", postQuantumKex, host)
	options["connections"] = "4"
	return "sftp", options, nil
}

var providers struct {
	sync.Mutex
	secret map[string]map[string]bool
}

// The options of a backend rclone stores obscured, from its catalogue.
func passwordOptions(binary, backend string) (map[string]bool, error) {
	providers.Lock()
	defer providers.Unlock()
	if providers.secret == nil {
		cmd := confined(binary, Limits{}, "--config", "/dev/null", "config", "providers")
		out, err := cmd.Output()
		if err != nil {
			return nil, fmt.Errorf("rclone's backends can't be listed: %v", err)
		}
		var list []struct {
			Name    string
			Options []struct {
				Name       string
				IsPassword bool
			}
		}
		if err := json.Unmarshal(out, &list); err != nil {
			return nil, fmt.Errorf("unreadable backend list: %v", err)
		}
		providers.secret = map[string]map[string]bool{}
		for _, provider := range list {
			secret := map[string]bool{}
			for _, option := range provider.Options {
				if option.IsPassword {
					secret[option.Name] = true
				}
			}
			providers.secret[provider.Name] = secret
		}
	}
	secret, ok := providers.secret[backend]
	if !ok {
		return nil, fail("rclone has no '%s' backend", backend)
	}
	return secret, nil
}

// rclone's reversible obscuring, which its configuration values require.
// The value goes through stdin, never a process argument.
func obscure(binary, value string) (string, error) {
	cmd := confined(binary, Limits{}, "--config", "/dev/null", "obscure", "-")
	cmd.Stdin = strings.NewReader(value)
	out, err := cmd.Output()
	if err != nil {
		return "", errors.New("rclone: could not obscure a secret")
	}
	return strings.TrimSpace(string(out)), nil
}

const htpasswdUser = "privatedrive"

// 256 random bits, as text.
func randomPassword() string {
	var b [32]byte
	_, _ = rand.Read(b[:])
	return base64.RawURLEncoding.EncodeToString(b[:])
}

// An htpasswd line for `password`: its SHA-1 (nothing can be worked back
// from it for a random 256-bit password).
func htpasswdLine(password string) string {
	sum := sha1.Sum([]byte(password))
	return fmt.Sprintf("%s:{SHA}%s\n", htpasswdUser, base64.StdEncoding.EncodeToString(sum[:]))
}

func basicAuthorization(user, password string) string {
	return "Basic " + base64.StdEncoding.EncodeToString([]byte(user+":"+password))
}

// A pipe holding `data`, closed for writing: what a program reads once
// (rclone's --htpasswd /dev/fd/3). Nothing goes to the file system.
func pipeHolding(data string) (*os.File, error) {
	reader, writer, err := os.Pipe()
	if err != nil {
		return nil, err
	}
	if _, err := writer.WriteString(data); err != nil {
		reader.Close()
		writer.Close()
		return nil, err
	}
	writer.Close()
	return reader, nil
}

// The descriptor that tells a program this service is gone (rclone's
// patch, PRIVATEDRIVE_LIFELINE_FD): it gets the reading end; this service
// keeps the writing end, never writing to it. However the service ends,
// the system closes it and the program stops.
func lifeline() (reader, writer *os.File, err error) { return os.Pipe() }

// The last lines a program printed, for error messages.
type tailLog struct {
	mu    sync.Mutex
	lines []string
}

func (t *tailLog) Write(p []byte) (int, error) {
	t.mu.Lock()
	defer t.mu.Unlock()
	for _, line := range strings.Split(strings.TrimRight(string(p), "\n"), "\n") {
		t.lines = append(t.lines, line)
		if len(t.lines) > 40 {
			t.lines = t.lines[1:]
		}
	}
	return len(p), nil
}

func (t *tailLog) String() string {
	t.mu.Lock()
	defer t.mu.Unlock()
	return strings.Join(t.lines, "\n")
}
