# PR PACK — L947-C3: aio `_ServicerContext.peer()` on NULL call → SIGSEGV (HIGH)

- **Finding:** L947-C3 (Lane L947, leg A1)
- **Severity:** HIGH — deterministic process crash (SIGSEGV), live-verified ×2
- **Upstream master HEAD (task pin):** `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`
- **Fork master:** `47536d69f6` (`[test] change secure_channel_create_test to work with v3 lame channels (#43972)`)
- **Pack built:** 2026-12-05 ~22:3x PKT, by implementation worker (wave worker; no PR/issue opened, no push, no crons, nothing deleted)
- **Diff:** `~/workspace/bounty-grpc/diffs/l947-c3.diff` — SHA256 `2e37360ad12532c0b283350cd4f2e7d127e2f79eeeb1c4aaf28b7cfa82ba9e13`
- **Worktree (edit source):** `~/workspace/bounty-grpc/worktrees/l947-c3` (detached HEAD at fork master `47536d69f6`)

## Issue

`grpc._cython.cygrpc._ServicerContext.peer()` — the aio server-side
`ServicerContext.peer()` — passes a NULL call pointer straight into core
and crashes the process. A fresh `RPCState` has `call == NULL`
(`aio/server.pyx.pxi:47-52`, `__cinit__` sets `self.call = NULL`), and
`peer()` calls `grpc_call_get_peer(self._rpc_state.call)` with no NULL
check. Any Python code in the process that can construct an
`RPCState` + `_ServicerContext` (both importable from the `cygrpc`
module) and call `.peer()` before any RPC has started kills the
process with SIGSEGV — no server, no client, no network needed.

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`,
`_ServicerContext.peer()` (lines 238–243 at fork master):

```python
def peer(self):
    cdef char *c_peer = NULL
    c_peer = grpc_call_get_peer(self._rpc_state.call)
    peer = (<bytes>c_peer).decode('utf8')
    gpr_free(c_peer)
    return peer
```

`RPCState.__cinit__` sets `self.call = NULL` and the call is only
populated later, when the server actually starts an RPC
(`_request_call` path). Nothing between construction and `peer()` checks
for that: `peer()` does not call `raise_for_termination()` (which in any
case only checks `abort_exception` / `status_sent` / server STOPPED, not
`call == NULL`). Core's `grpc_call_get_peer(NULL)` dereferences the NULL
pointer (`mov rax,[rdi]` + vtable jump) before it can return anything.

Note the asymmetry with the sync side: sync `Call.cancel()` and
`Call._start_batch()` DO check `is_valid` (`call.pyx.pxi`, `cancel()`:
`if not self.is_valid: raise ValueError("invalid call object cannot be
used from Python")`), but sync `Call.peer()` and `Call.set_credentials()`
do not — that is L928-C4, the same missing-guard shape on the sync path.

## Impact

- **Deterministic denial of service / process kill:** SIGSEGV, rc=-11,
  reproduced in two fresh subprocesses (r1 = r2). Any in-process Python
  caller that can reach the importable `cygrpc` entry points can crash
  the host process; in an aio server process this kills every in-flight
  RPC, not just the offending one.
- **No privilege or network precondition:** trigger is pure local Python
  (`AioServer` + `RPCState` + `_ServicerContext`, all importable from
  `grpc._cython.cygrpc`); no client connection, no credentials, no
  network traffic.
- **Same sink as L928-C4:** the faulting core call is
  `grpc_call_get_peer(NULL)` — see "Relationship to earlier reports"
  below for the byte-identical pin evidence.

## Reproduction (exact commands + observed results)

Live runtime: released grpcio 1.86.0 wheel in
`~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`).
Harness: `lanes/L947/poc_l947.py` leg `a1()`, run by
`lanes/L947/run_l947.py` (fresh subprocess per test, 2 rounds, 25 s
timeout).

```sh
cd ~/workspace/bounty-grpc/lanes/L947
~/workspace/bounty-grpc/poc-venv/bin/python run_l947.py A1
```

Trigger (from `poc_l947.py`, `a1()`):

```python
import asyncio
from grpc._cython import cygrpc
loop = asyncio.new_event_loop()
srv = cygrpc.AioServer(loop, None, [], (), (), None)
rpc = cygrpc.RPCState(srv)
ctx = cygrpc._ServicerContext(rpc, None, None, loop)
ctx.peer()   # <-- crashes here
```

Observed (logs `lanes/L947/logs/a1_r1.log`, `a1_r2.log` — identical):

```
A1 peer on NULL call...
```

then the process dies — no `A1 peer:` line, no pass line. Runner
records rc=-11 (SIGSEGV) in both rounds (r1 = r2).

Pin (`lanes/L947/pins/A1.txt`, ptrace via `lanes/L777/trace_pin`):

```
CRASH: pid=79228 signo=11 si_code=1 si_addr=(nil)
RIP_MAP: .../grpc/_cython/cygrpc.cpython-312-x86_64-linux-gnu.so rip_off=0x4f5e10
INSN_BYTES: 48 8b 07 ff 60 30 ...
```

i.e. `si_addr=(nil)`, `rip_off 0x4f5e10`, insn `48 8b 07 ff 60 30`
(`mov rax,[rdi]` + `jmp *[rax+0x30]` — NULL deref + vtable jump).

## Fix (exact files + lines)

Minimal fix only: a NULL-call guard at the top of aio
`_ServicerContext.peer()`, raising `ValueError` — the same exception
type the sync side uses for an invalid call object
(`Call.cancel()`: `ValueError("invalid call object cannot be used from
Python")`), so both `peer()` methods refuse a NULL call the same way.

**File 1 — `src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`**
(`_ServicerContext.peer()`, was lines 238–243, now 238–251):

```python
def peer(self):
    cdef char *c_peer = NULL
    if self._rpc_state.call == NULL:
        # A fresh RPCState has a NULL call until the RPC is
        # actually started. Passing NULL to grpc_call_get_peer
        # dereferences it in core and crashes the process
        # (SIGSEGV). Refuse instead, mirroring the is_valid guard
        # on the sync Call.peer().
        raise ValueError(
            "peer() called on a ServicerContext with no active RPC")
    c_peer = grpc_call_get_peer(self._rpc_state.call)
    peer = (<bytes>c_peer).decode('utf8')
    gpr_free(c_peer)
    return peer
```

**File 2 — `src/python/grpcio_tests/tests_aio/unit/context_peer_test.py`**
(new test `test_peer_without_active_rpc_raises` in `TestContextPeer`,
after the existing live-path `test_peer`):

```python
async def test_peer_without_active_rpc_raises(self):
    # Regression test for L947-C3: _ServicerContext.peer() on an
    # RPCState whose call is NULL used to pass NULL to
    # grpc_call_get_peer and crash the process (SIGSEGV). It must
    # now raise instead of reaching core.
    from grpc._cython import cygrpc

    loop = asyncio.get_running_loop()
    server = cygrpc.AioServer(loop, None, [], (), (), None)
    rpc_state = cygrpc.RPCState(server)
    context = cygrpc._ServicerContext(rpc_state, None, None, loop)
    with self.assertRaises(ValueError):
        context.peer()
```

The test mirrors the lane's live trigger exactly (same constructor
arguments as `poc_l947.py` `a1()`), placed in `context_peer_test.py`
because that file already owns `ServicerContext.peer()` coverage, and
`from grpc._cython import cygrpc` in tests is an established pattern
(e.g. `tests/unit/_cython/_channel_test.py`). The existing `test_peer`
still covers the live-RPC path (peer address returned for a real call),
so the guard cannot silently break the normal path without failing it.

**Deliberately out of scope for this diff:** `peer_identities()` /
`peer_identity_key()` / `auth_context()` on the same class (L947-C4 —
same NULL-call shape, different sink `grpc_call_auth_context(NULL)`,
its own pack owed); sync `Call.peer()` / `set_credentials()`
(L928-C4 — see fold-vs-separate below). This diff touches `peer()`
only.

**Diff stats:** 2 files changed, +22 / −0.
`~/workspace/bounty-grpc/diffs/l947-c3.diff`, SHA256
`2e37360ad12532c0b283350cd4f2e7d127e2f79eeeb1c4aaf28b7cfa82ba9e13`
(44 lines).

**Base identity (verified firsthand):** both touched files are
byte-identical between hunt HEAD `507a9537` and fork master
`47536d69` (pre-edit SHAs):
- `aio/server.pyx.pxi`: `b8218d167fb8c1b0965b4f641fb79a8e265caa0944d9319d8a3dce6dd095deab`
- `tests_aio/unit/context_peer_test.py`: `74b27130275bba077edd853a15b00a04712d7ed2b9d299ed36654b626a5411e0`

So the diff applies cleanly to either base; it was generated from a
real file edit in the fork-master worktree
(`~/workspace/bounty-grpc/worktrees/l947-c3`), never hand-written.

**Verification of the diff (all firsthand, this session):**
- `git apply --check` on a pristine fork-master checkout
  (`~/workspace/bounty-grpc/worktrees/l947-c3-verify`, fresh worktree at
  `47536d69f6`): **OK**.
- Applied there: the two patched files are byte-identical to the edit
  worktree's files (SHA256 `4fde936e…` for `server.pyx.pxi`,
  `ec22f3db…` for `context_peer_test.py` in both worktrees).
- Reverse-apply: `git apply -R --check` **OK** in both worktrees;
  actually reversed in the verify worktree, restoring
  `server.pyx.pxi` to its pristine SHA `b8218d16…`. The verify
  worktree was left in place, pristine, at fork master.
- `python3 -m py_compile` on the touched test file: **OK**.
- No Cython compile was run: Cython is not installed in this sandbox
  (`python3 -c "import Cython"` → `ModuleNotFoundError`), and no build
  of the C extension was required by the task. The `.pyx` change was
  verified by diff review + the apply/reverse-apply checks above; it is
  a 7-line guard using only constructs already present in the file
  (`NULL` comparison, `raise ValueError`), and it does not alter any
  other code path.

## Tests

| Test | Location | Status |
|------|----------|--------|
| `test_peer_without_active_rpc_raises` (new) | `src/python/grpcio_tests/tests_aio/unit/context_peer_test.py` | Added in this diff; asserts `ValueError` from `peer()` on a fresh `RPCState` (NULL call). Syntax-checked (`py_compile` OK). **Not executed** — executing it requires a built `cygrpc` from the patched sources; no C-extension build was run in this session (see above). |
| `test_peer` (existing, live path) | same file | Untouched; covers `peer()` returning the peer address for a real RPC — guards against the fix breaking the normal path when the suite runs. |

No other tests were added or changed. The lane's live legs (A1 rc=-11
×2 pre-fix) are the proof of the bug; the new unit test is the
regression proof for the fix once the suite runs against patched
sources.

## Relationship to earlier reports (L928-C4 — byte-identical sink, new aio trigger)

L947-C3 is a **new aio trigger on the exact same sink as L928-C4**,
not a duplicate of it:

| | L928-C4 (sync) | L947-C3 (aio, this pack) |
|---|---|---|
| Trigger | `cygrpc.Call().peer()` — fresh `Call()`, `c_call == NULL` | `cygrpc._ServicerContext.peer()` — fresh `RPCState`, `call == NULL` |
| Fix site | `call.pyx.pxi`, `Call.peer()` (+ `set_credentials()`) | `aio/server.pyx.pxi`, `_ServicerContext.peer()` |
| Leg | T08, rc=-11 ×2 | A1, rc=-11 ×2 |
| Pin | `si_addr=(nil)`, `rip_off 0x4f5e10`, insn `48 8b 07 ff 60 30` | `si_addr=(nil)`, `rip_off 0x4f5e10`, insn `48 8b 07 ff 60 30` |

Shared-sink evidence, verified firsthand from both lanes' pin files
this session (not just the notes):
- L928 `lanes/L928/pins/T08.txt`: `signo=11 si_addr=(nil)`,
  `rip_off=0x4f5e10`, `INSN_BYTES: 48 8b 07 ff 60 30 …`
- L947 `lanes/L947/pins/A1.txt`: `signo=11 si_addr=(nil)`,
  `rip_off=0x4f5e10`, `INSN_BYTES: 48 8b 07 ff 60 30 …`
- Both notes agree verbatim (L928 note §1 C4, lines 94–95; L947 note
  §1 C3). Same faulting address, same si_addr, same first 6
  instruction bytes — the same `grpc_call_get_peer(NULL)` deref reached
  through two different Python wrappers.

**Fold vs separate — presented WITHOUT deciding (parent decides at
filing time):**
- **Option A — fold into the L928-C4 fix:** one PR guarding both
  `peer()` methods (sync `Call.peer()` in `call.pyx.pxi` + aio
  `_ServicerContext.peer()` in `aio/server.pyx.pxi`, and
  `set_credentials()` on the sync side if the L928-C4 pack covers it),
  on the grounds that they are the same missing guard over the same
  core call (`grpc_call_get_peer(NULL)`), with one regression test per
  trigger. This diff's aio hunk + test would slot into that PR
  unchanged.
- **Option B — separate PR for L947-C3:** file this diff exactly as it
  stands — aio `peer()` guard + aio regression test only — on the
  grounds that the trigger, the wrapper class, and the file are
  distinct from L928-C4's, and the two findings were verified as
  separate live legs (T08 vs A1). The L928-C4 fix would then be its
  own PR.
- Either way, this pack's diff is built as a **standalone fix for
  L947-C3** and applies cleanly on its own; no decision is baked into
  it. Note: no L928-C4 pack exists on disk yet (no `PR-PACK-L928-*`
  file found), so if Option A is chosen, the L928-C4 pack/diff still
  needs to be built or this diff merged into it at filing time.

Also note for the parent, not part of this fix: L947-C4
(`peer_identities()` / `auth_context()` on the same aio class) shares
its sink with L928-C8 (`grpc_call_auth_context(NULL)`, rip_off
`0x4f5ee0`) in the same way — the same fold-vs-separate question will
arise for that pair, with its own pack.

## Dup screen

Fresh screen run by the coordinator 2026-12-05 ~22:2x PKT — 10 MCP
`search_issues` queries over `repo:grpc/grpc`. Output on disk at
`~/workspace/bounty-grpc/coordrun/dup_l947_fresh.log` (read firsthand
this session; totals below match it exactly — this worker did not
re-run the queries):

- **C3 query** (`aio ServicerContext peer null call crash`):
  **total 28**. Closest hit: **#25400 (open)** — `peer()`
  `UnicodeDecodeError`, i.e. a decode error on a returned peer string,
  **not** a NULL-call segfault. No hit describes a NULL-call crash in
  aio `peer()` or a `grpc_call_get_peer(NULL)` guard.
- **PR-scoped query** (`is:pr cygrpc segfault crash`): **total 7** —
  our own open PRs **#44112, #44115, #44110** (different fix sites) +
  closed **#42247, #20805** (plus 2 further hits, none matching). No
  matching fix PR for this sink/trigger.
- **Verdict: CLEAN.** No upstream issue or PR covers aio
  `_ServicerContext.peer()` on a NULL call, and none of our own open
  PRs touches this fix site.

## Master-build re-test status

**OWED — not done.** All proof so far is wheel-only: every L947-C3 leg
(A1 rc=-11 ×2, pin above) ran against the released grpcio 1.86.0 wheel
in `~/workspace/bounty-grpc/poc-venv`, **not** against a build of
master. This is the known wheel caveat (residual R-L686-2, also
R-L947-1 / R-L928-1): a master-build re-test of the A1 trigger is owed
before filing, same as the L715 / L777 / L928 families. **No master
proof is claimed in this pack.** The fix itself is source-level (a
NULL check before the core call) and its base files are byte-identical
between hunt HEAD and fork master, but the crash's presence on master
has not been re-proven live.

## Evidence / source files

- Lane note: `~/workspace/bounty-grpc/lanes/L947/L947-rce-python-cext-2-NOTE.md`
  — note SHA256 `9b2fe2b9954d7ab876e34add79c5783332a5a5c2b0daac454ce8d78b8e120383`
  (verified this session: `head -374 <note> | sha256sum` matches).
  L947-C3 is §1 C3; A1 legs/pins in §1/§7.
- L928 note: `~/workspace/bounty-grpc/lanes/L928/L928-rce-python-cext-1-NOTE.md`
  — L928-C4 is §1 C4 (T08/T09); note SHA256
  `355e63fbdd323ba4788805bdf87f1cdad6e2916142397ee9383ba8cf36c70eb6`.
- Trigger: `lanes/L947/poc_l947.py` `a1()`; runner `lanes/L947/run_l947.py`.
- Logs: `lanes/L947/logs/a1_r1.log`, `a1_r2.log`; pin `lanes/L947/pins/A1.txt`.
  L928 pin: `lanes/L928/pins/T08.txt`.
- Pack: `~/workspace/bounty-grpc/PR-PACK-L947-C3.md` (this file).
- Diff: `~/workspace/bounty-grpc/diffs/l947-c3.diff`.
- Edit worktree: `~/workspace/bounty-grpc/worktrees/l947-c3` (fork master
  `47536d69f6`, 2 modified files, fix in place). Verify worktree:
  `~/workspace/bounty-grpc/worktrees/l947-c3-verify` (left pristine at
  fork master after the apply/reverse checks).

## What this worker did NOT do

- No PR/issue opened, filed, or commented on anywhere; no `git push`
  of any kind (parent orchestrates pushes sequentially).
- No master-build re-test (owed, see above); no live probe/model run
  (no gate needed — no live legs were run in this session).
- No C-extension build; no Cython compile (Cython not installed here).
- No crons/schedules created; no files deleted; VIRUSBABAA not used.
