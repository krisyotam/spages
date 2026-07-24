package server

import (
	"bytes"
	"crypto/subtle"
	"encoding/json"
	"errors"
	"fmt"
	"html/template"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"

	"github.com/yuin/goldmark"
	"github.com/yuin/goldmark/ast"
	"github.com/yuin/goldmark/extension"
	"github.com/yuin/goldmark/parser"
	"github.com/yuin/goldmark/renderer/html"
	"github.com/yuin/goldmark/text"
)

const MaxBodyBytes int64 = 1 << 20

var slugRE = regexp.MustCompile(`^[a-z0-9](?:[a-z0-9-]{0,62}[a-z0-9])?$`)

var reserved = map[string]bool{
	"api": true, "healthz": true, "health": true, "status": true, "assets": true,
	"static": true, "favicon.ico": true, "robots.txt": true, "index": true, "admin": true,
}

type Config struct {
	Token   string
	BaseURL string
	DataDir string
}

type Server struct {
	cfg Config
	mux *http.ServeMux
	md  goldmark.Markdown
	mu  sync.Mutex
}

type Page struct {
	Slug      string `json:"slug"`
	Title     string `json:"title"`
	Content   string `json:"content,omitempty"`
	URL       string `json:"url"`
	CreatedAt string `json:"created_at"`
	UpdatedAt string `json:"updated_at"`
}

type pageRequest struct {
	Title   string `json:"title"`
	Content string `json:"content"`
	Slug    string `json:"slug"`
}

type pageTemplateData struct {
	Title string
	URL   string
	Body  template.HTML
	HasH1 bool
}

func New(cfg Config) (*Server, error) {
	if cfg.Token == "" {
		return nil, errors.New("SPAGES_TOKEN is required")
	}
	if cfg.BaseURL == "" {
		cfg.BaseURL = "http://127.0.0.1:3090"
	}
	if cfg.DataDir == "" {
		cfg.DataDir = "./data"
	}
	if err := os.MkdirAll(filepath.Join(cfg.DataDir, "pages"), 0755); err != nil {
		return nil, err
	}
	s := &Server{cfg: cfg, mux: http.NewServeMux(), md: goldmark.New(goldmark.WithExtensions(extension.Table, extension.Strikethrough, extension.TaskList), goldmark.WithParserOptions(parser.WithAutoHeadingID()), goldmark.WithRendererOptions(html.WithXHTML()))}
	s.routes()
	return s, nil
}

func (s *Server) Handler() http.Handler { return s.mux }

func (s *Server) routes() {
	s.mux.HandleFunc("/healthz", s.health)
	s.mux.HandleFunc("/api/status", s.auth(s.status))
	s.mux.HandleFunc("/api/pages", s.auth(s.pages))
	s.mux.HandleFunc("/api/pages/", s.auth(s.page))
	s.mux.HandleFunc("/", s.public)
}

func (s *Server) auth(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		got := strings.TrimPrefix(r.Header.Get("Authorization"), "Bearer ")
		if subtle.ConstantTimeCompare([]byte(got), []byte(s.cfg.Token)) != 1 {
			writeErr(w, http.StatusUnauthorized, "unauthorized")
			return
		}
		next(w, r)
	}
}

func (s *Server) health(w http.ResponseWriter, r *http.Request) {
	if !allow(w, r, http.MethodGet, http.MethodHead) {
		return
	}
	w.WriteHeader(http.StatusOK)
	if r.Method != http.MethodHead {
		_, _ = w.Write([]byte("ok\n"))
	}
}

func (s *Server) status(w http.ResponseWriter, r *http.Request) {
	if !allow(w, r, http.MethodGet) {
		return
	}
	writeJSON(w, http.StatusOK, map[string]string{"status": "ok"})
}

func (s *Server) pages(w http.ResponseWriter, r *http.Request) {
	switch r.Method {
	case http.MethodPost:
		var req pageRequest
		if !decodeJSON(w, r, &req) {
			return
		}
		if strings.TrimSpace(req.Content) == "" {
			writeErr(w, 400, "content is required")
			return
		}
		title := strings.TrimSpace(req.Title)
		if title == "" {
			title = "Untitled"
		}
		slug := strings.TrimSpace(req.Slug)
		if slug == "" {
			slug = slugify(title)
		}
		if !validSlug(slug) {
			writeErr(w, 400, "invalid slug")
			return
		}
		p, err := s.create(title, req.Content, slug)
		if err != nil {
			writeErr(w, 500, "internal server error")
			return
		}
		writeJSON(w, http.StatusCreated, p)
	case http.MethodGet:
		pages, err := s.list()
		if err != nil {
			writeErr(w, 500, "internal server error")
			return
		}
		writeJSON(w, 200, pages)
	default:
		w.Header().Set("Allow", "GET, POST")
		writeErr(w, 405, "method not allowed")
	}
}

func (s *Server) page(w http.ResponseWriter, r *http.Request) {
	slug := strings.TrimPrefix(r.URL.Path, "/api/pages/")
	if !validSlug(slug) {
		writeErr(w, 400, "invalid slug")
		return
	}
	switch r.Method {
	case http.MethodGet:
		p, err := s.read(slug, true)
		if err != nil {
			if os.IsNotExist(err) {
				writeErr(w, 404, "not found")
			} else {
				writeErr(w, 500, "internal server error")
			}
			return
		}
		writeJSON(w, 200, p)
	case http.MethodPut:
		var req pageRequest
		if !decodeJSON(w, r, &req) {
			return
		}
		if strings.TrimSpace(req.Content) == "" {
			writeErr(w, 400, "content is required")
			return
		}
		title := strings.TrimSpace(req.Title)
		if title == "" {
			title = "Untitled"
		}
		p, err := s.update(slug, title, req.Content)
		if err != nil {
			if os.IsNotExist(err) {
				writeErr(w, 404, "not found")
			} else {
				writeErr(w, 500, "internal server error")
			}
			return
		}
		writeJSON(w, 200, p)
	case http.MethodDelete:
		if err := s.delete(slug); err != nil {
			if os.IsNotExist(err) {
				writeErr(w, 404, "not found")
			} else {
				writeErr(w, 500, "internal server error")
			}
			return
		}
		w.WriteHeader(204)
	default:
		w.Header().Set("Allow", "GET, PUT, DELETE")
		writeErr(w, 405, "method not allowed")
	}
}

func (s *Server) public(w http.ResponseWriter, r *http.Request) {
	if !allow(w, r, http.MethodGet, http.MethodHead) {
		return
	}
	if r.URL.Path == "/" {
		s.landing(w, r)
		return
	}
	slug := strings.TrimPrefix(r.URL.Path, "/")
	if !validSlug(slug) {
		http.NotFound(w, r)
		return
	}
	b, err := os.ReadFile(filepath.Join(s.pageDir(slug), "index.html"))
	if err != nil {
		http.NotFound(w, r)
		return
	}
	publicHeaders(w)
	w.Header().Set("Content-Security-Policy", "default-src 'none'; img-src https: data:; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'")
	if r.Method != http.MethodHead {
		_, _ = w.Write(b)
	}
}

func (s *Server) landing(w http.ResponseWriter, r *http.Request) {
	publicHeaders(w)
	w.Header().Set("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'")
	if r.Method != http.MethodHead {
		_, _ = io.WriteString(w, landingHTML)
	}
}

func (s *Server) create(title, content, wanted string) (Page, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	slug := wanted
	for i := 2; exists(s.pageDir(slug)); i++ {
		base := wanted
		suf := fmt.Sprintf("-%d", i)
		if len(base)+len(suf) > 64 {
			base = strings.TrimRight(base[:64-len(suf)], "-")
		}
		slug = base + suf
	}
	now := time.Now().UTC().Format(time.RFC3339)
	p := Page{Slug: slug, Title: title, Content: content, URL: s.url(slug), CreatedAt: now, UpdatedAt: now}
	if err := s.write(p); err != nil {
		_ = os.RemoveAll(s.pageDir(slug))
		return Page{}, err
	}
	return p, nil
}

func (s *Server) update(slug, title, content string) (Page, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	old, err := s.read(slug, true)
	if err != nil {
		return Page{}, err
	}
	old.Title, old.Content, old.UpdatedAt = title, content, time.Now().UTC().Format(time.RFC3339)
	return old, s.write(old)
}

func (s *Server) delete(slug string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if !exists(s.pageDir(slug)) {
		return os.ErrNotExist
	}
	return os.RemoveAll(s.pageDir(slug))
}

func (s *Server) read(slug string, withContent bool) (Page, error) {
	var p Page
	b, err := os.ReadFile(filepath.Join(s.pageDir(slug), "meta.json"))
	if err != nil {
		return p, err
	}
	if err := json.Unmarshal(b, &p); err != nil {
		return p, err
	}
	p.URL = s.url(p.Slug)
	if withContent {
		c, err := os.ReadFile(filepath.Join(s.pageDir(slug), "page.md"))
		if err != nil {
			return p, err
		}
		p.Content = string(c)
	}
	return p, nil
}

func (s *Server) list() ([]Page, error) {
	ents, err := os.ReadDir(filepath.Join(s.cfg.DataDir, "pages"))
	if err != nil {
		return nil, err
	}
	out := []Page{}
	for _, e := range ents {
		if e.IsDir() {
			if p, err := s.read(e.Name(), false); err == nil {
				out = append(out, p)
			}
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].UpdatedAt > out[j].UpdatedAt })
	return out, nil
}

func (s *Server) write(p Page) error {
	dir := s.pageDir(p.Slug)
	if err := os.MkdirAll(dir, 0755); err != nil {
		return err
	}
	if err := atomicWriteFile(filepath.Join(dir, "page.md"), []byte(p.Content), 0644); err != nil {
		return err
	}
	meta := p
	meta.Content = ""
	b, err := json.MarshalIndent(meta, "", "  ")
	if err != nil {
		return err
	}
	if err := atomicWriteFile(filepath.Join(dir, "meta.json"), b, 0644); err != nil {
		return err
	}
	html, err := s.render(p)
	if err != nil {
		return err
	}
	return atomicWriteFile(filepath.Join(dir, "index.html"), []byte(html), 0644)
}

func (s *Server) render(p Page) (string, error) {
	src := []byte(p.Content)
	var body bytes.Buffer
	if err := s.md.Convert(src, &body); err != nil {
		return "", err
	}
	data := pageTemplateData{
		Title: p.Title,
		URL:   p.URL,
		Body:  template.HTML(body.String()),
		HasH1: s.hasH1(src),
	}
	var out bytes.Buffer
	if err := pageT.Execute(&out, data); err != nil {
		return "", err
	}
	return out.String(), nil
}

func (s *Server) hasH1(src []byte) bool {
	doc := s.md.Parser().Parse(text.NewReader(src))
	found := false
	_ = ast.Walk(doc, func(n ast.Node, entering bool) (ast.WalkStatus, error) {
		if entering {
			if heading, ok := n.(*ast.Heading); ok && heading.Level == 1 {
				found = true
				return ast.WalkStop, nil
			}
		}
		return ast.WalkContinue, nil
	})
	return found
}

func (s *Server) pageDir(slug string) string { return filepath.Join(s.cfg.DataDir, "pages", slug) }
func (s *Server) url(slug string) string     { return strings.TrimRight(s.cfg.BaseURL, "/") + "/" + slug }

func validSlug(slug string) bool {
	return slugRE.MatchString(slug) && !reserved[slug] && !strings.Contains(slug, "--")
}
func exists(path string) bool { _, err := os.Stat(path); return err == nil }

func slugify(s string) string {
	s = strings.ToLower(s)
	var b strings.Builder
	dash := false
	for _, r := range s {
		if r >= 'a' && r <= 'z' || r >= '0' && r <= '9' {
			b.WriteRune(r)
			dash = false
		} else if !dash {
			b.WriteByte('-')
			dash = true
		}
	}
	out := strings.Trim(b.String(), "-")
	if out == "" {
		out = "page"
	}
	if len(out) > 64 {
		out = strings.Trim(out[:64], "-")
	}
	return out
}

func decodeJSON(w http.ResponseWriter, r *http.Request, v interface{}) bool {
	r.Body = http.MaxBytesReader(w, r.Body, MaxBodyBytes)
	dec := json.NewDecoder(r.Body)
	dec.DisallowUnknownFields()
	if err := dec.Decode(v); err != nil {
		var maxErr *http.MaxBytesError
		if errors.As(err, &maxErr) {
			writeErr(w, http.StatusRequestEntityTooLarge, "request body too large")
		} else {
			writeErr(w, http.StatusBadRequest, "invalid json")
		}
		return false
	}
	if err := dec.Decode(&struct{}{}); err != io.EOF {
		writeErr(w, http.StatusBadRequest, "invalid json")
		return false
	}
	return true
}

func atomicWriteFile(path string, data []byte, perm os.FileMode) error {
	dir := filepath.Dir(path)
	f, err := os.CreateTemp(dir, ".tmp-*")
	if err != nil {
		return err
	}
	tmp := f.Name()
	defer os.Remove(tmp)
	if _, err := f.Write(data); err != nil {
		_ = f.Close()
		return err
	}
	if err := f.Chmod(perm); err != nil {
		_ = f.Close()
		return err
	}
	if err := f.Close(); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

func allow(w http.ResponseWriter, r *http.Request, methods ...string) bool {
	for _, method := range methods {
		if r.Method == method {
			return true
		}
	}
	w.Header().Set("Allow", strings.Join(methods, ", "))
	writeErr(w, http.StatusMethodNotAllowed, "method not allowed")
	return false
}

func publicHeaders(w http.ResponseWriter) {
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("Referrer-Policy", "no-referrer")
}

func writeJSON(w http.ResponseWriter, code int, v interface{}) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}
func writeErr(w http.ResponseWriter, code int, msg string) {
	writeJSON(w, code, map[string]string{"error": msg})
}

var landingHTML = `<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Simple Pages</title><style>body{margin:0;font:18px/1.6 system-ui,sans-serif;background:#faf7f0;color:#1f2937}main{max-width:760px;margin:12vh auto;padding:2rem}h1{font-size:clamp(2.2rem,7vw,5rem);line-height:1}.card{background:#fff;border:1px solid #e5e7eb;border-radius:22px;padding:2rem;box-shadow:0 20px 60px #0001}@media(prefers-color-scheme:dark){body{background:#111827;color:#f9fafb}.card{background:#1f2937;border-color:#374151}}</style><main><div class="card"><h1>Simple Pages</h1><p>Publish Markdown from agents and scripts to clean public URLs.</p><p>Use <code>spages publish file.md</code>.</p></div></main></html>`

var pageT = template.Must(template.New("page").Parse(`<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>{{.Title}}</title><meta property="og:title" content="{{.Title}}"><meta property="og:type" content="article"><meta property="og:url" content="{{.URL}}"><style>` + css + `</style></head><body><main class="page"><article>{{if not .HasH1}}<header><h1>{{.Title}}</h1></header>{{end}}{{.Body}}</article></main></body></html>`))

const css = `:root{color-scheme:light dark;--bg:#fbf8f1;--fg:#1f2937;--muted:#6b7280;--card:#fff;--line:#e5e7eb;--accent:#7c3aed}*{box-sizing:border-box}body{margin:0;background:radial-gradient(circle at top,#ede9fe,var(--bg) 38%);color:var(--fg);font:18px/1.7 ui-serif,Georgia,serif}.page{max-width:880px;margin:0 auto;padding:5rem 1.25rem}article{background:color-mix(in srgb,var(--card) 92%,transparent);border:1px solid var(--line);border-radius:28px;padding:clamp(1.3rem,4vw,4rem);box-shadow:0 24px 80px #00000012}h1,h2,h3{font-family:ui-sans-serif,system-ui,sans-serif;line-height:1.15}h1{font-size:clamp(2.1rem,6vw,4.4rem);margin:0 0 2rem}h2{margin-top:2.2rem}a{color:var(--accent)}p,ul,ol,blockquote,pre,table{margin:1.15rem 0}code{font:0.9em ui-monospace,SFMono-Regular,Menlo,monospace;background:#0000000b;border:1px solid var(--line);border-radius:.35rem;padding:.1rem .28rem}pre{overflow:auto;background:#111827;color:#f9fafb;border-radius:18px;padding:1.1rem}pre code{background:transparent;border:0;color:inherit;padding:0}blockquote{border-left:5px solid var(--accent);padding-left:1rem;color:var(--muted)}table{border-collapse:collapse;width:100%;display:block;overflow:auto}th,td{border:1px solid var(--line);padding:.55rem .75rem}img{max-width:100%;border-radius:14px}@media(prefers-color-scheme:dark){:root{--bg:#0f172a;--fg:#f8fafc;--muted:#cbd5e1;--card:#111827;--line:#334155;--accent:#c4b5fd}body{background:radial-gradient(circle at top,#312e81,var(--bg) 35%)}article{box-shadow:0 24px 80px #0008}code{background:#ffffff12}}`
