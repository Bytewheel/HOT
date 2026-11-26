<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# HOT — kernel-side time (`kmod/hot_time`)

Normative addendum to `docs/03-compat-layer.md`, decided per Q4
(2026-10-22, `docs/06`: ByteWheel ships kernel modules/patches); implements
patch class B of `docs/02-patch-plan.md` (B1–B3) for rollout stage 6
(`docs/05-rollout.md`). Every MUST of `docs/03` (R1–R6) remains in force.
Per the Q9 rule, this document lands before any implementation; its worked
examples are normative and MUST be verified by tests when the code lands
(the R12 lesson, applied to an ABI). Stage 6's other deliverables — the
A4/C1 artifact rebuild/manifest and the F4 translating proxy — are
userspace work and get their own specs when their turns come; this doc is
the kernel piece only.

## Purpose

`kmod/hot_time` is the kernel-side reference time module. It has four jobs:

1. **Exemplar** — the normative example of a 64-bit-clean kernel time
   consumer (B1/B2): any ByteWheel kernel code — in-tree patches or
   out-of-tree modules — copies its patterns and passes its gate.
2. **Versioned-ioctl template** — it carries one frozen 32-bit-shaped
   ioctl and its widened 64-bit replacement side by side, so drivers being
   patched off real legacy numbers have a template for the B3 contract
   (old number keeps its meaning and fails `-EOVERFLOW`; new number carries
   the width).
3. **Status source** — `read()` on the device returns the `docs/03` host
   status line (`compat=… era=… width=…`), giving `/run/hot/time-status`
   one kernel-side source of truth instead of a userspace guess.
4. **Monitoring signal** — the status surface is what G3 alerts on after
   stage 6: `compat=1` on a host that should have been rebuilt (A4/C1) is
   an incident, not a normal state.

The module is an **observer**: it reads the clock and reports. It exposes
no time-setting path — setting time is the platform's job
(`clock_settime`), not a compat surface.

## Architecture (testable core + thin wrapper)

Kernel code cannot run under `make check`, so the module is split exactly
like the rest of HOT (library vs. consumers):

| piece | builds in | contents |
|-------|-----------|----------|
| `include/hot/kmod.h` | kernel **and** userspace | dual-mode ABI header: command numbers, payload structs, core prototypes |
| `kmod/hot_time_core.c` | kernel **and** userspace | pure dispatch/validation logic — no kernel calls, no copy_to_user |
| `kmod/hot_time.c` | kernel only | misc-device wrapper: `ktime_get_real_ts64()`, copy_to_user, errno mapping |
| `tests/test_kmod.c` | userspace | the T17 rig (below) |

The dual-mode header presents payloads with fixed-width uapi types
(`__s64`/`__u32`) in kernel context and `stdint.h` types in userspace —
the layouts are byte-identical by construction and T17 static-asserts it
on both legs. The core returns its own stable codes
(`HOTK_OK`/`HOTK_EOVERFLOW`/`HOTK_ENOTTY`/`HOTK_ERANGE`); the wrapper —
and only the wrapper — maps them to kernel errnos (`-EOVERFLOW`,
`-ENOTTY`, `-ERANGE`), which keeps errno-numbering differences between
arches out of the testable logic.

## Rules K1–K7 (normative)

- **K1 (B1, legacy read APIs banned)**: ByteWheel kernel code MUST NOT
  use `get_seconds()`, `do_gettimeofday()`, `getnstimeofday()`,
  `current_kernel_time()`, or `struct timeval` for wall-clock reads —
  deprecated/removed on recent kernels and the in-kernel analogue of a
  32-bit truncation. Use `ktime_get_real_seconds()` (seconds),
  `ktime_get_real_ts64()` (ns, exact), `ktime_get_coarse_real_ts64()`
  (coarse ns); intervals use the monotonic/boottime `ktime_get_*()`
  family per D4 (`docs/02`) — wall clock only for timestamps.
  `current_kernel_time64()` (returns `timespec64`) is allowed.
- **K2 (B2, ABI types)**: any module ABI surface — ioctl payloads,
  netlink attributes, sysfs/procfs text carrying times — MUST use
  `time64_t`, `struct timespec64`, or explicit `__s64`/`__u64`/`__s32`
  fields; never `time_t`, `long`, `struct timeval`, or bare
  `struct timespec`. Payloads carry no pointers and no width-varying
  fields, are naturally aligned with no implicit padding, and therefore
  need no compat translation: `.compat_ioctl` points at the same handler.
  The payoff is normative: one ABI for 32- and 64-bit callers, verified
  by identical command values and static-asserted layouts on both legs.
- **K3 (B3, ioctl versioning)**: a time-bearing ioctl's number and
  payload layout are frozen the moment they ship. When the true value is
  not representable in that payload, the ioctl MUST return `-EOVERFLOW`
  — never truncate, wrap, or saturate (the kernel's own compat time
  paths behave exactly this way; B3 makes it the rule for ByteWheel
  ABIs). A widened replacement takes a **new** number with 64-bit fields;
  the legacy number stays in the dispatch forever (readers are never
  removed, only writers — `docs/05` rollback principle). Dispatch
  matches the **exact** command value; anything unknown — wrong magic,
  unassigned `nr`, wrong direction, wrong size — returns `-ENOTTY`.
  `nr` values are append-only and never redefined.
- **K4 (status source)**: `read()` on the device returns exactly one
  line, the `docs/03` status line `compat=<0|1> era=<n> width=<32|64>`
  plus a trailing newline, computed from `ktime_get_real_seconds()` and
  the kernel's `CONFIG_64BIT` (`width` = 64 or 32). `era` is the R2 era
  of `now`: `floor((now + 2^31) / 2^32)`. `compat` = 1 iff
  `width < 64 && now >= 0x7FFFFFFF` — the `docs/03` formula verbatim.
  `HOT_TIME_IOC_GETSTATUS` is the binary mirror of the same values; the
  two surfaces MUST agree (T17 checks it). The line is the **host/arch
  view**; the per-process view is `hot_compat_active()` in the library
  (`sizeof(time_t)` of that process). Dashboards MUST NOT conflate them
  (`docs/07` weakness); the module's line says "this host's arch", the
  library's bit says "this process".
- **K5 (loud failure)**: the module never guesses, truncates, or
  silently degrades — R6/G4 extended into kernel space. Every
  unrepresentable conversion returns an error.
- **K6 (fixed layout, reserved discipline)**: payload layouts are
  normative in this doc (offsets below), fixed-width, with explicit
  `reserved` fields where future extension may want room. Reserved
  fields are written zero by the kernel and MUST be ignored — not
  interpreted — by callers. T17 static-asserts every size and offset on
  both legs; a layout change is a new `nr`, never a redefinition.
- **K7 (observer only)**: no `settime`/`adjtime` path exists on the
  device, by design. The module reports; remediation is A4/C1 and the
  platform's clock discipline.

## ABI (normative)

Device: misc, `/dev/hot_time`. Ioctl magic `0x48` (`'H'` — same byte as
the wire magics "H1"/"H2" but a disjoint namespace; do not confuse them).
Command encoding is the generic Linux `_IOC` layout
(`dir` bits 31..30, `size` bits 29..16, `magic` bits 15..8, `nr` bits
7..0; `_IOC_READ` = 2), which x86_64, aarch64, armv7, and i386 all share
— the CI fleet (`docs/04`). The encoding rule (use the macros; numbers
are computed, never hand-written) is normative everywhere; the concrete
values below are normative for that generic encoding.

```
offset  size  field                     notes
struct hot_timeval32 — frozen legacy shape (B3 template), 8 bytes
0       4     __s32 tv_sec              seconds since epoch, signed
4       4     __s32 tv_usec             microseconds within the second

struct hot_timespec64 — widened replacement, 16 bytes
0       8     __s64 tv_sec              seconds since epoch, signed
8       8     __s64 tv_nsec             nanoseconds, [0, 10^9)

struct hot_status64 — binary status mirror, 24 bytes
0       8     __s64 now_sec             ktime_get_real_seconds()
8       4     __u32 era                 R2 era of now_sec
12      4     __u32 width               64 or 32 (CONFIG_64BIT)
16      4     __u32 compat              docs/03 formula (K4)
20      4     __u32 reserved            written zero, ignored by callers
```

| command | value | direction | payload |
|---------|-------|-----------|---------|
| `HOT_TIME_IOC_GET32` | `0x80084801` | kernel → user | `struct hot_timeval32` |
| `HOT_TIME_IOC_GET64` | `0x80104802` | kernel → user | `struct hot_timespec64` |
| `HOT_TIME_IOC_GETSTATUS` | `0x80184803` | kernel → user | `struct hot_status64` |

`nr` 0x01–0x03 are allocated; all other values (including 0x00) are
unknown and return `-ENOTTY`. New commands append `nr`; none is ever
redefined or removed (K3).

Semantics:

- `GET32` — `tv_sec` holds `now.sec` iff it fits `__s32` exactly;
  otherwise the call returns `-EOVERFLOW` and the user buffer is left
  **untouched** (nothing is copied — a half-written structure is worse
  than none). `tv_usec` = `now.nsec / 1000`, truncated to the legacy
  microsecond precision (a precision loss inherent to the frozen shape,
  never a range loss). Negative `tv_sec` (pre-1970 clocks) is
  representable and succeeds.
- `GET64` — copies the normalized pair; `tv_nsec` ∈ [0, 10^9),
  measured from the floored second (`docs/08` X2 discipline, which
  `ktime_get_real_ts64()` already guarantees).
- `GETSTATUS` — fills the mirror per K4; `reserved` = 0.

A greenfield interface SHOULD ship 64-bit only; `GET32` exists in this
module to exercise and template the B3 contract — its presence is the
pattern, not an endorsement of new 32-bit ABIs.

## Worked examples (normative, byte-exact)

Command values (verified identical on x86_64 and i686 — K2):

```
_IOR(magic, nr, size) = (2 << 30) | (size << 16) | (magic << 8) | nr

HOT_TIME_IOC_GET32     = _IOR(0x48, 0x01, 8)  = 0x80084801
HOT_TIME_IOC_GET64     = _IOR(0x48, 0x02, 16) = 0x80104802
HOT_TIME_IOC_GETSTATUS = _IOR(0x48, 0x03, 24) = 0x80184803
```

`GET32` at the wrap:

| now (sec, nsec) | result |
|-----------------|--------|
| `0x7FFFFFFF`, 500000000 (2038-01-19T03:14:07.5Z) | success: `tv_sec = 0x7FFFFFFF`, `tv_usec = 500000` |
| `0x7FFFFFFF`, 999999999 | success: `tv_sec = 0x7FFFFFFF`, `tv_usec = 999999` (ns→µs truncation) |
| `0x80000000`, 0 (2038-01-19T03:14:08Z) | `-EOVERFLOW`, buffer untouched |
| `-1`, 999999999 (1969-12-31T23:59:59.999999999Z) | success: `tv_sec = -1`, `tv_usec = 999999` |

`GET64` round-trip: now `0x80000000`, 123456789 → out identical.

Status line (the `read()` bytes, both widths, at the boundary seconds):

| instant | `now_sec` | width 64 line | width 32 line |
|---------|-----------|---------------|---------------|
| 1970-01-01T00:00:00Z | `0x0000000000000000` | `compat=0 era=0 width=64` | `compat=0 era=0 width=32` |
| 2038-01-19T03:14:07Z | `0x000000007FFFFFFF` | `compat=0 era=0 width=64` | `compat=1 era=0 width=32` |
| 2038-01-19T03:14:08Z | `0x0000000080000000` | `compat=0 era=1 width=64` | `compat=1 era=1 width=32` |
| 2106-02-07T06:28:16Z | `0x0000000100000000` | `compat=0 era=1 width=64` | `compat=1 era=1 width=32` |

(`compat` engages at exactly `0x7FFFFFFF` per the `docs/03` formula —
the last representable second, one second before the era flips.)

## The test rig — T17 (V-B3)

`tests/test_kmod.c` compiles `kmod/hot_time_core.c` +
`include/hot/kmod.h` as plain userspace (mirroring `tests/test_rungs.c`'s
direct-source linking, including `src/hot.c` for the era cross-check), on
x86_64 and on i686 via `-m32`. It MUST verify:

1. the three command values above, byte-exact, on both legs;
2. payload sizes and every field offset via static asserts (8/16/24;
   width-independence of the ABI);
3. `GET32`: every worked row — success at `0x7FFFFFFF` including the
   µs truncations, `-EOVERFLOW` at `0x80000000` with a pre-filled output
   buffer proven untouched, negative-second success;
4. `GET64`: round-trip across the wrap; canonical `tv_nsec` bound;
5. status: the `read()` line byte-exact for all four worked rows at both
   widths, `GETSTATUS` agreeing with the line field-for-field (K4);
6. dispatch: unknown magic, unassigned `nr`, wrong direction, and wrong
   size all return the not-ty code;
7. era agreement with the library: `hot_era_of(hot_from_64(now_sec))`
   equals the core's era at the boundary seconds ±1 (ties the module to
   the normative R2 formula numerically).

The module itself builds via `make kmod` only where kernel headers
exist (`/lib/modules/$(uname -r)/build`); CI on hosts without them SKIPs
that step, like the cross-arch legs. Loading and smoke-testing on real
hardware is fleet/GameDay work (stage 7, T1).

## The gate — `scripts/kmod-gate.sh` (V-B1/B2)

Greppable-idiom gate in the `cast-gate` family, scanning `kmod/` and
`include/hot/kmod.h` (and, at implementation time, adding `kmod` to the
`make gate` roots, with the A3 cast regex extended for kernel width
aliases — `u32`/`s32`/`u64` — which it does not currently know). Banned
patterns:

- calls: `get_seconds(`, `do_gettimeofday(`, `getnstimeofday`,
  `current_kernel_time(` (bare — `current_kernel_time64(` does not
  match, and is allowed);
- ABI types: `time_t`, `struct timeval`, bare `struct timespec`
  (`struct timespec64` does not match);
- escape marker: `hot-kmod-gate: allow`, mirroring `hot-cast-gate: allow`.

`scripts/ci.sh` runs the gate plus a planted-violation self-test, exactly
as it does for the cast gate. Greppable idioms, not semantics — the same
honesty as A3: the gate is the review hook, the rig and the kernel build
are the proof.

## Implementation order (stage 6, kernel piece)

1. `include/hot/kmod.h` + `kmod/hot_time_core.c` — dual-mode ABI header
   and pure core (dispatch, GET32 refusal, status/line, era).
2. `tests/test_kmod.c` (T17) — worked examples byte-exact first; Makefile
   `check` wiring; ci.sh i686 leg.
3. `scripts/kmod-gate.sh` + self-test; `make gate`/ci wiring.
4. `kmod/hot_time.c` — the misc-device wrapper; `make kmod` target
   (SKIP-safe when headers are absent).
5. Stage-6 continues with the A4/C1 artifact manifest and the F4
   translating proxy — separate specs, same docs-first rule.

## Limitations

- The gate is grep-level; full typing of kernel code requires the kernel
  build, which CI hosts without headers SKIP.
- Arch-specific ioctl encodings (mips, powerpc) renumber commands; the
  fleet matrix (`docs/04`) uses the generic encoding, and porting
  re-derives values via the macros — the rule (K3, macro-encoded
  numbers) survives, this doc's concrete values do not.
- `width` in the status line is the arch view (`CONFIG_64BIT`); multilib
  32-bit userspace on a 64-bit kernel reads `width=64` there while its
  own `hot_compat_active()` says 32 — the two views are distinct by
  design (K4).
- The module observes and reports; it cannot widen a 32-bit host's
  userspace. That is A4/C1 — the module's `compat=1` line is the alert
  that those hosts were missed (G3).
