/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define EXIT_OK     0
#define EXIT_USAGE  1
#define EXIT_STRICT 2
#define EXIT_SYSTEM 3

#define ELF_MAGIC0 0x7f
#define ELF_MAGIC1 'E'
#define ELF_MAGIC2 'L'
#define ELF_MAGIC3 'F'

#define ELFCLASS32 1
#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define ELFDATA2MSB 2

#define ET_NONE_ 0
#define ET_REL   1
#define ET_EXEC  2
#define ET_DYN   3
#define ET_CORE  4

#define PT_LOAD    1
#define PT_DYNAMIC 2
#define PT_INTERP  3

#define DT_NULL    0
#define DT_NEEDED  1
#define DT_STRTAB  5
#define DT_STRSZ   10

#define SHT_SYMTAB  2
#define SHT_STRTAB  3
#define SHT_DYNSYM 11
#define SHN_UNDEF   0

struct counts {
    unsigned long files;
    unsigned long artifacts;
    unsigned long ok;
    unsigned long rebuild;
    unsigned long unknown;
    unsigned long verify;
    unsigned long other;
};

static void usage(FILE *out)
{
    fputs("usage: hotmanifest [--strict] PATH [PATH...]\n", out);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n != 0 ? n : 1);

    if (p == NULL) {
        fprintf(stderr, "hotmanifest: out of memory\n");
        exit(EXIT_SYSTEM);
    }
    return p;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);

    memcpy(p, s, n);
    return p;
}

static char *path_join(const char *dir, const char *name)
{
    size_t a = strlen(dir), b = strlen(name);
    char *s = xmalloc(a + b + 2);

    memcpy(s, dir, a);
    s[a] = '/';
    memcpy(s + a + 1, name, b + 1);
    return s;
}

struct pathlist {
    char **v;
    size_t n;
    size_t cap;
};

static void pathlist_push(struct pathlist *pl, char *path)
{
    if (pl->n == pl->cap) {
        size_t cap = pl->cap != 0 ? pl->cap * 2 : 64;
        char **v = realloc(pl->v, cap * sizeof *v);

        if (v == NULL) {
            fprintf(stderr, "hotmanifest: out of memory\n");
            exit(EXIT_SYSTEM);
        }
        pl->v = v;
        pl->cap = cap;
    }
    pl->v[pl->n++] = path;
}

static int cmp_paths(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void walk_dir(const char *dir, struct pathlist *out)
{
    DIR *d = opendir(dir);

    if (d == NULL) {
        fprintf(stderr, "hotmanifest: cannot open directory %s: %s\n", dir,
                strerror(errno));
        exit(EXIT_SYSTEM);
    }
    struct dirent *de;

    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        char *full = path_join(dir, de->d_name);
        struct stat lst;

        if (lstat(full, &lst) != 0) {
            fprintf(stderr, "hotmanifest: cannot stat %s: %s\n", full,
                    strerror(errno));
            exit(EXIT_SYSTEM);
        }
        if (S_ISDIR(lst.st_mode)) {
            walk_dir(full, out);
            free(full);
        } else {
            pathlist_push(out, full);
        }
    }
    closedir(d);
}

struct elfview {
    const uint8_t *buf;
    size_t len;
    int is64;                /* EI_CLASS */
    int be;                  /* EI_DATA */
    uint16_t e_type;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
};

static uint64_t elf_rd(const struct elfview *v, uint64_t off, unsigned n)
{
    uint64_t r = 0;

    if (v->be) {
        for (unsigned i = 0; i < n; i++)
            r = (r << 8) | v->buf[off + i];
    } else {
        for (unsigned i = n; i-- > 0; )
            r = (r << 8) | v->buf[off + i];
    }
    return r;
}

/* Header parse: ident validity, both widths, both endiannesses. Fails
 * (returns -1) on anything the views below cannot trust: short file,
 * invalid EI_CLASS/EI_DATA, truncated e_ehsize. */
static int elf_parse(struct elfview *v, const uint8_t *buf, size_t len)
{
    if (len < 6)
        return -1;
    if (buf[4] != ELFCLASS32 && buf[4] != ELFCLASS64)
        return -1;
    if (buf[5] != ELFDATA2LSB && buf[5] != ELFDATA2MSB)
        return -1;
    v->buf = buf;
    v->len = len;
    v->is64 = (buf[4] == ELFCLASS64);
    v->be = (buf[5] == ELFDATA2MSB);
    if (len < (v->is64 ? 64u : 52u))
        return -1;
    v->e_type = (uint16_t)elf_rd(v, 16, 2);
    if (v->is64) {
        v->e_phoff = elf_rd(v, 32, 8);
        v->e_shoff = elf_rd(v, 40, 8);
        v->e_phentsize = (uint16_t)elf_rd(v, 54, 2);
        v->e_phnum = (uint16_t)elf_rd(v, 56, 2);
        v->e_shentsize = (uint16_t)elf_rd(v, 58, 2);
        v->e_shnum = (uint16_t)elf_rd(v, 60, 2);
    } else {
        v->e_phoff = elf_rd(v, 28, 4);
        v->e_shoff = elf_rd(v, 32, 4);
        v->e_phentsize = (uint16_t)elf_rd(v, 42, 2);
        v->e_phnum = (uint16_t)elf_rd(v, 44, 2);
        v->e_shentsize = (uint16_t)elf_rd(v, 46, 2);
        v->e_shnum = (uint16_t)elf_rd(v, 48, 2);
    }
    return 0;
}

static int range_ok(const struct elfview *v, uint64_t off, uint64_t sz)
{
    return off <= v->len && sz <= v->len - off;
}

static char *dup_cstr_range(const struct elfview *v, uint64_t off, uint64_t maxsz)
{
    if (off > v->len || maxsz == 0)
        return NULL;
    uint64_t avail = v->len - off;

    if (maxsz < avail)
        avail = maxsz;
    const uint8_t *p = v->buf + off;
    const uint8_t *nul = memchr(p, 0, (size_t)avail);

    if (nul == NULL)
        return NULL;
    size_t n = (size_t)(nul - p);
    char *s = xmalloc(n + 1);

    memcpy(s, p, n + 1);
    return s;
}

static int phdr_table_ok(const struct elfview *v)
{
    unsigned minent = v->is64 ? 56u : 32u;

    if (v->e_phentsize < minent)
        return 0;
    if (v->e_phnum == 0)
        return 1;
    uint64_t span = (uint64_t)v->e_phnum * v->e_phentsize;

    return v->e_phoff <= v->len && span <= v->len - v->e_phoff;
}

/* vaddr -> file offset via the PT_LOAD map (bytes-only; no loading) */
static int vaddr_to_off(const struct elfview *v, uint64_t a, uint64_t *out)
{
    for (uint16_t i = 0; i < v->e_phnum; i++) {
        uint64_t off = v->e_phoff + (uint64_t)i * v->e_phentsize;

        if (elf_rd(v, off, 4) != PT_LOAD)
            continue;
        uint64_t vaddr = v->is64 ? elf_rd(v, off + 16, 8) : elf_rd(v, off + 8, 4);
        uint64_t filesz = v->is64 ? elf_rd(v, off + 32, 8) : elf_rd(v, off + 16, 4);

        if (a >= vaddr && a - vaddr < filesz) {
            uint64_t poff = v->is64 ? elf_rd(v, off + 8, 8) : elf_rd(v, off + 4, 4);

            *out = poff + (a - vaddr);
            return 0;
        }
    }
    return -1;
}

struct dyninfo {
    char *interp;            /* PT_INTERP string, NULL if absent */
    char **needed;           /* DT_NEEDED names */
    size_t nneeded;
};

static void dyninfo_free(struct dyninfo *di)
{
    free(di->interp);
    for (size_t i = 0; i < di->nneeded; i++)
        free(di->needed[i]);
    free(di->needed);
}

static int probe_dyn(const struct elfview *v, struct dyninfo *di)
{
    di->interp = NULL;
    di->needed = NULL;
    di->nneeded = 0;
    if (!phdr_table_ok(v))
        return -1;

    uint64_t interp_off = 0, interp_sz = 0;
    uint64_t dyn_off = 0, dyn_sz = 0;
    int has_interp = 0, has_dyn = 0;

    for (uint16_t i = 0; i < v->e_phnum; i++) {
        uint64_t off = v->e_phoff + (uint64_t)i * v->e_phentsize;
        uint64_t type = elf_rd(v, off, 4);

        if (type == PT_INTERP && !has_interp) {
            has_interp = 1;
            interp_off = v->is64 ? elf_rd(v, off + 8, 8) : elf_rd(v, off + 4, 4);
            interp_sz = v->is64 ? elf_rd(v, off + 32, 8) : elf_rd(v, off + 16, 4);
        } else if (type == PT_DYNAMIC && !has_dyn) {
            has_dyn = 1;
            dyn_off = v->is64 ? elf_rd(v, off + 8, 8) : elf_rd(v, off + 4, 4);
            dyn_sz = v->is64 ? elf_rd(v, off + 32, 8) : elf_rd(v, off + 16, 4);
        }
    }
    if (has_interp) {
        if (!range_ok(v, interp_off, interp_sz))
            return -1;
        di->interp = dup_cstr_range(v, interp_off, interp_sz);
        if (di->interp == NULL)
            return -1;
    }
    if (!has_dyn || dyn_sz == 0)
        return 0;

    unsigned entsz = v->is64 ? 16u : 8u;
    size_t nent = (size_t)(dyn_sz / entsz);

    if (nent == 0 || !range_ok(v, dyn_off, dyn_sz))
        return 0;

    uint64_t strtab_va = 0, strsz = 0;
    int have_strtab = 0;

    for (size_t i = 0; i < nent; i++) {
        uint64_t o = dyn_off + (uint64_t)i * entsz;
        uint64_t tag = v->is64 ? elf_rd(v, o, 8) : elf_rd(v, o, 4);

        if (tag == DT_NULL)
            break;
        if (tag == DT_STRTAB) {
            strtab_va = v->is64 ? elf_rd(v, o + 8, 8) : elf_rd(v, o + 4, 4);
            have_strtab = 1;
        } else if (tag == DT_STRSZ) {
            strsz = v->is64 ? elf_rd(v, o + 8, 8) : elf_rd(v, o + 4, 4);
        }
    }

    size_t cap = 8;

    di->needed = xmalloc(cap * sizeof *di->needed);
    for (size_t i = 0; i < nent; i++) {
        uint64_t o = dyn_off + (uint64_t)i * entsz;
        uint64_t tag = v->is64 ? elf_rd(v, o, 8) : elf_rd(v, o, 4);

        if (tag == DT_NULL)
            break;
        if (tag != DT_NEEDED)
            continue;
        uint64_t soff = v->is64 ? elf_rd(v, o + 8, 8) : elf_rd(v, o + 4, 4);

        if (!have_strtab || soff >= strsz || soff > v->len)
            return -1;
        uint64_t strtab_off;

        if (vaddr_to_off(v, strtab_va, &strtab_off) != 0)
            return -1;
        char *name = dup_cstr_range(v, strtab_off + soff, strsz - soff);

        if (name == NULL)
            return -1;
        if (di->nneeded == cap) {
            cap *= 2;
            char **nv = realloc(di->needed, cap * sizeof *nv);

            if (nv == NULL) {
                fprintf(stderr, "hotmanifest: out of memory\n");
                exit(EXIT_SYSTEM);
            }
            di->needed = nv;
        }
        di->needed[di->nneeded++] = name;
    }
    return 0;
}

/* N7's markers, exactly: DT_NEEDED libc.so or an ld-musl-* interpreter
 * -> musl; DT_NEEDED libc.so.6 -> glibc; self-contained -> "-"; else
 * unknown (NULL). */
static const char *libc_family(const struct dyninfo *di)
{
    if (di->interp != NULL && strstr(di->interp, "ld-musl-") != NULL)
        return "musl";
    for (size_t i = 0; i < di->nneeded; i++) {
        if (strcmp(di->needed[i], "libc.so") == 0)
            return "musl";
        if (strcmp(di->needed[i], "libc.so.6") == 0)
            return "glibc";
    }
    if (di->interp == NULL && di->nneeded == 0)
        return "-";
    return NULL;
}

/* docs/11 indicator tables: the normative minimum for glibc >= 2.34,
 * verified pair-for-pair on glibc 2.44 i686. stime is excluded (not
 * redirected even under _TIME_BITS=64); timelocal folds into
 * __mktime64. Matching is on bare dynstr names. */
static const struct time_indicator {
    const char *legacy;
    const char *redirect;
} TIME_INDICATORS[] = {
    { "time",                    "__time64" },
    { "ctime",                   "__ctime64" },
    { "ctime_r",                 "__ctime64_r" },
    { "gmtime",                  "__gmtime64" },
    { "gmtime_r",                "__gmtime64_r" },
    { "localtime",               "__localtime64" },
    { "localtime_r",             "__localtime64_r" },
    { "mktime",                  "__mktime64" },
    { "timelocal",               "__mktime64" },
    { "gettimeofday",            "__gettimeofday64" },
    { "settimeofday",            "__settimeofday64" },
    { "clock_gettime",           "__clock_gettime64" },
    { "clock_getres",            "__clock_getres64" },
    { "clock_settime",           "__clock_settime64" },
    { "clock_nanosleep",         "__clock_nanosleep_time64" },
    { "nanosleep",               "__nanosleep64" },
    { "utime",                   "__utime64" },
    { "utimes",                  "__utimes64" },
    { "futimes",                 "__futimes64" },
    { "futimesat",               "__futimesat64" },
    { "lutimes",                 "__lutimes64" },
    { "timer_settime",           "__timer_settime64" },
    { "timer_gettime",           "__timer_gettime64" },
    { "select",                  "__select64" },
    { "stat",                    "__stat64_time64" },
    { "fstat",                   "__fstat64_time64" },
    { "lstat",                   "__lstat64_time64" },
    { "fstatat",                 "__fstatat64_time64" },
    { "timespec_get",            "__timespec_get64" },
    { "sem_timedwait",           "__sem_timedwait64" },
    { "pthread_mutex_timedlock", "__pthread_mutex_timedlock64" },
    { "pthread_cond_timedwait",  "__pthread_cond_timedwait64" },
    { "pthread_timedjoin_np",    "__pthread_timedjoin_np64" },
    { "timerfd_settime",         "__timerfd_settime64" },
    { "timerfd_gettime",         "__timerfd_gettime64" },
};

struct symstats {
    unsigned long entries;   /* named symbols examined */
    unsigned long legacy;
    unsigned long redirect;
};

static int indicator_match(const char *name)
{
    for (size_t i = 0; i < sizeof TIME_INDICATORS / sizeof TIME_INDICATORS[0];
         i++) {
        if (strcmp(name, TIME_INDICATORS[i].legacy) == 0)
            return 1;
        if (strcmp(name, TIME_INDICATORS[i].redirect) == 0)
            return 2;
    }
    return 0;
}

/* Walk the section table and scan the first `want_type` symbol table
 * (SHT_DYNSYM for imports, SHT_SYMTAB for N4's interior view), names
 * taken from its sh_link strtab. undef_only: count only SHN_UNDEF
 * entries (the import surface); otherwise every named symbol. Returns
 * -1 malformed (N1: the bytes cannot be examined), 0 no section of
 * the type (stripped, or no section table at all — not an error: N2's
 * zero-import rule and N4's blanket UNKNOWN govern), 1 found and
 * scanned. */
static int symtab_stats(const struct elfview *v, uint32_t want_type,
                        int undef_only, struct symstats *out)
{
    out->entries = 0;
    out->legacy = 0;
    out->redirect = 0;

    unsigned minent = v->is64 ? 64u : 40u;

    if (v->e_shentsize < minent)
        return (v->e_shoff == 0) ? 0 : -1;
    uint64_t nsec = v->e_shnum;

    if (nsec == 0) {
        if (v->e_shoff == 0)
            return 0;
        if (!range_ok(v, v->e_shoff, v->e_shentsize))
            return -1;
        /* extended numbering: the count lives in shdr[0].sh_size */
        nsec = v->is64 ? elf_rd(v, v->e_shoff + 32, 8)
                       : elf_rd(v, v->e_shoff + 20, 4);
    }
    if (nsec == 0)
        return 0;
    uint64_t span = nsec * (uint64_t)v->e_shentsize;

    if (v->e_shoff > v->len || span > v->len - v->e_shoff)
        return -1;

    for (uint64_t i = 0; i < nsec; i++) {
        uint64_t base = v->e_shoff + i * (uint64_t)v->e_shentsize;

        if ((uint32_t)elf_rd(v, base + 4, 4) != want_type)
            continue;
        uint64_t off = v->is64 ? elf_rd(v, base + 24, 8)
                               : elf_rd(v, base + 16, 4);
        uint64_t size = v->is64 ? elf_rd(v, base + 32, 8)
                                : elf_rd(v, base + 20, 4);
        uint64_t link = v->is64 ? elf_rd(v, base + 40, 4)
                                : elf_rd(v, base + 24, 4);
        uint64_t entsz = v->is64 ? elf_rd(v, base + 56, 8)
                                 : elf_rd(v, base + 36, 4);
        unsigned natural = v->is64 ? 24u : 16u;

        if (entsz < natural || link >= nsec)
            return -1;
        if (!range_ok(v, off, size))
            return -1;
        uint64_t sbase = v->e_shoff + link * (uint64_t)v->e_shentsize;
        uint64_t soff = v->is64 ? elf_rd(v, sbase + 24, 8)
                                : elf_rd(v, sbase + 16, 4);
        uint64_t ssz = v->is64 ? elf_rd(v, sbase + 32, 8)
                               : elf_rd(v, sbase + 20, 4);

        if (!range_ok(v, soff, ssz))
            return -1;
        uint64_t count = size / entsz;

        for (uint64_t j = 0; j < count; j++) {
            uint64_t so = off + j * entsz;
            uint64_t st_name = elf_rd(v, so, 4);
            uint64_t st_shndx = v->is64 ? elf_rd(v, so + 6, 2)
                                        : elf_rd(v, so + 14, 2);

            if (undef_only && st_shndx != SHN_UNDEF)
                continue;
            if (st_name == 0)
                continue;
            if (st_name >= ssz)
                return -1;
            uint64_t np = soff + st_name;

            if (np > v->len
                || memchr(v->buf + np, 0, (size_t)(soff + ssz - np)) == NULL)
                return -1;
            const char *nm = (const char *)(v->buf + np);
            int m = indicator_match(nm);

            out->entries++;
            if (m == 1)
                out->legacy++;
            else if (m == 2)
                out->redirect++;
        }
        return 1;
    }
    return 0;
}

static uint8_t *read_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");

    if (f == NULL) {
        fprintf(stderr, "hotmanifest: cannot open %s: %s\n", path,
                strerror(errno));
        exit(EXIT_SYSTEM);
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fprintf(stderr, "hotmanifest: %s: seek failed: %s\n", path,
                strerror(errno));
        exit(EXIT_SYSTEM);
    }
    long sz = ftell(f);

    if (sz < 0) {
        fprintf(stderr, "hotmanifest: %s: size unknown: %s\n", path,
                strerror(errno));
        exit(EXIT_SYSTEM);
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fprintf(stderr, "hotmanifest: %s: rewind failed: %s\n", path,
                strerror(errno));
        exit(EXIT_SYSTEM);
    }
    uint8_t *buf = xmalloc((size_t)sz + 1);

    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "hotmanifest: %s: short read\n", path);
        exit(EXIT_SYSTEM);
    }
    fclose(f);
    buf[(size_t)sz] = 0;
    *len_out = (size_t)sz;
    return buf;
}

/* N6's interpreter probe must not be fatal: an unreadable interpreter
 * is a per-artifact UNKNOWN, never a walk-aborting system error */
static uint8_t *try_read_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");

    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);

    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = malloc((size_t)sz + 1);

    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    buf[(size_t)sz] = 0;
    *len_out = (size_t)sz;
    return buf;
}

/* execvp semantics for the single env/PATH indirection (N6): the
 * first PATH component holding a regular executable file wins. Empty
 * components (the CWD) are skipped - never guess a CWD. */
static char *path_lookup(const char *name)
{
    const char *pv = getenv("PATH");

    if (pv == NULL)
        return NULL;
    char *path = xstrdup(pv);
    char *p = path;

    for (;;) {
        char *colon = strchr(p, ':');
        size_t cl = (colon != NULL) ? (size_t)(colon - p) : strlen(p);

        if (cl != 0) {
            size_t nl = strlen(name);
            char *cand = xmalloc(cl + nl + 2);
            struct stat st;

            memcpy(cand, p, cl);
            cand[cl] = '/';
            memcpy(cand + cl + 1, name, nl + 1);
            if (stat(cand, &st) == 0 && S_ISREG(st.st_mode)
                && access(cand, X_OK) == 0) {
                free(path);
                return cand;
            }
            free(cand);
        }
        if (colon == NULL)
            break;
        p = colon + 1;
    }
    free(path);
    return NULL;
}

/* `env NAME` recognition (N6): the trampoline is any interpreter whose
 * basename is env; every other interpreter is probed directly */
static int interp_is_env(const char *interp)
{
    const char *b = strrchr(interp, '/');

    return strcmp(b != NULL ? b + 1 : interp, "env") == 0;
}

static int shebang_ws(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

/* Per-artifact fields (the docs/11 line grammar). action points at a
 * literal, or into via_action for scripts (N6). */
struct fields {
    const char *width;
    const char *kind;
    const char *libc;
    const char *timeabi;
    const char *klass;
    const char *action;
    char via_action[4112];
};

/* N6's failure mode: the interpreter cannot be resolved - missing,
 * relative (execve needs absolute; never guess a CWD), env NAME not
 * on PATH, or not an ELF the probe can classify */
static void fields_unresolvable(struct fields *f)
{
    f->width = "?";
    f->kind = "script";
    f->libc = "-";
    f->timeabi = "?";
    f->klass = "UNKNOWN";
    f->action = "unresolvable interpreter (N6)";
}

/* The ELF classifications (N1-N5, N7) on a buffer whose first four
 * bytes carry ELF magic (the caller checks). */
static void classify_elf_buf(const uint8_t *buf, size_t len, struct fields *f)
{
    const char *width = "?";
    struct elfview ev;

    if (len >= 6 && (buf[4] == ELFCLASS32 || buf[4] == ELFCLASS64))
        width = (buf[4] == ELFCLASS64) ? "elf64" : "elf32";
    f->width = width;
    if (elf_parse(&ev, buf, len) != 0
        || (ev.e_type != ET_REL && ev.e_type != ET_EXEC
            && ev.e_type != ET_DYN && ev.e_type != ET_CORE)) {
        f->kind = "unknown";
        f->libc = "-";
        f->timeabi = "?";
        f->klass = "UNKNOWN";
        f->action = "unparseable ELF (N1)";
        return;
    }
    if (ev.e_type == ET_REL || ev.e_type == ET_CORE) {
        f->kind = (ev.e_type == ET_REL) ? "rel" : "core";
        f->libc = "-";
        f->timeabi = "none";
        f->klass = "OTHER";
        f->action = "not a userspace runtime artifact";
        return;
    }
    struct dyninfo di;

    if (probe_dyn(&ev, &di) != 0) {
        f->kind = "unknown";
        f->libc = "-";
        f->timeabi = "?";
        f->klass = "UNKNOWN";
        f->action = "unparseable ELF (N1)";
        return;
    }
    const char *kind = (di.interp != NULL) ? "dyn"
        : (di.nneeded != 0) ? "shared" : "static";
    const char *fam = libc_family(&di);

    f->kind = kind;
    f->libc = (fam != NULL) ? fam : "?";
    if (ev.is64) {
        f->timeabi = "native";
        f->klass = "OK";
        f->action = "native 64-bit time_t";
    } else if (strcmp(kind, "static") == 0) {
        /* N4: self-contained 32-bit is unexaminable. Sole escape: an
         * unstripped .symtab with zero symbols from either indicator
         * column (libc-free artifacts; verified unreachable for glibc
         * statics — startup machinery references time symbols even
         * when the application does not). */
        struct symstats ss;
        int rc = symtab_stats(&ev, SHT_SYMTAB, 0, &ss);

        if (rc < 0) {
            f->timeabi = "?";
            f->klass = "UNKNOWN";
            f->action = "unparseable ELF (N1)";
        } else if (rc == 1 && ss.legacy == 0 && ss.redirect == 0) {
            f->timeabi = "none";
            f->klass = "OK";
            f->action = "no time ABI on the artifact surface";
        } else {
            f->timeabi = "?";
            f->klass = "UNKNOWN";
            f->action = "rebuild from source (A4); no runtime remediation";
        }
    } else if (fam != NULL && strcmp(fam, "musl") == 0) {
        f->timeabi = "?";
        f->klass = "VERIFY";
        f->action = "verify runtime musl >= 1.2 (N7)";
    } else if (fam == NULL) {
        f->timeabi = "?";
        f->klass = "UNKNOWN";
        f->action = "unknown libc family (N2)";
    } else {
        struct symstats ss;
        int rc = symtab_stats(&ev, SHT_DYNSYM, 1, &ss);

        if (rc < 0) {
            f->timeabi = "?";
            f->klass = "UNKNOWN";
            f->action = "unparseable ELF (N1)";
        } else if (ss.entries == 0) {
            f->timeabi = "?";
            f->klass = "UNKNOWN";
            f->action = "no imports visible - packed or abnormal (N2)";
        } else if (ss.legacy != 0) {
            f->timeabi = "legacy";
            f->klass = "REBUILD";
            f->action = "rebuild with _TIME_BITS=64 (C1)";
        } else if (ss.redirect != 0) {
            f->timeabi = "time64";
            f->klass = "OK";
            f->action = "rebuilt (C1)";
        } else {
            f->timeabi = "none";
            f->klass = "OK";
            f->action = "no time ABI on the artifact surface";
        }
    }
    dyninfo_free(&di);
}

/* N6: a file beginning #! is classified by its interpreter (C2's
 * inventory). One shebang hop plus at most one env/PATH indirection -
 * the exact model the doc licenses; deeper chains (wrapper shims) are
 * UNKNOWN, never guessed. Returns 0 only when the file is not a
 * script at all. */
static int classify_script(const uint8_t *buf, size_t len, struct fields *f)
{
    if (len < 2 || buf[0] != '#' || buf[1] != '!')
        return 0;

    size_t eol = 2;

    while (eol < len && buf[eol] != '\n')
        eol++;

    /* interpreter: after #! (leading blanks skipped, as Linux's
     * binfmt_script does) up to whitespace, used verbatim */
    size_t i = 2;

    while (i < eol && shebang_ws(buf[i]))
        i++;
    size_t s1 = i;

    while (i < eol && !shebang_ws(buf[i]))
        i++;
    size_t n1 = i - s1;
    char interp[4096];

    if (n1 == 0 || n1 >= sizeof interp) {
        fields_unresolvable(f);
        return 1;
    }
    memcpy(interp, buf + s1, n1);
    interp[n1] = '\0';
    if (interp[0] != '/') {
        fields_unresolvable(f);
        return 1;
    }

    char name[4096];
    const char *eff = interp;
    char *heap_eff = NULL;

    if (interp_is_env(interp)) {
        while (i < eol && shebang_ws(buf[i]))
            i++;
        size_t s2 = i;

        while (i < eol && !shebang_ws(buf[i]))
            i++;
        size_t n2 = i - s2;

        if (n2 == 0 || n2 >= sizeof name) {
            fields_unresolvable(f);
            return 1;
        }
        memcpy(name, buf + s2, n2);
        name[n2] = '\0';
        if (name[0] == '/') {
            eff = name;
        } else if (strchr(name, '/') != NULL) {
            /* a slashed relative NAME is a CWD guess - refused */
            fields_unresolvable(f);
            return 1;
        }
        heap_eff = path_lookup(name);
        if (heap_eff == NULL) {
            fields_unresolvable(f);
            return 1;
        }
        eff = heap_eff;
    }

    /* probe the interpreter whether or not it lies inside the walked
     * tree; the probe emits no line of its own */
    size_t ilen;
    uint8_t *ib = try_read_file(eff, &ilen);

    if (ib == NULL) {
        fields_unresolvable(f);
        free(heap_eff);
        return 1;
    }
    if (ilen >= 4 && ib[0] == ELF_MAGIC0 && ib[1] == ELF_MAGIC1
        && ib[2] == ELF_MAGIC2 && ib[3] == ELF_MAGIC3) {
        struct fields sub;

        classify_elf_buf(ib, ilen, &sub);
        f->width = sub.width;
        f->kind = "script";
        f->libc = sub.libc;
        f->timeabi = sub.timeabi;
        f->klass = sub.klass;
        snprintf(f->via_action, sizeof f->via_action, "via %s (C2)", eff);
        f->action = f->via_action;
    } else {
        /* interpreter is itself a script (shim) or not an ELF: the
         * chain re-execs beyond one hop + one indirection */
        fields_unresolvable(f);
    }
    free(ib);
    free(heap_eff);
    return 1;
}

static void emit_line(const char *path, const char *width, const char *kind,
                      const char *libc, const char *timeabi, const char *klass,
                      const char *action)
{
    printf("%s %s %s %s %s %s %s\n", path, width, kind, libc, timeabi, klass,
           action);
}

static void count_class(struct counts *c, const char *klass)
{
    if (strcmp(klass, "OK") == 0)
        c->ok++;
    else if (strcmp(klass, "REBUILD") == 0)
        c->rebuild++;
    else if (strcmp(klass, "UNKNOWN") == 0)
        c->unknown++;
    else if (strcmp(klass, "VERIFY") == 0)
        c->verify++;
    else
        c->other++;
    c->artifacts++;
}

static void classify_and_list(const char *path, struct counts *c)
{
    size_t len;
    uint8_t *buf = read_file(path, &len);
    struct fields f;

    if (len >= 4 && buf[0] == ELF_MAGIC0 && buf[1] == ELF_MAGIC1
        && buf[2] == ELF_MAGIC2 && buf[3] == ELF_MAGIC3) {
        classify_elf_buf(buf, len, &f);
    } else if (!classify_script(buf, len, &f)) {
        free(buf);
        return;
    }
    emit_line(path, f.width, f.kind, f.libc, f.timeabi, f.klass, f.action);
    count_class(c, f.klass);
    free(buf);
}

static void scan_path(const char *path, struct counts *c)
{
    struct stat lst;

    if (lstat(path, &lst) != 0) {
        fprintf(stderr, "hotmanifest: cannot stat %s: %s\n", path,
                strerror(errno));
        exit(EXIT_SYSTEM);
    }
    if (S_ISLNK(lst.st_mode)) {
        struct stat st;

        c->files++;
        if (stat(path, &st) != 0) {
            if (errno == ENOENT)
                return;
            if (errno == ELOOP) {
                fprintf(stderr, "hotmanifest: symlink cycle at %s\n", path);
                exit(EXIT_SYSTEM);
            }
            fprintf(stderr, "hotmanifest: cannot resolve %s: %s\n", path,
                    strerror(errno));
            exit(EXIT_SYSTEM);
        }
        if (!S_ISREG(st.st_mode))
            return;
        classify_and_list(path, c);
    } else if (S_ISREG(lst.st_mode)) {
        c->files++;
        classify_and_list(path, c);
    }
}

static void run_path(const char *operand, struct counts *c)
{
    struct stat st;

    if (stat(operand, &st) != 0) {
        fprintf(stderr, "hotmanifest: cannot stat %s: %s\n", operand,
                strerror(errno));
        exit(EXIT_SYSTEM);
    }
    if (S_ISDIR(st.st_mode)) {
        struct pathlist pl = { NULL, 0, 0 };

        walk_dir(operand, &pl);
        if (pl.n != 0)
            qsort(pl.v, pl.n, sizeof *pl.v, cmp_paths);
        for (size_t i = 0; i < pl.n; i++) {
            scan_path(pl.v[i], c);
            free(pl.v[i]);
        }
        free(pl.v);
    } else {
        scan_path(operand, c);
    }
}

int main(int argc, char **argv)
{
    const char **paths = xmalloc((size_t)argc * sizeof *paths);
    int npaths = 0;
    int strict = 0;
    struct counts c = { 0, 0, 0, 0, 0, 0, 0 };

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "--strict") == 0) {
            strict = 1;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "hotmanifest: unknown option %s\n", arg);
            usage(stderr);
            free(paths);
            return EXIT_USAGE;
        } else {
            paths[npaths++] = arg;
        }
    }
    if (npaths == 0) {
        usage(stderr);
        free(paths);
        return EXIT_USAGE;
    }

    for (int i = 0; i < npaths; i++) {
        struct stat st;

        if (stat(paths[i], &st) != 0) {
            fprintf(stderr, "hotmanifest: cannot stat %s: %s\n", paths[i],
                    strerror(errno));
            free(paths);
            return EXIT_SYSTEM;
        }
    }

    for (int i = 0; i < npaths; i++)
        run_path(paths[i], &c);
    free(paths);

    printf("hotmanifest: %lu files scanned, %lu artifacts: %lu ok, %lu rebuild, "
           "%lu unknown, %lu verify, %lu other\n",
           c.files, c.artifacts, c.ok, c.rebuild, c.unknown, c.verify, c.other);
    if (!strict) {
        printf("hotmanifest: inventory complete - findings are the product (N9); "
               "--strict gates them\n");
        return EXIT_OK;
    }
    if (c.rebuild != 0 || c.unknown != 0) {
        printf("hotmanifest: FAIL (strict) - %lu rebuild, %lu unknown remain "
               "(A4/C1 incomplete)\n", c.rebuild, c.unknown);
        return EXIT_STRICT;
    }
    printf("hotmanifest: PASS (strict) - no REBUILD or UNKNOWN artifacts remain\n");
    return EXIT_OK;
}
