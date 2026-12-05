# PR PACK — L947-C5: NULL-call guard in `maybe_save_server_trace_context()` (HIGH)

**Status: VERIFIED (wheel-only live proof), PR-READY pending master-build re-test.
Parent opens the PR (this worker did no push/file/comment anywhere).**

- Candidate: L947-C5 (lane L947, note
  `lanes/L947/L947-rce-python-cext-2-NOTE.md`, note SHA256
  `9b2fe2b9954d7ab876e34add79c5783332a5a5c2b0daac454ce8d78b8e120383`,
  verified firsthand in this pack run).
- Upstream master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`;
  fork master: `47536d69f640e3cab2fd79eb67800537db9cb51c`.
  Both touched files are byte-identical between hunt HEAD and fork master
  (verified firsthand via `git diff 507a9537 47536d69 -- <path>`, empty).
- Severity: HIGH (deterministic SIGSEGV, reproduced in two fresh
  subprocesses).

## Proposed PR title

`[Python] Guard maybe_save_server_trace_context() against a NULL call`

## Proposed PR body (paste-ready, professional)

### Issue

`maybe_save_server_trace_context()` in
`src/python/grpcio/grpc/_cython/_cygrpc/observability.pyx.pxi` passes
`event.call.c_call` straight to `_get_call_tracer()` →
`grpc_call_tracer_get()` with no NULL check. A `RequestCallEvent` holding
an empty `Call()` — whose `__cinit__` sets `c_call = NULL`
(`call.pyx.pxi`) — therefore segfaults as soon as a tracing-enabled
observability plugin is installed: core's `grpc_call_tracer_get()`
(`src/core/lib/surface/call.cc`) calls `grpc_call_get_arena(NULL)`,
which dereferences the NULL call (`mov rax,[rdi+0x18]`, fault address
`0x18`).

The trigger is reachable from Python: the plugin is installable via
`grpc._observability.observability_init`, and `RequestCallEvent` is
directly constructible with an empty `Call()`. The function is on the
real server path too — `install_context_from_request_call_event()` in
`_hooks.pyx.pxi` calls it for every incoming RPC
(`grpc/_server.py:783,811`) — so any event whose call was never
populated (or was already torn down) crashes the server process while
tracing is on.

### Root cause

Missing NULL guard on `event.call.c_call` before the
`grpc_call_tracer_get()` call in `maybe_save_server_trace_context()`.
A second, adjacent NULL dereference exists on the same path: even for a
live call, `grpc_call_tracer_get()` returns the arena's `CallSpan`
context, which is NULL when no server call tracer is attached, and the
code then calls `server_call_tracer.TraceId()` on that NULL pointer.
Both are fixed by early returns below.

### Impact

Deterministic denial of service: a tracing-enabled Python gRPC server
crashes with SIGSEGV (exit code -11) when
`maybe_save_server_trace_context()` is invoked on an event with a NULL
call. No attacker-controlled network input is required beyond the
conditions above; the crash is in-process and takes the whole server
down. Precondition: an observability plugin with tracing enabled is
installed (the default `grpc-observability` setup path).

### Reproduction

Live-verified on the released grpcio 1.86.0 wheel
(`~/workspace/bounty-grpc/poc-venv`, `grpc.__version__ == 1.86.0`),
loopback only, each leg run twice in fresh subprocesses
(`poc_l947.py` leg O1, `run_l947.py` runner):

```python
import grpc
from grpc import _observability
from grpc._cython import cygrpc

class StubPlugin(_observability.ObservabilityPlugin):
    def create_client_call_tracer(self, method, target):
        return None
    def save_trace_context(self, trace_id, span_id, is_sampled):
        pass
    def create_server_call_tracer_factory(self, xds=False):
        return None
    def record_rpc_latency(self, method, target, rpc_latency, status):
        pass

p = StubPlugin()
p.set_tracing(True)
_observability.observability_init(p)
try:
    ev = cygrpc.RequestCallEvent(0, False, None, cygrpc.Call(),
                                 cygrpc.CallDetails(), ())
    cygrpc.maybe_save_server_trace_context(ev)
finally:
    _observability.observability_deinit()
```

Observed: `rc=-11` (SIGSEGV) in both rounds (r1 = r2). Pin
(`lanes/L947/pins/O1.txt`, ptrace): `si_addr=0x18`,
`rip_off=0x4f61d7` in `cygrpc.cpython-312-x86_64-linux-gnu.so`,
instruction bytes `48 8b 47 18 48 8b 44 d0 38`
(`mov rax,[rdi+0x18]` — NULL + 0x18, matching the
`grpc_call_get_arena(NULL)` dereference).

Control O2 (identical forged event, tracing OFF): `rc=0` ×2 — the
existing early return guards it; the crash needs tracing enabled.

**Master-build re-test: OWED.** All proof so far is wheel-only
(wheel caveat R-L686-2). No master-build re-test has been run for this
finding; do NOT claim master proof. The fix must be re-proven against a
master build (run leg O1 against a locally built server/cygrpc) before
or immediately after filing.

### Fix

`src/python/grpcio/grpc/_cython/_cygrpc/observability.pyx.pxi`,
`maybe_save_server_trace_context()` (lines 43–51 after the fix): return
early — with no trace context to save — when the event's call is NULL,
and when the call carries no server call tracer:

```cython
    # A RequestCallEvent may hold an empty Call() whose c_call is NULL
    # (Call.__cinit__ sets c_call = NULL). Passing it to
    # grpc_call_tracer_get() dereferences the NULL call in core
    # (grpc_call_get_arena) and segfaults, so there is no trace context
    # to save for such an event.
    if event.call is None or event.call.c_call == NULL:
      return
    server_call_tracer = static_cast['ServerCallTracerInterface*'](_get_call_tracer(event.call.c_call))
    # A live call may still carry no server call tracer; dereferencing
    # the NULL tracer below would segfault the same way.
    if server_call_tracer == NULL:
      return
```

Fail-closed (silent no-op, same as the existing tracing-disabled early
return): an event with no call has no trace context to propagate, and
the server's request handling continues unaffected. No behaviour change
for valid calls with a tracer attached.

### Tests

New regression test in
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest.test_maybe_save_server_trace_context_null_call`):
installs a stub `ObservabilityPlugin` with tracing on, builds the same
forged `RequestCallEvent` holding an empty `Call()`, and calls
`cygrpc.maybe_save_server_trace_context(event)` — it must return
cleanly. A regression here crashes the test runner rather than failing
the test. Placed next to the existing NULL-guard precedent
`test_next_call_event_after_close` in the same file.

Verification performed by this worker (no C-extension build required
or performed):

- Test file parses: `python3 -c "import ast; ast.parse(...)"` — OK.
- Cython check of the patched fragment: standalone `cython -3 --cplus`
  on the fragment fails identically for the fixed and the original file
  (pre-existing context errors only — `RequestCallEvent` /
  `grpc_call` types live in the full `_cygrpc` module, not the
  fragment), with no new error class introduced by the edit.
- Typed-context check: the exact guard constructs were compiled with
  Cython 3.3.2 against stub declarations mirroring the real ones
  (`RequestCallEvent.call` is `cdef readonly Call call`,
  `Call.c_call` is `cdef grpc_call *c_call`, verified at HEAD) —
  Cython codegen exit 0, generated C++ `g++ -fsyntax-only` exit 0,
  guard emitted as a direct `c_call == NULL` pointer comparison.
- Diff applies cleanly to a pristine fork-master checkout
  (`git apply --check` clean, apply OK, `git apply --check -R` clean,
  reverse-apply OK — verified firsthand on a fresh worktree).
- The regression test itself cannot execute without building cygrpc
  from source; it must be run by CI / the master-build re-test leg.

### Relationship to earlier reports

**Distinct fix site — no shared fix with any filed or packed finding.**
The sink is `grpc_call_tracer_get(NULL)` via
`maybe_save_server_trace_context()` in `observability.pyx.pxi`. The
closest neighbours differ:

- L947-C3 (aio `_ServicerContext.peer()`) and L928-C4 share the
  `grpc_call_get_peer(NULL)` sink (rip_off `0x4f5e10`) — different
  function, different core call.
- L947-C4 / L928-C8 share the `grpc_call_auth_context(NULL)` sink
  (rip_off `0x4f5ee0`) — different function, different core call.
- R-L928-4 / L715-C3 is the `server_call_tracer_factory` pointer at
  server creation — same observability area, different entry point and
  different dereference.
- No other filed or packed PR touches `maybe_save_server_trace_context`
  or `observability.pyx.pxi`.

### Dup screen

Fresh screen run by the coordinator 2026-12-05 ~22:2x PKT
(10 MCP `search_issues` queries) — **CLEAN**:

- C5 query total: 9. Closest hits, all non-matching:
  - #31360 (closed) — "Calling TryCancel of ServerContext causes
    Segment fault" — `TryCancel`, different method.
  - #31123 (closed) — crash on client when server shut down —
    different trigger.
  - #36639 (open) — OpenTelemetry tracing context — a feature request,
    not a crash report.
- PR-scoped query total: 7 — our own open PRs #44112, #44115, #44110
  (different fix sites) + closed #42247, #20805 — no matching fix PR.

No existing issue or PR covers a NULL-call crash in
`maybe_save_server_trace_context()` / `grpc_call_tracer_get()`.

## Diff

`diffs/l947-c5.diff` — SHA256
`b853c4f807493412d129704f6057457fccf22da6f8e79c51e484a662f206ce06`
— 2 files changed, +50/−0:

- `src/python/grpcio/grpc/_cython/_cygrpc/observability.pyx.pxi` (+11/−0)
- `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py` (+39/−0)

Generated from a real file edit in a worktree checked out from fork
master `47536d69` (`/tmp/l947c5-wt`); `git apply --check` clean and
reverse-apply OK against a pristine fork-master checkout (verified
firsthand).

## Master-build re-test status

**OWED — not done.** All live proof is wheel-only (grpcio 1.86.0,
wheel caveat R-L686-2). The O1 leg must be re-run against a master
build before the PR is treated as fully proven; the regression test
must likewise be executed by CI / the master-build leg.
