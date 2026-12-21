package main

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
)

// A memory disk for one mount's cache, the only one this service makes:
// a RAM disk formatted HFS+, mounted in a new private folder of this
// user's temporary folder, and detached (by its device) when the mount is
// taken down. Its folder is locked while in use, so a later session
// clearing leftovers leaves it alone.
type cacheDisk struct {
	path   string
	device string
	lock   *os.File
}

func run(program string, args ...string) (string, error) {
	out, err := exec.Command(program, args...).CombinedOutput()
	if err != nil {
		return "", fmt.Errorf("%s: %v: %s", program, err, strings.TrimSpace(string(out)))
	}
	return string(out), nil
}

func newCacheDisk(userTemp string, bytes int64) (*cacheDisk, error) {
	path, err := os.MkdirTemp(userTemp, "pd-cache-")
	if err != nil {
		return nil, err
	}
	out, err := run("hdiutil", "attach", "-nomount", fmt.Sprintf("ram://%d", (bytes+511)/512))
	fields := strings.Fields(out)
	if err != nil || len(fields) == 0 || !strings.HasPrefix(fields[0], "/dev/disk") {
		_ = os.Remove(path)
		if err == nil {
			err = fmt.Errorf("hdiutil attached no device")
		}
		return nil, err
	}
	disk := &cacheDisk{path: path, device: fields[0]}
	if _, err := run("newfs_hfs", "-v", "PrivateDrive Cache", strings.Replace(disk.device, "/dev/disk", "/dev/rdisk", 1)); err != nil {
		disk.drop()
		return nil, err
	}
	if _, err := run("diskutil", "mount", "-mountOptions", "nobrowse,noatime,nosuid,nodev", "-mountPoint", path, disk.device); err != nil {
		disk.drop()
		return nil, err
	}
	_ = os.Chmod(path, 0o700)
	if !isMountPoint(path) {
		disk.drop()
		return nil, fmt.Errorf("the cache disk didn't mount")
	}
	if lock, err := os.Open(path); err == nil && syscall.Flock(int(lock.Fd()), syscall.LOCK_EX|syscall.LOCK_NB) == nil {
		disk.lock = lock
	}
	_ = os.MkdirAll(filepath.Join(path, "rclone"), 0o700)
	logf(info, "made a memory disk for a mount's cache")
	return disk, nil
}

func (d *cacheDisk) drop() {
	if d.lock != nil {
		d.lock.Close()
	}
	// This disk by its device, never by a path something else could be
	// mounted at now.
	if _, err := run("hdiutil", "detach", d.device, "-force"); err != nil {
		logf(warn, "could not detach a mount's cache disk: %v", err)
	}
	_ = os.Remove(d.path)
}
