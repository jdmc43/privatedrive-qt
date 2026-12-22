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
//
// A container can also be a file in an opened drive, or in another opened
// container: the helper then reads it, a piece at a time and only ever
// reads, through that drive's own socket, with the password that socket
// asks for. It's closed before its drive is.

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
	name string
	// The drive (or container) it's a file in, if it is.
	drive         string
	socket        string
	authorization string
	vault         *Vault
}

type Containers struct {
	s *Service
	// One request at a time.
	turn sync.Mutex
	// The helper; not held while it works, so that stopping needn't wait
	// for a container that's opening.
	mu       sync.Mutex
	cmd      *exec.Cmd
	input    io.WriteCloser
	output   *bufio.Reader
	stopping bool
	// How the container opening now is going, from the helper.
	opening json.RawMessage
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
	c.turn.Lock()
	defer c.turn.Unlock()
	input, output, err := c.helper()
	if err != nil {
		return err
	}
	line, err := json.Marshal(request)
	if err != nil {
		return err
	}
	stopped := func(err error) error {
		c.mu.Lock()
		c.cmd = nil
		c.mu.Unlock()
		return fmt.Errorf("the container helper stopped: %v", err)
	}
	if _, err := input.Write(append(line, '\n')); err != nil {
		return stopped(err)
	}
	defer c.setOpening(nil)
	var reply struct {
		Ok       json.RawMessage `json:"ok"`
		Error    *string         `json:"error"`
		Progress json.RawMessage `json:"progress"`
	}
	for {
		answer, err := output.ReadBytes('\n')
		if err != nil {
			return stopped(err)
		}
		reply.Progress = nil
		if err := json.Unmarshal(answer, &reply); err != nil {
			return fmt.Errorf("the container helper answered unreadably: %v", err)
		}
		if reply.Progress == nil {
			break
		}
		c.setOpening(reply.Progress)
	}
	if reply.Error != nil {
		return fail("%s", *reply.Error)
	}
	if into != nil {
		return json.Unmarshal(reply.Ok, into)
	}
	return nil
}

// The helper's pipes, starting it if it isn't running.
func (c *Containers) helper() (io.WriteCloser, *bufio.Reader, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.stopping {
		return nil, nil, fail("PrivateDrive is closing")
	}
	if c.cmd == nil {
		helper, err := helperPath()
		if err != nil {
			return nil, nil, err
		}
		cmd := exec.Command(helper)
		cmd.Env = chosenEnvironment()
		stdin, err := cmd.StdinPipe()
		if err != nil {
			return nil, nil, err
		}
		stdout, err := cmd.StdoutPipe()
		if err != nil {
			return nil, nil, err
		}
		cmd.Stderr = &tailLog{}
		if err := cmd.Start(); err != nil {
			return nil, nil, err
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
	return c.input, c.output, nil
}

func (c *Containers) setOpening(progress json.RawMessage) {
	c.mu.Lock()
	c.opening = progress
	c.mu.Unlock()
}

// End the opening that's going on, if one is: whoever asked for it is told
// it was cancelled.
func (c *Containers) cancel() {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.cmd != nil && c.opening != nil {
		_, _ = c.input.Write([]byte(`{"op":"cancel"}` + "\n"))
	}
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
	c.stopping = true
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

// Close the containers that are files in drive `id` (or in a container of
// it), innermost first: it's closing, or gone.
func (c *Containers) closeIn(id string) {
	c.openMu.Lock()
	var inside []string
	for container, opened := range c.open {
		if opened.drive == id {
			inside = append(inside, container)
		}
	}
	c.openMu.Unlock()
	for _, container := range inside {
		if err := c.close(container); err != nil {
			logf(warn, "a container in a closing drive: %v", err)
		}
	}
}

func (c *Containers) close(id string) error {
	c.closeIn(id)
	c.openMu.Lock()
	opened := c.open[id]
	delete(c.open, id)
	c.openMu.Unlock()
	if opened != nil {
		opened.vault.close()
	}
	return c.ask(map[string]any{"op": "close", "id": id}, nil)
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
	drive, _ := summary["drive"].(string)
	if id != "" && socket != "" {
		c.openMu.Lock()
		if c.open[id] == nil {
			vault := newVault(socket, authorization)
			if archive, _ := summary["archive"].(bool); archive {
				vault.readOnly = fmt.Sprintf("“%s” is only shown here: files can be copied out of it, not changed in it", name)
			} else if writable, _ := summary["writable"].(bool); drive != "" {
				vault.readOnly = fmt.Sprintf("“%s” is read only, as it's in a drive. To change its files, copy the container out of the drive and open that copy", name)
			} else if !writable {
				vault.readOnly = fmt.Sprintf("“%s” is open read only", name)
			}
			c.open[id] = &openContainer{name: name, drive: drive, socket: socket, authorization: authorization, vault: vault}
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
	open := func(op string, archive bool) handler {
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
				switch {
				case in.Path != nil && in.Path.Physical != nil:
					request["path"] = in.Path.Physical.Path
				case in.Path != nil && in.Path.Cloud != nil:
					drive := in.Path.Cloud.Identifier
					socket, authorization, ok := s.drives.access(drive)
					if !ok {
						return nil, fail("The drive this container is in isn't open")
					}
					request["op"] = "open_in_drive"
					request["path"] = in.Path.Cloud.Path
					request["drive"] = drive
					request["drive_socket"] = socket
					request["drive_authorization"] = authorization
					request["read_only"] = true
				default:
					return nil, fail("Invalid input: a container to open")
				}
			} else {
				request["device"] = in.Device
			}
			if archive {
				request["archive"], request["password"] = true, ""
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
			opened := s.drives.containers.opened(summary)
			// Its drive closed while it was opening: it closes too.
			if drive, _ := summary["drive"].(string); drive != "" {
				if _, _, ok := s.drives.access(drive); !ok {
					id, _ := summary["id"].(string)
					_ = s.drives.containers.close(id)
					return nil, fail("The drive this container is in closed")
				}
			}
			return opened, nil
		}
	}
	register("containers.open", open("open", false))
	// A zip archive or a mailbox, browsed where it is.
	register("containers.browse", open("open", true))
	register("containers.open_disk", open("open_disk", false))
	// How the one opening now is going: bytes sent by its drive, and how
	// much of an archive's list of files is read.
	register("containers.opening", func(s *Service, _ json.RawMessage) (any, error) {
		c := s.drives.containers
		c.mu.Lock()
		defer c.mu.Unlock()
		return map[string]any{"opening": c.opening}, nil
	})
	register("containers.cancel", func(s *Service, _ json.RawMessage) (any, error) {
		s.drives.containers.cancel()
		return map[string]any{}, nil
	})
	register("containers.close", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			ID string `json:"id"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		return map[string]any{}, s.drives.containers.close(in.ID)
	})
}
