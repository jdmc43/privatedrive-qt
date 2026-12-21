package main

import (
	"fmt"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"time"
)

func hiddenFlag(os.FileInfo) bool { return false }

// Move `path` to the person's trash (the freedesktop.org Trash
// specification: files/ and its info/ record), so it can be restored.
func moveToTrash(path string) error {
	data := os.Getenv("XDG_DATA_HOME")
	if data == "" {
		home, err := os.UserHomeDir()
		if err != nil {
			return err
		}
		data = filepath.Join(home, ".local", "share")
	}
	trash := filepath.Join(data, "Trash")
	for _, dir := range []string{"files", "info"} {
		if err := os.MkdirAll(filepath.Join(trash, dir), 0o700); err != nil {
			return err
		}
	}
	name := filepath.Base(path)
	for attempt := 1; attempt <= nameAttempts; attempt++ {
		candidate := numbered(name, attempt)
		info, err := os.OpenFile(filepath.Join(trash, "info", candidate+".trashinfo"), os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
		if err != nil {
			continue
		}
		escaped := (&url.URL{Path: path}).EscapedPath()
		_, _ = fmt.Fprintf(info, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", escaped, time.Now().Format("2006-01-02T15:04:05"))
		_ = info.Close()
		if err := os.Rename(path, filepath.Join(trash, "files", candidate)); err != nil {
			_ = os.Remove(filepath.Join(trash, "info", candidate+".trashinfo"))
			if strings.Contains(err.Error(), "cross-device") {
				return fmt.Errorf("it's on another disk than the trash")
			}
			return err
		}
		return nil
	}
	return fmt.Errorf("no room in the trash for %s", name)
}
