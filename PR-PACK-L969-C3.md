# PR PACK — L969-C3: Direct construction of `PollerCompletionQueue()` segfaults before any aio initialization (HIGH)

**Status: LIVE-VERIFIED HIGH, PR-READY DRAFT. Fresh GitHub API dup
screen RUN for this pack (2026-12-05 ~23:5x PKT, upstream + our own
open PRs/issues — CLEAN, see "Dup screen"). Master-build live re-test
is OWED before filing (wheel-only proof so far, R-L686-2); the
coordinator/parent files; this worker only drafts.**

- Candidate: L969-C3 (lane L969, note
  `lanes/L969/L969-rce-python-cext-5-NOTE.md` §1 C3 / §5 / §7 row 3;
  note SHA-256 `1d5fa1a49b75f50a27f731f20bfe1f0a5effa5eb0f384646c90ace776f124f98`
  verified via `head -n 546 ... | sha256sum`).
- Live PoC: released grpcio 1.86.0 wheel, loopback only, fresh
  subprocess per leg, each leg run twice. Evidence:
  `lanes/L969/poc_l969b.py` (legs K65a/K65b),
  `lanes/L969/k65diag.py` (diagnostic with/without prior init),
  `lanes/L969/logs/k65a_r1.log`, `k65a_r2.log`, `k65b_r1.log`,
  `k65b_r2.log` (all empty — crash at construction, before any print
  flushed), `lanes/L969/logs/run_b_stdout.txt` (K65a/K65b rc=-11 ×2),
  `lanes/L969/logs/k65diag_noinit.log` (rc=139, faulthandler pins the
  constructor line), `lanes/L969/logs/k65diag_initfirst.log` (rc=0),
  `lanes/L969/pins/K65a-pin.txt` (ptrace pin).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (verified via
  `git ls-remote` / local `git rev-parse`, no drift).
  `src/python/grpcio/grpc/_cython/_cygrpc/aio/completion_queue.pyx.pxi`
  is byte-identical between hunt HEAD `507a9537` and fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c` (md5
  `bd6f2c273ebe8c16462644c89e0437b2` at both; `git diff 507a9537
  47536d69 -- <file>` empty) — the fix site pins at both.
- Fix diff: `diffs/l969-c3.diff` (SHA-256
  `6bc4b4cadcd72e112258e693b1b078c5db230997123b424af32192b3c35a88ea`,
  23 lines, 1 file, +12/−0), generated from a real edit in worktree
  `pr-work/l969-c3` (detached HEAD `507a9537`); `git apply --check`
  CLEAN against fork master `47536d69` (worktree
  `pr-work/l969-c3-verify`), applied result byte-identical to the
  worktree fix (md5 `550cd835b50c6309c40cc923133ba25f` both), reverse
  `git apply -R --check` CLEAN, verify worktree restored pristine.

## Proposed PR title

`[Python][AIO] Initialize gRPC Core before constructing PollerCompletionQueue`

## Proposed PR body (paste-ready, professional)

### Issue

Directly constructing a `PollerCompletionQueue` from `cygrpc` — with
no prior aio initialization — segfaults the interpreter at
construction time:

```python
from grpc._cython import cygrpc
pcq = cygrpc.PollerCompletionQueue()  # Segmentation fault (rc=-11)
```

`PollerCompletionQueue.__cinit__` is the only aio constructor that
never initializes the gRPC runtime: it calls
`grpc_completion_queue_create_for_next(NULL)`, starts the poller
thread and creates a socketpair, but unlike every sibling
(`Channel`, `CompletionQueue`, `AioChannel`, `AioServer`) it never
calls `fork_handlers_and_grpc_init()` or `init_grpc_aio()`. With
Core uninitialized, construction jumps through a NULL function
pointer (`jmp *[rax+0x38]`, `rax=0`).

### Reproduction (live, loopback, released grpcio 1.86.0)

```python
from grpc._cython import cygrpc
pcq = cygrpc.PollerCompletionQueue()
```

Run in a fresh process with no prior `init_grpc_aio()` call. Both
shapes crash identically, twice each — the `bind_loop` variations
never execute, because the process dies inside the constructor
(empty per-leg logs: no print after the constructor line ever
flushes):

| Leg | Shape | Result |
|-----|-------|--------|
| K65a | `PollerCompletionQueue()` then `bind_loop(None)` | **rc=-11 ×2** |
| K65b | `PollerCompletionQueue()` then `bind_loop(loop)` twice | **rc=-11 ×2** |

Pin (K65a, ptrace): `si_addr=0x38`, `rip_off 0x4b9a67`, insn
`ff 60 38` (`jmp *[rax+0x38]`, `rax=0`), cygrpc return
`+0x5135ad`.

Control (diagnostic `lanes/L969/k65diag.py`, 2 direct runs):
construction WITHOUT prior init → SIGSEGV (rc=139, faulthandler
pins the constructor line); `init_grpc_aio()` first → constructs
cleanly, `bind_loop(loop)` works, rc=0.

### Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/aio/completion_queue.pyx.pxi`,
`PollerCompletionQueue.__cinit__` (:68–84 at HEAD `507a9537`):

```python
cdef class PollerCompletionQueue(BaseCompletionQueue):

    def __cinit__(self):
        self._cq = grpc_completion_queue_create_for_next(NULL)
        self._shutdown.store(False)
        self._poller_thread = threading.Thread(target=self._poll_wrapper, daemon=True)
        self._poller_thread.start()
        ...
```

A grep over the whole file finds no `grpc_init` /
`fork_handlers_and_grpc_init` / `init_grpc_aio` call anywhere, while
the siblings do:

- `Channel.__cinit__` calls `fork_handlers_and_grpc_init()`
  (`_cygrpc/channel.pyx.pxi:537`).
- `CompletionQueue.__cinit__` calls `fork_handlers_and_grpc_init()`
  (`_cygrpc/completion_queue.pyx.pxi:103`).
- `AioChannel.__cinit__` / `AioServer.__cinit__` call
  `init_grpc_aio()` (`_cygrpc/aio/channel.pyx.pxi:30`,
  `_cygrpc/aio/server.pyx.pxi:48,938`).

The missing piece is `grpc_init()`: upstream's own aio bootstrap
proves it is the precondition for constructing this class —
`_initialize_poller()` (`_cygrpc/aio/grpc_aio.pyx.pxi:46-48`) calls
`grpc_init()` and only then creates the global
`PollerCompletionQueue()`. `fork_handlers_and_grpc_init()`
(`_cygrpc/fork.pyx.pxi:94-95`) calls `grpc_init()` (plus the fork
handler registration), so calling it first in `__cinit__` replicates
exactly the precondition upstream itself relies on.

### Impact

A publicly importable class (`grpc._cython.cygrpc.PollerCompletionQueue`)
segfaults its host process on plain construction — one import plus
one constructor call, no arguments, no server, no network, no
attacker-controlled data beyond the call itself. Any embedding,
test harness, plugin, or library that constructs the poller
directly (rather than going through `AioChannel`/`AioServer`)
crashes deterministically. The public aio stack always calls
`init_grpc_aio()` first (via `AioChannel`/`AioServer`), which is why
this never fires in normal aio use — but the class is exported from
`cygrpc` and nothing guards the direct path.

### Why High, not Critical / not Medium

- Not Critical: the trigger is local Python code calling an
  importable constructor — it is not remotely triggerable through
  the wire, and normal `grpc.aio` use never hits it.
- Not Medium: it is a deterministic, argument-free, twice-reproduced
  SIGSEGV (NULL function-pointer jump) in the shipped 1.86.0 wheel,
  on a publicly importable class, with the root cause pinned to a
  single missing init call that every sibling constructor makes.

### Fix

Call `fork_handlers_and_grpc_init()` as the first line of
`PollerCompletionQueue.__cinit__`, like the other constructors do.
The full diff (`diffs/l969-c3.diff`, 1 file, +12/−0):

```diff
diff --git a/src/python/grpcio/grpc/_cython/_cygrpc/aio/completion_queue.pyx.pxi b/src/python/grpcio/grpc/_cython/_cygrpc/aio/completion_queue.pyx.pxi
index 60bbe9968d..ac25fbafa4 100644
--- a/src/python/grpcio/grpc/_cython/_cygrpc/aio/completion_queue.pyx.pxi
+++ b/src/python/grpcio/grpc/_cython/_cygrpc/aio/completion_queue.pyx.pxi
@@ -66,6 +66,18 @@ cdef class _BoundEventLoop:
 cdef class PollerCompletionQueue(BaseCompletionQueue):
 
     def __cinit__(self):
+        # Every other cygrpc constructor that touches Core
+        # (Channel, CompletionQueue, ...) calls
+        # fork_handlers_and_grpc_init() first; this one did not, so
+        # constructing a PollerCompletionQueue before any aio
+        # initialization jumped through a NULL function pointer and
+        # segfaulted. grpc_init() (called here) is the missing piece:
+        # _initialize_poller() likewise calls grpc_init() before
+        # constructing the global poller. Do NOT call init_grpc_aio()
+        # here instead: it creates the global PollerCompletionQueue
+        # itself, so calling it from this constructor would recurse
+        # and inflate the aio refcount.
+        fork_handlers_and_grpc_init()
         self._cq = grpc_completion_queue_create_for_next(NULL)
         self._shutdown.store(False)
         self._poller_thread = threading.Thread(target=self._poll_wrapper, daemon=True)
```

Why `fork_handlers_and_grpc_init()` and NOT `init_grpc_aio()`:
`init_grpc_aio()` → `_actual_aio_initialization()` →
`_initialize_poller()` → `PollerCompletionQueue()`. Calling it from
inside this constructor would recurse into the constructor again
and bump the aio refcount to 2 (the outer `init_grpc_aio()` call
already counted 1), so a single matching `shutdown_grpc_aio()`
would never bring the refcount to 0 and the aio shutdown path would
never run. `fork_handlers_and_grpc_init()` is also the
declaration-order-safe choice: it is defined in `fork.pyx.pxi`,
included by `cygrpc.pyx` before the aio files, and it is exactly
what the sibling constructors call. `grpc_init()` is idempotent
(refcounted in Core), so constructing many pollers — or
constructing one after `init_grpc_aio()` already ran — is safe.

### Tests

Natural home: `src/python/grpcio_tests/tests_aio/unit/outside_init_test.py`
(`TestOutsideInit.test_behavior_outside_asyncio` already constructs
aio objects outside asyncio) — a new test that, in a FRESH
subprocess (any earlier `init_grpc_aio()` in the same process would
mask the bug), imports only `cygrpc` and constructs the poller:

```python
# Regression test: constructing PollerCompletionQueue() directly,
# with no prior init_grpc_aio(), must not segfault. Before the fix
# this died with SIGSEGV inside __cinit__ (NULL function-pointer
# jump); after the fix it constructs and binds a loop cleanly.
# Must run in a fresh subprocess: init_grpc_aio() anywhere earlier
# in the same process masks the bug.
import subprocess, sys, textwrap
code = textwrap.dedent("""\
    import asyncio
    from grpc._cython import cygrpc
    pcq = cygrpc.PollerCompletionQueue()
    pcq.bind_loop(asyncio.new_event_loop())
    print("constructed ok")
    """)
result = subprocess.run([sys.executable, "-c", code],
                        capture_output=True, text=True, timeout=30)
self.assertEqual(result.returncode, 0, result.stderr)
self.assertIn("constructed ok", result.stdout)
# Control (same subprocess shape, init first) also passes — it
# passed before the fix too; the discriminating case is the
# no-init construction above.
```

What the test must establish: direct construction without prior
init returns 0 (before the fix: SIGSEGV, rc=-11/139). The sketch
above is the requirement, not a claim it runs as written — it was
not compiled or run in-sandbox (no Cython build here; CI must
validate it and the fix). The must-run suites are the aio unit
tests under `src/python/grpcio_tests/tests_aio/unit/`.

### Honest limits (read before merging)

- **The fix itself is source-level and NOT build-verified
  in-sandbox**: there is no Cython/grpcio build in this
  environment, so the diff was verified by source analysis against
  HEAD plus the live wheel evidence — not by compiling the patched
  `.pyx.pxi` or running the patched extension. CI must validate
  the fix and the regression test. The reasoning that
  `grpc_init()` is sufficient (not just `init_grpc_aio()`) rests
  on upstream's own `_initialize_poller()`, which calls
  `grpc_init()` and then constructs the global poller with nothing
  else in between — but that is a source-level inference until a
  master build re-tests it.
- **The crash IS confirmed in built code**: the released grpcio
  1.86.0 wheel (loopback, fresh subprocesses) segfaults on plain
  construction (K65a/K65b ×2 each, ptrace pin), and the
  `init_grpc_aio()`-first control constructs cleanly in the same
  wheel. The wheel is the built-code evidence; the source analysis
  only explains it.
- **Master-build live re-test is OWED before filing** (R-L686-2,
  parent-owned): all crashes above are live on the 1.86.0 wheel,
  not on a master build. Re-run the K65a/K65b legs (and the
  regression test above) against a master build with the fix, and
  against a master build without it, before filing.
- **The public aio stack always calls `init_grpc_aio()` first**
  (via `AioChannel`/`AioServer`), which is why this never fires in
  normal aio use. The defect is the unguarded direct-construction
  path on a publicly importable `cygrpc` class — state that plainly
  in any severity discussion; do not present it as reachable
  through `grpc.aio` public API calls.
- **No other aio constructor was found missing init**: grep over
  `aio/completion_queue.pyx.pxi` finds no init call at all (this
  file's only constructor is the poller's); `Channel`,
  `CompletionQueue`, `AioChannel`, `AioServer` all init. This pack
  does not claim an exhaustive audit of every `cygrpc` class.

## Relationship to earlier reports

- **No earlier report covers this.** No prior lane constructed
  `PollerCompletionQueue` directly (lane note §1 C3, "Overlap:
  NONE"). The dup screen below confirms no upstream issue/PR and
  none of our own open PRs/issues matches.
- NOT L969-C1 (`SegregatedCall.next_event()` NULL-CQ segfault):
  different class, different sink (`grpc_completion_queue_next(NULL)`
  vs NULL function-pointer jump at construction), different fix
  location. NOT L959-U7 (same core function as C1, fixed by #43942
  in `Channel.next_call_event`): #43942 guards a CQ deref on the
  channel path and does not touch the poller constructor.
- NOT the `PollerCompletionQueue` data-race reports (#43364 /
  #43429, closed): those are `_shutdown` races during server/channel
  runtime shutdown under ThreadSanitizer, after successful
  construction — a different defect, already fixed upstream.
- NOT #43589 ("[Python][AIO] Completion queue redesign", open): a
  performance/redesign issue about multiloop choke points (shared
  event queue, shared wake-up socket, global aio lock); it describes
  no crash on construction and proposes no init fix.
- The fix touches only `aio/completion_queue.pyx.pxi`; it does not
  alter `Channel`, `CompletionQueue`, `AioChannel`, `AioServer`, or
  any Core file, and it does not change `init_grpc_aio()` /
  `shutdown_grpc_aio()` refcounting.

## Dup screen

**RUN — FRESH, 2026-12-05 ~23:5x PKT, unauthenticated
`api.github.com/search/issues`, 7 s sleeps between searches
(10/min search limit). Script `dup_l969_c3.py`; raw JSON saved
under `dup-screens/2026-12-05/l969c3-*.json`; run log
`dup_l969_c3_run.log`. Totals:**

| Query | total_count | Matching hit? |
|---|---|---|
| `repo:grpc/grpc "PollerCompletionQueue"` | 19 | No — closest are #43589 (CQ redesign, perf), #43429/#43364 (closed `_shutdown` data race), #42357 (BlockingIOError), #36096, #34139, #25364, #41483; none is a construction segfault or missing-init report |
| `repo:grpc/grpc PollerCompletionQueue segfault` | 1 | No — #22258 (closed, 2020-era "Add an alternative mode for the AsyncIO Stack") |
| `repo:grpc/grpc PollerCompletionQueue init_grpc_aio crash` | 1 | No — #43589 again (redesign; body checked firsthand: multiloop choke points, no construction crash) |
| `repo:grpc/grpc cygrpc PollerCompletionQueue construction crash` | 0 | — |
| `repo:grpc/grpc aio completion queue grpc_init fork_handlers` | 0 | — |
| `repo:grpc/grpc author:Subhan1794 type:pr state:open` | 52 | No — all 52 titles checked (`l969c3-own-open-prs-full.json`); 0 mention poller / completion queue / init_grpc_aio / grpc_init. Closest aio PR is #44147 (AioServer request calls after shutdown — different site, server request_call path) |
| `repo:grpc/grpc author:Subhan1794 type:issue state:open` | 3 | No — #44130, #44129, #44099 (all PH2) |

**Verdict: CLEAN — no upstream issue/PR and none of our own 52
open PRs / 3 open issues duplicates L969-C3.** (Note: the dup
screen is fresh as of this pack; per the PR-direct rule, the parent
still re-runs a fresh screen immediately before filing, since
upstream state can change between pack and filing.)

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must validate it, and a master-build live re-test is
  owed before filing (see "Honest limits").
- Do NOT claim this is reachable through the public `grpc.aio`
  API — the public stack always inits first; the trigger is direct
  `cygrpc.PollerCompletionQueue()` construction.
- Do NOT call `init_grpc_aio()` in the constructor instead of
  `fork_handlers_and_grpc_init()` — it recurses and inflates the
  aio refcount (see "Fix").
- Do NOT conflate with L969-C1 / L959-U7 / #43942 (NULL-CQ deref on
  the channel/call path), the `_shutdown` data races (#43364 /
  #43429), or the CQ redesign (#43589) — none is fixed by this diff.
- Do NOT file without the master-build live re-test and a fresh
  GitHub API dup screen immediately before filing.

## Live verification (this pack, 2026-12-05 ~23:54–23:59 PKT)

- Lane note read in full (`lanes/L969/L969-rce-python-cext-5-NOTE.md`);
  note SHA verified firsthand: `head -n 546 ... | sha256sum` =
  `1d5fa1a49b75f50a27f731f20bfe1f0a5effa5eb0f384646c90ace776f124f98`
  (matches the note's own footer).
- Fix site re-confirmed firsthand from source at HEAD `507a9537`:
  `PollerCompletionQueue.__cinit__` (:68) with no init call
  anywhere in the file (grep exit 1); `Channel` :537 and
  `CompletionQueue` :103 call `fork_handlers_and_grpc_init()`;
  `AioChannel` :30 / `AioServer` :48,938 call `init_grpc_aio()`;
  `_initialize_poller()` (:46–48) calls `grpc_init()` before
  constructing the poller; `fork_handlers_and_grpc_init()`
  (:94–95) calls `grpc_init()`; `cygrpc.pyx` include order puts
  `fork.pyx.pxi` (:66) before `aio/completion_queue.pyx.pxi`
  (:71), so the call is declaration-order-safe.
- Evidence spot-checked firsthand: `poc_l969b.py` legs K65a
  (:1089) / K65b (:1104) construct-then-`bind_loop`; per-leg logs
  `k65a/b_r1/r2.log` all empty (crash at construction);
  `run_b_stdout.txt` records `K65a r1=-11 r2=-11`,
  `K65b r1=-11 r2=-11`; `k65diag_noinit.log` rc=139 with
  faulthandler pinning the constructor line;
  `k65diag_initfirst.log` rc=0 (`constructed: ...`,
  `bind_loop done`, `DIAG DONE`); `pins/K65a-pin.txt` pin
  (`si_addr=0x38`, `rip_off 0x4b9a67`, `ff 60 38`, ret `+0x5135ad`).
- Fix built from a real edit in worktree `pr-work/l969-c3`
  (detached HEAD `507a9537`; sparse-checkout extended with
  `src/python/grpcio/grpc/_cython/_cygrpc`, as the L947 workers
  did); diff `diffs/l969-c3.diff` generated with `git diff`;
  pre-fix file md5 `bd6f2c273ebe8c16462644c89e0437b2` identical at
  hunt HEAD `507a9537` and fork master `47536d69`;
  `git apply --check` CLEAN in fork-master worktree
  `pr-work/l969-c3-verify` (detached HEAD `47536d69`); applied
  file md5 `550cd835b50c6309c40cc923133ba25f`, byte-identical to
  the worktree fix; `git apply -R --check` CLEAN and verify
  worktree restored pristine.
- No files deleted, no PR/issue filed, no credentials used, no
  schedules created, no Cython/C++ build attempted. No `MEMORY.md`
  edit.
