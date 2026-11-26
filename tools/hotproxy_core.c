/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

/* docs/13 (stage 6, F4): the pure translation core — L4 codec, era
 * modes, output policies, audit renderer. No sockets, no clock reads
 * (ANCHOR takes now as a parameter), no globals: every decision is a
 * pure function of its arguments, so T19 can pin the worked examples
 * byte-exact (the T17 hot_time_core.c pattern). */

#include "hot/proxy.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

int hot_l4_encode(uint8_t *buf, size_t cap, int32_t epoch,
                  const uint8_t *payload, uint16_t len, size_t *out)
{
    if (buf == NULL || (payload == NULL && len != 0))
        return HOT_EMALFORMED;
    if (cap < HOT_L4_HDR_SZ + (size_t)len)
        return HOT_ENOSPC;
    uint32_t e;

    memcpy(&e, &epoch, sizeof e);
    buf[0] = HOT_L4_MAGIC0;
    buf[1] = HOT_L4_MAGIC1;
    buf[2] = (uint8_t)(e & 0xFFu);
    buf[3] = (uint8_t)((e >> 8) & 0xFFu);
    buf[4] = (uint8_t)((e >> 16) & 0xFFu);
    buf[5] = (uint8_t)((e >> 24) & 0xFFu);
    buf[6] = (uint8_t)(len & 0xFFu);
    buf[7] = (uint8_t)(((unsigned)len >> 8) & 0xFFu);
    if (len != 0)
        memcpy(buf + HOT_L4_HDR_SZ, payload, len);
    if (out != NULL)
        *out = HOT_L4_HDR_SZ + (size_t)len;
    return 0;
}

int hot_l4_decode(const uint8_t *buf, size_t cap, int32_t *epoch,
                  const uint8_t **payload, uint16_t *len)
{
    if (buf == NULL || cap < HOT_L4_HDR_SZ)
        return HOT_EMALFORMED;
    if (buf[0] != HOT_L4_MAGIC0 || buf[1] != HOT_L4_MAGIC1)
        return HOT_EMALFORMED;
    uint16_t n = (uint16_t)(buf[6] | ((uint16_t)buf[7] << 8));

    if (cap < HOT_L4_HDR_SZ + (size_t)n)
        return HOT_EMALFORMED; /* length lies about what follows (P9) */
    uint32_t e = (uint32_t)buf[2] | ((uint32_t)buf[3] << 8)
        | ((uint32_t)buf[4] << 16) | ((uint32_t)buf[5] << 24);

    if (epoch != NULL)
        memcpy(epoch, &e, sizeof *epoch);
    if (payload != NULL)
        *payload = buf + HOT_L4_HDR_SZ;
    if (len != NULL)
        *len = n;
    return 0;
}

int hot_proxy_legacy_to_word(int32_t legacy,
                             const struct hot_proxy_era *mode,
                             int64_t now, hot_time_t *word)
{
    if (mode == NULL)
        return HOT_EMALFORMED;
    switch (mode->kind) {
    case HOT_PROXY_ERA_FIXED:
        if (word != NULL)
            *word = hot_from_32(legacy, mode->era);
        return 0;
    case HOT_PROXY_ERA_BOUNDED:
        return hot_from_32_bounded(legacy, mode->lower, mode->upper, word);
    case HOT_PROXY_ERA_ANCHOR: {
        if (mode->window <= 0)
            return HOT_EMALFORMED;
        int64_t lo = (now < INT64_MIN + mode->window)
            ? INT64_MIN : now - mode->window;
        int64_t hi = (now > INT64_MAX - mode->window)
            ? INT64_MAX : now + mode->window;

        return hot_from_32_bounded(legacy, lo, hi, word);
    }
    default:
        return HOT_EMALFORMED;
    }
}

int hot_proxy_seconds_to_legacy(int64_t seconds,
                                enum hot_proxy_out_policy policy,
                                int32_t *legacy)
{
    enum hot_wrap_policy wp;

    switch (policy) {
    case HOT_PROXY_OUT_ERROR:
        wp = HOT_ERROR;
        break;
    case HOT_PROXY_OUT_SATURATE:
        wp = HOT_SATURATE;
        break;
    case HOT_PROXY_OUT_WRAP:
        wp = HOT_WRAP;
        break;
    default:
        return HOT_EMALFORMED;
    }
    return hot_to_32(seconds, wp, legacy);
}

int hot_proxy_word_to_legacy(hot_time_t word,
                             enum hot_proxy_out_policy policy,
                             int32_t *legacy)
{
    return hot_proxy_seconds_to_legacy(hot_seconds(word), policy, legacy);
}

int hot_proxy_log_session(char *buf, size_t cap, unsigned ver,
                          unsigned level, unsigned be)
{
    int r;

    if (ver == 2)
        r = snprintf(buf, cap, "hotproxy: session v2\n");
    else if (ver == 3)
        r = snprintf(buf, cap, "hotproxy: session v3 level=%u be=%u\n",
                     level, be);
    else
        return HOT_EMALFORMED;
    if (r < 0 || (size_t)r >= cap)
        return HOT_ENOSPC;
    return 0;
}

int hot_proxy_log_session_refused(char *buf, size_t cap)
{
    int r = snprintf(buf, cap, "hotproxy: session refused=version\n");

    if (r < 0 || (size_t)r >= cap)
        return HOT_ENOSPC;
    return 0;
}

int hot_proxy_log_p2c(char *buf, size_t cap, int32_t in, int64_t out,
                      uint32_t era)
{
    int r = snprintf(buf, cap,
                     "hotproxy: p2c in=%" PRId32 " out=%" PRId64
                     " era=%" PRIu32 " tagged\n", in, out, era);

    if (r < 0 || (size_t)r >= cap)
        return HOT_ENOSPC;
    return 0;
}

int hot_proxy_log_c2p(char *buf, size_t cap, int64_t in, int32_t out,
                      const char *policy, int frac_dropped)
{
    int r;

    if (frac_dropped)
        r = snprintf(buf, cap,
                     "hotproxy: c2p in=%" PRId64 " out=%" PRId32
                     " policy=%s frac-dropped\n", in, out, policy);
    else
        r = snprintf(buf, cap,
                     "hotproxy: c2p in=%" PRId64 " out=%" PRId32
                     " policy=%s\n", in, out, policy);
    if (r < 0 || (size_t)r >= cap)
        return HOT_ENOSPC;
    return 0;
}

int hot_proxy_log_refused(char *buf, size_t cap, const char *dir,
                          int64_t in, const char *reason)
{
    int r = snprintf(buf, cap,
                     "hotproxy: %s in=%" PRId64 " refused=%s\n",
                     dir, in, reason);

    if (r < 0 || (size_t)r >= cap)
        return HOT_ENOSPC;
    return 0;
}
