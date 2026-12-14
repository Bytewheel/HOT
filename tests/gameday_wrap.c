/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

/* Stage 7 / T1 GameDay harness (docs/04): runs at (or around) the
 * 2038-01-19T03:14:07Z wrap. It reads the real system clock and
 * verifies the HOT compat-layer classification against the observed
 * time. Intended to be run under libfaketime or inside a QEMU VM
 * whose RTC is set to the wrap (scripts/gameday.sh). */

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/reboot.h>
#include <linux/reboot.h>
#endif

#include "hot/time.h"

static int fails = 0;

static void check(const char *name, int cond)
{
    if (cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        fails++;
    }
}

int main(int argc, char **argv)
{
    int64_t sec;
    hot_time_t w;
    uint32_t era;
    int compat;
    int64_t out_sec;
    uint32_t low32;
    int32_t legacy;
    int64_t legacy_sec;

    if (argc > 1) {
        char *end = NULL;
        errno = 0;
        sec = (int64_t)strtoll(argv[1], &end, 10);
        if (errno != 0 || end == argv[1] || *end != '\0') {
            fprintf(stderr, "gameday: bad epoch seconds: %s\n", argv[1]);
            return 2;
        }
        printf("gameday: simulated time_t=%lld (0x%016llx)\n",
               (long long)sec, (unsigned long long)(uint64_t)sec);
    } else {
        time_t now = time(NULL);
        sec = (int64_t)now;
        printf("gameday: observed time_t=%lld (0x%016llx)\n",
               (long long)sec, (unsigned long long)(uint64_t)sec);
    }

    /* No-arg mode on a normal (pre-wrap) clock: SKIP safely. */
    if (argc <= 1 && sec < (int64_t)2147483648LL) {
        printf("gameday: SKIP (clock is pre-2038; run via scripts/gameday.sh)\n");
        return 0;
    }

    w = hot_from_64(sec);
    era = hot_era_of(w);
    compat = hot_is_compat(w) ? 1 : 0;
    printf("gameday: era=%u compat=%d\n", (unsigned)era, compat);

    out_sec = hot_seconds(w);
    check("hot_seconds round-trips the observed second", out_sec == sec);

    if (sec > (int64_t)INT32_MAX) {
        /* Post signed-32-bit boundary: a true 64-bit reading is still a
         * plain 64-bit value (NOT compat-tagged). The compat tag marks
         * values derived from a 32-bit clock/source. */
        int32_t out32 = 0;
        check("post-wrap: 64-bit reading is not compat-tagged", !hot_is_compat(w));
        check("post-wrap: hot_to_32(ERROR) refuses (cannot fit signed 32-bit)",
              hot_to_32(sec, HOT_ERROR, &out32) == HOT_ERANGE);
        check("post-wrap: hot_to_32(SATURATE) clamps to INT32_MAX",
              hot_to_32(sec, HOT_SATURATE, &out32) == 0 && out32 == INT32_MAX);
        check("post-wrap: hot_to_32(WRAP) gives wrapped legacy value",
              hot_to_32(sec, HOT_WRAP, &out32) == 0);

        /* A 32-bit legacy sensor at the same instant wraps. The HOT
         * layer tags it and (with the known era) recovers the true time. */
        low32 = (uint32_t)((uint64_t)sec & 0xffffffffu);
        memcpy(&legacy, &low32, sizeof legacy);
        {
            hot_time_t w2 = hot_from_32(legacy, era);
            legacy_sec = hot_seconds(w2);
            check("post-wrap: legacy 32-bit reading is tagged compat",
                  hot_is_compat(w2));
            check("post-wrap: legacy 32-bit reading round-trips via era",
                  legacy_sec == sec);
            check("post-wrap: HOT_WRAP output matches legacy sensor reading",
                  out32 == legacy);
            printf("gameday: legacy32=%" PRId32 " -> tagged 0x%016" PRIx64 " -> %lld\n",
                   legacy, (uint64_t)w2, (long long)legacy_sec);
        }
        /* On a 64-bit-time_t system, hot_compat_active() stays 0 (the
         * system clock itself is 64-bit). On a 32-bit system it flips. */
        if (argc <= 1) {
            if (sizeof(time_t) >= 8)
                check("post-wrap: hot_compat_active() == 0 on 64-bit-time_t system",
                      hot_compat_active() == 0);
            else
                check("post-wrap: hot_compat_active() == 1 on 32-bit-time_t system (G3)",
                      hot_compat_active() == 1);
        }
    } else {
        /* Pre-wrap / boundary: 64-bit and 32-bit agree. */
        int32_t out32 = 0;
        low32 = (uint32_t)((uint64_t)sec & 0xffffffffu);
        memcpy(&legacy, &low32, sizeof legacy);
        check("pre-wrap: 64-bit reading is not compat-tagged", !hot_is_compat(w));
        check("pre-wrap: hot_to_32(ERROR) succeeds (fits signed 32-bit)",
              hot_to_32(sec, HOT_ERROR, &out32) == 0 && out32 == legacy);
        {
            hot_time_t w2 = hot_from_32(legacy, era);
            legacy_sec = hot_seconds(w2);
            check("pre-wrap: 32-bit reading matches 64-bit second",
                  legacy_sec == sec);
            printf("gameday: legacy32=%" PRId32 " -> 0x%016" PRIx64 " -> %lld\n",
                   legacy, (uint64_t)w2, (long long)legacy_sec);
        }
    }

    if (fails == 0) {
        printf("GAMEDAY PASS: wrap classification correct at observed time\n");
#ifdef __linux__
        if (getpid() == 1) { reboot(LINUX_REBOOT_CMD_POWER_OFF); }
#endif
        return 0;
    }
    printf("GAMEDAY FAIL: %d check(s) failed\n", fails);
#ifdef __linux__
    if (getpid() == 1) { reboot(LINUX_REBOOT_CMD_POWER_OFF); }
#endif
    return 1;
}
