package main

// # Drives
//
// A drive is a folder on some storage (a disk, SFTP, WebDAV, S3, a cloud
// drive) holding an rclone crypt vault, or a storage's files as they are.
// Nothing about a drive or its files is written to a disk of this computer:
//
//   - Vault keys are never stored: shown once when a vault is made, entered
//     at every open. Drive definitions (name, storage and its login) live
//     only in the Keychain (service "PrivateDrive", account "drives-v2"),
//     in an entry only this service can read.
//   - Opened, a drive is served by the bundled rclone over WebDAV on a
//     socket in a private folder, answering only PrivateDrive's own
//     processes; nothing appears in the file system.
//   - Each vault holds an empty marker file whose encrypted name only the
//     right keys decrypt, so wrong keys are told apart from an empty vault.

import (
	"context"
	"crypto/rand"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"syscall"
	"time"
)

const (
	keychainService = "PrivateDrive"
	keychainAccount = "drives-v2"
	// The vault's marker, in every vault PrivateDrive opens.
	vaultMarker = ".privatedrive-vault"
	// A passphrase vault's salt, in a file's name beside the vault's files.
	saltFilePrefix     = ".privatedrive-salt-"
	minPassphraseChars = 16
	openTimeout        = 20 * time.Second
	mountTimeout       = 20 * time.Second
	signInTimeout      = 10 * time.Minute
	// How long rclone may take, stopping, to upload what a mount's cache
	// holds; and how long unmounting waits for it.
	flushOnExit = 120 * time.Second
	drainLimit  = 120 * time.Second
	// A mount's cache disk: the cache's 1 GiB and what's written past it.
	mountCacheDisk = 2 << 30
)

// Storage that is signed in to on the provider's page, not with a password.
var signInBackends = map[string]bool{"drive": true, "dropbox": true}

type Storage struct {
	Backend string            `json:"backend"`
	Options map[string]string `json:"options"`
	Path    string            `json:"path"`
}

type Drive struct {
	ID             string  `json:"id"`
	Name           string  `json:"name"`
	Storage        Storage `json:"storage"`
	PassphraseSalt *string `json:"passphrase_salt,omitempty"`
	Encrypted      *bool   `json:"encrypted,omitempty"`
}

func (d Drive) encrypted() bool { return d.Encrypted == nil || *d.Encrypted }

type VaultKeys struct {
	Password string `json:"password"`
	Salt     string `json:"salt"`
}

// A passphrase vault's keys: the passphrase whole (the key box splits at
// its last colon, as for a generated key), with the vault's own salt.
func (k VaultKeys) withPassphraseSalt(salt string) VaultKeys {
	passphrase := k.Password
	if k.Salt != "" {
		passphrase = k.Password + ":" + k.Salt
	}
	return VaultKeys{Password: passphrase, Salt: salt}
}

func random32() []byte {
	b := make([]byte, 32)
	_, _ = rand.Read(b)
	return b
}

// 256 random bits each, base64.
func generateKeys() VaultKeys {
	return VaultKeys{Password: base64.StdEncoding.EncodeToString(random32()), Salt: base64.StdEncoding.EncodeToString(random32())}
}

// A time-ordered (version 7) UUID.
func newUUIDv7() string {
	var b [16]byte
	_, _ = rand.Read(b[:])
	ms := uint64(time.Now().UnixMilli())
	for i := 0; i < 6; i++ {
		b[i] = byte(ms >> (40 - 8*i))
	}
	b[6] = b[6]&0x0f | 0x70
	b[8] = b[8]&0x3f | 0x80
	return fmt.Sprintf("%x-%x-%x-%x-%x", b[0:4], b[4:6], b[6:8], b[8:10], b[10:16])
}

func simpleID(id string) string  { return strings.ReplaceAll(id, "-", "") }
func storageName(d Drive) string { return "pds_" + simpleID(d.ID) }
func vaultName(d Drive) string   { return "pdv_" + simpleID(d.ID) }
func vaultRemote(d Drive) string { return vaultName(d) + ":" }
func storageRemote(d Drive) string {
	return storageName(d) + ":" + d.Storage.Path
}
func servedRemote(d Drive) string {
	if d.encrypted() {
		return vaultRemote(d)
	}
	return storageRemote(d)
}

// A name directly in the drive's folder, on its storage.
func storageChild(d Drive, name string) string {
	folder := storageRemote(d)
	if strings.HasSuffix(folder, ":") || strings.HasSuffix(folder, "/") {
		return folder + name
	}
	return folder + "/" + name
}

// ---- The saved list ---------------------------------------------------------

// The list as stored: each entry kept as it was, so adding or removing one
// drive leaves the others exactly as they were.
func loadRaw() ([]json.RawMessage, error) {
	text, ok, err := keychainGet(keychainService, keychainAccount)
	if err != nil || !ok {
		return nil, err
	}
	var raw []json.RawMessage
	if err := json.Unmarshal([]byte(text), &raw); err != nil {
		return nil, fmt.Errorf("keychain: unreadable drive list: %v", err)
	}
	return raw, nil
}

func loadDrives() ([]Drive, error) {
	raw, err := loadRaw()
	if err != nil {
		return nil, err
	}
	drives := make([]Drive, 0, len(raw))
	for _, entry := range raw {
		var drive Drive
		if err := json.Unmarshal(entry, &drive); err != nil {
			return nil, fmt.Errorf("keychain: an unreadable drive: %v", err)
		}
		drives = append(drives, drive)
	}
	return drives, nil
}

func saveRaw(raw []json.RawMessage) error {
	if len(raw) == 0 {
		return keychainDelete(keychainService, keychainAccount)
	}
	parts := make([]string, len(raw))
	for i, entry := range raw {
		parts[i] = string(entry)
	}
	return keychainSet(keychainService, keychainAccount, "["+strings.Join(parts, ",")+"]")
}

type Serving struct {
	cmd           *exec.Cmd
	lifeline      *os.File
	authorization string
	name, backend string
	dir           string
	vault         *Vault
	log           *tailLog
}

type Mounted struct {
	cmd        *exec.Cmd
	lifeline   *os.File
	control    *Vault
	controlDir string
	mountPoint string
	cacheDir   string
	cacheDisk  *cacheDisk
	log        *tailLog
}

type Drives struct {
	s      *Service
	mu     sync.Mutex
	open   map[string]*Serving
	mounts map[string]*Mounted
	// Serializes the Keychain's read-modify-write.
	store sync.Mutex
	// Ends the sign-in waiting in the browser, if one is.
	signIn struct {
		sync.Mutex
		cancel func()
	}
	// Opened encrypted containers, served the same way (see containers.go).
	containers *Containers
}

func newDrives(s *Service) *Drives {
	d := &Drives{s: s, open: map[string]*Serving{}, mounts: map[string]*Mounted{}}
	d.containers = newContainers(s)
	return d
}

func (d *Drives) find(id string) (Drive, error) {
	drives, err := loadDrives()
	if err != nil {
		return Drive{}, err
	}
	for _, drive := range drives {
		if drive.ID == id {
			return drive, nil
		}
	}
	return Drive{}, fail("no drive %s", id)
}

// An opened drive's (or container's) files.
func (d *Drives) vault(id string) *Vault {
	d.mu.Lock()
	serving := d.open[id]
	d.mu.Unlock()
	if serving != nil {
		return serving.vault
	}
	return d.containers.vault(id)
}

func storedApp(storage Storage) map[string]string {
	id, secret := strings.TrimSpace(storage.Options["client_id"]), strings.TrimSpace(storage.Options["client_secret"])
	if id == "" || secret == "" {
		return nil
	}
	return map[string]string{"client_id": storage.Options["client_id"], "client_secret": storage.Options["client_secret"]}
}

// A storage's place as a URI, from options that are never secret.
func location(storage Storage) string {
	p := strings.TrimLeft(storage.Path, "/")
	switch storage.Backend {
	case "local":
		return "file:///" + p
	case "webdav":
		u := storage.Options["url"]
		if u == "" {
			u = "webdav:"
		}
		return strings.TrimRight(u, "/") + "/" + p
	}
	if host, ok := storage.Options["host"]; ok {
		return storage.Backend + "://" + host + "/" + p
	}
	return storage.Backend + "://" + p
}

func (d *Drives) summary(drive Drive) map[string]any {
	d.mu.Lock()
	defer d.mu.Unlock()
	var mountedAt any
	if mounted := d.mounts[drive.ID]; mounted != nil {
		mountedAt = mounted.mountPoint
	}
	_, open := d.open[drive.ID]
	return map[string]any{
		"id": drive.ID, "name": drive.Name, "backend": drive.Storage.Backend, "path": drive.Storage.Path,
		"location": location(drive.Storage), "mounted_at": mountedAt, "open": open,
		"own_app": storedApp(drive.Storage) != nil, "encrypted": drive.encrypted(),
	}
}

// ---- Adding ----------------------------------------------------------------

func (d *Drives) add(name string, storage Storage, keys *VaultKeys, passphrase *string, encrypted bool) (map[string]any, *VaultKeys, error) {
	name = strings.TrimSpace(name)
	if name == "" || strings.Contains(name, "/") || strings.HasPrefix(name, ".") {
		return nil, nil, fail("'%s' cannot be a drive name", name)
	}
	if storage.Options == nil {
		storage.Options = map[string]string{}
	}
	if storage.Backend == "local" && !filepath.IsAbs(storage.Path) {
		return nil, nil, fail("a local vault needs an absolute path")
	}
	if signInBackends[storage.Backend] && storage.Options["token"] == "" {
		return nil, nil, fail("sign in to the storage first")
	}
	phrase := ""
	if passphrase != nil {
		phrase = strings.TrimSpace(*passphrase)
	}
	drive := Drive{ID: newUUIDv7(), Name: name, Storage: storage}
	yes, no := true, false
	if !encrypted {
		if keys != nil || phrase != "" {
			return nil, nil, fail("a drive that isn't encrypted takes no key or passphrase")
		}
		drive.Encrypted = &no
		// Reachable, and the folder there.
		probe, err := rcloneFor(drive, nil)
		if err != nil {
			return nil, nil, err
		}
		if _, err := probe.run("lsf", "--max-depth", "1", "--dirs-only", storageRemote(drive)); err != nil {
			return nil, nil, err
		}
		if err := d.store1(drive); err != nil {
			return nil, nil, err
		}
		return d.summary(drive), nil, nil
	}
	drive.Encrypted = &yes
	if phrase != "" {
		if keys != nil {
			return nil, nil, fail("a new vault takes a passphrase; an existing one takes its key")
		}
		if len([]rune(phrase)) < minPassphraseChars {
			return nil, nil, fail("a passphrase needs at least %d characters", minPassphraseChars)
		}
	}
	creating := keys == nil
	var generated *VaultKeys
	switch {
	case keys != nil:
		salt, err := discoverSalt(drive)
		if err != nil {
			return nil, nil, err
		}
		drive.PassphraseSalt = salt
	case phrase != "":
		salt := base64.RawURLEncoding.EncodeToString(random32())
		drive.PassphraseSalt = &salt
		keys = &VaultKeys{Password: phrase}
	default:
		fresh := generateKeys()
		keys, generated = &fresh, &fresh
	}
	r, err := rcloneFor(drive, keys)
	if err != nil {
		return nil, nil, err
	}
	if creating {
		err = createVault(r, drive)
	} else {
		err = unlock(r, drive)
	}
	if err != nil {
		return nil, nil, err
	}
	if err := d.store1(drive); err != nil {
		return nil, nil, err
	}
	return d.summary(drive), generated, nil
}

// Add one drive to the saved list.
func (d *Drives) store1(drive Drive) error {
	d.store.Lock()
	defer d.store.Unlock()
	raw, err := loadRaw()
	if err != nil {
		return err
	}
	drives, err := loadDrives()
	if err != nil {
		return err
	}
	for _, other := range drives {
		if other.Name == drive.Name {
			return fail("a drive named '%s' exists", drive.Name)
		}
	}
	entry, err := json.Marshal(drive)
	if err != nil {
		return err
	}
	return saveRaw(append(raw, entry))
}

func localFolder(drive Drive) error {
	if drive.Storage.Backend == "local" {
		return os.MkdirAll(drive.Storage.Path, 0o755)
	}
	return nil
}

// A new vault in the drive's folder, which must be empty or absent.
func createVault(r *Rclone, drive Drive) error {
	names, err := r.list(storageRemote(drive))
	if err != nil {
		return err
	}
	if len(names) > 0 {
		return fail("the folder is not empty; open the vault in it with its keys, or pick an empty folder")
	}
	if err := localFolder(drive); err != nil {
		return err
	}
	if _, err := r.run("mkdir", storageRemote(drive)); err != nil {
		return err
	}
	if err := unlock(r, drive); err != nil {
		return err
	}
	if drive.PassphraseSalt != nil {
		if _, err := r.run("touch", storageChild(drive, saltFilePrefix+*drive.PassphraseSalt)); err != nil {
			return err
		}
	}
	return nil
}

func discoverSalt(drive Drive) (*string, error) {
	probe, err := rcloneFor(drive, nil)
	if err != nil {
		return nil, err
	}
	names, err := probe.list(storageRemote(drive))
	if err != nil {
		return nil, err
	}
	for _, name := range names {
		if salt := strings.TrimPrefix(name, saltFilePrefix); salt != name && salt != "" {
			return &salt, nil
		}
	}
	return nil, nil
}

// Check that the keys open the drive's vault, and leave its marker. rclone
// lists only names it can decrypt, so the marker shows only with the right
// keys. A vault from elsewhere, without a marker, counts as opened when
// anything in it decrypts; an empty folder takes any keys and the marker.
func unlock(r *Rclone, drive Drive) error {
	if err := localFolder(drive); err != nil {
		return err
	}
	names, err := r.list(vaultRemote(drive))
	if err != nil {
		return err
	}
	for _, name := range names {
		if name == vaultMarker {
			return nil
		}
	}
	if len(names) == 0 {
		stored, err := r.list(storageRemote(drive))
		if err != nil {
			return err
		}
		if len(stored) > 0 {
			return fail("these keys do not open this vault")
		}
	}
	_, err = r.run("touch", vaultRemote(drive)+vaultMarker)
	return err
}

// ---- Opening ---------------------------------------------------------------

// A private folder (0700) for a drive's sockets, named at random.
func (d *Drives) socketsFolder() (string, error) {
	b := make([]byte, 6)
	_, _ = rand.Read(b)
	dir := filepath.Join(d.s.dir, hex.EncodeToString(b))
	if err := os.Mkdir(dir, 0o700); err != nil {
		return "", err
	}
	return dir, nil
}

// How long folder listings are trusted: cloud storage that reports its
// changes keeps them an hour and asks for changes every 15 s.
func listingFreshness(backend string) []string {
	switch backend {
	case "drive", "dropbox", "onedrive", "box":
		return []string{"--dir-cache-time", "1h", "--poll-interval", "15s"}
	}
	return []string{"--dir-cache-time", "1s"}
}

// Bigger upload pieces for cloud storage: far fewer round trips.
func uploadTuning(backend string) []string {
	switch backend {
	case "drive":
		return []string{"--drive-chunk-size", "64M", "--drive-upload-cutoff", "64M", "--drive-stop-on-upload-limit"}
	case "dropbox":
		return []string{"--dropbox-chunk-size", "64M"}
	case "onedrive":
		return []string{"--onedrive-chunk-size", "60M"}
	case "box":
		return []string{"--box-upload-cutoff", "64M"}
	}
	return nil
}

// The piece an upload to this opened drive holds in memory while it's
// sent; 0 when uploads stream straight through.
func (d *Drives) uploadPiece(id string) int64 {
	d.mu.Lock()
	defer d.mu.Unlock()
	serving := d.open[id]
	if serving == nil {
		return 0
	}
	switch serving.backend {
	case "drive", "dropbox", "box":
		return 64 << 20
	case "onedrive":
		return 60 << 20
	}
	return 0
}

func (d *Drives) openDrive(id string, keys VaultKeys) (map[string]any, error) {
	drive, err := d.find(id)
	if err != nil {
		return nil, err
	}
	d.mu.Lock()
	_, already := d.open[id]
	d.mu.Unlock()
	if !already {
		serving, err := d.serve(drive, keys)
		if err != nil {
			return nil, err
		}
		d.mu.Lock()
		if existing := d.open[id]; existing != nil {
			d.mu.Unlock()
			stopServing(serving)
		} else {
			d.open[id] = serving
			d.mu.Unlock()
			logf(info, "opened an encrypted drive")
		}
	}
	return d.summary(drive), nil
}

func (d *Drives) serve(drive Drive, keys VaultKeys) (*Serving, error) {
	dir, err := d.socketsFolder()
	if err != nil {
		return nil, err
	}
	socket := filepath.Join(dir, "vault.sock")
	control := filepath.Join(dir, "rc.sock")
	if len(control) > 100 {
		os.RemoveAll(dir)
		return nil, fail("the session folder's path is too long for a socket")
	}
	// The files answer only to a password this service keeps in memory;
	// so does rclone's remote control, which could read its configuration.
	filesPassword, controlPassword := randomPassword(), randomPassword()
	authorization := basicAuthorization(htpasswdUser, filesPassword)
	var keysFor *VaultKeys
	if drive.encrypted() {
		keysFor = &keys
	}
	r, err := rcloneFor(drive, keysFor)
	if err != nil {
		os.RemoveAll(dir)
		return nil, err
	}
	r = r.writingIn(dir)
	if drive.encrypted() {
		if err := unlock(r, drive); err != nil {
			os.RemoveAll(dir)
			return nil, err
		}
	}
	args := []string{"serve", "webdav", servedRemote(drive),
		// No time limit on a request: rclone's hour cut every long transfer.
		"--server-read-timeout", "0", "--server-write-timeout", "0",
		"--addr", "unix://" + socket, "--htpasswd", "/dev/fd/3",
		// Reads and writes stream through; nothing is buffered on disk.
		"--vfs-cache-mode", "off", "--no-upload-spool",
		// Buffers go back to the system once they're unused.
		"--use-mmap",
		"--cache-dir", filepath.Join(sessionDataDir, "rclone")}
	args = append(args, listingFreshness(drive.Storage.Backend)...)
	args = append(args, uploadTuning(drive.Storage.Backend)...)
	args = append(args, "--rc", "--rc-addr", "unix://"+control, "--rc-htpasswd", "/dev/fd/4", "--log-level", "NOTICE")
	cmd := r.command(args...)
	files, err1 := pipeHolding(htpasswdLine(filesPassword))
	controls, err2 := pipeHolding(htpasswdLine(controlPassword))
	lifelineEnd, keep, err3 := lifeline()
	if err1 != nil || err2 != nil || err3 != nil {
		os.RemoveAll(dir)
		return nil, fmt.Errorf("pipes for rclone: %v %v %v", err1, err2, err3)
	}
	cmd.ExtraFiles = []*os.File{files, controls, lifelineEnd}
	cmd.Env = append(cmd.Env, "PRIVATEDRIVE_LIFELINE_FD=5")
	log := &tailLog{}
	cmd.Stderr = log
	err = cmd.Start()
	files.Close()
	controls.Close()
	lifelineEnd.Close()
	if err != nil {
		keep.Close()
		os.RemoveAll(dir)
		return nil, err
	}
	exited := make(chan error, 1)
	go func() { exited <- cmd.Wait() }()
	vault := newVault(socket, authorization)
	deadline := time.Now().Add(openTimeout)
	for {
		if _, err := os.Stat(socket); err == nil {
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			_, statErr := vault.stat(ctx, "/")
			cancel()
			if statErr == nil {
				break
			}
		}
		select {
		case err := <-exited:
			keep.Close()
			os.RemoveAll(dir)
			return nil, rcloneFailure(fmt.Sprintf("serving exited (%v): %s", err, log))
		default:
		}
		if time.Now().After(deadline) {
			_ = cmd.Process.Kill()
			keep.Close()
			os.RemoveAll(dir)
			return nil, rcloneFailure("opening timed out: " + log.String())
		}
		time.Sleep(100 * time.Millisecond)
	}
	return &Serving{cmd: cmd, lifeline: keep, authorization: authorization, name: drive.Name,
		backend: drive.Storage.Backend, dir: dir, vault: vault, log: log}, nil
}

func stopServing(serving *Serving) {
	serving.vault.close()
	if serving.cmd.Process != nil {
		_ = serving.cmd.Process.Kill()
	}
	serving.lifeline.Close()
	_ = os.RemoveAll(serving.dir)
}

func (d *Drives) closeDrive(id string) {
	d.mu.Lock()
	serving := d.open[id]
	delete(d.open, id)
	d.mu.Unlock()
	if serving != nil {
		d.containers.closeIn(id)
		stopServing(serving)
		logf(info, "closed an encrypted drive")
	}
}

// How PrivateDrive's own processes reach an opened drive's files: its
// socket and the Authorization header to send.
func (d *Drives) access(id string) (string, string, bool) {
	d.mu.Lock()
	serving := d.open[id]
	d.mu.Unlock()
	if serving != nil {
		return serving.vault.socket, serving.authorization, true
	}
	return d.containers.access(id)
}

func (d *Drives) remove(id string) error {
	if err := d.unmount(id); err != nil {
		return err
	}
	d.closeDrive(id)
	d.store.Lock()
	defer d.store.Unlock()
	raw, err := loadRaw()
	if err != nil {
		return err
	}
	kept := raw[:0:0]
	found := false
	for _, entry := range raw {
		var drive Drive
		if json.Unmarshal(entry, &drive) == nil && drive.ID == id {
			found = true
			continue
		}
		kept = append(kept, entry)
	}
	if !found {
		return fail("no drive %s", id)
	}
	return saveRaw(kept)
}

// Close every opened drive and container, and take down every mount: the
// service is stopping.
func (d *Drives) closeAll() {
	d.mu.Lock()
	mounts := d.mounts
	d.mounts = map[string]*Mounted{}
	open := d.open
	d.open = map[string]*Serving{}
	d.mu.Unlock()
	for _, mounted := range mounts {
		_ = drain(mounted.control, 10*time.Second)
		takeDown(mounted)
	}
	for _, serving := range open {
		stopServing(serving)
	}
	d.containers.closeAll()
}

// ---- Signing in ------------------------------------------------------------

// rclone's `authorize` opens the provider's sign-in page in the browser and
// receives the answer on a local port; a second sign-in, or a cancel, ends
// one still waiting.
func (d *Drives) signInTo(backend string, app map[string]string) (string, error) {
	if !signInBackends[backend] {
		return "", fail("'%s' is not signed in to through a browser", backend)
	}
	binary, err := bundledRclone()
	if err != nil {
		return "", err
	}
	ctx, cancel := context.WithTimeout(context.Background(), signInTimeout)
	defer cancel()
	d.signIn.Lock()
	previous := d.signIn.cancel
	cancelled := false
	d.signIn.cancel = func() { cancelled = true; cancel() }
	d.signIn.Unlock()
	if previous != nil {
		previous()
		time.Sleep(300 * time.Millisecond)
	}
	args := []string{"--config", "/dev/null", "authorize", backend}
	options := map[string]string{}
	if backend == "drive" {
		options["scope"] = googleDriveScope
	}
	for k, v := range app {
		options[k] = strings.TrimSpace(v)
	}
	if len(options) > 0 {
		blob, _ := json.Marshal(options)
		args = append(args, base64.RawURLEncoding.EncodeToString(blob))
	}
	cmd := unsandboxed(binary, args...)
	var stdout strings.Builder
	stderr := &tailLog{}
	cmd.Stdout, cmd.Stderr = &stdout, stderr
	if err := cmd.Start(); err != nil {
		return "", err
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	select {
	case err := <-done:
		if err != nil {
			errors := rcloneErrors(stderr.String())
			if strings.Contains(errors, "address already in use") {
				return "", fail("another sign-in is using the sign-in port; close it and try again")
			}
			return "", rcloneFailure(errors)
		}
	case <-ctx.Done():
		_ = cmd.Process.Kill()
		<-done
		if cancelled {
			return "", fail("signing in was cancelled")
		}
		return "", fail("signing in wasn't finished in the browser in time")
	}
	return parseAuthorizeOutput(stdout.String())
}

func (d *Drives) cancelSignIn() {
	d.signIn.Lock()
	cancel := d.signIn.cancel
	d.signIn.cancel = nil
	d.signIn.Unlock()
	if cancel != nil {
		cancel()
	}
}

// The token between rclone authorize's paste markers: the token's JSON, or
// base64 JSON of the remote's settings with the token in it.
func parseAuthorizeOutput(stdout string) (string, error) {
	_, rest, ok := strings.Cut(stdout, "--->")
	pasted := ""
	if ok {
		pasted, _, _ = strings.Cut(rest, "<---")
		pasted = strings.TrimSpace(pasted)
	}
	isToken := func(text string) bool {
		var value map[string]any
		return json.Unmarshal([]byte(text), &value) == nil && value["access_token"] != nil
	}
	if isToken(pasted) {
		return pasted, nil
	}
	compact := strings.Join(strings.Fields(pasted), "")
	decoded, err := base64.RawURLEncoding.DecodeString(strings.TrimRight(compact, "="))
	if err != nil {
		decoded, err = base64.StdEncoding.DecodeString(compact)
	}
	if err == nil {
		var settings map[string]any
		if json.Unmarshal(decoded, &settings) == nil {
			if token, ok := settings["token"].(string); ok && isToken(token) {
				return token, nil
			}
		}
	}
	return "", fmt.Errorf("rclone: the sign-in didn't give an access token")
}

// Sign in again to a drive's storage with the app it was signed in with,
// keep the new token, and close it (its rclone has the old one).
func (d *Drives) signInAgain(id string) error {
	drive, err := d.find(id)
	if err != nil {
		return err
	}
	token, err := d.signInTo(drive.Storage.Backend, storedApp(drive.Storage))
	if err != nil {
		return err
	}
	d.store.Lock()
	raw, err := loadRaw()
	if err == nil {
		for i, entry := range raw {
			var stored Drive
			if json.Unmarshal(entry, &stored) == nil && stored.ID == id {
				// This entry alone is rewritten, its other fields as they were.
				var fields map[string]json.RawMessage
				if err = json.Unmarshal(entry, &fields); err != nil {
					break
				}
				if stored.Storage.Options == nil {
					stored.Storage.Options = map[string]string{}
				}
				stored.Storage.Options["token"] = token
				storage, _ := json.Marshal(stored.Storage)
				fields["storage"] = storage
				raw[i], _ = json.Marshal(fields)
				err = saveRaw(raw)
				break
			}
		}
	}
	d.store.Unlock()
	if err != nil {
		return err
	}
	if err := d.unmount(id); err != nil {
		return err
	}
	d.closeDrive(id)
	return nil
}

// ---- Mounting for other apps -------------------------------------------------

func mountRoot() (string, error) {
	home, err := os.UserHomeDir()
	if err != nil {
		return "", fail("no home directory")
	}
	return filepath.Join(home, "PrivateDrive"), nil
}

func isMountPoint(p string) bool {
	var here, parent syscall.Stat_t
	if syscall.Stat(p, &here) != nil || syscall.Stat(filepath.Dir(p), &parent) != nil {
		return false
	}
	return here.Dev != parent.Dev
}

func (d *Drives) mount(id string, keys VaultKeys) (map[string]any, error) {
	drive, err := d.find(id)
	if err != nil {
		return nil, err
	}
	d.mu.Lock()
	if d.mounts[id] != nil {
		d.mu.Unlock()
		return d.summary(drive), nil
	}
	d.mu.Unlock()
	root, err := mountRoot()
	if err != nil {
		return nil, err
	}
	mountPoint := filepath.Join(root, drive.Name)
	if err := os.MkdirAll(mountPoint, 0o755); err != nil {
		return nil, err
	}
	// Other accounts can enter a home folder: the folder of mounts is this
	// user's alone.
	_ = os.Chmod(root, 0o700)
	if isMountPoint(mountPoint) {
		return nil, fail("something is already mounted at %s", mountPoint)
	}
	if entries, _ := os.ReadDir(mountPoint); len(entries) > 0 {
		return nil, fail("%s is not empty", mountPoint)
	}
	// The mount's cache gets a memory disk of its own, the only one this
	// service makes.
	disk, err := newCacheDisk(filepath.Dir(d.s.dir), mountCacheDisk)
	if err != nil {
		return nil, err
	}
	cacheDir := filepath.Join(disk.path, "rclone")
	var keysFor *VaultKeys
	if drive.encrypted() {
		keysFor = &keys
	}
	r, err := rcloneFor(drive, keysFor)
	if err != nil {
		disk.drop()
		return nil, err
	}
	r = r.writingIn(cacheDir)
	if drive.encrypted() {
		if err := unlock(r, drive); err != nil {
			disk.drop()
			return nil, err
		}
	}
	controlDir, err := d.socketsFolder()
	if err != nil {
		disk.drop()
		return nil, err
	}
	controlSocket := filepath.Join(controlDir, "rc.sock")
	controlPassword := randomPassword()
	mountCommand := "mount"
	if runtime.GOOS == "darwin" {
		mountCommand = "nfsmount"
	}
	args := []string{"--config", "/dev/stdin", "--rc", "--rc-addr", "unix://" + controlSocket, "--rc-htpasswd", "/dev/fd/4",
		mountCommand, servedRemote(drive), mountPoint,
		"--vfs-cache-mode", "full", "--vfs-cache-max-size", "1G", "--cache-dir", cacheDir,
		"--use-mmap", "--vfs-write-back", "5s", "--vfs-cache-max-age", "0s", "--vfs-cache-poll-interval", "5s",
		"--dir-cache-time", "5s", "--volname", drive.Name, "--umask", "077", "--log-level", "NOTICE"}
	if runtime.GOOS == "darwin" {
		args = append(args, "--nfs-cache-type", "memory")
	}
	// Mounting runs the system's mount and serves NFS here: no sandbox, only
	// the chosen environment.
	cmd := unsandboxed(r.binary, args...)
	cmd.Stdin = strings.NewReader(r.config)
	lifelineEnd, keep, err := lifeline()
	if err != nil {
		disk.drop()
		return nil, err
	}
	controls, err := pipeHolding(htpasswdLine(controlPassword))
	if err != nil {
		disk.drop()
		return nil, err
	}
	extra := []*os.File{lifelineEnd, controls}
	if disk.lock != nil {
		extra = append(extra, disk.lock)
	}
	cmd.ExtraFiles = extra
	cmd.Env = append(cmd.Env, "PRIVATEDRIVE_LIFELINE_FD=3", fmt.Sprintf("PRIVATEDRIVE_FLUSH_ON_EXIT=%d", int(flushOnExit.Seconds())))
	log := &tailLog{}
	cmd.Stderr = log
	err = cmd.Start()
	lifelineEnd.Close()
	controls.Close()
	if err != nil {
		keep.Close()
		disk.drop()
		return nil, err
	}
	exited := make(chan error, 1)
	go func() { exited <- cmd.Wait() }()
	deadline := time.Now().Add(mountTimeout)
	for !isMountPoint(mountPoint) {
		select {
		case err := <-exited:
			keep.Close()
			disk.drop()
			_ = os.Remove(mountPoint)
			_ = os.RemoveAll(controlDir)
			return nil, rcloneFailure(fmt.Sprintf("mount exited (%v): %s", err, log))
		default:
		}
		if time.Now().After(deadline) {
			_ = cmd.Process.Kill()
			keep.Close()
			disk.drop()
			_ = os.Remove(mountPoint)
			_ = os.RemoveAll(controlDir)
			return nil, rcloneFailure("mount timed out: " + log.String())
		}
		time.Sleep(200 * time.Millisecond)
	}
	mounted := &Mounted{cmd: cmd, lifeline: keep, control: newVault(controlSocket, basicAuthorization(htpasswdUser, controlPassword)),
		controlDir: controlDir, mountPoint: mountPoint, cacheDir: cacheDir, cacheDisk: disk, log: log}
	d.mu.Lock()
	d.mounts[id] = mounted
	d.mu.Unlock()
	logf(info, "mounted an encrypted drive")
	return d.summary(drive), nil
}

// Wait until a mount's cache has nothing left to upload; an error saying
// how many files remain after `limit`.
func drain(control *Vault, limit time.Duration) error {
	deadline := time.Now().Add(limit)
	call := func(method string, input any) (map[string]any, error) {
		body, _ := json.Marshal(input)
		ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		response, err := control.request(ctx, "POST", "/"+method, strings.NewReader(string(body)), int64(len(body)),
			map[string]string{"Content-Type": "application/json"})
		if err != nil {
			return nil, err
		}
		defer response.Body.Close()
		var out map[string]any
		err = json.NewDecoder(io.LimitReader(response.Body, 8<<20)).Decode(&out)
		return out, err
	}
	for {
		queue, err := call("vfs/queue", map[string]any{})
		if err != nil {
			return fmt.Errorf("the mount's uploads can't be checked: %v", err)
		}
		items, _ := queue["queue"].([]any)
		for _, each := range items {
			item, _ := each.(map[string]any)
			uploading, _ := item["uploading"].(bool)
			expiry, _ := item["expiry"].(float64)
			if !uploading && expiry > 0 {
				_, _ = call("vfs/queue-set-expiry", map[string]any{"id": item["id"], "expiry": -1e9})
			}
		}
		stats, err := call("vfs/stats", map[string]any{})
		if err != nil {
			return fmt.Errorf("the mount's uploads can't be checked: %v", err)
		}
		cache, _ := stats["diskCache"].(map[string]any)
		count := func(key string) int {
			value, _ := cache[key].(float64)
			return int(value)
		}
		sending, waiting, failed := count("uploadsInProgress"), count("uploadsQueued"), count("erroredFiles")
		if sending+waiting+failed == 0 {
			return nil
		}
		if time.Now().After(deadline) {
			extra := ""
			if failed > 0 {
				extra = fmt.Sprintf(" (%d failed, still being tried)", failed)
			}
			return fail("%d file(s) written to the drive haven't finished uploading%s; it stays mounted so they aren't lost", sending+waiting, extra)
		}
		time.Sleep(250 * time.Millisecond)
	}
}

func (d *Drives) unmount(id string) error {
	d.mu.Lock()
	mounted := d.mounts[id]
	d.mu.Unlock()
	if mounted == nil {
		return nil
	}
	if err := drain(mounted.control, drainLimit); err != nil {
		return err
	}
	d.mu.Lock()
	delete(d.mounts, id)
	d.mu.Unlock()
	takeDown(mounted)
	logf(info, "unmounted an encrypted drive")
	return nil
}

// FUSE's unmounting tool on Linux: fusermount3 (FUSE 3, Fedora's), or
// fusermount where only FUSE 2's is installed.
func fusermount() string {
	if path, err := exec.LookPath("fusermount3"); err == nil {
		return path
	}
	return "fusermount"
}

func forceUnmount(p string) {
	if runtime.GOOS == "darwin" {
		_ = exec.Command("umount", "-f", p).Run()
	} else {
		_ = exec.Command(fusermount(), "-uz", p).Run()
	}
}

func takeDown(mounted *Mounted) {
	var err error
	if runtime.GOOS == "darwin" {
		err = exec.Command("umount", mounted.mountPoint).Run()
	} else {
		err = exec.Command(fusermount(), "-u", mounted.mountPoint).Run()
	}
	if err != nil {
		forceUnmount(mounted.mountPoint)
	}
	// rclone is asked to stop (it uploads what its cache holds); killed only
	// past its own limit.
	if mounted.cmd.Process != nil {
		_ = mounted.cmd.Process.Signal(syscall.SIGTERM)
		done := make(chan struct{})
		go func() {
			_, _ = mounted.cmd.Process.Wait()
			close(done)
		}()
		select {
		case <-done:
		case <-time.After(flushOnExit + 15*time.Second):
			_ = mounted.cmd.Process.Kill()
		}
	}
	mounted.lifeline.Close()
	// The mount's folder goes, and the folder of mounts once nothing's in it
	// (os.Remove leaves a folder that isn't empty).
	_ = os.Remove(mounted.mountPoint)
	_ = os.Remove(filepath.Dir(mounted.mountPoint))
	_ = os.RemoveAll(mounted.controlDir)
	if mounted.cacheDisk != nil {
		mounted.cacheDisk.drop()
	}
	forgetFinderRecents(mounted.mountPoint)
}

// ---- Requests --------------------------------------------------------------

func (d *Drives) keysFrom(raw *VaultKeys) VaultKeys {
	if raw == nil {
		return VaultKeys{}
	}
	return *raw
}

func init() {
	register("drives.list", func(s *Service, _ json.RawMessage) (any, error) {
		drives, err := loadDrives()
		if err != nil {
			return nil, err
		}
		out := make([]any, 0, len(drives))
		for _, drive := range drives {
			out = append(out, s.drives.summary(drive))
		}
		return map[string]any{"drives": out}, nil
	})
	register("drives.access", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			ID string `json:"id"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		socket, authorization, ok := s.drives.access(in.ID)
		if !ok {
			return nil, fail("That drive isn't open")
		}
		return map[string]any{"socket": socket, "authorization": authorization}, nil
	})
	register("drives.add", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Name       string     `json:"name"`
			Storage    Storage    `json:"storage"`
			Keys       *VaultKeys `json:"keys"`
			Passphrase *string    `json:"passphrase"`
			AppFrom    *string    `json:"app_from"`
			Encrypted  *bool      `json:"encrypted"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		if in.Storage.Options == nil {
			in.Storage.Options = map[string]string{}
		}
		if in.AppFrom != nil && *in.AppFrom != "" {
			from, err := s.drives.find(*in.AppFrom)
			if err != nil {
				return nil, err
			}
			app := storedApp(from.Storage)
			if app == nil {
				return nil, fail("%s wasn't signed in with an app of your own", from.Name)
			}
			for k, v := range app {
				in.Storage.Options[k] = v
			}
		}
		encrypted := in.Encrypted == nil || *in.Encrypted
		summary, keys, err := s.drives.add(in.Name, in.Storage, in.Keys, in.Passphrase, encrypted)
		if err != nil {
			return nil, err
		}
		var keysOut any
		if keys != nil {
			keysOut = keys
		}
		return map[string]any{"drive": summary, "keys": keysOut}, nil
	})
	register("drives.open", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			ID   string     `json:"id"`
			Keys *VaultKeys `json:"keys"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		return s.drives.openDrive(in.ID, s.drives.keysFrom(in.Keys))
	})
	register("drives.close", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			ID string `json:"id"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		s.drives.closeDrive(in.ID)
		return map[string]any{}, nil
	})
	register("drives.remove", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			ID string `json:"id"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		return map[string]any{}, s.drives.remove(in.ID)
	})
	register("drives.mount", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			ID   string     `json:"id"`
			Keys *VaultKeys `json:"keys"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		return s.drives.mount(in.ID, s.drives.keysFrom(in.Keys))
	})
	register("drives.unmount", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			ID string `json:"id"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		return map[string]any{}, s.drives.unmount(in.ID)
	})
	register("drives.sign_in", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Backend string            `json:"backend"`
			Cancel  bool              `json:"cancel"`
			App     map[string]string `json:"app"`
			Drive   *string           `json:"drive"`
			AppFrom *string           `json:"app_from"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		if in.Cancel {
			s.drives.cancelSignIn()
			return map[string]any{"token": nil}, nil
		}
		if in.Drive != nil && *in.Drive != "" {
			return map[string]any{"token": nil}, s.drives.signInAgain(*in.Drive)
		}
		app := in.App
		if in.AppFrom != nil && *in.AppFrom != "" {
			from, err := s.drives.find(*in.AppFrom)
			if err != nil {
				return nil, err
			}
			if app = storedApp(from.Storage); app == nil {
				return nil, fail("%s wasn't signed in with an app of your own", from.Name)
			}
		}
		token, err := s.drives.signInTo(in.Backend, app)
		if err != nil {
			return nil, err
		}
		return map[string]any{"token": token}, nil
	})
}
