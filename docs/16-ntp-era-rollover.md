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

## In-repo drill

```sh
make ntp-drill
# or: NTP_T9_HOSTS="dada modem" bash scripts/ntp-era-drill.sh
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

## Remaining operational validation (T9 full)

The in-repo drill does not replace a real NTP daemon rollover test.
Still required on representative images/hosts:

1. Run chrony/timesyncd across 2036-02-07T06:28:16Z with correct RTC:
   resync correct.
2. Run with dead/wrong RTC or wrong era hint: loud failure / hold for
   operator, never a silent wrong lock (`docs/04` T9).
3. Audit any ByteWheel NTP-consuming code paths to ensure they store/emit
   64-bit-safe times and use declared era bounds for 32-bit NTP seconds.
4. Record evidence (image, NTP config, logs, pass/fail) alongside GameDay
   records.

No HOT encoding change is required for NTP; the gap is
integration/validation/ops.
