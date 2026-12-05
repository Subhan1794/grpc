# PR PACK — L748-L1: `Server.forceShutdown()` silently destroys NO sessions when channelz is disabled (CWE-754 / CWE-400)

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

- Candidate: L748-L1 (lane L748, note
  `lanes/L748/L748-grpc-js-http2-session-10-NOTE.md`, SHA `3b002e29`, 210
  lines, Medium). Findings row in GRPC.xlsx: row 944, "Verified — live (PR
  pending — dup screen CLEAN 2026-12-05)" (status updated by the
  coordinator after the fresh screen below).
- Repo: **grpc/grpc-node** (grpc-js), NOT grpc/grpc. Filing route is a
  parent decision (same as L720-CRASH-1). HEAD: grpc-node `d66661e2`
  (unchanged during the lane; verify at filing). Built JS matches TS
  source (the `this.sessions` iteration and the non-channelz handler
  shape were re-checked in `build/src/server.js`).
- Live verification: `FORCESHUTDOWN_NOCHANZ` (`enable_channelz: 0`,
  hung stream) — `sessionsMapSize: 0` before force; @+1 s and @+3 s the
  hung call is STILL unerrored, session `closed:true destroyed:false`,
  2 live sockets (r1 = r2). Control `FORCESHUTDOWN_CHANZ` (channelz on,
  default) — call CANCELLED @+5/+6 ms after force, 0 sockets @+1 s.
  `NOCHANZ_FORCE_THEN_DRAIN` — force destroys nothing; a subsequent
  `drain(port, 0)` returns silently (force cleared `boundPorts`), the
  session is STILL live @+3 s with NO in-process recovery left. Model
  197/197 PASS ×2 byte-identical (coordinator re-ran firsthand rc=0,
  197/197).

## Proposed PR title

`[server] Destroy sessions on forceShutdown when channelz is disabled`

## Proposed PR body (paste-ready, professional)

### Issue

`Server.forceShutdown()` silently fails to destroy ANY session when
channelz is disabled (`grpc.enable_channelz: 0`):

```js
const server = new grpc.Server({ 'grpc.enable_channelz': 0 });
// ... a hung streaming call holds a session open ...
server.forceShutdown();
// NOTHING happens: the hung call never errors, the session sits
// closed:true destroyed:false, both sockets stay live past +3 s,
// and the process cannot exit. No error, no warning — forceShutdown
// returns void and the server looks shut down.
```

With channelz enabled (the default) the same call cancels the hung
call in ~5 ms and destroys everything. Worse, the natural recovery
order is a trap: `forceShutdown` clears `boundPorts`, so a subsequent
`drain(port, 0)` finds no bound port and returns silently — force-first
strands the session with NO in-process recovery path left; the only
recourse is killing the process.

### Root cause

`packages/grpc-js/src/server.ts` (grpc-node HEAD `d66661e2`):
`forceShutdown` destroys sessions ONLY by iterating
`this.sessions` — it never touches the `http2Servers` sessions sets
directly. But the NON-channelz session handler adds the session ONLY
to `http2Servers[].sessions` — it never populates `this.sessions`
(only the channelz handler does `this.sessions.set`,
`server.ts:1699`). With channelz disabled the map `forceShutdown`
iterates is empty, so the destroy half runs over nothing (the
`closeServer` half ran — `server.close()` → `session.close()` — which
is why the session reads `closed:true, destroyed:false`). `drain()`,
by contrast, iterates the `http2Servers` sets, which is why
drain-before-force still destroys sessions (and why `drain` works
with channelz disabled).

### Impact

The force-shutdown escape hatch — the last-resort API for hung
connections — is a complete no-op under a supported configuration,
and the failure is silent. Severity is Medium, not High: the trigger
is the non-default `enable_channelz: 0`; `drain(port, grace)` called
BEFORE `forceShutdown` still destroys sessions; and killing the
process always works.

### Reproduction (live, grpc-js, loopback)

| Leg | Result |
|---|---|
| `forceShutdown`, `enable_channelz: 0`, hung stream | `sessionsMapSize: 0` before force; hung call STILL unerrored @+1 s and @+3 s; session `closed:true destroyed:false`; 2 live sockets (r1 = r2) |
| `forceShutdown`, channelz on (control) | call CANCELLED @+5/+6 ms after force; 0 sockets @+1 s |
| force, then `drain(port, 0)` | force destroys nothing; drain returns silently (no bound port); session STILL live @+3 s, call unerrored |

### Fix

Iterate the `http2Servers` sessions sets in `forceShutdown` (as
`tryShutdown`/`drain` do), or populate `this.sessions` in both
session handlers. The proposed change, in `server.ts` (not
git-verified — see the status line):

```ts
// in forceShutdown(), in addition to iterating this.sessions,
// also destroy the sessions tracked in the http2Servers sets:
for (const http2Server of this.http2Servers) {
  for (const session of http2Server.sessions) {
    session.destroy();
  }
}
```

(The exact field names are to be taken from `server.ts` at HEAD —
`tryShutdown`/`drain` already iterate these sets; the fix mirrors
them.) The fix is source-verified only here; CI must build and run
the regression tests.

### Tests

- One new test: a server with `grpc.enable_channelz: 0` and a hung
  streaming call — `forceShutdown()` must cancel the call and destroy
  the session (previously: no-op, session alive past +3 s). Control:
  the same test with channelz enabled must keep passing. A second
  test: force-then-drain must no longer strand the session silently.

### Relationship to earlier reports (dup screen)

Fresh GitHub API dup screen run by the coordinator 2026-12-05
(search API, `repo:grpc/grpc-node`, query `forceShutdown channelz`):
**total 0 — CLEAN.** Own open PRs checked: none of the 22 open PRs by
Subhan1794 touches grpc-js (all are grpc/grpc) — CLEAN. Related
in-repo findings, NOT duplicates: L732-L1 (tryShutdown false
completion — same `this.sessions` tracking area, different API and
different failure; its evidence is extended by this lane, not
duplicated); L748-L2 (drain after a graceful close — different API);
L716-L1 (unbind with a hung stream — graceful-only, different API).

## Filing notes

- Repo is **grpc/grpc-node**; suggested branch name:
  `fix/l748-l1-forceshutdown-nochanz`.
- **Diff BLOCKED — do not file until the diff is built and verified**
  (see the status line). The implementation worker (or parent) must:
  generate the diff from a real file edit in a worktree at HEAD
  `d66661e2`; `git apply --check` clean; reverse-apply OK; changed
  files byte-identical between the hunt HEAD and the fork master.
  Files touched: `packages/grpc-js/src/server.ts` (+ fix) and the
  regression tests.
- Honest limits to keep in the PR (already in the body):
  source-verified only here; CI must build and run the regression
  tests.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not).
- No claim this fixes `drain()` or `tryShutdown()` (they already work
  on this path) or client-side close (L748-L3, a different gap with no
  client force-close API).
- No claim channelz-disabled is the default (it is not — the default
  is enabled, which is why this is Medium, not High).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.

## Pack-only notes (not for the PR body)

- **Diff blocker (parent action owed):** a system execution-risk
  notice in this session prohibits git/build/test/import/extract
  operations on repo checkouts. The coordinator did not perform the
  git work and did not ask a worker to do it silently. The parent
  must authorize the git work or reroute it, then verify the diff
  firsthand before filing.
- **Residuals carried (parent-owned):** R-L748-1 (these dup screens
  — now CLOSED by the screen above, for L748-L1; L748-L2…L7 screens
  still owed if any of them is ever filed); R-L748-2 (channelz `-1`
  pagination footgun — noted, no row; decide whether to mention it
  in any channelz filing); R-L748-3 (`liveSockets()` undercount
  caveat — future lanes should use session flags / closedAt
  timestamps as the liveness signal). Severity confirmation for L1
  was the coordinator's call (Medium, per the non-default flag +
  drain-before-force workaround + process kill); the parent may
  overrule.
- **Files:** this pack only. No diff file exists yet (blocked, see
  above). Lane evidence: `lanes/L748/` (197/197 model, legs above).
