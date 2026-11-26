<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# HOT — artifact manifest (stage 6, A4/C1)

Normative addendum to `docs/00-scope.md` and `docs/02-patch-plan.md`,
decided for rollout stage 6 (`docs/05-rollout.md`); implements the
inventory half of A4 (static-binary rebuild) and C1 (shared-artifact
rebuild), plus C2's runtime inventory, as `tools/hotmanifest`. Every
MUST of `docs/03` (R1–R6) remains in force. Per the Q9 rule, this
document lands before any implementation; its worked examples are
normative and MUST be verified byte-exact by tests when the code lands
(the R12/R16 lesson, applied to an inventory). Stage 6's siblings —
the kernel piece (`docs/10`, landed) and the F4 translating proxy
(own spec when its turn comes) — are not dependencies: the manifest
tells A4/C1 *what* to rebuild and tells G3 *whether* the rebuild ever
finished.

## Purpose

A4 and C1 are per-artifact rebuilds (`docs/05`: reversibility "per
artifact"); a rebuild program needs a work list, and a completion
claim needs a check. `docs/01` item 6's pass criterion — 32-bit
artifacts "none, or inventoried for stage 6" — becomes
machine-checkable: one run of `hotmanifest` over a host's or image's
executable surfaces, filed under the inventory entry, is the artifact
manifest (V-C1). Four jobs:

1. **Inventory** — enumerate every time-relevant artifact under the
   walked paths: ELF executables, ELF shared objects, shebang scripts.
2. **Classification** — per artifact: width, linkage kind, libc
   family, time-ABI generation, remediation class (rules N1–N10).
3. **Remediation routing** — the REBUILD class *is* the A4/C1 work
   list, exactly as `docs/09`'s audit findings were the E-class work
   list; UNKNOWN routes to A4-or-contain (F4) by operator decision.
4. **Completion check** — `--strict` exits nonzero while any REBUILD
   or UNKNOWN artifact remains: the stage-6 sign-off, the image-build
   CI gate, and the post-GA incident posture (G3). The `docs/10` K4
   line `compat=1` on a host whose filed manifest passes strict is a
   contradiction worth paging on: something executed that the walk did
   not find.

The manifest is an **observer** of artifacts, not a fixer: it reads
bytes and reports (K7's posture, applied to files). Rebuilding is
fleet work; containment is F4.

## What the manifest can and cannot see (the honesty split)

The manifest classifies an artifact's **ABI surface** — the symbol
boundary between artifact and libc — never its semantics. This is the
same honesty as the grep gates (A3, V-B1/B2): the gate is the review
hook, not the proof. Three consequences, stated once and binding:

- **Width-class, not bug-class** (N3): a 64-bit artifact is clean *by
  width* — Linux `time_t` is 64-bit there. Internal truncation in
  64-bit code is A3/D-class source work, out of scope here, exactly as
  `docs/10` K4's `width` is the arch view, not a correctness claim.
- **Import blind spots** (N1): a 32-bit artifact reading the clock via
  raw `syscall(2)`, or via a `dlopen`'d plugin outside the walked
  tree, shows no time imports. The manifest reports what the surface
  says; absence of evidence is a reported class, never a guarantee.
- **Platform split** (N7): whether the libc itself is new enough
  (glibc ≥ 2.34 / musl ≥ 1.2) is host-audit item 3 (`docs/01`), not a
  property of any single artifact. Both must pass: a rebuilt binary on
  an old libc gets old semantics, and an old binary on a new libc
  keeps old semantics (C1: "documented and contained, not silently
  mixed").

## Classification model

Per artifact, byte probes only — nothing is executed, loaded, or
mounted:

| probe | source | discriminates |
|-------|--------|--------------|
| ELF ident (`EI_CLASS`, `EI_DATA`) + `e_type` | ELF header | width 32/64, endianness (parser handles both), exec/shared/object/core |
| `PT_INTERP` | program headers | dynamic executable vs self-contained |
| `DT_NEEDED` | dynamic entries | libc family; shared vs self-contained |
| undefined `.dynsym` symbols | dynamic symbol table | legacy vs time64 ABI generation (tables below) |
| `.symtab` | section headers | self-contained artifacts only (N4; absent when stripped) |

Kinds (normative; the `PT_INTERP`/`DT_NEEDED` partition is exact):

| kind | marks | meaning |
|------|-------|---------|
| `dyn` | `PT_INTERP` present | dynamic executable (PIE included) — imports are the ABI truth |
| `shared` | no `PT_INTERP`, ≥1 `DT_NEEDED` | shared object — imports are the ABI truth (C1 "shared artifacts") |
| `static` | no `PT_INTERP`, no `DT_NEEDED` | self-contained executable (plain static or static-PIE) or dependency-free object — interior unexaminable (N4) |
| `script` | first two bytes `#!` | classified by interpreter (N6) |
| `rel` / `core` | `ET_REL` / `ET_CORE` | not a userspace runtime artifact |
| `unknown` | ELF magic but unparseable | loud unknown (N1) |

The `static` kind's plain/static-PIE collapse is deliberate and
verified: a 32-bit static-PIE calling `time()` is `ET_DYN` with no
interpreter, no `DT_NEEDED`, and **zero** time imports (everything
resolved at link time; verified `cc -m32 -static-pie`, glibc 2.44) —
byte-indistinguishable from a dependency-free shared object. Anything
self-contained therefore takes N4's conservative path; the naive "no
imports → clean" read would silently misclassify a time-using
artifact, the one forbidden failure mode. A UPX-packed dynamic binary
verifies into the same bucket (stub has no `PT_INTERP`, no
`DT_NEEDED`, no undefined `.dynsym`) — packing can only ever move an
artifact toward UNKNOWN, never toward OK.

## Indicator tables (normative; glibc 2.44 i686, verified 2026-11-02)

A 32-bit artifact compiled with A1's flag pair
(`_TIME_BITS=64` + `_FILE_OFFSET_BITS=64` — A1 mandates them together)
references the redirect symbols glibc installs for the 64-bit-time
ABI; one compiled without references the legacy names. Every pair
below was verified by compiling the same source both ways and diffing
the undefined symbol tables (R7's discipline applied to an ABI claim).
Matching is on bare `dynstr` names — `readelf`'s `@GLIBC_2.34`
renderings are version-table views, not part of the artifact's names.

| legacy indicator | `_TIME_BITS=64` redirect |
|------------------|--------------------------|
| `time` | `__time64` |
| `ctime` | `__ctime64` |
| `ctime_r` | `__ctime64_r` |
| `gmtime` | `__gmtime64` |
| `gmtime_r` | `__gmtime64_r` |
| `localtime` | `__localtime64` |
| `localtime_r` | `__localtime64_r` |
| `mktime` | `__mktime64` |
| `timelocal` | `__mktime64` (alias folds; no separate redirect) |
| `gettimeofday` | `__gettimeofday64` |
| `settimeofday` | `__settimeofday64` |
| `clock_gettime` | `__clock_gettime64` |
| `clock_getres` | `__clock_getres64` |
| `clock_settime` | `__clock_settime64` |
| `clock_nanosleep` | `__clock_nanosleep_time64` (note the `_time64` suffix) |
| `nanosleep` | `__nanosleep64` |
| `utime` | `__utime64` |
| `utimes` | `__utimes64` |
| `futimes` | `__futimes64` |
| `futimesat` | `__futimesat64` |
| `lutimes` | `__lutimes64` |
| `timer_settime` | `__timer_settime64` |
| `timer_gettime` | `__timer_gettime64` |
| `select` | `__select64` |
| `stat` | `__stat64_time64` (LFS-composed name) |
| `fstat` | `__fstat64_time64` |
| `lstat` | `__lstat64_time64` |
| `fstatat` | `__fstatat64_time64` |
| `timespec_get` | `__timespec_get64` |
| `sem_timedwait` | `__sem_timedwait64` |
| `pthread_mutex_timedlock` | `__pthread_mutex_timedlock64` |
| `pthread_cond_timedwait` | `__pthread_cond_timedwait64` |
| `pthread_timedjoin_np` | `__pthread_timedjoin_np64` |
| `timerfd_settime` | `__timerfd_settime64` |
| `timerfd_gettime` | `__timerfd_gettime64` |

Two verified quirks, normative:

- **`stime` is not redirected** even under `_TIME_BITS=64` (glibc
  2.44; it stays `stime`) and is therefore **excluded** from the
  indicator set: a fully rebuilt artifact importing it would be
  falsely classed REBUILD. General rule: a symbol glibc does not
  redirect must never be an indicator. (`stime` is also a clock
  *setter* — the manifest's surface is the read/format path, K7's
  analog.)
- Naming is not a single pattern: most redirects are `__<name>64`,
  but `clock_nanosleep` takes `_time64` and the stat family composes
  with LFS (`__stat64_time64`). The redirect column is therefore a
  matched set, not a regex.

The table is the **normative minimum** for glibc ≥ 2.34. Other or
older libcs differ (R7: verify per fleet); extensions are append-only
spec changes (the K3 discipline). The redirect column doubles as the
rebuilt-evidence set: any import from it is the `_TIME_BITS=64`
signature.

## Rules N1–N10 (normative)

- **N1 (bytes only; the inventory's forbidden failure)**:
  classification derives from the artifact's bytes alone. Nothing is
  inferred, executed, or looked up externally; whatever the bytes
  cannot show is UNKNOWN, never a guess. The one forbidden failure
  mode of an inventory is classifying an artifact clean when it is
  not. ELF magic present but unparseable is UNKNOWN, not "not an
  artifact"; a non-ELF file without a shebang is not an artifact and
  is only counted (below).
- **N2 (ABI-surface classification; mixed is not rebuilt)**: a 32-bit
  `dyn`/`shared` artifact importing any legacy-indicator symbol is
  REBUILD — including when redirect symbols are also imported (a
  mixed link is a not-yet-rebuilt link; verified: one `-m32` TU plus
  one `_TIME_BITS=64` TU links with both sets). Redirect-only imports
  → OK (C1 complete). No indicator imports and ≥1 undefined `.dynsym`
  entry → OK (no time ABI on the surface). **Zero** undefined
  `.dynsym` entries on a `dyn`/`shared` artifact → UNKNOWN (packed or
  abnormal; a normally linked dynamic artifact always imports its
  startup machinery). Unknown libc family with 32-bit width →
  UNKNOWN.
- **N3 (width is the 64-bit alibi)**: 64-bit artifacts are OK by
  width; the legacy-named symbols they import are the native 64-bit
  ABI and never flag them. The manifest's width is the ELF's
  (`EI_CLASS`), not the host's — a 32-bit artifact on a 64-bit host is
  still `elf32` (the K4 two-views discipline, applied to files).
- **N4 (self-contained is unexaminable)**: kind `static` with 32-bit
  width is always UNKNOWN — A4 rebuild, no runtime remediation.
  Verified grounds: glibc ≥ 2.34's static libc defines **both** the
  legacy and the redirect sets as aliases regardless of how the app
  was compiled (plain and `_TIME_BITS=64` static builds both show
  both sets in `.symtab`; glibc 2.44 i686), so symbol presence
  distinguishes nothing; stripped statics show nothing at all;
  static-PIE shows no imports even while calling `time()`. Sole
  escape: unstripped AND zero symbols from either indicator column
  anywhere in `.symtab` — reachable only for libc-free artifacts
  (verified unreachable for glibc statics: startup and pthread
  machinery reference time symbols even when the application does
  not).
- **N5 (shared objects are C1 artifacts)**: `ET_DYN` without
  `PT_INTERP` but with `DT_NEEDED` is a shared object; N2/N3 apply
  unchanged. A 32-bit legacy-importing `.so` poisons every process
  that loads it — it is a rebuild item exactly like the binaries.
- **N6 (scripts inherit their interpreter)**: a file beginning `#!`
  is classified by its interpreter (this is C2's inventory). The
  interpreter is the path after `#!` (leading blanks skipped, as
  Linux's `binfmt_script` does) up to whitespace, used verbatim
  (execve requires an absolute path; relative → UNKNOWN — never guess
  a CWD); `env NAME` takes exactly one PATH indirection (execvp
  semantics: the first `PATH` component holding a regular executable
  file wins; empty components — the CWD — are skipped); unresolvable
  → UNKNOWN. The interpreter is probed whether or not it lies inside
  the walked tree; for `env NAME` the action's INTERP is the resolved
  interpreter — what execve ultimately runs. The script's line
  mirrors the interpreter's width/libc/timeabi/class, with kind
  `script` and action `via INTERP (C2)`. An interpreter that is
  itself a script (wrapper shims, e.g. pyenv's) is UNKNOWN: the
  model is one shebang hop plus at most one `env` indirection, and
  shim chains re-exec beyond anything the bytes license.
- **N7 (musl is a runtime question)**: 32-bit musl-linked artifacts
  (`DT_NEEDED libc.so` or `ld-musl-*` interpreter) → VERIFY: musl
  ≥ 1.2 made `time_t` 64-bit unconditionally, so cleanliness depends
  on the runtime, which the artifact's bytes do not carry; host-audit
  item 3 owns the version probe (R7: verify per fleet). VERIFY does
  not fail `--strict` — its resolution is the host audit's, not the
  tree's.
- **N8 (determinism; drift is signal)**: output is a pure function of
  the walked tree and the environment: lexicographic path order, no
  timestamps, no host identity, no wall clock. Two runs over the same
  tree are byte-identical, so a manifest diff is a real change —
  exactly what G3 monitoring wants to alert on. Interpreter PATH
  resolution (N6) is part of the environment input.
- **N9 (inventory vs sign-off)**: the default run never fails on
  findings — findings are the product (`docs/01` item 6: "none, or
  inventoried for stage 6"). `--strict` exits 2 while any REBUILD or
  UNKNOWN artifact remains. VERIFY and rel/core do not fail strict
  (N7; not userspace runtime artifacts).
- **N10 (the filed manifest is the evidence)**: stdout is the host's
  artifact manifest, filed under the inventory entry like the
  `docs/01` snapshot; the summary line's per-class counts are the
  dashboard/alert surface (`docs/05` monitoring).

## The tool — `tools/hotmanifest`

```
hotmanifest [--strict] PATH [PATH...]
```

PATHs are files or directories (walked recursively). Regular-file
symlinks resolve to their target's classification and list at the
walked path (a path is what executes — hardlinked/duplicated inodes
list once per path); directory symlinks are not followed (find
semantics; loop-safe); a symlink cycle during resolution is an error
(exit 3). The tool is self-contained C (no libelf), parses both ELF
widths and both endiannesses, and builds under the A1 flags with the
repo's warning set (`Makefile` wiring mirrors `tools/hotmigrate`).

Line grammar — one line per artifact, single-space separated, `?`
marks an undetermined field:

```
<path> <width> <kind> <libc> <timeabi> <class> <action>
```

| field | values |
|-------|--------|
| width | `elf32` `elf64` `?` |
| kind | `dyn` `static` `shared` `script` `rel` `core` `unknown` |
| libc | `glibc` `musl` `-` |
| timeabi | `legacy` `time64` `native` `none` `?` |
| class | `OK` `REBUILD` `VERIFY` `UNKNOWN` `OTHER` |

Actions (fixed strings):

| class | action |
|-------|--------|
| OK / `native` | `native 64-bit time_t` |
| OK / `time64` | `rebuilt (C1)` |
| OK / `none` | `no time ABI on the artifact surface` |
| REBUILD | `rebuild with _TIME_BITS=64 (C1)` |
| UNKNOWN (static) | `rebuild from source (A4); no runtime remediation` |
| VERIFY | `verify runtime musl >= 1.2 (N7)` |
| OTHER | `not a userspace runtime artifact` |
| UNKNOWN (other) | `unparseable ELF (N1)` / `no imports visible - packed or abnormal (N2)` / `unresolvable interpreter (N6)` / `unknown libc family (N2)` |
| script (any class) | `via INTERP (C2)` |

Summary and result (last lines):

```
hotmanifest: <F> files scanned, <A> artifacts: <ok> ok, <rb> rebuild, <un> unknown, <vf> verify, <ot> other
```

then, default mode: `hotmanifest: inventory complete - findings are
the product (N9); --strict gates them`; strict pass:
`hotmanifest: PASS (strict) - no REBUILD or UNKNOWN artifacts remain`;
strict fail: `hotmanifest: FAIL (strict) - <rb> rebuild, <un> unknown
remain (A4/C1 incomplete)`.

Exit codes (the `hotmigrate` family):

| code | meaning |
|------|---------|
| 0 | inventory complete (default, any findings); strict PASS |
| 1 | usage error |
| 2 | strict FAIL — REBUILD or UNKNOWN artifacts remain (`--strict` only) |
| 3 | I/O or system error (unreadable PATH, symlink cycle) |

## Worked examples (normative, byte-exact)

Fixture tree at `/demo` (T18 builds this with `cc`; the i686 members
need `-m32`), walked as `hotmanifest demo` from `/`:

| file | built as |
|------|----------|
| `demo/README.txt` | data file (scanned, not an artifact) |
| `demo/bin/dyn32` | `cc -m32` (calls `time`, `clock_gettime`, `gettimeofday`, `localtime`, `stat`) |
| `demo/bin/dyn32tb` | same + `_TIME_BITS=64 _FILE_OFFSET_BITS=64` |
| `demo/bin/dyn64` | `cc` (x86_64) |
| `demo/bin/interp32` | copy of `dyn32` |
| `demo/bin/notime32` | `cc -m32` (no time calls) |
| `demo/bin/spie32` | `cc -m32 -static-pie` |
| `demo/bin/stat32` | `cc -m32 -static`, then `strip` |
| `demo/bin/stat32u` | `cc -m32 -static` (unstripped) |
| `demo/bin/tool32.sh` | first line `#!/demo/bin/interp32` |
| `demo/lib/lib32.so` | `cc -m32 -shared -fPIC` |

Evidence (verified undefined `.dynsym` time indicators):

- `dyn32`: `clock_gettime`, `gettimeofday`, `localtime`, `stat`,
  `time` (versioned `GLIBC_2.0`–`2.33`).
- `dyn32tb`: `__clock_gettime64`, `__gettimeofday64`,
  `__localtime64`, `__stat64_time64`, `__time64` (all
  `GLIBC_2.34`).
- `notime32`: none (startup machinery only).

Expected stdout (exit 0):

```
demo/bin/dyn32 elf32 dyn glibc legacy REBUILD rebuild with _TIME_BITS=64 (C1)
demo/bin/dyn32tb elf32 dyn glibc time64 OK rebuilt (C1)
demo/bin/dyn64 elf64 dyn glibc native OK native 64-bit time_t
demo/bin/interp32 elf32 dyn glibc legacy REBUILD rebuild with _TIME_BITS=64 (C1)
demo/bin/notime32 elf32 dyn glibc none OK no time ABI on the artifact surface
demo/bin/spie32 elf32 static - ? UNKNOWN rebuild from source (A4); no runtime remediation
demo/bin/stat32 elf32 static - ? UNKNOWN rebuild from source (A4); no runtime remediation
demo/bin/stat32u elf32 static - ? UNKNOWN rebuild from source (A4); no runtime remediation
demo/bin/tool32.sh elf32 script glibc legacy REBUILD via /demo/bin/interp32 (C2)
demo/lib/lib32.so elf32 shared glibc legacy REBUILD rebuild with _TIME_BITS=64 (C1)
hotmanifest: 11 files scanned, 10 artifacts: 3 ok, 4 rebuild, 3 unknown, 0 verify, 0 other
hotmanifest: inventory complete - findings are the product (N9); --strict gates them
```

Re-run as `hotmanifest --strict demo`: the ten artifact lines and the
summary are byte-identical (N8), the result line becomes:

```
hotmanifest: FAIL (strict) - 4 rebuild, 3 unknown remain (A4/C1 incomplete)
```

and the exit code is 2. After the C1 rebuilds land (dyn32, interp32,
lib32.so rebuilt; the statics replaced from source or contained), the
same tree passes strict with exit 0. T18 asserts these lines with the
fixture root substituted for `/demo`.

## The test rig — T18 (V-C1)

`tests/test_manifest.c` builds the fixture tree with `cc` (the
`HOTMIGRATE` pattern: `HOTMANIFEST` env override selects the tool
binary; i686 members SKIP-safe where `-m32` is absent, like the T17
i686 leg and the cross-arch legs). It MUST verify:

1. every worked-example line above, byte-exact, and the summary line;
2. the same source compiled both ways (plain `-m32` vs `_TIME_BITS=64`)
   classes `legacy`/REBUILD vs `time64`/OK — the indicator tables
   verified end-to-end against real glibc output, not spot-checked;
3. the mixed link (one TU per mode) classing REBUILD;
4. `--strict` exit 2 and the FAIL result line; strict PASS after the
   fixtures are rebuilt in place;
5. determinism: two runs byte-identical (N8);
6. edge artifacts: `ET_REL` object (rel/OTHER), truncated ELF
   (UNKNOWN, N1), a nostdlib static binary with zero indicator
   symbols (the N4 escape), a `#!/usr/bin/env NAME` script with NAME
   on PATH and absent (N6), a data file scanned-not-listed;
7. x86_64 variants of the 32-bit classes (width independence of the
   parser: elf64 static → OK, elf64 shared → OK).

## Implementation order (stage 6, A4/C1 piece)

1. `tools/hotmanifest.c` — ELF probe core (ident/type, `PT_INTERP`,
   `DT_NEEDED`, `.dynsym` walk at both widths and endiannesses),
   indicator tables, classification N1–N5 + N7, line grammar,
   summary, exit codes, `--strict`.
2. `tests/test_manifest.c` (T18) — worked examples byte-exact first;
   Makefile `check` + `scripts/ci.sh` wiring (tidy list; the cast gate
   already covers `tools/`).
3. N6 scripts (shebang, `env`, PATH) with their tests; the nostdlib
   and edge fixtures; determinism assertions (N8).
4. README/docs landing: stage-6 A4/C1 status, `docs/05`/`docs/07`
   evidence, `docs/01` item 6 cross-reference.

## Limitations

- Import-scan blind spots: raw `syscall(2)` clock reads, `dlopen`'d
  plugins outside the walked tree (the plugin itself, if walked, is
  classified — the dependency edge is not recorded), vDSO use inside
  static binaries (covered by N4's blanket UNKNOWN).
- glibc-specific indicator tables (R7): other or older libcs need
  their own verified tables; unknown-libc 32-bit artifacts are
  UNKNOWN, never clean. musl runtime version is invisible (N7).
- The manifest classifies the ABI surface, never behavior: a "clean"
  artifact is width-clean, not bug-free (A3/D-class source work); the
  behavioral proof is T1/GameDay.
- Dependency-free shared objects class conservatively as `static`
  (N4's ambiguity); UPX-style packed artifacts land UNKNOWN, which is
  the correct posture for anything whose bytes are hidden.
- Script interpretation is modeled one shebang hop deep with at most
  one `env`/PATH indirection: wrapper-script interpreters (shims) and
  deeper chains land UNKNOWN (N6) — never guessed.
- Paths are the inventory unit: duplicate inodes list per path, and
  counts are per line. Non-ELF executables (PE, Mach-O) are
  scanned-not-listed; kernel modules are `rel`/OTHER — kernel-side
  time is `docs/10`'s domain.
- Walking is not loading: no `LD_TRACE_LOADED_OBJECTS`, no recursive
  dependency resolution — the tree walked is the inventory taken.
