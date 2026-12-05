# PR PACK — L947-C1: `Server.register_completion_queue()` after `destroy()` → SIGSEGV (HIGH)

**Status: LIVE-VERIFIED HIGH, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the dup screen recorded below was run by the coordinator
2026-12-05 ~22:2x PKT and is CLEAN, but the parent must re-run it fresh at
filing time. MASTER-BUILD RE-TEST IS OWED — all proof so far is wheel-only
(see "Master-build re-test status"); do NOT claim master proof. The
coordinator/parent files; this worker only drafts (no push, no filing).**

- Candidate: L947-C1 (lane L947, note
  `lanes/L947/L947-rce-python-cext-2-NOTE.md` §1 C1; note SHA-256
  `9b2fe2b9954d7ab876e34add79c5783332a5a5c2b0daac454ce8d78b8e120383`,
  verified firsthand by this worker: `head -374 <note> | sha256sum`
  matches).
- Live PoC: released grpcio 1.86.0 wheel in
  `~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`),
  loopback/UDS only. Harness: `lanes/L947/poc_l947.py` (legs S1, S4),
  runner `lanes/L947/run_l947.py` (fresh subprocess per leg, 2 rounds).
  Evidence: `lanes/L947/logs/s1_r1.log`, `s1_r2.log`, `s4_r1.log`,
  `s4_r2.log`; pins `lanes/L947/pins/S1.txt`, `S4.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master:
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both touched files are
  byte-identical between hunt HEAD and fork master (verified firsthand by
  this worker):
  - `src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi` —
    SHA-256 `676454cabbf3e37f9da2273a8c5db0b8d5800bfe4644f9146358e38d3250ed31`
    at both commits.
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` —
    SHA-256 `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`
    at both commits.
- Fix diff: `diffs/l947-c1.diff` (SHA-256
  `98340ca07d6a0a061afa7b9b5d63ee7c06206e7a01e2294e54c66b7dee2021c5`,
  55 lines, 2 files, +33/−0), generated from a real file edit in
  worktree `pr-work/l947-c1` (detached HEAD `47536d69f6`, fork master);
  `git apply --check` CLEAN and reverse-apply CLEAN on a pristine
  fork-master worktree (verified firsthand by this worker; see
  "Verification footer").

## Proposed PR title

`[Python] Reject register_completion_queue() on a destroyed Server instead of segfaulting`

## Proposed PR body (paste-ready, professional)

### Issue

Calling `Server.register_completion_queue()` after `Server.destroy()`
segfaults the process. `destroy()` frees the C server and sets
`c_server` to NULL, but `register_completion_queue()` passes
`self.c_server` to `grpc_server_register_completion_queue()` with no
NULL check, dereferencing the freed pointer.

The same crash is reachable through `start(backup_queue=True)` after
`destroy()`: `start()` registers its backup shutdown queue by calling
`register_completion_queue()` internally, so it hits the identical
NULL dereference.

### Reproduction (live, released grpcio 1.86.0 wheel)

```python
from grpc._cython import cygrpc

# Leg 1: direct call after destroy
srv = cygrpc.Server((), False)
srv.destroy()
srv.register_completion_queue(cygrpc.CompletionQueue())  # SIGSEGV

# Leg 2: start() with its backup queue after destroy
srv = cygrpc.Server((), False)
srv.destroy()
srv.start(backup_queue=True)  # SIGSEGV
```

Both legs crash with SIGSEGV (return code -11) in two fresh
subprocesses each (r1 = r2). Both pins are identical — same sink:

- `si_addr=0x48`, `rip_off=0x61ed4b` in `cygrpc...so`,
  instruction `48 8b 43 48` (`mov rax,[rbx+0x48]`), i.e. a field load
  through the NULL `c_server`.

### Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi`,
`Server.register_completion_queue()` (:139–146 at HEAD `507a9537`):

```python
def register_completion_queue(
    self, CompletionQueue queue not None):
  if self.is_started:
    raise ValueError("cannot register completion queues after start")
  with nogil:
    grpc_server_register_completion_queue(
        self.c_server, queue.c_completion_queue, NULL)
```

`destroy()` (:233–255) ends with `grpc_server_destroy(self.c_server)`
and `self.c_server = NULL`, but nothing between `destroy()` and this
call re-checks the pointer. Sibling methods already guard the
destroyed state — `request_call()` / `request_registered_call()` raise
`ValueError` when the server is not started or is shutting down, and
`shutdown()` after `destroy()` raises `ValueError` cleanly (verified
live: lane L947 legs S2 and S9) — `register_completion_queue()` is the
one that does not.

### Fix

Add the missing NULL check, matching the `ValueError` idiom the
sibling methods already use:

```python
def register_completion_queue(
    self, CompletionQueue queue not None):
  if self.c_server == NULL:
    raise ValueError("the server has been destroyed")
  if self.is_started:
    raise ValueError("cannot register completion queues after start")
```

The check is placed before the `is_started` check so a destroyed
server reports its true state even if it had previously started. One
guard fixes both triggers: the direct call, and `start()` with
`backup_queue=True`, which reaches the crash only through this method.

Scope note: `start(backup_queue=False)` after `destroy()` still
dereferences NULL in `grpc_server_start()` — that is the L928-C7
trigger (T27), not this one, and is left for the L928-C7 fix (see
"Relationship to earlier reports"). This PR fixes exactly the two
L947-C1 triggers.

### Tests

Two regression tests in
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, next to the existing
`test_next_call_event_after_close`, which guards the same class of
destroyed-object dereference on `Channel`):

- `test_register_completion_queue_after_destroy` — `destroy()` an
  unstarted server, then `register_completion_queue()` must raise
  `ValueError("the server has been destroyed")`.
- `test_start_backup_queue_after_destroy` — `destroy()` an unstarted
  server, then `start(backup_queue=True)` must raise the same
  `ValueError`.

(A regression in either test crashes the test runner rather than
failing the test, as with the existing test above.)

## Issue

`Server.register_completion_queue()` after `Server.destroy()` →
SIGSEGV (rc=-11, ×2 fresh subprocesses). Same sink reached via
`start(backup_queue=True)` after `destroy()` (rc=-11, ×2). Both pins
identical: si_addr=0x48, rip_off `0x61ed4b`, insn `48 8b 43 48`
(`mov rax,[rbx+0x48]` — field load through NULL `c_server`).

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi` —
`Server.register_completion_queue()` (:139–146 at hunt HEAD
`507a9537`) calls `grpc_server_register_completion_queue(self.c_server,
...)` with no NULL check, while `destroy()` (:233–255) frees the C
server and sets `self.c_server = NULL`. `start(backup_queue=True)`
(:156–168) calls `self.register_completion_queue(...)` internally
before `grpc_server_start`, so it funnels into the same dereference —
proven by the byte-identical pin (same si_addr, same rip_off, same
instruction bytes; `pins/S1.txt` vs `pins/S4.txt`).

Sibling-method precedent: `request_call()` / `request_registered_call()`
already raise `ValueError` on a non-started/shutting-down server, and
`shutdown()` after `destroy()` raises `ValueError` cleanly (lane L947
legs S2, S9 — both rc=0, no crash). `register_completion_queue()` is
the unguarded one.

## Impact

Deterministic process crash (SIGSEGV) from pure Python: any code path
that can call `register_completion_queue()` — directly, or via
`start(backup_queue=True)`, which is the DEFAULT (`backup_queue`
defaults to `True`) — on a `cygrpc.Server` whose `destroy()` has
already run kills the whole process. `cygrpc` is the private Cython
API underpinning `grpc.Server`; a destroyed-server use-after-destroy
that crashes instead of raising is a robustness / denial-of-service
defect in the Python extension. No memory-safety exploit beyond the
crash is claimed: the fault is a NULL-pointer field load
(`mov rax,[rbx+0x48]` with rbx=0), not a controlled-pointer
dereference.

## Reproduction (exact commands + observed rc/pins)

Live runtime: released grpcio 1.86.0 wheel,
`~/workspace/bounty-grpc/poc-venv/bin/python`, `grpc.__version__ ==
1.86.0`. Harness `lanes/L947/poc_l947.py` + `run_l947.py` (fresh
subprocess per leg, 2 rounds, 25 s timeout).

```python
# Leg S1 (lanes/L947/poc_l947.py :: s1) — direct trigger
from grpc._cython import cygrpc
srv = cygrpc.Server((), False)
srv.destroy()
print("S1 destroyed, c_server NULL; registering CQ...", flush=True)
srv.register_completion_queue(cygrpc.CompletionQueue())
```

```python
# Leg S4 (lanes/L947/poc_l947.py :: s4) — start() trigger, same sink
from grpc._cython import cygrpc
srv = cygrpc.Server((), False)
srv.destroy()
print("S4 starting destroyed server...", flush=True)
srv.start(backup_queue=True)
```

| Leg | Trigger | r1 | r2 | Pin (ptrace, `lanes/L777/trace_pin`) |
|-----|---------|----|----|--------------------------------------|
| S1 | `register_completion_queue()` after `destroy()` (unstarted server) | -11 (SIGSEGV) | -11 (SIGSEGV) | si_addr=0x48, rip_off `0x61ed4b`, insn `48 8b 43 48` (`pins/S1.txt`) |
| S4 | `start(backup_queue=True)` after `destroy()` (unstarted server) | -11 (SIGSEGV) | -11 (SIGSEGV) | si_addr=0x48, rip_off `0x61ed4b`, insn `48 8b 43 48` (`pins/S4.txt`) — byte-identical to S1 |

Logs: `lanes/L947/logs/s1_r1.log`, `s1_r2.log`, `s4_r1.log`,
`s4_r2.log` (each ends at the print line above — the process died on
the next call; the runner records rc=-11).

Controls (same lane, no crash): S2 `request_call` after destroy of a
started server → clean `ValueError`; S9 `shutdown` after destroy of an
unstarted server → clean `ValueError`; S3 `add_http2_port` with a fresh
`ServerCredentials` → core rejects gracefully, rc=0.

## Fix (exact files + lines)

Worktree `pr-work/l947-c1`, detached HEAD fork master `47536d69f6`.
Diff `diffs/l947-c1.diff` (+33/−0, 2 files), generated from a real
file edit (never hand-written).

1. `src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi`,
   `Server.register_completion_queue()` (:139–146, +2 lines):

```diff
   def register_completion_queue(
       self, CompletionQueue queue not None):
+    if self.c_server == NULL:
+      raise ValueError("the server has been destroyed")
     if self.is_started:
       raise ValueError("cannot register completion queues after start")
```

   The guard uses the exact `self.c_server == NULL` idiom already
   used in `destroy()` and `__dealloc__` in the same file, and the
   `ValueError` idiom the sibling methods already use. It is placed
   before the `is_started` check so a destroyed server reports its
   true state even if it had previously started. It also covers the
   `grpc_server_create()`-returns-NULL path (`__cinit__` leaves
   `c_server` NULL), which previously would have crashed the same way.
   No other method is touched: this diff fixes exactly the two L947-C1
   triggers and nothing else, so it can be filed standalone.
   `start(backup_queue=False)` after `destroy()` is NOT fixed by this
   diff (it crashes in `grpc_server_start(NULL)` — L928-C7 T27; see
   "Relationship to earlier reports").

2. `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
   `TypeSmokeTest` (+31 lines, after
   `test_next_call_event_after_close`): two regression tests,
   `test_register_completion_queue_after_destroy` and
   `test_start_backup_queue_after_destroy`, each asserting
   `ValueError("the server has been destroyed")` on a destroyed
   unstarted server. Both mirror the lane's S1/S4 legs exactly
   (`cygrpc.Server((), False)` + `destroy()`).

## Tests

- New regression tests (in the diff, listed above):
  `test_register_completion_queue_after_destroy`,
  `test_start_backup_queue_after_destroy` — both in
  `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
  `TypeSmokeTest`.
- Existing tests in the same class that exercise the neighbouring
  paths and must keep passing: `testServerUpDown`,
  `testServerStartNoExplicitShutdown`, `testServerStartShutdown`,
  `test_next_call_event_after_close`.
- Checks actually run by this worker (no C-extension build):
  - `python3 -m py_compile` on the touched Python test file: OK
    (both in the worktree and after applying the diff to a pristine
    fork-master checkout).
  - The `.pyx.pxi` change could NOT be Cython-parsed here — no Cython
    is installed in the sandbox (`poc-venv` and system Python both
    lack it; no `cython` binary). The change is a 2-line guard using
    the file's own existing `self.c_server == NULL` idiom, verified by
    diff review; a Cython compile must happen in CI / at filing-time
    verification.
  - The new tests were NOT executed (they need a built `cygrpc`
    extension; no build was run, per the task). They are asserted to
    match the lane's live S1/S4 legs by construction.
- No other test files touched. No existing test is modified.

## Relationship to earlier reports (L928-C7 family; why this is a new trigger)

**Same family, new trigger — shared-site evidence:**

- L928-C7 (`lanes/L928/L928-rce-python-cext-1-NOTE.md` §1 C7,
  VERIFIED HIGH) is "Server methods after destroy → SIGSEGV": the
  same class (a `Server` method dereferencing `c_server` after
  `destroy()` sets it to NULL), the same file
  (`server.pyx.pxi`), the same fix shape (NULL check → `ValueError`).
- L928-C7 probed and crashed THREE methods: `register_method` (T25),
  `add_http2_port` (T26), and `start(backup_queue=False)` (T27).
  It did NOT probe `register_completion_queue()` — L947 §1 C1 states
  this explicitly ("this method was not probed there"), and the L928
  note's method list confirms it.
- L947-C1 crashes TWO methods L928-C7 never touched:
  (a) `register_completion_queue()` directly (S1), and
  (b) `start(backup_queue=True)` (S4) — which reaches the crash ONLY
  through `register_completion_queue()` (its internal call), with a
  pin byte-identical to S1's, proving the shared sink. L928-C7's T27
  used `backup_queue=False`, which bypasses `register_completion_queue`
  and crashes later in `grpc_server_start(NULL)` — a different sink
  in the same method.
- So the defect class and the file are shared, but the trigger methods
  and the fix site (`register_completion_queue`) are new. The L928-C7
  fix (guards on `register_method` / `add_http2_port` / `start`) would
  NOT have fixed S1, and would only have fixed S4 incidentally if its
  `start()` guard ran first. Conversely, this diff does NOT fix
  L928-C7's T25/T26/T27.

**Fold vs separate — evidence for the parent's filing-time decision
(this worker does NOT decide):**

- Option A — FOLD into the L928-C7 fix: one PR guarding all four
  methods (`register_method`, `add_http2_port`, `start`,
  `register_completion_queue`) with the same NULL check. Pros: one
  review, one "Server methods after destroy" story, no two PRs
  touching adjacent lines of `start()`/`register_completion_queue()`.
  Cons: the L928-C7 fix does not exist yet as a pack or diff on disk
  — this worker checked `~/workspace/bounty-grpc/PR-PACK*` and
  `diffs/` on 2026-12-05 ~22:3x PKT and found NO L928-C7 pack or diff,
  and none of our open PRs covers it (see "Dup screen") — so a fold
  means building the L928-C7 fix at filing time and combining it with
  this diff, and the combined PR would need a fresh dup screen over
  both findings.
- Option B — SEPARATE PR from this diff as-is: file L947-C1 standalone
  (this pack + `diffs/l947-c1.diff`), and file L928-C7 separately
  later. Pros: this diff is already complete, minimal (+2 fix lines),
  and cleanly separable — it touches only `register_completion_queue()`
  plus its two tests; it cannot conflict with a later L928-C7 PR
  except for one adjacent-line context in `start()` (none — this diff
  does not touch `start()` at all). Cons: two PRs for one defect
  family; a reviewer may ask why they were not combined.
- Either way, the PR body must cite the family: if filed separately,
  it should say "same family as the `Server`-after-`destroy` crashes
  (register_method / add_http2_port / start), new trigger method";
  if folded, the body covers all four methods and both findings'
  legs. The standalone diff in this pack is valid under EITHER
  decision — the fold only adds the three L928-C7 guards around it.

## Dup screen

Fresh screen run BY THE COORDINATOR, 2026-12-05 ~22:2x PKT, 10 MCP
`search_issues` queries (this worker did not re-run it; the totals
below are as reported by the coordinator and recorded here verbatim).
Result: **CLEAN — no matching issue or fix PR found.**

- C1 query (the finding's own search): total **51** issues. Closest
  hits, all non-matching:
  - #30032 (closed, 2022) — C++ libuv combiner crash, not this defect.
  - #25662 — Ruby segfault in Test, not this defect.
  - #24850 / #37586 — C++ CompletionQueue crashes, not the Python
    `Server.register_completion_queue()` NULL deref.
- PR-scoped query: total **7**. Our own open PRs #44112, #44115,
  #44110 (different fix sites) + closed #42247, #20805 — no matching
  fix PR.
- No open PR of ours covers L928-C7 either (L928-C7 has no pack or
  diff on disk; see "Relationship to earlier reports"), so there is no
  in-flight PR this filing would duplicate.
- Per the PR-direct rule, a FRESH GitHub API dup screen must still be
  run immediately before filing.

## Master-build re-test status

**OWED — NOT DONE. All proof so far is wheel-only.**

- Every crash leg (S1, S4) was reproduced live on the released
  grpcio 1.86.0 wheel only (`poc-venv`, `grpc.__version__ ==
  1.86.0`). No master build exists for this finding, and no leg has
  been re-run against a master-built `cygrpc`.
- Wheel caveat R-L686-2 (parent-owned) applies: the wheel may differ
  from master at the fix site. Mitigating facts, all verified
  firsthand by this worker: the fix site `server.pyx.pxi` is
  byte-identical between hunt HEAD `507a9537` and fork master
  `47536d69` (SHA-256 `676454ca...`, see header), and
  `register_completion_queue()` at fork master still contains the
  unguarded `grpc_server_register_completion_queue(self.c_server, ...)`
  call — the vulnerable code is present at master, not wheel-only.
  That is source-level confirmation only, NOT a live master crash.
- Do NOT claim master proof at filing time until a master-build
  re-test (S1 + S4 legs against a locally built server) passes.
  The new regression tests in this diff are the natural vehicle for
  that re-test once a master build exists.

## Verification footer (this worker, firsthand)

- Worktree: `~/workspace/bounty-grpc/pr-work/l947-c1`, detached HEAD
  fork master `47536d69f640e3cab2fd79eb67800537db9cb51c` (clean before
  edit; sparse-checkout extended with
  `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit/_cython`, following the
  l947-c8 / l777-c2 convention).
- Byte-identity hunt HEAD ↔ fork master (both touched files): YES
  (SHAs in the header).
- Diff: `~/workspace/bounty-grpc/diffs/l947-c1.diff` — SHA-256
  `98340ca07d6a0a061afa7b9b5d63ee7c06206e7a01e2294e54c66b7dee2021c5`,
  55 lines, 2 files, +33/−0. Generated by `git diff` from the real
  file edit in the worktree; the saved file was re-diffed and
  confirmed byte-identical to the worktree diff.
- `git apply --check`: CLEAN on a pristine fork-master worktree
  (`pr-work/l947-c1-check-pristine`, detached HEAD `47536d69f6`).
  Applied there: OK (2 files, +33/−0); `py_compile` on the test file
  after apply: OK; guard line present at `server.pyx.pxi:142`.
- Reverse-apply: `git apply --check -R`: CLEAN; `git apply -R`: OK;
  pristine worktree returned to clean (empty status). The
  check-pristine worktree was then removed with `git worktree remove
  --force`.
- `python3 -m py_compile
  src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`: OK (in
  the worktree and after apply). Cython parse of the `.pyx.pxi`: NOT
  POSSIBLE here (no Cython installed); see "Tests".
- Note SHA re-verified: `head -374
  lanes/L947/L947-rce-python-cext-2-NOTE.md | sha256sum` =
  `9b2fe2b9954d7ab876e34add79c5783332a5a5c2b0daac454ce8d78b8e120383`
  (matches the note's own footer).
- No PR/issue opened, filed, or commented on; no `git push` of any
  kind; no crons created; no files deleted; no VIRUSBABAA use. No live
  probe/model run was made by this worker (no gate needed — no live
  legs run; all evidence is the lane's, re-verified from disk).
- Residuals for the parent: (1) master-build re-test owed (S1+S4
  against a master-built cygrpc); (2) fresh GitHub API dup screen
  immediately before filing; (3) fold-vs-separate decision for
  L928-C7 (evidence above, decision is the parent's); (4) Cython
  compile of the `.pyx.pxi` change must happen in CI / at
  filing-time verification, since it could not be done in this
  sandbox.
