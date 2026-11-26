#!/usr/bin/env bash
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# HOT E2 schema audit (docs/09-storage-migration.md): find
# TIMESTAMP-capped columns and epoch-in-INT columns in SQL schema
# dumps. Findings FAIL the audit ("migrated or scheduled" is the
# operator's part, docs/01 item 10). Vendor claims carry the R7
# verify note. Classifies only - it never connects to a server.
set -u

usage() {
  echo "usage: schema-audit.sh --self-test | SQL-FILE [- | SQL-FILE...]" >&2
}

self_test() {
  local t out rc n okc=0 badc=0
  t=$(mktemp -d)
  cat > "$t/bad.sql" <<'EOF'
CREATE TABLE leases (
  id BIGINT PRIMARY KEY,
  ends_at TIMESTAMP NOT NULL,
  renewed_on TIMESTAMP(6) WITHOUT TIME ZONE,
  created INT NOT NULL,
  last_seen INTEGER UNSIGNED,
  duration INT NOT NULL,
  notes TEXT,
  owner VARCHAR(64),
  backup_time BIGINT NOT NULL,
  KEY idx_ends (id)
) ENGINE=InnoDB;
CREATE TABLE clean (
  id INT PRIMARY KEY,
  payload BLOB
);
EOF
  cat > "$t/clean.sql" <<'EOF'
CREATE TABLE events (
  id BIGINT PRIMARY KEY,
  happened_at BIGINT NOT NULL,
  note TEXT
);
EOF
  out=$(schema_scan "$t/bad.sql"); rc=$?
  n=$(printf '%s\n' "$out" | grep -c ': column ')
  if [ "$n" -eq 4 ]; then okc=$((okc+1)); else
    printf 'schema-audit self-test: expected 4 findings, got %d\n' "$n" >&2
    badc=$((badc+1))
  fi
  for want in \
    'column ends_at TIMESTAMP' \
    'column renewed_on TIMESTAMP(6)' \
    'column created INT' \
    'column last_seen INTEGER'; do
    if printf '%s\n' "$out" | grep -qF -- "$want"; then
      okc=$((okc+1))
    else
      printf 'schema-audit self-test: missing finding: %s\n' "$want" >&2
      badc=$((badc+1))
    fi
  done
  if printf '%s\n' "$out" | grep -qF 'column duration'; then
    printf 'schema-audit self-test: false positive on non-epoch INT\n' >&2
    badc=$((badc+1))
  else
    okc=$((okc+1))
  fi
  if [ "$rc" -eq 2 ]; then okc=$((okc+1)); else
    printf 'schema-audit self-test: expected exit 2, got %d\n' "$rc" >&2
    badc=$((badc+1))
  fi
  out=$(schema_scan "$t/clean.sql"); rc=$?
  if [ "$rc" -eq 0 ] && ! printf '%s\n' "$out" | grep -qF ': column '; then
    okc=$((okc+1))
  else
    printf 'schema-audit self-test: clean schema did not pass\n' >&2
    badc=$((badc+1))
  fi
  rm -rf "$t"
  if [ "$badc" -eq 0 ]; then
    printf 'schema-audit self-test: PASS (%d assertions)\n' "$okc"
    return 0
  fi
  printf 'schema-audit self-test: FAIL (%d/%d assertions)\n' "$badc" "$((okc+badc))"
  return 1
}

schema_scan() {
  awk '
    function colcheck(line,   n, w, name, type, utype, lowline) {
      gsub(/^[[:space:]]+/, "", line)
      gsub(/,?[[:space:]]*$/, "", line)
      if (line == "") return
      lowline = tolower(line)
      if (lowline ~ /^(primary|foreign|unique|key|constraint|check|index|exclude|like|fulltext|spatial)([[:space:]]|\()/) return
      n = split(line, w, /[[:space:]]+/)
      name = w[1]; type = w[2]
      if (type == "") return
      gsub(/["`]/, "", name)
      utype = toupper(type)
      gsub(/\(.*/, "", utype)
      if (utype ~ /^TIMESTAMP/) {
        printf "%s:%d: column %s %s - TIMESTAMP is 2038-capped on common servers (verify per server version, R7); use the engine 64-bit type or BIGINT epoch\n", FILENAME, FNR, name, type
        f++
      } else if (utype ~ /^(INT|INTEGER|INT4|SMALLINT|MEDIUMINT)$/) {
        if (tolower(name) ~ /time|date|stamp|epoch|expir|created|modified|updated|seen|lease|until/) {
          printf "%s:%d: column %s %s - epoch in an INT column; migrate to BIGINT (E2)\n", FILENAME, FNR, name, type
          f++
        }
      }
    }
    BEGIN { intable = 0; f = 0 }
    {
      low = tolower($0)
      if (!intable) {
        if (low ~ /^[[:space:]]*create[[:space:]]+(temporary[[:space:]]+)?table/) {
          intable = 1
          idx = index($0, "(")
          if (idx > 0) colcheck(substr($0, idx + 1))
        }
        next
      }
      if ($0 ~ /^[[:space:]]*\)/) { intable = 0; next }
      colcheck($0)
    }
    END { exit (f > 0) ? 2 : 0 }
  ' "$@"
  local rc=$?
  if [ "$rc" -eq 2 ]; then
    printf 'schema-audit: FAIL - findings above (E2); migrate or schedule each\n'
  elif [ "$rc" -eq 0 ]; then
    printf 'schema-audit: PASS - no TIMESTAMP/INT-epoch findings (E2)\n'
  fi
  return "$rc"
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
  if [ "$f" != "-" ] && [ ! -r "$f" ]; then
    printf 'schema-audit: cannot read %s\n' "$f" >&2
    exit 3
  fi
done
schema_scan "$@"
exit $?
