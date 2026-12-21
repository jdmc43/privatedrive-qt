package main

import (
	"path/filepath"
	"strings"
	"time"

	"github.com/fsnotify/fsevents"
)

type fseventsWatch struct{ stream *fsevents.EventStream }

func (w fseventsWatch) stop() { w.stream.Stop() }

// FSEvents for `dir`; changes to its own entries reach `changed`. Events
// deeper down are let go without looking at them (no file is touched to
// tell, so another app's data never asks for a privacy prompt).
func startWatch(dir string, changed func(string)) (watch, error) {
	names := map[string]bool{}
	for _, spelling := range spellings(dir) {
		names[spelling] = true
	}
	stream := &fsevents.EventStream{
		Paths:   []string{dir},
		Latency: 300 * time.Millisecond,
		Flags:   fsevents.FileEvents | fsevents.WatchRoot | fsevents.NoDefer,
	}
	if err := stream.Start(); err != nil {
		return nil, err
	}
	go func() {
		for batch := range stream.Events {
			for _, event := range batch {
				p := event.Path
				if !strings.HasPrefix(p, "/") {
					p = "/" + p
				}
				if names[p] || names[filepath.Dir(p)] {
					changed(dir)
					break
				}
			}
		}
	}()
	return fseventsWatch{stream}, nil
}
