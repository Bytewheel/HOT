<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# HOT — time-integrity anomalies (tangential investigation)

Investigation record, not a normative spec: nothing here changes a
MUST. Input: `tangential-anomalies.txt` (added 2026-11-02, the day
after the US fallback to standard time), asking for validity and
causes of two anecdotal claims:

1. **Claim A** — "loss of 3 minutes this past change from DST to
   standard time."
2. **Claim B** — "older phones, not syncing to NTP servers, with
   severe time drift."

Method: mechanics first (what each time mechanism can and cannot do,
with the arithmetic), then local evidence from this host (the
`docs/01` stage-0 posture: a synced, audited machine is the reference
clock for the analysis), then per-claim verdicts with ranked causes,
then the mapping onto this program's existing risk surface. The
anecdotes themselves are not independently verifiable (no devices, no
logs); the analysis bounds what *could* have produced them.

## Mechanics — what moves a clock and by how much

- **A DST transition changes rendering, never time.** Unix time is
  UTC seconds; local time is `UTC + zone offset`, and DST is a
  property of the offset. At a fallback the offset drops (−60 min in
  the US) and the local hour repeats — the underlying epoch is
  continuous across the instant. Evidence below (zdump): one second
  of UT, one hour of local rendering.
- **Seasonal deltas are not 3 minutes anywhere.** 60 minutes almost
  everywhere; 30 on Lord Howe Island; 20/40/45-minute deltas have
  existed historically. No zone applies a 3-minute seasonal step, so
  no correct transition arithmetic yields the reported loss.
- **NTP is DST-blind.** NTP distributes UTC; a transition cannot move
  an NTP-synchronized clock. Daemons *slew* small offsets (chrony
  reported ~1 ms here) and *step* (jump) once an offset exceeds a
  configured threshold (sub-second to seconds, deployment config) —
  an accumulated multi-minute offset lands as one visible jump at the
  first successful sync. Leap-second smearing (Google/AWS/Meta) is a
  leap-second mechanism worth ≤ ~0.5 s and does not apply to DST.
- **Leap seconds cannot explain minutes.** No leap second has been
  inserted since 2016-12-31; IERS Bulletin C 72 (2026-07-06) confirms
  none at the end of December 2026 and `UTC−TAI = −37 s` unchanged
  since 2017-01-01. A leap second is 1 s by construction anyway.
- **Free-running clocks drift at ppm rates.** Quartz oscillators are
  specified in parts per million: a *healthy* host oscillator (this
  one, under chrony discipline) still runs **12.623 ppm fast** —
  ~1.1 s/day, ~33 s/month if sync were removed. Consumer 32.768 kHz
  crystals spec ±20 ppm at 25 °C with parabolic temperature
  sensitivity and ±1–5 ppm/year aging; 50–150 ppm is normal for a
  phone in the field (pockets, dashboards, cars). **100 ppm ≈ 8.6
  s/day ≈ 4.3 min/month.** Minutes of drift require only weeks of
  free-run.

## Local evidence (this host, 2026-11-02/03)

Zone `America/New_York`; the host was up across the transition
(uptime 1 day 1:51 at the time of sampling).

The fallback, per the installed tzdata (`zdump -v`):

```
America/New_York  Sun Nov  1 05:59:59 2026 UT = Sun Nov  1 01:59:59 2026 EDT isdst=1 gmtoff=-14400
America/New_York  Sun Nov  1 06:00:00 2026 UT = Sun Nov  1 01:00:00 2026 EST isdst=0 gmtoff=-18000
```

One second of UT; the local rendering falls back exactly 60 minutes.
The epoch never steps at a transition.

Sync posture (`chronyc tracking`, stratum 3):

```
System time     : 0.000592634 seconds fast of NTP time
Last offset     : +0.000306501 seconds
Frequency       : 12.623 ppm fast
```

The RTC agrees with system time to the second (sampled thrice 20 s
apart; the kernel's 11-minute discipline mirrors the synced system
clock onto the RTC) — the healthy posture: with sync, both clocks
agree; the 12.623 ppm rate error is being continuously corrected,
invisible to users.

## Claim A — "3 minutes lost at the DST change"

**Verdict: the observation may be real; the attribution is wrong.**
No standards-compliant mechanism — DST offset change, NTP, leap
second — produces a 3-minute step at a transition. What the reporter
almost certainly saw was a *correction*, discovered at the transition
because that is when people compare clocks against references.
Ranked causes:

1. **Drift + step at first resync** (most likely): the device had
   free-run drifted ~3 minutes; a reboot/reconnect/resync (or manual
   check prompted by the change) stepped it back. The step is real
   and visible; the transition is only the moment of discovery.
   Three minutes is ~9 days at 20 ppm, ~2 days at 100 ppm — well
   within a sync outage window.
2. **Observation bias**: "set your clocks" is news at every fallback;
   pre-existing error gets *noticed* then. Baseline drift that
   nobody looked at for months becomes "lost at the change."
3. **Repeated-hour ambiguity**: 01:00–01:59 local occurred twice on
   Nov 1; local timestamps taken inside that hour without an offset
   are ambiguous (which pass?). Comparing records across the hour can
   *look* like loss or gain to a reader who forgets the repeat. This
   is the one genuine integrity hazard a transition creates — an
   ambiguity in local renderings, not a loss of epoch time. (ISO 8601
   with offset, or an epoch, disambiguates; `docs/03`'s text-log
   marker discipline is the same rule.)
4. Excluded by arithmetic: stale tzdata applying the transition on
   the wrong date (hour-scale, not minute-scale), local-time-RTC /
   dual-boot misconfiguration (hour-scale), smear/step mixing
   (sub-second), leap seconds (1 s max, none since 2016).

The kernel of truth in the claim: transitions create *ambiguity* in
wall-clock renderings and are *moments of clock attention* — both
real, neither a minutes-scale loss of time.

## Claim B — "older phones, not syncing, severe drift"

**Verdict: valid, well-understood, and quantifiable.** Free-run drift
is oscillator physics (above): a phone left unsynced for a month at
50–150 ppm is 2–13 minutes off — the claim's "severe" is the expected
behavior, not an anomaly. Why old phones stop syncing:

1. **Carrier time (NITZ) loss with network retirements** — 2G/3G
   sunsets remove the primary sync path from exactly the old phones
   that relied on it; off-network, they free-run.
2. **NTP reachability** — UDP 123 is filtered on many captive/public
   networks; vendor NTP pools are unreachable when DNS is broken.
3. **The TLS lockout cascade** — a wrong clock fails certificate
   validation, which blocks HTTPS-based time sync too: the error that
   needs sync prevents getting it. Devices deadlock wrong.
4. **Power path** — deep discharge resets the phone's RTC to its
   build epoch (1970/2000): reported as "time gone crazy," a reset
   rather than drift, same population.
5. **GPS time on old firmware** — the GPS week-1024 rollover (April
   2019) shifted devices by 19.6 years; the next rollover lands in
   **2038**, the same year as the Unix wrap.

## Why this matters to HOT

Both anecdotes are small-scale rehearsals of this program's problem
family — **a bounded counter plus an unsynchronized clock equals
ambiguous time**:

- **F2** (`docs/02`): NTP's own era rollover (2036) is disambiguated
  by clients only when their system clock is already right — the
  audit's guarantee (`docs/01` item 8, the time-sync client; item 4
  in the older numbering that `docs/02` F2 cites). Claim B's
  free-running phones are exactly the clients that would resolve to
  the *wrong* NTP era.
- **Q5** (`docs/06`): a dead or drifted RTC at cold boot is why the
  persisted era hint and the refusal policy exist (`docs/03`). The
  3-minute anecdote is the pre-wrap, benign version of "the clock
  cannot be trusted to pick an era" — after 2038 it stops being
  benign, which is the whole program.
- **Monitoring** (`docs/05`): "era hint vs clock disagreement at
  boot" is the alertable form of "my phone lost 3 minutes." A
  possible follow-up this investigation surfaces (recorded here,
  non-normative): a *mid-run* clock step (resync correction) is not
  currently an alert trigger — only boot-time disagreement is. A
  fleet stepping clocks is a fleet that was free-running; that is
  drift telemetry available for free from the daemons.
- **docs/11**: the drifted, unresolvable old phone is the artifact
  program's UNKNOWN population — A4-or-contain by operator decision,
  i.e. F4's future work list.
- **The policy contrast**: `docs/03`'s `hot_to_32` output policies
  (`HOT_WRAP`/`HOT_SATURATE`/`HOT_ERROR`) are what it looks like when
  someone *decides in advance* what to do when time does not fit.
  The anecdotes are what happens when nobody did.

## Limitations

- Anecdotes are unverifiable at the source; this analysis bounds the
  causes, it cannot confirm which occurred.
- Single-host evidence; incidence rates would need fleet telemetry
  (chrony/NITZ logs across the fleet, pre/post-transition).
- Phone time architecture is vendor-specific (NTP/NITZ/GPS mix,
  proprietary smoothing); the cause taxonomy is generic, not
  exhaustive.

Input captured; investigation complete. `tangential-anomalies.txt`
is retained verbatim as provenance.
