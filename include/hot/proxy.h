/*
 * Copyright 2026 ByteWheel
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef HOT_PROXY_H
#define HOT_PROXY_H

#include <stddef.h>
#include <stdint.h>

#include "hot/time.h"

/* docs/13-translating-proxy.md (stage 6, F4). Dual-use: the pure
 * translation core compiled into tools/hotproxy and into the T19 rig
 * (the kmod/hot_time_core.c pattern); only the socket relay and CLI
 * live in the tool proper. */

/* P3: era resolution modes — exactly one per run, never a guess */
enum hot_proxy_era_kind {
    HOT_PROXY_ERA_FIXED,    /* --era N: every inbound value is era N */
    HOT_PROXY_ERA_BOUNDED,  /* --lower A --upper B: inclusive bounds */
    HOT_PROXY_ERA_ANCHOR    /* --window S: [now - S, now + S] */
};

struct hot_proxy_era {
    enum hot_proxy_era_kind kind;
    uint32_t era;           /* FIXED */
    int64_t lower;          /* BOUNDED (inclusive) */
    int64_t upper;          /* BOUNDED (inclusive) */
    int64_t window;         /* ANCHOR: must be > 0 */
};

/* P4: HOT -> legacy output policies (hot_to_32 under the hood) */
enum hot_proxy_out_policy {
    HOT_PROXY_OUT_ERROR,    /* default: unrepresentable -> refusal */
    HOT_PROXY_OUT_SATURATE, /* clamp to INT32_MIN/INT32_MAX, logged */
    HOT_PROXY_OUT_WRAP      /* legacy truncation; G3 event post-wrap */
};

/* L4 demo protocol (docs/13, normative layout):
 * 0..1 magic "L4", 2..5 epoch int32 LE, 6..7 payload len u16 LE,
 * 8.. payload. */
#define HOT_L4_MAGIC0 ((uint8_t)'L')
#define HOT_L4_MAGIC1 ((uint8_t)'4')
#define HOT_L4_HDR_SZ  ((size_t)8)

int hot_l4_encode(uint8_t *buf, size_t cap, int32_t epoch,
                  const uint8_t *payload, uint16_t len, size_t *out);
int hot_l4_decode(const uint8_t *buf, size_t cap, int32_t *epoch,
                  const uint8_t **payload, uint16_t *len);

/* P2/P3: legacy value -> tagged word under the declared era mode.
 * now (wall-clock seconds) is read only by ANCHOR. Returns 0, or
 * -HOT_EAMBIGUOUS (mode refusal: no era, or more than one, inside
 * the mode's bounds), -HOT_EMALFORMED (NULL mode, bad ANCHOR
 * window). The output is always tagged (Q2). */
int hot_proxy_legacy_to_word(int32_t legacy,
                             const struct hot_proxy_era *mode,
                             int64_t now, hot_time_t *word);

/* P4: HOT word -> legacy value under the operator policy. Returns 0,
 * or -HOT_ERANGE (ERROR policy, unrepresentable true time),
 * -HOT_EMALFORMED (bad policy value). */
int hot_proxy_word_to_legacy(hot_time_t word,
                             enum hot_proxy_out_policy policy,
                             int32_t *legacy);

/* P4, seconds form: the same policy over an already-decoded true
 * time. v3 records carry their own seconds view (deep-past words
 * MUST NOT go through hot_seconds), so the relay translates from
 * seconds; the word form above is the v2 path. */
int hot_proxy_seconds_to_legacy(int64_t seconds,
                                enum hot_proxy_out_policy policy,
                                int32_t *legacy);

/* P7: audit lines — one '\n'-terminated line into buf; the grammar
 * is normative (docs/13). Returns 0, or -HOT_ENOSPC. */
int hot_proxy_log_session(char *buf, size_t cap, unsigned ver,
                          unsigned level, unsigned be);
int hot_proxy_log_session_refused(char *buf, size_t cap);
int hot_proxy_log_p2c(char *buf, size_t cap, int32_t in, int64_t out,
                      uint32_t era);
int hot_proxy_log_c2p(char *buf, size_t cap, int64_t in, int32_t out,
                      const char *policy, int frac_dropped);
int hot_proxy_log_refused(char *buf, size_t cap, const char *dir,
                          int64_t in, const char *reason);

/* normative spellings (docs/13 audit grammar) */
#define HOT_PROXY_D_P2C       "p2c"
#define HOT_PROXY_D_C2P       "c2p"
#define HOT_PROXY_P_ERROR     "error"
#define HOT_PROXY_P_SATURATE  "saturate"
#define HOT_PROXY_P_WRAP      "wrap"
#define HOT_PROXY_R_AMBIGUOUS "ambiguous"
#define HOT_PROXY_R_RANGE     "range"
#define HOT_PROXY_R_MALFORMED "malformed"
#define HOT_PROXY_R_VERSION   "version"

#endif
