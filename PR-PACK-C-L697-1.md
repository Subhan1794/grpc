# PR PACK — C-L697-1: streaming send during a retry wait that overruns the retry buffer crashes the client process (CWE-400 / CWE-755)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: C-L697-1 (lane L697, note `lanes/L697/L697-c-core-retry-filter-5-NOTE.md`, Findings row 854, High).
- Live verification: L697 `l697_stream.py` / `l697_tests.py` / `l697_smoke.py` + split-process crash attribution (`l697_server_proc.py` + `l697_client_proc.py` + `l697_split.sh`); model checker `l697_model.py` **46 checks, ALL PASS, byte-identical across 2 runs** (`l697_model_out1.txt` == `l697_model_out2.txt`, SHA `942bb23dbe11c4bc3669564cf05d7b7ca19cab7dda52ecf59825cfe362ff83a9`); trace proof `l697_trace_client.log` (501 lines, note §3a).
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (2026-12-04). All pins below are `git show 507a9537:<path>`; the retry-filter file is blob-identical between that HEAD and the live-tested grpcio 1.86.0 wheel (`retry_filter_legacy_call_data.cc` SHA256 `10d19f773655766efb2dc98a198e80f348da2ecb7289752c4d73b29ff4385dec`).
- Diff: `PR-C-L697-1.patch` — 1 file, `src/core/client_channel/retry_filter_legacy_call_data.cc`, +14/−1. Verified to apply cleanly against a pristine checkout of 507a9537 (`git apply --check` passed; re-applied diff is byte-identical to the saved patch, same SHA256 `77df93206a4caafd89f74ac524d6e17b639c242396412da3df8991f547807bf2`). Worktree: `pr-work/c-l697-1` (detached HEAD 507a9537, fix applied, only the fix file modified). Re-verified 2026-12-05 ~00:40 PKT against current master HEAD `bf2b94b0`: the file is byte-identical between 507a9537 and bf2b94b0 (net diff empty); `git apply --check` passed there and the applied diff is byte-identical to the saved patch. Copy at `diffs/c-l697-1.diff` (same SHA256).

## Proposed PR title

`[retry] Guard the committed fast path against a pending replayed send`

## Proposed PR body (paste-ready, professional)

### Issue

Fixes #40283.

A streaming call whose retry is pending crashes the whole client
process when the application sends another message during the retry
wait and that message pushes the buffered bytes over the retry
buffer. The crash is `Crash("ILLEGAL STATE: FORWARDED_BATCH")` in
`promise_based_filter.cc:446`, signal 6 (`SIGABRT`), exit 134 —
the process dies, not just the call.

Trigger (ordinary client behaviour, no attacker needed): a
bidirectional-streaming or client-streaming RPC with a retry policy;
the first attempt fails with a retryable status (transient
`UNAVAILABLE` suffices); while the retry is pending, the application
sends another message and the total buffered bytes exceed
`per_rpc_retry_buffer_size` (default 256 KiB — reached by ordinary
large-message streaming, e.g. ~13 × 20 KB messages — or at all with
a small configured buffer). No wedge or pushback is required: a
normal 2 s backoff wait crashes identically.

This is the first deterministic reproducer and exact mechanism for
the crash signature reported in #40283, where the reporter saw the
same `FORWARDED_BATCH` crash rarely and at random across concurrent
client-streaming threads and could not reproduce it.

### Root cause

`PendingBatchesAdd`
(`src/core/client_channel/retry_filter_legacy_call_data.cc:1718-1755`)
adds a `send_message` batch's `Length()` to
`bytes_buffered_for_retry_`; if the total exceeds
`per_rpc_retry_buffer_size()` (default 256 KiB,
`retry_filter.h:76`) it calls `RetryCommit` (`:1747-1752`). During a
retry wait there is no attempt in flight, so `RetryCommit(nullptr)`
only sets `retry_committed_ = true` (`:1850-1853`).

The new attempt is then created (`CreateCallAttempt` →
`StartRetriableBatches` → `AddRetriableBatches`, `:1633`, `:507`,
`:495`): first the replay batch for cached sends
(`MaybeCreateBatchForReplay`, `:245`), then
`AddBatchesForPendingBatches` (`:347`) for the pending batches.

In `AddBatchesForPendingBatches` the replayable path has a
sequencing guard for `send_message` (`:376-380`): a pending send is
skipped while a replay send is still in flight
(`completed_send_message_count_ < started_send_message_count_`).
But the committed fast path (`:451-458`) bypasses it entirely:

```cpp
if (calld_->retry_committed_ && !pending->send_ops_cached &&
    (!batch->recv_trailing_metadata || !started_recv_trailing_metadata_)) {
  AddClosureForBatch(
      batch,
      "start non-replayable pending batch on call attempt after commit",
      closures);
  calld_->PendingBatchClear(pending);
  continue;
}
```

Because the overrunning batch was never cached
(`send_ops_cached == false` — `MaybeCacheSendOpsForBatch` is only
called on the replayable path, after the fast-path test), it is
forwarded as-is on the new attempt in the same
`StartRetriableBatches` run as the replay batch. Downstream, each
promise-based filter's `SendMessage` state machine
(`promise_based_filter.cc:430-446`) allows exactly one in-flight
send: `StartOp` from `kIdle` → `kGotBatch`; a second `StartOp`
while the state is `kForwardedBatch` hits
`Crash("ILLEGAL STATE: FORWARDED_BATCH")` (`:446`) → `abort()`.

The trace shows exactly this order on attempt 2: the as-is batch is
started first (its `StartOp` passes from `kIdle`), then the replay
batch's `StartOp` arrives while the state is `FORWARDED_BATCH` and
crashes. The replayed send is started by a later
`StartRetriableBatches()` run, once the pending send is cleared, so
at the moment the fast path runs the replayed send may not have
been started yet — the replayable path's in-flight guard cannot see
it, which is why the fast path needs its own guard (see Fix).

Why the neighbouring cases pass: with no overrun the batch takes
the replayable path with the sequencing guard; with no retry pending
the batch goes to a live attempt with no replay in flight; with no
retry policy there is no retry filter wait at all; the unary
overrun commits before the first attempt, when
`retry_codepath_started_` is false, so the batch is delegated to a
committed LB call directly instead of via `CreateCallAttempt`. The
crash needs all three: a retry wait (no attempt in flight) + a
cached send to replay + a new send that overruns the buffer.

### Impact

Process crash (not a call failure) in the core client library,
reachable through ordinary API use — transient failure + continued
streaming — with no malformed input and no malicious server. Blast
radius is the whole client process; any streaming client with
retries and more than 256 KiB in flight during a retry wait is
exposed. The server stays alive.

### Reproduction (live, loopback, released grpcio 1.86.0)

Unix-domain-socket client/server; bidi or client-streaming call
with a retry policy; server fails the first attempt with retryable
`UNAVAILABLE`, then succeeds; the client sends a second message
during the retry wait. Client exit code is the verdict (server in a
separate process, stays alive in every crash leg):

- Wedge + 300 KiB second message (pushback-0, default 256 KiB
  buffer): **exit 134 (SIGABRT) ×3** (full run, single-leg smoke,
  split-process run); server alive, saw attempt 0 + attempt 1.
- Small overrun (buffer 1024 B, second message 2 KiB):
  **exit 134 ×2**; attempt 1 saw `[2048]`.
- Valid timer + overrun (backoff 2 s — no wedge at all — second
  message 300 KiB): **exit 134 ×2**.
- Just over (buffer 1024 B, second message 1000 B): **exit 134**;
  attempt 1 saw `[1000]`.
- Just under (buffer 1024 B, second message 800 B): **exit 0, OK**;
  attempt 1 saw `[2, 800]` — no commit, rescue works. The boundary
  is exact: the counted size is initial-metadata `TransportSize`
  (~100 B) + payload lengths.
- Controls, all exit 0: no overrun (200 KiB second message, default
  buffer); raised buffer (300 KiB second message, 1 MiB buffer);
  no-retry server (300 KiB second message); retry already done
  (300 KiB second message sent 0.5 s in, attempt live); no retry
  policy (300 KiB second message → `UNAVAILABLE`, 1 invocation).
- Client-streaming shape (buffer 1024 B, second message 2 KiB):
  **exit 134** — both streaming shapes crash.
- Half-close after the overrunning message: **exit 134**. Client
  reading only the first echo: **exit 134** — not about reading the
  big echo.

Deterministic once the three conditions hold: 9 crash legs, 0 false
negatives; the 6 neighbouring controls all pass.

Trace proof (`GRPC_TRACE=channel,retry`, second message 1000 B,
buffer 1024 B):

1. `SEND_MESSAGE len=1000` arrives from the surface (0.5 s into
   the retry wait).
2. `retry_filter_legacy_call_data.cc:1749: exceeded retry buffer
   size, committing`; `:1853: committing retries`.
3. `creating call attempt` (attempt 2).
4. `adding batch (start non-replayable pending batch on call
   attempt after commit): SEND_MESSAGE len=1000`; the same
   `StartRetriableBatches` run also starts `SEND_INITIAL_METADATA`
   (with `grpc-previous-rpc-attempts: 1`), `RECV_INITIAL_METADATA`,
   `RECV_MESSAGE`.
5. `message_size: SendMessage.StartOp st=IDLE` (the as-is batch's
   `StartOp` passes).
6. `adding batch (start replay batch on call attempt): SEND_MESSAGE
   len=2` (the first message's replay starts).
7. `message_size: SendMessage.StartOp st=FORWARDED_BATCH`;
   `promise_based_filter.cc:446] ILLEGAL STATE: FORWARDED_BATCH`,
   then abort (exit 134).

### Fix

In `AddBatchesForPendingBatches`, do not take the as-is path for a
`send_message` batch while a replayed send is still owed or in
flight on this attempt. The guard is
`completed_send_message_count_ == calld_->send_messages_.size()` —
all cached sends have been started and completed on this attempt —
which is the conjunction of the two tests the function already
applies elsewhere: the replayable path's in-flight test
(`completed_send_message_count_ < started_send_message_count_`,
`:376`) and the owed test (`started_send_message_count_ <
send_messages_.size()`, as in `HaveSendOpsToReplay()`, `:206`, and
`PendingBatchContainsUnstartedSendOps`, `:189`). Both halves are
needed: at the moment the fast path runs, the replayed send is
owed but not yet started (`MaybeCreateBatchForReplay` declines to
create it while a send is pending from the surface, `:259-261`), so
an in-flight-only test would pass `0 < 0` and miss the crash.

The batch then falls through to the replayable path below, which
caches the send ops (`MaybeCacheSendOpsForBatch`, `:1642`) and
sequences them behind the replay via the `:376` guard; the skipped
batch is re-driven when the replayed send completes
(`BatchData::OnComplete` → `AddClosuresForReplayOrPendingSendOps`,
`:1281`). This reuses only existing machinery — no new mechanism.
The fast path is preserved in the common post-commit steady state
(all cached sends completed), so there is no behaviour change for
calls with nothing left to replay.

```cpp
    // - The batch does not contain a send_message op while a replayed
    //   send_message op is still owed or in flight on this attempt.
    //   The replayed send is started by a later StartRetriableBatches()
    //   run, once the pending send is cleared, so it may not have been
    //   started yet at this point and the guard above cannot see it.
    //   Forwarding this batch as-is would start a second send on the
    //   attempt, and the downstream SendMessage state machine allows
    //   only one in-flight send per attempt (see
    //   promise_based_filter.cc, "ILLEGAL STATE: FORWARDED_BATCH").
    //   Falling through to the replayable path below caches the send
    //   ops and sequences them behind the replay via the guard above.
    if (calld_->retry_committed_ && !pending->send_ops_cached &&
        (!batch->recv_trailing_metadata || !started_recv_trailing_metadata_) &&
        (!batch->send_message ||
         completed_send_message_count_ == calld_->send_messages_.size())) {
```

The guard sits in the fast-path condition
(`retry_filter_legacy_call_data.cc:462-465` post-patch). It is safe
because the fall-through is the exact path the no-overrun case
already takes live (the just-under control above rescues through
it), and the re-drive after the replayed send completes is the
filter's existing completion path.

### Tests

- End-to-end regression test (sketch, to be added in
  `test/core/end2end/tests/`, following the shape of
  `retry_cancel_during_delay.cc`): a bidi (and a client-streaming)
  call with a retry policy and a small `per_rpc_retry_buffer_size`
  (e.g. 1024 B); the client sends a first message, the server fails
  the first attempt with a retryable status, and the client sends a
  second message during the retry wait that takes the buffered total
  over the limit — the call must complete successfully instead of
  aborting the process (previously `SIGABRT`, exit 134). Boundary
  cases: a second message just under the limit must complete, and
  the no-overrun case must be unaffected.
- Note the gap in the existing coverage: the current buffer tests
  (`retry_exceeds_buffer_size_in_delay.cc`,
  `retry_exceeds_buffer_size_in_initial_batch.cc`,
  `retry_exceeds_buffer_size_in_subsequent_batch.cc`) are all unary
  with no cached send at commit time, so none of them exercises the
  replay collision — the new test needs a cached first message, i.e.
  a streaming call.
- The fix is source-verified only, NOT build-verified in this
  environment (no C++ build available here); CI must validate the
  fix and the regression test.

### Relationship to earlier reports (dup screen)

This is the first deterministic reproducer and exact mechanism for
an open crash report, and it is not a fix for a different site's
rejected PR:

- **#40283 "Crash (ILLEGAL STATE: FORWARDED_BATCH) in
  promise_based_filter.cc during client-side streaming"** (2025-07-23,
  **OPEN**, P2, untriaged, updated 2026-08-18): **same crash
  signature, same component, same streaming shape.** The reporter
  (C++, gRPC 1.73.1) saw a rare, random crash across ~20 concurrent
  client-streaming threads (~20 KB messages, ~2 MB per event, 4G/LTE)
  and could NOT reproduce it; their API-misuse probes (shared writer,
  Write-after-Finish, repeated TryCancel, network drop, deadline
  expiry) never produced it. They never mention a retry policy, so
  whether their field crashes were this mechanism is unproven — but
  their ~2 MB/event volume is consistent with exceeding a 256 KiB
  retry buffer if retries were configured. No maintainer diagnosis,
  no fix merged. This PR is therefore not a duplicate report: it is
  the fix for that signature, with the first deterministic reproducer
  and exact mechanism. Do not file it as if #40283 did not exist —
  the PR title/body cite it (`Fixes #40283`).
- **PR #43152 "[RetryFilter] Fix #40283: Ensure all in-flight ops
  complete before switching to the fast path"** (2026-08-05,
  **closed UNMERGED** 2026-08-18): targeted a DIFFERENT site —
  `MaybeSwitchToFastPath` (the commit-to-LB-call switch, `:215`),
  not the `AddBatchesForPendingBatches` committed-batch path fixed
  here — and maintainer markdroth said it "does not appear to be
  related to this issue". Not a fix for C-L697-1; its description
  mentions "segfaults in StartRetriableBatch", a different symptom.
  This PR must not be mistaken for a duplicate of #43152.
- Other searches returned nothing: "promise_based_filter +
  SendMessage + crash" → 0 results. No upstream issue or PR
  mentions the retry-buffer overrun, the committed fast path, or a
  deterministic `FORWARDED_BATCH` reproducer.

## Filing notes

- File as ONE PR fixing #40283; the title and body above already
  frame it that way ("Fixes #40283"). Do not file it as a new issue
  — the issue already exists open and untriaged; the PR is the fix
  for it. (The lane note left the framing — new issue citing #40283
  vs reproducer comment on #40283 — to the parent; the PR route
  above is the recommended one since a verified fix exists.)
- Fresh GitHub API dup screen owed immediately before filing (search
  `FORWARDED_BATCH`, `promise_based_filter SendMessage crash`, and
  the #40283 / #43152 family for any new fix PR).
- Suggested branch name: `fix/c-l697-1-forwarded-batch`.
- Honest limits to keep in the PR (already in the body): the fix is
  source-verified only here; CI must build and run the regression
  test. The trace and the 13-leg discrimination table are in the
  lane note (`lanes/L697/L697-c-core-retry-filter-5-NOTE.md` §2/§3a)
  and should be attached or linked in the PR if the maintainer asks
  for the reproducer.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not;
  no C++ build in this environment).
- No claim that #40283's field crashes are proven to be this
  mechanism (unproven — the reporter never mentions a retry policy;
  only the signature, component, shape, and volume are consistent).
- No claim that PR #43152 was "the same fix" or that it fixed
  anything (closed unmerged, different site, maintainer-rejected as
  unrelated).
- No claim about the unary overrun case (it commits before the first
  attempt and never reaches this path) or about hedging (no live
  hedging path exists; hedgingDelay spellings probed were inert).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.

## Pack-only notes (not for the PR body)

- **Fix-shape judgment call (read before filing):** the lane note's
  fix wording suggests mirroring the replayable path's
  `completed_send_message_count_ < started_send_message_count_`
  guard literally. That literal guard does NOT fix this crash, and
  the pack deliberately does not use it alone. At the moment
  `AddBatchesForPendingBatches` evaluates the overrunning batch, no
  replay send has been started yet — `MaybeCreateBatchForReplay`
  (`:259-261`) declines to create one while `pending_send_message_`
  is true — so `completed == started == 0` and the literal test
  passes `0 < 0`. The §3a trace proves it: the as-is m2 batch is
  added at 19.380460 before any replay send exists; the m1 replay
  is added later (19.381514) from a subsequent
  `StartRetriableBatches` run driven by another batch's completion.
  The pack's guard (`completed == send_messages_.size()`) covers
  both the owed-but-unstarted case and the in-flight case, and is
  still a mirror of existing guards — the conjunction of the `:376`
  in-flight test and the `HaveSendOpsToReplay()` /
  `PendingBatchContainsUnstartedSendOps` owed test — not a new
  mechanism. If a maintainer prefers the literal mirror, point them
  at the trace: it fails the reproducer.
- **Scope boundary, stated plainly:** the fix covers
  filter-generated double-starts (replay vs as-is). It does not add
  tracking for as-is vs as-is sends: once the fast path forwards a
  batch, `started_send_message_count_` is not incremented for it, so
  a second surface send arriving before the first completes would
  still be forwarded as-is. That case relies on the long-standing
  surface contract that the application issues at most one
  `send_message` at a time per call — the same contract the fast
  path has always relied on — and it is NOT what C-L697-1 verifies
  (the lane's harness awaits each write; the double-start is purely
  filter-internal). Do not claim the fix covers application-level
  double-sends.
- **Not audited:** whether the modern promise-based
  `retry_interceptor` (`src/core/client_channel/retry_interceptor.cc`)
  has an analogous committed fast path. The finding and fix are in
  the legacy filter only, which is what the live legs exercised
  (grpcio 1.86.0). Worth a check before filing if the parent wants
  it, but it is outside this pack's scope.
- **Also closed by lane L697 (not rows, for context):** R-L680-2
  (later surface batches rescue the streaming wedge) and R-L649-4
  (transparent-retry hot spin grows RSS ~150–320 MB/s unbounded,
  explaining L649's two OOM kills). Neither is part of this PR.
