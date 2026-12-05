# PR PACK — L777-C1 (HIGH): hostile `grpc.xds_resource_name_generator` + `grpc.server(xds=True)` → SIGSEGV at server creation

**Status: LIVE-VERIFIED, PACK-READY — the git-correct diff is NOT built.**
The coordinator session cannot do git/build/import work on the repo checkout
(system execution-risk notice), so no worktree, no `git apply --check`, no
reverse-apply and no byte-identity check could be performed by the
coordinator. **The parent must build the diff** (same route as the #44115
diff) before filing. What this pack DOES contain, verified firsthand by the
coordinator: the live evidence (from the lane note, re-verified in batch 250),
the exact fix site, the proposed fix text, the regression-test list, the fresh
GitHub API dup screen (CLEAN, re-run for this pack), and the paste-ready PR
body. Do NOT file on the proposed fix text alone.

- Candidate: L777-C1 (lane L777, note
  `lanes/L777/NOTE-L777-python-cygrpc-10.md`, body SHA256 `e1405b2f…`, 488
  lines, High). Findings row in GRPC.xlsx: **1007**. Status: "Verified —
  live (PR pending)".
- Live verification (L777, re-verified firsthand by the coordinator in batch
  250): `poc_l777.py` / `run_l777.py`, fresh subprocess per test, r1 = r2;
  model `check_l777.py` **362/362 PASS ×2, byte-identical logs**. Crash leg
  **A13 rc=-11 ×2** (fresh processes), ptrace pin: si_addr=0xdeadbef7,
  rip_off 0x63fb62, `lock addq $0x1,0x8(%rax)` — `XdsResourceNameGenerator::Ref()`.
  Controls A14 (int 123) / A15 (absent) rc=0. Live runtime: released grpcio
  1.86.0 wheel, UDS + TCP-loopback only, no remote target.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are
  at that HEAD.
- **Wheel caveat (R-L686-2, parent-owned):** the crash is live on the 1.86.0
  wheel, not on a master build. Re-verification against a master build is
  owed before filing (same caveat as the L715 family, which was filed on the
  same basis).

## Issue

`grpc.server(..., xds=True)` accepts an arbitrary channel-arg value for the
key `grpc.xds_resource_name_generator` and passes it to core as a POINTER.
Core dereferences it unconditionally in
`grpc_server_config_fetcher_xds_create` when building the xDS server config
fetcher. Any Python object with `__int__` returning an attacker-chosen
address (e.g. `0xdeadbeef`) crashes the server process with SIGSEGV at
server creation — no ADS traffic, no live xDS server, and no call are needed.

## Root cause (pinned at HEAD 507a9537)

- `_ChannelArg.c` (`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:39-62`):
  a value with `__int__` becomes `GRPC_ARG_POINTER` with `default_vtable`
  and address `<void*>(<uintptr_t>int(value))`. It is the ONLY place a
  Python channel-arg value becomes a C pointer.
- `xds_server_config_fetcher.cc:1366` (`grpc_server_config_fetcher_xds_create`):
  `channel_args.GetObjectRef<XdsResourceNameGenerator>()` → `Ref()` on the
  hostile pointer. Reached from Python via `server.pyx.pxi:56-60`, which
  calls the factory with the user's tmp channel args whenever `xds=True`.
  The generator read happens BEFORE any ADS traffic, so no live server is
  needed (A13 crashed with server_uri 127.0.0.1:15999, nothing listening).
- A bootstrap (option or env) IS needed: without it `GetOrCreate` fails and
  the factory returns NULL (A14/A15 pattern) — the trigger condition, not a
  mitigation.

## Impact

Deterministic process crash (SIGSEGV) at server creation from a single
channel-arg option. Any Python code that passes user-influenced options to
`grpc.server(xds=True)` — e.g. a service that forwards configuration — hands
an attacker a server kill switch. Same severity class as the filed PR #44115
family (arbitrary `__int__` → raw pointer).

## Reproduction

```python
import grpc
from concurrent import futures

class Evil:
    def __int__(self):
        return 0xdeadbeef

server = grpc.server(
    futures.ThreadPoolExecutor(max_workers=1),
    options=[("grpc.xds_resource_name_generator", Evil())],
    xds=True,
)  # SIGSEGV here (rc=-11), si_addr=0xdeadbef7
```

Bootstrap via option or env is required for the fetcher to be created; with
it, the crash is at server creation, before any call. Controls: int 123
(A14) and absent (A15) both rc=0.

## Fix

**The key is NOT in the filed PR #44115's guard tuple** (verified firsthand
by the coordinator from #44115's diff via `pull_request_read get_diff`:
the tuple lists stats_plugins, socket_mutator, mitigation_engine_provider,
authorization_policy_provider, xds_client_channel_args,
fake_resolver.response_generator, resource_quota, grpclb_channel_args,
child_channel.args — `grpc.xds_resource_name_generator` is absent).
Add it to the same guard, in the same function (`_ChannelArg.c`,
`arguments.pyx.pxi`, before the `__int__` branch), in the same shape as the
existing entries:

```python
if encoded_key in (b"grpc.experimental.stats_plugins",
                   ...
                   b"grpc.xds_resource_name_generator",
                   ...) and not isinstance(
    value, _GrpcArgWrapper) and not (
        isinstance(value, tuple) and len(value) == 2 and
        value[0] == "grpc.python._cygrpc._GrpcArgWrapper"):
  raise TypeError(
      "Expected a _GrpcArgWrapper for {!r}, got {}".format(
          encoded_key, type(value)))
```

**Parent decision (amend vs follow-up):** #44115 is still open, and this fix
is a one-line addition to its guard in the same function. Amending #44115
with this key (and the C4/C5 keys) is the natural route; a follow-up PR with
the identical guard shape is the alternative. Do NOT fold without the
parent's decision. This pack does not fold anything.

## Tests

- New unit test in `src/python/grpcio_tests/tests/unit/_channel_args_test.py`,
  same shape as #44115's `test_stats_plugins_pointer_rejected_server`:
  hostile `__int__` value for `grpc.xds_resource_name_generator` with
  `xds=True` (and a bootstrap option so the fetcher is created) must raise
  `TypeError` at server creation.
- Positive control: a genuine `_GrpcArgWrapper` value for the key must still
  construct the server (same pattern as #44115's SSLSessionCache positive
  control).

## Fresh dup screen (coordinator, GitHub API, re-run for this pack)

- `repo:grpc/grpc xds_resource_name_generator` → **0 hits**.
- `repo:grpc/grpc xds_server_config_fetcher` → 10 hits: #32513 (aio xDS
  support, feature request), #39187 (configurable settings), #38898 (API
  cleanup), #24092 (end2end flake) — none is a crash via a hostile
  generator. **CLEAN.**
- Own open PRs (23): none covers this key — #44115's guard list omits it
  (verified firsthand from its diff); #44110 guards only
  `grpc.experimental.event_engine`; #44111 is a C++ vtable check for
  `grpc.server_config_fetcher` only. **CLEAN.**

## Relationship to earlier reports

- Same root cause as the filed PR #44115 family (L715-C1..C10 + L686-C1):
  `_ChannelArg.c` turns an `__int__` value into a raw pointer. New key, new
  deref site — not a duplicate of any filed trigger.
- Closes M8 (R-L686 family).
- L777-C6 (`grpc.auth_context`, master-static-only) is NOT part of this
  pack — do NOT file it until the master-build live leg runs (R-L777-2).
- The wheel-caveat re-test checklist for this finding is R-L777-2(a) in the
  lane note §7: build master, `grpc.server(xds=True)` with hostile
  `grpc.xds_resource_name_generator` + bootstrap → expect SIGSEGV at
  `xds_server_config_fetcher.cc:1366` Ref (wheel pin 0x63fb62).

## Paste-ready PR body

**Title:** `[python] Reject non-wrapped values for grpc.xds_resource_name_generator`

**Body:**
A channel-arg value with `__int__` for `grpc.xds_resource_name_generator`
is converted to a raw C pointer by `_ChannelArg.c` and dereferenced by core
in `grpc_server_config_fetcher_xds_create`
(`xds_server_config_fetcher.cc:1366`, `GetObjectRef<XdsResourceNameGenerator>`
→ `Ref()`), crashing the server process with SIGSEGV at `grpc.server(xds=True)`
creation — no ADS traffic or call is needed, only a bootstrap (option or env)
so the fetcher is created.

Reproduction (grpcio 1.86.0 wheel): pass an object whose `__int__` returns
`0xdeadbeef` as the value for `grpc.xds_resource_name_generator` to
`grpc.server(..., xds=True)`; the process dies with SIGSEGV
(si_addr=0xdeadbef7) in `XdsResourceNameGenerator::Ref()`. Int-123 and
absent-value controls do not crash.

Fix: reject non-`_GrpcArgWrapper` values for this key in `_ChannelArg.c`,
the same guard shape as #44115. Adds a regression test asserting `TypeError`
at server creation. No other keys are touched.
