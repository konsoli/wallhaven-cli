# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 github.com/konsoli

PREFIX  ?= /usr/local
CC      ?= cc
CFLAGS  ?= -O2 -g
# Required flags live apart from CFLAGS, so `make CFLAGS=...` cannot drop them.
WH_CFLAGS = -std=c11 -D_DEFAULT_SOURCE -Isrc -Ithird_party/cjson
WARN      = -Wall -Wextra -Wpedantic -Wno-overlength-strings

# Stamped into --version. With no tag in the repository yet, git describe
# falls back to the commit hash.
VERSION ?= $(shell git describe --tags --always 2>/dev/null || echo dev)
COMMIT  ?= $(shell git rev-parse --short HEAD 2>/dev/null || echo none)
DATE    ?= $(shell git log -1 --format=%cI 2>/dev/null || echo unknown)
STAMP    = -DWH_VERSION='"$(VERSION)"' -DWH_COMMIT='"$(COMMIT)"' -DWH_DATE='"$(DATE)"'

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
  # libcurl and CoreFoundation both ship with macOS.
  PLATFORM_SRC = src/wallpaper_darwin.c
  LDLIBS      += -lcurl -framework CoreFoundation
else ifeq ($(UNAME_S),Linux)
  PLATFORM_SRC = src/wallpaper_linux.c
  WH_CFLAGS   += $(shell pkg-config --cflags libcurl)
  LDLIBS      += $(shell pkg-config --libs libcurl)
else
  PLATFORM_SRC = src/wallpaper_unsupported.c
  LDLIBS      += -lcurl
endif

LIB_SRC = src/cli.c src/download.c src/http.c src/util.c src/wallhaven.c \
          src/wallpaper_linuxdesktop.c $(PLATFORM_SRC) third_party/cjson/cJSON.c
LIB_OBJ = $(LIB_SRC:.c=.o)

all: wallhaven-cli

wallhaven-cli: src/main.o $(LIB_OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# Only cli.c carries the version, so only it is rebuilt when HEAD moves.
src/cli.o: src/cli.c .stamp
	$(CC) $(WH_CFLAGS) $(WARN) $(CPPFLAGS) $(CFLAGS) $(STAMP) -c -o $@ $<

.stamp: FORCE
	@echo '$(STAMP)' | cmp -s - $@ || echo '$(STAMP)' > $@

# cJSON is vendored as-is; its warnings are not ours to fix.
third_party/cjson/cJSON.o: WARN = -w

%.o: %.c $(wildcard src/*.h)
	$(CC) $(WH_CFLAGS) $(WARN) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

tests/run: tests/test.o $(LIB_OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

check: tests/run
	./tests/run

install: wallhaven-cli
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 wallhaven-cli $(DESTDIR)$(PREFIX)/bin/wallhaven-cli

clean:
	rm -f wallhaven-cli tests/run .stamp src/*.o tests/*.o third_party/cjson/*.o

.PHONY: all check install clean FORCE
