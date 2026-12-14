<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# HOT — NTP era rollover (T9)

NTP era 0 wraps at **2036-02-07T06:28:16Z** (Unix 2085978496). This is a
32-bit NTP timestamp era-ambiguity problem (wrong era lock), distinct
from the 2038 signed-32-bit Unix `time_t` overflow.

## HOT contract (already in force)

- Bare 32-bit-second values are ambiguous across era boundaries.
  `hot_from_32_bounded()` / declared-era conversion MUST be used; on
  ambiguity return `HOT_EAMBIGUOUS` (never guess) (`docs/03` R4).
- True 64-bit times are represented as HOT 64-bit words (`hot_from_64`).
- Boot/era-hint disagreement is a loud G3 signal, not auto-corrected
  (`docs/05`, `docs/14`).

## In-repo drills (QEMU images, no host clock changes)

```sh
make ntp-drill   # HOT contract + QEMU RTC observe
make ntp-t9      # real chrony server+client QEMU test
```

`tests/ntp_era_drill.c` proves the HOT-relevant behavior:
- 64-bit times across 2036-02-07T06:28:16Z round-trip and preserve order.
- Ambiguous 32-bit value without unique bounds -> `HOT_EAMBIGUOUS`.
- Declared bounds around the rollover resolve deterministically.
- Wrong bounds / dead-RTC analog -> `HOT_EAMBIGUOUS` (no guessed output).

`tests/ntp_era_observe.c` is a QEMU RTC-boot observer (like the T1
GameDay harness): booted at 2036-02-07T06:28:15Z it verifies the
observed clock is a sane 64-bit pre-2038 time and HOT classification is
correct.

`scripts/ntp-t9-server-client.sh` runs a real NTP server+client test in
QEMU images (Alpine minirootfs + chrony 4.9, virtio-net socket netdev):
- **Server VM**: boots at 2036-02-07T06:28:10Z, runs `chronyd` serving
  local stratum-8 time (`local stratum 8`, `allow 10.0.2.0/24`).
- **Client VM (correct RTC, 2036)**: `chronyd -Q` queries the server and
  measures offset (observed: `System clock wrong by 5.179592 seconds`
  from boot latency, rc=0) — NTP exchange succeeds at the 2036 era.
- **Client VM (dead/wrong RTC, 2020)**: `chronyd -Q` reports
  `System clock wrong by 508141697.958647 seconds (ignored)` — loud, no
  silent wrong lock.
- **Client VM (dead/epoch RTC, 1970)**: `chronyd -Q` reports
  `System clock wrong by 2085978496.979524 seconds (ignored)` — loud, no
  silent wrong lock (the NTP-era-ambiguity danger case).

## Evidence (QEMU, chrony 4.9, 2026-12-14)

Real chrony server+client NTP exchange over virtio-net socket netdev:
- correct RTC (2036): client measured server offset ~5.18s (boot-latency
  delta) via `chronyd -Q` (rc=0) — server+client NTP worked at the 2036
  era boundary.
- dead/wrong RTC (2020): `System clock wrong by 508141697.958647 seconds
  (ignored)` — loud, no silent wrong lock.
- dead/epoch RTC (1970, era-ambiguity case): `System clock wrong by
  2085978496.979524 seconds (ignored)` — loud, no silent wrong lock.

## Remaining operational validation

1. **timesyncd**: not covered by this harness (no systemd image). Test on
   a systemd-based image/VM with the same 2036 RTC cases.
2. **OpenBSD ntpd / busybox ntpd** (deployed daemons): confirm 2036-era
   behavior on representative images (dada/modem use these; configs not
   changed by HOT).
3. **Stepping/slew**: `chronyd -Q` is one-shot measurement (proves
   exchange + loud wrong-clock detection). A full normal-daemon step/slew
   test across the rollover with makestep policy is still useful evidence.
4. **NTP-consuming code paths** (other ByteWheel products): audit to
   ensure 64-bit-safe timestamps and declared era bounds for 32-bit NTP
   seconds; no guessing.
5. Record evidence alongside GameDay records.

No HOT encoding change is required for NTP; the gap is
integration/validation/ops.
