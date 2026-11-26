<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# HOT — storage migration (stage 5)

Normative addendum to `docs/03-compat-layer.md` and `docs/08-extensions.md`,
decided for rollout stage 5 (`docs/05-rollout.md`); implements patch class
E of `docs/02-patch-plan.md` (E1–E4). Every MUST of `docs/03` (R1–R6) and
`docs/08` (X1–X12) remains in force. Per the Q9 rule, this document lands
before any implementation; its worked examples are normative and MUST be
verified byte-exact by tests when the code lands (the R12/R16 lesson).

## Purpose

Stage 5 moves stored data off bare 32-bit epochs onto the versioned HOT
formats landed in stages 3–4, and audits the storage surfaces that
surround the data. The governing goal is G4 (`docs/00`): **no step can
lose or mis-order data**. Every migration is therefore verify-then-commit,
backed up, restorable, and idempotent — and every refusal is loud
(`docs/03` R6: never a guess).

| ID | surface | deliverable |
|----|---------|-------------|
| E3 | state files storing epoch seconds → HOT words | `tools/hotmigrate` (this doc, rules M1–M10) |
| E1 | filesystem matrix (`docs/01` item 7) | `scripts/fs-audit.sh` |
| E2 | schema audit (`docs/01` item 10) | `scripts/schema-audit.sh` |
| E4 | archive/backup format audit | `scripts/archive-audit.sh` |

## The migration tool — `hotmigrate` (E3)

Converts one legacy state file at PATH into a storage v2 words file
(`docs/08`, width 8), in place. Usage:

```
hotmigrate --in-format bin32 [--era N | --lower SEC --upper SEC] [--be] PATH
hotmigrate --in-format u32   --era N                        [--be] PATH
hotmigrate --in-format text                                 [--be] PATH
hotmigrate --in-format text32 [--era N | --lower SEC --upper SEC] [--be] PATH
hotmigrate --restore PATH
hotmigrate --verify-only PATH
```

### Input formats

| format | file content | era flags | library path |
|--------|--------------|-----------|--------------|
| `bin32` | raw LE two's-complement `int32` epochs; size MUST be a multiple of 4 | `--era N` or `--lower SEC --upper SEC` | `hot_from_32` / `hot_from_32_bounded` (via `hot_store_legacy32`) |
| `u32` | raw LE unsigned `uint32` epochs (2106-class sources, Q6); size MUST be a multiple of 4 | `--era N` (required — the unsigned 2^32 multiplier) | `hot_from_u32` (R5/R8 re-encoding) |
| `text` | one decimal integer per line, true seconds | none | `hot_from_64` |
| `text32` | one decimal integer per line, a legacy program's own `%d` rendering of its `int32` | as `bin32` | as `bin32` |

`text`/`text32` line syntax: optional surrounding whitespace, one decimal
integer; blank lines and lines whose first non-whitespace character is
`#` are comments and are skipped. Anything else — or a value that
contradicts the declared format (out of `int64` range for `text`; out of
`int32` range for `text32`) — is a refusal, never a skip.

`text` values MUST lie in [0, 2^63): negative seconds are pre-1970,
unrepresentable in 8-byte untagged words (R1) — such data belongs in
deep-past records (`docs/08` X6/X7), which are outside this tool's
8-byte scope.

### Era resolution (R4 applied)

- `--era N`: N MUST be in [0, `HOT_ERA_MAX`]; every entry converts at
  that era.
- `--lower/--upper`: **inclusive** true-seconds bounds, matching
  `hot_from_32_bounded` exactly. Every entry is resolved independently
  ("mtime cannot be in the future", "log records are ordered" —
  `docs/03` era context). Bounds that select zero or more than one era
  for **any** entry refuse the whole run with `-HOT_EAMBIGUOUS`.
- There is no default era and no inference. The declared format and era
  context are operator statements; the tool executes them exactly.

### Rules M1–M10 (normative)

- **M1 (declared provenance)**: the tool never infers format, signedness,
  or era. It converts per `docs/03`/`docs/08` exactly, or refuses.
- **M2 (all-or-nothing)**: the entire input is read, validated, and
  era-resolved in memory before any byte of PATH is modified; any
  refusal leaves PATH untouched.
- **M3 (verify-then-commit)**: the encoded output is decoded back and
  compared entry-for-entry against the in-memory words before commit.
  Any mismatch is a refusal; a file that fails its own round-trip is
  never put in place.
- **M4 (backup by rename)**: commit is `rename(PATH → PATH.hotbak)` then
  `rename(PATH.hot-new → PATH)`. The backup is the pristine original,
  byte-exact by construction — a rename, not a copy.
- **M5 (no backup clobber)**: if `PATH.hotbak` already exists, refuse
  before touching anything.
- **M6 (restore)**: `--restore` renames `PATH.hotbak → PATH`. If PATH is
  present it MUST first validate as HOT storage v1/v2 (never destroy
  unknown data); if PATH is absent this is the crash-recovery case and
  restore proceeds. The migrated copy is discarded — it is regenerable
  (M9). A leftover `PATH.hot-new` is reported, not deleted (evidence).
- **M7 (already-HOT)**: if PATH begins with the `HOTS` magic, the tool
  never migrates it, regardless of `--in-format`. A fully valid storage
  v1/v2 file is a no-op success ("already HOT storage"); magic present
  but validation failing is a hard refusal (possible corrupt HOT file —
  operator must inspect). A legacy file whose first four bytes happen to
  spell `HOTS` lands here too; that is the loud path by design (see
  Limitations).
- **M8 (loud text)**: per the line syntax above; no line is ever
  silently skipped or reinterpreted.
- **M9 (determinism)**: output bytes are a pure function of (input
  bytes, flags). No wall-clock, host, or ordering data is embedded.
  Re-migrating the same backup produces a byte-identical file.
- **M10 (recoverability)**: a crash at any point leaves PATH,
  PATH.hotbak, and PATH.hot-new in a state that `--restore` or a re-run
  resolves without data loss; partial output never appears at PATH
  (atomic renames only).

### Output

Storage v2, width 8 (`docs/08`): LE records by default; `--be` opts into
big-endian records (flags bit 3, X9) — entry count stays LE in every
mode. The file replaces PATH in place; an empty input migrates to a
valid zero-entry header.

### Exit codes

| code | meaning |
|------|---------|
| 0 | migrated; or no-op (`--verify-only` pass, already-HOT); or restored |
| 1 | usage error |
| 2 | loud refusal — PATH untouched (ambiguity, range, malformed, format contradiction, M5/M7 refusals) |
| 3 | I/O or system error |

### Worked example (normative, byte-exact)

Input `leases.dat`, `bin32`, three stamps — the last three worked
examples of `docs/03`:

```
7FFFFFFF  80000000  00000000     (LE bytes: FF FF FF 7F 00 00 00 80 00 00 00 00)
```

Command: `hotmigrate --in-format bin32 --lower 0 --upper 4294967295 leases.dat`

Per-stamp era selection (inclusive bounds, exactly one era each):

| stamp (int32) | era 0 instant | era 1 instant | selected |
|---------------|---------------|---------------|----------|
| 0x7FFFFFFF | 2147483647 ✓ | 6442450943 ✗ | era 0 |
| −2^31 | −2147483648 ✗ | 2147483648 ✓ | era 1 |
| 0 | 0 ✓ | 4294967296 ✗ | era 0 |

Output `leases.dat` (36 bytes), storage v2 words LE — byte-exact:

```
48 4F 54 53 02 01 00 08 03 00 00 00      HOTS, v2, flags=WORDS, sec, width 8, count 3 (LE)
FF FF FF 7F 00 00 00 80                  word 0x800000007FFFFFFF (2038-01-19T03:14:07Z)
00 00 00 80 01 00 00 80                  word 0x8000000180000000 (2038-01-19T03:14:08Z)
00 00 00 00 00 00 00 80                  word 0x8000000000000000 (1970-01-01T00:00:00Z)
```

With `--be`: flags byte `09`, the three words big-endian, count still LE.

Ambiguity example (normative): the same input with
`--lower 0 --upper 4294967296` (upper inclusive at exactly 2^32) makes
stamp 0 resolvable at both era 0 (t = 0) and era 1 (t = 2^32) — two eras
— so the run refuses `-HOT_EAMBIGUOUS`, exits 2, and PATH is untouched.
The inclusive-bounds subtlety is deliberate (`hot_from_32_bounded`,
`src/hot.c`): callers bound with the *last representable instant*, not
the first unrepresentable one.

## Audit scripts (E1, E2, E4)

All three share the host-audit convention (`docs/01`): WARN does not fail
the audit, FAIL does; exit 0 = no FAIL findings; 1 = usage; 2 = ≥1 FAIL;
3 = I/O. Each provides `--self-test`, which runs it against committed
fixtures and verifies the classification (test T16).

### `scripts/fs-audit.sh` (E1)

Reads `/proc/mounts` (fallback: `mount` output) and classifies every
mount per the `docs/01` table:

| type | class | action |
|------|-------|--------|
| ext4, xfs, btrfs, f2fs, tmpfs, zfs | OK | — |
| proc, sysfs, devpts, cgroup2, and other pseudo/virtual types | OK | no on-disk timestamps |
| ext2, ext3 | **FAIL** | 2038 — migrate hot paths off this filesystem |
| vfat, msdos | WARN | 2107 — migrate or contain |
| squashfs | WARN | 2106 — verify embedded images |
| nfs\*, cifs | WARN | server-dependent — audit the server |
| overlay | WARN | passthrough — audit the underlying fs |
| anything else | WARN | not in the `docs/01` table — verify before hot-path use |

One line per mount (`<mountpoint> <type> <class> [<action>]`), then a
summary. This refines `scripts/host-audit.sh` item 7 (which reports
mounted types in bulk) into per-mount actions; both stay in the audit
family and MUST not drift apart — the classification table here is the
`docs/01` table.

### `scripts/schema-audit.sh` (E2)

Arguments: SQL schema dump files (or `-` for stdin). Scans
`CREATE TABLE` blocks for:

- any `TIMESTAMP[(p)]` column (with or without time zone) — E2 finding:
  2038-capped on common servers (verify per server version, R7);
  remediation: the engine's 64-bit type or BIGINT epoch.
- any `INT`/`INTEGER`/`INT4`/`SMALLINT`/`MEDIUMINT` (optionally
  `UNSIGNED`) column whose name suggests an epoch — case-insensitive
  match on `time`, `date`, `stamp`, `epoch`, `expir`, `created`,
  `modified`, `updated`, `seen`, `lease`, `until` — finding: epoch in an
  INT column; remediation: BIGINT.

Findings print as `<file>:<line>: column <name> <type> — <remediation>`
and FAIL the audit (the pass criterion "migrated or scheduled" is the
operator's; the script reports the unmigrated set). `BIGINT`/`INT8`
epoch columns pass. Vendor behavior claims carry the R7 verify note.

### `scripts/archive-audit.sh` (E4)

Arguments: archive files. Identifies the format by magic bytes /
structure probes and classifies:

| signature | format | class | action |
|-----------|--------|-------|--------|
| `ustar` magic (offset 257) + a `x`/`g` typeflag entry | POSIX pax tar | OK | pax headers carry 64-bit times |
| `ustar` magic, no pax entry | ustar / GNU tar | WARN | verify producer emits pax or base-256 time fields |
| `070701`/`070702`/`070707` | cpio (newc/odc) | WARN | 32-bit time fields — audit producers/consumers |
| `!<arch>` | ar | WARN | audit time-field width per member format |
| `PK\x03\x04` | zip | WARN | MS-DOS fields + extensions — verify writer settings |
| `1f 8b` / `fd 37 7a 58 5a 00` | gzip / xz container | WARN | audit the inner archive |
| none of the above | unknown/custom | WARN | custom formats usually are not fine — manual audit (E4) |

E4 finds nothing machine-certain, so this script emits no FAIL class;
its output is the audit checklist. It classifies only — it never
extracts.

## Tests

`docs/04-validation.md` gains:

- **T15** (migration): `tools/hotmigrate` + `tests/test_migrate.c` —
  format × era-mode × byte-order round-trips; the worked example above
  byte-exact; all-or-nothing refusal (mid-file ambiguity → exit 2, PATH
  untouched); the ambiguity example; restore byte-identity; already-HOT
  no-op; magic-but-invalid refusal; the M5 clobber guard; determinism
  (re-migration byte-identical).
- **T16** (audit self-tests): `--self-test` of all three scripts against
  fixtures — expected classification for every case, planted findings
  detected, clean fixtures pass.

## Implementation order (stage 5)

1. `tools/hotmigrate.c` — `bin32` input, era/bounds resolution, backup,
   atomic verify-then-commit, `--restore`/`--verify-only` (M1–M10).
2. `u32`, `text`, `text32` input modes.
3. `tests/test_migrate.c` (T15) — worked example byte-exact first.
4. `scripts/fs-audit.sh`, `scripts/schema-audit.sh`,
   `scripts/archive-audit.sh` + fixtures (T16).
5. CI wiring (`scripts/ci.sh` runs T15 + script self-tests); README and
   docs landing.

## Limitations

- Bare-epoch text only. Structured formats (e.g. dhcpd lease files) need
  an application parser that emits `bin32`/`text` or calls `libhotcompat`
  directly; the tool is the width/version remediation, not a format
  converter.
- A legacy file whose first four bytes spell `HOTS` is refused (M7) and
  needs operator intervention — rebuilding or reordering the state file
  is application work. Loud beats clever.
- One backup generation per file (`PATH.hotbak`); whole-file in memory
  (no streaming); no recursion — drivers invoke per file.
- `hotmigrate` writes 8-byte words only. Subsecond/deep-past data
  (`docs/08` 12/16-byte records) enters storage through the library
  APIs, not this tool.
