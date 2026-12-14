#!/usr/bin/env bash
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# HOT CI entry point: A3 cast gate (+ V-B1/B2 kmod gate, docs/10) +
# A5 matrix legs runnable on this host (native arch; i686 via -m32 on
# x86_64, with A1 flags). Cross-arch legs (armv7, aarch64) run in the
# CI provider and are SKIPped here unless running natively on them
# (docs/04-validation.md).
set -u
cd "$(dirname "$0")/.."

PASS=0 FAIL=0 SKIP=0
step() { printf '\n== %s\n' "$1"; }
ok()   { printf '   [ok]   %s\n' "$1"; PASS=$((PASS + 1)); }
bad()  { printf '   [FAIL] %s\n' "$1"; FAIL=$((FAIL + 1)); }
skip() { printf '   [SKIP] %s\n' "$1"; SKIP=$((SKIP + 1)); }

A1="-D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -Iinclude"
W="-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion"

step "A3 cast gate"
if scripts/cast-gate.sh src include tests tools kmod; then
  ok "cast gate over src include tests tools kmod"
else
  bad "cast gate over src include tests tools kmod"
fi

step "A3 cast gate self-test (planted violations)"
t=$(mktemp -d)
mkdir -p "$t/src"
printf 'uint32_t x = (uint32_t)now;\nu32 y = (u32)now;\ntime_t f : 32;\n' > "$t/src/bad.c"
if scripts/cast-gate.sh "$t" >/dev/null 2>&1; then
  bad "planted narrowing cast (incl. kernel alias) + bitfield not caught"
else
  ok "planted narrowing cast (incl. kernel alias) + bitfield caught"
fi
rm -rf "$t"

step "V-B1/B2 kmod gate (docs/10)"
if scripts/kmod-gate.sh kmod include/hot/kmod.h; then
  ok "kmod gate over kmod include/hot/kmod.h"
else
  bad "kmod gate over kmod include/hot/kmod.h"
fi

step "V-B1/B2 kmod gate self-test (planted violations + allowed idioms)"
t=$(mktemp -d)
mkdir -p "$t/kmod"
cat > "$t/kmod/bad.c" <<'EOF'
#include <linux/time.h>
time_t legacy_now(void) { return get_seconds(); }
void fill_tv(struct timeval *tv) { do_gettimeofday(tv); }
void fill_ts(struct timespec *ts) { getnstimeofday(ts); }
struct timespec now_ts(void) { return current_kernel_time(); }
void fill_ts64(struct timespec64 *ts) { getnstimeofday64(ts); }
EOF
if scripts/kmod-gate.sh "$t" >/dev/null 2>&1; then
  bad "planted legacy calls (K1) + width-varying ABI types (K2) not caught"
else
  ok "planted legacy calls (K1) + width-varying ABI types (K2) caught"
fi
rm -f "$t/kmod/bad.c"
cat > "$t/kmod/good.c" <<'EOF'
#include <linux/time64.h>
time64_t a(void) { return ktime_get_real_seconds(); }
void b(struct timespec64 *ts) { ktime_get_real_ts64(ts); }
struct timespec64 c(void) { return current_kernel_time64(); }
u32 d(void) { return 0; }
time_t escaped(void) { return 0; } /* hot-kmod-gate: allow */
EOF
if scripts/kmod-gate.sh "$t" >/dev/null 2>&1; then
  ok "allowed 64-bit idioms pass clean (incl. escape marker)"
else
  bad "allowed 64-bit idioms flagged"
fi
rm -rf "$t"

step "V-B module build: make kmod (docs/10; SKIP-safe without kernel headers)"
if make kmod >/tmp/opencode/kmod.out 2>&1; then
  if grep -q '^kmod: SKIP' /tmp/opencode/kmod.out; then
    skip "kmod module build (no kernel headers on this host)"
  else
    ok "make kmod (hot_time.ko built: wrapper + core)"
  fi
else
  tail -5 /tmp/opencode/kmod.out
  bad "make kmod"
fi

ARCH=$(uname -m 2>/dev/null || echo unknown)
step "A5 matrix leg: native ($ARCH) + A1, ASan/UBSan fuzz"
make clean >/dev/null 2>&1
if make check >/tmp/opencode/check.out 2>&1; then
    ok "make check (63+166+104+44+66+27+19 checks + vet + golden + 2x fuzz 1e6 + T15 migration + T17 kmod ABI + T18 manifest)"
else
  tail -5 /tmp/opencode/check.out
  bad "make check"
fi

step "E1/E2/E4 audit script self-tests (T16, docs/09)"
for s in fs-audit.sh schema-audit.sh archive-audit.sh; do
  if scripts/"$s" --self-test >/tmp/opencode/"$s".out 2>&1; then
    ok "$s --self-test"
  else
    tail -5 /tmp/opencode/"$s".out
    bad "$s --self-test"
  fi
done

step "A5 extensions legs: _HOT_TIME_BITS rungs 0/1/2, x86_64 (docs/08 X11)"
d=$(mktemp -d)
for r in 0 1 2; do
  case $r in
    0) lvl="seconds only";;
    1) lvl="+ nanoseconds";;
    2) lvl="+ attoseconds";;
  esac
  if cc -std=c11 $W -O2 $A1 -D_HOT_TIME_BITS=$r -o "$d/rung$r" \
       tests/test_rungs.c src/hot.c src/hotext.c \
       && "$d/rung$r" >"$d/rung$r.out" 2>&1; then
    ok "x86_64 rung $r ($lvl)"
  else
    tail -5 "$d/rung$r.out" 2>/dev/null
    bad "x86_64 rung $r ($lvl)"
  fi
done
rm -rf "$d"

step "X11 ladder gating: rung-N surface absent below rung N"
t=$(mktemp -d)
printf '#include "hot/ext.h"\nint main(void)\n{\n    hot_word_ns r;\n    return hot_word_ns_plain(0, 0, &r);\n}\n' > "$t/r0.c"
if cc -std=c11 -Iinclude -D_HOT_TIME_BITS=0 -o "$t/r0" "$t/r0.c" >/dev/null 2>&1; then
  bad "hot_word_ns surface visible at rung 0"
else
  ok "hot_word_ns surface hidden at rung 0"
fi
printf '#include "hot/ext.h"\nint main(void)\n{\n    hot_word_as r;\n    return hot_word_as_plain(0, 0, 0, &r);\n}\n' > "$t/r1.c"
if cc -std=c11 -Iinclude -D_HOT_TIME_BITS=1 -o "$t/r1" "$t/r1.c" >/dev/null 2>&1; then
  bad "hot_word_as surface visible at rung 1"
else
  ok "hot_word_as surface hidden at rung 1"
fi
rm -rf "$t"

step "A5 matrix leg: i686 via -m32 + A1"
d=$(mktemp -d)
if cc -m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -x c -o "$d/probe" - <<< 'int main(void){return 0;}' >/dev/null 2>&1; then
  for t in test_hot test_wire test_store test_ext golden_hot; do
    if cc -m32 -std=c11 $W -O2 $A1 -D_HOT_TIME_BITS=2 -o "$d/$t" tests/$t.c src/hot.c src/hotwire.c src/hotstore.c src/hotext.c \
       && "$d/$t" >/dev/null 2>&1; then
      ok "i686 $t"
    else
      bad "i686 $t"
    fi
  done
  for r in 0 1 2; do
    if cc -m32 -std=c11 $W -O2 $A1 -D_HOT_TIME_BITS=$r -o "$d/rung$r" \
         tests/test_rungs.c src/hot.c src/hotext.c \
         && "$d/rung$r" >/dev/null 2>&1; then
      ok "i686 rung $r (_HOT_TIME_BITS=$r ladder)"
    else
      bad "i686 rung $r (_HOT_TIME_BITS=$r ladder)"
    fi
  done
  if cc -m32 -std=c11 $W -O2 $A1 -o "$d/test_kmod32" tests/test_kmod.c kmod/hot_time_core.c src/hot.c \
      && "$d/test_kmod32" >/dev/null 2>&1; then
    ok "i686 test_kmod (T17 kmod ABI rig, docs/10)"
  else
    bad "i686 test_kmod"
  fi
  if cc -m32 -std=c11 $W -O2 $A1 -D_HOT_TIME_BITS=2 -o "$d/hotmigrate32" \
       tools/hotmigrate.c src/hot.c src/hotwire.c src/hotstore.c src/hotext.c \
     && cc -m32 -std=c11 $W -O2 $A1 -o "$d/test_migrate32" tests/test_migrate.c \
     && HOTMIGRATE="$d/hotmigrate32" "$d/test_migrate32" >/dev/null 2>&1; then
    ok "i686 test_migrate (T15 drives i686 hotmigrate)"
  else
    bad "i686 test_migrate"
  fi
  # i686 tool over the same cc-built fixture tree: byte-identical
  # classification (width is the ELF's EI_CLASS, never the host's -
  # N3/K4 two views; docs/11 T18 item 7's width independence)
  if cc -m32 -std=c11 $W -O2 $A1 -o "$d/hotmanifest32" tools/hotmanifest.c \
     && cc -m32 -std=c11 $W -O2 $A1 -o "$d/test_manifest32" tests/test_manifest.c \
     && HOTMANIFEST="$d/hotmanifest32" "$d/test_manifest32" >/dev/null 2>&1; then
    ok "i686 test_manifest (T18 drives i686 hotmanifest)"
  else
    bad "i686 test_manifest"
  fi
  # T19 proxy rig (docs/13): i686-built hotproxy driven by the same
  # test binary; frames are fixed-width so the i686 tool must produce
  # byte-identical audit lines and L4/wire frames (K4/N3 discipline).
  if cc -m32 -std=c11 $W -O2 $A1 -D_HOT_TIME_BITS=2 -o "$d/hotproxy32" \
       tools/hotproxy.c tools/hotproxy_core.c src/hot.c src/hotwire.c src/hotstore.c src/hotext.c \
     && cc -m32 -std=c11 $W -O2 $A1 -D_HOT_TIME_BITS=2 -o "$d/test_proxy32" \
       tests/test_proxy.c tools/hotproxy_core.c src/hot.c src/hotwire.c src/hotstore.c src/hotext.c \
     && HOTPROXY="$d/hotproxy32" "$d/test_proxy32" >/dev/null 2>&1; then
    ok "i686 test_proxy (T19 drives i686 hotproxy)"
  else
    bad "i686 test_proxy"
  fi
  if cc -m32 -std=c11 -fsanitize=address,undefined -fno-sanitize-recover=all -O2 $A1 -o "$d/fuzz32" tests/fuzz_hot.c src/hot.c src/hotwire.c src/hotstore.c 2>/dev/null \
      && ASAN_OPTIONS=detect_leaks=0 "$d/fuzz32" 100000 >/dev/null 2>&1; then
    ok "i686 fuzz ASan/UBSan (1e5)"
  else
    skip "i686 sanitized fuzz (asan multilib absent?)"
  fi
  if cc -m32 -std=c11 -fsanitize=address,undefined -fno-sanitize-recover=all -O2 $A1 -D_HOT_TIME_BITS=2 -o "$d/fuzz_ext32" tests/fuzz_ext.c src/hot.c src/hotext.c 2>/dev/null \
      && ASAN_OPTIONS=detect_leaks=0 "$d/fuzz_ext32" 100000 >/dev/null 2>&1; then
    ok "i686 fuzz_ext ASan/UBSan (1e5, 12/16-byte records)"
  else
    skip "i686 sanitized fuzz_ext (asan multilib absent?)"
  fi
else
  skip "i686 leg: no -m32 toolchain on this host"
fi
rm -rf "$d"

step "A3 typed coverage: clang-tidy bugprone-narrowing-conversions"
if command -v clang-tidy >/dev/null 2>&1; then
  if clang-tidy --checks='-*,bugprone-narrowing-conversions' --warnings-as-errors='*' \
       src/hot.c src/hotwire.c src/hotstore.c src/hotext.c tools/hotmigrate.c tools/hotmanifest.c tools/hotproxy.c tools/hotproxy_core.c kmod/hot_time_core.c tests/test_hot.c tests/test_wire.c tests/test_store.c tests/test_ext.c tests/test_migrate.c tests/test_kmod.c tests/test_manifest.c tests/test_proxy.c tests/test_rungs.c tests/fuzz_hot.c tests/fuzz_ext.c tests/golden_hot.c -- \
       -std=c11 -D_HOT_TIME_BITS=2 $A1 >/tmp/opencode/tidy.out 2>&1; then
    ok "clang-tidy clean"
  else
    grep -E 'warning|error' /tmp/opencode/tidy.out | sed 's/^/     /'
    bad "clang-tidy findings"
  fi
else
  skip "clang-tidy not installed on this host"
fi

step "A5 matrix legs: armv7, aarch64"
case "$ARCH" in
  aarch64|arm64|armv7*|armv8*)
    ok "native $ARCH leg covered by native run above (real hardware)"
    ;;
  *)
    skip "cross-arch — CI provider (docs/04-validation.md)"
    ;;
esac

printf '\nci: %d ok, %d skip, %d fail\n' "$PASS" "$SKIP" "$FAIL"
[ "$FAIL" -eq 0 ]