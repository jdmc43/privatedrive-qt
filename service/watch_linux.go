package main

import "github.com/fsnotify/fsnotify"

type inotifyWatch struct{ watcher *fsnotify.Watcher }

func (w inotifyWatch) stop() { _ = w.watcher.Close() }

func startWatch(dir string, changed func(string)) (watch, error) {
	watcher, err := fsnotify.NewWatcher()
	if err != nil {
		return nil, err
	}
	if err := watcher.Add(dir); err != nil {
		_ = watcher.Close()
		return nil, err
	}
	go func() {
		for {
			select {
			case _, ok := <-watcher.Events:
				if !ok {
					return
				}
				changed(dir)
			case _, ok := <-watcher.Errors:
				if !ok {
					return
				}
			}
		}
	}()
	return inotifyWatch{watcher}, nil
}
