<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# ByteWheel / HOT — Handover Of Time

Y2038 remediation program: make 64-bit Unix time work end-to-end on modern
Linux systems, plus a compatibility layer that keeps
32-bit-epoch data usable and unambiguous across the 2038 wrap.

Status: **implementation, stages 1–6** (`docs/05-rollout.md`). Stage 1:
A3 cast gate (`scripts/cast-gate.sh`) + A5 matrix entry point
(`scripts/ci.sh`). Stage 2: `libhotcompat` (`include/hot/time.h`,
`src/hot.c`), fuzz (T3) + golden wire fixtures (T7). Stage 3: wire v2 +
storage formats behind version negotiation (`include/hot/wire.h`,
`src/hotwire.c`, `include/hot/store.h`, `src/hotstore.c`; flags-byte
layout normative in `docs/03`). Stage 4 (extensions, Q9): subsecond
ns/as records, deep-past class, byte-order opt-in per normative
`docs/08-extensions.md` — `include/hot/ext.h` + `src/hotext.c`
(`hot_word` strong types, `_HOT_TIME_BITS` ladder), wire v3 + CAPS,
storage v2, tests T11–T14 + fuzz + golden, CI rungs 0/1/2. Stage 5
(storage migrations, E1–E4, per normative `docs/09`):
`tools/hotmigrate` — legacy state files (`bin32`/`u32`/`text`/`text32`)
→ storage v2 words with verify-then-commit, backup-by-rename, and
`--restore` (rules M1–M10) — plus the audit scripts
`scripts/fs-audit.sh` (E1), `scripts/schema-audit.sh` (E2),
`scripts/archive-audit.sh` (E4); tests T15/T16. Stage 6 (kernel +
artifact inventory + translating proxy, per normative
`docs/10`/`docs/11`/`docs/13`): the kernel clock piece —
`include/hot/kmod.h` dual-mode ABI header, `kmod/hot_time_core.c` pure
core + `kmod/hot_time.c` misc-device wrapper (`make kmod`, SKIP-safe
without kernel headers), K1/K2 gates (`scripts/kmod-gate.sh`), T17;
`tools/hotmanifest` — inventories and classifies a tree's ELF artifacts
and shebang scripts (width/kind/libc/timeabi/class per rules N1–N10)
with `--strict` as the A4/C1 sign-off, T18 (worked example byte-exact);
and `tools/hotproxy` — the F4 translating proxy that contains
unpatchable 32-bit-time peers behind an explicit era/policy boundary
(L4 demo codec, P1–P10, never guesses, never silently truncates), with
T19 end-to-end rig. `make check` runs the full gate — all suites green
on x86_64 and i686 (`-m32 -D_TIME_BITS=64`). Stage 0 audit of this host:
PASS (`docs/01`). Remaining stages per rollout order.

## The HOT compat bit

Every value that crosses a HOT boundary is a 64-bit **HOT time word**
(`uint64_t`). Its top bit is the **HOT compat bit**:

| bit 63 | meaning |
|--------|---------|
| 1 (ON)  | the word holds **32-bit time in compatibility mode** (era-encoded legacy epoch) |
| 0 (OFF) | the word holds **true 64-bit Unix time** |

The compatibility layer engages at the 32-bit epoch wrap
(2038-01-19T03:14:07Z): before the wrap the 32-bit and 64-bit readings
coincide; at and after the wrap any 32-bit-derived value is tagged ON and
can never be confused with true 64-bit time. Normative spec:
`docs/03-compat-layer.md`.

## Repository layout

| path | contents |
|------|----------|
| `LICENSE` | Apache License, Version 2.0 |
| `NOTICE` | copyright attribution and the GPL-2.0 kernel-module exception |
| `docs/00-scope.md` | background, goals, success criteria, key dates |
| `docs/01-host-audit.md` | per-host audit checklist + snapshot of this host |
| `docs/02-patch-plan.md` | the patch inventory (build, kernel, libc, app, data, protocol, compat) |
| `docs/03-compat-layer.md` | normative design of the compat layer and the bit |
| `docs/04-validation.md` | test matrix, time-travel harness, CI gates |
| `docs/05-rollout.md` | rollout order, monitoring, risk register |
| `docs/06-open-questions.md` | decisions needed; assumptions used meanwhile |
| `docs/07-review-log.md` | findings from plan review (vetting) |
| `docs/08-extensions.md` | normative extensions: subsecond (ns/as), deep past, byte order (Q9) |
| `docs/09-storage-migration.md` | normative stage-5 spec: `hotmigrate` contract (M1–M10), E1/E2/E4 audit scripts |
| `docs/10-kernel-time.md` | normative stage-6 kernel spec: `hot_time` misc device (K1–K7), T17 rig |
| `docs/11-artifact-manifest.md` | normative stage-6 A4/C1 spec: `hotmanifest` inventory + classification (N1–N10), T18 rig |
| `docs/12-time-integrity-anomalies.md` | tangential investigation: DST-change "3-minute loss" + old-phone NTP drift claims (`tangential-anomalies.txt`) |
| `docs/13-translating-proxy.md` | normative stage-6 F4 spec: `hotproxy` containment contract (P1–P10), L4 demo protocol, T19 rig |
| `docs/14-ga-monitoring.md` | stage-8 GA monitoring (G3) signals, dashboard fields, operator runbook |
| `docs/15-post-ga-retirement.md` | stage-9 post-GA retirement checklist (v1/legacy producers, reader retention) |
| `include/hot/time.h` | `libhotcompat` public API (normative, `docs/03`) |
| `include/hot/wire.h` | wire v1/v2/v3 + HELLO/CAPS codec API (F1, G2, G4) |
| `include/hot/store.h` | storage header + legacy32 reader API (D5, E3) |
| `include/hot/ext.h` | extensions API: `hot_word` strong types, `_HOT_TIME_BITS` ladder (normative, `docs/08`) |
| `include/hot/kmod.h` | dual-mode (kernel/userspace) `hot_time` ABI header (normative, `docs/10`) |
| `src/hot.c` | `libhotcompat` implementation |
| `src/hotwire.c` | wire codec implementation (stages 3–4) |
| `src/hotstore.c` | storage codec implementation (stages 3–4) |
| `src/hotext.c` | extensions implementation: ns/as records, deep past (stage 4) |
| `kmod/` | stage-6 kernel piece: `hot_time_core.c` pure core + `hot_time.c` misc-device wrapper (`docs/10`) |
| `tools/hotmigrate.c` | stage-5 migration tool (E3): legacy state files → storage v2, backup/restore |
| `tools/hotmanifest.c` | stage-6 artifact manifest (A4/C1): ELF + script inventory, classification N1–N10, `--strict` sign-off (`docs/11`) |
| `tools/hotproxy.c` | stage-6 translating proxy (F4): sockets+CLI around the pure core (`docs/13`) |
| `tools/hotproxy_core.c` | proxy pure core: L4 codec, era resolution, output policies, audit renderer (`docs/13`) |
| `include/hot/proxy.h` | proxy core API (era modes, policies, L4 codec, audit) (`docs/13`) |
| `Makefile` | build + `make check`/`fuzz`/`golden`/`gate`/`ci`; A1 flags (`_TIME_BITS=64`) on by default |
| `scripts/host-audit.sh` | runnable host capability probe (see `docs/01`) |
| `scripts/gameday.sh` | stage-7 T1 2038 GameDay harness (wrap step-through + QEMU RTC boot) |
| `scripts/monitor-check.sh` | stage-8 G3 local monitoring signal check (read-only) |
| `scripts/ntp-era-drill.sh` | T9 NTP era-rollover drill (HOT contract + optional host/VM checks) |
| `scripts/ntp-t9-server-client.sh` | T9 real chrony server+client QEMU test at 2036 rollover (correct/dead/epoch RTC) |
| `scripts/ntp-t9-stepslew.sh` | T9 chrony normal-daemon step/slew across 2036 rollover (QEMU) |
| `scripts/ntp-t9-busybox.sh` | T9 busybox ntpd rollover test (modem daemon class, QEMU) |
| `scripts/ntp-t9-fedora-timesyncd.sh` | T9 systemd-timesyncd rollover test (Fedora cloud QEMU) |
| `scripts/ntp-t9-openbsd.sh` | T9 OpenBSD ntpd rollover test (dada daemon class, QEMU, best-effort) |
| `scripts/ntp-t9-openntpd.sh` | T9 portable-openntpd rollover test (OpenBSD ntpd lineage, QEMU) |
| `scripts/cast-gate.sh` | A3 gate: refuse narrowing casts of time values (allow-marker escape) |
| `scripts/kmod-gate.sh` | V-B1/B2 gates: K1 legacy-call ban + K2 width-varying ABI types in kmod code (`docs/10`) |
| `scripts/ci.sh` | A5 matrix entry point: gate + x86_64/i686 legs + `_HOT_TIME_BITS` rungs + T16 audit self-tests + clang-tidy |
| `scripts/fs-audit.sh` | E1: per-mount filesystem classification per the `docs/01` table |
| `scripts/schema-audit.sh` | E2: TIMESTAMP-capped / INT-epoch column findings in SQL schema dumps |
| `scripts/archive-audit.sh` | E4: archive format identification (pax tar OK; cpio/ar/zip/… WARN) |
| `tests/test_hot.c` | T2 seed against the library (round-trip, era, ordering, policies) |
| `tests/test_wire.c` | stage-3/4 wire tests: negotiation, golden bytes, loud refusal (G4) |
| `tests/test_store.c` | stage-3/4 storage tests: header validation, legacy32 era conversion |
| `tests/test_ext.c` | T11/T12: subsecond canonicality, deep-past records (`docs/08`) |
| `tests/test_migrate.c` | T15: drives `tools/hotmigrate` — worked example byte-exact, refusals, restore, determinism |
| `tests/test_kmod.c` | T17: kmod ABI rig — command/payload layout, GET32/GET64 semantics, status line, at both widths (`docs/10`) |
| `tests/test_manifest.c` | T18: drives `tools/hotmanifest` — worked example byte-exact, mixed link, strict 2→0, determinism, edge artifacts (`docs/11`) |
| `tests/test_proxy.c` | T19: proxy core + end-to-end socket rig driving `tools/hotproxy` — worked examples, era/policy modes, v1 refusal, v3 frac-dropped, malformed/truncated refusal (`docs/13`) |
| `tests/test_rungs.c` | X11 ladder: one consumer source compiled at `_HOT_TIME_BITS` 0/1/2 |
| `tests/fuzz_hot.c` | T3 decode-fuzz harness (ASan/UBSan, deterministic PRNG) |
| `tests/fuzz_ext.c` | T3 extension: 12/16-byte record fuzz (ASan/UBSan) |
| `tests/golden_hot.c` | T7 golden-fixture generator/checker (`--update` regenerates) |
| `tests/golden_wire.txt` | T7 committed byte-exact wire fixtures |
| `tests/spec_vet.c` | numeric verification of the `docs/03` spec (kept as stage-0 evidence) |

## Quick start

    make gate
    make check
    make kmod
    scripts/host-audit.sh

`make gate` = A3 cast gate + K1/K2 kmod gate. `make check` runs the
library (63 checks), wire (166), storage (104), extension (44),
migration (66), kmod ABI (27), manifest (19), and proxy (135) suites + spec
evidence + golden fixtures + fuzz (two harnesses) under ASan/UBSan;
`make kmod` builds the `hot_time` module where kernel headers exist
(SKIP elsewhere); `scripts/ci.sh` adds the i686 leg (incl. i686-built
`hotmigrate`/`hotmanifest`/`hotproxy` driven by T15/T18/T19), the `_HOT_TIME_BITS`
rungs 0/1/2 with X11 gating checks, the E1/E2/E4 audit self-tests
(T16), and clang-tidy. `scripts/host-audit.sh`
exit 0 = no blocking findings for 64-bit time readiness.

## The one forbidden failure mode

Silent misinterpretation of time. Anything that cannot represent or
understand a time value must fail loudly, never guess.

## License

Copyright 2026 ByteWheel.

This project is licensed under the Apache License, Version 2.0. See
[`LICENSE`](LICENSE) for the full text and [`NOTICE`](NOTICE) for
attribution.

One kernel-compatibility exception: `kmod/hot_time.c` is licensed under
GPL-2.0-only, as required for a Linux kernel module. The pure core it
includes, `kmod/hot_time_core.c`, and the shared ABI header
`include/hot/kmod.h` are dual-licensed as Apache-2.0 OR GPL-2.0-only so
they remain usable both in userspace and in the module. Every other file
is Apache-2.0.
