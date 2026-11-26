/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-only
 */

/*
 * The testable core of kmod/hot_time (normative: docs/10-kernel-time.md).
 * Pure dispatch/validation logic -- no kernel calls, no copy_to_user;
 * the misc-device wrapper (kmod/hot_time.c) supplies the clock and does
 * the copying, and the T17 rig (tests/test_kmod.c) builds this file as
 * plain userspace. Never truncates, wraps, saturates, or guesses (K5):
 * every unrepresentable conversion returns a HOTK_* error and the
 * output is left untouched.
 */

#include "hot/kmod.h"

int hotk_cmd_valid(unsigned int cmd)
{
    if (cmd == HOT_TIME_IOC_GET32 || cmd == HOT_TIME_IOC_GET64
        || cmd == HOT_TIME_IOC_GETSTATUS)
        return HOTK_OK;
    return HOTK_ENOTTY;
}

int hotk_get32(HOTK_S64 now_sec, HOTK_S64 now_nsec,
               struct hot_timeval32 *out)
{
    if (now_sec < (-2147483647 - 1) || now_sec > 2147483647)
        return HOTK_EOVERFLOW;                    /* B3: never truncate */
    if (now_nsec < 0 || now_nsec > 999999999)
        return HOTK_ERANGE;                       /* unnormalized input */
    if (out != NULL) {
        out->tv_sec = (HOTK_S32)now_sec;          /* hot-cast-gate: allow */
        out->tv_usec = (HOTK_S32)(now_nsec / 1000); /* hot-cast-gate: allow */
    }
    return HOTK_OK;
}

int hotk_get64(HOTK_S64 now_sec, HOTK_S64 now_nsec,
               struct hot_timespec64 *out)
{
    if (now_nsec < 0 || now_nsec > 999999999)
        return HOTK_ERANGE;                       /* unnormalized input */
    if (out != NULL) {
        out->tv_sec = now_sec;
        out->tv_nsec = now_nsec;
    }
    return HOTK_OK;
}

int hotk_status(HOTK_S64 now_sec, HOTK_U32 width, struct hot_status64 *out)
{
    HOTK_U32 era, compat;

    if (width != 32 && width != 64)
        return HOTK_ERANGE;
    if (now_sec < (-2147483647 - 1))
        return HOTK_ERANGE;                       /* era not representable */
    /* K4: era = floor((now + 2^31) / 2^32); now >= -2^31, so C
     * division truncating toward zero is the floor */
    era = (HOTK_U32)((now_sec + 2147483648) / 4294967296);
    compat = (width < 64 && now_sec >= 2147483647) ? 1u : 0u;
    if (out != NULL) {
        out->now_sec = now_sec;
        out->era = era;
        out->width = width;
        out->compat = compat;
        out->reserved = 0;                        /* K6: written zero */
    }
    return HOTK_OK;
}

static size_t append_lit(char *p, const char *s)
{
    size_t n = 0;

    while (s[n] != '\0') {
        p[n] = s[n];
        n++;
    }
    return n;
}

static size_t append_u32(char *p, HOTK_U32 v)
{
    char tmp[10];
    size_t n = 0;
    size_t i;

    do {
        tmp[n] = (char)('0' + (v % 10));
        v /= 10;
        n++;
    } while (v != 0);
    for (i = 0; i < n; i++)
        p[i] = tmp[n - 1 - i];
    return n;
}

int hotk_status_line(const struct hot_status64 *st, char *buf,
                     size_t buflen, size_t *len_out)
{
    size_t n = 0;

    if (st == NULL || buf == NULL || len_out == NULL)
        return HOTK_ERANGE;
    if (buflen < HOTK_STATUS_LINE_MAX)
        return HOTK_ERANGE;
    n += append_lit(buf + n, "compat=");
    n += append_u32(buf + n, st->compat);
    n += append_lit(buf + n, " era=");
    n += append_u32(buf + n, st->era);
    n += append_lit(buf + n, " width=");
    n += append_u32(buf + n, st->width);
    buf[n] = '\n';
    n++;
    buf[n] = '\0';
    *len_out = n;
    return HOTK_OK;
}
