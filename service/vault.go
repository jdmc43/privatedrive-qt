package main

import (
	"context"
	"encoding/xml"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"path"
	"strconv"
	"strings"
	"time"
)

// An opened drive's files: WebDAV over its private Unix socket, answered
// only with its Authorization header (which never leaves PrivateDrive's own
// processes).
type Vault struct {
	socket        string
	authorization string
	client        *http.Client
	// Why nothing in it can be changed, when nothing can.
	readOnly string
}

type VaultEntry struct {
	Path      string
	Name      string
	Directory bool
	Size      int64
	Modified  time.Time
}

func newVault(socket, authorization string) *Vault {
	transport := &http.Transport{
		DialContext: func(ctx context.Context, _, _ string) (net.Conn, error) {
			var dialer net.Dialer
			return dialer.DialContext(ctx, "unix", socket)
		},
		MaxIdleConnsPerHost: 4,
		IdleConnTimeout:     30 * time.Second,
		// Large files stream both ways; nothing is compressed.
		DisableCompression: true,
	}
	return &Vault{socket: socket, authorization: authorization, client: &http.Client{Transport: transport}}
}

func (v *Vault) close() { v.client.CloseIdleConnections() }

// A drive path ("/a/b c") as the URL rclone serves it under.
func vaultURL(p string) string {
	clean := path.Clean("/" + p)
	parts := strings.Split(clean, "/")
	for i, part := range parts {
		parts[i] = url.PathEscape(part)
	}
	return "http://vault" + strings.Join(parts, "/")
}

func (v *Vault) request(ctx context.Context, method, p string, body io.Reader, length int64, headers map[string]string) (*http.Response, error) {
	request, err := http.NewRequestWithContext(ctx, method, vaultURL(p), body)
	if err != nil {
		return nil, err
	}
	request.Header.Set("Authorization", v.authorization)
	for key, value := range headers {
		request.Header.Set(key, value)
	}
	if body != nil {
		request.ContentLength = length
	}
	return v.client.Do(request)
}

func (v *Vault) vaultError(method, p string, response *http.Response) error {
	text, _ := io.ReadAll(io.LimitReader(response.Body, 2048))
	reason := strings.TrimSpace(string(text))
	if len(reason) > 300 {
		reason = reason[:300]
	}
	switch response.StatusCode {
	case http.StatusNotFound:
		return fail("Not found: %s", p)
	case http.StatusForbidden, http.StatusUnauthorized:
		if v.readOnly != "" {
			return fail("%s", v.readOnly)
		}
		return fail("The drive refused %s of %s", strings.ToLower(method), p)
	case http.StatusInsufficientStorage:
		return fail("The drive is full")
	}
	if reason == "" {
		reason = response.Status
	}
	return fmt.Errorf("%s %s: %s", method, p, reason)
}

type propfind struct {
	Responses []struct {
		Href     string `xml:"href"`
		Propstat []struct {
			Prop struct {
				ResourceType struct {
					Collection *struct{} `xml:"collection"`
				} `xml:"resourcetype"`
				Length   string `xml:"getcontentlength"`
				Modified string `xml:"getlastmodified"`
			} `xml:"prop"`
			Status string `xml:"status"`
		} `xml:"propstat"`
	} `xml:"response"`
}

const propfindBody = `<?xml version="1.0" encoding="utf-8"?><D:propfind xmlns:D="DAV:"><D:prop><D:resourcetype/><D:getcontentlength/><D:getlastmodified/></D:prop></D:propfind>`

// A folder listing larger than this (a few MB of XML) is refused.
const maxListing = 64 << 20

func (v *Vault) propfind(ctx context.Context, p string, depth string) ([]VaultEntry, error) {
	response, err := v.request(ctx, "PROPFIND", p, strings.NewReader(propfindBody), int64(len(propfindBody)),
		map[string]string{"Depth": depth, "Content-Type": "application/xml"})
	if err != nil {
		return nil, err
	}
	defer response.Body.Close()
	if response.StatusCode == http.StatusNotFound {
		return nil, nil
	}
	if response.StatusCode != http.StatusMultiStatus {
		return nil, v.vaultError("PROPFIND", p, response)
	}
	var status propfind
	if err := xml.NewDecoder(io.LimitReader(response.Body, maxListing)).Decode(&status); err != nil {
		return nil, fmt.Errorf("an unreadable listing of %s: %v", p, err)
	}
	var out []VaultEntry
	for _, r := range status.Responses {
		href := r.Href
		if parsed, err := url.Parse(href); err == nil {
			href = parsed.Path
		}
		if unescaped, err := url.PathUnescape(href); err == nil {
			href = unescaped
		}
		entry := VaultEntry{Path: path.Clean("/" + href)}
		entry.Name = path.Base(entry.Path)
		for _, ps := range r.Propstat {
			if ps.Status != "" && !strings.Contains(ps.Status, " 200") {
				continue
			}
			if ps.Prop.ResourceType.Collection != nil {
				entry.Directory = true
			}
			if ps.Prop.Length != "" {
				entry.Size, _ = strconv.ParseInt(ps.Prop.Length, 10, 64)
			}
			if ps.Prop.Modified != "" {
				if t, err := http.ParseTime(ps.Prop.Modified); err == nil {
					entry.Modified = t
				}
			}
		}
		out = append(out, entry)
	}
	return out, nil
}

// What's in a folder (not the folder itself). Nil, nil when it isn't there.
func (v *Vault) list(ctx context.Context, p string) ([]VaultEntry, error) {
	entries, err := v.propfind(ctx, p, "1")
	if err != nil || entries == nil {
		return nil, err
	}
	self := path.Clean("/" + p)
	out := entries[:0]
	for _, entry := range entries {
		if entry.Path == self {
			continue
		}
		out = append(out, entry)
	}
	return out, nil
}

// One file or folder; nil when it isn't there.
func (v *Vault) stat(ctx context.Context, p string) (*VaultEntry, error) {
	entries, err := v.propfind(ctx, p, "0")
	if err != nil || len(entries) == 0 {
		return nil, err
	}
	entry := entries[0]
	entry.Path = path.Clean("/" + p)
	entry.Name = path.Base(entry.Path)
	return &entry, nil
}

func (v *Vault) simple(ctx context.Context, method, p string, headers map[string]string, ok ...int) error {
	response, err := v.request(ctx, method, p, nil, 0, headers)
	if err != nil {
		return err
	}
	defer response.Body.Close()
	for _, code := range ok {
		if response.StatusCode == code {
			_, _ = io.Copy(io.Discard, io.LimitReader(response.Body, 1<<20))
			return nil
		}
	}
	return v.vaultError(method, p, response)
}

func (v *Vault) mkdir(ctx context.Context, p string) error {
	return v.simple(ctx, "MKCOL", p, nil, http.StatusCreated, http.StatusOK)
}

func (v *Vault) remove(ctx context.Context, p string) error {
	return v.simple(ctx, "DELETE", p, nil, http.StatusNoContent, http.StatusOK, http.StatusNotFound)
}

func overwriteHeader(overwrite bool) string {
	if overwrite {
		return "T"
	}
	return "F"
}

func (v *Vault) move(ctx context.Context, from, to string, overwrite bool) error {
	return v.simple(ctx, "MOVE", from, map[string]string{"Destination": vaultURL(to), "Overwrite": overwriteHeader(overwrite)},
		http.StatusCreated, http.StatusNoContent, http.StatusOK)
}

func (v *Vault) copy(ctx context.Context, from, to string) error {
	return v.simple(ctx, "COPY", from, map[string]string{"Destination": vaultURL(to), "Overwrite": "F"},
		http.StatusCreated, http.StatusNoContent, http.StatusOK)
}

// A file's contents, streamed, and its length.
func (v *Vault) get(ctx context.Context, p string) (io.ReadCloser, int64, error) {
	response, err := v.request(ctx, "GET", p, nil, 0, nil)
	if err != nil {
		return nil, 0, err
	}
	if response.StatusCode != http.StatusOK {
		defer response.Body.Close()
		return nil, 0, v.vaultError("GET", p, response)
	}
	return response.Body, response.ContentLength, nil
}

// Write a file, streamed: its length goes first, so nothing is spooled.
func (v *Vault) put(ctx context.Context, p string, body io.Reader, length int64) error {
	if body == nil {
		body = strings.NewReader("")
	}
	response, err := v.request(ctx, "PUT", p, body, length, nil)
	if err != nil {
		return err
	}
	defer response.Body.Close()
	switch response.StatusCode {
	case http.StatusCreated, http.StatusNoContent, http.StatusOK:
		_, _ = io.Copy(io.Discard, io.LimitReader(response.Body, 1<<20))
		return nil
	}
	return v.vaultError("PUT", p, response)
}
