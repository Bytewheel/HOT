/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

/* docs/13 (stage 6, F4): the translating proxy — sockets + CLI around
 * the pure core (tools/hotproxy_core.c). One HOT-side connection per
 * run, served to EOF; every translation decision is the core's, every
 * audit line goes to stderr (P7). Exit codes (the hotmigrate family):
 * 0 served cleanly, 1 usage, 2 a translation was refused (P5: the
 * connection pair is aborted), 3 system error. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <netdb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "hot/proxy.h"
#include "hot/time.h"
#include "hot/wire.h"

#define EXIT_OK     0
#define EXIT_USAGE  1
#define EXIT_REFUSE 2
#define EXIT_SYSTEM 3

#define ADDR_HOST_CAP 128
#define ADDR_PORT_CAP 8

static void usage(FILE *out)
{
    fputs("usage: hotproxy --listen HOST:PORT --peer HOST:PORT \\\n"
          "          (--era N | --lower SEC --upper SEC | --window SEC) \\\n"
          "          [--out-policy error|saturate|wrap]\n", out);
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

static int opt_policy(const char *s, enum hot_proxy_out_policy *out)
{
    if (strcmp(s, "error") == 0)
        *out = HOT_PROXY_OUT_ERROR;
    else if (strcmp(s, "saturate") == 0)
        *out = HOT_PROXY_OUT_SATURATE;
    else if (strcmp(s, "wrap") == 0)
        *out = HOT_PROXY_OUT_WRAP;
    else
        return -1;
    return 0;
}

/* HOST:PORT (numeric port) split at the last colon; a bare v6 literal
 * without brackets still splits correctly at its last colon */
static int parse_host_port(const char *s, char *host, size_t hcap,
                           char *port, size_t pcap)
{
    const char *colon = strrchr(s, ':');
    size_t hlen, plen;

    if (colon == NULL || colon == s)
        return -1;
    hlen = (size_t)(colon - s);
    plen = strlen(colon + 1);
    if (hlen == 0 || hlen >= hcap || plen == 0 || plen >= pcap)
        return -1;
    for (size_t i = 0; i < plen; i++)
        if (colon[1 + i] < '0' || colon[1 + i] > '9')
            return -1;
    memcpy(host, s, hlen);
    host[hlen] = '\0';
    memcpy(port, colon + 1, plen);
    port[plen] = '\0';
    if (strtoul(port, NULL, 10) < 1 || strtoul(port, NULL, 10) > 65535)
        return -1;
    return 0;
}

static int listen_on(const char *host, const char *port, int *fd_out)
{
    struct addrinfo hints, *res = NULL, *r;
    int fd = -1, rc, one = 1;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    rc = getaddrinfo(host, port, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "hotproxy: cannot resolve listen host %s: %s\n",
                host, gai_strerror(rc));
        return -1;
    }
    for (r = res; r != NULL; r = r->ai_next) {
        fd = socket(r->ai_family, r->ai_socktype, r->ai_protocol);
        if (fd < 0)
            continue;
        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0
            || bind(fd, r->ai_addr, r->ai_addrlen) != 0
            || listen(fd, 1) != 0) {
            close(fd);
            fd = -1;
            continue;
        }
        break;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        fprintf(stderr, "hotproxy: cannot listen on %s:%s: %s\n",
                host, port, strerror(errno));
        return -1;
    }
    *fd_out = fd;
    return 0;
}

static int connect_peer(const char *host, const char *port, int *fd_out)
{
    struct addrinfo hints, *res = NULL, *r;
    int fd = -1, rc;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    rc = getaddrinfo(host, port, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "hotproxy: cannot resolve peer host %s: %s\n",
                host, gai_strerror(rc));
        return -1;
    }
    for (r = res; r != NULL; r = r->ai_next) {
        fd = socket(r->ai_family, r->ai_socktype, r->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, r->ai_addr, r->ai_addrlen) != 0) {
            close(fd);
            fd = -1;
            continue;
        }
        break;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        fprintf(stderr, "hotproxy: cannot connect peer %s:%s: %s\n",
                host, port, strerror(errno));
        return -1;
    }
    *fd_out = fd;
    return 0;
}

/* 1 = got all n bytes; 0 = clean EOF before the first byte; -1 = recv
 * error (errno set); -2 = EOF mid-read (a truncated stream is a
 * malformed frame, P9) */
static int read_full(int fd, uint8_t *buf, size_t n)
{
    size_t got = 0;

    while (got < n) {
        ssize_t r = recv(fd, buf + got, n - got, 0);

        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            return got == 0 ? 0 : -2;
        got += (size_t)r;
    }
    return 1;
}

static int write_full(int fd, const uint8_t *buf, size_t n)
{
    size_t put = 0;

    while (put < n) {
        ssize_t r = send(fd, buf + put, n - put, MSG_NOSIGNAL);

        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        put += (size_t)r;
    }
    return 0;
}

static void audit(const char *line)
{
    fputs(line, stderr);
}

/* P5: a refusal aborts the connection pair immediately; exactly one
 * audit line first (P7). in is the decodable time if any, else 0. */
static int refuse(int cfd, int pfd, const char *dir, int64_t in,
                  const char *reason)
{
    char line[128];

    if (hot_proxy_log_refused(line, sizeof line, dir, in, reason) == 0)
        audit(line);
    close(cfd);
    close(pfd);
    return EXIT_REFUSE;
}

struct hot_proxy_session {
    unsigned ver;    /* negotiated wire version: 2 or 3 */
    unsigned level;  /* v3: session fraction level 0..2 */
    unsigned be;     /* v3: session byte order 0/1 */
};

static int serve(int cfd, int pfd, const struct hot_proxy_era *era,
                 enum hot_proxy_out_policy policy)
{
    char line[128];
    uint8_t buf[64];
    uint8_t fbuf[HOT_L4_HDR_SZ + 65535];
    uint8_t wbuf[HOT_WIRE_HDR_V3 + 16 + 65535];
    struct hot_proxy_session sess;
    uint8_t cmin, cmax, ver;
    size_t n;
    int rc;

    /* HELLO (docs/03): the HOT side offers v2..v3 (P6) */
    rc = read_full(cfd, buf, HOT_WIRE_HELLO_SZ);
    if (rc == 0) {                    /* EOF before any byte: clean */
        close(cfd);
        close(pfd);
        return EXIT_OK;
    }
    if (rc == -1) {
        fprintf(stderr, "hotproxy: client read failed: %s\n", strerror(errno));
        return EXIT_SYSTEM;
    }
    if (rc == -2
        || hot_wire_hello_decode(buf, HOT_WIRE_HELLO_SZ, &cmin, &cmax) != 0)
        return refuse(cfd, pfd, HOT_PROXY_D_C2P, 0, HOT_PROXY_R_MALFORMED);

    ver = hot_wire_negotiate(2, 3, cmin, cmax);
    if (ver == HOT_WIRE_V_NONE) {
        /* P6: v1-only (or future-only) HELLO negotiates no version;
         * the product is tagged words, which v1 cannot carry */
        if (hot_proxy_log_session_refused(line, sizeof line) == 0)
            audit(line);
        close(cfd);
        close(pfd);
        return EXIT_REFUSE;
    }
    if (hot_wire_hello_encode(buf, sizeof buf, 2, 3, &n) != 0
        || write_full(cfd, buf, n) != 0) {
        fprintf(stderr, "hotproxy: client write failed: %s\n", strerror(errno));
        return EXIT_SYSTEM;
    }

    sess.ver = ver;
    sess.level = 0;
    sess.be = 0;
    if (ver == 3) {
        /* CAPS (docs/08): the proxy offers fraction level 2 and
         * big-endian acceptance, emits at the negotiated level */
        uint8_t clevel, cbe;

        if (hot_wire_caps_encode(buf, sizeof buf, 2, 1, &n) != 0
            || write_full(cfd, buf, n) != 0) {
            fprintf(stderr, "hotproxy: client write failed: %s\n",
                    strerror(errno));
            return EXIT_SYSTEM;
        }
        rc = read_full(cfd, buf, HOT_WIRE_CAPS_SZ);
        if (rc == -1) {
            fprintf(stderr, "hotproxy: client read failed: %s\n",
                    strerror(errno));
            return EXIT_SYSTEM;
        }
        if (rc != 1                 /* EOF or truncation mid-setup (P9) */
            || hot_wire_caps_decode(buf, HOT_WIRE_CAPS_SZ, &clevel, &cbe) != 0)
            return refuse(cfd, pfd, HOT_PROXY_D_C2P, 0,
                          HOT_PROXY_R_MALFORMED);
        sess.level = clevel;          /* min(2, client level) */
        sess.be = cbe;                /* BE iff both accept */
        if (hot_proxy_log_session(line, sizeof line, 3, sess.level,
                                  sess.be) == 0)
            audit(line);
    } else {
        if (hot_proxy_log_session(line, sizeof line, 2, 0, 0) == 0)
            audit(line);
    }

    /* the transaction relay (docs/13): client frame -> c2p -> L4
     * request -> peer L4 reply -> p2c -> response frame */
    for (;;) {
        hot_time_t word;
        hot_word_as rec;
        const uint8_t *pl, *rpl;
        uint16_t plen, rplen, flen;
        int64_t tsec, now_s;
        int32_t legacy, ep;
        int frac;
        size_t body, recw;
        uint8_t vm;

        rc = read_full(cfd, wbuf, 5);
        if (rc == 0)
            break;                    /* frame-boundary EOF: served */
        if (rc == -1) {
            fprintf(stderr, "hotproxy: client read failed: %s\n",
                    strerror(errno));
            return EXIT_SYSTEM;
        }
        if (rc == -2)
            return refuse(cfd, pfd, HOT_PROXY_D_C2P, 0,
                          HOT_PROXY_R_MALFORMED);

        /* the magic gates the version: a known HOT wire magic that
         * is wrong for this session is a version refusal (P6's
         * spirit), anything else is malformed (P9) */
        vm = (uint8_t)(sess.ver == 3 ? '3' : '2');
        if (wbuf[0] == (uint8_t)'H' && wbuf[1] != vm
            && (wbuf[1] == (uint8_t)'1' || wbuf[1] == (uint8_t)'2'
                || wbuf[1] == (uint8_t)'3'))
            return refuse(cfd, pfd, HOT_PROXY_D_C2P, 0,
                          HOT_PROXY_R_VERSION);
        if (wbuf[0] != (uint8_t)'H' || wbuf[1] != vm)
            return refuse(cfd, pfd, HOT_PROXY_D_C2P, 0,
                          HOT_PROXY_R_MALFORMED);

        flen = (uint16_t)(wbuf[2] | ((uint16_t)wbuf[3] << 8));
        if (sess.ver == 3)
            recw = (size_t)8 + (size_t)4 * sess.level;
        else
            recw = 8;
        body = (sess.ver == 3 ? HOT_WIRE_HDR_V3 + recw : HOT_WIRE_HDR_V2)
               + flen;
        rc = read_full(cfd, wbuf + 5, body - 5);
        if (rc == -1) {
            fprintf(stderr, "hotproxy: client read failed: %s\n",
                    strerror(errno));
            return EXIT_SYSTEM;
        }
        if (rc != 1)                  /* truncated frame (P9) */
            return refuse(cfd, pfd, HOT_PROXY_D_C2P, 0,
                          HOT_PROXY_R_MALFORMED);

        frac = 0;
        if (sess.ver == 3) {
            if (hot_wire_v3_decode_as(wbuf, body, (uint8_t)sess.level,
                                      (uint8_t)sess.be, &rec, &pl,
                                      &plen) != 0)
                return refuse(cfd, pfd, HOT_PROXY_D_C2P, 0,
                              HOT_PROXY_R_MALFORMED);
            tsec = hot_word_as_seconds(&rec);
            if (hot_word_as_fraction(&rec) != 0 || rec.as != 0)
                frac = 1;             /* P10: never crosses silently */
        } else {
            if (hot_wire_v2_decode(wbuf, body, &word, &pl, &plen) != 0)
                return refuse(cfd, pfd, HOT_PROXY_D_C2P, 0,
                              HOT_PROXY_R_MALFORMED);
            tsec = hot_seconds(word);
        }

        /* c2p: the P4 policy over the decoded true seconds */
        rc = hot_proxy_seconds_to_legacy(tsec, policy, &legacy);
        if (rc == HOT_ERANGE)
            return refuse(cfd, pfd, HOT_PROXY_D_C2P, tsec,
                          HOT_PROXY_R_RANGE);
        if (rc != 0) {
            fprintf(stderr, "hotproxy: internal: c2p policy failed (%d)\n",
                    rc);
            return EXIT_SYSTEM;
        }
        {
            const char *ps = (policy == HOT_PROXY_OUT_SATURATE)
                             ? HOT_PROXY_P_SATURATE
                             : (policy == HOT_PROXY_OUT_WRAP)
                             ? HOT_PROXY_P_WRAP : HOT_PROXY_P_ERROR;

            if (hot_proxy_log_c2p(line, sizeof line, tsec, legacy, ps,
                                  frac) == 0)
                audit(line);
        }
        if (hot_l4_encode(fbuf, sizeof fbuf, legacy, pl, plen, &n) != 0
            || write_full(pfd, fbuf, n) != 0) {
            fprintf(stderr, "hotproxy: peer write failed: %s\n",
                    strerror(errno));
            return EXIT_SYSTEM;
        }

        /* peer L4 reply: validated in full before translation (P9) */
        rc = read_full(pfd, fbuf, HOT_L4_HDR_SZ);
        if (rc == 0 || rc == -1) {
            fprintf(stderr, "hotproxy: peer read failed: %s\n",
                    rc == 0 ? "peer closed mid-transaction"
                    : strerror(errno));
            return EXIT_SYSTEM;
        }
        if (rc == -2 || fbuf[0] != HOT_L4_MAGIC0
            || fbuf[1] != HOT_L4_MAGIC1)
            return refuse(cfd, pfd, HOT_PROXY_D_P2C, 0,
                          HOT_PROXY_R_MALFORMED);
        {
            uint16_t rl = (uint16_t)(fbuf[6] | ((uint16_t)fbuf[7] << 8));

            rc = read_full(pfd, fbuf + HOT_L4_HDR_SZ, rl);
            if (rc == -1) {
                fprintf(stderr, "hotproxy: peer read failed: %s\n",
                        strerror(errno));
                return EXIT_SYSTEM;
            }
            if (rc != 1              /* lying length or truncation */
                || hot_l4_decode(fbuf, HOT_L4_HDR_SZ + (size_t)rl, &ep,
                                 &rpl, &rplen) != 0)
                return refuse(cfd, pfd, HOT_PROXY_D_P2C, 0,
                              HOT_PROXY_R_MALFORMED);
        }

        /* p2c: P2/P3 — a tagged word under the declared era mode;
         * ANCHOR reads the wall clock (environment input, N8) */
        now_s = 0;
        if (era->kind == HOT_PROXY_ERA_ANCHOR) {
            time_t tnow = time(NULL);

            now_s = tnow > 0 ? (int64_t)tnow : 0;
        }
        rc = hot_proxy_legacy_to_word(ep, era, now_s, &word);
        if (rc == HOT_EAMBIGUOUS)
            return refuse(cfd, pfd, HOT_PROXY_D_P2C, ep,
                          HOT_PROXY_R_AMBIGUOUS);
        if (rc != 0) {
            fprintf(stderr, "hotproxy: internal: era resolution failed "
                    "(%d)\n", rc);
            return EXIT_SYSTEM;
        }
        if (hot_proxy_log_p2c(line, sizeof line, ep, hot_seconds(word),
                              hot_era_of(word)) == 0)
            audit(line);

        /* response at the session level, zero fractions (P10) */
        if (sess.ver == 3) {
            hot_word_as out;

            memset(&out, 0, sizeof out);
            out.w = word;
            if (hot_wire_v3_encode_as(wbuf, sizeof wbuf, &out,
                                      (uint8_t)sess.level,
                                      (uint8_t)sess.be, rpl, rplen,
                                      &n) != 0) {
                fprintf(stderr, "hotproxy: internal: v3 encode failed\n");
                return EXIT_SYSTEM;
            }
        } else {
            if (hot_wire_v2_encode(wbuf, sizeof wbuf, word, rpl, rplen,
                                   &n) != 0) {
                fprintf(stderr, "hotproxy: internal: v2 encode failed\n");
                return EXIT_SYSTEM;
            }
        }
        if (write_full(cfd, wbuf, n) != 0) {
            fprintf(stderr, "hotproxy: client write failed: %s\n",
                    strerror(errno));
            return EXIT_SYSTEM;
        }
    }

    /* client EOF at a frame boundary: served cleanly (docs/13) */
    close(cfd);
    close(pfd);
    return EXIT_OK;
}

int main(int argc, char **argv)
{
    char lhost[ADDR_HOST_CAP], lport[ADDR_PORT_CAP];
    char phost[ADDR_HOST_CAP], pport[ADDR_PORT_CAP];
    struct hot_proxy_era era;
    enum hot_proxy_out_policy policy = HOT_PROXY_OUT_ERROR;
    int have_listen = 0, have_peer = 0;
    int have_era = 0, have_lower = 0, have_upper = 0, have_window = 0;
    int pfd, lfd, cfd;

    memset(&era, 0, sizeof era);
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "--listen") == 0) {
            if (++i >= argc || parse_host_port(argv[i], lhost, sizeof lhost,
                                               lport, sizeof lport) != 0) {
                fprintf(stderr, "hotproxy: --listen needs HOST:PORT "
                        "(numeric port)\n");
                usage(stderr);
                return EXIT_USAGE;
            }
            have_listen = 1;
        } else if (strcmp(arg, "--peer") == 0) {
            if (++i >= argc || parse_host_port(argv[i], phost, sizeof phost,
                                               pport, sizeof pport) != 0) {
                fprintf(stderr, "hotproxy: --peer needs HOST:PORT "
                        "(numeric port)\n");
                usage(stderr);
                return EXIT_USAGE;
            }
            have_peer = 1;
        } else if (strcmp(arg, "--era") == 0) {
            if (++i >= argc || opt_era(argv[i], &era.era) != 0) {
                fprintf(stderr, "hotproxy: --era needs an integer in [0, %u]\n",
                        HOT_ERA_MAX);
                usage(stderr);
                return EXIT_USAGE;
            }
            have_era = 1;
        } else if (strcmp(arg, "--lower") == 0) {
            if (++i >= argc || opt_i64(argv[i], &era.lower) != 0) {
                fprintf(stderr, "hotproxy: --lower needs an integer\n");
                usage(stderr);
                return EXIT_USAGE;
            }
            have_lower = 1;
        } else if (strcmp(arg, "--upper") == 0) {
            if (++i >= argc || opt_i64(argv[i], &era.upper) != 0) {
                fprintf(stderr, "hotproxy: --upper needs an integer\n");
                usage(stderr);
                return EXIT_USAGE;
            }
            have_upper = 1;
        } else if (strcmp(arg, "--window") == 0) {
            if (++i >= argc || opt_i64(argv[i], &era.window) != 0) {
                fprintf(stderr, "hotproxy: --window needs an integer\n");
                usage(stderr);
                return EXIT_USAGE;
            }
            have_window = 1;
        } else if (strcmp(arg, "--out-policy") == 0) {
            if (++i >= argc || opt_policy(argv[i], &policy) != 0) {
                fprintf(stderr, "hotproxy: --out-policy needs "
                        "error|saturate|wrap\n");
                usage(stderr);
                return EXIT_USAGE;
            }
        } else if (arg[0] == '-' && arg[1] == '-') {
            fprintf(stderr, "hotproxy: unknown option %s\n", arg);
            usage(stderr);
            return EXIT_USAGE;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "hotproxy: unknown option %s\n", arg);
            usage(stderr);
            return EXIT_USAGE;
        } else {
            fprintf(stderr, "hotproxy: takes no positional arguments\n");
            usage(stderr);
            return EXIT_USAGE;
        }
    }

    if (!have_listen || !have_peer) {
        fprintf(stderr, "hotproxy: --listen and --peer are both required\n");
        usage(stderr);
        return EXIT_USAGE;
    }
    if (have_lower != have_upper) {
        fprintf(stderr, "hotproxy: --lower and --upper go together\n");
        usage(stderr);
        return EXIT_USAGE;
    }
    {
        int modes = have_era + (have_lower ? 1 : 0) + have_window;

        if (modes != 1) {
            fprintf(stderr, "hotproxy: exactly one era mode is required: "
                    "--era N, --lower/--upper, or --window S (docs/13 P3: "
                    "declared, never guessed)\n");
            usage(stderr);
            return EXIT_USAGE;
        }
    }
    if (have_era) {
        era.kind = HOT_PROXY_ERA_FIXED;
    } else if (have_lower) {
        if (era.lower > era.upper) {
            fprintf(stderr, "hotproxy: --lower %" PRId64 " exceeds --upper %"
                    PRId64 "\n", era.lower, era.upper);
            usage(stderr);
            return EXIT_USAGE;
        }
        era.kind = HOT_PROXY_ERA_BOUNDED;
    } else {
        if (era.window <= 0) {
            fprintf(stderr, "hotproxy: --window must be > 0\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        era.kind = HOT_PROXY_ERA_ANCHOR;
    }

    /* startup: connect the peer leg, then listen (either failing ->
     * exit 3); then serve exactly one HOT-side connection (docs/13) */
    if (connect_peer(phost, pport, &pfd) != 0)
        return EXIT_SYSTEM;
    if (listen_on(lhost, lport, &lfd) != 0)
        return EXIT_SYSTEM;
    cfd = accept(lfd, NULL, NULL);
    if (cfd < 0) {
        fprintf(stderr, "hotproxy: accept failed: %s\n", strerror(errno));
        return EXIT_SYSTEM;
    }
    close(lfd);

    return serve(cfd, pfd, &era, policy);
}
