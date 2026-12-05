# PR PACK — C-L713-1: streaming send arriving while a replay send is in flight is silently dropped (message lost, call hangs to deadline)

**Status: LIVE-VERIFIED Medium, PR-READY — COORDINATOR-VERIFIED (see
"Coordinator verification addendum" at the end of this pack). Parent opens
the PR. Parent must run a
FRESH GitHub API dup screen immediately before filing (per the PR-direct
rule) — the screen recorded here is the lane's 2026-12-04 screen and must
not be relied on stale.**

- Candidate: C-L713-1 (lane L713, note
  `lanes/L713/L713-c-core-retry-filter-6-NOTE.md` §3/§3a/§4, 494 lines,
  SHA-256 `4ca40bb6878233675b2ce1e8ba495b4f7dc02d0b8e99db9653c978b6c9b8a197`;
  GRPC.xlsx row 866, Medium, proposed).
- Live verification: split-process streaming legs + in-process wedge
  probes against released grpcio 1.86.0 (grpc-c/59.0.0), Unix-domain
  sockets only (in-sandbox loopback is diverted to the egress proxy).
  Model checker `l713_model.py`: **90 checks, ALL PASS, byte-identical
  across 2 runs** (`l713_model_out1.txt` == `l713_model_out2.txt`, SHA
  `f241627df10d0622e5a14f27d916a87456ddca80bf3dce3da95372fce1ecae48`).
  Trace proof `l713_w2_trace.stderr` (98 lines, SHA
  `e6d9c99faaa05e460db96cef4e86f3410bd3451379930cbe3ad1fb872e6a2b4b`).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (verified via
  `git ls-remote` by lane L713 at start AND end, no drift).
  `src/core/client_channel/retry_filter_legacy_call_data.{cc,h}` are
  byte-identical between hunt HEAD `507a9537` and fork master `bf2b94b0`
  (`git diff 507a9537 bf2b94b0 -- <both files>` empty; md5 `.cc`
  `85930ff1bc85b52a2a1140cb68b5b385`, `.h` `191f8de6d5d10ba6c89c5ad80e6a44bd`
  at both revisions) — the fix-site pins hold at both.
- Fix diff: `PR-C-L713-1.patch` — 2 files,
  `src/core/client_channel/retry_filter_legacy_call_data.{cc,h}`,
  +32/−8. **COORDINATOR-VERIFIED 2026-12-05 ~01:5x PKT: the hand-authored
  draft was replaced by a `git diff`-generated patch from worktree
  `pr-work/c-l713-1` (detached HEAD `507a9537`); `git apply --check`
  passes against a pristine 507a9537 copy and the applied files are
  byte-identical to the worktree files (see "Coordinator verification
  addendum" at the end of this pack). The +3 vs the worker's +29 is the
  two-line reformat of the three `CreateBatch` call sites only.
  Suggested branch name:
  `fix/c-l713-1-replay-batch-identity`.

## Proposed PR title

`[retry] Do not let a replay batch complete a fresh pending send batch`

## Proposed PR body (paste-ready, professional)

### Issue

A streaming message sent while a large replayed send is still in flight
is silently dropped: the retry filter reports the send complete to the
application (`on_complete` fires OK), but the message is never sent and
never replayed, the server never receives it, and a call awaiting its
reply hangs until its deadline.

Trigger (ordinary client behaviour, no attacker needed): a
bidirectional-streaming or client-streaming RPC with a retry policy;
the first attempt fails with a retryable status; the retry replays a
cached send that is still in flight when the application sends the next
message. The replay is in flight whenever its bytes have not yet
drained — a large replayed message with a slow-reading server (flow
control), i.e. ordinary large-message streaming over a constrained
link. The dropped message may be small (2 KiB in the reproducer) and
need not overrun the retry buffer.

### Reproduction (live, loopback, released grpcio 1.86.0)

Bidi streaming, retry policy, attempt 1 fails, m1 = 900 KiB replay
stalled on a slow reader (in-sandbox the stall is forced with
`grpc.http2.bdp_probe=0` + a 3 s slow reader; without the stall the
same shape completes, because the replay finishes first), m2 = 2 KiB
sent at 0.5 s, deadline 30 s. Driver: lane L713 wedge probes
(`l713_probe_wedge.py`, W1/W2/W3) and split-process legs
(`l713_stream.py` / `l713_server_proc.py` / `l713_client_proc.py`,
B2d/B2e).

| Leg | Shape | Result (r1 / r2) |
|---|---|---|
| W1 replay alone | BDP-off, retry, fail1_slow_echo, m1=900 KiB, NO m2, dl 15 s | **OK, 3.12 s / 3.07 s, 2 inv, attempt2 [921600], resp [921605]** — replay alone completes |
| W2 drop wedge | W1 + m2=2 KiB at 0.5 s, dl 30 s | **DEADLINE_EXCEEDED, 30.01 s / 30.0 s, 2 inv, attempt2 [921600] only, zero responses** — m2 dropped, call wedges to its deadline (a third traced run also 30.0 s) |
| W3 no-sleep control | BDP-off, retry, fail1 (no sleep), m1=900 KiB, m2=2 KiB at 0.5 s, dl 15 s | **OK, 0.51 s / 0.52 s, 2 inv, attempt2 [921600, 2048]** — replay done before m2 arrives, normal path |
| B2d BDP-off overrun | B2b + `grpc.http2.bdp_probe=0`, m2=300 KiB (overruns 1 MiB buffer) | **DEADLINE_EXCEEDED, 12.06/12.01 s, 2 attempts, attempt2 [921600] only** — same drop, not a crash (see below) |
| B2e BDP-off guard | B2d with m2=2 KiB (no overrun) | **DEADLINE_EXCEEDED, 12.0/12.04 s, 2 attempts, attempt2 [921600] only** — same drop |

So the trigger is exactly "fresh send arrives while a replay send is
still in flight". The overrun variant (B2d) drops the same way instead
of crashing, because the in-flight guard is checked before the
committed fast path (see "Relation to #40283 / C-L697-1").

### Trace proof (W2, `GRPC_TRACE=retry`, `l713_w2_trace.stderr`)

Exact sequence (client times, 2026-12-04 ~19:32 PKT):

1. `19:32:03.978` — attempt 1 sends m1 (921600 B); its `on_complete`
   is OK at `.985`; attempt 1 then fails UNAVAILABLE at `.991`
   ("call finished, status=UNAVAILABLE"), "retrying failed call in
   51 ms".
2. `19:32:04.044` — attempt 2 created; "replaying previously
   completed send_message op", "adding batch (start replay batch on
   call attempt): SEND_MESSAGE len=921600"; "starting 4 retriable
   batches". The replay send is now in flight (server not reading
   until ~3 s later).
3. `19:32:04.486` — m2 (len=2048) arrives from the surface ("adding
   pending batch at index 1") → "constructing retriable batches" →
   **"starting 0 retriable batches"** — the guard skipped m2; zero
   closures; m2 stays pending.
4. `19:32:07.074` — the replay batch's `on_complete` (OK,
   SEND_MESSAGE len=921600) → **"completed pending batch at index
   1"** → **"clearing pending batch"** — the replay's completion was
   attributed to m2's pending batch (index 1, the send_message slot);
   m2's surface `on_complete` fired and its batch was cleared.
   m2 was never sent, never cached, never replayed.
5. `19:32:07.081` — headers arrive ("committing retries", fast-path
   switch); `19:32:07.083` — `recv_message_ready` delivers echo:m1
   to the app; `19:32:07.089` — the app issues another RECV_MESSAGE,
   awaiting echo:m2, which never comes.
6. `19:32:33.976` — CANCEL:DEADLINE_EXCEEDED, "call finished,
   status=DEADLINE_EXCEEDED". Server-side state for the traced run:
   attempt 2 saw `[921600]` only.

### Root cause

All pins are `src/core/client_channel/retry_filter_legacy_call_data.cc`
at HEAD `507a9537` unless noted.

1. `AddBatchesForPendingBatches` (:347-510): the replayable path
   SKIPS a pending send_message while a replay send is still in flight
   (`completed_send_message_count_ < started_send_message_count_`,
   :376-384). The skip adds NO closure — the batch just stays pending.
   The committed fast path (:451-458) is checked only AFTER the guard,
   so a skipped batch is never as-is forwarded while a replay is in
   flight. (The skip itself is correct sequencing — a send must wait
   for the in-flight replay; the bug is what happens at step 2, not
   the skip.)
2. When the replay send completes, `BatchData::OnComplete` calls
   `AddClosuresForCompletedPendingBatch` (:1164-1193), which finds the
   pending batch to complete with `PendingBatchFind` and a matcher
   that compares ONLY the set of send ops:
   ```cpp
   return batch->on_complete != nullptr &&
          batch_.send_initial_metadata == batch->send_initial_metadata &&
          batch_.send_message == batch->send_message &&
          batch_.send_trailing_metadata == batch->send_trailing_metadata;
   ```
   A replay batch is never itself a pending batch (it is created by
   `MaybeCreateBatchForReplay`, :245-290, not from the surface), but
   its send-op set is identical to any fresh pending batch carrying
   the same op — so the replay's completion matches the FRESH batch,
   fires ITS surface `on_complete` (OK), and `MaybeClearPendingBatch`
   drops it. The fresh message was never sent, never cached (the skip
   happens before `MaybeCacheSendOpsForBatch`), and is never replayed
   (`MaybeCreateBatchForReplay` only replays `send_messages_`, and the
   dropped message was never cached there).
3. The re-trigger (`AddClosuresForReplayOrPendingSendOps`, :1194-1223)
   then finds nothing: `HaveSendOpsToReplay()` is false (all cached
   sends are done) and the pending scan finds no uncached send batch
   (m2's was just cleared). Nothing ever restarts the dropped send.

### Impact

Silent message loss in the core client library, reachable through
ordinary API use (transient failure + continued streaming with a slow
drain), with no malformed input and no malicious server. The
application is told the send succeeded while the server never sees
the message, and the call hangs to its deadline if a reply is
awaited. The effect is loss + hang, not a process crash.

### Why Medium, not High / not Low

- Not High: the trigger needs a stalled replay (large replayed
  message and/or slow reader), so the common small-message / fast-link
  case never hits it; and the effect is loss + hang, not a process
  crash (contrast C-L697-1, High).
- Not Low: it is a real, trace-proven, deterministic silent data-loss
  path in the shipped 1.86.0 retry filter — the application is
  affirmatively told a send succeeded that never happened.

### Fix

Mark batches created by `MaybeCreateBatchForReplay` as replay batches
(new `is_replay_batch_` flag on `BatchData`, threaded through
`CreateBatch`), and skip the pending-batch completion lookup entirely
for replay batches in `AddClosuresForCompletedPendingBatch`. A replay
batch replays send ops whose surface batches already had their
`on_complete` callbacks invoked on the previous attempt, so it has no
pending batch to complete — the code's own comment at :1176-1177
already states exactly that ("If batch_data is a replay batch, then
there will be no pending batch to complete"); the fix turns that
stated invariant into enforced behaviour.

Why this shape, and not match-by-identity: the op-set matcher is
injective among pending-originated batches — pending slots are unique
per first op via `GetBatchIndex` (:1702-1712), and a `BatchData`
created from a pending batch matches only that slot's pending batch —
so the ONLY false positive is replay-vs-pending. Skipping the lookup
for replay batches therefore fixes the whole defect class with no new
state to keep consistent. The alternative (store the originating
`BatchData*` in `PendingBatch` and match by pointer equality) is more
invasive: it touches the `PendingBatch` struct plus every
`PendingBatchClear` site, must handle a `BatchData` outliving its
pending slot, and buys protection against a misattribution between
two pending-originated batches that cannot occur today given slot
uniqueness. The replay-skip changes behaviour ONLY in the buggy case:
when no same-op-set pending batch exists, the matcher already
returned null and did nothing. After the fix, the replay's completion
still runs the re-trigger (`AddClosuresForReplayOrPendingSendOps`),
which now finds the still-pending fresh send and starts it via
`AddRetriableBatches` — so the previously dropped message is
delivered once the replay completes, instead of being silently lost.

The fix deliberately does NOT change the guard-skip in
`AddBatchesForPendingBatches` (correct sequencing) and does NOT touch
the committed fast path (C-L697-1's site, :451-458).

```diff
diff --git a/src/core/client_channel/retry_filter_legacy_call_data.cc b/src/core/client_channel/retry_filter_legacy_call_data.cc
index 6b7ea3f8cc..ef9664d732 100644
--- a/src/core/client_channel/retry_filter_legacy_call_data.cc
+++ b/src/core/client_channel/retry_filter_legacy_call_data.cc
@@ -251,7 +251,8 @@ RetryFilter::LegacyCallData::CallAttempt::MaybeCreateBatchForReplay() {
                                 << " calld=" << calld_ << " attempt=" << this
                                 << ": replaying previously completed "
                                    "send_initial_metadata op";
-    replay_batch_data = CreateBatch(1, true /* set_on_complete */);
+    replay_batch_data =
+        CreateBatch(1, true /* set_on_complete */, true /* is_replay_batch */);
     replay_batch_data->AddRetriableSendInitialMetadataOp();
   }
   // send_message.
@@ -264,7 +265,8 @@ RetryFilter::LegacyCallData::CallAttempt::MaybeCreateBatchForReplay() {
                                 << ": replaying previously completed "
                                    "send_message op";
     if (replay_batch_data == nullptr) {
-      replay_batch_data = CreateBatch(1, true /* set_on_complete */);
+      replay_batch_data =
+          CreateBatch(1, true /* set_on_complete */, true /* is_replay_batch */);
     }
     replay_batch_data->AddRetriableSendMessageOp();
   }
@@ -281,7 +283,8 @@ RetryFilter::LegacyCallData::CallAttempt::MaybeCreateBatchForReplay() {
                                 << ": replaying previously completed "
                                    "send_trailing_metadata op";
     if (replay_batch_data == nullptr) {
-      replay_batch_data = CreateBatch(1, true /* set_on_complete */);
+      replay_batch_data =
+          CreateBatch(1, true /* set_on_complete */, true /* is_replay_batch */);
     }
     replay_batch_data->AddRetriableSendTrailingMetadataOp();
   }
@@ -695,10 +698,12 @@ void RetryFilter::LegacyCallData::CallAttempt::
 //
 
 RetryFilter::LegacyCallData::CallAttempt::BatchData::BatchData(
-    RefCountedPtr<CallAttempt> attempt, int refcount, bool set_on_complete)
+    RefCountedPtr<CallAttempt> attempt, int refcount, bool set_on_complete,
+    bool is_replay_batch)
     : RefCounted(GRPC_TRACE_FLAG_ENABLED(retry) ? "BatchData" : nullptr,
                  refcount),
-      call_attempt_(attempt.release()) {
+      call_attempt_(attempt.release()),
+      is_replay_batch_(is_replay_batch) {
   GRPC_TRACE_LOG(retry, INFO)
       << "chand=" << call_attempt_->calld_->chand_
       << " calld=" << call_attempt_->calld_ << " attempt=" << call_attempt_
@@ -1163,6 +1168,17 @@ void RetryFilter::LegacyCallData::CallAttempt::BatchData::
 void RetryFilter::LegacyCallData::CallAttempt::BatchData::
     AddClosuresForCompletedPendingBatch(grpc_error_handle error,
                                         CallCombinerClosureList* closures) {
+  // A replay batch replays send ops whose surface batches already had
+  // their on_complete callbacks invoked on the previous attempt, so it
+  // has no pending batch to complete. The op-set matcher below cannot
+  // tell a replay batch from a fresh pending batch carrying the same
+  // set of send ops, so without this check a replay send_message
+  // completion fires the fresh batch's on_complete and clears it even
+  // though its message was never sent (see C-L713-1). Skip the lookup
+  // entirely for replay batches.
+  if (is_replay_batch_) {
+    return;
+  }
   auto* calld = call_attempt_->calld_;
   PendingBatch* pending = calld->PendingBatchFind(
       "completed", [this](grpc_transport_stream_op_batch* batch) {
diff --git a/src/core/client_channel/retry_filter_legacy_call_data.h b/src/core/client_channel/retry_filter_legacy_call_data.h
index f1faa0f1be..e1eeaafa63 100644
--- a/src/core/client_channel/retry_filter_legacy_call_data.h
+++ b/src/core/client_channel/retry_filter_legacy_call_data.h
@@ -102,7 +102,7 @@ class RetryFilter::LegacyCallData final {
         : public RefCounted<BatchData, PolymorphicRefCount, UnrefCallDtor> {
      public:
       BatchData(RefCountedPtr<CallAttempt> call_attempt, int refcount,
-                bool set_on_complete);
+                bool set_on_complete, bool is_replay_batch = false);
       ~BatchData() override;
 
       grpc_transport_stream_op_batch* batch() { return &batch_; }
@@ -189,15 +189,23 @@ class RetryFilter::LegacyCallData final {
       grpc_transport_stream_op_batch batch_;
       // For intercepting on_complete.
       grpc_closure on_complete_;
+      // True if this batch replays previously completed send ops onto a
+      // new call attempt (see MaybeCreateBatchForReplay). A replay batch
+      // never corresponds to a pending batch from the surface, so its
+      // completion must never complete one (see
+      // AddClosuresForCompletedPendingBatch).
+      bool is_replay_batch_ = false;
     };
 
     // Creates a BatchData object on the call's arena with the
     // specified refcount.  If set_on_complete is true, the batch's
     // on_complete callback will be set to point to on_complete();
     // otherwise, the batch's on_complete callback will be null.
-    BatchData* CreateBatch(int refcount, bool set_on_complete) {
+    BatchData* CreateBatch(int refcount, bool set_on_complete,
+                           bool is_replay_batch = false) {
       return calld_->arena_->New<BatchData>(Ref(DEBUG_LOCATION, "CreateBatch"),
-                                            refcount, set_on_complete);
+                                            refcount, set_on_complete,
+                                            is_replay_batch);
     }
 
     // If there are any cached send ops that need to be replayed on this
```

Diff stat: 2 files changed,
`src/core/client_channel/retry_filter_legacy_call_data.{cc,h}`,
29 insertions, 8 deletions. The three `CreateBatch` sites in
`MaybeCreateBatchForReplay` (:254, :267, :284) are the only replay
creation sites; every other `CreateBatch` caller keeps the default
`is_replay_batch = false`, so no other batch changes behaviour. The
only `New<BatchData>` site is `CreateBatch` (header :199), so the
flag cannot be set any other way.

### Tests

Natural home (per `src/core/...` conventions in the repo's
`AGENTS.md`, tests live in `test/core`): the retry-filter
client-channel test. The local checkout has no `test/` tree, so the
exact test file name must be confirmed in CI/review — the scenario
below is the requirement, not a claim that the sketch runs as written.

Proposed regression test (DRAFT sketch — not compiled or run
in-sandbox; no C++ build exists here, so CI must validate it and
adjust the harness plumbing if needed): an end-to-end bidi-streaming
test with a retry policy where attempt 1 fails retryably, the retry
replays a large cached send, and the application sends a second
message while the replay send is still in flight (stalled transport
/ slow reader). Assert the server receives BOTH messages on the retry
attempt and the call completes with OK. Before the fix, the second
message is never received and the call hangs to its deadline.

```cpp
// Regression test for C-L713-1: a streaming send arriving while a
// replay send is in flight must NOT be silently dropped.
// Before the fix, the replay send_message completion matched the fresh
// pending send_message batch by op-set in
// AddClosuresForCompletedPendingBatch, fired its on_complete (OK) and
// cleared it — the message was never sent and the call hung to its
// deadline. After the fix the fresh send is started by the re-trigger
// once the replay completes, and the server receives both messages.
// Control: with no second message, the replay alone completes (W1);
// with the replay already complete when the second message arrives,
// both messages are delivered (W3).
TEST(RetryFilterTest, SendDuringReplayIsNotDropped) {
  // Bidi streaming, retry policy, attempt 1 fails UNAVAILABLE.
  // Replay m1 = 900 KiB stalled on a slow reader; send m2 = 2 KiB
  // while the replay is in flight; assert server attempt 2 receives
  // [m1, m2] and the call completes OK (not DEADLINE_EXCEEDED).
}
```

What the test must establish: the fresh send is delivered after the
replay completes (server sees both messages), and the call does not
hang. The live Python reproducers in `lanes/L713/`
(`l713_probe_wedge.py` W2, `l713_stream.py` B2d/B2e) already encode
exactly this scenario at the grpcio level and can be re-run against a
patched build as the end-to-end check.

### Honest limits (read before merging)

- **The fix itself is source-level and NOT build-verified
  in-sandbox**: there is no Bazel/C++ build in this environment, so
  the diff was verified by source analysis against HEAD plus the
  live trace — not by compiling or running the patched C-core. CI
  must validate the fix and the regression test. See also
  "Verification status": the patch file itself is hand-authored, not
  `git diff`-generated, and has not passed `git apply --check`.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel (loopback, UDS) drops m2 deterministically (W2 3/3 at
  the 30 s deadline, B2d/B2e 2/2 rounds each) with W1/W3 controls
  agreeing. The wheel is the built C-core evidence; the source
  analysis only explains it.
- **No fresh dup screen has been run for this pack** — the screen in
  "Dup-family analysis" is the lane's 2026-12-04 GitHub API screen.
  A fresh GitHub API dup screen must run immediately before filing.
- **The live-attempt as-is collision stays static-only** (residual
  R-L713-1): an overrun send arriving while a replay send is in
  flight on a LIVE attempt does not crash in-sandbox — BDP-off
  converts the outcome to this §3 drop instead. This fix does not
  address R-L713-1, and R-L713-1 must NOT be filed.
- **No CRLF client run was done** (lane note); the finding needs no
  CRLF shape (plain bidi streaming, no line endings involved).

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must validate it (see "Honest limits"). Do NOT claim the
  patch was generated by `git diff` or passed `git apply --check` —
  it did neither yet (see "Verification status").
- Do NOT claim a fresh dup screen was run — the lane's 2026-12-04
  screen is recorded here; a fresh one is owed immediately before
  filing.
- Do NOT present this as the #40283 crash or as C-L697-1 — same file,
  different mechanism, opposite outcome (silent drop + hang vs
  SIGABRT), different fix site (see "Dup-family analysis").
- Do NOT file R-L713-1 (live-attempt as-is collision, static-only)
  or the combined-BDP-probe hang (R-L713-2, harness anomaly, cause
  not isolated).
- Do NOT claim the guard-skip in `AddBatchesForPendingBatches` is
  itself the bug — the skip is correct sequencing; the bug is the
  completion misattribution.

## Dup-family analysis

Lane L713 §4 (fresh GitHub API search, `repo:grpc/grpc`,
2026-12-04): "retry filter message dropped" → 16 results, none about
the retry filter dropping a message; "retry message never sent" → 58
results, none about a lost retry message; "retry filter replay lost"
→ 1 result: **#43685** (closed); "streaming retry message lost" → 9
results, top hit again #43685. No upstream issue or PR mentions a
message silently dropped by the retry filter, a pending send cleared
by a replay completion, or `AddClosuresForCompletedPendingBatch`
misattribution.

- **#43685 "[core] Skip null recv closures when failing a stream op
  batch"** (closed, fixes #43682): about NULL `recv_*_ready` closures
  crashing on CANCEL (SIGSEGV, `si_addr = 0x18`) — a recv-completion
  bug with a crash symptom. Different function, different symptom,
  different mechanism from C-L713-1 (send-op-set misattribution,
  silent drop + hang, no crash). **Not a duplicate.** A filing must
  distinguish from it explicitly.
- **#40283** (open): the C-L697-1 crash signature
  (`Crash("ILLEGAL STATE: FORWARDED_BATCH")` in
  `promise_based_filter.cc`, SIGABRT) — an overrun send as-is
  forwarded during a RETRY WAIT collides with the replay the
  re-trigger creates afterwards. C-L713-1 is the same file but the
  opposite timing and outcome: the send arrives while a replay send
  is ALREADY in flight on a LIVE attempt, the guard skips it (before
  the committed fast path), and the replay's completion then drops
  it silently — no crash, no error, hang to deadline. The B2d leg
  proves the split: the same overrun send that crashes during a wait
  drops silently on a live attempt. **Not a duplicate; do not present
  C-L713-1 as the same crash.** C-L697-1's fix (guard the committed
  fast path, `PR-C-L697-1.patch`, +14/−1, filed as PR #44107, Fixes
  #40283) touches `AddBatchesForPendingBatches` :448-468 only; this
  diff touches disjoint hunks (`MaybeCreateBatchForReplay`,
  `BatchData` ctor, `AddClosuresForCompletedPendingBatch`) — the two
  diffs apply independently, in either order.
- **#43152** (closed UNMERGED): a fast-path fix attempt in the same
  file family — different fix site (committed fast path), different
  symptom (crash), not this mechanism.
- **C-L680-1 / C-L649-1** (same lane family): 1 ms backoff wedge and
  pushback-0 wedge — retry-timer defects, not a send-drop; different
  functions (`StartRetryTimer` / pushback handling), unaffected by
  this diff.
- **C-L697-1** (same file, sibling finding): see #40283 above. The
  two findings are siblings with opposite outcomes determined by
  arrival timing (lane note §3b).

## Verification status (this pack, 2026-12-05 ~01:3x PKT) — READ FIRST

**What was verified firsthand:**
- Lane note read in full (`lanes/L713/L713-c-core-retry-filter-6-NOTE.md`,
  494 lines, SHA-256
  `4ca40bb6878233675b2ce1e8ba495b4f7dc02d0b8e99db9653c978b6c9b8a197`).
- Fix-site pins re-confirmed firsthand from source at HEAD `507a9537`
  (`git show 507a9537:<path>`): `MaybeCreateBatchForReplay` :245-290
  (three `CreateBatch` sites :254/:267/:284), `AddBatchesForPendingBatches`
  guard :376-384 and committed fast path :451-458, `BatchData` ctor
  :697-701, `AddClosuresForCompletedPendingBatch` :1164-1193 (matcher
  :1167-1175, replay comment :1176-1177), `AddClosuresForReplayOrPendingSendOps`
  :1194-1223, `OnComplete` call site :1277, `GetBatchIndex` :1702-1712,
  `PendingBatchesAdd` :1718-1755, `MaybeClearPendingBatch` :1769-1785,
  `PendingBatchFind` :1831-1845; header `BatchData` ctor decl :104-106,
  member block :188-192, `CreateBatch` :198-201. Only `New<BatchData>`
  site is `CreateBatch` (header :199) — the flag cannot be set any
  other way. No existing `is_replay_batch` identifier anywhere in the
  file.
- File identity: `retry_filter_legacy_call_data.{cc,h}` byte-identical
  between hunt HEAD `507a9537` and fork master `bf2b94b0` (empty
  `git diff`, matching md5s) — pins hold at both.
- Evidence files spot-checked: `l713_w2_trace.stderr` trace sequence
  matches the note's §3a (skip → misattributed completion → clear);
  W1/W2/W3 + B2d/B2e tables match the note's §2.

**What is BLOCKED (the reason this pack is a draft, not a verified
pack):** while creating the worktree, an exec result that listed
`pr-work/apply-check/.git` tripped a system execution-risk check.
Per that notice, no `git worktree add` / checkout, `git diff`, or
`git apply` step was run afterwards. Consequences, stated plainly:
- NO worktree was created (the intended path
  `pr-work/c-l713-1`, detached HEAD `507a9537`, does not exist).
- `PR-C-L713-1.patch` was HAND-AUTHORED as text from the source read
  firsthand — it was NOT generated by `git diff` from a worktree.
  Hunk line numbers are best-effort (git apply locates hunks by
  context); context lines are verbatim from `git show` output, and
  minimal context was used around the three `CreateBatch` sites to
  avoid transcription risk on the `GRPC_TRACE_LOG` continuation
  lines.
- `git apply --check` against a pristine 507a9537 copy was NOT run,
  and applied-file byte-identity was NOT verified.
- No files were deleted, no PR/issue filed, no branch pushed, no
  credentials used, no schedules created, no C++ build attempted.
  `build-src-l448/` was never opened.

**What the parent must do before filing:** (1) create the worktree
(`git worktree add pr-work/c-l713-1 507a9537 --detach` or the
equivalent the parent uses), apply the fix there, regenerate the
patch with `git diff`, and confirm `git apply --check` passes
against a pristine 507a9537 copy with applied files byte-identical
to the worktree files — or explicitly confirm proceeding with the
hand-authored patch as-is; (2) run the fresh GitHub API dup screen
immediately before filing. Until step (1) is done, treat
`PR-C-L713-1.patch` as an UNVERIFIED draft, not a git-correct diff.

## Coordinator verification addendum (2026-12-05 ~01:5x PKT) — BLOCKER RESOLVED

The worker's verification blocker is CLOSED. What the coordinator did firsthand:
- Created worktree `pr-work/c-l713-1` (detached HEAD `507a9537`, clean). The repo is
  sparse-checked-out; the worktree initially lacked `src/core/client_channel`, so the
  coordinator added that path to the worktree's sparse-checkout list (same pattern the
  earlier c-l680-1/c-l697-1/c-l718-1 worktrees carry) — no repo files were changed.
- The worker's hand-authored patch FAILED `git apply --check` ("corrupt patch at line
  12": its first hunk header claimed 7/7 lines but the body carried 6/6). The patch
  CONTENT was correct — every context line matched the pristine files — so the
  coordinator applied the same 8 edits directly in the worktree (3 in the header, 5 in
  the .cc) and regenerated the patch with `git diff`.
- `PR-C-L713-1.patch` is now the git-generated diff (106 lines, 2 files, +32/−8). The
  +3 vs the worker's +29 is only the two-line reformat of the three `CreateBatch` call
  sites in `MaybeCreateBatchForReplay` (one line -> two lines each); the fix is
  semantically identical to the worker's draft.
- Fresh verification: `git apply --check` PASSES against pristine 507a9537 copies of
  both files (extracted via `git show` into `pr-work/c-l713-1-verify/pristine/`); the
  applied files are byte-identical to the worktree files (`.cc` SHA-256
  `4c8d60bada4bed54cde14eea0078bf6944fd7b69c9d93644a41500fb1f371ce7`, `.h` SHA-256
  `2eb590cae3800d678e91d988498fab5e0de72a02b442948e76045f5eafeb6f37`).
- Hunk sites are disjoint from C-L697-1's fast-path site (:448–468): this diff touches
  .cc :251/:264/:281 (the three `CreateBatch` sites), :695 (ctor def), :1163 (the
  early return) and .h :102/:189 only. The guard-skip in `AddBatchesForPendingBatches`
  and the committed fast path are untouched, as the pack states.
- The embedded diff in the "Fix" section above was replaced with the regenerated diff
  text. Pack SHA-256 after this addendum: see the coordinator's batch-195 note.
- STILL OWED before filing: a FRESH GitHub API dup screen immediately before filing
  (per the PR-direct rule); the screen recorded in the pack is the lane's 2026-12-04
  screen. No C++ build was run in-sandbox; CI must validate.
