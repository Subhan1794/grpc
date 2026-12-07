# PR PACK — L1205-C1: PH2 server never enforces client deadlines or max_connection_age (ISSUE-REPORT, NO DIFF — MEDIUM)

**Status: LIVE-VERIFIED MEDIUM (wheel-only), ISSUE-CANDIDATE. No diff —
the fix is feature-sized work in the v3 (PH2) transport, not a small
guard; a blind source-level diff cannot be responsibly produced
without building and testing the new transport in-sandbox (no C++
build here). File as an ISSUE (parent decides), or hold. Do NOT file
as a PR. A fresh GitHub API dup screen must run immediately before
filing (§8).**

- Candidate: L1205-C1 (lane L1205, legs A1b + A2b/age + A2c). Lane note
  `lanes/L1205/NOTE-L1205-compression-37.md` (note SHA256
  `4e7b7c40079ca21428a957c29d2173e93edbab3f5967d194ee9b5be8ac4df0c2`,
  verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel, raw-H2 legs over [::1] + real
  grpcio legs over UDS. Evidence: `lanes/L1205/logs/l1205_A1b_ph2*_run*.log`
  (15 cases × ph2 0/1 × run1/run2, 60 RESULTs),
  `logs/l1205_A2b_age_run*.log` (2 × 70 s holds),
  `logs/l1205_A2c_*_run*.log` (4 × 45 s holds); harnesses
  `l1205_a1b.py`, `l1205_a2b.py`, `l1205_a2c.py`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`.
- No diff exists for this item. This pack is the issue report.

## Proposed issue title

`[ph2_server] PH2 server ignores client deadlines (grpc-timeout) and max_connection_age`

## 1. Issue

With `GRPC_EXPERIMENTS=ph2_server`, the server NEVER enforces the
`grpc-timeout` deadline — not even an already-expired one (0S/0n),
and not a 1 s deadline on a 5 s handler (runs to completion, answers
0 at ~5.1 s). The legacy server answers the identical calls with
status 4 DEADLINE EXCEEDED (immediately for zero timeouts; sleep-1S
at 1.04–1.09 s).

| case | PH2 run1 / run2 | legacy run1 / run2 |
|---|---|---|
| unary 0S | 0, 0.04 / 0, 0.01 s | 4, 0.09 / 4, 0.06 s |
| unary 0n / 1n / 1u | 0 | 4 (immediate) |
| sleep 1S (5 s handler) | 0, 5.11 / 0, 5.09 s | 4, 1.09 / 4, 1.04 s |
| sleep 0S / 100u | 0, 5.09 / 0, 5.05 s | 4, 0.00 / 4, 0.01 s |

Sibling: `grpc.max_connection_age_ms=30000` closes legacy connections
(EOF by ~30–35 s, within the ±10% jitter) but PH2 connections stay
open past 70 s (hung) and past 45 s (idle) — the connection is never
reaped.

## 2. Root cause (pinned firsthand at HEAD 507a9537)

Two halves, same theme ("PH2 ignores server-side lifetime controls"):

1. **Deadline half — the v3 transport never reads `grpc-timeout`.**
   `GrpcTimeoutMetadata()` is read only in the legacy transport
   (`src/core/ext/transport/chttp2/transport/chttp2_transport.cc:1632,
   1927, 1932` — client side). The PH2 server transport
   (`src/core/ext/transport/chttp2/transport/http2_server_transport.cc`,
   `http2_server_transport.h`) contains no `grpc-timeout` /
   `GrpcTimeoutMetadata` handling and no per-call deadline timer —
   the only timeouts in the file are ping, settings and GOAWAY-send
   timeouts. The deadline metadata arrives on the wire and is simply
   never converted into a call deadline. (The `deadline_` in
   `chttp2_server.cc:147` is the CONNECTION/HANDSHAKE deadline, not
   a per-call deadline.)
2. **Max-age half — the enforcement filter is V2-only.**
   `LegacyMaxAgeFilter`
   (`src/core/ext/filters/channel_idle/legacy_channel_idle_filter.cc:79-130,
   :296-312`) enforces max_connection_age/idle/grace; its own comment
   says the filter "will be removed when call-v3 is fully enabled" and
   it needs the deprecated channel-stack access to send GOAWAY. The
   PH2 (v3) server stack does not run it.

## 3. Impact

Peer-triggerable resource hold: deadlines are the standard
backpressure/cancellation mechanism; under PH2 a slow handler runs
to completion regardless of the client's stated deadline, holding
server resources past the point the client has given up, and
connections are never age-reaped, so a client (or many clients) can
hold server work indefinitely past the point it asked to stop. No
crash, no cross-stream impact (good streams answer normally
alongside hung ones — A2: good streams OK at 60 s and 120 s), bounded
by ~1.2 KiB/stream RSS (A2 run1: +36 KiB over 30 hung streams).
Severity MEDIUM: same class as L186-C4 / C-L205-1 (a PH2 transport
differential that removes a server-side guard).

## 4. Why Medium, not High / not Low

- Not High: no crash, no hang of the connection (good streams answer
  normally), no data corruption, no auth boundary; the harm is
  resource hold past a deadline, bounded per-stream (~1.2 KiB).
- Not Low: the guard removal is total (no deadline is ever enforced,
  not even an already-expired one), it is peer-triggerable (any
  client sends a slow RPC), and it removes the standard
  backpressure mechanism on the new default transport path.

## 5. Fix (NOT attempted — feature-sized, see below)

A fix needs, at minimum: (a) in `Http2ServerTransport`, parse
`GrpcTimeoutMetadata` from incoming request headers, convert it to a
per-call deadline, and arm a timer that fails the call with
DEADLINE EXCEEDED (the legacy transport's deadline path is the
reference); (b) a v3 equivalent of max-connection-age enforcement
(the LegacyMaxAgeFilter cannot simply be registered on the v3 stack
— it needs deprecated channel-stack access to send GOAWAY). Both are
feature-sized changes in the new promise-based transport. No
minimal guard exists: there is no existing deadline plumbing in the
v3 server transport to hook into. **A source-level diff was NOT
built** — writing one blind, without compiling the C++ core or
running the PH2 transport, would be irresponsible for this surface.
The issue should go to the maintainers as a missing-feature bug
with the live differential evidence attached.

## 6. Tests

None in this pack (no diff). The lane's live legs are the
regression evidence: A1b 15 cases × ph2 0/1 × run1/run2 (60
RESULTs), A2b age 2 × 70 s, A2c 4 × 45 s. A maintainer fix must add
a PH2 server test asserting a 0S/1S deadline fails DEADLINE
EXCEEDED and a max-age connection closes at ~30 s.

## 7. Relationship to earlier reports

- **#34547 / #40633 — related-but-distinct (client-side).** Cite
  #34547 in the issue as related-but-distinct: client-side
  service-config timeouts, not server-side enforcement. (Lane
  screen; see §8.)
- **#31733 — legacy GOAWAY on max age; #21327 — legacy max-age
  crash.** Both legacy-transport, distinct from the PH2 missing
  enforcement.
- **Row 489 (L293-C1 family) — same transport, different defect.**
  The PH2 typed-metadata-parse hang family (13 new shapes folded
  in this lane: -bin ×4, grpc-timeout ×5, dup headers ×4) is a
  hang on unparseable metadata; L1205-C1 is the absence of deadline
  enforcement on well-formed requests. Do not fold.
- **L1205-C2 / L1205-C3 (Lows, same lane) — separate.** Bitset-string
  silently ignored (C2) and defalgo-99 fallback-to-none (C3) are
  config footguns in the compression filter; sheet-only, no PR.
- **R-L1205-4 open threads (not this issue):** (a) whether the PH2
  CLIENT also ignores deadlines (not isolated — the raw-H2 client
  has no deadline logic); (b) `max_connection_idle_ms` under PH2
  (same V2-only filter — predicted ignored, untested); (c) the
  RST_STREAM(NO_ERROR) on the good stream in the 100-hung runs
  (reproduced twice, outcome-neutral).

## 8. Dup screen

**RUN FRESH by this worker, 2026-12-07 ~16:xx PKT, GitHub API
`search/issues`, repo `grpc/grpc`. CLEAN — no duplicate. Re-run
immediately before filing.**

Search queries (all `repo:grpc/grpc`, `per_page=10`); raw JSONs in
`dup-screens/2026-12-07/l1205-*-mcp.json` (MCP `search_issues` via
`github call-read-tool` — the unauthenticated curl route died with
egress timeouts, so the screen ran over the MCP route, same GitHub
API):

| Query | Total | Hits |
|---|---|---|
| `ph2 server ignores client deadline grpc-timeout` | 212 | Closest #34547 "RPC timeout set via service config is off by ~1s" (open — CLIENT-side service-config timeout, not server enforcement); #40633 "[Python] grpc.service_config timeout causing DEADLINE_EXCEEDED error too early" (open — client-side); #35211 "When server DNS name cannot be resolved, PHP client hangs forever, ignores deadline" (open — client-side DNS hang); #30391 "Python gRPC server silently ignores dropped connection" (open — different). None is a PH2 server ignoring grpc-timeout. |
| `ph2 max_connection_age connection never closed` | 16 | Closest #31733 "See goaway errors in Ruby client when enabling max_connection_age_ms from server side" (open — client-side GOAWAY errors, not PH2 ignoring the setting); #26703 "Make remaining connection age duration available to handlers" (open — feature request). Rest: closed server-socket CLOSE_WAIT/keepalive issues. None is PH2 ignoring max_connection_age. |
| `http2 server transport deadline not enforced` | 41 | Closest #35211 (above, client-side); #28434 "Deadline not work properly for client with communication via stream" (closed — client-side); #11725 "Unary RPC received by server after 10 seconds after client side deadline exceeds" (open — a late-receipt report on an unspecified transport, not systematic PH2 non-enforcement); #43012 (closed, decompression cap — different). None matches. |
| own open PRs (`author:Subhan1794 type:pr state:open`) | 76 | Same fresh curl result as the L1155 screen (`l1155-own-prs.json`, same day): all 76 titles scanned; only #44148 (lying-`len()` — different site) and #44095 (xDS redaction — different) flag the family keywords. None matches. (The MCP re-query of this filter returned the 3 open issues instead — the MCP filter is unreliable here; the curl cross-check stands.) |
| own open issues (`author:Subhan1794 type:issue state:open`) | 3 | #44099 / #44129 / #44130 — all PH2. None matches. |

Lane-era screen (2026-12-06, `dup/DUP-L1205-C1-ph2-deadline-maxage.md`
+ `dup_ph2_deadline_raw.json` / `dup_ph2_maxage_raw.json` /
`dup_ph2_timeout_raw.json`) was also CLEAN; the screen above
re-runs it fresh. Closest hits ruled out firsthand in the lane
screen: #34547 / #40633 (client-side service-config timeouts),
#35211 (PHP client DNS hang), #30391 (dropped connection), #31733
(legacy GOAWAY on max age), #21327 (legacy max-age crash) — all
distinct.

## 9. Master-build re-test status

**OWED — wheel-only proof so far (R-L686-2 caveat, parent-owned).** All
live legs are on the released grpcio 1.86.0 wheel, not on a master build.
Re-verification against a master build is owed before filing.
**Do not file until the master-build re-test passes and a fresh dup screen
runs.**

## 10. Honest limits (read before filing)

- **No diff exists for this item** (§5): the fix is feature-sized
  work in the v3 transport. File as an ISSUE, not a PR, or hold.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel exhibits the differential (PH2 0 vs legacy 4 on
  identical calls, ×2 runs, 15 cases; max-age EOF legacy-only, ×2
  runs each), with per-leg logs on disk. The wheel is the built
  evidence; only the master-build re-test is owed.
- **Timing noise (not load-bearing):** the 1 ms / 10 us boundary
  cases (legacy unary-1m 0/0, unary-10u 0 run1 vs 4 run2) flip with
  handler-vs-timer timing; the 0S/1n/1u/sleep-1S cases are
  unambiguous and carry the finding.
- **A2 run2 RSS anomaly:** the sampler saw a ~20 MB mid-run VmRSS
  drop with no behaviour change (judged a host-reclaim artifact);
  the run1 +36 KiB/30-stream figure (1.2 KiB/stream) is the
  load-bearing per-stream number.
- **Conn.goaway never populated** by the harness reader (it does not
  parse GOAWAY frames); EOF is the observed close signal. The
  legacy "EOF by t=35" is the max-age close itself.
- **Scope:** the issue covers server-side enforcement only. Whether
  the PH2 CLIENT also ignores deadlines was not isolated (open
  thread R-L1205-4a).

## 11. Live verification (this pack, 2026-12-07 ~15:xx PKT)

- Lane note read in full (`lanes/L1205/NOTE-L1205-compression-37.md`,
  §L1205-C1 + A1b/A2b/A2c + §2 root cause); note SHA verified from
  the footer: `4e7b7c40079ca21428a957c29d2173e93edbab3f5967d194ee9b5be8ac4df0c2`.
- Source pinned firsthand at HEAD `507a9537`: `GrpcTimeoutMetadata`
  is read only in the legacy transport
  (`chttp2_transport.cc:1632, 1927, 1932`); the PH2 server transport
  (`http2_server_transport.cc/.h`) has no grpc-timeout handling and
  no per-call deadline timer (only ping/settings/GOAWAY-send
  timeouts); `chttp2_server.cc:147`'s `deadline_` is the
  connection/handshake deadline; `LegacyMaxAgeFilter` is V2-only
  (`legacy_channel_idle_filter.cc:79-130, :296-312`, comment says it
  "will be removed when call-v3 is fully enabled").
- Fresh dup screen run firsthand (this worker, GitHub API, see §8); CLEAN.
- Main checkout HEAD untouched (`bf2b94b0`); no files deleted, no PR/issue
  filed, no branch pushed, no credentials used, no schedules created,
  no builds attempted. No `MEMORY.md` edit.

## What NOT to include

- Do NOT file this as a PR — there is no diff (§5). Issue only.
- Do NOT claim a fix exists or is build-verified.
- Do NOT claim the master-build re-test passed — it is OWED (R-L686-2).
- Do NOT file without the fresh GitHub API dup screen immediately before
  filing.
- Do NOT conflate with row 489 (PH2 hang family — different defect) or
  with #34547 (client-side timeouts — related-but-distinct, cite it).
- Do NOT claim the PH2 client ignores deadlines — not isolated (§10).
