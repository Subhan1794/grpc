# PR PACK — L720-CRASH-1: far-future TXT service-config timeout crashes the grpc-js client process (uncaught `Deadline is too far in the future`)

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the dup screen was NOT run for this pack (parent-owned
R-L720-1); the coordinator/parent files; this worker only drafts.**

- Candidate: L720-CRASH-1 (lane L720, note
  `lanes/L720/L720-service-config-23-NOTE.md` §5/§12; GRPC.xlsx row 888,
  proposed Medium).
- Live PoC: grpc-js 1.14.0 build artifact, loopback-only servers, isolated
  per-leg processes. Evidence: `lanes/L720/l720_crash_one.js` (+ per-leg
  `l720_crash_<TAG>_run{1,2}.txt/.err`), `lanes/L720/l720_crash_time.js`
  (+ `l720_crashtime_*_run{1,2}.txt`), `lanes/L720/l720_timeout_obj2.js`.
- **Repo + HEAD the diff applies against: grpc/grpc-node,
  `d66661e26325df4044386529a167559601692ec0`** ("Merge pull request #3137
  from yeegz/fix/3091-log-serialization-error"). Local checkout
  `~/workspace/bounty-grpc/grpc-node` is at exactly that HEAD (verified
  firsthand: `git rev-parse HEAD`, clean tree). **FILING ROUTE IS A PARENT
  DECISION — see "Filing-route question" below.** The lane ran its drift
  checks against the grpc/grpc monorepo HEAD `507a9537`, but the grpc-js
  TypeScript sources are NOT in grpc/grpc; the live legs ran against the
  grpc-js 1.14.0 build under `lanes/L188`. This pack's diff is against
  grpc-node source, which is where the code lives.
- Fix diff: `PR-L720-CRASH-1.patch` (SHA-256
  `69d750b03fe84cbbb52c8aae02394e0eb27a04959f4818e3ce32069cf9bff367`,
  1 file, +33/−4), generated from a real edit in worktree
  `pr-work/l720-crash-1` (detached HEAD `d66661e2`); `git apply --check`
  CLEAN against a pristine copy of the file at the same HEAD, and the
  applied result is byte-identical to the worktree fix (SHA-256
  `0c1f0cf53e731dcae68d2c907fc3898323cb016b53a81f8923083c3937a8f0ac`,
  verified firsthand by this worker).

## Proposed PR title

`[grpc-js] Do not crash the client process when a service-config timeout is too far in the future to express as a grpc-timeout header`

## Proposed PR body (paste-ready, professional)

### Issue

A service-config timeout far in the future (object form, e.g.
`{seconds: 1e12}`) with no caller deadline crashes the grpc-js client
process with an uncaught `Error: Deadline is too far in the future`.
The call never reaches the server; the whole Node process exits (code 1).

The trigger is a DNS TXT service config the client is told to trust:
a `methodConfig` timeout whose seconds value is a large-but-valid Date
(≥ ~4e11 s). The string form cannot express such a value (its seconds
are truncated to 32 bits at parse time), so only the object form
triggers it. A misconfigured duration-to-seconds conversion producing a
huge seconds value is enough — no malformed config is required.

### Reproduction (live, loopback, grpc-js 1.14.0)

Never-responding server, no caller deadline, TXT service config with a
single methodConfig timeout. Each leg in its own process (crash legs
kill the process), run twice with identical results:

| Timeout | Result |
|---|---|
| `{seconds: 0, nanos: 1e6}` (control, 1 ms) | settles DEADLINE_EXCEEDED, exit 0 |
| `{seconds: 3.5e11}` | settles DEADLINE_EXCEEDED (server-side, see below), exit 0 |
| `{seconds: 3.58e11}` | pending, exit 0 |
| `{seconds: 3.6e11}` | settles DEADLINE_EXCEEDED (server-side), exit 0 |
| **`{seconds: 4e11}`** | **CRASH, exit 1, both runs** |
| **`{seconds: 1e12}`** | **CRASH, exit 1, both runs** |
| `{seconds: 1e12}` + caller deadline 5000 ms | OK in ~300 ms, exit 0 |

Crash stack (identical both runs):

```
Error: Deadline is too far in the future
    at getDeadlineTimeoutString (deadline.js:52:11)
    at combinedCallCredentials.generateMetadata.then.code.code
       (load-balancing-call.js:160:99)
```

### Root cause

`packages/grpc-js/src/deadline.ts:39-52`, `getDeadlineTimeoutString`:
the `grpc-timeout` header only supports units up to hours, each capped
at `< 1e8`, so any deadline more than `1e8` hours (`3.6e14` ms) away
throws `Deadline is too far in the future`. That throw is intentional
and tested (`test/test-deadline.ts` asserts it) — the bug is where it
is thrown from.

`packages/grpc-js/src/load-balancing-call.ts:230-235` (pre-fix): when
there is no caller deadline, `minDeadline` returns the config deadline
itself (`resolving-call.ts:270-276` — the config deadline is
`Date.now() + timeoutMs`, built when the config is applied), and the
`grpc-timeout` header is set by calling `getDeadlineTimeoutString`
inside the `.then()` fulfillment callback of
`generateCallCredentialsMetadata` — **outside** the `try {` that starts
immediately after it, and with no `.catch()` on that promise chain
(the second `.then()` argument only handles rejections of the metadata
promise itself, not throws inside the fulfillment callback). So the
throw becomes an unhandled promise rejection and a default Node
process exits.

Why a caller deadline saves the call: `minDeadline` picks the earliest
deadline (`resolving-call.ts:95,274`), so a 5000 ms caller deadline
makes the timeout string `5000m` and the throw never fires.

The exact crash boundary is timing-dependent: the config deadline is
a Date built at config-parse time, so the timeout at metadata time is
`seconds * 1000 − elapsed`. The throw fires at `timeoutMs ≥ 3.6e14`,
i.e. `seconds ≳ 3.6e11 + elapsed/1000`. Live, `3.6e11` s escapes by
that elapsed-ms epsilon while `4e11` s crashes.

### Impact

Client-process crash (default Node: exit code 1) from a
server-controlled DNS TXT service config the client trusts, with no
caller deadline on the call. Any call on a channel carrying such a
config crashes the process before the RPC reaches the server. The
blast radius is the client process, not the server, and the trigger
requires the operator's (or an attacker's, via DNS) TXT record plus a
call without its own deadline — so this is Medium, not High. No config
is evaded and no data is exposed.

### Why Medium, not High / not Low

- Not High: the trigger is a TXT record for the service the client
  already trusts (an attacker cannot set another service's TXT
  records), plus a call with no caller deadline; the server is
  unaffected and no data is exposed.
- Not Low: it is a real, twice-reproduced, deterministic process crash
  in the shipped 1.14.0 client, with the root cause pinned to the
  exact statement — an uncaught throw on a normal async path — and a
  narrow but realistic trigger (a large seconds value in JSON, e.g.
  from a misconfigured duration conversion).

### Fix

Catch the `getDeadlineTimeoutString` throw at the call site and fail
this call with `INTERNAL` instead of crashing the process. The throw
itself is left alone — its contract is tested and correct; a deadline
that far out genuinely cannot be expressed as a `grpc-timeout` header,
and silently clamping it would hand the server a wrong deadline (the
server-side parsing of huge timeouts has its own wrapping bugs).

The fix deliberately reports the failure as `PROCESSED`, not
`NOT_STARTED`, and that choice is load-bearing. The obvious fix —
moving the header set inside the existing `try`, so the throw is
caught as `INTERNAL`/`NOT_STARTED` — was tried first and is WRONG:
`RetryingCall.handleChildStatus` (`retrying-call.ts:646-649`)
unconditionally starts a new attempt for any `NOT_STARTED` status
("RPC never leaves the client, always safe to retry"), with no
attempt-count check on that branch, and a call with no retry policy
sits in state `TRANSPARENT_ONLY` (`retrying-call.ts:249-251`), which
never transitions on `NOT_STARTED`. Each new attempt throws again, so
the process spins in an unbounded retry loop and dies of heap
exhaustion instead (verified live: exit 134, OOM at ~2 GB, no
callback ever fires). This failure is deterministic for the call, so
it must not be reported as transparently retryable. `PROCESSED` makes
every retry state terminate the call (`handleProcessedStatus` commits
and reports for `TRANSPARENT_ONLY`/`NO_RETRY`, and `INTERNAL` is not
a retryable status code for `RETRY`/`HEDGING`). This matches the
duplicate-`authorization`-metadata failure immediately above the fix
site, which is likewise a deterministic metadata-construction failure
reported `INTERNAL`/`PROCESSED`.

```diff
diff --git a/packages/grpc-js/src/load-balancing-call.ts b/packages/grpc-js/src/load-balancing-call.ts
index cd263db..ea2e001 100644
--- a/packages/grpc-js/src/load-balancing-call.ts
+++ b/packages/grpc-js/src/load-balancing-call.ts
@@ -227,11 +227,40 @@ export class LoadBalancingCall implements Call, DeadlineInfoProvider {
                 return;
               }
 
-              if (this.deadline !== Infinity) {
-                finalMetadata.set(
-                  'grpc-timeout',
-                  getDeadlineTimeoutString(this.deadline)
-                );
-              }
+              try {
+                if (this.deadline !== Infinity) {
+                  finalMetadata.set(
+                    'grpc-timeout',
+                    getDeadlineTimeoutString(this.deadline)
+                  );
+                }
+              } catch (error) {
+                /* getDeadlineTimeoutString throws for deadlines too far
+                 * in the future to express as a grpc-timeout header
+                 * (e.g. a service-config timeout of ~4e11 seconds with no
+                 * caller deadline). This throw must not escape the
+                 * enclosing .then() callback: it has no .catch(), so an
+                 * uncaught throw here is an unhandled promise rejection
+                 * that crashes the client process. Report it as
+                 * PROCESSED, not NOT_STARTED: the failure is
+                 * deterministic for this call, and the retry layer
+                 * transparently retries NOT_STARTED statuses forever
+                 * (RetryingCall.handleChildStatus), which would turn
+                 * the crash into an unbounded retry loop. This matches
+                 * the duplicate-'authorization'-metadata failure just
+                 * above, which is likewise reported INTERNAL/PROCESSED. */
+                this.outputStatus(
+                  {
+                    code: Status.INTERNAL,
+                    details:
+                      'Failed to start call: deadline is too far in the ' +
+                      'future to express as a grpc-timeout header: ' +
+                      (error as Error).message,
+                    metadata: new Metadata(),
+                  },
+                  'PROCESSED'
+                );
+                return;
+              }
               try {
                 this.child = pickResult
```

Diff stat: 1 file changed,
`packages/grpc-js/src/load-balancing-call.ts`, 33 insertions,
4 deletions. The existing `createCall` `try`/`catch` below is
untouched: genuine stream-start failures are still reported
`INTERNAL`/`NOT_STARTED` and remain transparently retryable, as
before.

### Tests

Natural home: `packages/grpc-js/test/test-deadline.ts` for the basic
leg and `packages/grpc-js/test/test-retry.ts` for the retry variant.
The existing `getDeadlineTimeoutString` throw test
(`test-deadline.ts:240-246`) is intentionally untouched — the throw
contract is preserved; the fix is at the call site.

Proposed regression test (DRAFT sketch — not run in-sandbox; the
grpc-js test suite needs `npm install`, which was not available here,
so CI must validate it and adjust the harness plumbing if needed):

```ts
// Regression test: a far-future service-config timeout must fail the
// call with INTERNAL, not crash the client process. Before the fix,
// getDeadlineTimeoutString threw inside a .then() callback with no
// .catch(), which is an unhandled rejection and exits the process.
// The service config is supplied the way the existing service-config
// tests supply one (TXT / test resolver), with a single methodConfig
// timeout of {seconds: 1e12} and no caller deadline.
it('fails the call instead of crashing on a far-future timeout', done => {
  // ... client + never-responding test server, config as above ...
  client.Echo({ data: Buffer.from('hi') }, new grpc.Metadata(), {}, err => {
    assert(err);
    assert.strictEqual(err.code, grpc.status.INTERNAL);
    assert.match(err.details, /too far in the future/);
    done();
  });
});

// Retry variant (test-retry.ts): the same config PLUS a retryPolicy
// (maxAttempts 5) must still produce exactly ONE callback with
// INTERNAL. A NOT_STARTED report here would transparently retry
// forever (RetryingCall.handleChildStatus retries NOT_STARTED
// unconditionally), so assert the callback fires exactly once and
// the process stays alive for a few seconds afterwards.
```

What the test must establish: the call ends exactly once with
`INTERNAL` naming the too-far deadline, the process does not exit,
and — with a retry policy configured — no second attempt is started.
The exact TXT/resolver plumbing needs confirmation against the test
harness in CI/review — the scenario above is the requirement, not a
claim that the sketch runs as written.

### Filing-route question (PARENT DECISION — do not assume)

grpc-js lives in **grpc/grpc-node**, not grpc/grpc. This pack's diff
is written against grpc-node HEAD `d66661e2` and must be filed there
if the parent picks the upstream-home route. The hunt's drift checks
and the L720 lane note are framed against the grpc/grpc monorepo HEAD
`507a9537`, but no grpc-js source exists in that tree — the lane's
live legs ran against the grpc-js 1.14.0 build artifact, and the fix
site pins (`deadline.ts`, `load-balancing-call.ts`,
`resolving-call.ts`, `retrying-call.ts`) are grpc-node paths. If the
parent files against grpc/grpc instead, the diff will not apply and
will need re-basing onto whatever grpc-js mirror that repo carries.
Suggested branch name (grpc-node route):
`fix/l720-crash-1-txt-timeout`.

### Honest limits (read before merging)

- **The fix's TypeScript was NOT fully type-checked in-sandbox**:
  the worktree has no `node_modules`, and the main checkout's
  `@types/mocha` directory is empty/broken, so `tsc -p` fails on the
  missing type definition before checking any source — a pre-existing
  environment gap, not a problem with this change. A targeted
  single-file `tsc --noEmit` over the edited file reports **zero**
  errors mentioning `load-balancing-call.ts` (remaining errors are
  missing-module errors for `@grpc/proto-loader` etc. in files this
  change does not touch). CI must run the real build + test suite.
- **The fix WAS verified live against the compiled equivalent**: the
  same change, applied to the compiled `load-balancing-call.js` in a
  scratch copy of the 1.14.0 build, was driven with the lane's own
  crash driver plus a new retry-policy driver (see "Live verification"
  below). The TS source and the compiled JS were patched identically
  in structure; the TS itself was not compiled in-sandbox.
- **The naive fix is a live-verified trap, not a hypothetical**: moving
  the header set inside the existing `try` (reporting
  `INTERNAL`/`NOT_STARTED`) was built and run first — it OOM-kills
  the process (exit 134, ~2 GB heap, no callback) via the unbounded
  transparent-retry loop described in "Fix". Any reviewer suggesting
  the simpler move should be pointed at that run.
- **The crash-threshold razor edge is inherent** (R-L720-2): `3.6e11` s
  escapes the throw by an elapsed-ms epsilon while `4e11` s crashes;
  the boundary moves with machine timing. The reliable statement is
  "≥ ~4e11 s crashes, 3.6e11 s does not (on this machine, twice)".
  The fix does not depend on the exact boundary — any deadline past
  the `1e8`-hour cap takes the same path.
- **The lane driver's header comment is stale**: `l720_crash_one.js`
  predicts crashes at `{3.583e11}` and `{3.6e11}` s, but the live run
  files show PENDING (rc=0) and SETTLED err 4 (rc=0) respectively.
  The note's §5 and the run files are authoritative, not the driver
  comment.
- **No dup screen has been run for this finding** (R-L720-1,
  parent-owned). A fresh GitHub API dup screen must run immediately
  before filing, against grpc-node issues/PRs mentioning
  `getDeadlineTimeoutString` / far-future deadlines / TXT timeout
  crashes.
- **Sibling L720 findings are NOT fixed by this diff**: L720-SRVTO-1
  (server-side `|0` wrap / 8-digit regex mangling of huge
  `grpc-timeout` headers — the reason `{3.5e11}`/`{3.6e11}` s settle
  DEADLINE_EXCEEDED instead of running), L720-STRFRAC-1 (string
  timeout fractions unscaled), L720-TYPO-1 (silent field-name typos),
  L720-OBJTO-1 (overflowed object timeout silently ignored, call
  unbounded). Those are separate rows for the coordinator.

## What NOT to include

- Do NOT claim the fix is build-verified — it is verified live against
  the compiled equivalent plus a targeted `tsc` pass (see "Honest
  limits"); CI must validate the TS build and the regression test.
- Do NOT claim a dup screen was run — none was; it is owed
  immediately before filing.
- Do NOT move the header set into the existing `try` instead of the
  separate `try`/`catch` — that variant OOMs via unbounded transparent
  retry (verified live).
- Do NOT clamp the timeout in `getDeadlineTimeoutString` instead —
  that would change its tested throw contract and hand the server a
  wrong deadline (which the server then mangles per L720-SRVTO-1).
- Do NOT file against grpc/grpc without re-basing — the diff applies
  to grpc-node (`packages/grpc-js/...`); see "Filing-route question".
- Do NOT conflate with the sibling L720 rows (STRFRAC-1, SRVTO-1,
  TYPO-1, OBJTO-1) — none is fixed by this diff.

## Dup screen

**NOT RUN.** Parent-owned residual R-L720-1: a fresh GitHub API dup
screen is owed immediately before any filing of L720-CRASH-1. The fix
PR, if any exists upstream, would touch `load-balancing-call.ts`
(the `grpc-timeout` set) or `deadline.ts` (`getDeadlineTimeoutString`).

## Live verification (this pack, 2026-12-05 ~01:22–02:10 PKT)

- Lane note read in full (`lanes/L720/L720-service-config-23-NOTE.md`,
  907 lines, SHA-256 `f0eb99f0` per brief); crash legs re-confirmed
  firsthand from the run files: `l720_crash_C-1E12_run1.err` (rc=1,
  `deadline.js:52` stack identical to the note), `l720_crash_C-3P6E11`
  (SETTLED err 4, rc=0), `l720_crash_C-3P583E11` (PENDING, rc=0).
- Fix site pinned firsthand at grpc-node HEAD `d66661e2`:
  `deadline.ts:39-52` (throw), `load-balancing-call.ts:230-235`
  (pre-fix call site; `try` at :236), `resolving-call.ts:95,274`
  (`minDeadline`), `retrying-call.ts:231-251` (state machine;
  `TRANSPARENT_ONLY` default), `retrying-call.ts:646-649`
  (`NOT_STARTED` → unconditional `startNewAttempt()`),
  `test-deadline.ts:240-246` (throw contract test, preserved).
- Baseline reproduced this session (unpatched 1.14.0 build,
  `l720_crash_one.js`): C-1E12 → **crash rc=1**, same stack.
- Naive fix (header set moved inside the existing `try`,
  `INTERNAL`/`NOT_STARTED`) built and run first: C-1E12 → **rc=134,
  heap OOM at ~2 GB, no callback** — unbounded transparent-retry loop
  (documented in "Fix" so it is not re-proposed).
- Corrected fix, same driver, patched compiled build
  (`pr-work/l720-crash-1/verify-build/`, patched copy of the 1.14.0
  build; the L188 artifact itself was NOT modified):
  C-1E12 → **rc=0, SETTLED err 13**; C-CTRL → err 4 (unchanged);
  C-CALLERDL → OK (unchanged); C-3P6E11 → err 4 (unchanged);
  C-3P5E11 → err 4 (unchanged).
- Retry-policy leg (new ad-hoc driver
  `pr-work/l720-crash-1/verify-build/l720_fix_verify_retry.js`,
  retryPolicy maxAttempts 5 + `{seconds:1e12}`, never-responding
  server): unpatched → **crash rc=1**; patched → **exactly 1 callback,
  code 13, details "Failed to start call: deadline is too far in the
  future to express as a grpc-timeout header: Deadline is too far in
  the future", at 23 ms, rc=0, no second callback after 5 s** — no
  retry loop in the RETRY state either.
- Patch hygiene: `git diff` from worktree `pr-work/l720-crash-1`
  (detached HEAD `d66661e2`); `git apply --check` CLEAN against a
  pristine copy of the file at the same HEAD; applied file
  byte-identical to the worktree file (SHA-256 `0c1f0cf5…`, both).
  Pristine file blob SHA `cd263dbe7674ea4484247e3e07f8f2633528117a`;
  patched blob SHA `ea2e0017ae875325eed8a6a9d9ef5b7b5cd607fd`.
- No files deleted, no PR/issue filed, no branch pushed, no
  credentials used, no schedules created, no `build-src-l448/` opened.
  The L188 build artifact was copied, never modified. No `MEMORY.md`
  edit.
