# PR PACK — L965-C6: `Call.set_credentials()` on an empty `Call` → SIGSEGV in `grpc_call_set_credentials(NULL)` (HIGH)

**Status: LIVE-VERIFIED HIGH, PR-READY. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — a dup screen WAS run for this pack by the coordinator
(see "Dup screen" below), but the PR-direct rule still requires a fresh
screen immediately before filing; the coordinator/parent files; this
worker only drafts. No PR/issue filed, nothing pushed, no crons created,
no files deleted.**

- Candidate: L965-C6 (lane L965, note
  `lanes/L965/L965-rce-python-cext-4-NOTE.md` §1 C6; note SHA
  `be005e1ec5ec9cf15d46b61194f70435511e846d22e69e57f0032a77b25331cb`,
  verified firsthand via `head -423 | sha256sum` — matches the note's own
  footer).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only, fresh
  subprocess per leg, 2 rounds. Evidence: `lanes/L965/poc_l965b.py`
  (`q30b()`), `lanes/L965/run_l965b.py`, `lanes/L965/logs/q30b_r1.log`,
  `lanes/L965/logs/q30b_r2.log`, `lanes/L965/pins/Q30B-pin.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fork master:
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both files this fix touches
  are byte-identical between hunt HEAD and fork master (verified
  firsthand: per-file SHA256 of `git show 507a9537:<file>` equals `git
  show 47536d69:<file>`):
  - `src/python/grpcio/grpc/_cython/_cygrpc/call.pyx.pxi`
    (`b0afc3a78b2438b28ef9a3df5e26c9668beec966be4a451450b446131ab499f1` —
    also matches the SHA recorded in the L965 note footer)
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (`88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`)
- Fix diff: `diffs/l965-c6.diff` (SHA-256
  `6ff3b32835c4f1a23180d733811d7741efe36361a2434872a961c13d4b7ba45a`,
  2 files, +86/−0), generated from a real edit in worktree
  `worktrees/l965-c6` (detached HEAD fork master `47536d69`); `git apply
  --check` CLEAN against a pristine fork-master checkout
  (`worktrees/l965-c6-verify` at `47536d69`), applied result
  byte-identical to the worktree fix files (`call.pyx.pxi`
  `8b0ccd778081fb61d8d6da0229f11130b314d566de027873f2c3defbfe77058d`,
  `cygrpc_test.py`
  `a96d1eca570c31102b56dc33df8f66ebc911e8193a0dbd8aba3750e942173fa4`),
  reverse-apply `--check` CLEAN and reversed with both files back to
  their pristine SHAs and the verify worktree left clean (verified
  firsthand by this worker).

## Proposed PR title

`[Python] Guard Call.set_credentials() against an empty Call`

## Proposed PR body (paste-ready, professional)

### Issue

Calling `set_credentials()` on an empty `cygrpc.Call` crashes the whole
process with SIGSEGV:

```python
import grpc
from grpc._cython import cygrpc
pub = grpc.metadata_call_credentials(lambda ctx, cb: cb((), None))
cygrpc.Call().set_credentials(pub._credentials)  # SIGSEGV
```

`Call.__cinit__` creates an *empty* call (`c_call = NULL`), and
`set_credentials` passes that NULL pointer straight to
`grpc_call_set_credentials`, which dereferences it (`movzx eax, byte ptr
[rdi+0x38]`, `rdi=0`). The process dies, not just the call. Every other
method on `Call` that touches `c_call` refuses an invalid call with a
clean `ValueError` — `set_credentials` is the only one that does not.

### Root cause

`Call.set_credentials`
(`src/python/grpcio/grpc/_cython/_cygrpc/call.pyx.pxi:69-74` at master
`507a9537`) calls `grpc_call_set_credentials(self.c_call, ...)` with no
`is_valid` check, unlike its siblings in the same class:

```cython
  def _start_batch(self, operations, tag, retain_self):
    if not self.is_valid:
      raise ValueError("invalid call object cannot be used from Python")
    ...

  def cancel(self, ...):
    ...
    if not self.is_valid:
      raise ValueError("invalid call object cannot be used from Python")
    ...

  def set_credentials(self, CallCredentials call_credentials not None):
    cdef grpc_call_credentials *c_call_credentials = call_credentials.c()
    cdef grpc_call_error call_error = grpc_call_set_credentials(
        self.c_call, c_call_credentials)   # <-- NULL c_call reaches core
```

Core's `grpc_call_set_credentials`
(`src/core/call/security_context.cc:40-60`) dereferences the call
immediately (it reads the call's arena at `call+0x38`); a NULL call
faults before any validation can happen. The guard has to live in the
Cython layer, as it already does for `_start_batch` and `cancel`.

### Impact

Any Python code that can reach the importable `grpc._cython.cygrpc`
API with an attacker-influenced call object — e.g. a plugin or
extension that constructs a bare `Call()` and sets credentials on it —
can crash the host process with SIGSEGV. This is a local
denial-of-service in any Python process embedding grpcio (server or
client): one bad call kills the whole process, all in-flight RPCs
included. No memory corruption beyond the fault itself was observed;
the crash is a deterministic NULL dereference, reproduced in two fresh
subprocesses.

### Reproduction

On the released grpcio 1.86.0 wheel (loopback/UDS only, no remote
target):

```python
import grpc
from grpc._cython import cygrpc

pub = grpc.metadata_call_credentials(lambda ctx, cb: cb((), None))
cygrpc.Call().set_credentials(pub._credentials)
# Fatal Python error: Segmentation fault
#   File ".../poc_l965b.py", line 309 in q30b
```

Fault pin (ptrace, both rounds identical): `signo=11`, `si_addr=0x38`,
`rip_off=0x4f61f0` in `cygrpc...so`, faulting instruction `0f b6 47 38`
(`movzx eax, byte ptr [rdi+0x38]`, `rdi=0x0`).

Controls (all clean, `rc=0` ×2 each):

- `Call().cancel()` → clean `ValueError: invalid call object cannot be
  used from Python` (guarded sibling).
- `Call().start_client_batch(...)` / `start_server_batch(...)` on an
  empty `Call` → clean `ValueError` (L959 leg P02, guarded siblings).
- Passing a `ChannelCredentials` where a `CallCredentials` is expected
  → clean `TypeError` (lane leg Q30, first attempt — a test-side type
  error, reworked as Q30B with the right type).

### Fix

Add the same `is_valid` guard `set_credentials`'s siblings already
have, in `src/python/grpcio/grpc/_cython/_cygrpc/call.pyx.pxi`:

```cython
  def set_credentials(self, CallCredentials call_credentials not None):
    if not self.is_valid:
      raise ValueError("invalid call object cannot be used from Python")
    cdef grpc_call_credentials *c_call_credentials = call_credentials.c()
    cdef grpc_call_error call_error = grpc_call_set_credentials(
        self.c_call, c_call_credentials)
    grpc_call_credentials_release(c_call_credentials)
    return call_error
```

Two lines added, no other behavior changed. A live call still reaches
core and returns its `grpc_call_error` as before; only an empty call is
refused, with the exact `ValueError` message the siblings raise. The
internal call-creation path (`channel.pyx.pxi` `_call`, used by
`integrated_call` / `segregated_call`) calls `grpc_call_set_credentials`
directly on a freshly created non-NULL call and is untouched by this
change, as is the aio path (`aio/call.pyx.pxi`), which also calls core
directly.

Diff stat: 2 files changed,
`src/python/grpcio/grpc/_cython/_cygrpc/call.pyx.pxi` (+2/−0),
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` (+84/−0).

### Tests

Added to `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`:

- `test_set_credentials_on_empty_call` (`TypeSmokeTest`, next to the
  existing `test_next_call_event_after_close` NULL-guard regression
  test) — `cygrpc.Call().set_credentials(...)` with a real
  `MetadataPluginCallCredentials` raises `ValueError: invalid call
  object cannot be used from Python`. Covers the direct (Q30B) trigger.
  A regression here crashes the test runner rather than failing the
  test, as with the existing NULL-guard test in the same class.
- `test_set_credentials_on_live_call` (`ServerClientMixin`, so it runs
  in both the insecure and the secure variants) — builds a real
  client/server pair, drives a client call until the server receives
  it, and calls `set_credentials(...)` on the live server-side
  `cygrpc.Call`. The guard passes the live call through and core
  answers `cygrpc.CallError.not_on_server` (`set_credentials` is
  client-side only per `src/core/call/security_context.cc:46-49`),
  proving the fix does not break the working path. The client call is
  cancelled at the end of the test for a clean tearDown. This is a
  positive control, not a claim that server-side credentials are
  meaningful: no Python-reachable client-side `cygrpc.Call` object
  exists (`IntegratedCall` / `SegregatedCall` wrap `_CallState`, not
  `Call`), so the live server-side call is the only live `Call`
  reachable from Python.

The tests were NOT run in-sandbox (no Cython / no C-extension build
here — see "Honest limits"); the test file itself was verified to
parse (`python3 -m py_compile` clean, in both the fix worktree and the
verify worktree after applying the diff). CI must compile the Cython
and run the tests.

### Relationship to earlier reports

L965-C6 is a **new intake, new site** — no earlier row covers it. The
lane note records overlap `NONE` for C6, verified firsthand by this
worker against the neighbouring NULL-call rows:

- L928-C4 / L947-C3 (`Call.peer()` → `grpc_call_get_peer(NULL)`,
  rip_off `0x4f5e10`) is a *different sink* (different core function,
  different fault offset) and a *different fix location* (`peer()` has
  no guard either, but this diff does not touch it). Do not fold.
- L947-C4 / L928-C8 (`grpc_call_auth_context(NULL)`, rip_off
  `0x4f5ee0`, `security.pyx.pxi` helpers) is a different sink and a
  different fix location. Do not fold.
- L965-C5 (`maybe_save_server_trace_context` on a NULL call,
  rip_off `0x4f61d7`) is the *same fault offset family* (`0x4f61xx`
  in `cygrpc.so`) but a different function and fix site
  (`observability.pyx.pxi`); it folds into L947-C5, not into this PR.
- The same-sink triggers listed in the L965 note §2 (Q29 `Call().peer()`,
  A34/A35/A36 sync `peer*`/`auth_context`, M23E, A31B/S34/S35,
  N44B/N35/N36, O25, S33) are triggers of *other* rows' sinks, not of
  this one; none of them is fixed by this diff.

**Fold vs separate — evidence for the parent's filing-time decision
(this pack does NOT decide):** there is no other open row sharing this
fix site, so there is nothing to fold into. File L965-C6 as its own
standalone PR.

## What NOT to include

- Do NOT claim the fix is build-verified — it is not (see "Honest
  limits"); CI must compile the Cython and run the tests.
- Do NOT claim master-build live proof — all proof is wheel-only
  (see "Master-build re-test status").
- Do NOT claim `peer()` is fixed — it is not; `Call.peer()` on an empty
  Call still crashes (L928-C4 / L947-C3, rip_off `0x4f5e10`) and needs
  its own fix.
- Do NOT claim the internal `integrated_call` / `segregated_call`
  credentials path or the aio path was changed — they were not; the fix
  is in the public `Call.set_credentials` method only.
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.

## Dup screen

**RUN by the coordinator — 10 MCP `search_issues` queries — CLEAN.**
Recorded here exactly as reported to this worker; a fresh screen is
still owed immediately before filing per the PR-direct rule.

- Query totals: **181 / 10 / 17 / 220 / 13 / 0 / 9 / 0 / 0 / 2**.
- Closest hits checked: **#35944** and **#40142** — neither matches
  (`set_credentials` on an empty `Call` / `grpc_call_set_credentials`
  NULL dereference).
- PR-scoped query: totals **0 / 0 / 2** — no matching fix PR.
- No open issue or PR matching `Call.set_credentials` on an empty/invalid
  call, and no matching fix PR for `grpc_call_set_credentials(NULL)`.

## Master-build re-test status

**OWED — NOT DONE. All proof so far is wheel-only.** Every crash leg
(Q30B r1/r2) ran against the released grpcio 1.86.0 wheel in
`~/workspace/bounty-grpc/poc-venv`, not against a master build. Wheel
caveat R-L686-2 (parent-owned) applies: re-verification against a
master build is owed before filing, same as the L715/L777/L928/L947/
L959 families. This pack makes no master-build claim. The fix site
itself is pinned at hunt HEAD `507a9537` (source read firsthand) and is
byte-identical on fork master `47536d69`, so the diff applies cleanly
to both — but live confirmation that the unpatched master build crashes
the same way, and that the patched build raises `ValueError` instead,
is still owed.

## Live verification (this pack, 2026-12-05 ~23:0x PKT)

- Lane note read in full: L965 note (SHA `be005e1e...`, verified via
  `head -423 | sha256sum` — matches the note's own footer) §0/§1 C6,
  §5 mechanism note ("`Call.set_credentials` is the only `Call` method
  without the `is_valid` guard its siblings have"), §8 evidence list.
- Crash pin re-verified firsthand from the pin file
  (`lanes/L965/pins/Q30B-pin.txt`): `signo=11`, `si_addr=0x38`,
  `rip_off=0x4f61f0`, insn `0f b6 47 38`, `rdi=0x0`, first stack return
  `cygrpc.so +0xf795a`. Both round logs (`q30b_r1.log`, `q30b_r2.log`)
  show `Fatal Python error: Segmentation fault` at
  `poc_l965b.py:309` in `q30b` — the `cygrpc.Call().set_credentials(cc)`
  line. The lane's PoC uses a real `CallCredentials`
  (`grpc.metadata_call_credentials(...)._credentials`); the regression
  test uses the in-repo equivalent
  (`cygrpc.MetadataPluginCallCredentials`, already used in
  `cygrpc_test.py`).
- Fix site confirmed firsthand at HEAD `507a9537`:
  `call.pyx.pxi:69-74` `set_credentials` has no `is_valid` check, while
  `_start_batch` (`:24-25`) and `cancel` (`:55-56`) in the same file
  both raise the identical `ValueError`. The guard wording in the diff
  is copied verbatim from those siblings.
- Core behavior confirmed firsthand at HEAD `507a9537`:
  `src/core/call/security_context.cc:40-60` — `grpc_call_set_credentials`
  dereferences the call immediately (arena read, the `+0x38` fault) and
  returns `GRPC_CALL_ERROR_NOT_ON_SERVER` for a non-client call, which
  is what the positive-control test asserts
  (`cygrpc.CallError.not_on_server`, `records.pyx.pxi:84`).
- Internal paths checked firsthand and NOT changed:
  `channel.pyx.pxi:294` (`_call` calls `grpc_call_set_credentials`
  directly on a freshly created non-NULL call) and
  `aio/call.pyx.pxi:145` (same, direct core call) — neither goes through
  `Call.set_credentials`, so the fix cannot regress them.
- Byte-identity verified firsthand: `call.pyx.pxi` and
  `cygrpc_test.py` are SHA-identical between hunt HEAD `507a9537` and
  fork master `47536d69` before the edit (SHAs above; `call.pyx.pxi`
  also matches the L965 note footer SHA).
- Diff verified firsthand: generated from a real edit in worktree
  `worktrees/l965-c6` (detached HEAD `47536d69f6`); `git apply --check`
  CLEAN in pristine verify worktree `worktrees/l965-c6-verify` (same
  HEAD); applied files byte-identical to the worktree fix files;
  reverse-apply `--check` CLEAN, reversed, both files back to pristine
  SHAs, verify worktree clean. Only the 2 intended files are modified
  in the fix worktree (`git status --short`).

## Honest limits

- Wheel-only proof (R-L686-2): master-build re-test owed before filing.
- Tests not run in-sandbox: no Cython build here; `py_compile` clean
  only. CI must compile and run `cygrpc_test.py`.
- The positive-control test asserts `not_on_server` on a live
  server-side call because no Python-reachable client-side `cygrpc.Call`
  exists; it proves the guard passes live calls through, not that
  client-side credential-setting returns `ok` (that path is exercised
  by `integrated_call`/`segregated_call` with credentials, which bypass
  `Call.set_credentials` entirely).
- Severity is HIGH as a deterministic local process-kill (SIGSEGV),
  not a memory-corruption or remote-exploitable finding; no fund loss,
  no data disclosure observed.
