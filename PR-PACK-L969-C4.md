# PR Pack — L969-C4 (garbage client-call-tracer capsule → SIGSEGV on call completion)

**Finding:** L969-C4 (HIGH), live-verified on the released grpcio 1.86.0
wheel (loopback/UDS only).
**Fix:** trust-boundary documentation + fail-fast NULL check at the
`_set_call_tracer` gate (`observability.pyx.pxi`), plus a guard test
pinning the capsule-name validation boundary (`cygrpc_test.py`).
**Diff:** `diffs/l969-c4.diff` — 3 files, +134/−1, SHA256
`c683e03286a3892800a4447474bd85b180c6a891ba6b91bbeedbd80091f74518`.
**Worktree:** `grpc/pr-work/l969-c4` (detached HEAD, fork master
`47536d69f6`).
**Status:** pack + diff on disk only. No PR/issue opened, nothing pushed,
nothing deleted, no crons created. Master-build re-test OWED (see §9).

**Read this first — honest scope of this diff.** This diff does NOT fix
the K69b crash itself (a capsule with the right name wrapping a garbage
non-NULL pointer). No pointer-value validation is possible at this layer,
and §2 proves that from the code rather than asserting it: the evil
capsule is byte-for-byte indistinguishable from a legitimate one except
for the pointer value, and the only in-tree producer of legitimate
capsules uses the same name and the same NULL destructor. What this diff
does is (a) document the trust boundary the interface already has but
never states (plugin = trusted code, factory-created capsules only),
(b) fail fast on the one pointer value that IS checkable (NULL), and
(c) pin the name-only validation boundary with a guard test. A complete
fix for arbitrary-pointer plugins needs an interface redesign (e.g. the
tracer object created by core/factory code instead of handed in as a raw
pointer) — that is a maintainer decision, not a one-diff fix. The
parent/coordinator decides whether to file this hardening PR as-is or
hold it for that redesign. Nothing in this pack overstates what the
diff achieves.

Pins: upstream master HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`;
fork master `47536d69f640e3cab2fd79eb67800537db9cb51c`. All three changed
files are byte-identical between hunt HEAD `507a9537` and fork master
`47536d69` before the fix (verified firsthand this turn; pre-fix SHAs in
§10).

Evidence source: `lanes/L969/L969-rce-python-cext-5-NOTE.md`, note SHA
`1d5fa1a49b75f50a27f731f20bfe1f0a5effa5eb0f384646c90ace776f124f98`
(body lines 1–546), verdict VERIFIED HIGH, §1 C4 + §5 mechanism note
+ §6 R-L969-3.

## 1. Issue

### L969-C4 — observability plugin returning a garbage client-call-tracer capsule → SIGSEGV on call completion (HIGH)

- Trigger: an `ObservabilityPlugin` subclass (registered via
  `observability_init` / `set_plugin`, `observability_enabled=True`)
  whose `create_client_call_tracer()` returns a PyCapsule named
  `client_call_tracer` wrapping `id(b"not-a-tracer")` — the address of
  a bytes object, not a `ClientCallTracerInterface*`. A live aio
  round-trip to a UDS server then segfaults when the call completes.
- Leg K69b (`poc_l969b.py`, live aio round-trip to a UDS server):
  **rc=-11 (SIGSEGV) ×2**. Pin: si_addr=0x13, rip_off `0x152f93`,
  insn `ff 50 10` (`call *[rax+0x10]` — virtual call through the
  garbage tracer pointer), cygrpc ret chain `+0xb8a30`, `+0x6cef02`,
  `+0x153369`. The plugin-invocation marker prints
  (`PLUGIN create_client_call_tracer called`), then the process dies
  during the round-trip.
- Discriminator (honest limits): K69 — the same evil plugin, but the
  `_AioCall` never completes (dead target, no server) — **rc=0 ×2**
  with the marker printed. The garbage pointer is STORED but never
  dereferenced when the call never completes. The crash needs a
  completing call. The exact tracer method invoked on completion is
  unpinned (R-L969-3).
- Trust-boundary precondition (honest, load-bearing): this needs an
  attacker-controlled observability plugin object registered via
  `observability_init` / `set_plugin` — app-supplied, not a default.
  The plugin interface is documented as semi-private / gRPC-team-only
  (`ObservabilityPlugin` docstring, `_observability.py`), but nothing
  enforces that, and any Python code in the process can register a
  plugin and return an arbitrary capsule. Severity is HIGH for the
  crash itself (deterministic SIGSEGV in core via a documented plugin
  interface that performs no pointer validation).

## 2. Root cause

`_set_call_tracer` (`src/python/grpcio/grpc/_cython/_cygrpc/observability.pyx.pxi:51-53`
at HEAD `507a9537`) does:

```cython
cdef void _set_call_tracer(grpc_call* call, void* capsule_ptr):
  cdef ClientCallTracerInterface* call_tracer = <ClientCallTracerInterface*>capsule_ptr
  grpc_call_tracer_set_and_manage(call, call_tracer)
```

Both call sites hand it whatever the plugin returned, after only a
capsule-NAME check:

- Sync: `channel.pyx.pxi:87-97`
  (`_CallState.maybe_set_client_call_tracer_on_call`) —
  `capsule_ptr = cpython.PyCapsule_GetPointer(capsule, CLIENT_CALL_TRACER)`
  then `_set_call_tracer(self.c_call, capsule_ptr)`.
- Aio: `aio/call.pyx.pxi:156-168`
  (`_AioCall._maybe_set_client_call_tracer_on_call`) — same unwrap,
  then `_set_call_tracer(self.call, capsule_ptr)`.

`PyCapsule_GetPointer` checks only the capsule NAME. Core then stores
the pointer (`grpc_call_tracer_set_and_manage`, `src/core/lib/surface/call.cc:562-570`:
`arena->ManagedNew<ClientCallTracerWrapper>(tracer)` — the arena takes
ownership via a `unique_ptr` in the wrapper — plus
`WrapClientCallTracer(tracer, arena)`) and virtual-calls through it
when the call completes (`call *[rax+0x10]`, rip_off `0x152f93`).

### Why pointer validation is impossible at this layer (verified firsthand this turn)

Each candidate check was tested against the code and rejected:

- **Capsule name:** already enforced by `PyCapsule_GetPointer` — and
  the evil capsule passes it, because the lane built it with exactly
  the right name (`PyCapsule_New(ptr, b"client_call_tracer", None)`).
  Name-only authentication is all the capsule mechanism provides, by
  design.
- **Capsule destructor as a provenance tag:** the ONLY in-tree producer
  of legitimate capsules,
  `_cyobservability.create_client_call_tracer`
  (`src/python/grpcio_observability/grpc_observability/_cyobservability.pyx:119-146`),
  creates them with `PyCapsule_New(call_tracer, CLIENT_CALL_TRACER, NULL)` —
  a NULL destructor, byte-identical to the evil capsule's. A
  "require a non-NULL destructor" check would reject every legitimate
  tracer. A "require this exact destructor" check is also impossible:
  the destructor function pointer lives in the separate
  `grpc_observability` extension module (not visible to cygrpc), and
  against the stated threat model (arbitrary Python code in the
  process, with ctypes) any marker is forgeable anyway — the attacker
  can pass any destructor pointer to `PyCapsule_New`.
- **Vtable validation:** `ClientCallTracerInterface`
  (`src/core/telemetry/call_tracer.h:195`) carries no magic, version,
  or type tag; the only in-tree implementation
  (`PythonOpenCensusCallTracer`) has no exported vtable symbol cygrpc
  could compare against. A vtable allowlist would hard-code one
  implementation's address and break every other legitimate producer.
- **NULL check:** the one checkable value — and core already tolerates
  it (`WrapClientCallTracer` returns `nullptr` for a NULL interface,
  `call_tracer.h:472-475`), so a NULL capsule today silently installs
  no tracer rather than crashing. The NULL face is additionally
  unreachable through the public PyCapsule API: `PyCapsule_New` and
  `PyCapsule_SetPointer` both reject a NULL pointer with ValueError
  (verified firsthand on the wheel's Python this turn). The NULL check
  in §5 therefore guards only the raw-memory-forgery face, not any
  plugin constructible through the public API — it is fail-fast
  defense-in-depth, not the K69b fix.
- **Registry / allowlist of created tracers:** no registry exists;
  tracers are created by plugin-side C++ code (a separate shared
  object, per the `grpc_call_tracer_set_and_manage` doc comment in
  `src/core/lib/surface/call.h:316-324`), not by core, so core cannot
  enumerate them either.

Consequence: as designed, this interface is a raw-pointer escape hatch
whose only authentication is the capsule name. Any fix that genuinely
stops a garbage non-NULL pointer must change the interface (tracer
created by core/factory code, not handed in as a raw pointer) — a
maintainer decision outside this diff.

## 3. Impact

- **L969-C4:** deterministic process crash (SIGSEGV, virtual call
  through a garbage vtable pointer) from a hostile observability
  plugin on an ordinary completing aio call, rc=-11 ×2. Severity HIGH
  for the crash itself.
- Precondition (stated plainly, not buried): the attacker must get a
  plugin object registered in the process (`observability_init` /
  `set_plugin`). That is app-supplied plugin code, not a default and
  not remotely reachable without a foothold in the process. Local-process
  crash only (loopback/UDS only in the proof); no network attacker
  without a foothold in the process is claimed. Threat model (same as
  L708/L715/L777/L928/L947/L959/L965/L969): Python code in the process
  calls the importable `grpc._cython.cygrpc` entry points (here: the
  plugin registration surface) with attacker-influenced objects.
- This diff hardens the boundary and documents the contract; it does
  NOT remove the crash for a garbage non-NULL pointer (§2, §5).

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in `~/workspace/bounty-grpc/poc-venv`
(`grpc.__version__ == 1.86.0`). Harness: `lanes/L969/poc_l969b.py`
(K69b) + runner ×2.

```sh
cd ~/workspace/bounty-grpc/lanes/L969
V=~/workspace/bounty-grpc/poc-venv/bin/python

# C4 — evil tracer plugin + live round-trip (K69b), run twice:
$V poc_l969b.py K69b       # rc=139 (SIGSEGV) ×2
$V poc_l969b.py K69b       # rc=139 again
```

Observed pins (lane):

| Leg | Command | Observed |
|-----|---------|----------|
| K69b (C4) | `poc_l969b.py K69b` | rc=139 ×2, si_addr=0x13, rip_off `0x152f93`, insn `ff 50 10`, cygrpc rets `+0xb8a30`, `+0x6cef02`, `+0x153369` |
| K69 (discriminator) | `poc_l969b.py K69` | rc=0 ×2, marker printed, call never completes |

K69b's exact trigger (from `poc_l969b.py`, function `k69b`): an
`EvilPlugin(_observability.ObservabilityPlugin)` with
`tracing_enabled`/`stats_enabled` True whose `create_client_call_tracer`
returns `ctypes.pythonapi.PyCapsule_New(ctypes.c_void_p(id(b"not-a-tracer")),
b"client_call_tracer", None)`; registered via `_observability.set_plugin`;
live aio round-trip to a UDS server.

## 5. Fix

Three changes, one gate function + docs + one guard test. The fix shape
chosen is **trust-boundary documentation + fail-fast at the last
Python-side gate** — the shape the code supports (§2). Pointer
validation and vtable validation were considered and rejected with the
evidence in §2.

### (a) Fail-fast NULL check in `_set_call_tracer` (`observability.pyx.pxi`)

File: `src/python/grpcio/grpc/_cython/_cygrpc/observability.pyx.pxi`,
function `_set_call_tracer` (lines 51–67 after the fix).

```diff
-cdef void _set_call_tracer(grpc_call* call, void* capsule_ptr):
+cdef void _set_call_tracer(grpc_call* call, void* capsule_ptr) except *:
+  if capsule_ptr == NULL:
+    # A capsule wrapping a NULL pointer carries no tracer object at all.
+    # Core would silently install no tracer for it (WrapClientCallTracer
+    # returns nullptr), so fail loudly here instead: a plugin returning a
+    # NULL-pointer capsule is broken, and diagnosing that at call-creation
+    # time beats silently losing all tracing for the call. This is the
+    # only pointer-value check this layer can perform: a non-NULL pointer
+    # cannot be validated (see the trust-boundary note in
+    # grpc/_observability.py) — the capsule name is the only provenance
+    # cygrpc can check, and PyCapsule_GetPointer already enforces it.
+    raise ValueError(
+        "client_call_tracer capsule wraps a NULL pointer; "
+        "the observability plugin must return a capsule created by the "
+        "grpc_observability factory wrapping a live ClientCallTracer")
   cdef ClientCallTracerInterface* call_tracer = <ClientCallTracerInterface*>capsule_ptr
   grpc_call_tracer_set_and_manage(call, call_tracer)
```

Notes:

- `except *` added so the `ValueError` propagates to the callers
  (previously the function had no exception specification). Behaviour
  split, deliberate and matching the existing call-site contracts:
  the sync path (`channel.pyx.pxi`, `except *`) propagates the
  `ValueError` out of call creation (fail-fast); the aio path
  (`aio/call.pyx.pxi`, `try/except Exception` + `_LOGGER.exception`)
  logs it and the call proceeds without a tracer.
- The legitimate factory can never trip this: `CreateClientCallTracer`
  builds the tracer with `new` (throws on failure, never returns
  NULL), and the public PyCapsule API cannot produce a NULL-pointer
  capsule at all (§2). Zero behaviour change for legitimate plugins.
- Deliberately NOT changed: the two call sites' unwrap logic —
  `PyCapsule_GetPointer` already performs the name/type check, and an
  extra `PyCapsule_IsValid` call would be redundant. The sync/aio
  error-handling split is also left as-is (not this finding).

### (b) Trust-boundary documentation (`_observability.py`)

File: `src/python/grpcio/grpc/_observability.py` (+15 lines of docs,
no code change).

- `ObservabilityPlugin` class docstring: a "Trust boundary" paragraph
  stating the plugin is trusted code with full process privilege; the
  capsule MUST be factory-created wrapping a live
  `ClientCallTracerInterface` (same for the server factory capsule);
  cygrpc validates ONLY the capsule name; any other pointer is
  undefined behaviour that segfaults the process on call completion;
  no safe pointer check exists at this layer.
- `create_client_call_tracer` docstring: the MUST + the crash
  consequence + the NULL-face behaviour (ValueError on the sync path,
  logged-and-skipped on the aio path).
- `create_server_call_tracer_factory` docstring: the same boundary
  note — the server-factory capsule has the identical raw-pointer hole
  (sibling of this finding; not live-probed in L969, see §7).

### (c) Guard test (`cygrpc_test.py`)

File: `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`, already registered in `tests/tests.json` — no new
test files, no BUILD/tests.json changes needed). One new test +
helper (§6).

Deliberately NOT changed:

- `src/core/*` — no core change can validate an arbitrary pointer
  either (§2); the deref site (virtual dispatch in core's tracer
  wrapper) cannot be hardened from the Python layer or from core
  without a registry that does not exist.
- `src/python/grpcio_observability/*` — no change needed: the factory
  already creates capsules correctly (NULL destructor is correct —
  core owns the tracer via the arena; a deleting destructor would
  double-free). Changing the factory's destructor to a "tag" was
  considered and rejected: cygrpc cannot see the marker across
  extension modules, and it is forgeable via ctypes anyway (§2).

## 6. Tests

One guard test in the repo's existing test file
`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
(`TypeSmokeTest`).

### `test_wrong_name_client_call_tracer_capsule_raises` (guard, not a crash repro)

- Helper `_WrongNameCallTracerPlugin`: an `ObservabilityPlugin`
  subclass (tracing + stats enabled) whose `create_client_call_tracer`
  returns a capsule named `not_a_tracer` wrapping a live bytes-object
  address. The pointer is never dereferenced: `PyCapsule_GetPointer`
  must reject the capsule on its name before `_set_call_tracer` is
  reached.
- Asserts `channel.integrated_call(...)` raises `ValueError`
  ("incorrect name") — the sync path propagates the `GetPointer`
  error out of call creation.
- Honest limits, stated in the test docstring: this pins the
  name-only validation boundary and PASSES pre-fix too (the name
  check is pre-existing behaviour) — it is a guard, not a proof of
  the fix. The K69b garbage-pointer face has NO runnable reproducer:
  it aborts the test runner rather than failing a test, and no
  pointer-value check at this layer can detect it. No NULL-face test
  is included either: a NULL-pointer capsule cannot be built through
  the public PyCapsule API at all (§2), so the §5a check has no
  constructible test input short of raw capsule-struct surgery, which
  is too fragile for the repo's test suite.

### Test validation done this turn (no C-extension build)

- `python3 -m py_compile` on both changed `.py` files: OK.
- Import check against the 1.86.0 wheel (`poc-venv` python, stub
  `tests.*` package loader because `tests/__init__.py` needs the
  `coverage` module, absent from `poc-venv` — a pre-existing
  environment quirk, not a problem with this file; the repo's own
  runner provides it): the module imports cleanly; the new test
  method and helper exist; the helper returns a capsule under the
  wrong name wrapping a live address.
- Guard test run against the UNPATCHED wheel (gate checked first:
  comm-aware match for `_model*.py` processes clear; loopback-only,
  no server, 0.2 s): **PASS** (0 failures, 0 errors, process
  survived) — expected, since the name check it pins is pre-existing
  behaviour. This also proves the harness path (plugin registered →
  `integrated_call` → tracer set attempted) works end to end.
- The `.pyx` change is a NULL comparison + a `raise ValueError` plus
  comment lines, matching the `except *` idiom already used by every
  neighbouring `cdef void` function in the file; no Cython toolchain
  is installed in this sandbox (`import Cython` fails in both
  `poc-venv` and system python3), so no Cython parse was possible
  here. No build of the C extension was attempted (per task scope).

## 7. Relationship to earlier reports

- **L947/L959 observability legs (O04/O05B):** covered the
  server-factory capsule NAME validation (`PyCapsule_GetPointer`
  errors) — the same name-only boundary, one level up. This pack
  documents that boundary and pins it with a guard test; it does not
  re-fix the name check.
- **Server-factory sibling (same hole, NOT live-probed):**
  `get_server_call_tracer_factory_address` (`observability.pyx.pxi:24-30`)
  returns the factory pointer as an `int`, which is handed to core
  with the same name-only check. The §5b doc note covers it, but no
  live crash leg exists for a garbage factory capsule — that face is
  unprobed, not claimed fixed, and not part of this finding.
- **#37329 / #37333 / #37334 (closed):** "Fix Segfault caused by
  CallTracer method lifetime issue" — a use-after-free INSIDE the
  legitimate `PythonOpenCensusCallTracer::RecordEnd` (`string_view`
  → `std::string` fix). Distinct mechanism (legit tracer, lifetime
  bug) from L969-C4 (garbage pointer from the plugin). Not a dup (§8).
- **#37460 / #37478 / #37479 (closed):** "Manage call tracer life
  cycle use call arena" — the change that introduced
  `grpc_call_tracer_set_and_manage`. Historical; not a competing fix.
- **Unprobed neighbour (residual, not in this diff):** if
  `grpc_channel_create_call` fails and returns NULL, the sync path
  still calls `maybe_set_client_call_tracer_on_call` → `_set_call_tracer(NULL, ...)`
  → `grpc_call_get_arena(NULL)`. L969 did not probe a NULL-call face
  on this path; it is NOT claimed here and NOT fixed by this diff.
- **No fold question:** this diff touches files no other open pack
  touches for this site (`observability.pyx.pxi`,
  `_observability.py`); it stands alone. The parent decides
  file-as-hardening-PR vs hold-for-redesign (§5 header).

## 8. Dup screen (fresh GitHub API, this turn, 2026-12-05 ~23:5x PKT)

Fresh unauthenticated `api.github.com/search/issues` screen run by
this worker (script `dup_l969_c4.py`, raw JSON saved under
`dup-screens/2026-12-05/l969c4-*.json`). Verdict: **CLEAN for C4.**

Upstream totals **1/2/3/3/8/2**:

| Query | Total | Notable hits (all distinct) |
|---|---|---|
| observability plugin client_call_tracer segfault | 1 | #41573 (closed) — aio observability support, feature |
| "create_client_call_tracer" crash | 2 | #43098, #43079 (open) — aio observability global-lock blocking, not a crash |
| "client_call_tracer" capsule | 3 | #43079, #41573, #32974 (closed) — initial O11Y implementation |
| grpc_call_tracer_set_and_manage | 3 | #37460/#37478/#37479 (closed) — arena-lifetime change, historical |
| python observability tracer segfault call | 8 | #44115 (open, ours — POINTER channel-args validation, different site), #37329/#37333/#37334 (closed — legit-tracer lifetime bug, §7), #37460/#37478/#37479 |
| "ObservabilityPlugin" crash | 2 | #43098, #43079 (lock blocking) |

- **#37329 verified firsthand from its body this turn:** segfault in
  `PythonOpenCensusCallTracer::RecordEnd` from a `string_view`
  use-after-free inside the legitimate tracer — distinct from C4's
  garbage plugin pointer. Not a dup.
- **#44115 (ours, open):** "[python] Reject non-vtable `__int__`
  values for POINTER channel args" — channel-args validation, a
  different fix site from the tracer capsule. Not a dup.
- **Our own open PRs: 52 total, all 52 scanned** (per_page=100
  re-fetch, `l969c4-own-open-prs-full.json`): **NONE** mentions
  tracer / observability / capsule / plugin. Our own open issues: 3
  (#44099, #44129, #44130) — none matching.
- No open upstream issue or PR matches the garbage-tracer-capsule
  trigger; no already-filed PR of ours covers this fix site.

## 9. Master-build re-test status — OWED

- **OWED, not done.** All proof so far (lane + this turn's guard-test
  run) is on the released grpcio 1.86.0 wheel, not on a master build
  (wheel caveat R-L686-2, parent-owned). C4 has no master-build proof.
- No master proof is claimed anywhere in this pack. The guard test in
  §6 is the vehicle for that re-test once a master build exists (it
  must pass post-fix; the K69b crash itself can only be re-tested by
  re-running lane leg K69b against the master build, pre- and
  post-fix — post-fix it is EXPECTED TO STILL CRASH, since this diff
  does not fix the garbage-pointer face; see §5 header).
- The exact tracer method invoked on completion is unpinned (R-L969-3).

## 10. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L969-C4.md` (this file).
- **Diff:** `diffs/l969-c4.diff` — 201 lines, 3 files, **+134/−1**,
  SHA256 `c683e03286a3892800a4447474bd85b180c6a891ba6b91bbeedbd80091f74518`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/observability.pyx.pxi` (+15/−1; NULL fail-fast, lines 51–67) — fixed SHA256
    `16d6551b7d4a8768fd9acbee9558a2298ce7c991ebfc9e1742d50db84ff87bcf`
    (pre-fix `eceb3b59858ded1f6f8b15c47e46e9f5650ee97a69875130a86f5ad81f540ee6`).
  - `src/python/grpcio/grpc/_observability.py` (+31/−0; trust-boundary docs) — fixed SHA256
    `8ace4c74a923b2bc74b4c34411f5ddeea53b88b41a33a8e663e34f0bd173590f`
    (pre-fix `b6d14c68e796f6fa6d3f02dc21c1b2b575e8e6e2f4df05577c9f7c50aa0826ec`).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (+88/−0; guard test + helper) — fixed SHA256
    `7f7a481715fe014bcf1749451e877a17fbe2878f059f1b30d0d88dff092b1324`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** all three changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix.
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree `grpc/pr-work/l969-c4-verify`, removed afterwards):
  `git apply --check` CLEAN; `git apply` OK and all three resulting
  files BYTE-IDENTICAL to the fixed worktree files (`cmp` via SHA256);
  `git apply -R --check` CLEAN; reverse apply OK and the tree returned
  to clean (0 diff lines). Re-run after the final docstring tweak —
  same result.
- **Worktree:** `grpc/pr-work/l969-c4` (detached HEAD fork master
  `47536d69f6`, only the 3 fix files modified; sparse-checkout extended
  with `src/python/grpcio/grpc/_cython/_cygrpc`,
  `src/python/grpcio/grpc/_observability.py`, and
  `src/python/grpcio_tests/tests/unit/_cython`).
- **Dup screen verified firsthand this turn:** upstream totals
  1/2/3/3/8/2; own open PRs 52 (all scanned, none matching); own open
  issues 3 (none matching). #37329 read firsthand — distinct
  legit-tracer lifetime bug. CLEAN.
- **Rules observed:** no PR/issue opened, pushed, or commented on; no
  `git push` of any kind; no crons/schedules; no files deleted; no
  credentials touched; no environment variables printed. House rules
  in `grpc/AGENTS.md` read — C++-oriented, no conflict with this
  Python/Cython + docs change (no new BUILD files, no protobuf
  dependency).
