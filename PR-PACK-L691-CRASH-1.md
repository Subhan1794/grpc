# PR PACK — L691-CRASH-1: hedging `nonFatalStatusCodes` as a non-array crashes the client process (uncaught TypeError)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L691-CRASH-1 (lane L691, note `lanes/L691/L691-service-config-21-NOTE.md` §5, Findings row 841, Medium).
- Live verification: lane L691 `l691_crash.js` (SHA `dea6b87db8b4d4847b97d6edde4c70e7b06c82ff75031e390821c4b9f79a965d`, no-handler crash driver, died rc=1 on BOTH runs) + `l691_hedge.js` (SHA `62b667a9558dc2056cc910bc9a48286997c81249f37703a02708a0e4d09f5508`, 16 legs x2); model checker `l691_model.py` 232/232 PASS x2. Live results `l691_crash_run1.txt` / `l691_crash_run2.txt`, `l691_hedge_run1.txt` / `l691_hedge_run2.txt`.
- Build under test: grpc-js 1.14.0 build at `lanes/L188/node/node_modules/@grpc/grpc-js/build/src/` (the same build L482–L674 used). Fix-site lines below verified firsthand in that build artifact (2026-12-05). NOTE: grpc-js TypeScript sources are NOT in the grpc/grpc monorepo at HEAD 507a9537 — they live in the grpc/grpc-node repo, and the filing route for grpc-js is the Subhan1794/grpc-node fork (established by the parent 2026-12-05). Line numbers below are the compiled-JS lines in the 1.14.0 build; confirm against grpc-node master at filing time. (Direct raw fetch of grpc-js v1.14.0 / master returned 404 from this sandbox, so the build artifact is the pinned source.)

## Proposed PR title

`[grpc-js] Reject non-array nonFatalStatusCodes in hedging policy validation`

## Proposed PR body (paste-ready, professional)

### Issue

A service config whose hedging policy carries `nonFatalStatusCodes`
as a truthy non-array value (a string, a number, or an object) passes
validation — the resolver reports `ok` — and then, the first time a
hedged attempt fails, the client throws an uncaught `TypeError: list.some
is not a function` from `retrying-call.js`. In a default Node process
the exception is fatal: the process exits. With a global
`uncaughtException` handler the call instead hangs to its deadline
with a broken retry state.

### Root cause

`validateHedgingPolicy` (`service-config.js:132-156`) validates
`nonFatalStatusCodes` ONLY `if (... && Array.isArray(...))` — a
non-array value skips validation entirely — and then copies any truthy
value into the result:

```js
    if ('nonFatalStatusCodes' in obj && Array.isArray(obj.nonFatalStatusCodes)) {
        for (const value of obj.nonFatalStatusCodes) {
            // ... per-element checks, throws on bad values ...
        }
    }
    // ...
    if (obj.nonFatalStatusCodes) {
        result.nonFatalStatusCodes = obj.nonFatalStatusCodes;
    }
```

Contrast `validateRetryPolicy`: `retryableStatusCodes` MUST be an
array, else the config is rejected with an error. Every other mistyped
hedging field is likewise rejected (`["BOGUS"]` → error; both policies
present-but-empty → `cannot both be specified`).

Later, `RetryingCall.handleProcessedStatus`, HEDGING case
(`retrying-call.js:369`), calls
`isStatusCodeInList(hedgingPolicy.nonFatalStatusCodes ?? [], status.code)`,
and `isStatusCodeInList` (`:288-293`) does `list.some(...)`:

```js
    isStatusCodeInList(list, code) {
        return list.some(value => {
            return value === code ||
                value.toString().toLowerCase() === Status[code]?.toLowerCase();
        });
    }
```

Strings, numbers, plain objects and booleans have no `.some`, so a
`TypeError` is thrown synchronously out of `handleChildStatus` (`:477`)
← `onReceiveStatus` (`:560`) ← `LoadBalancingCall.outputStatus` ←
`subchannel-call.js:324`, in normal async callback flow with no
try/catch anywhere on the path — hence uncaught. The validator gap is
the whole bug.

### Impact

Client-process crash (default Node: exit code 1) or, in apps with a
global handler, a call hung to deadline with a broken retry state. The
trigger is a one-character class of typo (`"UNAVAILABLE"` instead of
`["UNAVAILABLE"]`) in TXT-carried service config plus one failing
hedged call. No config is evaded, no data exposed, no cross-tenant
effect; a remote attacker cannot set another service's TXT records —
hence Medium, not High. The crash is the step up from the silent-drop
Lows in the same family (which only waste resources or fail calls): it
kills the client process.

### Reproduction (live, loopback, grpc-js 1.14.0)

Service config (via DNS TXT / FakeDNS) with a hedging policy whose
`nonFatalStatusCodes` is `"UNAVAILABLE"` (string), `14` (number), or
`{"a": 1}` (object), `maxAttempts` set, server returning a failure
status on the first attempt:

- No-handler driver (`l691_crash.js`): **exited rc=1 on both runs**,
  printing `TypeError: list.some is not a function` at
  `retrying-call.js:289`. Control leg (valid array `["UNAVAILABLE"]`)
  survived with the expected error.
- Hedging driver (handler installed only so the remaining legs can
  run): each mistyped leg logged **2x UNCAUGHT** and the call **hung
  to its 8 s deadline** (err 4, `previous attempts: 1`) instead of
  returning the failure — the `RetryingCall` never reports the status.

### Fix

Reject a non-array `nonFatalStatusCodes` in `validateHedgingPolicy`,
mirroring `validateRetryPolicy`'s strict array check for
`retryableStatusCodes` — e.g. throw `Invalid method config hedging
policy: nonFatalStatusCodes must be an array` when the field is present
and not an array. (A defense-in-depth guard in `isStatusCodeInList`
would also work, but the validator is the single chokepoint and the
consistent fix.)

### Tests

- Unit test in the service-config validation suite: a hedging policy
  with `nonFatalStatusCodes` as a string, a number, and an object must
  each be rejected at config-parse time; the array form must keep
  passing; `null` (falsy → dropped to `[]`) must keep passing.
- End-to-end test: a hedged call against a failing server with a
  mistyped `nonFatalStatusCodes` must fail at config load, never throw
  an uncaught exception.
- The fix is source-verified only, NOT build-verified in this
  environment; CI must validate the fix and the tests.

### Relationship to earlier reports (dup screen)

No upstream issue or PR describes this crash. The neighbouring
`validateRetryPolicy` strictness is the model this fix copies, not a
duplicate: retryableStatusCodes already rejects non-arrays, which is
exactly why the hedging gap survived unnoticed.

## Filing notes

- Fresh GitHub API dup screen run 2026-12-05 (this pack, must be
  re-run immediately before filing):
  - `repo:grpc/grpc-node nonFatalStatusCodes` — total 1 (#687, closed,
    "Fail to get the meaning of the status code" — a usage question,
    unrelated). None matches.
  - `repo:grpc/grpc-node list.some is not a function` — total 0.
  - `author:Subhan1794 nonFatalStatusCodes` (own open PRs) — total 0.
  - **Verdict: CLEAN. No matching open upstream fix, no own-PR overlap.**
- File against the grpc-js sources in the grpc/grpc-node repo (fork
  Subhan1794/grpc-node, the parent's established grpc-js filing route),
  NOT grpc/grpc — grpc-js is not in the grpc/grpc tree.
- Suggested branch name: `fix/l691-crash-1-hedging-nonfatal-array`.
- Honest limits to keep in the PR (already in the body): the fix is
  source-verified only here; CI must build and run the tests. A boolean
  `true` value follows the identical code path statically (`.some`
  missing on a boolean) but was NOT live-probed this lane; `null` is
  safe (falsy → dropped to `[]`). Live legs ran against the grpc-js
  1.14.0 build artifact, not a master build.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not).
- No claim about `retryableStatusCodes` — it is already strict; the
  bug is hedging-only.
- No mention of the sandbox, the build artifact path, or the hunt.
  Professional wording only.
