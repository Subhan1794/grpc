# PR Pack — L969-C2 (destroy() on an unstarted server with a bound listener → core CHECK abort)

**Finding:** L969-C2 (HIGH), live-verified on the released grpcio 1.86.0
wheel (loopback only).
**Fix:** one change in one function — `Server.destroy()` shuts down first
when the server was never started (`server.pyx.pxi`).
**Diff:** `diffs/l969-c2.diff` — 2 files, +60/−1, SHA256
`6b5029e028571525662597e1fc0d89d3805bc0650de10ddba3ac9379fa8d86f9`.
**Worktree:** `grpc/pr-work/l969-c2` (detached HEAD, fork master
`47536d69f6`).
**Status:** pack + diff on disk only. No PR/issue opened, nothing pushed,
nothing deleted, no crons created. Master-build re-test OWED (see §9).

Pins: upstream master HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`;
fork master `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files
are byte-identical between hunt HEAD `507a9537` and fork master
`47536d69` before the fix (verified firsthand this turn;
`server.pyx.pxi` SHA `676454cabbf3e37f9da2273a8c5db0b8d5800bfe4644f9146358e38d3250ed31`,
`cygrpc_test.py` SHA `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).

Evidence source: `lanes/L969/L969-rce-python-cext-5-NOTE.md`, note SHA
`1d5fa1a49b75f50a27f731f20bfe1f0a5effa5eb0f384646c90ace776f124f98`
(body lines 1–546; verified firsthand this turn with
`head -n 546 ... | sha256sum`), verdict VERIFIED HIGH.

## 1. Issue

### L969-C2 — `Server.destroy()` on an UNSTARTED server with a bound listener → core CHECK abort SIGABRT (HIGH)

- Trigger: a two-call sequence on the Cython server — `add_http2_port`
  (any valid bind) on a server that was never started, then `destroy()`.
  `destroy()` takes the unstarted branch (`server.pyx.pxi:235-236`,
  `pass`) and falls straight through to `grpc_server_destroy`, with no
  shutdown first. Core's `Server::Orphan()` (reached from
  `grpc_server_destroy`) has
  `GRPC_CHECK(ShutdownCalled() || listener_states_.empty())`
  (`src/core/server/server.cc:1841` at HEAD `507a9537` — see the line
  note below; the 1.86.0 wheel reports `:1662`). A bound listener with
  no prior shutdown trips the CHECK → `abort()`.
- Leg S50f (`poc_l969.py`, bind a VALID port `127.0.0.1:0` → bound
  43279 in r1, 45417 in r2, then `destroy()`): **rc=-6 (SIGABRT) ×2**.
  Both runs print the core FATAL:
  `Check failed: ShutdownCalled() || listener_states_.empty()` followed
  by the core check-failure stack trace (`logs/s50f_r1.log`,
  `logs/s50f_r2.log`). trace_pin records only `EXIT signal 6` lines for
  these (`pins/S50f-pin.txt`, 7 lines — SIGABRT is not a SEGV stop), so
  the FATAL line + rc=-6 ×2 is the evidence.
- Leg S50e (`poc_l969.py`, bind `localhost:99999` — core wraps the port
  mod 65536 → bound 34463 in both rounds — then `destroy()`):
  **rc=-6 ×2**, same FATAL line (`logs/s50e_r1.log`,
  `logs/s50e_r2.log`). S50e is NOT 99999-specific: S50f proves any valid
  bind on an unstarted server triggers it; the 99999→34463 wrap is
  itself just core `uint16` port parsing.
- Discriminators: S50g — same 99999 bind but the server is STARTED
  before `destroy()` (the started path shuts down via the backup queue
  first): **rc=0 ×2** (`logs/s50g_r1.log`, `logs/s50g_r2.log`,
  `logs/run_follow3_stdout.txt`). S64 — `destroy()` on an unstarted
  server with NO port: rc=0 ×2. S50a (empty address), S50b (NUL), S50d
  (unix bad dir), S53 (empty-pair creds) all bind-fail (return 0, no
  listener) so `destroy()` is clean rc=0. The abort needs a LIVE
  listener + no shutdown.
- Line-number note (verified firsthand this turn, corrects the task
  brief): the CHECK is at `server.cc:1841` at HEAD `507a9537`
  (`git show 507a9537:src/core/server/server.cc`, awk line numbers
  1837–1844: `Orphan()` opens at 1837, the CHECK is the 5th line at
  1841). The lane note's `:1841` is CORRECT; the brief's `:1840` is off
  by one (1840 is the `MutexLock` line). The wheel reports `:1662`
  (older core layout). This pack cites `:1841` throughout.

## 2. Root cause

`Server.destroy()` (`src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi:233-255`
at HEAD `507a9537`) does:

```cython
  def destroy(self):
    if self.c_server != NULL:
      if not self.is_started:
        pass
      elif self.is_shutdown:
        pass
      elif not self.is_shutting_down:
        if self.backup_shutdown_queue is None:
          raise InternalError('Server shutdown failed: no completion queue.')
        else:
          # the user didn't call shutdown - use our backup queue
          self._c_shutdown(self.backup_shutdown_queue, None)
          # and now we wait
          while not self.is_shutdown:
            self.backup_shutdown_queue.poll()
      else:
        # We're in the process of shutting down, but have not shutdown; can't do
        # much but repeatedly release the GIL and wait
        while not self.is_shutdown:
          time.sleep(0)
      with nogil:
        grpc_server_destroy(self.c_server)
        self.c_server = NULL
```

Only the STARTED branches ever shut down before `grpc_server_destroy`.
The unstarted branch is a bare `pass`, so a server with bound listeners
reaches `grpc_server_destroy` with `ShutdownCalled() == false` and a
non-empty `listener_states_`, and core aborts in `Server::Orphan()`
(`server.cc:1837-1845`).

Two wrapper facts make the unstarted branch the only hole:

- The public `shutdown()` (`server.pyx.pxi:204-214`) REFUSES unstarted
  servers (`elif not self.is_started: raise ValueError("the server
  hasn't started yet")`), so there is no public wrapper path that shuts
  an unstarted server down — `destroy()` is the only teardown entry,
  and it skips the shutdown. The fix therefore cannot delegate to
  `shutdown()`; it must call the internal `_c_shutdown` directly, as
  the started branch already does.
- `start()` (`server.pyx.pxi:156-174`) is the only place that creates
  the backup shutdown queue (`CompletionQueue(shutdown_cq=True)` +
  `register_completion_queue`). An unstarted server has no shutdown CQ
  at all, so the fix must create and register one first — using the
  exact two lines `start()` uses.

Core side (why shutdown-first works on a never-started server, read
firsthand at HEAD `507a9537`):

- `Server::ShutdownAndNotify` (`server.cc`, reached from
  `grpc_server_shutdown_and_notify`) waits only for an IN-PROGRESS
  `Start()` (`while (starting_) starting_cv_.Wait(...)`). For a
  never-started server `starting_` is false (only set true inside
  `Server::Start()`), so it proceeds: it enqueues the shutdown tag,
  calls `ShutdownUnrefOnShutdownCall()` (which flips `ShutdownCalled()`
  true and calls `MaybeFinishShutdown()`), then `StopListening()`.
- `StopListening()` (`server.cc:1793-1804`) calls
  `ListenerState::Stop()` on every listener, which resets the listener
  with a destroy-done closure (`ListenerDestroyDone` → increments
  `listeners_destroyed_` → `MaybeFinishShutdown()`). Once all listeners
  are destroyed, `MaybeFinishShutdown()` (`server.cc:1635-1670`) finds
  `ShutdownReady()` true (refs 0) with no channels/connections and
  publishes the shutdown tag to the CQ. The `_ServerShutdownTag` event
  then calls `notify_shutdown_complete()` (`tag.pyx.pxi:86-88`), which
  sets `is_shutdown = True` — the exact condition the `destroy()` poll
  loop waits on. This is the same async mechanism the started path
  already relies on; no new completion dependency is introduced.
- The fix deliberately does NOT touch core. Upstream declined to relax
  this contract in 2017 (ctiller on #10084: "We don't support destroy
  without shutdown except in the case that no ports have been added.
  I'm hesitant to expand that carve out."). The wrapper-level fix
  honors the core contract instead: `destroy()` performs the shutdown
  core requires, so `Orphan()`'s CHECK passes.

## 3. Impact

- **L969-C2:** deterministic process abort (SIGABRT, core CHECK
  failure) from a two-call sequence — `add_http2_port` + `destroy()` —
  on an unstarted Cython server, at any valid bind. Severity HIGH
  (reliable abort; the whole host process dies, not just the call).
- Local-process crash only (loopback only in the proof); no network
  attacker without a foothold in the process is claimed. Threat model
  (same as L708/L715/L777/L928/L947/L959/L965): Python code in the
  process calls the importable `grpc._cython.cygrpc` entry points with
  attacker-influenced arguments.
- Reachability caveat (honest, R-L969-4): the public `grpc.Server`
  never exposes `destroy()` and always starts before stopping, so this
  trigger is cygrpc-level — no public-API path that destroys an
  unstarted bound server was found. The binding still aborts its host
  process on a two-call sequence against the importable Cython API.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in `~/workspace/bounty-grpc/poc-venv`
(`grpc.__version__ == 1.86.0`). Harness: `lanes/L969/poc_l969.py`
(S50e/S50f/S50g) + `run_l969.py` / follow-up runners (fresh subprocess
per leg, ×2).

```sh
cd ~/workspace/bounty-grpc/lanes/L969
V=~/workspace/bounty-grpc/poc-venv/bin/python

# C2 — valid bind on an unstarted server, then destroy (S50f), twice:
$V poc_l969.py S50f   # rc=-6 (SIGABRT), FATAL server.cc:1662
$V poc_l969.py S50f   # rc=-6 again

# 99999 wrap shape (S50e), twice:
$V poc_l969.py S50e   # rc=-6, bound 34463, same FATAL
$V poc_l969.py S50e   # rc=-6 again

# Discriminator — started before destroy (S50g), twice:
$V poc_l969.py S50g   # rc=0, "destroy returned"
$V poc_l969.py S50g   # rc=0 again
```

Observed pins (lane):

| Leg | Command | Observed |
|-----|---------|----------|
| S50f (C2, valid port) | `poc_l969.py S50f` | rc=-6 ×2; bind 43279 (r1) / 45417 (r2); FATAL `Check failed: ShutdownCalled() \|\| listener_states_.empty()` |
| S50e (C2, 99999 wrap) | `poc_l969.py S50e` | rc=-6 ×2; bind 34463 both rounds; same FATAL |
| S50g (started first) | `poc_l969.py S50g` | rc=0 ×2; "destroy returned" |
| S64 (unstarted, no port) | `poc_l969.py S64` | rc=0 ×2 |
| S50a/b/d, S53 (bind-fail) | `poc_l969.py S50a` etc. | rc=0 ×2 each (no listener, destroy clean) |

S50f's exact trigger (from `poc_l969.py`, functions `s50f` /
`_server_unstarted`): `srv = cygrpc.Server((), False)` (unstarted),
`r = srv.add_http2_port(b"127.0.0.1:0")` (returns the bound ephemeral
port), then `srv.destroy()` — the process aborts inside `destroy()` and
never prints "destroy returned".

## 5. Fix

One change, one function. File:
`src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi`, function
`Server.destroy` (lines 233–270 after the fix; the new code is lines
236–251).

```diff
@@ -233,7 +233,22 @@ cdef class Server:
   def destroy(self):
     if self.c_server != NULL:
       if not self.is_started:
-        pass
+        # A server that was never started still needs a shutdown before
+        # grpc_server_destroy: core's Server::Orphan() CHECKs
+        # ShutdownCalled() || listener_states_.empty(), and a bound
+        # listener trips it (abort). Shut down through a fresh shutdown
+        # completion queue, exactly as the started path does with the
+        # backup queue, and wait for the shutdown tag. ShutdownAndNotify
+        # does not require a prior start (it only waits out an
+        # in-progress Start), and StopListening destroys the
+        # never-started listeners, so the shutdown tag is delivered.
+        if self.backup_shutdown_queue is None:
+          self.backup_shutdown_queue = CompletionQueue(shutdown_cq=True)
+          self.register_completion_queue(self.backup_shutdown_queue)
+        self._c_shutdown(self.backup_shutdown_queue, None)
+        # and now we wait
+        while not self.is_shutdown:
+          self.backup_shutdown_queue.poll()
       elif self.is_shutdown:
         pass
```

Design points, all deliberate:

- **Shutdown-first, not refuse.** The alternative — raising in
  `destroy()` when the server is unstarted with bound listeners — was
  considered and rejected: `destroy()` cannot cheaply know whether
  listeners are bound (that would need new bookkeeping on
  `add_http2_port` results), and raising strands the core server
  (there is no other teardown path — `shutdown()` refuses unstarted
  servers, and `__dealloc__` only calls `grpc_shutdown()` when
  `c_server == NULL`). Shutdown-first both prevents the abort and
  disposes the server.
- **Reuses the started path's machinery, verbatim.** The CQ creation
  (`CompletionQueue(shutdown_cq=True)` + `register_completion_queue`)
  is the exact two lines `start()` uses; `_c_shutdown` + the
  `while not self.is_shutdown: ...poll()` loop is the exact sequence
  the started branch uses with the backup queue. No new helper, no new
  core call, no new attribute (the existing `backup_shutdown_queue`
  field holds the queue, per its pxd comment "used at dealloc when user
  forgets to shutdown").
- **The `is None` guard** is defensive: on this branch the queue is
  always `None` today (`start()` is the only setter and it sets
  `is_started`), but the guard keeps the branch safe if that ever
  changes, and mirrors the started branch's own `is None` check (which
  raises there; here a missing queue is created instead, because an
  unstarted server never had a chance to make one).
- **No-listener behavior is preserved.** For an unstarted server with
  no listeners (lane leg S64, rc=0 pre-fix), the new path still
  returns: `ShutdownAndNotify` with zero listeners publishes the
  shutdown tag immediately (`MaybeFinishShutdown` has nothing to wait
  for), so the poll loop exits at once. The §6 second test pins this.

Deliberately NOT changed:

- `src/core/server/server.cc` — the `Orphan()` CHECK is core's stated
  contract (see §2); the fix honors it from the wrapper.
- `shutdown()` — it still refuses unstarted servers; only `destroy()`
  needs the internal `_c_shutdown` path.
- `start()` / `add_http2_port` / `__dealloc__` — no change needed;
  `destroy()` is the choke point for this finding.

## 6. Tests

Two regression tests, both in the repo's existing test file
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, already registered in `tests/tests.json` — no new test
files, no BUILD/tests.json changes needed). Both mirror lane legs
exactly: a `cygrpc.Server` with `grpc.so_reuseport` 0, `add_http2_port`,
then `destroy()`.

### C2 — `testServerDestroyUnstartedWithBoundPort` (crash repro, S50f shape)

- Binds `127.0.0.1:0`, asserts the returned port is an int > 0, then
  calls `server.destroy()`.
- The `assertGreater(port, 0)` is load-bearing: a failed bind returns
  0 and no listener exists, so `destroy()` would be trivially clean —
  the assertion makes the test non-vacuous (it proves a live listener
  existed when `destroy()` ran).
- Pre-fix behavior: SIGABRT (rc=-6) — the same abort as S50f, so this
  test fails loudly (process abort) on unfixed code.

### No-port — `testServerDestroyUnstartedWithoutPort` (S64 shape)

- Same server, no `add_http2_port`, then `destroy()`.
- Pre-fix behavior, stated honestly: rc=0 — the new shutdown-first
  path is exercised with no listeners, pinning that it returns cleanly
  (core publishes the shutdown tag immediately with nothing to wait
  for). It guards the S64 shape against a regression in the new path;
  the bound-port test above is the crashing proof.

### Test validation done this turn (no C-extension build)

- `python3 -m py_compile` on the test file: OK.
- `git diff --check`: clean.
- Import check against the 1.86.0 wheel (`poc-venv` python, stub
  package loader because `tests/__init__.py` needs the `coverage`
  module, which is absent from `poc-venv` — a pre-existing environment
  quirk, not a problem with this file; the repo's own runner provides
  it): the module imports cleanly; both new test methods exist
  alongside the pre-existing `testServerStartShutdown` /
  `testServerUpDown`.
- The `.pyx` change uses only constructs already present in the same
  file (`CompletionQueue(shutdown_cq=True)`,
  `register_completion_queue`, `_c_shutdown`, `poll()`,
  `while not self.is_shutdown` — all copied from `start()` /
  `destroy()`'s started branch); no Cython toolchain is installed in
  this sandbox (`import Cython` fails in both `poc-venv` and system
  python3), so no Cython parse was possible here. No build of the C
  extension was attempted (per task scope).

## 7. Relationship to earlier reports

**No fold target. This pack + diff stand alone; the parent decides
filing.**

### (a) The same core defect was reported twice before — and never fixed

Verified firsthand this turn from the live GitHub API (issue bodies,
comments, timelines — see §8):

- **#14917** (2018-04-03, closed 2019-09-05): "Assertion failure when
  destroying unstarted server after binding a port" — the SAME core
  defect at the C API level (old-form CHECK
  `shutdown_flag || !listeners` at `server.cc:1247`). A commenter
  (mmoanis, 2018-04-07) already diagnosed the shape correctly: "all
  what you need is to call shutdown to free the attached ports" — i.e.
  shutdown-first, the shape this diff implements in the wrapper.
  Closure: closed as a duplicate of #10084, reopened when #10084 was
  closed as its duplicate, then **closed by stale-bot on 2019-09-05
  with no fix PR referenced anywhere in its timeline**. Not fixed —
  the CHECK is still at `server.cc:1841` at HEAD and the wheel still
  aborts.
- **#10084** (2017-03-09, closed 2018-05-15): "Core dump when process
  ends after add_insecure_port() without server.start()" — the same
  defect reached through the PUBLIC Python API of the time
  (`grpc.server(...)` + `add_insecure_port`, process exit → core dump).
  ctiller (2017-07-14): "We don't support destroy without shutdown
  except in the case that no ports have been added. I'm hesitant to
  expand that carve out." mehrdada pointed at #12531 (GC managing
  non-memory resources) as the systemic lesson. Closure: closed as a
  duplicate of #14917. The public path is now guarded upstream (public
  `grpc.Server` stops before destruction), but the cygrpc `destroy()`
  path was never given the same treatment — which is exactly what this
  PR does. The PR body should cite both issues and state plainly that
  the fix is wrapper-level (shutdown-first in `destroy()`), NOT a
  relaxation of core's `Orphan()` contract, so it does not re-litigate
  ctiller's 2017 carve-out objection.
- **#36397** (2024, closed): "gRPC Crashes when destructor of grpc
  server is called" — a DIFFERENT crash (channelz `PerCpu` destructor
  double-free, `abort()` in `free()`), not the `Orphan()` CHECK. Not
  this defect.
- The two historical issues are both CLOSED, so they do not dup-block
  a new PR — but the PR body MUST cite #14917 / #10084, because a
  reviewer searching the CHECK string will find them first and a filing
  that omits them looks like a duplicate report. The distinguishing
  fact: neither was ever fixed (both died by duplicate-ping-pong +
  stale-bot), and this PR fixes the still-live defect at a NEW layer
  (the Python wrapper) rather than re-proposing the core change.

### (b) Neighbours that are NOT folded here

- L959 C01/C03/C10 and L965 S39/S40 destroyed STARTED servers, whose
  `destroy()` path already shuts down first — different branch, no
  overlap with this fix.
- L969-C1/C3/C4/C5 are distinct functions with their own packs
  (`SegregatedCall.next_event`, `PollerCompletionQueue.__cinit__`,
  observability tracer capsule, `_c_request_*_call` typo) — no shared
  fix site with this diff.
- Own open PR #44147 ("[python] Fail AioServer request calls after
  shutdown instead of segfaulting") is the closest own PR by title, but
  it guards the aio server request-call path, not cygrpc
  `Server.destroy()` — no overlap (see §8).

## 8. Dup screen (fresh, this turn, 2026-12-05 ~23:5x PKT)

Fresh GitHub API dup screen run by THIS worker this turn (8
`search/issues` queries via unauthenticated `curl`, raw log
`dup-screens/2026-12-05/l969-c2-dup-screen.log`; own-PR list
`dup-screens/2026-12-05/l969-c2-own-prs.txt`). Verdict: **CLEAN for
C2 — no open upstream issue or PR fixes this defect, and no own open
PR covers this fix site.** (The two historical reports are closed
unfixed — see §7a — so they are context, not a dup-block.)

| # | Query | Total |
|---|-------|-------|
| 1 | `repo:grpc/grpc ShutdownCalled listener_states` | **0** |
| 2 | `repo:grpc/grpc "Server::Orphan"` | **25** |
| 3 | `repo:grpc/grpc destroy unstarted server` | **4** |
| 4 | `repo:grpc/grpc cygrpc Server destroy crash` | **10** |
| 5 | `repo:grpc/grpc is:pr server destroy shutdown` | **242** |
| 6 | `repo:grpc/grpc "grpc_server_destroy" abort` | **8** |
| 7 | `repo:grpc/grpc is:issue destroy server listener shutdown` | **24** |
| 8 | `repo:grpc/grpc author:Subhan1794 is:pr is:open` | **52** |

Totals: **0/25/4/10/242/8/24/52**.

- Q2 closest hits: #43260 (open PR, channelz deregister on destroy —
  different), #43849/#43719/#43877 (server/transport refactors —
  different), #42247 (closed, Channel-close GIL deadlock — different),
  #36397 (closed, channelz destructor crash — different, §7a).
- Q3 hits: #14917 (closed, same core defect, §7a), #42751/#35957/#15539
  (closed PRs, unrelated). Only #14917 matches — closed unfixed.
- Q4 hits: #44147 (open PR, aio request-call-after-shutdown — our own,
  different site), #42247 (closed, Channel close — different), #17258
  (closed, Python server not destroyed during shutdown — different
  lifecycle), #13327 (closed, segfault in cloud libraries — different).
- Q5 (242, broad): top-10 scanned — #43986, #44147, #43260, #43461,
  #43841, #43589, #39003, #42247, #43599, #43711 — none is a
  destroy-unstarted-server fix.
- Q6 hits: #10084 (closed, same defect via 2017 public API, §7a),
  #36397 (closed, different crash), the rest unrelated (leaks, flakes).
  Only #10084 matches — closed unfixed.
- Q7 (24, broad): top-10 scanned — Windows EventEngine leaks, xDS,
  DNS, metadata parsing — none is this defect.
- Q8 own-PR check: **52 open PRs by Subhan1794, all 52 returned,
  zero with "destroy" in the title.** Server-related own PRs scanned:
  #44147 (aio request calls after shutdown), #44143/#44142 (PH2/retry
  server streams), #44140 (Channel.subscribe close thread), #44139
  (subchannel-pool args), #44111 (server_config_fetcher vtable),
  #44101 (MAX_CONCURRENT_STREAMS), #44095 (xDS), #44088 (grpclb).
  None touches `Server.destroy()` / `server.pyx.pxi`'s destroy path.
- Parent must still run a FRESH GitHub API dup screen immediately
  before filing, per the PR-direct rule.

## 9. Master-build re-test status — OWED

- **OWED, not done.** All proof so far (lane legs + this pack's
  reasoning) is on the released grpcio 1.86.0 wheel, not on a master
  build (wheel caveat R-L686-2, parent-owned). C2 has no master-build
  proof.
- No master proof is claimed anywhere in this pack. The two regression
  tests in §6 are the vehicle for that re-test once a master build
  exists (the bound-port test should abort pre-fix and pass post-fix;
  the no-port test asserts clean completion on both).
- Live negative-control runs of the NEW test methods were not done
  this turn: no C-extension build exists in this sandbox and the task
  scope requires only syntax/import checks, which were done (§6). The
  trigger path itself is lane-proven via S50f/S50e (rc=-6 ×2 each,
  plain runs; the S50f/S50g discriminator is in
  `logs/run_follow3_stdout.txt`).
- One honest uncertainty in the fix, to be settled by that re-test:
  the shutdown-first path for a never-started server was verified by
  reading core (`ShutdownAndNotify` / `StopListening` /
  `MaybeFinishShutdown`, §2), not by executing it — if the listener
  destroy-done closure ever failed to fire for a never-started
  listener, the `destroy()` poll loop would hang instead of aborting.
  The mechanism is identical to the started path's, so the risk is
  low, but only a master-build run of the new test proves it.

## 10. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L969-C2.md` (this file).
- **Diff:** `diffs/l969-c2.diff` — 83 lines, 2 files, **+60/−1**,
  SHA256 `6b5029e028571525662597e1fc0d89d3805bc0650de10ddba3ac9379fa8d86f9`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi` (+16/−1; fix,
    lines 233–270) — fixed SHA256
    `36ffb13a6ddb88f9be4a59bee82a9148797a650d8037cce648f406c012fa3d14`
    (pre-fix `676454cabbf3e37f9da2273a8c5db0b8d5800bfe4644f9146358e38d3250ed31`).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (+44/−0; two regression tests) — fixed SHA256
    `62c2283150985a393d061c8365bce51aa659a74329329e12b7b404e9adc99e86`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** both changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix.
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree `grpc/pr-work/l969-c2-verify`, removed afterwards):
  `git apply --check` CLEAN; `git apply` OK and both resulting files
  BYTE-IDENTICAL to the fixed worktree files (`cmp` clean);
  `git apply -R --check` CLEAN; reverse apply OK and the tree returned
  to clean (0 diff lines).
- **Worktree:** `grpc/pr-work/l969-c2` (detached HEAD fork master
  `47536d69f6`, only the 2 fix files modified; sparse-checkout extended
  with `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit`).
- **Line-number correction (firsthand):** the `Orphan()` CHECK is at
  `server.cc:1841` at HEAD `507a9537`, not `:1840` as the task brief
  stated — the lane note's `:1841` is correct. The pack cites `:1841`.
- **Dup screen (firsthand, this turn):** 8 GitHub API queries, totals
  **0/25/4/10/242/8/24/52** — CLEAN. Closest hits #14917 / #10084 are
  the same defect closed UNFIXED (stale-bot / duplicate ping-pong,
  §7a/§8); they are cited context, not a dup-block. Own 52 open PRs
  checked; none covers this fix site.
- **Rules observed:** no PR/issue opened, pushed, or commented on; no
  `git push` of any kind; no crons/schedules; no files deleted; no
  VIRUSBABAA; no live probe run; no liveness check run (wave worker,
  not a self-ping driver).
