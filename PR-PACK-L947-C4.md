# PR PACK — L947-C4: aio `peer_identities()` / `auth_context()` on a NULL call → SIGSEGV (HIGH)

**Status: LIVE-VERIFIED HIGH, PR-READY. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — a dup screen WAS run for this pack by the coordinator
(2026-12-05 ~22:2x PKT, see "Dup screen" below), but the PR-direct rule
still requires a fresh screen immediately before filing; the
coordinator/parent files; this worker only drafts. No PR/issue filed,
nothing pushed, no crons created, no files deleted.**

- Candidate: L947-C4 (lane L947, note
  `lanes/L947/L947-rce-python-cext-2-NOTE.md` §1 C4; note SHA
  `9b2fe2b9954d7ab876e34add79c5783332a5a5c2b0daac454ce8d78b8e120383`).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only, fresh
  subprocess per leg, 2 rounds. Evidence: `lanes/L947/poc_l947.py`
  (`a4()`), `lanes/L947/run_l947.py`, `lanes/L947/logs/a4_r1.log`,
  `lanes/L947/logs/a4_r2.log`, `lanes/L947/pins/A4.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fork master:
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. All three files this fix
  touches are byte-identical between hunt HEAD and fork master
  (verified firsthand: `git diff 507a9537 47536d69 -- <files>` empty,
  and per-file SHA256 of the worktree files matches `git show
  507a9537:<file>`):
  - `src/python/grpcio/grpc/_cython/_cygrpc/security.pyx.pxi`
    (`50a7509cf3aa85711c74ecb4839eeec83dbade6c8b7718e32eedd53de715220a` —
    also matches the SHA recorded in the L928 note footer)
  - `src/python/grpcio/grpc/_cython/_cygrpc/aio/server.pyx.pxi`
    (`b8218d167fb8c1b0965b4f641fb79a8e265caa0944d9319d8a3dce6dd095deab`)
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (`88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`)
- Fix diff: `diffs/l947-c4.diff` (SHA-256
  `77585bf9b9e2a900ffe25dc32ac705a82f9ec5e6eed39f167de5ee7bb872c02b`,
  88 lines, 2 files, +52/−0), generated from a real edit in worktree
  `pr-work/l947-c4` (detached HEAD fork master `47536d69`); `git apply
  --check` CLEAN against a pristine fork-master checkout
  (`pr-work/l947-c4-verify` at `47536d69`), applied result
  byte-identical to the worktree fix, reverse-apply `--check` CLEAN
  and reversed with the verify worktree left clean (verified firsthand
  by this worker).

## Proposed PR title

`[Python] Guard cygrpc auth helpers against a NULL call`

## Proposed PR body (paste-ready, professional)

### Issue

`cygrpc.peer_identities()`, `cygrpc.peer_identity_key()` and
`cygrpc.auth_context()` segfault the process when called on a `Call`
whose C call pointer is NULL. A fresh `Call()` has `c_call == NULL`,
and all three helpers pass it straight to
`grpc_call_auth_context()`, which dereferences the call before it can
return NULL — so the `if auth_context == NULL` guards already in the
helpers are never reached.

The same crash is reachable through the aio server-side API:
`_ServicerContext.peer_identities()` / `peer_identity_key()` /
`auth_context()` build a throwaway `Call`, set its `c_call` to the
`RPCState`'s call, and call these helpers — and a fresh `RPCState`
has `call == NULL` (`aio/server.pyx.pxi:49`), so a servicer that
queries peer identity / auth context before any call is attached
crashes the server process.

### Reproduction (live, released grpcio 1.86.0, loopback only)

```python
import asyncio
from grpc._cython import cygrpc

loop = asyncio.new_event_loop()
srv = cygrpc.AioServer(loop, None, [], (), (), None)
rpc = cygrpc.RPCState(srv)
ctx = cygrpc._ServicerContext(rpc, None, None, loop)
ctx.peer_identities()   # SIGSEGV before returning
ctx.auth_context()      # same sink
```

Runner (fresh subprocess per leg, 2 rounds, 25 s timeout):

```
cd ~/workspace/bounty-grpc/lanes/L947
~/workspace/bounty-grpc/poc-venv/bin/python run_l947.py A4
```

| Leg | Shape | Result |
|-----|-------|--------|
| A4 r1 | `_ServicerContext.peer_identities()` on NULL call | **rc=-11 (SIGSEGV)** |
| A4 r2 | same, fresh subprocess | **rc=-11 (SIGSEGV)** |

Pin (`lanes/L947/pins/A4.txt`, ptrace): `si_addr=0x18`,
`rip_off=0x4f5ee0`, insn `48 8b 47 18` (`mov rax,[rdi+0x18]` with
`rdi=0`). Both rounds crash inside `peer_identities()` — the log
ends at `A4 peer_identities on NULL call...` and `auth_context()` is
never reached. The direct (non-aio) form of the same crash is
`cygrpc.peer_identities(cygrpc.Call())` (L928-C8, leg C09, rc=-11 ×2).

### Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/security.pyx.pxi:36-90` at
HEAD `507a9537`. All three helpers do:

```cython
auth_context = grpc_call_auth_context(call.c_call)
if auth_context == NULL:
    return None  # (or {} for auth_context)
```

`grpc_call_auth_context(NULL)` dereferences the NULL call
(`[rdi+0x18]`) before returning, so the NULL-auth-context guard
below it never executes. The aio wrappers
(`aio/server.pyx.pxi:245-274`) do not check `self._rpc_state.call`
either — they just forward the NULL pointer through a throwaway
`Call`. The sibling `Call.peer()` / `set_credentials()` have the
same missing-guard shape (L928-C4, fixed separately); `cancel()` and
`_start_batch()` already check `is_valid`, so the guard idiom exists
in the codebase — these three helpers just lack it.

### Impact

Deterministic process crash (SIGSEGV, no exception, no recovery) from
importable Python API: any code path that hands these helpers an
empty `Call`, or any aio servicer that calls `peer_identities()` /
`auth_context()` on a context whose `RPCState` has no call attached,
kills the whole process. On the aio path the victim is the server
process, so one servicer-context query takes down every RPC the
server is handling. No authentication or network access is needed —
the trigger is a local Python call — but the blast radius is the
full process, which is why this is High rather than Medium. The
threat model is the same as the L708/L715/L777/L928 families: Python
code in the process calls the importable `grpc._cython.cygrpc` entry
points with attacker-influenced objects.

### Why High, not Critical / not Medium

- Not Critical: the trigger is a local Python call into the private
  Cython API, not a remote unauthenticated network input; an attacker
  needs code execution (or attacker-influenced objects) inside the
  process already.
- Not Medium: the crash is deterministic (rc=-11 ×2, identical pin
  both rounds), kills the entire process with no recovery, and on the
  aio path the victim process is the server itself.

### Fix

Add a `c_call == NULL` guard at the top of all three helpers in
`security.pyx.pxi`, returning the same "no auth context" value each
helper already returns when `grpc_call_auth_context()` returns NULL
(`None` for `peer_identities` / `peer_identity_key`, `{}` for
`auth_context`). One fix site covers both triggers: the direct
`cygrpc.*` calls (L928-C8) and the aio `_ServicerContext` wrappers
(L947-C4), because the aio wrappers forward to exactly these helpers
and need no change of their own.

```diff
 def peer_identities(Call call):
   ...
+  # A fresh Call() has c_call == NULL, and grpc_call_auth_context(NULL)
+  # dereferences the call before it can return NULL, segfaulting the
+  # process. Return the same "no auth context" value as below instead.
+  if call.c_call == NULL:
+    return None
   auth_context = grpc_call_auth_context(call.c_call)
```

The same two-line guard (with the matching return value) is added to
`peer_identity_key()` and `auth_context()`. No change to
`aio/server.pyx.pxi`: the wrappers inherit the fix.

Design note for the maintainer: returning the existing "no auth
context" defaults keeps the fix minimal and consistent with the
helpers' current contract (an insecure call with no auth context
already yields `None` / `{}`). The alternative — raising
`ValueError("invalid call object ...")` as `Call.cancel()` /
`_start_batch()` do — would be a behaviour change for callers that
currently (legitimately) get `None` / `{}` for auth-less calls, and
is left to maintainer preference. If the maintainer prefers the
raise, the same three sites are where it goes.

Diff stat: 2 files changed,
`src/python/grpcio/grpc/_cython/_cygrpc/security.pyx.pxi` (+11/−0),
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` (+41/−0).

### Tests

Added to `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, next to the existing `test_next_call_event_after_close`
NULL-guard regression test):

- `test_auth_helpers_on_empty_call` — `cygrpc.peer_identities()` /
  `peer_identity_key()` / `auth_context()` on a fresh `Call()` return
  `None` / `None` / `{}` instead of crashing. Covers the direct
  (L928-C8) trigger.
- `test_aio_servicer_context_auth_helpers_on_null_call` — builds an
  `AioServer` + fresh `RPCState` (whose `call` is NULL by construction)
  + `_ServicerContext` exactly as the live PoC does, and asserts
  `peer_identities()` → `None`, `peer_identity_key()` → `None`,
  `auth_context()` → `{}`. Covers the aio (L947-C4) trigger.

A regression in either test crashes the test runner rather than
failing the test, as with the existing NULL-guard test in the same
class. The tests were NOT run in-sandbox (no Cython / no C-extension
build here — see "Honest limits"); CI must run them.

### Relationship to earlier reports (L928-C8 — same sink, new aio trigger)

L947-C4 is the **same sink** as L928-C8, reached through a **new aio
trigger**. Evidence verified firsthand by this worker (not taken on
the lane note's word):

| | L928-C8 (leg C09) | L947-C4 (leg A4) |
|---|---|---|
| Trigger | `cygrpc.peer_identities(cygrpc.Call())` | `_ServicerContext.peer_identities()` on fresh `RPCState` |
| Pin file | `lanes/L928/pins/C09.txt` | `lanes/L947/pins/A4.txt` |
| signo / si_addr | SIGSEGV, `si_addr=0x18` | SIGSEGV, `si_addr=0x18` |
| rip_off | `0x4f5ee0` | `0x4f5ee0` |
| Faulting insn | `48 8b 47 18` | `48 8b 47 18` |
| Faulting rip | `...7ee0` (same offset in `cygrpc...so`) | `...7ee0` (same offset) |
| First stack return | `cygrpc.so +0xf7813` | `cygrpc.so +0xf7813` |
| rc | -11 ×2 | -11 ×2 |

Every pin field matches exactly — same faulting instruction, same
offset, same return address. The aio wrapper is a pass-through: it
builds a throwaway `Call`, sets `query_call.c_call =
self._rpc_state.call` (NULL), calls the `security.pyx.pxi` helper,
and resets `c_call = NULL` afterwards. There is no second defect
here — one NULL dereference inside `grpc_call_auth_context(NULL)`,
two call paths into it.

**Fold vs separate — evidence for the parent's filing-time decision
(this pack does NOT decide):**

- *Fold into the L928-C8 fix (one PR):* the fix is literally the
  same three guards in the same file — a standalone L947-C4 diff
  and a standalone L928-C8 diff would be byte-identical in the fix
  hunk (only the tests / PR body differ). Filing two PRs with the
  same fix hunk guarantees one of them conflicts or duplicates the
  other. The L947-C4 regression test (aio trigger) can be added to
  the L928-C8 PR as an extra test, and the PR body can cite both
  legs (C09 + A4) as triggers of the one sink.
- *Separate PR:* L947-C4 is independently live-verified with its
  own reproduction (aio servicer path, server-process victim) and
  its own severity reasoning; if the L928-C8 PR is already filed or
  merged, a separate L947-C4 PR would be the vehicle for the aio
  regression test and the aio-specific write-up. A separate PR must
  NOT re-apply the same fix hunk on top of a merged L928-C8 fix —
  it would be a no-op/conflict; in that case the correct separate
  artifact is tests-only (plus the aio write-up).
- The diff in this pack is built as a **standalone** fix for
  L947-C4 regardless, so either filing route can use it: fold it
  (apply once, cite both), or file it alone if no L928-C8 PR exists
  yet.
- Related but NOT the same sink (do not fold): L947-C3
  (`_ServicerContext.peer()` → `grpc_call_get_peer(NULL)`,
  rip_off `0x4f5e10`) and L928-C4 (`Call.peer()` /
  `set_credentials()`, rip_off `0x4f5e10` / `0x4f61f0`) share the
  `grpc_call_get_peer` sink with each other, not with this one.
  L947-C6 / L928-C9 share a different fix site (metadata
  materialization). None of those is fixed by this diff.

Note: no L928-C8 pack/diff exists on disk yet (checked:
`PR-PACK-L928*` / `diffs/l928*` absent), so as of this writing there
is no L928-C8 PR to fold into — the parent decides whether this
diff becomes the (single) fix PR covering both, or whether a
separate L928-C8 pack is built first.

## What NOT to include

- Do NOT claim the fix is build-verified — it is not (see "Honest
  limits"); CI must compile the Cython and run the tests.
- Do NOT claim master-build live proof — all proof is wheel-only
  (see "Master-build re-test status").
- Do NOT claim the aio wrappers were changed — they were not; the
  fix is in the three `security.pyx.pxi` helpers only.
- Do NOT file the L947-C4 fix hunk as a second PR on top of a merged
  L928-C8 fix — same hunk, would be a no-op/conflict (see
  "Fold vs separate").
- Do NOT conflate with L947-C3 (`peer()`, `0x4f5e10` sink) or L928-C4
  — different sink, different fix, not covered by this diff.
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.

## Dup screen

**RUN by the coordinator 2026-12-05 ~22:2x PKT — 10 MCP
`search_issues` queries — CLEAN.** Recorded here exactly as
reported to this worker; a fresh screen is still owed immediately
before filing per the PR-direct rule.

- C4-scoped query: total **2** hits. Closest hits: **#37713**
  (closed — potential null dereference at `aead.c`) and **#10726**
  (closed — Ruby segfault). Both unrelated (different language /
  subsystem, neither touches `security.pyx.pxi` auth helpers or the
  aio servicer context).
- PR-scoped query: total **7** hits. Our own open PRs **#44112,
  #44115, #44110** (different fix sites) + closed **#42247,
  #20805** — no matching fix PR for the auth-helpers NULL-call
  sink.
- No open issue or PR matching `peer_identities` /
  `peer_identity_key` / `auth_context` on a NULL call, and no
  matching fix PR for `grpc_call_auth_context(NULL)`.

## Master-build re-test status

**OWED — NOT DONE. All proof so far is wheel-only.** Every crash
leg (A4 r1/r2, C09 r1/r2) ran against the released grpcio 1.86.0
wheel in `~/workspace/bounty-grpc/poc-venv`, not against a master
build. Wheel caveat R-L686-2 (parent-owned) applies: re-verification
against a master build is owed before filing, same as the
L715/L777/L928 families. This pack makes no master-build claim. The
fix site itself is pinned at hunt HEAD `507a9537` (source read
firsthand) and is byte-identical on fork master `47536d69`, so the
diff applies cleanly to both — but live confirmation that the
unpatched master build crashes the same way, and that the patched
build returns `None` / `{}` instead, is still owed.

## Live verification (this pack, 2026-12-05 ~22:3x PKT)

- Lane notes read in full: L947 note (SHA `9b2fe2b9...`, verified via
  `head -374 | sha256sum` — matches the note's own footer) §0/§1 C4,
  and L928 note §1 C8 (pin lines 138/313 in the L947 note's terms).
- Shared-sink evidence re-verified firsthand from the pin files
  (table in "Relationship to earlier reports"): C09 vs A4 pins are
  field-identical (`si_addr=0x18`, `rip_off=0x4f5ee0`, insn
  `48 8b 47 18`, same faulting rip offset, same first stack return
  `+0xf7813`). A4 logs `a4_r1.log` / `a4_r2.log` both end at the
  `peer_identities on NULL call...` line — crash before any return.
- Fix site confirmed firsthand at HEAD `507a9537`: the three helpers
  in `security.pyx.pxi:36-90` call `grpc_call_auth_context(call.c_call)`
  with no NULL check before the `auth_context == NULL` guard;
  `aio/server.pyx.pxi:245-274` wrappers forward `self._rpc_state.call`
  through a throwaway `Call`; `RPCState.__cinit__`
  (`aio/server.pyx.pxi:47-49`) sets `self.call = NULL`; `Call.is_valid`
  (`call.pyx.pxi:93-94`) is `c_call != NULL`, confirming the guard
  idiom used elsewhere in the file family.
- Fix built from a real edit in worktree `pr-work/l947-c4`
  (detached HEAD fork master `47536d69`); diff `diffs/l947-c4.diff`
  generated with `git diff` (never hand-written); `git apply --check`
  CLEAN + applied + byte-identical + reverse-apply `--check` CLEAN
  in pristine fork-master worktree `pr-work/l947-c4-verify`
  (`47536d69`).
- Syntax/import check actually performed: `python3 -m py_compile`
  on the touched test file — OK. The touched `.pyx` was checked by
  indentation/tab audit (no tabs introduced; guards use the file's
  existing 2-space indent) and by placement audit (each guard
  precedes its `grpc_call_auth_context` call; `NULL` and `call.c_call`
  are already in scope in the file — `NULL` used 15 times,
  `c_call` is the `Call` cdef attribute). **No Cython compile was
  possible: Cython is not installed in this sandbox (checked in
  both system python3 and the poc venv), and no C-extension build
  was attempted** — CI must compile the Cython and run the new
  tests. This is stated here, not elided.
- No files deleted, no PR/issue filed or commented on, no git push
  of any kind, no credentials used, no schedules created, no live
  probe/model run (no gate needed — nothing probed). No `MEMORY.md`
  edit.
