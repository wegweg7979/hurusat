CC     ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L -fno-math-errno
LDLIBS ?= -lm

PREFIX    ?= $(HOME)/.local
BINDIR    ?= $(PREFIX)/bin
CONFDIR   ?= $(HOME)/.config/hurusat/presets

SRC  = src/hurusat_dsp.c src/hurusat_models.c src/hurusat_presets.c
HDRS = src/hurusat_dsp.h

all: hurusat tools/sat_harness

hurusat: src/hurusat_cli.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/hurusat_cli.c $(SRC) $(LDLIBS)

tools/sat_harness: tools/sat_harness.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -Isrc -o $@ tools/sat_harness.c $(SRC) $(LDLIBS)

install: all
	install -Dm755 hurusat $(BINDIR)/hurusat
	install -Dm644 presets/*.sat $(CONFDIR)/

clean:
	rm -f hurusat tools/sat_harness

.PHONY: all install clean
