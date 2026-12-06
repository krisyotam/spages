PREFIX ?= /usr/local
CC ?= cc
CFLAGS ?= -std=c99 -Wall -Wextra -O2
GO ?= go
BINDIR ?= $(PREFIX)/bin

.PHONY: all server cli test check transport-check format clean install

all: server cli

server:
	mkdir -p bin
	$(GO) build -o bin/spagesd ./cmd/spagesd

cli:
	mkdir -p bin
	$(CC) $(CFLAGS) -o bin/spages ./cmd/spages/spages.c -lcurl -lssl -lcrypto

test: cli
	$(GO) test ./...
	./tests/integration.sh

check: test

transport-check:
	mkdir -p bin
	$(CC) $(CFLAGS) -o bin/transport-check ./tests/transport.c -lcurl -lssl -lcrypto
	./bin/transport-check

format:
	gofmt -w ./cmd/spagesd ./internal/server
	clang-format -i ./cmd/spages/spages.c 2>/dev/null || true

clean:
	rm -rf bin data

install: all
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 bin/spagesd $(DESTDIR)$(BINDIR)/spagesd
	install -m 0755 bin/spages $(DESTDIR)$(BINDIR)/spages
