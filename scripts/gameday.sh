#!/usr/bin/env bash
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# Stage 7 / T1 GameDay harness (docs/04, docs/05): 2038 wrap crossing.
# Runs the in-process T1 step-through, the full integration suite, and
# (when available) a QEMU RTC-boot check at the wrap. SKIP-safe for
# missing optional tools.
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

step "T1 build: gameday wrap harness"
if cc -std=c11 $W -O2 $A1 -o "$d/gameday_wrap" tests/gameday_wrap.c src/hot.c; then
  ok "build gameday_wrap"
else
  bad "build gameday_wrap"
  printf '\ngameday: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
  exit 1
fi

step "T1 in-process: exact wrap crossing (2038-01-19T03:14:06Z -> 03:14:08Z)"
# 2147483646 = 2038-01-19T03:14:06Z, 2147483647 = 03:14:07Z,
# 2147483648 = 03:14:08Z (first post-signed-32-bit second), 2147483649 = 03:14:09Z
t1_fail=0
for s in 2147483646 2147483647 2147483648 2147483649; do
  if "$d/gameday_wrap" "$s" >"$d/out.$s" 2>&1; then
    ok "wrap step t=$s"
  else
    bad "wrap step t=$s"
    sed 's/^/        /' "$d/out.$s" | tail -20
    t1_fail=1
  fi
done
if [ "$t1_fail" -eq 0 ]; then
  ok "T1 wrap crossing sequence (06Z..09Z) classification correct"
else
  bad "T1 wrap crossing sequence"
fi

step "T1 integration suite: make check (full gate)"
if make check >/tmp/hot-gameday-check.out 2>&1; then
  ok "make check (full gate) green"
else
  bad "make check (full gate)"
  tail -30 /tmp/hot-gameday-check.out | sed 's/^/        /'
fi

step "T1 libfaketime step-through (optional)"
FAKETIME_BIN=$(command -v faketime 2>/dev/null || true)
if [ -n "$FAKETIME_BIN" ]; then
  # libfaketime can set the clock to the wrap instant for a real time() read.
  ft_fail=0
  for spec in "2038-01-19 03:14:06 UTC" "2038-01-19 03:14:07 UTC" "2038-01-19 03:14:08 UTC"; do
    if "$FAKETIME_BIN" "$spec" "$d/gameday_wrap" >"$d/ft.out" 2>&1; then
      ok "faketime $spec"
    else
      bad "faketime $spec"
      sed 's/^/        /' "$d/ft.out" | tail -10
      ft_fail=1
    fi
  done
  [ "$ft_fail" -eq 0 ] && ok "libfaketime wrap step-through"
else
  skip "faketime not installed (in-process simulated step-through already passed)"
fi

step "T1 QEMU RTC boot (optional, full-dress)"
QEMU_X86=$(command -v qemu-system-x86_64 2>/dev/null || true)
KERNEL=""
for k in /boot/vmlinuz-*; do [ -f "$k" ] && KERNEL="$k" && break; done
if [ -n "$QEMU_X86" ] && [ -n "$KERNEL" ]; then
  # Build a static harness for the minimal initramfs; it acts as /init
  # and powers off when PID 1.
  if cc -std=c11 $W -O2 $A1 -static -o "$d/gameday_wrap.static" tests/gameday_wrap.c src/hot.c >/dev/null 2>&1; then
    mkdir -p "$d/initramfs"
    cp "$d/gameday_wrap.static" "$d/initramfs/init"
    chmod +x "$d/initramfs/init"
    (cd "$d/initramfs" && printf 'init\n' | cpio -o -H newc 2>/dev/null | gzip -9 > "$d/initramfs.cpio.gz")
    timeout 60 "$QEMU_X86" \
      -kernel "$KERNEL" \
      -initrd "$d/initramfs.cpio.gz" \
      -append "console=ttyS0 panic=1 rdinit=/init" \
      -nographic -no-reboot -m 256M \
      -rtc base=2038-01-19T03:14:08Z \
      > "$d/qemu.out" 2>&1 || true
    if grep -q "GAMEDAY PASS" "$d/qemu.out"; then
      ok "QEMU RTC boot at 2038-01-19T03:14:08Z: gameday harness PASS"
      grep -E "gameday: (observed|era=|legacy32=)" "$d/qemu.out" | head -5 | sed 's/^/        /'
    else
      bad "QEMU RTC boot at wrap: harness did not report PASS"
      grep -E "GAMEDAY|gameday|HOT GameDay|panic|No working init|FAIL" "$d/qemu.out" | tail -20 | sed 's/^/        /'
    fi
  else
    skip "static gameday_wrap build failed (needed for QEMU initramfs)"
  fi
else
  skip "QEMU RTC boot (needs qemu-system-x86_64 + a /boot/vmlinuz-*)"
fi

printf '\ngameday: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
[ "$FAIL" -eq 0 ]
