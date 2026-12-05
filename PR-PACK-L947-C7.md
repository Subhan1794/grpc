# PR PACK — L947-C7: `SegregatedCall.next_event()` on a destroyed CQ → SIGSEGV / UAF (HIGH)

**Status: LIVE-VERIFIED HIGH (wheel-only), PR-READY DRAFT. File only after
the owed master-build re-test (see "Master-build re-test status") and a
fresh GitHub API dup screen immediately before filing (the dup screen in
this pack was run by the coordinator 2026-12-05 ~22:2x PKT — see "Dup
screen"). The coordinator/parent files; this worker only drafts.**

- Candidate: L947-C7 (lane L947, note
  `lanes/L947/L947-rce-python-cext-2-NOTE.md` §1 L947-C7 / §4 / §5 R-L947-2;
  note SHA256 `9b2fe2b9954d7ab876e34add79c5783332a5a5c2b0daac454ce8d78b8e120383`).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only. Evidence:
  `lanes/L947/poc_l947.py` (`u1()`, `u1b()`), `lanes/L947/run_l947.py`,
  `lanes/L947/logs/u1_r1.log`, `u1_r2.log`, `u1_pin_run.log`,
  `u1b_r1.log`, `u1b_r2.log`, `lanes/L947/pins/U1.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files are
  byte-identical between hunt HEAD and fork master before the fix
  (`channel.pyx.pxi` SHA256 `a63a09829460fae87b1512f322a4e4281f6961307f8e6d78051a2a8fa5a8d744`;
  `cygrpc_test.py` SHA256 `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- Fix diff: `diffs/l947-c7.diff` (SHA-256
  `95b1def8676225aff0ab91bc1a80aca07f47411b0e95867cc78b8f438c6b9523`,
  176 lines, 2 files, +144/−3), generated from a real edit in worktree
  `pr-work/l947-c7` (detached fork master `47536d69`); `git apply --check`
  CLEAN and reverse-apply CLEAN in a pristine fork-master worktree
  (`pr-work/l947-c7-verify`), applied files byte-identical to the worktree
  fix (verified firsthand by this worker).

## Proposed PR title

`[Python] Raise instead of polling the freed CQ in SegregatedCall.next_event()`

## Issue

**HEAP-REUSE-DEPENDENCE CAVEAT — READ FIRST, DO NOT OVERSTATE:** this
crash is heap-reuse-dependent. It crashed with SIGSEGV (rc=-11) twice in
the worker's full-suite run, but the coordinator's standalone re-run from
a copy got rc=0 twice (`KeyError: None` instead of a crash), exactly as
the lane note itself records for standalone runs. The crash therefore
rests on the worker's full-suite run (×2) plus the ptrace pin below — it
is NOT presented as deterministic, and ASan/master re-test is the right
confirmation (residual R-L947-2). This worker did NOT run its own live
re-run: other lanes' Python probes were active at pack time (L935, L951,
L957, L960 processes observed), so gate discipline forbade a concurrent
live leg; no re-run result of any kind is claimed by this worker.

`SegregatedCall.next_event()` on a drained (completed) segregated call
passes a dangling, already-destroyed completion-queue pointer to
`grpc_completion_queue_next()`. The first `next_event()` drains the
call's last batch tag, and `_process_segregated_call_tag()` destroys
the call's private completion queue — but the `SegregatedCall` object
keeps the freed pointer in `self._c_completion_queue`. A second
`next_event()` polls freed memory: on the crashing runs the freed chunk
had been reused/zeroed, and core died in an indirect call through it
(`jmp *[rax+0x38]`, `rax=0x0`, `si_addr=0x38`).

The dangling-pointer use itself is unconditional — every drained
segregated call retains the freed pointer; only whether the freed chunk
has been reused in a crashing way varies run to run. In the
non-crashing runs the dangling poll returned a timeout/shutdown event
instead, and the Python layer raised `KeyError: None` from
`on_success(None)` (the timeout/shutdown event carries tag `None`,
which `_process_segregated_call_tag()` tried to remove from
`call_state.due`).

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi`
(at hunt HEAD `507a9537`, `SegregatedCall` at :371, `next_event` at
:384 pre-fix):

- `_segregated_call()` (:397) creates a per-call CQ with
  `grpc_completion_queue_create_for_next(NULL)` and stores it in
  `segregated_call._c_completion_queue` (:424).
- `_process_segregated_call_tag()` (:357) removes the tag from
  `call_state.due`; when `due` empties it calls `delete_call()`,
  removes the call state from `state.segregated_call_states`, and calls
  `_destroy_c_completion_queue(c_completion_queue)` (:365) — shutdown +
  destroy, freeing the CQ. It receives the CQ pointer **by value** and
  returns only a bool, so it cannot clear the owning object's field.
- `SegregatedCall.next_event()` (:384 pre-fix) passed
  `self._c_completion_queue` straight to `_next_call_event()` →
  `_latent_event()` → `_next()` → `grpc_completion_queue_next()`
  (`completion_queue.pyx.pxi:20-62`), with no check that the pointer
  was still live, and its `on_success` ignored the drained return
  value, so the field was never cleared after destruction.
- The `on_failure` path had the same hole: it destroyed the CQ without
  clearing the field, so a later `next_event()` (or a second failure)
  would destroy/poll freed memory again. (`_destroy_c_completion_queue`
  itself NULL-checks, so clearing the field also makes a repeat destroy
  a no-op.)

Precedent in the same file: `Channel.next_call_event()` (:573) already
does exactly this — snapshot the CQ pointer, raise `ValueError` if it
is NULL, and guard `on_success` with `if tag is not None`. The fix
mirrors that established idiom; it introduces no new pattern.

## Impact

Use-after-free in the Python C extension (`cygrpc`): a second
`next_event()` on any completed segregated call dereferences freed
core memory. Observed outcome is a SIGSEGV process crash
(`rc=-11 ×2`, full-suite run); the faulting instruction is an
indirect call through a pointer read from the freed struct
(`ff 60 38`, `jmp *[rax+0x38]`), i.e. control flow through
attacker-influenced heap contents in the general case. Reachable from
pure Python via the importable `grpc._cython.cygrpc` API
(`Channel.segregated_call(...)` + `next_event()`), no server
cooperation needed beyond completing one RPC (loopback/UDS in the
PoC). Severity is High, not Critical: the crash is
heap-reuse-dependent (not deterministic in the PoC), and exploitation
beyond the crash was not demonstrated.

## Reproduction (live, loopback/UDS, released grpcio 1.86.0)

Driver: `lanes/L947/poc_l947.py`, leg `u1()` (single-batch segregated
call over UDS, drain with one `next_event()`, heap churn, then a second
`next_event()`):

```python
from grpc._cython import cygrpc
ch = cygrpc.Channel(("unix:" + sock).encode(), (), None)
ops = [cygrpc.SendInitialMetadataOperation((), 0),
       cygrpc.SendMessageOperation(b"hi", 0),
       cygrpc.SendCloseFromClientOperation(0),
       cygrpc.ReceiveInitialMetadataOperation(0),
       cygrpc.ReceiveMessageOperation(0),
       cygrpc.ReceiveStatusOnClientOperation(0)]
call = ch.segregated_call(0, b"/t/M", None, time.time() + 10, None, None,
                          [(ops, "t")], None)
ev = call.next_event()   # drains the single batch tag; CQ destroyed
# ... heap churn (2000 x bytes(512), 30 throwaway channels, gc) ...
ev = call.next_event()   # polls the DESTROYED CQ -> SIGSEGV (crashing runs)
```

| Run | Shape | Observed |
|---|---|---|
| U1 r1/r2 (full-suite run, `logs/u1_r1.log`, `u1_r2.log`) | as above | **rc=-11 (SIGSEGV) ×2** — log ends after "calling next_event() on the DESTROYED (likely reused) CQ..." with no further output |
| U1 pin run (`logs/u1_pin_run.log`, `pins/U1.txt`, verified firsthand) | as above, under ptrace | **signo=11, si_code=1, si_addr=0x38, rip_off `0x5114b7`, insn `ff 60 38 66 0f 1f 44 00 00` (`jmp *[rax+0x38]`), `rax=0x0`**, in `cygrpc.cpython-312-x86_64-linux-gnu.so` |
| U1 standalone, coordinator re-run from a copy | as above | **rc=0 ×2 — `KeyError: None`, no crash** |
| U1B r1/r2 (`logs/u1b_r1.log`, `u1b_r2.log`) | U1 + ctypes `0x41` grooming across size classes (48–4096 B) | **rc=0 ×2 — `KeyError: None`, no crash** |

The `KeyError: None` path is itself the same defect surfacing
non-fatally: the dangling poll returns a timeout/shutdown event whose
tag is `None`, and `on_success(None)` calls
`call_state.due.remove(None)` (`channel.pyx.pxi:358` pre-fix). The fix
removes both the crash and the `KeyError` for the drained-call shape.

## Fix

Minimal, in `SegregatedCall.next_event()` only — mirrors
`Channel.next_call_event()` in the same file. No core changes, no API
changes, no new files.

`src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi`,
`SegregatedCall.next_event()` (:384–:419 post-fix; pre-fix :384–:394):

1. **NULL the pointer on drain.** `on_success` now checks the tag and
   uses the return value of `_process_segregated_call_tag()`: if it
   returns True (call drained, CQ destroyed),
   `self._c_completion_queue = NULL`.
2. **Refuse a drained call.** Entry guard: snapshot
   `self._c_completion_queue`; if NULL, raise
   `ValueError('Cannot get next event: the segregated call is complete')`
   instead of passing the pointer to `grpc_completion_queue_next()`.
   The snapshotted pointer is passed to `_next_call_event()`.
3. **NULL the pointer on failure.** `on_failure` now also sets
   `self._c_completion_queue = NULL` after destroying the CQ, so a
   repeat destroy is a no-op (`_destroy_c_completion_queue` NULL-checks)
   and a later `next_event()` raises instead of double-destroying.
4. **Ignore tag-less events.** `on_success` skips processing when
   `tag is None` (timeout/shutdown events carry no batch tag) — this is
   the same `if tag is not None` guard `Channel.next_call_event()`'s
   `on_success` already uses, and it removes the `KeyError: None` path.

Honest limit of the guard (stated in the code comment too): it covers
the sequential re-entry that the PoC triggers — a concurrent drain on
another thread could still destroy the queue after the check. That is
the same limitation the existing `Channel.next_call_event()` guard
carries, and segregated calls are polled from a single thread by all
existing callers. `operate()`/`cancel()` need no change: both go
through `_operate_from_segregated_call()` / `_cancel()`, which return
early when `call_state.due` is empty and never touch the CQ.

## Tests

Regression test added in the diff (not run in-sandbox — no Cython
build exists here; CI must run it):

`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
`ServerClientMixin.test_segregated_call_next_event_after_drain`
(:562 post-fix; runs under both `InsecureServerInsecureClient` and
`SecureServerSecureClient`):

- Drives a segregated call to completion using the exact `test_6522`
  choreography (prologue: initial-metadata + status batches; epilogue:
  `SendCloseFromClient` + server `ReceiveClose`/`SendStatus`), which
  drains both tags and destroys the call's CQ.
- Asserts a further `client_call.next_event()` raises
  `ValueError("segregated call is complete")`.
- Without the fix this test crashes the test runner (SIGSEGV on the
  freed CQ) rather than failing — the docstring says so.

What was checked in-sandbox (and what was not):

- `python3 -m py_compile` on the touched test file: **OK**.
- The `.pyx.pxi` fix was **not** compiled: Cython is not installed in
  this environment (system python and `poc-venv` both lack it), and no
  C-extension build exists here. The edit uses only constructs already
  present in the same file (`cdef` local at function top, NULL check,
  `ValueError`, `if tag is not None`), mirroring
  `Channel.next_call_event()` verbatim in idiom — but CI must compile
  it. Do not claim a build check.
- The new test was **not** executed (no built `cygrpc` with the fix).
  Its choreography is copied from in-tree `test_6522`, which runs
  today; CI must validate it.

## Relationship to earlier reports

**Distinct site — say so.** L947-C7 is the only finding in the
segregated-call path. It is not L947-C1 (server
`register_completion_queue` after destroy), not L928-C4/C8 (aio
`peer()`/`auth_context()` NULL-call sinks — different functions,
different pins), not L947-C6/L928-C9 (metadata `len()`/iterate
mismatch), and not the integrated-call path (`Channel.next_call_event`
already has its own NULL guard — this fix extends the same protection
to the segregated-call path, which lacked it). The `KeyError: None`
timeout path fixed as a side effect is the same path, not a separate
finding (lane residual R-L947-3 covers it as a robustness wart; this
diff closes that wart for the drained-call shape).

## Dup screen

**Run by the coordinator 2026-12-05 ~22:2x PKT (10 MCP
`search_issues` queries), CLEAN.** Recorded here verbatim from the
coordinator's screen; this worker ran no dup screen of its own.

- C7 query total: **25**. Closest hits: **#30032** (closed, "Crash in
  CompletionQueue.next()" — a 2022 C++ libuv combiner crash, not this
  defect) and **#31703** (open, "Create a base class for
  SegregatedCall and IntegratedCall" — a refactor issue, not a crash).
- PR-scoped query total: **7**. Our own open PRs **#44112, #44115,
  #44110** (different fix sites) + closed **#42247, #20805** — no
  matching fix PR.
- Conclusion: no upstream issue or PR matches a
  `SegregatedCall.next_event()`-after-drain UAF or a fix to
  `channel.pyx.pxi`'s segregated-call CQ lifetime.

## Master-build re-test status

**OWED — do not file on wheel proof alone.** All proof so far is
wheel-only (wheel caveat R-L686-2) AND heap-reuse-dependent. The
required confirmation before filing is a re-test against a master
build (residual R-L947-2): rebuild `cygrpc` from hunt HEAD
`507a9537`, drive the U1 leg, and confirm (a) the dangling pointer is
still retained after drain at HEAD source, and (b) the crash (or the
`KeyError: None` non-crashing shape) reproduces, ideally under ASan.
The source-level root cause is pinned at HEAD (`channel.pyx.pxi`
byte-identical between hunt HEAD and fork master), but no master-build
crash has been demonstrated. **Do NOT claim master proof.**

## What NOT to include

- Do NOT claim the crash is deterministic — it is
  heap-reuse-dependent (rc=-11 ×2 full-suite; rc=0 ×2 standalone).
- Do NOT claim a master-build re-test — none has been run (owed,
  R-L947-2).
- Do NOT claim the fix or the test was compiled/run — Cython and the
  C-extension build are absent in-sandbox; CI must validate both.
- Do NOT claim this worker ran a live re-run or a dup screen — the
  live leg was not re-run here (gate busy), and the dup screen is the
  coordinator's (see above).
- Do NOT conflate with L947-C1, L928-C4/C8, or L947-C6/L928-C9 — all
  different sites (see "Relationship to earlier reports").

## Live verification (this pack, 2026-12-05 ~22:2x–22:4x PKT)

- Lane note read in full (`lanes/L947/L947-rce-python-cext-2-NOTE.md`,
  SHA verified `9b2fe2b9...`); U1 leg + pins re-confirmed firsthand
  from disk: `logs/u1_r1.log`/`u1_r2.log` (end mid-leg, consistent
  with SIGSEGV), `pins/U1.txt` (signo=11, si_addr=0x38,
  rip_off `0x5114b7`, insn `ff 60 38`, `rax=0x0`), `logs/u1b_r1.log`/
  `u1b_r2.log` (`KeyError: None` ×2).
- Source pinned firsthand at HEAD `507a9537` and fork master
  `47536d69`: both changed files byte-identical pre-fix; the fix site
  (`_process_segregated_call_tag` :357, `SegregatedCall` :371,
  `next_event` :384) and the `Channel.next_call_event()` precedent
  (:573, NULL check + `if tag is not None`) read from the lane's
  `src/` tree at the pinned HEAD.
- Fix built from a real edit in worktree `pr-work/l947-c7` (detached
  fork master `47536d69`); diff `diffs/l947-c7.diff` generated with
  `git diff`; `git apply --check` CLEAN and `git apply -R --check`
  CLEAN in pristine fork-master worktree `pr-work/l947-c7-verify`;
  applied files byte-identical to the worktree fix.
- No live probe run by this worker (gate busy — other lanes' Python
  probes active); no files deleted, no PR/issue filed, no push of any
  kind, no credentials used, no schedules created, no `MEMORY.md` edit.
