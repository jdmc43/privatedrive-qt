package main

// # Copying and moving with opened drives
//
// files.vaultTransfer copies or moves into, out of and within opened drives:
//
//   - Within one drive, rclone copies or moves on its side; no bytes pass
//     through here.
//   - Between this computer and a drive, or two drives, files stream
//     through, nothing buffered whole; a download is written beside its
//     destination (a hidden ".sd-<name>.sdpart") and renamed into place once
//     complete.
//   - A name taken in the destination gets a number, as Finder does.
//   - Moving deletes a source only once its copy holds it whole and the
//     source hasn't changed since the transfer began.

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"strings"
	"time"
)

// A place a transfer reads or writes: on this computer, or in a drive.
type Place struct {
	vault *Vault
	drive string // the drive or container's id, in a drive
	path  string // a local path, or a path in the drive
}

func (p Place) inDrive() bool { return p.vault != nil }

func (p Place) child(name string) Place {
	if p.inDrive() {
		return Place{p.vault, p.drive, path.Join(p.path, name)}
	}
	return Place{nil, "", filepath.Join(p.path, name)}
}

func (p Place) name() string {
	if p.inDrive() {
		return path.Base(p.path)
	}
	return filepath.Base(p.path)
}

type placeInfo struct {
	exists, dir bool
	size        int64
	modified    time.Time
}

func (p Place) stat(ctx context.Context) (placeInfo, error) {
	if p.inDrive() {
		entry, err := p.vault.stat(ctx, p.path)
		if err != nil || entry == nil {
			return placeInfo{}, err
		}
		return placeInfo{true, entry.Directory, entry.Size, entry.Modified}, nil
	}
	info, err := os.Lstat(p.path)
	if errors.Is(err, fs.ErrNotExist) {
		return placeInfo{}, nil
	}
	if err != nil {
		return placeInfo{}, err
	}
	return placeInfo{true, info.IsDir(), info.Size(), info.ModTime()}, nil
}

type childInfo struct {
	name     string
	dir      bool
	size     int64
	modified time.Time
}

func (p Place) list(ctx context.Context) ([]childInfo, error) {
	var out []childInfo
	if p.inDrive() {
		entries, err := p.vault.list(ctx, p.path)
		if err != nil {
			return nil, err
		}
		for _, entry := range entries {
			if hiddenInVault(entry.Name) {
				continue
			}
			out = append(out, childInfo{entry.Name, entry.Directory, entry.Size, entry.Modified})
		}
		return out, nil
	}
	entries, err := os.ReadDir(p.path)
	if err != nil {
		return nil, err
	}
	for _, entry := range entries {
		info, err := entry.Info()
		if err != nil || !(info.IsDir() || info.Mode().IsRegular()) {
			continue // links, sockets, devices: not transferred
		}
		out = append(out, childInfo{entry.Name(), info.IsDir(), info.Size(), info.ModTime()})
	}
	return out, nil
}

func (p Place) mkdir(ctx context.Context) error {
	if p.inDrive() {
		return p.vault.mkdir(ctx, p.path)
	}
	return os.Mkdir(p.path, 0o755)
}

func (p Place) remove(ctx context.Context) error {
	if p.inDrive() {
		return p.vault.remove(ctx, p.path)
	}
	return os.RemoveAll(p.path)
}

// `name`, then "stem 2.ext", "stem 3.ext"… until one is free in `folder`
// and not already given out in this transfer (`taken`).
func freeName(ctx context.Context, folder Place, name string, taken map[string]bool) (Place, error) {
	for attempt := 1; attempt < nameAttempts; attempt++ {
		candidate := name
		if attempt > 1 {
			if dot := strings.LastIndex(name, "."); dot > 0 {
				candidate = fmt.Sprintf("%s %d%s", name[:dot], attempt, name[dot:])
			} else {
				candidate = fmt.Sprintf("%s %d", name, attempt)
			}
		}
		place := folder.child(candidate)
		info, err := place.stat(ctx)
		if err != nil {
			return Place{}, err
		}
		if !taken[candidate] && !info.exists {
			taken[candidate] = true
			return place, nil
		}
	}
	return Place{}, fail("No free name like %s there", name)
}

func (s *Service) placeOf(p SdPath) (Place, error) {
	switch {
	case p.Physical != nil:
		return Place{path: filepath.Clean(p.Physical.Path)}, nil
	case p.Cloud != nil:
		vault := s.drives.vault(p.Cloud.Identifier)
		if vault == nil {
			return Place{}, fail("That drive isn't open")
		}
		return Place{vault, p.Cloud.Identifier, path.Clean("/" + p.Cloud.Path)}, nil
	}
	return Place{}, fail("Invalid input: no path")
}

// A transfer's totals: files and bytes, for its progress.
func measure(ctx context.Context, from Place, dir bool, size int64) (int, int64, error) {
	if !dir {
		return 1, size, nil
	}
	children, err := from.list(ctx)
	if err != nil {
		return 0, 0, err
	}
	items, bytes := 1, int64(0)
	for _, child := range children {
		if ctx.Err() != nil {
			return 0, 0, errStopped
		}
		n, b, err := measure(ctx, from.child(child.name), child.dir, child.size)
		if err != nil {
			return 0, 0, err
		}
		items += n
		bytes += b
	}
	return items, bytes, nil
}

type transfer struct {
	ctx       context.Context
	job       *Job
	items     int
	itemsDone int
	bytes     int64
	bytesDone int64
	buffer    []byte
}

func (t *transfer) tick(n int64) {
	t.bytesDone += n
	t.job.progress(t.itemsDone, t.items, t.bytesDone, t.bytes, false)
}

// Copy one file, streamed.
func (t *transfer) copyFile(from, to Place, size int64, modified time.Time) error {
	if from.inDrive() && to.inDrive() && from.drive == to.drive {
		return from.vault.copy(t.ctx, from.path, to.path)
	}
	var reader io.ReadCloser
	if from.inDrive() {
		body, length, err := from.vault.get(t.ctx, from.path)
		if err != nil {
			return err
		}
		reader = body
		if length >= 0 {
			size = length
		}
	} else {
		file, err := os.Open(from.path)
		if err != nil {
			return err
		}
		reader = file
	}
	defer reader.Close()
	counted := &countingReader{reader: reader, ctx: t.ctx, tick: t.tick}
	if to.inDrive() {
		return to.vault.put(t.ctx, to.path, counted, size)
	}
	// Beside its destination until complete, then into place.
	partial := filepath.Join(filepath.Dir(to.path), ".sd-"+filepath.Base(to.path)+".sdpart")
	out, err := os.OpenFile(partial, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o644)
	if err != nil {
		return err
	}
	_, err = io.CopyBuffer(out, counted, t.buffer)
	if closeErr := out.Close(); err == nil {
		err = closeErr
	}
	if err == nil {
		if _, statErr := os.Lstat(to.path); statErr == nil {
			err = fmt.Errorf("%s appeared while it was being copied", filepath.Base(to.path))
		}
	}
	if err == nil {
		err = os.Rename(partial, to.path)
	}
	if err != nil {
		_ = os.Remove(partial)
		return err
	}
	if !modified.IsZero() {
		_ = os.Chtimes(to.path, modified, modified)
	}
	return nil
}

type countingReader struct {
	reader io.Reader
	ctx    context.Context
	tick   func(int64)
}

func (c *countingReader) Read(p []byte) (int, error) {
	if c.ctx.Err() != nil {
		return 0, errStopped
	}
	n, err := c.reader.Read(p)
	if n > 0 {
		c.tick(int64(n))
	}
	return n, err
}

func (t *transfer) copyTree(from, to Place, dir bool, size int64, modified time.Time) error {
	if t.ctx.Err() != nil {
		return errStopped
	}
	if !dir {
		err := t.copyFile(from, to, size, modified)
		t.itemsDone++
		return err
	}
	if err := to.mkdir(t.ctx); err != nil {
		return err
	}
	t.itemsDone++
	children, err := from.list(t.ctx)
	if err != nil {
		return err
	}
	for _, child := range children {
		if err := t.copyTree(from.child(child.name), to.child(child.name), child.dir, child.size, child.modified); err != nil {
			return err
		}
	}
	return nil
}

// Whether `to` holds all of `from`, unchanged since `since`: then moving
// may delete `from`.
func copyHolds(ctx context.Context, from, to Place, since time.Time) (bool, error) {
	a, err := from.stat(ctx)
	if err != nil {
		return false, err
	}
	b, err := to.stat(ctx)
	if err != nil || !b.exists || a.dir != b.dir {
		return false, err
	}
	if !a.dir {
		return a.size == b.size && (from.inDrive() || !a.modified.After(since)), nil
	}
	children, err := from.list(ctx)
	if err != nil {
		return false, err
	}
	for _, child := range children {
		holds, err := copyHolds(ctx, from.child(child.name), to.child(child.name), since)
		if err != nil || !holds {
			return false, err
		}
	}
	return true, nil
}

func (s *Service) driveName(id string) string {
	s.drives.mu.Lock()
	defer s.drives.mu.Unlock()
	if serving := s.drives.open[id]; serving != nil {
		return serving.name
	}
	return s.drives.containers.name(id)
}

func (s *Service) vaultTransfer(sources []SdPath, destination SdPath, moving bool) (any, error) {
	to, err := s.placeOf(destination)
	if err != nil {
		return nil, err
	}
	var from []Place
	for _, source := range sources {
		place, err := s.placeOf(source)
		if err != nil {
			return nil, err
		}
		if place.inDrive() == to.inDrive() && place.drive == to.drive {
			inside := place.path == to.path || strings.HasPrefix(to.path, strings.TrimSuffix(place.path, "/")+"/")
			if inside {
				return nil, fail("Invalid input: a folder can't go into itself")
			}
		}
		from = append(from, place)
	}
	direction, drive := "", ""
	switch {
	case !from[0].inDrive() && to.inDrive():
		direction, drive = "upload", s.driveName(to.drive)
	case from[0].inDrive() && !to.inDrive():
		direction, drive = "download", s.driveName(from[0].drive)
	case to.inDrive():
		drive = s.driveName(to.drive)
	}
	name := ""
	if len(from) == 1 {
		name = from[0].name()
	}
	metadata := map[string]any{"name": name, "items": len(from), "drive": drive, "direction": direction, "moving": moving}
	_, output, err := s.jobs.runAndWait("vault_transfer", metadata, func(ctx context.Context, job *Job) (any, error) {
		since := time.Now()
		t := &transfer{ctx: ctx, job: job, buffer: make([]byte, 1<<20)}
		type step struct {
			from, to Place
			info     placeInfo
		}
		var steps []step
		taken := map[string]bool{}
		for _, source := range from {
			info, err := source.stat(ctx)
			if err != nil {
				return nil, err
			}
			if !info.exists {
				return nil, fail("Invalid input: %s isn't there any more", source.name())
			}
			target, err := freeName(ctx, to, source.name(), taken)
			if err != nil {
				return nil, err
			}
			steps = append(steps, step{source, target, info})
			// Within one drive it's rclone's to do: no bytes counted here.
			if !(source.inDrive() && to.inDrive() && source.drive == to.drive) {
				items, bytes, err := measure(ctx, source, info.dir, info.size)
				if err != nil {
					return nil, err
				}
				t.items += items
				t.bytes += bytes
			} else {
				t.items++
			}
		}
		job.progress(0, t.items, 0, t.bytes, true)
		kept := 0
		for _, each := range steps {
			if each.from.inDrive() && to.inDrive() && each.from.drive == to.drive {
				var err error
				if moving {
					err = each.from.vault.move(ctx, each.from.path, each.to.path, false)
				} else {
					err = each.from.vault.copy(ctx, each.from.path, each.to.path)
				}
				if err != nil {
					return nil, err
				}
				t.itemsDone++
				job.progress(t.itemsDone, t.items, t.bytesDone, t.bytes, false)
				continue
			}
			if err := t.copyTree(each.from, each.to, each.info.dir, each.info.size, each.info.modified); err != nil {
				if errors.Is(err, errStopped) || ctx.Err() != nil {
					_ = each.to.remove(context.Background())
					return nil, errStopped
				}
				_ = each.to.remove(context.Background())
				return nil, fmt.Errorf("Transfer failed: %v", err)
			}
			if moving {
				holds, err := copyHolds(ctx, each.from, each.to, since)
				if err != nil {
					return nil, err
				}
				if !holds {
					kept++
					continue
				}
				if err := each.from.remove(ctx); err != nil {
					return nil, fmt.Errorf("Copied %s, but couldn’t remove the original: %v", each.from.name(), err)
				}
			}
		}
		job.progress(t.items, t.items, t.bytes, t.bytes, true)
		if kept > 0 {
			return nil, fail("Copied, but kept %d original(s) that changed during the move", kept)
		}
		return map[string]any{"transferred": len(steps)}, nil
	})
	return output, err
}

func init() {
	register("files.vaultTransfer", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Sources     []SdPath `json:"sources"`
			Destination SdPath   `json:"destination"`
			MoveFiles   bool     `json:"move_files"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		if len(in.Sources) == 0 {
			return nil, fail("Invalid input: nothing to copy")
		}
		return s.vaultTransfer(in.Sources, in.Destination, in.MoveFiles)
	})

	register("files.vaultDelete", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Paths        []SdPath `json:"paths"`
			InBackground bool     `json:"in_background"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		var places []Place
		for _, p := range in.Paths {
			place, err := s.placeOf(p)
			if err != nil {
				return nil, err
			}
			if !place.inDrive() || place.path == "/" {
				return nil, fail("Invalid input: only files in a drive are deleted this way")
			}
			places = append(places, place)
		}
		if len(places) == 0 {
			return map[string]any{"deleted": 0, "job_id": nil}, nil
		}
		name := ""
		if len(places) == 1 {
			name = places[0].name()
		}
		metadata := map[string]any{"name": name, "items": len(places), "drive": s.driveName(places[0].drive)}
		run := func(ctx context.Context, job *Job) (any, error) {
			for i, place := range places {
				if ctx.Err() != nil {
					return nil, errStopped
				}
				if err := place.remove(ctx); err != nil {
					return nil, fmt.Errorf("Couldn’t delete %s: %v", place.name(), err)
				}
				job.progress(i+1, len(places), 0, 0, false)
			}
			job.progress(len(places), len(places), 0, 0, true)
			return map[string]any{"deleted": len(places)}, nil
		}
		if in.InBackground {
			id := s.jobs.start("vault_delete", metadata, run)
			return map[string]any{"deleted": 0, "job_id": id}, nil
		}
		id, _, err := s.jobs.runAndWait("vault_delete", metadata, run)
		if err != nil {
			return nil, err
		}
		return map[string]any{"deleted": len(places), "job_id": id}, nil
	})

	register("files.vaultRename", func(s *Service, input json.RawMessage) (any, error) {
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
		place, err := s.placeOf(in.Target)
		if err != nil {
			return nil, err
		}
		if !place.inDrive() || place.path == "/" {
			return nil, fail("Invalid input: only files in a drive are renamed this way")
		}
		ctx, cancel := context.WithTimeout(context.Background(), 10*time.Minute)
		defer cancel()
		to := path.Join(path.Dir(place.path), in.NewName)
		if to == place.path {
			return map[string]any{"path": inVault(place.drive, to)}, nil
		}
		if existing, err := place.vault.stat(ctx, to); err != nil {
			return nil, err
		} else if existing != nil && !strings.EqualFold(to, place.path) {
			return nil, fail("Invalid input: “%s” is taken in that folder", in.NewName)
		}
		if err := place.vault.move(ctx, place.path, to, false); err != nil {
			return nil, err
		}
		return map[string]any{"path": inVault(place.drive, to)}, nil
	})
}
