<!-- Copyright 2026 ByteWheel -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# HOT — Stage 9 post-GA retirement

Stage 9 retires compatibility surfaces after GA once monitoring (G3,
docs/14) shows no unexpected compat activity. It must complete before
the 2037-01-01 milestone (docs/00, docs/05).

## Preconditions

- Stage 8 GA monitoring armed and stable (no unexplained compat
  activation, no unresolved EAMBIGUOUS incidents).
- `hotmanifest --strict` clean for all managed artifact trees.
- No v1-only peers remain except those behind an explicit F4 proxy
  with documented owner, policy, and audit sink.

## Retirement sequence

1. **v1 wire endpoints** — disable v1 negotiation on listeners; require
   v2+ (v3 where extensions needed). Any v1-only peer becomes a contain
   (F4 proxy) or replace decision; never silently accept.
2. **Legacy writers** — remove/replace producers that emit compat-tagged
   words post-GA. Compat-tagged words from post-GA writers are a G3
   incident until retired.
3. **Legacy binaries/artifacts** — retire or rebuild remaining 32-bit-time
   artifacts identified by `hotmanifest` (A4/C1). Unsigned/unknown
   artifacts remain blocked, not assumed clean.
4. **Storage readers keep compatibility** — HOT-tagged/legacy-readable
   formats remain readable (docs/05: "reader is never removed, only
   writers are"). Era state becomes read-mostly.
5. **Proxy sunset** — retire F4 proxies only when the contained peer is
   replaced or decommissioned; keep audit evidence.

## Evidence

- `hotmanifest --strict` reports for retired trees (before/after).
- G3 dashboard shows zero compat activations / zero post-GA tagged writes.
- GameDay (T1) still passes on representative systems.
- Release note names retired endpoints/binaries and their replacements.

## Do not

- Do not remove legacy readers.
- Do not guess era during cleanup.
- Do not silently widen/normalize timestamps in place without
  verify-then-commit + backup (docs/09 rules apply).
