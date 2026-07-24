#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define RESPONSE_MAX (2 * 1024 * 1024)

struct buf {
  char *p;
  size_t n;
};

static void die_oom(void) {
  fputs("spages: out of memory\n", stderr);
  exit(1);
}

static void *xmalloc(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p)
    die_oom();
  return p;
}

static char *xstrdup(const char *s) {
  char *p = strdup(s ? s : "");
  if (!p)
    die_oom();
  return p;
}

static char *xstrndup(const char *s, size_t n) {
  char *p = xmalloc(n + 1);
  memcpy(p, s, n);
  p[n] = 0;
  return p;
}

static char *xasprintf2(const char *a, const char *b) {
  size_t an = strlen(a), bn = strlen(b);
  char *p = xmalloc(an + bn + 1);
  memcpy(p, a, an);
  memcpy(p + an, b, bn + 1);
  return p;
}

static char *xasprintf3(const char *a, const char *b, const char *c) {
  char *ab = xasprintf2(a, b);
  char *out = xasprintf2(ab, c);
  free(ab);
  return out;
}

static size_t cb(char *ptr, size_t size, size_t nmemb, void *u) {
  size_t m = size * nmemb;
  struct buf *b = u;

  if (size && m / size != nmemb)
    return 0;
  if (b->n + m > RESPONSE_MAX)
    return 0;

  char *q = realloc(b->p, b->n + m + 1);
  if (!q)
    return 0;
  b->p = q;
  memcpy(b->p + b->n, ptr, m);
  b->n += m;
  b->p[b->n] = 0;
  return m;
}

static char *readall(const char *path) {
  FILE *f = !strcmp(path, "-") ? stdin : fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "spages: %s: %s\n", path, strerror(errno));
    exit(1);
  }

  struct buf b = {0};
  char tmp[8192];
  size_t n;
  while ((n = fread(tmp, 1, sizeof tmp, f))) {
    if (memchr(tmp, 0, n)) {
      fprintf(stderr, "spages: %s: NUL byte in Markdown input\n", path);
      exit(1);
    }
    char *q = realloc(b.p, b.n + n + 1);
    if (!q)
      die_oom();
    b.p = q;
    memcpy(b.p + b.n, tmp, n);
    b.n += n;
  }
  if (ferror(f)) {
    fprintf(stderr, "spages: %s: read error\n", path);
    exit(1);
  }
  if (f != stdin && fclose(f)) {
    fprintf(stderr, "spages: %s: close error\n", path);
    exit(1);
  }
  if (!b.p)
    b.p = xstrdup("");
  else
    b.p[b.n] = 0;
  return b.p;
}

static char *jsonesc(const char *s) {
  size_t cap = strlen(s) * 2 + 3, n = 0;
  char *o = xmalloc(cap);
  o[n++] = '"';
  for (; *s; s++) {
    unsigned char c = *s;
    if (n + 8 >= cap) {
      cap *= 2;
      char *q = realloc(o, cap);
      if (!q)
        die_oom();
      o = q;
    }
    if (c == '"' || c == '\\') {
      o[n++] = '\\';
      o[n++] = c;
    } else if (c == '\n') {
      o[n++] = '\\';
      o[n++] = 'n';
    } else if (c == '\r') {
      o[n++] = '\\';
      o[n++] = 'r';
    } else if (c == '\t') {
      o[n++] = '\\';
      o[n++] = 't';
    } else if (c < 32) {
      n += snprintf(o + n, cap - n, "\\u%04x", c);
    } else {
      o[n++] = c;
    }
  }
  o[n++] = '"';
  o[n] = 0;
  return o;
}

static char *infer_title(const char *path, const char *content) {
  const char *p = content;
  while (*p) {
    const char *e = strchr(p, '\n');
    size_t len = e ? (size_t)(e - p) : strlen(p);
    if (len > 2 && p[0] == '#' && p[1] == ' ')
      return xstrndup(p + 2, len - 2);
    if (!e)
      break;
    p = e + 1;
  }
  if (path && strcmp(path, "-")) {
    const char *b = strrchr(path, '/');
    char *t = xstrdup(b ? b + 1 : path);
    char *d = strrchr(t, '.');
    if (d)
      *d = 0;
    return t;
  }
  return xstrdup("Untitled");
}

static char *config_path(void) {
  const char *xdg = getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg)
    return xasprintf2(xdg, "/spages/config");
  const char *home = getenv("HOME");
  if (!home)
    return NULL;
  return xasprintf2(home, "/.config/spages/config");
}

static FILE *open_config(char **pathp) {
  char *path = config_path();
  if (!path)
    return NULL;

  struct stat st;
  if (stat(path, &st)) {
    free(path);
    return NULL;
  }
  if (st.st_mode & 0077) {
    fprintf(stderr,
            "spages: refusing insecure config permissions on %s; run chmod 600 "
            "%s\n",
            path, path);
    free(path);
    return NULL;
  }
  FILE *f = fopen(path, "r");
  if (!f) {
    fprintf(stderr, "spages: %s: %s\n", path, strerror(errno));
    free(path);
    return NULL;
  }
  *pathp = path;
  return f;
}

static char *cfgval(const char *key) {
  char *path = NULL;
  FILE *f = open_config(&path);
  if (!f)
    return NULL;

  char line[4096], prefix[64];
  snprintf(prefix, sizeof prefix, "%s=", key);
  while (fgets(line, sizeof line, f)) {
    if (!strncmp(line, prefix, strlen(prefix))) {
      char *v = xstrdup(line + strlen(prefix));
      v[strcspn(v, "\r\n")] = 0;
      fclose(f);
      free(path);
      return v;
    }
  }
  fclose(f);
  free(path);
  return NULL;
}

static char *envcfg(const char *env, const char *key) {
  const char *v = getenv(env);
  if (v && *v)
    return xstrdup(v);
  return cfgval(key);
}

static const char *skipws(const char *p) {
  while (p && isspace((unsigned char)*p))
    p++;
  return p;
}

static int hexval(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static char *parse_json_string(const char **pp) {
  const char *p = skipws(*pp);
  if (!p || *p != '"')
    return NULL;
  p++;
  struct buf b = {0};
  while (*p && *p != '"') {
    unsigned char c = *p++;
    if (c < 32) {
      free(b.p);
      return NULL;
    }
    if (c == '\\') {
      c = *p++;
      switch (c) {
      case '"':
      case '\\':
      case '/':
        break;
      case 'b':
        c = '\b';
        break;
      case 'f':
        c = '\f';
        break;
      case 'n':
        c = '\n';
        break;
      case 'r':
        c = '\r';
        break;
      case 't':
        c = '\t';
        break;
      case 'u':
        for (int i = 0; i < 4; i++) {
          if (hexval(p[i]) < 0) {
            free(b.p);
            return NULL;
          }
        }
        p += 4;
        c = '?';
        break;
      default:
        free(b.p);
        return NULL;
      }
    }
    char *q = realloc(b.p, b.n + 2);
    if (!q)
      die_oom();
    b.p = q;
    b.p[b.n++] = c;
  }
  if (*p != '"') {
    free(b.p);
    return NULL;
  }
  p++;
  if (!b.p)
    b.p = xstrdup("");
  else
    b.p[b.n] = 0;
  *pp = p;
  return b.p;
}

static char *extract(const char *json, const char *key) {
  if (!json || !key)
    return NULL;
  const char *p = skipws(json);
  if (*p != '{')
    return NULL;
  p++;
  for (;;) {
    p = skipws(p);
    if (*p == '}')
      return NULL;
    char *k = parse_json_string(&p);
    if (!k)
      return NULL;
    p = skipws(p);
    if (*p++ != ':') {
      free(k);
      return NULL;
    }
    p = skipws(p);
    if (!strcmp(k, key)) {
      free(k);
      return parse_json_string(&p);
    }
    free(k);
    if (*p == '"') {
      char *drop = parse_json_string(&p);
      free(drop);
    } else {
      while (*p && *p != ',' && *p != '}')
        p++;
    }
    p = skipws(p);
    if (*p == ',')
      p++;
  }
}

static char *trim_base(char *base) {
  size_t n = strlen(base);
  while (n > 0 && base[n - 1] == '/')
    base[--n] = 0;
  return base;
}

static char *url_path(CURL *c, const char *prefix, const char *slug) {
  char *esc = curl_easy_escape(c, slug, 0);
  if (!esc)
    die_oom();
  char *path = xasprintf2(prefix, esc);
  curl_free(esc);
  return path;
}

static int req(const char *method, const char *path, const char *body,
               struct buf *out) {
  char *base = envcfg("SPAGES_URL", "url");
  char *tok = envcfg("SPAGES_TOKEN", "token");
  if (!base || !*base || !tok || !*tok) {
    fprintf(stderr, "spages: set SPAGES_URL and SPAGES_TOKEN\n");
    free(base);
    free(tok);
    return 2;
  }
  trim_base(base);

  CURL *c = curl_easy_init();
  if (!c) {
    fputs("spages: curl init failed\n", stderr);
    free(base);
    free(tok);
    return 2;
  }

  char *url = xasprintf2(base, path);
  char *auth = xasprintf3("Authorization: Bearer ", tok, "");
  struct curl_slist *h = NULL;
  h = curl_slist_append(h, auth);
  h = curl_slist_append(h, "Content-Type: application/json");
  if (!h)
    die_oom();

  curl_easy_setopt(c, CURLOPT_URL, url);
  curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
  curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, cb);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
  curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "http,https");
  curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
  if (body)
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);

  CURLcode rc = curl_easy_perform(c);
  long code = 0;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
  curl_slist_free_all(h);
  curl_easy_cleanup(c);
  free(url);
  free(auth);
  free(base);
  free(tok);

  if (rc || code < 200 || code > 299) {
    fprintf(stderr, "spages: HTTP %ld %s\n%s\n", code, curl_easy_strerror(rc),
            out->p ? out->p : "");
    return 1;
  }
  return 0;
}

static char *payload(const char *t, const char *s, const char *c) {
  char *jt = jsonesc(t), *jc = jsonesc(c), *js = s ? jsonesc(s) : NULL;
  size_t n = strlen(jt) + strlen(jc) + (js ? strlen(js) : 0) + 64;
  char *b = xmalloc(n);
  if (js)
    snprintf(b, n, "{\"title\":%s,\"slug\":%s,\"content\":%s}", jt, js, jc);
  else
    snprintf(b, n, "{\"title\":%s,\"content\":%s}", jt, jc);
  free(jt);
  free(jc);
  free(js);
  return b;
}

static void usage(void) {
  fputs("usage: spages publish [-t title] [-s slug] file|-\n"
        "       spages update slug [-t title] file|-\n"
        "       spages ls\n"
        "       spages get slug\n"
        "       spages rm slug\n"
        "       spages status\n",
        stderr);
}

static int print_url(struct buf *out) {
  char *u = extract(out->p, "url");
  if (!u || !*u) {
    fputs("spages: response missing url\n", stderr);
    free(u);
    return 1;
  }
  printf("%s\n", u);
  free(u);
  return 0;
}

static int parse_publish(int argc, char **argv, const char **title,
                         const char **slug, const char **file) {
  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "-s")) {
      if (i + 1 >= argc || argv[i + 1][0] == '-') {
        usage();
        return 0;
      }
      if (!strcmp(argv[i], "-t"))
        *title = argv[++i];
      else
        *slug = argv[++i];
    } else if (argv[i][0] == '-') {
      if (!strcmp(argv[i], "-")) {
        if (*file) {
          usage();
          return 0;
        }
        *file = argv[i];
      } else {
        usage();
        return 0;
      }
    } else {
      if (*file) {
        usage();
        return 0;
      }
      *file = argv[i];
    }
  }
  if (!*file) {
    usage();
    return 0;
  }
  return 1;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    usage();
    return 2;
  }
  if (curl_global_init(CURL_GLOBAL_DEFAULT)) {
    fputs("spages: curl init failed\n", stderr);
    return 2;
  }

  const char *cmd = argv[1];
  struct buf out = {0};
  int rc = 0;

  if (!strcmp(cmd, "publish")) {
    const char *t = NULL, *s = NULL, *file = NULL;
    if (!parse_publish(argc, argv, &t, &s, &file))
      rc = 2;
    else {
      char *c = readall(file);
      char *it = t ? xstrdup(t) : infer_title(file, c);
      char *b = payload(it, s, c);
      rc = req("POST", "/api/pages", b, &out);
      if (!rc)
        rc = print_url(&out);
      free(c);
      free(it);
      free(b);
    }
  } else if (!strcmp(cmd, "update")) {
    if (argc < 4) {
      usage();
      rc = 2;
    } else {
      const char *slug = argv[2], *t = NULL, *file = NULL;
      if (slug[0] == '-') {
        usage();
        rc = 2;
      }
      for (int i = 3; i < argc && rc == 0; i++) {
        if (!strcmp(argv[i], "-t")) {
          if (i + 1 >= argc || argv[i + 1][0] == '-') {
            usage();
            rc = 2;
          } else {
            t = argv[++i];
          }
        } else if (argv[i][0] == '-' && strcmp(argv[i], "-")) {
          usage();
          rc = 2;
        } else {
          if (file) {
            usage();
            rc = 2;
          } else {
            file = argv[i];
          }
        }
      }
      if (!rc && !file) {
        usage();
        rc = 2;
      }
      if (!rc) {
        CURL *e = curl_easy_init();
        if (!e)
          rc = 2;
        else {
          char *path = url_path(e, "/api/pages/", slug);
          char *c = readall(file);
          char *it = t ? xstrdup(t) : infer_title(file, c);
          char *b = payload(it, NULL, c);
          rc = req("PUT", path, b, &out);
          if (!rc)
            rc = print_url(&out);
          free(path);
          free(c);
          free(it);
          free(b);
          curl_easy_cleanup(e);
        }
      }
    }
  } else if (!strcmp(cmd, "ls")) {
    if (argc != 2) {
      usage();
      rc = 2;
    } else if (!(rc = req("GET", "/api/pages", NULL, &out)))
      printf("%s\n", out.p ? out.p : "");
  } else if (!strcmp(cmd, "get")) {
    if (argc != 3 || argv[2][0] == '-') {
      usage();
      rc = 2;
    } else {
      CURL *e = curl_easy_init();
      if (!e)
        rc = 2;
      else {
        char *path = url_path(e, "/api/pages/", argv[2]);
        if (!(rc = req("GET", path, NULL, &out)))
          printf("%s\n", out.p ? out.p : "");
        free(path);
        curl_easy_cleanup(e);
      }
    }
  } else if (!strcmp(cmd, "rm")) {
    if (argc != 3 || argv[2][0] == '-') {
      usage();
      rc = 2;
    } else {
      CURL *e = curl_easy_init();
      if (!e)
        rc = 2;
      else {
        char *path = url_path(e, "/api/pages/", argv[2]);
        rc = req("DELETE", path, NULL, &out);
        free(path);
        curl_easy_cleanup(e);
      }
    }
  } else if (!strcmp(cmd, "status")) {
    if (argc != 2) {
      usage();
      rc = 2;
    } else if (!(rc = req("GET", "/api/status", NULL, &out)))
      printf("ok\n");
  } else {
    usage();
    rc = 2;
  }

  free(out.p);
  curl_global_cleanup();
  return rc;
}
