# PR Pack — L947-C6 + L947-C9 (combined, one fix site)

**Findings:** L947-C6 (HIGH) + L947-C9 (HIGH), both live-verified on the
released grpcio 1.86.0 wheel (loopback/UDS only).
**Fix:** one change in one function — materialize the metadata sequence once
in `_store_c_metadata` (`metadata.pyx.pxi`).
**Diff:** `diffs/l947-c6-c9.diff` — 3 files, +142/−0, SHA256
`3d05b99e8e5869f0ee7cdf0f144b303b2d9d437d7018a5a5220e81380599fb5b`.
**Worktree:** `grpc/pr-work/l947-c6-c9` (detached HEAD, fork master
`47536d69f6`).
**Status:** pack + diff on disk only. No PR/issue opened, nothing pushed,
nothing deleted, no crons created. Master-build re-test OWED for both
findings (see §8). Fold-vs-separate decision is the PARENT's — evidence
only in §7, no decision made here.

Pins: upstream master HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`;
fork master `47536d69f640e3cab2fd79eb67800537db9cb51c`. All three changed
files are byte-identical between hunt HEAD `507a9537` and fork master
`47536d69` before the fix (verified firsthand this turn; `metadata.pyx.pxi`
SHA `4dac6ac5afbc0cabe3410e40c946199259d8533d8697a68cc0f1bb0782c73ae6`
matches the SHA recorded in the L928 note).

Evidence source: `lanes/L947/L947-rce-python-cext-2-NOTE.md`, note SHA
`9b2fe2b9` (body lines 1–374), verdict VERIFIED HIGH; L928 background in
`lanes/L928/L928-rce-python-cext-1-NOTE.md`, note SHA `355e63fb`.

## 1. Issue

Two independently live-verified HIGH crashes that share a single fix site.
Both are `len()`-vs-iteration mismatches in the metadata path: the Cython
layer sizes a `gpr_malloc` from `len(seq)` and then fills the array by
iterating `seq`, so a sequence whose `__len__` disagrees with its iterator
breaks the allocation/iteration contract.

### L947-C6 — metadata-plugin callback len/iter mismatch → malloc abort (HIGH)

- Trigger: a credentials plugin (`grpc.metadata_call_credentials`) whose
  callback returns a sequence with `len()==1` that yields 5 pairs
  (`MoreSeq` in the lane PoC). The plugin path
  (`credentials.pyx.pxi` `_get_metadata` → callback →
  `_store_c_metadata`) writes 5 entries into a 1-entry malloc →
  `malloc(): corrupted top size`, SIGABRT.
- Leg D11 (UDS server + `grpc.metadata_call_credentials` plugin +
  `secure_channel` with
  `composite_channel_credentials(local_channel_credentials(UDS), creds)`):
  **rc=-6 ×2** (lane run + coordinator re-run firsthand: D11 rc=-6 ×2).
  Log evidence on disk: `lanes/L947/logs/d11_r1.log` and `d11_r2.log`
  (29 bytes each) both contain exactly `malloc(): corrupted top size`.
- New trigger, not a re-report of L928-C9: same fix site, but the hostile
  sequence arrives through the metadata-plugin callback, a path L928 did
  not probe (L928's B14 leg passed the lying sequence directly as batch-op
  metadata).

### L947-C9 — R-L928-2 RESOLVED: groomed uninit-read crash, SIGBUS (HIGH)

- Trigger: a metadata sequence with `len()==1000` that yields only 2 real
  pairs (`HostileSeq(1000)`). `_store_c_metadata` mallocs a 96000-byte
  array (sizeof(grpc_metadata) = 96 at HEAD: 2× 32-byte slices + 32-byte
  internal_data), leaving 998 entries uninitialized; core reads them in
  metadata validation (per-byte table-driven key-validation scan).
- Leg G1 (ctypes 0x41-fill grooming of exact-size 96000-byte glibc chunks,
  then hostile `HostileSeq(1000)` integrated call):
  - Plain runs: **SIGBUS rc=-7 in 2 of 5 runs** (0/2 first batch, 2/2
    full-suite run, 0/1 preload re-run) — heap-reuse-dependent.
  - Under `MALLOC_CHECK_=3`: **SIGBUS rc=135 in 4/4 runs**
    (deterministic). Coordinator re-ran firsthand from a copy: plain G1
    rc=0 ×2 (reuse-dependent, as the note records), `MALLOC_CHECK_=3`
    rc=135 ("Bus error") ×2.
  - Fault evidence: `Fatal Python error: Bus error` in `_integrated` →
    `integrated_call`; LD_PRELOAD backtrace puts the fault in cygrpc.so at
    offset `0x98a5a4`, insn `movzbl -0x1(%rbp,%rcx,1),%esi` — a per-byte
    table scan loop (table at file offset `0xdf1100`, values 01/02/04 —
    the metadata key validation table) iterating over an uninit slice's
    bytes. `si_code=SI_KERNEL` (128), `si_addr=(nil)`.
    Log evidence on disk: `lanes/L947/logs/g1_mc3_bt.log` contains
    `Fatal Python error: Bus error`.
  - Other grooming shapes did NOT reproduce (G1B/G2/G3/G3B/G3C — the
    malloc'd array lands on fresh zeroed memory, so core rejects the empty
    keys and the call proceeds with the real pairs only). The 0x41 +
    `MALLOC_CHECK_=3` combination is the reproducing shape.
- This closes residual R-L928-2 as a VERIFIED crash with honest limits
  (allocator / reuse dependent; deterministic under `MALLOC_CHECK_=3`
  with grooming).

## 2. Root cause (shared)

`_store_c_metadata` (`src/python/grpcio/grpc/_cython/_cygrpc/metadata.pyx.pxi:27-48`
at HEAD `507a9537`) does:

```cython
metadatum_count = len(metadata)
...
c_metadata[0] = <grpc_metadata *>gpr_malloc(
    metadatum_count * sizeof(grpc_metadata))
for index, (key, value) in enumerate(metadata):
    ...
    c_metadata[0][index].key = _slice_from_bytes(encoded_key)
    c_metadata[0][index].value = _slice_from_bytes(encoded_value)
```

`len()` and iteration are two separate calls on the same Python object,
and nothing requires them to agree. A hostile (or buggy) sequence breaks
the contract in both directions:

- **Under-report** (`len()==1`, yields 5): heap overflow — 5 entries
  written into a 1-entry allocation (L947-C6 via the plugin callback;
  L928-C9 B14 via direct batch-op metadata).
- **Over-report** (`len()==1000`, yields 2): 998 uninitialized
  `grpc_metadata` entries handed to core, which reads them during
  metadata validation (L947-C9; L928-C9 B01/B04/B16 were the same shape
  but stayed clean on the lane's heap shapes — core rejected the empty
  keys — until L947's grooming made the uninit bytes non-zero).
- **Huge over-report** (`len()==2**40`): the allocation itself aborts
  (L928-C9 B02, rc=-6 ×2 — deterministic DoS; also fixed by this change,
  since `len()` is now taken of the materialized tuple).

Both L947 triggers flow through this one function — it is the choke point
for every metadata consumer:

- `credentials.pyx.pxi:53` — `_get_metadata` plugin callback (C6 trigger).
- `operation.pyx.pxi:37` — `SendInitialMetadataOperation.c()` (C9 trigger,
  via the public `metadata=` call argument).
- `operation.pyx.pxi:105` — `SendStatusFromServerOperation.c()` (trailing
  metadata; same contract, same fix).

No other site needs to change for these two findings: materializing once
inside `_store_c_metadata` covers all three callers.

## 3. Impact

- **L947-C6:** deterministic process abort (SIGABRT, `malloc(): corrupted
  top size`) from a metadata plugin returning a lying sequence. Any
  process that makes an RPC through a channel using such a plugin crashes.
  Threat model (same as L708/L715/L777/L928): Python code in the process
  calls the importable `grpc._cython.cygrpc` entry points with
  attacker-influenced objects; here the plugin itself supplies the hostile
  sequence. Severity HIGH (reliable abort; heap corruption, not just DoS —
  the overflow writes attacker-influenced slices past the allocation).
- **L947-C9:** process crash (SIGBUS) from a hostile metadata argument on
  an ordinary RPC call, once the heap is groomed; deterministic under
  `MALLOC_CHECK_=3` with grooming, reuse-dependent on plain runs.
  Severity HIGH (crash; the faulting read walks uninitialized memory
  through core's metadata validation).
- Both are local-process crashes (loopback/UDS only in the proof); no
  network attacker without a foothold in the process is claimed.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in `~/workspace/bounty-grpc/poc-venv`
(`grpc.__version__ == 1.86.0`). Harness: `lanes/L947/poc_l947.py`
(one test per id, fresh subprocess each) + `run_l947.py` (×2 runner).

```sh
cd ~/workspace/bounty-grpc/lanes/L947
V=~/workspace/bounty-grpc/poc-venv/bin/python

# C6 — metadata-plugin len/iter mismatch (D11), run twice:
$V poc_l947.py D11        # rc=-6, stderr: "malloc(): corrupted top size"
$V poc_l947.py D11        # rc=-6 again (lane + coordinator re-run: ×2)

# C9 — groomed uninit-read (G1), plain, run twice:
$V poc_l947.py G1         # rc=-7 on 2/5 lane runs; rc=0 on coordinator re-run ×2
                          # (reuse-dependent — see §1 C9 counts)

# C9 — deterministic shape, run twice:
MALLOC_CHECK_=3 $V poc_l947.py G1   # rc=135 "Bus error" ×2 (lane 4/4; coordinator ×2)
MALLOC_CHECK_=3 $V poc_l947.py G1   # rc=135 again
```

Observed pins (lane + coordinator re-runs agree):

| Leg | Command | Observed |
|-----|---------|----------|
| D11 (C6) | `poc_l947.py D11` | rc=-6 ×2, `malloc(): corrupted top size` |
| G1 (C9) plain | `poc_l947.py G1` | SIGBUS rc=-7 in 2/5 lane runs; rc=0 ×2 coordinator re-run |
| G1 (C9) MC3 | `MALLOC_CHECK_=3 poc_l947.py G1` | rc=135 ("Bus error") ×2 coordinator, 4/4 lane; fault cygrpc+0x98a5a4 |

D11's exact trigger (from `poc_l947.py`, function `d11`): UDS server +
plugin `EvilPlugin.__call__` doing `callback(MoreSeq(), None)` where
`MoreSeq.__len__` returns 1 and `__iter__` yields 5 pairs, attached via
`grpc.metadata_call_credentials(EvilPlugin())` +
`composite_channel_credentials(local_channel_credentials(UDS), creds)` +
`secure_channel("unix:"+sock, cc)`, then `ch3.unary_unary("/t/M")(b"hi",
timeout=5)`.

G1's exact trigger (from `poc_l947.py`, function `g1`): 400×
`ctypes.create_string_buffer(96000)` filled with `0x41`, freed, `gc.collect()`,
then `SendInitialMetadataOperation(HostileSeq(1000), 0)` +
`SendCloseFromClientOperation(0)` via an integrated call, where
`HostileSeq(1000).__len__` returns 1000 and `__iter__` yields 2 pairs.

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

Deliberately NOT changed (see §7 for why this matters at filing time):

- `credentials.pyx.pxi` `_get_metadata` — no second materialization
  there; the callback's metadata flows into `_store_c_metadata`, so one
  choke-point fix covers the plugin path (C6).
- `tag.pyx.pxi` `_BatchOperationTag.prepare` (`c_nops = len(...)` →
  `gpr_malloc` → iterate operations) — the analogous len/iter mismatch
  for the OPERATIONS list (L928-C9 legs B15/B10). Different function,
  different file, and no L947-C6/C9 trigger flows through it. It belongs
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

Two regression tests, one per trigger, in the repo's existing test files
(no new test files, no BUILD/tests.json changes needed).

### C6 — `test_uds_metadata_plugin_length_mismatch`
File: `src/python/grpcio_tests/tests/unit/_local_credentials_test.py`,
method at line 132 (class `LocalCredentialsTest`).

- Setup mirrors leg D11 exactly: UDS server with
  `local_server_credentials(UDS)`; client `secure_channel` with
  `composite_channel_credentials(local_channel_credentials(UDS),
  metadata_call_credentials(_LyingLengthMetadataPlugin()))`; the plugin
  returns `_UnderReportedLengthMetadata` (`len()==1`, yields the 5 pairs
  `(b"a", b"1")…(b"e", b"5")`). Socket path is a fresh
  `tempfile.TemporaryDirectory()` (unlike `test_uds`'s fixed
  `/tmp/grpc_fullstack_test` path, so parallel runs cannot collide).
- Asserts the call returns `b"abc"` (i.e. the process does not abort)
  and the server's recorded `invocation_metadata()` contains exactly the
  5 plugin pairs (via `test_common.metadata_transmitted`).
- Pre-fix behavior: SIGABRT (`malloc(): corrupted top size`) — the same
  crash as D11, so this test fails loudly (process abort) on unfixed code.
  (Live negative-control run of the new test itself was NOT done this turn
  — gate was blocked by active sibling lanes; see §9. The trigger path is
  lane- + coordinator-proven via D11.)

### C9 — `testUnaryUnaryWithOverReportedLengthMetadata`
File: `src/python/grpcio_tests/tests/unit/_metadata_test.py`, method at
line 226 (class `MetadataTest`, reuses its `setUp`/`tearDown` server +
channel and its `handle_unary_unary` handler, which validates the
invocation metadata server-side).

- Passes `_OverReportedLengthMetadata` (`len()==1000`, yields exactly the
  two `_INVOCATION_METADATA` pairs) as the call's `metadata=` argument
  on a unary-unary call; asserts the response and the initial/trailing
  metadata are transmitted as in `testUnaryUnary`.
- Pre-fix behavior, stated honestly: on a plain run the unfixed code
  usually survives too (the crash needs heap grooming — G1 plain was
  2/5), so this is a correctness assertion (the call completes with the
  two real pairs), not a deterministic crash reproducer. Under grooming +
  `MALLOC_CHECK_=3` the unfixed code crashes (SIGBUS, §4); with the fix
  the call is safe in all shapes.

### Test validation done this turn (no C-extension build)

- `python3 -m py_compile` on both test files: OK.
- Import check against the 1.86.0 wheel (`poc-venv` python, stub package
  loader because `tests/__init__.py` needs the `coverage` module, which
  is absent from `poc-venv` — a pre-existing environment quirk, not a
  problem with these files; the repo's own runner provides it): both
  modules import cleanly; both new test methods exist; the lying
  sequences behave as specified (C6: `len()==1`, yields 5 pairs; C9:
  `len()==1000`, yields the 2 real pairs); `metadata_transmitted`
  assertions evaluate `True` on representative transmitted metadata.
- The `.pyx` change is a single plain-Python statement
  (`metadata = tuple(metadata)`) plus comment lines, matching the
  `tuple(...)` idiom already used in the same file; no Cython toolchain
  is installed in this sandbox (`import Cython` fails in both
  `poc-venv` and system python3), so no Cython parse was possible here.
  No build of the C extension was attempted (per task scope).

## 7. Relationship to earlier reports — fold vs separate (evidence only)

**The fold decision itself is the PARENT's. This section supplies evidence
only; it does not decide the filing.**

- **Shared fix site, verified firsthand:** L947-C6, L947-C9, and L928-C9's
  metadata legs (B14 under-report, B02 huge over-report) are all fixed by
  the SAME one-line change in `_store_c_metadata` (`metadata.pyx.pxi:42`).
  Two (or three) separate diffs touching that function would overlap and
  conflict at apply time — hence this one combined pack + one diff
  carrying both L947 triggers as evidence.
- **L928-C9** (`lanes/L928/...-NOTE.md` §1 C9): `len()`/iteration mismatch
  in metadata + batch ops. Its metadata legs (B14, B02) are covered by
  this diff. Its OPERATIONS legs (B15 `len==1` yields 3 ops, B10
  `len==2**40` ops → rc=-6 ×2) live in a DIFFERENT function,
  `_BatchOperationTag.prepare` (`tag.pyx.pxi:58-69`), which this diff
  deliberately does not touch. L928-C9 has no pack/diff on disk yet
  (checked this turn: no `PR-PACK-L928*` / `diffs/l928*` exists).
- **Option A — fold into the L928-C9 fix/PR:** one PR whose diff is this
  `metadata.pyx.pxi` change PLUS the `tag.pyx.pxi` ops materialization
  (`operations = tuple(operations)` in `prepare()`), with the PR body
  citing L928-C9 (B14/B15/B02/B10) and both L947 triggers (C6 plugin
  path, C9 groomed SIGBUS / R-L928-2). Pros: a single PR closes all three
  findings; no overlapping diffs ever exist. Cons: the L928-C9 PR grows
  by one more hunk (the ops fix) that still has to be written and
  verified. Note: folding does NOT require changing this diff — the ops
  hunk touches a different file, so it applies cleanly on top.
- **Option B — file this as a separate combined PR (L947-C6 + L947-C9):**
  this diff is filed as-is. Pros: the two L947 findings ship now with no
  further work. Cons: a later L928-C9 PR MUST be rebased to drop its now-
  duplicate `metadata.pyx.pxi` hunk and keep only the `tag.pyx.pxi` ops
  fix — otherwise the two PRs conflict on `metadata.pyx.pxi` at apply
  time (both change the same lines of `_store_c_metadata`). The L928-C9
  PR body would then need to cite this PR as covering its metadata legs.
- **Overlap map (for the parent's filing step):**
  - `metadata.pyx.pxi` `_store_c_metadata`: shared by L928-C9, L947-C6,
    L947-C9 — covered by THIS diff. Any other PR touching it conflicts.
  - `tag.pyx.pxi` `_BatchOperationTag.prepare`: L928-C9 only (B15/B10) —
    NOT in this diff; belongs to whichever PR carries L928-C9.
  - `credentials.pyx.pxi` `_get_metadata`: no change needed in either
    option (the plugin path is fixed via the choke point).
- **Same-sink neighbours that are NOT folded here:** L947-C3 ≡ L928-C4
  sink and L947-C4 ≡ L928-C8 sink share fault addresses, not fix sites —
  different functions, separate packs. Not relevant to this decision.

## 8. Dup screen (coordinator-run, 2026-12-05 ~22:2x PKT)

Fresh GitHub API dup screen run by the coordinator this turn (10 MCP
`search_issues` queries over the L947 family, recorded here verbatim from
the coordinator's brief; not re-run by this worker). Verdict: **CLEAN for
both findings.**

- **C6 query** (`repo:grpc/grpc metadata plugin len iteration mismatch
  malloc`): total **10**. Closest hit **#32433** (closed, ASan
  free-on-non-malloc — a different defect, not a len/iter mismatch).
- **C9 query** (`repo:grpc/grpc cygrpc metadata uninitialized read
  SIGBUS`): total **584** (broad query, inflated). Top hits all unrelated
  (Ruby SEGV, gevent, TLS handshake #44039) — no matching report.
- **PR-scoped query** (`repo:grpc/grpc is:pr cygrpc segfault crash`):
  total **7**: our own open PRs **#44112, #44115, #44110** (different fix
  sites) + closed **#42247, #20805** — no matching fix PR.
- No open upstream issue or PR matches either trigger; no already-filed
  PR of ours covers this fix site.

## 9. Master-build re-test status — OWED for both

- **OWED, not done.** All proof so far (lane + coordinator re-runs) is on
  the released grpcio 1.86.0 wheel, not on a master build (wheel caveat
  R-L686-2, parent-owned). Neither finding has master-build proof.
- **C9 is additionally reuse-dependent on plain runs** (SIGBUS 2/5 plain;
  rc=0 ×2 on the coordinator's plain re-run) — a master-build / ASan
  re-test is the right confirmation step for it, as the lane note's
  R-L947-2 records. The deterministic shape (grooming +
  `MALLOC_CHECK_=3`, 4/4 lane / ×2 coordinator) is what a re-test should
  reproduce.
- No master proof is claimed anywhere in this pack. The two regression
  tests in §6 are the vehicle for that re-test once a master build exists
  (the C6 test should abort pre-fix and pass post-fix; the C9 test
  asserts correct completion).
- Live negative-control runs of the NEW test methods were not done this
  turn: the gate was blocked (sibling lanes L935, L951, L956, L957, L958,
  L960, L961 all had live Python probe/server processes running at the
  time), and the task scope requires only syntax/import checks, which
  were done (§6). The trigger paths themselves are lane- + coordinator-
  proven via D11 and G1/G1B.

## 10. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L947-C6-C9.md` (this file).
- **Diff:** `diffs/l947-c6-c9.diff` — 200 lines, 3 files, **+142/−0**,
  SHA256 `3d05b99e8e5869f0ee7cdf0f144b303b2d9d437d7018a5a5220e81380599fb5b`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/metadata.pyx.pxi` (+10/−0;
    fix, line 42) — fixed SHA256
    `237d101b0cddd6f9d3f4032f2d919efe15e068afdd4e3bcb34fba9f0fb19e410`
    (pre-fix `4dac6ac5afbc0cabe3410e40c946199259d8533d8697a68cc0f1bb0782c73ae6`).
  - `src/python/grpcio_tests/tests/unit/_metadata_test.py` (+42/−0; C9
    test, line 226) — fixed SHA256
    `5eea6ad66928766046f063ee88d8472277f1c84e2cf37a43a7123ffb65fdd852`.
  - `src/python/grpcio_tests/tests/unit/_local_credentials_test.py`
    (+90/−0; C6 test, line 132) — fixed SHA256
    `6a70f5dddcf9e6675309aec8be5f2408de869fc8fab6779ee4590b5e68852b72`.
- **Base identity:** all three changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix; also
  `credentials.pyx.pxi`, `operation.pyx.pxi`, `tag.pyx.pxi` verified
  identical between the two (so the diff applies to either base for the
  files it touches).
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree, removed afterwards): `git apply --check` CLEAN;
  `git apply` OK and all three resulting files BYTE-IDENTICAL to the
  fixed worktree files (`cmp` clean); `git apply -R --check` CLEAN;
  reverse apply OK and the tree returned to clean (0 diff lines).
- **Worktree:** `grpc/pr-work/l947-c6-c9` (detached HEAD fork master
  `47536d69f6`, only the 3 fix files modified; sparse-checkout extended
  with `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit`).
- **Rules observed:** no PR/issue opened, pushed, or commented on; no
  `git push` of any kind; no crons/schedules; no files deleted; no
  VIRUSBABAA; no live probe run (gate blocked — §9); no liveness check
  run (wave worker, not a self-ping driver).
