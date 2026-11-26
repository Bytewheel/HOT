/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-only
 */

#ifndef HOT_KMOD_H
#define HOT_KMOD_H

/*
 * HOT kernel-side time ABI -- kmod/hot_time (normative:
 * docs/10-kernel-time.md; every MUST of docs/03 remains in force).
 *
 * Dual-mode header: builds in kernel context (kmod/hot_time.c, the
 * misc-device wrapper) and in plain userspace (kmod/hot_time_core.c
 * and the T17 rig, tests/test_kmod.c). Payloads carry fixed-width
 * types only -- uapi __s64/__s32/__u32 in kernel context, stdint
 * types in userspace -- naturally aligned, no pointers, no implicit
 * padding (K2/K6): one ABI for 32- and 64-bit callers, byte-identical
 * on both legs. nr values are append-only; a layout change is a new
 * nr, never a redefinition (K3).
 */

#ifdef __KERNEL__

#include <linux/ioctl.h>
#include <linux/stddef.h>
#include <linux/types.h>

#define HOTK_S64 __s64
#define HOTK_S32 __s32
#define HOTK_U32 __u32

#else

#include <stddef.h>
#include <stdint.h>
#include <sys/ioctl.h>

#define HOTK_S64 int64_t
#define HOTK_S32 int32_t
#define HOTK_U32 uint32_t

#endif

/* ioctl magic 'H' (0x48): the same byte as the wire magics "H1"/"H2"
 * but a disjoint namespace (docs/10). */
#define HOT_TIME_IOC_MAGIC 0x48

/* nr allocation (K3): 0x01-0x03 assigned; append-only, never
 * redefined or removed. */
#define HOT_TIME_IOC_NR_GET32     0x01
#define HOT_TIME_IOC_NR_GET64     0x02
#define HOT_TIME_IOC_NR_GETSTATUS 0x03

/* Frozen legacy shape -- the B3 template payload, 8 bytes. */
struct hot_timeval32 {
    HOTK_S32 tv_sec;   /* seconds since epoch, signed */
    HOTK_S32 tv_usec;  /* microseconds within the second */
};

/* Widened replacement payload, 16 bytes. */
struct hot_timespec64 {
    HOTK_S64 tv_sec;   /* seconds since epoch, signed */
    HOTK_S64 tv_nsec;  /* nanoseconds, [0, 10^9) */
};

/* Binary status mirror, 24 bytes (K4). */
struct hot_status64 {
    HOTK_S64 now_sec;  /* ktime_get_real_seconds() */
    HOTK_U32 era;      /* R2 era of now_sec */
    HOTK_U32 width;    /* 64 or 32 (CONFIG_64BIT) */
    HOTK_U32 compat;   /* docs/03 formula */
    HOTK_U32 reserved; /* written zero, ignored by callers (K6) */
};

/* Command numbers: computed via the generic _IOC macros, never
 * hand-written (K3). Worked values (docs/10): 0x80084801,
 * 0x80104802, 0x80184803. */
#define HOT_TIME_IOC_GET32 \
    _IOR(HOT_TIME_IOC_MAGIC, HOT_TIME_IOC_NR_GET32, struct hot_timeval32)
#define HOT_TIME_IOC_GET64 \
    _IOR(HOT_TIME_IOC_MAGIC, HOT_TIME_IOC_NR_GET64, struct hot_timespec64)
#define HOT_TIME_IOC_GETSTATUS \
    _IOR(HOT_TIME_IOC_MAGIC, HOT_TIME_IOC_NR_GETSTATUS, struct hot_status64)

/* Core status codes: stable and arch-independent. Only the kernel
 * wrapper maps these to errnos (-EOVERFLOW, -ENOTTY, -ERANGE). */
#define HOTK_OK        0
#define HOTK_EOVERFLOW 1
#define HOTK_ENOTTY    2
#define HOTK_ERANGE    3

/* The read() line "compat=<0|1> era=<n> width=<32|64>\n" plus NUL
 * always fits (K4). */
#define HOTK_STATUS_LINE_MAX 64

/*
 * Pure core (kmod/hot_time_core.c): dispatch and validation only --
 * no kernel calls, no copy_to_user; the wrapper supplies the clock
 * and does the copying. All functions return HOTK_* codes and never
 * truncate, wrap, saturate, or guess (K5). On HOTK_EOVERFLOW the
 * output is left untouched (docs/10 GET32 semantics).
 */
int hotk_cmd_valid(unsigned int cmd);
int hotk_get32(HOTK_S64 now_sec, HOTK_S64 now_nsec,
               struct hot_timeval32 *out);
int hotk_get64(HOTK_S64 now_sec, HOTK_S64 now_nsec,
               struct hot_timespec64 *out);
int hotk_status(HOTK_S64 now_sec, HOTK_U32 width,
                struct hot_status64 *out);
int hotk_status_line(const struct hot_status64 *st, char *buf,
                     size_t buflen, size_t *len_out);

#endif
