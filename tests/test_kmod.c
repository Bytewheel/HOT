/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * T17 (V-B3, docs/10-kernel-time.md): the kmod ABI rig. The dual-mode
 * header include/hot/kmod.h and the pure core kmod/hot_time_core.c
 * compile here as plain userspace -- mirroring tests/test_rungs.c'
 * direct-source linking -- with src/hot.c linked in for the era
 * cross-check against the library (item 7). The same source runs on
 * x86_64 and on i686 via -m32 (scripts/ci.sh): one ABI, byte-identical
 * on both legs (K2). Every docs/10 worked example is verified
 * byte-exact -- the R12 lesson, applied to an ABI.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hot/kmod.h"
#include "hot/time.h"

/* Item 2: payload layouts are normative (docs/10 ABI table, K2/K6) --
 * static-asserted so any layout change fails the build on this leg. */
_Static_assert(sizeof(struct hot_timeval32) == 8,
               "hot_timeval32 must be 8 bytes (docs/10 ABI table)");
_Static_assert(offsetof(struct hot_timeval32, tv_sec) == 0,
               "hot_timeval32.tv_sec at offset 0");
_Static_assert(offsetof(struct hot_timeval32, tv_usec) == 4,
               "hot_timeval32.tv_usec at offset 4");

_Static_assert(sizeof(struct hot_timespec64) == 16,
               "hot_timespec64 must be 16 bytes");
_Static_assert(offsetof(struct hot_timespec64, tv_sec) == 0,
               "hot_timespec64.tv_sec at offset 0");
_Static_assert(offsetof(struct hot_timespec64, tv_nsec) == 8,
               "hot_timespec64.tv_nsec at offset 8");

_Static_assert(sizeof(struct hot_status64) == 24,
               "hot_status64 must be 24 bytes");
_Static_assert(offsetof(struct hot_status64, now_sec) == 0,
               "hot_status64.now_sec at offset 0");
_Static_assert(offsetof(struct hot_status64, era) == 8,
               "hot_status64.era at offset 8");
_Static_assert(offsetof(struct hot_status64, width) == 12,
               "hot_status64.width at offset 12");
_Static_assert(offsetof(struct hot_status64, compat) == 16,
               "hot_status64.compat at offset 16");
_Static_assert(offsetof(struct hot_status64, reserved) == 20,
               "hot_status64.reserved at offset 20");

/* Item 1: command values, computed via the macros (K3: never
 * hand-written) and checked against the docs/10 worked numbers. The
 * numeric values are Linux _IOR encoding; the constants are normative
 * there. On other OSes _IOR encoding differs, so only the macro
 * computation (the header) is exercised, not the Linux numeric value. */
#ifdef __linux__
_Static_assert(HOT_TIME_IOC_GET32 == 0x80084801u,
               "HOT_TIME_IOC_GET32 = 0x80084801 (docs/10)");
_Static_assert(HOT_TIME_IOC_GET64 == 0x80104802u,
               "HOT_TIME_IOC_GET64 = 0x80104802 (docs/10)");
_Static_assert(HOT_TIME_IOC_GETSTATUS == 0x80184803u,
               "HOT_TIME_IOC_GETSTATUS = 0x80184803 (docs/10)");
#endif

static int fails = 0;
static int checks = 0;

static void check(int cond, const char *what)
{
    checks++;
    if (cond)
        printf("ok   %s\n", what);
    else {
        printf("FAIL %s\n", what);
        fails++;
    }
}

/* One docs/10 worked status row at one width: GETSTATUS fields per K4
 * (R2 era, docs/03 compat formula, reserved written zero), the read()
 * line byte-exact, and the two surfaces agreeing field-for-field. */
static int status_row_ok(int64_t sec, uint32_t width, uint32_t era,
                         uint32_t compat, const char *line_expect)
{
    struct hot_status64 st;
    char line[HOTK_STATUS_LINE_MAX];
    size_t len = 0;
    unsigned int c = 9, e = 9, w = 9;

    if (hotk_status(sec, width, &st) != HOTK_OK)
        return 0;
    if (st.now_sec != sec || st.era != era || st.width != width
        || st.compat != compat || st.reserved != 0u)
        return 0;
    if (hotk_status_line(&st, line, sizeof line, &len) != HOTK_OK)
        return 0;
    if (strcmp(line, line_expect) != 0 || len != strlen(line_expect))
        return 0;
    if (sscanf(line, "compat=%u era=%u width=%u", &c, &e, &w) != 3)
        return 0;
    return c == st.compat && e == st.era && w == st.width;
}

int main(void)
{
    struct hot_timeval32 v;
    struct hot_timespec64 t;
    struct hot_status64 st;

    puts("== T17: command values (docs/10 worked examples) ==");
    check(HOT_TIME_IOC_GET32 == 0x80084801u,
          "GET32 command value 0x80084801");
    check(HOT_TIME_IOC_GET64 == 0x80104802u,
          "GET64 command value 0x80104802");
    check(HOT_TIME_IOC_GETSTATUS == 0x80184803u,
          "GETSTATUS command value 0x80184803");

    puts("== T17: GET32 -- the B3 template (refuse, never truncate) ==");
    check(hotk_get32(INT64_C(2147483647), INT64_C(500000000), &v) == HOTK_OK
              && v.tv_sec == INT32_C(2147483647) && v.tv_usec == 500000,
          "GET32 2038-01-19T03:14:07.5: success, tv_usec = 500000");
    check(hotk_get32(INT64_C(2147483647), INT64_C(999999999), &v) == HOTK_OK
              && v.tv_sec == INT32_C(2147483647) && v.tv_usec == 999999,
          "GET32 0x7FFFFFFF + 999999999 ns: ns-to-us truncation, "
          "tv_usec = 999999");
    {
        struct hot_timeval32 sent, ref;

        memset(&sent, 0xA5, sizeof sent);
        ref = sent;
        check(hotk_get32(INT64_C(2147483648), 0, &sent) == HOTK_EOVERFLOW
                  && memcmp(&sent, &ref, sizeof sent) == 0,
              "GET32 0x80000000: HOTK_EOVERFLOW, pre-filled buffer "
              "proven untouched");
    }
    check(hotk_get32(INT64_C(-1), INT64_C(999999999), &v) == HOTK_OK
              && v.tv_sec == -1 && v.tv_usec == 999999,
          "GET32 1969-12-31T23:59:59.999999999: negative tv_sec succeeds");
    check(hotk_get32(INT64_C(4294967296), 0, &v) == HOTK_EOVERFLOW
              && hotk_get32(INT64_C(-2147483649), 0, &v) == HOTK_EOVERFLOW,
          "GET32 beyond both s32 bounds: HOTK_EOVERFLOW, never truncate "
          "or wrap (K5)");

    puts("== T17: GET64 -- the widened replacement ==");
    check(hotk_get64(INT64_C(2147483648), INT64_C(123456789), &t) == HOTK_OK
              && t.tv_sec == INT64_C(2147483648)
              && t.tv_nsec == INT64_C(123456789),
          "GET64 round-trip across the wrap (docs/10 worked example)");
    check(hotk_get64(INT64_C(-1), INT64_C(999999999), &t) == HOTK_OK
              && t.tv_sec == -1 && t.tv_nsec == INT64_C(999999999),
          "GET64 negative second: exact, no wrap");
    check(hotk_get64(0, 0, &t) == HOTK_OK && t.tv_sec == 0
              && t.tv_nsec == 0
              && hotk_get64(0, INT64_C(999999999), &t) == HOTK_OK
              && t.tv_nsec == INT64_C(999999999),
          "GET64 canonical tv_nsec bounds 0 and 999999999 accepted");
    check(hotk_get64(0, INT64_C(1000000000), &t) == HOTK_ERANGE
              && hotk_get64(0, -1, &t) == HOTK_ERANGE,
          "GET64 unnormalized nsec (1e9, negative): HOTK_ERANGE (K5)");

    puts("== T17: status mirror and read() line (K4) ==");
    check(status_row_ok(INT64_C(0), 64u, 0u, 0u,
                        "compat=0 era=0 width=64\n"),
          "status 1970-01-01T00:00:00Z width 64: compat=0 era=0 width=64");
    check(status_row_ok(INT64_C(0), 32u, 0u, 0u,
                        "compat=0 era=0 width=32\n"),
          "status 1970-01-01T00:00:00Z width 32: compat=0 era=0 width=32");
    check(status_row_ok(INT64_C(2147483647), 64u, 0u, 0u,
                        "compat=0 era=0 width=64\n"),
          "status 2038-01-19T03:14:07Z width 64: compat=0 era=0 width=64");
    check(status_row_ok(INT64_C(2147483647), 32u, 0u, 1u,
                        "compat=1 era=0 width=32\n"),
          "status 2038-01-19T03:14:07Z width 32: compat engages at "
          "0x7FFFFFFF");
    check(status_row_ok(INT64_C(2147483648), 64u, 1u, 0u,
                        "compat=0 era=1 width=64\n"),
          "status 2038-01-19T03:14:08Z width 64: era flips to 1");
    check(status_row_ok(INT64_C(2147483648), 32u, 1u, 1u,
                        "compat=1 era=1 width=32\n"),
          "status 2038-01-19T03:14:08Z width 32: compat=1 era=1 width=32");
    check(status_row_ok(INT64_C(4294967296), 64u, 1u, 0u,
                        "compat=0 era=1 width=64\n"),
          "status 2106-02-07T06:28:16Z width 64: compat=0 era=1 width=64");
    check(status_row_ok(INT64_C(4294967296), 32u, 1u, 1u,
                        "compat=1 era=1 width=32\n"),
          "status 2106-02-07T06:28:16Z width 32: compat=1 era=1 width=32");
    check(hotk_status(0, 0u, &st) == HOTK_ERANGE,
          "GETSTATUS invalid width refused (K5)");

    puts("== T17: dispatch (K3 exact match) ==");
    check(hotk_cmd_valid(HOT_TIME_IOC_GET32) == HOTK_OK
              && hotk_cmd_valid(HOT_TIME_IOC_GET64) == HOTK_OK
              && hotk_cmd_valid(HOT_TIME_IOC_GETSTATUS) == HOTK_OK,
          "the three allocated commands dispatch OK");
    check(hotk_cmd_valid(_IOR(0x49, HOT_TIME_IOC_NR_GET32,
                              struct hot_timeval32)) == HOTK_ENOTTY,
          "unknown magic (0x49) refused");
    check(hotk_cmd_valid(_IOR(HOT_TIME_IOC_MAGIC, 0x00,
                              struct hot_timeval32)) == HOTK_ENOTTY
              && hotk_cmd_valid(_IOR(HOT_TIME_IOC_MAGIC, 0x04,
                                     struct hot_status64)) == HOTK_ENOTTY,
          "unassigned nr (0x00, beyond 0x03) refused");
    check(hotk_cmd_valid(_IOW(HOT_TIME_IOC_MAGIC, HOT_TIME_IOC_NR_GET32,
                              struct hot_timeval32)) == HOTK_ENOTTY
              && hotk_cmd_valid(_IOWR(HOT_TIME_IOC_MAGIC,
                                      HOT_TIME_IOC_NR_GET32,
                                      struct hot_timeval32)) == HOTK_ENOTTY,
          "wrong direction (_IOW, _IOWR) refused");
    check(hotk_cmd_valid(_IOR(HOT_TIME_IOC_MAGIC, HOT_TIME_IOC_NR_GET32,
                              struct hot_timespec64)) == HOTK_ENOTTY
              && hotk_cmd_valid(_IOR(HOT_TIME_IOC_MAGIC,
                                     HOT_TIME_IOC_NR_GET64,
                                     struct hot_status64)) == HOTK_ENOTTY,
          "wrong size (GET32 with 16 bytes, GET64 with 24) refused");

    puts("== T17: era agreement with the library (R2) ==");
    {
        static const int64_t bounds[] = {
            0,
            INT64_C(2147483647),
            INT64_C(2147483648),
            INT64_C(4294967296)
        };
        int agree = 1;
        size_t i;
        int d;

        for (i = 0; i < sizeof bounds / sizeof bounds[0]; i++)
            for (d = -1; d <= 1; d++) {
                int64_t sec = bounds[i] + d;
                struct hot_status64 s;

                if (hotk_status(sec, 64u, &s) != HOTK_OK
                    || s.era != hot_era_of(hot_from_64(sec)))
                    agree = 0;
            }
        check(agree,
              "core era == hot_era_of(hot_from_64(sec)) at the boundary "
              "seconds ±1");
    }

    printf("%s: %d failures / %d checks\n",
           fails ? "TEST FAILED" : "TEST PASSED", fails, checks);
    return fails != 0;
}
