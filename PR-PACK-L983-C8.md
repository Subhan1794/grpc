# PR PACK — L983-C8: `integrated_call` with `ops=(None,)` → SIGSEGV in `_BatchOperationTag.prepare()` (HIGH)

**Status: LIVE-VERIFIED HIGH (wheel-only), PR-READY DRAFT. File only after
the owed master-build re-test (see §9) and a fresh GitHub API dup screen
immediately before filing (the dup screen in this pack was run by this
worker 2026-12-06 ~09:1x–09:2x PKT — see §8). The coordinator/parent
files; this worker only drafts.**

- Candidate: L983-C8 (lane L983, leg c92r). Lane note
  `lanes/L983/L983-rce-python-cext-7-NOTE.md` §1 L983-C8 / §5 (note
  SHA256 `a2890750c6a976d2b66b02cf4f812368cbcbb2a767121a5e48e34d6b942786c7`,
  `head -n 467`, verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only. Evidence:
  `lanes/L983/poc_l983.py` (c92r) + `run_l983.py`,
  `lanes/L983/logs/c92r_r1.log`, `c92r_r2.log`,
  `lanes/L983/pins/c92r-pin.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files are
  byte-identical between hunt HEAD and fork master before the fix (see
  §11 for the SHAs).
- Fix diff: `diffs/l983-c8.diff` (SHA-256
  `da22ad9828562757076d5be1d52ae9c82aa98a5e4539d716d366319fc12018ee`,
  83 lines, 2 files, +61/−0), generated from a real edit in worktree
  `pr-work/l983-c8` (detached fork master `47536d69`);
  `git apply --check` CLEAN and reverse-apply CLEAN in a pristine
  fork-master worktree (`pr-work/l983-c8-verify`, left in place),
  applied files byte-identical to the worktree fix (verified
  firsthand by this worker — see `diffs/l983-c8.NOTE.md`).
- Fold-vs-separate (parent decision): this pack is built as a
  SEPARATE standalone PR. The recommendation (evidence in §7) is
  SEPARATE from L965-C7 / open PR #44161 — the parent decides.

## Proposed PR title

`[Python] Reject None operations in _BatchOperationTag.prepare() instead of segfaulting`

## 1. Issue

**DETERMINISTIC — not heap-reuse-dependent.** A `None` item in the
operations sequence passes the type check that rejects ints, and
`prepare()` then dispatches it through the Cython vtable of `None`
(NULL) — an indirect call to address 0. It crashed rc=-11 ×2 on the
lane's runs.

```python
from grpc._cython import cygrpc
# ... live channel + integrated_call (see §4) ...
call.operate((None,), "t")   # SIGSEGV
```

| Run | Observed |
|-----|----------|
| c92r r1/r2 (`logs/c92r_r1.log`, `c92r_r2.log`) | **rc=-11 (SIGSEGV) ×2** |
| c92r pin (`pins/c92r-pin.txt`, verified firsthand) | **signo=11, si_addr=(nil), rip_off `0x82dde9`, insn `ff 10 e8 e0 3c 7d ff ...` (`call *(%rax)`, rax=0x0)** |

Controls and discriminators (lane, §1 C8 / §3 c92): `ops=(5,)`
(c92q) raises clean `TypeError: Cannot convert int to Operation`;
`ops=(0,)`, `(b"",)`, `([],)` (a01–a03), a fake object with `.c`
(a04), `ops=None` (a09), an empty generator (a10) all return cleanly
(rc=0 ×2). Only `None` slips through — because `None` is a valid
value for an extension-type local, while ints and arbitrary objects
are not. `prepare()` itself is cdef and NOT callable from Python
(c92a–j all raise `AttributeError: ... has no attribute 'prepare'`)
— the hostile-op surface is reachable only through a real call's
`integrated_call` / `segregated_call` / `start_*_batch`, which is how
c92r was driven.

Same-sink re-proofs (lane L987, NO new row — do NOT file as new):
a05 (`ops=(None,None)`), a06 (valid op then `None`), a07
(segregated `(None,)`), a12 (custom sequence yielding `None`), a14
(`execute_batch` on a NULL wrapper, `(None,)`), a26 (server-side
`Call.start_server_batch((None,))` on a VALID call, `is_valid:
True`) — all byte-identical pins (rip `0x82dde9`, same insn bytes).
This fix covers all of them: `prepare()` is the choke point for
every batch (`_operate()` in `channel.pyx.pxi` creates the tag and
calls `prepare()` for both the integrated and the segregated
`operate()` paths, and `execute_batch` in aio
`callback_common.pyx.pxi` uses the same tag).

## 2. Root cause

`_BatchOperationTag.prepare()` (`src/python/grpcio/grpc/_cython/_cygrpc/tag.pyx.pxi:58-65`
at HEAD `507a9537`):

```cython
cdef void prepare(self) except *:
  cdef Operation operation
  self.c_nops = 0 if self._operations is None else len(self._operations)
  if 0 < self.c_nops:
    self.c_ops = <grpc_op *>gpr_malloc(sizeof(grpc_op) * self.c_nops)
    for index, operation in enumerate(self._operations):
      operation.c()
      self.c_ops[index] = operation.c_op
```

The loop variable is declared `cdef Operation operation`. Assigning
an `int` to it raises `TypeError` (Cython cannot convert int to
`Operation` — c92q). Assigning an arbitrary object raises the same
(a04). But assigning `None` succeeds: Cython allows `None` for
extension-type locals. `operation.c()` is then a cdef-method
dispatch through the object's vtable — the vtable load at `+0x10`
of `None` yields 0, and `call *(%rax)` jumps to NULL. The fault is
the dispatch itself, not anything the (nonexistent) operation does.

## 3. Impact

Deterministic SIGSEGV (process crash) in the Python C extension
(`cygrpc`) from a hostile operations argument on an ordinary
`operate()` call — one `None` in the tuple is enough. Severity
HIGH (reliable local-process crash / DoS), not Critical: no memory
corruption beyond the crash was demonstrated, and the trigger is
cygrpc-level (the public `grpc` API never passes `None` operations;
normal `operate()` callers pass real `Operation` objects). Threat
model is the same as L708/L715/L777/L928/L947/L959/L965/L969/L978/
L983/L987: Python code in the process calls the importable cygrpc
entry points with attacker-influenced objects.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in
`~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`).
Harness: `lanes/L983/poc_l983.py` (c92r) + `run_l983.py` (fresh
subprocess ×2).

```sh
cd ~/workspace/bounty-grpc/lanes/L983
V=~/workspace/bounty-grpc/poc-venv/bin/python

$V poc_l983.py c92r   # rc=-11
$V poc_l983.py c92r   # rc=-11 again
```

Minimal trigger (a live call with outstanding work, then one
`None` operation — the exact c92r shape):

```python
from grpc._cython import cygrpc
import time
channel = cygrpc.Channel(b"unix:/tmp/x.sock", (), None)
call = channel.integrated_call(
    0, b"/t/M", None, time.time() + 30, None, None,
    [([cygrpc.SendInitialMetadataOperation((), 0),
       cygrpc.ReceiveStatusOnClientOperation(0)], "t")],
    None,
)
call.operate((None,), "t2")   # SIGSEGV on unfixed code; TypeError with the fix
```

Observed pin (lane, re-confirmed firsthand from
`pins/c92r-pin.txt`): signo=11, si_addr=(nil), rip_off `0x82dde9`,
insn bytes `ff 10 e8 e0 3c 7d ff ...`.

## 5. Fix

Minimal, in `_BatchOperationTag.prepare()` only — a pre-pass that
rejects `None` items before the malloc and before any `.c()` call.
No core changes, no API changes, no new files.

`src/python/grpcio/grpc/_cython/_cygrpc/tag.pyx.pxi`,
`_BatchOperationTag.prepare()` (:58-79 post-fix; pre-fix :58-65):

```diff
   cdef void prepare(self) except *:
     cdef Operation operation
     self.c_nops = 0 if self._operations is None else len(self._operations)
     if 0 < self.c_nops:
+      # Reject None items before any operation is dispatched: None
+      # passes the extension-type check that rejects ints (a None
+      # operation is assignable to the typed local below), and
+      # operation.c() then dispatches through the Cython vtable of None
+      # (NULL) and jumps to address 0. Checking up front, before the
+      # malloc and before any .c() call, also means a rejected batch
+      # leaks nothing: no buffer has been allocated and no operation has
+      # been prepared yet. (A sequence whose iterator yields different
+      # items on successive passes could still slip a None past this
+      # check on the second pass; the materialize-once fix for the
+      # len/iter mismatch closes that hole too, by iterating a tuple.)
+      for operation in self._operations:
+        if operation is None:
+          raise TypeError('operations must not contain None')
       self.c_ops = <grpc_op *>gpr_malloc(sizeof(grpc_op) * self.c_nops)
       for index, operation in enumerate(self._operations):
         operation.c()
         self.c_ops[index] = operation.c_op
```

Design points, all deliberate:

1. **Pre-pass, not in-loop check.** Checking inside the dispatch
   loop (just before each `operation.c()`) would also stop the
   crash — but a `None` that is not the first item would raise
   after the `gpr_malloc` and after earlier items' `.c()` calls,
   and the buffer would leak: `_BatchOperationTag` has no
   `__dealloc__` (verified — no `__dealloc__` in `tag.pyx.pxi`),
   and `c_ops` is freed only in `event()`, which never runs for a
   batch whose `prepare()` raised. The pre-pass raises before
   anything is allocated or prepared, so a rejected batch leaks
   nothing.
2. **The pre-pass preserves existing rejections, only earlier.**
   A non-`Operation` item (int, fake object) raises `TypeError`
   at the assignment to the typed loop variable in the pre-pass —
   the same `TypeError` it raised in the dispatch loop before
   (c92q/a04 behaviour unchanged, just raised before the malloc
   instead of after it).
3. **Honest residual hole (stated in the code comment too):** the
   pre-pass iterates the sequence once and the dispatch loop
   iterates it again. A sequence whose iterator yields different
   items on successive passes could yield no-`None` on the first
   pass and a `None` on the second. That needs a stateful lying
   iterator (the same class of hostile object as L965-C7's lying
   `len()`); the materialize-once fix for the len/iter mismatch
   (open PR #44161, §7) closes it too, by iterating a materialized
   tuple twice consistently. Against any fixed sequence — including
   every trigger in the lanes (plain tuples, custom sequences that
   yield the same items each pass) — the pre-pass is airtight.
4. **No `__cinit__` validation:** the tag is constructed with the
   raw operations object in `_operate()` and in `execute_batch`;
   validating at construction would duplicate the check in two
   places and would still need the `prepare()` guard for
   sequences that change between construction and preparation.
   The choke point is `prepare()`; the guard lives there.

## 6. Tests

One regression test added in the diff (not run in-sandbox — no
Cython build exists here; CI must run it):

`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
`TypeSmokeTest.test_operate_with_none_operation_raises` (placed
directly after `test_next_call_event_after_close`):

- Builds a channel to a dead UDS address and an integrated call
  with outstanding work (first batch: send initial metadata +
  receive status on client — the same choreography as the L965-C7
  test's `_dead_call_for_operate_test`, written out inline here
  rather than reusing that helper: this diff applies to HEAD
  without #44161's helpers, so it must not depend on them).
- Asserts `call.operate((None,), "t2")` raises `TypeError`.
- Without the fix this test crashes the test runner (SIGSEGV on
  the vtable dispatch) rather than failing — the docstring says so.
- The test is self-contained (no module-level helper): the channel
  setup is inline in the test method, and the UDS path uses
  `time.time()` (already imported) for uniqueness so no new import
  is needed.

What was checked in-sandbox (and what was not):

- `python3 -m py_compile` on the touched test file: **OK**.
- The `.pyx.pxi` fix was **not** compiled: Cython is not installed
  in this environment (system python and `poc-venv` both lack it),
  and no C-extension build exists here. The edit uses only
  constructs already present in the same file (a `for` loop over
  `self._operations`, an `is None` check, `TypeError`) — but CI
  must compile it. Do not claim a build check.
- The new test was **not** executed (no built `cygrpc` with the
  fix). Its construction is copied from the lane's live c92r leg
  and the proven L965-C7 test choreography, which ran on the wheel;
  CI must validate it.

## 7. Relationship to earlier reports — fold vs separate (L965-C7)

**Recommendation: SEPARATE — file this as a standalone PR, not
folded into L965-C7 / open PR #44161. The decision itself is the
PARENT's; this section supplies the evidence. This pack is built
standalone: its diff is the C8 None-guard only, and it does NOT
contain any L965-C7 change.**

### C8 vs L965-C7 — same function, DISTINCT defects (the fold evidence)

- **Verified firsthand: L965-C7's diff does NOT cover C8.** The
  L965-C7 diff (`diffs/l965-c7.diff`, filed as open PR #44161)
  changes `prepare()` to materialize the sequence once
  (`self._operations = tuple(self._operations)`) and take `len()`
  of the tuple. A `(None,)` tuple materializes to `(None,)` with
  `len` 1, and the loop still runs `operation.c()` on `None` —
  the exact crashing dispatch. Materialization fixes the
  len/iter mismatch; it does not reject `None` items. A PR that
  merged #44161 alone would still crash on c92r.
- **Distinct triggers, distinct tests:** C7's trigger is a lying
  `len()` (500 ops yielded, `len()==1` — heap overflow, rip=0x0);
  C8's trigger is a `None` item in an honest-length sequence
  (vtable call on NULL, rip=`0x82dde9`). C7's regression test
  (500-count lying sequence) does not exercise C8, and C8's test
  (`(None,)`) does not exercise C7.
- **Shared function, mechanical rebase (proven — see §11):** both
  diffs touch `_BatchOperationTag.prepare()`. If #44161 merges
  first, this diff must be re-anchored: the None pre-pass slots
  in after #44161's materialization block (below the
  `self._operations = tuple(...)` line), with the same body — a
  context-only rebase, and with #44161 applied the double-pass
  hole in §5 point 3 closes too (both passes iterate the
  materialized tuple). If this PR merges first, #44161's diff must
  re-anchor the same way in reverse. The two fixes are
  complementary, not contradictory — but they cannot both apply
  as-is to HEAD, so the filing order must be tracked.
- **Why not fold C8 into #44161 anyway:** #44161 is already filed
  and open; folding would mean amending a filed PR with a second,
  unrelated defect (different trigger, different severity
  mechanism, different test). The clean shape is two PRs on the
  same function with a documented rebase between them.

### Same-sink neighbours that are NOT folded here

- L987 a05/a06/a07/a12/a14/a26 are same-sink re-proofs of C8
  (byte-identical pins) — covered by this fix, not separate rows
  (§1). L928-C9 / L947-C6-C9 (`_store_c_metadata` len/iter) is the
  metadata-array analogue in a DIFFERENT function with its own
  fix — not folded here.

## 8. Dup screen (this worker, fresh GitHub API, 2026-12-06 ~09:1x–09:2x PKT)

Fresh `api.github.com/search/issues` queries run by this worker
this turn via direct curl (not MCP `search_issues` — its
`total_count` is UNRELIABLE per the 2026-12-06 lesson; the totals
below are the API's `total_count` as returned by curl, cross-checked
against the items actually returned). Raw JSON saved under
`dup-screens/2026-12-06/` (`c8-*.json`, `own-open-prs.json`,
`own-open-issues.json`, `issue-43519.json`, `issue-44163.json`,
`issue-44147.json`, `issue-39114.json`); stdout log
`dup-screens/2026-12-06/dup_screen_l983_l987_stdout.log`.
Verdict: **CLEAN for this finding.**

- **Q1** (`repo:grpc/grpc _BatchOperationTag prepare None`): total
  **0**.
- **Q2** (`repo:grpc/grpc integrated_call ops None crash`): total
  **0**.
- **Q3** (`repo:grpc/grpc operations None segfault cygrpc`): total
  **6**. All six hits title-checked, all closed, all unrelated:
  #41672 (instrument API `inline` init), #21232 (aio streaming
  API), #13873 (Python 1.8.2 fork incompatibility), #7910 (async
  frameworks integration), #13327 (Python google-cloud segfault),
  #16025 (Python client-side fork support). None is a `None`
  operation in a batch.
- **Own open PRs** (`repo:grpc/grpc author:Subhan1794 type:pr
  state:open`): total_count **67**, items returned **67**, all 67
  titles scanned this turn. None rejects `None` operations or
  guards `prepare()`'s dispatch. Closest is **#44161** (open, our
  own, L965-C7 — same function, different defect; §7 proves it
  does not cover C8) and #44148 (metadata materialize — different
  function). No already-filed PR of ours covers this fix site.
  (The 6 grpc-node PRs in the 73 total are a different repo and
  cannot contain a fix to `src/python/grpcio`; they were not
  title-scanned.)
- **Own open issues** (`repo:grpc/grpc author:Subhan1794
  type:issue state:open`): total_count **3**, items returned **3**
  — #44130, #44129, #44099, all PH2. None is this defect.
- **#43519 verified directly** (`/repos/grpc/grpc/issues/43519`):
  state open, "[PH2] Fix null pointer dereference on initial
  HEADERS with END_STREAM" — a PH2 END_STREAM crash, irrelevant
  to this finding (not a PH2 crash).
- **#44161 verified as the L965-C7 PR** (open, "[Python]
  Materialize operations once in _BatchOperationTag.prepare() so
  a lying len() cannot overflow the heap") — same-function
  neighbour, not a duplicate (§7).
- Conclusion: no open upstream issue or PR matches a `None`
  operation crashing `_BatchOperationTag.prepare()`; no
  already-filed PR of ours covers this fix site. A fresh dup
  screen is still owed immediately before filing (per standing
  rule).

## 9. Master-build re-test status — OWED

- **OWED, not done.** All proof so far (lane c92r ×2, L987
  re-proofs ×2 each) is on the released grpcio 1.86.0 wheel, not
  on a master build (wheel caveat R-L686-2, parent-owned). No
  master-build proof is claimed anywhere in this pack.
- The source-level root cause is pinned at HEAD (`prepare()` read
  firsthand from the lane's `src/` tree at the pinned HEAD; both
  changed files byte-identical between hunt HEAD and fork master),
  and the defect is deterministic on the wheel — but a
  master-build re-test (rebuild `cygrpc` from hunt HEAD
  `507a9537`, drive the c92r leg, confirm the crash, then confirm
  the fix raises `TypeError`) is still the required confirmation
  before filing. The regression test in §6 is the vehicle for that
  re-test once a master build exists (it should crash the runner
  pre-fix and pass post-fix).
- Note for the re-test: the 1.86.0 wheel predates several recent
  Python guards, but `prepare()` is unguarded at HEAD too — a
  master-build re-test of c92r should still crash pre-fix. If it
  does NOT crash on a master build, that contradicts the HEAD
  source read and must be reported, not papered over.

## 10. What NOT to include

- Do NOT claim L965-C7 / #44161 fixes this — it does not (§7,
  verified from the diff).
- Do NOT claim a master-build re-test — none has been run (owed,
  §9).
- Do NOT claim the fix or the test was compiled/run — Cython and
  the C-extension build are absent in-sandbox; CI must validate
  both.
- Do NOT claim this worker ran a live re-run of c92r — the leg was
  not re-run here (logs + pin re-confirmed firsthand from disk);
  the live proof is the lane's.
- Do NOT claim the pre-pass closes the lying-iterator hole — it
  does not (§5 point 3); #44161's materialization closes it.
- Do NOT file the L987 same-sink re-proofs (a05/a06/a07/a12/a14/
  a26) as new rows — they are covered by this fix (§1).

## 11. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L983-C8.md` (this file).
- **Diff:** `diffs/l983-c8.diff` — 83 lines, 2 files, **+61/−0**,
  SHA256 `da22ad9828562757076d5be1d52ae9c82aa98a5e4539d716d366319fc12018ee`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/tag.pyx.pxi` (+14/−0;
    None pre-pass in `prepare()` :59-72 post-fix) — fixed SHA256
    `b325111a11410964bedaf0c67a29890b061ea960f4c64bc3c318c5c7433378e4`
    (pre-fix `3ea1c5e99cc53be5ae200b605461dd090586e956ae0dda7548b26b8459150666`,
    matching the SHA recorded in the L965-C7 pack).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (+47/−0; one regression test) — fixed SHA256
    `780f8a7f3df386e459009de10a30da4faf210248b84b46de47ba20221866f193`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** both changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix (SHAs
  above match `git show <commit>:<path> | sha256sum` for both
  commits, run firsthand this turn).
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree `pr-work/l983-c8-verify`, left in place per the
  no-delete rule): `git apply --check` CLEAN; `git apply` OK and
  both resulting files BYTE-IDENTICAL to the fixed worktree files
  (`cmp` clean); `git apply -R --check` CLEAN; reverse apply OK
  and the tree returned to clean (0 dirty files). The diff applies
  to hunt HEAD `507a9537` as well (changed files byte-identical
  between the two bases), but apply was verified against fork
  master only.
- **Worktree:** `pr-work/l983-c8` (detached HEAD fork master
  `47536d69f6`, only the 2 fix files modified; sparse-checkout
  `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit`, same pattern as the
  L969-C1 worktree).
- **Composition check** (scratch worktree
  `pr-work/compose-check`, left pristine): this diff does NOT
  apply on top of open PR #44161 (`l965-c7.diff`) — the
  `tag.pyx.pxi` hunk fails at :59 because #44161 already rewrote
  the `c_nops` lines the hunk's context expects; and #44161's
  diff does NOT apply on top of this diff either (fails at
  `tag.pyx.pxi:57`) — a genuine same-function overlap in both
  directions, re-anchor only (§7). The `cygrpc_test.py` hunk is
  disjoint from #44161's test hunks (this test inserts after
  `test_next_call_event_after_close`; #44161's insert after
  `test_metadata_plugin_call_credentials_up_down` and add helpers
  at module level) and from #44163's test hunk (inserts after
  `testServerStartShutdown`); the three diffs of this turn applied
  cleanly in the order tested (C1, then C8, then C2).
- **Rebase risk (cygrpc_test.py):** just-filed PR #44163 (L969-C2,
  2 files +60/−1) touches `cygrpc_test.py` — but at a different
  anchor (its test inserts after `testServerStartShutdown`; this
  diff's test inserts after `test_next_call_event_after_close`),
  and the composition check shows no test-file conflict between
  them. The pending L969-C3 filing is PR #44164, FILED 2026-12-06
  ~09:20 PKT — its diff is 1 file
  (`aio/completion_queue.pyx.pxi`, no test file), so it poses no
  `cygrpc_test.py` rebase risk. The rebase risk that DOES exist
  for this diff is the `tag.pyx.pxi` overlap with #44161 above —
  not the test file.
- **Evidence re-confirmed firsthand this turn:** the lane note
  read in full (SHA verified `a2890750...`); c92r pin
  (`pins/c92r-pin.txt`: signo=11, si_addr=(nil), rip_off
  `0x82dde9`, insn bytes `ff 10 e8 e0 3c 7d ff ...`); c92r logs
  (rc=-11 ×2); `prepare()` and the absence of any `__dealloc__`
  in `tag.pyx.pxi` read at the pinned HEAD; the L965-C7 diff read
  in full for the §7 verdict; `_operate()` / `execute_batch`
  funnel read in `channel.pyx.pxi` / aio `callback_common`
  (via the L965-C7 pack §2).
- **Rules observed:** no PR/issue opened, pushed, or commented on;
  no `git push` of any kind; no crons/schedules; no files deleted
  (verify worktrees left in place); no credentials used; no live
  probe run by this worker; no `MEMORY.md` edit.
