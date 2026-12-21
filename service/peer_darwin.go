package main

import (
	"net"

	"golang.org/x/sys/unix"
)

// Whether the process at the other end of `conn` is the app that started
// this service.
func fromParent(conn net.Conn) bool {
	unixConn, ok := conn.(*net.UnixConn)
	if !ok {
		return false
	}
	raw, err := unixConn.SyscallConn()
	if err != nil {
		return false
	}
	pid := -1
	_ = raw.Control(func(fd uintptr) {
		if value, err := unix.GetsockoptInt(int(fd), unix.SOL_LOCAL, unix.LOCAL_PEERPID); err == nil {
			pid = value
		}
	})
	return pid == parentPID
}
