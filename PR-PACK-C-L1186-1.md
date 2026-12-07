# PR PACK — C-L1186-1: per-attempt timer fire with no retry available cancels a healthy call (CANCELLED instead of success, MEDIUM)

**Status: LIVE-VERIFIED MEDIUM (wheel-only), PR-READY DRAFT. File only after
the owed master-build re-test (see §9) and a fresh GitHub API dup screen
immediately before filing (the dup screen in this pack was run by this
worker 2026-12-07 ~15:xx PKT — see §8). The coordinator/parent
files; this worker only drafts.**

- Candidate: C-L1186-1 (lane L1186, leg §3b). Lane note
  `lanes/L1186/NOTE-L1186-c-core-retry-filter-31.md` (note SHA256
  `c97d4de8cd8e9a10922c6baeffb5559df227cdbbf2a579615b720ff90f8ecd0e`,
  verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel, UDS echo server only. Evidence:
  `lanes/L1186/l1186_job2a.json` (DRAIN-60MS CANCELLED 7/10),
  `l1186_job2b.json` (DRAIN-60MS CANCELLED 9/10),
  `l1186_job2c.json` (MA2-60MS CANCELLED 10/10),
  `l1186_job2d.json` (MA2-60MS CANCELLED 9/10); harnesses
  `l1186_job2.py`, `l1186_job1trace.trace` (GRPC_TRACE=retry).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. The changed file is
  byte-identical between hunt HEAD and fork master before the fix (see
  §11 for the SHA).
- Fix diff: `diffs/c-l1186-1.diff` (SHA-256
  `bcb0388b381e03e7f8313c37fe849c7b17fbf3fb095b3b1fe1e3dcc61c2fbdfa`,
  35 lines, 1 file, +15/−7), generated from a real edit in worktree
  `pr-work/c-l1186-1` (detached fork master `47536d69`);
  `git apply --check` CLEAN and reverse-apply CLEAN in a pristine
  fork-master worktree (`pr-work/c-l1186-1-verify`, left in place),
  applied file byte-identical to the worktree fix (verified
  firsthand by this worker — see §11).

## Proposed PR title

`[core] Don't cancel the attempt when the per-attempt timer fires with no retry available`

## 1. Issue

A per-attempt timer fire with no retry available — throttled OR
attempts-exhausted — leaves the already-issued cancellation standing,
so a healthy-but-slow call fails **CANCELLED** instead of succeeding.

Two independent live routes, both ×2 (job2a/job2b, job2c/job2d):

| Route | CANCELLED | OK | Controls |
|---|---|---|---|
| Throttled (DRAIN-60MS, perAttempt 50 ms, tokens drained to 6000) | **16/20 pooled** (7/10 + 9/10), elapsed 0.051–0.148 s, NO headers sent | 4/20 (timer callback itself stall-delayed past commit; headers 79–103 ms) | DRAIN-5MS OK 20/20 |
| Attempts-exhausted (MA2-60MS, maxAttempts=2, attempt 1 fails fast, attempt 2 slow headers 60 ms) | **19/20 pooled** (10/10 + 9/10), elapsed 0.098–0.193 s | 1/20 (elapsed 0.388 s) | MA2-5MS OK 19/20 (1 CANCELLED stall-flip) |

The call fails fast (0.05–0.19 s) instead of succeeding, exactly when
the system is already degraded (slow responses + drained tokens, or a
nearly-exhausted retry budget) — compounding an outage.

## 2. Root cause

`RetryFilter::LegacyCallData::CallAttempt::OnPerAttemptRecvTimerLocked`
(`src/core/client_channel/retry_filter_legacy_call_data.cc:639-677`)
at HEAD:

1. It FIRST calls `MaybeAddBatchForCancelOp` (cancel batch,
   `sent_cancel_stream_=true`, irreversible — there is no "uncancel"
   anywhere in the file) and only THEN calls `ShouldRetry`.
2. If `ShouldRetry` returns false, the else-branch calls
   `RetryCommit(call_attempt)` (`:1850-1872`), which only sets
   `retry_committed_=true`, invokes the on_commit callback and frees
   cached send-op data — it never withdraws the cancel batch.
3. So when the timer fires and no retry is available, the attempt
   stays cancelled: the call fails CANCELLED unless the in-flight
   response wins the race against the cancellation. In practice the
   response almost never wins (O-L1186-2: the outcome is decided in
   ~2 ms; 16/20 and 19/20 CANCELLED, the only OK legs being the ones
   where the timer callback itself was stall-delayed past commit).

The two no-retry routes: (i) throttled — `ShouldRetry` (`:531-567`)
calls `RecordFailure()` first, which drops tokens to/below half of
max, and returns false; (ii) attempts-exhausted —
`++num_attempts_completed_ >= max_attempts()`. The TODO at `:654-655`
("When implementing hedging, we should not cancel the current
attempt") shows the cancel-first ordering is already known-fragile
in the code. The burn-before-check order is the same
RecordFailure-first shape as C-L1070-1's root cause, but here the
consequence is a failed call, not a drained token.

## 3. Impact

Client-visible RPC failure (CANCELLED) on healthy-but-slow responses,
failing fast (0.05–0.19 s) instead of succeeding; it strikes exactly
when the system is already degraded (slow responses + drained tokens,
or a nearly-exhausted retry budget), compounding an outage; no crash,
no hang, no token loss beyond the single burn. Affects unary calls
with `perAttemptRecvTimeout` set. Severity MEDIUM: no crash, no data
corruption, no security boundary crossed — but a deterministic-ish
spurious failure (80–95%) under exactly the conditions where
retries are supposed to protect the call.

## 4. Why Medium, not High / not Low

- Not High: no crash, no hang, no corruption, no privilege or auth
  boundary; the failure is a fast, explicit CANCELLED (not a silent
  wrong result), and it needs a degraded system (drained tokens or
  an exhausted budget) plus a slow response to trigger.
- Not Low: the failure rate is 80–95% on the affected shape (not a
  rare race), it hits healthy calls that would otherwise succeed,
  and it compounds outages — the retry machinery actively harms the
  call it exists to protect.

## 5. Fix

One reorder in `OnPerAttemptRecvTimerLocked`: evaluate `ShouldRetry`
BEFORE queueing the cancel batch, and only cancel when a retry is
actually going to happen.

```cpp
    // Check whether we should retry BEFORE cancelling the attempt: if
    // no retry is available (throttled, or the retry budget is
    // exhausted), cancelling first and then committing leaves the
    // cancellation standing, so a healthy-but-slow call fails
    // CANCELLED instead of succeeding.  Evaluating ShouldRetry first
    // is safe: MaybeAddBatchForCancelOp only queues the cancel batch
    // (it runs when closures are run below), and ShouldRetry's
    // accounting (RecordFailure, num_attempts_completed_) still runs
    // exactly once on both paths.
    if (call_attempt->ShouldRetry(/*status=*/std::nullopt,
                                  /*server_pushback_ms=*/std::nullopt)) {
      // Cancel this attempt.
      // TODO(roth): When implementing hedging, we should not cancel the
      // current attempt.
      call_attempt->MaybeAddBatchForCancelOp(
          absl::CancelledError("retry perAttemptRecvTimeout exceeded"),
          &closures);
      // Mark current attempt as abandoned.
      call_attempt->Abandon();
      // We are retrying.  Start backoff timer.
      calld->StartRetryTimer(/*server_pushback=*/std::nullopt);
    } else {
      // Not retrying, so commit the call.
      calld->RetryCommit(call_attempt);
      // If retry state is no longer needed, switch to fast path for
      // subsequent batches.
      call_attempt->MaybeSwitchToFastPath();
    }
```

Three properties that make the reorder safe (all verified firsthand
at HEAD `507a9537`):

- `MaybeAddBatchForCancelOp` (`:335-345`) sets `sent_cancel_stream_`
  and appends the cancel batch to the local `closures` list; the
  batch only RUNS when `closures.RunClosures(...)` executes at the
  end of `OnPerAttemptRecvTimerLocked`. On the no-retry path it is
  never queued at all, so `sent_cancel_stream_` stays false and
  there is nothing to rescind.
- `ShouldRetry`'s side effects — `RecordFailure()` (the throttle
  burn) and `++num_attempts_completed_` — run exactly once on both
  paths, as before. The fix preserves the burn accounting: the timer
  fire still consumes a token (the CANCELLED legs showed thr 0 = 1
  burn, no success; the MA2 legs thr 4 = 2 burns, no success); the
  call just isn't cancelled for it. The lane's throttle arithmetic
  is unchanged.
- `RetryCommit` and `MaybeSwitchToFastPath` do not assume the
  attempt was cancelled: `RetryCommit` only sets
  `retry_committed_=true`, invokes on_commit and frees cached
  send-op data. After commit without cancel, the in-flight attempt
  continues and its recv callbacks complete normally; the
  per-attempt timer handle was already invalidated at the top of
  the function.

## 6. Tests

**No test was added or run in-sandbox (no C++ build here).** The
retry-filter test target must be run by CI; the PR body must say so.
Candidate coverage for a maintainer/reviewer: a retry-filter test
with a throttled channel (or maxAttempts=2) and a slow second
attempt whose per-attempt timer fires — pre-fix the call fails
CANCELLED, post-fix it succeeds. The lane's live legs (DRAIN-60MS
16/20 CANCELLED, MA2-60MS 19/20 CANCELLED, controls clean) are the
regression evidence until a C++ test lands.

## 7. Relationship to earlier reports

- **C-L1070-1 (Low, row 1210) — same root-cause shape, different
  outcome, NOT folded.** The double-burn (O-L1165-2, now trace-proven
  in this lane §2c: a genuine second timer fire on a still-pending
  second attempt, 2–3 burns per slow call) is the same
  RecordFailure-first ordering, but its consequence is token drain
  only — every double-burn leg returned OK. This fix does NOT change
  the double-burn: on the retry path the cancel still fires before
  the retry, as designed. C-L1070-1 stays its own Low row with this
  lane's trace as an annotation.
- **C-L680-1 / C-L649-1 (Medium, PR #44124 open) — different sink.**
  The decay-extension (§4: mult 0.25/0.75/0.9, clamp at 5 attempts)
  and the pushback × decay interaction (§5: pushback `Reset()`
  restarts the decay chain live) fold onto C-L680-1 — same 0 ms sink,
  same fix site. They are annotations, not part of this PR.
- **#39935 / #38908 — closest upstream issues, opposite/different
  symptoms.** #39935 is a hang-forever (CLOSED, opposite symptom);
  #38908 is a perAttempt crash (null call_attempt_tracer, CLOSED,
  different symptom). Neither describes a timer fire with no retry
  available cancelling a healthy call (see §8).
- **#44124 (C-L680-1 + C-L649-1, open) — no overlap.** Different
  function, different sink (0 ms backoff wedge vs cancel-on-commit).
- **The modern `retry_interceptor` has NO per-attempt timer.**
  Verified firsthand at HEAD: `retry_interceptor.cc` (366 lines)
  contains no `PerAttemptRecv`/per-attempt-recv-timer path — its
  `ShouldRetry` runs on trailers and its retry decision precedes
  any cancel (`ServerToClientGotTrailersOnlyResponse`: `ShouldRetry`
  first, then either `Sleep` + `StartAttempt` or `Commit`). No
  parallel fix is needed there. The lane's live evidence
  (GRPC_TRACE=retry "perAttemptRecvTimeout timer fired") matches
  the legacy filter's trace strings, so the legacy filter is the
  live path.

## 8. Dup screen

**RUN FRESH by this worker, 2026-12-07 ~15:xx PKT, GitHub API
`search/issues`, repo `grpc/grpc`. CLEAN — no duplicate. Re-run
immediately before filing.**

Search queries (all `repo:grpc/grpc`, `per_page=10`); raw JSONs in
`dup-screens/2026-12-07/cl1186-*-mcp.json` (MCP `search_issues` via
`github call-read-tool` — the unauthenticated curl route died with
egress timeouts, so the screen ran over the MCP route, same GitHub
API):

| Query | Total | Hits |
|---|---|---|
| `retry perAttemptRecvTimeout timer cancel healthy call CANCELLED` | 9 | Closest #39935 "Client request may hangs forever when set 'perAttemptRecvTimeout'" (closed — OPPOSITE symptom, hang not CANCELLED); #38908 "Client retry perAttemptRecvTimeout crash" (closed — crash, null call_attempt_tracer, different symptom). Rest: retry flakes, keepalive, cancel semantics. None describes a timer fire with no retry available cancelling a healthy call. |
| `perAttemptRecvTimeout timer fired no retry available throttled` | 9 | Same closest two (#39935, #38908) + #39622 (timeout-early feature request), #41036 (hang for certain retry configs — opposite symptom), #34173 (keepalive throttling). None matches. |
| `retry filter OnPerAttemptRecvTimerLocked cancel commit` | 2 | Only #39935 and #38908. None matches. |
| `maxAttempts exhausted per attempt timeout call cancelled` | 6 | #39935, #38908, #41217 (infinite max retry — feature request), #26933 (retry flake), #23342 (stall on dead host), #53 (deadline returns CANCELLED — legacy, different). None matches. |
| own open PRs (`author:Subhan1794 type:pr state:open`) | 76 | Same fresh curl result as the L1155 screen (`l1155-own-prs.json`, same day): all 76 titles scanned; only #44148 (lying-`len()` — different site) and #44095 (xDS redaction — different) flag the family keywords. None matches. (The MCP re-query of this filter returned the 3 open issues instead — the MCP filter is unreliable here; the curl cross-check stands.) |
| own open issues (`author:Subhan1794 type:issue state:open`) | 3 | #44099 / #44129 / #44130 — all PH2. None matches. |

Lane-era screen (2026-12-06, §7 of the lane note) was also CLEAN;
the screen above re-runs it fresh. Closest upstream hits ruled out
firsthand in the lane screen: #39935 (hang, opposite symptom),
#38908 (perAttempt crash, different symptom), #39622
(timeout-early feature request); the rest are flakes, keepalive,
HTTP/2 or unrelated.

## 9. Master-build re-test status

**OWED — wheel-only proof so far (R-L686-2 caveat, parent-owned).** All
live legs are on the released grpcio 1.86.0 wheel, not on a master build.
Re-verification against a master build is owed before filing. The C++
change was NOT compiled or run in-sandbox (no C++ build here); CI must
compile and run the retry-filter tests.
**Do not file until the master-build re-test passes and a fresh dup screen
runs.**

## 10. Honest limits (read before merging)

- **The fix is source-level and NOT build-verified in-sandbox**: the
  `.cc` change was verified by source analysis and diff mechanics
  only — not by compiling the C++ core or running the patched code.
  CI must compile and run the retry-filter tests.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel exhibits the CANCELLED outcome (16/20 + 19/20 pooled,
  two independent routes, controls clean), with per-leg JSONs on
  disk. The wheel is the built evidence; only the master-build
  re-test is owed.
- **No C++ regression test in the diff** (§6): the regression
  evidence is the lane's live legs. A test must be added by CI or a
  reviewer, or the PR body must state that the live legs are the
  evidence.
- **Gate deviation (owned by the lane, §0/§8 of the lane note):**
  job2c, job2d and job3b ran under NON-EMPTY gates (another lane's
  live model, L323 `l323_model.py` l1194-run2, running throughout).
  The MA2 results are deterministic (CANCELLED 10/10 then 9/10, OK
  10/10 then 9/10) and job3b reproduces job3a group-for-group, so
  no conclusion depends on the load — but the deviation is stated
  here so a reviewer can weigh it.
- **Service restart mid-lane:** the first job2b attempt was killed
  by a VM/service restart at ~06:00 PKT (only 4 PA25 groups
  complete, kept as `l1186_job2b-partial.out`); job2b was re-run in
  full and all numbers in this pack are the re-run.
- **Scope:** the fix changes only the timer-fire path. It does not
  change the double-burn (C-L1070-1), the decay wedge (C-L680-1),
  or the throttle accounting (the burn still happens).
- **Assumption:** `RetryCommit` on an un-cancelled attempt is safe
  — verified by reading `RetryCommit` (`:1850-1872`) at HEAD, which
  touches only commit state, not cancellation state.

## 11. Live verification (this pack, 2026-12-07 ~15:xx PKT)

- Lane note read in full (`lanes/L1186/NOTE-L1186-c-core-retry-filter-31.md`,
  §3b + N143 + §7); note SHA verified from the footer:
  `c97d4de8cd8e9a10922c6baeffb5559df227cdbbf2a579615b720ff90f8ecd0e`.
- Source pinned firsthand at HEAD `507a9537`: `OnPerAttemptRecvTimerLocked`
  cancels first, then calls `ShouldRetry`, then `RetryCommit` on the
  false path (`retry_filter_legacy_call_data.cc:639-677`);
  `ShouldRetry` (`:531-567`) burns via `RecordFailure` and increments
  `num_attempts_completed_`; `RetryCommit` (`:1850-1872`) touches
  only commit state; `MaybeAddBatchForCancelOp` (`:335-345`) sets
  `sent_cancel_stream_` and queues the batch into `closures`, which
  run at the end of the function; the TODO at `:654-655` confirms the
  cancel-first ordering is known-fragile.
- Modern-path check firsthand at HEAD: `retry_interceptor.cc` has no
  per-attempt recv timer; its `ShouldRetry` precedes any cancel.
- Fix built from a real edit in worktree `grpc/pr-work/c-l1186-1`
  (detached HEAD `47536d69`, fork master; sparse checkout extended
  with the fix dir). Pre-fix SHA matches hunt HEAD exactly
  (`retry_filter_legacy_call_data.cc`
  `10d19f773655766efb2dc98a198e80f348da2ecb7289752c4d73b29ff4385dec`);
  post-fix SHA: `d22429bafaf107d4a24f41fee10eea406ba3982bd86010f164f9514b0e02da89`.
- Diff verified firsthand: `git apply --check` CLEAN against a pristine
  `47536d69` worktree (`pr-work/c-l1186-1-verify`, left in place per
  the no-delete rule); applied result byte-identical to the worktree fix;
  `git apply --check --reverse` CLEAN and reverse-apply restores the
  pre-fix SHA exactly.
- Fresh dup screen run firsthand (this worker, GitHub API, see §8); CLEAN.
- Main checkout HEAD untouched (`bf2b94b0`); no files deleted, no PR/issue
  filed, no branch pushed yet, no credentials used, no schedules created,
  no builds attempted. No `MEMORY.md` edit.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified only; CI
  must compile and run the retry-filter tests (see §9/§10).
- Do NOT claim the master-build re-test passed — it is OWED (R-L686-2).
- Do NOT file without the fresh GitHub API dup screen immediately before
  filing.
- Do NOT conflate with C-L1070-1 (token drain only — the double-burn is
  NOT fixed by this diff) or with C-L680-1 / #44124 (different sink).
- Do NOT claim a C++ regression test is in the diff — there is none (§6).
- Do NOT claim the modern retry_interceptor is affected — it has no
  per-attempt timer (§7).
