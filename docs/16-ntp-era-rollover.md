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

## Evidence (QEMU, 2026-12-14)

All tests use QEMU images only (no host clock changes). Server: chronyd
4.9 (Alpine) serving local stratum-8 time at 2036-02-07T06:28:10Z over
virtio-net socket netdev.

### chrony 4.9 server+client (`scripts/ntp-t9-server-client.sh`, `make ntp-t9`)
- correct RTC (2036): client `chronyd -Q` measured server offset ~5.18s
  (boot-latency delta), rc=0 — NTP exchange worked at 2036 era boundary.
- dead/wrong RTC (2020): `System clock wrong by 508141697.958647 seconds
  (ignored)` — loud, no silent wrong lock.
- dead/epoch RTC (1970, era-ambiguity case): `System clock wrong by
  2085978496.979524 seconds (ignored)` — loud, no silent wrong lock.

### chrony 4.9 normal step/slew (`scripts/ntp-t9-stepslew.sh`, `make ntp-t9-stepslew`)
- correct RTC (2036): chronyd synced normally (`Reference ID 10.0.2.1`,
  `Leap status: Normal`), clock near 2036.
- dead RTC (2020): chronyd stepped to correct 2036 time (resync correct),
  `Leap status: Normal`. No silent wrong lock.
- dead/epoch RTC (1970): chronyd stepped to correct 2036 time (resync
  correct), `Leap status: Normal`. No silent wrong lock.

### busybox ntpd (`scripts/ntp-t9-busybox.sh`, `make ntp-t9-busybox`)
- correct RTC (2036): `offset:+6.64s` then `setting time to 2036-02-07
  06:28:24 UTC (offset +6.642439s)`, rc=0.
- dead RTC (2020): `setting time to 2036-02-07 06:28:25 UTC (offset
  +508141698.329016s)`, rc=0 — resync correct.
- dead/epoch RTC (1970): `setting time to 2036-02-07 06:28:25 UTC
  (offset +2085978496.832412s)`, rc=0 — resync correct. No silent wrong lock.

### portable-openntpd / OpenBSD ntpd lineage (`scripts/ntp-t9-openntpd.sh`, `make ntp-t9-openntpd`)
- correct RTC (2036): peer valid, replies received (small offset), clock
  near 2036.
- dead RTC (2020): `set local clock to Thu Feb  7 06:28:28 UTC 2036
  (offset 508141698.339151s)` — resync correct.
- dead/epoch RTC (1970): `set local clock to Thu Feb  7 06:28:27 UTC 2036
  (offset 2085978497.074347s)` — resync correct. No silent wrong lock.
- Note: portable-openntpd requires `trusted` server (or constraints) to
  set time; without it, it queries but refuses to adjust (loud refusal).
  Harness uses `server 10.0.2.1 trusted`.

### systemd-timesyncd / Fedora 41 (`scripts/ntp-t9-fedora-timesyncd.sh`, `make ntp-t9-fedora`)
- correct RTC (2036): timesyncd sent NTP request to 10.0.2.1 but rejected
  reply with **`Invalid reply, returned times before epoch. Ignoring.`**
  (Packet count 0, not synchronized). Loud rejection (no silent wrong
  lock) but **failed to resync**.
- **Root cause (confirmed, systemd main as of 2026-12-14):**
  `src/timesync/timesyncd-manager.c` rejects replies when
  `be32toh(ntpmsg.recv_time.sec) < TIME_EPOCH + OFFSET_1900_1970` (i.e.
  NTP seconds < 1970 in era 0). At the 2036 NTP era rollover the 32-bit
  NTP seconds field wraps to small values (valid era 1), so the check
  misclassifies them as pre-epoch. No era disambiguation is applied.
- **Impact:** systemd-timesyncd cannot sync across the 2036 NTP era
  rollover (fails loud; no silent wrong lock). Same server/time accepted
  by chrony, busybox ntpd, and portable-openntpd.
- **Mitigation/workaround:** use chrony or openntpd on systems that must
  survive 2036 rollover; track systemd upstream fix (era-aware NTP
  timestamp validation) and retest with fixed version.

## Remaining operational validation

1. **systemd-timesyncd upstream fix/retest**: root cause confirmed in
   systemd main (`timesyncd-manager.c` hardcodes NTP-era-0 epoch check;
   2036 era-1 seconds wrap small and are rejected as "before epoch").
   Track upstream fix (era-aware validation) and retest fixed systemd.
   Mitigation: prefer chrony/openntpd on 2036-exposed hosts until fixed.
2. **OpenBSD ntpd (base)**: portable-openntpd (same lineage) passes all
   3 cases (see evidence). The OpenBSD 7.7 miniroot harness
   (`scripts/ntp-t9-openbsd.sh`) proves OpenBSD boots at 2036 RTC and
   gives a serial-automation path; a full base-`ntpd` sync test still needs
   an installed OpenBSD image (autoinstall) because miniroot lacks ntpd.
3. **NTP-consuming code paths** (other ByteWheel products): audit to
   ensure 64-bit-safe timestamps and declared era bounds for 32-bit NTP
   seconds; no guessing. (Initial scan of ByteWheel tree found no
   in-house NTP timestamp wire parsing/encoding outside HOT/venvs/chroots.)
4. **Record evidence** alongside GameDay records; keep harnesses in CI
   where QEMU is available.

Completed by these QEMU harnesses: chrony server+client exchange,
chrony normal step/slew, busybox ntpd step (modem class),
portable-openntpd step (OpenBSD ntpd lineage), Fedora timesyncd probe
(finding recorded), OpenBSD 7.7 2036-RTC boot proof.

No HOT encoding change is required for NTP; the gap is
integration/validation/ops.
