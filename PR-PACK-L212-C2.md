# PR PACK — L212-C2: Intermittent SIGABRT in round_robin on RLS channel teardown (`num_connecting_` CHECK)

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the coordinator/parent files; this lane only drafts.**

- Candidate: L212-C2 (lane L212, note
  `lanes/L212-load-balancing-12-NOTE.md` §4; GRPC.xlsx row 353, Medium).
  Re-verified L277, L372, L398, L446, and again for this pack (fresh
  aborts, §"Live verification" below).
- Live PoC: fake RLS server + real released grpcio 1.86.0 client,
  loopback `[::1]` only. Evidence: `lanes/L212/logs/l212_rls_A_rrtrace{1,2,3}.log`,
  `lanes/L277/logs/l277_c2_run2.log`, `lanes/L398/logs/l398_rls_redhigh100.log`,
  and this pack's `lanes/L212/logs/pack_c2_run{1..5}.log`,
  `lanes/L212/logs/pack_redhigh_run{1..4}.log`
  (runner `lanes/L212/pack_reverify.sh`).
- Hunt HEAD: `5bf167f6ea199b329435c0d8d8ddbc289049ed94` (verified live via
  `git ls-remote` during this pack build; `round_robin.cc` fetched from
  raw.githubusercontent.com at that SHA is byte-identical — 16,689 B —
  to `lanes/L212/src_new/round_robin.cc`).

## Proposed PR title

`[round_robin] Count the IDLE transition before exiting idle to avoid a CHECK failure on teardown`

## Proposed PR body (paste-ready, professional)

### Issue

After ordinary RLS use (many distinct-key lookups), closing the client
channel intermittently aborts the whole client process:

```
F1204 15:41:59.570337 141245 round_robin.cc:324] Check failed: num_connecting_ > 0u (0 vs. 0)
Aborted (exit 134, SIGABRT)
```

All RPCs succeed before the abort; it fires at teardown, after
`channel.close()` returns, during process/server shutdown. The abort is
in the shipped 1.86.0 client (built C-core in the released wheel, not a
local build).

### Reproduction (live, loopback, released grpcio 1.86.0)

A fake RLS server (`grpc.lookup.v1.RouteLookupService`) answers each
distinct key with target `lb.test`; the client uses service config
`rls_experimental` with child policy `round_robin` against one local
backend. 200 distinct keys, 200/200 RPCs OK, then close the channel.
Driver: `lanes/L398/l398_rls.py c2` (same shape as L212's
`l212_rls_abort.py`).

| Lane / run | Shape | Result |
|---|---|---|
| L212 | full 200-key RLS runs | 4 aborts in ~20 runs (~20%) |
| L212 | same, with `GRPC_TRACE=round_robin,rls_lb` | 3/3 aborts |
| L212 | 1 key x 200 RPCs | 0/8 aborts |
| L212 | minimal rapid create/RPC/close cycles | 0/30 (1 backend), 0/100 (2 backends) |
| L263 | 200-key run under trace | 1/1 abort |
| L277 | 200-key runs under trace | 1/2 aborts (run 2: exit 134, `:324` x1) |
| L372 | 200-key run | 0/1, clean |
| L398 | `redhigh100` teardown (no trace) | 1/2 aborts (second trigger path); `c2` 0/1 clean |
| L446 | burst legs (`c2`, `c2burst`, `c2burst_killrls`, `redhigh100`) | 0/10 aborts; combined tally 1/16 |
| **This pack (2026-12-04)** | `c2` x5 under trace | **2/5 aborts (runs 2, 5: exit 134, `:324` x1 each)** |
| **This pack (2026-12-04)** | `redhigh100` x4, no trace | 0/4 aborts, all exit 0 |

The trigger correlates with distinct-key lookup/cache churn per channel
lifetime, not RPC count or plain teardown. Non-RLS channel closes in
these lanes (~25 in L212 alone) never aborted.

### Trace proof (fresh, this pack)

`lanes/L212/logs/pack_c2_run2.log`, lines 3050–3058, single thread
141245, 53 us from first line to FATAL (run 5, lines 3050–3057, thread
141571, is the identical shape):

```
I1204 15:41:59.570272 141245 child_policy_handler.cc:99] requesting re-resolution
I1204 15:41:59.570284 141245 round_robin.cc:287] connectivity changed for child ... (index 0 of 1): prev_state=READY new_state=IDLE (OK)
I1204 15:41:59.570293 141245 round_robin.cc:295] child ... reported IDLE; requesting connection
I1204 15:41:59.570307 141245 child_policy_handler.cc:99] requesting re-resolution
I1204 15:41:59.570312 141245 round_robin.cc:287] connectivity changed for child ... (index 0 of 1): prev_state=IDLE new_state=TRANSIENT_FAILURE (UNAVAILABLE: empty address list ...)
F1204 15:41:59.570337 141245 round_robin.cc:324] Check failed: num_connecting_ > 0u (0 vs. 0)
```

The interleaving is: outer update READY → IDLE, then — before the
outer update has counted that transition — a nested update IDLE →
TRANSIENT_FAILURE arrives on the same thread and decrements
`num_connecting_`, which the outer update has not incremented yet.
(The older L212 trace, `l212_rls_A_rrtrace1.log` lines 3067–3074,
shows the same ordering on one thread in ~100 us.)

Note on the logs: in both fresh abort runs the driver line
`C2-NOABORT channel closed cleanly` still prints — `close()` itself
returns cleanly; the abort fires afterwards, during teardown. Do not
read that line as a clean run; the exit code (134) and the `:324`
F-log line are the verdict.

### Root cause

`src/core/load_balancing/round_robin/round_robin.cc`,
`RoundRobinEndpointList::RoundRobinEndpoint::OnStateUpdate` (:282–306
at HEAD `5bf167f6`):

```cpp
  if (new_state == GRPC_CHANNEL_IDLE) {
    GRPC_TRACE_LOG(round_robin, INFO)
        << "[RR " << round_robin << "] child " << this
        << " reported IDLE; requesting connection";
    ExitIdleLocked();                                    // :298
  }
  // If state changed, update state counters.
  if (!old_state.has_value() || *old_state != new_state) {
    rr_endpoint_list->UpdateStateCountersLocked(old_state, new_state);  // :302
  }
```

`ExitIdleLocked()` (:298) runs **before** the counters are updated
(:302), and it can synchronously deliver a nested state update on the
same thread:

- `EndpointList::Endpoint::ExitIdleLocked()`
  (`src/core/load_balancing/endpoint_list.cc:144-146`) forwards to the
  child policy's `ExitIdleLocked()` — here pick_first.
- `PickFirst::ExitIdleLocked()`
  (`src/core/load_balancing/pick_first/pick_first.cc:448-455`) calls
  `AttemptToConnectUsingLatestUpdateArgsLocked()`, which, when the
  subchannel list is empty, requests re-resolution and calls
  `ReportTransientFailure("empty address list")` (:461–488) —
  synchronously. That is exactly the nested IDLE → TRANSIENT_FAILURE
  with `UNAVAILABLE: empty address list` in the trace above.
- The nested update re-enters `OnStateUpdate`, whose
  `UpdateStateCountersLocked(old_state=IDLE, ...)` executes
  `GRPC_CHECK_GT(num_connecting_, 0u); --num_connecting_;`
  (:322–325) — but the outer update has not yet executed the matching
  `++num_connecting_` for the IDLE state (:334–336), so the CHECK
  fails and the process aborts.

During normal operation the reconnect goes IDLE → CONNECTING (an
increment, no CHECK), so the bug hides; at shutdown the reconnect
fails fast to TRANSIENT_FAILURE and the window is hit.

### Impact

A client-process crash (SIGABRT, no memory corruption observed — the
CHECK is fail-fast) on channel teardown after heavy RLS use. Live
traffic is unaffected; the abort fires only while tearing down. The
trigger is the client's own key churn plus close, so no remote
attacker control beyond being an RLS deployment.

### Why Medium, not High / not Low

- Not High: intermittent (~20% per heavy-RLS channel close, higher
  under trace), teardown-time only, RLS deployments only, and the
  trigger is the client's own key churn + close.
- Not Low: it is a real, repeatedly reproduced, client-process crash
  in the shipped 1.86.0 wheel with a trace-proven root cause and a
  minimal fix — 9 aborts observed across L212, L263, L277, L398, and
  this pack, including 2 fresh aborts in 5 runs for this pack.

### Fix

Move the counter update before the `ExitIdleLocked()` call, so the
counters are consistent at every re-entrant call boundary. The nested
update then always decrements a counter the outer update has already
incremented.

Counter walk for the traced sequence after the fix (starting state
`num_ready_=1, num_connecting_=0, num_transient_failure_=0`):

- Outer READY → IDLE, counted first: `num_ready_=0`,
  `num_connecting_=1`.
- Nested IDLE → TRANSIENT_FAILURE: old IDLE decrements
  `num_connecting_` 1 → 0 (CHECK passes — it is 1, not 0); new TF
  increments `num_transient_failure_` to 1.
- `MaybeUpdateRoundRobinConnectivityStateLocked()` then sees
  consistent counters.

The normal case is unchanged: a nested IDLE → CONNECTING decrements
then re-increments `num_connecting_` (net zero), exactly as before.
When old and new state are equal (no change), the counter block is
still skipped by its guard and `ExitIdleLocked()` is still called.
`ExitIdleLocked()` only forwards to the child policy and has no
dependence on the counters, and the policy-state update runs after
both blocks either way, so nothing else in the function depends on
the old order.

```diff
--- a/src/core/load_balancing/round_robin/round_robin.cc
+++ b/src/core/load_balancing/round_robin/round_robin.cc
@@ -291,16 +291,23 @@
       << (old_state.has_value() ? ConnectivityStateName(*old_state) : "N/A")
       << " new_state=" << ConnectivityStateName(new_state) << " (" << status
       << ")";
+  // If state changed, update state counters FIRST, before requesting a
+  // reconnect below. ExitIdleLocked() can synchronously deliver a nested
+  // state update (e.g. IDLE -> TRANSIENT_FAILURE when the child has an
+  // empty address list while shutting down), and that nested update
+  // decrements the counter for the old state. If the outer transition
+  // has not been counted yet, the nested decrement trips
+  // GRPC_CHECK_GT(num_connecting_, 0u) in UpdateStateCountersLocked()
+  // and aborts the process.
+  if (!old_state.has_value() || *old_state != new_state) {
+    rr_endpoint_list->UpdateStateCountersLocked(old_state, new_state);
+  }
   if (new_state == GRPC_CHANNEL_IDLE) {
     GRPC_TRACE_LOG(round_robin, INFO)
         << "[RR " << round_robin << "] child " << this
         << " reported IDLE; requesting connection";
     ExitIdleLocked();
   }
-  // If state changed, update state counters.
-  if (!old_state.has_value() || *old_state != new_state) {
-    rr_endpoint_list->UpdateStateCountersLocked(old_state, new_state);
-  }
   // Update the policy state.
   rr_endpoint_list->MaybeUpdateRoundRobinConnectivityStateLocked(status);
 }
```

Diff stat: 1 file changed,
`src/core/load_balancing/round_robin/round_robin.cc`, 11 insertions,
4 deletions (pure reorder of the two blocks plus the comment; no other
file touched).

### Tests

Natural home: `test/core/load_balancing/round_robin_test.cc` (198
lines at HEAD; framework `test/core/load_balancing/lb_policy_test_lib.h`
provides `SetConnectivityState`, `ConnectionRequested()`,
`ExpectTransientFailureUpdate`, `WaitForConnected`).

Proposed regression test (DRAFT sketch — not compiled or run
in-sandbox; no C++ build exists here, so CI must validate it and
adjust the harness plumbing if needed):

```cpp
TEST_F(RoundRobinTest, IdleToTransientFailureDoesNotCrash) {
  // Regression test for the num_connecting_ CHECK failure: when a READY
  // child goes IDLE, RR requests a reconnect; if the child then fails
  // fast (empty address list at shutdown), the nested IDLE ->
  // TRANSIENT_FAILURE update must not abort the process.
  const std::array<absl::string_view, 1> kAddresses = {
      "ipv4:127.0.0.1:441"};
  EXPECT_EQ(ApplyUpdate(BuildUpdate(kAddresses, nullptr), lb_policy()),
            absl::OkStatus());
  auto* subchannel = FindSubchannel(kAddresses[0]);
  ASSERT_NE(subchannel, nullptr);
  subchannel->SetConnectivityState(GRPC_CHANNEL_CONNECTING);
  subchannel->SetConnectivityState(GRPC_CHANNEL_READY);
  WaitForConnected();
  // The child goes IDLE and its reconnect fails immediately.
  subchannel->SetConnectivityState(GRPC_CHANNEL_IDLE);
  ExpectTransientFailureUpdate(
      absl::UnavailableError("empty address list"));
}
```

What the test must establish: driving a READY child to IDLE while the
child's reconnect fails fast to TRANSIENT_FAILURE does not abort the
process, and the policy reports TRANSIENT_FAILURE. The exact harness
plumbing for delivering the nested TRANSIENT_FAILURE synchronously
(the empty-address-list path in the pick_first child) needs
confirmation in CI/review — the scenario above is the requirement,
not a claim that the sketch runs as written.

The existing test file already covers the adjacent shape
(`MultipleAddressesPerEndpoint` drives a subchannel to IDLE at line
126 and checks no further connection is requested), so the new test
extends an established pattern rather than inventing one.

### Honest limits (read before merging)

- **The fix itself is source-level and NOT build-verified
  in-sandbox**: there is no Bazel/C++ build in this environment, so
  the diff was verified by source analysis against HEAD (file fetched
  at `5bf167f6`, byte-identical to the lane copy) plus the live trace
  — not by compiling or running the patched C-core. CI must validate
  the fix and the regression test.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel aborts at `round_robin.cc:324` (2 fresh aborts in 5
  runs for this pack, exit 134, full trace captured). The wheel is the
  built C-core evidence; the source analysis only explains it.
- The `redhigh100` second trigger path did NOT reproduce for this
  pack (0/4 clean); the `c2` 200-key path did (2/5). No fresh
  `redhigh100` reproduction is claimed.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must validate it (see "Honest limits").
- Do NOT claim a fresh `redhigh100` reproduction — 0/4 this pack.
- Do NOT read the `C2-NOABORT channel closed cleanly` line in the
  abort logs as a clean run — `close()` returns, the abort fires
  during teardown afterwards; exit 134 + the `:324` F-log line are
  the verdict.
- Do NOT conflate with L212-C1 (RLS `cacheSizeBytes` soft limit, a
  separate Low) or with PR #31939 (round_robin spurious updates on
  list swap — same file, different defect, already merged).
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.

## Dup screen (this pack, 2026-12-04, GitHub search API, unauthenticated)

Result: **CLEAN — no duplicate issue and no open fix PR for this
defect.**

| # | Query | Total | Top hits reviewed |
|---|---|---|---|
| 1 | `repo:grpc/grpc num_connecting_` | 1 | PR #25697 (closed, ring_hash LB policy, donnadionne) — original ring_hash introduction, not this defect |
| 2 | `repo:grpc/grpc round_robin ExitIdleLocked` | 8 | All closed PRs from 2018–2019 (#15630, #25697, #16176, #17547, #15980, #16023, #13870, #14359); none about the CHECK failure |
| 3 | `repo:grpc/grpc RLS teardown abort round_robin` | 0 | — |
| 4 | `repo:grpc/grpc "num_connecting_"` | 1 | Same PR #25697 as query 1 |
| 5 | `repo:grpc/grpc round_robin SIGABRT CHECK` | 4 | #28271 (ruby dyld, closed), #16507 (health checking, closed), #13671 (grpclb re-resolution, closed), #12829 (LB re-resolution, closed) — none relevant |
| 6 | `repo:grpc/grpc round_robin in:title` | 24 | All 24 reviewed. Nearest misses: #31939 (closed PR, spurious updates on list swap — different defect, already merged), #16398 / #16390 (closed, `last_ready_index_` initial value -1 — unrelated), #37685 (closed, nullptr checks), #30015 (open, DNS-refresh config request), #26754 (open, reconnect delay). None is this defect; no open fix PR exists. |

(One query variant with a literal `>` — `"num_connecting_ > 0u"` —
was rejected by the search API and retried as query 4 above.)

## Live verification (this pack, 2026-12-04 ~15:41–15:49 PKT)

- Runner: `lanes/L212/pack_reverify.sh`, released grpcio 1.86.0 in
  `~/workspace/bounty-grpc/poc-venv/bin/python`, loopback `[::1]` only,
  fresh ports per run.
- `c2` (200 distinct keys, `GRPC_TRACE=round_robin,rls_lb`), 5 runs:
  run 1 clean exit 0; **run 2 ABORT exit 134, `:324` x1**
  (`pack_c2_run2.log`, SHA-256
  `400553285431b9dd041d245fece50f55d344cc666d238c60ae13d79fdd09c917`);
  run 3 clean; run 4 clean; **run 5 ABORT exit 134, `:324` x1**
  (`pack_c2_run5.log`, SHA-256
  `8dda94cf21a6778ff9dd18f2ef733fce16a861d95d492bc9d12b4c24fd1f0292`).
  Both abort logs show the identical single-thread READY → IDLE →
  IDLE → TF → FATAL sequence (run 2 lines 3050–3058, run 5 lines
  3050–3057).
- `redhigh100` (6 sizes x 100 RPCs, no trace), 4 runs: all clean,
  exit 0, 0 mentions of `round_robin.cc:324`.
- No files deleted, no PR/issue filed, no credentials used, no
  schedules created. `build-src-l448/` not opened.
