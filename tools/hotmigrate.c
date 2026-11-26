/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hot/store.h"
#include "hot/time.h"

#define EXIT_OK     0
#define EXIT_USAGE  1
#define EXIT_REFUSE 2
#define EXIT_SYSTEM 3

enum in_format { FMT_BIN32, FMT_U32, FMT_TEXT, FMT_TEXT32 };

static void usage(FILE *out)
{
    fputs("usage: hotmigrate --in-format bin32 [--era N | --lower SEC --upper SEC] [--be] PATH\n"
          "       hotmigrate --in-format u32 --era N [--be] PATH\n"
          "       hotmigrate --in-format text [--be] PATH\n"
          "       hotmigrate --in-format text32 [--era N | --lower SEC --upper SEC] [--be] PATH\n"
          "       hotmigrate --restore PATH\n"
          "       hotmigrate --verify-only PATH\n", out);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n != 0 ? n : 1);

    if (p == NULL) {
        fprintf(stderr, "hotmigrate: out of memory\n");
        exit(EXIT_SYSTEM);
    }
    return p;
}

static char *suffixed(const char *path, const char *suf)
{
    size_t a = strlen(path), b = strlen(suf);
    char *s = xmalloc(a + b + 1);

    memcpy(s, path, a);
    memcpy(s + a, suf, b + 1);
    return s;
}

static uint8_t *read_file(const char *path, size_t *len_out, const char *bak_hint)
{
    struct stat hint;
    FILE *f = fopen(path, "rb");

    if (f == NULL) {
        fprintf(stderr, "hotmigrate: cannot open %s: %s\n", path, strerror(errno));
        if (bak_hint != NULL && stat(bak_hint, &hint) == 0)
            fprintf(stderr, "hotmigrate: note: backup exists at %s -- recover with: "
                    "hotmigrate --restore %s\n", bak_hint, path);
        exit(EXIT_SYSTEM);
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fprintf(stderr, "hotmigrate: %s: seek failed: %s\n", path, strerror(errno));
        exit(EXIT_SYSTEM);
    }
    long sz = ftell(f);
    if (sz < 0) {
        fprintf(stderr, "hotmigrate: %s: size unknown: %s\n", path, strerror(errno));
        exit(EXIT_SYSTEM);
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fprintf(stderr, "hotmigrate: %s: rewind failed: %s\n", path, strerror(errno));
        exit(EXIT_SYSTEM);
    }
    uint8_t *buf = xmalloc((size_t)sz + 1);
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "hotmigrate: %s: short read\n", path);
        exit(EXIT_SYSTEM);
    }
    fclose(f);
    buf[(size_t)sz] = 0;
    *len_out = (size_t)sz;
    return buf;
}

static uint32_t hdr_count(const uint8_t *buf)
{
    return (uint32_t)buf[8] | ((uint32_t)buf[9] << 8)
         | ((uint32_t)buf[10] << 16) | ((uint32_t)buf[11] << 24);
}

static int hot_storage_valid(uint8_t *buf, size_t len, uint32_t *count)
{
    uint32_t n = 0;

    if (len < HOT_STORE_HDR || memcmp(buf, "HOTS", 4) != 0)
        return -1;
    int rc = hot_store_v2_decode_words(buf, len, NULL, 0, &n);
    if (rc == 0) {
        *count = 0;
        return 0;
    }
    if (rc != HOT_ENOSPC)
        return -1;
    n = hdr_count(buf);
    hot_time_t *w = xmalloc((size_t)n * sizeof *w);
    uint32_t n2 = 0;
    rc = hot_store_v2_decode_words(buf, len, w, n, &n2);
    free(w);
    if (rc == 0 && n2 == n) {
        *count = n;
        return 0;
    }
    return -1;
}

static int opt_i64(const char *s, int64_t *out)
{
    char *end;
    errno = 0;
    long long v = strtoll(s, &end, 10);

    if (end == s || *end != '\0' || errno == ERANGE)
        return -1;
    *out = (int64_t)v;
    return 0;
}

static int opt_era(const char *s, uint32_t *out)
{
    char *end;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);

    if (end == s || *end != '\0' || errno == ERANGE || v > HOT_ERA_MAX)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

static int parse_text_lines(char *text, size_t len, int want32,
                            int64_t **vals, uint32_t *n_out)
{
    if (len > 0 && memchr(text, '\0', len) != NULL) {
        fprintf(stderr, "hotmigrate: refusing: NUL byte in text input\n");
        return -1;
    }

    size_t cap = 64, n = 0;
    int64_t *a = xmalloc(cap * sizeof *a);
    char *q = text;
    char *end = text + len;
    uint32_t line_no = 0;

    while (q < end) {
        char *eol = memchr(q, '\n', (size_t)(end - q));
        char *p = q;
        char *e2;
        long long v;

        line_no++;
        if (eol != NULL)
            *eol = '\0';
        while (*p != '\0' && isspace((unsigned char)*p))
            p++;
        if (*p == '\0' || *p == '#') {
            q = (eol != NULL) ? eol + 1 : end;
            continue;
        }
        errno = 0;
        v = strtoll(p, &e2, 10);
        if (e2 == p || errno == ERANGE) {
            fprintf(stderr, "hotmigrate: refusing: line %" PRIu32 ": not an integer\n",
                    line_no);
            free(a);
            return -1;
        }
        while (*e2 != '\0' && isspace((unsigned char)*e2))
            e2++;
        if (*e2 != '\0') {
            fprintf(stderr, "hotmigrate: refusing: line %" PRIu32 ": trailing junk\n",
                    line_no);
            free(a);
            return -1;
        }
        if (want32 && (v < INT32_MIN || v > INT32_MAX)) {
            fprintf(stderr, "hotmigrate: refusing: line %" PRIu32 ": value %lld "
                    "outside int32 range for text32\n", line_no, v);
            free(a);
            return -1;
        }
        if (!want32 && v < 0) {
            fprintf(stderr, "hotmigrate: refusing: line %" PRIu32 ": pre-1970 seconds "
                    "are not representable in 8-byte untagged words (docs/03 R1; "
                    "use deep-past records via the library)\n", line_no);
            free(a);
            return -1;
        }
        if (n == cap) {
            cap *= 2;
            a = realloc(a, cap * sizeof *a);
            if (a == NULL) {
                fprintf(stderr, "hotmigrate: out of memory\n");
                exit(EXIT_SYSTEM);
            }
        }
        a[n++] = v;
        q = (eol != NULL) ? eol + 1 : end;
    }
#if SIZE_MAX > UINT32_MAX
    if (n > UINT32_MAX) {
        fprintf(stderr, "hotmigrate: refusing: entry count exceeds storage limit\n");
        free(a);
        return -1;
    }
#endif
    *vals = a;
    *n_out = (uint32_t)n;
    return 0;
}

static int resolve_legacy(int32_t legacy, int have_era, uint32_t era,
                          int64_t lower, int64_t upper, size_t idx,
                          hot_time_t *out)
{
    if (have_era) {
        *out = hot_from_32(legacy, era);
        return 0;
    }
    int rc = hot_from_32_bounded(legacy, lower, upper, out);

    if (rc == HOT_EAMBIGUOUS) {
        fprintf(stderr, "hotmigrate: refusing: entry %zu: era ambiguity within "
                "bounds [%" PRId64 ", %" PRId64 "] (docs/03 R4)\n", idx, lower, upper);
        return -1;
    }
    if (rc != 0) {
        fprintf(stderr, "hotmigrate: refusing: entry %zu: bounded conversion failed "
                "(%d)\n", idx, rc);
        return -1;
    }
    return 0;
}

static int cmd_migrate(const char *path, enum in_format fmt, int have_era,
                       uint32_t era, int64_t lower, int64_t upper, int be)
{
    char *bak = suffixed(path, ".hotbak");
    char *newp = suffixed(path, ".hot-new");
    size_t len;
    uint8_t *buf = read_file(path, &len, bak);
    hot_time_t *words;
    uint32_t n = 0;
    struct stat st;

    if (len >= 4 && memcmp(buf, "HOTS", 4) == 0) {
        uint32_t hn = 0;

        if (hot_storage_valid(buf, len, &hn) == 0) {
            printf("hotmigrate: %s: already HOT storage (v%u, width %u, %" PRIu32
                   " entries); nothing to do\n", path, buf[4], buf[7], hn);
            free(buf);
            free(bak);
            free(newp);
            return EXIT_OK;
        }
        fprintf(stderr, "hotmigrate: refusing: %s begins with the HOTS magic but is "
                "not valid HOT storage (possible corrupt HOT file - inspect "
                "manually; docs/09 M7)\n", path);
        free(buf);
        free(bak);
        free(newp);
        return EXIT_REFUSE;
    }

    if (fmt == FMT_BIN32 || fmt == FMT_U32) {
        if (len % 4 != 0) {
            fprintf(stderr, "hotmigrate: refusing: %s: size %zu is not a multiple "
                    "of 4\n", path, len);
            free(buf);
            free(bak);
            free(newp);
            return EXIT_REFUSE;
        }
        size_t cnt = len / 4;
#if SIZE_MAX > UINT32_MAX
        if (cnt > UINT32_MAX) {
            fprintf(stderr, "hotmigrate: refusing: entry count exceeds storage "
                    "limit\n");
            free(buf);
            free(bak);
            free(newp);
            return EXIT_REFUSE;
        }
#endif
        words = xmalloc((cnt != 0 ? cnt : 1) * sizeof *words);
        for (size_t i = 0; i < cnt; i++) {
            const uint8_t *p = buf + i * 4;
            uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8)
                       | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);

            if (fmt == FMT_U32) {
                words[i] = hot_from_u32(u, era);
            } else if (resolve_legacy((int32_t)u, have_era, era, lower, upper,
                                      i, &words[i]) != 0) {
                free(words);
                free(buf);
                free(bak);
                free(newp);
                return EXIT_REFUSE;
            }
        }
        n = (uint32_t)cnt;
    } else {
        int64_t *vals = NULL;
        uint32_t cnt = 0;

        if (parse_text_lines((char *)buf, len, fmt == FMT_TEXT32, &vals, &cnt) != 0) {
            free(buf);
            free(bak);
            free(newp);
            return EXIT_REFUSE;
        }
        words = xmalloc((cnt != 0 ? cnt : 1) * sizeof *words);
        for (uint32_t i = 0; i < cnt; i++) {
            if (fmt == FMT_TEXT) {
                words[i] = hot_from_64(vals[i]);
            } else if (resolve_legacy((int32_t)vals[i], have_era, era, lower,
                                      upper, i, &words[i]) != 0) {
                free(words);
                free(vals);
                free(buf);
                free(bak);
                free(newp);
                return EXIT_REFUSE;
            }
        }
        free(vals);
        n = cnt;
    }
    free(buf);

    size_t cap = HOT_STORE_HDR + (size_t)n * sizeof(hot_time_t);
    uint8_t *out = xmalloc(cap);
    size_t olen = 0;
    int rc = hot_store_v2_encode_words(out, cap, words, n, (uint8_t)(be ? 1 : 0),
                                       &olen);

    if (rc != 0) {
        fprintf(stderr, "hotmigrate: refusing: encode failed (%d)\n", rc);
        free(out);
        free(words);
        free(bak);
        free(newp);
        return EXIT_REFUSE;
    }

    size_t wcap = (n != 0) ? n : 1;
    hot_time_t *w2 = xmalloc(wcap * sizeof *w2);
    uint32_t n2 = 0;
    rc = hot_store_v2_decode_words(out, olen, w2, n, &n2);
    if (rc != 0 || n2 != n
        || memcmp(w2, words, (size_t)n * sizeof *words) != 0) {
        fprintf(stderr, "hotmigrate: refusing: self-verification failed "
                "(docs/09 M3); %s untouched\n", path);
        free(w2);
        free(out);
        free(words);
        free(bak);
        free(newp);
        return EXIT_REFUSE;
    }
    free(w2);

    uint32_t emin = UINT32_MAX, emax = 0;

    for (uint32_t i = 0; i < n; i++) {
        uint32_t e = hot_era_of(words[i]);

        if (e < emin)
            emin = e;
        if (e > emax)
            emax = e;
    }
    free(words);

    if (stat(bak, &st) == 0) {
        fprintf(stderr, "hotmigrate: refusing: backup %s already exists; refusing "
                "to overwrite it (docs/09 M5) - move it aside first\n", bak);
        free(out);
        free(bak);
        free(newp);
        return EXIT_REFUSE;
    }
    if (errno != ENOENT) {
        fprintf(stderr, "hotmigrate: cannot inspect %s: %s\n", bak, strerror(errno));
        free(out);
        free(bak);
        free(newp);
        return EXIT_SYSTEM;
    }

    FILE *f = fopen(newp, "wb");

    if (f == NULL) {
        fprintf(stderr, "hotmigrate: cannot write %s: %s\n", newp, strerror(errno));
        free(out);
        free(bak);
        free(newp);
        return EXIT_SYSTEM;
    }
    if (fwrite(out, 1, olen, f) != olen || fflush(f) != 0
        || fsync(fileno(f)) != 0 || fclose(f) != 0) {
        fprintf(stderr, "hotmigrate: writing %s failed: %s\n", newp, strerror(errno));
        unlink(newp);
        free(out);
        free(bak);
        free(newp);
        return EXIT_SYSTEM;
    }
    free(out);

    if (rename(path, bak) != 0) {
        fprintf(stderr, "hotmigrate: backup rename %s -> %s failed: %s; %s "
                "untouched\n", path, bak, strerror(errno), path);
        unlink(newp);
        free(bak);
        free(newp);
        return EXIT_SYSTEM;
    }
    if (rename(newp, path) != 0) {
        fprintf(stderr, "hotmigrate: commit rename %s -> %s failed: %s; recover "
                "with: hotmigrate --restore %s\n", newp, path, strerror(errno), path);
        free(bak);
        free(newp);
        return EXIT_SYSTEM;
    }

    if (n > 0)
        printf("hotmigrate: %s: %" PRIu32 " entries (eras %" PRIu32 "..%" PRIu32
               ") -> storage v2 words (%s), %zu bytes; backup: %s; round-trip "
               "verified\n",
               path, n, emin, emax, be ? "BE" : "LE", olen, bak);
    else
        printf("hotmigrate: %s: 0 entries -> storage v2 words (%s), %zu bytes; "
               "backup: %s; round-trip verified\n",
               path, be ? "BE" : "LE", olen, bak);
    free(bak);
    free(newp);
    return EXIT_OK;
}

static int cmd_restore(const char *path)
{
    char *bak = suffixed(path, ".hotbak");
    char *newp = suffixed(path, ".hot-new");
    struct stat st;

    if (stat(bak, &st) != 0) {
        fprintf(stderr, "hotmigrate: restore: no backup at %s\n", bak);
        free(bak);
        free(newp);
        return EXIT_SYSTEM;
    }
    if (stat(path, &st) == 0) {
        size_t len;
        uint8_t *buf = read_file(path, &len, NULL);
        uint32_t n = 0;

        if (hot_storage_valid(buf, len, &n) != 0) {
            fprintf(stderr, "hotmigrate: refusing: %s is not valid HOT storage; "
                    "will not overwrite it (docs/09 M6)\n", path);
            free(buf);
            free(bak);
            free(newp);
            return EXIT_REFUSE;
        }
        free(buf);
    } else if (errno != ENOENT) {
        fprintf(stderr, "hotmigrate: cannot inspect %s: %s\n", path, strerror(errno));
        free(bak);
        free(newp);
        return EXIT_SYSTEM;
    }
    if (rename(bak, path) != 0) {
        fprintf(stderr, "hotmigrate: restore rename %s -> %s failed: %s\n",
                bak, path, strerror(errno));
        free(bak);
        free(newp);
        return EXIT_SYSTEM;
    }
    printf("hotmigrate: restored %s from %s\n", path, bak);
    if (stat(newp, &st) == 0)
        printf("hotmigrate: note: leftover %s kept for inspection\n", newp);
    free(bak);
    free(newp);
    return EXIT_OK;
}

static int cmd_verify(const char *path)
{
    size_t len;
    uint8_t *buf = read_file(path, &len, NULL);
    uint32_t n = 0;

    if (hot_storage_valid(buf, len, &n) != 0) {
        fprintf(stderr, "hotmigrate: refusing: %s is not valid HOT storage\n", path);
        free(buf);
        return EXIT_REFUSE;
    }
    const char *order = (buf[4] == HOT_STORE_VER_V2
                         && (buf[5] & HOT_STORE_F_BE) != 0) ? "big" : "little";
    printf("hotmigrate: %s: HOT storage v%u, width %u, flags %#04x, %" PRIu32
           " entries, %s-endian records\n",
           path, buf[4], buf[7], buf[5], n, order);
    free(buf);
    return EXIT_OK;
}

int main(int argc, char **argv)
{
    const char *path = NULL, *fmtname = NULL;
    int have_era = 0, have_lower = 0, have_upper = 0, be = 0;
    int do_restore = 0, do_verify = 0;
    uint32_t era = 0;
    int64_t lower = 0, upper = 0;
    enum in_format fmt;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "--in-format") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "hotmigrate: --in-format needs a value\n");
                usage(stderr);
                return EXIT_USAGE;
            }
            fmtname = argv[i];
        } else if (strcmp(arg, "--era") == 0) {
            if (++i >= argc || opt_era(argv[i], &era) != 0) {
                fprintf(stderr, "hotmigrate: --era needs an integer in [0, %u]\n",
                        HOT_ERA_MAX);
                usage(stderr);
                return EXIT_USAGE;
            }
            have_era = 1;
        } else if (strcmp(arg, "--lower") == 0) {
            if (++i >= argc || opt_i64(argv[i], &lower) != 0) {
                fprintf(stderr, "hotmigrate: --lower needs an integer\n");
                usage(stderr);
                return EXIT_USAGE;
            }
            have_lower = 1;
        } else if (strcmp(arg, "--upper") == 0) {
            if (++i >= argc || opt_i64(argv[i], &upper) != 0) {
                fprintf(stderr, "hotmigrate: --upper needs an integer\n");
                usage(stderr);
                return EXIT_USAGE;
            }
            have_upper = 1;
        } else if (strcmp(arg, "--be") == 0) {
            be = 1;
        } else if (strcmp(arg, "--restore") == 0) {
            do_restore = 1;
        } else if (strcmp(arg, "--verify-only") == 0) {
            do_verify = 1;
        } else if (arg[0] == '-' && arg[1] == '-') {
            fprintf(stderr, "hotmigrate: unknown option %s\n", arg);
            usage(stderr);
            return EXIT_USAGE;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "hotmigrate: unknown option %s\n", arg);
            usage(stderr);
            return EXIT_USAGE;
        } else if (path == NULL) {
            path = arg;
        } else {
            fprintf(stderr, "hotmigrate: exactly one PATH\n");
            usage(stderr);
            return EXIT_USAGE;
        }
    }

    if (do_restore || do_verify) {
        if (do_restore && do_verify) {
            fprintf(stderr, "hotmigrate: --restore and --verify-only are "
                    "exclusive\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        if (fmtname != NULL || have_era || have_lower || have_upper || be) {
            fprintf(stderr, "hotmigrate: --restore/--verify-only take no other "
                    "options\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        if (path == NULL) {
            usage(stderr);
            return EXIT_USAGE;
        }
        return do_restore ? cmd_restore(path) : cmd_verify(path);
    }

    if (fmtname == NULL || path == NULL) {
        usage(stderr);
        return EXIT_USAGE;
    }
    if (strcmp(fmtname, "bin32") == 0) {
        fmt = FMT_BIN32;
    } else if (strcmp(fmtname, "u32") == 0) {
        fmt = FMT_U32;
    } else if (strcmp(fmtname, "text") == 0) {
        fmt = FMT_TEXT;
    } else if (strcmp(fmtname, "text32") == 0) {
        fmt = FMT_TEXT32;
    } else {
        fprintf(stderr, "hotmigrate: unknown --in-format %s\n", fmtname);
        usage(stderr);
        return EXIT_USAGE;
    }

    switch (fmt) {
    case FMT_BIN32:
    case FMT_TEXT32:
        if (have_era && (have_lower || have_upper)) {
            fprintf(stderr, "hotmigrate: give either --era or --lower/--upper, not "
                    "both\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        if (!have_era && !have_lower && !have_upper) {
            fprintf(stderr, "hotmigrate: %s needs --era or --lower/--upper "
                    "(docs/03 R4: no era inference)\n", fmtname);
            usage(stderr);
            return EXIT_USAGE;
        }
        if (have_lower != have_upper) {
            fprintf(stderr, "hotmigrate: --lower and --upper go together\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        if (have_lower && lower > upper) {
            fprintf(stderr, "hotmigrate: --lower %" PRId64 " exceeds --upper %"
                    PRId64 "\n", lower, upper);
            usage(stderr);
            return EXIT_USAGE;
        }
        break;
    case FMT_U32:
        if (!have_era || have_lower || have_upper) {
            fprintf(stderr, "hotmigrate: u32 needs --era and refuses "
                    "--lower/--upper\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        break;
    case FMT_TEXT:
        if (have_era || have_lower || have_upper) {
            fprintf(stderr, "hotmigrate: text takes no era options (values are "
                    "true seconds)\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        break;
    }

    return cmd_migrate(path, fmt, have_era, era, lower, upper, be);
}
