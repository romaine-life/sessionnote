package main

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"

	"forgejo.romaine.life/romaine-life/netclient"
	"forgejo.romaine.life/romaine-life/sessionnote"
)

type file struct {
	Name string `json:"name"`
	B64  string `json:"b64"`
	Dir  bool   `json:"dir"`
}
type op struct {
	Op          string   `json:"op"`
	Transcripts []string `json:"transcripts"`
	Logs        []string `json:"logs"`
}
type scenario struct {
	ID       string `json:"id"`
	Files    []file `json:"files"`
	Ops      []op   `json:"ops"`
	Status   int    `json:"status"`
	BodyHex  string `json:"body_hex"`
	TokenErr string `json:"token_err"`
	URL      string `json:"url"`
	NoDir    bool   `json:"no_dir"`
}

var gen = regexp.MustCompile(`^\d+-[0-9a-f]{16}\.(json|tmp)$`)

func main() {
	var scs []scenario
	b, _ := os.ReadFile(os.Args[1])
	if err := json.Unmarshal(b, &scs); err != nil {
		panic(err)
	}
	rec, _ := os.ReadFile(os.Args[2])
	base := os.Args[3]
	enc := json.NewEncoder(os.Stdout)
	for _, sc := range scs {
		dir := filepath.Join(base, sc.ID)
		if !sc.NoDir {
			os.MkdirAll(dir, 0o755)
		}
		for _, f := range sc.Files {
			p := filepath.Join(dir, f.Name)
			if f.Dir {
				os.MkdirAll(p, 0o755)
				continue
			}
			data, _ := base64.StdEncoding.DecodeString(f.B64)
			os.WriteFile(p, data, 0o644)
		}
		o := sessionnote.New(dir, func(context.Context) (string, error) {
			if sc.TokenErr != "" {
				return "", errors.New(sc.TokenErr)
			}
			return "tok-" + sc.ID, nil
		})
		o.HTTP = netclient.New(netclient.Options{NoRetry: true})
		o.URL = fmt.Sprintf("http://%s/s/%d/%s/%s/changed", rec, sc.Status, sc.BodyHex, sc.ID)
		if sc.URL != "" {
			o.URL = sc.URL
		}
		var errs []string
		for _, p := range sc.Ops {
			n := sessionnote.Note{Transcripts: p.Transcripts, Logs: p.Logs}
			var err error
			switch p.Op {
			case "send":
				err = o.Send(context.Background(), n)
			case "later":
				err = o.Later(n)
			case "flush":
				err = o.Flush(context.Background())
			}
			s := "<nil>"
			if err != nil {
				s = strings.ReplaceAll(err.Error(), dir, "<DIR>")
			}
			errs = append(errs, s)
		}
		var left []string
		entries, _ := os.ReadDir(dir)
		for _, e := range entries {
			name := e.Name()
			if gen.MatchString(name) {
				name = "<new>" + filepath.Ext(name)
			}
			if e.IsDir() {
				left = append(left, name+"/")
				continue
			}
			data, _ := os.ReadFile(filepath.Join(dir, e.Name()))
			left = append(left, name+"="+string(data))
		}
		sort.Strings(left)
		enc.Encode(map[string]any{"id": sc.ID, "errs": errs, "left": left})
	}
}
