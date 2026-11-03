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
 * cross-arch-leg posture). Run from the repo root. */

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

int main(void)
{
    char expected[8192];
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
