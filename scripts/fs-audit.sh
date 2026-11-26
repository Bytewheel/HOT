#!/usr/bin/env bash
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# HOT E1 filesystem audit (docs/09-storage-migration.md): per-mount
# classification per the docs/01 table. WARN does not fail the audit,
# FAIL does (host-audit convention). Refines scripts/host-audit.sh
# item 7 into per-mount actions; the classification table here IS the
# docs/01 table and MUST not drift from it.
set -u

OKC=0; WARNC=0; FAILC=0

usage() {
  echo "usage: fs-audit.sh [--self-test] [MOUNTS-FILE]" >&2
  echo "       (default MOUNTS-FILE: /proc/mounts)" >&2
}

classify() {
  case "$1" in
    ext4|xfs|btrfs|f2fs|tmpfs|zfs)
      printf 'OK|64-bit-class|-\n' ;;
    ext2|ext3)
      printf 'FAIL|2038|migrate hot paths off this filesystem\n' ;;
    vfat|msdos)
      printf 'WARN|2107|migrate or contain\n' ;;
    squashfs)
      printf 'WARN|2106|verify embedded images\n' ;;
    nfs|nfs4|cifs|smb3|smbfs)
      printf 'WARN|server-dependent|audit the server\n' ;;
    overlay)
      printf 'WARN|passthrough|audit the underlying fs\n' ;;
    proc|sysfs|devpts|cgroup|cgroup2|devtmpfs|bpf|binfmt_misc|configfs|\
    debugfs|efivarfs|fusectl|mqueue|nsfs|pstore|securityfs|tracefs|\
    ramfs|autofs|hugetlbfs|rpc_pipefs)
      printf 'OK|pseudo/virtual|no on-disk timestamps\n' ;;
    *)
      printf 'WARN|not in the docs/01 table|verify before hot-path use\n' ;;
  esac
}

scan_file() {
  local dev rawmp type rest mp res cls kind act
  while read -r dev rawmp type rest; do
    [ -n "$type" ] || continue
    mp=$(printf '%b' "$rawmp")
    res=$(classify "$type")
    cls=${res%%|*}
    kind=${res#*|}; kind=${kind%%|*}
    act=${res#*|*|}
    printf '%s %s %s [%s] %s\n' "$mp" "$type" "$cls" "$kind" "$act"
    case "$cls" in
      OK)   OKC=$((OKC+1)) ;;
      WARN) WARNC=$((WARNC+1)) ;;
      FAIL) FAILC=$((FAILC+1)) ;;
    esac
  done < "$1"
  printf 'fs-audit: %d ok, %d warn, %d fail\n' "$OKC" "$WARNC" "$FAILC"
  if [ "$FAILC" -gt 0 ]; then
    printf 'fs-audit: FAIL - 2038-limited filesystem on a hot path (E1)\n'
    return 2
  fi
  printf 'fs-audit: PASS - no FAIL-class filesystems (E1)\n'
  return 0
}

self_test() {
  local t out rc okc=0 badc=0
  t=$(mktemp -d)
  cat > "$t/mounts" <<'EOF'
/dev/sda1 / ext4 rw,relatime 0 0
/dev/sdb1 /old ext3 rw 0 0
/dev/sdc1 /boot vfat rw 0 0
/dev/sdd /img squashfs ro 0 0
nas:/share /mnt/nfs nfs4 rw 0 0
//server/share /mnt/cifs cifs rw 0 0
overlay /var/lib/docker/merged overlay rw 0 0
proc /proc proc rw 0 0
sysfs /sys sysfs rw 0 0
devpts /dev/pts devpts rw 0 0
cgroup2 /sys/fs/cgroup cgroup2 rw 0 0
tmpfs /run tmpfs rw 0 0
weirdfs /data weirdfs rw 0 0
/dev/sde /mnt/xfs xfs rw 0 0
/dev/sdf /mnt/btrfs btrfs rw 0 0
fuse.portal /run/user/1000/doc fuse.portal rw 0 0
EOF
  out=$(scan_file "$t/mounts"); rc=$?
  local want
  for want in \
    '/ ext4 OK' \
    '/old ext3 FAIL' \
    '/boot vfat WARN' \
    '/img squashfs WARN' \
    '/mnt/nfs nfs4 WARN' \
    '/mnt/cifs cifs WARN' \
    'overlay WARN' \
    '/proc proc OK' \
    '/run tmpfs OK' \
    '/data weirdfs WARN' \
    '/mnt/xfs xfs OK' \
    'fuse.portal WARN'; do
    if printf '%s\n' "$out" | grep -qF -- "$want"; then
      okc=$((okc+1))
    else
      printf 'fs-audit self-test: expected line matching: %s\n' "$want" >&2
      badc=$((badc+1))
    fi
  done
  if printf '%s\n' "$out" | grep -qF 'fs-audit: 8 ok, 7 warn, 1 fail'; then
    okc=$((okc+1))
  else
    printf 'fs-audit self-test: expected summary 8 ok, 7 warn, 1 fail\n' >&2
    badc=$((badc+1))
  fi
  if [ "$rc" -eq 2 ]; then
    okc=$((okc+1))
  else
    printf 'fs-audit self-test: expected exit 2, got %d\n' "$rc" >&2
    badc=$((badc+1))
  fi
  rm -rf "$t"
  if [ "$badc" -eq 0 ]; then
    printf 'fs-audit self-test: PASS (%d assertions)\n' "$okc"
    return 0
  fi
  printf 'fs-audit self-test: FAIL (%d/%d assertions)\n' "$badc" "$((okc+badc))"
  return 1
}

case "${1-}" in
  --self-test) self_test; exit $? ;;
  -h|--help)   usage; exit 0 ;;
  -*)          usage; exit 1 ;;
esac

MOUNTS=${1:-/proc/mounts}
if [ ! -r "$MOUNTS" ]; then
  printf 'fs-audit: cannot read %s\n' "$MOUNTS" >&2
  exit 3
fi
scan_file "$MOUNTS"
exit $?
