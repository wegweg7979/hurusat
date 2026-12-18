CC     ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L -fno-math-errno
LDLIBS ?= -lm

PREFIX    ?= $(HOME)/.local
BINDIR    ?= $(PREFIX)/bin
LADSPADIR ?= $(PREFIX)/lib/ladspa
CONFDIR   ?= $(HOME)/.config/hurusat/presets

SRC  = src/hurusat_dsp.c src/hurusat_models.c src/hurusat_presets.c \
       ../huruverb/glue/glue_spectrum.c ../huruverb/glue/glue_shared.c \
       ../huruverb/glue/glue_ladspa.c
HDRS = src/hurusat_dsp.h ../huruverb/glue/glue_spectrum.h \
       ../huruverb/glue/glue_shared.h ../huruverb/glue/glue_ladspa.h

all: hurusat hurusat.so tools/sat_harness tools/shared_lifecycle_check tools/hs_smooth_check

hurusat: src/hurusat_cli.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -I../huruverb/glue -o $@ src/hurusat_cli.c $(SRC) $(LDLIBS)

hurusat.so: src/hurusat_ladspa.c $(SRC) src/hurusat_shared.c $(HDRS) \
            src/hurusat_shared.h src/ladspa_min.h

	$(CC) $(CFLAGS) -I../huruverb/glue -fPIC -shared -o $@ src/hurusat_ladspa.c $(SRC) \
	    src/hurusat_shared.c $(LDLIBS)

tools/sat_harness: tools/sat_harness.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -Isrc -I../huruverb/glue -o $@ tools/sat_harness.c $(SRC) $(LDLIBS)

tools/hs_smooth_check: tools/hs_smooth_check.c $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -Isrc -I../huruverb/glue -o $@ tools/hs_smooth_check.c $(SRC) $(LDLIBS)

# Loads hurusat.so the way PipeWire does and proves the wrapper: output is
# bit-identical to the standalone core, bypass is transparent, a live preset
# edit through the shared file takes effect, and the meters move.
tools/hs_host_check: tools/hs_host_check.c $(SRC) src/hurusat_shared.c \
                     $(HDRS) src/hurusat_shared.h src/ladspa_min.h
	$(CC) $(CFLAGS) -Isrc -I../huruverb/glue -o $@ tools/hs_host_check.c $(SRC) \
	    src/hurusat_shared.c -ldl $(LDLIBS)

tools/shared_lifecycle_check: tools/shared_lifecycle_check.c $(SRC) \
        src/hurusat_shared.c $(HDRS) src/hurusat_shared.h
	$(CC) $(CFLAGS) -Isrc -I../huruverb/glue -o $@ tools/shared_lifecycle_check.c $(SRC) \
	    src/hurusat_shared.c $(LDLIBS)

install: all
	install -Dm755 hurusat $(BINDIR)/hurusat
	install -Dm755 hurusat.so $(LADSPADIR)/hurusat.so
	install -Dm755 bin/hurusat-ctl $(BINDIR)/hurusat-ctl
	mkdir -p $(CONFDIR)
	install -m 644 presets/*.sat $(CONFDIR)/

install-gui:
	bin/gui-build
	install -d $(BINDIR) $(DATADIR)/applications $(ICONDIR)
	install -m 755 build/hurusat-gui $(BINDIR)/hurusat-gui
	install -m 644 pkgbuild/hurusat-gui.desktop $(DATADIR)/applications/hurusat-gui.desktop
	install -m 644 pkgbuild/hurusat-gui.svg $(ICONDIR)/hurusat-gui.svg

check: all tools/hs_host_check
	./tools/sat_harness
	./tools/hs_smooth_check
	./tools/shared_lifecycle_check
	./tools/hs_host_check

clean:
	rm -f hurusat hurusat.so tools/sat_harness tools/hs_host_check \
	      tools/shared_lifecycle_check tools/hs_smooth_check
	rm -rf build

DATADIR   ?= $(PREFIX)/share
ICONDIR   ?= $(DATADIR)/icons/hicolor/scalable/apps

.PHONY: all install install-gui clean
