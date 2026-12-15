# ByteWheel / HOT (Handover Of Time) — Project Overview

## What this project is

HOT is a Y2038 remediation program for modern Unix-like systems. Its goal is to make
64-bit Unix time work end-to-end, while keeping 32-bit-epoch data usable and
unambiguous across the 2038 wrap.

The project is built around one rule:

> Silent misinterpretation of time is the one forbidden failure mode. Anything
> that cannot represent or understand a time value must fail loudly, never guess.

This matters for two related rollover/compliance boundaries:

- **2038-01-19T03:14:07Z (Y2038):** signed 32-bit Unix `time_t` overflows.
- **2036-02-07T06:28:16Z (NTP era rollover):** NTP era-0 timestamps wrap at the
  protocol level (a real 2036 compliance/interop hazard for time sync).

HOT focuses primarily on the Y2038 data/ABI/protocol/storage problem, and it
includes the NTP-era handling needed so time synchronization does not silently
lock onto the wrong era.

## The core idea: the HOT time word + compat bit

Every value that crosses a HOT boundary is a 64-bit **HOT time word**
(`uint64_t`). The top bit is the **HOT compat bit**:

| Bit 63 | Meaning |
|---|---|
| `1` (ON) | The word holds **32-bit time in compatibility mode** (era-encoded legacy epoch). |
| `0` (OFF) | The word holds **true 64-bit Unix time**. |

Why this works:

- Before the 2038 wrap, 32-bit and 64-bit readings of the same instant agree.
- At/after the wrap, any value derived from a 32-bit clock is tagged with the
  compat bit ON.
- Tagged (legacy/ambiguous-origin) values can never be confused with true
  64-bit time values.
- Conversion/decoding is explicit. Unknown/ambiguous eras are not guessed; they
  produce loud errors (`-HOT_EAMBIGUOUS` / refusal paths, depending on surface).

Normative behavior is specified in `docs/03-compat-layer.md`.

### Raw time word examples (compat bit on/off)

Bit layout (64-bit word, shown as raw hex digits):

- **compat bit OFF** (`0...`): plain 64-bit Unix seconds.
- **compat bit ON** (`8...` / bit 63 set): `1 | era(31 bits) | legacy32(32 bits)`.
  The low 32 bits carry the legacy 32-bit reading; `era` disambiguates it.

| Instant (UTC) | Meaning | Raw 64-bit HOT word (hex digits) | Compat bit |
|---|---|---:|:---:|
| 2038-01-19T03:14:07Z (2147483647) | last signed-32 second | `0x000000007fffffff` | OFF |
| 2038-01-19T03:14:07Z (2147483647) | same instant, compat-tagged era 0 | `0x800000007fffffff` | ON |
| 2038-01-19T03:14:08Z (2147483648) | Y2038 boundary | `0x0000000080000000` | OFF |
| 2038-01-19T03:14:08Z (2147483648) | same instant, compat-tagged era 1 | `0x8000000180000000` | ON |
| 2038-01-19T03:14:13Z (2147483653) | 5 s past boundary | `0x0000000080000005` | OFF |
| 2038-01-19T03:14:13Z (2147483653) | legacy 32-bit reading, compat-tagged era 1 | `0x8000000180000005` | ON |
| 2036-02-07T06:28:16Z (2085978496) | NTP era rollover | `0x000000007c558180` | OFF |
| 2036-02-07T06:28:16Z (2085978496) | same instant, compat-tagged era 0 | `0x800000007c558180` | ON |

Reading the post-2038 compat example (`0x8000000180000005`): bit 63 is ON, era is
`1`, low 32 bits are `0x80000005` (which is `-2147483643` if misread as signed
32-bit). HOT decodes it as `era*2^32 + legacy32_signed = 4294967296 + (-2147483643)
= 2147483653` — the true Unix second. A raw wrapped 32-bit reading without the
declared era is ambiguous and is refused (`HOT_EAMBIGUOUS`), not guessed.

## What the repository contains

The repo is both specification and implementation:

- **Normative docs (`docs/`)**: scope, host audit, patch plan, compat-layer
  spec, validation, rollout, extensions, storage migration, kernel ABI, artifact
  manifest, time-integrity anomalies, and the translating-proxy spec.
- **Core library (`libhotcompat`)**: `include/hot/time.h`, `src/hot.c` — the
  HOT word encode/decode/era/policy primitives.
- **Wire codecs**: `include/hot/wire.h`, `src/hotwire.c` — versioned wire
  framing/negotiation (v1/v2/v3, HELLO/CAPS) so legacy peers fail loudly and
  capable peers negotiate features.
- **Storage codecs**: `include/hot/store.h`, `src/hotstore.c` — versioned
  on-disk record/header handling, including legacy32 readers.
- **Extensions**: `include/hot/ext.h`, `src/hotext.c` — subsecond (ns/as)
  records, deep-past representation, and byte-order opt-in (per `docs/08`).
- **Migration tool**: `tools/hotmigrate.c` — migrates legacy state files
  (`bin32`/`u32`/`text`/`text32`) to storage v2 HOT words with
  verify-then-commit, backup-by-rename, and `--restore` (per `docs/09`).
- **Audit scripts**: `scripts/fs-audit.sh`, `scripts/schema-audit.sh`,
  `scripts/archive-audit.sh`, `scripts/host-audit.sh` — inventory/risk
  classification for filesystems, schemas, archives, and host readiness.
- **Kernel piece (stage 6)**: `include/hot/kmod.h` (dual-mode ABI header),
  `kmod/hot_time_core.c` (pure core), `kmod/hot_time.c` (misc-device wrapper),
  `scripts/kmod-gate.sh` (per `docs/10`).
- **Artifact manifest (stage 6)**: `tools/hotmanifest.c` — inventories/classifies
  ELF artifacts and shebang scripts (width/kind/libc/timeabi/class) with
  `--strict` sign-off (per `docs/11`).
- **Translating proxy (stage 6, F4, in progress)**: `include/hot/proxy.h`,
  `tools/hotproxy_core.c`, `tools/hotproxy.c`, `tests/test_proxy.c` — a
  containment boundary for unpatchable 32-bit-time peers (per `docs/13`).

## How to build and use it

All commands below are run from the repository root.

### Prerequisites

- A C toolchain (`cc`/`clang`/`gcc`) and `make`.
- For the full default check: ASan/UBSan-capable compiler (used by fuzz/golden
  test runs) and standard POSIX tooling.
- For the kernel module build (`make kmod`): matching kernel headers for the
  running kernel (`/lib/modules/$(uname -r)/build`). If headers are missing,
  the kmod build is SKIP-safe.
- Optional CI extras: `clang-tidy`, an i686/multilib toolchain for the 32-bit
  leg.

### Build the library

```sh
make
```

This builds `libhotcompat.a` (and module objects) with the project's A1 flags
(`_FILE_OFFSET_BITS=64 -D_TIME_BITS=64 -U_FILE_OFFSET_BITS -U_TIME_BITS`
handling as defined by the Makefile) so 64-bit time interfaces are used.

### Run the gates

```sh
make gate
```

Runs:
- `scripts/cast-gate.sh` (A3) — refuses narrowing casts of time values.
- `scripts/kmod-gate.sh` (K1/K2) — enforces kernel-module ABI/source rules.

### Run the test suite

```sh
make check
```

Runs the full local gate: cast/kmod gates, core/wire/storage/ext/migrate/kmod
ABI/manifest/proxy test suites, spec evidence, golden byte fixtures, and both
fuzz harnesses (ASan/UBSan). The README documents the current suite coverage
(core, wire, storage, extension, migration, kmod ABI, manifest, plus fuzz/golden).

### Run the broader CI-style matrix

```sh
./scripts/ci.sh
```

Adds the i686 (`-m32 -D_TIME_BITS=64`) leg (including i686-built
`hotmigrate`/`hotmanifest` exercised by their tests), `_HOT_TIME_BITS` rungs
0/1/2 with X11 gating checks, E1/E2/E4 audit self-tests, and clang-tidy (when
available).

### Build the kernel module (when headers are present)

```sh
make kmod
```

Builds the `hot_time` module under `kmod/`. This is intentionally SKIP-safe when
kernel headers are not installed.

### Audit a host

```sh
./scripts/host-audit.sh
```

Probes host capability/readiness for 64-bit time (ABI width, filesystem
timestamp limits, NTP status, etc.). Exit `0` means no blocking findings for
64-bit time readiness on that host.

### Use the migration tool (`hotmigrate`)

`hotmigrate` converts legacy state files to storage-v2 HOT words. It is
designed to be safe by default (verify-then-commit, backup-by-rename).

Examples (see `tools/hotmigrate.c` / `docs/09-storage-migration.md` for the
normative contract):

```sh
# Convert a legacy 32-bit binary epoch file (era declared explicitly)
./tools/hotmigrate --format bin32 --era 0 --output /tmp/out.hot /path/to/legacy.bin

# Bounded era resolution (never guessed; refuses on ambiguity)
./tools/hotmigrate --format u32 --lower 0 --upper 2147483647 --output /tmp/out.hot /path/to/legacy.u32

# Restore a backup
./tools/hotmigrate --restore /path/to/file
```

Key safety properties (M1–M10 in `docs/09`): declared era resolution (no
guessing), all-or-nothing writes (original untouched on refusal), backup +
restore path, and deterministic output.

### Use the artifact manifest (`hotmanifest`)

`hotmanifest` inventories a tree and classifies ELF binaries/scripts for
32/64-bit time readiness (A4/C1 sign-off aid):

```sh
# Inventory/classify a tree
./tools/hotmanifest /path/to/tree

# Strict sign-off mode (non-zero exit when rebuild/unknown items remain)
./tools/hotmanifest --strict /path/to/tree
```

It reports width/kind/libc/timeabi/class and exits with sign-off-relevant
status per `docs/11` (unknowns are never reported as clean).

### Use the translating proxy (`hotproxy`, F4)

`hotproxy` is a containment boundary for an unpatchable 32-bit-time peer. It
translates legacy 32-bit epoch values to tagged HOT words on the HOT side, and
translates HOT words back to 32-bit only under an explicit operator policy.
It never “corrects” time and never guesses an era.

```sh
# Example shape (see docs/13-translating-proxy.md for the normative contract)
./tools/hotproxy --listen 127.0.0.1:9000 --peer 127.0.0.1:9001 \
  --era 0 --out-policy error
```

Era resolution is declared (`--era N`, or bounded `--lower/--upper`, or an
anchored `--window`); ambiguity/out-of-bounds is a loud refusal. Output policies
are explicit (`error` = refuse, `saturate` = clamp+log, `wrap` = truncate+log;
`wrap` is only for knowingly-contained cases).

## How HOT bridges Y2036 / Y2038 compliance gaps

HOT is not just “compile with 64-bit time_t.” It closes the gaps that remain
after a rebuild by making time representation, conversion, storage, and
interop explicit and auditable.

### 1) Y2038 value ambiguity (the core gap)

- **Gap:** a raw 32-bit epoch is ambiguous across 2038 (and cannot represent
  post-2038 instants safely). Mixed 32/64 systems can silently mis-order or
  misinterpret timestamps.
- **Bridge:** the HOT compat bit tags 32-bit-derived values; true 64-bit values
  are distinct. Decoders classify values exactly; reserved/contradictory forms
  are rejected; ambiguous era resolution fails loudly (`-HOT_EAMBIGUOUS`).

### 2) Build/ABI drift (32-bit time leaks back in)

- **Gap:** 64-bit hosts can still produce or link 32-bit-time artifacts via
  flags, old ABIs, or latent casts.
- **Bridge:** A1 build flags (`_TIME_BITS=64` path), A3 cast gate (no narrowing
  time casts), A4/C1 artifact inventory (`hotmanifest --strict`) to find/rebuild
  32-bit-time binaries, and CI matrix legs (including i686).

### 3) NTP era rollover / Y2036 sync risk

- **Gap:** NTP era 0 wraps at 2036-02-07T06:28:16Z; a wrong era assumption or a
  dead RTC can make a system lock to the wrong time silently.
- **Bridge:** era is treated as explicit state (not guessed). The compat layer
  models eras; rollout/validation include NTP-era rollover handling (T9) and
  “persisted hint + refusal on ambiguity” rather than silent mis-lock. Host
  audit surfaces NTP/RTC readiness.

### 4) On-disk and wire format incompatibility

- **Gap:** legacy storage/protocols embed 32-bit timestamps or implicit widths;
  naive widening breaks readers or creates silent truncation.
- **Bridge:** versioned wire/storage formats with negotiation and loud refusal
  on mismatch (wire v1/v2/v3 + HELLO/CAPS; storage v1/v2 headers). Legacy32
  readers convert with declared era rules; v1-only/unknown peers are refused,
  not misread.

### 5) Data migration risk

- **Gap:** rewriting timestamps in place can corrupt state or silently pick the
  wrong era.
- **Bridge:** `hotmigrate` enforces declared era/bounds, verify-then-commit,
  backup-by-rename, and restore; audit scripts classify filesystem/schema/archive
  constraints before/around migration.

### 6) Irreducible legacy peers/appliances

- **Gap:** some 32-bit-time systems cannot be patched but must interoperate.
- **Bridge:** the F4 translating proxy (docs/13) contains them behind an
  explicit, audited boundary: it translates representations, never guesses era,
  never silently truncates (policy is explicit), and emits deterministic audit
  lines. This limits blast radius instead of pretending the peer is compliant.

### 7) Kernel/userspace ABI surface

- **Gap:** kernel-facing time ABI drift or unsafe userspace exposure can
  reintroduce truncation.
- **Bridge:** the stage-6 `hot_time` module/core uses a width-stable ABI header
  and pure-core semantics (K1–K7), with kmod gates and a T17 ABI rig (including
  32-bit userspace leg) to keep behavior explicit.

## Stage 7 GameDay drill (`make gameday`)

`make gameday` is the stage-7 / T1 2038 GameDay harness (docs/04, docs/05). It
runs `scripts/gameday.sh`, which:

1. **Builds the wrap harness** (`tests/gameday_wrap.c`, linked against
   `libhotcompat`).
2. **Runs an exact in-process wrap step-through (T1 core)** at the Unix seconds
   around the Y2038 signed-32-bit boundary:
   - `2147483646` = 2038-01-19T03:14:06Z
   - `2147483647` = 2038-01-19T03:14:07Z
   - `2147483648` = 03:14:08Z (first second past signed 32-bit range)
   - `2147483649` = 03:14:09Z

   For pre-wrap times it verifies 64-bit and 32-bit views agree and
   `hot_to_32(ERROR)` succeeds. For post-wrap times it verifies `hot_to_32`
   refuses/saturates/wraps as specified and that a wrapped 32-bit legacy
   reading is recovered to the true time via a tagged HOT era word.
3. **Runs the full integration gate** (`make check`) to confirm the whole suite
   is still green.
4. **Optional libfaketime step-through** (if `faketime` is installed): runs the
   same harness under a clock set to the wrap instants.
5. **Optional full-dress QEMU RTC boot** (if `qemu-system-x86_64` + a kernel are
   available): builds a static harness as `/init` in a tiny initramfs, boots
   QEMU with `-rtc base=2038-01-19T03:14:08Z`, and checks the harness prints
   `GAMEDAY PASS` inside the VM. This proves real system-clock observation
   across the wrap, not only simulated arguments.

The script is SKIP-safe for missing optional tools and reports `ok/fail/skip`.

**Why run it quarterly:** the 2038 boundary is a known, date-specific failure
mode; the only reliable proof is to exercise that exact boundary. Regressions
can be reintroduced by ordinary changes (code, compiler/libc/toolchain updates,
kernel/RTC/NTP behavior, config, dependency rebuilds, or new 32-bit artifacts).
A quarterly drill catches drift early and validates both correctness (no
truncation/mis-ordering/silent misinterpretation; HOT compat tagging/era
recovery behaves as specified) and operational readiness (the drill can be run,
signals read, and compat/ambiguity treated as incidents). `docs/05` schedules it
as “Quarterly 2038 GameDay (T1, T5 full-dress) until GA”; after GA it remains a
representative-system/on-change evidence check.

## Stage 8 monitoring (`make monitor`)

`make monitor` runs `scripts/monitor-check.sh` (docs/14, G3). It is a read-only
local probe: host-audit (`scripts/host-audit.sh`), clock/width signals, and a
libhotcompat probe reporting `hot_compat_active()` / `time_t` width. G3 treats
compat activation post-wrap, `-HOT_EAMBIGUOUS`, tagged words from post-GA
writers, X3/X4 rejects, or era/clock disagreement as incident signals (never
normalized by guessing/clamping).

## Current status (important)

- Stages 0–6 are implemented in-repo (libhotcompat, wire/storage/ext, hotmigrate,
  kmod, hotmanifest, hotproxy) with gates/tests green.
- Stage 7 GameDay harness is implemented and was verified passing on this host
  (including a QEMU RTC boot at the 2038 wrap).
- Stage 8/9 runbooks are documented (`docs/14-ga-monitoring.md`,
  `docs/15-post-ga-retirement.md`) with a local monitor check script.
- A5 matrix coverage: x86_64+i686 Linux native, aarch64 OpenBSD (`dada`) real
  hardware, armv7 qemu-user.

## Where to read next

- `README.md` — quick start and layout.
- `docs/00-scope.md` — problem statement and key dates (2036/2038/2106).
- `docs/03-compat-layer.md` — the HOT word/compat-bit contract.
- `docs/05-rollout.md` — staged rollout and risk register.
- `docs/09-storage-migration.md` — migration contract.
- `docs/10-kernel-time.md` / `docs/11-artifact-manifest.md` / `docs/13-translating-proxy.md` — stage-6 components.

## Support

* [buymeacoffee.com/burningserenity](https://buymeacoffee.com/burningserenity)
