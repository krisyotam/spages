FROM golang:1.24-bookworm AS server
WORKDIR /src
COPY go.mod go.sum ./
RUN go mod download
COPY cmd ./cmd
COPY internal ./internal
RUN go build -o /out/spagesd ./cmd/spagesd

FROM debian:bookworm-slim AS cli
RUN apt-get update && apt-get install -y --no-install-recommends gcc libcurl4-openssl-dev ca-certificates && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY cmd/spages/spages.c ./
RUN cc -std=c99 -Wall -Wextra -O2 -o /out-spages spages.c -lcurl

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates libcurl4 curl \
  && rm -rf /var/lib/apt/lists/* \
  && useradd --system --home-dir /data --create-home --shell /usr/sbin/nologin spages
COPY --from=server /out/spagesd /usr/local/bin/spagesd
COPY --from=cli /out-spages /usr/local/bin/spages
ENV SPAGES_ADDR=0.0.0.0:3090 SPAGES_DATA=/data
VOLUME ["/data"]
EXPOSE 3090
USER spages
HEALTHCHECK --interval=30s --timeout=3s --start-period=5s --retries=3 CMD curl -fsS http://127.0.0.1:3090/healthz || exit 1
CMD ["spagesd"]
