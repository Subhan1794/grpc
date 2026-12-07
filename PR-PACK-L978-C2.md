# PR Pack — L978-C2 (_request_call() / _request_registered_call() on an UNSTARTED AioServer → SIGSEGV)

**Finding:** L978-C2 (HIGH), live-verified on the released grpcio 1.86.0
wheel (loopback only).
**Fix:** one started-state guard at the top of each of the two methods —
`AioServer._request_registered_call()` and `AioServer._request_call()`
raise `UsageError('Server not started')` while the server is still
`AIO_SERVER_STATUS_READY` (`aio/server.pyx.pxi`).
**Diff:** `diffs/l978-c2.diff` — 2 files, +47/−0, SHA256
`e28e4858403f1899d98e392afb8c8ce0c23508cecc20e3ae9e8425ec7fa16527`.
**Worktree:** `grpc/pr-work/l978-c2` (detached HEAD, fork master
`47536d69f6`).
**Status:** pack + diff on disk only. No PR/issue opened, nothing pushed,
nothing deleted, no crons created. Master-build re-test OWED (see §9).

Pins: upstream master HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`;
fork master `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files
are byte-identical between hunt HEAD `507a9537` and fork master
`47536d69` before the fix (verified firsthand this turn;
`aio/server.pyx.pxi` SHA
`b8218d167fb8c1b0965b4f641fb79a8e265caa0944d9319d8a3dce6dd095deab`,
`cygrpc_test.py` SHA
`88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).

Evidence source: `lanes/L978/L978-rce-python-cext-6-NOTE.md`, note SHA
`cbcbf7d66f6454c839487c54c91fd6cf51def6eaba3a4c35eb206421b5c1378f`
(body lines 1–464; verified firsthand this turn with
`head -n 464 ... | sha256sum`), verdict VERIFIED HIGH, sheet row 1139.

## 1. Issue

### L978-C2 — `AioServer._request_call()` / `_request_registered_call()` on an UNSTARTED server → SIGSEGV (HIGH)

- Trigger: build a `cygrpc.AioServer` and call either request-call
  method on it without ever starting it. Both methods call
  `grpc_server_request_*_call` directly on `self._server.c_server`
  (`aio/server.pyx.pxi:996` `_request_registered_call`,
  `:1022` `_request_call` at HEAD `507a9537`) with NO started guard —
  the only check is `error != GRPC_CALL_OK` *after* the core call
  returns, which is too late: the crash is inside the core call.
- Leg a80a (`poc_l978.py`, `_request_call` on a never-started
  AioServer): **rc=-11 (SIGSEGV) ×2**. Pin (`pins/a80a-pin.txt`):
  si_addr=(nil), rip_off `0x611c2a`, insn
  `49 8b 00 4c 89 e2 4c 89 ee 4c 89 c7 ff 50 28`
  (`mov (%r8),%rax; call *0x28(%rax)` — virtual slot-5 call through a
  NULL object, r8=0), ret chain +0x61f0a1, +0x61f058. Caller
  disassembly at +0x61f058 sets up 7 args for
  `grpc_server_request_call(server, call, details, metadata, cq, cq,
  tag)` — the crash is inside core's `grpc_server_request_call` path
  on a never-started server.
- Leg a80g (`poc_l978.py`, `_request_registered_call(b"/t/M")` with a
  REGISTERED method on an unstarted server — the KeyError guard
  passes, so core runs): **rc=-11 ×2**. Pin (`pins/a80g-pin.txt`):
  si_addr=(nil), rip_off `0x611c2a`, insn byte-identical to a80a, ret
  chain +0x61f292, +0x61f23d (different wrapper offsets, same faulting
  instruction). **SAME SINK as a80a, second trigger — not a separate
  row.**
- Discriminators: a80b — `_request_registered_call(b"/nope")` for an
  UNREGISTERED method → `KeyError b'/nope'` before core (rc=0 ×2);
  the crash needs the method lookup to succeed so the core call runs.
  a80h — started server, `stop(None)` twice → both returned, rc=0 ×2.
  a80c — `add_secure_port(b"...", None)` → `AttributeError` (unrelated
  arg validation, rc=0).
- Line-number note (verified firsthand this turn): the task brief's
  `:996` / `:1022` are CORRECT at HEAD `507a9537`
  (`async def _request_registered_call` is line 996,
  `async def _request_call` is line 1022). The pack cites them.

## 2. Root cause

`AioServer.__init__` (`aio/server.pyx.pxi:934-950`) creates the core
server eagerly — `self._server = Server(options, False)` — and sets
`self._status = AIO_SERVER_STATUS_READY`. The core server object
therefore EXISTS (`self._server.c_server` is non-NULL) long before the
server is started; only `_server_main_loop` (reached from `start()`)
calls `self._server.start(backup_queue=False)`. Core's
`grpc_server_request_call` / `grpc_server_request_registered_call`
dereference start-time state that does not exist yet on a never-started
server (the pin shows a virtual slot-5 call through a NULL object,
r8=0, at rip_off 0x611c2a), so the process segfaults before the
`error != GRPC_CALL_OK` check can ever run.

Why the guard is a started-state check, not a NULL `c_server` check:

- A NULL `c_server` guard would NOT catch this case at all:
  `c_server` is a live, non-NULL core server on an unstarted
  `AioServer` (it is only set to NULL by `shutdown()`, after destroy).
  The fault is not a NULL server pointer — it is a NULL *inside* core
  on a server that was never started. Only the wrapper's own lifecycle
  state distinguishes "created" from "started".
- The wrapper already tracks exactly that distinction:
  `AioServerStatus` (`aio/server.pxd.pxi`) — `READY` (created, never
  started), `RUNNING`, `STOPPING`, `STOPPED` — and the rest of the file
  already keys behavior off it (`add_registered_method_handlers`
  refuses non-READY, `start()` refuses non-READY, `shutdown()`
  early-returns on READY/STOPPED, the `_server_main_loop` re-arm paths
  check `RUNNING`). The fix keys the two request-call methods off the
  same state machine. No new field, no new state, no core change.

Normal-path safety (read firsthand at HEAD `507a9537`): `AioServer.start()`
(`:1175-1188`) sets `self._status = AIO_SERVER_STATUS_RUNNING`
*before* creating the `_server_main_loop` task, and the main loop calls
`self._server.start()` before making any request-call future — so at
every legitimate request-call site the status is already RUNNING and
the guard never fires. The re-arm paths inside the main loop
additionally check `RUNNING` before re-arming.

## 3. Impact

- **L978-C2:** deterministic process crash (SIGSEGV, rc=-11 ×2 per
  trigger) from a two-call sequence — construct `AioServer`, call
  `_request_call()` / `_request_registered_call()` — on a never-started
  server. Severity HIGH (reliable crash; the whole host process dies,
  not just the call).
- Local-process crash only (loopback only in the proof); no network
  attacker without a foothold in the process is claimed. Threat model
  (same as L708/L715/L777/L928/L947/L959/L965/L969/L978): Python code
  in the process calls the importable `grpc._cython.cygrpc` entry
  points with attacker-influenced arguments.
- Reachability caveat (honest, R-L978-2): the trigger is cygrpc-level
  only — public aio `Server.start()` starts the core server before
  any `_request_call`, so the public path cannot hit it. Same class of
  caveat as L969-C2 (see §7b). The binding still segfaults its host
  process on a two-call sequence against the importable Cython API.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in `~/workspace/bounty-grpc/poc-venv`
(`grpc.__version__ == 1.86.0`). Harness: `lanes/L978/poc_l978.py`
(a80a/a80g) + `run_l978.py` (fresh subprocess per leg, ×2).

```sh
cd ~/workspace/bounty-grpc/lanes/L978
V=~/workspace/bounty-grpc/poc-venv/bin/python

# C2 — _request_call on a never-started AioServer (a80a), twice:
$V poc_l978.py a80a   # rc=-11 (SIGSEGV), rip_off 0x611c2a
$V poc_l978.py a80a   # rc=-11 again

# C2, second trigger — _request_registered_call, registered method (a80g), twice:
$V poc_l978.py a80g   # rc=-11, same rip_off, byte-identical insn
$V poc_l978.py a80g   # rc=-11 again

# Discriminator — unregistered method (a80b), twice:
$V poc_l978.py a80b   # rc=0, KeyError b'/nope' before core
$V poc_l978.py a80b   # rc=0 again
```

Observed pins (lane):

| Leg | Command | Observed |
|-----|---------|----------|
| a80a (C2, `_request_call`) | `poc_l978.py a80a` | rc=-11 ×2; si_addr=(nil), rip_off 0x611c2a, insn `49 8b 00 ... ff 50 28`, ret +0x61f0a1/+0x61f058 |
| a80g (C2, `_request_registered_call`) | `poc_l978.py a80g` | rc=-11 ×2; same rip_off, byte-identical insn, ret +0x61f292/+0x61f23d |
| a80b (unregistered method) | `poc_l978.py a80b` | rc=0 ×2; `KeyError b'/nope'` before core |
| a80h (started, stop twice) | `poc_l978.py a80h` | rc=0 ×2 |

a80a's exact trigger (from `poc_l978.py`, function `a80a`):
`srv = cygrpc.AioServer(loop, None, [], None, (), None)` (never
started), then `await srv._request_call()` — the process segfaults
inside the await and never prints `_request_call returned`.
a80g adds `srv.add_registered_method_handlers({"/t/M": object()})`
before `await srv._request_registered_call(b"/t/M")`.

## 5. Fix

Two guards, two methods, one file. File:
`src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`, functions
`AioServer._request_registered_call` (guard lines 997–998 after the
fix) and `AioServer._request_call` (guard lines 1025–1026).

```diff
@@ -994,6 +994,8 @@ cdef class AioServer:
     async def _request_registered_call(self, bytes method):
+        if self._status == AIO_SERVER_STATUS_READY:
+            raise UsageError('Server not started')
         cdef grpc_call_error error
         cdef RPCState rpc_state = RPCState(self)
@@ -1020,6 +1022,8 @@ cdef class AioServer:
     async def _request_call(self):
+        if self._status == AIO_SERVER_STATUS_READY:
+            raise UsageError('Server not started')
         cdef grpc_call_error error
         cdef RPCState rpc_state = RPCState(self)
```

Design points, all deliberate:

- **READY-only, not `!= RUNNING`.** The guard fires only for the
  never-started state this finding is about. A `!= RUNNING` guard
  would also fire for STOPPED — but the STOPPED state is own open PR
  #44147's territory (see §7a): #44147 raises
  `_ServerStoppedError('Server already stopped.')` there, and its
  tests assert that exact type. A `!= RUNNING` + `UsageError` guard
  placed first would shadow #44147's guard and break its tests if
  both landed. READY-only composes: READY → `UsageError('Server not
  started')`, STOPPED / NULL `c_server` → `_ServerStoppedError`
  (once #44147 merges). Until #44147 merges, the STOPPED hole is
  #44147's finding, not this pack's.
- **First statement, before any allocation.** The guard runs before
  `RPCState(self)`, the future, and the `CallbackWrapper` are created,
  so a call that can never run creates no objects — no armed functor,
  no future that would never resolve. It is a precondition on the
  whole method, not just on the core call.
- **Disjoint from #44147's hunks.** #44147's guard lines sit *after*
  the wrapper creation, immediately before the core call; this pack's
  guards sit at the top of the same two methods. The two diffs apply
  to different lines, so they compose without textual conflict
  whichever lands first.
- **Exception choice: `UsageError`, not `_ServerStoppedError`.**
  `UsageError` is the module's generic API-misuse error (defined in
  `aio/common.pyx.pxi:90`, already used in this same file at :84, :154,
  :169, and in `start()` at :1179 — `UsageError('Server not in ready
  state')` — so no new import and no new exception class).
  `_ServerStoppedError` (`aio/server.pyx.pxi`, "Raised if the server
  is stopped") is wrong semantics for a server that was never started.
  The message `'Server not started'` mirrors `start()`'s phrasing.
- **Ordering consequence (stated honestly):** the guard sits before
  the `registered_methods[method]` lookup, so on an *unstarted*
  server an unregistered method now raises `UsageError` instead of
  the `KeyError` leg a80b shows. The server-state error dominates the
  method-lookup error; once the server is running, a80b's `KeyError`
  is unchanged.
- **STOPPING deliberately NOT guarded.** A direct `_request_call`
  while the server is STOPPING still reaches core. That state is open
  upstream issue #43934's territory (a call requested *during*
  shutdown never fails — a core race on a started server, §7c), a
  different defect from a call on a never-started server. This diff
  does not claim to fix #43934.

Deliberately NOT changed:

- `src/core/*` — the fault is inside core on a never-started server,
  but the wrapper owns the lifecycle state and can refuse the call
  before core runs; no core contract change is proposed.
- `_make_request_call_future` — it only delegates to the two guarded
  methods, so the guard inside them covers both direct awaits (the
  lane repro) and task-wrapped calls (the serving loop). No change
  needed there.
- `_server_main_loop` re-arm paths / `start()` / `shutdown()` — the
  re-arm paths already check `RUNNING`; `start()` already sets
  RUNNING before the loop runs; `shutdown()` already early-returns on
  READY. No change needed anywhere else in the file.

## 6. Tests

Two regression tests, both in the repo's existing test file
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, already registered in `tests/tests.json` — no new test
files, no BUILD/tests.json changes needed). Both mirror lane legs
exactly: a `cygrpc.AioServer` built directly (no public-API server in
between), never started, then the request-call method. The only new
import is `asyncio` at the top of the test file.

### C2 — `testAioServerRequestCallUnstarted` (crash repro, a80a shape)

- Builds `cygrpc.AioServer(loop, None, [], None, (), None)`, then
  `loop.run_until_complete(server._request_call())` inside
  `assertRaises(cygrpc.UsageError)`.
- Pre-fix behavior: SIGSEGV (rc=-11) — the same crash as a80a, so
  this test fails loudly (process crash) on unfixed code.

### C2, second trigger — `testAioServerRequestRegisteredCallUnstarted` (a80g shape)

- Same server, registers `{"/t/M": object()}` first (so the KeyError
  guard passes, exactly as in a80g), then
  `loop.run_until_complete(server._request_registered_call(b"/t/M"))`
  inside `assertRaises(cygrpc.UsageError)`.
- Pre-fix behavior: SIGSEGV (rc=-11) — the same crash as a80g, same
  sink, byte-identical faulting instruction.

### Test validation done this turn (no C-extension build)

- `python3 -m py_compile` on the test file: OK.
- `git diff --check`: clean.
- AST check: both new test methods exist in `TypeSmokeTest`
  alongside the pre-existing `testServerStartShutdown` /
  `testServerUpDown` / `test_next_call_event_after_close`.
- Wheel check (`poc-venv` python, grpcio 1.86.0): `cygrpc.UsageError`
  and `cygrpc.AioServer` both exist — the test's assertions reference
  real attributes.
- The `.pyx` change uses only constructs already present in the same
  file (`self._status`, `AIO_SERVER_STATUS_READY`, `UsageError` — all
  used elsewhere in `aio/server.pyx.pxi`); no Cython toolchain is
  installed in this sandbox (`import Cython` fails in both `poc-venv`
  and system python3), so no Cython parse was possible here. No build
  of the C extension was attempted (per task scope). **CI must
  compile.**

## 7. Relationship to earlier reports

**No fold target. This pack + diff stand alone; the parent decides
filing (standalone PR, or fold into #44147).**

### (a) Own open PR #44147 — closest neighbour, different state, NO fold

Verified firsthand this turn from the live GitHub API (PR files
endpoint — full patch appended to the dup-screen log):

- **#44147** (open, created 2026-12-05T18:26:17Z): "[python] Fail
  AioServer request calls after shutdown instead of segfaulting".
  Its guard, in the SAME two functions, is:
  `if self._status == AIO_SERVER_STATUS_STOPPED or self._server.c_server == NULL: raise _ServerStoppedError(_SERVER_STOPPED_DETAILS)`,
  placed after the wrapper creation, before the core call. Its tests
  live in `tests_aio/unit/server_test.py` and assert
  `cygrpc._ServerStoppedError`.
- #44147 does NOT cover L978-C2: on a never-started server
  `_status` is READY (not STOPPED) and `c_server` is non-NULL, so
  its guard condition is false and a80a/a80g still crash with #44147
  applied. L978-C2 is the READY hole in the same two functions; #44147
  is the STOPPED/NULL hole. Different trigger state, different
  exception (`UsageError` vs `_ServerStoppedError`), different test
  file. The two diffs are complementary, not duplicates — §5 explains
  how they compose. The PR body MUST cite #44147 so a reviewer sees
  the READY/STOPPED split is deliberate, not an oversight.

### (b) L969-C2 — same caveat class, different site, NO fold

- L969-C2 (`Server.destroy()` on an unstarted server with a bound
  listener → core CHECK abort, SIGABRT) shares only the caveat class
  with L978-C2: both are cygrpc-level-only triggers on an unstarted
  server, with no public-API path (R-L969-4 / R-L978-2). The sites
  differ (`Server.destroy` in `server.pyx.pxi` vs `_request_call` /
  `_request_registered_call` in `aio/server.pyx.pxi`), the core
  mechanisms differ (CHECK abort in `Server::Orphan()` vs NULL
  dereference inside `grpc_server_request_*_call`), the signals differ
  (SIGABRT vs SIGSEGV), and the fixes share no code. No fold.

### (c) Open upstream issue #43934 — different defect, NOT fixed here

- **#43934** (open): "Server: a call requested during shutdown is
  never failed, so its completion queue never shuts down" — a core
  race between `grpc_server_request_call` and
  `grpc_server_shutdown_and_notify` on a STARTED server: the request
  tag sometimes never comes back and CQ shutdown never completes.
  That is a liveness/hang defect on a started server during shutdown;
  L978-C2 is a deterministic crash on a never-started server. This
  diff deliberately does not touch the STOPPING state and does not
  claim to fix #43934.

### (d) Coordinator's closest hits — related, not dups

- **#40142** (open, 2025-07-08): "Infrequent segfault taking place
  when a grpc call is made right after the server starts up" — a
  startup-*race* segfault on a server that IS starting (timing window),
  not a deterministic crash on a server that was never started. No
  `_request_call` / unstarted-server shape. Related, not a dup.
- **#25583** (open, 2021-02-27): "C++ service.server is nullptr
  causing crashes on the server" — a C++-level nullptr crash, not the
  Python aio request-call path. Related by "nullptr server crash"
  only. Not a dup.

### (e) Other L978 findings — separate packs

- L978-C1 (AioChannel.close() UAF), L978-C3 (CompletionQueue.clear()
  AttributeError), L978-C4 (`Call().set_credentials()` on a NULL call)
  are distinct functions with their own fix sites — no shared code
  with this diff.

## 8. Dup screen (fresh, this turn, 2026-12-06 ~00:34 PKT)

Fresh GitHub API dup screen run by THIS worker this turn (7
`search/issues` queries + 1 own-PR query + 3 direct issue fetches via
unauthenticated `curl`, raw log
`dup-screens/2026-12-06/l978-c2-dup-screen.log`, runner script
`dup-screens/2026-12-06/l978-c2-dup-screen.sh`). Verdict: **CLEAN for
C2 — no open upstream issue or PR fixes the unstarted-server
request-call crash, and no own open PR covers this fix site.** (The
one overlapping PR, #44147, guards only the after-shutdown state —
see §7a.)

| # | Query | Total |
|---|-------|-------|
| 1 | `repo:grpc/grpc "grpc_server_request_call" segfault` | **3** |
| 2 | `repo:grpc/grpc AioServer _request_call unstarted` | **0** |
| 3 | `repo:grpc/grpc "request_registered_call" crash` | **0** |
| 4 | `repo:grpc/grpc is:pr aio server request call` | **65** |
| 5 | `repo:grpc/grpc AioServer segfault` | **4** |
| 6 | `repo:grpc/grpc is:issue server not started aio` | **26** |
| 7 | `repo:grpc/grpc "grpc_server_request_registered_call"` | **46** |
| 8 | `repo:grpc/grpc author:Subhan1794 is:pr is:open` | **58** |

Totals: **3/0/0/65/4/26/46/58**.

- Q1 hits: #44147 (open, own, after-shutdown — §7a), #19842 (closed,
  simultaneous client calls segfault — different), #1826 (closed,
  Travis segfault — different). Only #44147 is on this path, and it
  does not cover READY.
- Q2 / Q3: **0 hits** — no report of request calls on an unstarted
  server exists at all.
- Q4 (65, broad): top-10 scanned — #44147 (closest, §7a), #44036
  (aio status on serializer raise), #44009 (Server.stop() grace arg),
  #43982 (asyncio interop server crash), #43769 (aio call clean-up),
  #43461 (aio accept-loop perf), #44027 (AioChannel.close GIL
  deadlock), #43589 (CQ redesign), #44060 (reflection), #44115 (own
  POINTER channel args). None is an unstarted-server request-call fix.
- Q5 hits: #44147, #44150 / #44151 (own NULL-call guards — different
  functions), #20805 (closed, "Implement the shutdown process for AIO
  server" — different).
- Q6 (26, broad): top-10 scanned — #43522 (aio server deadlock under
  load), #29706, #33618, #38327, #29041, #43364, #34364, #4221, #38265,
  #37518 — none is this defect.
- Q7 (46, broad): #44147, #43934 (open, during-shutdown liveness —
  §7c), the rest closed/unrelated (bad URI scheme, ARM TLS segfault,
  authority exposure, poller CPU, C++ify, port parsing). Only #43934
  is on the request-call path, and it is a different defect.
- Q8 own-PR check: **58 open PRs by Subhan1794, all 58 returned,
  zero with "unstarted" in the title.** Only #44147 touches the
  `AioServer._request_call` / `_request_registered_call` path, and it
  guards the STOPPED state only (§7a).
- Parent must still run a FRESH GitHub API dup screen immediately
  before filing, per the PR-direct rule.

## 9. Master-build re-test status — OWED

- **OWED, not done.** All proof so far (lane legs + this pack's
  reasoning) is on the released grpcio 1.86.0 wheel, not on a master
  build (wheel caveat R-L686-2, parent-owned). C2 has no master-build
  proof.
- No master proof is claimed anywhere in this pack. The two regression
  tests in §6 are the vehicle for that re-test once a master build
  exists (both tests should segfault pre-fix and pass post-fix).
- Live runs of the NEW test methods were not done this turn: no
  C-extension build exists in this sandbox and the task scope requires
  only syntax/import checks, which were done (§6). The trigger path
  itself is lane-proven via a80a/a80g (rc=-11 ×2 each).
- One honest uncertainty in the fix, to be settled by that re-test:
  the READY guard was verified by reading the wrapper state machine
  (§2), not by executing it — if any legitimate in-process caller
  issued `_request_call` while READY (none was found: every caller
  goes through `_server_main_loop` after `start()` sets RUNNING),
  that caller would now get `UsageError` instead of a request. The
  risk is low, but only a master-build run of the new tests (plus the
  existing aio server test suite) proves it.

## 10. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L978-C2.md` (this file).
- **Diff:** `diffs/l978-c2.diff` — 83 lines, 2 files, **+47/−0**,
  SHA256 `e28e4858403f1899d98e392afb8c8ce0c23508cecc20e3ae9e8425ec7fa16527`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi` (+4/−0; fix,
    guards at lines 997–998 and 1025–1026) — fixed SHA256
    `081d78ced0cc6f0d4ba4ffbccd5bc13f392445b9358f7c5d2b47e7fe4de4fbe1`
    (pre-fix `b8218d167fb8c1b0965b4f641fb79a8e265caa0944d9319d8a3dce6dd095deab`).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (+43/−0; two regression tests + `import asyncio`) — fixed SHA256
    `8b4c333f5371c9cc73cb5946ca9b7a33835141dbb582cf5b480d4a10ff6eadcc`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** both changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix.
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree `grpc/pr-work/l978-c2-verify`, removed afterwards):
  `git apply --check` CLEAN; `git apply` OK and both resulting files
  BYTE-IDENTICAL to the fixed worktree files (`cmp` clean);
  `git apply -R --check` CLEAN; reverse apply OK and the tree returned
  to clean (0 diff lines).
- **Worktree:** `grpc/pr-work/l978-c2` (detached HEAD fork master
  `47536d69f6`, only the 2 fix files modified; sparse-checkout extended
  with `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit`).
- **Line-number verification (firsthand):** the brief's `:996` /
  `:1022` for the two methods are CORRECT at HEAD `507a9537`.
- **Dup screen (firsthand, this turn):** 7 search queries + own-PR
  query + 3 direct fetches, totals **3/0/0/65/4/26/46/58** — CLEAN.
  Closest hit #44147 is the same two functions in a different state
  (STOPPED, §7a); #43934 / #40142 / #25583 are related, not dups.
  Own 58 open PRs checked; none covers the READY state.
- **Rules observed:** no PR/issue opened, pushed, or commented on; no
  `git push` of any kind; no crons/schedules; no files deleted; no
  VIRUSBABAA; no live probe run; no liveness check run (wave worker,
  not a self-ping driver).
