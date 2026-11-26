#!/usr/bin/env bash
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# HOT V-B1/B2 kernel-time gate (docs/10-kernel-time.md): refuse the
# K1 legacy wall-clock read calls and the K2 width-varying ABI types
# in kernel-side time code. Sanctioned exceptions carry the inline
# marker "hot-kmod-gate: allow", mirroring "hot-cast-gate: allow".
# Greppable idioms only, the same honesty as A3: the gate is the
# review hook; the T17 rig and the kernel build are the proof.
set -u

# K1 legacy calls. current_kernel_time( is paren-anchored so
# current_kernel_time64( does not match (it is allowed); the ktime
# family (ktime_get_real_seconds, ktime_get_seconds, ...) does not
# match the word-boundary get_seconds. getnstimeofday is matched
# bare, per docs/10, so getnstimeofday64 is caught too.
CALL_RE='\b(get_seconds|do_gettimeofday|current_kernel_time)[[:space:]]*\(|\bgetnstimeofday'
# K2 ABI types: time_t (time64_t and hot_time_t do not match),
# struct timeval, and bare struct timespec (struct timespec64 does
# not match).
ABI_RE='\btime_t\b|\bstruct[[:space:]]+(timeval|timespec)\b'

ROOTS=("$@")
[ ${#ROOTS[@]} -eq 0 ] && ROOTS=(kmod include/hot/kmod.h)

files=()
for root in "${ROOTS[@]}"; do
  while IFS= read -r f; do
    files+=("$f")
  done < <(find "$root" -type f \( -name '*.c' -o -name '*.h' \) 2>/dev/null | sort)
done
if [ ${#files[@]} -eq 0 ]; then
  echo "kmod-gate: no sources found under ${ROOTS[*]}"
  exit 1
fi

viol=0
for f in "${files[@]}"; do
  while IFS= read -r hit; do
    printf 'kmod-gate: %s: legacy time read (K1): %s\n' "$f" "$hit"
    viol=$((viol + 1))
  done < <(grep -nE "$CALL_RE" "$f" | grep -vE 'hot-kmod-gate:[[:space:]]*allow')
  while IFS= read -r hit; do
    printf 'kmod-gate: %s: width-varying ABI type (K2): %s\n' "$f" "$hit"
    viol=$((viol + 1))
  done < <(grep -nE "$ABI_RE" "$f" | grep -vE 'hot-kmod-gate:[[:space:]]*allow')
done

if [ "$viol" -gt 0 ]; then
  printf 'kmod-gate: FAIL: %d violation(s) in %d files\n' "$viol" "${#files[@]}"
  exit 1
fi
printf 'kmod-gate: PASS: %d files clean\n' "${#files[@]}"
exit 0
