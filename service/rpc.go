package main

import (
	"bufio"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"strings"
	"time"
)

// How long a connection may take to present the secret, and how long its
// line may be.
const (
	authTimeout = 5 * time.Second
	maxAuthLine = 4096
	// A request still running after this leaves a warning naming it.
	slowRequest = 30 * time.Second
)

// A request's handler: its input as sent, its answer (sent as JsonOk).
type handler func(s *Service, input json.RawMessage) (any, error)

// Every method the app calls, by name (without its "query:"/"action:"
// prefix and ".input" suffix).
var handlers = map[string]handler{}

func register(name string, h handler) { handlers[name] = h }

// An error the person reads: the app shows its text.
type failure struct{ message string }

func (f failure) Error() string { return f.message }

func fail(format string, args ...any) error { return failure{fmt.Sprintf(format, args...)} }

func (s *Service) serve(listener net.Listener) {
	for {
		conn, err := listener.Accept()
		if err != nil {
			if errors.Is(err, net.ErrClosed) {
				return
			}
			logf(warn, "accepting a connection failed: %v", err)
			time.Sleep(50 * time.Millisecond)
			continue
		}
		go s.handle(conn)
	}
}

func writeLine(conn net.Conn, value any) error {
	data, err := json.Marshal(value)
	if err != nil {
		return err
	}
	_, err = conn.Write(append(data, '\n'))
	return err
}

func (s *Service) handle(conn net.Conn) {
	defer conn.Close()
	// Only the app that started this service: its secret, from it alone.
	if !fromParent(conn) {
		logf(warn, "refused a connection from a process other than the app")
		_ = writeLine(conn, refusal())
		return
	}
	_ = conn.SetReadDeadline(time.Now().Add(authTimeout))
	reader := bufio.NewReaderSize(conn, 64*1024)
	first, err := readLimited(reader, maxAuthLine)
	if err != nil || !s.authenticated(first) {
		logf(warn, "refused a connection that didn't present the secret")
		_ = writeLine(conn, refusal())
		return
	}
	_ = conn.SetReadDeadline(time.Time{})

	for {
		line, err := reader.ReadBytes('\n')
		if len(strings.TrimSpace(string(line))) == 0 {
			if err != nil {
				return
			}
			continue
		}
		var request map[string]json.RawMessage
		if err := json.Unmarshal(line, &request); err != nil {
			_ = writeLine(conn, map[string]any{"Error": map[string]string{"InvalidRequest": err.Error()}})
			return
		}
		switch {
		case request["Ping"] != nil:
			_ = writeLine(conn, "Pong")
			return
		case request["Subscribe"] != nil:
			s.subscribe(conn, reader)
			return
		case request["Query"] != nil:
			_ = writeLine(conn, s.call(request["Query"]))
			return
		case request["Action"] != nil:
			_ = writeLine(conn, s.call(request["Action"]))
			return
		default:
			_ = writeLine(conn, map[string]any{"Error": map[string]string{"InvalidRequest": "unknown request"}})
			return
		}
	}
}

func refusal() any {
	return map[string]any{"Error": map[string]string{"SecurityError": "missing or wrong secret: only the app that started this service is answered"}}
}

func readLimited(reader *bufio.Reader, limit int) ([]byte, error) {
	var line []byte
	for {
		chunk, isPrefix, err := reader.ReadLine()
		if err != nil {
			return nil, err
		}
		line = append(line, chunk...)
		if len(line) > limit {
			return nil, errors.New("line too long")
		}
		if !isPrefix {
			return line, nil
		}
	}
}

func (s *Service) authenticated(line []byte) bool {
	var auth struct {
		Auth string `json:"auth"`
	}
	if json.Unmarshal(line, &auth) != nil || auth.Auth == "" {
		return false
	}
	presented := sha256.Sum256([]byte(auth.Auth))
	return subtle.ConstantTimeCompare(presented[:], s.secret[:]) == 1
}

// One query or action: its answer, as the app reads it.
func (s *Service) call(body json.RawMessage) any {
	var request struct {
		Method  string          `json:"method"`
		Payload json.RawMessage `json:"payload"`
	}
	if err := json.Unmarshal(body, &request); err != nil {
		return map[string]any{"Error": map[string]string{"InvalidRequest": err.Error()}}
	}
	name := strings.TrimSuffix(strings.TrimPrefix(strings.TrimPrefix(request.Method, "query:"), "action:"), ".input")
	h := handlers[name]
	if h == nil {
		return map[string]any{"Error": map[string]string{"OperationFailed": "unknown method " + name}}
	}
	done := make(chan struct{})
	go func() {
		select {
		case <-done:
		case <-time.After(slowRequest):
			logf(warn, "a request is still running after %ds: %s", int(slowRequest.Seconds()), name)
		}
	}()
	answer, err := h(s, request.Payload)
	close(done)
	if err != nil {
		var f failure
		message := err.Error()
		if !errors.As(err, &f) {
			logf(warn, "%s failed: %s", name, redact(message))
		}
		return map[string]any{"Error": map[string]string{"OperationFailed": message}}
	}
	return map[string]any{"JsonOk": answer}
}

// A connection that asked for events: it receives them until it closes.
func (s *Service) subscribe(conn net.Conn, reader *bufio.Reader) {
	if writeLine(conn, "Subscribed") != nil {
		return
	}
	id, lines := s.events.subscribe()
	defer s.events.unsubscribe(id)
	closed := make(chan struct{})
	go func() {
		_, _ = io.Copy(io.Discard, reader)
		close(closed)
	}()
	for {
		select {
		case line := <-lines:
			if _, err := conn.Write(line); err != nil {
				return
			}
		case <-closed:
			return
		}
	}
}

// Decode a request's input, as the app's errors read when it doesn't fit.
func decode(input json.RawMessage, into any) error {
	if len(input) == 0 || string(input) == "null" {
		return nil
	}
	if err := json.Unmarshal(input, into); err != nil {
		return fail("Invalid input: %v", err)
	}
	return nil
}

// The pid of the process this service was started by.
var parentPID = os.Getppid()
