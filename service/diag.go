package main

import (
	"encoding/json"
	"fmt"
	"os"
	"regexp"
	"sync"
	"time"
)

type level int

const (
	debug level = iota
	info
	warn
	failed
)

var levelNames = map[level]string{debug: "DEBUG", info: "INFO", warn: "WARN", failed: "ERROR"}

// The session's recent warnings and errors, kept in memory only (no log
// file): Settings › About › Diagnostics shows them. Oldest dropped first.
const (
	diagnosticsCap  = 1 << 20
	diagnosticsLine = 2048
)

var diagnostics struct {
	sync.Mutex
	lines []string
	bytes int
}

// Shown on standard error too when the app forwards it (a test copy).
var tracing = os.Getenv("PRIVATEDRIVE_TRACE") != ""

func logf(l level, format string, args ...any) {
	message := redact(fmt.Sprintf(format, args...))
	line := fmt.Sprintf("%s %s %s", time.Now().UTC().Format(time.RFC3339), levelNames[l], message)
	if len(line) > diagnosticsLine {
		line = line[:diagnosticsLine]
	}
	if tracing || l >= warn {
		fmt.Fprintln(os.Stderr, line)
	}
	if l < warn {
		return
	}
	diagnostics.Lock()
	defer diagnostics.Unlock()
	diagnostics.lines = append(diagnostics.lines, line)
	diagnostics.bytes += len(line)
	for diagnostics.bytes > diagnosticsCap && len(diagnostics.lines) > 0 {
		diagnostics.bytes -= len(diagnostics.lines[0])
		diagnostics.lines = diagnostics.lines[1:]
	}
}

var secretPatterns = []*regexp.Regexp{
	regexp.MustCompile(`(?i)(authorization:?\s*(basic|bearer)\s+)[A-Za-z0-9+/=._-]+`),
	regexp.MustCompile(`(?i)("?(access_token|refresh_token|token|password|password2|pass|client_secret|secret|key)"?\s*[:=]\s*"?)[^"',\s]+`),
}

// Credentials out of a message: what could name one is replaced.
func redact(message string) string {
	for _, pattern := range secretPatterns {
		message = pattern.ReplaceAllString(message, "${1}[redacted]")
	}
	return message
}

func init() {
	register("core.diagnostics", func(s *Service, _ json.RawMessage) (any, error) {
		diagnostics.Lock()
		defer diagnostics.Unlock()
		lines := append([]string{}, diagnostics.lines...)
		return map[string]any{"lines": lines, "bytes": diagnostics.bytes}, nil
	})
}
