# PR PACK — C-L290-1: Negative backoff durations pass validation and the retry timer never fires — the call hangs until the client deadline

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. DO NOT FILE FROM THIS
PACK WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING
(per the PR-direct rule) — the screen in this pack was run at pack
time (2026-12-05 ~17:0x PKT); the coordinator/parent files; this
worker only drafts. No PR/issue filed, no git work done, no diff
generated.**

- Candidate: C-L290-1 (lane L290, note
  `lanes/L290/L290-service-config-channel-args-2-NOTE.md` §1;
  GRPC.xlsx row 495, Medium, "Verified — live (PR pack owed)").
- Live PoC: released grpcio 1.86.0 wheel in `poc-venv`, loopback
  only, UNAVAILABLE server. Evidence: `lanes/L290/l290_debug1.py`,
  `l290_debug2.py` (E10b 3/3 hangs), model
  `lanes/L290/l290_model.py` **74/74 PASS** on run 4
  (`l290_model_run4.log`).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fix sites
  verified firsthand at HEAD via raw.githubusercontent.com (see
  Live verification). Path correction: the lane note cites
  `json_object_loader.cc` and `time.h` without directories — at
  HEAD they are `src/core/util/json/json_object_loader.cc` and
  `src/core/util/time.h`. Line pins otherwise match.

## Proposed PR title

`[retry] Reject negative backoff durations in service config`

## Proposed PR body (paste-ready, professional)

### Issue

A genuinely negative backoff (`initialBackoff` / `maxBackoff` with
negative nanos, e.g. `"0.-5s"`) passes service-config validation
and the retry timer never fires, so the call hangs until the client
deadline with exactly 1 RPC — the retry never happens, and the
config error that caused it is silently accepted.

### Reproduction (live, loopback, released grpcio 1.86.0)

```python
import json, grpc
sc = json.dumps({"methodConfig": [{"name": [{"service": "test.Test"}],
    "retryPolicy": {"maxAttempts": 5, "initialBackoff": "0.01s",
                    "maxBackoff": "0.-5s", "backoffMultiplier": 2,
                    "retryableStatusCodes": ["UNAVAILABLE"]}}]})
ch = grpc.insecure_channel("localhost:PORT", options=[("grpc.service_config", sc)])
ch.unary_unary("/test.Test/Call")(b"x", timeout=6)   # vs UNAVAILABLE server
# -> DEADLINE_EXCEEDED at 6.00 s, server saw exactly 1 RPC (3/3 reps in
#    debug2 + run 1's 15 s client timeout: DEADLINE at 15.01 s, 1 RPC).
# Negative initialBackoff "0.-5s": same hang, 1 RPC, 6.00 s.
# Negative maxBackoff "0.-1s" (-100ms): same hang, 1 RPC, 6.00 s.
# Controls: maxBackoff "1.-5s" (= +0.5s): 5 RPCs, UNAVAILABLE in 0.18 s.
#           backoff "-0.5s"/max "-0.5s" (sign-drop to +0.5s): 5 RPCs in 1.91 s.
```

Driver: `lanes/L290/l290_debug2.py` (E10b 3/3 hangs; E10d
negative initialBackoff). The hang band is negative durations of
magnitude ≥ 1 ms: sub-ms negatives (`"0.-001s"` = `-0.1 ms` →
truncates to `0 ms`) ARE rejected (`"must be greater than 0"`,
model E12/debug1), because `Duration` is ms-resolution.

### Root cause

`LoadDuration` (`src/core/util/json/json_object_loader.cc:58-96`
at HEAD) parses the fraction independently: `"0.-5s"` → seconds
`0`, nanos `SimpleAtoi("-5")` scaled to `-500,000,000`.
`Duration::FromSecondsAndNanoseconds(0, -500M)` is `-500 ms`
(`Duration` is ms-resolution:
`NanosecondsRoundDown(nanos) = nanos / 1e6`, truncation toward zero,
`src/core/util/time.h:225-227`).

The retry validation
(`src/core/client_channel/retry_service_config.cc:151-159` at HEAD)
checks only `initial_backoff_ == Duration::Zero()` and
`max_backoff_ == Duration::Zero()` — `-500 ms != 0`, so the
negative value passes. The retry timer is then scheduled with a
negative delay and never fires (the same dead-timer outcome as
C-L217-1's 0 ms jittered timer).

The only way to write a negative duration is the negative-nanos
shape: `"-1s"` / `"-1.5s"` are range-rejected (seconds `-1 < 0`),
and `"-0.5s"` sign-drops to `+0.5s` (C-L280-1); the hang band is
therefore exactly negative durations of magnitude ≥ 1 ms written
as `"0.-<n>s"`.

### Impact

Medium (same tier as C-L217-1's hang). The trigger is an operator
config error, but the failure mode is a hang until the client
deadline with retries never happening — the call occupies the
client for the full deadline instead of failing fast, and the
config error that caused it is silently accepted. A single
misconfigured service config can wedge every retried call on the
channel for the full deadline.

### Why Medium, not High / not Low

- Not High: the trigger is an operator config error, not an
  attacker-controlled input; the blast radius is the misconfigured
  client's own calls hanging to their deadline, not a server or
  cross-tenant effect.
- Not Low: a validated config silently produces a hang instead of
  a fast failure or a rejection — the validator's job is exactly
  to catch this, and the failure mode (full-deadline hang, 1 RPC,
  no retries) is the worst silent outcome for a retry policy.

### Fix

Two complementary changes, same fix family as C-L217-1 (clamp the
retry delay) and C-L280-1 (reject negative nanos in `LoadDuration`).
Source-level sketch only — NOT build-verified in-sandbox; no C++
build exists here, CI must validate it. No diff was generated for
this pack (git work forbidden for this worker).

1. **Reject negative nanos in `LoadDuration`**
   (`src/core/util/json/json_object_loader.cc:58-96`): after the
   fraction is parsed and scaled, if `nanos < 0` (with seconds `0`,
   i.e. a negative duration) add a validation error — the same
   place that already rejects `seconds < 0` and `> 9` fraction
   digits. This closes the hole for every duration field, not just
   retry backoffs (it is the C-L280-1 fix direction, extended from
   the `"-0.5s"` sign-drop to the `"0.-5s"` negative-nanos case).
   Note the `"-0.5s"` sign-drop itself (seconds `-0` parses as `0`,
   nanos `500M` positive) is a separate C-L280-1 behaviour and is
   NOT changed by this step.
2. **Validate backoff `> 0` in the retry policy**
   (`src/core/client_channel/retry_service_config.cc:151-159`):
   change the `== Duration::Zero()` checks for `initial_backoff_`
   and `max_backoff_` to `< Duration::Epsilon()` (i.e. reject any
   value below 1 ms, which is the smallest representable positive
   duration — `Duration::Epsilon()` is `Duration(1)`,
   `src/core/util/time.h:195`). This is defence-in-depth: even if
   a negative duration ever reaches the retry filter through
   another loader path, it is rejected at validation instead of
   producing a dead timer. (The C-L217-1 fix direction — clamping
   the computed retry delay to `Duration::Epsilon()` at scheduling
   time — would also close the dead-timer outcome; either change
   suffices for the timer, but validation is the right layer for a
   config error.)

### Tests

- Service-config validation test: `initialBackoff "0.-5s"` and
  `maxBackoff "0.-5s"` / `"0.-1s"` must be rejected with a
  validation error (extend the existing `retry_service_config`
  test cases that cover `"0s"` → `"must be greater than 0"`).
- Regression test: the E10b shape — retry policy with
  `maxBackoff "0.-5s"` against an UNAVAILABLE server must fail
  fast at config load (INVALID_ARGUMENT), never reach the
  DEADLINE_EXCEEDED-at-6.00 s / 1-RPC hang.
- Controls that must keep passing: `"1.-5s"` (= +0.5 s) accepted
  with 5 RPCs; `"0.-001s"` still rejected as `must be greater than
  0`; `"0s"` still rejected; `"-0.5s"` behaviour unchanged
  (C-L280-1, separate finding).
- Existing retry service-config tests must keep passing.

### Honest limits (read before filing)

- **The fix is source-level and NOT build-verified in-sandbox.**
  CI must validate the sketch and the tests.
- The dead-timer step ("scheduled with a negative delay and never
  fires") is inferred from the live hang signature (1 RPC,
  DEADLINE at exactly the client timeout) plus the C-L217-1
  precedent — the exact timer-loss point inside the retry filter
  is the carried residual R-L217-1, not re-proven here.
- The `"-0.5s"` sign-drop (C-L280-1) is a separate finding in the
  same loader; this fix does not change it.
- The lane's own dup screen was web search only; the GitHub API
  screen in this pack is the first API screen (see Dup screen).

### Relationship to earlier reports

- **C-L217-1 (same hang signature, same fix family):** the 1 ms
  backoff hang — retry timer never fires, call hangs to the client
  deadline. C-L290-1 reaches the same dead timer through a
  different hole (negative duration passing the `== Zero()`
  check instead of a 0 ms jittered delay). The filing must cite
  C-L217-1's issue/PR and note the shared fix direction (clamp
  to `Duration::Epsilon()`).
- **C-L280-1 (same loader file):** `"-0.5s"` sign-drops to `+0.5s`
  — the other sign hole in `LoadDuration`. Same fix site family
  (reject negative nanos); different shape (sign-drop vs
  negative-nanos hang). The filing must cite it and state the
  boundary: this fix does not change the `"-0.5s"` behaviour.
- **C-L217-1 extension (same lane, §3):** `backoffMultiplier < 1`
  shrinks a healthy backoff into the [1 ms, 2 ms) hang band
  (7/10 hangs at 0.5× from 10 ms, always exactly 4 RPCs) — a
  third trigger into the same dead timer. Same row, same fix.
- **C-L290-2 (same lane, Low):** `maxTokens` > 1000 accepted
  (`retry_service_config.cc:56-67`, only `== 0` checked) — same
  file, different validation gap, no PR per the Low rule.
- **Nearest upstream reports (dup screen):** #41036 (closed,
  "Client request may hangs forever for certain retry configs")
  and #39935 (closed, "hangs forever when set
  'perAttemptRecvTimeout'") — both retry hangs, neither about
  negative backoff values. The filing must cite both and
  distinguish them. #41217 (open, "Allow for max retry to be
  infinite") is a feature request, unrelated.

## What NOT to include

- Do NOT claim the fix is build-verified — it is a source-level
  sketch; CI must validate it.
- Do NOT claim the exact timer-loss point inside the retry filter
  is proven — it is the carried residual R-L217-1.
- Do NOT fold in the `"-0.5s"` sign-drop (C-L280-1) — separate
  finding, separate behaviour, unchanged by this fix.
- Do NOT file without a fresh GitHub API dup screen immediately
  before filing.

## Dup screen

Fresh GitHub API `search_issues` screen run by this worker,
2026-12-05 ~17:0x PKT (queries contain no parens; result JSON
unescaped from the double-escaped envelope before parsing; the
first attempts hit the API rate limit and were retried after the
reset window, per the 403-retry rule). Upstream AND our own open
PRs screened.

| # | Query | total_count | Verdict |
|---|---|---|---|
| 1 | `repo:grpc/grpc negative backoff retry hang` | **17** | No match. Open hit: #41217 [open] "Allow for max retry to be infinite" (feature request, unrelated). Nearest closed: #41036 "Client request may hangs forever for certain retry configs" and #39935 "hangs forever when set 'perAttemptRecvTimeout'" — both retry hangs, neither about negative backoff values; cite and distinguish. Rest closed/unrelated (docs, reconnect backoff, flakes). |
| 2 | `repo:grpc/grpc retry backoff negative nanos duration` | **10** | No match. All 10 closed, all about reconnect/connection backoff tuning or docs — none about negative nanos or retry-policy validation. |
| 3 | `repo:grpc/grpc author:Subhan1794 retry backoff` | **0** | No own-PR overlap. |

**Dup screen verdict: CLEAN — no matching open upstream report and
no overlap with our own open PRs (#44083–#44116) or issue #44099.**
Nearest neighbours to cite in the filing: #41036 and #39935 (both
closed, both distinguished above). NOTE: this screen was run at pack
time; the PR-direct rule still requires a FRESH screen immediately
before filing.

## Live verification (this pack, 2026-12-05 ~17:0x PKT)

- Lane note read in full
  (`lanes/L290/L290-service-config-channel-args-2-NOTE.md`, §1, §5,
  §6); numbers re-confirmed from the note (E10b 3/3 hangs, 1 RPC,
  DEADLINE at 6.00 s / 15.01 s; controls 5 RPCs in 0.18 s / 1.91 s;
  `"0.-001s"` rejected; model 74/74 run 4).
- Fix sites verified firsthand at HEAD `507a9537` via
  raw.githubusercontent.com:
  - `src/core/client_channel/retry_service_config.cc:151-152`
    `initial_backoff_ == Duration::Zero()` check; `:158-159`
    `max_backoff_ == Duration::Zero()` check; `:56-62`
    `maxTokens` `== 0` check (C-L290-2, same file).
  - `src/core/util/json/json_object_loader.cc:58-96`
    `LoadDuration::LoadInto` — fraction parsed independently via
    `SimpleAtoi`, scaled to nanos, `seconds < 0` range-checked,
    then `Duration::FromSecondsAndNanoseconds(seconds, nanos)`.
  - `src/core/util/time.h:225-227` `NanosecondsRoundDown`
    (`nanos / GPR_NS_PER_MS`, truncation toward zero); `:192`
    `Duration::Zero()`; `:195` `Duration::Epsilon()`
    (`Duration(1)`); `:356-358` `FromSecondsAndNanoseconds`.
- No files deleted, no PR/issue filed, no git work, no credentials
  used, no schedules created, no C++ build attempted.
