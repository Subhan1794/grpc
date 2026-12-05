# PR PACK — C-L638-1: Unbounded `kNotSentOnWire` transparent retries — a server that GOAWAYs every new connection wedges the client call forever

**Status: LIVE-VERIFIED Medium, PR-READY. The dup screen below was run FRESH for this pack (2026-12-05) — CLEAN, with two related items distinguished. A fresh dup screen must still run immediately before filing, per the PR-direct rule. No diff is attached to this pack (no git work was done by this worker, per task); the fix is given as a precise code sketch below and must be turned into a real diff + `git apply --check` by the parent/coordinator before filing.**

- Candidate: C-L638-1 (lane L638, note `lanes/L638/L638-c-core-retry-filter-1-NOTE.md` §3; GRPC.xlsx row 759, Medium, "Verified — live (PR pack owed)").
- Live PoC: in-sandbox, loopback/UDS only (C-core TCP loopback is diverted to the sandbox egress proxy in this VM — all live legs use Unix-domain sockets). Released grpcio 1.86.0 wheel; all seven retry files blob-identical between v1.86.0 and master HEAD `5bf167f6` (lane §0), so live behaviour transfers to master. Evidence: `lanes/L638/goaway_early.py`, `goaway_test.py`, `early_trace.py`, `early_decay.py`, `run_tests.py`; results `live_early1.json`, `live_early2.json`, `live_goaway1.json`, `live_goaway2.json`, `early_trace.json`, `decay1.json`; model `model_check.py` 62 checks ALL PASS, byte-identical ×2.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fix sites verified firsthand by this worker via curl from `raw.githubusercontent.com/grpc/grpc/507a9537…` (curl default UA). NOTE on HEAD: the lane verified at `5bf167f6`; the pins below are re-verified at the task HEAD `507a9537` (line numbers shifted by a few lines vs the lane note — same code).

## Proposed PR title

`[retry] Bound kNotSentOnWire transparent retries so a GOAWAY-every-connection server cannot wedge a call forever`

## Proposed PR body (paste-ready, professional)

### Issue

A server that sends `GOAWAY(last-stream-id=0)` immediately on every new connection — before the client's HEADERS are written — wedges the client call forever. Each attempt fails as `GrpcStreamNetworkState::kNotSentOnWire`, and the retry filter maps that state to an **unconditional** transparent retry: `ShouldRetry` is never called, so `maxAttempts` is never incremented, the throttler is never consulted, and the retry fires immediately with no backoff. The only bound is the call's overall deadline — and many clients set none.

### Reproduction (live, loopback/UDS, released grpcio 1.86.0)

Raw HTTP/2 server that sends SETTINGS + `GOAWAY(0)` immediately per connection and closes; client is plain grpcio, no retry policy unless noted.

| Leg | Shape | Result (run1 / run2) |
|---|---|---|
| EARLY hold 0.0 s | GOAWAY immediately, close at once, 5 s deadline, no policy | **186 / 38 accepts in 5 s**, median cycle 8–9 ms (~37 conn/s in the fast run), DEADLINE_EXCEEDED |
| EARLY + policy | same, `retryPolicy maxAttempts=3` | **54 / 68 accepts in 5 s**, DEADLINE_EXCEEDED — the policy changes nothing on this path |
| EARLY no-deadline | same, no timeout at all | call still pending at 6 s (62–70 accepts in first 3 s); **still pending after 30 s** (37 connects in first 5 s, then no new connects for 25 s — call never completes) |
| G1 (control) | GOAWAY once, then normal OK on conn 2 | 2 connections, call OK — one transparent retry (legitimate use) |
| G2 (control) | GOAWAY always, maxAttempts=3, retryable UNAVAILABLE | 4 / 3 connections, final error `Stream removed (GOAWAY received…)` — ≤ 1 transparent + 3 counted; never more |
| R1 (control) | server RSTs every connection, `wait_for_ready`, 5 s deadline | 4 accepts (gaps 1.16/1.55/2.13 s), DEADLINE_EXCEEDED — LB reconnect backoff bounds pre-send failures; no fast spin |

`GRPC_TRACE=retry` on the early-GOAWAY leg: every attempt ends `call finished, status=UNAVAILABLE … stream_network_state=0` followed immediately by `scheduling transparent retry` — ~80 µs apart, no `ShouldRetry` involvement, no counting.

**Strengthening addendum (Batch 117, lane L649 — coordinator-verified firsthand, same root cause, same row):** the "stall" after the early-GOAWAY burst is a **hot spin, not LB backoff**. A 25 s traced decay (`l649_decay_trace.log`, 1,525,991 lines): 323 accepts, all within the first 1.07 s, zero new connections for the remaining ~24 s, yet the retry filter logged `scheduling transparent retry` **88,429 times over the 25 s (~2,000–5,000/s, every second of the run)**, each attempt ending `call finished, status=UNAVAILABLE … stream_network_state=0`. Zero backoff lines in the entire trace; no subchannel ever entered TRANSIENT_FAILURE (646 pick_first lines carry `seen_transparent_failure=false` only — the substring appears solely inside that field name, always false). 323 subchannels created (one per accept); the last went READY at ~1.07 s and stayed READY to the end. Without trace, the stall burns **47% of one core** (15 s decay, 2.36 CPU-s in a 5 s window). Interpretation (verified behaviour; transport-internals detail is inference): after the burst, new attempts keep picking the last READY subchannel, whose transport received GOAWAY(0) and refuses new streams — each attempt fails instantly as `kNotSentOnWire` with no network I/O, and the retry filter transparently retries it immediately, forever. Burst size is racy across runs (149/199/323 accepts; TLS 3/53/56), but the burst-then-spin shape held in every run. **This closes R-L638-2** (no backoff sequence gates the loop) and corrects the lane note's "LB backoff stalls" explanation for the second phase.

### Root cause

`src/core/client_channel/retry_filter_legacy_call_data.cc`, `RecvTrailingMetadataReady` path, verified firsthand at HEAD `507a9537`:

```cpp
// :1114-1120 (lane note cited :1109-1140 at 5bf167f6 — same code)
if (*stream_network_state == GrpcStreamNetworkState::kNotSentOnWire) {
  retry = kTransparentRetry;
} else if (*stream_network_state ==
               GrpcStreamNetworkState::kNotSeenByServer &&
           !calld->sent_transparent_retry_not_seen_by_server_) {
  calld->sent_transparent_retry_not_seen_by_server_ = true;
  retry = kTransparentRetry;
}
// ...
if (retry == kTransparentRetry) {
  calld->AddClosureToStartTransparentRetry(&closures);  // :1139
} else {
  calld->StartRetryTimer(server_pushback);
}
```

`kNotSeenByServer` is bounded to exactly one transparent retry per call (the `sent_transparent_retry_not_seen_by_server_` flag); `kNotSentOnWire` has **no flag, no counter, no bound at all**. `AddClosureToStartTransparentRetry` (`:1916-1922`) schedules the retry immediately with no timer — `closures->Add(&retry_closure_, absl::OkStatus(), "start transparent retry")` — while the counted path goes through `StartRetryTimer` with backoff. And the counting lives only in `ShouldRetry` (`:531`; `++num_attempts_completed_` vs `max_attempts()` at `:579-580`), which the transparent path never calls. The race is trivially winnable by the server: the C-core client waits for the server's SETTINGS before sending HEADERS, so a server that GOAWAYs immediately after its preface always classifies the stream as not-sent-on-wire.

### Impact

Client-side liveness DoS. One call to a malicious, MITM'd (insecure channel), or simply broken/draining endpoint can pin a client thread forever (no deadline = the common default), churn connections at up to ~37/s in bursts, and then spin hot at ~2,000–5,000 transparent retries/s burning ~47% of a core indefinitely — with TLS, a full handshake per cycle during the burst. No server-side amplification and no double execution: the request bytes are never written, so the server never sees the RPC. Mitigating factors (stated honestly): the trigger needs a server/LB that GOAWAYs every new connection immediately (malicious server, MITM, or a broken/draining LB — the last is a realistic operational pattern); an overall deadline bounds the hang; no data corruption, no privilege issue — hence Medium, not High.

### Fix

Bound the `kNotSentOnWire` transparent-retry path the way `kNotSeenByServer` is bounded. Any of these closes the loop while preserving the legitimate use (transient pre-send failure):

1. Count consecutive `kNotSentOnWire` transparent retries against `maxAttempts` (i.e. increment `num_attempts_completed_` / consult `ShouldRetry`'s attempt budget for transparent retries too), or
2. Apply the retry backoff after N consecutive transparent retries, or
3. Cap consecutive `kNotSentOnWire` retries per call at a small fixed number and fail the call thereafter.

Option (1) is the most consistent with the existing code: `kNotSeenByServer` already has its once-only flag in the same branch, so the `kNotSentOnWire` arm is the only unbounded arm. **No diff is attached to this pack** (no git work by this worker, per task) — the diff + `git apply --check` are owed by the parent/coordinator, and CI must validate it (no C++ build exists in-sandbox).

### Tests

Natural home: `test/core/client_channel/retry_filter_test.cc` (and/or the retry end-to-end tests). Proposed regression tests (DRAFT sketches — not compiled or run in-sandbox; CI must validate):

1. Fake server that GOAWAYs (`last-stream-id=0`) every new connection immediately; call with `maxAttempts=3` and a short deadline; assert the call fails within a bounded number of attempts / bounded time, and assert the transparent-retry count is bounded (before the fix: attempts grow without bound until the deadline — 186 connections in 5 s / 88,429 retries in 25 s in the live legs).
2. Control (must keep passing): a server that GOAWAYs once and then serves normally still gets exactly one transparent retry and the call succeeds (G1 leg).
3. Control: a late GOAWAY (after HEADERS flushed) still yields ≤ 1 transparent + `maxAttempts` counted retries (G2 leg: 3–4 connections).

### Relationship to earlier reports

- **C-L680-1 (Medium, retry backoff wedge) and C-L697-1 (High, retry buffer overrun):** same file family, different mechanisms (backoff computation / buffer overrun vs transparent-retry counting). Not fixed by this diff. C-L680-1's pack cites #41036/#39935/#43147 — see below for why #41036 does not cover this finding.
- **L13-C1/L18-C1 (PH2 null-deref, dup-blocked by #43519) and C-L03-1/C-L24-1:** unrelated surfaces (PH2 transport / service config). Not fixed by this diff.
- **C-L638-2 (Low, proposed, same lane):** `perAttemptRecvTimeout` is silently ignored unless the hedging experiment flag is set (T3 vs T3c live: 1.11 s / 3 attempts vs 2.06 s / 1 attempt). Separate config-footgun row, not part of this PR.
- **Observations, not rows:** hedging is unimplemented (T7: `hedgingPolicy` → 1 invocation, no racing duplicate); GOAWAY-lie double execution is by design per gRFC A6 (the client cannot verify the server's claim); pushback parsing is fail-closed (T6b); trailing metadata does not leak across retries (T2).

### Honest limits (read before merging)

- **The fix is a source-level sketch, NOT build-verified and NOT diffed in-sandbox** — no C++ build exists here; CI must validate.
- **TLS variant not measured** (R-L638-1): the sandbox has no TLS test CA wired for the raw server; the "full handshake per cycle" impact for TLS is extrapolation, not live evidence. The plaintext legs are the proof.
- **The L649 hot-spin interpretation of the second phase is verified behaviour with an inferred transport-internals detail** (attempts picking the last READY subchannel whose transport refuses new streams). The counts (88,429 retries, 0 backoff lines, 47% CPU) are firsthand-verified; the subchannel-picking detail is inference.
- **G2 3-vs-4 variance is a genuine race** (whether a late GOAWAY classifies as `kNotSeenByServer` or `kNotSentOnWire` depends on whether the transport had flushed HEADERS when GOAWAY was processed); the bound (≤ maxAttempts counted + 1 transparent) held in all 6 G2 runs.
- **No server-side amplification, no double execution** — the request bytes are never written.

## What NOT to include

- Do NOT claim the fix is build-verified or attach a diff from this pack — none exists.
- Do NOT claim LB reconnect backoff bounds the loop — the L649 addendum proves the second phase is a hot spin with zero backoff lines (the lane note's original "LB backoff stalls" explanation is superseded).
- Do NOT file C-L638-2 (per-attempt timeout footgun) in this PR — separate Low row.
- Do NOT conflate with #41036 (below) — different mechanism (retry *timer* CallCombiner release, fixed by #43147), different trigger (retry backoff timing, not GOAWAY-every-connection).
- Do NOT claim a TLS variant was measured — it was not (R-L638-1).

## Dup screen (fresh, this pack, 2026-12-05 ~17:0x PKT, GitHub API `search_issues`, per_page 10, no parens in queries)

| Query | total_count | Top hits (all inspected) |
|---|---|---|
| `repo:grpc/grpc transparent retry NotSentOnWire GOAWAY` | 8 | #41217 [open] "Allow for max retry to be infinite." (feature request, see below); #38767 [closed] "GOAWAY received with debug:ping_timeout"; #9884 [closed] "plumb 'not yet seen by server' bit up from transport layer"; #26933 [closed] FLAKE retry_per_attempt_recv_timeout; #28459 [closed] "Client re-creating connections even after receiving a GOAWAY"; #8695 [closed] "GOAWAY from intermediary"; #13800 [closed] "Stream Removal Errors Should Return UNAVAILABLE"; #16210 [closed] "gRPC core keepalive doesn't throttle when receiving GOAWAY with 'too many pings'" — none is an unbounded-transparent-retry loop |
| `repo:grpc/grpc retry filter transparent retry unbounded` | 7 | #41217 (above); **#41036 [closed] "Client request may hangs forever for certain retry configs"** (see below — distinguished, not a dup); #38728 [closed] "[CallAttemptTracer] heap-use-after-free when testing transparent retries"; #31465 [closed] "transparent retry can cause regression with buffer_hint"; #26437 [closed] "retries in client"; #14467 [closed] "allow gRPC-level proxies to support retries"; #13800 (above) |
| `repo:grpc/grpc GOAWAY transparent retry loop` | 9 | #41217; #38767; #38728; #14109 [closed] "Getting Internal Error (GOAWAY) when server goes down"; #8695; #15514 [closed] "Unexpected GOAWAY in Ruby client"; #13800; #16210; #23146 [closed] "Client receives GOAWAY frames when it receives lot of trailer-only responses" — none matches |
| `repo:grpc/grpc author:Subhan1794 retry` | 0 | No own open PR/issue on this surface |

**Related items inspected firsthand via `issue_read`:**
- **#41036 [closed] — NOT a duplicate.** "Client request may hangs forever for certain retry configs" (v1.76.0, retry backoff 1 ms vs 10 ms/300 ms timing): a hang in the retry *timer* path, closed 2026-08-12 by PR #43147 "[RetryTimer] Fix #41036: Release CallCombiner on invalid retry timer". C-L638-1 is the *transparent*-retry path (no timer involved at all — `AddClosureToStartTransparentRetry` fires immediately, `ShouldRetry` never called). Different code path, different trigger (GOAWAY-every-connection vs retry-config timing), different fix. **The filing should cite #41036 as a related-but-distinct retry hang so a triager does not mis-dup it.**
- **#41217 [open] — NOT a duplicate.** "Allow for max retry to be infinite." is a feature request to *remove* the maxAttempts clamp (user wants infinite counted retries); C-L638-1 is about *uncounted* retries bypassing the clamp that already exists. Opposite directions.

**Dup verdict: CLEAN.** No open upstream issue/PR and none of our own open PRs matches the unbounded `kNotSentOnWire` transparent-retry loop. (Several queries hit transient 403s during the screen and were retried after ~30 s; the totals above are from successful retries.)

## Live verification (this pack, 2026-12-05)

- Lane note read in full (`lanes/L638/L638-c-core-retry-filter-1-NOTE.md`, 254 lines); sheet row 759 read firsthand (including the Batch 117 / L649 hot-spin addendum, coordinator-verified).
- Fix sites verified firsthand via curl from `raw.githubusercontent.com/grpc/grpc/507a953784e9ea8e02b2bae95f0c0568eb1b6ac1/src/core/client_channel/retry_filter_legacy_call_data.cc`: transparent branch `:1114-1120`, `AddClosureToStartTransparentRetry` call `:1139`, definition `:1916-1922`, `ShouldRetry` `:531` with `++num_attempts_completed_` / `max_attempts()` check `:579-580`.
- Evidence files spot-checked: `live_early1.json` / `live_early2.json` / `early_trace.json` present in `lanes/L638/`; model checker `model_check.py` present.
- No files deleted, no PR/issue filed, no git work, no credentials used, no schedules created.
