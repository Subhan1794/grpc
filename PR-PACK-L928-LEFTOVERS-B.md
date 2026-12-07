# PR PACK — L928 leftovers B: two raw-int pointer validations at cygrpc entry points (L928-C2, L928-C10)

**Status: LIVE-VERIFIED HIGH, PR-READY. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING — a
fresh dup screen WAS run for this pack (see "Dup screen"), but it must
be re-run immediately before filing in case something lands upstream
in the meantime. The coordinator/parent files; this worker only
drafts. No PR/issue filed, no branch pushed yet, nothing deleted, no
crons created.**

- Candidates: L928-C2, L928-C10. Lane L928, note
  `lanes/L928/L928-rce-python-cext-1-NOTE.md`, SHA-256
  `355e63fbdd323ba4788805bdf87f1cdad6e2916142397ee9383ba8cf36c70eb6`
  (verified firsthand by the filing driver from the note footer).
  GRPC.xlsx rows: L928-C2, L928-C10 (both High).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only, each leg
  run twice in fresh subprocesses. Evidence: `lanes/L928/poc_l928.py`
  (legs T04/T05 for C2, D01 for C10), `lanes/L928/run_l928.py`,
  `lanes/L928/logs/`, `lanes/L928/pins/` (T01/T06 pins are the same
  sink family).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fork master:
  `47536d69f6`. All three base files are byte-identical between hunt
  HEAD and fork master (verified firsthand via `git show` SHA-256 —
  see "Live verification").
- Fix diff: `diffs/l928-leftovers-b.diff` (SHA-256
  `871136f3b8a122d50f389a4a0c93166211c47e9839a8d76c58a385cc2652af21`,
  121 lines, 3 files, +68/−3), generated from a real edit in
  worktree `grpc/pr-work/l928-leftovers-b` (detached HEAD `47536d69`,
  fork master); `git apply --check` CLEAN against a pristine
  `47536d69` worktree and the applied result is byte-identical to
  the worktree fix (verified firsthand by this worker);
  reverse-apply restores the pre-fix files exactly (verified
  firsthand).

## Proposed PR title

`[Python] Reject raw-int server in RegisteredMethod() and foreign handles in direct _AioCall construction instead of segfaulting`

## Proposed PR body (paste-ready, professional)

### Issue

Two cygrpc entry points still pass a raw Python int straight to core
as a C pointer, while their sibling entry points already validate
the exact same shape:

1. `cygrpc.RegisteredMethod(method, <any int>)` passes the int to
   `grpc_server_register_method()` as a `grpc_server*`. Any int
   segfaults. Its sibling `CallHandle()` already takes the owning
   `Channel` object instead of a raw int (filed as #44157);
   `RegisteredMethod` was the one that did not.
2. Direct `cygrpc._AioCall(channel, ..., registered_call_handle=<any
   int>)` passes the int to `grpc_channel_create_registered_call()`
   as a `RegisteredCall*`. Any int segfaults. `AioChannel.call()`
   already checks the handle against the channel's issued handles
   (filed as #44158) — but direct `_AioCall` construction calls
   `_create_grpc_call` directly and bypasses that check.

### Reproduction (live, loopback, released grpcio 1.86.0)

Direct use of the private Cython API, each leg run twice in fresh
subprocesses (`lanes/L928/poc_l928.py`):

```python
from grpc._cython import cygrpc

cygrpc.RegisteredMethod(b"/m", 0xDEADBEEF)   # SIGSEGV, rc=-11 x2 (T04)
cygrpc.RegisteredMethod(b"/m", 0)            # SIGSEGV, rc=-11 x2 (T05)

import asyncio
loop = asyncio.new_event_loop()
ch = cygrpc.AioChannel(b"127.0.0.1:1", (), None, loop)
cygrpc._AioCall(ch, None, b"/t/M", None, None, 0xDEADBEEF)  # SIGSEGV, rc=-11 x2 (D01)
```

Controls all clean: legit `Server.register_method()` → rc=0 (it is
the only in-repo caller of `RegisteredMethod`, and it is updated by
this fix); legit `_AioCall` with a handle from
`get_registered_call_handle()` → rc=0 (D04).

### Root cause

- `src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi:16-31` at
  HEAD `507a9537`: `RegisteredMethod.__cinit__(bytes method,
  uintptr_t server)` does `grpc_server_register_method(<grpc_server
  *>server, ...)`. `uintptr_t` accepts any int.
- `src/python/grpcio/grpc/_cython/_cygrpc/aio/call.pyx.pxi:99-130`:
  `_create_grpc_call` does `grpc_channel_create_registered_call(...,
  PyLong_AsVoidPtr(registered_call_handle), ...)` with no membership
  check. The check from #44158 lives only in `AioChannel.call()`
  (`aio/channel.pyx.pxi:153`); `_AioCall.__cinit__` calls
  `_create_grpc_call` directly and never passes through `call()`.

### Impact

A process crash (SIGSEGV) from Python code in the process that calls
these importable cygrpc entry points with attacker-influenced ints —
the same defect class as the already-filed #44157 and #44158, which
are the sibling validations for the same two families.
Reachability is cygrpc-level (the public `grpc` API never passes a
raw int here), but the entry points are importable and the crash is
deterministic.

### Why High, not Critical / not Medium

- Not Critical: the trigger needs Python code in the process to pass
  a hostile int to the private Cython API; it is not remotely
  triggerable by a peer.
- Not Medium: two twice-reproduced deterministic SIGSEGVs on the
  released wheel, each a memory-safety defect at a distinct entry
  point.

### Fix

Two validations, all in the Cython layer
(`diffs/l928-leftovers-b.diff`, 3 files, +68/−3):

1. `server.pyx.pxi` — `RegisteredMethod.__cinit__` now takes the
   owning `Server` object instead of a raw int (same shape as
   `CallHandle` in #44157): non-`Server` raises `TypeError("server
   must be a Server")`, a destroyed server (NULL `c_server`) raises
   `ValueError("the server has been destroyed")`. The only in-repo
   caller, `Server.register_method()`, now passes `self`.
2. `aio/call.pyx.pxi` — `_create_grpc_call` now checks a truthy
   `registered_call_handle` against the channel's own
   `_registered_call_handles` dict before it reaches core, raising
   `ValueError('Invalid registered call handle: the handle was not
   issued by this channel')` (same message as #44158's helper). A
   falsy handle (None or 0) takes the normal
   `grpc_channel_create_call()` branch and needs no check. The check
   is inlined here rather than calling #44158's
   `_check_registered_call_handle` helper, so this fix does not
   depend on #44158's helper being merged first.

```diff
-  def __cinit__(self, bytes method, uintptr_t server):
+  def __cinit__(self, bytes method, object server):
+    cdef grpc_server *c_server
+    if not isinstance(server, Server):
+      raise TypeError("server must be a Server")
+    c_server = (<Server>server).c_server
+    if c_server == NULL:
+      raise ValueError("the server has been destroyed")
```

```diff
         if registered_call_handle:
+            for call_handle in self._channel._registered_call_handles.values():
+                if registered_call_handle == call_handle.call_handle:
+                    break
+            else:
+                raise ValueError(
+                    'Invalid registered call handle: the handle was not '
+                    'issued by this channel')
+
+        if registered_call_handle:
```

No behavior change for legitimate callers: `Server.register_method()`
passes its own live `Server`, and a legitimately issued handle passes
the membership check.

### Tests

Two regression tests added in the same diff,
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest.test_registered_method_rejects_raw_int_server`,
`test_aio_call_rejects_foreign_registered_handle`), each mirroring
its PoC leg exactly, plus the `import asyncio` the aio test needs
(same line #44158 and the L978-C1 pack add — a rebase may need to
drop the duplicate). Before the fix, each test segfaults the test
runner rather than failing the test; after the fix each raises with
the stated message. The test file compiles clean (`python3 -m
py_compile` OK). The Cython changes were NOT compiled or run
in-sandbox (no Cython toolchain here — see "Honest limits"); CI must
build and run `tests/unit/_cython/cygrpc_test.py`.

## Relationship to earlier reports

- **#44157 (L965-C1) — sibling validation, same shape.** That PR
  made `CallHandle` take the owning `Channel` object; this PR does
  the same for `RegisteredMethod` with the owning `Server`.
- **#44158 (L965-C2) — sibling validation, same shape, partial
  overlap.** That PR checks the handle in `integrated_call` /
  `segregated_call` / `AioChannel.call()`; this PR closes the
  direct-`_AioCall` bypass of the aio check. The two diffs do not
  conflict (different lines), but if #44158 merges first, the
  inlined check here stays valid as-is.
- **L978-C1 pack — same function, different guard.** That pack adds
  a `closed()` guard at the top of `_create_grpc_call`. This diff
  adds the handle check in the same function, against master. If
  the L978-C1 PR merges first, this diff needs a context-only
  re-anchor (the `closed()` guard lines will sit above this
  insertion point).
- **L928-C1/C3/C4/C5/C6/C7/C8/C9/C11 — NOT covered by this diff.**
  C1/C3/C6 covered by #44157/#44158, C8 by #44151, C9 by #44148 +
  #44161, C11 by the L978-C1 pack (separate PR), C4-peer/C5/C7-add
  in the L928-leftovers-A pack (separate PR). With this pack, all
  11 L928 findings are covered: 6 by already-open PRs, 1 by the
  L978-C1 pack, 3 by leftovers-A, 2 by this pack.

## Dup screen

**RUN FRESH by this worker, 2026-12-07 ~12:3x PKT, GitHub API
`search/issues`, repo `grpc/grpc`. CLEAN — no duplicate. Re-run
immediately before filing.**

Search queries (all `repo:grpc/grpc`, `per_page=100`); raw JSONs in
`dup-screens/2026-12-07/l928b-*.json`:

| Query | Total | Hits |
|---|---|---|
| `RegisteredMethod raw server pointer crash` | 0 | — |
| `_AioCall registered_call_handle crash` | 1 | #44158 (ours, sibling check) |
| `"Invalid registered call handle"` | 1 | #44158 (ours, sibling check) |
| own open PRs (`author:Subhan1794 type:pr state:open`) | 74 | all titles scanned |
| own open issues (`author:Subhan1794 type:issue state:open`) | 3 | #44099, #44129, #44130 |
| own grpc-node PRs | 6 | #3145–#3150 |

Closest hits, each read firsthand (title + body) and ruled
related-not-dup:

- **#44158** (open, ours) — checks the handle in
  `integrated_call` / `segregated_call` / `AioChannel.call()`.
  It does not change `RegisteredMethod`'s signature and does not
  guard direct `_AioCall` construction (verified: zero references
  to `_create_grpc_call` or `aio/call` in its diff). Sibling
  validation, not a dup.
- **#44157** (open, ours) — makes `CallHandle` take the owning
  `Channel` object. Same shape as the `RegisteredMethod` half of
  this pack, different class; it does not touch
  `RegisteredMethod`.

Our own open PRs were enumerated and all titles scanned: #44157
and #44158 guard the sibling validations (see "Relationship");
none changes `RegisteredMethod`'s signature or guards direct
`_AioCall` construction.


## Master-build re-test status

**OWED — wheel-only proof so far (R-L686-2 caveat, parent-owned).**
All crashes above are live on the released grpcio 1.86.0 wheel, not
on a master build. Re-verification against a master build is owed
before filing, same as the L715/L777/L928/L947/L959/L965/L969
families. The wheel is the built C-core evidence for the defect;
the source analysis (the raw-int casts at the two sites, confirmed
byte-identical at hunt HEAD and fork master) explains it, but the
fix's live behavior on master is unverified until that re-test
runs. **Do not file until the master-build re-test passes and a
fresh dup screen runs.**

## Honest limits (read before merging)

- **The fix is source-level and NOT build-verified in-sandbox**: no
  Cython toolchain exists in this environment, so the `.pyx.pxi`
  changes were verified by source analysis, diff mechanics and a
  `py_compile` of the test file only — not by compiling the Cython
  extension or running the patched code. CI must compile the
  extension and run the two new tests in
  `tests/unit/_cython/cygrpc_test.py`.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel segfaults on both legs (x2 each), with pins and
  per-leg logs on disk. The wheel is the built evidence; only the
  master-build re-test is owed.
- **Public-path reachability is cygrpc-level**: the public `grpc`
  API never passes a raw int to these entry points; the crash needs
  direct use of the private Cython API.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must compile and run the tests (see "Honest limits").
- Do NOT claim the master-build re-test passed — it is OWED
  (R-L686-2).
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.
- Do NOT conflate with #44157/#44158 (sibling validations, already
  filed) or with the L978-C1 pack (same function, different guard —
  re-anchor if it merges first).

## Live verification (this pack, 2026-12-07 ~12:2x PKT)

- Lane note read in full (`lanes/L928/L928-rce-python-cext-1-NOTE.md`,
  §1 C2/C10 + §2 controls + §6 rows); note SHA verified from the
  footer: `355e63fbdd323ba4788805bdf87f1cdad6e2916142397ee9383ba8cf36c70eb6`.
- Source pinned firsthand at HEAD `507a9537`:
  `RegisteredMethod.__cinit__` at `server.pyx.pxi:16-31` taking
  `uintptr_t server` and casting it straight to `grpc_server*`; the
  only in-repo cygrpc caller is `Server.register_method()` at
  `:153` (verified via `git grep RegisteredMethod(` — the
  `_server.py` `_RegisteredMethod` is a different Python class);
  `_create_grpc_call` at `aio/call.pyx.pxi:99-130` passing
  `PyLong_AsVoidPtr(registered_call_handle)` straight to core;
  `AioChannel.call()`'s check from #44158 lives only in
  `aio/channel.pyx.pxi:153` (verified: zero references to
  `_create_grpc_call` or `aio/call` in `diffs/l965-c2.diff`).
  Include order in `cygrpc.pyx` puts `channel.pyx.pxi` (line 43)
  before `aio/call.pyx.pxi` (line 74), so the helper would resolve
  — but the check is inlined anyway so the fix does not depend on
  #44158's helper being merged first.
- Fix built from a real edit in worktree `grpc/pr-work/l928-leftovers-b`
  (detached HEAD `47536d69`, fork master; sparse checkout extended
  with the two Python dirs). Pre-fix SHAs match hunt HEAD exactly
  (server.pyx.pxi `676454ca…`, aio/call.pyx.pxi `aeaed2ea…`,
  cygrpc_test.py `88c0666d…`); post-fix SHAs: server.pyx.pxi
  `e0b48d02aca2468143a8cee77469e9bf39803e8ab598f6fdf82cba6e1ce5007d`,
  aio/call.pyx.pxi
  `efd01962a5221c79924f960f32a6e978e4b0cc819d0ab8a2c0f549b78c74303c`,
  cygrpc_test.py
  `77c7e55962715eb316f6f0365af9d1be6cd4b95fc6658134b9fdeeee1a7d3545`.
- Diff verified firsthand: `git apply --check` CLEAN against a
  pristine `47536d69` worktree
  (`worktrees/l928-leftovers-b-verify-parent`, left in place per
  the no-delete rule); applied result byte-identical to the worktree
  fix (all three SHAs match); `git apply --check --reverse` CLEAN
  and reverse-apply restores the pre-fix SHAs exactly.
- Fresh dup screen run firsthand (this worker, GitHub API, see "Dup
  screen"); CLEAN.
- Main checkout HEAD untouched (`bf2b94b0`); no files deleted, no
  PR/issue filed, no branch pushed yet, no credentials used, no
  schedules created, no builds attempted. No `MEMORY.md` edit.
