# PR PACK — L978-C1: AioChannel.close() use-after-free — stale registered-handle _AioCall segfaults (and silently routes to the wrong channel)

**Status: LIVE-VERIFIED HIGH, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — a fresh dup screen WAS run for this pack (see "Dup
screen"), but it must be re-run immediately before filing in case
something lands upstream in the meantime (notably open #44027, which
touches the same `close()`). The coordinator/parent files; this worker
only drafts. No PR/issue filed, no branch pushed, nothing deleted, no
crons created.**

- Candidate: L978-C1 (lane L978, note
  `lanes/L978/L978-rce-python-cext-6-NOTE.md`, SHA-256
  `cbcbf7d66f6454c839487c54c91fd6cf51def6eaba3a4c35eb206421b5c1378f`
  verified firsthand by this worker; GRPC.xlsx row 1138; coordinator
  batch 427).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only, each leg run
  twice in fresh subprocesses. Evidence: `lanes/L978/poc_l978.py`
  (legs a67c–a67n), `lanes/L978/logs/` (per-leg r1/r2 logs),
  `lanes/L978/pins/` (a67d/a67e/a67g/a67h/a67m pin files).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fork master:
  `47536d69f6`. All three base files are byte-identical between hunt
  HEAD and fork master (verified firsthand via `git show` SHA-256):
  `aio/channel.pyx.pxi` `95320dd9…`, `aio/call.pyx.pxi` `aeaed2ea…`,
  `tests/unit/_cython/cygrpc_test.py` `88c0666d…` — the fix site pins
  at both.
- Fix diff: `diffs/l978-c1.diff` (SHA-256
  `4363ec342802597e3ff228e2fe9b17b818985d7b16cc70c3d0428d4d370ef2c0`,
  120 lines, 3 files, +72/−1), generated from a real edit in worktree
  `grpc/pr-work/l978-c1` (detached HEAD `47536d69`, fork master);
  `git apply --check` CLEAN against a pristine `47536d69` worktree and
  the applied result is byte-identical to the worktree fix (verified
  firsthand by this worker); reverse-apply restores the pre-fix files
  exactly (verified firsthand).

## Proposed PR title

`[Python][AIO] Null AioChannel's core pointer on close and refuse calls on a closed channel`

## Proposed PR body (paste-ready, professional)

### Issue

`AioChannel.close()` destroys the core channel without nulling
`self.channel`, leaving a dangling pointer. A stale registered-handle
`_AioCall` built after close dereferences the freed channel — and the
freed `RegisteredCall` — and segfaults. `AioChannel.call()` refuses
closed channels, but `_AioCall` can be constructed directly, bypassing
that guard, and `get_registered_call_handle()` — the only post-close
accessor without a `closed()` guard — happily mints fresh handles from
the dangling pointer. A second `close()` destroys the same freed
channel a second time, corrupting the heap so that even a *different*,
live channel crashes on its next use. And when the freed slot is reused
by a new channel, the stale call silently executes against the *wrong*
channel — a call created on a channel whose target was dead returns a
live server's response.

### Reproduction (live, loopback, released grpcio 1.86.0)

Direct use of the private Cython API (`grpc._cython.cygrpc`), all legs
run twice in fresh subprocesses (`lanes/L978/poc_l978.py`, legs a67*):

```python
import asyncio
from grpc._cython import cygrpc

loop = asyncio.new_event_loop()
ch = cygrpc.AioChannel(b"127.0.0.1:1", (), None, loop)
h = ch.get_registered_call_handle(b"/t/M")   # handle minted pre-close
ch.close()                                   # destroys core channel, pointer left dangling
call = cygrpc._AioCall(ch, None, b"/t/M", None, None, h)  # SIGSEGV
```

Crash faces (each `rc=-11` x2):

| Leg | Shape | Pin |
|---|---|---|
| a67g | close, then stale `_AioCall`, no grooming | `si_addr=0x3110000, rip=0x3110000` (wild jump), ret `+0x4fdd91` |
| a67h | handle cached pre-close, then stale `_AioCall` | `si_addr=(nil), rip=0x0`, ret `+0x4fdd91` |
| a67m | churn + stale handle + cancel | fault at rip_off `0x4fdd8e`, insn `41 ff d3` (`call *%r11`, r11=0) |
| a67d | 200 channels created+destroyed + stale handle | `si_addr=0xdeafbeef`, rip_off `0x4fdd42`, insn `f0 48 83 02 01` (locked refcount increment on a wild pointer); also `0x4fdd8e` and `rip=0x0` faces |
| a67e | double-close + use of a *different* live channel | `si_addr=0x1a7e243000, rip=0x1a7e243000` (wild vtable jump), ret `+0x4fd920`, `mov (%rdi),%rax; call *0x40(%rax)` (virtual slot 8 = `CheckConnectivityState`). The two channel pointers differed, so the slot was NOT reused — the second `grpc_channel_destroy` on the freed channel corrupts heap/shared state and the crash manifests on the next use of the other live channel |

Silent faces (live-proven, `rc=0` x2):

- a67n (wrong-channel routing, PROVEN): ch1 targets the dead address
  `127.0.0.1:1`; handle `h` is minted; ch1 is closed; a fresh channel
  to a LIVE UDS server reuses ch1's freed slot (pointer equality of
  `get_registered_call_handle(b"/t/M")`); a stale `_AioCall` built from
  the CLOSED ch1 with handle `h`, driven via
  `await call.unary_unary(b"hi", ())`, returns **`b'ok'`** — the call
  silently executed against the LIVE server through the reused slot,
  although it was created on a channel whose target was dead. Both
  rounds.
- a67f (use-after-destroy returns a plausible value): after
  double-closing ch1 with the slot reused,
  `reused.check_connectivity_state(True)` returned `4` and
  `reused.close()` returned — both operated on freed memory silently.

Discriminators (`rc=0` x2): a67k (closed `.call()`) →
`UsageError: Channel is closed.`; a67l (call created before close, then
await) → `AioRpcError UNAVAILABLE`; a67i (50x double-close alone),
a67j (close + 50 MB blobs + double-close) — double-close is harmless
when the slot is not reused.

### Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/aio/channel.pyx.pxi:107-109`
at HEAD `507a9537`:

```cython
def close(self):
    self._status = AIO_CHANNEL_STATUS_DESTROYED
    grpc_channel_destroy(self.channel)
```

`close()` destroys the core channel and never nulls `self.channel`,
and never checks whether it was already destroyed. Three holes
follow from that one site:

1. `get_registered_call_handle()` (`:114-130`) is the only post-close
   accessor without a `closed()` guard (`check_connectivity_state`,
   `watch_connectivity_state` and `call()` are all guarded). It mints
   a `CallHandle` from the dangling raw pointer
   (`PyLong_FromVoidPtr(self.channel)`) and caches it.
2. `_AioCall.__cinit__` → `_create_grpc_call`
   (`aio/call.pyx.pxi`) passes `self._channel.channel` straight to
   `grpc_channel_create_registered_call` / `grpc_channel_create_call`
   with no closed check. Core then runs
   `Channel::FromC(channel)->CreateCall(..., rc->path.Ref(), ...)`
   (`src/core/lib/surface/channel.cc:131`), dereferencing both the
   freed channel (virtual call through its vtable — the `0x4fdd8e`
   `call *%r11` / `rip=0x0` pins) and the freed `RegisteredCall`.
   `Channel` derives from `CppImplOf<Channel, grpc_channel>`, so
   `FromC` is a reinterpret cast and `CreateCall` is a virtual
   dispatch on the (freed) object.
3. A second `close()` calls `grpc_channel_destroy` on the freed
   channel again (a67e).

Nulling the pointer alone would NOT close hole 2: it would only turn
the use-after-free into a NULL dereference (`FromC(NULL)->CreateCall`
is still a virtual call through address 0 — the a67h pin, `rip=0x0`,
is exactly that shape). So the fix guards the call-creation path too.

### Impact

A process crash (SIGSEGV) from a stale aio call after channel close,
reachable from Python code in the process that holds a pre-close
registered handle or mints one after close — five distinct crash faces
on the released wheel, plus a silent integrity failure (a call
silently executed against the wrong live channel, returning the wrong
server's response) and silent use-after-destroy reads. The wrong-channel
face is the more dangerous half: no crash, no error, a response from a
server the caller never addressed. Reachability is cygrpc-level for the
direct `_AioCall` construction (the public aio `Channel` goes through
`call()`'s guard), but `get_registered_call_handle()` is called during
normal multicallable construction, so a handle minted before close is
an ordinary object to hold onto.

### Why High, not Critical / not Medium

- Not Critical: the trigger needs Python code in the process to hold
  or mint a registered handle across a close and build the call — it
  is not remotely triggerable by a peer, and the public aio `Channel`
  path is guarded by `call()`.
- Not Medium: five twice-reproduced SIGSEGV faces on the released
  1.86.0 wheel, a proven silent wrong-channel routing (a call on a
  dead-target channel returning a live server's `b'ok'`), and a
  double-close heap-corruption face that crashes an unrelated live
  channel. That is a memory-safety defect with a silent integrity
  failure mode, not a robustness nit.

### Fix

Three small changes, all in the aio Cython layer
(`diffs/l978-c1.diff`, 3 files, +72/−1):

1. `aio/channel.pyx.pxi` — `close()`: destroy only if non-NULL,
   then NULL the pointer. This makes double-close a no-op (a67e) and
   turns the dangling pointer into a detectable NULL.
2. `aio/channel.pyx.pxi` — `get_registered_call_handle()`: raise
   `UsageError('Channel is closed.')` when `closed()`, matching the
   guards `check_connectivity_state`, `watch_connectivity_state` and
   `call()` already have. No handle can be minted after close.
3. `aio/call.pyx.pxi` — `_AioCall._create_grpc_call()`: raise
   `UsageError('Channel is closed.')` when `self._channel.closed()`,
   before any core call. This is the load-bearing guard: it closes
   the direct-construction bypass of `call()`'s guard, including
   handles cached before close (a67h), which guard 2 alone cannot
   stop. `UsageError` is already defined in `aio/common.pyx.pxi`
   (included before `call.pyx.pxi`) and is the exception `call()`
   already raises for this exact situation, so the new raises are
   consistent with the existing contract.

```diff
 def close(self):
     self._status = AIO_CHANNEL_STATUS_DESTROYED
-    grpc_channel_destroy(self.channel)
+    if self.channel != NULL:
+        grpc_channel_destroy(self.channel)
+        self.channel = NULL
```

```diff
     def get_registered_call_handle(self, bytes method):
         ...
+        if self.closed():
+            raise UsageError('Channel is closed.')
         if method not in self._registered_call_handles:
```

```diff
     cdef void _create_grpc_call(self, ...):
         ...
+        if self._channel.closed():
+            raise UsageError('Channel is closed.')
+
         if registered_call_handle:
```

No other accessor needs a change: `check_connectivity_state` and
`watch_connectivity_state` are already guarded, and `call()` is
already guarded. The fix does not change behavior for any live
channel: `close()` on a live channel destroys exactly once, and calls
built before close (which already hold a real `grpc_call`) are
unaffected.

### Tests

Regression test added in the same diff,
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
`TypeSmokeTest.test_aio_channel_stale_registered_handle_after_close`
(the cygrpc-level home — the bug is at the cygrpc layer, and this file
already tests the private Cython API directly, e.g. the L969-C1
`SegregatedCall` test). It mirrors the PoC construction exactly
(`cygrpc.AioChannel(b"127.0.0.1:1", (), None, loop)`):

- mints a handle, closes the channel, closes it a second time
  (double-close must be a no-op, the a67e face);
- asserts `get_registered_call_handle` after close raises
  `UsageError: Channel is closed.`;
- asserts a direct `_AioCall` with the pre-close cached handle raises
  `UsageError` instead of crashing (a67g/a67h/a67d/a67m);
- asserts `channel.call(...)` after close still raises `UsageError`
  (pre-existing behavior, pinned).

Before the fix, the `_AioCall` assertion segfaults the test runner
rather than failing the test; after the fix it raises. The a67n
wrong-channel routing shape needs a live UDS server plus a running
event loop, so it is not replicated in this unit test — but it is
closed by the same guard: the stale `_AioCall` construction raises
before any core call is made, so no call can be routed to a reused
slot. The full a67n live shape stays in the lane PoC
(`lanes/L978/poc_l978.py`, leg a67n, `b'ok'` both rounds).

The test file compiles clean (`python3 -m py_compile` OK). The Cython
changes were NOT compiled or run in-sandbox (no Cython toolchain
here — see "Honest limits"); CI must build and run
`tests/unit/_cython/cygrpc_test.py`.

## Relationship to earlier reports

- **L969 A67a/A67b — SAME latent UAF, now crash-verified (fold, do not
  file separately).** L969 found the same `close()`-not-nulling defect
  but its trigger did NOT crash on the wheel (latent only). L978-C1 is
  the crashing form of the same root cause via the stale
  registered-handle `_AioCall` path. This finding CLOSES residual
  R-L969-2 (crash-verified: a67d/e/g/h/m crash, a67n wrong-channel
  routing, a67f silent use-after-destroy). One fix covers both.
- **L947-C7 — DIFFERENT site, NO fold.** L947-C7 is the drained
  `SegregatedCall` completion-queue UAF in the synchronous
  `channel.pyx.pxi` (`SegregatedCall`), not `AioChannel`. Different
  class, different pointer, different fix. Not covered by this diff.
- **L978-C2 / L978-C3 / L978-C4 (same lane) — NOT covered by this
  diff.** C2 (`_request_call` on an unstarted AioServer), C3
  (`CompletionQueue.clear()` `.type` AttributeError) and C4
  (`Call().set_credentials()` on a NULL call) are separate findings
  with separate fix sites; they need their own packs/diffs.
- **c80a (same lane) — same-sink trigger of L947-C3/L928-C4**
  (`Call.peer()` on a NULL call), NOT a new row and NOT covered here.

## Dup screen

**RUN FRESH by this worker, 2026-12-06 ~00:31–00:36 PKT, GitHub API
`search/issues` + direct issue reads, repo `grpc/grpc`. CLEAN — no
duplicate. Re-run immediately before filing.**

Search queries (all `repo:grpc/grpc`, `per_page=10`):

| Query | Total | Hits |
|---|---|---|
| `AioChannel close use-after-free` (title/body) | 0 | — |
| `get_registered_call_handle` | 2 | #43919, #41796 |
| `AioChannel close crash` | 3 | #43921, #43769, #42247 |
| `aio channel use-after-free` | 5 | #43589, #43669, #43693, #42247, #43278 |
| `grpc_channel_destroy python aio` | 7 | #43921, #44027, #42125, #42247, #32172, #25586, #21749 |

Closest hits, each read firsthand (title + body) and ruled
related-not-dup:

- **#42125** (open) — `channel.close()` leaks C-core TCP subchannel
  connections when a reader task is cancelled concurrently (bidi
  streaming). A leak on close, not a use-after-free crash; no
  stale-handle path, no segfault. Related, not dup.
- **#21943** (open) — "Improve the thread-safety of existing channel
  close" (2019 request: `Call` objects deallocated on a background
  thread while `WeakSet` is copied). Thread-safety request, no UAF
  crash, no fix proposed for the dangling pointer. Related, not dup.
- **#43921** (open) — "[Python][AIO] Code clean-up in
  `channel.pyx.pxi`" (free-threaded 3.14t audit). Notes an intercepted
  call can outlive the `Channel` object because `__del__` is the wrong
  place for core cleanup — a related lifetime concern, but an audit
  task with no crash report, no stale-handle repro, and no fix for
  `close()` not nulling the pointer. Related, not dup.
- **#43769** (open) — "[Python][AIO] Code clean-up in `call.pyx.pxi`"
  (free-threaded audit: `__del__` thread, dual status writers).
  Nothing about close/UAF. Related file only, not dup.
- **#44027** (open) — "Fix GIL deadlock: Release GIL during
  `grpc_channel_destroy` in `AioChannel.close`". Same function, different
  defect (deadlock while holding the GIL, cf. #42247 for the sync
  channel). Its fix releases the GIL around the destroy; it does not
  null the pointer, guard `get_registered_call_handle`, or guard
  `_AioCall` creation. **Overlapping touch point, not a dup — but if
  #44027 merges first, this diff must be rebased onto it (the `close()`
  body will change shape).**
- **#43919** (open) — "Cancel outstanding connectivity watch on
  channel close (#43866)". Connectivity-watch drain ordering on close.
  Different defect, not dup.
- **#41796** (closed) — "Added registered methods support in AsyncIO
  stack". The PR that introduced `get_registered_call_handle`; not a
  bug report. Not dup.
- #42247 (closed, GIL deadlock in sync `Channel` close), #43589,
  #43669, #43693, #43278, #32172, #25586, #21749 — titles/bodies
  unrelated to a close UAF (CQ redesign, deadlock/thread-pool leaks,
  ref-counting policy, free-threaded support, proxy CA certs, insecure
  build removal, TLS deadlock). Not dups.

Our own open PRs were also considered: none of the 20+ already-open
Subhan1794 PRs touches `aio/channel.pyx.pxi` close or
`aio/call.pyx.pxi` `_create_grpc_call`.

## Master-build re-test status

**OWED — wheel-only proof so far (R-L686-2 caveat, parent-owned).**
All crashes above are live on the released grpcio 1.86.0 wheel, not
on a master build. Re-verification against a master build (ideally
ASan, per new residual R-L978-1) is owed before filing, same as the
L715/L777/L928/L947/L959/L965/L969 families. The wheel is the built
C-core evidence for the defect; the source analysis (the dangling
pointer at `channel.pyx.pxi:107-109`, confirmed byte-identical at hunt
HEAD and fork master) explains it, but the fix's live behavior on
master is unverified until that re-test runs. **Do not file until the
master-build re-test passes and a fresh dup screen runs.**

## Honest limits (read before merging)

- **The fix is source-level and NOT build-verified in-sandbox**: no
  Cython toolchain exists in this environment (`import Cython` fails),
  so the `.pyx.pxi` changes were verified by source analysis, diff
  mechanics and a `py_compile` of the test file only — not by
  compiling the Cython extension or running the patched code. CI must
  compile the extension and run
  `tests/unit/_cython/cygrpc_test.py::TypeSmokeTest::test_aio_channel_stale_registered_handle_after_close`.
  The test is written to the PoC's exact construction pattern, but it
  has never executed anywhere yet.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel segfaults on five faces (a67d/e/g/h/m, x2 each) and
  silently mis-routes a call to the wrong channel (a67n, `b'ok'`
  both rounds), with pins and per-leg logs on disk. The wheel is the
  built evidence; only the master-build re-test is owed.
- **The `loop.close()` in the regression test is unexecuted**: the
  test never ran (see above). If CI finds the loop cannot close while
  the poller holds it, dropping the `loop.close()` (the PoC never
  closes its loops) is the fallback — it does not affect the
  assertions.
- **Public-path reachability is cygrpc-level**: the direct `_AioCall`
  construction bypasses the public aio `Channel`, whose `call()`
  already guards. The stale-handle-after-close shape needs a handle
  held across close; that is ordinary for code that builds
  multicallables before closing, but the public `Channel.close()`
  path itself cancels in-flight calls first.
- **Open #44027 overlaps the same function**: if it merges first,
  rebase this diff onto its `close()`.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must compile and run the test (see "Honest limits").
- Do NOT claim the master-build re-test passed — it is OWED
  (R-L686-2 / R-L978-1).
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing, and re-check open #44027's merge status then.
- Do NOT conflate with L947-C7 (SegregatedCall, sync channel) or with
  L978-C2/C3/C4 — separate sites, separate packs.
- Do NOT row c80a as a new finding — it is a same-sink trigger of
  L947-C3/L928-C4.

## Live verification (this pack, 2026-12-06 ~00:29–00:45 PKT)

- Lane note read in full (`lanes/L978/L978-rce-python-cext-6-NOTE.md`);
  note SHA verified firsthand:
  `cbcbf7d66f6454c839487c54c91fd6cf51def6eaba3a4c35eb206421b5c1378f`
  (`head -n 464 … | sha256sum`).
- Source pinned firsthand at HEAD `507a9537`: `close()` at
  `aio/channel.pyx.pxi:107-109`, `get_registered_call_handle` the only
  unguarded post-close accessor (`check_connectivity_state` /
  `watch_connectivity_state` / `call()` all guarded),
  `_AioCall.__cinit__` → `_create_grpc_call` passing
  `self._channel.channel` to `grpc_channel_create_registered_call` /
  `grpc_channel_create_call` with no closed check
  (`aio/call.pyx.pxi`), core
  `Channel::FromC(channel)->CreateCall(..., rc->path.Ref(), ...)`
  (`src/core/lib/surface/channel.cc:131`), `Channel :
  public CppImplOf<Channel, grpc_channel>` (so `FromC` is a
  reinterpret cast and `CreateCall` is a virtual dispatch — NULL
  channel still crashes, which is why the `_create_grpc_call` guard
  is load-bearing, not optional), `UsageError` defined in
  `aio/common.pyx.pxi:90` and exported as `cygrpc.UsageError`
  (`aio/__init__.py:25`).
- Evidence spot-checked firsthand: `poc_l978.py` legs a67c–a67n
  (direct `_AioCall` construction, handle minted pre-close), a67n
  flipped-direction proof shape, pin offsets `0x4fdd8e`/`0x4fdd91`/
  `0x4fdd42`/`0x4fd920`.
- Fix built from a real edit in worktree `grpc/pr-work/l978-c1`
  (detached HEAD `47536d69`, fork master; sparse checkout extended
  with the two Python dirs, mimicking the l969-c1 worktree).
  Pre-fix SHAs in the worktree match hunt HEAD exactly; post-fix
  SHAs: `channel.pyx.pxi`
  `66c50dc6c9d85a3ff60bf6341225c45e2971be977fb3d56ce213b86fd67da3d8`,
  `call.pyx.pxi`
  `42814427a28bfc7df0a7544cdb6bb9a69d3f2a9eac5d02cb736e02ed24aaa6b1`,
  `cygrpc_test.py`
  `082ba55180b7a4325a73c506cd31b0365e810ae97b0f1ee39286fa8082badba6`.
- Diff verified firsthand: `git apply --check` CLEAN against a
  pristine `47536d69` worktree (`/tmp/l978c1-verify`, since removed);
  applied result byte-identical to the worktree fix (all three SHAs
  match); `git apply --check --reverse` CLEAN and reverse-apply
  restores the pre-fix SHAs exactly.
- Fresh dup screen run firsthand (this worker, GitHub API, see "Dup
  screen"); CLEAN.
- Main checkout HEAD untouched (`bf2b94b0`); no files deleted, no
  PR/issue filed, no branch pushed, no credentials used, no schedules
  created, no builds attempted. No `MEMORY.md` edit.
