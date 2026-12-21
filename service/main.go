// PrivateDrive's background service: what the app asks of the file system,
// its drives and its jobs, on a private socket.
//
// It keeps nothing on any disk. The app starts it with
//
//	sd-daemon --memory-session <folder> --rpc-secret-stdin
//
// and hands it a fresh secret as the first line on standard input, which it
// keeps open: when it closes (the app quit, however it ended), the service
// closes its drives and stops. Its socket, in the app's private folder, is
// the only thing it makes in the file system; only the app that started it,
// presenting the secret, is answered there.
package main

import (
	"bufio"
	"crypto/sha256"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
)

// What a temporary folder is in a memory-only session: none. A program
// given it as TMPDIR can't create anything there, rather than writing to
// the system's temporary folder on disk.
const sessionDataDir = "/dev/null/privatedrive"

type Service struct {
	// The app's private folder (mode 0700) holding the socket.
	dir    string
	secret [32]byte
	events *Events
	jobs   *Jobs
	files  *Files
	drives *Drives
	device Device
}

func main() {
	var dir string
	secretOnStdin := false
	args := os.Args[1:]
	for i := 0; i < len(args); i++ {
		switch args[i] {
		case "--memory-session":
			if i+1 < len(args) {
				dir = args[i+1]
				i++
			}
		case "--rpc-secret-stdin":
			secretOnStdin = true
		case "--version":
			fmt.Println("PrivateDrive service (Go)")
			return
		}
	}
	if dir == "" || !secretOnStdin {
		fmt.Fprintln(os.Stderr, "usage: sd-daemon --memory-session <folder> --rpc-secret-stdin")
		os.Exit(2)
	}
	input := bufio.NewReader(os.Stdin)
	line, err := input.ReadString('\n')
	secret := strings.TrimSpace(line)
	if err != nil || len(secret) < 32 {
		fmt.Fprintln(os.Stderr, "no secret on standard input")
		os.Exit(2)
	}

	service := &Service{dir: dir, secret: sha256.Sum256([]byte(secret)), device: thisDevice()}
	service.events = newEvents()
	service.jobs = newJobs(service.events, service.device.ID)
	service.files = newFiles(service)
	service.drives = newDrives(service)

	socket := filepath.Join(dir, "daemon.sock")
	_ = os.Remove(socket)
	listener, err := net.Listen("unix", socket)
	if err != nil {
		fmt.Fprintln(os.Stderr, "can't listen:", err)
		os.Exit(1)
	}
	_ = os.Chmod(socket, 0o600)
	logf(info, "the service is ready")

	var once sync.Once
	stop := func(why string) {
		once.Do(func() {
			logf(info, "stopping: %s", why)
			_ = listener.Close()
			service.drives.closeAll()
			service.files.stopWatching()
			_ = os.Remove(socket)
			// The session's folder too once it's empty, should the app
			// have been ended before it could remove it.
			_ = os.Remove(dir)
			os.Exit(0)
		})
	}
	// The app's end of standard input closing is how the service learns the
	// app is gone.
	go func() {
		_, _ = io.Copy(io.Discard, input)
		stop("the app closed its end")
	}()
	signals := make(chan os.Signal, 1)
	signal.Notify(signals, syscall.SIGTERM, syscall.SIGINT, syscall.SIGHUP)
	go func() { stop(fmt.Sprint((<-signals).String())) }()

	service.serve(listener)
	stop("the socket closed")
}
