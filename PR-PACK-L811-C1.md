# PR PACK — L811-C1: negative retry-policy durations bypass "must be greater than 0" validation and silently defeat retries

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L811-C1 (lane L811, note `lanes/L811/L811-c-core-retry-filter-15-NOTE.md` §§1a, 2A, 7, Findings row 1017, Medium).
- Live verification: lane L811 `l811_negdur.py` (SHA `c7d7b87008eb973464e1e9f718a760b234174cf818168eef2ac14b0d3796463d`) + `l811_sweep.py` / `l811_sweep2.py` (boundary sweeps); model checker `l811_model.py` **67 checks, ALL PASS, byte-identical x2** (`l811_model_out1.txt` == `l811_model_out2.txt`, SHA `205e01a754886cd210d90d461bbbf826346909f1ddb28b0034d4f56269b856f5`). Live results `l811_negdur_r1.json` / `l811_negdur_r2.json`, `l811_negdur_trace_neg50.json` + `.err`, `l811_negdur_trace_pos1.json` + `.err`.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (2026-12-04). All pins below verified firsthand at that HEAD via `raw.githubusercontent.com/grpc/grpc/507a9537/...` (2026-12-05). `git diff v1.86.0 507a9537` is EMPTY for `json_object_loader.cc`, `time.h`, `time.cc`, `retry_service_config.cc` — so the pinned source also describes the live-tested wheel's build for these files.

## Proposed PR title

`[retry] Reject negative retry durations: check <= 0, not == 0`

## Proposed PR body (paste-ready, professional)

### Issue

A negative-fraction duration in service-config JSON (`"0.-5s"` =
−50 ms) passes the retry-policy validation that claims "must be
greater than 0" and reaches the filter as a negative `Duration`, where
it silently defeats retries through the same `kInvalid` gate as the
zero-delay bug — in TWO places the zero-delay fix does not cover:
(a) the per-attempt timer (`RunAfter(−50 ms)` returns `kInvalid`,
`OnPerAttemptRecvTimerLocked` no-ops, a hanging attempt runs to the
full call deadline instead of retrying); (b) the retry backoff
(`NextAttemptDelay` negative, `RunAfter` returns `kInvalid`, EVERY
retried call wedges with 1 attempt).

### Root cause

Two holes, both in validation:

1. `LoadDuration` rejects negative SECONDS but never looks at the sign
   of the FRACTION. `LoadDuration::LoadInto`
   (`src/core/util/json/json_object_loader.cc:58-95`): after stripping
   the `"s"` suffix it parses the fractional part with
   `absl::SimpleAtoi(after_decimal, &nanos)` and scales to
   nanoseconds, then checks only `if (seconds < 0 || seconds >
   315576000000)` (`:91`). There is NO `nanos < 0` check anywhere in
   the file. So `"0.-5s"` parses cleanly to seconds=0,
   nanos=−50,000,000 → `Duration −50 ms`, with zero errors. (The same
   loader serves every `Duration` field in every service config.)
2. The retry validation checks `== Zero()` only, on all three duration
   fields. `RetryMethodConfig::JsonPostLoad`
   (`src/core/client_channel/retry_service_config.cc:151-156`
   initial/maxBackoff, `:186-196` perAttemptRecvTimeout) adds "must be
   greater than 0" iff the parsed value `== Duration::Zero()`; there is
   no `<= Zero()` / `< Zero()` check anywhere in the file. A negative
   value therefore passes a check whose own error text promises
   "greater than 0". These three checks are the ONLY validation between
   the JSON string and the filter.

The two consumers both route a non-positive value straight into
`RunAfter`: the `CallAttempt` ctor
(`legacy_call_data.cc:145-160`) calls
`RunAfter(per_attempt_recv_timeout, …)` with no sign check, and
`StartRetryTimer` (`:1877-1901`) calls
`RunAfter(next_attempt_timeout, …)` where `next_attempt_timeout` is
`BackOff::NextAttemptDelay()` (no clamp — a negative base stays
negative) or a server pushback (which IS `GRPC_CHECK`ed `>= Zero()`,
so pushback cannot be the negative source). The zero-delay fix's guard
(`if (next_attempt_timeout == Duration::Zero())`) does NOT cover a
negative computed delay. Only the Posix engine short-circuits `when <=
0` to `kInvalid`; CF/Windows would allocate a real handle and fire
immediately — so the wedge is Posix-only, like the zero-delay bug.

The hole is reachable from exactly ONE entry point: service-config
JSON (channel arg `grpc.service_config`, DNS TXT, or xDS-synthesised
JSON). xDS cannot produce it: its `ParseDuration` rejects negative
seconds AND negative nanos, and its synthesised JSON emits no
`perAttemptRecvTimeout` field. No channel arg sets a retry duration.

### Impact

Silently defeated retries: a hanging attempt runs to the full call
deadline instead of retrying (per-attempt timer), and every retried
call wedges with a single attempt (backoff). Availability only — no
crash, no corruption, no cross-tenant effect — hence Medium, same
class as the zero-delay retry bug. The trigger is a malformed local
service-config value, not a remote peer. Note the validator's error
text convicts the check: all three duration checks say "must be
greater than 0" while testing only `== Zero()` — the code's own
message states the intended invariant that the code fails to enforce.

### Reproduction (live, Unix-domain sockets, released grpcio 1.86.0)

Unary fail-1-then-OK server (3 s timeout) for the backoff legs;
hanging attempt-0 server (attempt 0 sleeps 5 s, call timeout 2 s) for
the per-attempt legs. Every leg run twice (r1+r2); codes and
invocation counts identical across rounds.

| Leg | Config | r1 | r2 |
|---|---|---|---|
| perAttempt `"0.-5s"` (−50 ms) + hedging | OK, 2 inv, 0.077 s | OK, 2 inv, 0.063 s |
| perAttempt `"0.-001s"` (−1 ms) + hedging | INVALID_ARGUMENT, 0 inv | INVALID_ARGUMENT, 0 inv |
| perAttempt `"-1s"` | INVALID_ARGUMENT, 0 inv | INVALID_ARGUMENT, 0 inv |
| initial/maxBackoff `"0.-5s"` | **DEADLINE_EXCEEDED, 1 inv, 3.002 s** | **DEADLINE_EXCEEDED, 1 inv, 3.003 s** |
| initial/maxBackoff `"0.05s"` (control) | OK, 2 inv, 0.052 s | OK, 2 inv, 0.050 s |
| perAttempt `"0.-5s"`, hanging attempt 0 | **DEADLINE_EXCEEDED, 1 inv, 2.003 s** | **DEADLINE_EXCEEDED, 1 inv, 2.003 s** |
| perAttempt `"0.001s"`, hanging attempt 0 (control) | OK, 2 inv, 0.058 s | OK, 2 inv, 0.045 s |
| no perAttempt, hanging attempt 0 | DEADLINE_EXCEEDED, 1 inv, 2.002 s | DEADLINE_EXCEEDED, 1 inv, 2.005 s |

- **(a) Per-attempt twin, traced.** Under `GRPC_TRACE=retry` the
  attempt logs `per-attempt timeout in -50 ms`, then
  `perAttemptRecvTimeout timer fired: error=OK,
  per_attempt_recv_timer_handle_ is valid =false` — the callback RAN
  but the `kInvalid` gate no-op'd it — and exactly **1** `creating call
  attempt` line (no attempt 2). The negative timer is indistinguishable
  from having NO timer at all (same outcome as the no-perAttempt leg):
  a hanging attempt that should have been retried at 50 ms instead runs
  to the full 2 s call deadline.
- **(b) Backoff wedge.** Negative backoff wedges on EVERY retried
  call: attempt 0 fails (retryable), `NextAttemptDelay` computes a
  negative delay, `RunAfter` returns `kInvalid`,
  `OnRetryTimerLocked` no-ops — DEADLINE_EXCEEDED, 1 inv, 3.002–3.003 s,
  twice. The +50 ms control retries fine (OK, 2 inv).
- **The boundary is VALUE-based, not digit-based (sweep, 14 values,
  perAttempt field):** rejected — `"0.-0001s"`, `"0.-0009s"`,
  `"0.-001s"`, `"0.-002s"`, `"0.-005s"`, `"0.-009s"` (−0.1…−9 ms),
  `"0.-0010s"`, `"0.-0000001s"`, `"0.-000001s"`; accepted —
  `"0.-01s"`, `"0.-02s"`, `"0.-05s"`, `"0.-1s"` (−10…−100 ms),
  `"0.-010s"`. Second sweep confirms: `"0.-100s"`/`"0.-101s"`
  accepted; `"0.-000010s"`/`"0.-000009s"`/`"0.-000000001s"` rejected.
  So the bypass needs |value| ≥ 10 ms. (The sub-10 ms rejection is an
  unexplained wheel-vs-source anomaly, recorded honestly below — it
  NARROWS the finding but does not touch it: the ≥ 10 ms bypass is
  live-proved twice over, traced, on all three fields.)

### Fix

Two layers (either alone closes the live hole; both is the honest fix):

1. **Validation fix (closes the source):** `== Duration::Zero()` →
   `<= Duration::Zero()` in the three `JsonPostLoad` checks in
   `retry_service_config.cc` (`:151`, `:158`, `:193`), and/or reject
   negative nanos in `LoadDuration` (`json_object_loader.cc`). The
   minimal fix is `<=` in the three places, not a redesign — after it,
   `StartRetryTimer` can only see ≥ 0 (jitter truncation yields 0, never
   negative; pushback is `GRPC_CHECK`ed ≥ 0).
2. **Defense-in-depth:** widen the zero-delay fix's guard in
   `StartRetryTimer` from `== Duration::Zero()` to
   `<= Duration::Zero()` — one character, no behaviour change on any
   valid config — so a negative computed delay can never again reach
   `RunAfter` from any source.

### Tests

- Unit tests on the config loader: `"0.-5s"`, `"0.-01s"`, `"0.-1s"`
  must each be rejected at parse/validation time for
  `perAttemptRecvTimeout`, `initialBackoff`, and `maxBackoff`; `"0s"`
  stays rejected; positive values stay accepted.
- End-to-end regression test (following the shape of
  `retry_cancel_during_delay.cc`): a retry policy with a negative
  backoff must fail at config load, never wedge; a hanging attempt
  with a negative per-attempt timeout must fail at config load.
- The fix is source-verified only, NOT build-verified in this
  environment (no C++ build available here); CI must validate the fix
  and the regression test.

### Relationship to earlier reports (dup screen)

This is a DISTINCT root cause from the zero-delay retry bug
(C-L680-1, Findings row 831) and must not be folded into it: C-L680-1
is backoff-jitter truncation to zero; this is a validation hole in the
JSON duration loader + `== Zero()` checks, with distinct live
manifestations (the per-attempt timer no-op is NOT part of C-L680-1,
and the negative-backoff wedge BYPASSES the C-L680-1 fix's
`== Zero()` guard). Related, already-known reports:

- **#41036 "Client request may hangs forever for certain retry
  configs"** (closed): same symptom family — the reporter used exactly
  `"initialBackoff": "0.001s", "maxBackoff": "0.001s"`. It was marked a
  duplicate of #39935 and closed; the retry is still dropped on current
  master (C-L680-1, proven live). Its mechanism is jitter truncation
  to zero, not negative durations — different root cause.
- **#39935 "hangs forever when set 'perAttemptRecvTimeout'"**
  (closed): different trigger (per-attempt timer, zero case). The
  per-attempt zero case is unreachable via config; this report's
  negative case is reachable and live.
- **#38908 "Client retry perAttemptRecvTimeout crash"** (closed, C++
  1.54.3): a crash with a VALID positive `"0.02s"` perAttemptRecvTimeout
  (null-deref in `call_attempt_tracer`) — verified by reading the issue
  body firsthand. Different bug: valid config crashing, not a negative
  value passing validation.

No upstream issue or PR mentions a negative retry duration, a negative
`LoadDuration` fraction, or the `== Zero()` vs `<= Zero()` gap.

## Filing notes

- Fresh GitHub API dup screen run 2026-12-05 (this pack, must be
  re-run immediately before filing):
  - `repo:grpc/grpc perAttemptRecvTimeout negative` — total 3 (#39935,
    #38908, #26933 FLAKE — all reviewed above, none matches).
  - `repo:grpc/grpc LoadDuration negative` — total 0.
  - `repo:grpc/grpc initialBackoff negative duration` — total 10
    (#36638, #1633, #11277, #9483, #12867, #13371, #16847, #17250,
    #18492, #25540 — generic backoff questions/config, none matches).
  - `repo:grpc/grpc must be greater than 0 retry` — total 8 (#41217,
    #41036, #38734, #38164, #34825, #26437, #13800, #21970 — reviewed
    above, none matches).
  - `author:Subhan1794 perAttemptRecvTimeout` (own open PRs) — total 0.
  - **Verdict: CLEAN. No matching open upstream fix, no own-PR overlap.**
- Suggested branch name: `fix/l811-c1-negative-retry-duration`.
- File as its own PR, NOT folded into the C-L680-1 PR (row 831) — the
  fix sites differ (validation vs timer guard) and the C-L680-1 pack's
  guard does not cover this. Do note the defense-in-depth widening of
  the C-L680-1 guard in the PR body if the C-L680-1 PR is still open.
- Honest limits to keep in the PR (already in the body): the fix is
  source-verified only here; CI must build and run the regression test.
  The sub-10 ms negative rejection mechanism is unexplained (the wheel
  rejects −1…−9 ms while the pinned v1.86.0/507a9537 source predicts
  they parse to −1…−9 ms and pass; the boundary is VALUE-based, proven
  by the `−0010`/`−010` digit pair) — it narrows the finding to
  |value| ≥ 10 ms and does not affect the fix. Also note the sign-flip
  quirk `"-0.5s"` parses to +500 ms (benign: makes a timeout LONGER,
  never shorter). Live legs ran against the grpcio 1.86.0 wheel, not a
  locally built master binary; static pins are at master HEAD 507a9537.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not;
  no C++ build in this environment).
- No claim the sub-10 ms anomaly is explained (it is not; recorded as
  an open residual, R-L811-1).
- No claim #41036/#39935 were "fixed" — the point of this PR is that
  the negative-duration route underneath the same symptom was never
  fixed.
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.
