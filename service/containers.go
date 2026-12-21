package main

// # Encrypted containers
//
// VeraCrypt volumes and LUKS volumes (files, partitions or disks) are opened
// by PrivateDrive's own Rust code, `sd-containers`, run beside this service
// and started the first time it's needed. It decrypts in its process and
// serves each opened container's files on a private socket, as an opened
// drive's are, so the app, the viewer and the drive terminal reach them
// the same way. Requests go one JSON line at a time over its standard input
// and output, which only this service holds: passwords are never in an
// argument or a file. When this service ends, its end of the pipe closes and
// the helper closes every container (flushed, marked clean) and stops.

import (
	"bufio"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"sync"
)

type openContainer struct {
	name          string
	socket        string
	authorization string
	vault         *Vault
}

type Containers struct {
	s *Service
	// One request at a time.
	mu     sync.Mutex
	cmd    *exec.Cmd
	input  io.WriteCloser
	output *bufio.Reader
	// The opened ones, as this service reaches them.
	openMu sync.Mutex
	open   map[string]*openContainer
}

func newContainers(s *Service) *Containers {
	return &Containers{s: s, open: map[string]*openContainer{}}
}

func helperPath() (string, error) {
	exe, err := os.Executable()
	if err != nil {
		return "", err
	}
	if real, err := filepath.EvalSymlinks(exe); err == nil {
		exe = real
	}
	helper := filepath.Join(filepath.Dir(exe), "sd-containers")
	if _, err := os.Stat(helper); err != nil {
		return "", fail("This build is missing its container helper (sd-containers)")
	}
	return helper, nil
}

// Send one request to the helper (starting it if needed) and read its
// answer into `into`.
func (c *Containers) ask(request map[string]any, into any) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.cmd == nil {
		helper, err := helperPath()
		if err != nil {
			return err
		}
		cmd := exec.Command(helper)
		cmd.Env = chosenEnvironment()
		stdin, err := cmd.StdinPipe()
		if err != nil {
			return err
		}
		stdout, err := cmd.StdoutPipe()
		if err != nil {
			return err
		}
		cmd.Stderr = &tailLog{}
		if err := cmd.Start(); err != nil {
			return err
		}
		c.cmd, c.input, c.output = cmd, stdin, bufio.NewReaderSize(stdout, 1<<20)
		go func() {
			_ = cmd.Wait()
			c.mu.Lock()
			if c.cmd == cmd {
				c.cmd = nil
			}
			c.mu.Unlock()
		}()
	}
	line, err := json.Marshal(request)
	if err != nil {
		return err
	}
	if _, err := c.input.Write(append(line, '\n')); err != nil {
		c.cmd = nil
		return fmt.Errorf("the container helper stopped: %v", err)
	}
	answer, err := c.output.ReadBytes('\n')
	if err != nil {
		c.cmd = nil
		return fmt.Errorf("the container helper stopped: %v", err)
	}
	var reply struct {
		Ok    json.RawMessage `json:"ok"`
		Error *string         `json:"error"`
	}
	if err := json.Unmarshal(answer, &reply); err != nil {
		return fmt.Errorf("the container helper answered unreadably: %v", err)
	}
	if reply.Error != nil {
		return fail("%s", *reply.Error)
	}
	if into != nil {
		return json.Unmarshal(reply.Ok, into)
	}
	return nil
}

func (c *Containers) vault(id string) *Vault {
	c.openMu.Lock()
	defer c.openMu.Unlock()
	if opened := c.open[id]; opened != nil {
		return opened.vault
	}
	return nil
}

func (c *Containers) access(id string) (string, string, bool) {
	c.openMu.Lock()
	defer c.openMu.Unlock()
	if opened := c.open[id]; opened != nil {
		return opened.socket, opened.authorization, true
	}
	return "", "", false
}

func (c *Containers) name(id string) string {
	c.openMu.Lock()
	defer c.openMu.Unlock()
	if opened := c.open[id]; opened != nil {
		return opened.name
	}
	return ""
}

// Close every container: the helper's input ends, and it closes them all
// before it stops.
func (c *Containers) closeAll() {
	c.mu.Lock()
	cmd, input := c.cmd, c.input
	c.cmd = nil
	c.mu.Unlock()
	if cmd == nil {
		return
	}
	_ = input.Close()
	done := make(chan struct{})
	go func() {
		_, _ = cmd.Process.Wait()
		close(done)
	}()
	select {
	case <-done:
	case <-timeAfter(30):
		_ = cmd.Process.Kill()
	}
}

// What the app sees of a container: no socket, no password.
func publicSummary(summary map[string]any) map[string]any {
	out := map[string]any{}
	for k, v := range summary {
		if k != "socket" && k != "authorization" {
			out[k] = v
		}
	}
	return out
}

func (c *Containers) opened(summary map[string]any) map[string]any {
	id, _ := summary["id"].(string)
	socket, _ := summary["socket"].(string)
	authorization, _ := summary["authorization"].(string)
	name, _ := summary["name"].(string)
	if id != "" && socket != "" {
		c.openMu.Lock()
		if c.open[id] == nil {
			c.open[id] = &openContainer{name: name, socket: socket, authorization: authorization, vault: newVault(socket, authorization)}
		}
		c.openMu.Unlock()
	}
	return publicSummary(summary)
}

func init() {
	register("containers.list", func(s *Service, _ json.RawMessage) (any, error) {
		c := s.drives.containers
		c.mu.Lock()
		running := c.cmd != nil
		c.mu.Unlock()
		if !running {
			return map[string]any{"containers": []any{}}, nil
		}
		var listed []map[string]any
		if err := c.ask(map[string]any{"op": "list"}, &listed); err != nil {
			return nil, err
		}
		still := map[string]bool{}
		out := make([]any, 0, len(listed))
		for _, summary := range listed {
			id, _ := summary["id"].(string)
			still[id] = true
			out = append(out, c.opened(summary))
		}
		// Gone (an unplugged disk): forgotten here too.
		c.openMu.Lock()
		for id, opened := range c.open {
			if !still[id] {
				opened.vault.close()
				delete(c.open, id)
			}
		}
		c.openMu.Unlock()
		return map[string]any{"containers": out}, nil
	})
	register("containers.disks", func(s *Service, _ json.RawMessage) (any, error) {
		var disks []any
		if err := s.drives.containers.ask(map[string]any{"op": "disks"}, &disks); err != nil {
			return nil, err
		}
		if disks == nil {
			disks = []any{}
		}
		return map[string]any{"disks": disks}, nil
	})
	open := func(op string) handler {
		return func(s *Service, input json.RawMessage) (any, error) {
			var in struct {
				Path     *SdPath `json:"path"`
				Device   string  `json:"device"`
				Password string  `json:"password"`
				Pim      uint32  `json:"pim"`
				ReadOnly bool    `json:"read_only"`
			}
			if err := decode(input, &in); err != nil {
				return nil, err
			}
			request := map[string]any{"op": op, "password": in.Password, "pim": in.Pim, "read_only": in.ReadOnly}
			if op == "open" {
				if in.Path == nil || in.Path.Physical == nil {
					return nil, fail("Invalid input: a container on this computer")
				}
				request["path"] = in.Path.Physical.Path
			} else {
				request["device"] = in.Device
			}
			dir, err := s.drives.socketsFolder()
			if err != nil {
				return nil, err
			}
			request["dir"] = dir
			var summary map[string]any
			if err := s.drives.containers.ask(request, &summary); err != nil {
				_ = os.RemoveAll(dir)
				return nil, err
			}
			return s.drives.containers.opened(summary), nil
		}
	}
	register("containers.open", open("open"))
	register("containers.open_disk", open("open_disk"))
	register("containers.close", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			ID string `json:"id"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		c := s.drives.containers
		c.openMu.Lock()
		if opened := c.open[in.ID]; opened != nil {
			opened.vault.close()
			delete(c.open, in.ID)
		}
		c.openMu.Unlock()
		return map[string]any{}, c.ask(map[string]any{"op": "close", "id": in.ID}, nil)
	})
}
