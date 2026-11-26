<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# HOT — translating proxy (stage 6, F4)

Normative addendum to `docs/03-compat-layer.md` and
`docs/02-patch-plan.md` (class F), decided for rollout stage 6
(`docs/05-rollout.md`); implements F4 — containment of third-party
and appliance protocols with hard 32-bit time — as the reference
proxy `tools/hotproxy`. Every MUST of `docs/03` (R1–R6) and every
extension rule of `docs/08` remains in force. Per the Q9 rule, this
document lands before any implementation; its worked examples are
normative, were computed with the real `libhotcompat`/wire codecs
before landing (the R12 lesson — examples are compiled, not
eyeballed; one hand-computed wrap value was wrong until the library
corrected it), and MUST be verified byte-exact by tests when the code
lands. Stage 6's siblings — the kernel piece (`docs/10`, landed) and
the artifact manifest (`docs/11`, landed) — are the feeder: the
manifest's UNKNOWN class and its "A4-or-contain" operator decision
are this tool's work list.

## Purpose

Some peers cannot be patched at all: vendor appliances, firmware
frozen at a 32-bit `time_t`, protocols whose time field is 32 bits by
spec. A4 rebuilds what has source; everyone else is *contained* —
isolated behind a translating proxy so that the HOT-side network
never carries an untagged 32-bit truncation and the legacy peer
never receives a value it cannot represent without a loud, logged
decision. Four jobs:

1. **Translate representations, both directions.** Legacy 32-bit
   epochs arriving from the peer become tagged HOT words (R2, Q2);
   HOT words leaving for the peer become 32-bit values under an
   operator policy (`hot_to_32`).
2. **Resolve eras without guessing.** After the wrap a bare 32-bit
   value is ambiguous (R4); the proxy resolves it only through a
   declared mode (below) and refuses otherwise.
3. **Contain the blast radius.** The peer's time wrongness stays
   tagged on the HOT side (consumers see `hot32compat` provenance and
   trust accordingly); HOT-side time precision loss crossing to the
   peer is logged, never silent.
4. **Emit the G3 evidence.** Every translation produces one
   deterministic audit line; post-wrap, every `wrap`-policy line is a
   compat-activation event — exactly what `docs/05` monitoring pages
   on.

The proxy is an **observer and translator, never a corrector**: it
does not fix the peer's clock, does not smooth or rate-adjust
anything, and does not invent times. A wrong-but-unambiguous peer
value passes through as a tagged word (P1) — the HOT side sees the
provenance and judges. This is K7's posture, applied to a network
path.

## Reference architecture

```
HOT client ⇄ (wire v2/v3, HOT words) ⇄ hotproxy ⇄ (L4, 32-bit epochs) ⇄ legacy peer
```

- **HOT side**: HELLO negotiation offering v2..v3 (v1 is refused —
  P6); a v3 session continues with CAPS per `docs/08`, the proxy
  offering fraction level 2 and big-endian acceptance, emitting
  records at the negotiated session level (`docs/08`: "proxies emit
  at the negotiated level") with zero fractions — L4 has no
  subsecond field (P10).
- **Legacy side**: the **L4 demo protocol** (normative below). Real
  vendor protocols vary without bound; the repo ships exactly one
  legacy-side codec as the exemplar (the `docs/10` pattern: the
  reference is the template, fleets write their own legacy-side codec
  against the same translation core and rules). A codec that changes
  the time field's width, offset, or signedness is a new spec
  appendix, not a flag.

The translation core — era modes, output policies, L4 codec, audit
renderer — is pure, side-effect-free C, testable without sockets
(the T17 `hot_time_core.c` pattern); only the socket relay and the
CLI live in the tool proper.

## The L4 demo protocol (normative)

One message layout, both directions, no negotiation:

```
offset  size  field
0       2     magic "L4" (0x4C 0x34)
2       4     epoch, int32 LE (signed — pre-1970 arrives negative)
6       2     payload length, uint16 LE (0..65535)
8       len   payload (copied verbatim, never interpreted — P8)
```

A message with bad magic, a truncated body, or a length that lies
about the bytes that follow is malformed: loud refusal, never a
partial forward (P9). L4 has no version field by construction: an
unversioned frozen protocol is precisely the F4 disease, and the
demo protocol wears it honestly.

## Era resolution modes (P3)

Exactly one mode is in force per run; a run without exactly one is a
usage error:

| mode | flags | semantics |
|------|-------|-----------|
| fixed era | `--era N` | every inbound legacy value is era N (the operator knows the peer's clock era; e.g. `0` for a pre-wrap peer) |
| bounded | `--lower A --upper B` | per-value resolution via `hot_from_32_bounded` with inclusive bounds `[A, B]` (both flags required together, `A ≤ B`; the `hotmigrate` R4 posture) |
| anchored | `--window S` | per-value resolution with bounds `[now − S, now + S]`, `now` the wall clock at translation time, `S > 0` — the live-protocol analog of bounded: inbound timestamps must be plausibly current |

Ambiguity (two era renderings inside the bounds) or a value outside
the bounds is `-HOT_EAMBIGUOUS`: loud refusal (P5), never a
nearest-era guess. The anchored mode's clock is environment input
(the N8 precedent: PATH for `hotmanifest`, `now` for `hotproxy`);
its audit lines are reproducible given the clock.

## Output policy (P4) — HOT → legacy

`--out-policy error|saturate|wrap` (default `error`) selects the
`hot_to_32` policy applied to the decoded word's true seconds:

| policy | behavior |
|--------|----------|
| `error` | unrepresentable true time → `-HOT_ERANGE` → refusal (P5), exit 2 — the default: the loud option |
| `saturate` | clamp to `INT32_MIN`/`INT32_MAX`, logged as the clamp it is |
| `wrap` | reproduce legacy truncation; **post-wrap, every wrap line is a compat-activation event** (G3: a wrapping F4 path is compat active by definition — alertable) |

`wrap` is the only policy that hands the peer a silently-wrong
value; it exists because some contained appliances must keep running
past 2038 and their operators accept 1901 dates knowingly. It is
never the default, and it is never silent (P7).

## Rules P1–P10 (normative)

- **P1 (containment, not correction)**: the proxy translates
  representations and never adjusts time — no smoothing, stepping, or
  sanitizing of values. A wrong-but-unambiguous peer value crosses as
  a tagged word; provenance is the HOT side's warning label.
- **P2 (tagged out)**: every legacy→HOT translation emits a tagged
  word (bit 63 set, Q2's always-tag; `docs/02` F4: "proxies that emit
  tagged words"). An F4 path never puts an untagged word on the HOT
  side, not even pre-wrap.
- **P3 (declared era)**: exactly one era mode per run; resolution
  outside the mode's bounds or ambiguous within them is a loud
  refusal. The proxy never guesses an era, nearest or otherwise.
- **P4 (no silent truncation)**: HOT→legacy uses `hot_to_32` under
  the operator policy; default `error`. `saturate` clamps and logs;
  `wrap` truncates, logs, and post-wrap counts as compat activation.
- **P5 (refusal aborts the path)**: a refused translation —
  ambiguity, range, malformed frame, version refusal — closes both
  legs of that connection immediately. No data flows around a
  refusal; partial guessing is not translation (G4/R6 shape).
- **P6 (v1 refusal on the HOT side)**: the HOT side offers v2..v3. A
  v1-only HELLO negotiates no version and is refused loudly: the
  proxy's product is tagged words, which v1 cannot carry.
- **P7 (audit line per translation)**: every translation and every
  refusal emits exactly one line to stderr, deterministic given
  (frame bytes, mode, policy, resolved era). These lines are the G3
  evidence and the blast-radius ledger.
- **P8 (payload opacity)**: payload bytes are copied verbatim in both
  directions, never inspected or altered. Only the declared time
  field is translated.
- **P9 (framing validated)**: L4 and wire frames are validated in
  full before translation (magic, length, body); malformed is a loud
  refusal, never a best-effort forward.
- **P10 (fractions do not cross silently)**: L4 has no subsecond
  field. A v3 record with a nonzero fraction crossing to L4 is
  floored to whole seconds and the audit line carries
  `frac-dropped`; L4→HOT records carry zero fractions at the
  negotiated session level.

## The tool — `tools/hotproxy`

```
hotproxy --listen HOST:PORT --peer HOST:PORT \
         (--era N | --lower A --upper B | --window S) \
         [--out-policy error|saturate|wrap]
```

Startup connects the peer leg and listens (either failing → exit 3),
then serves exactly one HOT-side connection to EOF: per transaction,
client frame → (c2p translation) → L4 request → peer L4 reply →
(p2c translation) → response frame. Audit lines (grammar below) go
to stderr. Exit codes (the `hotmigrate` family): 0 = served cleanly
(logged clamps/wraps are findings, not failures — the N9 posture);
1 = usage; 2 = a translation was refused (connection aborted per
P5); 3 = system error (socket, bind, unreachable peer).

Audit-line grammar (byte-exact; `<n>` decimal):

```
hotproxy: session v2                                   (after HELLO)
hotproxy: session v3 level=<l> be=<0|1>                (after CAPS)
hotproxy: session refused=version                      (v1-only client; exit 2)
hotproxy: p2c in=<legacy int32> out=<true seconds> era=<n> tagged
hotproxy: c2p in=<true seconds> out=<legacy int32> policy=<error|saturate|wrap>
hotproxy: c2p in=<true seconds> out=<legacy int32> policy=<error|saturate|wrap> frac-dropped
hotproxy: <dir> in=<n> refused=<ambiguous|range|malformed|version>
```

`in`/`out` are decimal seconds values (the true time), not raw frame
bytes — the line is the human-auditable decision record; the frames
themselves are pinned by the worked examples and T19. The c2p `error`
spelling is the in-range crossing under the default policy (P7: every
translation emits exactly one line — the saturate/wrap spellings name
the policy that acted, `error` names the run's policy when nothing
had to act). A refused line's `in` is the decodable time of the
frame when one exists (range, ambiguity); `0` when nothing decodable
survived validation (malformed, version).

## Worked examples (normative, byte-exact)

All computed with the landed codecs (`hot_from_32`, `hot_to_32`,
`hot_wire_v2_encode`) before this document landed. Scenario: a
thermostat appliance speaking L4 at `127.0.0.1:5515`; a v2-only HOT
client. Invocation:

```
tools/hotproxy --listen 127.0.0.1:5514 --peer 127.0.0.1:5515 \
    --era 0 --out-policy saturate
```

Transaction (payloads `pong` out, `ping` back):

| step | bytes | note |
|------|-------|------|
| client → proxy | `48 49 02 02` | HELLO v2..2 |
| proxy → client | `48 49 02 03` | HELLO v2..3; session v2 |
| client → proxy | `48 32 04 00 00 05 00 00 80 00 00 00 00 70 6f 6e 67` | v2 frame, untagged 2147483653 (2038-01-19T03:14:13Z — five seconds past the wrap), payload `pong` |
| proxy → peer | `4c 34 ff ff ff 7f 04 00 70 6f 6e 67` | L4 epoch 2147483647 (saturated: INT32_MAX = 2038-01-19T03:14:07Z) |
| peer → proxy | `4c 34 04 3c e9 6a 04 00 70 69 6e 67` | L4 epoch 1793670148 (2026-11-03T01:42:28Z), payload `ping` |
| proxy → client | `48 32 04 00 01 04 3c e9 6a 00 00 00 80 70 69 6e 67` | v2 frame, tagged word `0x800000006AE93C04` (bit 63 set, era 0, value 1793670148 — P2) |

Audit lines (stderr), in order:

```
hotproxy: session v2
hotproxy: c2p in=2147483653 out=2147483647 policy=saturate
hotproxy: p2c in=1793670148 out=1793670148 era=0 tagged
```

Client EOF → exit 0.

**Variants on the same transaction:**

- `--out-policy error` (the default): the request refuses —
  `hotproxy: c2p in=2147483653 refused=range`, both legs close,
  exit 2.
- `--out-policy wrap`: the L4 request becomes
  `4c 34 05 00 00 80 04 00 70 6f 6e 67` — epoch bytes `05 00 00 80`
  = **−2147483643** = 1901-12-13T20:45:57Z: the legacy peer receives
  a 1901 date, which is what wrap means and why it is never default.
  Audit: `hotproxy: c2p in=2147483653 out=-2147483643 policy=wrap`
  (post-wrap, G3-alertable).
- `--lower 0 --upper 8589934592` (instead of `--era 0`), peer reply
  epoch 100: era 0 renders 100 (1970-01-01T00:01:40Z), era 1 renders
  4294967396 (2106-02-07T06:29:56Z) — both inside the bounds →
  `hotproxy: p2c in=100 refused=ambiguous`, exit 2.
- A v1-only client HELLO `48 49 01 01`:
  `hotproxy: session refused=version`, exit 2 (P6).

## The test rig — T19 (V-F4)

`tests/test_proxy.c`: an in-test L4 peer (listening socket serving
scripted replies) plus a HOT-side client socket, driving the real
`hotproxy` binary (HOTPROXY env override, the HOTMIGRATE/HOTMANIFEST
pattern). It MUST verify:

1. every worked-example byte above, both legs, plus the audit lines
   and exit codes;
2. era modes: fixed `--era`, bounded refusal (the 100/2^33 example),
   anchored `--window` resolving a now-crafted peer reply (the test
   samples its own clock, so the expected line is computable);
3. output policies: error refusal + exit 2, saturate clamp, wrap
   value (−2147483643) and its audit line;
4. v1 HELLO refusal; a v3 session (CAPS `level=2 be=1` offer,
   session at the negotiated level, zero-fraction records; a
   nonzero-fraction record crossing to L4 logs `frac-dropped`);
5. malformed L4 (bad magic, short body, lying length) and truncated
   wire frames → refusal, exit 2, nothing forwarded;
6. payload opacity: binary payload bytes round-trip unchanged;
7. determinism: the same scripted transaction twice → identical
   audit lines and frames (P7);
8. i686 leg: the tool built `-m32` serves the same byte sequences
   (frames are fixed-width; the K4/N3 two-views discipline).

## Implementation order (stage 6, F4 piece)

1. `include/hot/proxy.h` + `tools/hotproxy_core.c` — pure core: L4
   codec, era-mode resolution, output policies, audit renderer;
   T19's core-level assertions first (the T17 pattern).
2. `tools/hotproxy.c` — sockets + CLI, one connection per run;
   Makefile wiring (`check`, A1 flags, warning set).
3. End-to-end T19 assertions + ci.sh i686 leg + clang-tidy list.
4. Docs landing: README, `docs/05` stage-6 row, `docs/07` evidence.

## Limitations

- One connection per run: the reference serves a single HOT-side
  client to EOF. Fleet fronting (accept loops, supervision,
  socket activation) is deployment work around the reference, not
  part of it.
- L4 is a demo codec: real vendor protocols need their own
  legacy-side codec against the same core and rules — a new spec
  appendix each, never a flag. Datagrams, TLS, connection pooling,
  and multiplexed protocols are out of scope for the reference.
- The proxy translates one declared time field per message; a
  protocol with time fields at dynamic offsets (TLV-tagged, say)
  needs a codec that locates them, and that codec owns the P9
  validation duty for what it finds.
- Precision: subsecond fractions do not survive the crossing (P10);
  a peer needing them is not an F4 peer — it needs a real protocol
  bump (F1).
- The proxy is only as right as its era mode: `--era` pinned wrong
  by an operator mislabels every crossing value loudly and
  consistently. That is the honest failure surface of containment —
  the alternative (guessing) is the forbidden one.
