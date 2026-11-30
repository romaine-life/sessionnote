package sessionnote

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"slices"
	"sync"
	"testing"
	"time"

	"forgejo.romaine.life/romaine-life/netclient"
)

// index is a stand-in session-index: it answers with status and keeps what it accepted.
type index struct {
	mu       sync.Mutex
	status   int
	got      []Note
	tokens   []string
	requests int
}

func newIndex(t *testing.T) (*index, *Outbox) {
	t.Helper()
	x := &index{status: http.StatusNoContent}
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		x.mu.Lock()
		defer x.mu.Unlock()
		x.requests++
		x.tokens = append(x.tokens, r.Header.Get("Authorization"))
		if x.status == http.StatusNoContent {
			var n Note
			json.NewDecoder(r.Body).Decode(&n)
			x.got = append(x.got, n)
		}
		w.WriteHeader(x.status)
	}))
	t.Cleanup(srv.Close)
	o := New(t.TempDir(), func(context.Context) (string, error) { return "tok", nil })
	o.HTTP = netclient.New(netclient.Options{NoRetry: true}) // the test reads a failure's own handling
	o.URL = srv.URL
	return x, o
}

func waiting(t *testing.T, o *Outbox) int {
	t.Helper()
	files, _ := filepath.Glob(filepath.Join(o.Dir, "*.json"))
	return len(files)
}

func TestANoteIsSentSignedInAndForgotten(t *testing.T) {
	x, o := newIndex(t)
	if err := o.Send(context.Background(), Note{Logs: []string{"nelsonpc/tmux/2026-11-09.log"}}); err != nil {
		t.Fatal(err)
	}
	if len(x.got) != 1 || !slices.Equal(x.got[0].Logs, []string{"nelsonpc/tmux/2026-11-09.log"}) {
		t.Fatalf("got %+v", x.got)
	}
	if x.tokens[0] != "Bearer tok" {
		t.Fatalf("signed in with %q", x.tokens[0])
	}
	if n := waiting(t, o); n != 0 {
		t.Fatalf("%d notes still waiting", n)
	}
}

// A note session-index didn't take goes with the next one, once, and the same file
// named twice is named once.
func TestANoteWaitsForTheNextWrite(t *testing.T) {
	x, o := newIndex(t)
	x.status = http.StatusBadGateway
	ctx := context.Background()
	if err := o.Send(ctx, Note{Logs: []string{"nelsonpc/tmux/2026-11-09.log"}}); err == nil {
		t.Fatal("a refused note reported success")
	}
	if n := waiting(t, o); n != 1 {
		t.Fatalf("%d notes waiting", n)
	}
	x.status = http.StatusNoContent
	if err := o.Send(ctx, Note{Logs: []string{"nelsonpc/tmux/2026-11-09.log", "nelsonpc/shows/2026-11-09.log"},
		Transcripts: []string{"nelsonpc/projects/p/a.jsonl"}}); err != nil {
		t.Fatal(err)
	}
	if len(x.got) != 1 {
		t.Fatalf("sent %d notes", len(x.got))
	}
	if want := []string{"nelsonpc/shows/2026-11-09.log", "nelsonpc/tmux/2026-11-09.log"}; !slices.Equal(x.got[0].Logs, want) {
		t.Fatalf("logs %v", x.got[0].Logs)
	}
	if !slices.Equal(x.got[0].Transcripts, []string{"nelsonpc/projects/p/a.jsonl"}) {
		t.Fatalf("transcripts %v", x.got[0].Transcripts)
	}
	if n := waiting(t, o); n != 0 {
		t.Fatalf("%d notes still waiting", n)
	}
}

func TestAMalformedNoteIsDroppedLoudly(t *testing.T) {
	x, o := newIndex(t)
	x.status = http.StatusBadRequest
	if err := o.Send(context.Background(), Note{Logs: []string{"wrong"}}); err == nil {
		t.Fatal("a malformed note reported success")
	}
	if n := waiting(t, o); n != 0 {
		t.Fatalf("a malformed note was kept: %d waiting", n)
	}
}

func TestNothingWaitingSendsNothing(t *testing.T) {
	x, o := newIndex(t)
	if err := o.Send(context.Background(), Note{}); err != nil {
		t.Fatal(err)
	}
	if x.requests != 0 {
		t.Fatalf("%d requests with nothing to say", x.requests)
	}
}

func TestLaterSendsFromRunAndReportsWhatFailed(t *testing.T) {
	x, o := newIndex(t)
	x.status = http.StatusBadGateway
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go o.Run(ctx)
	if err := o.Later(Note{Logs: []string{"nas/ntfy/2026-11-09.log"}}); err != nil {
		t.Fatal(err)
	}
	waitFor(t, func() bool { return o.Problem() != nil })
	x.mu.Lock()
	x.status = http.StatusNoContent
	x.mu.Unlock()
	o.Later(Note{Logs: []string{"cluster/home-hub/2026-11-09.log"}})
	waitFor(t, func() bool { return o.Problem() == nil && waiting(t, o) == 0 })
	x.mu.Lock()
	defer x.mu.Unlock()
	if len(x.got) != 1 || len(x.got[0].Logs) != 2 {
		t.Fatalf("got %+v", x.got)
	}
}

// waitFor has no deadline of its own: a busy CI runner outlasted one (AHT-130), and a
// condition that never comes true is caught by go test's timeout, with every goroutine.
func waitFor(t *testing.T, ok func() bool) {
	t.Helper()
	for !ok() {
		time.Sleep(10 * time.Millisecond)
	}
}
