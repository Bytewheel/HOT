/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 200809L

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hot/proxy.h"
#include "hot/time.h"

/* T19 (V-F4, docs/13): part 1 — the pure core (L4 codec, era modes,
 * output policies, audit renderer), pinning every worked-example byte
 * and decision from the spec. The end-to-end socket rig (worked
 * transactions against an in-test L4 peer) joins when tools/hotproxy
 * lands (implementation order step 2). Run from the repo root. */

static int fails = 0;
static int checks = 0;

static void check(const char *what, int cond)
{
    checks++;
    if (cond)
        printf("ok   %s\n", what);
    else {
        printf("FAIL %s\n", what);
        fails++;
    }
}

static void check_rc(const char *what, int rc, int want)
{
    checks++;
    if (rc == want)
        printf("ok   %s -> %d\n", what, rc);
    else {
        printf("FAIL %s -> %d want %d\n", what, rc, want);
        fails++;
    }
}

static int bytes_eq(const uint8_t *got, size_t gn, const uint8_t *want,
                    size_t wn)
{
    return gn == wn && memcmp(got, want, gn) == 0;
}

static void check_line(const char *what, const char *got,
                       const char *want)
{
    checks++;
    if (strcmp(got, want) == 0) {
        printf("ok   %s\n", what);
    } else {
        printf("FAIL %s\n  got  %s  want %s\n", what, got, want);
        fails++;
    }
}

/* the docs/13 worked-example frames (computed with the landed codecs
 * before the spec landed; R12: compiled, not eyeballed) */
static const uint8_t E1_L4[] = {
    0x4c, 0x34, 0x04, 0x3c, 0xe9, 0x6a, 0x04, 0x00,
    'p', 'i', 'n', 'g'
};
static const uint8_t E3_L4[] = {
    0x4c, 0x34, 0xff, 0xff, 0xff, 0x7f, 0x04, 0x00,
    'p', 'o', 'n', 'g'
};
static const uint8_t E4_L4[] = {
    0x4c, 0x34, 0x05, 0x00, 0x00, 0x80, 0x04, 0x00,
    'p', 'o', 'n', 'g'
};

#define E1_EPOCH   1793670148          /* 2026-11-03T01:42:28Z */
#define E1_WORD    UINT64_C(0x800000006AE93C04)
#define WRAP_IN    UINT64_C(2147483653) /* 2038-01-19T03:14:13Z */

int main(void)
{
    uint8_t buf[64];
    size_t n;
    char line[128];

    puts("== L4 codec (P9) ==");
    check_rc("encode saturate frame",
             hot_l4_encode(buf, sizeof buf, 2147483647,
                           (const uint8_t *)"pong", 4, &n), 0);
    check("saturate frame byte-exact (E3)",
          n == sizeof E3_L4 && bytes_eq(buf, n, E3_L4, sizeof E3_L4));
    check_rc("encode wrap frame",
             hot_l4_encode(buf, sizeof buf, -2147483643,
                           (const uint8_t *)"pong", 4, &n), 0);
    check("wrap frame byte-exact (E4: -2147483643 = 1901 date)",
          n == sizeof E4_L4 && bytes_eq(buf, n, E4_L4, sizeof E4_L4));
    check_rc("encode E1 reply frame",
             hot_l4_encode(buf, sizeof buf, E1_EPOCH,
                           (const uint8_t *)"ping", 4, &n), 0);
    check("E1 reply frame byte-exact",
          n == sizeof E1_L4 && bytes_eq(buf, n, E1_L4, sizeof E1_L4));

    int32_t ep;
    const uint8_t *pl;
    uint16_t pln;

    check_rc("decode round-trip",
             hot_l4_decode(E4_L4, sizeof E4_L4, &ep, &pl, &pln), 0);
    check("decoded epoch -2147483643, payload pong",
          ep == -2147483643 && pln == 4 && memcmp(pl, "pong", 4) == 0);
    check_rc("decode negative epoch (pre-1970 arrives signed)",
             hot_l4_decode(E1_L4, sizeof E1_L4, &ep, &pl, &pln), 0);
    check("E1 decodes to 1793670148 / ping",
          ep == E1_EPOCH && pln == 4 && memcmp(pl, "ping", 4) == 0);

    buf[0] = 'X';
    check_rc("bad magic -> malformed",
             hot_l4_decode(buf, 12, &ep, &pl, &pln), HOT_EMALFORMED);
    check_rc("short buffer -> malformed",
             hot_l4_decode(E1_L4, 7, &ep, &pl, &pln), HOT_EMALFORMED);
    check_rc("lying length -> malformed (P9)",
             hot_l4_decode(E1_L4, 11, &ep, &pl, &pln), HOT_EMALFORMED);
    check_rc("encode cap too small -> ENOSPC",
             hot_l4_encode(buf, 11, 0, (const uint8_t *)"ping", 4, &n),
             HOT_ENOSPC);

    puts("== era modes (P3) ==");
    struct hot_proxy_era m;
    hot_time_t w;

    m.kind = HOT_PROXY_ERA_FIXED;
    m.era = 0;
    check_rc("fixed era 0 of E1 epoch",
             hot_proxy_legacy_to_word(E1_EPOCH, &m, 0, &w), 0);
    check("word 0x800000006AE93C04, tagged (P2: always tagged)",
          w == E1_WORD && hot_is_compat(w));
    m.era = 1;
    check_rc("fixed era 1 of 5",
             hot_proxy_legacy_to_word(5, &m, 0, &w), 0);
    check("word 0x8000000100000005, seconds 4294967301",
          w == UINT64_C(0x8000000100000005) && hot_seconds(w) == 4294967301);

    m.kind = HOT_PROXY_ERA_BOUNDED;
    m.lower = 0;
    m.upper = 8589934592LL; /* 2^33: era0(100)=100 and era1(100) both fit */
    check_rc("bounded ambiguity (E5)",
             hot_proxy_legacy_to_word(100, &m, 0, &w), HOT_EAMBIGUOUS);
    m.upper = 200;
    check_rc("bounded ok: 100 in [0,200] -> era 0",
             hot_proxy_legacy_to_word(100, &m, 0, &w), 0);
    check("era 0, seconds 100, tagged",
          hot_era_of(w) == 0 && hot_seconds(w) == 100 && hot_is_compat(w));
    m.lower = 2000;
    m.upper = 3000;
    check_rc("out of bounds entirely -> ambiguous refusal",
             hot_proxy_legacy_to_word(100, &m, 0, &w), HOT_EAMBIGUOUS);

    m.kind = HOT_PROXY_ERA_ANCHOR;
    m.window = 60;
    check_rc("anchored: now-30 within [now-60, now+60]",
             hot_proxy_legacy_to_word(E1_EPOCH - 30, &m, E1_EPOCH, &w), 0);
    check("anchored resolves era 0",
          hot_era_of(w) == 0 && hot_seconds(w) == E1_EPOCH - 30);
    check_rc("anchored: far value refused",
             hot_proxy_legacy_to_word(100, &m, E1_EPOCH, &w),
             HOT_EAMBIGUOUS);
    m.window = 0;
    check_rc("anchor window must be > 0",
             hot_proxy_legacy_to_word(100, &m, E1_EPOCH, &w),
             HOT_EMALFORMED);

    puts("== output policies (P4) ==");
    hot_time_t in = hot_from_64((int64_t)WRAP_IN);

    check_rc("error policy refuses past-the-wrap (E2)",
             hot_proxy_word_to_legacy(in, HOT_PROXY_OUT_ERROR, &ep),
             HOT_ERANGE);
    check_rc("saturate clamps to INT32_MAX (E3)",
             hot_proxy_word_to_legacy(in, HOT_PROXY_OUT_SATURATE, &ep), 0);
    check("saturated out 2147483647", ep == 2147483647);
    check_rc("wrap truncates (E4)",
             hot_proxy_word_to_legacy(in, HOT_PROXY_OUT_WRAP, &ep), 0);
    check("wrapped out -2147483643 (legacy peer sees 1901)", ep == -2147483643);

    hot_time_t tw = hot_from_32(E1_EPOCH, 0);

    check_rc("representable tagged word crosses under any policy",
             hot_proxy_word_to_legacy(tw, HOT_PROXY_OUT_ERROR, &ep), 0);
    check("round-trips to the original legacy value", ep == E1_EPOCH);

    /* the seconds form (P4): v3 deep-past records carry their own
     * seconds view and must not go through hot_seconds */
    check_rc("seconds form: deep-past magnitude refuses under error",
             hot_proxy_seconds_to_legacy(INT64_C(-4294967296),
                                         HOT_PROXY_OUT_ERROR, &ep),
             HOT_ERANGE);
    check_rc("seconds form: saturate clamps far past",
             hot_proxy_seconds_to_legacy(INT64_C(4294967296),
                                         HOT_PROXY_OUT_SATURATE, &ep), 0);
    check("seconds form: saturated out INT32_MAX", ep == INT32_MAX);
    check_rc("seconds form: wrap of 2^31+5",
             hot_proxy_seconds_to_legacy((int64_t)WRAP_IN,
                                         HOT_PROXY_OUT_WRAP, &ep), 0);
    check("seconds form: wrapped out -2147483643", ep == -2147483643);
    check_rc("seconds form: bad policy -> malformed",
             hot_proxy_seconds_to_legacy(0,
                                         (enum hot_proxy_out_policy)99, &ep),
             HOT_EMALFORMED);

    puts("== audit lines (P7) ==");
    check_rc("session v2 line",
             hot_proxy_log_session(line, sizeof line, 2, 0, 0), 0);
    check_line("session v2 byte-exact", line, "hotproxy: session v2\n");
    check_rc("session v3 line",
             hot_proxy_log_session(line, sizeof line, 3, 2, 1), 0);
    check_line("session v3 byte-exact", line,
               "hotproxy: session v3 level=2 be=1\n");
    check_rc("session refusal line",
             hot_proxy_log_session_refused(line, sizeof line), 0);
    check_line("session refused=version byte-exact (P6)",
               line, "hotproxy: session refused=version\n");
    check_rc("bad session version -> malformed",
             hot_proxy_log_session(line, sizeof line, 1, 0, 0),
             HOT_EMALFORMED);

    check_rc("p2c line", hot_proxy_log_p2c(line, sizeof line, E1_EPOCH,
                                           E1_EPOCH, 0), 0);
    check_line("p2c byte-exact (E1)", line,
               "hotproxy: p2c in=1793670148 out=1793670148 era=0 tagged\n");
    check_rc("c2p line",
             hot_proxy_log_c2p(line, sizeof line, (int64_t)WRAP_IN,
                               2147483647, HOT_PROXY_P_SATURATE, 0), 0);
    check_line("c2p saturate byte-exact (E3)", line,
               "hotproxy: c2p in=2147483653 out=2147483647 "
               "policy=saturate\n");
    check_rc("c2p wrap line",
             hot_proxy_log_c2p(line, sizeof line, (int64_t)WRAP_IN,
                               -2147483643, HOT_PROXY_P_WRAP, 0), 0);
    check_line("c2p wrap byte-exact (E4)", line,
               "hotproxy: c2p in=2147483653 out=-2147483643 "
               "policy=wrap\n");
    check_rc("c2p frac-dropped line",
              hot_proxy_log_c2p(line, sizeof line, (int64_t)WRAP_IN,
                                2147483647, HOT_PROXY_P_SATURATE, 1), 0);
    check_line("c2p frac-dropped byte-exact (P10)", line,
                "hotproxy: c2p in=2147483653 out=2147483647 "
                "policy=saturate frac-dropped\n");
    check_rc("c2p error-policy line",
             hot_proxy_log_c2p(line, sizeof line, E1_EPOCH, E1_EPOCH,
                               HOT_PROXY_P_ERROR, 0), 0);
    check_line("c2p error byte-exact (in-range crossing, P7)",
               line,
               "hotproxy: c2p in=1793670148 out=1793670148 policy=error\n");
    check_rc("refused range line",
             hot_proxy_log_refused(line, sizeof line, HOT_PROXY_D_C2P,
                                   (int64_t)WRAP_IN, HOT_PROXY_R_RANGE), 0);
    check_line("refused=range byte-exact (E2)", line,
               "hotproxy: c2p in=2147483653 refused=range\n");
    check_rc("refused ambiguous line",
             hot_proxy_log_refused(line, sizeof line, HOT_PROXY_D_P2C, 100,
                                   HOT_PROXY_R_AMBIGUOUS), 0);
    check_line("refused=ambiguous byte-exact (E5)", line,
               "hotproxy: p2c in=100 refused=ambiguous\n");
    check_rc("tiny buffer -> ENOSPC",
             hot_proxy_log_p2c(line, 8, E1_EPOCH, E1_EPOCH, 0), HOT_ENOSPC);

    printf("%s: %d failures / %d checks\n",
           fails ? "TEST FAILED" : "TEST PASSED", fails, checks);
    return fails != 0;
}
