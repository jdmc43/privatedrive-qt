package main

import (
	"crypto/rand"
	"encoding/json"
	"fmt"
	"os"
	"regexp"
	"strings"
	"sync"
	"time"
)

// This computer, as the app names paths on it.
type Device struct {
	ID   string
	Slug string
	Name string
}

func thisDevice() Device {
	name, _ := os.Hostname()
	name = strings.TrimSuffix(name, ".local")
	slug := strings.Trim(regexp.MustCompile(`[^a-z0-9]+`).ReplaceAllString(strings.ToLower(name), "-"), "-")
	if slug == "" {
		slug = "this-device"
	}
	return Device{ID: newUUID(), Slug: slug, Name: name}
}

// A random (version 4) UUID.
func newUUID() string {
	var b [16]byte
	_, _ = rand.Read(b[:])
	b[6] = b[6]&0x0f | 0x40
	b[8] = b[8]&0x3f | 0x80
	return fmt.Sprintf("%x-%x-%x-%x-%x", b[0:4], b[4:6], b[6:8], b[8:10], b[10:16])
}

// The app browses in a library; a memory-only session has one, made when
// asked for and gone with the session.
var library struct {
	sync.Mutex
	id, name string
}

func init() {
	register("core.status", func(s *Service, _ json.RawMessage) (any, error) {
		return map[string]any{
			"version":     "go",
			"device_info": map[string]any{"id": s.device.ID, "slug": s.device.Slug, "name": s.device.Name},
		}, nil
	})
	register("libraries.list", func(s *Service, _ json.RawMessage) (any, error) {
		library.Lock()
		defer library.Unlock()
		if library.id == "" {
			return []any{}, nil
		}
		return []any{map[string]any{"id": library.id, "name": library.name, "path": "", "stats": nil}}, nil
	})
	register("libraries.create", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			Name string `json:"name"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		library.Lock()
		defer library.Unlock()
		if library.id == "" {
			library.id, library.name = newUUID(), in.Name
		}
		return map[string]any{"library_id": library.id, "name": library.name, "path": ""}, nil
	})
}

func timeAfter(seconds int) <-chan time.Time { return time.After(time.Duration(seconds) * time.Second) }
