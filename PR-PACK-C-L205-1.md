# PR PACK — C-L205-1: service-config method timeouts fire 1–2 s early (epoch-truncation bug in `InitTime()`)

**Status: FILEABLE AS A FIX PR — "Fixes #34547, Fixes #40633". NOT fileable as a new issue.**
The defect is VERIFIED live, multiple times, on the released wheel, and the
root cause is pinned to one function at HEAD. But it is a KNOWN upstream
issue: open issue #34547 (2023) and open issue #40633 (2025) describe the
identical symptom with the identical discriminator (service-config timeout
only; per-call timeout exact). Filing a new issue would be a duplicate. What
is fileable is the fix PR below — no open fix PR exists (prior fix PR #36136
was closed UNMERGED 2025-07-01; verified unmerged at HEAD, see Dup screen).
The fix diff is identified from source at HEAD and is minimal (one file,
`src/core/util/time.cc`, plus the regression test) — but it is **NOT
compiled or run in-sandbox** (no C++ build is available here), so CI must
build it and run `time_test` plus the affected end-to-end tests before merge.

- **Severity:** Medium
- **Repo:** grpc/grpc
- **Target HEAD:** `5bf167f6ea199b329435c0d8d8ddbc289049ed94`
  ("[security] Lifetime adjustments with SSL_CTX and factories (#44071)",
  2026-12-03 14:41 -0800)
- **Tracker:** GRPC.xlsx row 312 (C-L205-1, Medium, "Verified — live")
- **Environment:** grpcio 1.86.0 (released wheel), local loopback servers only
- **Labels (suggested):** `type/bug`, `area/core` (time/clock)

## Issue

A service-config `methodConfig.timeout` loses 1–2 s of its budget. Any
timeout shorter than that per-process loss never executes a single RPC: the
call fails instantly with DEADLINE_EXCEEDED against a healthy, fast server.
Longer timeouts are silently shortened by the same amount.

Concretely (live, released wheel): timeout `1s` vs a server that answers in
~10 ms → DEADLINE_EXCEEDED in 0.00 s, server sees 0 RPCs. Timeout `3s` vs a
server that answers in 2 s → DEADLINE_EXCEEDED at ~1–1.3 s (the call is
killed before the server can answer). Timeout `4s` and above vs the same
2 s server → ok. Per-call timeouts (`timeout=` on the call itself) are
exact and unaffected.

Scope: every path that delivers a service-config method timeout funnels
through the same two `ResetDeadline` call sites — channel-arg, DNS-TXT and
xDS-delivered configs alike (xDS `max_stream_duration` shows the same skew:
L205 row 312 records X1, 5 s → DEADLINE at 3.24 s).

## Impact

Medium. Any deployment that sets a service-config method timeout ≤ ~2 s
(routine for latency-sensitive RPCs: 500 ms / 1 s budgets are common) gets
100% call failure with a misleading DEADLINE_EXCEEDED while the server is
healthy and fast; longer timeouts silently lose their first 1–2 s (a 2 s
budget behaves as ~0–1 s, a 3 s budget as ~1–2 s). Fail-closed throughout:
deadlines only ever fire early, never late — nothing escapes a deadline, no
bypass, no data exposure. That fail-closed shape, plus the fact that the
config is the operator's own (no attacker needed, no security boundary
crossed), is why this is Medium and not High. The mechanism itself (L416)
is Low, fail-closed; C-L205-1 stays Medium because the user-visible
behaviour is total failure of a documented feature at common timeout values.

## Reproduction

All runs in-sandbox against local loopback servers only (`[::1]`, never
`localhost` — bare `localhost` flips to the intercepted 127.0.0.1 path in
this sandbox). Harness: `lanes/C205-pack/c205_pack_rerun.py` (this pack),
origin `lanes/L205/l205_model.py`, refinements `lanes/L400/
l400_c205_threshold.py`, `l400_c205_refine.py`, mechanism
`lanes/L416/l416_c205_source.py`, `l416_k_sampler.py`. Wheel in
`~/workspace/bounty-grpc/poc-venv` (grpcio 1.86.0).

### Pack re-run (this session, fresh process, K = 1.03 s)

| Leg | Result |
| --- | --- |
| Fast backend, timeout `0.5s` | DEADLINE_EXCEEDED, 0 RPCs, 0.01 s |
| Fast backend, timeout `1s` | DEADLINE_EXCEEDED, 0 RPCs, 0.02 s |
| Fast backend, timeout `1.5s` | ok, 1 RPC, 0.06 s |
| Fast backend, timeout `1.9s` / `2s` / `4s` | ok, 1 RPC, 0.01 s each |
| Slow 2 s backend, timeout `3s` | DEADLINE_EXCEEDED, 1 RPC, **1.97 s** → K = 3 − 1.97 = **1.03 s** |
| Slow 2 s backend, timeout `2s` | DEADLINE_EXCEEDED, 1 RPC, **0.99 s** (predicted kill at 2 − K = 0.97 s) |
| Slow 2 s backend, timeout `4s` / `60s` | ok, 1 RPC, 2.01 s each |
| Control: per-call `timeout=1s`, no service config, vs slow 2 s | DEADLINE_EXCEEDED, 1 RPC, **1.00 s** (exact) |
| Control: per-call `timeout=1s`, no service config, vs fast | ok, 1 RPC, 0.01 s |

The 2 s kill at 0.99 s against the predicted 0.97 s (from the independently
measured K = 1.03 s) is the sharpest single check: one K explains both kills.

### Origin battery (L205, 4 separate processes, 44/44 PASS model)

`1s` / `0.5s` vs fast → instant DEADLINE, 0 RPCs; `5s` vs never-server →
fails at 3.29–4.01 s (not 5 s); `2s` vs 1.5 s-delay server → fails at
0.30–1.54 s; `5s` vs 3 s-delay → ok ~3.0 s; `10s` vs 4.5 s-delay → ok;
client `timeout=1s` control → DEADLINE at 1.00–1.02 s, 1 RPC.

### Refinement (L400) and mechanism proof (L416)

- L400: threshold 1.9 s dies instantly, 2 s works on fast; 2 s kills a 2 s
  call at 0.25 s, 3 s at 1.25 s (both timeout − 1.75 s in that process);
  4–60 s work. Boundary moves per process — it is not a fixed 1.9 s line.
- L416: 20 fresh processes, K ∈ [1.10, 1.90], 60/60 threshold legs match
  "timeout T works iff T > K"; floor == K to the 0.02 s sweep step; K
  constant within a process across ages 0.5→48 s (1.81 / 1.84 / 1.84 /
  1.80 s) — NOT TSC-frequency drift (a frequency error would grow linearly
  with age; bounded here to <0.05%). Per-call timeout exact (B1: 2 s →
  2.00 s); same K regardless of the Python-side deadline (C1–C3); anchored
  at call creation, not channel creation (D: 5 s idle channel, still kills
  at timeout − K).
- Row 312 records a further independent re-verification (L452): anchors
  live x2, K≈1.82 in one process, K≈1.00 in another — consistent with this
  pack's K = 1.03 s.

## Mechanism (all at HEAD `5bf167f6`, verified by `git show` this session)

1. `src/core/client_channel/client_channel_filter.cc:185-189` —
   `ResetDeadline(timeout)`:
   `per_method_deadline = Timestamp::FromCycleCounterRoundUp(call_start_time_) + timeout`,
   then `Call::UpdateDeadline(per_method_deadline)`. Second, identical call
   site in the new channel stack, `src/core/client_channel/
   client_channel.cc:1486-1493` (`FromCycleCounterRoundUp(call->start_time())
   + method_params->timeout()`).
2. `src/core/lib/surface/call.cc:369-389` — `UpdateDeadline` only tightens
   (`if (deadline >= deadline_) return`), and if the computed deadline is
   already past (`deadline < Timestamp::Now()`) it cancels immediately with
   DEADLINE_EXCEEDED — that is the instant-death path: a timeout T ≤ K
   computes a deadline K in the past, so the call dies before the first RPC.
   Otherwise it arms `event_engine->RunAfter(deadline - Timestamp::Now())`,
   which is short by K.
3. `src/core/util/time.cc`, `InitTime()` (:47-88) — the process epoch:
   `process_epoch_seconds = now.tv_sec` where `now = gpr_now(
   GPR_CLOCK_MONOTONIC)` (**whole seconds only — `tv_nsec` is dropped**),
   then `process_epoch_seconds -= 1` (deliberate: "Fake the epoch to always
   return >=1 second from our monotonic clock (to avoid bugs elsewhere)"),
   while `process_epoch_cycles = (cycles_start + cycles_end) / 2` (full
   precision). `StartTime()` (:90-94) returns `{epoch_seconds, 0}`.
4. `Timestamp::Now()` (via `GprNowTimeSource` → `gpr_now(MONOTONIC)` →
   `FromTimespecRoundDown`, :172-179) = millis since the timespec epoch =
   true-elapsed-since-init + 1 s + frac, where frac = the init instant's
   sub-second part, in [0, 1).
5. `Timestamp::FromCycleCounterRoundUp(c)` (:172-175) = millis of
   `gpr_cycle_counter_sub(c, StartCycleCounter())` = true-elapsed-since-init
   as measured by cycles (≈ exact; `gpr_cycle_counter_sub` in
   `src/core/util/time_precise.cc:129` divides by `cycles_per_second`,
   from `/sys/.../tsc_freq_khz` if present else a busy-loop calibration
   that L416 showed converges fine — the file is absent in this sandbox).
6. So the per-method deadline is computed on the cycle clock but the timer
   fires on the monotonic clock, and the two clocks disagree by
   **K = 1 + frac seconds** for the life of the process. `gpr_now(MONOTONIC)`
   is `clock_gettime(CLOCK_MONOTONIC)` with full nanosecond precision
   (`src/core/util/posix/time.cc:62-97`), so the truncation in step 3 is
   the whole story — the `-1` alone would be harmless if both clocks used
   the same epoch; the bug is the **inconsistency** between the two epoch
   representations.

The other `FromCycleCounter` consumers do not lengthen anything, so the
shift is fail-closed everywhere: `src/core/channelz/channelz.cc:306,888`
and `src/core/lib/surface/call.cc:140` are display-only timestamps (they
read ~K early — cosmetic); `src/core/lib/surface/filter_stack_call.cc:256`
is a cycle-difference latency, epoch-independent.

### Correction to L416's stated fix direction (matters for the diff)

L416 §1 says: "store the full timespec/millis in `InitTime()` instead of
whole seconds, so the two epoch representations agree — the deliberate `-1`
can stay, since it is harmless once both clocks share it." As literally
stated, that is WRONG, and the pack's diff does not do that. Arithmetic:
with a full-precision millis epoch but the `-1` kept, the timespec epoch is
(init − 1 s) while the cycle epoch is still (init) — `Now()` =
elapsed + 1000 ms, cycle-derived = elapsed, so K becomes exactly 1.0 s in
every process. Timeouts ≤1 s would STILL die instantly; the fix would only
regularise K from [1, 2) to exactly 1.0. Both halves must go (or be applied
symmetrically): the truncation AND the one-sided `-1`. A symmetric
application to the cycle epoch is not available — `cycles_per_second` is a
file-static in `time_precise.cc`, set only by `gpr_precise_clock_init()`,
and is not visible to `time.cc` at `InitTime()` time — so the diff drops
the `-1` and stores the epoch at full millisecond precision. The `-1`'s
risk is analysed under Fix.

## Fix

Full diff saved at `lanes/C205-pack/c205_fix.diff` (also reproduced below).
One file, `src/core/util/time.cc`, plus the regression test. No type, API,
per-call-storage or `Timestamp`-representation change; no timer rework.

### `src/core/util/time.cc` — store the epoch in milliseconds, drop the one-sided `-1`

- `g_process_epoch_seconds` (atomic int64) → `g_process_epoch_millis`.
- `InitTime()`: `process_epoch_millis = now.tv_sec * 1000 + now.tv_nsec /
  1000000` (full precision); loop/break threshold `> 1000` and
  `CHECK_GT(..., 1000)` unchanged (the retry-until-monotonic->1s logic is
  untouched); the `process_epoch_seconds -= 1` fake is REMOVED, with a
  comment explaining why it must not come back one-sided (it is what made
  the two clocks disagree; see Mechanism §6 and the correction above).
- `StartTime()`: returns `{millis / 1000, (millis % 1000) * 1000000,
  GPR_CLOCK_MONOTONIC}` instead of `{sec, 0}`. All existing consumers
  (`FromTimespecRoundUp/Down`, `MillisecondsAsTimespec`/`as_timespec`)
  are unchanged and stay consistent, since they all go through `StartTime()`.
- `TestOnlySetProcessEpoch()`: stores full precision
  (`tv_sec * 1000 + tv_nsec / 1000000`) instead of `tv_sec` alone — the
  test helper had the same truncation bug. Its callers
  (`test/core/event_engine/fuzzing_event_engine/fuzzing_event_engine.cc`,
  `test/core/iomgr/buffer_list_test.cc`,
  `test/core/transport/chttp2/flow_control_{test,fuzzer}.cc`) only become
  more accurate.

Effect: `Timestamp::Now()` = elapsed-since-init and
`FromCycleCounter*(call_start)` = elapsed-since-init, so K ≈ 0 (residual:
≤1 ms rounding plus cycle-calibration error, bounded <0.05% by the L416 age
legs). A service-config timeout T then behaves as T, and the instant-reject
floor moves to ≈0.

### The `-1` removal — what it guarded, and why dropping it is safe

The comment says the fake exists "to avoid bugs elsewhere" but names none.
The introducing commit was not isolated in this sandbox (`git log -S 'Fake
the epoch'` points at a 2026 tree-restructure commit, not the origin). The
concrete dependents found at HEAD are `Timestamp::ProcessEpoch()` (0)
used as an "unset" sentinel:

- `src/core/lib/resource_quota/periodic_update.cc:40` /
  `periodic_update.h:71` — `period_start_` initialised to `ProcessEpoch()`,
  `if (period_start_ == ProcessEpoch())` means "not started yet".
- `src/core/ext/transport/chaotic_good/data_endpoints.h:452`,
  `send_rate.h:104` — `last_metrics_update` / `last_rate_measurement_`
  initialised to `ProcessEpoch()`.
- `src/core/lib/surface/completion_queue.cc:1049` — `iteration_deadline`
  set to `ProcessEpoch()` as a sentinel value.

With the fake, `Timestamp::Now()` is always ≥ 1000 ms and can never equal
the 0 sentinel. Without it, `Now()` can be 0 only inside the first
millisecond after `InitTime()` — and the consequence in the worst found
case (`periodic_update`) is a single re-initialisation of `period_start_`
on the next tick: benign and self-correcting. No consumer compares
`Now()` against an absolute constant other than the 0 sentinel, and all
deadline/timer arithmetic is differences on one shared epoch, so a uniform
−1 s shift of every `Timestamp::Now()` value is otherwise invisible. The
regression test below guards the property that matters (the two clocks
agree); CI should also run the `periodic_update`, chaotic-good and
completion-queue tests listed in Tests.

### Why not a refresh of PR #36136 (the considered alternative)

Upstream's own engineer (yashykt) already fixed #34547 once, in PR #36136
(2024-03, closed unmerged 2025-07-01): it changed call-start storage from
`gpr_cycle_counter` to `Timestamp`/`gpr_timespec` across ~10 files
(`client_channel_filter.cc`, `dynamic_filters.h`, `subchannel.h`,
`channel_stack.h` `grpc_call_element_args.start_time`, `call.cc`/`call.h`
`start_time_`, latency computations from `gpr_cycle_counter_sub` to
`gpr_time_sub`, plus test updates including replacing the xDS test's
`AdjustedClockInRange` matcher — a matcher that existed precisely to paper
over this ~1 s clock discrepancy). It never touched `time.cc`. It was
closed after the discussion concluded "migrate Timestamp to uint64_t
nanos" (ctiller, 2025-06-30) — a migration that has NOT happened in the 17
months since (HEAD still has millisecond `Timestamp` and the same
`InitTime()` code, verified firsthand). The epoch diff above is preferred
because it is 1 file instead of ~10, changes no types or per-call storage,
fixes the root cause for every current and future `FromCycleCounter`
consumer (including the channelz display skew), and does not depend on the
never-landed nanos migration. If maintainers prefer the #36136 direction
instead, its diff (https://github.com/grpc/grpc/pull/36136.diff) needs a
refresh for the restructured tree (paths moved `lib/gpr*` → `util/`,
legacy `grpc_deadline_state_reset` → `Call::UpdateDeadline`) plus the new
channel-stack site (`client_channel.cc:1489`), which did not exist in that
form in 2024.

### Full diff

```diff
diff --git a/src/core/util/time.cc b/src/core/util/time.cc
--- a/src/core/util/time.cc
+++ b/src/core/util/time.cc
@@ -34,7 +34,7 @@ namespace grpc_core {
 
 namespace {
 
-std::atomic<int64_t> g_process_epoch_seconds;
+std::atomic<int64_t> g_process_epoch_millis;
 std::atomic<gpr_cycle_counter> g_process_epoch_cycles;
 
 class GprNowTimeSource final : public Timestamp::Source {
@@ -44,10 +44,11 @@ class GprNowTimeSource final : public Timestamp::Source {
 };
 
 GPR_ATTRIBUTE_NOINLINE std::pair<int64_t, gpr_cycle_counter> InitTime() {
   gpr_cycle_counter cycles_start = 0;
   gpr_cycle_counter cycles_end = 0;
-  int64_t process_epoch_seconds = 0;
+  int64_t process_epoch_millis = 0;
 
   // Check the current time... if we end up with zero, try again after 100ms.
   // If it doesn't advance after sleeping for 2100ms, crash the process.
   for (int i = 0; i < 21; i++) {
     cycles_start = gpr_get_cycle_counter();
     gpr_timespec now = gpr_now(GPR_CLOCK_MONOTONIC);
     cycles_end = gpr_get_cycle_counter();
-    process_epoch_seconds = now.tv_sec;
-    if (process_epoch_seconds > 1) {
+    process_epoch_millis = now.tv_sec * 1000 + now.tv_nsec / 1000000;
+    if (process_epoch_millis > 1000) {
       break;
     }
     LOG(INFO) << "gpr_now(GPR_CLOCK_MONOTONIC) returns a very small number: "
                 "sleeping for 100ms";
     gpr_sleep_until(gpr_time_add(now, gpr_time_from_millis(100, GPR_TIMESPAN)));
   }
 
   // Check time has increased past 1 second.
-  CHECK_GT(process_epoch_seconds, 1);
-  // Fake the epoch to always return >=1 second from our monotonic clock (to
-  // avoid bugs elsewhere)
-  process_epoch_seconds -= 1;
+  CHECK_GT(process_epoch_millis, 1000);
+  // NOTE: the process epoch is stored at full millisecond precision and is
+  // shared by the timespec clock (Timestamp::Now()) and the cycle-counter
+  // clock (Timestamp::FromCycleCounter*). Do NOT reintroduce whole-second
+  // truncation or a one-sided offset here: any difference between the two
+  // epoch representations shifts every cycle-counter-derived Timestamp
+  // relative to Timestamp::Now() by that amount. Before this fix the
+  // epoch was whole seconds minus a deliberate 1s, so cycle-derived
+  // Timestamps read 1-2s EARLY and service-config method timeouts fired
+  // that much early (grpc/grpc#34547, #40633).
   int64_t expected = 0;
   gpr_cycle_counter process_epoch_cycles = (cycles_start + cycles_end) / 2;
   CHECK_NE(process_epoch_cycles, 0);
-  if (!g_process_epoch_seconds.compare_exchange_strong(
-          expected, process_epoch_seconds, std::memory_order_relaxed,
+  if (!g_process_epoch_millis.compare_exchange_strong(
+          expected, process_epoch_millis, std::memory_order_relaxed,
           std::memory_order_relaxed)) {
-    process_epoch_seconds = expected;
+    process_epoch_millis = expected;
     do {
       process_epoch_cycles =
           g_process_epoch_cycles.load(std::memory_order_relaxed);
     } while (process_epoch_cycles == 0);
   } else {
     g_process_epoch_cycles.store(process_epoch_cycles,
                                  std::memory_order_relaxed);
   }
-  return std::pair(process_epoch_seconds, process_epoch_cycles);
+  return std::pair(process_epoch_millis, process_epoch_cycles);
 }
 
 gpr_timespec StartTime() {
-  int64_t sec = g_process_epoch_seconds.load(std::memory_order_relaxed);
-  if (GPR_UNLIKELY(sec == 0)) sec = InitTime().first;
-  return {sec, 0, GPR_CLOCK_MONOTONIC};
+  int64_t millis = g_process_epoch_millis.load(std::memory_order_relaxed);
+  if (GPR_UNLIKELY(millis == 0)) millis = InitTime().first;
+  return {millis / 1000, (millis % 1000) * 1000000, GPR_CLOCK_MONOTONIC};
 }
 
 gpr_cycle_counter StartCycleCounter() {
@@ -223,9 +224,9 @@ Duration::operator grpc_event_engine::experimental::EventEngine::Duration()
 }
 
 void TestOnlySetProcessEpoch(gpr_timespec epoch) {
-  g_process_epoch_seconds.store(
-      gpr_convert_clock_type(epoch, GPR_CLOCK_MONOTONIC).tv_sec);
+  gpr_timespec mono = gpr_convert_clock_type(epoch, GPR_CLOCK_MONOTONIC);
+  g_process_epoch_millis.store(mono.tv_sec * 1000 + mono.tv_nsec / 1000000);
   g_process_epoch_cycles.store(gpr_get_cycle_counter());
 }
 
 std::ostream& operator<<(std::ostream& out, Timestamp timestamp) {
diff --git a/test/core/util/time_test.cc b/test/core/util/time_test.cc
--- a/test/core/util/time_test.cc
+++ b/test/core/util/time_test.cc
@@ -43,6 +43,23 @@ TEST(TimestampTest, Infinities) {
   EXPECT_EQ(Timestamp::InfPast() - Timestamp::InfFuture(),
             Duration::NegativeInfinity());
 }
+
+TEST(TimestampTest, CycleCounterAgreesWithNow) {
+  // Regression test for grpc/grpc#34547 and #40633: Timestamp values
+  // derived from the cycle counter must agree with Timestamp::Now().
+  // Before the fix, InitTime() stored the process epoch as whole seconds
+  // (minus a deliberate 1s), so cycle-counter Timestamps read 1-2s EARLY
+  // and service-config method timeouts fired that much early.
+  const Timestamp from_cycles_down =
+      Timestamp::FromCycleCounterRoundDown(gpr_get_cycle_counter());
+  const Timestamp from_cycles_up =
+      Timestamp::FromCycleCounterRoundUp(gpr_get_cycle_counter());
+  const Timestamp now = Timestamp::Now();
+  EXPECT_LE(now - from_cycles_down, Duration::Milliseconds(100));
+  EXPECT_LE(from_cycles_down - now, Duration::Milliseconds(100));
+  EXPECT_LE(now - from_cycles_up, Duration::Milliseconds(100));
+  EXPECT_LE(from_cycles_up - now, Duration::Milliseconds(100));
+}
 
 TEST(TimestampTest, ToString) {
   EXPECT_EQ(Timestamp::FromMillisecondsAfterProcessEpoch(42).ToString(),
             "@42ms");
```

**Build status of this diff: NOT compiled or run in-sandbox.** No C++ build
is available in this sandbox, so the diff is source-verified at HEAD only
(line numbers above are HEAD `5bf167f6`: `g_process_epoch_seconds` :37,
`InitTime()` :47-88, `StartTime()` :90-94, `TestOnlySetProcessEpoch()`
:226-230). CI must build it and run the tests below before merge. This is
stated plainly because a speculative diff in core time code must not be
presented as tested.

## Tests

Existing coverage at HEAD: `test/core/util/time_test.cc` (113 lines, gtest
style) covers `Timestamp`/`Duration` arithmetic and infinities, but has NO
`FromCycleCounter*` test at all — the two-clock agreement was entirely
untested, which is how this bug survived since at least 2023. The new test
above (`TimestampTest.CycleCounterAgreesWithNow`) is the exact regression
test for this defect, in the file's existing style (`TEST(TimestampTest,
...)`, `EXPECT_LE`, `Duration::Milliseconds(...)`; `time.h` already
includes `time_precise.h`, so `gpr_get_cycle_counter()` is available).
Discriminator: pre-fix the test FAILS in every process — `now -
from_cycles` = K ∈ [1000, 2000) ms, far above the 100 ms bound; post-fix
it passes with a ~0–2 ms difference (same-instant reads, ms rounding only).

No C++ test was run in-sandbox for this pack (no build available). The live
Python legs in Reproduction are the verification of the defect; the C++
regression test is part of the fix PR and must run in CI, together with:
`time_test`, `periodic_update` / resource-quota tests, chaotic-good tests,
completion-queue tests (the `-1` dependents named above), and the xDS
routing end-to-end timeout tests (`XdsRoutingApplyXdsTimeout` — whose
`AdjustedClockInRange` matcher in #36136 existed to paper over this same
~1 s discrepancy; with the fix, that matcher should no longer need its
adjustment).

Post-merge verification owed (R-L416-1): re-measure K across fresh
processes against a master-built core (expect K≈0, floor≈0) and re-run the
L416 §1 discriminators (age-constancy, per-call exactness, floor==K).

## Dup screen

GitHub API search, run 2026-12-04 ~12:28–12:35 PKT, HTTP 200 throughout,
via the search endpoint (search resource 10/min, remaining 10 after the
screen). Core resource was 0/60 at screen time (shared-egress exhaustion;
reset first read as 12:36:31 PKT, later read as ~13:07 PKT — the window
keeps sliding as other agents on the egress use it), so issue bodies were
read firsthand from the issue pages instead of the core API; the verdict
does not depend on the core budget. Queries against `repo:grpc/grpc`:

| Query | total_count | Hits and ruling |
| --- | --- | --- |
| `methodConfig timeout DEADLINE_EXCEEDED` | 6 | **#34547 OPEN — "RPC timeout set via service config is off by ~1s" — SAME DEFECT** (see below). **#40633 OPEN — "[Python] grpc.service_config timeout causing DEADLINE_EXCEEDED error too early" — SAME DEFECT** (see below). #26994 (closed, PHP UAF segfault), #24328 (closed PR, "Setting timeout in method config"), #24354 (closed PR, xDS fault injection), #15599 (closed, macOS test flakes) — all ruled out. |
| `FromCycleCounterRoundUp` | 0 | No issue or PR mentions the function at all. |
| `InitTime process epoch` | 1 | #31082 closed, "High CPU usage is found" (2022, ESXi timer-thread busy loop; quotes the old `gprpp/time.cc` epoch code but complains about CPU usage, not deadline skew) — ruled out. |
| `service config method timeout shortened` | 1 | #9548 closed PR ("shorten qps worker timeouts…") — unrelated. Ruled out. |
| `method timeout fires early` | 9 | #42125 open (aio channel.close leak), #42751 / #25321 / #29343 / #19981 / #19634 / #19394 / #13911 / #12187 (all closed PRs, xDS/channel topics) — keyword noise, all ruled out. |
| `34547` | 2 | #34547 (open issue) and **#36136 CLOSED PR — "[time] Fix deadline computation bug", "Fixes #34547" — prior fix attempt, closed UNMERGED** (see below). |
| `40633` | 1 | #40633 only (the open issue itself). No fix PR references it. |
| `type:pr service config timeout` | 116 | Keyword noise; top 10 shown are our own PRs (#44089, #44095), doc/RLS/xDS PRs — none is a fix for this defect. The targeted queries above are decisive. |
| `type:pr cycle counter timestamp` | 8 | #36136 (closed, unmerged — see below) plus #42204 ("Fix", closed), #42751, #25738, #25038, #21000, #18937, #14170 (all closed, unrelated) — all ruled out. |

### The duplicates — read firsthand, same defect

- **#34547 (open, 2023-09-29, grpcio 1.54.2, macOS):** "setting an RPC via
  service config needs ~1 full second higher than the client/server will
  actually take… ONLY applies to the service config and NOT to setting a
  timeout at the actual RPC call." Repro: 0.2 s server sleep, 1.2 s
  service-config timeout → DEADLINE_EXCEEDED at ~0.15 s; 1.3 s succeeds;
  "a server that sleeps for 3 seconds needs a serviceConfig timeout of
  ~4.1 seconds". Per-call timeout fine. This is C-L205-1 exactly,
  including the ~1 s figure and the per-call control.
- **#40633 (open, 2025-09-05, grpc 1.74.0, Python aio, macOS):** 2 s
  service-config timeout vs 1 s server delay → DEADLINE_EXCEEDED <100 ms
  after the call; ">3 s seems to be enough"; removing the timeout from the
  service config and using `timeout=2` on the call fixes it. Same defect,
  same discriminator, in the async client.

### Prior fix PR #36136 — closed UNMERGED, verified at HEAD

"[time] Fix deadline computation bug" by yashykt (grpc team), "Fixes
#34547": "there is a difference between the now value between
gpr_cycle_counter and gpr_timespec when converted to grpc_core::Timestamp
and this difference is around a second… process_epoch_seconds -= 1…
Additionally, we throw away the nsec component… we don't want to mix and
match gpr_timespec with gpr_cycle_counter." Discussion: markdroth objected
to per-call memory increase; yashykt switched to storing a `gpr_timespec`;
ctiller concluded "the ultimate fix here is to move grpc_core::Timestamp
to be nanosecond precise" / "migrate Timestamp to uint64_t nanos?"
(2025-06-30); yashykt agreed; ctiller closed it ("Closing then :)")
2025-07-01. The nanos migration never happened. Unmerged status verified
firsthand at HEAD `5bf167f6`: #36136's `time_precise.h` doc comment is
absent, `channel_stack.h:81` still reads `gpr_cycle_counter start_time;`,
`time_precise.h:29` still says cycle counters are "preferred to using
Timestamp::Now()", `client_channel_filter.cc:203` still has
`gpr_cycle_counter call_start_time_`, `call.h:269` still has
`gpr_cycle_counter start_time_`, and both `ResetDeadline` sites still use
`FromCycleCounterRoundUp`. (A `git fetch origin pull/36136/head` was
abandoned mid-`index-pack` after the full `.diff` was obtained from the
web; the merge-base check was therefore not run — the HEAD-content check
above is the proof relied on, and it is conclusive: the PR's changes are
not in HEAD.)

### Own-12 check

Verified via API `repo:grpc/grpc author:Subhan1794 type:pr`,
`total_count: 12`, all open: #44083 (PH2 max header list size), #44084
(PH2 max recv message length), #44087 (RLS targets), #44088 (grpclb
serverlist), #44089 (SRV authority), #44090 (host/:authority), #44091
(ORCA weights), #44092 (header count), #44093 (inet_aton), #44094
(channelz secret), #44095 (token redaction), #44096 (JWT issuer). None
matches a service-config timeout / clock-epoch defect.

**Screen verdict: NOT dup-clean as an issue (duplicates #34547 and #40633,
both open) — but CLEAN as a fix PR (no open fix PR exists; the only prior
attempt, #36136, is closed unmerged). File as "Fixes #34547, Fixes
#40633", never as a new issue.**

## Evidence

- Pack re-run (this session): `lanes/C205-pack/c205_pack_rerun.py`
  `bd25d321edcd6a27b536e0a5da2761504ebf52914d0b973a656df6bbebd4a717`
  + log `lanes/C205-pack/c205_pack_rerun.log`
  `02658852845e4aec7afd654128ebd32294ecbda7c4e9d8a00400f3e7440fb3f9`
  (K = 1.03 s; 0.5 s/1 s instant DEADLINE 0 RPCs; 3 s kill 1.97 s; 2 s kill
  0.99 s; 4 s/60 s ok 2.01 s; per-call 1 s control exact 1.00 s)
- Fix diff: `lanes/C205-pack/c205_fix.diff`
  `d9b145d0ad96819132ed4609fb54b6e9b647cc5302853bb3346f80b224489663`
  (includes the `time_test.cc` regression test)
- Notes: `lanes/L205-channel-args-service-config-3-NOTE.md` §0 (origin)
  `f996695ee4cf79bde5dff6e3df946c28314be8d681c80bc7480b6aff453aa728`
  · `lanes/L400/L400-service-config-channel-args-7-NOTE.md` §4 (refinement)
  `1ec334cd6c1846457049b3d3e6bbe5f4b1437371cc5c75c23c8e031e32db86e3`
  · `lanes/L416/L416-service-config-channel-args-8-NOTE.md` §1 (mechanism)
  `3ddf7a3c4c34236306181d390991c427479f5430659ea51fb5a78b6b58b415a7`
- Model: `lanes/L205/l205_model.py`
  `170be961d4e4ca95aa5d900208f21cbca568dfbcb2ec57d21d8195cccbf6f71b`
  (44/44 PASS) + `lanes/L205/l205_run.log`
  `eab03fba17979ad2017517db9ce4798fb904ee36793e20cec85632de4b2bd2b4`
- Threshold probes: `lanes/L400/l400_c205_threshold.py`
  `c0a8a8d9b9731e81ee650222f07513023170436c8dd6769eb10981ef08d074e6` +
  `.log` `dcdcae2fe432ec5c4a078a0a77aec16db4cd8fcf8f1f598e2318e997acb540aa`
  · `lanes/L400/l400_c205_refine.py`
  `4f362258fdf8c2e6f5997dbf24bce165ccd79c793df2a46db30220ae60962263` +
  `.log` `02a203bc0100d7e559cf863252f3a6040200eda9783d4b17f7bb0581676f9d12`
- Mechanism probe: `lanes/L416/l416_c205_source.py`
  `189deb8535cbaaac03b63352100735c0893f65f1dce2b0be30466c33c8779452` +
  `.log` `c6c6d078597b41bef4183a065b2cba62b6627a4dedb6ba7aa54f8788928d930e`
- K sampler: `lanes/L416/l416_k_sampler.py`
  `f005817a2ac6ced4b1fe9db6fcdf9dad8eb92cd5834c7cff1f5241f83b8f86f9` +
  `.log` `a64590f866a12c16a8f41fd34bb716bd46b9ebee9e0f77be7e4a0285feadb06c`
  + `l416_k_sampler_rand.log`
  `b1a4cc0aa942901d6826bf17e9d6a04478a799b01a9fe42e77b4af66cebd845e`
- Source pins (all `git show 5bf167f6:…`, HEAD verified live this session
  via `git ls-remote origin refs/heads/master` → `5bf167f6…`):
  `src/core/util/time.cc` :37, :47-88 (`InitTime`), :90-94 (`StartTime`),
  :172-179 (`FromCycleCounter*`/`FromTimespec*`), :226-230
  (`TestOnlySetProcessEpoch`); `src/core/client_channel/
  client_channel_filter.cc:185-189` (`ResetDeadline`),
  `src/core/client_channel/client_channel.cc:1486-1493`;
  `src/core/lib/surface/call.cc:369-389` (`UpdateDeadline`);
  `src/core/util/time_precise.cc:129` (`gpr_cycle_counter_sub`);
  `test/core/util/time_test.cc` (113 lines, no `FromCycleCounter` test).
- Dup screen: GitHub API search 2026-12-04 ~12:28–12:35 PKT (search
  resource, HTTP 200 throughout; core 0/60 at screen time — see Dup
  screen); issue bodies #34547 / #40633 / #36136 / #31082 read firsthand
  from their pages (crawled 2026-12-04 07:26–07:32 UTC); #36136 full diff
  read at https://github.com/grpc/grpc/pull/36136.diff (606 lines).
- Tracker: GRPC.xlsx row 312 (C-L205-1, Medium, Verified — live).
- No files were filed, pushed, or opened; nothing deleted; no crons
  created; no live/remote targets touched (loopback only).

## Residuals

1. **CI build + test (blocks merge, not filing):** the fix diff is
   source-verified only — no C++ build exists in-sandbox. CI must build
   and run `time_test` (incl. the new `CycleCounterAgreesWithNow`), the
   resource-quota / chaotic-good / completion-queue tests (the `-1`
   dependents), and the xDS routing timeout end-to-end tests. If CI shows
   the `-1` removal breaking a sentinel assumption, fall back to the #36136
   refresh (deadline-site fix) instead — do not reintroduce a one-sided
   epoch offset.
2. **Post-merge verification (R-L416-1):** re-measure K across fresh
   processes against a master-built core (expect K≈0, floor≈0) and re-run
   the L416 §1 discriminators; re-run CAND-1..5 (L205 model) against the
   fixed core. Note the wheel-vs-master gap: released grpcio 1.86.0 keeps
   showing the bug until a release picks the fix up.
3. **C-L371-1 is a different candidate — do not conflate:** the sub-ms
   timeout being silently disabled (500 ns rounds to `Duration::Zero()` =
   skipped) is a separate mechanism in the duration parser; the K-shift
   explains the instant death of 1 ms timeouts, but the sub-ms rounding is
   its own finding with its own fix. This PR does not fix C-L371-1.
4. **Per-call vs method-timeout queue semantics:** this PR deliberately
   does NOT change the deadline call sites, so queued calls still consume
   their method timeout from call start. If maintainers prefer the #36136
   shape, that choice (and its queue semantics) is theirs; the epoch fix
   keeps current semantics exactly.
5. **The `AdjustedClockInRange` test matcher** (`test/cpp/end2end/xds/
   xds_routing_end2end_test.cc`, adjusted for the ~1 s discrepancy in
   #36136) should be revisited after this fix lands — with the clocks in
   agreement the adjustment is no longer needed.
6. **Fix-watch for #34547 / #40633:** both issues stay open until this PR
   (or an equivalent) merges; merge-watch should watch them alongside the
   PR. If upstream merges the Timestamp-nanos migration first, this PR
   becomes unnecessary — re-check before rebasing.

## Implementation note — UPDATE 2026-12-04 ~14:24 PKT (parent implementation worker)

- The pre-made diff `lanes/C205-pack/c205_fix.diff` (hash matches the pack) is hand-written with WRONG hunk metadata: `git apply` rejects it as "corrupt patch at line 86" (hunk 2 header counts/start wrong, hunk 3 start wrong, hunk 4 start/counts wrong, one context line off by one space). The worker fixed ONLY those headers + the one context-line indent in a /tmp copy; fix content unchanged. The filed diff is git-generated from the worktree (2 files, +40/-17, 121 lines) and `git apply --check` is CLEAN on a fresh scratch worktree at HEAD 5bf167f6.
- Fix direction follows the pack's CORRECTED direction (full-ms epoch + `-1` fake removed), NOT L416's wrong direction. Verified: zero occurrences of `process_epoch_seconds` remain in patched time.cc.

## Dup screen — UPDATE 2026-12-04 ~14:24 PKT (parent, fresh live GitHub API, immediately before filing)

- `service-config method timeout InitTime epoch` → total 0.
- `InitTime process_epoch_seconds` → total 1: #31082 (closed, unrelated High CPU usage).
- `36136` → total 2: #36136 "[time] Fix deadline computation bug" (CLOSED, merged FALSE - verified live via API) and #34547 "RPC timeout set via service config is off by ~1s" (OPEN - the known issue this PR fixes; PR body says "Fixes #34547, Fixes #40633").
- **Screen CLEAN — no open fix PR. Filing as fix PR now.**
