# PR PACK — L750-BACKOFF-1: retry backoff / hedging delay past ~24.8 days silently becomes ~1 ms (CWE-20 / CWE-400)

**Status: LIVE-VERIFIED, PACK-READY — EXCEPT the git-correct diff is NOT built.**
A system execution-risk notice in this session prohibits git / build / test /
import / extract operations on repo checkouts, so no worktree, no
`git apply --check`, no reverse-apply and no byte-identity check could be
performed by the coordinator. **The parent must authorize the git work or
reroute it before the diff is built.** What this pack DOES contain, verified
firsthand by the coordinator: the fix-site pin, the fresh GitHub API dup
screens (CLEAN), the proposed fix text, and the paste-ready PR body. Do NOT
file on the proposed diff text alone — the diff must be generated from a
real file edit and verified before filing.

- Candidate: L750-BACKOFF-1 (lane L750, note
  `lanes/L750/L750-service-config-25-NOTE.md`, SHA `18f5ff2a`, 736 lines,
  Medium). Findings row in GRPC.xlsx: row 951, "Verified — live (PR
  pending — dup screen CLEAN 2026-12-05)" (status updated by the
  coordinator after the fresh screens below).
- Repo: **grpc/grpc-node** (grpc-js), NOT grpc/grpc. Filing route is a
  parent decision (same as L720-CRASH-1). HEAD: grpc-node `d66661e2`
  (verify at filing).
- Live verification: probe driver `l750_backoff.js` (8 + 4 + 2 legs,
  runs 1/2). Model 387/387 PASS ×2 byte-identical (coordinator re-ran
  firsthand rc=0, 387/387). Regression of the L733 model 344/344 ×2
  byte-identical.

## Proposed PR title

`[retry] Clamp retry backoff and hedging delay to the 32-bit timer limit`

## Proposed PR body (paste-ready, professional)

### Issue

A retry `initialBackoff` / `maxBackoff` or `hedgingDelay` past ~24.8
days silently becomes ~1 ms: the client retries or hedges
immediately instead of after the configured delay.

```js
// service config: retry initialBackoff "9999999999s" (~317 years)
// server fails the first attempts, succeeds later
// EXPECTED: the retry waits ~317 years (i.e. effectively never)
// ACTUAL: the retry fires ~34-85 ms later — the call completes fast
```

The same inversion hits hedging: `hedgingDelay: "9999999999s"`
fires all 3 hedged attempts immediately (arrivals 227/227/227 ms)
instead of 1 arrival. The operator's configured restraint is
inverted: a client told to retry rarely (or hedge never) instead
retries/hedges immediately — a retry storm against a failing backend,
and hedged attempts multiplying load.

### Root cause

`packages/grpc-js/src/retrying-call.ts` (grpc-node HEAD `d66661e2`):
`getNextRetryBackoffMs` returns `jitter * nextRetryBackoffSec * 1000`
and `maybeRetryCall` feeds it RAW into `setTimeout` (no clamp, no
range check); `hedgingDelay` goes to `setTimeout(...,
hedgingDelaySec * 1000)` with NO jitter. Node's `setTimeout` with a
delay above 2^31−1 ms (2147483647) emits a `TimeoutOverflowWarning`
and fires in 1 ms. The boundary is exact for hedging (SHARP — no
jitter): `"2147483s"` (2147483000 ms) → 1 arrival; `"2147484s"`
(2147484000 ms) → 3 arrivals, gaps 0/0. For retry it is
jitter-dependent (overflow iff `jitter * backoffSec * 1000 >
2^31−1`, jitter ∈ [0.8, 1.2]): `"1789569s"` never overflows,
`"2684355s"` always overflows.

### Impact

A backoff/hedge delay past ~24.8 days becomes ~1 ms, so a client
configured for rare retries or no hedging instead hammers a failing
backend immediately. Severity is Medium, not High: the trigger is
the operator's own config with a duration past ~24.8 days (unusual
but plausible — e.g. a "retry effectively never" backoff), not a
remotely injectable value, and the effect is load amplification
rather than a crash or data corruption. One clamp in
`retrying-call.ts` fixes it.

### Reproduction (live, grpc-js, loopback)

| Leg | Result |
|---|---|
| retry `initialBackoff "9999999999s"`, server fails 1–2, succeeds 3rd | gaps **34/60 ms** (r1), **85/78 ms** (r2) — call OK fast; a correct 317-year backoff would never complete; 2 `TimeoutOverflowWarning`s per run |
| retry `maxBackoff "9999999999s"`, multiplier 1e308 | gaps **652/20/20 ms** (r1) — first gap ~0.5 s (correct), later gaps ~0 ms |
| retry control `"0.5s"` / `"0.5s"` | gaps **510/588 ms**, **476/558 ms** — correct ~500 ms |
| hedging `hedgingDelay "9999999999s"`, server 3000 ms | hedge arrivals **227/227/227 ms** (gaps 0/0), r2 **123/187/187 ms** — all 3 hedges fire immediately; correct behaviour would be 1 arrival |
| hedging control `"0.5s"` | arrivals **105/588/1089 ms** (gaps 483/501) — correct |
| hedging boundary `"2147483s"` vs `"2147484s"` | LOW → **1 arrival** both runs; HIGH → **3 arrivals, gaps 0/0** both runs, warning `2147484000` ×2 per run — threshold exactly 2147483647 ms |

### Fix

Clamp the delay before it reaches `setTimeout` — one clamp in
`retrying-call.ts` fixes both the retry and the hedging path (the
retry path in `getNextRetryBackoffMs` / `maybeRetryCall`, the hedging
path where `hedgingDelaySec * 1000` is passed to `setTimeout`).
The proposed change (not git-verified — see the status line):

```ts
// clamp any retry/hedging delay to the maximum setTimeout value
// (2^31 - 1 ms) before scheduling, so a configured delay past
// ~24.8 days waits the maximum instead of firing in ~1 ms:
const MAX_TIMEOUT_MS = 2147483647;
delayMs = Math.min(delayMs, MAX_TIMEOUT_MS);
```

(Apply at the `setTimeout` call sites for the retry backoff and for
`hedgingDelay`; the implementation worker is to place the clamp where
both paths share it if possible, and to confirm `maxBackoff` is
honoured as the upper bound for the retry path.) The fix is
source-verified only here; CI must build and run the regression
tests.

### Tests

- New tests in the grpc-js retrying-call tests: a retry policy with
  `initialBackoff "9999999999s"` must NOT complete fast (the retry
  must not fire within the test window); a hedging policy with
  `hedgingDelay "9999999999s"` must produce exactly 1 arrival; the
  hedging boundary `"2147483s"` (1 arrival) vs `"2147484s"` (still 1
  arrival after the fix — clamped, not overflowed) must hold.
  Controls: the `"0.5s"` legs must keep their ~500 ms gaps.

### Relationship to earlier reports (dup screen)

Fresh GitHub API dup screens run by the coordinator 2026-12-05
(search API, `repo:grpc/grpc-node`):

| Query | Total | Result |
|---|---|---|
| `initialBackoff maxBackoff overflow setTimeout` | 0 | — |
| `hedgingDelay overflow` | 0 | — |

**Conclusion: CLEAN.** Own open PRs checked: none of the 22 open PRs
by Subhan1794 touches grpc-js (all are grpc/grpc) — CLEAN. Related
in-repo findings, NOT duplicates: L748-L5 (Low — retry
`initialBackoff` above ~20.7 days overflows `setTimeout`, retries
fire immediately; SAME `setTimeout` overflow family, but a different
row and a narrower trigger — initial-backoff-only, with the
`getNextRetryBackoffMs` return value never clamped to `maxBackoff`.
This PR's clamp covers L748-L5's site as well; the parent may fold
L748-L5 into this PR's evidence or leave it as a separate Low row);
L750-WRRWRAP-1 (Low — WRR `durationToMs` `|0` wrap, a different
overflow site); L721-L2 (threshold arithmetic — the 1952257860.9
correction — same 2^31 timer family, different mechanism).

## Filing notes

- Repo is **grpc/grpc-node**; suggested branch name:
  `fix/l750-backoff-hedging-delay-clamp`.
- **Diff BLOCKED — do not file until the diff is built and verified**
  (see the status line). The implementation worker (or parent) must:
  generate the diff from a real file edit in a worktree at HEAD
  `d66661e2`; `git apply --check` clean; reverse-apply OK; changed
  files byte-identical between the hunt HEAD and the fork master.
  Files touched: `packages/grpc-js/src/retrying-call.ts` (+ clamp)
  and the regression tests.
- Honest limits to keep in the PR (already in the body):
  source-verified only here; CI must build and run the regression
  tests.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not).
- No claim this fixes the WRR `|0` wrap (L750-WRRWRAP-1 — a different
  site) or the retry-buffer / keepalive overflows (different
  mechanisms).
- No claim a remote attacker can trigger this without control of the
  service config (state the caveat as written in Impact).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.

## Pack-only notes (not for the PR body)

- **Diff blocker (parent action owed):** a system execution-risk
  notice in this session prohibits git/build/test/import/extract
  operations on repo checkouts. The coordinator did not perform the
  git work and did not ask a worker to do it silently. The parent
  must authorize the git work or reroute it, then verify the diff
  firsthand before filing.
- **Fold decision (parent may overrule):** L748-L5 (row 948, Low) is
  the same `setTimeout` overflow at the same `getNextRetryBackoffMs`
  site with a narrower trigger (initial-backoff-only). This PR's
  clamp covers it; the parent may fold L748-L5 into this PR's
  evidence (it stays a Low row either way — no separate PR).
- **Residuals carried (parent-owned):** R-L750-1
  (`weight_expiration_period` wrap not live-probed), R-L750-2 (retry
  jitter band interior probabilistic), R-L750-3 (whether re-resolution
  heals a TXT parse error); R-L733-1 CLOSED by L750; the L750 WRAP-1
  fold onto row 889 is recorded in the sheet.
- **Files:** this pack only. No diff file exists yet (blocked, see
  above). Lane evidence: `lanes/L750/` (`l750_backoff.js`, model
  387/387, logs).
