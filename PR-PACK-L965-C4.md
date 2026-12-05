# PR PACK — L965-C4: `Server.start(backup_queue=False)` after `destroy()` → SIGSEGV (HIGH)

**Status: LIVE-VERIFIED HIGH, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the dup screen recorded below was run by the coordinator
2026-12-05 ~23:0x PKT and is CLEAN, but the parent must re-run it fresh at
filing time. MASTER-BUILD RE-TEST IS OWED — all proof so far is wheel-only
(see "Master-build re-test status"); do NOT claim master proof. The
coordinator/parent files; this worker only drafts (no push, no filing).**

**DISCRIMINATOR (load-bearing, read first): leg S32
`start(backup_queue=False)` after `destroy()` is THIS finding — it crashes
in `grpc_server_start(NULL)`. Leg S33 `start(backup_queue=True)` after
`destroy()` is L947-C1's sink (`register_completion_queue` on NULL server)
— NOT this one. A fix in `register_completion_queue` alone does NOT cover
the `backup_queue=False` path. This pack's guard sits at the top of
`start()` itself, so it covers BOTH paths (see "Fix").**

**CORRECTION TO THE LANE NOTE (verified firsthand by this worker): the
lane note §1 C4 says "Overlap: NONE — new method". That is true only
against L947-C1. Against L928-C7 it is NOT new: L928-C7 leg T27 is the
byte-identical trigger (`Server((), False)` → `destroy()` →
`start(backup_queue=False)`, rc=-11 ×2, `lanes/L928/logs/T27.log`).
L928-C7 rowed it and proposed the fix shape (NULL check in `start()`),
but no L928-C7 pack or diff exists on disk — so this pack + diff is the
first concrete fix for the `start()` leg of L928-C7. See "Relationship to
earlier reports" for the fold-vs-separate evidence; the filing decision
is the parent's, this worker does NOT decide it.**

- Candidate: L965-C4 (lane L965, note
  `lanes/L965/L965-rce-python-cext-4-NOTE.md` §1 C4; note SHA-256
  `be005e1ec5ec9cf15d46b61194f70435511e846d22e69e57f0032a77b25331cb`,
  verified firsthand by this worker: `head -423 <note> | sha256sum`
  matches).
- Live PoC: released grpcio 1.86.0 wheel in
  `~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`),
  loopback/UDS only. Harness: `lanes/L965/poc_l965.py` (legs S32, S33),
  runner `lanes/L965/run_l965.py` (fresh subprocess per leg, 2 rounds).
  Evidence: `lanes/L965/logs/s32_r1.log`, `s32_r2.log`, `s33_r1.log`,
  `s33_r2.log` (each 1 line, ending at the print before the crashing
  call); pin `lanes/L965/pins/S32-pin.txt`; summary
  `lanes/L965/logs/run_all.txt` lines 22–23 (`S32 r1=-11 r2=-11`,
  `S33 r1=-11 r2=-11`).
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
- Fix diff: `diffs/l965-c4.diff` (SHA-256
  `bce9c1c72d4b4a94a1209788122c154238a428c1db88a94c54371b7b96ee0f37`,
  58 lines, 2 files, +36/−0), generated from a real file edit in
  worktree `pr-work/l965-c4` (detached HEAD `47536d69f6`, fork master);
  `git apply --check` CLEAN and reverse-apply CLEAN on a pristine
  fork-master worktree (verified firsthand by this worker; see
  "Verification footer").

## Proposed PR title

`[Python] Reject start() on a destroyed Server instead of segfaulting`

## Proposed PR body (paste-ready, professional)

### Issue

Calling `Server.start(backup_queue=False)` after `Server.destroy()`
segfaults the process. `destroy()` frees the C server and sets
`c_server` to NULL, but `start()` passes `self.c_server` to
`grpc_server_start()` with no NULL check. With `backup_queue=False`
the call skips `register_completion_queue()` — the only other place a
NULL check could have caught it — and dereferences the freed pointer
directly.

Note the two `start()` paths are distinct sinks: `start()` with the
default `backup_queue=True` reaches the crash through
`register_completion_queue()` (fixed separately by the
`register_completion_queue()` NULL check), while
`start(backup_queue=False)` crashes in `grpc_server_start(NULL)`
itself. This PR guards `start()` directly, so it covers both paths.

### Reproduction (live, released grpcio 1.86.0 wheel)

```python
from grpc._cython import cygrpc

srv = cygrpc.Server((), False)
srv.destroy()
srv.start(backup_queue=False)  # SIGSEGV
```

The leg crashes with SIGSEGV (return code -11) in two fresh
subprocesses (r1 = r2). Pin: `si_addr=0x50`, `rip_off=0x617a01` in
`cygrpc...so`, instruction `4c 8b 6f 50 48 8b 6f 48`
(`mov r13,[rdi+0x50]`, rdi=0), i.e. a field load through the NULL
`c_server`.

### Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi`,
`Server.start()` (:156–174 at HEAD `507a9537`):

```python
def start(self, backup_queue=True):
  ...
  if self.is_started:
    raise ValueError("the server has already started")
  if backup_queue:
    self.backup_shutdown_queue = CompletionQueue(shutdown_cq=True)
    self.register_completion_queue(self.backup_shutdown_queue)
  self.is_started = True
  with nogil:
    grpc_server_start(self.c_server)
```

`destroy()` (:233–255) ends with `grpc_server_destroy(self.c_server)`
and `self.c_server = NULL`, but `start()` only checks `is_started` —
which is `False` for a destroyed unstarted server, so the check passes
and the NULL pointer reaches `grpc_server_start()`. Sibling methods
already guard the destroyed state — `request_call()` /
`request_registered_call()` raise `ValueError` when the server is not
started or is shutting down, and `shutdown()` after `destroy()` raises
`ValueError` cleanly (verified live: lane L965 legs S36/S37/S39) —
`start()` is the one that does not.

### Fix

Add the missing NULL check at the top of `start()`, matching the
`ValueError` idiom the sibling methods already use:

```python
def start(self, backup_queue=True):
  ...
  if self.c_server == NULL:
    raise ValueError("the server has been destroyed")
  if self.is_started:
    raise ValueError("the server has already started")
```

The check is placed before the `is_started` check so a destroyed
server reports its true state even if it had previously started. It
runs before the `backup_queue` branch, so it covers BOTH paths: the
`backup_queue=False` path (the crash fixed here, reachable no other
way) and the `backup_queue=True` path (also covered independently by
the `register_completion_queue()` guard). It also covers the
`grpc_server_create()`-returns-NULL path (`__cinit__` leaves
`c_server` NULL), which previously would have crashed the same way.

### Tests

Two regression tests in
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, next to the existing
`test_next_call_event_after_close`, which guards the same class of
destroyed-object dereference on `Channel`):

- `test_start_after_destroy_no_backup_queue` — `destroy()` an
  unstarted server, then `start(backup_queue=False)` must raise
  `ValueError("the server has been destroyed")`.
- `test_start_after_destroy_with_backup_queue` — `destroy()` an
  unstarted server, then `start(backup_queue=True)` must raise the
  same `ValueError`.

(A regression in either test crashes the test runner rather than
failing the test, as with the existing test above.)

## Issue

`Server.start(backup_queue=False)` after `Server.destroy()` →
SIGSEGV (rc=-11, ×2 fresh subprocesses). Pin: si_addr=0x50,
rip_off `0x617a01`, insn `4c 8b 6f 50 48 8b 6f 48`
(`mov r13,[rdi+0x50]`, rdi=0 — field load through NULL `c_server`).

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi` —
`Server.start()` (:156–174 at hunt HEAD `507a9537`) calls
`grpc_server_start(self.c_server)` with no NULL check, while
`destroy()` (:233–255) frees the C server and sets
`self.c_server = NULL`. With `backup_queue=False`, `start()` skips
`register_completion_queue()` and reaches `grpc_server_start(NULL)`
directly. The only check in `start()` is `is_started`, which is
`False` for a destroyed unstarted server, so it passes.

Sibling-method precedent: `request_call()` / `request_registered_call()`
already raise `ValueError` on a non-started/shutting-down server, and
`shutdown()` after `destroy()` returns cleanly (lane L965 legs S36,
S37, S39 — all rc=0, no crash). `start()` is the unguarded one.

## Impact

Deterministic process crash (SIGSEGV) from pure Python: any code path
that can call `start(backup_queue=False)` on a `cygrpc.Server` whose
`destroy()` has already run kills the whole process. `cygrpc` is the
private Cython API underpinning `grpc.Server`; a destroyed-server
use-after-destroy that crashes instead of raising is a robustness /
denial-of-service defect in the Python extension. No memory-safety
exploit beyond the crash is claimed: the fault is a NULL-pointer field
load (`mov r13,[rdi+0x50]` with rdi=0), not a controlled-pointer
dereference.

## Reproduction (exact commands + observed rc/pins)

Live runtime: released grpcio 1.86.0 wheel,
`~/workspace/bounty-grpc/poc-venv/bin/python`, `grpc.__version__ ==
1.86.0`. Harness `lanes/L965/poc_l965.py` + `run_l965.py` (fresh
subprocess per leg, 2 rounds, 25 s timeout).

```python
# Leg S32 (lanes/L965/poc_l965.py :: s32) — THIS finding
from grpc._cython import cygrpc
srv = cygrpc.Server((), False)
srv.destroy()
print("S32 destroyed; start(backup_queue=False)...", flush=True)
srv.start(backup_queue=False)
```

```python
# Leg S33 (lanes/L965/poc_l965.py :: s33) — L947-C1's sink, NOT this one
from grpc._cython import cygrpc
srv = cygrpc.Server((), False)
srv.destroy()
print("S33 destroyed; start(backup_queue=True) [L947-S4 same sink]...", flush=True)
srv.start(backup_queue=True)
```

| Leg | Trigger | r1 | r2 | Pin (ptrace, `lanes/L777/trace_pin`) |
|-----|---------|----|----|--------------------------------------|
| S32 | `start(backup_queue=False)` after `destroy()` (unstarted server) | -11 (SIGSEGV) | -11 (SIGSEGV) | si_addr=0x50, rip_off `0x617a01`, insn `4c 8b 6f 50 48 8b 6f 48` (`pins/S32-pin.txt`: rdi=0, `mov r13,[rdi+0x50]`) |
| S33 | `start(backup_queue=True)` after `destroy()` (unstarted server) | -11 (SIGSEGV) | -11 (SIGSEGV) | L947-C1's sink (`register_completion_queue` on NULL server); no separate pin — L947's S4 pin covers it. Recorded here only to pin the discriminator. |

Logs: `lanes/L965/logs/s32_r1.log`, `s32_r2.log`, `s33_r1.log`,
`s33_r2.log` (each 1 line, ending at the print line above — the process
died on the next call; the runner records rc=-11). Summary:
`lanes/L965/logs/run_all.txt` lines 22–23.

Controls (same lane, no crash): S36 `request_call` after destroy
(unstarted) → clean `ValueError`; S37 `request_registered_call` after
destroy (started) → clean `ValueError`; S39 `shutdown` after destroy →
clean return; S40 double `destroy()` rc=0.

## Fix (exact files + lines)

Worktree `pr-work/l965-c4`, detached HEAD fork master `47536d69f6`.
Diff `diffs/l965-c4.diff` (+36/−0, 2 files), generated from a real
file edit (never hand-written).

1. `src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi`,
   `Server.start()` (:156–174, +2 lines):

```diff
   def start(self, backup_queue=True):
     """Start the Cython gRPC Server.
     ...
     """
+    if self.c_server == NULL:
+      raise ValueError("the server has been destroyed")
     if self.is_started:
       raise ValueError("the server has already started")
     if backup_queue:
```

   The guard uses the exact `self.c_server == NULL` idiom already
   used in `destroy()` and `__dealloc__` in the same file, and the
   `ValueError("the server has been destroyed")` message matches the
   L947-C1 guard in `register_completion_queue()` in the same file.
   It is placed before the `is_started` check so a destroyed server
   reports its true state even if it had previously started, and
   before the `backup_queue` branch so it covers both paths.
   **Coverage statement (explicit): this guard covers the
   `backup_queue=False` path (fixed ONLY here — no other guard
   reaches it) AND the `backup_queue=True` path (doubly covered:
   this guard fires first, and L947-C1's `register_completion_queue`
   guard would fire second if this one were absent).** No other
   method is touched: this diff fixes exactly the `start()`-after-
   `destroy()` crash and nothing else, so it can be filed standalone.
   It also covers the `grpc_server_create()`-returns-NULL path
   (`__cinit__` leaves `c_server` NULL).

2. `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
   `TypeSmokeTest` (+34 lines, after
   `test_next_call_event_after_close`): two regression tests,
   `test_start_after_destroy_no_backup_queue` and
   `test_start_after_destroy_with_backup_queue`, each asserting
   `ValueError("the server has been destroyed")` on a destroyed
   unstarted server. Both mirror the lane's S32/S33 legs exactly
   (`cygrpc.Server((), False)` + `destroy()`).
   - The True-path test is named differently from L947-C1's
     `test_start_backup_queue_after_destroy` on purpose: the two
     tests assert identical behaviour, and distinct names avoid a
     duplicate test definition if both PRs land.

## Tests

- New regression tests (in the diff, listed above):
  `test_start_after_destroy_no_backup_queue`,
  `test_start_after_destroy_with_backup_queue` — both in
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
    match the lane's live S32/S33 legs by construction.
- No other test files touched. No existing test is modified.

## Relationship to earlier reports (L947-C1 family; L928-C7 T27 identity)

**Same NULL-server family, distinct fix location from L947-C1:**

- L947-C1 (`lanes/L947/L947-rce-python-cext-2-NOTE.md` §1 C1,
  VERIFIED HIGH; pack `PR-PACK-L947-C1.md`, diff `diffs/l947-c1.diff`)
  is "`Server.register_completion_queue()` after `destroy()` →
  SIGSEGV": the same class (a `Server` method dereferencing
  `c_server` after `destroy()` sets it to NULL), the same file
  (`server.pyx.pxi`), the same fix shape (NULL check → `ValueError`).
- The discriminator is load-bearing and is pinned by the two legs'
  distinct crash sites: S33 (`start(backup_queue=True)`) crashes in
  `register_completion_queue` (L947-C1's sink — L947's S4 pin,
  si_addr=0x48, rip_off `0x61ed4b`); S32 (`start(backup_queue=False)`)
  bypasses `register_completion_queue` entirely and crashes in
  `grpc_server_start(NULL)` (this finding's pin, si_addr=0x50,
  rip_off `0x617a01`). Different rip_off, different instruction,
  different function — two sinks in one method.
- So a fix in `register_completion_queue` alone (L947-C1's diff) does
  NOT cover the `backup_queue=False` path — L947-C1's own pack says
  so explicitly ("`start(backup_queue=False)` after `destroy()` is
  NOT fixed by this diff"). Conversely, this diff's guard at the top
  of `start()` covers both paths (see "Fix"). This pack is therefore
  its own pack and must NOT be folded into L947-C1 without a parent
  decision (none has been given).

**Same trigger as L928-C7 T27 — correction to the lane note:**

- L928-C7 (`lanes/L928/L928-rce-python-cext-1-NOTE.md` §1 C7,
  VERIFIED HIGH) is "`Server` methods after `destroy()` → SIGSEGV",
  and its leg T27 is the byte-identical trigger to S32:
  `cygrpc.Server((), False)` → `destroy()` →
  `start(backup_queue=False)`, rc=-11 ×2 (`lanes/L928/poc_l928.py`
  `t27`, `lanes/L928/logs/T27.log`: `R1 rc=-11`, `R2 rc=-11`).
  L928-C7's fix shape already names this method: "NULL check
  (`c_server == NULL` → `ValueError`) in the three methods"
  (`register_method`, `add_http2_port`, `start`).
- The lane note's "Overlap: NONE — new method" for C4 is therefore
  wrong against L928-C7 (it holds only against L947-C1). What is
  new here is NOT the trigger — it is the concrete fix: **no L928-C7
  pack or diff exists on disk** (verified firsthand by this worker:
  no `PR-PACK-L928*`, no `l928*` diff in `diffs/`), so this diff is
  the first implementation of the `start()` third of L928-C7's
  proposed fix. The sibling L965-C3 diff (`diffs/l965-c3.diff`,
  created concurrently by another worker) implements the
  `register_method` third; `add_http2_port` (T26) has no diff on disk.
- **Fold vs separate — evidence for the parent's filing-time decision
  (this worker does NOT decide):**
  - Option A — FOLD into one L928-C7 omnibus PR: guard all three
    methods (`register_method`, `add_http2_port`, `start`) with the
    same NULL check. Pros: one review, one "Server methods after
    destroy" story; the `register_method` (L965-C3) and `start`
    (this pack) guards already exist and use the identical
    `ValueError("the server has been destroyed")` message, so a fold
    is mostly the `add_http2_port` guard plus combining the two
    diffs. Cons: the `add_http2_port` guard still needs building,
    and the combined PR would need a fresh dup screen over all three
    findings.
  - Option B — SEPARATE PR from this diff as-is: file L965-C4
    standalone, and file the rest of L928-C7 later. Pros: this diff
    is already complete, minimal (+2 fix lines), and cleanly
    separable — it touches only `start()` plus its two tests. Cons:
    a reviewer may ask why it was not combined with L928-C7 T27 /
    L965-C3, since the trigger is literally the same leg; the PR
    body must cite L928-C7 T27 either way.
  - Either way, the PR body must cite both relatives: L928-C7 T27
    (same trigger, same sink — this PR implements its proposed fix
    for `start()`) and L947-C1 (same family, distinct sink — the
    True-path leg is shared). The standalone diff in this pack is
    valid under EITHER decision.
- **Sibling-diff interaction (for the parent):** `diffs/l965-c3.diff`
  (L965-C3, `register_method`) touches the same two files. The
  `.pyx.pxi` hunks are disjoint and apply in either order (verified
  firsthand by this worker: C3 then C4's `.pyx.pxi` hunk applies
  cleanly). The TEST-file hunks CONFLICT: both diffs insert new tests
  immediately after `test_next_call_event_after_close` (line 84), so
  applying C4 after C3 fails on `cygrpc_test.py`. If both PRs are
  filed, the second to land needs its test hunk rebased (trivial:
  insert after the other's tests instead). The test names themselves
  do not collide.

## Dup screen

Fresh screen run BY THE COORDINATOR, 2026-12-05 ~23:0x PKT, 10 MCP
`search_issues` queries (this worker did not re-run it; the totals
below are as reported by the coordinator and recorded here verbatim).
Result: **CLEAN — no matching issue or fix PR found.**

- 10 queries, totals **181 / 10 / 17 / 220 / 13 / 0 / 9 / 0 / 0 / 2**.
- Closest hits checked, neither matches: **#35944** and **#40142**.
- PR-scoped queries: totals **0 / 0 / 2** — no matching fix PR.
- Per the PR-direct rule, a FRESH GitHub API dup screen must still be
  run immediately before filing. (Note: this screen is GitHub-scoped;
  the same-team L928-C7 T27 identity above is a lane-level overlap,
  not a GitHub duplicate — it is handled in "Relationship to earlier
  reports", not by this screen.)

## Master-build re-test status

**OWED — NOT DONE. All proof so far is wheel-only.**

- Every crash leg (S32, S33) was reproduced live on the released
  grpcio 1.86.0 wheel only (`poc-venv`, `grpc.__version__ ==
  1.86.0`). No master build exists for this finding, and no leg has
  been re-run against a master-built `cygrpc`.
- Wheel caveat R-L686-2 (parent-owned) applies: the wheel may differ
  from master at the fix site. Mitigating facts, all verified
  firsthand by this worker: the fix site `server.pyx.pxi` is
  byte-identical between hunt HEAD `507a9537` and fork master
  `47536d69` (SHA-256 `676454ca...`, see header), and `start()` at
  fork master still contains the unguarded
  `grpc_server_start(self.c_server)` call — the vulnerable code is
  present at master, not wheel-only. That is source-level
  confirmation only, NOT a live master crash.
- Do NOT claim master proof at filing time until a master-build
  re-test (S32 + S33 legs against a locally built server) passes.
  The new regression tests in this diff are the natural vehicle for
  that re-test once a master build exists.

## Verification footer (this worker, firsthand)

- Worktree: `~/workspace/bounty-grpc/pr-work/l965-c4`, detached HEAD
  fork master `47536d69f640e3cab2fd79eb67800537db9cb51c` (clean before
  edit; sparse-checkout extended with
  `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit/_cython`, following the
  l947-c1 convention). The hunt checkout
  `~/workspace/bounty-grpc/grpc` (diverged line `bf2b94b0`) was NOT
  touched.
- Byte-identity hunt HEAD ↔ fork master (both touched files): YES
  (SHAs in the header; also confirmed on-disk in the worktree before
  editing).
- Diff: `~/workspace/bounty-grpc/diffs/l965-c4.diff` — SHA-256
  `bce9c1c72d4b4a94a1209788122c154238a428c1db88a94c54371b7b96ee0f37`,
  58 lines, 2 files, +36/−0. Generated by `git diff` from the real
  file edit in the worktree; the saved file was re-diffed and
  confirmed byte-identical to the worktree diff.
- `git apply --check`: CLEAN on a pristine fork-master worktree
  (`pr-work/l965-c4-verify`, detached HEAD `47536d69f6`).
  Applied there: OK (2 files, +36/−0); `py_compile` on the test file
  after apply: OK; guard line present at `server.pyx.pxi:165`.
- Reverse-apply: `git apply --check -R`: CLEAN; `git apply -R`: OK;
  pristine worktree returned to clean (empty status, empty diff).
  The verify worktree was left in place, pristine, at
  `pr-work/l965-c4-verify` (not removed, per the no-delete rule).
- Sibling-diff check (firsthand): `diffs/l965-c3.diff` + this diff —
  `.pyx.pxi` hunks apply in either order; test-file hunks conflict
  at line 84 (both anchor after `test_next_call_event_after_close`).
  See "Relationship to earlier reports".
- `python3 -m py_compile
  src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`: OK (in
  the worktree and after apply). Cython parse of the `.pyx.pxi`: NOT
  POSSIBLE here (no Cython installed); see "Tests".
- Note SHA re-verified: `head -423
  lanes/L965/L965-rce-python-cext-4-NOTE.md | sha256sum` =
  `be005e1ec5ec9cf15d46b61194f70435511e846d22e69e57f0032a77b25331cb`
  (matches the note's own footer). S32 pin re-read firsthand:
  `lanes/L965/pins/S32-pin.txt` (si_addr=0x50, rip_off `0x617a01`,
  insn `4c 8b 6f 50 48 8b 6f 48`, rdi=0).
- L928-C7 T27 identity verified firsthand: `lanes/L928/poc_l928.py`
  `t27` (byte-identical trigger code), `lanes/L928/logs/T27.log`
  (R1 rc=-11, R2 rc=-11), `lanes/L928/...-NOTE.md` §1 C7 (fix shape
  names `start()`). No `PR-PACK-L928*` and no `l928*` diff exist on
  disk (checked firsthand).
- No PR/issue opened, filed, or commented on; no `git push` of any
  kind; no crons created; no files deleted; no VIRUSBABAA use. No live
  probe/model run was made by this worker (no gate needed — no live
  legs run; all evidence is the lane's, re-verified from disk).
- Residuals for the parent: (1) master-build re-test owed (S32+S33
  against a master-built cygrpc); (2) fresh GitHub API dup screen
  immediately before filing; (3) fold-vs-separate decision for
  L928-C7 (evidence above, decision is the parent's — this diff is
  valid under either); (4) if L965-C3 is filed first, this diff's
  test hunk needs a rebase (anchor moves past C3's tests); (5)
  Cython compile of the `.pyx.pxi` change must happen in CI / at
  filing-time verification, since it could not be done in this
  sandbox.
