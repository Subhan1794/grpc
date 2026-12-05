# PR PACK — L763-WEDGE-1 (MEDIUM): unparsable DiscoveryResponse wedges the ADS stream — no subsequent response is ever delivered

**Status: LIVE-VERIFIED, PACK-READY — the git-correct diff is NOT built.**
The coordinator session cannot do git/build/import work on the repo checkout
(system execution-risk notice), so no worktree, no `git apply --check`, no
reverse-apply and no byte-identity check could be performed by the
coordinator. **The parent must build the diff** (same route as the #44115
diff) before filing. What this pack DOES contain, verified firsthand by the
coordinator: the live evidence (lane L763 + the coordinator's own batch-245
re-verification with a clean trigger), the exact fix site and mechanism, the
proposed fix text, the regression-test list, the fresh GitHub API dup screen
(CLEAN, re-run for this pack), and the paste-ready PR body. Do NOT file on
the proposed fix text alone.

- Candidate: L763-WEDGE-1 (lane L763, note
  `lanes/L763/L763-error-log-paths-24-NOTE.md`, SHA256 `22cf82ce…`; mechanism
  pinned by the coordinator's batch-245 re-verification, note
  `L779-error-log-paths-25-NOTE.md`, SHA256 `b4fc301b…`, Medium). Findings
  row in GRPC.xlsx: **996**. Status: "Verified — live (PR pending)".
- Live verification (L763): 3 independent legs × 3 runs each (MX1, DG-ERR128,
  PE-RDS — pilot r9 + formal r1 + r2 = 9 observations), with parse-OK
  controls (DG-ERR127, PE-EDS-SHORT) delivering the next response fine;
  model `l763_model.py` PASS 492 / FAIL 0 (r1), PASS 493 / FAIL 0 (r2).
  **Re-verified firsthand by the coordinator in batch 245 with a clean
  trigger** (see below): run 9, 5 legs, all counts identical to the worker's
  r1 for those legs; model re-run PASS 57/0 ×2.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are
  at that HEAD.
- **Wheel caveat (R-L686-2 analogue, parent-owned):** the wedge is live on
  the 1.86.0 wheel against a fake ADS server, not on a master build.
  Re-verification against a master build is owed before filing.

## Issue

A single unparsable `DiscoveryResponse` on an ADS stream wedges the stream
permanently: after one response that fails upb decoding ("Can't decode
DiscoveryResponse", ignored), NO subsequent ADS response is delivered to the
xds_client for the remainder of the call's life (≥14 s observed). The server
yields the next valid response (the ADS-request log proves it was sent), but
the client logs no further "received ADS response", the pending CSDS entry
stays REQUESTED, and the RPC times out (DEADLINE_EXCEEDED). One bad response
stalls all subsequent xDS updates on that stream; there is no reconnect or
recovery within the leg lifetime.

## Root cause — mechanism PINNED (coordinator, batch 245, firsthand)

`src/core/xds/grpc/xds_client.cc` (HEAD 507a9537):

- The `AdsCall` ctor arms **exactly one** `StartRecvMessage()` (:759).
- The ONLY re-arm is the `AdsReadDelayHandle` destructor (:700–706), and
  that handle is created **only inside `DecodeAdsResponse` at :1248** —
  AFTER two early error returns:
  - :1212–1213 — parse-null (unparsable response): return without creating
    the handle, so no re-arm is ever scheduled.
  - :1245–1247 — unknown-type: same, return without creating the handle.
- Both early returns wedge the stream: the next `StartRecvMessage()` is
  never issued, so the next valid response sits unread in the transport
  forever. The call only ends at its deadline.

## The clean trigger (batch 245 — NOT the withdrawn length effect)

**Do not confuse this with L744-P1 / L763-P1VER-1.** Those were WITHDRAWN
in batch 245 as an artifact of a double-wrapped encoder plus upb UTF-8
validation (the "128 threshold" was the 1-byte→2-byte varint boundary).
The wedge itself was re-verified with a trigger that has nothing to do
with length: an **invalid-UTF-8 error name** `b'L779-BADUTF8-\xff'`,
offline-verified `parse=NULL`. Coordinator run 9 (5 legs, 42 s):

- VERP128 + VERP200 both PARSE (received=3, err=0, RPC OK=1) — the length
  effect is gone with a correct encoder.
- W-2BAD (invalid-UTF-8 name): received=2, err=1, RPC code=1/OK=0 — wedged.
- W-RECON: a reconnect un-wedges (RPC2 OK=1, exactly 4 recovery sends).
- W-NEWWATCH: a same-channel second RPC does NOT un-wedge.
- W-UNKTYPE: the unknown-type second trigger confirmed (the :1245–1247
  return wedges too).

Original L763 legs (same defect, long-name trigger): MX1 [(short A, 5),
(LONG_A 200, 5)], DG-ERR128 (128-char error name), PE-RDS (200-char RDS
error name) — all wedge; parse-OK controls (DG-ERR127, PE-EDS-SHORT)
deliver the next response fine. P1's long-name errors are the easiest
trigger, but ANY unparsable DiscoveryResponse wedges the stream.

## Impact

A malicious or buggy xDS server (or a single corrupted response on the
wire) permanently stalls all xDS updates on an ADS stream — no new
listeners, clusters, endpoints, or routes are ever delivered again on that
stream, and the client never reconnects within the call's life. The only
recovery is a full reconnect (W-RECON). For a control plane that pushes a
bad update once, every connected client wedges until its deadline and
reconnects — a control-plane-induced, client-wide stall.

## Reproduction

Fake ADS server (lane harness `lanes/L763/poc/l763_chain_ads_server.py`,
in-sandbox loopback/UDS only, grpcio 1.86.0 wheel):

1. Client subscribes to LDS/CDS/EDS; server sends valid responses — all
   delivered.
2. Server sends one DiscoveryResponse with an invalid-UTF-8 error name
   (`b'L779-BADUTF8-\xff'`) — client logs "Can't decode
   DiscoveryResponse", drops it.
3. Server sends a valid follow-up response — the client NEVER logs
   "received ADS response" for it; CSDS stays REQUESTED; the RPC ends
   DEADLINE_EXCEEDED (≥14 s).

## Fix

In `DecodeAdsResponse` (`src/core/xds/grpc/xds_client.cc`), re-arm the read
BEFORE the early error returns — i.e. create the `AdsReadDelayHandle` (or
otherwise issue the next `StartRecvMessage()`) before the parse-null check
(:1212) and the unknown-type check (:1245), so that dropping a bad response
cannot strand the stream. Concretely, either:

- move the handle creation to the top of `DecodeAdsResponse`, ahead of both
  early returns; or
- issue the re-arm explicitly on each early-return path.

The fix must cover BOTH early returns — the unknown-type path wedges
identically (W-UNKTYPE), and a fix covering only the parse-null path would
leave the second trigger live.

## Tests

- New end-to-end test (same shape as the lane's W-2BAD leg): fake ADS
  server sends an unparsable DiscoveryResponse followed by a valid one;
  assert the valid response IS delivered (CSDS leaves REQUESTED) and the
  call completes — currently it wedges to DEADLINE_EXCEEDED.
- Second test for the unknown-type path (W-UNKTYPE): an unknown-type
  response followed by a valid one must also deliver.
- Regression guard: the parse-OK controls (valid response after valid
  response) must keep delivering, unchanged.

## Fresh dup screen (coordinator, GitHub API, re-run for this pack)

- `repo:grpc/grpc DecodeAdsResponse` → **0 hits**.
- `repo:grpc/grpc AdsCall wedge DiscoveryResponse unparsable` → **0 hits**.
- Lane L763's own screen (2026-12-05): 6 queries, 59 hits; closest
  #34099 / #33955 / #20134 / #38094 / #29583 body-checked, all different
  defects. **CLEAN.**
- Own open PRs (23): none touches the ADS read loop — the xDS PRs (#44095
  token redaction, #44100 LRS null interval, #44102 ADS 4 MiB limit) are
  different defects. **CLEAN.**

## Relationship to earlier reports

- **WITHDRAWN, do not file:** L744-P1 (row 934), L763-P1VER-1 (annotated
  onto row 934), L763-EC-1 (row 997), L763-EC-2 (row 998) — all withdrawn
  as artifacts in batch 245. The wedge (row 996) is the ONLY surviving
  finding from this family, and it stands on the clean invalid-UTF-8
  trigger, not on the withdrawn length effect.
- L763-DG-1 (row 999, short-name deletion-note forgery) STANDS as a Low,
  record-only, no PR — it is a different defect (the JSON-writer/escaping
  fix site) and is not part of this pack.
- R-L763-1/2/3/4 CLOSED by the batch-245 re-verification; R-L744-1 CLOSED
  as a length effect (narrowed residual: no properly-encoded valid-UTF-8
  input found that breaks the parse).

## Paste-ready PR body

**Title:** `[xds] Re-arm the ADS read after dropping an unparsable DiscoveryResponse`

**Body:**
A single unparsable `DiscoveryResponse` permanently wedges an ADS stream:
after one response that fails upb decoding, no subsequent ADS response is
ever delivered to the xds_client, the pending CSDS entry stays REQUESTED,
and the RPC times out. One bad response stalls all subsequent xDS updates
on that stream, with no reconnect or recovery within the call's life.

Root cause: the `AdsCall` ctor arms exactly one `StartRecvMessage()`
(`xds_client.cc:759`); the only re-arm is the `AdsReadDelayHandle`
destructor (`:700-706`), and that handle is created only inside
`DecodeAdsResponse` at `:1248` — after the parse-null early return
(`:1212-1213`) and the unknown-type early return (`:1245-1247`). Both
returns drop the response without scheduling a re-arm, so the next valid
response sits unread forever.

Reproduction (fake ADS server, grpcio 1.86.0 wheel): send one
DiscoveryResponse with an invalid-UTF-8 error name (offline-verified
parse=NULL), then a valid follow-up — the valid response is never
delivered and the call ends DEADLINE_EXCEEDED. A reconnect un-wedges; a
same-channel second RPC does not.

Fix: re-arm the read before the early error returns in `DecodeAdsResponse`,
so dropping a bad response cannot strand the stream. Covers both early
returns (the unknown-type path wedges identically). Adds end-to-end tests
asserting a valid response after an unparsable one (and after an
unknown-type one) is delivered.
