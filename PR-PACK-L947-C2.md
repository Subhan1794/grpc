# PR PACK — L947-C2: `AioServer._request_call()` after `shutdown()` → SIGSEGV (HIGH)

**Status: LIVE-VERIFIED (wheel-only), PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded below is the coordinator's fresh screen from 2026-12-05 ~22:2x PKT, recorded here, not re-run by this worker. Master-build re-test is OWED (see below) — do not claim master proof.**

- Candidate: L947-C2 (lane L947, note `lanes/L947/L947-rce-python-cext-2-NOTE.md`, note SHA256 `9b2fe2b9954d7ab876e34add79c5783332a5a5c2b0daac454ce8d78b8e120383`, High). Distinct fix site — no shared fix with any filed or packed finding (see "Relationship to earlier reports").
- Live verification: lane L947 leg A2, reproduced in two fresh subprocesses (r1 = r2), rc=-11 (SIGSEGV) ×2, on the released grpcio 1.86.0 wheel (`~/workspace/bounty-grpc/poc-venv`, `grpc.__version__ == 1.86.0`), loopback only. Pins via `lanes/L777/trace_pin`: si_addr `0x50`, rip_off `0x611d4c`, insn `48 8b 47 50` (`mov rax,[rdi+0x50]`).
- Master HEAD: task HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Both changed files are byte-identical between that HEAD and fork master `47536d69` (see "Fix"), so the diff applies cleanly to either base.
- Diff: `diffs/l947-c2.diff` — 2 files, +24/−0. SHA256 `ec8f0402019e3ef791e08c09581ac636e43c62dc472d3c3c90fe2da418efaa92`. `git apply --check` clean against a pristine fork-master checkout; reverse-apply clean, files return to pristine SHAs; applied files byte-identical to the fixed files (server.pyx.pxi `40a26f3b…`, server_test.py `6ba139ff…`). Worktree: `worktrees/l947-c2` (detached fork master `47536d69`, fix applied); verify worktree `worktrees/l947-c2-verify`.

## Proposed PR title

`[python] Fail AioServer request calls after shutdown instead of segfaulting`

## Proposed PR body (paste-ready, professional)

### Issue

Requesting a new call on a stopped asyncio server crashes the whole process with SIGSEGV instead of failing the call:

```python
import asyncio
from grpc._cython import cygrpc

async def main():
    loop = asyncio.get_running_loop()
    srv = cygrpc.AioServer(loop, None, [], (), (), None)
    srv.add_insecure_port(b"127.0.0.1:0")
    await srv.start()
    await srv.shutdown(None)
    await srv._request_call()  # SIGSEGV (was: segfault, now: _ServerStoppedError)
```

The same crash applies to `_request_registered_call()` for a registered method after shutdown. Any code that races a late request against server shutdown — or that simply calls the internal request path after stopping the server — kills the process, not just the call.

### Root cause

`AioServer._request_call()` (`src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`) passes `self._server.c_server` straight to `grpc_server_request_call()` with no check. `AioServer.shutdown()` destroys the Core server and NULLs the pointer (`grpc_server_destroy(self._server.c_server); self._server.c_server = NULL`, same file, and sets `_status` to `AIO_SERVER_STATUS_STOPPED`). The next request call therefore dereferences NULL + 0x50 (`mov rax,[rdi+0x50]`, si_addr `0x50`).

This is the same class of missing check the file already guards elsewhere: `RPCState` helpers raise `_ServerStoppedError(_SERVER_STOPPED_DETAILS)` when `server._status == AIO_SERVER_STATUS_STOPPED` before calling into Core ("the server may stop unexpected. We need to check before calling into Core functions, otherwise, segfault"). The two request-call entry points simply never got that check.

### Fix

Guard both entry points at the top, before any Core call, using the file's existing idiom — refuse when the server is stopped or the Core server pointer is already NULL:

```python
if self._status == AIO_SERVER_STATUS_STOPPED or self._server.c_server == NULL:
    raise _ServerStoppedError(_SERVER_STOPPED_DETAILS)
```

- `src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi:1005-1006` — in `_request_registered_call()`, after the `registered_methods[method]` lookup, before `grpc_server_request_registered_call()`.
- `src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi:1032-1033` — in `_request_call()`, before `grpc_server_request_call()`.

The `_request_registered_call()` guard sits after the method lookup on purpose: an *unregistered* method after shutdown still raises the pre-existing `KeyError` first (the lane's A5 discriminator, unchanged), while a *registered* method after shutdown now raises `_ServerStoppedError` instead of crashing. No behavior change while the server is running, and no change during `STOPPING` (the Core pointer is still valid then; the existing `InternalError` path handles it). The serving loop only re-arms request calls while status is `RUNNING`, and its crash handler already ignores task exceptions while `STOPPING`, so a `_ServerStoppedError` escaping a re-armed task during shutdown is benign.

Limit (honest): the guard is checked at method entry; a shutdown completing between the check and the Core call is the same pre-existing race class the rest of this file has (e.g. `_start_shutting_down` also dereferences `c_server` unchecked). Closing that race would need locking around every Core call and is out of scope for this fix.

### Tests

Added to `src/python/grpcio_tests/tests_aio/unit/server_test.py` (in `TestServer`, next to `test_shutdown`):

- `test_request_call_after_shutdown` — stop the server via the public API, then `await self._server._server._request_call()` must raise `cygrpc._ServerStoppedError` (previously SIGSEGV).
- `test_request_registered_call_after_shutdown` — same, via `_request_registered_call(b"/test/SimpleUnaryUnaryRegistered")` for the method registered by `_start_test_server()`.

Tests were not executed: running them needs a built C extension from this fix, and the only available runtime is the unpatched 1.86.0 wheel. `python3 -m py_compile` on the test file passes. The `.pyx.pxi` change was verified by inspection: both inserted lines use only names already defined/used in the same file (`AIO_SERVER_STATUS_STOPPED`, `_ServerStoppedError`, `_SERVER_STOPPED_DETAILS`, `NULL`), at the same 8-space indentation as the surrounding statements.

## Issue

`AioServer._request_call()` after `shutdown()` dereferences the freed Core server (`c_server == NULL`) and crashes the process with SIGSEGV. Same for `_request_registered_call()` with a registered method.

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`:

- `AioServer.shutdown()` (lines ~1239-1244) calls `grpc_server_destroy(self._server.c_server)`, sets `self._server.c_server = NULL`, `self._server.is_shutdown = True`, and `self._status = AIO_SERVER_STATUS_STOPPED`.
- `AioServer._request_call()` (was lines ~1022-1039) called `grpc_server_request_call(self._server.c_server, ...)` with no status or NULL check — NULL + 0x50 deref (`mov rax,[rdi+0x50]`, si_addr `0x50`, rip_off `0x611d4c`).
- `AioServer._request_registered_call()` (was lines ~996-1020) had the same missing check after the `registered_methods[method]` lookup.
- The file already has the guard idiom and the exception for exactly this: `_SERVER_STOPPED_DETAILS = 'Server already stopped.'` (line 23), `class _ServerStoppedError(BaseError)` (line 41), used at lines 85-86 before Core calls in `RPCState` helpers. The two request-call entry points were the only Core-call paths that lacked it.

## Impact

HIGH. A stopped aio server's request-call path is a deterministic, attacker-reachable (any Python code in the process that can reach the server object after shutdown) NULL-deref SIGSEGV: the whole process dies, not just the call. Trigger is trivial (start → shutdown → request a call); no malformed input, no race window, and no client needed — the crash fires on a local loopback server. The generic (unregistered-method) path is the normally-reached one: `_server_main_loop` re-arms a generic `_request_call()` future for every incoming connection.

## Reproduction (exact commands + observed rc/pins)

Lane L947 leg A2 (`lanes/L947/poc_l947.py`, function `a2()`; runner `lanes/L947/run_l947.py` spawns one fresh subprocess per test, 2 rounds). Exact leg:

```python
import asyncio
from grpc._cython import cygrpc

async def main():
    loop = asyncio.get_running_loop()
    srv = cygrpc.AioServer(loop, None, [], (), (), None)
    srv.add_insecure_port(b"127.0.0.1:0")
    await srv.start()
    await srv.shutdown(None)
    rpc = await srv._request_call()  # <-- crashes here

asyncio.run(main())
```

Run (from `~/workspace/bounty-grpc/lanes/L947`, grpcio 1.86.0 wheel venv):

```
~/workspace/bounty-grpc/poc-venv/bin/python poc_l947.py A2
```

Observed (recorded in the lane note, coordinator re-proved): rc=-11 (SIGSEGV) ×2 (r1 = r2). Pin (`lanes/L777/trace_pin`): si_addr `0x50`, rip_off `0x611d4c`, insn `48 8b 47 50` (`mov rax,[rdi+0x50]`).

Discriminator A5 (same note): `_request_registered_call()` with an *unregistered* method does NOT crash — the `registered_methods[method]` dict lookup raises `KeyError` first, masking the NULL deref (rc=0 ×2, before and after shutdown). So the unregistered-method path was accidentally guarded; the generic `_request_call()` path and the registered-method path were not. The fix preserves the A5 `KeyError` behavior for unregistered methods (guard placed after the lookup) and fixes the registered-method path.

## Fix (exact files + lines)

Base: fork master `47536d69` (worktree `worktrees/l947-c2`, detached HEAD). Both changed files byte-identical between hunt HEAD `507a9537` and fork master `47536d69`:

- `src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi` — pristine SHA256 `b8218d167fb8c1b0965b4f641fb79a8e265caa0944d9319d8a3dce6dd095deab`; fixed SHA256 `40a26f3ba176e563da862d5e6480a21b6b60a1ff948d32535bad1432f7a99354`.
- `src/python/grpcio_tests/tests_aio/unit/server_test.py` — pristine SHA256 `2d3c09970e9c1912fb56e7475d4bda762dde38932bc28047c2a6a2eb1b51bd06`; fixed SHA256 `6ba139ff247a27fcda70f6dd6d7695042163f1cfeaa88b9bc0aff00b6aec78b2`.

Change (2 lines added in each of 2 methods, +4 total in the fix file; line numbers in the FIXED file):

- `aio/server.pyx.pxi:1005-1006` — `_request_registered_call()`: guard after the `registered_methods[method]` lookup, before `grpc_server_request_registered_call()`.
- `aio/server.pyx.pxi:1032-1033` — `_request_call()`: guard before `grpc_server_request_call()`.

Guard (identical in both places):

```python
        if self._status == AIO_SERVER_STATUS_STOPPED or self._server.c_server == NULL:
            raise _ServerStoppedError(_SERVER_STOPPED_DETAILS)
```

No other files touched. No behavior change while RUNNING or STOPPING; the serving loop only re-arms while RUNNING and its crash handler ignores exceptions while STOPPING (see Proposed PR body for the full reasoning and the honest entry-check race limit).

## Tests

New regression tests in `src/python/grpcio_tests/tests_aio/unit/server_test.py` (`TestServer`, after `test_shutdown`), +20 lines including a `from grpc._cython import cygrpc` import:

- `test_request_call_after_shutdown` — `stop(None)` via the public API, then `await self._server._server._request_call()` raises `cygrpc._ServerStoppedError`.
- `test_request_registered_call_after_shutdown` — same via `_request_registered_call(b"/test/SimpleUnaryUnaryRegistered")` (the method `_start_test_server()` registers).

Verification performed by this worker (no C extension build, per task scope):

- `python3 -m py_compile` on the modified test file: PASS.
- `.pyx.pxi` check by inspection: both inserted lines use only names already defined/used in the same file (`AIO_SERVER_STATUS_STOPPED`, `_ServerStoppedError`, `_SERVER_STOPPED_DETAILS`, `NULL`, `self._server.c_server`), correct 8-space indentation, no trailing whitespace. Cython is NOT installed in this sandbox (checked `poc-venv`, system python, and the workspace — no `cython` module/binary), so no Cython parse was possible; say so if asked. No live run of the new tests (needs a built extension from this fix; only the unpatched 1.86.0 wheel is available).
- Diff verification: `git apply --check` CLEAN against a pristine fork-master checkout (`worktrees/l947-c2-verify`); applied files byte-identical to the fixed files (SHAs above); `git apply -R --check` CLEAN and reverse-apply restores pristine SHAs (`b8218d16…`, `2d3c0997…`), verify worktree clean afterward.

## Relationship to earlier reports

Distinct fix site — this fix covers ONLY the two `_request_*` methods in `aio/server.pyx.pxi` and shares no fix with any filed or packed finding:

- L947-C1 (sync `Server.register_completion_queue()` after `destroy()`, `server.pyx.pxi`) — different file, different method, different sink (si_addr `0x48`, rip_off `0x61ed4b`); handled by a sibling worker in `pr-work/l947-c1`.
- L947-C3 (`_ServicerContext.peer()` on NULL call, same file) — different method and sink (`grpc_call_get_peer(NULL)`, rip_off `0x4f5e10`, same sink as L928-C4); not touched by this diff.
- L947-C4 (`peer_identities()`/`auth_context()` on NULL call) — sibling worker fixed it in `security.pyx.pxi` helpers (`pr-work/l947-c4`); different file, not touched here.
- L947-C5 (`observability.pyx.pxi`), L947-C6 (same fix site as L928-C9, `metadata.pyx.pxi`), L947-C7 (`channel.pyx.pxi`), L947-C8 (`records.pyx.pxi`), L947-C9 (same fix site as L928-C9) — all different files/sinks; none touched here.
- No filed PR shares this fix site (see Dup screen: the PR-scoped query found only our own unrelated open PRs #44112, #44115, #44110 and closed #42247, #20805).

## Dup screen

Fresh screen run by the coordinator 2026-12-05 ~22:2x PKT (10 MCP `search_issues` queries), recorded here verbatim — NOT re-run by this worker. Verdict: CLEAN.

- C2 query total: 48 hits. Closest hits:
  - #43934 (open) — "a call requested during shutdown is never failed": a liveness issue, no crash, not this defect.
  - #40142 (open) — infrequent segfault right after server starts: a startup race, different trigger.
  - Neither is this defect (post-shutdown NULL `c_server` deref in `_request_call`/`_request_registered_call`); no matching open issue or fix PR.
- PR-scoped query total: 7 — our own open PRs #44112, #44115, #44110 (different fix sites) + closed #42247, #20805. No matching fix PR.
- Parent must still run a FRESH GitHub API dup screen immediately before filing, per the PR-direct rule.

## Master-build re-test status

OWED — explicitly NOT done. All proof so far is wheel-only: every crash leg (A2 rc=-11 ×2, pins above) ran against the released grpcio 1.86.0 wheel, not a master build (wheel caveat R-L686-2, carried in the lane note §0/§5 R-L947-1). This pack does NOT claim master-build proof. Before filing, the parent/coordinator must re-run leg A2 against a master-built grpcio and confirm the crash reproduces there (and, ideally, that this fix resolves it in that build).
