/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

/* T9 NTP era-rollover clock observation (docs/04 T9, docs/16).
 * Run inside a VM/QEMU booted around 2036-02-07T06:28:16Z
 * (Unix 2085978496, NTP era 0->1 boundary). Verifies the system
 * clock is observed as a sane 64-bit time and HOT classification is
 * correct (pre-2038, so no Y2038 compat tag). */

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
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
    if (cond) printf("ok   %s\n", name);
    else { printf("FAIL %s\n", name); fails++; }
}

static const int64_t NTP_ERA1_UNIX = INT64_C(2085978496);

int main(void)
{
    time_t now = time(NULL);
    int64_t sec = (int64_t)now;
    hot_time_t w = hot_from_64(sec);
    uint32_t low32;
    int32_t legacy;
    hot_time_t w2;

    printf("ntp-era: observed time_t=%lld (0x%016llx)\n",
           (long long)sec, (unsigned long long)(uint64_t)sec);

    /* Expect to be near the 2036 NTP era rollover. */
    if (sec < NTP_ERA1_UNIX - 3600 || sec > NTP_ERA1_UNIX + 86400) {
        printf("ntp-era: SKIP (clock not near 2036-02-07T06:28:16Z; boot with -rtc base=2036-02-07T06:28:15Z)\n");
#ifdef __linux__
        if (getpid() == 1) { reboot(LINUX_REBOOT_CMD_POWER_OFF); }
#endif
        return 0;
    }

    check("observed time near NTP era rollover", sec >= NTP_ERA1_UNIX - 5);
    check("hot_from_64 round-trips observed second", hot_seconds(w) == sec);
    check("pre-2038: not compat-tagged", !hot_is_compat(w));
    check("pre-2038: hot_to_32 succeeds", hot_to_32(sec, HOT_ERROR, &legacy) == 0);

    low32 = (uint32_t)((uint64_t)sec & 0xffffffffu);
    memcpy(&legacy, &low32, sizeof legacy);
    w2 = hot_from_32(legacy, hot_era_of(w));
    check("32-bit legacy reading recovers true second with declared era",
          hot_seconds(w2) == sec);

    printf("ntp-era: legacy32=%" PRId32 " era=%u -> %lld\n",
           legacy, (unsigned)hot_era_of(w), (long long)hot_seconds(w2));

    if (fails == 0) {
        printf("NTP ERA OBSERVE PASS\n");
#ifdef __linux__
        if (getpid() == 1) { reboot(LINUX_REBOOT_CMD_POWER_OFF); }
#endif
        return 0;
    }
    printf("NTP ERA OBSERVE FAIL: %d\n", fails);
#ifdef __linux__
    if (getpid() == 1) { reboot(LINUX_REBOOT_CMD_POWER_OFF); }
#endif
    return 1;
}
