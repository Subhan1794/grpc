# PR PACK — L965-C3: `Server.register_method()` after `destroy()` → SIGSEGV (HIGH)

**Status: LIVE-VERIFIED HIGH, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the dup screen recorded below was run by the coordinator
2026-12-05 ~23:0x PKT and is CLEAN, but the parent must re-run it fresh at
filing time. MASTER-BUILD RE-TEST IS OWED — all proof so far is wheel-only
(see "Master-build re-test status"); do NOT claim master proof. The
coordinator/parent files; this worker only drafts (no push, no filing).**

**CORRECTION — READ FIRST (verified firsthand by this worker against the
L928 note, its PoC, and its logs): L965-C3 is NOT a new trigger method.
L928-C7 already crashed `Server.register_method()` after `destroy()` as leg
T25 (`Server((), False)` + `destroy()` + `register_method("/x")`, rc=-11 ×2,
`lanes/L928/logs/T25.log` R1=R2=-11), and L928-C7's stated fix shape already
prescribes the NULL check in `register_method`. L965 leg S31 is a re-probe
of T25 (same construction, different method string); only S38 (destroy of a
STARTED server, then `register_method`) is a leg variant L928 did not probe.
The L965 note's §1 C3 "Overlap: NONE" claim is wrong on this point. This
diff therefore implements the `register_method` third of the L928-C7 fix —
it is distinct from L947-C1 (different method, different core sink, no
shared code path), so it stands separate from L947-C1 as the task directs,
but the parent must decide at filing time whether to file it standalone or
fold it with the T26 (`add_http2_port`) + T27 (`start(backup_queue=False)`)
guards into one L928-C7 PR (see "Relationship to earlier reports"). This
worker does NOT decide. No L928-C7 pack or diff exists on disk (verified
2026-12-05 ~23:1x PKT), so there is no in-flight L928-C7 PR this filing
would duplicate.**

- Candidate: L965-C3 (lane L965, note
  `lanes/L965/L965-rce-python-cext-4-NOTE.md` §1 C3; note SHA-256
  `be005e1ec5ec9cf15d46b61194f70435511e846d22e69e57f0032a77b25331cb`,
  verified firsthand by this worker: `head -423 <note> | sha256sum`
  matches).
- Live PoC: released grpcio 1.86.0 wheel in
  `~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`),
  loopback/UDS only. Harness: `lanes/L965/poc_l965.py` (legs S31, S38),
  runner `lanes/L965/run_l965.py` (fresh subprocess per leg, 2 rounds).
  Evidence: `lanes/L965/logs/s31_r1.log`, `s31_r2.log`, `s38_r1.log`,
  `s38_r2.log`; pin `lanes/L965/pins/S31-pin.txt`.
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
- Fix diff: `diffs/l965-c3.diff` (SHA-256
  `e6045ed74b471cfaa699b6b7750b02e2ec56377ea256f98d0369429912d9937d`,
  55 lines, 2 files, +33/−0), generated from a real file edit in
  worktree `worktrees/l965-c3` (detached HEAD `47536d69f6`, fork master);
  `git apply --check` CLEAN and reverse-apply CLEAN on a pristine
  fork-master worktree (verified firsthand by this worker; see
  "Verification footer").

## Proposed PR title

`[Python] Reject register_method() on a destroyed Server instead of segfaulting`

## Proposed PR body (paste-ready, professional)

### Issue

Calling `Server.register_method()` after `Server.destroy()` segfaults the
process. `destroy()` frees the C server and sets `c_server` to NULL, but
`register_method()` passes `self.c_server` to
`grpc_server_register_method()` (via `RegisteredMethod`) with no NULL
check, dereferencing the freed pointer.

### Reproduction (live, released grpcio 1.86.0 wheel)

```python
from grpc._cython import cygrpc

# Leg 1: destroy an unstarted server, then register a method
srv = cygrpc.Server((), False)
srv.destroy()
srv.register_method("/t/M")  # SIGSEGV

# Leg 2: destroy a STARTED server, then register a method
srv = cygrpc.Server((), False)
srv.add_http2_port(b"127.0.0.1:0")
srv.start(backup_queue=True)
srv.destroy()
srv.register_method("/t/N")  # SIGSEGV
```

Both legs crash with SIGSEGV (return code -11) in two fresh
subprocesses each (r1 = r2). Pin for leg 1: `si_addr=0x78`,
`rip_off=0x61dfd1` in `cygrpc...so`, instruction `80 7f 78 00`
(`cmp byte ptr [rdi+0x78],0`, rdi=0), i.e. a field check through the
NULL `c_server`.

### Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi`,
`Server.register_method()` (:148–154 at HEAD `507a9537`):

```python
def register_method(self, str fully_qualified_method):
  method_bytes = str_to_bytes(fully_qualified_method)
  if method_bytes in self.registered_methods.keys():
    # Ignore already registered method
    return
  cdef RegisteredMethod registered_method = RegisteredMethod(method_bytes, <uintptr_t>self.c_server)
  self.registered_methods[method_bytes] = registered_method
```

`RegisteredMethod.__cinit__` (:16–28) casts that integer back to a
`grpc_server*` and calls `grpc_server_register_method(c_server, ...)`
with no NULL check, and the core function dereferences the NULL server.
`destroy()` (:233–255) ends with `grpc_server_destroy(self.c_server)`
and `self.c_server = NULL`, but nothing between `destroy()` and this
call re-checks the pointer. Sibling methods already guard the
destroyed state — `request_call()` / `request_registered_call()` raise
`ValueError` when the server is not started or is shutting down, and
`shutdown()` after `destroy()` returns cleanly (verified live: lane
L965 legs S36, S37, S39) — `register_method()` is the one that does
not.

### Fix

Add the missing NULL check, matching the `ValueError` idiom the
sibling methods already use (and the one already used for
`register_completion_queue()`):

```python
def register_method(self, str fully_qualified_method):
  if self.c_server == NULL:
    raise ValueError("the server has been destroyed")
  method_bytes = str_to_bytes(fully_qualified_method)
  ...
```

The check is placed first, before the already-registered early return,
so a destroyed server reports its true state even for a method that was
registered before destruction. It also covers the
`grpc_server_create()`-returns-NULL path (`__cinit__` leaves
`c_server` NULL), which previously would have crashed the same way.

### Tests

Two regression tests in
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, next to the existing
`test_next_call_event_after_close`, which guards the same class of
destroyed-object dereference on `Channel`):

- `test_register_method_after_destroy_unstarted` — `destroy()` an
  unstarted server, then `register_method()` must raise
  `ValueError("the server has been destroyed")`.
- `test_register_method_after_destroy_started` — `start()` a server,
  then `destroy()` it, then `register_method()` must raise the same
  `ValueError`.

(A regression in either test crashes the test runner rather than
failing the test, as with the existing test above.)

## Issue

`Server.register_method()` after `Server.destroy()` → SIGSEGV (rc=-11,
×2 fresh subprocesses, on both an unstarted and a started server).
Pin: si_addr=0x78, rip_off `0x61dfd1`, insn `80 7f 78 00`
(`cmp byte ptr [rdi+0x78],0` — field check through NULL `c_server`).

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi` —
`Server.register_method()` (:148–154 at hunt HEAD `507a9537`) builds
`RegisteredMethod(method_bytes, <uintptr_t>self.c_server)` with no NULL
check. `RegisteredMethod.__cinit__` (:16–28) casts the integer back to
`grpc_server*` and calls `grpc_server_register_method(c_server, ...)`
under `nogil`, and core dereferences the NULL server
(`cmp byte ptr [rdi+0x78],0` with rdi=0). `destroy()` (:233–255) frees
the C server and sets `self.c_server = NULL`.

Sibling-method precedent: `request_call()` / `request_registered_call()`
already raise `ValueError` on a non-started/shutting-down server
(:77, :89), and `shutdown()` after `destroy()` returns cleanly (lane
L965 legs S36, S37, S39 — all rc=0, no crash). `register_method()` is
the unguarded one. The guard also covers the
`grpc_server_create()`-returns-NULL path (`__cinit__` :53 leaves
`c_server` NULL).

## Impact

Deterministic process crash (SIGSEGV) from pure Python: any code path
that can call `register_method()` on a `cygrpc.Server` whose
`destroy()` has already run kills the whole process — whether the
server was never started or was started and then destroyed. `cygrpc`
is the private Cython API underpinning `grpc.Server`; a
destroyed-server use-after-destroy that crashes instead of raising is
a robustness / denial-of-service defect in the Python extension. No
memory-safety exploit beyond the crash is claimed: the fault is a NULL
pointer field check (`cmp byte ptr [rdi+0x78],0` with rdi=0), not a
controlled-pointer dereference.

## Reproduction (exact commands + observed rc/pins)

Live runtime: released grpcio 1.86.0 wheel,
`~/workspace/bounty-grpc/poc-venv/bin/python`, `grpc.__version__ ==
1.86.0`. Harness `lanes/L965/poc_l965.py` + `run_l965.py` (fresh
subprocess per leg, 2 rounds, 25 s timeout).

```python
# Leg S31 (lanes/L965/poc_l965.py :: s31) — unstarted server
from grpc._cython import cygrpc
srv = cygrpc.Server((), False)
srv.destroy()
print("S31 destroyed unstarted server; register_method...", flush=True)
srv.register_method("/t/M")
```

```python
# Leg S38 (lanes/L965/poc_l965.py :: s38) — started server
from grpc._cython import cygrpc
srv = cygrpc.Server((), False)
srv.add_http2_port(b"127.0.0.1:0")
srv.start(backup_queue=True)
srv.destroy()
print("S38 destroyed started server; register_method then request...", flush=True)
srv.register_method("/t/N")
```

| Leg | Trigger | r1 | r2 | Pin (ptrace, `lanes/L777/trace_pin`) |
|-----|---------|----|----|--------------------------------------|
| S31 | `register_method()` after `destroy()` (unstarted server) | -11 (SIGSEGV) | -11 (SIGSEGV) | si_addr=0x78, rip_off `0x61dfd1`, insn `80 7f 78 00` (`cmp byte ptr [rdi+0x78],0`, rdi=0) (`pins/S31-pin.txt`) |
| S38 | `register_method()` after `destroy()` (STARTED server — `add_http2_port` + `start(backup_queue=True)` first) | -11 (SIGSEGV) | -11 (SIGSEGV) | crash is at `register_method`, before any `request_*` call (no separate pin file; S31's pin covers the sink) |

Logs: `lanes/L965/logs/s31_r1.log`, `s31_r2.log`, `s38_r1.log`,
`s38_r2.log` (each ends at the print line above — the process died on
the next call; the runner records rc=-11).

Controls (same lane, no crash): S36 `request_call` after destroy of an
unstarted server → clean `ValueError` rc=0 ×2; S37
`request_registered_call` after destroy of a started server → clean
`ValueError` rc=0 ×2; S39 `shutdown` after destroy → clean return rc=0
×2; S40 double `destroy()` rc=0 ×2.

## Fix (exact files + lines)

Worktree `worktrees/l965-c3`, detached HEAD fork master `47536d69f6`.
Diff `diffs/l965-c3.diff` (+33/−0, 2 files), generated from a real
file edit (never hand-written).

1. `src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi`,
   `Server.register_method()` (:148–154, +2 lines):

```diff
   def register_method(self, str fully_qualified_method):
+    if self.c_server == NULL:
+      raise ValueError("the server has been destroyed")
     method_bytes = str_to_bytes(fully_qualified_method)
     if method_bytes in self.registered_methods.keys():
       # Ignore already registered method
       return
```

   The guard uses the exact `self.c_server == NULL` idiom already
   used in `destroy()` and `__dealloc__` in the same file, and the
   `ValueError("the server has been destroyed")` message already used
   by the L947-C1 `register_completion_queue()` guard, so all
   destroyed-server guards in this file speak with one message. It is
   placed before the already-registered early return so a destroyed
   server reports its true state even for a method registered before
   destruction (previously that path silently returned; the
   registration is meaningless on a destroyed server). It also covers
   the `grpc_server_create()`-returns-NULL path (`__cinit__` leaves
   `c_server` NULL), which previously would have crashed the same way.
   No other method is touched: this diff fixes exactly the two L965-C3
   legs and nothing else, so it can be filed standalone.
   `start(backup_queue=False)` after `destroy()` is NOT fixed by this
   diff (it crashes in `grpc_server_start(NULL)` — L928-C7 T27 / L965-C4;
   see "Relationship to earlier reports").

2. `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
   `TypeSmokeTest` (+31 lines, after
   `test_next_call_event_after_close`): two regression tests,
   `test_register_method_after_destroy_unstarted` and
   `test_register_method_after_destroy_started`, each asserting
   `ValueError("the server has been destroyed")`. Both mirror the
   lane's S31/S38 legs exactly (`cygrpc.Server((), False)` +
   `destroy()`; the started variant adds `add_http2_port(b"127.0.0.1:0")`
   + `start(backup_queue=True)` first, as in S38).

## Tests

- New regression tests (in the diff, listed above):
  `test_register_method_after_destroy_unstarted`,
  `test_register_method_after_destroy_started` — both in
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
    match the lane's live S31/S38 legs by construction.
- No other test files touched. No existing test is modified.

## Relationship to earlier reports (L928-C7 family; why this is separate from L947-C1 but NOT new vs L928-C7)

**Versus L947-C1 — same family, DISTINCT function and fix site (separate PR):**

- L947-C1 (`lanes/L947/L947-rce-python-cext-2-NOTE.md` §1 C1,
  VERIFIED HIGH) is `Server.register_completion_queue()` after
  `destroy()` (:139–146), plus `start(backup_queue=True)` which reaches
  the crash only through that method. Its pin is si_addr=0x48,
  rip_off `0x61ed4b`, insn `48 8b 43 48` — a different core sink
  (`grpc_server_register_completion_queue`) from this finding's
  `grpc_server_register_method` (si_addr=0x78, rip_off `0x61dfd1`).
- `register_method()` never calls `register_completion_queue()`, and
  `register_completion_queue()` never calls `register_method()` — there
  is no shared code path. A fix in `register_completion_queue()` does
  NOT cover `register_method()`, and this diff does NOT fix L947-C1.
  The two findings need guards in two different methods, so they are
  two PRs. No parent decision to fold them has been given, and this
  worker does not fold them.

**Versus L928-C7 — CORRECTION: same trigger, same fix site (this diff IS the L928-C7 T25 fix):**

- L928-C7 (`lanes/L928/L928-rce-python-cext-1-NOTE.md` §1 C7,
  VERIFIED HIGH) is "Server methods after destroy → SIGSEGV": the same
  class (a `Server` method dereferencing `c_server` after `destroy()`
  sets it to NULL), the same file (`server.pyx.pxi`), the same fix
  shape (NULL check → `ValueError`).
- L928-C7 probed and crashed THREE methods: `register_method` (T25),
  `add_http2_port` (T26), and `start(backup_queue=False)` (T27). T25 is
  `cygrpc.Server((), False)` + `destroy()` + `register_method("/x")`
  (`lanes/L928/poc_l928.py :: t25`), rc=-11 ×2
  (`lanes/L928/logs/T25.log`, R1=R2=-11) — the identical trigger to
  L965 S31, which differs only in the method string (`"/t/M"` vs
  `"/x"`). The L928 note states T25 goes through
  `RegisteredMethod(method, 0)`, the same sink as L965-C3.
- What L965 adds over T25: leg S38 — `register_method()` after
  destroying a STARTED server (`add_http2_port` + `start()` first).
  L928's T25 used an unstarted server only, so S38 is a genuinely new
  leg variant, and S31 re-confirms T25 live on the 1.86.0 wheel with a
  pin (L928 recorded no pin for T25).
- The L965 note's §1 C3 "Overlap: NONE" claim is therefore wrong with
  respect to L928-C7 T25. This worker verified the L928 note, PoC, and
  logs firsthand; the overlap is real and is recorded here rather than
  papered over.
- No L928-C7 pack or diff exists on disk (this worker checked
  `PR-PACK-L928*` and `diffs/*928*` on 2026-12-05 ~23:1x PKT — none
  found), and no open PR of ours covers it (coordinator dup screen
  CLEAN), so there is no in-flight PR this filing would duplicate.

**Fold vs separate — evidence for the parent's filing-time decision
(this worker does NOT decide):**

- Option A — FILE this diff standalone as the
  `register_method()`-after-`destroy` fix (L965-C3 / L928-C7 T25).
  Pros: this diff is already complete, minimal (+2 fix lines), and
  cleanly separable — it touches only `register_method()` plus its two
  tests; it cannot conflict with a later T26/T27 PR except for
  adjacent-line context in `server.pyx.pxi` (none — this diff touches
  only lines 148–150). Cons: a reviewer may ask why the sibling
  `add_http2_port` / `start` guards were not included, since L928-C7
  named all three methods together.
- Option B — FOLD with the T26 (`add_http2_port`) + T27
  (`start(backup_queue=False)`) guards into one L928-C7 PR. Pros: one
  review, one "Server methods after destroy" story, matches the
  L928-C7 finding as originally scoped. Cons: the T26/T27 guards do
  not exist yet as a pack or diff on disk — they must be built at
  filing time (the L965-C4 `start(backup_queue=False)` leg S32 is a
  live re-probe of T27, but `add_http2_port` after destroy has no
  L965 re-probe), and the combined PR would need a fresh dup screen
  over all three methods.
- Either way, the PR body must NOT claim `register_method` after
  destroy is a newly discovered trigger: L928-C7 T25 is the earlier
  internal report of the same trigger. The standalone diff in this
  pack is valid under EITHER decision — the fold only adds the two
  sibling guards around it.

**Versus L928-C2 — same core sink function, different entry (separate fix):**

- L928-C2 is `cygrpc.RegisteredMethod(method, <any int>)` — a hostile
  int passed directly to `RegisteredMethod.__cinit__`, crashing in the
  same `grpc_server_register_method` call. Its fix is to validate the
  int / take the owning `Server` object. This finding passes NULL via
  a destroyed `Server`; its fix is the NULL check in
  `register_method()`. Fixing one does not fix the other.

**Versus L965-C4 — same file, distinct method (separate pack):**

- L965-C4 is `start(backup_queue=False)` after `destroy()`, crashing
  in `grpc_server_start(NULL)` (pin si_addr=0x50, rip_off `0x617a01`)
  — a different method and a different core sink from this finding.
  This diff does not fix it.

## Dup screen

Fresh screen run BY THE COORDINATOR, 2026-12-05 ~23:0x PKT, 10 MCP
`search_issues` queries (this worker did not re-run it; the totals
below are as reported by the coordinator and recorded here verbatim).
Result: **CLEAN — no matching issue or fix PR found.**

- 10 queries, totals **181 / 10 / 17 / 220 / 13 / 0 / 9 / 0 / 0 / 2**.
  Closest hits checked, neither matches:
  - #35944 — checked, does not match.
  - #40142 — checked, does not match.
- PR-scoped queries: totals **0 / 0 / 2** — no matching fix PR.
- No open PR of ours covers L928-C7 either (L928-C7 has no pack or
  diff on disk; see "Relationship to earlier reports"), so there is no
  in-flight PR this filing would duplicate.
- Per the PR-direct rule, a FRESH GitHub API dup screen must still be
  run immediately before filing.

## Master-build re-test status

**OWED — NOT DONE. All proof so far is wheel-only.**

- Every crash leg (S31, S38) was reproduced live on the released
  grpcio 1.86.0 wheel only (`poc-venv`, `grpc.__version__ ==
  1.86.0`). No master build exists for this finding, and no leg has
  been re-run against a master-built `cygrpc`.
- Wheel caveat R-L686-2 (parent-owned) applies: the wheel may differ
  from master at the fix site. Mitigating facts, all verified
  firsthand by this worker: the fix site `server.pyx.pxi` is
  byte-identical between hunt HEAD `507a9537` and fork master
  `47536d69` (SHA-256 `676454ca...`, see header), and
  `register_method()` at fork master still contains the unguarded
  `RegisteredMethod(method_bytes, <uintptr_t>self.c_server)` call —
  the vulnerable code is present at master, not wheel-only.
  That is source-level confirmation only, NOT a live master crash.
- Do NOT claim master proof at filing time until a master-build
  re-test (S31 + S38 legs against a locally built server) passes.
  The new regression tests in this diff are the natural vehicle for
  that re-test once a master build exists.

## Verification footer (this worker, firsthand)

- Worktree: `~/workspace/bounty-grpc/worktrees/l965-c3`, detached HEAD
  fork master `47536d69f640e3cab2fd79eb67800537db9cb51c` (clean before
  edit; sparse-checkout covering
  `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit/_cython`, following the l965-c6
  convention).
- Byte-identity hunt HEAD ↔ fork master (both touched files): YES
  (SHAs in the header; re-checked inside the worktree itself before
  editing).
- Diff: `~/workspace/bounty-grpc/diffs/l965-c3.diff` — SHA-256
  `e6045ed74b471cfaa699b6b7750b02e2ec56377ea256f98d0369429912d9937d`,
  55 lines, 2 files, +33/−0. Generated by `git diff` from the real
  file edit in the worktree; the saved file was re-diffed and
  confirmed byte-identical to the worktree diff.
- `git apply --check`: CLEAN on a pristine fork-master worktree
  (`worktrees/l965-c3-verify`, detached HEAD `47536d69f6`).
  Applied there: OK (2 files, +33/−0); `py_compile` on the test file
  after apply: OK; guard line present at `server.pyx.pxi:149`
  (line 260 is the pre-existing `destroy()` NULL check).
- Reverse-apply: `git apply --check -R`: CLEAN; `git apply -R`: OK;
  pristine worktree returned to clean (empty status). The
  check-pristine worktree was then removed with `git worktree remove
  --force`.
- `python3 -m py_compile
  src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`: OK (in
  the worktree and after apply). Cython parse of the `.pyx.pxi`: NOT
  POSSIBLE here (no Cython installed); see "Tests".
- Note SHA re-verified: `head -423
  lanes/L965/L965-rce-python-cext-4-NOTE.md | sha256sum` =
  `be005e1ec5ec9cf15d46b61194f70435511e846d22e69e57f0032a77b25331cb`
  (matches the note's own footer and the task-given SHA).
- L928-C7 T25 overlap verified firsthand (not from the L965 note
  alone): `lanes/L928/L928-rce-python-cext-1-NOTE.md` §1 C7
  ("T25 `register_method(\"/x\")` after destroy rc=-11"),
  `lanes/L928/poc_l928.py :: t25` (identical construction to S31),
  `lanes/L928/logs/T25.log` (R1=R2 rc=-11). L965 S31 pin
  (`pins/S31-pin.txt`: si_addr=0x78, rip_off `0x61dfd1`) re-checked
  from disk.
- No PR/issue opened, filed, or commented on; no `git push` of any
  kind; no crons created; no files deleted; no VIRUSBABAA use. No live
  probe/model run was made by this worker (no gate needed — no live
  legs run; all evidence is the lanes', re-verified from disk).
  The hunt checkout at `~/workspace/bounty-grpc/grpc` was NOT touched
  (still the diverged line `bf2b94b0`).
- Residuals for the parent: (1) master-build re-test owed (S31+S38
  against a master-built cygrpc); (2) fresh GitHub API dup screen
  immediately before filing; (3) fold-vs-separate decision for
  L928-C7 T26/T27 (evidence above, decision is the parent's) — and
  note the pack must not present `register_method` after destroy as
  newly discovered, since L928-C7 T25 is the earlier internal report
  of the same trigger; (4) Cython compile of the `.pyx.pxi` change
  must happen in CI / at filing-time verification, since it could not
  be done in this sandbox.
