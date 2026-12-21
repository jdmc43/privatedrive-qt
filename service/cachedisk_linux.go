package main

import (
	"os"
	"path/filepath"
)

// A mount's cache on Linux: a private folder in the session's runtime
// directory, which is memory (tmpfs).
type cacheDisk struct {
	path string
	lock *os.File
}

func newCacheDisk(_ string, _ int64) (*cacheDisk, error) {
	base := os.Getenv("XDG_RUNTIME_DIR")
	if base == "" {
		base = "/dev/shm"
	}
	path, err := os.MkdirTemp(base, "pd-cache-")
	if err != nil {
		return nil, err
	}
	_ = os.MkdirAll(filepath.Join(path, "rclone"), 0o700)
	return &cacheDisk{path: path}, nil
}

func (d *cacheDisk) drop() { _ = os.RemoveAll(d.path) }
