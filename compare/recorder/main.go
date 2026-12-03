// recorder answers /s/<status>/<hex body>/... with that status and body, and prints each
// request it got as one JSON line.
package main

import (
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"sort"
	"strconv"
	"strings"
)

func main() {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		panic(err)
	}
	fmt.Fprintln(os.Stderr, ln.Addr().String())
	os.WriteFile(os.Args[1], []byte(ln.Addr().String()), 0o644)
	enc := json.NewEncoder(os.Stdout)
	http.Serve(ln, http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		body, _ := io.ReadAll(r.Body)
		var hs []string
		for k, v := range r.Header {
			hs = append(hs, k+": "+strings.Join(v, ","))
		}
		sort.Strings(hs)
		enc.Encode(map[string]any{"method": r.Method, "uri": r.RequestURI, "headers": hs, "body": string(body), "len": r.ContentLength})
		parts := strings.Split(r.URL.Path, "/")
		st, _ := strconv.Atoi(parts[2])
		b, _ := hex.DecodeString(parts[3])
		w.WriteHeader(st)
		w.Write(b)
	}))
}
