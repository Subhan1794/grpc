# PR PACK — L983-C1 + L987-C1 (combined): bare `__new__` on `Server` / `SSLSessionCacheLRU` → SIGSEGV in `__dealloc__` → unbalanced `grpc_shutdown()` (HIGH)

**Status: LIVE-VERIFIED HIGH (wheel-only), PR-READY DRAFT. File only after
the owed master-build re-test (see §9) and a fresh GitHub API dup screen
immediately before filing (the dup screen in this pack was run by this
worker 2026-12-06 ~09:1x–09:2x PKT — see §8). The coordinator/parent
files; this worker only drafts.**

- Candidates: L983-C1 (lane L983, leg n27) and L987-C1 (lane L987, leg
  b13). Lane notes:
  `lanes/L983/L983-rce-python-cext-7-NOTE.md` §1 L983-C1 / §5 (note
  SHA256 `a2890750c6a976d2b66b02cf4f812368cbcbb2a767121a5e48e34d6b942786c7`,
  `head -n 467`, verified firsthand this turn) and
  `lanes/L987/L987-rce-python-cext-8-NOTE.md` L987-C1 (note SHA256
  `e05880773efe60b47f755cf26208814010cff824a6524a77f9bd0a223389c9eb`,
  `head -n 294`, verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only. Evidence:
  `lanes/L983/poc_l983.py` (n27) + `run_l983.py`,
  `lanes/L983/logs/n27_r1.log`, `n27_r2.log`, `lanes/L983/pins/n27-pin.txt`;
  `lanes/L987/poc_l987.py` (b13) + `run_l987.py`,
  `lanes/L987/logs/b13_r1.log`, `b13_r2.log`, `lanes/L987/pins/b13-pin.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. All five changed files are
  byte-identical between hunt HEAD and fork master before the fix (see
  §11 for the SHAs).
- Fix diff: `diffs/l983-c1-l987-c1.diff` (SHA-256
  `c83d95353395c4d0bf2c149703d24e1f3c655071f872b3ba531997b760ec4076`,
  141 lines, 5 files, +72/−2), generated from real edits in worktree
  `pr-work/l983-c1-l987-c1` (detached fork master `47536d69`);
  `git apply --check` CLEAN and reverse-apply CLEAN in a pristine
  fork-master worktree (`pr-work/l983-c1-l987-c1-verify`, left in
  place), applied files byte-identical to the worktree fix (verified
  firsthand by this worker — see `diffs/l983-c1-l987-c1.NOTE.md`).
- Fold-vs-separate (R-L987-2): this pack is built as ONE combined PR
  for both findings. The recommendation (evidence in §7) is FOLD — the
  parent decides.

## Proposed PR title

`[Python] Do not call grpc_shutdown() from __dealloc__ when __cinit__ never ran`

## 1. Issue

**DETERMINISTIC — not heap-reuse-dependent.** Both crashes are a
NULL-global deref on the failure-cleanup path, not a use-after-free:
a bare `__new__` fails before `__cinit__` ever runs, so no
`grpc_init()` happens for the half-built object — but `__dealloc__`
still runs and calls `grpc_shutdown()`, which is then unbalanced and
segfaults the process. Each crashed rc=-11 ×2 on the lanes' runs.

```python
from grpc._cython import cygrpc
cygrpc.Server.__new__(cygrpc.Server)                # SIGSEGV (L983-C1)
cygrpc.SSLSessionCacheLRU.__new__(cygrpc.SSLSessionCacheLRU)  # SIGSEGV (L987-C1)
```

| Finding | Leg | Observed |
|---------|-----|----------|
| L983-C1 | n27 (same trigger n09/n11/n20) | **rc=-11 ×2**; pin signo=11, si_addr=(nil), rip_off `0x8ffcb0`, insn `48 8b 07 a8 19 ...` (incref helper, rdi=0x0), caller `+0x51e2bb`, next frame `+0x7a4227` (`pins/n27-pin.txt`, re-confirmed firsthand) |
| L987-C1 | b13 | **rc=-11 ×2**; pin signo=11, si_addr=(nil), rip_off `0x8ffcb0`, same insn bytes, caller `+0x51e2bb`, next frame `+0x7a4227` (`pins/b13-pin.txt`, re-confirmed firsthand) |

The two pins are the same faulting helper with the same immediate
caller; the return chains diverge below `+0x7a4227` (per-class tp_new
wrappers: Server `+0x78f500` vs SSLSessionCacheLRU `+0x790b9d` —
lane L987's read, not re-derived here). One line, no server, no RPC,
no network: construct nothing, call nothing — the crash happens
inside the bare `__new__` call itself, before any later statement
runs.

Controls (lanes, §1/§3): `Server(None, False)` builds fine and
destroys fine (n33); `Server.__new__(Server, None, False)` builds
fine (n34). Only the bare no-arg `__new__` crashes. The same shape
holds for the SSL class: every other bare-`__new__` probe in L987
(`RegisteredMethod` b01, `LocalChannelCredentials` b14,
`SslPemKeyCertPair` b15, all 8 Operation subclasses a17–a24) raises a
clean TypeError — `SSLSessionCacheLRU` is the only additional escaper
in that lane besides L983-C1's `Server`.

## 2. Root cause — MECHANISM CORRECTED (R-L994-2, batch 447)

**The bare-`__new__` crash is NOT a tp_new arity bypass, and it is
NOT fixed by an `__cinit__` arity check.** The lane notes originally
described it that way (L983 §1/§5: "untyped args, so tp_new passes C
NULL"); that description is superseded. The correction, verified by
the coordinator in batch 447 (L994 legs g04/g05) and re-verified
against the HEAD source by this worker:

- **g04/g05 prove the arity TypeError DOES fire — after any prior
  `grpc_init()`.** `Server` bare `__new__` after init → TypeError,
  rc=0 ×2; `SSLSessionCacheLRU` same. The crash happens only when no
  prior `grpc_init()` has run in the process. A crash in `__cinit__`
  argument handling could not depend on init state; a crash in
  failure cleanup can — because the cleanup calls `grpc_shutdown()`.
- **The crash path is failure cleanup:** tp_new calls `__cinit__`,
  the arity check raises TypeError before the body executes (so
  `fork_handlers_and_grpc_init()` / `grpc_init()` never runs for this
  object), tp_new decrefs the half-built object, `__dealloc__` runs,
  and `__dealloc__` calls `grpc_shutdown()` with no matching
  `grpc_init()` — unbalanced, SIGSEGV in the incref helper
  (rip `0x8ffcb0`, caller `+0x51e2bb`).
- **The `__dealloc__` bodies at HEAD (read firsthand from the lane's
  `src/` tree at the pinned HEAD, `507a9537`):**
  - `Server.__dealloc__` (`server.pyx.pxi:257-259`, the whole body —
    the file is 259 lines):
    ```cython
    def __dealloc__(self):
      if self.c_server == NULL:
        grpc_shutdown()
    ```
    `c_server` is still NULL because `__cinit__` never ran, so the
    branch is taken and the unbalanced shutdown runs.
  - `SSLSessionCacheLRU.__dealloc__` (`credentials.pyx.pxi:183-186`):
    ```cython
    def __dealloc__(self):
      if self._cache != NULL:
          grpc_ssl_session_cache_destroy(self._cache)
      grpc_shutdown()
    ```
    `grpc_shutdown()` is called UNCONDITIONALLY — it runs even though
    `__cinit__` never ran and `_cache` is NULL.
- **Why only these two classes crash — the discriminator, verified
  at source level by reading every `__dealloc__` in the `_cygrpc`
  tree at HEAD.** A bare `__new__` crashes exactly when (i) the
  `__cinit__` fails before its body runs (so this object's
  `grpc_init()` never happens) AND (ii) the class's `__dealloc__`
  calls the unguarded `grpc_shutdown()`. Every other class fails at
  least one half of that conjunction:
  - No `__dealloc__` calling `grpc_shutdown()`: `Channel` (no
    `__dealloc__` at all), `_ChannelState` / `_CallState` /
    `IntegratedCall` / `SegregatedCall` / all `_Tag` subclasses
    (none), `CallHandle` (only `Py_DECREF`), `_ChannelArgs`
    (only `gpr_free`), `SSLChannelCredentials` (only `Py_DECREF` of
    the signer), `RegisteredMethod` (only `Py_DECREF`).
  - Bare `__new__` SUCCEEDS, so `__cinit__` runs `grpc_init()` and
    the later shutdown is balanced: `Call.__cinit__(self)` (no
    args), `CallDetails.__cinit__(self)` (no args),
    `ServerCertificateConfig` / `ServerCredentials.__cinit__(self)`
    (no args), `CompletionQueue.__cinit__` (default
    `shutdown_cq=False` — builds a real queue).
  - Aio classes go through the guarded aio shutdown wrapper
    (`shutdown_grpc_aio()`), not the bare `grpc_shutdown()`.
  - This matches the 42-class bare-`__new__` audit (R-L987-6,
    CLOSED in batch 447): only `Server` + `SSLSessionCacheLRU`
    escape, via `__dealloc__`.

## 3. Impact

Deterministic SIGSEGV (process crash) in the Python C extension
(`cygrpc`) from a one-line, pure-Python trigger against the
importable `grpc._cython.cygrpc` API — no server, no RPC, no network
needed at all. Severity is High (reliable local-process crash /
DoS), not Critical: no memory corruption beyond the crash was
demonstrated, the fault is the unbalanced-shutdown deref itself, and
the trigger is cygrpc-level (the public `grpc` API never calls bare
`__new__` on these classes). Threat model is the same as
L708/L715/L777/L928/L947/L959/L965/L969/L978/L983/L987: Python code
in the process calls the importable cygrpc entry points with
attacker-influenced objects.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in
`~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`).
Harness: `lanes/L983/poc_l983.py` (n27) + `run_l983.py`;
`lanes/L987/poc_l987.py` (b13) + `run_l987.py` (fresh subprocess
×2 each).

```sh
cd ~/workspace/bounty-grpc/lanes/L983
V=~/workspace/bounty-grpc/poc-venv/bin/python
$V poc_l983.py n27   # rc=-11, twice (n27_r1/r2.log)

cd ~/workspace/bounty-grpc/lanes/L987
$V poc_l987.py b13   # rc=-11, twice (b13_r1/r2.log)
```

Minimal triggers (no server, no channel, no RPC — the whole PoC):

```python
from grpc._cython import cygrpc
cygrpc.Server.__new__(cygrpc.Server)                # SIGSEGV on unfixed code; TypeError with the fix
cygrpc.SSLSessionCacheLRU.__new__(cygrpc.SSLSessionCacheLRU)  # SIGSEGV on unfixed code; TypeError with the fix
```

Observed pins (re-confirmed firsthand from the pin files this turn):
n27 — signo=11, si_addr=(nil), rip_off `0x8ffcb0`, insn bytes
`48 8b 07 a8 19 75 19 48 89 c2 48 83 ca 08 f0 48`, caller `+0x51e2bb`;
b13 — identical faulting helper, insn bytes, and caller.

## 5. Fix

Minimal, in the two `__dealloc__`s only — one guard pattern in two
places, plus the two declarations it needs. No core changes, no API
changes, no `__cinit__` changes beyond recording the flag.

A per-object `cdef bint _grpc_initialized` is declared on each class
(`server.pxd.pxi`, `credentials.pxd.pxi`), set to True in
`__cinit__` immediately after `fork_handlers_and_grpc_init()`, and
`__dealloc__` calls `grpc_shutdown()` only when it is set. The flag
is False exactly when `__cinit__` never ran past the init call: a
cdef attribute is zero-initialized by tp_alloc (the same guarantee
the existing code already relies on — `Server.__dealloc__` itself
reads `c_server` assuming NULL when `__cinit__` never ran).

`src/python/grpcio/grpc/_cython/_cygrpc/server.pxd.pxi` (Server
declaration):

```diff
   cdef grpc_server *c_server
+
+  # Set in __cinit__ once fork_handlers_and_grpc_init() has run.
+  # __dealloc__ runs even when __cinit__ never ran (a bare __new__ fails
+  # the arity check before the body executes), so __dealloc__ must not
+  # call grpc_shutdown() unless this object performed grpc_init().
+  cdef bint _grpc_initialized
```

`server.pyx.pxi`, `Server.__cinit__` (:47) and `__dealloc__`
(:257-259 → :259-265 post-fix):

```diff
     fork_handlers_and_grpc_init()
+    # Record that this object performed grpc_init(): __dealloc__ runs
+    # even when __cinit__ never ran (a bare __new__ fails the arity check
+    # before the body executes), and only this flag tells the two apart.
+    self._grpc_initialized = True
     self.references = []
```

```diff
   def __dealloc__(self):
-    if self.c_server == NULL:
+    # __dealloc__ runs even when __cinit__ never ran: a bare
+    # Server.__new__(Server) fails the __cinit__ arity check before the
+    # body executes, so grpc_init() never ran for this object, c_server
+    # is still NULL, and the grpc_shutdown() below is unbalanced and
+    # segfaults (L983-C1). Only shut down if this object performed the
+    # init.
+    if self.c_server == NULL and self._grpc_initialized:
       grpc_shutdown()
```

`credentials.pxd.pxi` (SSLSessionCacheLRU declaration) — the same
`cdef bint _grpc_initialized` with the same comment. And
`credentials.pyx.pxi`, `SSLSessionCacheLRU.__cinit__` (:174) and
`__dealloc__` (:183-186 → :187-197 post-fix):

```diff
   def __cinit__(self, capacity):
     fork_handlers_and_grpc_init()
+    # Record that this object performed grpc_init(): __dealloc__ runs
+    # even when __cinit__ never ran (a bare __new__ fails the arity check
+    # before the body executes), and only this flag tells the two apart.
+    self._grpc_initialized = True
     self._cache = grpc_ssl_session_cache_create_lru(capacity)
```

```diff
   def __dealloc__(self):
     if self._cache != NULL:
         grpc_ssl_session_cache_destroy(self._cache)
-    grpc_shutdown()
+    # __dealloc__ runs even when __cinit__ never ran: a bare
+    # SSLSessionCacheLRU.__new__(SSLSessionCacheLRU) fails the __cinit__
+    # arity check before the body executes, so grpc_init() never ran for
+    # this object, and the grpc_shutdown() below is unbalanced and
+    # segfaults (L987-C1). Only shut down if this object performed the
+    # init.
+    if self._grpc_initialized:
+        grpc_shutdown()
```

Design points, all deliberate:

1. **The guard is in `__dealloc__`, not `__cinit__`.** An
   `__cinit__` arity/type check cannot fix this: on the crashing
   path `__cinit__` never runs at all (the arity TypeError is raised
   before the body executes). The crash lives in failure cleanup,
   so the guard must live there too.
2. **Per-object flag, not a module-level flag.** `grpc_init()` /
   `grpc_shutdown()` are refcounted in core: every `__cinit__`
   performs one init and every `__dealloc__` performs one shutdown.
   A single module-level "initialized" boolean would break that
   balance (the first dealloc would clear it and every later
   object's dealloc would skip its shutdown). The flag records
   whether *this* object performed the init, so the balance is
   preserved exactly: init ran ⟺ shutdown runs.
3. **No existing-state guard.** For `Server`, `self.references is
   not None` would also distinguish the two cases (it is assigned
   as the second statement of `__cinit__`), but it is semantically
   obscure; for `SSLSessionCacheLRU` there is no Python attribute
   at all — only `_cache`, which is NULL both when `__cinit__`
   never ran AND when `grpc_ssl_session_cache_create_lru` returns
   NULL after a ran `__cinit__` (in which case the shutdown IS
   owed). The explicit flag is precise for both classes and
   self-documenting.
4. **Not a core `grpc_shutdown()` change.** Making shutdown
   without init a no-op in core would also fix both classes (and
   every other class with the same latent shape), but it is a
   C-core change with a much larger blast radius; the Python layer
   owns the init/shutdown balance invariant (every `__cinit__`
   calls `fork_handlers_and_grpc_init()`, every `__dealloc__`
   calls `grpc_shutdown()`), so the fix belongs here. The core
   option is recorded for the reviewer, not taken.
5. **Normal paths are unchanged.** `Server.__dealloc__` with
   `c_server == NULL` after a ran `__cinit__` (e.g. `destroy()`
   already ran, or server creation failed after init) still calls
   `grpc_shutdown()` exactly as before — the flag is True there.
   The `c_server != NULL` branch (do nothing) is untouched.
   `SSLSessionCacheLRU.__dealloc__` on a normally-constructed
   object still destroys the cache (if non-NULL) and shuts down
   exactly as before.
6. **A `Server.__cinit__` fix alone does NOT fix L987-C1** (and
   vice versa): the two classes have separate `__dealloc__`s, and
   the L987 pin proves the SSL class crashes through its own
   `__dealloc__` even though `Server.__cinit__` is untouched. Both
   guards are required; the combined diff contains both.

## 6. Tests

Two regression tests added in the diff (not run in-sandbox — no
Cython build exists here; CI must run them):

`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
`TypeSmokeTest.test_server_bare_new_raises` and
`test_ssl_session_cache_lru_bare_new_raises` (placed directly after
`testChannelUpDown`):

- Each builds nothing and calls nothing: bare `__new__` on the class,
  asserting `TypeError`.
- Without the fix each test crashes the test runner (SIGSEGV on the
  unbalanced shutdown) rather than failing — the docstrings say so.
- **Fresh-process caveat (load-bearing, stated in the docstrings
  too):** the crash only happens when no prior `grpc_init()` has run
  in the process (g04/g05). Inside the full suite an earlier test may
  already have initialized gRPC, so these tests can pass vacuously
  there pre-fix. Run them standalone to reproduce the crash on
  unfixed code.

What was checked in-sandbox (and what was not):

- `python3 -m py_compile` on the touched test file: **OK**.
- The `.pyx.pxi` / `.pxd.pxi` fix was **not** compiled: Cython is
  not installed in this environment (system python and `poc-venv`
  both lack it), and no C-extension build exists here. The edit uses
  only constructs already present in the same files (`cdef bint`
  attributes are declared on both classes already, e.g.
  `Server.is_started`; a plain assignment and a boolean `and` in
  `__dealloc__`) — but CI must compile it. Do not claim a build
  check.
- The new tests were **not** executed (no built `cygrpc` with the
  fix). Their construction is copied from the lanes' live legs,
  which ran on the wheel; CI must validate them.

## 7. Relationship to earlier reports — fold vs separate (R-L987-2)

**Recommendation: FOLD — one PR for both findings (this pack is
built that way). The decision itself is the PARENT's; this section
supplies the evidence. If the parent splits them, the split point is
clean: the `Server` files (`server.pxd.pxi` + `server.pyx.pxi`) vs
the credentials files (`credentials.pxd.pxi` +
`credentials.pyx.pxi`) are disjoint; only the shared test file
would need its two tests separated.**

Evidence for folding:

- **One shared root, not two defects.** Both crashes are the same
  failure-cleanup path (bare `__new__` → arity TypeError →
  `__dealloc__` → unbalanced `grpc_shutdown()`), the same faulting
  helper and caller (rip `0x8ffcb0`, caller `+0x51e2bb`), and the
  same fix pattern (per-object init flag in `__dealloc__`). Filing
  two PRs would duplicate the entire root-cause analysis and the
  mechanism-correction explanation.
- **One guard does not fix both — but one PR does.** The coordinator's
  "one guard fixes both" (batch 447) means one guard *pattern*,
  applied in two `__dealloc__`s. A reviewer reading either PR alone
  would ask why the sibling class was left crashing; the combined PR
  answers that by construction (§5 point 6).
- **Separate PRs would conflict on the test file.** Both findings'
  tests belong in `TypeSmokeTest` in `cygrpc_test.py`; two PRs would
  insert adjacent tests and the second filer would rebase.
- **Precedent in this hunt:** the combined packs (e.g. L947-C6-C9,
  L959-C3-C4) fold same-root findings into one PR with one shared
  mechanism section.

Evidence that could argue for separate PRs (stated honestly): the
fix sites are two different files in two different modules
(`server.*` vs `credentials.*`), so a reviewer who prefers
one-class-per-PR could split them without any semantic loss. The
counter is that the two halves are meaningless apart — each half's
PR body would have to cite the other's root cause anyway.

### Same-sink neighbours that are NOT folded here

- **L983-C5 / L928-C1 / L965-C1** share the faulting helper
  (rip `0x8ffcb0`) but with a DIFFERENT caller (`+0x4fce24`,
  inside core `Channel::RegisterCall`) and a different sink
  (`grpc_channel_register_call` on a NULL/wild channel). Same
  helper, different call site — separate findings, separate packs.
  Do not close C1 as C5.
- **L969-C3 / open PR #44164** ("Initialize gRPC Core before
  constructing PollerCompletionQueue") is the neighbouring
  init-ordering fix, but a different class and a different fix
  site (`aio/completion_queue.pyx.pxi`, init-before-construct) —
  it does not touch `Server.__dealloc__` or
  `SSLSessionCacheLRU.__dealloc__`. Not a duplicate, not folded.
- **L969-C2 / open PR #44163** touches `Server.destroy()` and
  `cygrpc_test.py` (see §11 composition) — a different method of
  the same class, not this `__dealloc__` path.
- **#43942** (the `Channel.next_call_event()` NULL-CQ guard) is a
  different entry and a different guard idiom; cited only as
  precedent for entry-point guards in this codebase, not as
  related to this defect.

## 8. Dup screen (this worker, fresh GitHub API, 2026-12-06 ~09:1x–09:2x PKT)

Fresh `api.github.com/search/issues` queries run by this worker
this turn via direct curl (not MCP `search_issues` — its
`total_count` is UNRELIABLE per the 2026-12-06 lesson; the totals
below are the API's `total_count` as returned by curl, cross-checked
against the items actually returned). Raw JSON saved under
`dup-screens/2026-12-06/` (`c1-*.json`, `own-open-prs.json`,
`own-open-issues.json`, `issue-43519.json`, `issue-44163.json`,
`issue-44147.json`, `issue-39114.json`); stdout log
`dup-screens/2026-12-06/dup_screen_l983_l987_stdout.log`.
Verdict: **CLEAN for both findings.**

- **Q1** (`repo:grpc/grpc cygrpc Server __new__ segfault`): total
  **0**.
- **Q2** (`repo:grpc/grpc "SSLSessionCacheLRU"`): total **2**.
  Closest hits **#44110** (open, our own PR — event_engine guard,
  different defect) and **#14879** (closed — TLS session resumption
  feature request, not a crash).
- **Q3** (`repo:grpc/grpc __dealloc__ grpc_shutdown segfault`):
  total **2**. Closest hits **#42247** (closed — the GIL-deadlock
  fix in `Channel.close`, different defect) and **#16290**
  (closed — `Channel.close()` segfault with connectivity-state
  subscriptions, different defect).
- **Q4** (`repo:grpc/grpc grpc_shutdown without grpc_init`): total
  **57**; top-10 title-checked, all unrelated (#38539
  `ERR_clear_error()` leak, #31012 credential declarations,
  #44085 FileWatcher certificates, #8798 Ruby reset mechanism,
  #26079 time caching, #42247, #43123, #42937, #41784, #41814).
  Only the top 10 of 57 were read — this broad query is noisy and
  is NOT the decisive screen; Q1–Q3 (0/2/2, all hits read) are.
- **Own open PRs** (`repo:grpc/grpc author:Subhan1794 type:pr
  state:open`): total_count **67**, items returned **67**, all 67
  titles scanned this turn. None touches `Server.__dealloc__`,
  `SSLSessionCacheLRU.__dealloc__`, `grpc_shutdown` balance, or
  bare `__new__`. Closest are #44164 (PollerCompletionQueue init
  — different class/site), #44163 (Server.destroy — different
  method), #44153 (SegregatedCall.next_event — different method),
  #44110 (event_engine guard — different defect). No already-filed
  PR of ours covers these fix sites. (The 6 grpc-node PRs in the
  73 total are a different repo and cannot contain a fix to
  `src/python/grpcio`; they were not title-scanned.)
- **Own open issues** (`repo:grpc/grpc author:Subhan1794
  type:issue state:open`): total_count **3**, items returned **3**
  — #44130, #44129, #44099, all PH2. None is this defect.
- **#43519 verified directly** (`/repos/grpc/grpc/issues/43519`):
  state open, "[PH2] Fix null pointer dereference on initial
  HEADERS with END_STREAM" — a PH2 END_STREAM crash, irrelevant
  to both findings (neither is a PH2 crash).
- **#44163 / #44147 verified directly:** both open, titles as
  cited above — neighbours, not duplicates.
- Conclusion: no open upstream issue or PR matches a bare-`__new__`
  `__dealloc__`/`grpc_shutdown` crash on `Server` or
  `SSLSessionCacheLRU`; no already-filed PR of ours covers these
  fix sites. A fresh dup screen is still owed immediately before
  filing (per standing rule).

## 9. Master-build re-test status — OWED

- **OWED, not done.** All proof so far (lanes n27 ×2, b13 ×2,
  g04/g05) is on the released grpcio 1.86.0 wheel, not on a master
  build (wheel caveat R-L686-2, parent-owned). No master-build proof
  is claimed anywhere in this pack.
- The source-level root cause is pinned at HEAD (both
  `__dealloc__` bodies read firsthand from the lane's `src/` tree
  at the pinned HEAD; all five changed files byte-identical
  between hunt HEAD and fork master), and the defect is
  deterministic on the wheel — but a master-build re-test (rebuild
  `cygrpc` from hunt HEAD `507a9537`, drive the n27/b13 legs,
  confirm the crash, then confirm the fix raises `TypeError`) is
  still the required confirmation before filing. The regression
  tests in §6 are the vehicle for that re-test once a master build
  exists (they should crash the runner pre-fix — run standalone —
  and pass post-fix).
- Note for the re-test: the 1.86.0 wheel predates several recent
  Python guards, but neither `__dealloc__` has changed between the
  wheel and HEAD (the bodies read at HEAD match the wheel's
  behaviour exactly) — a master-build re-test of n27/b13 should
  still crash pre-fix. If it does NOT crash on a master build, that
  contradicts the HEAD source read and must be reported, not
  papered over.

## 10. What NOT to include

- Do NOT claim the crash is a tp_new arity bypass or that an
  `__cinit__` arity check fixes it — the corrected mechanism is
  failure cleanup → `__dealloc__` → unbalanced `grpc_shutdown()`
  (§2, R-L994-2).
- Do NOT claim a master-build re-test — none has been run (owed,
  §9).
- Do NOT claim the fix or the tests were compiled/run — Cython and
  the C-extension build are absent in-sandbox; CI must validate
  both.
- Do NOT claim this worker ran a live re-run of n27/b13 — the legs
  were not re-run here (logs + pins re-confirmed firsthand from
  disk); the live proof is the lanes'.
- Do NOT claim one `Server` fix covers the SSL class — it does not
  (§5 point 6). Both guards are in this diff.
- Do NOT conflate with L983-C5 / L928-C1 / L965-C1 (same helper,
  different caller/sink, §7) or with #44164 / #44163 (different
  sites, §7/§8).

## 11. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L983-C1-L987-C1.md` (this file).
- **Diff:** `diffs/l983-c1-l987-c1.diff` — 141 lines, 5 files,
  **+72/−2**, SHA256
  `c83d95353395c4d0bf2c149703d24e1f3c655071f872b3ba531997b760ec4076`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi` (+8/−1;
    flag set in `__cinit__`, guard in `__dealloc__` :259-265
    post-fix) — fixed SHA256
    `02442afe2873b8556ee0999cb1538ada48147203201e2a4bc31c3acd2a9e8fda`
    (pre-fix `676454cabbf3e37f9da2273a8c5db0b8d5800bfe4644f9146358e38d3250ed31`).
  - `src/python/grpcio/grpc/_cython/_cygrpc/server.pxd.pxi` (+6/−0;
    `_grpc_initialized` declaration) — fixed SHA256
    `9be2380cff268e1f72920292b6c3cdcdb87b9ff9fafe358ce820ba5b84ecc49d`
    (pre-fix `4b07919907c991fbed648cdf213d8cd4ebb2b70f1039a302502232581db0a23d`).
  - `src/python/grpcio/grpc/_cython/_cygrpc/credentials.pyx.pxi`
    (+10/−1; flag set in `__cinit__`, guard in `__dealloc__`
    :187-197 post-fix) — fixed SHA256
    `40e44ca6298162ca88fa03e65899b787f8db07bcf81205d8d203460203d09646`
    (pre-fix `ac61c7bc2997f7d6f3973446df0e1e42d1b58c9eb6d370bbcadc1dee5cb10146`).
  - `src/python/grpcio/grpc/_cython/_cygrpc/credentials.pxd.pxi`
    (+6/−0; `_grpc_initialized` declaration) — fixed SHA256
    `a7bad7f4d2eeb7ba10b4d7b7f499f433a28366b64cb748ee6cd55dbf1525b62a`
    (pre-fix `4e54f01d15866b3b1a494ca490731a6123b9510cd988fac74c2dea7642a1c1cb`).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (+37/−0; two regression tests) — fixed SHA256
    `fc4ad2604bd7b3c1377fc01e15faeebb5e7b4f361405f6ecdae6a20c547b0ab0`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** all five changed files byte-identical between
  hunt HEAD `507a9537` and fork master `47536d69` before the fix
  (SHAs above match `git show <commit>:<path> | sha256sum` for both
  commits, run firsthand this turn).
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree `pr-work/l983-c1-l987-c1-verify`, left in place per the
  no-delete rule): `git apply --check` CLEAN; `git apply` OK and
  all five resulting files BYTE-IDENTICAL to the fixed worktree
  files (`cmp` clean); `git apply -R --check` CLEAN; reverse apply
  OK and the tree returned to clean (0 dirty files). The diff
  applies to hunt HEAD `507a9537` as well (changed files
  byte-identical between the two bases), but apply was verified
  against fork master only.
- **Worktree:** `pr-work/l983-c1-l987-c1` (detached HEAD fork
  master `47536d69f6`, only the 5 fix files modified;
  sparse-checkout `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit`, same pattern as the
  L969-C1 worktree).
- **Composition check** (scratch worktree
  `pr-work/compose-check`, left pristine): this diff APPLIES
  cleanly after open PRs #44161 (`l965-c7.diff`) and #44163
  (`l969-c2.diff`) are applied (order A), and the three diffs of
  this turn applied cleanly in the order tested (C1, then C8, then
  C2). It was NOT tested against the unfiled `l978-c2.diff` in
  isolation: by inspection, that diff's test-insertion hunk (after
  `testServerUpDown`) has this diff's test insertion (after
  `testChannelUpDown`) inside its trailing context (end of
  `testChannelUpDown` + start of
  `test_next_call_event_after_close`), so it is expected to need a
  context-only re-anchor if filed after this diff. (The observed
  order-B failure of `l978-c2.diff` was at its import hunk, caused
  by the C2 diff's import insertion — see the C2 pack — not by this
  diff.) #44161's import hunk and this diff share no file overlap
  (this diff adds no imports).
- **Rebase risk (cygrpc_test.py):** just-filed PR #44163 (L969-C2,
  2 files +60/−1) touches `cygrpc_test.py` — but at a different
  anchor (its test inserts after `testServerStartShutdown`; this
  diff's tests insert after `testChannelUpDown`), and the
  composition check proves they apply together in either order.
  The pending L969-C3 filing is PR #44164, FILED 2026-12-06
  ~09:20 PKT — its diff is 1 file
  (`aio/completion_queue.pyx.pxi`, no test file), so it poses no
  `cygrpc_test.py` rebase risk.
- **Evidence re-confirmed firsthand this turn:** both lane notes
  read in full (SHAs verified `a2890750...` / `e0588077...`); n27
  and b13 pins (`pins/n27-pin.txt`, `pins/b13-pin.txt`: signo=11,
  si_addr=(nil), rip_off `0x8ffcb0`, insn bytes
  `48 8b 07 a8 19 75 19 48 89 c2 48 83 ca 08 f0 48`, caller
  `+0x51e2bb`); n27/b13 logs (rc=-11 ×2 each); both
  `__dealloc__` bodies and every sibling `__dealloc__` in the
  `_cygrpc` tree read at the pinned HEAD (§2 discriminator);
  `fork_handlers_and_grpc_init()` → `grpc_init()` read in
  `fork.pyx.pxi:94-95`; the L965-C7 / L969-C2 / L978-C2 diffs read
  for the relationship and composition sections.
- **Rules observed:** no PR/issue opened, pushed, or commented on;
  no `git push` of any kind; no crons/schedules; no files deleted
  (verify worktrees left in place); no credentials used; no live
  probe run by this worker; no `MEMORY.md` edit.
