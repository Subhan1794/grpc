# PR PACK — L965-C1: `CallHandle()` with an attacker int as the channel pointer → SIGSEGV in `Channel::RegisterCall` (HIGH)

**Status: LIVE-VERIFIED HIGH, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the dup screen recorded below was run by the coordinator
2026-12-05 ~23:0x PKT and is CLEAN, but the parent must re-run it fresh at
filing time. MASTER-BUILD RE-TEST IS OWED — all proof so far is wheel-only
(see "Master-build re-test status"); do NOT claim master proof. The
coordinator/parent files; this worker only drafts (no push, no filing).**

- Candidate: L965-C1 (lane L965, note
  `lanes/L965/L965-rce-python-cext-4-NOTE.md` §1 C1; note SHA-256
  `be005e1ec5ec9cf15d46b61194f70435511e846d22e69e57f0032a77b25331cb`,
  verified firsthand by this worker: `head -423 <note> | sha256sum`
  matches).
- Live PoC: released grpcio 1.86.0 wheel in
  `~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`),
  loopback/UDS only. Harness: `lanes/L965/poc_l965.py` (legs H31–H33,
  H43) + `poc_l965b.py` (hang-face legs H36/H48 with faulthandler pins)
  + `poc_l965c.py` (timing probes X1–X6), runners `run_l965.py` /
  `run_l965b.py` (fresh subprocess per leg, 2 rounds, 25 s timeout).
  Evidence: `lanes/L965/logs/` (per-leg `<id>_r<n>.log`), pins
  `lanes/L965/pins/H31.txt`, `H43.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master:
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. All three touched files are
  byte-identical between hunt HEAD and fork master (verified firsthand by
  this worker):
  - `src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi` —
    SHA-256 `a63a09829460fae87b1512f322a4e4281f6961307f8e6d78051a2a8fa5a8d744`
    at both commits.
  - `src/python/grpcio/grpc/_cython/_cygrpc/aio/channel.pyx.pxi` —
    SHA-256 `95320dd9871be071593514c7118dfb9cf6f82bf01a3391cadc640c2eb3c7dc01`
    at both commits.
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` —
    SHA-256 `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`
    at both commits.
- Fix diff: `diffs/l965-c1.diff` (SHA-256
  `c5f83895325fe1af2c3d5cde679eeb49e8e25bf80e61017ad7d6a3ce27513223`,
  133 lines, 3 files, +82/−5), generated from a real file edit in
  worktree `pr-work/l965-c1` (detached HEAD `47536d69f6`, fork master);
  `git apply --check` CLEAN and reverse-apply CLEAN on a pristine
  fork-master worktree (verified firsthand by this worker; see
  "Verification footer").
- PATH CORRECTION (lane note §1 C1 says `call.pyx.pxi`): the class is in
  `channel.pyx.pxi` — `CallHandle.__cinit__` at :110–121, `Channel`
  at :531, `Channel.get_registered_call_handle` at :631–646. The aio
  caller is `AioChannel.get_registered_call_handle` in
  `aio/channel.pyx.pxi` at :116–131. This pack uses the real paths
  everywhere.

## Proposed PR title

`[Python] Reject non-channel values in CallHandle() instead of segfaulting in RegisterCall`

## Proposed PR body (paste-ready, professional)

### Issue

`cygrpc.CallHandle()` accepts any Python object as its channel argument
and passes `PyLong_AsVoidPtr(channel)` straight to
`grpc_channel_register_call()` with no validation. Any integer — `0`,
`1`, `0xDEADBEEF`, or an address into mapped memory — is treated as a
`grpc_channel*`, and core's `Channel::RegisterCall` takes `MutexLock
lock(mu_)` and reads the channel struct through it, segfaulting the
process (or hanging forever on garbage mutex bytes, holding the GIL).

The same crash is reachable through the public method path:
`Channel.get_registered_call_handle()` after `close()` passes the
NULLed `c_channel` to `CallHandle` unchecked and segfaults at the
identical instruction.

### Reproduction (live, released grpcio 1.86.0 wheel)

```python
from grpc._cython import cygrpc

# Leg 1: wild pointer
cygrpc.CallHandle(0xDEADBEEF, b"/test/Method")  # SIGSEGV

# Leg 2: NULL
cygrpc.CallHandle(0, b"/test/Method")  # SIGSEGV

# Leg 3: small int
cygrpc.CallHandle(1, b"/test/Method")  # SIGSEGV

# Leg 4: registered handle after close — same sink
channel = cygrpc.Channel(b"[::]:0", None, None)
channel.close(cygrpc.StatusCode.cancelled, "done")
channel.get_registered_call_handle(b"/test/Method")  # SIGSEGV
```

Legs 1–4 crash with SIGSEGV (return code -11) in two fresh
subprocesses each. Legs 1 and 4 pin to the same fault: `rip_off
0x8ffcb0` in `cygrpc...so`, instruction `48 8b 07 a8 19 75 19 48 89 c2
48 83 ca 08 f0 48` (mutex-word read through the bogus channel),
`si_addr=0xdeadbf27` (0xDEADBEEF+0x38) for leg 1 and `si_addr=0x38`
(NULL+0x38) for leg 4.

A mapped-memory integer as the channel pointer hangs instead of
crashing: `RegisterCall` blocks on the mutex bytes at a fixed offset
of whatever struct the int points at, with the GIL held (observed
twice, 25 s timeout, faulthandler-pinned, `absl [mutex.cc] RAW: Lock
blocking`). The legitimate registration path never hangs.

### Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi`,
`CallHandle.__cinit__` (:110–121 at HEAD `507a9537`):

```python
def __cinit__(self, object channel, object method):
  self.method = method
  cpython.Py_INCREF(method)
  self.c_call_handle = grpc_channel_register_call(
    <grpc_channel*>cpython.PyLong_AsVoidPtr(channel),
    <const char *>method,
    NULL,
    NULL)
```

No validation of any kind: `PyLong_AsVoidPtr` happily converts any
int to a pointer, and `grpc_channel_register_call` dereferences it.
`Channel.get_registered_call_handle()` (:631–646) is the only
in-repo sync caller and passes `PyLong_FromVoidPtr(self._state.
c_channel)` — after `close()`, `_close()` has set `state.c_channel =
NULL`, so the same unchecked dereference fires with a NULL pointer.

### Fix

Stop passing raw ints across the boundary. `CallHandle.__cinit__`
now accepts only a live `Channel` (or `AioChannel`) object and reads
the C pointer back out of it; anything else raises `TypeError`, and
a NULL pointer raises `ValueError`. Both `get_registered_call_handle`
implementations pass their channel object and refuse a closed
channel first:

```python
def __cinit__(self, object channel, object method):
  cdef grpc_channel *c_channel
  if isinstance(channel, Channel):
    c_channel = (<Channel>channel)._state.c_channel
  elif isinstance(channel, AioChannel):
    c_channel = (<AioChannel>channel).channel
  else:
    raise TypeError("channel must be a Channel or AioChannel")
  if c_channel == NULL:
    raise ValueError("cannot register call: the channel is closed")
  ...
  self.c_call_handle = grpc_channel_register_call(
    c_channel, <const char *>method, NULL, NULL)
```

The aio `get_registered_call_handle` additionally refuses a closed
channel with `UsageError('Channel is closed.')`, matching the guard
its `call()` method already uses — needed because aio `close()`
destroys the channel without NULLing `self.channel`, so the NULL
check alone would not catch the aio after-close path (a latent
use-after-free that previously surfaced only as a silent rc=0).

### Tests

Four regression tests in
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, after `test_next_call_event_after_close`):

- `test_call_handle_with_hostile_int` — `CallHandle(0xDEADBEEF / 0 /
  1, ...)` must raise `TypeError`.
- `test_call_handle_with_registered_handle_int` — a live registered
  handle int as the channel pointer (the hang face) must raise
  `TypeError` immediately instead of hanging.
- `test_get_registered_call_handle_after_close` — `close()` then
  `get_registered_call_handle()` must raise `ValueError("the channel
  is closed")`.
- `test_get_registered_call_handle_roundtrip` — the legitimate path
  still registers and reuses the same handle.

(A regression in the first three tests crashes or hangs the test
runner rather than failing the test, as with the existing test above.)

## Issue

`CallHandle()` with an attacker int as the channel pointer → SIGSEGV
in `Channel::RegisterCall` (rc=-11, ×2 fresh subprocesses each for
H31 `0xDEADBEEF`, H32 `0`, H33 `1`); `Channel.
get_registered_call_handle()` after `close()` → same site (H43,
rc=-11 ×2). Pins: H31 si_addr=0xdeadbf27 (0xDEADBEEF+0x38), rip_off
`0x8ffcb0`, insn `48 8b 07 a8 19 75 19 48 89 c2 48 83 ca 08 f0 48`
(mutex-word read), cygrpc ret `+0x4fce24`; H43 same rip_off, same
insn, si_addr=0x38 (NULL+0x38).

Hang face (same defect, mapped-memory int): H36/H48 — `CallHandle`
with a live registered-call handle int passed as the channel pointer
→ TIMEOUT ×2 each (25 s). Faulthandler pins (H36B/C/D/E, H48B/C):
main thread stuck at the `CallHandle(...)` line 8+ s, absl
`[mutex.cc] RAW: Lock blocking`, heartbeat thread starved (GIL held
— `__cinit__` has no `nogil`). Mechanism: `RegisterCall` takes
`MutexLock` on `mu_` at a fixed offset in whatever struct the int
points to; the bytes there act as a contended mutex. The coordinator
re-ran H36 and got rc=-11 ×2 instead of a timeout — the hang vs
crash face is address-dependent, so BOTH faces are recorded honestly
here and neither is claimed deterministic. The legitimate method path
does NOT hang: X1–X6 (register via `get_registered_call_handle`
with 0.5–5 s gaps, TCP + UDS) all rc=0 ×2.

## Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi` —
`CallHandle.__cinit__` (:110–121 at hunt HEAD `507a9537`) passes
`<grpc_channel*>cpython.PyLong_AsVoidPtr(channel)` straight to
`grpc_channel_register_call(...)` with no validation. Core's
`Channel::RegisterCall` (`channel.cc:75-88` at HEAD) takes
`MutexLock lock(mu_)` and reads the channel struct — any non-channel
pointer faults there (H31/H32/H33/H43) or blocks on garbage mutex
bytes (H36/H48 hang). `Channel.get_registered_call_handle`
(:631–646) passes `PyLong_FromVoidPtr(self._state.c_channel)`; after
`close()`, `_close()` (:449–512) has set `state.c_channel = NULL` and
destroyed the channel, so H43 is the same unchecked dereference with
a NULL pointer — proven by the byte-identical pin (same rip_off,
same instruction bytes; `pins/H31.txt` vs `pins/H43.txt`).

Why a NULL check alone is NOT the fix: it would cover only H32 (0)
and H43 (NULL after close). H31 (0xDEADBEEF), H33 (1), and the
H36/H48 hang face are non-NULL wild pointers — no NULL check can
reject them, and no pointer-validity check exists at this layer. The
fix therefore removes the raw int from the interface entirely (see
"Fix"), which is what makes one fix cover all four legs plus the
hang face.

## Impact

Deterministic process crash (SIGSEGV) — or an indefinite hang
holding the GIL — from pure Python: any code path that can call
`cygrpc.CallHandle()` with an attacker-influenced int, or call
`Channel.get_registered_call_handle()` on a closed channel, kills
(or wedges) the whole process. `cygrpc` is the private Cython API
underpinning `grpc.Channel` / the aio channel; a wild-pointer
dereference that crashes instead of raising is a robustness /
denial-of-service defect in the Python extension. No
memory-safety exploit beyond the crash/hang is claimed: the fault
is a mutex-word read through an uncontrolled pointer
(`mov rax,[rdi]`-class load at +0x38), not a controlled-pointer
write. The hang face is the worse availability outcome: unlike the
crash, the process stays alive but wedged, holding the GIL, so no
Python thread in the process can make progress.

## Reproduction (exact commands + observed rc/pins)

Live runtime: released grpcio 1.86.0 wheel,
`~/workspace/bounty-grpc/poc-venv/bin/python`, `grpc.__version__ ==
1.86.0`. Harness `lanes/L965/poc_l965.py` + `run_l965.py` (fresh
subprocess per leg, 2 rounds, 25 s timeout) and `poc_l965b.py` /
`run_l965b.py` for the hang-face pins; `poc_l965c.py` for the X1–X6
timing probes.

```python
# Leg H31 (lanes/L965/poc_l965.py :: h31) — wild pointer
from grpc._cython import cygrpc
cygrpc.CallHandle(0xDEADBEEF, b"/t/M")
```

```python
# Leg H32 (poc_l965.py :: h32) — NULL
from grpc._cython import cygrpc
cygrpc.CallHandle(0, b"/t/M")
```

```python
# Leg H33 (poc_l965.py :: h33) — small int
from grpc._cython import cygrpc
cygrpc.CallHandle(1, b"/t/M")
```

```python
# Leg H43 (poc_l965.py :: h43) — registered handle after close
from grpc._cython import cygrpc
channel = cygrpc.Channel(b"[::]:0", None, None)
channel.close(cygrpc.StatusCode.cancelled, "done")
channel.get_registered_call_handle(b"/t/M")
```

```python
# Legs H36/H48 (poc_l965b.py) — hang face: registered-call handle
# int passed as the channel pointer
from grpc._cython import cygrpc
channel = cygrpc.Channel(b"[::]:0", None, None)
handle = channel.get_registered_call_handle(b"/t/M")
cygrpc.CallHandle(handle, b"/t/M")  # hangs (TIMEOUT x2 in the lane)
```

| Leg | Trigger | r1 | r2 | Pin (ptrace, `lanes/L777/trace_pin`) |
|-----|---------|----|----|--------------------------------------|
| H31 | `CallHandle(0xDEADBEEF, b"/t/M")` | -11 (SIGSEGV) | -11 (SIGSEGV) | si_addr=0xdeadbf27, rip_off `0x8ffcb0`, insn `48 8b 07 a8 19 75 19 48 89 c2 48 83 ca 08 f0 48`, cygrpc ret `+0x4fce24` (`pins/H31.txt`) |
| H32 | `CallHandle(0, b"/t/M")` | -11 (SIGSEGV) | -11 (SIGSEGV) | same site as H31 (lane note §1 C1) |
| H33 | `CallHandle(1, b"/t/M")` | -11 (SIGSEGV) | -11 (SIGSEGV) | same site as H31 (lane note §1 C1) |
| H43 | `get_registered_call_handle()` after `close()` | -11 (SIGSEGV) | -11 (SIGSEGV) | si_addr=0x38, rip_off `0x8ffcb0`, same insn — byte-identical sink to H31 (`pins/H43.txt`) |
| H36/H48 | `CallHandle(<live registered-handle int>, ...)` | TIMEOUT (25 s) | TIMEOUT (25 s) | faulthandler: main thread stuck at `CallHandle(...)` 8+ s, absl `RAW: Lock blocking`, GIL held; coordinator re-run of H36 gave rc=-11 ×2 — face is address-dependent, both recorded |
| X1–X6 | legitimate `get_registered_call_handle` (0.5–5 s gaps, TCP + UDS) | 0 | 0 | no hang — legitimate path is hang-free |

Logs: `lanes/L965/logs/h31_r1.log`, `h31_r2.log`, `h32_r1/r2.log`,
`h33_r1/r2.log`, `h43_r1/r2.log`, `h36*_r*.log`, `h48*_r*.log`
(each crash leg ends at the call — the process died on it; each
hang leg ends at the 25 s timeout).

Controls (same lane, no crash): H34 `CallHandle(None, ...)` → clean
`TypeError` rc=0 ×2; H52 `CallHandle(1.5, ...)` → clean `TypeError`
rc=0 ×2; H47 double `get_registered_call_handle` → same handle,
rc=0 ×2. (Both controls keep their clean-`TypeError` behaviour under
this fix: `None` and `1.5` are neither a `Channel` nor an
`AioChannel`, so `__cinit__` still raises `TypeError`.)

## Fix (exact files + lines)

Worktree `pr-work/l965-c1`, detached HEAD fork master `47536d69f6`.
Diff `diffs/l965-c1.diff` (+82/−5, 3 files), generated from a real
file edit (never hand-written).

1. `src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi`,
   `CallHandle.__cinit__` (:110–121, +15/−1 lines):

```diff
   def __cinit__(self, object channel, object method):
+    cdef grpc_channel *c_channel
+    # The channel must be a live Channel (or AioChannel) object: a raw
+    # integer is never a valid channel pointer, and passing one straight
+    # to grpc_channel_register_call() segfaults (or hangs, if the bytes
+    # it points at look like a contended mutex) inside
+    # Channel::RegisterCall. Accept only the channel object and read the
+    # pointer back out of it, so hostile ints cannot reach core.
+    if isinstance(channel, Channel):
+      c_channel = (<Channel>channel)._state.c_channel
+    elif isinstance(channel, AioChannel):
+      c_channel = (<AioChannel>channel).channel
+    else:
+      raise TypeError("channel must be a Channel or AioChannel")
+    if c_channel == NULL:
+      raise ValueError("cannot register call: the channel is closed")
     self.method = method
     cpython.Py_INCREF(method)
     # Note that since we always pass None for host, we set the
     # second-to-last parameter of grpc_channel_register_call to a fixed
     # NULL value.
     self.c_call_handle = grpc_channel_register_call(
-      <grpc_channel*>cpython.PyLong_AsVoidPtr(channel),
+      c_channel,
       <const char *>method,
       NULL,
       NULL)
```

   This is the layer that covers H31/H32/H33 and the H36/H48 hang
   face: an int (wild, NULL, small, or mapped-memory) is not a
   `Channel`/`AioChannel`, so `TypeError` is raised before any
   pointer reaches core — no deref, no mutex lock, no hang. The
   NULL check is the second layer: a channel object whose C pointer
   is NULL (closed sync channel, or `grpc_channel_create` returning
   NULL) raises `ValueError`. The `isinstance` forward references
   are to extension types in the same `cygrpc.pyx` compilation unit
   (`Channel` is defined later in this same file at :531 — the
   existing `cdef _close(Channel channel, ...)` at :449 already
   forward-references it the same way; `AioChannel` is included
   from `aio/channel.pyx.pxi` into the same unit). No `.pxd` change
   is needed: `channel.pxd.pxi` declares only `CallHandle`'s cdef
   attributes (`c_call_handle`, `method`), not its `__cinit__`
   signature.

2. `src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi`,
   `Channel.get_registered_call_handle()` (:631–646, +3/−2 lines):

```diff
+    if self._state.c_channel == NULL:
+      raise ValueError("cannot register call: the channel is closed")
     if method not in self._registered_call_handles:
-      self._registered_call_handles[method] = CallHandle(
-        cpython.PyLong_FromVoidPtr(self._state.c_channel), method)
+      self._registered_call_handles[method] = CallHandle(self, method)
     return self._registered_call_handles[method].call_handle
```

   The explicit NULL guard is the H43 fix (it reports the closed
   state with the `ValueError` idiom the sibling methods
   `check_connectivity_state` / `next_call_event` already use); the
   `__cinit__` NULL check is the backstop for any other path. The
   caller now passes the channel object instead of the raw int, so
   the hostile-int constructor is unreachable from in-repo code.
   The guard checks the pointer rather than `state.open`, matching
   the `next_call_event` precedent in the same file (close sets
   `open=False` first and NULLs the pointer only after draining).

3. `src/python/grpcio/grpc/_cython/_cygrpc/aio/channel.pyx.pxi`,
   `AioChannel.get_registered_call_handle()` (:116–131, +3/−2 lines):

```diff
+        if self.closed():
+            raise UsageError('Channel is closed.')
         if method not in self._registered_call_handles:
-            self._registered_call_handles[method] = CallHandle(
-                cpython.PyLong_FromVoidPtr(self.channel), method)
+            self._registered_call_handles[method] = CallHandle(self, method)
         return self._registered_call_handles[method].call_handle
```

   This change is REQUIRED by the constructor change, not scope
   creep: `AioChannel` is the only other in-repo `CallHandle`
   caller (verified by repo-wide grep at fork master — only the two
   callers exist), and passing it an int would now raise
   `TypeError`, breaking the legitimate aio registration path. The
   `closed()` guard uses the exact idiom `AioChannel.call()` already
   uses, and it matters: aio `close()` destroys the channel WITHOUT
   NULLing `self.channel`, so the `__cinit__` NULL check alone would
   not catch aio-after-close — without this guard it stays a latent
   use-after-free (the lane's L959 A14 probe of aio
   `get_registered_call_handle` after close returned rc=0, i.e.
   the freed memory happened to still be mapped; with the guard it
   is refused deterministically).

What this diff does NOT fix (explicitly out of scope): L965-C2 —
the hostile `registered_call_handle` int in `integrated_call` /
`segregated_call` / `AioChannel.call`, which passes
`PyLong_AsVoidPtr(registered_call_handle)` to
`grpc_channel_create_registered_call` (that `PyLong_AsVoidPtr` call
at `channel.pyx.pxi:293` is intentionally left untouched). C2 is a
different sink (`RegisteredCall` method/host reads at +0x40, rip_off
`0x4fdcc4`) with its own fix shape (look the handle up in
`_registered_call_handles` instead of trusting the int).

## Tests

- New regression tests (in the diff, listed above):
  `test_call_handle_with_hostile_int` (H31/H32/H33),
  `test_call_handle_with_registered_handle_int` (H36/H48 hang face),
  `test_get_registered_call_handle_after_close` (H43),
  `test_get_registered_call_handle_roundtrip` (legitimate path, mirrors
  the H47 control) — all four in
  `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
  `TypeSmokeTest`, after `test_next_call_event_after_close`.
- The hang-face test needs no `mmap`/`ctypes`: it reuses the lane's
  own trigger shape — a live registered-call handle int from
  `get_registered_call_handle` passed back into `CallHandle` — which
  pre-fix hangs (same branch as H36/H48) and post-fix raises
  `TypeError` immediately. It exercises the identical pre-validation
  branch as the crash legs, so no separate mapped-memory variant is
  needed.
- Existing tests in the same class that exercise the neighbouring
  paths and must keep passing: `testChannelUpDown`,
  `test_next_call_event_after_close`,
  `test_metadata_plugin_call_credentials_up_down`,
  `testServerStartNoExplicitShutdown`, `testServerStartShutdown`.
- Checks actually run by this worker (no C-extension build):
  - `python3 -m py_compile` on the touched Python test file: OK
    (both in the worktree and after applying the diff to a pristine
    fork-master checkout).
  - The `.pyx.pxi` changes could NOT be Cython-parsed here — no Cython
    is installed in the sandbox (`poc-venv` and system Python both
    lack it; no `cython` binary). The changes use the file's own
    existing idioms (`self._state.c_channel == NULL`, the
    `ValueError`/`UsageError` closed-channel messages, the
    `isinstance` + cast pattern); a Cython compile must happen in CI
    / at filing-time verification.
  - The new tests were NOT executed (they need a built `cygrpc`
    extension; no build was run, per the task). They are asserted to
    match the lane's live H31/H32/H33/H43/H36 legs by construction.
- No other test files touched. No existing test is modified. No aio
  regression test is included — the aio `closed()` guard has no
  covering test in this diff (residual for the parent; the shared
  `__cinit__` path is covered by the sync tests).

## Relationship to earlier reports (why this is a new trigger)

**New site, no overlap with L928/L947/L959 rows** (lane note §1 C1:
"Overlap: NONE with L928/L947/L959 rows — new intake, new site";
L928 D02/D06 said register alone is safe — that was the legitimate
path; the hostile-int path was never probed).

- The defect class (a cygrpc method dereferencing an unchecked C
  pointer from Python) is shared with the L928/L947/L959 families,
  but the sink is new: `CallHandle.__cinit__` /
  `grpc_channel_register_call` / `Channel::RegisterCall`, rip_off
  `0x8ffcb0` — no earlier row pins this address, and no earlier fix
  touches `CallHandle` or `get_registered_call_handle`.
- L965-C2 (same lane) is the sibling finding with the same
  `PyLong_AsVoidPtr`-trust pattern but a different sink
  (`grpc_channel_create_registered_call`, rip_off `0x4fdcc4`) — this
  diff does NOT fix C2 (see "Fix"), so there is no fold question
  between C1 and C2; they are separate PRs with separate fix sites.
- L959 A14 probed aio `get_registered_call_handle` after close and
  recorded rc=0 (no crash) — this diff changes that path anyway as a
  required companion to the constructor change, and turns the latent
  aio UAF into a deterministic `UsageError`. That is a hardening of a
  previously silent path, not a re-report of A14.
- No earlier PR of ours covers `CallHandle` (see "Dup screen").

## Dup screen

Fresh screen run BY THE COORDINATOR, 2026-12-05 ~23:0x PKT, 10 MCP
`search_issues` queries (this worker did not re-run it; the totals
below are as reported by the coordinator and recorded here verbatim).
Result: **CLEAN — no matching issue or fix PR found.**

- 10 MCP queries, totals **181 / 10 / 17 / 220 / 13 / 0 / 9 / 0 / 0 /
  2**. Closest hits, both non-matching:
  - #35944 — C++ `gpr_realloc` crash, not this defect.
  - #40142 — C++ `PollOnce` race, not this defect.
- PR-scoped queries: **0 / 0 / 2** — no matching fix PR.
- No open PR of ours covers `CallHandle` or
  `get_registered_call_handle`, so there is no in-flight PR this
  filing would duplicate.
- Per the PR-direct rule, a FRESH GitHub API dup screen must still be
  run immediately before filing.

## Master-build re-test status

**OWED — NOT DONE. All proof so far is wheel-only.**

- Every crash/hang leg (H31/H32/H33/H43/H36/H48) was reproduced live
  on the released grpcio 1.86.0 wheel only (`poc-venv`,
  `grpc.__version__ == 1.86.0`). No master build exists for this
  finding, and no leg has been re-run against a master-built `cygrpc`.
- Wheel caveat R-L686-2 (parent-owned) applies: the wheel may differ
  from master at the fix site. Mitigating facts, all verified
  firsthand by this worker: the fix-site files
  (`channel.pyx.pxi`, `aio/channel.pyx.pxi`) are byte-identical
  between hunt HEAD `507a9537` and fork master `47536d69`
  (SHA-256s in the header), and `CallHandle.__cinit__` at fork master
  still contains the unguarded
  `grpc_channel_register_call(<grpc_channel*>PyLong_AsVoidPtr(channel),
  ...)` call, and both `get_registered_call_handle` methods still
  pass the raw int — the vulnerable code is present at master, not
  wheel-only. That is source-level confirmation only, NOT a live
  master crash.
- Do NOT claim master proof at filing time until a master-build
  re-test (H31 + H32 + H33 + H43 legs, plus the H36 hang-face shape,
  against a locally built server) passes. The new regression tests in
  this diff are the natural vehicle for that re-test once a master
  build exists.

## Verification footer (this worker, firsthand)

- Worktree: `~/workspace/bounty-grpc/pr-work/l965-c1`, detached HEAD
  fork master `47536d69f640e3cab2fd79eb67800537db9cb51c` (clean before
  edit; sparse-checkout with
  `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit/_cython`, following the
  l947-c1 convention).
- Byte-identity hunt HEAD ↔ fork master (all three touched files):
  YES (SHAs in the header).
- Diff: `~/workspace/bounty-grpc/diffs/l965-c1.diff` — SHA-256
  `c5f83895325fe1af2c3d5cde679eeb49e8e25bf80e61017ad7d6a3ce27513223`,
  133 lines, 3 files, +82/−5. Generated by `git diff` from the real
  file edit in the worktree; the saved file was re-diffed and
  confirmed byte-identical to the worktree diff (same SHA-256).
- `git apply --check`: CLEAN on a pristine fork-master worktree
  (`pr-work/l965-c1-check-pristine`, detached HEAD `47536d69f6`).
  Applied there: OK (3 files, +82/−5); `py_compile` on the test file
  after apply: OK; guard line present at `channel.pyx.pxi:125`
  (`raise TypeError("channel must be a Channel or AioChannel")`).
- Reverse-apply: `git apply --check -R`: CLEAN; `git apply -R`: OK;
  pristine worktree returned to clean (empty status). The
  check-pristine worktree was then removed with `git worktree remove
  --force`.
- `python3 -m py_compile
  src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`: OK (in
  the worktree and after apply). Cython parse of the `.pyx.pxi`
  changes: NOT POSSIBLE here (no Cython installed); see "Tests".
- Repo-wide caller check at fork master: only two in-repo
  `CallHandle(` callers exist (sync + aio `get_registered_call_handle`)
  — both updated in this diff; no other constructor call with an int
  remains. The remaining `PyLong_AsVoidPtr` in `channel.pyx.pxi:293`
  is the L965-C2 sink (registered-call handle int), intentionally
  untouched.
- Note SHA re-verified: `head -423
  lanes/L965/L965-rce-python-cext-4-NOTE.md | sha256sum` =
  `be005e1ec5ec9cf15d46b61194f70435511e846d22e69e57f0032a77b25331cb`
  (matches the note's own footer).
- No PR/issue opened, filed, or commented on; no `git push` of any
  kind; no crons created; no files deleted; no VIRUSBABAA use. No live
  probe/model run was made by this worker (no gate needed — no live
  legs run; all evidence is the lane's, re-verified from disk). The
  hunt checkout at `~/workspace/bounty-grpc/grpc` was not touched
  (still at diverged line `bf2b94b0`).
- Residuals for the parent: (1) master-build re-test owed (H31/H32/
  H33/H43 + H36 hang-face shape against a master-built cygrpc);
  (2) fresh GitHub API dup screen immediately before filing;
  (3) Cython compile of the `.pyx.pxi` changes must happen in CI /
  at filing-time verification, since it could not be done in this
  sandbox; (4) no aio regression test for the `closed()` guard is
  included in this diff.
