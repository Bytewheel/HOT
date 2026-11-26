// Copyright 2026 ByteWheel
// SPDX-License-Identifier: GPL-2.0-only
/*
 * kmod/hot_time -- the misc-device wrapper (normative:
 * docs/10-kernel-time.md). Kernel-only: it supplies the clock
 * (ktime_get_real_ts64 / ktime_get_real_seconds), does the
 * copy_to_user, and maps the core's stable HOTK_* codes to errnos;
 * every decision lives in the testable core (kmod/hot_time_core.c),
 * which the T17 rig (tests/test_kmod.c) runs as plain userspace.
 *
 * Observer only (K7): /dev/hot_time is read-only (mode 0444) and
 * exposes no clock-setting path of any kind. read() returns exactly
 * one status line (K4). The ioctls never truncate, wrap, or saturate:
 * GET32 refuses with -EOVERFLOW and leaves the user buffer untouched
 * (B3/K3/K5). One ABI for 32- and 64-bit callers (K2): .compat_ioctl
 * points at the same handler; no compat translation exists.
 */

#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/time64.h>
#include <linux/uaccess.h>

#include "hot/kmod.h"

/* One translation unit, two files (see kmod/Makefile): kbuild's
 * composite-module rule cannot link a part named hot_time.o into a
 * module named hot_time.o, and the docs/10 file names are normative,
 * so the kernel build compiles the wrapper with the core included.
 * The core remains a standalone TU everywhere it is verified -- T17
 * (tests/test_kmod.c) and the clang-tidy list build it directly. */
#include "hot_time_core.c"

/* K4: width is the host/arch view (CONFIG_64BIT), never the
 * calling process's -- the per-process bit is hot_compat_active(). */
#ifdef CONFIG_64BIT
#define HOT_ARCH_WIDTH 64
#else
#define HOT_ARCH_WIDTH 32
#endif

/* Only the wrapper maps HOTK_* codes to errnos (docs/10): arch
 * errno-numbering differences stay out of the testable core. */
static int hotk_to_errno(int code)
{
    switch (code) {
    case HOTK_EOVERFLOW:
        return -EOVERFLOW;
    case HOTK_ENOTTY:
        return -ENOTTY;
    default:                        /* HOTK_ERANGE and anything unknown */
        return -ERANGE;
    }
}

/* K4: exactly one line per read() -- "compat=<0|1> era=<n>
 * width=<32|64>\n" -- agreeing with HOT_TIME_IOC_GETSTATUS. A buffer
 * too small for the whole line is an error, never a partial line
 * (K5); a second read is EOF. */
static ssize_t hot_time_read(struct file *file, char __user *buf,
                             size_t count, loff_t *ppos)
{
    struct hot_status64 st;
    char line[HOTK_STATUS_LINE_MAX];
    size_t len = 0;
    int rc;

    if (*ppos != 0)
        return 0;
    rc = hotk_status((HOTK_S64)ktime_get_real_seconds(), HOT_ARCH_WIDTH,
                     &st);
    if (rc != HOTK_OK)
        return hotk_to_errno(rc);
    rc = hotk_status_line(&st, line, sizeof(line), &len);
    if (rc != HOTK_OK)
        return hotk_to_errno(rc);
    if (count < len)
        return -EINVAL;
    if (copy_to_user(buf, line, len))
        return -EFAULT;
    *ppos += len;
    return len;
}

/* K3: dispatch matches the exact command value via the core; unknown
 * magic, unassigned nr, wrong direction, or wrong size -> -ENOTTY. */
static long hot_time_ioctl(struct file *file, unsigned int cmd,
                           unsigned long arg)
{
    void __user *up = (void __user *)arg;
    struct timespec64 ts;
    int rc;

    if (hotk_cmd_valid(cmd) != HOTK_OK)
        return -ENOTTY;

    switch (cmd) {
    case HOT_TIME_IOC_GET32: {
        struct hot_timeval32 v32;

        ktime_get_real_ts64(&ts);
        rc = hotk_get32((HOTK_S64)ts.tv_sec, (HOTK_S64)ts.tv_nsec, &v32);
        if (rc != HOTK_OK)
            return hotk_to_errno(rc);   /* buffer left untouched (B3) */
        if (copy_to_user(up, &v32, sizeof(v32)))
            return -EFAULT;
        return 0;
    }
    case HOT_TIME_IOC_GET64: {
        struct hot_timespec64 v64;

        ktime_get_real_ts64(&ts);
        rc = hotk_get64((HOTK_S64)ts.tv_sec, (HOTK_S64)ts.tv_nsec, &v64);
        if (rc != HOTK_OK)
            return hotk_to_errno(rc);
        if (copy_to_user(up, &v64, sizeof(v64)))
            return -EFAULT;
        return 0;
    }
    case HOT_TIME_IOC_GETSTATUS: {
        struct hot_status64 st;

        rc = hotk_status((HOTK_S64)ktime_get_real_seconds(),
                         HOT_ARCH_WIDTH, &st);
        if (rc != HOTK_OK)
            return hotk_to_errno(rc);
        if (copy_to_user(up, &st, sizeof(st)))
            return -EFAULT;
        return 0;
    }
    default:
        return -ENOTTY;
    }
}

static const struct file_operations hot_time_fops = {
    .owner          = THIS_MODULE,
    .read           = hot_time_read,
    .unlocked_ioctl = hot_time_ioctl,
    .compat_ioctl   = hot_time_ioctl,   /* K2: same ABI both widths */
};

static struct miscdevice hot_time_misc = {
    .minor = MISC_DYNAMIC_MINOR,
    .name  = "hot_time",
    .mode  = 0444,                       /* K7: observer only */
    .fops  = &hot_time_fops,
};

static int __init hot_time_init(void)
{
    int rc = misc_register(&hot_time_misc);

    if (rc != 0) {
        pr_err("hot_time: misc_register failed: %d\n", rc);
        return rc;
    }
    pr_info("hot_time: /dev/hot_time up (magic 0x48, nr 0x01-0x03)\n");
    return 0;
}

static void __exit hot_time_exit(void)
{
    misc_deregister(&hot_time_misc);
}

module_init(hot_time_init);
module_exit(hot_time_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("ByteWheel");
MODULE_DESCRIPTION("HOT kernel-side reference time module (docs/10-kernel-time.md)");
