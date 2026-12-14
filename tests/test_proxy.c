/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "hot/proxy.h"
#include "hot/time.h"
#include "hot/wire.h"
#include "hot/ext.h"

/* T19 (V-F4, docs/13): part 1 — the pure core (L4 codec, era modes,
 * output policies, audit renderer), pinning every worked-example byte
 * and decision from the spec. Part 2 — the end-to-end socket rig:
 * an in-test L4 peer plus a HOT-side client drive the real hotproxy
 * binary (HOTPROXY env override, the HOTMIGRATE/HOTMANIFEST pattern).
 * Run from the repo root. */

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

static int bytes_eq(const uint8_t *got, size_t gn, const uint8_t *want,
                    size_t wn)
{
    return gn == wn && memcmp(got, want, gn) == 0;
}

static void check_line(const char *what, const char *got,
                       const char *want)
{
    checks++;
    if (strcmp(got, want) == 0) {
        printf("ok   %s\n", what);
    } else {
        printf("FAIL %s\n  got  %s  want %s\n", what, got, want);
        fails++;
    }
}

static void check_bytes(const char *what, const uint8_t *got,
                        const uint8_t *want, size_t n)
{
    checks++;
    if (memcmp(got, want, n) == 0) {
        printf("ok   %s (%zu bytes)\n", what, n);
    } else {
        printf("FAIL %s\n got:", what);
        for (size_t i = 0; i < n; i++) printf(" %02x", got[i]);
        printf("\nwant:");
        for (size_t i = 0; i < n; i++) printf(" %02x", want[i]);
        printf("\n");
        fails++;
    }
}

static void msleep10(void)
{
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 10000000;
    nanosleep(&ts, NULL);
}

/* the docs/13 worked-example frames (computed with the landed codecs
 * before the spec landed; R12: compiled, not eyeballed) */
static const uint8_t E1_L4[] = {
    0x4c, 0x34, 0x04, 0x3c, 0xe9, 0x6a, 0x04, 0x00,
    'p', 'i', 'n', 'g'
};
static const uint8_t E3_L4[] = {
    0x4c, 0x34, 0xff, 0xff, 0xff, 0x7f, 0x04, 0x00,
    'p', 'o', 'n', 'g'
};
static const uint8_t E4_L4[] = {
    0x4c, 0x34, 0x05, 0x00, 0x00, 0x80, 0x04, 0x00,
    'p', 'o', 'n', 'g'
};

#define E1_EPOCH   1793670148          /* 2026-11-03T01:42:28Z */
#define E1_WORD    UINT64_C(0x800000006AE93C04)
#define WRAP_IN    UINT64_C(2147483653) /* 2038-01-19T03:14:13Z */




/* ---------- end-to-end rig (T19, docs/13) ---------- */

static const char *proxy_bin(void)
{
    const char *p = getenv("HOTPROXY");
    return (p && *p) ? p : "tools/hotproxy";
}

static uint16_t pick_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    uint16_t port = 0;
    int one = 1;
    if (fd < 0) return 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&a, sizeof a) == 0
        && getsockname(fd, (struct sockaddr *)&a, &al) == 0)
        port = ntohs(a.sin_port);
    close(fd);
    return port;
}

static int listen_local(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    int one = 1;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int connect_local(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    if (fd < 0) return -1;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const void *buf, size_t n)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < n) {
        ssize_t r = send(fd, p + off, n - off, MSG_NOSIGNAL);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        off += (size_t)r;
    }
    return 0;
}

static int recv_all(int fd, void *buf, size_t n)
{
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0;
    while (off < n) {
        ssize_t r = recv(fd, p + off, n - off, 0);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) return -2;
        off += (size_t)r;
    }
    return 0;
}


static void read_all_fd(int fd, char *out, size_t cap)
{
    size_t off = 0;
    while (off + 1 < cap) {
        ssize_t r = read(fd, out + off, cap - 1 - off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        off += (size_t)r;
    }
    out[off] = '\0';
}

static pid_t spawn_proxy(char *const argv[], int *errfd)
{
    int pfd[2];
    pid_t pid;
    if (pipe(pfd) != 0) return -1;
    pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (pid == 0) {
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    *errfd = pfd[0];
    return pid;
}

static int wait_exit(pid_t pid)
{
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return -1;
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    return -1;
}

static void e2e_worked_saturate(void)
{
    /* docs/13 primary scenario (saturate run end-to-end) */
    uint16_t pport = pick_port();
    uint16_t lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], listen_arg[64], peer_arg[64];
    char *argv[16];
    int errfd = -1, pfd = -1, cfd = -1;
    pid_t pid;
    char errbuf[1024];
    uint8_t buf[256];
    const uint8_t hello2[4] = { 'H','I', 0x02, 0x02 };
    const uint8_t hello2s[4] = { 'H','I', 0x02, 0x03 };
    const uint8_t req[] = {
        'H','2', 0x04,0x00, 0x00, 0x05,0x00,0x00,0x80, 0x00,0x00,0x00,0x00,
        'p','o','n','g'
    };
    const uint8_t l4req[] = { 'L','4', 0xff,0xff,0xff,0x7f, 0x04,0x00, 'p','o','n','g' };
    const uint8_t l4rep[] = { 'L','4', 0x04,0x3c,0xe9,0x6a, 0x04,0x00, 'p','i','n','g' };
    const uint8_t resp[] = {
        'H','2', 0x04,0x00, 0x01, 0x04,0x3c,0xe9,0x6a, 0x00,0x00,0x00,0x80,
        'p','i','n','g'
    };
    const char *want_err =
        "hotproxy: session v2\n"
        "hotproxy: c2p in=2147483653 out=2147483647 policy=saturate\n"
        "hotproxy: p2c in=1793670148 out=1793670148 era=0 tagged\n";

    check("e2e: picked ports", pport != 0 && lport != 0 && pport != lport);
    check("e2e: peer listen ok", peer_l >= 0);
    if (peer_l < 0) return;

    snprintf(pport_s, sizeof pport_s, "%u", (unsigned)pport);
    snprintf(lport_s, sizeof lport_s, "%u", (unsigned)lport);
    snprintf(peer_arg, sizeof peer_arg, "127.0.0.1:%s", pport_s);
    snprintf(listen_arg, sizeof listen_arg, "127.0.0.1:%s", lport_s);
    argv[0] = (char *)proxy_bin(); argv[1] = (char *)"--listen"; argv[2] = listen_arg;
    argv[3] = (char *)"--peer"; argv[4] = peer_arg; argv[5] = (char *)"--era"; argv[6] = (char *)"0";
    argv[7] = (char *)"--out-policy"; argv[8] = (char *)"saturate"; argv[9] = NULL;

    pid = spawn_proxy(argv, &errfd);
    check("e2e: spawned hotproxy", pid > 0);
    if (pid <= 0) { close(peer_l); return; }
    pfd = accept(peer_l, NULL, NULL);
    check("e2e: proxy connected to peer", pfd >= 0);
    close(peer_l);
    if (pfd < 0) { close(errfd); wait_exit(pid); return; }
    for (int i = 0; i < 100 && cfd < 0; i++) { cfd = connect_local(lport); if (cfd < 0) msleep10(); }
    check("e2e: connected as HOT client", cfd >= 0);
    if (cfd < 0) { close(pfd); close(errfd); wait_exit(pid); return; }

    check_rc("e2e: send client HELLO", send_all(cfd, hello2, sizeof hello2), 0);
    check_rc("e2e: recv server HELLO", recv_all(cfd, buf, 4), 0);
    check_bytes("e2e: server HELLO v2..3", buf, hello2s, 4);
    check_rc("e2e: send request frame", send_all(cfd, req, sizeof req), 0);
    check_rc("e2e: recv L4 request on peer", recv_all(pfd, buf, sizeof l4req), 0);
    check_bytes("e2e: L4 request saturated (E3)", buf, l4req, sizeof l4req);
    check_rc("e2e: send L4 reply", send_all(pfd, l4rep, sizeof l4rep), 0);
    check_rc("e2e: recv response frame", recv_all(cfd, buf, sizeof resp), 0);
    check_bytes("e2e: response tagged word (P2)", buf, resp, sizeof resp);
    close(cfd); close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e: exit 0 on clean EOF", wait_exit(pid), 0);
    check("e2e: audit lines byte-exact (saturate)", strcmp(errbuf, want_err) == 0);
    if (strcmp(errbuf, want_err) != 0) printf("got audit:\n%s\nwant audit:\n%s\n", errbuf, want_err);
}

static void e2e_error_refusal(void)
{
    uint16_t pport = pick_port(), lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64];
    char *argv[16]; int errfd=-1,pfd=-1,cfd=-1; pid_t pid; char errbuf[1024]; uint8_t buf[256];
    const uint8_t hello2[4] = { 'H','I', 0x02, 0x02 };
    const uint8_t req[] = { 'H','2', 0x04,0x00, 0x00, 0x05,0x00,0x00,0x80, 0x00,0x00,0x00,0x00, 'p','o','n','g' };
    const char *want_err =
        "hotproxy: session v2\n"
        "hotproxy: c2p in=2147483653 refused=range\n";
    snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
    snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
    argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--era"; argv[6]=(char *)"0"; argv[7]=NULL;
    pid=spawn_proxy(argv,&errfd); check("e2e err: spawned", pid>0); if(pid<=0){close(peer_l);return;}
    pfd=accept(peer_l,NULL,NULL); close(peer_l); check("e2e err: peer connected", pfd>=0);
    for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();} check("e2e err: client connected", cfd>=0);
    if(cfd<0||pfd<0){ if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); close(errfd); wait_exit(pid); return; }
    send_all(cfd, hello2, 4); recv_all(cfd, buf, 4);
    send_all(cfd, req, sizeof req);
    /* refusal: proxy closes pair; nothing should be forwarded to peer */
    /* peer should see EOF/no bytes */
    { ssize_t r = recv(pfd, buf, sizeof buf, 0); check("e2e err: nothing forwarded to peer", r == 0); }
    close(cfd); close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e err: exit 2", wait_exit(pid), 2);
    check("e2e err: audit byte-exact", strcmp(errbuf, want_err)==0);
    if(strcmp(errbuf,want_err)!=0) printf("got audit:\n%s\nwant audit:\n%s\n",errbuf,want_err);
}

static void e2e_wrap(void)
{
    uint16_t pport = pick_port(), lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64];
    char *argv[16]; int errfd=-1,pfd=-1,cfd=-1; pid_t pid; char errbuf[1024]; uint8_t buf[256];
    const uint8_t hello2[4] = { 'H','I', 0x02, 0x02 };
    const uint8_t req[] = { 'H','2', 0x04,0x00, 0x00, 0x05,0x00,0x00,0x80, 0x00,0x00,0x00,0x00, 'p','o','n','g' };
    const uint8_t l4req[] = { 'L','4', 0x05,0x00,0x00,0x80, 0x04,0x00, 'p','o','n','g' }; /* -2147483643 */
    const uint8_t l4rep[] = { 'L','4', 0x04,0x3c,0xe9,0x6a, 0x04,0x00, 'p','i','n','g' };
    const char *want_err =
        "hotproxy: session v2\n"
        "hotproxy: c2p in=2147483653 out=-2147483643 policy=wrap\n"
        "hotproxy: p2c in=1793670148 out=1793670148 era=0 tagged\n";
    snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
    snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
    argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--era"; argv[6]=(char *)"0"; argv[7]=(char *)"--out-policy"; argv[8]=(char *)"wrap"; argv[9]=NULL;
    pid=spawn_proxy(argv,&errfd); check("e2e wrap: spawned", pid>0); if(pid<=0){close(peer_l);return;}
    pfd=accept(peer_l,NULL,NULL); close(peer_l);
    for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();}
    if(cfd<0||pfd<0){ if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); close(errfd); wait_exit(pid); return; }
    send_all(cfd, hello2, 4); recv_all(cfd, buf, 4);
    send_all(cfd, req, sizeof req);
    check_rc("e2e wrap: recv L4 request", recv_all(pfd, buf, sizeof l4req), 0);
    check_bytes("e2e wrap: L4 epoch is -2147483643 (1901)", buf, l4req, sizeof l4req);
    send_all(pfd, l4rep, sizeof l4rep);
    recv_all(cfd, buf, 17); /* resp frame (v2: 4 hdr + 8 word + 4 payload + 1? use actual size) */
    close(cfd); close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e wrap: exit 0", wait_exit(pid), 0);
    check("e2e wrap: audit byte-exact", strcmp(errbuf, want_err)==0);
    if(strcmp(errbuf,want_err)!=0) printf("got audit:\n%s\nwant audit:\n%s\n",errbuf,want_err);
}

static void e2e_v1_refusal(void)
{
    uint16_t pport = pick_port(), lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64];
    char *argv[16]; int errfd=-1,pfd=-1,cfd=-1; pid_t pid; char errbuf[1024];
    const uint8_t hello1[4] = { 'H','I', 0x01, 0x01 }; /* v1-only */
    const char *want_err = "hotproxy: session refused=version\n";
    snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
    snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
    argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--era"; argv[6]=(char *)"0"; argv[7]=NULL;
    pid=spawn_proxy(argv,&errfd); check("e2e v1: spawned", pid>0); if(pid<=0){close(peer_l);return;}
    pfd=accept(peer_l,NULL,NULL); close(peer_l);
    for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();}
    if(cfd<0||pfd<0){ if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); close(errfd); wait_exit(pid); return; }
    send_all(cfd, hello1, 4);
    close(cfd); close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e v1: exit 2", wait_exit(pid), 2);
    check("e2e v1: refused=version audit byte-exact (P6)", strcmp(errbuf, want_err)==0);
    if(strcmp(errbuf,want_err)!=0) printf("got audit:\n%s\nwant audit:\n%s\n",errbuf,want_err);
}

static void e2e_bounded_ambiguity(void)
{
    uint16_t pport = pick_port(), lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64];
    char *argv[16]; int errfd=-1,pfd=-1,cfd=-1; pid_t pid; char errbuf[1024]; uint8_t buf[256];
    const uint8_t hello2[4] = { 'H','I', 0x02, 0x02 };
    const uint8_t req[] = { 'H','2', 0x04,0x00, 0x00, 0x05,0x00,0x00,0x80, 0x00,0x00,0x00,0x00, 'p','o','n','g' };
    /* peer replies with epoch 100 (ambiguous under [0,2^33]) */
    const uint8_t l4rep[] = { 'L','4', 100,0,0,0, 0x04,0x00, 'p','i','n','g' };
    /* L4 request will be saturated/wrapped? use saturate policy and bounds mode */
    snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
    snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
    argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg;
    argv[5]=(char *)"--lower"; argv[6]=(char *)"0"; argv[7]=(char *)"--upper"; argv[8]=(char *)"8589934592"; argv[9]=(char *)"--out-policy"; argv[10]=(char *)"saturate"; argv[11]=NULL;
    pid=spawn_proxy(argv,&errfd); check("e2e ambig: spawned", pid>0); if(pid<=0){close(peer_l);return;}
    pfd=accept(peer_l,NULL,NULL); close(peer_l);
    for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();}
    if(cfd<0||pfd<0){ if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); close(errfd); wait_exit(pid); return; }
    send_all(cfd, hello2, 4); recv_all(cfd, buf, 4);
    send_all(cfd, req, sizeof req);
    /* proxy forwards L4 request to peer */
    recv_all(pfd, buf, 12);
    /* peer replies with ambiguous epoch */
    send_all(pfd, l4rep, sizeof l4rep);
    close(cfd); close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e ambig: exit 2", wait_exit(pid), 2);
    check("e2e ambig: contains refused=ambiguous", strstr(errbuf, "hotproxy: p2c in=100 refused=ambiguous\n") != NULL);
}

static void e2e_malformed_l4(void)
{
    /* bad magic -> refusal, exit 2, nothing forwarded to client */
    uint16_t pport = pick_port(), lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64];
    char *argv[16]; int errfd=-1,pfd=-1,cfd=-1; pid_t pid; char errbuf[1024]; uint8_t buf[256];
    const uint8_t hello2[4] = { 'H','I', 0x02, 0x02 };
    const uint8_t req[] = { 'H','2', 0x04,0x00, 0x00, 0x64,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 'p','o','n','g' }; /* in=100 */
    const uint8_t bad[] = { 'X','X', 1,2,3,4, 0,0 };
    snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
    snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
    argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--era"; argv[6]=(char *)"0"; argv[7]=NULL;
    pid=spawn_proxy(argv,&errfd); check("e2e badl4: spawned", pid>0); if(pid<=0){close(peer_l);return;}
    pfd=accept(peer_l,NULL,NULL); close(peer_l);
    for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();}
    if(cfd<0||pfd<0){ if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); close(errfd); wait_exit(pid); return; }
    send_all(cfd, hello2, 4); recv_all(cfd, buf, 4);
    send_all(cfd, req, sizeof req);
    recv_all(pfd, buf, 12); /* consume L4 request */
    send_all(pfd, bad, sizeof bad); /* malformed reply */
    /* client should get no response frame (connection aborted) */
    { ssize_t r = recv(cfd, buf, sizeof buf, 0); check("e2e badl4: nothing forwarded to client", r == 0 || r == -1); }
    close(cfd); close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e badl4: exit 2", wait_exit(pid), 2);
    check("e2e badl4: refused=malformed", strstr(errbuf, "hotproxy: p2c in=0 refused=malformed\n") != NULL);
}

static void e2e_truncated_wire(void)
{
    /* truncated wire frame -> refusal, exit 2 */
    uint16_t pport = pick_port(), lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64];
    char *argv[16]; int errfd=-1,pfd=-1,cfd=-1; pid_t pid; char errbuf[1024]; uint8_t buf[64];
    const uint8_t hello2[4] = { 'H','I', 0x02, 0x02 };
    /* declare a v2 frame with len=4 but send only header (truncated) */
    const uint8_t trunc[] = { 'H','2', 0x04,0x00, 0x00 }; /* missing rest of body */
    snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
    snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
    argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--era"; argv[6]=(char *)"0"; argv[7]=NULL;
    pid=spawn_proxy(argv,&errfd); check("e2e trunc: spawned", pid>0); if(pid<=0){close(peer_l);return;}
    pfd=accept(peer_l,NULL,NULL); close(peer_l);
    for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();}
    if(cfd<0||pfd<0){ if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); close(errfd); wait_exit(pid); return; }
    send_all(cfd, hello2, 4); recv_all(cfd, buf, 4);
    send_all(cfd, trunc, sizeof trunc);
    close(cfd); /* EOF mid-frame */
    close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e trunc: exit 2", wait_exit(pid), 2);
    check("e2e trunc: refused=malformed", strstr(errbuf, "refused=malformed\n") != NULL);
}

static void e2e_v3_frac_dropped(void)
{
    /* v3 session: CAPS level=2 be=1 offered by proxy; client accepts level=2 be=0.
     * Client sends a v3 frame with nonzero fraction; proxy logs frac-dropped and
     * forwards floored seconds to L4. Response is zero-fraction at negotiated level. */
    uint16_t pport = pick_port(), lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64];
    char *argv[16]; int errfd=-1,pfd=-1,cfd=-1; pid_t pid; char errbuf[2048]; uint8_t buf[512];
    const uint8_t hello3[4] = { 'H','I', 0x03, 0x03 };
    uint8_t caps_out[HOT_WIRE_CAPS_SZ], caps_in[HOT_WIRE_CAPS_SZ];
    uint8_t frame[512];
    hot_word_as rec;
    size_t n = 0;
    const uint8_t pingbin[] = { 0x00, 0xff, 0x10, 0x80 }; /* binary payload opacity */
    snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
    snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
    argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--era"; argv[6]=(char *)"0"; argv[7]=NULL;
    pid=spawn_proxy(argv,&errfd); check("e2e v3: spawned", pid>0); if(pid<=0){close(peer_l);return;}
    pfd=accept(peer_l,NULL,NULL); close(peer_l);
    for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();}
    if(cfd<0||pfd<0){ if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); close(errfd); wait_exit(pid); return; }
    /* HELLO v3..3 */
    check_rc("e2e v3: send hello", send_all(cfd, hello3, 4), 0);
    check_rc("e2e v3: recv hello", recv_all(cfd, buf, 4), 0);
    check_bytes("e2e v3: server hello v2..3", buf, ((const uint8_t[]){'H','I',2,3}), 4);
    /* CAPS: proxy offers level=2 be=1 */
    check_rc("e2e v3: recv caps", recv_all(cfd, caps_in, HOT_WIRE_CAPS_SZ), 0);
    {
        uint8_t lvl=0, be=0;
        check_rc("e2e v3: decode caps", hot_wire_caps_decode(caps_in, HOT_WIRE_CAPS_SZ, &lvl, &be), 0);
        check("e2e v3: proxy offers level 2", lvl == 2);
        check("e2e v3: proxy offers be=1", be == 1);
    }
    /* client accepts level=2 be=0 (LE) */
    check_rc("e2e v3: encode client caps", hot_wire_caps_encode(caps_out, sizeof caps_out, 2, 0, &n), 0);
    check_rc("e2e v3: send caps", send_all(cfd, caps_out, n), 0);

    /* send v3 frame with nonzero fraction (ns=123) and binary payload */
    memset(&rec, 0, sizeof rec);
    rec.w = hot_from_64(100); /* 100 seconds */
    rec.ns = 123; /* nonzero -> frac-dropped */
    rec.as = 0;
    check_rc("e2e v3: encode frame", hot_wire_v3_encode_as(frame, sizeof frame, &rec, 2, 0, pingbin, sizeof pingbin, &n), 0);
    check_rc("e2e v3: send frame", send_all(cfd, frame, n), 0);

    /* peer receives L4 with floored seconds (100) and same binary payload */
    check_rc("e2e v3: recv l4 hdr+payload", recv_all(pfd, buf, HOT_L4_HDR_SZ + sizeof pingbin), 0);
    {
        const uint8_t want[] = { 'L','4', 100,0,0,0, 0x04,0x00, 0x00,0xff,0x10,0x80 };
        check_bytes("e2e v3: L4 has floored seconds + opaque binary payload", buf, want, sizeof want);
    }
    /* peer replies */
    {
        const uint8_t rep[] = { 'L','4', 50,0,0,0, 0x04,0x00, 0xde,0xad,0xbe,0xef };
        check_rc("e2e v3: send l4 reply", send_all(pfd, rep, sizeof rep), 0);
    }
    /* client gets v3 response frame (level 2, be=0) with zero fraction */
    check_rc("e2e v3: recv resp hdr", recv_all(cfd, buf, 5), 0);
    {
        uint16_t fl = (uint16_t)(buf[2] | ((uint16_t)buf[3] << 8));
        size_t body = HOT_WIRE_HDR_V3 + (8 + 4*2) + fl; /* hdr+rec+payload */
        check("e2e v3: resp magic H3", buf[0]=='H' && buf[1]=='3');
        check("e2e v3: resp payload len 4", fl == 4);
        check_rc("e2e v3: recv resp rest", recv_all(cfd, buf + 5, body - 5), 0);
        {
            hot_word_as out; const uint8_t *pl=NULL; uint16_t pln=0;
            check_rc("e2e v3: decode resp", hot_wire_v3_decode_as(buf, body, 2, 0, &out, &pl, &pln), 0);
            check("e2e v3: zero fraction in response (P10)", hot_word_as_fraction(&out) == 0 && out.as == 0);
            check("e2e v3: seconds 50 tagged era0", hot_word_as_seconds(&out) == 50 && hot_is_compat(out.w));
            check("e2e v3: binary payload round-trip", pln==4 && memcmp(pl, "\xde\xad\xbe\xef", 4)==0);
        }
    }
    close(cfd); close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e v3: exit 0", wait_exit(pid), 0);
    check("e2e v3: session audit", strstr(errbuf, "hotproxy: session v3 level=2 be=0\n") != NULL);
    check("e2e v3: frac-dropped logged", strstr(errbuf, "policy=error frac-dropped\n") != NULL);
    check("e2e v3: p2c logged", strstr(errbuf, "hotproxy: p2c in=50 out=50 era=0 tagged\n") != NULL);
}

static void e2e_anchored_window(void)
{
    /* anchored --window resolves a now-crafted peer reply */
    uint16_t pport = pick_port(), lport = pick_port();
    int peer_l = listen_local(pport);
    char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64];
    char *argv[16]; int errfd=-1,pfd=-1,cfd=-1; pid_t pid; char errbuf[2048]; uint8_t buf[256];
    const uint8_t hello2[4] = { 'H','I', 0x02, 0x02 };
    /* client sends a representable request (100s) */
    const uint8_t req[] = { 'H','2', 0x04,0x00, 0x00, 100,0,0,0, 0x00,0x00,0x00,0x00, 'p','o','n','g' };
    int64_t now_s;
    uint8_t l4rep[12];
    char want[128];
    time_t now = time(NULL);
    now_s = (int64_t)now;
    if (now_s <= 0 || now_s > (int64_t)INT32_MAX) { check("e2e anchor: now in range", 0); close(peer_l); return; }
    /* peer replies with epoch = now (LE) */
    l4rep[0]='L'; l4rep[1]='4';
    l4rep[2]=(uint8_t)((uint32_t)now_s & 0xff);
    l4rep[3]=(uint8_t)(((uint32_t)now_s >> 8) & 0xff);
    l4rep[4]=(uint8_t)(((uint32_t)now_s >> 16) & 0xff);
    l4rep[5]=(uint8_t)(((uint32_t)now_s >> 24) & 0xff);
    l4rep[6]=4; l4rep[7]=0; memcpy(l4rep+8, "ping", 4);

    snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
    snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
    argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--window"; argv[6]=(char *)"3600"; argv[7]=NULL;
    pid=spawn_proxy(argv,&errfd); check("e2e anchor: spawned", pid>0); if(pid<=0){close(peer_l);return;}
    pfd=accept(peer_l,NULL,NULL); close(peer_l);
    for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();}
    if(cfd<0||pfd<0){ if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); close(errfd); wait_exit(pid); return; }
    send_all(cfd, hello2, 4); recv_all(cfd, buf, 4);
    send_all(cfd, req, sizeof req);
    recv_all(pfd, buf, 12); /* consume request */
    send_all(pfd, l4rep, sizeof l4rep);
    recv_all(cfd, buf, 17);
    close(cfd); close(pfd);
    read_all_fd(errfd, errbuf, sizeof errbuf); close(errfd);
    check_rc("e2e anchor: exit 0", wait_exit(pid), 0);
    snprintf(want, sizeof want, "hotproxy: p2c in=%lld out=%lld era=0 tagged\n", (long long)now_s, (long long)now_s);
    check("e2e anchor: peer reply resolved within window", strstr(errbuf, want) != NULL);
}

static void e2e_determinism(void)
{
    /* same scripted transaction twice -> identical audit lines and frames */
    char err1[2048], err2[2048];
    uint8_t frame1[64], frame2[64];
    int ok1=0, ok2=0;
    /* run 1 */
    {
        uint16_t pport = pick_port(), lport = pick_port(); int peer_l = listen_local(pport);
        char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64]; char *argv[16];
        int errfd=-1,pfd=-1,cfd=-1; pid_t pid;
        const uint8_t hello2[4]={'H','I',2,2};
        const uint8_t req[]={'H','2',4,0,0, 5,0,0,0x80, 0,0,0,0, 'p','o','n','g'};
        const uint8_t l4rep[]={'L','4', 4,0x3c,0xe9,0x6a, 4,0, 'p','i','n','g'};
        snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
        snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
        argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--era"; argv[6]=(char *)"0"; argv[7]=(char *)"--out-policy"; argv[8]=(char *)"saturate"; argv[9]=NULL;
        pid=spawn_proxy(argv,&errfd);
        pfd=accept(peer_l,NULL,NULL); close(peer_l);
        for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();} 
        if(pid>0&&pfd>=0&&cfd>=0){
            send_all(cfd,hello2,4); recv_all(cfd,frame1,4);
            send_all(cfd,req,sizeof req); recv_all(pfd,frame1,12); /* consume l4 */
            send_all(pfd,l4rep,sizeof l4rep); recv_all(cfd,frame1,17); /* resp v2 frame */
            close(cfd); close(pfd); read_all_fd(errfd,err1,sizeof err1); close(errfd);
            ok1 = (wait_exit(pid)==0);
        } else { if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); if(errfd>=0)close(errfd); if(pid>0)wait_exit(pid); err1[0]=0; }
    }
    /* run 2 */
    {
        uint16_t pport = pick_port(), lport = pick_port(); int peer_l = listen_local(pport);
        char pport_s[16], lport_s[16], peer_arg[64], listen_arg[64]; char *argv[16];
        int errfd=-1,pfd=-1,cfd=-1; pid_t pid;
        const uint8_t hello2[4]={'H','I',2,2};
        const uint8_t req[]={'H','2',4,0,0, 5,0,0,0x80, 0,0,0,0, 'p','o','n','g'};
        const uint8_t l4rep[]={'L','4', 4,0x3c,0xe9,0x6a, 4,0, 'p','i','n','g'};
        snprintf(pport_s,sizeof pport_s,"%u",(unsigned)pport); snprintf(lport_s,sizeof lport_s,"%u",(unsigned)lport);
        snprintf(peer_arg,sizeof peer_arg,"127.0.0.1:%s",pport_s); snprintf(listen_arg,sizeof listen_arg,"127.0.0.1:%s",lport_s);
        argv[0]=(char*)proxy_bin(); argv[1]=(char *)"--listen"; argv[2]=listen_arg; argv[3]=(char *)"--peer"; argv[4]=peer_arg; argv[5]=(char *)"--era"; argv[6]=(char *)"0"; argv[7]=(char *)"--out-policy"; argv[8]=(char *)"saturate"; argv[9]=NULL;
        pid=spawn_proxy(argv,&errfd);
        pfd=accept(peer_l,NULL,NULL); close(peer_l);
        for(int i=0;i<100&&cfd<0;i++){cfd=connect_local(lport); if(cfd<0) msleep10();} 
        if(pid>0&&pfd>=0&&cfd>=0){
            send_all(cfd,hello2,4); recv_all(cfd,frame2,4);
            send_all(cfd,req,sizeof req); recv_all(pfd,frame2,12);
            send_all(pfd,l4rep,sizeof l4rep); recv_all(cfd,frame2,17);
            close(cfd); close(pfd); read_all_fd(errfd,err2,sizeof err2); close(errfd);
            ok2 = (wait_exit(pid)==0);
        } else { if(cfd>=0)close(cfd); if(pfd>=0)close(pfd); if(errfd>=0)close(errfd); if(pid>0)wait_exit(pid); err2[0]=0; }
    }
    check("e2e det: run1 ok", ok1);
    check("e2e det: run2 ok", ok2);
    check("e2e det: audit lines identical (P7)", strcmp(err1, err2) == 0);
    check("e2e det: response frames identical", memcmp(frame1, frame2, 17) == 0);
}



int main(void)
{
    uint8_t buf[64];
    size_t n;
    char line[128];

    puts("== L4 codec (P9) ==");
    check_rc("encode saturate frame",
             hot_l4_encode(buf, sizeof buf, 2147483647,
                           (const uint8_t *)"pong", 4, &n), 0);
    check("saturate frame byte-exact (E3)",
          n == sizeof E3_L4 && bytes_eq(buf, n, E3_L4, sizeof E3_L4));
    check_rc("encode wrap frame",
             hot_l4_encode(buf, sizeof buf, -2147483643,
                           (const uint8_t *)"pong", 4, &n), 0);
    check("wrap frame byte-exact (E4: -2147483643 = 1901 date)",
          n == sizeof E4_L4 && bytes_eq(buf, n, E4_L4, sizeof E4_L4));
    check_rc("encode E1 reply frame",
             hot_l4_encode(buf, sizeof buf, E1_EPOCH,
                           (const uint8_t *)"ping", 4, &n), 0);
    check("E1 reply frame byte-exact",
          n == sizeof E1_L4 && bytes_eq(buf, n, E1_L4, sizeof E1_L4));

    int32_t ep;
    const uint8_t *pl;
    uint16_t pln;

    check_rc("decode round-trip",
             hot_l4_decode(E4_L4, sizeof E4_L4, &ep, &pl, &pln), 0);
    check("decoded epoch -2147483643, payload pong",
          ep == -2147483643 && pln == 4 && memcmp(pl, "pong", 4) == 0);
    check_rc("decode negative epoch (pre-1970 arrives signed)",
             hot_l4_decode(E1_L4, sizeof E1_L4, &ep, &pl, &pln), 0);
    check("E1 decodes to 1793670148 / ping",
          ep == E1_EPOCH && pln == 4 && memcmp(pl, "ping", 4) == 0);

    buf[0] = 'X';
    check_rc("bad magic -> malformed",
             hot_l4_decode(buf, 12, &ep, &pl, &pln), HOT_EMALFORMED);
    check_rc("short buffer -> malformed",
             hot_l4_decode(E1_L4, 7, &ep, &pl, &pln), HOT_EMALFORMED);
    check_rc("lying length -> malformed (P9)",
             hot_l4_decode(E1_L4, 11, &ep, &pl, &pln), HOT_EMALFORMED);
    check_rc("encode cap too small -> ENOSPC",
             hot_l4_encode(buf, 11, 0, (const uint8_t *)"ping", 4, &n),
             HOT_ENOSPC);

    puts("== era modes (P3) ==");
    struct hot_proxy_era m;
    hot_time_t w;

    m.kind = HOT_PROXY_ERA_FIXED;
    m.era = 0;
    check_rc("fixed era 0 of E1 epoch",
             hot_proxy_legacy_to_word(E1_EPOCH, &m, 0, &w), 0);
    check("word 0x800000006AE93C04, tagged (P2: always tagged)",
          w == E1_WORD && hot_is_compat(w));
    m.era = 1;
    check_rc("fixed era 1 of 5",
             hot_proxy_legacy_to_word(5, &m, 0, &w), 0);
    check("word 0x8000000100000005, seconds 4294967301",
          w == UINT64_C(0x8000000100000005) && hot_seconds(w) == 4294967301);

    m.kind = HOT_PROXY_ERA_BOUNDED;
    m.lower = 0;
    m.upper = 8589934592LL; /* 2^33: era0(100)=100 and era1(100) both fit */
    check_rc("bounded ambiguity (E5)",
             hot_proxy_legacy_to_word(100, &m, 0, &w), HOT_EAMBIGUOUS);
    m.upper = 200;
    check_rc("bounded ok: 100 in [0,200] -> era 0",
             hot_proxy_legacy_to_word(100, &m, 0, &w), 0);
    check("era 0, seconds 100, tagged",
          hot_era_of(w) == 0 && hot_seconds(w) == 100 && hot_is_compat(w));
    m.lower = 2000;
    m.upper = 3000;
    check_rc("out of bounds entirely -> ambiguous refusal",
             hot_proxy_legacy_to_word(100, &m, 0, &w), HOT_EAMBIGUOUS);

    m.kind = HOT_PROXY_ERA_ANCHOR;
    m.window = 60;
    check_rc("anchored: now-30 within [now-60, now+60]",
             hot_proxy_legacy_to_word(E1_EPOCH - 30, &m, E1_EPOCH, &w), 0);
    check("anchored resolves era 0",
          hot_era_of(w) == 0 && hot_seconds(w) == E1_EPOCH - 30);
    check_rc("anchored: far value refused",
             hot_proxy_legacy_to_word(100, &m, E1_EPOCH, &w),
             HOT_EAMBIGUOUS);
    m.window = 0;
    check_rc("anchor window must be > 0",
             hot_proxy_legacy_to_word(100, &m, E1_EPOCH, &w),
             HOT_EMALFORMED);

    puts("== output policies (P4) ==");
    hot_time_t in = hot_from_64((int64_t)WRAP_IN);

    check_rc("error policy refuses past-the-wrap (E2)",
             hot_proxy_word_to_legacy(in, HOT_PROXY_OUT_ERROR, &ep),
             HOT_ERANGE);
    check_rc("saturate clamps to INT32_MAX (E3)",
             hot_proxy_word_to_legacy(in, HOT_PROXY_OUT_SATURATE, &ep), 0);
    check("saturated out 2147483647", ep == 2147483647);
    check_rc("wrap truncates (E4)",
             hot_proxy_word_to_legacy(in, HOT_PROXY_OUT_WRAP, &ep), 0);
    check("wrapped out -2147483643 (legacy peer sees 1901)", ep == -2147483643);

    hot_time_t tw = hot_from_32(E1_EPOCH, 0);

    check_rc("representable tagged word crosses under any policy",
             hot_proxy_word_to_legacy(tw, HOT_PROXY_OUT_ERROR, &ep), 0);
    check("round-trips to the original legacy value", ep == E1_EPOCH);

    /* the seconds form (P4): v3 deep-past records carry their own
     * seconds view and must not go through hot_seconds */
    check_rc("seconds form: deep-past magnitude refuses under error",
             hot_proxy_seconds_to_legacy(INT64_C(-4294967296),
                                         HOT_PROXY_OUT_ERROR, &ep),
             HOT_ERANGE);
    check_rc("seconds form: saturate clamps far past",
             hot_proxy_seconds_to_legacy(INT64_C(4294967296),
                                         HOT_PROXY_OUT_SATURATE, &ep), 0);
    check("seconds form: saturated out INT32_MAX", ep == INT32_MAX);
    check_rc("seconds form: wrap of 2^31+5",
             hot_proxy_seconds_to_legacy((int64_t)WRAP_IN,
                                         HOT_PROXY_OUT_WRAP, &ep), 0);
    check("seconds form: wrapped out -2147483643", ep == -2147483643);
    check_rc("seconds form: bad policy -> malformed",
             hot_proxy_seconds_to_legacy(0,
                                         (enum hot_proxy_out_policy)99, &ep),
             HOT_EMALFORMED);

    puts("== audit lines (P7) ==");
    check_rc("session v2 line",
             hot_proxy_log_session(line, sizeof line, 2, 0, 0), 0);
    check_line("session v2 byte-exact", line, "hotproxy: session v2\n");
    check_rc("session v3 line",
             hot_proxy_log_session(line, sizeof line, 3, 2, 1), 0);
    check_line("session v3 byte-exact", line,
               "hotproxy: session v3 level=2 be=1\n");
    check_rc("session refusal line",
             hot_proxy_log_session_refused(line, sizeof line), 0);
    check_line("session refused=version byte-exact (P6)",
               line, "hotproxy: session refused=version\n");
    check_rc("bad session version -> malformed",
             hot_proxy_log_session(line, sizeof line, 1, 0, 0),
             HOT_EMALFORMED);

    check_rc("p2c line", hot_proxy_log_p2c(line, sizeof line, E1_EPOCH,
                                           E1_EPOCH, 0), 0);
    check_line("p2c byte-exact (E1)", line,
               "hotproxy: p2c in=1793670148 out=1793670148 era=0 tagged\n");
    check_rc("c2p line",
             hot_proxy_log_c2p(line, sizeof line, (int64_t)WRAP_IN,
                               2147483647, HOT_PROXY_P_SATURATE, 0), 0);
    check_line("c2p saturate byte-exact (E3)", line,
               "hotproxy: c2p in=2147483653 out=2147483647 "
               "policy=saturate\n");
    check_rc("c2p wrap line",
             hot_proxy_log_c2p(line, sizeof line, (int64_t)WRAP_IN,
                               -2147483643, HOT_PROXY_P_WRAP, 0), 0);
    check_line("c2p wrap byte-exact (E4)", line,
               "hotproxy: c2p in=2147483653 out=-2147483643 "
               "policy=wrap\n");
    check_rc("c2p frac-dropped line",
              hot_proxy_log_c2p(line, sizeof line, (int64_t)WRAP_IN,
                                2147483647, HOT_PROXY_P_SATURATE, 1), 0);
    check_line("c2p frac-dropped byte-exact (P10)", line,
                "hotproxy: c2p in=2147483653 out=2147483647 "
                "policy=saturate frac-dropped\n");
    check_rc("c2p error-policy line",
             hot_proxy_log_c2p(line, sizeof line, E1_EPOCH, E1_EPOCH,
                               HOT_PROXY_P_ERROR, 0), 0);
    check_line("c2p error byte-exact (in-range crossing, P7)",
               line,
               "hotproxy: c2p in=1793670148 out=1793670148 policy=error\n");
    check_rc("refused range line",
             hot_proxy_log_refused(line, sizeof line, HOT_PROXY_D_C2P,
                                   (int64_t)WRAP_IN, HOT_PROXY_R_RANGE), 0);
    check_line("refused=range byte-exact (E2)", line,
               "hotproxy: c2p in=2147483653 refused=range\n");
    check_rc("refused ambiguous line",
             hot_proxy_log_refused(line, sizeof line, HOT_PROXY_D_P2C, 100,
                                   HOT_PROXY_R_AMBIGUOUS), 0);
    check_line("refused=ambiguous byte-exact (E5)", line,
               "hotproxy: p2c in=100 refused=ambiguous\n");
    check_rc("tiny buffer -> ENOSPC",
             hot_proxy_log_p2c(line, 8, E1_EPOCH, E1_EPOCH, 0), HOT_ENOSPC);

    puts("== end-to-end (T19, docs/13) ==");
    e2e_worked_saturate();
    e2e_error_refusal();
    e2e_wrap();
    e2e_v1_refusal();
    e2e_bounded_ambiguity();
    e2e_malformed_l4();
    e2e_truncated_wire();
    e2e_v3_frac_dropped();
    e2e_anchored_window();
    e2e_determinism();

    printf("%s: %d failures / %d checks\n",
           fails ? "TEST FAILED" : "TEST PASSED", fails, checks);
    return fails != 0;
}
