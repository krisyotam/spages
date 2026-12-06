# Simple Pages

Simple Pages is a tiny Markdown publishing service for agents and scripts. The server is `spagesd` (Go) and the CLI is `spages` (C/libcurl). A successful publish prints one public URL, suitable for agent capture:

```sh
spages publish notes.md
# https://domain.net/simple-name
```

## Architecture

```text
agent/script -> spages CLI -> /api/pages (bearer token) -> spagesd
                                              |
                                              v
                         data/pages/<slug>/{page.md,meta.json,index.html}
                                              |
public reader -> GET /<slug> -----------------+
```

## Prerequisites

- Go 1.24 or newer.
- A C compiler (`cc`, `clang`, or `gcc`).
- libcurl 7.88+ with the OpenSSL backend, OpenSSL 3.5+ and development headers
  (`libcurl4-openssl-dev` and `libssl-dev` on Debian Trixie).
- `curl` for integration checks.

## Build, check, install

```sh
make all
make format
make clean
make check
sudo make install
```

`make transport-check` runs injected CLI requests and in-memory TLS handshakes
without listeners or real credentials.

`make check` builds the CLI, runs Go tests, and runs the shell integration test. `make clean` removes generated `bin/` and local `data/` artifacts.

## Quick start

```sh
make all
export SPAGES_TOKEN='change-me-long-random'
export SPAGES_BASE_URL='http://127.0.0.1:3090'
export SPAGES_DATA='./data'
./bin/spagesd
```

In another shell:

```sh
export SPAGES_URL=http://127.0.0.1:3090
export SPAGES_TOKEN='change-me-long-random'
./bin/spages status
./bin/spages publish -t 'My Page' -s my-page README.md
```

## Agent usage

- Run `spages status` first; it checks the authenticated API token.
- Keep `SPAGES_TOKEN` in the environment, never in prompts or argv.
- Send Markdown on stdin when creating temporary output: `spages publish -t Report -s report -`.
- Capture stdout from `publish` or `update`; it contains only the public URL on success.
- Errors go to stderr.

## CLI

```text
spages publish [-t title] [-s slug] file|-
spages update slug [-t title] file|-
spages ls
spages get slug
spages rm slug
spages status
```

`publish` infers a title from the first `# Heading` or the filename. If a slug collides, the server appends `-2`, `-3`, etc. Markdown input is text; the CLI rejects NUL bytes.

Configuration comes from `SPAGES_URL` and `SPAGES_TOKEN`. As a fallback, `$XDG_CONFIG_HOME/spages/config` or `~/.config/spages/config` may contain:

```text
url=https://domain.net
token=change-me
```

Remote API URLs require HTTPS. The CLI enforces TLS 1.3 and only
`X25519MLKEM768` key exchange on origins and HTTPS proxies, retaining CA and
hostname verification. It checks backend/group capability before requests and
fails on unsupported runtimes or peers, with no classical retry or opt-out.
A peer offering only classical groups or TLS 1.2 needs an upgrade.

Numeric loopback HTTP (`127.0.0.0/8` or `[::1]`) remains available for local use
and bypasses proxies. Redirects retain libcurl's method, body and authorization
handling, with a five-hop limit. Each Location is checked before its connection:
remote plaintext and any HTTPS-to-HTTP hop are rejected, including a loopback
HTTP to HTTPS to HTTP chain. Local HTTP redirects remain available before HTTPS.
The Docker CLI builder and runtime use Debian Trixie for OpenSSL 3.5 support.

Protect that file; the CLI refuses group/world-readable config files:

```sh
mkdir -p ~/.config/spages
printf 'url=https://domain.net\ntoken=change-me\n' > ~/.config/spages/config
chmod 600 ~/.config/spages/config
```

## API

All `/api` routes require `Authorization: Bearer $SPAGES_TOKEN`.

```http
GET  /api/status
POST /api/pages          {"title":"T","content":"# T","slug":"optional"}
GET  /api/pages
GET  /api/pages/{slug}
PUT  /api/pages/{slug}   {"title":"T","content":"new markdown"}
DELETE /api/pages/{slug}
GET|HEAD /healthz        public health check
GET|HEAD /               public landing page
GET|HEAD /{slug}         public rendered page
```

Curl examples:

```sh
curl --tlsv1.3 --tls-max 1.3 --curves X25519MLKEM768 -H "Authorization: Bearer $SPAGES_TOKEN" "$SPAGES_URL/api/status"
curl --tlsv1.3 --tls-max 1.3 --curves X25519MLKEM768 -H "Authorization: Bearer $SPAGES_TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"title":"T","slug":"t","content":"# T"}' \
  "$SPAGES_URL/api/pages"
curl --tlsv1.3 --tls-max 1.3 --curves X25519MLKEM768 -X PUT -H "Authorization: Bearer $SPAGES_TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"title":"T2","content":"# T2"}' \
  "$SPAGES_URL/api/pages/t"
curl --tlsv1.3 --tls-max 1.3 --curves X25519MLKEM768 -X DELETE -H "Authorization: Bearer $SPAGES_TOKEN" "$SPAGES_URL/api/pages/t"
```

These direct curl examples require the same OpenSSL backend/group support and
an HTTPS `SPAGES_URL` for remote access. They do not follow redirects; use the CLI
for its URL/redirect guards and HTTPS proxy group enforcement.

Responses are JSON for API routes. Page objects include `slug`, `title`, `url`, `created_at`, and `updated_at`; single-page reads also include `content`. Malformed JSON is `400`, bodies over 1 MiB are `413`, missing pages are `404`, auth failures are `401`, and unsupported methods return `405` with `Allow`. Public HTML responses include a strict CSP, `X-Content-Type-Options: nosniff`, and `Referrer-Policy: no-referrer`.

## Storage

Each page is stored as plain files:

```text
data/pages/<slug>/page.md
data/pages/<slug>/meta.json
data/pages/<slug>/index.html
```

Backups are simple: stop writes if you can, then copy or snapshot `SPAGES_DATA`. Restore by putting the files back under the same `SPAGES_DATA` and starting `spagesd`. There is no database.

## Deployment

Environment:

```text
SPAGES_TOKEN=required shared operator token
SPAGES_BASE_URL=https://domain.net
SPAGES_ADDR=127.0.0.1:3090
SPAGES_DATA=/var/lib/spages
```

Use a long random token and a dedicated domain or subdomain for public pages. The examples in `examples/` cover systemd and nginx. The systemd unit expects `/etc/spages.env` to set `SPAGES_DATA=/var/lib/spages` and the directory to be writable by the `spages` user.

Docker is supported:

```sh
docker build -t spages .
docker run -p 3090:3090 \
  -e SPAGES_TOKEN=change-me \
  -e SPAGES_BASE_URL=http://localhost:3090 \
  -v spages-data:/data spages
```

The nginx example requires nginx 1.19.4+ linked to OpenSSL 3.5+ with
`X25519MLKEM768`. It permits only TLS 1.3 and that hybrid group. Before a separately
authorized rollout, verify the linked library (`nginx -V`), available groups,
configuration and certificate compatibility. Apply the TLS policy to the default
server for the listen socket too: protocol selection can precede virtual-host
selection. Review inherited `ssl_conf_command` directives, which are replaced
when a server defines its own. Do not append classical groups for older clients;
those clients require an upgrade. This source example does not change a live
proxy or prove its negotiated algorithms.

`spagesd` still serves HTTP behind the proxy. Keep backend reachability private;
the Docker port publishing example requires an operator exposure review before
remote use. Hybrid KEX protects TLS confidentiality, not certificate authenticity.
The runtime retains Debian's Mozilla-derived CA bundle; deployed issuers, public
key sizes, signatures and native trust stores need a separate inventory. Plan
RSA-3072+/P-384/P-521 as interim certificate replacements where needed, and
ML-DSA/SLH-DSA certificates or artifact signatures when issuers and verifiers
support them. No credential, certificate, root or signature is changed here.

The Go module downloader remains a separate build-time gap: Go 1.24 offers
hybrid TLS but exposes no repository setting for a strict group/version policy.
Its checksum signed notes use Ed25519 without a compatible PQ switch. Retain
reviewed `go.sum` SHA-256 hashes and verification while monitoring upstream
transport and signed-note support. These checks do not remove the TLS gap.

Deployment caveats: this is a single-process file-backed service. Use your reverse proxy for TLS, rate limiting, access logs, and request-size policy. Back up `SPAGES_DATA`; losing it loses the pages.

## Security model

Simple Pages is intentionally single-operator. One bearer token protects all API routes; public pages need no auth. Token comparison is constant-time. Request bodies are capped at 1 MiB. Slugs are lowercase letters, digits, hyphens, and at most 64 chars; reserved names and traversal are rejected.

Markdown is rendered with goldmark. Raw HTML is disabled by default, titles are template-escaped, no JavaScript is emitted, and public pages use a strict Content-Security-Policy. Published pages are public data; do not publish secrets, private logs, or unreviewed sensitive output.

## Scope and non-goals

Simple Pages keeps only the core idea: agent-friendly Markdown publishing to neat URLs. It deliberately avoids web admin UI, accounts, SQLite, JavaScript, complex workflows, and multi-user features. The implementation is small: a Go HTTP server, flat files, and a C CLI.

## License

MIT
