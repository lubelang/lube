// The six answers, by Go's net/http. main PORT (GOMAXPROCS says on how many cores)
package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"net/http"
	"os"
	"strconv"
	"strings"
)

type User struct {
	ID     int    `json:"id"`
	Name   string `json:"name"`
	Email  string `json:"email"`
	Active bool   `json:"active"`
}
type Row struct {
	ID    int
	Name  string
	Price int
}

var security = [][2]string{
	{"Content-Security-Policy", "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'"},
	{"X-Content-Type-Options", "nosniff"}, {"Referrer-Policy", "same-origin"}, {"Cross-Origin-Opener-Policy", "same-origin"},
	{"Cross-Origin-Resource-Policy", "same-origin"}, {"X-Frame-Options", "DENY"},
}
var users []User
var rows []Row

func send(w http.ResponseWriter, kind, cache string, body []byte) {
	h := w.Header()
	for _, s := range security {
		h.Set(s[0], s[1])
	}
	h.Set("Content-Type", kind)
	h.Set("Content-Length", strconv.Itoa(len(body)))
	h.Set("Cache-Control", cache)
	w.Write(body)
}
func text(w http.ResponseWriter, s string) { send(w, "text/plain; charset=utf-8", "no-store", []byte(s)) }

var escaper = strings.NewReplacer("&", "&amp;", "<", "&lt;", ">", "&gt;", `"`, "&quot;", "'", "&#39;") // (as Lube writes them)

func page() []byte {
	var b bytes.Buffer
	b.WriteString("<!doctype html>\n<table><tbody>")
	for _, r := range rows {
		fmt.Fprintf(&b, "<tr><td>%d</td><td>%s</td><td>%d</td></tr>", r.ID, escaper.Replace(r.Name), r.Price)
	}
	b.WriteString("</tbody></table>")
	return b.Bytes()
}

func main() {
	if os.Getenv("BARE") != "" {
		security = nil
	}
	for i := 1; i <= 20; i++ {
		users = append(users, User{i, fmt.Sprintf(`User %d "Ace"`, i), fmt.Sprintf("user%d@example.com", i), i%3 != 0})
	}
	for i := 1; i <= 100; i++ {
		rows = append(rows, Row{i, fmt.Sprintf(`Item <%d> & "co"`, i), i * 3})
	}
	m := http.NewServeMux()
	m.HandleFunc("GET /{$}", func(w http.ResponseWriter, r *http.Request) { text(w, "Hello, World!") })
	m.HandleFunc("GET /hello/{name}", func(w http.ResponseWriter, r *http.Request) {
		text(w, r.URL.Query().Get("greeting")+", "+r.PathValue("name")+"!")
	})
	m.HandleFunc("POST /form", func(w http.ResponseWriter, r *http.Request) {
		price, _ := strconv.Atoi(r.PostFormValue("price"))
		count, _ := strconv.Atoi(r.PostFormValue("count"))
		text(w, fmt.Sprintf("%s: %d", r.PostFormValue("name"), price*count))
	})
	m.HandleFunc("GET /users", func(w http.ResponseWriter, r *http.Request) {
		b, _ := json.Marshal(users)
		send(w, "application/json", "no-store", b)
	})
	m.HandleFunc("GET /page", func(w http.ResponseWriter, r *http.Request) { send(w, "text/html; charset=utf-8", "no-store", page()) })
	m.HandleFunc("GET /static/app.css", func(w http.ResponseWriter, r *http.Request) {
		b, _ := os.ReadFile("public/app.css")
		send(w, "text/css; charset=utf-8", "no-cache", b)
	})
	fmt.Fprintln(os.Stderr, http.ListenAndServe("127.0.0.1:"+os.Args[1], m))
}
