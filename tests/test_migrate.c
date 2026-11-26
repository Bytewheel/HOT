/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 200809L

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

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

static void check_bytes(const char *what, const uint8_t *got,
                        const uint8_t *want, size_t n)
{
    checks++;
    if (memcmp(got, want, n) == 0) {
        printf("ok   %s (%zu bytes golden)\n", what, n);
    } else {
        printf("FAIL %s\n got:", what);
        for (size_t i = 0; i < n; i++)
            printf(" %02x", got[i]);
        printf("\nwant:");
        for (size_t i = 0; i < n; i++)
            printf(" %02x", want[i]);
        printf("\n");
        fails++;
    }
}

static char tool[512];
static char scratch[256];

static void die(const char *why)
{
    fprintf(stderr, "test_migrate: %s\n", why);
    exit(2);
}

static void fpath(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s/%s", scratch, name);
}

static void put(const char *name, const void *data, size_t n)
{
    char p[320];
    FILE *f;

    fpath(p, sizeof p, name);
    f = fopen(p, "wb");
    if (f == NULL)
        die("cannot create fixture");
    if (n > 0 && fwrite(data, 1, n, f) != n)
        die("short fixture write");
    if (fclose(f) != 0)
        die("fixture close failed");
}

static size_t slurp(const char *name, uint8_t *buf, size_t cap)
{
    char p[320];
    FILE *f;
    size_t r;

    fpath(p, sizeof p, name);
    f = fopen(p, "rb");
    if (f == NULL)
        return SIZE_MAX;
    r = fread(buf, 1, cap, f);
    fclose(f);
    return r;
}

static int fexists(const char *name)
{
    char p[320];
    struct stat st;

    fpath(p, sizeof p, name);
    return stat(p, &st) == 0;
}

static int runf(const char *fmt, ...)
{
    char args[768];
    char cmd[2048];
    va_list ap;
    int rc;

    va_start(ap, fmt);
    vsnprintf(args, sizeof args, fmt, ap);
    va_end(ap);
    snprintf(cmd, sizeof cmd, "%s %s >/dev/null 2>&1", tool, args);
    rc = system(cmd);
    if (!WIFEXITED(rc))
        return -1;
    return WEXITSTATUS(rc);
}

int main(void)
{
    uint8_t got[512];
    char p[320];

    const char *env = getenv("HOTMIGRATE");
    snprintf(tool, sizeof tool, "\"%s\"",
             (env != NULL && env[0] != '\0') ? env : "tools/hotmigrate");

    const char *td = getenv("TMPDIR");
    snprintf(scratch, sizeof scratch, "%s/hotmigXXXXXX",
             (td != NULL && td[0] != '\0') ? td : "/tmp");
    if (mkdtemp(scratch) == NULL)
        die("cannot create scratch dir");

    if (runf("") != 1)
        die("cannot run the migration tool - run from the repo root or set "
            "HOTMIGRATE");

    puts("== worked example, byte-exact (docs/09) ==");
    {
        static const uint8_t in[12] = {
            0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00
        };
        static const uint8_t want[36] = {
            0x48, 0x4f, 0x54, 0x53, 0x02, 0x01, 0x00, 0x08,
            0x03, 0x00, 0x00, 0x00,
            0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80,
            0x00, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x80,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80
        };
        put("we.dat", in, 12);
        fpath(p, sizeof p, "we.dat");
        check_rc("migrate bin32 bounded", runf(
                     "--in-format bin32 --lower 0 --upper 4294967295 '%s'", p), 0);
        check("worked example size 36", slurp("we.dat", got, sizeof got) == 36);
        check_bytes("worked example golden", got, want, 36);
        check("backup pristine", slurp("we.dat.hotbak", got, sizeof got) == 12
              && memcmp(got, in, 12) == 0);
        check_rc("verify-only migrated", runf("--verify-only '%s'", p), 0);
    }

    puts("== byte-order opt-in (X9) ==");
    {
        static const uint8_t in[12] = {
            0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00
        };
        static const uint8_t want[36] = {
            0x48, 0x4f, 0x54, 0x53, 0x02, 0x09, 0x00, 0x08,
            0x03, 0x00, 0x00, 0x00,
            0x80, 0x00, 0x00, 0x00, 0x7f, 0xff, 0xff, 0xff,
            0x80, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00,
            0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
        put("be.dat", in, 12);
        fpath(p, sizeof p, "be.dat");
        check_rc("migrate --be", runf(
                     "--in-format bin32 --lower 0 --upper 4294967295 --be '%s'",
                     p), 0);
        check("BE size 36", slurp("be.dat", got, sizeof got) == 36);
        check_bytes("BE golden (flags 09, words BE, count LE)", got, want, 36);
    }

    puts("== era modes ==");
    {
        static const uint8_t in[4] = { 0xff, 0xff, 0xff, 0x7f };
        static const uint8_t want[20] = {
            0x48, 0x4f, 0x54, 0x53, 0x02, 0x01, 0x00, 0x08,
            0x01, 0x00, 0x00, 0x00,
            0xff, 0xff, 0xff, 0x7f, 0x01, 0x00, 0x00, 0x80
        };
        put("e1.dat", in, 4);
        fpath(p, sizeof p, "e1.dat");
        check_rc("migrate bin32 --era 1", runf(
                     "--in-format bin32 --era 1 '%s'", p), 0);
        check("era-1 size 20", slurp("e1.dat", got, sizeof got) == 20);
        check_bytes("era-1 golden", got, want, 20);
    }
    {
        static const uint8_t in[4] = { 0x00, 0x00, 0x01, 0x80 };
        static const uint8_t want_e0[20] = {
            0x48, 0x4f, 0x54, 0x53, 0x02, 0x01, 0x00, 0x08,
            0x01, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x01, 0x80, 0x01, 0x00, 0x00, 0x80
        };
        static const uint8_t want_e1[20] = {
            0x48, 0x4f, 0x54, 0x53, 0x02, 0x01, 0x00, 0x08,
            0x01, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x01, 0x80, 0x02, 0x00, 0x00, 0x80
        };
        put("u0.dat", in, 4);
        fpath(p, sizeof p, "u0.dat");
        check_rc("migrate u32 --era 0", runf(
                     "--in-format u32 --era 0 '%s'", p), 0);
        check("u32 era-0 size 20", slurp("u0.dat", got, sizeof got) == 20);
        check_bytes("u32 era 0 re-encoded (R5/R8)", got, want_e0, 20);
        put("u1.dat", in, 4);
        fpath(p, sizeof p, "u1.dat");
        check_rc("migrate u32 --era 1", runf(
                     "--in-format u32 --era 1 '%s'", p), 0);
        check("u32 era-1 size 20", slurp("u1.dat", got, sizeof got) == 20);
        check_bytes("u32 era 1 golden", got, want_e1, 20);
    }

    puts("== text and text32 (E3 text fields) ==");
    {
        static const char in[] = "2147483647\n-2147483648\n0\n";
        static const uint8_t want[36] = {
            0x48, 0x4f, 0x54, 0x53, 0x02, 0x01, 0x00, 0x08,
            0x03, 0x00, 0x00, 0x00,
            0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80,
            0x00, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x80,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80
        };
        put("t32.txt", in, sizeof in - 1);
        fpath(p, sizeof p, "t32.txt");
        check_rc("migrate text32 bounded", runf(
                     "--in-format text32 --lower 0 --upper 4294967295 '%s'", p), 0);
        check("text32 matches bin32 output",
              slurp("t32.txt", got, sizeof got) == 36
              && memcmp(got, want, 36) == 0);
    }
    {
        static const char in[] = "# leases\n\n  1234567890  \n915166800\n";
        static const uint8_t want[28] = {
            0x48, 0x4f, 0x54, 0x53, 0x02, 0x01, 0x00, 0x08,
            0x02, 0x00, 0x00, 0x00,
            0xd2, 0x02, 0x96, 0x49, 0x00, 0x00, 0x00, 0x00,
            0x50, 0x56, 0x8c, 0x36, 0x00, 0x00, 0x00, 0x00
        };
        put("t64.txt", in, sizeof in - 1);
        fpath(p, sizeof p, "t64.txt");
        check_rc("migrate text (comments/blanks/ws)", runf(
                     "--in-format text '%s'", p), 0);
        check("text size 28", slurp("t64.txt", got, sizeof got) == 28);
        check_bytes("text golden (untagged words)", got, want, 28);
    }

    puts("== refusals are loud, PATH untouched (M2/M8/R4/R1) ==");
    {
        static const uint8_t in[12] = {
            0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00
        };
        put("amb.dat", in, 12);
        fpath(p, sizeof p, "amb.dat");
        check_rc("ambiguity example (docs/09)", runf(
                     "--in-format bin32 --lower 0 --upper 4294967296 '%s'", p), 2);
        check("ambiguous PATH untouched",
              slurp("amb.dat", got, sizeof got) == 12 && memcmp(got, in, 12) == 0);
        check("no backup after refusal", !fexists("amb.dat.hotbak"));
        check("no partial output after refusal", !fexists("amb.dat.hot-new"));
    }
    {
        static const char neg[] = "-5\n";
        put("neg.txt", neg, sizeof neg - 1);
        fpath(p, sizeof p, "neg.txt");
        check_rc("text pre-1970 refused (R1)", runf(
                     "--in-format text '%s'", p), 2);
        check("neg PATH untouched", slurp("neg.txt", got, sizeof got) == 3);
    }
    {
        static const char junk[] = "123\nabc\n";
        put("junk.txt", junk, sizeof junk - 1);
        fpath(p, sizeof p, "junk.txt");
        check_rc("text junk line refused (M8)", runf(
                     "--in-format text '%s'", p), 2);
        check("junk PATH untouched", slurp("junk.txt", got, sizeof got) == 8);
    }
    {
        static const char big[] = "2147483648\n";
        put("big32.txt", big, 11);
        fpath(p, sizeof p, "big32.txt");
        check_rc("text32 out-of-int32 refused", runf(
                     "--in-format text32 --era 0 '%s'", p), 2);
    }
    {
        put("odd.dat", "\x01\x02\x03", 3);
        fpath(p, sizeof p, "odd.dat");
        check_rc("bin32 size not multiple of 4 refused", runf(
                     "--in-format bin32 --era 0 '%s'", p), 2);
        check("odd PATH untouched", slurp("odd.dat", got, sizeof got) == 3);
    }

    puts("== already-HOT handling (M7) ==");
    {
        static const uint8_t in[4] = { 0x01, 0x00, 0x00, 0x00 };
        static const uint8_t bad[12] = {
            0x48, 0x4f, 0x54, 0x53, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00
        };
        put("hot.dat", in, 4);
        fpath(p, sizeof p, "hot.dat");
        runf("--in-format bin32 --era 0 '%s'", p);
        check("setup migrated", slurp("hot.dat", got, sizeof got) == 20);
        memcpy(got + 256, got, 20);
        check_rc("re-run on migrated is a no-op", runf(
                     "--in-format bin32 --era 0 '%s'", p), 0);
        check("no-op leaves file unchanged",
              slurp("hot.dat", got, sizeof got) == 20
              && memcmp(got, got + 256, 20) == 0);
        put("bad.dat", bad, 12);
        fpath(p, sizeof p, "bad.dat");
        check_rc("HOTS magic but invalid refused", runf(
                     "--in-format bin32 --era 0 '%s'", p), 2);
        check("bad PATH untouched", slurp("bad.dat", got, sizeof got) == 12
              && memcmp(got, bad, 12) == 0);
        fpath(p, sizeof p, "we.dat.hotbak");
        check_rc("verify-only on legacy refused", runf(
                     "--verify-only '%s'", p), 2);
    }

    puts("== backup clobber guard (M5) ==");
    {
        static const uint8_t in[4] = { 0x01, 0x00, 0x00, 0x00 };
        static const char old[] = "OLD";
        put("m5.dat", in, 4);
        put("m5.dat.hotbak", old, 3);
        fpath(p, sizeof p, "m5.dat");
        check_rc("existing backup refuses migration", runf(
                     "--in-format bin32 --era 0 '%s'", p), 2);
        check("existing backup untouched",
              slurp("m5.dat.hotbak", got, sizeof got) == 3
              && memcmp(got, old, 3) == 0);
        check("m5 PATH untouched", slurp("m5.dat", got, sizeof got) == 4);
    }

    puts("== restore (M6) ==");
    {
        static const uint8_t in[12] = {
            0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00
        };
        put("res.dat", in, 12);
        fpath(p, sizeof p, "res.dat");
        runf("--in-format bin32 --lower 0 --upper 4294967295 '%s'", p);
        check_rc("restore", runf("--restore '%s'", p), 0);
        check("restore is byte-exact", slurp("res.dat", got, sizeof got) == 12
              && memcmp(got, in, 12) == 0);
        check("backup consumed", !fexists("res.dat.hotbak"));
        check_rc("restore without backup fails", runf(
                     "--restore '%s'", p), 3);
    }
    {
        static const char hello[] = "hello";
        static const uint8_t in[4] = { 0x01, 0x00, 0x00, 0x00 };
        put("m6.dat", hello, 5);
        put("m6.dat.hotbak", in, 4);
        fpath(p, sizeof p, "m6.dat");
        check_rc("restore refuses non-HOT PATH (M6)", runf(
                     "--restore '%s'", p), 2);
        check("non-HOT PATH untouched", slurp("m6.dat", got, sizeof got) == 5
              && memcmp(got, hello, 5) == 0);
        check("backup still there", slurp("m6.dat.hotbak", got, sizeof got) == 4);
    }
    {
        static const uint8_t in[12] = {
            0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00
        };
        put("crash.dat", in, 12);
        fpath(p, sizeof p, "crash.dat");
        runf("--in-format bin32 --lower 0 --upper 4294967295 '%s'", p);
        fpath(p, sizeof p, "crash.dat");
        unlink(p);
        check_rc("missing PATH with backup is a system error", runf(
                     "--in-format bin32 --era 0 '%s'", p), 3);
        check_rc("crash-window restore", runf("--restore '%s'", p), 0);
        check("crash-window restore is byte-exact",
              slurp("crash.dat", got, sizeof got) == 12
              && memcmp(got, in, 12) == 0);
    }

    puts("== determinism (M9) and empty input ==");
    {
        static const uint8_t in[12] = {
            0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00
        };
        static const uint8_t want_empty[12] = {
            0x48, 0x4f, 0x54, 0x53, 0x02, 0x01, 0x00, 0x08,
            0x00, 0x00, 0x00, 0x00
        };
        uint8_t first[36];

        put("det.dat", in, 12);
        fpath(p, sizeof p, "det.dat");
        runf("--in-format bin32 --lower 0 --upper 4294967295 '%s'", p);
        check("det run 1", slurp("det.dat", first, sizeof first) == 36);
        runf("--restore '%s'", p);
        runf("--in-format bin32 --lower 0 --upper 4294967295 '%s'", p);
        check("det run 2", slurp("det.dat", got, sizeof got) == 36);
        check("re-migration byte-identical (M9)",
              memcmp(got, first, 36) == 0);
        put("emp.dat", "", 0);
        fpath(p, sizeof p, "emp.dat");
        check_rc("empty bin32 migrates to empty header", runf(
                     "--in-format bin32 --era 0 '%s'", p), 0);
        check("empty golden", slurp("emp.dat", got, sizeof got) == 12
              && memcmp(got, want_empty, 12) == 0);
        check_rc("verify-only empty store", runf("--verify-only '%s'", p), 0);
    }

    puts("== usage errors ==");
    {
        check_rc("no arguments", runf(""), 1);
        check_rc("unknown format", runf("--in-format pcm '%s'", "nope"), 1);
        check_rc("bin32 without era context", runf(
                     "--in-format bin32 '%s'", "nope"), 1);
        check_rc("text with --era", runf(
                     "--in-format text --era 0 '%s'", "nope"), 1);
        check_rc("u32 without --era", runf(
                     "--in-format u32 '%s'", "nope"), 1);
        check_rc("u32 with bounds", runf(
                     "--in-format u32 --lower 0 --upper 1 '%s'", "nope"), 1);
        check_rc("--restore with --verify-only", runf(
                     "--restore --verify-only '%s'", "nope"), 1);
        check_rc("--lower without --upper", runf(
                     "--in-format bin32 --lower 0 '%s'", "nope"), 1);
    }

    char rm[320];
    snprintf(rm, sizeof rm, "rm -rf '%s'", scratch);
    if (system(rm) != 0)
        fprintf(stderr, "test_migrate: scratch cleanup failed\n");

    printf("%s: %d failures / %d checks\n",
           fails ? "TEST FAILED" : "TEST PASSED", fails, checks);
    return fails != 0;
}
