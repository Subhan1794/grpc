# PR PACK — L994-C2 + L994-C3: None servicer-context arguments → SIGSEGV in aio `cygrpc` (HIGH, combined)

**Status: LIVE-VERIFIED HIGH (wheel-only), PR-READY DRAFT. File only after
the owed master-build re-test + ASan confirmation (see "Master-build
re-test status") and a fresh GitHub API dup screen immediately before
filing (the dup screen in this pack was run by this worker 2026-12-06
~09:2x PKT — see "Dup screen"). The coordinator/parent files; this
worker only drafts.**

- Candidates: L994-C2 (lane leg b04) + L994-C3 (lane leg b05), lane L994,
  note `lanes/L994/NOTE-L994-rce-python-cext-9.md` (note SHA256
  `1a213e3d1a4ab4158aeea7ce1aef30e6653677e7e416cfac4c6a549a735d49ab`,
  verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only. Evidence:
  `lanes/L994/poc_l994.py` (`b04()`, `b05()`), `lanes/L994/run_l994.py`,
  `lanes/L994/logs/b04_r1.log`, `b04_r2.log`, `b05_r1.log`, `b05_r2.log`,
  `lanes/L994/pins/b04-pin.txt`, `b05-pin.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files are
  byte-identical between hunt HEAD and fork master before the fix
  (`aio/server.pyx.pxi` SHA256
  `b8218d167fb8c1b0965b4f641fb79a8e265caa0944d9319d8a3dce6dd095deab`;
  `cygrpc_test.py` SHA256
  `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- Fix diff: `diffs/l994-c2-c3.diff` (SHA-256
  `53f93447be2e690838171819d3ecacdde6e89aa668740a1e283995311836c56b`,
  66 lines, 2 files, +37/−0), generated from a real edit in worktree
  `pr-work/l994-c2-c3` (detached fork master `47536d69`); `git apply
  --check` CLEAN and reverse-apply CLEAN in a pristine fork-master
  worktree (`pr-work/l994-c2-c3-verify`, left in place per task — not
  deleted), applied files byte-identical to the worktree fix (verified
  firsthand by this worker).
- Combined-vs-separate: COMBINED into one PR by this pack (see §7 for
  the evidence). Both findings are the same defect pattern in the same
  file (`aio/server.pyx.pxi`): a typed extension-type `__cinit__`
  parameter accepted as NULL and dereferenced. The two hunks are
  independent, so the parent may still split them into two PRs with no
  rework — but one PR is the coherent unit for review.

## Proposed PR title

`[Python][AIO] Reject None arguments in _ServicerContext and _SyncServicerContext instead of segfaulting`

## 1. Issue

**DETERMINISTIC — not heap-reuse-dependent.** Both crashes are NULL
pointer derefs on directly-constructed objects, not use-after-free:
a None typed argument arrives as a NULL C pointer and is dereferenced
on the first use. Each crashed rc=-11 ×2 on the lane's runs.

**L994-C2 (b04):** `_SyncServicerContext.__new__(_SyncServicerContext,
None)` segfaults at construction. `__cinit__` reads `context._loop`
on a NULL `_ServicerContext*`; the attribute access increfs NULL
(`mov (%rbx),%eax`, `rbx=0x0`).

```python
from grpc._cython import cygrpc
c = cygrpc._SyncServicerContext.__new__(cygrpc._SyncServicerContext, None)  # SIGSEGV
```

| Run | Observed |
|-----|----------|
| b04 r1/r2 (`logs/b04_r1.log`, `b04_r2.log`) | **rc=-11 (SIGSEGV) ×2** — each log ends after the trigger line, i.e. the process died in `__cinit__` before any further output |
| b04 pin (`pins/b04-pin.txt`, verified firsthand) | **signo=11, si_code=1, si_addr=(nil), rip_off `0x83c27a`, insn `8b 03 83 c0 01 74 02 89 03` (`mov (%rbx),%eax; add $1,%eax; ...` — refcount increment on `rbx=0x0`)** |

**L994-C3 (b05):** `_ServicerContext.__new__(_ServicerContext, None,
None, None, None)` builds cleanly, then `await ctx.read()` segfaults.
`__cinit__` stores the None `rpc_state` as a NULL `RPCState*`;
`read()` calls `self._rpc_state.raise_for_termination()`, a
cdef-method (vtable) dispatch on NULL.

```python
from grpc._cython import cygrpc
import asyncio
ctx = cygrpc._ServicerContext.__new__(cygrpc._ServicerContext, None, None, None, None)
asyncio.get_event_loop().run_until_complete(ctx.read())  # SIGSEGV
```

| Run | Observed |
|-----|----------|
| b05 r1/r2 (`logs/b05_r1.log`, `b05_r2.log`) | **rc=-11 (SIGSEGV) ×2** — the log shows the `built:` line, then the process dies on `read()` |
| b05 pin (`pins/b05-pin.txt`, verified firsthand) | **signo=11, si_code=1, si_addr=0x10, rip_off `0x821601`, insn `ff 50 10` (`call *0x10(%rax)` with `rax=0x0` — vtable call on NULL)**, return chain `+0x793da9` → `+0x7a16e2` |

Init-independence (lane legs g07/g08): both triggers crash identically
(-11 ×2) after a Channel was created first, i.e. after `grpc_init`.
These are NULL derefs in `__cinit__`/method dispatch, NOT the
init-order class (L969-C3 / L983-C1).

## 2. Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`
(at hunt HEAD `507a9537`):

- **C2 — `_SyncServicerContext.__cinit__` (:295–299 pre-fix):**
  `def __cinit__(self, _ServicerContext context)` does
  `self._loop = context._loop` with no None check. Cython allows None
  for typed extension-type arguments, so `context` arrives as a NULL
  `_ServicerContext*` and the attribute access increfs NULL.
- **C3 — `_ServicerContext.__cinit__` (:117–124 pre-fix):**
  `def __cinit__(self, RPCState rpc_state, object
  request_deserializer, object response_serializer, object loop)`
  stores `self._rpc_state = rpc_state` with no check. `read()` (:127)
  calls `self._rpc_state.raise_for_termination()` — a cdef dispatch
  on the NULL pointer. The same NULL pointer is dereferenced by
  `write()`, `send_initial_metadata()`, `abort()`, `time_remaining()`,
  `done()` and `cancelled()`, so the guard belongs in `__cinit__`,
  not in `read()` alone.
- Only the typed parameters are guarded. The other `__cinit__`
  parameters are untyped `object`, where None is legitimate (e.g. a
  None (de)serializer means identity) — guarding them would break
  valid use.
- Precedent in the same codebase: `ComputeEngineChannelCredentials`
  (`credentials.pyx.pxi:513-515`) raises `ValueError("Call credentials
  may not be None.")` for a None typed argument, and
  `xds_server_credentials` (`credentials.pyx.pxi:464-466`) raises
  `ValueError("Fallback credentials may not be None.")`. This fix
  mirrors that established idiom; it introduces no new pattern.
- **Why raising in `__cinit__` is safe here (checked firsthand):**
  neither `_ServicerContext` nor `_SyncServicerContext` defines a
  `__dealloc__` — the only `__dealloc__`s in `aio/server.pyx.pxi`
  are `RPCState` (:106) and `AioServer` (:1263). A `__cinit__` raise
  therefore cannot trigger the L983-C1/L987-C1 failure-cleanup class
  (`__dealloc__` → `grpc_shutdown()` with no prior `grpc_init()`).

## 3. Impact

Deterministic SIGSEGV (process crash) in the Python C extension
(`cygrpc`) from one- / two-line, pure-Python triggers against the
importable `grpc._cython.cygrpc` API — no server, no RPC, no network
needed. The faulting instructions dereference NULL directly (an
incref on address 0 for C2; a vtable call through address 0x10 for
C3), i.e. the NULL deref itself, not control flow through
attacker-influenced heap contents — so the severity is High
(reliable local-process crash / DoS), not Critical: no memory
corruption beyond the crash was demonstrated, and the trigger is
cygrpc-level (the public `grpc.aio` API never exposes a bare
`_ServicerContext` / `_SyncServicerContext`; normal construction
always passes real objects). Threat model is the same as
L708/L715/L777/L928/L947/L959/L965: Python code in the process calls
the importable cygrpc entry points with attacker-influenced objects.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in
`~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`).
Harness: `lanes/L994/poc_l994.py` (`b04()`, `b05()`) +
`run_l994.py` (fresh subprocess ×2).

```sh
cd ~/workspace/bounty-grpc/lanes/L994
V=~/workspace/bounty-grpc/poc-venv/bin/python

$V poc_l994.py b04   # rc=-11, log ends after the trigger line
$V poc_l994.py b04   # rc=-11 again
$V poc_l994.py b05   # rc=-11, log shows "built:" then dies on read()
$V poc_l994.py b05   # rc=-11 again
```

Minimal triggers (the whole PoCs — see §1). Observed pins (lane,
re-confirmed firsthand from `pins/b04-pin.txt` / `b05-pin.txt`):
b04: signo=11, si_addr=(nil), rip_off `0x83c27a`, insn
`8b 03 83 c0 01 ...`, `rbx=0x0`. b05: signo=11, si_addr=0x10,
rip_off `0x821601`, insn `ff 50 10`, ret chain `+0x793da9`,
`+0x7a16e2`.

## 5. Fix

Minimal, in the two `__cinit__`s only — mirrors the
`ComputeEngineChannelCredentials` / `xds_server_credentials`
None-guard idiom. No core changes, no API changes, no new files.

`src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`,
`_ServicerContext.__cinit__` (:117–126 post-fix; pre-fix :117–124):

```diff
@@ -119,6 +119,8 @@ cdef class _ServicerContext:
                   object request_deserializer,
                   object response_serializer,
                   object loop):
+        if rpc_state is None:
+            raise ValueError('RPCState may not be None.')
         self._rpc_state = rpc_state
         self._request_deserializer = request_deserializer
         self._response_serializer = response_serializer
```

`_SyncServicerContext.__cinit__` (:295–303 post-fix; pre-fix :295–299):

```diff
@@ -294,6 +296,8 @@ cdef class _SyncServicerContext:
 
     def __cinit__(self,
                   _ServicerContext context):
+        if context is None:
+            raise ValueError('ServicerContext may not be None.')
         self._context = context
         self._callbacks = []
         self._loop = context._loop
```

1. **C3: refuse a None `rpc_state`.** Entry guard in `__cinit__`:
   raise `ValueError('RPCState may not be None.')`. This protects
   every method that dereferences `_rpc_state`, not just `read()`.
2. **C2: refuse a None `context`.** Entry guard in `__cinit__`:
   raise `ValueError('ServicerContext may not be None.')` before
   `context._loop` is read.
3. Nothing else changes: no `read()`-level guard (it would leave
   `write()`/`abort()`/`time_remaining()` crashing), no
   `__dealloc__` added, no change to the untyped `object` parameters.

## 6. Tests

Regression tests added in the diff (not run in-sandbox — no Cython
build exists here; CI must run them):

`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
`TypeSmokeTest` (inserted after
`test_metadata_plugin_call_credentials_up_down`, post-fix :91–123):

- `test_sync_servicer_context_none_context` — the exact b04
  construction (`__new__(_SyncServicerContext, None)`) asserts
  `ValueError("ServicerContext may not be None")`. Without the fix
  this test crashes the test runner (SIGSEGV in `__cinit__`)
  rather than failing — the docstring says so.
- `test_servicer_context_none_rpc_state` — the exact b05
  construction (`__new__(_ServicerContext, None, None, None, None)`)
  asserts `ValueError("RPCState may not be None")`. With the fix the
  construction itself raises, so no `read()` call (and no asyncio
  loop) is needed in the test. Without the fix the object builds and
  `read()` would crash the runner.

What was checked in-sandbox (and what was not):

- `python3 -m py_compile` on the touched test file: **OK**.
- The `.pyx.pxi` fix was **not** compiled: Cython is not installed in
  this environment (system python and `poc-venv` both lack it), and no
  C-extension build exists here. The edit uses only constructs already
  present in the same codebase (`is None` check on a typed
  extension-type argument, `ValueError` — verbatim the
  `ComputeEngineChannelCredentials` / `xds_server_credentials`
  idiom) — but CI must compile it. Do not claim a build check.
- The new tests were **not** executed (no built `cygrpc` with the
  fix). Their constructions are copied from the lane's live b04/b05
  legs, which ran on the wheel; CI must validate them.

## 7. Relationship to earlier reports — fold vs separate (evidence only)

**The fold decision itself is the PARENT's. This section supplies
evidence only; it does not decide the filing. This pack is built
combined: its diff contains both the C2 and the C3 guard.**

### C2 + C3 combined — why one PR

- **Same file, same defect pattern, same fix idiom:** both guards
  live in `aio/server.pyx.pxi`, both reject a None typed
  extension-type `__cinit__` argument that would otherwise arrive
  as a NULL C pointer, both mirror the
  `ComputeEngineChannelCredentials` idiom.
- **Same conceptual unit:** `_SyncServicerContext` wraps a
  `_ServicerContext`; the two classes are ~180 lines apart in the
  same file and the C2 guard protects the exact object the C3 guard
  constructs.
- **Independent hunks:** the C3 hunk is `@@ -119,6 +119,8 @@`,
  the C2 hunk is `@@ -294,6 +296,8 @@`. They do not overlap, so
  the parent may split them into two PRs with no rework if that is
  preferred. The combined PR is the default because the review is
  one logical change ("None servicer-context arguments must not
  reach C as NULL").

### Same-class neighbours that are NOT folded here

- **L947-C3 / L947-C4 (#44150 / #44151, both open):**
  `_ServicerContext.peer()` / `auth_context()` (and peer-related
  auth helpers) on a NULL *call* — method-time NULL-call faces of
  the same class, different methods and different sinks (C2/C3 are
  construction-time NULL-argument faces). #44150's
  `aio/server.pyx.pxi` hunk is `@@ -237,6 +237,14 @@` (the
  `peer()` guard) — it does not overlap either hunk in this diff.
  Do NOT close C2/C3 as L947-C3/C4.
- **L983-C7 (`_AioCall` channel=None):** the same None-typed-arg
  pattern in a different class/file — precedent, not a duplicate.
- **L969-C1 (#44153, open):** `SegregatedCall.next_event()` on a
  NULL completion queue — same NULL-guard family, different class
  and sink.

### Rebase-risk map (for the parent's filing step)

- `aio/server.pyx.pxi`: this diff's hunks (`@@ -119,6`, `@@
  -294,6`) vs #44150 (`@@ -237,6`), l947-c2/l959-c2
  (`@@ -1002,6`, `@@ -1027,6`), #44147/L978-C2 (`@@ -994,6`,
  `@@ -1020,6`) — **no overlap with any of them**.
- `cygrpc_test.py` `TypeSmokeTest`: this diff's test hunk is
  `@@ -89,6 +89,39 @@` (after
  `test_metadata_plugin_call_credentials_up_down`). Neighbours:
  #44153 (L969-C1, filed — `@@ -84,6`, inserts *above* this
  anchor, so this hunk's context lines survive a #44153 merge);
  L969-C4 (pack-only, NOT filed — `@@ -89,6`, inserts at the
  *same* anchor: whichever files second must rebase its test
  hunk); #44163 (L969-C2, filed — `@@ -130,6`, below, no
  overlap); #44147/L978-C2 (filed — `@@ -61,6`, above, no
  overlap). The sibling L994-C4-C5 pack's test hunk is
  `@@ -106,6` (after `testServerStartNoExplicitShutdown`) — a
  different anchor with disjoint context, so the two L994 packs
  do not conflict with each other even if one merges first.
- `credentials.pyx.pxi`: not touched by this pack; no prior diff
  touches it at all.

## 8. Dup screen (this worker, fresh GitHub API via direct curl, 2026-12-06 ~09:2x PKT)

Fresh `api.github.com/search/issues` queries run by this worker this
turn (unauthenticated search API; totals are the API's
`total_count`, cross-checked by enumerating returned items — MCP
`search_issues` `total_count` is UNRELIABLE per the 2026-12-06
lesson, so live counts were verified with direct curl).
Verdict: **CLEAN for both findings.**

- **Q-C2a** (`repo:grpc/grpc _SyncServicerContext None segfault`):
  total **0**.
- **Q-C2b** (`repo:grpc/grpc SyncServicerContext crash grpcio`):
  total **2**. **#43669** (open — `[Python][AIO] Fix deadlocks and
  thread-pool leaks for sync streaming handlers`, a deadlock/leak
  fix, no None-context crash) and **#43693** (closed — `[Python][AIO]
  Applied strict ref-counting policy for RPCState`, ref-counting,
  no None-context crash). Both different.
- **Q-C3a** (`repo:grpc/grpc _ServicerContext read segfault`):
  total **0**.
- **Q-C3b** (`repo:grpc/grpc ServicerContext None rpc_state crash`):
  total **3**. **#43461** (open — `[python][aio] Fix server RPC
  accept loop performance regression`), **#43693** (closed — see
  above), **#41796** (closed — `[Python] Added registered methods
  support in AsyncIO stack`). All different.
- **#43519 verified directly** (`/repos/grpc/grpc/pulls/43519`):
  state open, merged false — `[PH2] Fix null pointer dereference
  on initial HEADERS with END_STREAM`. Neither C2 nor C3 is a PH2
  END_STREAM crash; NOT relevant to either finding.
- **Our own open PRs:** `repo:grpc/grpc is:pr author:Subhan1794
  is:open` returned total_count **66** at ~09:2x PKT, and all 66
  items were enumerated across 3 pages (numbers #44083–#44163).
  Closest are #44150 (`_ServicerContext.peer()` NULL-call guard —
  different method/sink, §7), #44151 (auth helpers NULL call —
  different), #44147 (AioServer request calls — different),
  #44153 (SegregatedCall — different class), #44163 (Server.destroy
  — different file). No already-filed PR of ours covers either fix
  site. (Note: #44164, L969-C3, was filed ~09:20 PKT *after* this
  enumeration, bringing grpc/grpc open PRs to 67 — 73 total with the
  6 grpc-node PRs. #44164 touches only
  `aio/completion_queue.pyx.pxi`, 1 file, no test — no overlap with
  this pack.)
- **Our own open issues:** 3 (#44130, #44129, #44099 — all PH2,
  different defects).
- Conclusion: no open upstream issue or PR matches a
  `_SyncServicerContext(None)` or `_ServicerContext(None, ...)`
  crash or a fix to `aio/server.pyx.pxi`'s servicer-context
  `__cinit__`s; no already-filed PR of ours covers these fix sites.
  A fresh dup screen is still owed immediately before filing (per
  standing rule).

## 9. Master-build re-test status — OWED

- **OWED, not done, for BOTH findings.** All proof so far (lane
  b04/b05/g07/g08, ×2 each) is on the released grpcio 1.86.0 wheel,
  not on a master build (wheel caveat R-L686-2 / R-L994-1,
  parent-owned). No master-build proof is claimed anywhere in this
  pack. **ASan confirmation is likewise OWED** — no ASan-built wheel
  exists here.
- Both legs are blocked in-sandbox (from-source build infeasible:
  sparse checkout, no Cython/setuptools, low free RAM), so the legs
  stay owed, never claim they ran.
- The source-level root cause is pinned at HEAD (both
  `__cinit__`s byte-identical between hunt HEAD and fork master;
  the unguarded paths read firsthand from the HEAD source), and
  both defects are deterministic on the wheel — but a master-build
  re-test (rebuild `cygrpc` from hunt HEAD `507a9537`, drive the
  b04/b05 legs, confirm the crashes, then confirm the fix raises
  `ValueError`) is still the required confirmation before filing.
  The regression tests in §6 are the vehicle for that re-test once
  a master build exists (they should crash the runner pre-fix and
  pass post-fix).
- If a master-build re-test does NOT crash pre-fix, that
  contradicts the HEAD source read and must be reported, not
  papered over.

## 10. What NOT to include

- Do NOT claim the crashes are heap-reuse-dependent — both are
  deterministic (NULL derefs, rc=-11 ×2 each, init-independent).
- Do NOT claim a master-build re-test or ASan confirmation — none
  has been run (owed, §9).
- Do NOT claim the fix or the tests were compiled/run — Cython and
  the C-extension build are absent in-sandbox; CI must validate
  both.
- Do NOT claim this worker ran a live re-run of b04/b05/g07/g08 —
  the legs were not re-run here (logs + pins re-confirmed firsthand
  from disk); the live proof is the lane's.
- Do NOT conflate with L947-C3/C4 (#44150/#44151 — NULL-*call*
  method faces, different sinks; cite only as neighbours, §7) or
  with L983-C1/L987-C1 (the `__dealloc__` → `grpc_shutdown()`
  class — different root; the §2 safety note is why this fix does
  not share it).
- Do NOT claim this diff fixes `read()`-only callers or any other
  class — it fixes the two `__cinit__`s named in §5.

## 11. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L994-C2-C3.md` (this file).
- **Diff:** `diffs/l994-c2-c3.diff` — 66 lines, 2 files,
  **+37/−0**, SHA256
  `53f93447be2e690838171819d3ecacdde6e89aa668740a1e283995311836c56b`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`
    (+4/−0; C3 guard :117–126, C2 guard :295–303 post-fix) — fixed
    SHA256
    `6afe56d3599fea185e3fc8fc20f7ea9c4b3a2b7546a9b2f046428de2600bd6b8`
    (pre-fix `b8218d167fb8c1b0965b4f641fb79a8e265caa0944d9319d8a3dce6dd095deab`).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (+33/−0; C2 test + C3 test, :91–123 post-fix) — fixed SHA256
    `c5205a8e810378722d02583255e4d317e9a82044965d3fb2d61fc71ff5fc8475`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** both changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix (SHAs
  above; verified via `git show <commit>:<path> | sha256sum` for
  both commits, and the worktree files matched before editing).
- **Apply checks** (pristine fork-master checkout in worktree
  `pr-work/l994-c2-c3-verify`, left in place per task):
  `git apply --check` CLEAN; `git apply` OK and both resulting
  files BYTE-IDENTICAL to the fixed worktree files (`cmp` clean);
  `git apply -R --check` CLEAN; reverse apply OK and the tree
  returned to clean (0 diff lines). The diff applies to hunt HEAD
  `507a9537` as well (changed files byte-identical between the two
  bases), but apply was verified against fork master only.
- **Worktree:** `pr-work/l994-c2-c3` (detached HEAD fork master
  `47536d69f6`, only the 2 fix files modified; sparse-checkout
  extended with `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit`, same pattern as the
  L969-C1 worktree).
- **Evidence re-confirmed firsthand this turn:** lane note read in
  full (SHA verified `1a213e3d...`); b04 pin (`pins/b04-pin.txt`:
  signo=11, si_addr=(nil), rip_off `0x83c27a`, insn
  `8b 03 83 c0 01 ...`, `rbx=0x0`); b05 pin (`pins/b05-pin.txt`:
  signo=11, si_addr=0x10, rip_off `0x821601`, insn `ff 50 10`,
  ret chain `+0x793da9`, `+0x7a16e2`); b04/b05 logs
  (`logs/b04_r1.log`, `b04_r2.log`, `b05_r1.log`, `b05_r2.log`,
  each ending mid-leg, consistent with SIGSEGV); g07/g08
  init-independence (lane note); the unguarded `__cinit__`s and
  the absence of `__dealloc__` on both classes read from the HEAD
  source; the `ComputeEngineChannelCredentials` /
  `xds_server_credentials` guard precedents read from
  `credentials.pyx.pxi` at HEAD; #44150's hunk location
  (`@@ -237,6`) and #44163's files read via the GitHub API.
- **Rules observed:** no PR/issue opened, pushed, or commented on;
  no `git push` of any kind; no crons/schedules; no files deleted
  (verify worktrees left in place per task); no credentials used;
  no live probe run by this worker; no `MEMORY.md` edit.
