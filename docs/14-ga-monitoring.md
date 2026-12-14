<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# HOT — Stage 8 GA monitoring (G3)

Stage 8 (GA) arms monitoring for the HOT rollout. The governing rule is
the same as the rest of the program: silent misinterpretation of time is
forbidden; any signal below is treated as loud evidence, not a hint.

Normative references: `docs/03-compat-layer.md` (compat bit / era),
`docs/04-validation.md` (V-G4), `docs/05-rollout.md` (stage 8, risk
register), `docs/08-extensions.md` (X3/X4 rejection signals).

## G3 alert signals (page-worthy)

| signal | meaning | response |
|---|---|---|
| `hot_compat_active() == 1` on any host past the wrap | a host is running on 32-bit time past 2038 — impossible after stage 6 | incident; isolate host, capture `scripts/host-audit.sh` + `hotmanifest` output, do not "fix" by guessing era |
| `-HOT_EAMBIGUOUS` returned in production | era could not be resolved unambiguously | incident; preserve the offending value + source; resolve era from declared bounds/hints, never by guessing |
| tagged (compat-bit) word arrives from a post-GA writer | a post-GA producer emitted legacy/compat time | incident; identify producer via audit/logs; rebuild/replace producer (A4/C1) or contain behind F4 proxy |
| non-canonical or reserved-class record rejected (docs/08 X3/X4) | buggy or hostile writer emitted malformed subsecond/deep-past record | block writer, preserve bytes, treat as protocol violation; do not coerce |
| era hint vs clock disagreement at boot | persisted era state conflicts with observed clock | fail loud / hold for operator; do not auto-advance era; follow cold-boot runbook (Q5) |

## Per-host dashboard fields

- time source (RTC/NTP/PTP/none) and sync state
- native width (`sizeof(time_t)` / ABI class)
- persisted era hint and its provenance
- last `scripts/host-audit.sh` result (PASS/FAIL + timestamp)
- last `hotmanifest --strict` sign-off result for managed artifact trees
- count/rate of `HOT_EAMBIGUOUS`, compat-tag observations, and X3/X4 rejects

## Operator checks

```sh
# Host capability/readiness (exit 0 = no blocking findings)
./scripts/host-audit.sh

# Artifact sign-off (A4/C1) for a deployed tree
./tools/hotmanifest --strict /path/to/tree

# Stage 7 wrap drill (T1) - run quarterly until GA, then on change
make gameday
```

## Incident rule

A compat activation or ambiguous-era signal is never "normalized" by
clamping, guessing, or silently rewriting timestamps. The only valid
resolutions are: provide declared era/bounds, rebuild/replace the 32-bit
producer, or contain it behind a translating proxy with explicit policy
and audit (docs/13).
