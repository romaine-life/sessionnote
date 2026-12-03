package sessionnote

import (
	"encoding/json"
	"math/rand/v2"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// TestCompare writes Go's answers for note files and notes into $CMP_DIR/go-notes.json, for
// the Rust crate to be checked against (rust/src/compare.rs): json.Unmarshal into a Note
// over generated texts, and json.Marshal of generated notes. Without CMP_DIR it does
// nothing. README.md, Testing.
func TestCompare(t *testing.T) {
	dir := os.Getenv("CMP_DIR")
	if dir == "" {
		t.Skip("CMP_DIR not set")
	}
	// bs is a backslash, so the escapes below are made from a byte and no editor can turn
	// them into their characters.
	bs := string(rune(92))
	type c struct {
		Op  string `json:"op"`
		In  string `json:"in"`
		Out string `json:"out"`
	}
	r := rand.New(rand.NewPCG(84, 52))
	keys := []string{"transcripts", "logs", "Logs", "LOGS", "TRANSCRIPTS", "tran" + string(rune(0x17f)) + "cripts", "other", "log", "", "logs "}
	values := []string{"null", "[]", "[null]", "\"x\"", "5", "{}", "true", "[\"a\",\"b\"]", "[1]", "[\"a\",null,\"c\"]", "[[\"a\"]]",
		"[\"" + bs + "ud800x\"]", "[\"" + bs + "u003c" + bs + "u2028\"]", "[\"é日本\"]", "[\"\xff\xfe\"]", "[\"a\",{}]", "[1e5]", "{\"x\":[1,2]}"}
	value := func() string { return values[r.IntN(len(values))] }
	var cases []c
	for i := 0; i < 5000; i++ {
		var b strings.Builder
		switch r.IntN(12) {
		case 0:
			b.WriteString(value())
		case 1:
			b.WriteString([]string{"", " ", "{", "{\"logs\":", "{\"logs\":[\"a\"]", "{\"logs\":[\"a\"]} x", "nul"}[r.IntN(7)])
		default:
			b.WriteString("{")
			for j := 0; j < r.IntN(5); j++ {
				if j > 0 {
					b.WriteString(",")
				}
				k, _ := json.Marshal(keys[r.IntN(len(keys))])
				b.Write(k)
				b.WriteString(":")
				b.WriteString(value())
			}
			b.WriteString("}")
		}
		var n Note
		out := ""
		if err := json.Unmarshal([]byte(b.String()), &n); err != nil {
			out = "error: " + err.Error()
		} else {
			m, _ := json.Marshal(n)
			out = string(m)
		}
		cases = append(cases, c{"read", b.String(), out})
	}
	// No name of a byte that isn't UTF-8: a Rust String can't hold one, so a Rust writer never has one.
	names := []string{"a", "", "2026/12/03.jsonl", "a<b>&", "  ", "q\"" + bs + "\n\t\x01\x7f", "é日本", string(rune(0xfffd))}
	for i := 0; i < 3000; i++ {
		var n Note
		for j := 0; j < r.IntN(4); j++ {
			n.Transcripts = append(n.Transcripts, names[r.IntN(len(names))])
		}
		for j := 0; j < r.IntN(4); j++ {
			n.Logs = append(n.Logs, names[r.IntN(len(names))])
		}
		if r.IntN(5) == 0 && n.Logs == nil {
			n.Logs = []string{}
		}
		in, _ := json.Marshal(map[string][]string{"transcripts": n.Transcripts, "logs": n.Logs})
		out, _ := json.Marshal(n)
		cases = append(cases, c{"write", string(in), string(out)})
	}
	b, _ := json.Marshal(cases)
	if err := os.WriteFile(filepath.Join(dir, "go-notes.json"), b, 0o644); err != nil {
		t.Fatal(err)
	}
	t.Logf("%d cases", len(cases))
}
