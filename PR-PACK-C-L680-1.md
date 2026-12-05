# PR PACK — C-L680-1 + C-L649-1: zero retry delay silently drops the retry (CWE-400 / CWE-755)

**Status: LIVE-VERIFIED, PR-READY. One pack, one fix, two findings — C-L680-1 (backoff jitter truncation) and C-L649-1 (server pushback `ms: 0`) share the same root cause and the same fix site. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screens recorded here must not be relied on stale.**

- Candidates: C-L680-1 (lane L680, note `lanes/L680/L680-c-core-retry-filter-4-NOTE.md`, Findings row 831, Medium) and C-L649-1 (lane L649, Findings row 788, Medium — re-verified live in L680, leg V).
- Live verification: L680 `l680_tests.py` (SHA `1a018a9d059b60e6bfd79e358939ebdc0a5cdbc75fa4c58863485fb40658b711`), model checker `l680_model.py` 77/77 PASS byte-identical ×2; live results `l680_run1.json` / `l680_run2.json`.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (2026-12-04). All pins below are `git show 507a9537:<path>`; the retry-filter file is blob-identical between that HEAD and the live-tested grpcio 1.86.0 wheel (SHA256 `10d19f773655766efb2dc98a198e80f348da2ecb7289752c4d73b29ff4385dec`).
- Diff: `PR-C-L680-1.patch` — 1 file, `src/core/client_channel/retry_filter_legacy_call_data.cc`, +14/−0. Verified to apply cleanly against a pristine checkout of 507a9537 (`git apply --check` passed; re-applied diff is byte-identical to the saved patch). Worktree: `pr-work/c-l680-1` (detached HEAD 507a9537, fix applied).

## Proposed PR title

`[retry] Drive the retry directly when the computed retry delay is zero`

## Proposed PR body (paste-ready, professional)

### Issue

The C-core retry filter silently drops a retry whenever the computed
retry delay is zero. A zero delay is reachable through two legal,
ordinary inputs:

1. **Client-side backoff (C-L680-1).** A retry policy with a 1 ms
   backoff base — e.g. `{"maxAttempts": 5, "initialBackoff": "0.001s",
   "maxBackoff": "0.001s", "backoffMultiplier": 1.0}` — wedges the
   retry about 50% of the time. All values are legal: config
   validation rejects only exactly zero (`retry_service_config.cc:151`).
2. **Server pushback (C-L649-1).** A server returning
   `grpc-retry-pushback-ms: 0` wedges the call the same way.

In both cases no second attempt is ever created, no error is logged,
and the call hangs until its overall deadline (`DEADLINE_EXCEEDED`;
forever with no deadline). The user-visible behaviour is a coin flip
per retry: identical calls alternate between succeeding on the retry
and failing at the deadline.

### Root cause

`BackOff::NextAttemptDelay()` (`src/core/util/backoff.cc:29-39`)
multiplies the current backoff by a uniform jitter factor in
[0.8, 1.2] (`RetryFilter::BackoffJitter()` is 0.2,
`retry_filter.h:59`). `Duration` is millisecond resolution, and
`operator*(Duration, double)` truncates toward zero
(`time.h:339-347` via `FromSecondsAsDouble`, `time.h:361-370`). With a
1 ms base, the first delay is 1 ms × U[0.8, 1.2] = U[0.8, 1.2] ms,
which truncates to **0 ms whenever the jitter draw is below 1.0 —
probability exactly 1/2**. The same zero is reachable through the
`maxBackoff` clamp (initial 1 s, max `"0.001s"`) and on later retries
(initial 2 ms with multiplier 0.5 makes the second retry's base 1 ms).
Bases ≥ 2 ms never wedge (2 × 0.8 = 1.6 → truncates to 1 ms).

`StartRetryTimer`
(`src/core/client_channel/retry_filter_legacy_call_data.cc:1873-1896`)
passes that delay straight to `RunAfter`:

```cpp
void RetryFilter::LegacyCallData::StartRetryTimer(
    std::optional<Duration> server_pushback) {
  // Reset call attempt.
  call_attempt_.reset(DEBUG_LOCATION, "StartRetryTimer");
  // Compute backoff delay.
  Duration next_attempt_timeout;
  if (server_pushback.has_value()) {
    GRPC_CHECK(*server_pushback >= Duration::Zero());
    next_attempt_timeout = *server_pushback;
    retry_backoff_.Reset();
  } else {
    next_attempt_timeout = retry_backoff_.NextAttemptDelay();
  }
  ...
  // Schedule retry after computed delay.
  GRPC_CALL_STACK_REF(owning_call_, "OnRetryTimer");
  retry_timer_handle_ =
      chand_->event_engine()->RunAfter(next_attempt_timeout, [this] {
        ExecCtx exec_ctx;
        OnRetryTimer();
      });
}
```

`PosixEventEngine::RunAfterInternal`
(`src/core/lib/event_engine/posix_engine/posix_engine.cc:521-526`)
short-circuits `when <= Duration::zero()`: it runs the callback
immediately on the executor and returns `TaskHandle::kInvalid` — no
timer is ever created. `OnRetryTimerLocked` (`:1904-1915`) then gates
on that sentinel:

```cpp
void RetryFilter::LegacyCallData::OnRetryTimerLocked(
    void* arg, grpc_error_handle /*error*/) {
  auto* calld = static_cast<RetryFilter::LegacyCallData*>(arg);
  if (calld->retry_timer_handle_ != TaskHandle::kInvalid) {
    calld->retry_timer_handle_ = TaskHandle::kInvalid;
    calld->CreateCallAttempt(/*is_transparent_retry=*/false);
  } else {
    GRPC_CALL_COMBINER_STOP(calld->call_combiner_, "retry timer cancelled");
  }
  GRPC_CALL_STACK_UNREF(calld->owning_call_, "OnRetryTimer");
}
```

The zero-delay retry takes the `else` branch: the combiner is stopped
and **no retry attempt is ever created**. The `kInvalid` return from
`RunAfter(0)` — "callback already dispatched" — collides with the
filter's "timer was cancelled" sentinel. The `else` branch releases
the combiner, so the call ends at the deadline instead of hanging
forever, but it does not restore the dropped retry.

A repo-wide audit of all 242 `RunAfter` call sites found the retry
filter is the only caller that (a) stores the handle as a bare
`TaskHandle`, (b) tests it against `kInvalid` in the timer callback to
decide whether to act, and (c) can reach a zero delay dynamically.
The collision is Posix-engine-only: the CF and Windows engines always
allocate a real timer and return a valid handle for `when <= 0`.

### Impact

Silent loss of a configured retry leading to deadline failure (or an
indefinite hang with no deadline) on Linux, the default Posix-engine
platform. Triggerable by an ordinary legal client config with no
server involvement and no malformed input (C-L680-1), or by a server
sending a zero pushback (C-L649-1). Probabilistic (~50% per retry at
a 1 ms base) rather than deterministic, which is why it presents as
flaky hangs rather than a hard failure.

### Reproduction (live, loopback, released grpcio 1.86.0)

Unix-domain-socket client/server; server fails the first attempt(s)
with `UNAVAILABLE`, then succeeds; 2 s per-call deadline:

- 1 ms backoff (`initialBackoff`/`maxBackoff` `"0.001s"`, mult 1.0,
  fail-1-then-OK, N=30 ×2): **26/60 wedges** — every wedge exactly 1
  invocation + `DEADLINE_EXCEEDED` at the deadline; every success
  exactly 2 invocations + OK.
- `maxBackoff` clamp (initial `"1s"`, max `"0.001s"`, N=30 ×2):
  **28/60 wedges**. Combined 54/120 vs 60 expected (z = −1.1σ) — the
  predicted coin flip.
- Second-retry wedge (initial `"0.002s"`, max `"0.01s"`, mult 0.5,
  fail-2-then-OK, N=20 ×2): **19/40 wedges** (z = −0.3σ).
- Controls: 2 ms backoff 0/20 wedges; 100 ms backoff 0/20 wedges.
- Server pushback `"0"` (C-L649-1 re-verified): 1 invocation,
  `DEADLINE_EXCEEDED` at 2.01 s / 2.0 s.
- Config validation still rejects `"0s"` backoff and sub-millisecond
  per-attempt timeouts (`INVALID_ARGUMENT`, 0 invocations), so the
  1 ms + jitter route is the only live zero.

### Fix

In `StartRetryTimer`, guard the **computed** delay — not the pushback
value, not the backoff value — and drive the retry without a timer
when it is zero. A pushback-only special case would leave C-L680-1
live; a backoff-only clamp would leave C-L649-1 live. The fix covers
both sources with one guard:

```cpp
  if (next_attempt_timeout == Duration::Zero()) {
    // A zero delay must not be routed through RunAfter(): the Posix event
    // engine runs the callback immediately on the executor and returns
    // TaskHandle::kInvalid, which OnRetryTimerLocked() would misread as
    // "timer cancelled" and silently drop the retry. Drive the retry
    // directly instead, with no timer pending (retry_timer_handle_ stays
    // kInvalid): the new attempt is created synchronously under the call
    // combiner, exactly as StartTransparentRetry() does. The guard is on
    // the computed delay, so it covers a zero from either source: server
    // pushback (grpc-retry-pushback-ms: 0) and BackOff::NextAttemptDelay()
    // (a 1 ms base truncated to zero by jitter).
    CreateCallAttempt(/*is_transparent_retry=*/false);
    return;
  }
```

The guard sits after the trace log and before the `RunAfter` call
(`retry_filter_legacy_call_data.cc:1889-1902` post-patch). It is safe
because both `StartRetryTimer` call sites run under the call combiner
(the per-attempt-recv-timeout path, `:664`, and the trailing-metadata
retry-decision path, `:1141`), and `CreateCallAttempt` is already
called directly under the combiner by `StartTransparentRetry` (`:1929`)
and the pending-batch path (`:1609`). No `GRPC_CALL_STACK_REF` is
taken on this path, so no `UNREF` is owed — the ref/unref pair stays
inside the timer path. `retry_timer_handle_` stays `kInvalid`, which
is the correct "no timer pending" state for the surface-cancel path
(`:1545`) and the pending-batch path (`:1565`). The
`OnRetryTimerLocked` gate is unchanged: it still correctly handles the
fired-then-cancelled race. An alternative — clamping the delay to
`Duration::Epsilon()` (1 ms) — was rejected because it changes retry
timing; driving the retry directly preserves "retry now" semantics.

### Tests

- End-to-end regression test (sketch, to be added in
  `test/core/end2end/tests/`, following the shape of
  `retry_cancel_during_delay.cc`): a retry policy with
  `initialBackoff`/`maxBackoff` `"0.001s"` and a fail-1-then-OK server
  must complete successfully on every iteration across many iterations
  (previously ~50% wedged with `DEADLINE_EXCEEDED`); a second case
  with server pushback `grpc-retry-pushback-ms: 0` must retry
  immediately instead of hanging to the deadline.
- The fix is source-verified only, NOT build-verified in this
  environment (no C++ build available here); CI must validate the fix
  and the regression test.

### Relationship to earlier reports (dup screen)

This is the un-fixed root cause underneath a closed family of reports
about retries hanging for certain configs. It is not a duplicate of
any of them:

- **#41036 "Client request may hangs forever for certain retry
  configs"** (2025-11-10, closed): same symptom, same config — the
  reporter used exactly `"initialBackoff": "0.001s", "maxBackoff":
  "0.001s"` and noted higher values work. It was marked as a
  duplicate of #39935 and closed; the only comment points to PR
  #43147. The retry is still dropped ~50% of the time on current
  master, proven live above.
- **#39935 "hangs forever when set 'perAttemptRecvTimeout'"**
  (2025-06-20, closed): different trigger (per-attempt timer). The
  per-attempt zero case is unreachable via config (sub-millisecond
  values are rejected at load), so its fix does not cover this report.
  The shared element is only the `OnRetryTimerLocked` else branch, not
  the delay source.
- **PR #43147 "[RetryTimer] Fix #41036: Release CallCombiner on
  invalid retry timer"** (2026-08-05, closed UNMERGED): its diff adds
  exactly the `else { GRPC_CALL_COMBINER_STOP(...) }` branch to
  `OnRetryTimerLocked` — the line that is already present in master
  507a9537. Its diagnosis is the leaked CallCombiner, not the zero
  delay; releasing the combiner makes the call end at the deadline
  instead of hanging forever, but it does **not** restore the dropped
  retry. This PR fixes what #43147 left open.

No upstream issue or PR mentions backoff jitter truncation or a 1 ms
backoff wedging ("RunAfter kInvalid retry" search: 0 results).

## Filing notes

- File as ONE PR covering both C-L680-1 and C-L649-1; the title and
  body above already frame it that way. Do not split them — the fix
  is a single guard and either half alone would invite a "fixed by
  the other half" close.
- Fresh GitHub API dup screen owed immediately before filing (search
  `initialBackoff retry timer`, `RunAfter kInvalid retry`, and the
  #41036/#39935/#43147 family for any new fix PR).
- Suggested branch name: `fix/c-l680-1-zero-retry-delay`.
- Honest limits to keep in the PR (already in the body): the fix is
  source-verified only here; CI must build and run the regression
  test. The streaming-call rescue hypothesis (a later surface batch
  may rescue the wedge via the `:1565` pending-batch path) is
  untested — the wedge is total for unary calls and the fix makes the
  question moot, but do not claim the streaming case was measured.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not;
  no C++ build in this environment).
- No claim about the streaming-call rescue (untested; see above).
- No claim that #41036/#39935 were "fixed" — the point of this PR is
  that the retry drop underneath them was never fixed.
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.
