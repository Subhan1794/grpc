# PR PACK — L959-C2: `AioServer._request_registered_call()` with a REGISTERED method after `shutdown()` → SIGSEGV (HIGH) — FOLD INTO L947-C2

**Status: LIVE-VERIFIED (wheel-only). FOLD INTO L947-C2 — NOT a standalone PR.**

**Overlap (read first): the fix for this finding already exists in the L947-C2 diff.** `diffs/l947-c2.diff` (SHA256 `ec8f0402019e3ef791e08c09581ac636e43c62dc472d3c3c90fe2da418efaa92`, 2 files, +24/−0) adds the stopped-server guard to `_request_registered_call()` at fixed-file lines 1005-1006, as well as to `_request_call()` at 1032-1033. That guard covers L959-C2's trigger exactly: a registered method after shutdown hits `status == STOPPED` and raises before the NULL Core-server deref. L959-C2 therefore adds a second live-verified trigger and a second regression test to the L947-C2 PR — not a second fix. Do NOT file it as a separate PR, and do NOT file the superseded standalone diff `diffs/l959-c2.diff` alongside the L947-C2 PR (it carries the identical guard hunk and would conflict). The parent's filing action is: file L947-C2 with its existing diff, plus the A08 evidence below and the test-only diff `diffs/l959-c2-test-only.diff` applied on top.

- Candidate: L959-C2 (lane L959, note `lanes/L959/L959-rce-python-cext-3-NOTE.md`, note SHA256 `abba9974cf9eb22b5448007006ea5cd2f6cde1c6439f5740e8f25aac8187618d`, High; coordinator row 1106). Second live-verified trigger of the same missing guard L947-C2 fixes (row 1091).
- Live verification: lane L959 leg A08, reproduced in two fresh subprocesses (r1 = r2), rc=-11 (SIGSEGV) ×2, on the released grpcio 1.86.0 wheel (`~/workspace/bounty-grpc/poc-venv`, `grpc.__version__ == 1.86.0`), loopback only. Pins via `lanes/L777/trace_pin`: si_addr `0x48`, rip_off `0x611e54`, insn `49 8b 55 48` (`mov rdx,[r13+0x48]`). Coordinator re-ran the leg firsthand from a copy: rc=139 ×2.
- Master HEAD: task HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Both files touched by the L947-C2 diff are byte-identical between that HEAD and fork master `47536d69` (see "Fix"), so the diffs apply cleanly to either base.
- Primary deliverable: `diffs/l959-c2-test-only.diff` — 1 file, +17/−0. SHA256 `8e6b7bce2464e25b911ea8ffacd54362e3290a489e8b27e37fcc9e789698b261`. Applies ONLY on top of the L947-C2 diff (verified: fails `git apply --check` on pristine fork master, passes on fork master + L947-C2). `git apply --check` clean; reverse-apply clean, test file returns to the L947-C2-applied SHA. Worktrees: `worktrees/l959-c2-fold` (base commit `d876e053f1` = fork master + L947-C2 diff, test added on top); `worktrees/l959-c2-verify` (fork master + L947-C2 diff applied, test-only diff verified forward and reverse there).
- Superseded alternative (kept, do NOT file): `diffs/l959-c2.diff` — SHA256 `53dd43e8ab07341e70d0ae3800d7dbb2ffe7a911db405817500ab6c2412911ec`, 2 files, +15/−0, worktree `worktrees/l959-c2`. It is the standalone guard + test built before the coordinator's fold decision. It is a fallback ONLY if the L947-C2 PR ever closes unmerged.

## Recommendation for the L947-C2 PR

File L947-C2 as planned (`[python] Fail AioServer request calls after shutdown instead of segfaulting`), and add the paragraph below to its PR body plus the test-only diff. The A08 leg matters to the PR because L947-C2's own evidence for the registered path was indirect (the A5 discriminator showed only that the *unregistered* path is masked by `KeyError`); A08 proves the registered path crashes on its own, with its own fault address (`0x611e54`, si_addr `0x48`, distinct from L947-C2's `0x611d4c` / `0x50`). The registered-call guard in the PR is therefore load-bearing for a second live crash, not speculative.

### Proposed addition to the L947-C2 PR body (paste-ready)

> A second, independently verified trigger exercises the registered-method path directly (lane L959, leg A08): register `/t/M`, start the server, shut it down, then call `_request_registered_call(b"/t/M")` — the process dies with SIGSEGV (`mov rdx,[r13+0x48]`, fault address `0x48`, offset `0x611e54`) because `shutdown()` has already destroyed the Core server and NULLed `c_server`. The same call before shutdown raises `TimeoutError` and exits cleanly, and an *unregistered* method after shutdown still raises the pre-existing `KeyError`, so the guard is placed after the method lookup on purpose. Regression test `test_request_registered_call_after_shutdown_direct` reproduces this leg shape (direct `cygrpc.AioServer`, method `/t/M`).

## Issue

Requesting a registered call on a stopped asyncio server crashes the whole process with SIGSEGV instead of failing the call:

```python
import asyncio
import grpc
from grpc._cython import cygrpc

async def main():
    loop = asyncio.get_running_loop()
    srv = cygrpc.AioServer(loop, None, [], (), (), None)
    srv.add_registered_method_handlers(
        {"/t/M": grpc.unary_unary_rpc_method_handler(lambda r, c: b"ok")})
    srv.add_insecure_port(b"127.0.0.1:0")
    await srv.start()
    await srv.shutdown(None)
    await srv._request_registered_call(b"/t/M")  # SIGSEGV (was: segfault, now: _ServerStoppedError)
```

Any code that races a late registered request against server shutdown — or that simply calls the internal registered-request path after stopping the server — kills the process, not just the call.

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`:

- `AioServer.shutdown()` (lines ~1206-1244) calls `grpc_server_destroy(self._server.c_server)`, sets `self._server.c_server = NULL`, `self._server.is_shutdown = True`, and `self._status = AIO_SERVER_STATUS_STOPPED`.
- `AioServer._request_registered_call()` (lines ~996-1021) called `grpc_server_request_registered_call(self._server.c_server, ...)` with no status or NULL check — NULL + 0x48 deref (`mov rdx,[r13+0x48]`, si_addr `0x48`, rip_off `0x611e54`).
- The file already has the guard idiom and the exception for exactly this: `_SERVER_STOPPED_DETAILS = 'Server already stopped.'` (line 23), `class _ServerStoppedError(BaseError)` (line 41), used at lines 85-86 before Core calls in `RPCState` helpers. The two request-call entry points were the only Core-call paths that lacked it — and the L947-C2 diff adds the guard to both.

## Impact

HIGH. A stopped aio server's registered request-call path is a deterministic, attacker-reachable (any Python code in the process that can reach the server object after shutdown) NULL-deref SIGSEGV: the whole process dies, not just the call. Trigger is trivial (register → start → shutdown → request a registered call); no malformed input, no race window, and no client needed — the crash fires on a local loopback server. The serving loop re-arms a registered `_request_registered_call()` future for every registered method, so the registered path is a normally-reached one, not an obscure corner.

## Reproduction (exact commands + observed rc/pins)

Lane L959 leg A08 (`lanes/L959/poc_l959.py`, function `a08()`; runner `lanes/L959/run_l959.py` spawns one fresh subprocess per test, 2 rounds). Exact leg:

```python
import asyncio
import grpc
from grpc._cython import cygrpc

async def main():
    loop = asyncio.get_running_loop()
    srv = cygrpc.AioServer(loop, None, [], (), (), None)
    srv.add_registered_method_handlers(
        {"/t/M": grpc.unary_unary_rpc_method_handler(lambda r, c: b"ok")})
    srv.add_insecure_port(b"127.0.0.1:0")
    await srv.start()
    await srv.shutdown(None)
    rpc = await srv._request_registered_call(b"/t/M")  # <-- crashes here

asyncio.run(main())
```

Run (from `~/workspace/bounty-grpc/lanes/L959`, grpcio 1.86.0 wheel venv):

```
~/workspace/bounty-grpc/poc-venv/bin/python poc_l959.py A08
```

Observed: rc=-11 (SIGSEGV) ×2 (r1 = r2; `lanes/L959/logs/run_all_1.txt`: `A08 r1=-11 r2=-11`; per-leg logs `lanes/L959/logs/a08_r1.log`, `a08_r2.log`). Pin (`lanes/L959/pins/A08.txt`, `lanes/L777/trace_pin`): si_addr `0x48`, rip_off `0x611e54`, insn `49 8b 55 48` (`mov rdx,[r13+0x48]`). Coordinator re-ran the leg firsthand from a copy: rc=139 ×2.

Discriminators:

- A09 (same call BEFORE shutdown, 2 s `wait_for`) → `TimeoutError`, clean shutdown, rc=0 ×2. The crash needs the post-shutdown state, not the call itself.
- L947 A5 (UNREGISTERED method after shutdown) → `KeyError` masks the deref: the `registered_methods[method]` dict lookup raises first. The registered-method path has no such mask, which is why A08 crashes.
- L947-C2's leg A2 (generic `_request_call()` after shutdown) → rc=-11 ×2, si_addr `0x50`, rip_off `0x611d4c`. Same core-deref family, different wrapper function, distinct fault address — the two legs are independent proof of the two guarded entry points.

## Fix (already in the L947-C2 diff — no new fix here)

Base: fork master `47536d69`. Both files touched by the L947-C2 diff are byte-identical between hunt HEAD `507a9537` and fork master `47536d69`:

- `src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi` — pristine SHA256 `b8218d167fb8c1b0965b4f641fb79a8e265caa0944d9319d8a3dce6dd095deab`; L947-C2-fixed SHA256 `40a26f3ba176e563da862d5e6480a21b6b60a1ff948d32535bad1432f7a99354`.
- `src/python/grpcio_tests/tests_aio/unit/server_test.py` — pristine SHA256 `2d3c09970e9c1912fb56e7475d4bda762dde38932bc28047c2a6a2eb1b51bd06`; L947-C2-fixed SHA256 `6ba139ff247a27fcda70f6dd6d7695042163f1cfeaa88b9bc0aff00b6aec78b2`.

Change (from `diffs/l947-c2.diff`, SHA256 `ec8f0402019e3ef791e08c09581ac636e43c62dc472d3c3c90fe2da418efaa92`; verified firsthand by the coordinator and re-verified by this worker: `git apply --check` clean against pristine fork master, post-fix SHAs match the L947-C2 pack's claims exactly):

```python
        if self._status == AIO_SERVER_STATUS_STOPPED or self._server.c_server == NULL:
            raise _ServerStoppedError(_SERVER_STOPPED_DETAILS)
```

- `aio/server.pyx.pxi:1005-1006` (fixed-file lines) — in `_request_registered_call()`, after the `registered_methods[method]` lookup, before `grpc_server_request_registered_call()`. This is the hunk that fixes L959-C2: for A08, the method is registered so the lookup succeeds, then `status == STOPPED` raises before the Core call.
- `aio/server.pyx.pxi:1032-1033` — in `_request_call()`, before `grpc_server_request_call()` (fixes L947-C2).

Why the guard covers A08 with no behavior change while running: the serving loop only re-arms request calls while status is `RUNNING` (verified firsthand in the fixed file: `_server_main_loop` breaks out of its loop when `self._status != AIO_SERVER_STATUS_RUNNING`), and a `_ServerStoppedError` escaping a re-armed task during shutdown propagates to `_serving_task_crash_handler`, which ignores it while `STOPPING` (verified firsthand: `if self._status != AIO_SERVER_STATUS_STOPPING:` gates the crash handling). No change during `STOPPING` (the Core pointer is still valid then; the existing `InternalError` path handles it).

Limit (honest): the guard is checked at method entry; a shutdown completing between the check and the Core call is the same pre-existing race class the rest of this file has (e.g. `_start_shutting_down` also dereferences `c_server` unchecked). Closing that race would need locking around every Core call and is out of scope for this fix.

## Tests

The L947-C2 diff already adds `test_request_registered_call_after_shutdown` (public-API test server, method `/test/SimpleUnaryUnaryRegistered`). This pack adds one more test, in the test-only diff, that reproduces the A08 leg shape exactly instead of duplicating that test:

- `test_request_registered_call_after_shutdown_direct` — in `src/python/grpcio_tests/tests_aio/unit/server_test.py` (`TestServer`, after `test_request_registered_call_after_shutdown`), +17 lines, 1 file. Builds a `cygrpc.AioServer` directly, registers `/t/M`, starts it, shuts it down, then `await srv._request_registered_call(b"/t/M")` must raise `cygrpc._ServerStoppedError`. Uses only names already imported in the test file after the L947-C2 diff (`asyncio`, `grpc`, `cygrpc`).

Verification performed by this worker (no C extension build, per task scope):

- `python3 -m py_compile` on the modified test file: PASS.
- Test-only diff verification (worktree `worktrees/l959-c2-verify`, detached fork master `47536d69`):
  - `git apply --check` of `diffs/l959-c2-test-only.diff` against pristine fork master: FAILS as expected (its hunk context is the L947-C2 test it follows — it genuinely requires the L947-C2 base).
  - `git apply --check` of `diffs/l947-c2.diff`: CLEAN; applied, test file SHA `6ba139ff…` (matches the L947-C2 pack's fixed SHA).
  - `git apply --check` of `diffs/l959-c2-test-only.diff` on top: CLEAN; applied, test file SHA `ec542cf57136449cb679819cab44b1d24b82422c14a01537267934dcfa98977e` — byte-identical to the fixed file in `worktrees/l959-c2-fold`; `server.pyx.pxi` SHA `40a26f3b…` (L947-C2 fixed SHA).
  - `git apply -R --check` of the test-only diff: CLEAN; reverse-apply restores test file SHA `6ba139ff…` (L947-C2-applied state); verify worktree then holds exactly the L947-C2 changes.
- No live run of the new test (needs a built extension from the fix; only the unpatched 1.86.0 wheel is available). The test's calls are copied verbatim from the lane leg A08, which ran live on the wheel (crashing at the request call, proving registration, start, and shutdown all succeed in that shape).

## Relationship to earlier reports

Same core-deref family as L947-C2 (row 1091), distinct trigger, NO second fix:

- L947-C2 (row 1091) — generic `_request_call()` after shutdown, leg A2, rip `0x611d4c`, si_addr `0x50`. Its pack/diff guards BOTH request-call entry points, including the one L959-C2 crashes in. L959-C2 folds into it.
- L959-C2 (row 1106) — registered `_request_registered_call()` after shutdown, leg A08, rip `0x611e54`, si_addr `0x48`. Same missing-guard defect, separate wrapper function, separate fault address — independent proof that the registered-path guard is load-bearing.
- No other finding shares this fix site. L947-C1 (sync `Server.register_completion_queue()` after `destroy()`, `server.pyx.pxi`), L947-C3 (`_ServicerContext.peer()` on NULL call), L947-C4 (`peer_identities()`/`auth_context()`), L947-C5 (observability), L947-C6/C9 (metadata), L947-C7 (channel CQ), L947-C8 (records) are all different files/sinks. L959-C1 is covered by open PRs #44112/#44127 (coordinator batch 405 — do NOT file separately); L959-C3/C4 share the L928-C9 fix site, not this one.

## Dup screen

Fresh screen run by the coordinator 2026-12-05 ~22:3x PKT (batch 405, `coordrun/dup_l959_fresh.py`, log `coordrun/dup_l959_fresh.log`, 8 MCP `search_issues` queries), recorded here verbatim — NOT re-run by this worker. Verdict: CLEAN.

- C2 queries: `_request_registered_call shutdown segfault` total 10; `AioServer shutdown request_registered_call crash` total 27. Closest hit #31123 (closed, "Crash on client when server shut down" — a client-side crash on server shutdown, different defect); the rest are aio hangs (#28999, #28989, #28213), PHP/Ruby segfaults, and generic segfault reports — none is this defect (post-shutdown NULL `c_server` deref in `_request_registered_call`).
- PR-scoped queries: `is:pr _store_c_metadata materialize` total 0 (no upstream fix PR for the sibling metadata site); `is:pr _GrpcArgWrapper` total 9 — our own open PRs #44127, #44112, #44119, #44117, #44118, #44115, #44120, #44110 + closed #16197. No competing upstream fix PR.
- Own-PR check: #44112/#44127 cover L959-C1 (different defect); no own open PR covers C2/C3/C4. The L947-C2 PR is not yet filed (its pack/diff exist, unfiled) — the fold target is that pending PR, not an open one.
- Parent must still run a FRESH GitHub API dup screen immediately before filing, per the PR-direct rule.

## Master-build re-test status

OWED — explicitly NOT done. All proof so far is wheel-only: every crash leg (A08 rc=-11 ×2, pins above; coordinator re-run rc=139 ×2) ran against the released grpcio 1.86.0 wheel, not a master build (wheel caveat R-L686-2, carried in the lane note §0/§5 R-L959-1). This pack does NOT claim master-build proof. Before filing, the parent/coordinator must re-run leg A08 against a master-built grpcio and confirm the crash reproduces there (and, ideally, that the L947-C2 guard resolves it in that build).

## Superseded alternative (do NOT file)

`diffs/l959-c2.diff` (SHA256 `53dd43e8ab07341e70d0ae3800d7dbb2ffe7a911db405817500ab6c2412911ec`, 2 files, +15/−0, worktree `worktrees/l959-c2`) was the standalone guard + test built before the coordinator's fold decision. It is SUPERSEDED: its guard hunk is identical to the one already in `diffs/l947-c2.diff`, so filing both PRs would produce two PRs with the same hunk and a merge conflict. Keep it only as a fallback if the L947-C2 PR ever closes unmerged — in that case it becomes the standalone L959-C2 filing, with this pack's "Fold" framing dropped and the master re-test still owed.
