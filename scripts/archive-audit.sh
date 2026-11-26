#!/usr/bin/env bash
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# HOT E4 archive/backup format audit (docs/09-storage-migration.md):
# identify the format by magic bytes / header walk and classify per
# the docs/09 table. E4 finds nothing machine-certain, so this script
# emits no FAIL class; its output is the audit checklist. It
# classifies only - it never extracts.
set -u

OKC=0; WARNC=0

usage() {
  echo "usage: archive-audit.sh --self-test | ARCHIVE-FILE [ARCHIVE-FILE...]" >&2
}

read_magic() {
  dd if="$1" bs=1 skip="$2" count="$3" 2>/dev/null
}

tar_magic() {
  local m
  m=$(read_magic "$1" 257 6 | od -An -tx1 | tr -d ' \n')
  case "$m" in
    757374617200) printf 'posix' ;;
    757374617220) printf 'gnu' ;;
    *)            printf 'none' ;;
  esac
}

tar_has_pax() {
  local f=$1 off=0 sz tf guard=0
  while [ "$guard" -lt 4096 ]; do
    guard=$((guard+1))
    sz=$(dd if="$f" bs=512 skip=$((off/512)) count=1 2>/dev/null \
         | dd bs=1 skip=124 count=12 2>/dev/null | tr -d ' \0')
    case "$sz" in
      '') return 1 ;;
      *[!0-7]*) return 1 ;;
    esac
    tf=$(dd if="$f" bs=512 skip=$((off/512)) count=1 2>/dev/null \
         | dd bs=1 skip=156 count=1 2>/dev/null)
    if [ "$tf" = "x" ] || [ "$tf" = "g" ]; then
      return 0
    fi
    off=$(( off + 512 + ( (8#$sz + 511) / 512 ) * 512 ))
  done
  return 1
}

classify_archive() {
  local f=$1 m6 out
  m6=$(read_magic "$f" 0 6 | od -An -tx1 | tr -d ' \n')
  case "$m6" in
    303730373031|303730373032|303730373037)
      printf '%s: cpio - WARN - 32-bit time fields; audit producers and consumers (E4)\n' "$f"
      WARNC=$((WARNC+1)); return 0 ;;
  esac
  case "$(read_magic "$f" 0 4)" in
    '!<ar') printf '%s: ar - WARN - audit time-field width per member format (E4)\n' "$f"
      WARNC=$((WARNC+1)); return 0 ;;
  esac
  if [ "$(read_magic "$f" 0 4 | od -An -tx1 | tr -d ' \n')" = "504b0304" ]; then
    printf '%s: zip - WARN - MS-DOS fields plus extensions; verify writer settings (E4)\n' "$f"
    WARNC=$((WARNC+1)); return 0
  fi
  case "$(read_magic "$f" 0 2 | od -An -tx1 | tr -d ' \n')" in
    1f8b) printf '%s: gzip container - WARN - audit the inner archive (E4)\n' "$f"
      WARNC=$((WARNC+1)); return 0 ;;
  esac
  if [ "$(read_magic "$f" 0 6 | od -An -tx1 | tr -d ' \n')" = "fd377a585a00" ]; then
    printf '%s: xz container - WARN - audit the inner archive (E4)\n' "$f"
    WARNC=$((WARNC+1)); return 0
  fi
  case "$(tar_magic "$f")" in
    posix)
      if tar_has_pax "$f"; then
        printf '%s: POSIX pax tar - OK - pax headers carry 64-bit times (E4)\n' "$f"
        OKC=$((OKC+1))
      else
        printf '%s: ustar tar (no pax entries) - WARN - verify producer emits pax or base-256 time fields (E4)\n' "$f"
        WARNC=$((WARNC+1))
      fi
      return 0 ;;
    gnu)
      printf '%s: GNU tar - WARN - verify producer emits pax or base-256 time fields (E4)\n' "$f"
      WARNC=$((WARNC+1)); return 0 ;;
  esac
  printf '%s: unknown/custom format - WARN - custom formats usually are not fine; manual audit (E4)\n' "$f"
  WARNC=$((WARNC+1))
}

self_test() {
  local t out rc okc=0 badc=0 want long
  t=$(mktemp -d)
  printf 'hot archive audit self-test\n' > "$t/small.txt"
  long=$(printf 'x%.0s' $(seq 1 150))
  : > "$t/$long"
  tar --format=pax -cf "$t/pax.tar" -C "$t" small.txt "$long" 2>/dev/null
  tar --format=ustar -cf "$t/ustar.tar" -C "$t" small.txt 2>/dev/null
  tar --format=gnu -cf "$t/gnu.tar" -C "$t" small.txt 2>/dev/null
  gzip -c "$t/small.txt" > "$t/inner.gz" 2>/dev/null
  printf '070701%-100s' '' > "$t/fake.cpio"
  printf '!<arch>\n' > "$t/fake.ar"
  printf 'PK\x03\x04trail' > "$t/fake.zip"
  printf '\xfd7zXZ\x00trail' > "$t/fake.xz"
  out=$(for f in "$t/pax.tar" "$t/ustar.tar" "$t/gnu.tar" "$t/inner.gz" \
                  "$t/fake.cpio" "$t/fake.ar" "$t/fake.zip" "$t/fake.xz" \
                  "$t/small.txt"; do
          classify_archive "$f"
        done); rc=$?
  for want in \
    'pax.tar: POSIX pax tar - OK' \
    'ustar.tar: ustar tar (no pax entries) - WARN' \
    'gnu.tar: GNU tar - WARN' \
    'inner.gz: gzip container - WARN' \
    'fake.cpio: cpio - WARN' \
    'fake.ar: ar - WARN' \
    'fake.zip: zip - WARN' \
    'fake.xz: xz container - WARN' \
    'small.txt: unknown/custom format - WARN'; do
    if printf '%s\n' "$out" | grep -qF -- "$want"; then
      okc=$((okc+1))
    else
      printf 'archive-audit self-test: expected line matching: %s\n' "$want" >&2
      badc=$((badc+1))
    fi
  done
  rm -rf "$t"
  if [ "$badc" -eq 0 ]; then
    printf 'archive-audit self-test: PASS (%d assertions)\n' "$okc"
    return 0
  fi
  printf 'archive-audit self-test: FAIL (%d/%d assertions)\n' "$badc" "$((okc+badc))"
  return 1
}

case "${1-}" in
  --self-test) self_test; exit $? ;;
  -h|--help)   usage; exit 0 ;;
esac

if [ $# -lt 1 ]; then
  usage
  exit 1
fi
for f in "$@"; do
  if [ ! -r "$f" ]; then
    printf 'archive-audit: cannot read %s\n' "$f" >&2
    exit 3
  fi
done
for f in "$@"; do
  classify_archive "$f"
done
printf 'archive-audit: %d ok, %d warn, 0 fail (E4 finds nothing machine-certain)\n' "$OKC" "$WARNC"
exit 0
