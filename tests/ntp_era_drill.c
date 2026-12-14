/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

/* Stage 7/T9 NTP era-rollover drill (docs/00, docs/04 T9, docs/05).
 * NTP era 0 wraps at 2036-02-07T06:28:16Z (Unix 2085978496). This
 * drill proves the HOT-relevant contract: 32-bit-second timestamps
 * around the NTP era rollover are resolved only with declared
 * era/bounds and never guessed. A wrong or missing bound fails loud
 * (HOT_EAMBIGUOUS), which is the safe analog of "dead RTC / wrong
 * NTP era lock -> loud failure, never silent wrong lock". */

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hot/time.h"

static int fails = 0;

static void check(const char *name, int cond)
{
    if (cond) printf("ok   %s\n", name);
    else { printf("FAIL %s\n", name); fails++; }
}

/* NTP era-1 base as a Unix second (2036-02-07T06:28:16Z). */
static const int64_t NTP_ERA1_UNIX = INT64_C(2085978496);

int main(void)
{
    /* Model an NTP-derived Unix second near the rollover as a HOT
     * 64-bit value: these are unambiguous true times. */
    {
        int64_t pre = NTP_ERA1_UNIX - 1;  /* 2036-02-07T06:28:15Z */
        int64_t at  = NTP_ERA1_UNIX;      /* 2036-02-07T06:28:16Z */
        hot_time_t wpre = hot_from_64(pre);
        hot_time_t wat = hot_from_64(at);
        check("pre-rollover 64-bit time round-trips", hot_seconds(wpre) == pre);
        check("rollover 64-bit time round-trips", hot_seconds(wat) == at);
        check("pre-rollover is not compat-tagged", !hot_is_compat(wpre));
        check("rollover is not compat-tagged", !hot_is_compat(wat));
        check("ordering preserved across NTP era boundary", hot_seconds(wpre) < hot_seconds(wat));
    }

    /* A bare 32-bit legacy reading that could belong to different eras
     * MUST NOT be guessed without bounds (R4). */
    {
        hot_time_t out;
        int rc = hot_from_32_bounded((int32_t)100, 0, INT64_C(8589934592), &out);
        check("ambiguous 32-bit value without unique bounds -> HOT_EAMBIGUOUS", rc == HOT_EAMBIGUOUS);
    }

    /* With declared bounds around the 2036 rollover, a 32-bit reading
     * resolves deterministically. Use the low 32 bits of the Unix
     * second as the legacy sensor reading (the post-2038-wrap form). */
    {
        int64_t target = NTP_ERA1_UNIX; /* 2085978496 */
        uint32_t low32 = (uint32_t)((uint64_t)target & 0xffffffffu);
        int32_t legacy;
        hot_time_t out;
        int rc;
        memcpy(&legacy, &low32, sizeof legacy);
        /* Bounds tightly around the NTP rollover window. */
        rc = hot_from_32_bounded(legacy, NTP_ERA1_UNIX - 3600, NTP_ERA1_UNIX + 3600, &out);
        check("bounded resolution near NTP rollover succeeds", rc == 0);
        if (rc == 0) {
            check("bounded resolution recovers true Unix second", hot_seconds(out) == target);
            check("resolved word is tagged compat (legacy source)", hot_is_compat(out));
        }
    }

    /* Dead-RTC / wrong-era-hint analog: bounds that do NOT contain the
     * true instant must fail loud, never silently map to wrong time. */
    {
        int64_t target = NTP_ERA1_UNIX;
        uint32_t low32 = (uint32_t)((uint64_t)target & 0xffffffffu);
        int32_t legacy;
        hot_time_t out = (hot_time_t)0xdeadbeef;
        int rc;
        memcpy(&legacy, &low32, sizeof legacy);
        /* Wrong bounds (a decade too early) */
        rc = hot_from_32_bounded(legacy, INT64_C(1700000000), INT64_C(1800000000), &out);
        check("wrong bounds (dead-RTC/wrong-era analog) -> HOT_EAMBIGUOUS", rc == HOT_EAMBIGUOUS);
        check("output not guessed on ambiguous/wrong-bounded failure", out == (hot_time_t)0xdeadbeef);
    }

    /* Same for a pre-rollover instant: bounded resolution works. */
    {
        int64_t target = NTP_ERA1_UNIX - 1;
        uint32_t low32 = (uint32_t)((uint64_t)target & 0xffffffffu);
        int32_t legacy;
        hot_time_t out;
        int rc;
        memcpy(&legacy, &low32, sizeof legacy);
        rc = hot_from_32_bounded(legacy, NTP_ERA1_UNIX - 3600, NTP_ERA1_UNIX + 3600, &out);
        check("bounded pre-rollover resolution succeeds", rc == 0);
        if (rc == 0) check("bounded pre-rollover recovers true second", hot_seconds(out) == target);
    }

    if (fails == 0) {
        printf("NTP ERA DRILL PASS\n");
        return 0;
    }
    printf("NTP ERA DRILL FAIL: %d\n", fails);
    return 1;
}
