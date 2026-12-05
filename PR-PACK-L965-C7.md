# PR Pack — L965-C7 (ops-array len/iter heap overflow in `_BatchOperationTag.prepare`)

**Finding:** L965-C7 (HIGH), live-verified on the released grpcio 1.86.0
wheel (loopback/UDS only).
**Fix:** one change in one function — materialize the operations sequence
once in `_BatchOperationTag.prepare()` (`tag.pyx.pxi`).
**Diff:** `diffs/l965-c7.diff` — 2 files, +126/−1, SHA256
`0627720313b531331f8b749e19e0c628ed759948c3317f83f2510b75eef87f35`.
**Worktree:** `grpc/pr-work/l965-c7` (detached HEAD, fork master
`47536d69f6`).
**Status:** pack + diff on disk only. No PR/issue opened, nothing pushed,
nothing deleted, no crons created. Master-build re-test OWED (see §9).
Fold-vs-separate decision is the PARENT's — evidence only in §7, no
decision made here.

Pins: upstream master HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`;
fork master `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files
are byte-identical between hunt HEAD `507a9537` and fork master
`47536d69` before the fix (verified firsthand this turn; `tag.pyx.pxi`
SHA `3ea1c5e99cc53be5ae200b605461dd090586e956ae0dda7548b26b8459150666`
matches the SHA recorded in the L965 note).

Evidence source: `lanes/L965/L965-rce-python-cext-4-NOTE.md`, note SHA
`be005e1e` (body lines 1–423), verdict VERIFIED HIGH; L928 background in
`lanes/L928/L928-rce-python-cext-1-NOTE.md`; L947 pack in
`PR-PACK-L947-C6-C9.md` (its §5/§7 scope the ops fix this pack carries).

## 1. Issue

### L965-C7 — `_BatchOperationTag.prepare()` ops-array len/iter mismatch → heap overflow, jump through NULL (HIGH)

- Trigger: an operations sequence with `len()==1` that yields 500
  `SendMessageOperation`s (`MoreOps(500)` in the lane PoC), passed to
  `IntegratedCall.operate` on a live call. `prepare()` sizes its
  `gpr_malloc` from `len()` (1 `grpc_op`) and then fills the array by
  iterating the sequence, writing 500 entries past the 1-entry
  allocation. The smashed heap later corrupts a function pointer and the
  process jumps through NULL.
- Leg E21E (`poc_l965e.py`, `MoreOps(500)` via `IntegratedCall.operate`
  on a live call, then heap churn): **rc=139 (SIGSEGV) ×2** — plain and
  `MALLOC_CHECK_=3`. Pin: rip=0x0, si_addr=(nil) — jumped through a NULL
  function pointer (smashed heap corrupted a vtable/function pointer);
  cygrpc ret `+0x4467b3`.
- Honest limits (threshold data, load-bearing): small counts do NOT
  crash — E21 (5 ops) rc=0 ×2 plain + MC3; E21B (50 ops) rc=0 ×2; E21C
  (5 ops ×20 in-process + churn + gc) rc=0 ×2. The overflow WRITE is
  proven at every count (`operate` returns True with `c_nops=1` while
  5/50 ops were written — the `len()` lie is honored, the extra ops are
  written past the buffer); only the crash needs a large count
  (somewhere between 50 and 500 in this shape). **The pack repro MUST
  use the 500-count shape; no small-count crash is claimed.**
- Discriminators: E22 (`HugeOps`: len 1000, yields 2) → clean
  `ValueError: Internal gRPC call error 8` (TOO_MANY_OPERATIONS — core
  rejects `nops=1000`) rc=0 ×2. M23C/E21D (live server + drain, small
  counts) → same clean error 8 (core rejects the duplicate
  single-instance op in the second batch), so the small-count overflow
  stays latent there too.
- Entry point: `execute_batch`'s typed `tuple` parameter REJECTS tuple
  subclasses with `TypeError`, so that entry is closed (E26/E28); the
  `operate()` entry takes an untyped `object` and is open.
- Same-sink twin (NOT this finding): M23E (`operate`
  SendInitialMetadata with MoreSeq500: len 1, yields 500 pairs) is the
  metadata-array twin — r1 SIGABRT `munmap_chunk(): invalid pointer`,
  r2 SIGSEGV (MC3) — and is fixed by the L928-C9 / L947-C6-C9
  `_store_c_metadata` fix, not by this diff.

## 2. Root cause

`_BatchOperationTag.prepare()` (`src/python/grpcio/grpc/_cython/_cygrpc/tag.pyx.pxi:58-65`
at HEAD `507a9537`) does:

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

`len()` and iteration are two separate calls on the same Python object,
and nothing requires them to agree. A hostile (or buggy) sequence breaks
the contract in both directions:

- **Under-report** (`len()==1`, yields 500): heap overflow — 500 entries
  written into a 1-entry allocation (this finding, E21E; L928-C9 leg
  B15 was the same shape at 3 ops, `len==1` yields 3).
- **Over-report** (`len()==2**40`): the allocation itself aborts
  (L928-C9 leg B10, rc=-6 ×2 — deterministic DoS; also fixed by this
  change, since `len()` is now taken of the materialized tuple).
- **Huge over-report in the other direction** (`len()==1000`, yields 2):
  core rejects `nops=1000` with error 8 before any read (E22) — no
  uninit-read face here, unlike the metadata array.

This is the ops-array analogue of the `_store_c_metadata` len/iter bug
(L928-C9), in a DIFFERENT function with its own fix. `prepare()` is the
choke point for every batch: `_operate()` (`channel.pyx.pxi:133-141`)
creates the tag and calls `prepare()` for both the integrated and the
segregated `operate()` paths, and `execute_batch` (aio,
`callback_common.pyx.pxi`) uses the same tag. No other site needs to
change for this finding.

## 3. Impact

- **L965-C7:** deterministic process crash (SIGSEGV, rip=0x0 — jump
  through a NULL function pointer) from a hostile operations argument on
  an ordinary `operate()` call, at 500-count. Severity HIGH (reliable
  crash; heap corruption, not just DoS — the overflow writes
  attacker-influenced `grpc_op` structs past the allocation and the
  fault is a corrupted function pointer, not a clean abort).
- Local-process crash only (loopback/UDS only in the proof); no network
  attacker without a foothold in the process is claimed. Threat model
  (same as L708/L715/L777/L928/L947/L959/L965): Python code in the
  process calls the importable `grpc._cython.cygrpc` entry points with
  attacker-influenced objects.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in `~/workspace/bounty-grpc/poc-venv`
(`grpc.__version__ == 1.86.0`). Harness: `lanes/L965/poc_l965e.py`
(E21E) + `run` ×2 (r2 = `MALLOC_CHECK_=3`).

```sh
cd ~/workspace/bounty-grpc/lanes/L965
V=~/workspace/bounty-grpc/poc-venv/bin/python

# C7 — 500-count ops overflow (E21E), run twice:
$V poc_l965e.py E21E        # rc=139 (SIGSEGV, rip=0x0)
$V poc_l965e.py E21E        # rc=139 again
MALLOC_CHECK_=3 $V poc_l965e.py E21E   # rc=139 again
```

Observed pins (lane):

| Leg | Command | Observed |
|-----|---------|----------|
| E21E (C7) plain | `poc_l965e.py E21E` | rc=139 ×2, rip=0x0, si_addr=(nil), cygrpc ret `+0x4467b3` |
| E21E (C7) MC3 | `MALLOC_CHECK_=3 poc_l965e.py E21E` | rc=139 ×2 |
| E21 (5 ops) | `poc_l965.py E21` | rc=0 ×2 (latent write only) |
| E21B (50 ops) | `poc_l965b.py E21B` | rc=0 ×2 (latent write only) |
| E21C (5×20 + churn) | `poc_l965b.py E21C` | rc=0 ×2 (latent write only) |

E21E's exact trigger (from `poc_l965e.py`, functions `e21e` /
`MoreOps500` / `_dead_call_minimal`): a channel to a nonexistent UDS
path, an integrated call with a minimal first batch
(`SendInitialMetadataOperation((), 0)` +
`ReceiveStatusOnClientOperation(0)`), then
`call.operate(MoreOps500(), "t2")` where `MoreOps500.__len__` returns 1
and `__iter__` yields 500 `SendMessageOperation(b"m%d" % i, 0)` objects,
followed by heap churn (5000 small allocations + dict churn +
`gc.collect()`).

## 5. Fix

One change, one function. File:
`src/python/grpcio/grpc/_cython/_cygrpc/tag.pyx.pxi`, function
`_BatchOperationTag.prepare` (lines 58–78 after the fix; the new code is
lines 64–75).

```diff
@@ -57,7 +57,22 @@ cdef class _BatchOperationTag:
 
   cdef void prepare(self) except *:
     cdef Operation operation
-    self.c_nops = 0 if self._operations is None else len(self._operations)
+    if self._operations is None:
+      self.c_nops = 0
+    else:
+      # Materialize the sequence exactly once before taking its length:
+      # a hostile sequence may report a len() that disagrees with what its
+      # iterator yields. Sizing the gpr_malloc below from len() while
+      # filling the array from the iterator overflows the buffer when len()
+      # under-reports (heap overflow, e.g. len()==1 but 500 operations are
+      # yielded) and leaves uninitialized entries for core to read when
+      # len() over-reports. Taking len() of the materialized tuple makes
+      # the allocation and the iteration agree by construction. The
+      # materialized tuple is stored back into self._operations (rather
+      # than a local) so that event() below un_c()s exactly the operations
+      # that were c()d here instead of re-iterating the original sequence.
+      self._operations = tuple(self._operations)
+      self.c_nops = len(self._operations)
     if 0 < self.c_nops:
       self.c_ops = <grpc_op *>gpr_malloc(sizeof(grpc_op) * self.c_nops)
       for index, operation in enumerate(self._operations):
         operation.c()
         self.c_ops[index] = operation.c_op
```

This is exactly the fix shape L928-C9 prescribes for the ops array
("materialize the operations sequence once in `prepare()`", same class
of fix as `_store_c_metadata`). `tuple()` iterates the sequence once;
`len()` of the resulting tuple is truthful by construction, so the
`gpr_malloc` size and the fill loop can no longer disagree — in either
direction. The rest of the function is unchanged.

Two design points, both deliberate:

- **Stored back into `self._operations`, not a local.** `event()`
  iterates `self._operations` to `un_c()` each operation. A local-only
  materialization would leave `event()` re-iterating the hostile
  sequence, yielding fresh never-`c()`d operations whose `un_c()` would
  destroy uninitialized byte buffers (e.g. `SendMessageOperation.un_c`
  calls `grpc_byte_buffer_destroy` on `_c_message_byte_buffer`, which is
  only set by `c()`). Storing the tuple back makes `event()` `un_c()`
  exactly the objects `prepare()` `c()`d. The same holds for open PR
  #43714's `release()`, which indexes `self._operations[index]` and
  calls `un_c()` on them (see §7b).
- **Behavior note:** `BatchOperationEvent.batch_operations` now returns
  a tuple when the caller passed a list (same elements, same order,
  same `len()`). Legitimate callers iterate it / take its length
  (`cygrpc_test.py::test_6522` does exactly that); no identity
  comparison against the caller's original object is made anywhere in
  the repo. Well-formed operations (tuple/list, the overwhelmingly
  common case) are otherwise unaffected.

Deliberately NOT changed:

- `metadata.pyx.pxi` `_store_c_metadata` — the metadata-array fix lives
  in the L947-C6-C9 pack/diff; this diff touches a different file, so
  the two diffs apply independently (see §7 for the fold question).
- `credentials.pyx.pxi`, `operation.pyx.pxi`, `channel.pyx.pxi` — no
  change needed; `prepare()` is the choke point for all batch entries.

## 6. Tests

Two regression tests, both in the repo's existing test file
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, already registered in `tests/tests.json` — no new test
files, no BUILD/tests.json changes needed). Both mirror lane leg E21E
exactly: a dead UDS channel, an integrated call with the minimal first
batch, then `operate()` with the lying sequence, then heap churn.

### C7 — `test_operate_with_under_reported_length_operations` (500-count crash repro)

- Helper `_UnderReportedLengthOperations(count)`: `len()==1`, yields
  `count` `SendMessageOperation`s. Helper `_dead_call_for_operate_test()`
  builds the dead channel + integrated call; helper
  `_operate_with_lying_operations()` runs `operate()` + churn and closes
  the channel.
- Asserts `operate()` returns True (or raises a clean `ValueError` if
  core rejects the 500-operation batch with error 8, as it did for
  `nops=1000` in E22), then survives the churn.
- Pre-fix behavior: SIGSEGV (rc=139, rip=0x0) — the same crash as E21E,
  so this test fails loudly (process abort) on unfixed code.
- Guard against a vacuous pass: `operate()` returns False without
  running `prepare()` when the call has no outstanding work
  (`_operate_from_integrated_call` checks `call_state.due` first). The
  test asserts True, so a lost race fails loudly instead of passing
  silently. (The lane's E21E ran `operate()` synchronously after the
  integrated call in both rounds and crashed both times, i.e. `prepare()`
  ran; the initial batch's completion is delivered via the CQ spin
  thread, which needs scheduling, so the synchronous `operate()` wins
  the race in practice. No live negative-control run of the new test
  itself was done this turn — see §9.)

### Small-count — `test_operate_with_small_under_reported_length_operations` (5-count latent-write check)

- Same shape with count 5. Pre-fix behavior, stated honestly: rc=0 —
  the overflow write is latent at 5 ops (lane legs E21/E21B/E21C), so
  this is a correctness guard, not a deterministic crash reproducer; it
  cannot by itself prove the latent write is gone. The 500-count test
  above is the crashing proof. It pins the small-count shape so a
  regression cannot hide behind the 500-count threshold.

### Test validation done this turn (no C-extension build)

- `python3 -m py_compile` on the test file: OK.
- Import check against the 1.86.0 wheel (`poc-venv` python, stub package
  loader because `tests/__init__.py` needs the `coverage` module, which
  is absent from `poc-venv` — a pre-existing environment quirk, not a
  problem with this file; the repo's own runner provides it): the module
  imports cleanly; both new test methods exist; the lying sequence
  behaves as specified (`len()==1`, yields 500 / 5
  `SendMessageOperation`s).
- The `.pyx` change is plain-Python-level statements
  (`self._operations = tuple(self._operations)`,
  `self.c_nops = len(self._operations)`) plus comment lines, matching
  the `tuple(...)` idiom already used in `metadata.pyx.pxi`; no Cython
  toolchain is installed in this sandbox (`import Cython` fails in both
  `poc-venv` and system python3), so no Cython parse was possible here.
  No build of the C extension was attempted (per task scope).

## 7. Relationship to earlier reports — fold vs separate (evidence only)

**The fold decision itself is the PARENT's. This section supplies
evidence only; it does not decide the filing.**

### (a) YES — C7's fix IS the B15/B10 fix scoped in the L947-C6-C9 pack

Verified firsthand this turn by reading `PR-PACK-L947-C6-C9.md` §5 and
§7:

- L947 pack §5 ("Deliberately NOT changed"): "`tag.pyx.pxi`
  `_BatchOperationTag.prepare` (`c_nops = len(...)` → `gpr_malloc` →
  iterate operations) — the analogous len/iter mismatch for the
  OPERATIONS list (L928-C9 legs B15/B10). Different function, different
  file, and no L947-C6/C9 trigger flows through it. It belongs to the
  L928-C9 fix, not to this combined pack."
- L947 pack §7, Option A (fold into the L928-C9 fix/PR): "one PR whose
  diff is this `metadata.pyx.pxi` change PLUS the `tag.pyx.pxi` ops
  materialization (`operations = tuple(operations)` in `prepare()`),
  with the PR body citing L928-C9 (B14/B15/B02/B10) and both L947
  triggers (C6 plugin path, C9 groomed SIGBUS / R-L928-2). ... folding
  does NOT require changing this diff — the ops hunk touches a different
  file, so it applies cleanly on top."
- C7 is the live-crash proof of exactly that scoped fix: L928-C9 leg
  B15 was `len==1` yields 3 ops (no crash recorded); C7/E21E is
  `len==1` yields 500 ops with a verified SIGSEGV (rc=139 ×2, rip=0x0).
  B10 (`len==2**40` ops → rc=-6 ×2) is the over-report direction of the
  same function, also fixed by this change. The fix shape in §5 above
  is the scoped shape, with one refinement the L947 pack did not spell
  out: the materialized tuple is stored back into `self._operations`
  (not a local) so `event()` `un_c()`s the right objects (see §5).
- **No fold was performed here.** This pack + diff stand alone on disk;
  the parent decides fold-into-L928-C9-PR vs separate PR. Overlap map
  for that decision:
  - `tag.pyx.pxi` `_BatchOperationTag.prepare`: shared by L928-C9
    (B15/B10) and L965-C7 — covered by THIS diff. Any other PR touching
    it conflicts (including a future L928-C9 PR that carries its own ops
    hunk — it must drop the duplicate hunk or rebase onto this one).
  - `metadata.pyx.pxi` `_store_c_metadata`: shared by L928-C9, L947-C6,
    L947-C9 — covered by the L947-C6-C9 diff, NOT by this diff. The two
    diffs touch different files and apply independently.
  - If the parent folds: one PR whose diff is the L947-C6-C9
    `metadata.pyx.pxi` change PLUS this `tag.pyx.pxi` change, with the
    PR body citing L928-C9 (B14/B15/B02/B10), L947-C6, L947-C9, and
    L965-C7 (E21E, the first live crash of the ops shape).
  - If the parent files separately: this diff is filed as-is (L965-C7
    PR); a later L928-C9 PR MUST rebase to drop its now-duplicate
    `tag.pyx.pxi` hunk and cite this PR as covering B15/B10.

### (b) Open PR #43714 does NOT dup-block C7 — verified firsthand this turn

- PR #43714, "[Python] Fixed `CallbackWrapper` and `BatchOperationTag`
  leak", state **open**, unmerged (GitHub API, fetched this turn).
- Its `tag.pyx.pxi` hunk (29+/4−, read firsthand from the PR diff this
  turn) ONLY adds `c_prepared` bookkeeping + a `release()` method +
  `@cython.no_gc_clear` on the class + `__dealloc__` calling
  `release()`; it does NOT touch the `c_nops = len(...)` /
  `gpr_malloc` / iterate contract in `prepare()` — the three lines that
  overflow are byte-identical before and after #43714. C7 is NOT
  dup-blocked by it.
- **Rebase note:** #43714 touches the same class and the same
  `prepare()` function (it adds `self.c_prepared += 1` inside the fill
  loop and `self.c_ops = NULL` / `self.c_prepared = 0` in `__cinit__`),
  so if #43714 lands first, this diff must be rebased onto it (context
  offsets; the `tuple()` materialization itself does not conflict
  semantically with the leak fix — the two fixes compose: materialize
  first, then `c_prepared` counts the materialized ops). The pack
  records this so the filing step does not apply blindly.
- #43714's own test files (`_batch_operation_tag_leak_test.py`,
  `batch_operation_tag_leak_test.py`, `callback_wrapper_leak_test.py`)
  test leaks, not len/iter mismatch — no overlap with the §6 tests.
- Note: #43714's `release()` indexes `self._operations[index]` and
  calls `un_c()` on them, which is consistent with — and in fact assumes
  — the §5 design choice of storing the materialized tuple back into
  `self._operations`.

### Same-sink neighbours that are NOT folded here

- M23E (metadata-array 500-count overflow) ≡ L928-C9 fix site — covered
  by the L947-C6-C9 diff, not this one. L965-C5 ≡ L947-C5 fix site;
  L965-C1/C2/C3/C4/C6 are distinct functions with their own packs.

## 8. Dup screen (coordinator-run, 2026-12-05 ~22:5x PKT)

Fresh GitHub API dup screen run by the coordinator this turn (10 MCP
`search_issues` queries over the L965 family, recorded here verbatim
from the coordinator's brief; not re-run by this worker). Verdict:
**CLEAN for C7.**

- 10 MCP queries, totals **181/10/17/220/13/0/9/0/0/2**.
- **PR-scoped `BatchOperationTag` query: total 2** — open PR **#43714**
  (leak fix, §7b — not a competing overflow fix) + closed **#18218**
  (neither is a competing overflow fix).
- No open upstream issue or PR matches the ops-array len/iter overflow
  trigger; no already-filed PR of ours covers this fix site.

## 9. Master-build re-test status — OWED

- **OWED, not done.** All proof so far (lane + coordinator re-runs) is
  on the released grpcio 1.86.0 wheel, not on a master build (wheel
  caveat R-L686-2, parent-owned). C7 has no master-build proof.
- No master proof is claimed anywhere in this pack. The two regression
  tests in §6 are the vehicle for that re-test once a master build
  exists (the 500-count test should abort pre-fix and pass post-fix;
  the 5-count test asserts clean completion).
- Live negative-control runs of the NEW test methods were not done this
  turn: the gate was blocked by active sibling lanes (other L965
  worktrees live at the time), and the task scope requires only
  syntax/import checks, which were done (§6). The trigger path itself
  is lane-proven via E21E (rc=139 ×2, plain + MC3).

## 10. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L965-C7.md` (this file).
- **Diff:** `diffs/l965-c7.diff` — 163 lines, 2 files, **+126/−1**,
  SHA256 `0627720313b531331f8b749e19e0c628ed759948c3317f83f2510b75eef87f35`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/tag.pyx.pxi` (+16/−1; fix,
    lines 58–78) — fixed SHA256
    `79a956f912f99a96da20c244533b91a93833bff50d98d11013cb15cc92673b37`
    (pre-fix `3ea1c5e99cc53be5ae200b605461dd090586e956ae0dda7548b26b8459150666`).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (+110/−0; two regression tests + helpers) — fixed SHA256
    `c1f1c4b6fd14caa82257e6b1163cc5cc369589c09d9c5d97b2bd6c05b7dd50a8`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** both changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix.
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree `grpc/pr-work/l965-c7-verify`, removed afterwards):
  `git apply --check` CLEAN; `git apply` OK and both resulting files
  BYTE-IDENTICAL to the fixed worktree files (`cmp` clean);
  `git apply -R --check` CLEAN; reverse apply OK and the tree returned
  to clean (0 diff lines).
- **Worktree:** `grpc/pr-work/l965-c7` (detached HEAD fork master
  `47536d69f6`, only the 2 fix files modified; sparse-checkout extended
  with `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit`).
- **(a)/(b) verified firsthand this turn:** (a) YES, C7's fix is the
  B15/B10 ops fix scoped (not included) in `PR-PACK-L947-C6-C9.md` §5/§7
  — recorded in §7a, no fold performed, parent decides. (b) #43714
  verified firsthand from its live diff: open, unmerged, leak-only
  (`c_prepared` + `release()`), does not change the len/malloc/iterate
  contract — C7 not dup-blocked; rebase owed if #43714 lands first.
- **Rules observed:** no PR/issue opened, pushed, or commented on; no
  `git push` of any kind; no crons/schedules; no files deleted; no
  VIRUSBABAA; no live probe run (gate blocked — §9); no liveness check
  run (wave worker, not a self-ping driver).
