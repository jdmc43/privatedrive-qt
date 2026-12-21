package main

import (
	"path/filepath"
	"strings"
	"sync"
	"time"
)

// Folders opened lately are watched (each for its own files, not deeper):
// a change sends the app an event and it lists the folder again. Only so
// many are kept; the one shown longest ago stops being watched.
const watchedKept = 24

type Watcher struct {
	mu       sync.Mutex
	onChange func(dir string)
	order    []string
	watches  map[string]watch
	pending  map[string]*time.Timer
}

// A platform watch of one folder.
type watch interface{ stop() }

func newWatcher(onChange func(dir string)) *Watcher {
	return &Watcher{onChange: onChange, watches: map[string]watch{}, pending: map[string]*time.Timer{}}
}

func (w *Watcher) watch(dir string) {
	w.mu.Lock()
	defer w.mu.Unlock()
	for i, kept := range w.order {
		if kept == dir {
			w.order = append(append(w.order[:i:i], w.order[i+1:]...), dir)
			return
		}
	}
	started, err := startWatch(dir, w.changed)
	if err != nil {
		logf(debug, "a folder can't be watched: %v", err)
		return
	}
	w.watches[dir] = started
	w.order = append(w.order, dir)
	for len(w.order) > watchedKept {
		oldest := w.order[0]
		w.order = w.order[1:]
		if old := w.watches[oldest]; old != nil {
			go old.stop()
		}
		delete(w.watches, oldest)
	}
}

// A change in `dir`: told once things settle.
func (w *Watcher) changed(dir string) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if timer := w.pending[dir]; timer != nil {
		timer.Reset(200 * time.Millisecond)
		return
	}
	w.pending[dir] = time.AfterFunc(200*time.Millisecond, func() {
		w.mu.Lock()
		delete(w.pending, dir)
		w.mu.Unlock()
		w.onChange(dir)
	})
}

func (w *Watcher) stop() {
	w.mu.Lock()
	defer w.mu.Unlock()
	for _, each := range w.watches {
		each.stop()
	}
	w.watches = map[string]watch{}
	w.order = nil
}

// Both macOS spellings of a path and where it really leads: an event names
// one of them.
func spellings(p string) []string {
	const data = "/System/Volumes/Data"
	out := []string{filepath.Clean(p)}
	if real, err := filepath.EvalSymlinks(p); err == nil {
		out = append(out, real)
	}
	for _, each := range append([]string{}, out...) {
		if strings.HasPrefix(each, data+"/") {
			out = append(out, strings.TrimPrefix(each, data))
		} else {
			out = append(out, data+each)
		}
	}
	return out
}
