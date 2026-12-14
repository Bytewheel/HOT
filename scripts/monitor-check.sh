#!/usr/bin/env bash
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# Stage 8 / G3 monitoring check (docs/14-ga-monitoring.md).
# Read-only local audit: host readiness + basic time-width/clock signals.
# Exit 0 = no blocking G3 signals detected; nonzero = investigate.
set -u
cd "$(dirname "$0")/.."

PASS=0 FAIL=0 WARN=0
ok()   { printf '   [ok]   %s\n' "$1"; PASS=$((PASS + 1)); }
bad()  { printf '   [FAIL] %s\n' "$1"; FAIL=$((FAIL + 1)); }
warn() { printf '   [WARN] %s\n' "$1"; WARN=$((WARN + 1)); }
step() { printf '\n== %s\n' "$1"; }

step "G3 host audit"
if scripts/host-audit.sh >/tmp/hot-monitor-audit.out 2>&1; then
  ok "scripts/host-audit.sh PASS"
else
  bad "scripts/host-audit.sh reported blocking findings (see /tmp/hot-monitor-audit.out)"
  tail -20 /tmp/hot-monitor-audit.out | sed 's/^/        /'
fi

step "G3 local clock/width signals"
NOW=$(date -u +%s 2>/dev/null || echo 0)
WIDTH=$(python3 - <<'PY'
import struct, time, sys
# Report platform C time_t width assumption via sys.maxsize as proxy only; real width is host-audit.
print(64 if sys.maxsize > 2**32 else 32)
PY
2>/dev/null || echo unknown)
printf '   info   now_epoch=%s utc=%s python_bits=%s\n' "$NOW" "$(date -u +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || echo unknown)" "$WIDTH"

# A 64-bit userspace on a 64-bit kernel should not be in the 2038 danger window.
if [ "$NOW" -ge 2147483648 ] 2>/dev/null; then
  warn "system clock is past signed-32-bit boundary (post-2038) - verify 32-bit producers are contained"
else
  ok "system clock is pre-2038 signed-32-bit boundary"
fi

# If libhotcompat is built, ask it for compat_active via a tiny probe.
if [ -f libhotcompat.a ] && command -v cc >/dev/null 2>&1; then
  d=$(mktemp -d)
  cat > "$d/probe.c" << 'C'
#include <stdio.h>
#include <time.h>
#include "hot/time.h"
int main(void){
  time_t now=time(NULL);
  printf("compat_active=%d\n", hot_compat_active());
  printf("time_t_bytes=%lu\n", (unsigned long)sizeof(time_t));
  printf("now=%lld\n", (long long)now);
  return 0;
}
C
  if cc -std=c11 -O2 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -Iinclude -o "$d/probe" "$d/probe.c" libhotcompat.a >/dev/null 2>&1; then
    out=$("$d/probe" 2>/dev/null || true)
    printf '   info   %s\n' "$(echo "$out" | tr '\n' ' ')"
    if echo "$out" | grep -q "compat_active=1"; then
      bad "hot_compat_active() == 1 (G3 incident signal)"
    else
      ok "hot_compat_active() == 0"
    fi
    if echo "$out" | grep -q "time_t_bytes=4"; then
      warn "sizeof(time_t)==4 on this build (32-bit time_t)"
    else
      ok "time_t width not 32-bit in probe build"
    fi
  else
    warn "could not build libhotcompat probe (skipping compat_active check)"
  fi
  rm -rf "$d"
else
  warn "libhotcompat.a/cc not available (run make first for compat_active probe)"
fi

printf '\nmonitor: %d ok, %d warn, %d fail\n' "$PASS" "$WARN" "$FAIL"
[ "$FAIL" -eq 0 ]
