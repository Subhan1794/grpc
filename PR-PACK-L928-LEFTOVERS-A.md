# PR PACK — L928 leftovers A: three missing NULL guards at cygrpc entry points (L928-C4-peer, L928-C5, L928-C7-add_http2_port)

**Status: LIVE-VERIFIED HIGH, PR-READY. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING — a
fresh dup screen WAS run for this pack (see "Dup screen"), but it must
be re-run immediately before filing in case something lands upstream
in the meantime. The coordinator/parent files; this worker only
drafts. No PR/issue filed, no branch pushed yet, nothing deleted, no
crons created.**

- Candidates: L928-C4 (peer() leg only — set_credentials() already
  filed as #44159), L928-C5, L928-C7 (add_http2_port leg only —
  register_method() filed as #44155, start() as #44156). Lane L928,
  note `lanes/L928/L928-rce-python-cext-1-NOTE.md`, SHA-256
  `355e63fbdd323ba4788805bdf87f1cdad6e2916142397ee9383ba8cf36c70eb6`
  (verified firsthand by the filing driver from the note footer).
  GRPC.xlsx rows: L928-C4, L928-C5, L928-C7 (all High).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only, each leg
  run twice in fresh subprocesses. Evidence: `lanes/L928/poc_l928.py`
  (legs T08/T09 for C4, T10 for C5, T25/T26/T27 for C7),
  `lanes/L928/run_l928.py`, `lanes/L928/logs/`, `lanes/L928/pins/`
  (T08, T09, T10 pins).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fork master:
  `47536d69f6`. All four base files are byte-identical between hunt
  HEAD and fork master (verified firsthand via `git show` SHA-256 —
  see "Live verification").
- Fix diff: `diffs/l928-leftovers-a.diff` (SHA-256
  `8bf647e9359959b1fb9b45cfa431f1892d1789e0d017d3499b27ba1c59162908`,
  98 lines, 4 files, +54/−0), generated from a real edit in worktree
  `grpc/pr-work/l928-leftovers-a` (detached HEAD `47536d69`, fork
  master); `git apply --check` CLEAN against a pristine `47536d69`
  worktree and the applied result is byte-identical to the worktree
  fix (verified firsthand by this worker); reverse-apply restores the
  pre-fix files exactly (verified firsthand).

## Proposed PR title

`[Python] Guard Call.peer(), Channel.target() and Server.add_http2_port() against NULL/destroyed objects instead of segfaulting`

## Proposed PR body (paste-ready, professional)

### Issue

Three cygrpc entry points pass a NULL or destroyed C pointer straight
to core with no guard, while their sibling methods already guard the
exact same shape — each one segfaults the process on direct use of the
private Cython API (`grpc._cython.cygrpc`):

1. `Call.peer()` on a fresh `Call()` (`c_call == NULL`) calls
   `grpc_call_get_peer(NULL)` with no `is_valid` check. Its sibling
   `set_credentials()` already guards (filed as #44159); `cancel()`
   and `_start_batch()` also guard. `peer()` was the one that did
   not.
2. `Channel.target()` after `close()` calls
   `grpc_channel_get_target(NULL)` — `_close()` sets
   `state.c_channel = NULL`, but `target()` never checks. Its
   siblings `check_connectivity_state`, `watch_connectivity_state`
   and `next_call_event` are all guarded. `target()` was the one
   that was not.
3. `Server.add_http2_port()` after `destroy()` calls
   `grpc_server_add_http2_port(NULL, ...)` — `destroy()` sets
   `c_server = NULL`, but `add_http2_port()` never checks. Its
   siblings `register_method()` and `start()` already guard (filed as
   #44155 and #44156). `add_http2_port()` was the one that did not.

### Reproduction (live, loopback, released grpcio 1.86.0)

Direct use of the private Cython API, each leg run twice in fresh
subprocesses (`lanes/L928/poc_l928.py`):

```python
from grpc._cython import cygrpc

cygrpc.Call().peer()                       # SIGSEGV, rc=-11 x2 (T08)
ch = cygrpc.Channel(b"[::]:0", None, None)
ch.close(cygrpc.StatusCode.cancelled, "x")
ch.target()                                # SIGSEGV, rc=-11 x2 (T10)
srv = cygrpc.Server((), False)
srv.add_http2_port(b"127.0.0.1:0")
srv.start(backup_queue=True)
srv.destroy()
srv.add_http2_port(b"[::]:0")             # SIGSEGV, rc=-11 x2 (T26)
```

Crash pins (ptrace, `lanes/L928/pins/`): T08 `si_addr=(nil),
rip_off 0x4f5e10`, insn `48 8b 07 ff 60 30` (NULL deref + vtable
jump); T10 `si_addr=0x10, rip_off 0x4fd692`, insn `48 8b 68 10`.
Controls all clean: `Call().cancel()` → `ValueError`, legit
`target()` / `add_http2_port()` → rc=0.

### Root cause

- `src/python/grpcio/grpc/_cython/_cygrpc/call.pyx.pxi:76` at HEAD
  `507a9537`: `peer()` does `grpc_call_get_peer(self.c_call)` with
  no `is_valid` check.
- `src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi:554`:
  `target()` does `grpc_channel_get_target(self._state.c_channel)`
  with no NULL/open check.
- `src/python/grpcio/grpc/_cython/_cygrpc/server.pyx.pxi:176`:
  `add_http2_port()` does `grpc_server_add_http2_port(self.c_server,
  ...)` with no NULL check.

In each case the guard exists on the neighbouring methods; these
three were simply missed.

### Impact

A process crash (SIGSEGV) from Python code in the process that calls
these importable cygrpc entry points on an empty/closed/destroyed
object — the same defect class as the already-filed #44155, #44156
and #44159, which are the sibling guards for the same three
families. Reachability is cygrpc-level (the public `grpc` API never
builds an empty `Call` or calls `target()` after close), but the
entry points are importable and the crash is deterministic.

### Why High, not Critical / not Medium

- Not Critical: the trigger needs Python code in the process to
  misuse the private Cython API; it is not remotely triggerable by a
  peer.
- Not Medium: three twice-reproduced deterministic SIGSEGVs on the
  released wheel, each a memory-safety defect at a distinct entry
  point.

### Fix

Three two-line guards, all in the Cython layer
(`diffs/l928-leftovers-a.diff`, 4 files, +54/−0), each reusing the
exact guard message its already-filed sibling uses:

1. `call.pyx.pxi` — `peer()`: `if not self.is_valid: raise
   ValueError("invalid call object cannot be used from Python")`
   (same message as `set_credentials()` in #44159 and `cancel()`).
2. `channel.pyx.pxi` — `target()`: `if self._state.c_channel ==
   NULL: raise ValueError("cannot get target: the channel is
   closed")` (same shape as the NULL check `get_registered_call_handle()`
   got in #44157).
3. `server.pyx.pxi` — `add_http2_port()`: `if self.c_server ==
   NULL: raise ValueError("the server has been destroyed")` (same
   message as `register_method()` in #44155 and `start()` in #44156).

```diff
   def peer(self):
+    if not self.is_valid:
+      raise ValueError("invalid call object cannot be used from Python")
     cdef char *peer = NULL
```

```diff
   def target(self):
     cdef char *c_target
+    if self._state.c_channel == NULL:
+      raise ValueError("cannot get target: the channel is closed")
     with self._state.condition:
```

```diff
   def add_http2_port(self, bytes address,
                      ServerCredentials server_credentials=None):
+    if self.c_server == NULL:
+      raise ValueError("the server has been destroyed")
     address = str_to_bytes(address)
```

No behavior change for live objects: the guards only fire on an
empty `Call`, a closed `Channel`, or a destroyed `Server`.

### Tests

Three regression tests added in the same diff,
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest.test_call_peer_on_empty_call`,
`test_channel_target_after_close`,
`test_server_add_http2_port_after_destroy`), each mirroring its PoC
leg exactly. Before the fix, each test segfaults the test runner
rather than failing the test; after the fix each raises `ValueError`
with the stated message. The test file compiles clean (`python3 -m
py_compile` OK). The Cython changes were NOT compiled or run
in-sandbox (no Cython toolchain here — see "Honest limits"); CI must
build and run `tests/unit/_cython/cygrpc_test.py`.

## Relationship to earlier reports

- **#44159 (L965-C6) — SAME finding family, sibling leg filed.**
  L965-C6 filed the `set_credentials()` half of L928-C4; this PR
  files the `peer()` half. One finding row (L928-C4), two legs, two
  PRs — because the sibling guard landed first.
- **#44155 (L965-C3) / #44156 (L965-C4) — SAME finding family,
  sibling legs filed.** L965-C3/C4 filed the `register_method()` and
  `start()` legs of L928-C7; this PR files the `add_http2_port()`
  leg. Same row, same reason.
- **#44157 (L965-C1) — related, not overlapping.** That PR guards
  `CallHandle` construction and `get_registered_call_handle()`; it
  does not touch `peer()`, `target()` or `add_http2_port()`.
- **L928-C1/C3/C8/C9/C10/C11 — NOT covered by this diff.** C1/C3/C6
  are covered by #44157/#44158, C8 by #44151, C9 by #44148/#44161,
  C11 by the L978-C1 pack (separate PR). C2 (RegisteredMethod raw
  server int) and C10 (direct `_AioCall` hostile-handle bypass) are
  still open and need their own pack — they are different fix
  shapes (signature change / handle-membership check), not NULL
  guards.

## Dup screen

**RUN FRESH by this worker, 2026-12-07 ~12:2x PKT, GitHub API
`search/issues`, repo `grpc/grpc`. CLEAN — no duplicate. Re-run
immediately before filing.**

Search queries (all `repo:grpc/grpc`, `per_page=100`); raw JSONs in
`dup-screens/2026-12-07/l928a-*.json`:

| Query | Total | Hits |
|---|---|---|
| `Call peer NULL crash segfault` | 6 | #44150, #44151, #44152, #40368, #20316, #17051 |
| `Channel target closed crash` | 60 | all unrelated (no target() guard) |
| `add_http2_port destroyed server crash` | 2 | #44155, #44156 (sibling legs) |
| `"the server has been destroyed"` | 4 | #44149, #44155, #44156, #36693 |
| own open PRs (`author:Subhan1794 type:pr state:open`) | 74 | all titles scanned |
| own open issues (`author:Subhan1794 type:issue state:open`) | 3 | #44099, #44129, #44130 |
| own grpc-node PRs | 6 | #3145–#3150 |

Closest hits, each read firsthand (title + body) and ruled
related-not-dup:

- **#44150** (open, ours) — `_ServicerContext.peer()` on a NULL
  call. Different class (aio server context), different site; sync
  `Call.peer()` is not touched.
- **#44151** (open, ours) — cygrpc auth helpers on a NULL call
  (`security.pyx.pxi`). Different methods, same file family; does
  not touch `peer()`.
- **#44152** (open, ours) — `maybe_save_server_trace_context()` on
  a NULL call. Different method.
- **#44155 / #44156** (open, ours) — `register_method()` /
  `start()` on a destroyed Server. The sibling legs of L928-C7;
  neither touches `add_http2_port()`.
- **#44149** (open, ours) — `register_completion_queue()` on a
  destroyed Server. Different method.
- **#36693** (open) — SSL server-handshaker UAF. Unrelated C-core
  defect.
- q2's 60 hits: no `Channel.target()` guard among them (LB, retry,
  xds, CQ redesign, GIL deadlock #42247, free-threaded #43278 and
  assorted closed crashes — titles scanned, none a target() guard).

Our own open PRs were enumerated and all titles scanned: #44155,
#44156, #44159 guard the sibling legs of these same three
findings (see "Relationship"); none guards `peer()`, `target()` or
`add_http2_port()`.


## Master-build re-test status

**OWED — wheel-only proof so far (R-L686-2 caveat, parent-owned).**
All crashes above are live on the released grpcio 1.86.0 wheel, not
on a master build. Re-verification against a master build is owed
before filing, same as the L715/L777/L928/L947/L959/L965/L969
families. The wheel is the built C-core evidence for the defect;
the source analysis (the missing guards at the three sites,
confirmed byte-identical at hunt HEAD and fork master) explains
it, but the fix's live behavior on master is unverified until that
re-test runs. **Do not file until the master-build re-test passes
and a fresh dup screen runs.**

## Honest limits (read before merging)

- **The fix is source-level and NOT build-verified in-sandbox**: no
  Cython toolchain exists in this environment, so the `.pyx.pxi`
  changes were verified by source analysis, diff mechanics and a
  `py_compile` of the test file only — not by compiling the Cython
  extension or running the patched code. CI must compile the
  extension and run the three new tests in
  `tests/unit/_cython/cygrpc_test.py`.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel segfaults on all three legs (x2 each), with pins and
  per-leg logs on disk. The wheel is the built evidence; only the
  master-build re-test is owed.
- **Public-path reachability is cygrpc-level**: the public `grpc`
  API never builds an empty `Call` or calls these methods on a
  closed/destroyed object; the crash needs direct use of the private
  Cython API.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must compile and run the tests (see "Honest limits").
- Do NOT claim the master-build re-test passed — it is OWED
  (R-L686-2).
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.
- Do NOT conflate with #44155/#44156/#44159 (sibling legs, already
  filed) or with L928-C2/C10 (separate packs owed).

## Live verification (this pack, 2026-12-07 ~12:1x PKT)

- Lane note read in full (`lanes/L928/L928-rce-python-cext-1-NOTE.md`,
  §1 C4/C5/C7 + §2 controls + §6 rows); note SHA verified from the
  footer: `355e63fbdd323ba4788805bdf87f1cdad6e2916142397ee9383ba8cf36c70eb6`.
- Source pinned firsthand at HEAD `507a9537`: `Call.peer()` at
  `call.pyx.pxi:76` with no `is_valid` check (siblings `cancel()` /
  `set_credentials()` guarded); `Channel.target()` at
  `channel.pyx.pxi:554` with no NULL check (siblings
  `check_connectivity_state` / `watch_connectivity_state` /
  `next_call_event` guarded); `Server.add_http2_port()` at
  `server.pyx.pxi:176` with no NULL check (siblings
  `register_method()` / `start()` guarded — the guards landed in
  open PRs #44155/#44156, not in master, so the worktree diff is
  against unguarded master). Guard messages copied verbatim from
  the filed sibling diffs (`diffs/l965-c3.diff`,
  `diffs/l965-c4.diff`, `diffs/l965-c6.diff`).
- Overlap analysis firsthand: read `diffs/l965-c1.diff`,
  `diffs/l965-c2.diff`, `diffs/l965-c3.diff`, `diffs/l965-c4.diff`,
  `diffs/l965-c6.diff`, `diffs/l965-c7.diff`, `diffs/l947-c4.diff`
  hunk-by-hunk. Result: L928-C1 covered by #44157, C3 by #44158,
  C6 by #44157 (NULL check in `get_registered_call_handle` +
  NULL rejection in `CallHandle`), C8 by #44151, C9 by #44148 +
  #44161, C11 by the L978-C1 pack. Still open: C2
  (RegisteredMethod raw server int), C4-peer (this pack), C5 (this
  pack), C7-add_http2_port (this pack), C10 (direct `_AioCall`
  hostile-handle bypass — #44158's aio check lives only in
  `AioChannel.call()`, zero references to `_create_grpc_call` in
  its diff).
- Fix built from a real edit in worktree `grpc/pr-work/l928-leftovers-a`
  (detached HEAD `47536d69`, fork master; sparse checkout extended
  with the two Python dirs). Pre-fix SHAs match hunt HEAD exactly
  (call.pyx.pxi `b0afc3a7…`, channel.pyx.pxi `a63a0982…`,
  server.pyx.pxi `676454ca…`, cygrpc_test.py `88c0666d…`); post-fix
  SHAs: call.pyx.pxi
  `154b9b348fb4f9fb19ecf3bb8743b5ae9d716fc348eed82cc36b990b384469c6`,
  channel.pyx.pxi
  `c9297cdde8cfd23c05ac0bbc6cdffcd162183b908e31b60881bbc481487d7b96`,
  server.pyx.pxi
  `e569b6559c78b465288f47ddc90b8a1939a945884d6b0f31709e26147f7ef47b`,
  cygrpc_test.py
  `6dd8d691e362b28a49756d8d0306adacc5fb1a9d3d1854fa4c637190570278bc`.
- Diff verified firsthand: `git apply --check` CLEAN against a
  pristine `47536d69` worktree
  (`worktrees/l928-leftovers-a-verify-parent`, left in place per
  the no-delete rule); applied result byte-identical to the worktree
  fix (all four SHAs match); `git apply --check --reverse` CLEAN
  and reverse-apply restores the pre-fix SHAs exactly.
- Fresh dup screen run firsthand (this worker, GitHub API, see "Dup
  screen"); CLEAN.
- Main checkout HEAD untouched (`bf2b94b0`); no files deleted, no
  PR/issue filed, no branch pushed yet, no credentials used, no
  schedules created, no builds attempted. No `MEMORY.md` edit.
