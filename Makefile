# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

CC      ?= cc
CFLAGS  ?= -O2
CPPFLAGS?=

WARN      = -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes \
            -Wwrite-strings -Wconversion -Wsign-conversion
HOTFLAGS  = -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -Iinclude
ALL_CFLAGS = -std=c11 $(WARN) $(CFLAGS) $(HOTFLAGS)
SANFLAGS   = -fsanitize=address,undefined -fno-sanitize-recover=all

LIB   = libhotcompat.a
OBJS  = src/hot.o src/hotwire.o src/hotstore.o src/hotext.o
BINS  = tests/test_hot tests/spec_vet tests/golden_hot tests/fuzz_hot \
        tests/test_wire tests/test_store tests/test_ext tests/fuzz_ext \
        tests/test_migrate tests/test_kmod tests/test_manifest \
        tests/test_proxy tools/hotmigrate tools/hotmanifest tools/hotproxy

all: $(LIB) $(BINS)

$(LIB): $(OBJS)
	ar rcs $@ $(OBJS)

src/hot.o: src/hot.c include/hot/time.h
	$(CC) $(ALL_CFLAGS) $(CPPFLAGS) -c -o $@ $<

src/hotwire.o: src/hotwire.c include/hot/wire.h include/hot/time.h include/hot/ext.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -c -o $@ $<

src/hotstore.o: src/hotstore.c include/hot/store.h include/hot/time.h include/hot/ext.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -c -o $@ $<

# library ships at rung 2: full ext surface (docs/08 X11)
src/hotext.o: src/hotext.c include/hot/ext.h include/hot/time.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -c -o $@ $<

tests/test_hot: tests/test_hot.c $(LIB) include/hot/time.h
	$(CC) $(ALL_CFLAGS) $(CPPFLAGS) -o $@ tests/test_hot.c $(LIB)

# T13/T14 ride the rung-2 v3 surface (docs/08 X11)
tests/test_wire: tests/test_wire.c $(LIB) include/hot/wire.h include/hot/time.h include/hot/ext.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -o $@ tests/test_wire.c $(LIB)

# T6/T13 storage-v2 tests ride the rung-2 surface (docs/08 X11)
tests/test_store: tests/test_store.c $(LIB) include/hot/store.h include/hot/time.h include/hot/ext.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -o $@ tests/test_store.c $(LIB)

# T11/T12 ride the rung-2 surface (docs/08 X11)
tests/test_ext: tests/test_ext.c $(LIB) include/hot/ext.h include/hot/time.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -o $@ tests/test_ext.c $(LIB)

# stage-5 migration tool (docs/09); rung-2 surface like the storage tests
tools/hotmigrate: tools/hotmigrate.c $(LIB) include/hot/store.h include/hot/time.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -o $@ tools/hotmigrate.c $(LIB)

# stage-6 artifact manifest (docs/11); self-contained, no libhotcompat
tools/hotmanifest: tools/hotmanifest.c
	$(CC) $(ALL_CFLAGS) $(CPPFLAGS) -o $@ tools/hotmanifest.c

# stage-6 F4 translating proxy (docs/13): sockets + CLI around the
# pure core; rung-2 surface like hotmigrate (v3 _as records, CAPS)
tools/hotproxy: tools/hotproxy.c tools/hotproxy_core.c $(LIB) \
                include/hot/proxy.h include/hot/time.h include/hot/wire.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -o $@ \
	    tools/hotproxy.c tools/hotproxy_core.c $(LIB)

# T15 migration driver: shells out to tools/hotmigrate (HOTMIGRATE overrides)
tests/test_migrate: tests/test_migrate.c
	$(CC) $(ALL_CFLAGS) $(CPPFLAGS) -o $@ tests/test_migrate.c

# T18 manifest driver: shells out to tools/hotmanifest (HOTMANIFEST
# overrides); builds its fixture tree with cc, SKIP-safe without -m32
tests/test_manifest: tests/test_manifest.c
	$(CC) $(ALL_CFLAGS) $(CPPFLAGS) -o $@ tests/test_manifest.c

# T19 proxy rig (docs/13): pure core linked with the library plus the
# end-to-end socket rig (drives the real hotproxy binary via HOTPROXY)
tests/test_proxy: tests/test_proxy.c tools/hotproxy_core.c $(LIB) \
                 include/hot/proxy.h include/hot/time.h include/hot/wire.h include/hot/ext.h
	$(CC) $(ALL_CFLAGS) -D_HOT_TIME_BITS=2 $(CPPFLAGS) -o $@ tests/test_proxy.c \
	    tools/hotproxy_core.c $(LIB)

# T17 kmod ABI rig (docs/10): dual-mode header + pure core compiled as
# plain userspace; src/hot.c linked for the era cross-check (item 7)
tests/test_kmod: tests/test_kmod.c kmod/hot_time_core.c src/hot.c \
                 include/hot/kmod.h include/hot/time.h
	$(CC) $(ALL_CFLAGS) $(CPPFLAGS) -o $@ tests/test_kmod.c \
	    kmod/hot_time_core.c src/hot.c

tests/spec_vet: tests/spec_vet.c
	$(CC) -std=c11 $(WARN) $(CFLAGS) $(CPPFLAGS) -o $@ $<

tests/golden_hot: tests/golden_hot.c src/hot.c include/hot/time.h
	$(CC) $(ALL_CFLAGS) $(CPPFLAGS) -o $@ tests/golden_hot.c src/hot.c

tests/fuzz_hot: tests/fuzz_hot.c src/hot.c include/hot/time.h
	$(CC) -std=c11 $(WARN) $(SANFLAGS) $(CFLAGS) $(HOTFLAGS) $(CPPFLAGS) \
	    -o $@ tests/fuzz_hot.c src/hot.c

# T3 extension: 12/16-byte record fuzz, rung-2 ext surface (docs/08)
tests/fuzz_ext: tests/fuzz_ext.c src/hot.c src/hotext.c \
               include/hot/ext.h include/hot/time.h
	$(CC) -std=c11 $(WARN) $(SANFLAGS) $(CFLAGS) $(HOTFLAGS) \
	    -D_HOT_TIME_BITS=2 $(CPPFLAGS) -o $@ tests/fuzz_ext.c src/hot.c \
	    src/hotext.c

fuzz: tests/fuzz_hot tests/fuzz_ext
	ASAN_OPTIONS=detect_leaks=0 ./tests/fuzz_hot
	ASAN_OPTIONS=detect_leaks=0 ./tests/fuzz_ext

# Stage 7 / T1: 2038 GameDay harness (docs/04, docs/05)
gameday: $(LIB)
	scripts/gameday.sh

# Stage 8 / G3: local monitoring signal check (docs/14)
monitor: $(LIB)
	scripts/monitor-check.sh

# T9: NTP era-rollover drill (docs/00, docs/04 T9)
ntp-drill: $(LIB)
	scripts/ntp-era-drill.sh

# T9: real NTP server+client QEMU test (chrony, 2036 rollover)
ntp-t9: $(LIB)
	scripts/ntp-t9-server-client.sh

# T9: chrony normal-daemon step/slew across 2036 rollover
ntp-t9-stepslew: $(LIB)
	scripts/ntp-t9-stepslew.sh

# T9: busybox ntpd rollover test (modem daemon class)
ntp-t9-busybox: $(LIB)
	scripts/ntp-t9-busybox.sh

# T9: systemd-timesyncd rollover test (Fedora QEMU image)
ntp-t9-fedora:
	scripts/ntp-t9-fedora-timesyncd.sh

# T9: OpenBSD ntpd rollover test (dada daemon class, best-effort)
ntp-t9-openbsd:
	scripts/ntp-t9-openbsd.sh

# T9: portable-openntpd rollover test (OpenBSD ntpd lineage)
ntp-t9-openntpd: $(LIB)
	scripts/ntp-t9-openntpd.sh

golden: tests/golden_hot
	./tests/golden_hot

golden-update: tests/golden_hot
	./tests/golden_hot --update

# docs/10 step 4: the module builds only where kernel headers exist
# (/lib/modules/$(uname -r)/build); hosts without them SKIP, exactly
# like the cross-arch CI legs (docs/04). Loading and smoke-testing on
# real hardware is fleet/GameDay work (stage 7).
KDIR ?= /lib/modules/$(shell uname -r)/build

kmod:
	@if [ -d "$(KDIR)" ]; then \
	    $(MAKE) -C "$(KDIR)" M="$(CURDIR)/kmod" modules; \
	else \
	    printf 'kmod: SKIP (no kernel headers at %s)\n' "$(KDIR)"; \
	fi

gate:
	scripts/cast-gate.sh src include tests tools kmod
	scripts/kmod-gate.sh kmod include/hot/kmod.h

ci:
	scripts/ci.sh

check: all
	./tests/test_hot
	./tests/spec_vet
	./tests/test_wire
	./tests/test_store
	./tests/test_ext
	./tests/test_migrate
	./tests/test_kmod
	./tests/test_manifest
	./tests/test_proxy
	./tests/golden_hot
	ASAN_OPTIONS=detect_leaks=0 ./tests/fuzz_hot
	ASAN_OPTIONS=detect_leaks=0 ./tests/fuzz_ext

clean:
	rm -f $(LIB) $(OBJS) $(BINS)
	rm -f kmod/*.o kmod/*.ko kmod/*.mod kmod/*.mod.[co] kmod/.*.cmd kmod/.*.o \
	      kmod/Module.symvers kmod/modules.order
	rm -rf kmod/.tmp_versions

.PHONY: all check clean fuzz golden golden-update gate ci kmod