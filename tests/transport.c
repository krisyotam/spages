/* No sockets, provider credentials or credential files: the request transport
 * is injected before calling req(), and TLS peers use memory BIOs and test
 * keys. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <curl/curl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static CURL *test_init(void);
static CURLcode test_setopt(CURL *, CURLoption, ...);
static CURLcode test_perform(CURL *);
static CURLcode test_getinfo(CURL *, CURLINFO, ...);
static curl_version_info_data *test_version(CURLversion);
#undef curl_easy_setopt
#undef curl_easy_getinfo
#define curl_easy_init test_init
#define curl_easy_setopt test_setopt
#define curl_easy_perform test_perform
#define curl_easy_getinfo test_getinfo
#define curl_version_info test_version
#define main spages_cli_main
#include "../cmd/spages/spages.c"
#undef main
#undef curl_easy_init
#undef curl_easy_setopt
#undef curl_easy_perform
#undef curl_easy_getinfo
#undef curl_version_info

static int requests, bad_backend, tls_policy_calls;
static CURLoption fail_option;
static const char *effective, *redirects[8], *expected_method, *expected_body;
static long response_code, tls_version, proxy_version, follow, maxredirs;
static char method[16], postfields[256], curves[64], bypass[256];
static struct curl_slist *headers;
static size_t (*header_fn)(char *, size_t, size_t, void *);
static void *header_data;
static CURLcode (*tls_fn)(CURL *, void *, void *);

/* Exercise real libcurl HTTP/redirect handling over preconnected Unix socket
 * pairs. No bind/listen, DNS, remote requests or credential discovery occurs.
 */
struct wire_reply {
  const char *reply, *method, *body;
  int tls, auth;
};
static struct wire_reply wire[8];
static int wire_mode, wire_count, opened;
static pid_t children[8];
static X509 *wire_cert;
static EVP_PKEY *wire_key;
static struct curl_slist *resolve;

static curl_socket_t wire_open(void *u, curlsocktype purpose,
                               struct curl_sockaddr *address) {
  (void)u;
  (void)purpose;
  (void)address;
  assert(opened < wire_count);
  int pair[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  int index = opened++;
  pid_t pid = fork();
  assert(pid >= 0);
  if (!pid) {
    close(pair[0]);
    alarm(5);
    SSL_CTX *ctx = NULL;
    SSL *ssl = NULL;
    if (wire[index].tls) {
      ctx = SSL_CTX_new(TLS_server_method());
      assert(ctx && SSL_CTX_use_certificate(ctx, wire_cert));
      assert(SSL_CTX_use_PrivateKey(ctx, wire_key));
      assert(SSL_CTX_set1_groups_list(ctx, "X25519MLKEM768"));
      ssl = SSL_new(ctx);
      assert(ssl && SSL_set_fd(ssl, pair[1]) && SSL_accept(ssl) == 1);
    }
    char input[4096] = {0};
    size_t len = 0;
    while (!strstr(input, "\r\n\r\n") ||
           (wire[index].body && !strstr(input, wire[index].body))) {
      int n = ssl ? SSL_read(ssl, input + len, sizeof input - len - 1)
                  : (int)read(pair[1], input + len, sizeof input - len - 1);
      assert(n > 0);
      len += (size_t)n;
      input[len] = 0;
      assert(len < sizeof input - 1);
    }
    assert(!strncmp(input, wire[index].method, strlen(wire[index].method)));
    assert(!!strstr(input, "Authorization: Bearer synthetic-test\r\n") ==
           wire[index].auth);
    if (wire[index].body)
      assert(strstr(input, wire[index].body));
    size_t n = strlen(wire[index].reply);
    assert((ssl ? SSL_write(ssl, wire[index].reply, (int)n)
                : write(pair[1], wire[index].reply, n)) == (int)n);
    if (ssl)
      SSL_shutdown(ssl);
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    close(pair[1]);
    _exit(0);
  }
  children[index] = pid;
  close(pair[1]);
  return pair[0];
}

static int wire_connected(void *u, curl_socket_t fd, curlsocktype purpose) {
  (void)u;
  (void)fd;
  (void)purpose;
  return CURL_SOCKOPT_ALREADY_CONNECTED;
}

static CURLcode wire_tls(CURL *c, void *ctx, void *u) {
  CURLcode rc = transport_tls(c, ctx, u);
  if (!rc && !X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx), wire_cert))
    return CURLE_SSL_CERTPROBLEM;
  return rc;
}

static CURL *test_init(void) {
  CURL *c = curl_easy_init();
  if (wire_mode && c) {
    assert(curl_easy_setopt(c, CURLOPT_PROXY, "") == CURLE_OK);
    assert(curl_easy_setopt(c, CURLOPT_RESOLVE, resolve) == CURLE_OK);
    assert(curl_easy_setopt(c, CURLOPT_OPENSOCKETFUNCTION, wire_open) ==
           CURLE_OK);
    assert(curl_easy_setopt(c, CURLOPT_SOCKOPTFUNCTION, wire_connected) ==
           CURLE_OK);
  }
  return c;
}

static curl_version_info_data *test_version(CURLversion age) {
  static curl_version_info_data unsupported;
  if (bad_backend) {
    unsupported.version_num = 0x080e01;
    unsupported.ssl_version = "GnuTLS/3.8";
    return &unsupported;
  }
  return curl_version_info(age);
}

static CURLcode test_setopt(CURL *c, CURLoption option, ...) {
  if (option == fail_option)
    return CURLE_UNKNOWN_OPTION;
  va_list ap;
  va_start(ap, option);
  CURLcode rc = CURLE_OK;
  switch (option) {
  case CURLOPT_URL:
  case CURLOPT_CUSTOMREQUEST:
  case CURLOPT_POSTFIELDS:
  case CURLOPT_PROTOCOLS_STR:
  case CURLOPT_REDIR_PROTOCOLS_STR:
  case CURLOPT_SSL_EC_CURVES:
  case CURLOPT_NOPROXY: {
    char *v = va_arg(ap, char *);
    if (option == CURLOPT_URL)
      effective = v;
    if (option == CURLOPT_CUSTOMREQUEST)
      snprintf(method, sizeof method, "%s", v);
    if (option == CURLOPT_POSTFIELDS)
      snprintf(postfields, sizeof postfields, "%s", v);
    if (option == CURLOPT_SSL_EC_CURVES)
      snprintf(curves, sizeof curves, "%s", v);
    if (option == CURLOPT_NOPROXY)
      snprintf(bypass, sizeof bypass, "%s", v);
    rc = curl_easy_setopt(c, option, v);
    break;
  }
  case CURLOPT_HTTPHEADER:
    headers = va_arg(ap, struct curl_slist *);
    rc = curl_easy_setopt(c, option, headers);
    break;
  case CURLOPT_WRITEDATA:
  case CURLOPT_HEADERDATA: {
    void *v = va_arg(ap, void *);
    if (option == CURLOPT_HEADERDATA)
      header_data = v;
    rc = curl_easy_setopt(c, option, v);
    break;
  }
  case CURLOPT_WRITEFUNCTION:
  case CURLOPT_HEADERFUNCTION: {
    size_t (*v)(char *, size_t, size_t, void *) =
        va_arg(ap, size_t (*)(char *, size_t, size_t, void *));
    if (option == CURLOPT_HEADERFUNCTION)
      header_fn = v;
    rc = curl_easy_setopt(c, option, v);
    break;
  }
  case CURLOPT_SSL_CTX_FUNCTION:
    tls_fn = va_arg(ap, CURLcode (*)(CURL *, void *, void *));
    rc = curl_easy_setopt(c, option, wire_mode ? wire_tls : tls_fn);
    break;
  default: {
    long v = va_arg(ap, long);
    if (option == CURLOPT_SSLVERSION)
      tls_version = v;
    if (option == CURLOPT_PROXY_SSLVERSION)
      proxy_version = v;
    if (option == CURLOPT_FOLLOWLOCATION)
      follow = v;
    if (option == CURLOPT_MAXREDIRS)
      maxredirs = v;
    rc = curl_easy_setopt(c, option, v);
    break;
  }
  }
  va_end(ap);
  return rc;
}

static CURLcode test_getinfo(CURL *c, CURLINFO info, ...) {
  (void)c;
  va_list ap;
  va_start(ap, info);
  if (info == CURLINFO_RESPONSE_CODE) {
    long *v = va_arg(ap, long *);
    if (wire_mode)
      assert(curl_easy_getinfo(c, info, v) == CURLE_OK);
    else
      *v = response_code;
  } else if (info == CURLINFO_EFFECTIVE_URL) {
    char **v = va_arg(ap, char **);
    if (wire_mode)
      assert(curl_easy_getinfo(c, info, v) == CURLE_OK);
    else
      *v = (char *)effective;
  } else
    assert(0);
  va_end(ap);
  return CURLE_OK;
}

static CURLcode test_perform(CURL *c) {
  requests++;
  if (wire_mode)
    return curl_easy_perform(c);
  assert(!strcmp(method, expected_method));
  assert(!strcmp(postfields, expected_body));
  assert(headers &&
         !strcmp(headers->data, "Authorization: Bearer synthetic-test"));
  assert(headers->next &&
         !strcmp(headers->next->data, "Content-Type: application/json"));
  assert(tls_version ==
         (CURL_SSLVERSION_TLSv1_3 | CURL_SSLVERSION_MAX_TLSv1_3));
  assert(proxy_version == tls_version);
  assert(!strcmp(curves, "X25519MLKEM768"));
  assert(strstr(bypass, "127.0.0.0/8,::1"));
  assert(follow == 1 && maxredirs == 5 && tls_fn && header_fn);
  /* Model the two context callbacks used for HTTPS proxy and origin. */
  for (int i = 0; i < 2; i++) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    assert(ctx && tls_fn(c, ctx, NULL) == CURLE_OK);
    assert(SSL_CTX_get_min_proto_version(ctx) == TLS1_3_VERSION);
    assert(SSL_CTX_get_max_proto_version(ctx) == TLS1_3_VERSION);
    SSL_CTX_free(ctx);
    tls_policy_calls++;
  }
  for (int i = 0; redirects[i]; i++) {
    char line[512];
    int n = snprintf(line, sizeof line, "Location: %s\r\n", redirects[i]);
    response_code = 302;
    if (header_fn(line, 1, (size_t)n, header_data) != (size_t)n)
      return CURLE_WRITE_ERROR;
    /* Relative targets only occur at the end in these fixtures. */
    if (strstr(redirects[i], "://"))
      effective = redirects[i];
  }
  response_code = 200;
  return CURLE_OK;
}

static int request(const char *url, const char *verb, const char *body) {
  assert(!setenv("SPAGES_URL", url, 1));
  assert(!setenv("SPAGES_TOKEN", "synthetic-test", 1));
  assert(!setenv("no_proxy", "example.test", 1));
  expected_method = verb;
  expected_body = body ? body : "";
  *postfields = 0;
  struct buf out = {0};
  int rc = req(verb, "/api/status", body, &out);
  free(out.p);
  return rc;
}

/* Generate only an ephemeral in-memory synthetic test certificate. Nothing is
 * read from disk, signed with a live key, written as a credential or deployed.
 */
static X509 *test_certificate(EVP_PKEY **key) {
  *key = EVP_PKEY_Q_keygen(NULL, NULL, "RSA", (size_t)3072);
  assert(*key);
  X509 *cert = X509_new();
  assert(cert && X509_set_version(cert, 2) &&
         ASN1_INTEGER_set(X509_get_serialNumber(cert), 1));
  assert(X509_gmtime_adj(X509_getm_notBefore(cert), -60));
  assert(X509_gmtime_adj(X509_getm_notAfter(cert), 3600));
  assert(X509_set_pubkey(cert, *key));
  X509_NAME *name = X509_NAME_new();
  assert(name);
  assert(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                    (unsigned char *)"peer.test", -1, -1, 0));
  assert(X509_set_subject_name(cert, name));
  assert(X509_set_issuer_name(cert, name));
  X509_NAME_free(name);
  X509_EXTENSION *san =
      X509V3_EXT_conf_nid(NULL, NULL, NID_subject_alt_name, "DNS:peer.test");
  assert(san && X509_add_ext(cert, san, -1));
  X509_EXTENSION_free(san);
  assert(X509_sign(cert, *key, EVP_sha256()));
  return cert;
}

static int handshake(X509 *cert, EVP_PKEY *key, const char *group, int version,
                     int trust, const char *hostname) {
  SSL_CTX *client = SSL_CTX_new(TLS_client_method());
  SSL_CTX *server = SSL_CTX_new(TLS_server_method());
  assert(client && server && transport_tls(NULL, client, NULL) == CURLE_OK);
  assert(SSL_CTX_set_min_proto_version(server, version));
  assert(SSL_CTX_set_max_proto_version(server, version));
  assert(SSL_CTX_set1_groups_list(server, group));
  assert(SSL_CTX_use_certificate(server, cert));
  assert(SSL_CTX_use_PrivateKey(server, key));
  SSL_CTX_set_verify(client, SSL_VERIFY_PEER, NULL);
  if (trust)
    assert(X509_STORE_add_cert(SSL_CTX_get_cert_store(client), cert));
  SSL *c = SSL_new(client), *s = SSL_new(server);
  assert(c && s && X509_VERIFY_PARAM_set1_host(SSL_get0_param(c), hostname, 0));
  BIO *cbio = NULL, *sbio = NULL;
  assert(BIO_new_bio_pair(&cbio, 0, &sbio, 0));
  SSL_set_bio(c, cbio, cbio);
  SSL_set_bio(s, sbio, sbio);
  SSL_set_connect_state(c);
  SSL_set_accept_state(s);
  int ok = 0;
  for (int i = 0; i < 50; i++) {
    ERR_clear_error();
    int a = SSL_do_handshake(c);
    int ae = SSL_get_error(c, a);
    ERR_clear_error();
    int b = SSL_do_handshake(s);
    int be = SSL_get_error(s, b);
    if (a == 1 && b == 1) {
      assert(SSL_version(c) == TLS1_3_VERSION);
      assert(SSL_get_verify_result(c) == X509_V_OK);
      assert(!strcmp(SSL_group_to_name(c, SSL_get_negotiated_group(c)),
                     "X25519MLKEM768"));
      ok = 1;
      break;
    }
    if ((a != 1 && ae != SSL_ERROR_WANT_READ && ae != SSL_ERROR_WANT_WRITE) ||
        (b != 1 && be != SSL_ERROR_WANT_READ && be != SSL_ERROR_WANT_WRITE))
      break;
  }
  if (!ok && trust && version == TLS1_3_VERSION &&
      !strcmp(group, "X25519MLKEM768") && !strcmp(hostname, "peer.test")) {
    fprintf(stderr, "test TLS verification: %s\n",
            X509_verify_cert_error_string(SSL_get_verify_result(c)));
    ERR_print_errors_fp(stderr);
  }
  SSL_free(c);
  SSL_free(s);
  SSL_CTX_free(client);
  SSL_CTX_free(server);
  return ok;
}

static void wire_request(const char *url, const char *verb, const char *body,
                         int success, int expected_connections) {
  opened = 0;
  wire_mode = 1;
  assert((request(url, verb, body) == 0) == success);
  wire_mode = 0;
  assert(opened == expected_connections);
  for (int i = 0; i < opened; i++) {
    int status;
    assert(waitpid(children[i], &status, 0) == children[i]);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  }
}

int main(void) {
  assert(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
  assert(transport_preflight());
  const char *methods[] = {"GET", "POST", "PUT", "DELETE"};
  for (size_t i = 0; i < sizeof methods / sizeof *methods; i++)
    assert(request("https://peer.test", methods[i],
                   i == 1 || i == 2 ? "{\"title\":\"test\"}" : NULL) == 0);
  assert(request("http://127.0.0.1:3090", "GET", NULL) == 0);
  assert(request("http://127.0.0.2:3090", "GET", NULL) == 0);
  assert(request("http://[::1]:3090", "GET", NULL) == 0);
  int before = requests;
  const char *bad[] = {
      "http://peer.test", "http://localhost", "http://127.0.0.1.evil.test",
      "http://192.0.2.1", "ftp://peer.test",  "peer.test"};
  for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
    assert(request(bad[i], "GET", NULL) != 0);
  assert(requests == before);
  bad_backend = 1;
  assert(request("https://peer.test", "GET", NULL) != 0 && requests == before);
  bad_backend = 0;
  const CURLoption options[] = {
      CURLOPT_SSLVERSION,     CURLOPT_PROXY_SSLVERSION,
      CURLOPT_SSL_EC_CURVES,  CURLOPT_SSL_CTX_FUNCTION,
      CURLOPT_HEADERFUNCTION, CURLOPT_REDIR_PROTOCOLS_STR,
      CURLOPT_NOPROXY};
  for (size_t i = 0; i < sizeof options / sizeof *options; i++) {
    fail_option = options[i];
    assert(request("https://peer.test", "GET", NULL) != 0 &&
           requests == before);
  }
  fail_option = 0;
  redirects[0] = "/same-host";
  assert(request("http://127.0.0.1:3090", "POST", "{}") == 0);
  redirects[0] = "http://127.0.0.2:3090/next";
  assert(request("http://127.0.0.1:3090", "GET", NULL) == 0);
  redirects[0] = "http://peer.test/next";
  assert(request("http://127.0.0.1:3090", "GET", NULL) != 0);
  redirects[0] = "//peer.test/next";
  assert(request("http://127.0.0.1:3090", "GET", NULL) != 0);
  redirects[0] = "http://127.0.0.1:3090/next";
  assert(request("https://peer.test", "GET", NULL) != 0);
  redirects[0] = "https://peer.test/next";
  redirects[1] = "http://127.0.0.1:3090/next";
  assert(request("http://127.0.0.1:3090", "GET", NULL) != 0);
  redirects[1] = "/relative path";
  assert(request("http://127.0.0.1:3090", "GET", NULL) == 0);
  EVP_PKEY *key = NULL;
  X509 *cert = test_certificate(&key);
  assert(
      handshake(cert, key, "X25519MLKEM768", TLS1_3_VERSION, 1, "peer.test"));
  assert(!handshake(cert, key, "X25519", TLS1_3_VERSION, 1, "peer.test"));
  assert(!handshake(cert, key, "X25519", TLS1_2_VERSION, 1, "peer.test"));
  assert(
      !handshake(cert, key, "X25519MLKEM768", TLS1_3_VERSION, 0, "peer.test"));
  assert(
      !handshake(cert, key, "X25519MLKEM768", TLS1_3_VERSION, 1, "wrong.test"));
  wire_cert = cert;
  wire_key = key;
  resolve = curl_slist_append(NULL, "peer.test:443:127.0.0.1");
  assert(resolve);
  const char *ok =
      "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  const char *local = "HTTP/1.1 302 Found\r\nLocation: "
                      "/next\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  const char *remote =
      "HTTP/1.1 302 Found\r\nLocation: "
      "http://192.0.2.1/next\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  const char *upgrade = "HTTP/1.1 307 Temporary Redirect\r\nLocation: "
                        "https://peer.test/next\r\nContent-Length: "
                        "0\r\nConnection: close\r\n\r\n";
  const char *downgrade = "HTTP/1.1 302 Found\r\nLocation: "
                          "http://127.0.0.1:3090/next\r\nContent-Length: "
                          "0\r\nConnection: close\r\n\r\n";
  wire_count = 2;
  wire[0] = (struct wire_reply){local, "POST ", "{}", 0, 1};
  wire[1] = (struct wire_reply){ok, "POST ", NULL, 0, 1};
  wire_request("http://127.0.0.1:3090", "POST", "{}", 1, 2);
  wire[0] = (struct wire_reply){remote, "GET ", NULL, 0, 1};
  wire_request("http://127.0.0.1:3090", "GET", NULL, 0, 1);
  wire[0] = (struct wire_reply){upgrade, "PUT ", "{}", 0, 1};
  wire[1] = (struct wire_reply){ok, "PUT ", "{}", 1, 0};
  wire_request("http://127.0.0.1:3090", "PUT", "{}", 1, 2);
  wire[0] = (struct wire_reply){downgrade, "DELETE ", NULL, 1, 1};
  wire_request("https://peer.test", "DELETE", NULL, 0, 1);
  wire[0] = (struct wire_reply){upgrade, "GET ", NULL, 0, 1};
  wire[1] = (struct wire_reply){downgrade, "GET ", NULL, 1, 0};
  wire_request("http://127.0.0.1:3090", "GET", NULL, 0, 2);
  curl_slist_free_all(resolve);
  X509_free(cert);
  EVP_PKEY_free(key);
  curl_global_cleanup();
  printf("transport checks passed: %d injected requests, %d TLS context "
         "checks, 5 memory handshakes, 5 real libcurl socketpair scenarios\n",
         requests, tls_policy_calls);
  return 0;
}
