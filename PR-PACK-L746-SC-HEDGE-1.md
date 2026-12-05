# PR PACK — L746-SC-HEDGE-1: non-array `nonFatalStatusCodes` in a hedging policy crashes the grpc-js client process (CWE-20 / CWE-703)

**Status: LIVE-VERIFIED, PACK-READY — EXCEPT the git-correct diff is NOT built.**
A system execution-risk notice in this session prohibits git / build / test /
import / extract operations on repo checkouts, so no worktree, no
`git apply --check`, no reverse-apply and no byte-identity check could be
performed by the coordinator. **The parent must authorize the git work or
reroute it before the diff is built.** What this pack DOES contain, verified
firsthand by the coordinator: the fix-site pin, the fresh GitHub API dup
screen (CLEAN), the proposed fix text, and the paste-ready PR body. Do NOT
file on the proposed diff text alone — the diff must be generated from a
real file edit and verified before filing.

- Candidate: L746-SC-HEDGE-1 (lane L746, note
  `lanes/L746/L746-language-bindings-47-NOTE.md`, SHA `d4615761`, 637 lines,
  Medium). Findings row in GRPC.xlsx: row 940, "Verified — live (PR pending
  — dup screen CLEAN 2026-12-05)" (status updated by the coordinator after
  the fresh screen below).
- Repo: **grpc/grpc-node** (grpc-js), NOT grpc/grpc. Filing route is a
  parent decision (same as L720-CRASH-1). HEAD: grpc-node `d66661e2`
  (verify at filing).
- Live verification: server method `Abort` always fails UNAVAILABLE;
  client hedging policy `maxAttempts: 3, hedgingDelay: '0s'`. Crash legs
  SC-HEDGE-CRASH-STR (`'UNAVAILABLE'`), -NUM (`123`), -OBJ (`{a: 1}`):
  **process CRASH, rc=1, uncaught `TypeError: list.some is not a function`
  at `retrying-call.js:289`** via `handleProcessedStatus (:369)` ←
  `handleChildStatus (:477)` ← `onReceiveStatus (:560)` — 4/4 + smoke
  each. Controls: VALID (`['UNAVAILABLE']`) and NONE (field absent) →
  CALL err 14 'boom', no crash (4/4 + smoke); `''` / `null` → CALL err 14
  (falsy values are dropped by the copy guard, safe). Latent on the
  success path: the same bad values with a succeeding `Echo` → CALL OK
  (4/4 + smoke each) — the bad value sits in the config until the first
  hedged failure, then kills the process. Model `l746_model.py` 396/396
  PASS ×2 byte-identical (coordinator re-ran firsthand rc=0, 396/396).

## Proposed PR title

`[service-config] Reject non-array nonFatalStatusCodes in hedging policies`

## Proposed PR body (paste-ready, professional)

### Issue

A hedging policy whose `nonFatalStatusCodes` is not an array crashes
the whole grpc-js client process with an uncaught `TypeError` on the
first hedged failure:

```js
const channel = new grpc.Channel(target, creds, {
  'grpc.service_config': JSON.stringify({
    methodConfig: [{
      name: [{ service: 'TestService' }],
      retryPolicy: undefined,
      hedgingPolicy: {
        maxAttempts: 3,
        hedgingDelay: '0s',
        nonFatalStatusCodes: 'UNAVAILABLE', // not an array
      },
    }],
  }),
});
// any RPC that fails -> uncaught TypeError: list.some is not a function
// -> the client process exits (rc=1), no error status is delivered
```

The value passes service-config validation and sits in the config
until the first hedged failure, then kills the process. Hedging exists
precisely for failing calls, so the crash arm is reached by any
ordinary RPC failure, not an exotic one.

### Root cause

Two code sites in `packages/grpc-js/src/service-config.ts`
(grpc-node HEAD `d66661e2`):

- Validator gap, `:226`: `if ('nonFatalStatusCodes' in obj &&
  Array.isArray(obj.nonFatalStatusCodes))` — the element validation
  runs ONLY for arrays. A non-array truthy value skips validation
  entirely, and then `:253`: `if (obj.nonFatalStatusCodes) {
  result.nonFatalStatusCodes = obj.nonFatalStatusCodes; }` copies the
  raw wrong-typed value into the validated result. (Contrast
  `validateRetryPolicy`: `retryableStatusCodes` MUST be an array —
  `!('retryableStatusCodes' in obj && Array.isArray(...))` throws — so
  the retry path has no such gap.)
- Consumer, `retrying-call.ts:450-456`: `isStatusCodeInList` does
  `list.some(...)`. `retrying-call.ts:544-548` (HEDGING branch of
  `handleProcessedStatus`) calls it with
  `hedgingPolicy!.nonFatalStatusCodes ?? []`. A string, number, or
  object has no `.some` → uncaught `TypeError`. The second call site
  (`:577`, RETRY branch) uses `retryPolicy.retryableStatusCodes`,
  which is strictly validated, so only the hedging branch is exposed.

### Impact

Uncaught exception killing the client process (rc=1) from a malformed
service config plus an ordinary RPC failure — no error status is
delivered to the app. Severity is Medium, not High: the trigger is
config-controlled (the app's own channel option, or a DNS TXT
`grpc_config` record the client is told to trust), not remotely
injectable into an arbitrary client, and it needs a failing attempt.
Same class as L720-CRASH-1 (service-config timeout crashes the client
process).

### Reproduction (live, grpc-js 1.14.0, loopback)

- `nonFatalStatusCodes: 'UNAVAILABLE'` / `123` / `{a: 1}`, server
  always failing UNAVAILABLE, hedging `maxAttempts: 3,
  hedgingDelay: '0s'` → **process crash, rc=1, uncaught `TypeError:
  list.some is not a function`** (4/4 + smoke each).
- `nonFatalStatusCodes: ['UNAVAILABLE']` (valid) or absent → CALL
  err 14 'boom', hedging proceeds, no crash (4/4 + smoke).
- `''` / `null` → CALL err 14 (falsy values dropped by the copy
  guard, safe).

### Fix

Validate `nonFatalStatusCodes` the way `retryableStatusCodes` is
validated: require an array and validate its elements, in
`validateHedgingPolicy` (`service-config.ts`). The proposed change,
in the validator (not git-verified — see the status line):

```ts
// in validateHedgingPolicy, replacing the :226 conditional validation:
if (!('nonFatalStatusCodes' in obj && Array.isArray(obj.nonFatalStatusCodes))) {
  throw new Error('Hedging policy nonFatalStatusCodes must be an array');
}
// then validate each element as a status code string, as validateRetryPolicy
// does for retryableStatusCodes; keep the :253 copy for validated arrays only.
```

The fix is source-verified only here; CI must build and run the
regression tests.

### Tests

- One new test per wrong type in the grpc-js service-config /
  retrying-call tests: hedging policy with `nonFatalStatusCodes` as a
  string, a number, and an object must throw at config validation
  (previously: accepted, then crashed the process on the first hedged
  failure). Positive controls: a valid array and an absent field must
  still validate and hedge normally.

### Relationship to earlier reports (dup screen)

Fresh GitHub API dup screen run by the coordinator 2026-12-05
(search API, `repo:grpc/grpc-node`, query `nonFatalStatusCodes`):
**total 0 — CLEAN.** Own open PRs checked: none of the 22 open PRs by
Subhan1794 touches grpc-js (all are grpc/grpc) — CLEAN. Related
in-repo finding, NOT a duplicate: L720-CRASH-1 (row 888, Medium —
service-config timeout crashes the client process; same crash class,
different field/site; filing route also a parent decision).

## Filing notes

- Repo is **grpc/grpc-node**; suggested branch name:
  `fix/l746-sc-hedge-nonfatal-status-codes`.
- **Diff BLOCKED — do not file until the diff is built and verified**
  (see the status line). The implementation worker (or parent) must:
  generate the diff from a real file edit in a worktree at HEAD
  `d66661e2`; `git apply --check` clean; reverse-apply OK; changed
  files byte-identical between the hunt HEAD and the fork master.
  Files touched: `packages/grpc-js/src/service-config.ts` (+ validation)
  and the regression tests.
- Honest limits to keep in the PR (already in the body):
  source-verified only here; CI must build and run the regression
  tests.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not).
- No claim a remote attacker can trigger this without control of the
  service config (state the caveat as written in Impact).
- No claim this fixes the retry branch (it does not — the retry branch
  is already strictly validated).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.

## Pack-only notes (not for the PR body)

- **Diff blocker (parent action owed):** a system execution-risk
  notice in this session prohibits git/build/test/import/extract
  operations on repo checkouts. The coordinator did not perform the
  git work and did not ask a worker to do it silently. The parent
  must authorize the git work or reroute it, then verify the diff
  firsthand before filing.
- **Residuals carried (parent-owned):** R-L746-1 (Ruby
  deadline-boundary map, no ruby runtime), R-L746-2 (PHP C6/C7 live
  legs need a PHP runtime); the L746 note's §9 row proposal is the
  source for the severity argument above.
- **Files:** this pack only. No diff file exists yet (blocked, see
  above). Lane evidence: `lanes/L746/` (`probe_l746_new.js`,
  `probe_l746_nodeserver.js`, `l746_model.py`, logs).
