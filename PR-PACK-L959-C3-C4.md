# PR Pack — L959-C3 + L959-C4 (combined, one fix site)

**Findings:** L959-C3 (HIGH) + L959-C4 (HIGH), both live-verified on the
released grpcio 1.86.0 wheel (loopback/UDS only).
**Fix:** one change in one function — materialize the metadata sequence once
in `_store_c_metadata` (`metadata.pyx.pxi`).
**Diff:** `diffs/l959-c3-c4.diff` — 2 files, +200/−0, SHA256
`0d95de8a3d5e328efac1d497ed46741cf29c92151ccda842af776990d2e0e806`.
**Worktree:** `grpc/pr-work/l959-c3-c4` (detached HEAD, fork master
`47536d69f6`).
**Status:** pack + diff on disk only. No PR/issue opened, nothing pushed,
nothing deleted, no crons created. Master-build re-test OWED for both
findings (see §8). Fold-vs-separate decision is the PARENT's — evidence
only in §7, no decision made here.

> **OVERLAP — READ FIRST.** This pack's fix hunk is **byte-identical** to
> the fix hunk in the already-existing combined pack
> `PR-PACK-L947-C6-C9.md` / `diffs/l947-c6-c9.diff` (verified this turn by
> diffing the two hunks; the fixed `metadata.pyx.pxi` SHA
> `237d101b0cdd6f9d3f4032f2d919efe15e068afdd4e3bcb34fba9f0fb19e410` is
> identical in both). The C6+C9 pack covers the same `_store_c_metadata`
> fix site for the credentials-plugin trigger (L947-C6) and the groomed
> uninit-read trigger (L947-C9); this pack covers the same site for the
> two server-side triggers (C3 trailing, C4 initial). **Two separate PRs
> carrying these two diffs would conflict at apply time** — both change
> the same lines of `_store_c_metadata`. This pack is built as if it were
> the C3+C4 filing, with the overlap called out so the PARENT can
> reconcile/fold the two packs into one filing. No separate PR is assumed
> here, and nothing has been filed.

Pins: upstream master HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`;
fork master `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files
are byte-identical between hunt HEAD `507a9537` and fork master `47536d69`
before the fix (verified firsthand this turn; `metadata.pyx.pxi` SHA
`4dac6ac5afbc0cabe3410e40c946199259d8533d8697a68cc0f1bb0782c73ae6`
matches the SHA recorded in the L959 note, and `cygrpc_test.py` SHA
`88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`
matches on both).

Evidence source: `lanes/L959/L959-rce-python-cext-3-NOTE.md`, note SHA
`abba9974` (body lines 1–353, verified this turn with
`head -n 353 <note> | sha256sum`), verdict VERIFIED HIGH; §1 C3/C4 and
§7 rows 3–4. L928 background in
`lanes/L928/L928-rce-python-cext-1-NOTE.md`; L947 background in
`lanes/L947/L947-rce-python-cext-2-NOTE.md`.

## 1. Issue

Two independently live-verified HIGH crashes that share a single fix site
with L928-C9 and L947-C6. Both are `len()`-vs-iteration mismatches in the
metadata path: the Cython layer sizes a `gpr_malloc` from `len(seq)` and
then fills the array by iterating `seq`, so a sequence whose `__len__`
disagrees with its iterator breaks the allocation/iteration contract.
These two triggers reach the same function from the SERVER side, through
`start_server_batch` — a path neither L928-C9 (client-side batch ops)
nor L947-C6 (credentials-plugin callback) exercised.

### L959-C3 — `SendStatusFromServerOperation` trailing metadata len/iter mismatch → malloc abort (HIGH)

- Trigger: a server-side batch whose `SendStatusFromServerOperation`
  carries trailing metadata as a sequence with `len()==1` that yields 5
  pairs (`MoreSeq` in the lane PoC). `_store_c_metadata` writes 5 entries
  into a 1-entry malloc → `malloc(): corrupted top size`, SIGABRT.
- Leg M01 (UDS server batch, trailing metadata `MoreSeq`):
  **rc=-6 ×2** (r1 plain and r2 under `MALLOC_CHECK_=3`, both abort).
  Coordinator re-ran firsthand from a copy: **rc=134 ×2**. Log evidence
  on disk: `lanes/L959/logs/m01_r1.log` and `m01_r2.log` each contain
  exactly `malloc(): corrupted top size`; `logs/run_all_1.txt` records
  `M01 r1=-6 r2=-6`.
- New trigger, not a re-report of L928-C9: same fix site, but the hostile
  sequence arrives as server-side trailing metadata, a path L928 did not
  probe (L928's B14 leg passed the lying sequence as client-side batch-op
  metadata; L947-C6 passed it through the plugin callback).

### L959-C4 — `SendInitialMetadataOperation` MoreSeq from the SERVER side → malloc abort (HIGH)

- Trigger: a server-side batch whose `SendInitialMetadataOperation`
  carries initial metadata as a `MoreSeq` (`len()==1`, yields 5 pairs).
  Same contract breach, same abort.
- Leg M02 (UDS server batch, initial metadata `MoreSeq`):
  **rc=-6 ×2** (r1 plain and r2 under `MALLOC_CHECK_=3`, both abort).
  Coordinator re-ran firsthand: **rc=134 ×2**. Log evidence on disk:
  `lanes/L959/logs/m02_r1.log` and `m02_r2.log` each contain exactly
  `malloc(): corrupted top size`; `logs/run_all_1.txt` records
  `M02 r1=-6 r2=-6`.
- New trigger, not a re-report: same fix site, server-side initial
  metadata — the fourth trigger family for this one function.

## 2. Root cause (shared)

`_store_c_metadata` (`src/python/grpcio/grpc/_cython/_cygrpc/metadata.pyx.pxi:27-48`
at HEAD `507a9537`, verified verbatim this turn) does:

```cython
cdef void _store_c_metadata(
    metadata, grpc_metadata **c_metadata, size_t *c_count) except *:
  if metadata is None:
    c_count[0] = 0
    c_metadata[0] = NULL
  else:
    metadatum_count = len(metadata)
    if metadatum_count == 0:
      c_count[0] = 0
      c_metadata[0] = NULL
    else:
      c_count[0] = metadatum_count
      c_metadata[0] = <grpc_metadata *>gpr_malloc(
          metadatum_count * sizeof(grpc_metadata))
      for index, (key, value) in enumerate(metadata):
        encoded_key = _encode(key)
        encoded_value = value if encoded_key[-4:] == b'-bin' else _encode(value)
        ...
        c_metadata[0][index].key = _slice_from_bytes(encoded_key)
        c_metadata[0][index].value = _slice_from_bytes(encoded_value)
```

`len()` and iteration are two separate calls on the same Python object,
and nothing requires them to agree. A hostile (or buggy) sequence breaks
the contract in both directions:

- **Under-report** (`len()==1`, yields 5): heap overflow — 5 entries
  written into a 1-entry allocation (L959-C3 via server trailing
  metadata; L959-C4 via server initial metadata; L947-C6 via the plugin
  callback; L928-C9 B14 via direct batch-op metadata).
- **Over-report** (`len()==1000`, yields 2): 998 uninitialized
  `grpc_metadata` entries handed to core, which reads them during
  metadata validation (L947-C9; L928-C9 B02 huge over-report aborts in
  the allocation itself).
- **Huge over-report** (`len()==2**40`): the allocation itself aborts
  (L928-C9 B02, rc=-6 ×2 — deterministic DoS; also fixed by this change,
  since `len()` is now taken of the materialized tuple).

All four trigger families flow through this one function — it is the
choke point for every metadata consumer:

- `operation.pyx.pxi:37` — `SendInitialMetadataOperation.c()` (C4 trigger,
  server-side initial metadata; C9 trigger, client-side initial metadata).
- `operation.pyx.pxi:105` — `SendStatusFromServerOperation.c()` (C3
  trigger, server-side trailing metadata).
- `credentials.pyx.pxi:53` — `_get_metadata` plugin callback (C6 trigger).

No other site needs to change for these two findings: materializing once
inside `_store_c_metadata` covers all three callers.

## 3. Impact

- **L959-C3:** deterministic process abort (SIGABRT,
  `malloc(): corrupted top size`) from a server-side batch carrying a
  lying trailing-metadata sequence. Any process serving RPCs through the
  cygrpc server-batch API with such metadata crashes. Severity HIGH
  (reliable abort; heap corruption, not just DoS — the overflow writes
  attacker-influenced slices past the allocation).
- **L959-C4:** deterministic process abort (SIGABRT, same message) from
  a server-side batch carrying a lying initial-metadata sequence.
  Severity HIGH, same reasoning.
- Both are local-process crashes (loopback/UDS only in the proof); no
  network attacker without a foothold in the process is claimed. The
  threat model is the same as L708/L715/L777/L928/L947: Python code in
  the process calls the importable `grpc._cython.cygrpc` entry points
  with attacker-influenced objects.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in `~/workspace/bounty-grpc/poc-venv`
(`grpc.__version__ == 1.86.0`). Harness: `lanes/L959/poc_l959.py`
(one test per id, fresh subprocess each) + `run_l959.py` (×2 runner,
r2 = `MALLOC_CHECK_=3` for the MC3-marked ids, including M01/M02).

```sh
cd ~/workspace/bounty-grpc/lanes/L959
V=~/workspace/bounty-grpc/poc-venv/bin/python

# C3 — server trailing metadata MoreSeq (M01), run twice:
$V poc_l959.py M01        # rc=-6, stderr: "malloc(): corrupted top size"
$V poc_l959.py M01        # rc=-6 again (lane + coordinator re-run: ×2)
MALLOC_CHECK_=3 $V poc_l959.py M01   # rc=-6 again (r2 leg)

# C4 — server initial metadata MoreSeq (M02), run twice:
$V poc_l959.py M02        # rc=-6, stderr: "malloc(): corrupted top size"
$V poc_l959.py M02        # rc=-6 again (lane + coordinator re-run: ×2)
MALLOC_CHECK_=3 $V poc_l959.py M02   # rc=-6 again (r2 leg)
```

Observed pins (lane + coordinator re-runs agree):

| Leg | Command | Observed |
|-----|---------|----------|
| M01 (C3) | `poc_l959.py M01` | rc=-6 ×2 plain, rc=-6 under `MALLOC_CHECK_=3`; `malloc(): corrupted top size`; coordinator re-run rc=134 ×2 |
| M02 (C4) | `poc_l959.py M02` | rc=-6 ×2 plain, rc=-6 under `MALLOC_CHECK_=3`; `malloc(): corrupted top size`; coordinator re-run rc=134 ×2 |

M01/M02's exact trigger (from `poc_l959.py`, functions `m01`/`m02` via
`_server_batch_leg`): a UDS `cygrpc.Server` + `CompletionQueue`,
`request_call`, then `call.start_server_batch` with
`SendInitialMetadataOperation(initial_md, 0)` and
`SendStatusFromServerOperation(trailing_md, 0, b"x", 0)`, where the
lying side is `MoreSeq()` (`__len__` returns 1, `__iter__` yields the 5
pairs `(b"a", b"1")…(b"e", b"5")`) and the other side is `()`. A plain
`grpc.insecure_channel("unix:"+sock)` client performs the unary call
that drives the server batch.

## 5. Fix

One change, one function. File:
`src/python/grpcio/grpc/_cython/_cygrpc/metadata.pyx.pxi`, function
`_store_c_metadata` (lines 27–58 after the fix; the new code is line 42).

```diff
@@ -30,6 +30,16 @@ cdef void _store_c_metadata(
     c_count[0] = 0
     c_metadata[0] = NULL
   else:
+    # Materialize the sequence exactly once before taking its length:
+    # a hostile sequence may report a len() that disagrees with what its
+    # iterator yields. Sizing the gpr_malloc below from len() while
+    # filling the array from the iterator overflows the buffer when len()
+    # under-reports (heap overflow, e.g. a metadata plugin returning
+    # len()==1 but yielding 5 pairs) and leaves uninitialized entries
+    # for core to read when len() over-reports (e.g. len()==1000 with
+    # only 2 real pairs). Taking len() of the materialized tuple makes
+    # the allocation and the iteration agree by construction.
+    metadata = tuple(metadata)
     metadatum_count = len(metadata)
```

This is exactly the fix shape L928-C9 prescribes ("materialize the
sequence once (`metadata = tuple(metadata)`) and take `len()` of the
materialized tuple"). `tuple()` iterates the sequence once; `len()` of the
resulting tuple is truthful by construction, so the `gpr_malloc` size and
the fill loop can no longer disagree — in either direction. The rest of
the function is unchanged (the `for index, (key, value) in
enumerate(metadata)` loop now iterates the materialized tuple).

Deliberately NOT changed:

- `credentials.pyx.pxi` `_get_metadata` — no second materialization
  there; the callback's metadata flows into `_store_c_metadata`, so one
  choke-point fix covers the plugin path (C6).
- `tag.pyx.pxi` `_BatchOperationTag.prepare` (`c_nops = len(...)` →
  `gpr_malloc` → iterate operations) — the analogous len/iter mismatch
  for the OPERATIONS list (L928-C9 legs B15/B10). Different function,
  different file, and no L959-C3/C4 trigger flows through it. It belongs
  to the L928-C9 fix, not to this combined pack.

Behavior notes:

- Well-formed metadata (tuple/list of pairs, the overwhelmingly common
  case) is unaffected: `tuple()` of a tuple/list yields the same pairs,
  same order, same `len()`.
- Benign side effect: unsized iterables (e.g. generators) are now
  accepted instead of raising `TypeError` from `len()` — a widening, not
  a restriction. No new error path is introduced for lying sequences;
  the true pairs are transmitted.
- The `tuple()` idiom is already used in this file (`_metadata()` builds
  `tuple(...)` at line ~79).

## 6. Tests

Two regression tests, one per trigger, in the repo's existing cygrpc test
file (no new test files, no BUILD/tests.json changes needed — both test
classes are already registered in `tests.json`).

File: `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
methods in `ServerClientMixin` (so each runs under both
`InsecureServerInsecureClient` and `SecureServerSecureClient`).

Shared helper `_echo_with_server_metadata(server_initial_metadata,
expected_initial_metadata, server_trailing_metadata,
expected_trailing_metadata)` mirrors `test_echo`: client
`integrated_call` (empty client metadata, one message, close, receive
initial metadata / message / status), server `request_call` → receive
message batch → response batch with the caller-supplied server metadata,
then asserts the client receives the response message, the expected
initial metadata, the expected trailing metadata, and status OK.

Module-level `_UnderReportedLengthMetadata` (`len()==1`, yields the 5
pairs `(b"a", b"1")…(b"e", b"5")`, mirroring the lane's `MoreSeq`
exactly) and `_EXPECTED_SERVER_METADATA` (the same 5 pairs as strings,
per this file's convention — cf. `test_echo`).

### C4 — `test_server_initial_metadata_length_mismatch`

- Server batch passes `_UnderReportedLengthMetadata()` as
  `SendInitialMetadataOperation` metadata and `()` as trailing metadata;
  asserts the client receives exactly the 5 pairs as initial metadata.
- Pre-fix behavior: SIGABRT (`malloc(): corrupted top size`) — the same
  crash as M02, so this test fails loudly (process abort) on unfixed code.

### C3 — `test_server_trailing_metadata_length_mismatch`

- Server batch passes `()` as initial metadata and
  `_UnderReportedLengthMetadata()` as `SendStatusFromServerOperation`
  trailing metadata; asserts the client receives exactly the 5 pairs as
  trailing metadata.
- Pre-fix behavior: SIGABRT (`malloc(): corrupted top size`) — the same
  crash as M01, so this test fails loudly (process abort) on unfixed code.

### Test validation done this turn (no C-extension build)

- `python3 -m py_compile` on `cygrpc_test.py`: OK.
- Lying-sequence behavior verified firsthand (isolated exec of the new
  module-level definitions): `len()==1`, yields exactly the 5 pairs.
- AST check: both new test methods and the helper exist in the file.
- The `.pyx` change is a single plain-Python statement
  (`metadata = tuple(metadata)`) plus comment lines, matching the
  `tuple(...)` idiom already used in the same file — and the hunk is
  byte-identical to the one already carried by the C6+C9 pack (§7).
  No Cython toolchain check and no build of the C extension were
  attempted (per task scope: worktree + git-correct diff only, no builds).
- Live negative-control runs of the NEW test methods were NOT done this
  turn (no master build exists in this sandbox; the trigger paths
  themselves are lane- + coordinator-proven via M01/M02, §4).

## 7. Relationship to earlier reports — fold vs separate (evidence only)

**The fold decision itself is the PARENT's. This section supplies evidence
only; it does not decide the filing.**

- **OVERLAP (stated again, prominently):** the combined pack
  `PR-PACK-L947-C6-C9.md` / `diffs/l947-c6-c9.diff` already exists on disk
  and carries the SAME one-line fix in `_store_c_metadata`
  (`metadata.pyx.pxi:42`) for L947-C6 (plugin path) and L947-C9 (groomed
  uninit-read). This pack's fix hunk is byte-identical to that pack's fix
  hunk (verified this turn: the two hunks diff clean; the fixed
  `metadata.pyx.pxi` SHA `237d101b...` is the same in both). The two
  packs differ only in their TEST files: C6+C9 tests live in
  `_local_credentials_test.py` + `_metadata_test.py`; C3+C4 tests live in
  `_cython/cygrpc_test.py` (different files, no conflict). The
  `metadata.pyx.pxi` hunk is the single point of conflict: **filing both
  diffs as two separate PRs would produce two PRs changing the same lines
  of the same function — the second would conflict at apply time.**
- **Shared fix site, verified firsthand:** L928-C9, L947-C6, L947-C9,
  L959-C3, and L959-C4 are all fixed by the SAME one-line change in
  `_store_c_metadata` (`metadata.pyx.pxi:42`). One fix covers four trigger
  families: client-side batch metadata (L928-C9), credentials-plugin
  callback (L947-C6), server-side trailing metadata (L959-C3), server-side
  initial metadata (L959-C4). The over-report direction (L947-C9 groomed
  SIGBUS, L928-C9 B02) is fixed by the same line.
- **Option A — fold into one PR (recommended shape, parent decides):**
  one PR whose diff is the shared `metadata.pyx.pxi` change plus the
  regression tests from BOTH packs (C6+C9's two tests + C3+C4's two tests,
  in three different test files — they apply cleanly together), with the
  PR body citing L928-C9, L947-C6, L947-C9, L959-C3, and L959-C4. Pros: a
  single PR closes all five findings; no overlapping diffs ever exist.
  Cons: none known — the test files do not overlap, so folding is a pure
  union of the two diffs. Note: folding does NOT require changing this
  diff's fix hunk — it is already the shared hunk.
- **Option B — file this as a separate combined PR (L959-C3 + L959-C4):**
  this diff is filed as-is. Pros: the two L959 findings ship now with no
  further work. Cons: the C6+C9 PR (or this one, whichever lands second)
  MUST be rebased to drop its now-duplicate `metadata.pyx.pxi` hunk and
  keep only its tests — otherwise the two PRs conflict on
  `metadata.pyx.pxi` at apply time. The later PR's body would then need
  to cite the earlier PR as covering the shared fix.
- **Overlap map (for the parent's filing step):**
  - `metadata.pyx.pxi` `_store_c_metadata`: shared by L928-C9, L947-C6,
    L947-C9, L959-C3, L959-C4 — covered by THIS diff AND by the C6+C9
    diff (identical hunk). Any PR touching it conflicts with both.
  - `tag.pyx.pxi` `_BatchOperationTag.prepare`: L928-C9 only (B15/B10) —
    NOT in this diff and NOT in the C6+C9 diff; belongs to whichever PR
    carries L928-C9.
  - `credentials.pyx.pxi` `_get_metadata`: no change needed in either
    option (the plugin path is fixed via the choke point).
  - Test files: `_local_credentials_test.py` + `_metadata_test.py`
    (C6+C9) vs `_cython/cygrpc_test.py` (C3+C4) — disjoint, no conflict.
- **Same-sink neighbours that are NOT folded here:** L959-C1 (bare
  `_GrpcArgWrapper`, `arguments.pyx.pxi`) and L959-C2 (aio
  `_request_registered_call` after shutdown, `aio/server.pyx.pxi`) are
  different functions with different fixes — separate packs, not relevant
  to this decision. L959-C5/G7 is a determinism strengthening of L947-C9,
  not a new row.

## 8. Dup screen (coordinator-run, 2026-12-05 batch 405)

Fresh GitHub API dup screen run by the coordinator this turn (8 MCP
`search_issues` queries over the L959 family, log
`coordrun/dup_l959_fresh.log`, recorded here from the log; not re-run by
this worker). Verdict: **CLEAN for both findings.**

- **C3/C4 query a** (`_store_c_metadata metadata sequence crash`):
  total **6**. Closest hits **#18527** (closed, invalid metadata triggers
  an assert — a different defect, not a len/iter mismatch) and **#22148**
  (closed, ASAN failure in `bm_metadata` — a benchmark harness issue, not
  a len/iter mismatch). Neither is this defect.
- **C3/C4 query b** (`SendStatusFromServerOperation metadata malloc
  abort`): total **26**. Top hits all unrelated (C++ `AddMetadata` data
  transfer, TLS segfault on ARM, deadline handling, plugin-test timeouts)
  — no matching report.
- **PR-scoped query** (`is:pr _store_c_metadata materialize metadata`):
  total **0** — no upstream fix PR.
- Other queries in the batch (C1/C2 families): totals 223/39/10/27 —
  none matching C3/C4.
- No open upstream issue or PR matches either trigger; no already-filed
  PR of ours covers this fix site except the C6+C9 pack's own (unfiled)
  diff, which is the overlap in §7, not a duplicate filing.
- A fresh dup screen is still owed at filing time (parent re-runs).

## 9. Master-build re-test status — OWED for both

- **OWED, not done.** All proof so far (lane + coordinator re-runs) is on
  the released grpcio 1.86.0 wheel, not on a master build (wheel caveat
  R-L686-2, parent-owned). Neither finding has master-build proof.
- No master proof is claimed anywhere in this pack. The two regression
  tests in §6 are the vehicle for that re-test once a master build exists
  (both tests should abort pre-fix and pass post-fix).
- Live negative-control runs of the NEW test methods were not done this
  turn: no master build exists in this sandbox, and the task scope is
  worktree + git-correct diff only (no builds). The trigger paths
  themselves are lane- + coordinator-proven via M01 and M02 (§4).

## 10. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L959-C3-C4.md` (this file).
- **Diff:** `diffs/l959-c3-c4.diff` — 229 lines, 2 files, **+200/−0**,
  SHA256 `0d95de8a3d5e328efac1d497ed46741cf29c92151ccda842af776990d2e0e806`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/metadata.pyx.pxi` (+10/−0;
    fix, line 42) — fixed SHA256
    `237d101b0cddd6f9d3f4032f2d919efe15e068afdd4e3bcb34fba9f0fb19e410`
    (pre-fix `4dac6ac5afbc0cabe3410e40c946199259d8533d8697a68cc0f1bb0782c73ae6`).
    The fixed SHA is identical to the C6+C9 pack's fixed SHA for this
    file — the fix hunk is byte-identical (§7).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` (+190/−0;
    C3+C4 tests + helper, methods
    `test_server_initial_metadata_length_mismatch` and
    `test_server_trailing_metadata_length_mismatch`) — fixed SHA256
    `30d7324b6bc37d8a64fa441c416f4459e3bc16dfed0faf0fca10bcdb89b8e319`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** both changed files byte-identical between hunt HEAD
  `507a9537` and fork master `47536d69` before the fix; also
  `operation.pyx.pxi` and `credentials.pyx.pxi` verified identical
  between the two (so the diff applies to either base for the files it
  touches).
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree, removed afterwards): `git apply --check` CLEAN;
  `git apply` OK and both resulting files BYTE-IDENTICAL to the fixed
  worktree files (`cmp` clean); `git apply -R --check` CLEAN;
  reverse apply OK and the tree returned to clean (0 diff lines).
- **Worktree:** `grpc/pr-work/l959-c3-c4` (detached HEAD fork master
  `47536d69f6`, only the 2 fix files modified; sparse-checkout copied
  from the `l947-c6-c9` worktree's pattern).
- **Rules observed:** no PR/issue opened, pushed, or commented on; no
  `git push` of any kind; no crons/schedules; no files deleted; no
  VIRUSBABAA; no live probe run (no builds per task scope — §6, §9); no
  liveness check run (wave worker, not a self-ping driver).
