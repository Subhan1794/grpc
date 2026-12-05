# PR PACK — L965-C2: `integrated_call` / `segregated_call` / `AioChannel.call` with a hostile `registered_call_handle` int → SIGSEGV (HIGH)

**Status: LIVE-VERIFIED (wheel-only), PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded below is the coordinator's fresh screen, recorded here, not re-run by this worker. Master-build re-test is OWED (see below) — do not claim master proof.**

- Candidate: L965-C2 (lane L965, note `lanes/L965/L965-rce-python-cext-4-NOTE.md`, note SHA256 `be005e1ec5ec9cf15d46b61194f70435511e846d22e69e57f0032a77b25331cb`, High). One fix covers all four crash legs (H37/H39/H40/H41) — sync integrated, sync segregated, and aio share the same unchecked sink.
- Live verification: lane L965 legs H37, H39, H40, H41, each reproduced in two fresh subprocesses (r1 = r2), rc=-11 (SIGSEGV) ×2 each, on the released grpcio 1.86.0 wheel (`~/workspace/bounty-grpc/poc-venv`, `grpc.__version__ == 1.86.0`), loopback only. Pins via `lanes/L777/trace_pin`: H37/H41 identical — si_addr `0xdeadbf2f` (0xDEADBEEF+0x40), rip_off `0x4fdcc4`, insn `41 80 7d 40 00 4c 8b 5c 24 08`, cygrpc ret `+0x5231f0` — same sink, sync and aio entries.
- Master HEAD: task HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All three changed files are byte-identical between that HEAD and fork master `47536d69` (see "Fix"), so the diff applies cleanly to either base.
- Diff: `diffs/l965-c2.diff` — 3 files, +192/−0. SHA256 `0e56eb1de62abf0f6b92d8fda9776e13805d1822e23daa090ce174a42466bffe`. `git apply --check` clean against a pristine fork-master checkout; reverse-apply clean, files return to pristine SHAs; applied files byte-identical to the fixed files (channel.pyx.pxi `929a9c52…`, aio/channel.pyx.pxi `c84956e4…`, cygrpc_test.py `d84d3f22…`). Worktree: `worktrees/l965-c2` (detached fork master `47536d69`, fix applied); verify worktree `worktrees/l965-c2-verify`.

## Proposed PR title

`[python] Reject registered-call handles not issued by the channel instead of segfaulting`

## Proposed PR body (paste-ready, professional)

### Issue

Passing an arbitrary integer as `registered_call_handle` to `Channel.integrated_call()`, `Channel.segregated_call()`, or `AioChannel.call()` crashes the whole process with SIGSEGV instead of failing the call:

```python
from grpc._cython import cygrpc
ch = cygrpc.Channel(b"127.0.0.1:1", (), None)
ch.integrated_call(0, b"/t/M", None, time.time() + 10, None, None,
                   [(ops, "t")], None, 0xDEADBEEF)  # SIGSEGV
```

The same crash fires through the segregated entry and through the asyncio entry (`AioChannel.call(..., 0xDEADBEEF)`). Even the small int `1` crashes. Any Python code in the process that can reach a channel object with an attacker-influenced integer kills the process, not just the call.

### Root cause

`_call()` (`src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi`) passes `cpython.PyLong_AsVoidPtr(registered_call_handle)` straight to `grpc_channel_create_registered_call()` with no validation, and `_AioCall._create_grpc_call()` (`src/python/grpcio/grpc/_cython/_cygrpc/aio/call.pyx.pxi`) does the same. Core casts the value to `Channel::RegisteredCall*` and dereferences method/host at +0x40 (`si_addr=0xDEADBEEF+0x40`). The `0` control is safe only by accident: `0` is falsy, so both paths take the normal `grpc_channel_create_call()` branch and never touch the registered branch.

### Fix

Validate the handle against the handles this channel itself issued, before any Core call. `Channel.get_registered_call_handle()` / `AioChannel.get_registered_call_handle()` store each issued handle (a `CallHandle`, whose `.call_handle` is the raw `RegisteredCall*` as a Python long) in the channel's `_registered_call_handles` dict, and the legitimate handle for a method always comes from that dict — so membership there is the exact validity test. A new module-level helper `_check_registered_call_handle()` raises `ValueError` for any truthy handle not in the dict, and is called at the top of all three public entries:

- `Channel.integrated_call()` and `Channel.segregated_call()` (`channel.pyx.pxi`) — `_call()` itself is only reachable through these two (via `_integrated_call()` / `_segregated_call()`), so guarding them covers the sync sink completely.
- `AioChannel.call()` (`aio/channel.pyx.pxi`) — the only constructor path for `_AioCall`, so guarding it covers the aio sink. The aio entry needed its own guard: it was the same unchecked pattern, not already guarded.

Falsy handles (`None` / `0`) are left alone — they take the normal-call branch, unchanged. A handle issued by a *different* channel is now rejected too: it was never a supported use (the `RegisteredCall` belongs to that channel's Core channel), and passing it to this channel's `grpc_channel_create_registered_call()` was already undefined behavior in Core.

### Tests

Added to `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` (`TypeSmokeTest`, no server needed — the crash fires at call creation):

- `test_integrated_call_hostile_registered_call_handle` — handles `0xDEADBEEF` and `1` must raise `ValueError` (previously SIGSEGV).
- `test_segregated_call_hostile_registered_call_handle` — handle `0xDEADBEEF` must raise `ValueError` (previously SIGSEGV).
- `test_integrated_call_registered_call_handle_controls` — this channel's own handle from `get_registered_call_handle()` is still accepted, and handle `0` still takes the normal branch.
- `test_aio_call_hostile_registered_call_handle` — aio handles `0xDEADBEEF` and `1` must raise `ValueError` (previously SIGSEGV).
- `test_aio_call_registered_call_handle_controls` — the aio legitimate-handle and handle-`0` controls.

Tests were not executed: running them needs a built C extension from this fix, and the only available runtime is the unpatched 1.86.0 wheel. `python3 -m py_compile` on the test file passes. The `.pyx.pxi` change was verified by inspection: the helper and its three call sites use only names already defined/used in the same files (`_registered_call_handles`, `CallHandle.call_handle`, `ValueError`, `NULL`-free plain Python), at the correct indentation. Cython is NOT installed in this sandbox (checked system python, `poc-venv`, and `PATH` — no `cython` module/binary), so no Cython parse was possible; say so if asked.

## Issue

`integrated_call` / `segregated_call` / `AioChannel.call` with a hostile `registered_call_handle` int dereference the int as a `Channel::RegisteredCall*` and crash the process with SIGSEGV. Same sink in the sync and aio entries.

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi`:

- `_call()` (lines 275-280 at HEAD) — `if registered_call_handle:` then `grpc_channel_create_registered_call(channel_state.c_channel, NULL, flags, c_completion_queue, cpython.PyLong_AsVoidPtr(registered_call_handle), _timespec_from_time(deadline), NULL)` — no validation of the int. Core casts it to `Channel::RegisteredCall*` and reads method/host at +0x40 (pin si_addr `0xdeadbf2f` = 0xDEADBEEF+0x40, rip_off `0x4fdcc4`, insn `41 80 7d 40 00 4c 8b 5c 24 08`, cygrpc ret `+0x5231f0`).
- `_call()` is only invoked from `_integrated_call()` and `_segregated_call()`, which are only invoked from `Channel.integrated_call()` and `Channel.segregated_call()` (verified firsthand by grep at HEAD). So the two public sync methods are the complete sync entry surface.

`src/python/grpcio/grpc/_cython/_cygrpc/aio/call.pyx.pxi`:

- `_AioCall._create_grpc_call()` (lines 116-126 at HEAD) — the same unchecked pattern: `if registered_call_handle:` then `grpc_channel_create_registered_call(self._channel.channel, NULL, _EMPTY_MASK, global_completion_queue(), cpython.PyLong_AsVoidPtr(registered_call_handle), c_deadline, NULL)`. H41's pin is byte-identical to H37's (si_addr `0xdeadbf2f`, rip_off `0x4fdcc4`) — same sink, aio entry. The aio entry was NOT already guarded; it needed its own fix.
- `_AioCall` is only constructed from `AioChannel.call()` (verified firsthand by grep at HEAD), so guarding `call()` covers the aio sink completely.

Why membership in `_registered_call_handles` is the right test: `CallHandle.call_handle` is `PyLong_FromVoidPtr(self.c_call_handle)` (call.pyx.pxi is `CallHandle`'s home at lines 110-131 of `channel.pyx.pxi`), and `get_registered_call_handle()` stores one `CallHandle` per method in the channel's `_registered_call_handles` dict and returns that int. The public layers (`grpc/_channel.py:2078-2092`, `grpc/aio/_channel.py:522-543`) always obtain the handle from the same channel's `get_registered_call_handle()` — no legitimate caller passes any other int. Handles are never removed from the dict (no deregistration API), and the `RegisteredCall*` stays valid while the channel lives, so a handle validated at entry cannot go stale while the channel is open; a closed channel is refused earlier (`_call` raises `ValueError` on `channel_state.open == False`; `AioChannel.call` raises `UsageError` when closed).

## Impact

HIGH. A deterministic, trivially triggered SIGSEGV in the Python client path: any Python code in the process that can reach a channel object and pass an attacker-influenced integer as the registered-call handle kills the whole process. Three entries share the sink (integrated, segregated, aio); even the int `1` crashes. No server, no network peer, and no race window is needed — the crash fires at call creation against a loopback target. The `0` control is safe only because `0` is falsy and takes the normal-call branch.

## Reproduction (exact commands + observed rc/pins)

Lane L965 legs H37/H39/H40/H41 (`lanes/L965/poc_l965.py`, functions `h37`/`h39`/`h40`/`h41`; runner `lanes/L965/run_l965.py` spawns one fresh subprocess per test, 2 rounds). Exact legs (grpcio 1.86.0 wheel, `~/workspace/bounty-grpc/poc-venv`):

```python
import time
from grpc._cython import cygrpc
ch = cygrpc.Channel(b"127.0.0.1:1", (), None)
ops = [cygrpc.SendInitialMetadataOperation((), 0),
       cygrpc.ReceiveStatusOnClientOperation(0)]
# H37: integrated, handle=0xDEADBEEF -> SIGSEGV
call = ch.integrated_call(0, b"/t/M", None, time.time() + 10, None, None,
                          [(ops, "t")], None, 0xDEADBEEF)
# H39: integrated, handle=1 -> SIGSEGV (same call, last arg 1)
# H40: segregated, handle=0xDEADBEEF -> SIGSEGV (ch.segregated_call(...))
```

```python
import asyncio
from grpc._cython import cygrpc
loop = asyncio.new_event_loop()
ch = cygrpc.AioChannel(b"127.0.0.1:1", (), None, loop)
# H41: aio, handle=0xDEADBEEF -> SIGSEGV
call = ch.call(b"/t/M", None, None, None, 0xDEADBEEF)
```

Observed (recorded in the lane note): rc=-11 (SIGSEGV) ×2 each (r1 = r2). Pins (`lanes/L777/trace_pin`): H37 si_addr `0xdeadbf2f`, rip_off `0x4fdcc4`, insn `41 80 7d 40 00 4c 8b 5c 24 08`, cygrpc ret `+0x5231f0`; H41 pin identical (same sink, aio entry).

Controls: H38/H42 `handle=0` → rc=0 ×2 — `0` is falsy, so both paths take the normal `grpc_channel_create_call` branch, never the registered branch. H49–H51 (`_AioCall` with empty / NUL-byte method, then `cancel`) rc=0 ×2 — the empty-method call itself is safe; only the hostile handle derefs.

## Fix (exact files + lines)

Base: fork master `47536d69` (worktree `worktrees/l965-c2`, detached HEAD). All three changed files byte-identical between hunt HEAD `507a9537` and fork master `47536d69`:

- `src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi` — pristine SHA256 `a63a09829460fae87b1512f322a4e4281f6961307f8e6d78051a2a8fa5a8d744`; fixed SHA256 `929a9c52f8280c7ae7de9b0f687b92b383478d07a2a1abe57dc7ecde7f9e97d8`.
- `src/python/grpcio/grpc/_cython/_cygrpc/aio/channel.pyx.pxi` — pristine SHA256 `95320dd9871be071593514c7118dfb9cf6f82bf01a3391cadc640c2eb3c7dc01`; fixed SHA256 `c84956e4e75a304a4bd493e96537cfc793e54cebbd25e0c115a5175648816d0f`.
- `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` — pristine SHA256 `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`; fixed SHA256 `d84d3f22f461b3a0a364fa82c2c96cba3da805bd549120c74d28f9022ddecb69`.

Change (3 files, +192/−0; line numbers in the FIXED files):

- `channel.pyx.pxi:132-155` — new module-level helper `_check_registered_call_handle(registered_call_handles, registered_call_handle)` (`cdef void ... except *`, same idiom as `_call`): if the handle is truthy, scan the channel's `_registered_call_handles` values for a `CallHandle` whose `.call_handle` equals it; return on a match, else raise `ValueError('Invalid registered call handle: the handle was not issued by this channel')`. The helper is defined in `channel.pyx.pxi` (included into `cygrpc.pyx` before the aio files), so the aio file uses the same helper — one definition, three call sites.
- `channel.pyx.pxi:590-591` — `Channel.integrated_call()`: call the helper before `_integrated_call()`.
- `channel.pyx.pxi:632-633` — `Channel.segregated_call()`: call the helper before `_segregated_call()`.
- `aio/channel.pyx.pxi:156-157` — `AioChannel.call()`: call the helper before constructing `_AioCall()` (after the existing closed-channel and credentials checks, so their error precedence is unchanged).

```python
cdef void _check_registered_call_handle(
    dict registered_call_handles, object registered_call_handle) except *:
  if registered_call_handle:
    for call_handle in registered_call_handles.values():
      if registered_call_handle == call_handle.call_handle:
        return
    raise ValueError(
        'Invalid registered call handle: the handle was not issued by '
        'this channel')
```

Honest limits: the check is a membership gate, not a type gate — a hostile object whose `__eq__` returns `True` for every comparison would pass it, but then `PyLong_AsVoidPtr` raises `TypeError` on the non-int (no crash; the worst case is a Python exception, never a deref). A handle issued by a *different* channel is rejected, which is the intended fix (cross-channel handles were never supported — the `RegisteredCall` belongs to that channel's Core channel). No behavior change for falsy handles (`None`/`0` → normal-call branch) or while the channel is running; closed channels keep their existing errors.

## Tests

New regression tests in `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` (`TypeSmokeTest`, after `test_next_call_event_after_close`), +161 lines including an `import asyncio`:

- `test_integrated_call_hostile_registered_call_handle` (line 88) — handles `0xDEADBEEF` and `1` raise `ValueError` (previously SIGSEGV, H37/H39).
- `test_segregated_call_hostile_registered_call_handle` (line 123) — handle `0xDEADBEEF` raises `ValueError` (previously SIGSEGV, H40).
- `test_integrated_call_registered_call_handle_controls` (line 154) — this channel's own `get_registered_call_handle()` handle is accepted, and handle `0` still takes the normal branch (H38 control).
- `test_aio_call_hostile_registered_call_handle` (line 198) — aio handles `0xDEADBEEF` and `1` raise `ValueError` (previously SIGSEGV, H41).
- `test_aio_call_registered_call_handle_controls` (line 225) — the aio legitimate-handle and handle-`0` controls (H42 control).

Verification performed by this worker (no C extension build, per task scope):

- `python3 -m py_compile` on the modified test file: PASS (in both the fix worktree and the verify worktree after applying the diff).
- `.pyx.pxi` check by inspection: the helper and its three call sites use only names already defined/used in the same files (`_registered_call_handles`, `CallHandle.call_handle`, `ValueError`), correct indentation (2-space in `channel.pyx.pxi`, 8-space in `aio/channel.pyx.pxi`), no trailing whitespace (`git diff --check` clean). Cython is NOT installed in this sandbox (checked system python, `poc-venv`, and `PATH` — no `cython` module/binary), so no Cython parse was possible; say so if asked. No live run of the new tests (needs a built extension from this fix; only the unpatched 1.86.0 wheel is available).
- Diff verification: `git apply --check` CLEAN against a pristine fork-master checkout (`worktrees/l965-c2-verify`); applied files byte-identical to the fixed files (SHAs above); `git apply -R --check` CLEAN and reverse-apply restores pristine SHAs (`a63a0982…`, `95320dd9…`, `88c0666d…`), verify worktree clean afterward.

## Relationship to earlier reports

Distinct fix site — this fix covers ONLY the registered-call-handle validation in the three call entries above and shares no fix with any filed or packed finding:

- L965-C1 (`CallHandle()` with an attacker int as the *channel* pointer → SIGSEGV, `channel.pyx.pxi` `CallHandle.__cinit__`, H31/H32/H33/H43) — same file, different class and sink (wild channel pointer into `Channel::RegisterCall`, rip_off `0x8ffcb0`); NOT touched by this diff; needs its own pack.
- L965-C3/C4 (`Server.register_method` / `start` after `destroy()`, `server.pyx.pxi`), L965-C6 (`Call.set_credentials` on empty `Call`, `call.pyx.pxi`), L965-C7 (`_BatchOperationTag.prepare()` ops-array overflow, `tag.pyx.pxi`), L965-C8 (`CompletionQueue.clear()` `AttributeError`) — all different files/sinks; none touched here.
- L947/L959 cygrpc families (L947-C1 NULL server, L947-C7 segregated next_event after drain, L959-C1 `_GrpcArgWrapper`, etc.) — different files or different functions; none touched here. The L947-C7 pack touched `SegregatedCall.next_event()` in the same file but a different method; this diff does not overlap it.
- No filed PR shares this fix site (see Dup screen: the PR-scoped query found no matching fix PR).

## Dup screen

Fresh screen run by the coordinator 2026-12-05 ~23:0x PKT (10 MCP `search_issues` queries), recorded here verbatim — NOT re-run by this worker. Verdict: CLEAN.

- Query totals (10 queries): 181 / 10 / 17 / 220 / 13 / 0 / 9 / 0 / 0 / 2.
- Closest hits checked, neither matches:
  - #35944 — checked, not this defect.
  - #40142 (open) — infrequent segfault right after server starts: a startup race, different trigger, not a hostile registered-call handle deref.
- PR-scoped query: 0 / 0 / 2 — no matching fix PR.
- Parent must still run a FRESH GitHub API dup screen immediately before filing, per the PR-direct rule.

## Master-build re-test status

OWED — explicitly NOT done. All proof so far is wheel-only: every crash leg (H37/H39/H40/H41 rc=-11 ×2, pins above) ran against the released grpcio 1.86.0 wheel, not a master build (wheel caveat R-L686-2, carried in the lane note §0/§6 R-L965-1). This pack does NOT claim master-build proof. Before filing, the parent/coordinator must re-run legs H37/H39/H40/H41 against a master-built grpcio and confirm the crash reproduces there (and, ideally, that this fix resolves it in that build).
