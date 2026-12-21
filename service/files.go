package main

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
)

// A place, as the app names it: on this computer, or in an opened drive or
// container ("Cloud", service "vault", identified by its id).
type SdPath struct {
	Physical *Physical `json:"Physical,omitempty"`
	Cloud    *Cloud    `json:"Cloud,omitempty"`
}

type Physical struct {
	DeviceSlug string `json:"device_slug"`
	Path       string `json:"path"`
}

type Cloud struct {
	Service    string `json:"service"`
	Identifier string `json:"identifier"`
	Path       string `json:"path"`
}

func (s *Service) local(p string) SdPath {
	return SdPath{Physical: &Physical{DeviceSlug: s.device.Slug, Path: p}}
}

func inVault(id, p string) SdPath {
	return SdPath{Cloud: &Cloud{Service: "vault", Identifier: id, Path: path.Clean("/" + p)}}
}

// A file as the app lists it.
type File struct {
	ID         string  `json:"id"`
	Name       string  `json:"name"`
	Extension  *string `json:"extension"`
	Kind       string  `json:"kind"`
	Size       int64   `json:"size"`
	ModifiedAt string  `json:"modified_at"`
	SdPath     SdPath  `json:"sd_path"`
	Tags       []any   `json:"tags"`
}

// A stable id for what's at a place: the same on every listing.
func stableID(p string) string {
	sum := sha256.Sum256([]byte(p))
	sum[6] = sum[6]&0x0f | 0x50
	sum[8] = sum[8]&0x3f | 0x80
	return fmt.Sprintf("%x-%x-%x-%x-%x", sum[0:4], sum[4:6], sum[6:8], sum[8:10], sum[10:16])
}

func timestamp(t time.Time) string {
	if t.IsZero() {
		return ""
	}
	return t.UTC().Format("2006-01-02T15:04:05.000Z07:00")
}

// The vault's own files, never shown.
func hiddenInVault(name string) bool { return name == vaultMarker }

type Files struct {
	s       *Service
	watcher *Watcher
	// A folder being opened that hasn't answered yet (a privacy prompt
	// nobody answered holds its open): asked again, it says it waits.
	mu      sync.Mutex
	opening map[string]chan struct{}
}

func newFiles(s *Service) *Files {
	f := &Files{s: s, opening: map[string]chan struct{}{}}
	f.watcher = newWatcher(func(dir string) {
		s.events.emit("ResourceChanged", map[string]any{
			"resource_type": "file",
			"resource":      map[string]any{"path": dir},
			"metadata":      nil,
		})
	})
	return f
}

func (f *Files) stopWatching() { f.watcher.stop() }

// How long opening a folder may take before it's said to wait on
// permission.
const readBound = 10 * time.Second

type listing struct {
	Files              []File `json:"files"`
	TotalCount         int    `json:"total_count"`
	HasMore            bool   `json:"has_more"`
	Overlay            []any  `json:"overlay"`
	AwaitingPermission bool   `json:"awaiting_permission"`
	Reading            bool   `json:"reading"`
}

func (f *Files) listLocal(dir string, hidden bool) (listing, error) {
	dir = filepath.Clean(dir)
	out := listing{Files: []File{}, Overlay: []any{}}
	// One open at a time per folder; one that doesn't answer in time is
	// left to answer, and said to wait.
	f.mu.Lock()
	if waiting, busy := f.opening[dir]; busy {
		select {
		case <-waiting:
		default:
			f.mu.Unlock()
			out.AwaitingPermission = true
			return out, nil
		}
	}
	done := make(chan struct{})
	f.opening[dir] = done
	f.mu.Unlock()
	type read struct {
		entries []os.DirEntry
		err     error
	}
	result := make(chan read, 1)
	go func() {
		entries, err := os.ReadDir(dir)
		result <- read{entries, err}
		close(done)
		f.mu.Lock()
		if f.opening[dir] == done {
			delete(f.opening, dir)
		}
		f.mu.Unlock()
	}()
	var r read
	select {
	case r = <-result:
	case <-time.After(readBound):
		logf(warn, "a folder didn't open within %ds; it waits on permission", int(readBound.Seconds()))
		out.AwaitingPermission = true
		return out, nil
	}
	if r.err != nil && len(r.entries) == 0 {
		return out, unreadableFolder(r.err)
	}
	for _, entry := range r.entries {
		name := entry.Name()
		info, err := entry.Info()
		if err != nil {
			continue
		}
		if !hidden && (strings.HasPrefix(name, ".") || hiddenFlag(info)) {
			continue
		}
		p := filepath.Join(dir, name)
		kind := "File"
		switch {
		case info.Mode()&fs.ModeSymlink != 0:
			kind = "Symlink"
		case info.IsDir():
			kind = "Directory"
		}
		size := info.Size()
		if kind == "Directory" {
			size = 0
		}
		out.Files = append(out.Files, File{
			ID: stableID(p), Name: name, Kind: kind, Size: size,
			ModifiedAt: timestamp(info.ModTime()), SdPath: f.s.local(p), Tags: []any{},
		})
	}
	out.TotalCount = len(out.Files)
	f.watcher.watch(dir)
	return out, nil
}

// Why a folder can't be read, as the person reads it.
func unreadableFolder(err error) error {
	switch {
	case errors.Is(err, fs.ErrNotExist):
		return fail("Invalid input: This folder no longer exists.")
	case errors.Is(err, syscall.ENOTDIR):
		return fail("Invalid input: This isn't a folder.")
	case errors.Is(err, syscall.EACCES):
		return fail("Invalid input: You don't have permission to open this folder.")
	case errors.Is(err, syscall.EPERM):
		return fail("Invalid input: PrivateDrive isn't allowed to open this folder. Allow it in System Settings › Privacy & Security › Files and Folders (or Full Disk Access).")
	}
	return fail("Invalid input: The folder can't be read: %v", err)
}

func (s *Service) listVault(id, p string, hidden bool) (listing, error) {
	out := listing{Files: []File{}, Overlay: []any{}}
	vault := s.drives.vault(id)
	if vault == nil {
		return out, fail("That drive isn't open")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Minute)
	defer cancel()
	entries, err := vault.list(ctx, p)
	if err != nil {
		return out, err
	}
	if entries == nil {
		if p == "/" || p == "" {
			return out, nil
		}
		return out, fail("Invalid input: This folder no longer exists.")
	}
	for _, entry := range entries {
		if hiddenInVault(entry.Name) || (!hidden && strings.HasPrefix(entry.Name, ".")) {
			continue
		}
		kind := "File"
		size := entry.Size
		if entry.Directory {
			kind, size = "Directory", 0
		}
		out.Files = append(out.Files, File{
			ID: stableID(id + ":" + entry.Path), Name: entry.Name, Kind: kind, Size: size,
			ModifiedAt: timestamp(entry.Modified), SdPath: inVault(id, entry.Path), Tags: []any{},
		})
	}
	out.TotalCount = len(out.Files)
	return out, nil
}

// `name` for the first try, then "stem 2.ext", "stem 3.ext"… as Finder
// names copies.
func numbered(name string, attempt int) string {
	if attempt <= 1 {
		return name
	}
	ext := path.Ext(name)
	if ext == name || strings.HasPrefix(name, ".") && strings.Count(name, ".") == 1 {
		ext = ""
	}
	return fmt.Sprintf("%s %d%s", strings.TrimSuffix(name, ext), attempt, ext)
}

// A copy's name when the original's is taken in its new folder: "name
// (1).ext", "name (2).ext"…
func copyName(name string, attempt int) string {
	if attempt <= 1 {
		return name
	}
	if dot := strings.LastIndex(name, "."); dot >= 0 {
		return fmt.Sprintf("%s (%d)%s", name[:dot], attempt-1, name[dot:])
	}
	return fmt.Sprintf("%s (%d)", name, attempt-1)
}

// A name for something new in a folder: plain, no "/", not "." or "..".
func checkName(name string) error {
	if name == "" || name == "." || name == ".." || strings.ContainsAny(name, "/\x00") {
		return fail("Invalid input: “%s” can't be a name", name)
	}
	return nil
}

const nameAttempts = 1000

// A free name like `name` in a folder on this computer: made with `make`,
// which fails with fs.ErrExist when it's taken.
func firstFreeLocal(dir, name string, make func(string) error) (string, error) {
	for attempt := 1; attempt <= nameAttempts; attempt++ {
		candidate := filepath.Join(dir, numbered(name, attempt))
		err := make(candidate)
		if err == nil {
			return candidate, nil
		}
		if !errors.Is(err, fs.ErrExist) {
			return "", err
		}
	}
	return "", fail("Invalid input: No free name like %s in that folder", name)
}

// The same in an opened drive.
func firstFreeVault(ctx context.Context, vault *Vault, dir, name string) (string, error) {
	for attempt := 1; attempt <= nameAttempts; attempt++ {
		candidate := path.Join(dir, numbered(name, attempt))
		found, err := vault.stat(ctx, candidate)
		if err != nil {
			return "", err
		}
		if found == nil {
			return candidate, nil
		}
	}
	return "", fail("Invalid input: No free name like %s in that folder", name)
}

func init() {
	register("files.directory_listing", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Path          SdPath `json:"path"`
			IncludeHidden bool   `json:"include_hidden"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		switch {
		case in.Path.Physical != nil:
			return s.files.listLocal(in.Path.Physical.Path, in.IncludeHidden)
		case in.Path.Cloud != nil:
			return s.listVault(in.Path.Cloud.Identifier, in.Path.Cloud.Path, in.IncludeHidden)
		}
		return nil, fail("Invalid input: no path")
	})

	register("files.createFolder", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Parent SdPath `json:"parent"`
			Name   string `json:"name"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		if err := checkName(in.Name); err != nil {
			return nil, err
		}
		if in.Parent.Cloud != nil {
			vault := s.drives.vault(in.Parent.Cloud.Identifier)
			if vault == nil {
				return nil, fail("That drive isn't open")
			}
			ctx, cancel := context.WithTimeout(context.Background(), time.Minute)
			defer cancel()
			target, err := firstFreeVault(ctx, vault, in.Parent.Cloud.Path, in.Name)
			if err != nil {
				return nil, err
			}
			if err := vault.mkdir(ctx, target); err != nil {
				return nil, err
			}
			return map[string]any{"path": inVault(in.Parent.Cloud.Identifier, target)}, nil
		}
		if in.Parent.Physical == nil {
			return nil, fail("Invalid input: no folder")
		}
		made, err := firstFreeLocal(in.Parent.Physical.Path, in.Name, func(p string) error { return os.Mkdir(p, 0o755) })
		if err != nil {
			return nil, failIO(err)
		}
		return map[string]any{"path": s.local(made)}, nil
	})

	register("files.createFile", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Parent SdPath `json:"parent"`
			Name   string `json:"name"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		if err := checkName(in.Name); err != nil {
			return nil, err
		}
		if in.Parent.Cloud != nil {
			vault := s.drives.vault(in.Parent.Cloud.Identifier)
			if vault == nil {
				return nil, fail("That drive isn't open")
			}
			ctx, cancel := context.WithTimeout(context.Background(), time.Minute)
			defer cancel()
			target, err := firstFreeVault(ctx, vault, in.Parent.Cloud.Path, in.Name)
			if err != nil {
				return nil, err
			}
			if err := vault.put(ctx, target, nil, 0); err != nil {
				return nil, err
			}
			return map[string]any{"path": inVault(in.Parent.Cloud.Identifier, target)}, nil
		}
		if in.Parent.Physical == nil {
			return nil, fail("Invalid input: no folder")
		}
		made, err := firstFreeLocal(in.Parent.Physical.Path, in.Name, func(p string) error {
			file, err := os.OpenFile(p, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o644)
			if err == nil {
				err = file.Close()
			}
			return err
		})
		if err != nil {
			return nil, failIO(err)
		}
		return map[string]any{"path": s.local(made)}, nil
	})

	register("files.rename", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Target  SdPath `json:"target"`
			NewName string `json:"new_name"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		if err := checkName(in.NewName); err != nil {
			return nil, err
		}
		if in.Target.Physical == nil {
			return nil, fail("Invalid input: not a file on this computer")
		}
		from := filepath.Clean(in.Target.Physical.Path)
		to := filepath.Join(filepath.Dir(from), in.NewName)
		if to == from {
			return map[string]any{"path": s.local(to)}, nil
		}
		// Only a change of case may land on the name itself.
		if _, err := os.Lstat(to); err == nil && !strings.EqualFold(to, from) {
			return nil, fail("Invalid input: “%s” is taken in that folder", in.NewName)
		}
		if err := os.Rename(from, to); err != nil {
			return nil, failIO(err)
		}
		return map[string]any{"path": s.local(to)}, nil
	})

	register("files.delete", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Targets struct {
				Paths []SdPath `json:"paths"`
			} `json:"targets"`
			Permanent bool `json:"permanent"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		var paths []string
		for _, target := range in.Targets.Paths {
			if target.Physical == nil {
				return nil, fail("Invalid input: not a file on this computer")
			}
			paths = append(paths, filepath.Clean(target.Physical.Path))
		}
		id := s.jobs.start("delete", map[string]any{"items": len(paths)}, func(ctx context.Context, job *Job) (any, error) {
			for i, p := range paths {
				if ctx.Err() != nil {
					return nil, errStopped
				}
				var err error
				if in.Permanent {
					err = os.RemoveAll(p)
				} else {
					err = moveToTrash(p)
				}
				if err != nil {
					return nil, fail("Couldn’t delete %s: %v", filepath.Base(p), err)
				}
				job.progress(i+1, len(paths), 0, 0, false)
			}
			job.progress(len(paths), len(paths), 0, 0, true)
			return map[string]any{"deleted": len(paths)}, nil
		})
		return receipt(id, "delete"), nil
	})

	register("files.copy", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Sources struct {
				Paths []SdPath `json:"paths"`
			} `json:"sources"`
			Destination        SdPath `json:"destination"`
			Overwrite          bool   `json:"overwrite"`
			PreserveTimestamps bool   `json:"preserve_timestamps"`
			MoveFiles          bool   `json:"move_files"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		if in.Destination.Physical == nil {
			return nil, fail("Invalid input: copies into a drive go through it (files.vaultTransfer)")
		}
		destination := filepath.Clean(in.Destination.Physical.Path)
		var sources []string
		for _, source := range in.Sources.Paths {
			if source.Physical == nil {
				return nil, fail("Invalid input: copies out of a drive go through it (files.vaultTransfer)")
			}
			p := filepath.Clean(source.Physical.Path)
			if destination == p || strings.HasPrefix(destination, p+string(filepath.Separator)) {
				return nil, fail("Invalid input: a folder can't be copied into itself")
			}
			sources = append(sources, p)
		}
		name := ""
		if len(sources) == 1 {
			name = filepath.Base(sources[0])
		}
		id := s.jobs.start("file_copy", map[string]any{"name": name, "items": len(sources), "moving": in.MoveFiles},
			func(ctx context.Context, job *Job) (any, error) {
				return copyLocal(ctx, job, sources, destination, in.MoveFiles, in.Overwrite)
			})
		return receipt(id, "file_copy"), nil
	})

	register("files.writeText", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Path             SdPath  `json:"path"`
			Contents         string  `json:"contents"`
			ExpectedModified *string `json:"expected_modified"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		var expected *time.Time
		if in.ExpectedModified != nil && *in.ExpectedModified != "" {
			t, err := time.Parse(time.RFC3339, *in.ExpectedModified)
			if err != nil {
				return nil, fail("Invalid input: %v", err)
			}
			expected = &t
		}
		changed := func(modified time.Time) bool {
			return expected != nil && modified.Unix() != expected.Unix()
		}
		if in.Path.Cloud != nil {
			vault := s.drives.vault(in.Path.Cloud.Identifier)
			if vault == nil {
				return nil, fail("That drive isn't open")
			}
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Minute)
			defer cancel()
			now, err := vault.stat(ctx, in.Path.Cloud.Path)
			if err != nil {
				return nil, err
			}
			if now == nil {
				return nil, fail("Invalid input: The file is gone")
			}
			if changed(now.Modified) {
				return nil, fail("The file changed on disk since it was opened")
			}
			if err := vault.put(ctx, in.Path.Cloud.Path, strings.NewReader(in.Contents), int64(len(in.Contents))); err != nil {
				return nil, err
			}
			after, err := vault.stat(ctx, in.Path.Cloud.Path)
			if err != nil || after == nil {
				return map[string]any{"modified": timestamp(time.Now()), "size": len(in.Contents)}, nil
			}
			return map[string]any{"modified": after.Modified.UTC().Format(time.RFC3339), "size": after.Size}, nil
		}
		if in.Path.Physical == nil {
			return nil, fail("Invalid input: no file")
		}
		p := in.Path.Physical.Path
		info, err := os.Stat(p)
		if err != nil {
			return nil, failIO(err)
		}
		if changed(info.ModTime()) {
			return nil, fail("The file changed on disk since it was opened")
		}
		if err := os.WriteFile(p, []byte(in.Contents), info.Mode().Perm()); err != nil {
			return nil, failIO(err)
		}
		after, err := os.Stat(p)
		if err != nil {
			return nil, failIO(err)
		}
		return map[string]any{"modified": after.ModTime().UTC().Format(time.RFC3339), "size": after.Size()}, nil
	})
}

// A file system error, said plainly.
func failIO(err error) error {
	switch {
	case errors.Is(err, fs.ErrNotExist):
		return fail("Invalid input: It isn't there any more")
	case errors.Is(err, fs.ErrExist):
		return fail("Invalid input: That name is taken")
	case errors.Is(err, syscall.EACCES), errors.Is(err, syscall.EPERM):
		return fail("Invalid input: Permission denied")
	case errors.Is(err, syscall.ENOSPC):
		return fail("The disk is full")
	}
	return err
}

// Copy (or move) `sources` into `destination` on this computer, numbering
// names that are taken.
func copyLocal(ctx context.Context, job *Job, sources []string, destination string, moving, overwrite bool) (any, error) {
	var total int64
	items := 0
	for _, source := range sources {
		_ = filepath.WalkDir(source, func(p string, d fs.DirEntry, err error) error {
			if err != nil {
				return nil
			}
			items++
			if d.Type().IsRegular() {
				if info, err := d.Info(); err == nil {
					total += info.Size()
				}
			}
			return nil
		})
	}
	var done int64
	doneItems := 0
	buffer := make([]byte, 1<<20)
	tick := func(n int64) {
		done += n
		job.progress(doneItems, items, done, total, false)
	}
	var copyTree func(from, to string) error
	copyTree = func(from, to string) error {
		if ctx.Err() != nil {
			return errStopped
		}
		info, err := os.Lstat(from)
		if err != nil {
			return err
		}
		doneItems++
		switch {
		case info.Mode()&fs.ModeSymlink != 0:
			link, err := os.Readlink(from)
			if err != nil {
				return err
			}
			return os.Symlink(link, to)
		case info.IsDir():
			if err := os.Mkdir(to, info.Mode().Perm()|0o700); err != nil && !(overwrite && errors.Is(err, fs.ErrExist)) {
				return err
			}
			entries, err := os.ReadDir(from)
			if err != nil {
				return err
			}
			for _, entry := range entries {
				if err := copyTree(filepath.Join(from, entry.Name()), filepath.Join(to, entry.Name())); err != nil {
					return err
				}
			}
			_ = os.Chtimes(to, info.ModTime(), info.ModTime())
			return nil
		case info.Mode().IsRegular():
			in, err := os.Open(from)
			if err != nil {
				return err
			}
			defer in.Close()
			flags := os.O_WRONLY | os.O_CREATE | os.O_EXCL
			if overwrite {
				flags = os.O_WRONLY | os.O_CREATE | os.O_TRUNC
			}
			out, err := os.OpenFile(to, flags, info.Mode().Perm())
			if err != nil {
				return err
			}
			_, err = copyCounting(ctx, out, in, buffer, tick)
			if closeErr := out.Close(); err == nil {
				err = closeErr
			}
			if err != nil {
				_ = os.Remove(to)
				return err
			}
			_ = os.Chtimes(to, info.ModTime(), info.ModTime())
			return nil
		}
		return nil // sockets, devices: not copied
	}
	var made []string
	for _, source := range sources {
		name := filepath.Base(source)
		var target string
		for attempt := 1; ; attempt++ {
			target = filepath.Join(destination, copyName(name, attempt))
			if overwrite {
				break
			}
			if _, err := os.Lstat(target); errors.Is(err, fs.ErrNotExist) {
				break
			}
			if attempt > nameAttempts {
				return nil, fail("No free name like %s in that folder", name)
			}
		}
		if moving {
			// Within one disk a move is a rename.
			if err := os.Rename(source, target); err == nil {
				made = append(made, target)
				doneItems++
				job.progress(doneItems, items, done, total, false)
				continue
			} else if !errors.Is(err, syscall.EXDEV) {
				return nil, fail("Couldn’t move %s: %v", name, err)
			}
		}
		if err := copyTree(source, target); err != nil {
			if errors.Is(err, errStopped) {
				_ = os.RemoveAll(target)
				return nil, errStopped
			}
			return nil, fail("Couldn’t copy %s: %v", name, err)
		}
		if moving {
			if err := os.RemoveAll(source); err != nil {
				return nil, fail("Copied %s, but couldn’t remove the original: %v", name, err)
			}
		}
		made = append(made, target)
	}
	job.progress(items, items, total, total, true)
	return map[string]any{"copied": len(made)}, nil
}

// io.Copy that stops when `ctx` does and counts what it copies.
func copyCounting(ctx context.Context, out io.Writer, in io.Reader, buffer []byte, tick func(int64)) (int64, error) {
	var written int64
	for {
		if ctx.Err() != nil {
			return written, errStopped
		}
		n, err := in.Read(buffer)
		if n > 0 {
			if _, werr := out.Write(buffer[:n]); werr != nil {
				return written, werr
			}
			written += int64(n)
			tick(int64(n))
		}
		if err == io.EOF {
			return written, nil
		}
		if err != nil {
			return written, err
		}
	}
}
