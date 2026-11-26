/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * T3 extension (docs/08-extensions.md, stage 4 step 3): decode fuzz
 * over the 12/16-byte subsecond records -- the _HOT_TIME_BITS=2 ext
 * surface (hot_word_ns_* / hot_word_as_*), under ASan/UBSan. Mirrors
 * tests/fuzz_hot.c: deterministic PRNG, boundary cross-product first,
 * then random samples; every expectation recomputed by an independent
 * reference. Run: ./tests/fuzz_ext [iters [seed]].
 */
#define _POSIX_C_SOURCE 199309L

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "hot/ext.h"
#include "hot/time.h"

static uint64_t rng = UINT64_C(0x6E0B1E5FACADE0D5);

static uint64_t rnd64(void)
{
    uint64_t x = rng;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return rng = x;
}

static uint64_t bad;
static char firstbad[96];

static void vio(const char *what, uint64_t sample)
{
    if (bad == 0)
        snprintf(firstbad, sizeof firstbad, "%s (sample 0x%016" PRIX64 ")",
                 what, sample);
    bad++;
}

static int64_t ref_compat_sec(hot_time_t w)
{
    uint64_t low = w & UINT64_C(0xFFFFFFFF);
    int64_t lowi = (low >= UINT64_C(0x80000000))
                       ? (int64_t)(low - UINT64_C(0x80000000))
                             - INT64_C(2147483648)
                       : (int64_t)low;
    uint64_t era = (w >> HOT_ERA_SHIFT) & HOT_ERA_MASK;
    return (int64_t)era * INT64_C(4294967296) + lowi;
}

static int64_t ref_deep_sec(uint64_t w)
{
    return (int64_t)(w - HOT_DEEP_BIAS);
}

static int64_t ref_record_sec(uint64_t w, uint32_t nsr)
{
    if ((nsr & HOT_NS_CLASS_MASK) == HOT_NS_CLASS_DEEP)
        return ref_deep_sec(w);
    if ((w & HOT_BIT_32COMPAT) != 0)
        return ref_compat_sec(w);
    return (int64_t)(w & HOT_VALUE_MASK);
}

static bool ref_record_ok(uint64_t w, uint32_t nsr)
{
    uint32_t cls = nsr & HOT_NS_CLASS_MASK;

    if (cls != HOT_NS_CLASS_PLAIN && cls != HOT_NS_CLASS_DEEP)
        return false;
    if ((nsr & ~HOT_NS_CLASS_MASK) >= HOT_NS_MAX)
        return false;
    if (cls == HOT_NS_CLASS_DEEP && (w & HOT_BIT_32COMPAT) != 0)
        return false;
    return true;
}

static int ref_order(int64_t s1, uint32_t f1, uint64_t a1,
                     int64_t s2, uint32_t f2, uint64_t a2)
{
    if (s1 != s2)
        return s1 < s2 ? -1 : 1;
    if (f1 != f2)
        return f1 < f2 ? -1 : 1;
    if (a1 != a2)
        return a1 < a2 ? -1 : 1;
    return 0;
}

static const uint64_t W_BND[] = {
    0, 1, 2,
    UINT64_C(0x7FFFFFFF), UINT64_C(0x80000000), UINT64_C(0xFFFFFFFF),
    UINT64_C(0x100000000),
    UINT64_C(0x3FFFFFFF80000000),
    UINT64_C(0x3FFFFFFFFFFFFFFF),
    UINT64_C(0x4000000000000000),
    UINT64_C(0x7FFFFFFFFFFFFFFF),
    UINT64_C(0x8000000000000000),
    UINT64_C(0x80000000FFFFFFFF),
    UINT64_C(0x8000000180000000),
    UINT64_C(0xFFFFFFFFFFFFFFFF),
};

static const uint32_t NS_BND[] = {
    0, 1, 2,
    UINT32_C(999999998), UINT32_C(999999999),
    UINT32_C(1000000000), UINT32_C(1000000001),
    UINT32_C(0x3FFFFFFF),
    UINT32_C(0x40000000), UINT32_C(0x40000001),
    UINT32_C(0x7B9ACA00),
    UINT32_C(0x80000000), UINT32_C(0x80000001),
    UINT32_C(0xBFFFFFFF), UINT32_C(0xC0000000), UINT32_C(0xFFFFFFFF),
};

static const uint64_t AS_BND[] = {
    0, 1, 2,
    UINT64_C(999999999),
    UINT64_C(1000000000), UINT64_C(1000000001), UINT64_MAX,
};

static const int64_t S_BND[] = {
    INT64_MIN, INT64_MIN + 1,
    -INT64_C(4611686018427387905), -INT64_C(4611686018427387904),
    -INT64_C(4611686018427387903),
    INT64_C(-2147483649), INT64_C(-2147483648), INT64_C(-2147483647),
    -2, -1, 0, 1, 2,
    INT64_C(2147483647), INT64_C(2147483648), INT64_C(2147483649),
    INT64_C(4294967295), INT64_C(4294967296),
    INT64_C(4611686018427387902), INT64_C(4611686018427387903),
    INT64_C(4611686018427387904),
    INT64_MAX - 1, INT64_MAX,
};

static void vet_record12(uint64_t w, uint32_t nsr)
{
    hot_word_ns r = {1, 1};
    hot_word_as r2 = {1, 1, 1};
    uint64_t wb = 1;
    uint32_t rb = 1;
    int rc = hot_word_ns_unpack(w, nsr, &r);

    if ((rc == 0) != ref_record_ok(w, nsr)) {
        vio("12-byte unpack accept/reject vs reference", nsr);
        return;
    }
    if (rc != 0)
        return;

    if (r.w != w || r.ns != nsr)
        vio("12-byte unpack field recovery", w);
    if (hot_word_ns_fraction(&r) != (nsr & ~HOT_NS_CLASS_MASK))
        vio("12-byte fraction bits", nsr);
    if (hot_word_ns_class(&r) != (nsr & HOT_NS_CLASS_MASK))
        vio("12-byte class bits", nsr);
    if (hot_word_ns_is_deep(&r)
        != ((nsr & HOT_NS_CLASS_MASK) == HOT_NS_CLASS_DEEP))
        vio("12-byte deep predicate", nsr);
    if (hot_word_ns_is_compat(&r) != ((w & HOT_BIT_32COMPAT) != 0))
        vio("12-byte compat predicate", w);
    if (hot_word_ns_seconds(&r) != ref_record_sec(w, nsr))
        vio("12-byte floored second vs reference", w);

    hot_word_ns_pack(&r, &wb, &rb);
    if (wb != w || rb != nsr)
        vio("12-byte pack round-trip", nsr);

    if (hot_word_as_unpack(w, nsr, 0, &r2) != 0
        || r2.w != w || r2.ns != nsr)
        vio("level-1 record embeds in level-2 (X1)", nsr);
}

static void vet_record16(uint64_t w, uint32_t nsr, uint64_t asv)
{
    hot_word_as r = {1, 1, 1};
    uint64_t wb = 1, asb = 1;
    uint32_t rb = 1;
    bool base_ok = ref_record_ok(w, nsr);
    int rc = hot_word_as_unpack(w, nsr, asv, &r);

    if ((rc == 0) != (base_ok && asv < HOT_AS_MAX)) {
        vio("16-byte unpack accept/reject vs reference", asv);
        return;
    }
    if (rc != 0)
        return;

    if (r.w != w || r.ns != nsr || r.as != asv)
        vio("16-byte unpack field recovery", w);
    if (hot_word_as_fraction(&r) != (nsr & ~HOT_NS_CLASS_MASK))
        vio("16-byte fraction bits", nsr);
    if (hot_word_as_class(&r) != (nsr & HOT_NS_CLASS_MASK))
        vio("16-byte class bits", nsr);
    if (hot_word_as_is_deep(&r)
        != ((nsr & HOT_NS_CLASS_MASK) == HOT_NS_CLASS_DEEP))
        vio("16-byte deep predicate", nsr);
    if (hot_word_as_is_compat(&r) != ((w & HOT_BIT_32COMPAT) != 0))
        vio("16-byte compat predicate", w);
    if (hot_word_as_seconds(&r) != ref_record_sec(w, nsr))
        vio("16-byte floored second vs reference", w);

    hot_word_as_pack(&r, &wb, &rb, &asb);
    if (wb != w || rb != nsr || asb != asv)
        vio("16-byte pack round-trip", asv);
}

static void vet_order(uint64_t w1, uint32_t n1, uint64_t a1,
                      uint64_t w2, uint32_t n2, uint64_t a2)
{
    hot_word_ns x1 = {1, 1}, y1 = {1, 1};
    hot_word_as x2 = {1, 1, 1}, y2 = {1, 1, 1};
    int want, got;

    if (hot_word_ns_unpack(w1, n1, &x1) != 0
        || hot_word_ns_unpack(w2, n2, &y1) != 0
        || hot_word_as_unpack(w1, n1, a1, &x2) != 0
        || hot_word_as_unpack(w2, n2, a2, &y2) != 0)
        return;

    want = ref_order(ref_record_sec(w1, n1), n1 & ~HOT_NS_CLASS_MASK, 0,
                     ref_record_sec(w2, n2), n2 & ~HOT_NS_CLASS_MASK, 0);
    got = hot_word_ns_cmp(&x1, &y1);
    if (got != want)
        vio("12-byte ordering vs reference (X8)", n1);
    if (hot_word_ns_cmp(&y1, &x1) != -got)
        vio("12-byte ordering antisymmetry (X8)", n1);

    want = ref_order(ref_record_sec(w1, n1), n1 & ~HOT_NS_CLASS_MASK, a1,
                     ref_record_sec(w2, n2), n2 & ~HOT_NS_CLASS_MASK, a2);
    got = hot_word_as_cmp(&x2, &y2);
    if (got != want)
        vio("16-byte ordering vs reference (X8)", a1);
    if (hot_word_as_cmp(&y2, &x2) != -got)
        vio("16-byte ordering antisymmetry (X8)", a1);
}

static void vet_ctor(int64_t s, uint32_t frac, uint64_t asv)
{
    bool frac_bad = frac >= HOT_NS_MAX;
    bool as_bad = asv >= HOT_AS_MAX;
    bool neg = s < 0;
    bool deep_out = s < -(int64_t)HOT_DEEP_BIAS
                    || s >= (int64_t)HOT_DEEP_BIAS;
    hot_word_ns a = {1, 1};
    hot_word_as b = {1, 1, 1};
    hot_time_t tw = rnd64();
    int64_t tsec = ((tw & HOT_BIT_32COMPAT) != 0) ? ref_compat_sec(tw)
                                                  : (int64_t)tw;
    int rc, want;

    want = frac_bad ? HOT_EMALFORMED : neg ? HOT_ERANGE : 0;
    rc = hot_word_ns_plain(s, frac, &a);
    if (rc != want)
        vio("ns_plain return", (uint64_t)s);
    else if (rc == 0 && (a.w != (uint64_t)s || a.ns != frac
                         || hot_word_ns_seconds(&a) != s))
        vio("ns_plain fields", (uint64_t)s);

    want = (frac_bad || as_bad) ? HOT_EMALFORMED : neg ? HOT_ERANGE : 0;
    rc = hot_word_as_plain(s, frac, asv, &b);
    if (rc != want)
        vio("as_plain return", (uint64_t)s);
    else if (rc == 0 && (b.w != (uint64_t)s || b.ns != frac || b.as != asv
                         || hot_word_as_seconds(&b) != s))
        vio("as_plain fields", (uint64_t)s);

    if (!frac_bad && !neg) {
        hot_word_ns c = {1, 1};
        if (hot_word_as_plain(s, frac, 0, &b) != 0
            || hot_word_ns_plain(s, frac, &c) != 0
            || c.w != b.w || c.ns != b.ns)
            vio("level-2 as=0 embeds level-1 (X1)", (uint64_t)s);
    }

    want = frac_bad ? HOT_EMALFORMED : deep_out ? HOT_ERANGE : 0;
    rc = hot_word_ns_deep(s, frac, &a);
    if (rc != want)
        vio("ns_deep return", (uint64_t)s);
    else if (rc == 0 && (a.w != HOT_DEEP_BIAS + (uint64_t)s
                         || a.ns != (HOT_NS_CLASS_DEEP | frac)
                         || !hot_word_ns_is_deep(&a)
                         || hot_word_ns_seconds(&a) != s))
        vio("ns_deep bias/class/fields (X6)", (uint64_t)s);

    want = (frac_bad || as_bad) ? HOT_EMALFORMED : deep_out ? HOT_ERANGE : 0;
    rc = hot_word_as_deep(s, frac, asv, &b);
    if (rc != want)
        vio("as_deep return", (uint64_t)s);
    else if (rc == 0 && (b.w != HOT_DEEP_BIAS + (uint64_t)s
                         || b.ns != (HOT_NS_CLASS_DEEP | frac)
                         || b.as != asv || hot_word_as_seconds(&b) != s))
        vio("as_deep bias/class/fields (X6)", (uint64_t)s);

    want = frac_bad ? HOT_EMALFORMED : 0;
    rc = hot_word_ns_adopt(tw, frac, &a);
    if (rc != want)
        vio("ns_adopt return", tw);
    else if (rc == 0 && (a.w != tw || a.ns != frac
                         || hot_word_ns_seconds(&a) != tsec))
        vio("ns_adopt fields", tw);

    want = (frac_bad || as_bad) ? HOT_EMALFORMED : 0;
    rc = hot_word_as_adopt(tw, frac, asv, &b);
    if (rc != want)
        vio("as_adopt return", tw);
    else if (rc == 0 && (b.w != tw || b.ns != frac || b.as != asv))
        vio("as_adopt fields", tw);

    {
        struct timespec ts;
        ts.tv_sec = s;
        ts.tv_nsec = (long)frac;
        want = frac_bad ? HOT_EMALFORMED : (neg && deep_out) ? HOT_ERANGE
                                                             : 0;
        rc = hot_word_ns_from_timespec(&ts, &a);
        if (rc != want)
            vio("from_timespec return", (uint64_t)s);
        else if (rc == 0) {
            struct timespec back;
            if (neg) {
                if (a.w != HOT_DEEP_BIAS + (uint64_t)s
                    || a.ns != (HOT_NS_CLASS_DEEP | frac)
                    || !hot_word_ns_is_deep(&a))
                    vio("from_timespec deep fields (X2/X6)", (uint64_t)s);
            } else if (a.w != (uint64_t)s || a.ns != frac
                       || hot_word_ns_is_deep(&a)) {
                vio("from_timespec plain fields", (uint64_t)s);
            }
            if (hot_word_ns_timespec(&a, &back) != 0 || back.tv_sec != s
                || back.tv_nsec != (long)frac)
                vio("timespec round-trip", (uint64_t)s);
        }
    }
}

int main(int argc, char **argv)
{
    uint64_t iters = (argc > 1) ? strtoull(argv[1], NULL, 0)
                                : UINT64_C(1000000);
    const size_t nw = sizeof W_BND / sizeof *W_BND;
    const size_t nn = sizeof NS_BND / sizeof *NS_BND;
    const size_t na = sizeof AS_BND / sizeof *AS_BND;
    const size_t nsc = sizeof S_BND / sizeof *S_BND;
    static const uint32_t F[] = { 0, 1, UINT32_C(999999999),
                                  UINT32_C(1000000000) };
    static const uint64_t A[] = { 0, 1, UINT64_C(999999999),
                                  UINT64_C(1000000000) };

    if (argc > 2)
        rng = strtoull(argv[2], NULL, 0);

    for (size_t i = 0; i < nw; i++)
        for (size_t j = 0; j < nn; j++) {
            vet_record12(W_BND[i], NS_BND[j]);
            for (size_t k = 0; k < na; k++)
                vet_record16(W_BND[i], NS_BND[j], AS_BND[k]);
        }

    for (size_t i = 0; i < nsc; i++)
        for (size_t j = 0; j < sizeof F / sizeof *F; j++) {
            vet_ctor(S_BND[i], F[j], 0);
            vet_ctor(S_BND[i], 0, A[j]);
        }

    vet_order(UINT64_C(0x3FFFFFFF80000000), UINT32_C(0x6CB41780), 0,
              UINT64_C(0x000000007FFFFFFF), UINT32_C(0x1DCD6500), 0);
    vet_order(UINT64_C(0x3FFFFFFFFFFFFFFF), UINT32_C(0x5DCD6500), 0,
              UINT64_C(0x80000000FFFFFFFF), UINT32_C(0x1DCD6500), 0);

    for (uint64_t i = 0; i < iters; i++) {
        uint64_t w = rnd64();
        uint64_t asv = rnd64();
        uint32_t nsr = (uint32_t)rnd64();
        uint64_t shape;
        int64_t s;
        uint32_t frac;
        uint64_t asmall;
        hot_word hw;

        if ((rnd64() & 1) != 0) {
            nsr = (uint32_t)(rnd64() % HOT_NS_MAX);
            asv %= HOT_AS_MAX;
            if ((rnd64() & 3) == 0) {
                nsr |= HOT_NS_CLASS_DEEP;
                w &= ~HOT_BIT_32COMPAT;
            }
        }

        vet_record12(w, nsr);
        vet_record16(w, nsr, asv);

        {
            uint64_t w2 = rnd64();
            uint32_t n2 = (uint32_t)(rnd64() % HOT_NS_MAX);
            uint64_t a2 = rnd64() % HOT_AS_MAX;

            if ((rnd64() & 1) != 0) {
                n2 |= HOT_NS_CLASS_DEEP;
                w2 &= ~HOT_BIT_32COMPAT;
            }
            vet_order(w, nsr, asv, w2, n2, a2);
        }

        shape = rnd64() % 4;
        if (shape == 0)
            s = (int64_t)(rnd64() >> 2) - (int64_t)HOT_DEEP_BIAS;
        else if (shape == 1)
            s = (int64_t)(rnd64() & UINT64_C(0x7FFFFFFFFFFFFFFF));
        else if (shape == 2)
            s = (int64_t)(rnd64() % UINT64_C(2000000000))
                - INT64_C(1000000000);
        else
            s = (int64_t)rnd64();

        frac = (uint32_t)rnd64();
        if ((rnd64() & 3) != 0)
            frac = (uint32_t)(rnd64() % HOT_NS_MAX);
        asmall = rnd64();
        if ((rnd64() & 3) != 0)
            asmall %= HOT_AS_MAX;
        vet_ctor(s, frac, asmall);

        hw = hot_word_adopt(w);
        if (hot_word_raw(hw) != w)
            vio("word adopt/raw round-trip", w);
        {
            int64_t wsec = ((w & HOT_BIT_32COMPAT) != 0)
                               ? ref_compat_sec(w)
                               : (int64_t)(w & HOT_VALUE_MASK);
            if (hot_word_seconds(hw) != wsec)
                vio("word seconds vs reference", w);
        }
    }

    if (bad) {
        printf("FUZZ FAILED: %" PRIu64 " violations; first: %s\n",
               bad, firstbad);
        return 1;
    }
    printf("FUZZ PASSED: %" PRIu64 " iterations\n", iters);
    return 0;
}
