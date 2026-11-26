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

/* T18 (V-C1, docs/11): drives tools/hotmanifest over a cc-built
 * fixture tree. HOTMANIFEST overrides the tool binary (the
 * HOTMIGRATE pattern); the i686 members need -m32 and the fixture
 * block SKIPs where the toolchain is absent (the T17 i686 leg /
 * cross-arch-leg posture). Covers the doc's rig list: worked
 * example byte-exact (items 1-2), mixed link (3), strict FAIL/PASS
 * around an in-place rebuild (4), determinism (5), edge artifacts -
 * ET_REL, truncated ELF, the nostdlib N4 escape, env-on/absent PATH,
 * x86_64 variants (6-7). Run from the repo root. */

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

static char tool[512];
static char scratch[256];
static char root[288];      /* scratch/demo: the walked tree */
static char srcp[288];      /* scratch/src: fixture sources, outside it */

static void die(const char *why)
{
    fprintf(stderr, "test_manifest: %s\n", why);
    exit(2);
}

static int runsh(const char *fmt, ...)
{
    char args[1024];
    va_list ap;
    int rc;

    va_start(ap, fmt);
    vsnprintf(args, sizeof args, fmt, ap);
    va_end(ap);
    rc = system(args);
    if (!WIFEXITED(rc))
        return -1;
    return WEXITSTATUS(rc);
}

/* run the tool with stdout captured to scratch/out and PATH pinned
 * (N6: interpreter PATH resolution is environment input, N8); returns
 * its exit code */
static int run_tool_pathenv(const char *pathenv, const char *fmt, ...)
{
    char args[1024];
    char cmd[2304];
    va_list ap;
    int rc;

    va_start(ap, fmt);
    vsnprintf(args, sizeof args, fmt, ap);
    va_end(ap);
    snprintf(cmd, sizeof cmd,
             "PATH='%s' \"%s\" %s >'%s/out' 2>/dev/null", pathenv, tool, args,
             scratch);
    rc = system(cmd);
    if (!WIFEXITED(rc))
        return -1;
    return WEXITSTATUS(rc);
}

/* run the tool with stdout captured to scratch/out; returns its exit
 * code (out stays in scratch, never inside the walked tree) */
static int run_tool(const char *fmt, ...)
{
    char args[1024];
    char cmd[2048];
    va_list ap;
    int rc;

    va_start(ap, fmt);
    vsnprintf(args, sizeof args, fmt, ap);
    va_end(ap);
    snprintf(cmd, sizeof cmd,
             "\"%s\" %s >'%s/out' 2>/dev/null", tool, args, scratch);
    rc = system(cmd);
    if (!WIFEXITED(rc))
        return -1;
    return WEXITSTATUS(rc);
}

static size_t read_out(char *buf, size_t cap)
{
    char p[320];
    FILE *f;
    size_t r;

    snprintf(p, sizeof p, "%s/out", scratch);
    f = fopen(p, "rb");
    if (f == NULL)
        return SIZE_MAX;
    r = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[r] = '\0';
    return r;
}

static char last_out[8192];

static int out_equals(const char *expected)
{
    if (read_out(last_out, sizeof last_out) == SIZE_MAX)
        return 0;
    return strcmp(last_out, expected) == 0;
}

static void write_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "wb");

    if (f == NULL)
        die("cannot create fixture file");
    if (fwrite(content, 1, strlen(content), f) != strlen(content))
        die("short fixture write");
    if (fclose(f) != 0)
        die("fixture close failed");
}

static void cc_die(const char *fmt, ...)
{
    char args[1024];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(args, sizeof args, fmt, ap);
    va_end(ap);
    if (runsh("cc %s >/dev/null 2>&1", args) != 0)
        die("fixture compile failed (cc is required for T18)");
}

static const char XSRC[] =
    "#include <sys/stat.h>\n"
    "#include <sys/time.h>\n"
    "#include <time.h>\n"
    "int main(void)\n"
    "{\n"
    "    struct stat st;\n"
    "    struct timespec ts;\n"
    "    struct tm *tm;\n"
    "    time_t t = time(0);\n"
    "    clock_gettime(CLOCK_REALTIME, &ts);\n"
    "    gettimeofday(0, 0);\n"
    "    tm = localtime(&t);\n"
    "    stat(\"/etc/hostname\", &st);\n"
    "    return tm != 0 ? 0 : 1;\n"
    "}\n";

static const char NOTIME_SRC[] = "int main(void){return 0;}\n";

/* the mixed link (item 3): one TU compiled per mode, linked together
 * - imports both indicator columns, so N2 classes it REBUILD (a
 * mixed link is a not-yet-rebuilt link) */
static const char MIX_SRC[] =
    "#include <time.h>\n"
    "time_t mix_probe(void)\n"
    "{\n"
    "    return time(0);\n"
    "}\n";

/* libc-free static (item 6): zero indicator symbols in .symtab - the
 * sole N4 escape; the int 0x80 exit keeps it a real (unrun) artifact */
static const char NOSTDLIB_SRC[] =
    "void _start(void)\n"
    "{\n"
    "    __asm__ volatile (\"movl $1, %eax; xorl %ebx, %ebx; int $0x80\");\n"
    "}\n";

static void build_demo_tree(void)
{
    char p[512];
    char line[512];

    if (runsh("mkdir -p '%s/bin' '%s/lib' '%s/src'", root, root, scratch) != 0)
        die("cannot create fixture dirs");
    snprintf(p, sizeof p, "%s/x.c", srcp);
    write_file(p, XSRC);
    snprintf(p, sizeof p, "%s/notime.c", srcp);
    write_file(p, NOTIME_SRC);
    snprintf(p, sizeof p, "%s/mixtb.c", srcp);
    write_file(p, MIX_SRC);
    snprintf(p, sizeof p, "%s/nolibc.c", srcp);
    write_file(p, NOSTDLIB_SRC);
    snprintf(p, sizeof p, "%s/README.txt", root);
    write_file(p, "just a data file\n");

    cc_die("-m32 -o '%s/bin/dyn32' '%s/x.c'", root, srcp);
    cc_die("-m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -o '%s/bin/dyn32tb' "
           "'%s/x.c'", root, srcp);
    cc_die("-o '%s/bin/dyn64' '%s/x.c'", root, srcp);
    if (runsh("cp '%s/bin/dyn32' '%s/bin/interp32'", root, root) != 0)
        die("cannot copy interp32");
    cc_die("-m32 -o '%s/bin/notime32' '%s/notime.c'", root, srcp);
    cc_die("-m32 -static-pie -o '%s/bin/spie32' '%s/x.c'", root, srcp);
    cc_die("-m32 -static -o '%s/bin/stat32u' '%s/x.c'", root, srcp);
    if (runsh("strip -o '%s/bin/stat32' '%s/bin/stat32u'", root, root) != 0)
        die("cannot strip stat32");
    /* the shebang targets the fixture root exactly as docs/11
     * substitutes /demo; N6 classes it via interp32 */
    snprintf(p, sizeof p, "%s/bin/tool32.sh", root);
    snprintf(line, sizeof line, "#!%s/bin/interp32\n", root);
    write_file(p, line);
    cc_die("-m32 -shared -fPIC -o '%s/lib/lib32.so' '%s/x.c'", root, srcp);
}

/* the docs/11 worked example with the fixture root substituted for
 * /demo; result_line selects default/strict rendering */
static void build_expected(char *out, size_t cap, const char *result_line)
{
    snprintf(out, cap,
             "%s/bin/dyn32 elf32 dyn glibc legacy REBUILD rebuild with _TIME_BITS=64 (C1)\n"
             "%s/bin/dyn32tb elf32 dyn glibc time64 OK rebuilt (C1)\n"
             "%s/bin/dyn64 elf64 dyn glibc native OK native 64-bit time_t\n"
             "%s/bin/interp32 elf32 dyn glibc legacy REBUILD rebuild with _TIME_BITS=64 (C1)\n"
             "%s/bin/notime32 elf32 dyn glibc none OK no time ABI on the artifact surface\n"
             "%s/bin/spie32 elf32 static - ? UNKNOWN rebuild from source (A4); no runtime remediation\n"
             "%s/bin/stat32 elf32 static - ? UNKNOWN rebuild from source (A4); no runtime remediation\n"
             "%s/bin/stat32u elf32 static - ? UNKNOWN rebuild from source (A4); no runtime remediation\n"
             "%s/bin/tool32.sh elf32 script glibc legacy REBUILD via %s/bin/interp32 (C2)\n"
             "%s/lib/lib32.so elf32 shared glibc legacy REBUILD rebuild with _TIME_BITS=64 (C1)\n"
             "hotmanifest: 11 files scanned, 10 artifacts: 3 ok, 4 rebuild, 3 unknown, 0 verify, 0 other\n"
             "%s",
             root, root, root, root, root, root, root, root, root, root, root,
             result_line);
}

/* the demo tree after the work list executes (item 4): dyn32,
 * interp32, lib32.so rebuilt with the A1 pair; the statics replaced
 * from source (a static rebuild can never clear N4, so the
 * replacement is the same source built dynamic+time64); tool32.sh
 * mirrors the rebuilt interp32 */
static void build_expected_rebuilt(char *out, size_t cap, const char *result_line)
{
    snprintf(out, cap,
             "%s/bin/dyn32 elf32 dyn glibc time64 OK rebuilt (C1)\n"
             "%s/bin/dyn32tb elf32 dyn glibc time64 OK rebuilt (C1)\n"
             "%s/bin/dyn64 elf64 dyn glibc native OK native 64-bit time_t\n"
             "%s/bin/interp32 elf32 dyn glibc time64 OK rebuilt (C1)\n"
             "%s/bin/notime32 elf32 dyn glibc none OK no time ABI on the artifact surface\n"
             "%s/bin/spie32 elf32 dyn glibc time64 OK rebuilt (C1)\n"
             "%s/bin/stat32 elf32 dyn glibc time64 OK rebuilt (C1)\n"
             "%s/bin/stat32u elf32 dyn glibc time64 OK rebuilt (C1)\n"
             "%s/bin/tool32.sh elf32 script glibc time64 OK via %s/bin/interp32 (C2)\n"
             "%s/lib/lib32.so elf32 shared glibc time64 OK rebuilt (C1)\n"
             "hotmanifest: 11 files scanned, 10 artifacts: 10 ok, 0 rebuild, 0 unknown, 0 verify, 0 other\n"
             "%s",
             root, root, root, root, root, root, root, root, root, root, root,
             result_line);
}

/* expectation for a single-artifact operand run: caller renders the
 * artifact line; the summary follows from the class */
static void build_single(char *out, size_t cap, const char *line,
                         const char *klass, const char *result_line)
{
    unsigned ok = 0, rb = 0, un = 0, vf = 0, ot = 0;

    if (strcmp(klass, "OK") == 0)
        ok = 1;
    else if (strcmp(klass, "REBUILD") == 0)
        rb = 1;
    else if (strcmp(klass, "UNKNOWN") == 0)
        un = 1;
    else if (strcmp(klass, "VERIFY") == 0)
        vf = 1;
    else
        ot = 1;
    snprintf(out, cap,
             "%s\n"
             "hotmanifest: 1 files scanned, 1 artifacts: %u ok, %u rebuild, "
             "%u unknown, %u verify, %u other\n%s",
             line, ok, rb, un, vf, ot, result_line);
}

static const char DEFRESULT[] =
    "hotmanifest: inventory complete - findings are the product (N9); "
    "--strict gates them\n";

int main(void)
{
    char expected[8192];
    char line[1024];
    char p[512];
    char edge[320], edgebin[320], envs[320];
    int have32;

    const char *env = getenv("HOTMANIFEST");
    snprintf(tool, sizeof tool, "%s",
             (env != NULL && env[0] != '\0') ? env : "tools/hotmanifest");

    const char *td = getenv("TMPDIR");
    snprintf(scratch, sizeof scratch, "%s/hotmanXXXXXX",
             (td != NULL && td[0] != '\0') ? td : "/tmp");
    if (mkdtemp(scratch) == NULL)
        die("cannot create scratch dir");
    snprintf(root, sizeof root, "%s/demo", scratch);
    snprintf(srcp, sizeof srcp, "%s/src", scratch);

    if (run_tool("") != 1)
        die("cannot run the manifest tool - run from the repo root or set "
            "HOTMANIFEST");

    /* the i686 fixture members need -m32; SKIP the block without it */
    have32 = runsh("printf 'int main(void){return 0;}' | "
                   "cc -m32 -x c -o '%s/p32' - >/dev/null 2>&1", scratch) == 0;

    if (have32) {
        build_demo_tree();

        puts("== worked example (docs/11, byte-exact) ==");
        check_rc("default run exits 0 (N9: findings are the product)",
                 run_tool("'%s'", root), 0);
        build_expected(expected, sizeof expected,
                       "hotmanifest: inventory complete - findings are the "
                       "product (N9); --strict gates them\n");
        check("worked-example stdout byte-exact (script line joins with N6)",
              out_equals(expected));

        check_rc("strict run exits 2 (REBUILD + UNKNOWN remain)",
                 run_tool("--strict '%s'", root), 2);
        build_expected(expected, sizeof expected,
                       "hotmanifest: FAIL (strict) - 4 rebuild, 3 unknown "
                       "remain (A4/C1 incomplete)\n");
        check("strict stdout differs only in the result line",
              out_equals(expected));

        puts("== determinism (N8) ==");
        run_tool("'%s'", root);
        runsh("cp '%s/out' '%s/out.a'", scratch, scratch);
        run_tool("'%s'", root);
        runsh("cp '%s/out' '%s/out.b'", scratch, scratch);
        check("two default runs byte-identical (N8: drift is signal)",
              runsh("cmp -s '%s/out.a' '%s/out.b'", scratch, scratch) == 0);

        puts("== strict PASS after the work list executes (item 4) ==");
        /* the C1 rebuilds, in place */
        cc_die("-m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -o '%s/bin/dyn32' "
               "'%s/x.c'", root, srcp);
        cc_die("-m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -o "
               "'%s/bin/interp32' '%s/x.c'", root, srcp);
        cc_die("-m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -shared -fPIC -o "
               "'%s/lib/lib32.so' '%s/x.c'", root, srcp);
        /* the A4 replacements: a static rebuild can never clear N4, so
         * the statics are rebuilt from the same source as dynamic+time64 */
        cc_die("-m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -o '%s/bin/spie32' "
               "'%s/x.c'", root, srcp);
        cc_die("-m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -o '%s/bin/stat32' "
               "'%s/x.c'", root, srcp);
        cc_die("-m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -o "
               "'%s/bin/stat32u' '%s/x.c'", root, srcp);
        check_rc("strict run exits 0 after in-place rebuild",
                 run_tool("--strict '%s'", root), 0);
        build_expected_rebuilt(expected, sizeof expected,
                               "hotmanifest: PASS (strict) - no REBUILD or "
                               "UNKNOWN artifacts remain\n");
        check("post-rebuild stdout byte-exact (all 10 lines OK)",
              out_equals(expected));

        puts("== mixed link (item 3: one TU per mode) ==");
        cc_die("-m32 -c -o '%s/xleg.o' '%s/x.c'", scratch, srcp);
        cc_die("-m32 -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -c -o '%s/xtb.o' "
               "'%s/mixtb.c'", scratch, srcp);
        cc_die("-m32 -o '%s/mixed32' '%s/xleg.o' '%s/xtb.o'",
               scratch, scratch, scratch);
        check_rc("mixed-link run exits 0 (N9)", run_tool("'%s/mixed32'", scratch), 0);
        snprintf(line, sizeof line,
                 "%s/mixed32 elf32 dyn glibc legacy REBUILD rebuild with "
                 "_TIME_BITS=64 (C1)", scratch);
        build_single(expected, sizeof expected, line, "REBUILD", DEFRESULT);
        check("mixed link imports both columns -> REBUILD (N2: mixed is not "
              "rebuilt)", out_equals(expected));

        puts("== edge artifacts (items 6-7) ==");
        snprintf(edge, sizeof edge, "%s/edge", scratch);
        snprintf(edgebin, sizeof edgebin, "%s/edgebin", scratch);
        snprintf(envs, sizeof envs, "%s/envs", scratch);
        if (runsh("mkdir -p '%s' '%s' '%s'", edge, edgebin, envs) != 0)
            die("cannot create edge fixture dirs");
        cc_die("-m32 -c -o '%s/rel32.o' '%s/x.c'", edge, srcp);
        if (runsh("head -c 40 '%s/mixed32' > '%s/trunc32'", scratch, edge) != 0)
            die("cannot create trunc32");
        cc_die("-m32 -nostdlib -static -o '%s/nolibc32' '%s/nolibc.c'",
               edge, srcp);
        cc_die("-static -o '%s/stat64' '%s/x.c'", edge, srcp);
        cc_die("-shared -fPIC -o '%s/lib64.so' '%s/x.c'", edge, srcp);
        check_rc("edge tree walk exits 0 (N9)", run_tool("'%s'", edge), 0);
        snprintf(expected, sizeof expected,
                 "%s/lib64.so elf64 shared glibc native OK native 64-bit time_t\n"
                 "%s/nolibc32 elf32 static - none OK no time ABI on the artifact surface\n"
                 "%s/rel32.o elf32 rel - none OTHER not a userspace runtime artifact\n"
                 "%s/stat64 elf64 static - native OK native 64-bit time_t\n"
                 "%s/trunc32 elf32 unknown - ? UNKNOWN unparseable ELF (N1)\n"
                 "hotmanifest: 5 files scanned, 5 artifacts: 3 ok, 0 rebuild, 1 unknown, 0 verify, 1 other\n"
                 "%s",
                 edge, edge, edge, edge, edge, DEFRESULT);
        check("edge artifacts: rel/OTHER, trunc/N1, nostdlib N4 escape, "
              "elf64 static+shared OK (N3)", out_equals(expected));
        check_rc("edge tree strict exits 2 (trunc32 UNKNOWN remains)",
                 run_tool("--strict '%s'", edge), 2);

        puts("== N6 env indirection under a controlled PATH ==");
        if (runsh("cp '%s/mixed32' '%s/hotedgeint'", scratch, edgebin) != 0)
            die("cannot copy hotedgeint");
        snprintf(p, sizeof p, "%s/envvar.sh", envs);
        write_file(p, "#!/usr/bin/env hotedgeint\n");
        check_rc("env script, NAME absent from PATH: exit 0 (N9)",
                 run_tool_pathenv("/nonexistent", "'%s'", p), 0);
        snprintf(line, sizeof line,
                 "%s ? script - ? UNKNOWN unresolvable interpreter (N6)", p);
        build_single(expected, sizeof expected, line, "UNKNOWN", DEFRESULT);
        check("env NAME not on PATH -> UNKNOWN (N6)", out_equals(expected));
        check_rc("env script, NAME on PATH: exit 0 (N9)",
                 run_tool_pathenv(edgebin, "'%s'", p), 0);
        snprintf(line, sizeof line,
                 "%s elf32 script glibc legacy REBUILD via %s/hotedgeint (C2)",
                 p, edgebin);
        build_single(expected, sizeof expected, line, "REBUILD", DEFRESULT);
        check("same bytes, NAME on PATH -> resolved + mirrored (N6; PATH is "
              "environment input, N8)", out_equals(expected));
    } else {
        puts("SKIP: no -m32 toolchain on this host (i686 fixture members)");
    }

    puts("== usage and system errors ==");
    check_rc("no arguments", run_tool(""), 1);
    check_rc("unknown option", run_tool("--bogus x"), 1);
    check_rc("missing PATH", run_tool("'%s/nope'", scratch), 3);

    if (runsh("rm -rf '%s'", scratch) != 0)
        fprintf(stderr, "test_manifest: scratch cleanup failed\n");

    printf("%s: %d failures / %d checks\n",
           fails ? "TEST FAILED" : "TEST PASSED", fails, checks);
    return fails != 0;
}
