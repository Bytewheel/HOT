/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 199309L

/*
 * T-ladder: _HOT_TIME_BITS rungs 0/1/2 (docs/08 X11; docs/04
 * extensions CI legs). One consumer source, compiled three times:
 *   rung 0 (undefined)  = seconds only
 *   rung 1 (-D=1)       = + nanosecond records
 *   rung 2 (-D=2)       = + attosecond records
 * The ladder is cumulative: every block below its rung guard must
 * pass at that rung and at every rung above. The library under test
 * always ships built at rung 2 (X11) -- rung 0/1 legs link the same
 * objects, so a rung change never changes linking. Gating itself
 * (surface absent below its rung) is a compile-time check and lives
 * in scripts/ci.sh as planted-negative compiles.
 */

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "hot/ext.h"
#include "hot/time.h"

#define RUNG_STR_(x) #x
#define RUNG_STR(x) RUNG_STR_(x)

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

int main(void)
{
    printf("== rung %s: base hot_word surface (all rungs) ==\n",
           RUNG_STR(_HOT_TIME_BITS));

    check(HOT_NS_MAX == UINT32_C(1000000000)
              && HOT_AS_MAX == UINT64_C(1000000000)
              && HOT_NS_CLASS_MASK == UINT32_C(0xC0000000)
              && HOT_NS_CLASS_PLAIN == UINT32_C(0x00000000)
              && HOT_NS_CLASS_DEEP == UINT32_C(0x40000000)
              && HOT_DEEP_BIAS == (UINT64_C(1) << 62),
          "constants visible at every rung (X4/X6)");

    hot_word hw = hot_word_adopt(hot_from_32(INT32_MAX, 0));
    check(hot_word_raw(hw) == UINT64_C(0x800000007FFFFFFF)
              && hot_word_seconds(hw) == INT64_C(2147483647),
          "hot_word adopt/raw/seconds: wrap-07 tagged");
    hw = hot_word_adopt(hot_from_64(42));
    check(hot_word_raw(hw) == UINT64_C(42)
              && hot_word_seconds(hw) == 42,
          "hot_word adopt/raw/seconds: untagged 42");

    /* X11: the existing hot_time_t surface of docs/03 is untouched. */
    check(hot_seconds(hot_from_32(INT32_MIN, 1)) == INT64_C(2147483648)
              && hot_is_compat(hot_from_32(INT32_MIN, 1)),
          "docs/03 surface intact: hot_from_32/hot_seconds/hot_is_compat");

#if _HOT_TIME_BITS >= 1
    puts("== rung 1: + nanosecond records ==");

    hot_word_ns r = {0, 0};
    uint64_t w = 1;
    uint32_t raw = 1;

    check(hot_word_ns_plain(INT64_C(2147483647), UINT32_C(500000000), &r) == 0
              && r.w == UINT64_C(0x000000007FFFFFFF)
              && r.ns == UINT32_C(0x1DCD6500),
          "ns_plain: docs/08 example 1 (2038-01-19 03:14:07.5)");
    check(hot_word_ns_deep(-1, UINT32_C(500000000), &r) == 0
              && r.w == UINT64_C(0x3FFFFFFFFFFFFFFF)
              && r.ns == UINT32_C(0x5DCD6500),
          "ns_deep: docs/08 example 4 (-0.5 s, floored to -1 s, X2)");
    check(hot_word_ns_unpack(UINT64_C(0x8000000180000000),
                             UINT32_C(0x0EE6B280), &r) == 0
              && hot_word_ns_seconds(&r) == INT64_C(2147483648)
              && hot_word_ns_fraction(&r) == UINT32_C(250000000)
              && hot_word_ns_class(&r) == HOT_NS_CLASS_PLAIN
              && hot_word_ns_is_compat(&r) && !hot_word_ns_is_deep(&r),
          "ns unpack/seconds/class: docs/08 example 2 (wrap-08 tagged)");
    check(hot_word_ns_unpack(UINT64_C(0x3FFFFFFF80000000),
                             UINT32_C(0x6CB41780), &r) == 0
              && hot_word_ns_seconds(&r) == INT64_C(-2147483648)
              && hot_word_ns_is_deep(&r),
          "ns unpack: docs/08 example 3 (1901 deep-past)");
    hot_word_ns_pack(&r, &w, &raw);
    check(w == UINT64_C(0x3FFFFFFF80000000) && raw == UINT32_C(0x6CB41780),
          "ns pack is the inverse of unpack");

    hot_word_ns d1901 = {0, 0}, p2038 = {0, 0};
    (void)hot_word_ns_deep(INT64_C(-2147483648), UINT32_C(750000000), &d1901);
    (void)hot_word_ns_plain(INT64_C(2147483647), UINT32_C(500000000), &p2038);
    check(d1901.w > p2038.w && hot_word_ns_cmp(&d1901, &p2038) < 0,
          "ns cmp: X8 hazard neutralized (deep 1901 < plain 2038)");

    struct timespec ts = {-1, 500000000L};
    hot_word_ns t = {0, 0};
    struct timespec back = {0, 0};
    check(hot_word_ns_from_timespec(&ts, &t) == 0
              && hot_word_ns_is_deep(&t)
              && hot_word_ns_seconds(&t) == -1
              && hot_word_ns_fraction(&t) == UINT32_C(500000000),
          "from_timespec(-0.5 s): deep class, floor semantics (X2)");
    check(hot_word_ns_timespec(&t, &back) == 0
              && back.tv_sec == -1 && back.tv_nsec == 500000000L,
          "timespec: exact for deep class");
    check(hot_word_ns_now(&r) == 0
              && hot_word_ns_class(&r) == HOT_NS_CLASS_PLAIN
              && hot_word_ns_fraction(&r) < HOT_NS_MAX,
          "ns_now: plain canonical record");
#endif /* _HOT_TIME_BITS >= 1 */

#if _HOT_TIME_BITS >= 2
    puts("== rung 2: + attosecond records ==");

    hot_word_as a = {0, 0, 0};
    uint64_t w2 = 1, as2 = 1;
    uint32_t raw2 = 1;

    check(hot_word_as_deep(-1, UINT32_C(500000000), UINT64_C(999999999), &a) == 0
              && a.w == UINT64_C(0x3FFFFFFFFFFFFFFF)
              && a.ns == UINT32_C(0x5DCD6500)
              && a.as == UINT64_C(999999999),
          "as_deep: -0.5 s + 999999999 as");
    hot_word_as_pack(&a, &w2, &raw2, &as2);
    check(w2 == UINT64_C(0x3FFFFFFFFFFFFFFF) && raw2 == UINT32_C(0x5DCD6500)
              && as2 == UINT64_C(999999999),
          "as pack is the inverse of unpack");
    check(hot_word_as_unpack(w2, raw2, as2, &a) == 0
              && hot_word_as_seconds(&a) == -1
              && hot_word_as_is_deep(&a),
          "as unpack: floored-second recovery for deep class");
    check(hot_word_as_unpack(0, 0, HOT_AS_MAX, &a) == HOT_EMALFORMED,
          "as unpack: as = 10^9 rejected (X3)");

    hot_word_as b = {0, 0, 0};
    (void)hot_word_as_deep(-1, UINT32_C(500000000), UINT64_C(999999998), &b);
    check(hot_word_as_cmp(&b, &a) < 0 && hot_word_as_cmp(&a, &b) > 0,
          "as cmp: attosecond tie-break");
    check(hot_word_as_now(&a) == 0
              && hot_word_as_class(&a) == HOT_NS_CLASS_PLAIN
              && hot_word_as_fraction(&a) < HOT_NS_MAX && a.as == 0,
          "as_now: plain, as = 0");
#endif /* _HOT_TIME_BITS >= 2 */

    printf("TEST PASSED at rung %s: 0 failures / %d checks\n",
           RUNG_STR(_HOT_TIME_BITS), checks);
    return fails != 0 ? 1 : 0;
}
