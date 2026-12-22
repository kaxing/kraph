.DEFAULT_GOAL := help

CC      ?= cc
CFLAGS  ?= -Oz -flto -DNDEBUG -std=c11 -Wall -Wextra -Wpedantic -Wno-unused-function -Wno-unused-parameter -Wno-sign-compare
LDFLAGS ?=
PREFIX  ?= $(HOME)
LDLIBS  := -lm
WEBP_LIB := $(or $(firstword $(wildcard /opt/homebrew/opt/webp/lib/libwebp.a /usr/local/opt/webp/lib/libwebp.a /usr/lib/x86_64-linux-gnu/libwebp.a /usr/lib/aarch64-linux-gnu/libwebp.a /usr/lib/libwebp.a)),-lwebp)
WEBP_INC := $(firstword $(wildcard /opt/homebrew/opt/webp/include /usr/local/opt/webp/include /usr/include))
CFLAGS   += -I$(WEBP_INC)
LDLIBS   += $(WEBP_LIB)
ifeq ($(shell uname -s),Linux)
CFLAGS  += -ffunction-sections -fdata-sections
LDFLAGS += -Wl,--gc-sections
LDLIBS  += -lrt
else
LDFLAGS += -Wl,-dead_strip
endif

help:
	@printf "Usage: make <target> [VAR=value]\n\n"
	@printf "Targets:\n"
	@printf "  build     Build kraph binary\n"
	@printf "  install   Install kraph to $(PREFIX)/bin\n"
	@printf "  clean     Remove build artifacts\n"
	@printf "  help      Show this help\n\n"
	@printf "Variables:\n"
	@printf "  CC=$(CC)\n"
	@printf "  PREFIX=$(PREFIX)\n"
	@printf "  LDFLAGS=$(LDFLAGS)\n"

all: build

build: kraph

kraph: kraph.c vendor/stb_image.h vendor/nanosvg.h vendor/nanosvgrast.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ kraph.c $(LDLIBS)
	strip $@

install: kraph
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 kraph $(DESTDIR)$(PREFIX)/bin/kraph

clean:
	rm -f kraph

.PHONY: help all build install clean
