#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
TMP=$(mktemp -d)
PID=""
cleanup() {
  if [ -n "$PID" ]; then
    kill "$PID" 2>/dev/null || true
  fi
  rm -rf "$TMP"
}
trap cleanup EXIT
PORT=$((30000 + RANDOM % 10000))
SPAGES_TOKEN=test SPAGES_ADDR=127.0.0.1:$PORT SPAGES_BASE_URL=http://127.0.0.1:$PORT SPAGES_DATA="$TMP/data" go run ./cmd/spagesd >/tmp/spages-test.log 2>&1 &
PID=$!
ready=0
for _ in {1..50}; do
  if curl -fsS "http://127.0.0.1:$PORT/healthz" >/dev/null 2>&1; then
    ready=1
    break
  fi
  sleep .1
done
if [ "$ready" -ne 1 ]; then
  echo "spages integration: server never became ready" >&2
  cat /tmp/spages-test.log >&2 || true
  exit 1
fi
printf '# Smoke\nhello' > "$TMP/page.md"
URL=$(SPAGES_URL="http://127.0.0.1:$PORT/" SPAGES_TOKEN=test ./bin/spages publish -s smoke "$TMP/page.md")
test "$URL" = "http://127.0.0.1:$PORT/smoke"
curl -fsS "$URL" | grep -q 'Smoke'
printf '# Stdin\nbody' | SPAGES_URL="http://127.0.0.1:$PORT" SPAGES_TOKEN=test ./bin/spages publish -s stdin - | grep -q '/stdin$'
SPAGES_URL="http://127.0.0.1:$PORT" SPAGES_TOKEN=test ./bin/spages update smoke -t Changed "$TMP/page.md" | grep -q '/smoke$'
SPAGES_URL="http://127.0.0.1:$PORT" SPAGES_TOKEN=test ./bin/spages ls | grep -q 'smoke'
SPAGES_URL="http://127.0.0.1:$PORT" SPAGES_TOKEN=test ./bin/spages get smoke | grep -q 'Changed'
SPAGES_URL="http://127.0.0.1:$PORT" SPAGES_TOKEN=test ./bin/spages status | grep -q ok
if SPAGES_URL="http://127.0.0.1:$PORT" SPAGES_TOKEN=wrong ./bin/spages status >/dev/null 2>&1; then
  echo "spages integration: wrong-token status succeeded" >&2
  exit 1
fi
SPAGES_URL="http://127.0.0.1:$PORT" SPAGES_TOKEN=test ./bin/spages rm smoke
code=$(curl -o /dev/null -s -w '%{http_code}' "$URL")
test "$code" = 404
