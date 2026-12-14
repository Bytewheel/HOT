#!/bin/sh
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# T9 / NTP era-rollover drill (docs/00, docs/04 T9, docs/05).
# NTP era 0 wraps at 2036-02-07T06:28:16Z (Unix 2085978496).
# This script runs the in-repo HOT-contract drill (era-bounded
# resolution, no guessing, wrong-bounds fail loud) and records
# optional real-NTP-daemon checks when a controlled environment is
# available.
set -u
cd "$(dirname "$0")/.."

PASS=0 FAIL=0 SKIP=0
step() { printf '\n== %s\n' "$1"; }
ok()   { printf '   [ok]   %s\n' "$1"; PASS=$((PASS + 1)); }
bad()  { printf '   [FAIL] %s\n' "$1"; FAIL=$((FAIL + 1)); }
skip() { printf '   [skip] %s\n' "$1"; SKIP=$((SKIP + 1)); }

A1="-D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -Iinclude"
W="-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion"
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT

step "T9 build: NTP era drill harness"
if cc -std=c11 $W -O2 $A1 -o "$d/ntp_era_drill" tests/ntp_era_drill.c src/hot.c; then
  ok "build ntp_era_drill"
else
  bad "build ntp_era_drill"
  printf '\nntp-era-drill: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
  exit 1
fi

step "T9 HOT contract: 32-bit NTP-era ambiguity must not be guessed"
if "$d/ntp_era_drill" > "$d/out" 2>&1; then
  cat "$d/out" | sed 's/^/   /'
  ok "NTP era drill (bounded resolution / loud failure)"
else
  cat "$d/out" | sed 's/^/   /'
  bad "NTP era drill"
fi

step "T9 QEMU RTC boot at NTP era rollover (optional)"
QEMU_X86=$(command -v qemu-system-x86_64 2>/dev/null || true)
KERNEL=""
for k in /boot/vmlinuz-*; do [ -f "$k" ] && KERNEL="$k" && break; done
if [ -n "$QEMU_X86" ] && [ -n "$KERNEL" ]; then
  if cc -std=c11 $W -O2 $A1 -static -o "$d/ntp_era_observe.static" tests/ntp_era_observe.c src/hot.c >/dev/null 2>&1; then
    mkdir -p "$d/initramfs"
    cp "$d/ntp_era_observe.static" "$d/initramfs/init"
    chmod +x "$d/initramfs/init"
    (cd "$d/initramfs" && printf 'init\n' | cpio -o -H newc 2>/dev/null | gzip -9 > "$d/initramfs.cpio.gz")
    timeout 60 "$QEMU_X86" \
      -kernel "$KERNEL" \
      -initrd "$d/initramfs.cpio.gz" \
      -append "console=ttyS0 panic=1 rdinit=/init" \
      -nographic -no-reboot -m 256M \
      -rtc base=2036-02-07T06:28:15Z \
      > "$d/qemu.out" 2>&1 || true
    if grep -q "NTP ERA OBSERVE PASS" "$d/qemu.out"; then
      ok "QEMU RTC boot at 2036-02-07T06:28:15Z: NTP era observe PASS"
      grep -E "ntp-era: (observed|legacy32=)" "$d/qemu.out" | head -5 | sed 's/^/        /'
    else
      bad "QEMU RTC boot at NTP era rollover did not report PASS"
      grep -E "NTP ERA|ntp-era|panic|FAIL" "$d/qemu.out" | tail -10 | sed 's/^/        /'
    fi
  else
    skip "static ntp_era_observe build failed (needed for QEMU initramfs)"
  fi
else
  skip "QEMU RTC boot (needs qemu-system-x86_64 + /boot/vmlinuz-*)"
fi

step "T9 real NTP daemon rollover (chrony/timesyncd) - optional"
# Full T9 requires a controlled NTP server + client VM/image stepped
# across 2036-02-07T06:28:16Z with correct and dead RTC.
# Provide NTP_T9_IMAGE=<bootable image> and NTP_T9_MODE=chrony|timesyncd
# to run an external harness; otherwise record as SKIP with evidence.
if [ -n "${NTP_T9_IMAGE:-}" ]; then
  skip "NTP_T9_IMAGE set but in-repo VM harness not wired; run project NTP image drill manually and record evidence"
else
  skip "no controlled NTP daemon VM/image configured (set NTP_T9_IMAGE for full T9)"
fi

step "T9 deployed-host NTP sanity (read-only)"
for h in ${NTP_T9_HOSTS:-}; do
  if ssh -o BatchMode=yes -o ConnectTimeout=10 "$h" 'if command -v chronyc >/dev/null 2>&1; then chronyc tracking; elif command -v timedatectl >/dev/null 2>&1; then timedatectl status 2>/dev/null; elif command -v ntpq >/dev/null 2>&1; then ntpq -p; elif ps aux 2>/dev/null | grep -v grep | grep -q "[n]tpd"; then echo "ntpd-running"; ps aux 2>/dev/null | grep -v grep | grep "[n]tpd" | head -2; else echo no-ntp-client; fi' >"$d/ntp.$h" 2>&1; then
    ok "queried $h NTP status"
    tail -5 "$d/ntp.$h" | sed 's/^/        /'
  else
    warn_out=$(tail -2 "$d/ntp.$h" 2>/dev/null)
    skip "could not query $h ($warn_out)"
  fi
done
[ -z "${NTP_T9_HOSTS:-}" ] && skip "no NTP_T9_HOSTS set (e.g. NTP_T9_HOSTS='dada modem')"

printf '\nntp-era-drill: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
[ "$FAIL" -eq 0 ]
