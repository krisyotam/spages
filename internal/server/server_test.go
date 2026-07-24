package server

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func testSrv(t *testing.T) (*Server, *httptest.Server) {
	t.Helper()
	s, err := New(Config{Token: "secret", BaseURL: "http://example.test", DataDir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	return s, httptest.NewServer(s.Handler())
}

func api(t *testing.T, ts *httptest.Server, method, path, body, tok string) *http.Response {
	t.Helper()
	req, _ := http.NewRequest(method, ts.URL+path, strings.NewReader(body))
	if tok != "" {
		req.Header.Set("Authorization", "Bearer "+tok)
	}
	if body != "" {
		req.Header.Set("Content-Type", "application/json")
	}
	res, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	return res
}

func TestAuth(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	if res := api(t, ts, "GET", "/api/pages", "", "bad"); res.StatusCode != 401 {
		t.Fatalf("got %d", res.StatusCode)
	} else {
		_ = res.Body.Close()
	}
	if res := api(t, ts, "GET", "/api/pages", "", "secret"); res.StatusCode != 200 {
		t.Fatalf("got %d", res.StatusCode)
	} else {
		_ = res.Body.Close()
	}
}

func TestAuthenticatedStatus(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	if res := api(t, ts, "GET", "/api/status", "", "bad"); res.StatusCode != 401 {
		t.Fatalf("bad token got %d", res.StatusCode)
	} else {
		_ = res.Body.Close()
	}
	if res := api(t, ts, "GET", "/api/status", "", "secret"); res.StatusCode != 200 {
		t.Fatalf("good token got %d", res.StatusCode)
	} else {
		_ = res.Body.Close()
	}
}

func TestPublishAndPublicGet(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	res := api(t, ts, "POST", "/api/pages", `{"title":"Hello","slug":"hello","content":"# Hello\nworld"}`, "secret")
	if res.StatusCode != 201 {
		t.Fatalf("got %d", res.StatusCode)
	}
	_ = res.Body.Close()
	pub, _ := http.Get(ts.URL + "/hello")
	buf := new(bytes.Buffer)
	_, _ = buf.ReadFrom(pub.Body)
	_ = pub.Body.Close()
	if pub.StatusCode != 200 || !strings.Contains(buf.String(), "<h1 id=\"hello\">Hello</h1>") || pub.Header.Get("X-Content-Type-Options") != "nosniff" || pub.Header.Get("Referrer-Policy") != "no-referrer" {
		t.Fatalf("public failed: %d %s", pub.StatusCode, buf.String())
	}
	if got := strings.Count(buf.String(), "<h1"); got != 1 {
		t.Fatalf("got %d h1s: %s", got, buf.String())
	}
}

func TestRenderInjectsTitleH1WhenMarkdownHasNoH1(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	res := api(t, ts, "POST", "/api/pages", `{"title":"Hello","slug":"no-h1","content":"body"}`, "secret")
	if res.StatusCode != 201 {
		t.Fatalf("got %d", res.StatusCode)
	}
	_ = res.Body.Close()
	pub, _ := http.Get(ts.URL + "/no-h1")
	buf := new(bytes.Buffer)
	_, _ = buf.ReadFrom(pub.Body)
	_ = pub.Body.Close()
	if got := strings.Count(buf.String(), "<h1"); got != 1 || !strings.Contains(buf.String(), "<h1>Hello</h1>") {
		t.Fatalf("title h1 not injected once; got %d h1s: %s", got, buf.String())
	}
}

func TestPublicHeadAndAllow(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	res := api(t, ts, "POST", "/api/pages", `{"title":"Hello","slug":"head","content":"# Hello"}`, "secret")
	_ = res.Body.Close()
	req, _ := http.NewRequest(http.MethodHead, ts.URL+"/head", nil)
	pub, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	_ = pub.Body.Close()
	if pub.StatusCode != 200 || pub.Header.Get("Content-Type") != "text/html; charset=utf-8" {
		t.Fatalf("HEAD got %d %q", pub.StatusCode, pub.Header.Get("Content-Type"))
	}
	bad := api(t, ts, http.MethodPost, "/head", "", "")
	defer bad.Body.Close()
	if bad.StatusCode != 405 || bad.Header.Get("Allow") != "GET, HEAD" {
		t.Fatalf("405 got %d allow %q", bad.StatusCode, bad.Header.Get("Allow"))
	}
}

func TestRawHTMLDisabled(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	_ = api(t, ts, "POST", "/api/pages", `{"title":"<bad>","slug":"xss","content":"<script>alert(1)</script>"}`, "secret")
	pub, _ := http.Get(ts.URL + "/xss")
	buf := new(bytes.Buffer)
	_, _ = buf.ReadFrom(pub.Body)
	_ = pub.Body.Close()
	if strings.Contains(buf.String(), "<script>") || !strings.Contains(buf.String(), "raw HTML omitted") || !strings.Contains(pub.Header.Get("Content-Security-Policy"), "default-src 'none'") {
		t.Fatalf("xss not blocked: %s", buf.String())
	}
}

func TestInvalidSlugs(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	for _, slug := range []string{"api", "../x", "Bad", "a_b", "-x", "x-", strings.Repeat("a", 65)} {
		res := api(t, ts, "POST", "/api/pages", `{"title":"T","slug":"`+slug+`","content":"x"}`, "secret")
		if res.StatusCode != 400 {
			t.Fatalf("%s got %d", slug, res.StatusCode)
		}
	}
}

func TestCollision(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	_ = api(t, ts, "POST", "/api/pages", `{"title":"T","slug":"same","content":"x"}`, "secret")
	res := api(t, ts, "POST", "/api/pages", `{"title":"T","slug":"same","content":"x"}`, "secret")
	var p Page
	_ = json.NewDecoder(res.Body).Decode(&p)
	_ = res.Body.Close()
	if p.Slug != "same-2" {
		t.Fatalf("got %q", p.Slug)
	}
}

func TestUpdateAndDelete(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	res := api(t, ts, "POST", "/api/pages", `{"title":"T","slug":"up","content":"old"}`, "secret")
	_ = res.Body.Close()
	res = api(t, ts, "PUT", "/api/pages/up", `{"title":"New","content":"# New\nbody"}`, "secret")
	var p Page
	_ = json.NewDecoder(res.Body).Decode(&p)
	_ = res.Body.Close()
	if p.Slug != "up" || p.Title != "New" {
		t.Fatal(p)
	}
	pub, _ := http.Get(ts.URL + "/up")
	buf := new(bytes.Buffer)
	_, _ = buf.ReadFrom(pub.Body)
	_ = pub.Body.Close()
	if !strings.Contains(buf.String(), "<h1 id=\"new\">New</h1>") || strings.Contains(buf.String(), "old") {
		t.Fatalf("not rerendered: %s", buf.String())
	}
	res = api(t, ts, "DELETE", "/api/pages/up", "", "secret")
	if res.StatusCode != 204 {
		t.Fatalf("delete %d", res.StatusCode)
	}
	_ = res.Body.Close()
	pub, _ = http.Get(ts.URL + "/up")
	_ = pub.Body.Close()
	if pub.StatusCode != 404 {
		t.Fatalf("public %d", pub.StatusCode)
	}
}

func TestNonexistentUpdateDelete(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	res := api(t, ts, "PUT", "/api/pages/missing", `{"title":"T","content":"x"}`, "secret")
	if res.StatusCode != 404 {
		t.Fatalf("update got %d", res.StatusCode)
	}
	_ = res.Body.Close()
	res = api(t, ts, "DELETE", "/api/pages/missing", "", "secret")
	if res.StatusCode != 404 {
		t.Fatalf("delete got %d", res.StatusCode)
	}
	_ = res.Body.Close()
}

func TestBodyLimit(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	big := strings.Repeat("x", int(MaxBodyBytes)+100)
	res := api(t, ts, "POST", "/api/pages", `{"title":"T","slug":"big","content":"`+big+`"}`, "secret")
	if res.StatusCode != 413 {
		t.Fatalf("got %d", res.StatusCode)
	}
	_ = res.Body.Close()
}

func TestRejectTrailingJSON(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	res := api(t, ts, "POST", "/api/pages", `{"title":"T","slug":"trail","content":"x"} {}`, "secret")
	if res.StatusCode != 400 {
		t.Fatalf("got %d", res.StatusCode)
	}
	_ = res.Body.Close()
}

func TestTitleEscaping(t *testing.T) {
	_, ts := testSrv(t)
	defer ts.Close()
	res := api(t, ts, "POST", "/api/pages", `{"title":"A < B","slug":"escape","content":"x"}`, "secret")
	_ = res.Body.Close()
	pub, _ := http.Get(ts.URL + "/escape")
	buf := new(bytes.Buffer)
	_, _ = buf.ReadFrom(pub.Body)
	_ = pub.Body.Close()
	if strings.Contains(buf.String(), "<title>A < B</title>") || !strings.Contains(buf.String(), "A &lt; B") {
		t.Fatalf("title was not escaped: %s", buf.String())
	}
}
