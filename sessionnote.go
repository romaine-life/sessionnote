// Package sessionnote tells session-index which files a writer just wrote to its shares
// (AHT-107, SESSIDX-6). session-index reads the shares over the network, where it can't
// see other machines' writes, so each writer sends a note naming the files, and
// session-index reads them from the place it stored. A note waits in an outbox until
// session-index accepts it; the writer's next write sends it again, and session-index's
// own start reads everything it missed, so nothing runs on a timer.
package sessionnote

import (
	"bytes"
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"time"

	"forgejo.romaine.life/romaine-life/netclient"
)

// URL is session-index's note endpoint.
const URL = "https://session-index.home.romaine.life/changed"

// Note names files that grew, each relative to its share's root with forward slashes:
// transcripts and launches under claude-transcripts, days of logs under app-logs.
type Note struct {
	Transcripts []string `json:"transcripts,omitempty"`
	Logs        []string `json:"logs,omitempty"`
}

func (n Note) empty() bool { return len(n.Transcripts) == 0 && len(n.Logs) == 0 }

// Outbox holds notes session-index hasn't accepted, one file each in Dir, so writers
// running at once never write the same file.
type Outbox struct {
	Dir string
	// Token is a session-index token for this machine.
	Token func(ctx context.Context) (string, error)
	URL   string
	HTTP  *http.Client

	mu   sync.Mutex
	wake chan struct{}
	last struct {
		sync.Mutex
		err error
	}
}

// New is an outbox in dir sending to session-index.
func New(dir string, token func(context.Context) (string, error)) *Outbox {
	return &Outbox{Dir: dir, Token: token, URL: URL, HTTP: netclient.Client(), wake: make(chan struct{}, 1)}
}

// Later keeps n for Run to send, so a writer streaming lines never waits on
// session-index.
func (o *Outbox) Later(n Note) error {
	if n.empty() {
		return nil
	}
	if err := o.keep(n); err != nil {
		return fmt.Errorf("keeping a session-index note: %w", err)
	}
	select {
	case o.wake <- struct{}{}:
	default:
	}
	return nil
}

// Run sends what Later kept, each time it keeps something, until ctx ends.
func (o *Outbox) Run(ctx context.Context) {
	for {
		select {
		case <-ctx.Done():
			return
		case <-o.wake:
			err := o.Flush(ctx)
			o.last.Lock()
			o.last.err = err
			o.last.Unlock()
		}
	}
}

// Problem is what kept Run's last send from session-index, or nil.
func (o *Outbox) Problem() error {
	o.last.Lock()
	defer o.last.Unlock()
	return o.last.err
}

// Send keeps n and sends it with any notes still waiting.
func (o *Outbox) Send(ctx context.Context, n Note) error {
	if !n.empty() {
		if err := o.keep(n); err != nil {
			return fmt.Errorf("keeping a session-index note: %w", err)
		}
	}
	return o.Flush(ctx)
}

func (o *Outbox) keep(n Note) error {
	if err := os.MkdirAll(o.Dir, 0o755); err != nil {
		return err
	}
	b, err := json.Marshal(n)
	if err != nil {
		return err
	}
	var id [8]byte
	rand.Read(id[:])
	name := filepath.Join(o.Dir, fmt.Sprintf("%d-%s", time.Now().UnixNano(), hex.EncodeToString(id[:])))
	if err := os.WriteFile(name+".tmp", b, 0o644); err != nil {
		return err
	}
	return os.Rename(name+".tmp", name+".json")
}

// Flush sends every waiting note as one, and removes them once session-index accepts it.
// A note session-index refuses as malformed is removed too, with an error: sending it
// again can't help, and keeping it would hold back every note after it.
func (o *Outbox) Flush(ctx context.Context) error {
	o.mu.Lock()
	defer o.mu.Unlock()
	files, err := filepath.Glob(filepath.Join(o.Dir, "*.json"))
	if err != nil || len(files) == 0 {
		return err
	}
	var all Note
	var bad error
	for _, f := range files {
		b, err := os.ReadFile(f)
		if errors.Is(err, os.ErrNotExist) {
			continue // Another writer's flush sent it.
		}
		var n Note
		if err == nil {
			err = json.Unmarshal(b, &n)
		}
		if err != nil {
			bad = errors.Join(bad, fmt.Errorf("an unreadable session-index note %s: %w", filepath.Base(f), err))
			os.Remove(f)
			continue
		}
		all.Transcripts = append(all.Transcripts, n.Transcripts...)
		all.Logs = append(all.Logs, n.Logs...)
	}
	all.Transcripts = distinct(all.Transcripts)
	all.Logs = distinct(all.Logs)
	if all.empty() {
		return bad
	}
	err = o.post(ctx, all)
	var refused *refusal
	if err == nil || errors.As(err, &refused) && refused.status == http.StatusBadRequest {
		for _, f := range files {
			os.Remove(f)
		}
	}
	return errors.Join(bad, err)
}

type refusal struct {
	status int
	body   string
}

func (r *refusal) Error() string {
	return fmt.Sprintf("session-index refused a note: %d %s", r.status, r.body)
}

func (o *Outbox) post(ctx context.Context, n Note) error {
	token, err := o.Token(ctx)
	if err != nil {
		return fmt.Errorf("a session-index token: %w", err)
	}
	b, err := json.Marshal(n)
	if err != nil {
		return err
	}
	req, err := http.NewRequestWithContext(ctx, "POST", o.URL, bytes.NewReader(b))
	if err != nil {
		return err
	}
	req.Header.Set("Authorization", "Bearer "+token)
	req.Header.Set("Content-Type", "application/json")
	// session-index reads the files a note names again, so a repeat is harmless.
	resp, err := o.HTTP.Do(netclient.Idempotent(req))
	if err != nil {
		return fmt.Errorf("sending session-index a note: %w", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode == http.StatusNoContent {
		return nil
	}
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 512))
	return &refusal{status: resp.StatusCode, body: strings.TrimSpace(string(body))}
}

func distinct(s []string) []string {
	slices.Sort(s)
	return slices.Compact(s)
}
