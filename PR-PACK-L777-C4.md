# PR PACK — L777-C4 (HIGH): hostile `grpc.event_engine_use_memory_allocator_factory` + completed TLS handshake → SIGSEGV in FrameProtector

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

- Candidate: L777-C4 (lane L777, note
  `lanes/L777/NOTE-L777-python-cygrpc-10.md`, body SHA256 `e1405b2f…`, 488
  lines, High). Findings row in GRPC.xlsx: **1010**. Status: "Verified —
  live (PR pending)".
- Live verification (L777, re-verified firsthand by the coordinator in batch
  250): `poc_l777.py` / `run_l777.py`, fresh subprocess per test, r1 = r2;
  model `check_l777.py` **362/362 PASS ×2, byte-identical logs**. Two crash
  legs, both **rc=-11 ×2** with the IDENTICAL pin: A11 (client-side) and
  A19 (server-side) — si_addr=0xdeadbeef, rip_off 0x430e70,
  `mov (%rax),%rax` (virtual `CreateMemoryAllocator` call). Non-TLS paths
  stay clean (A12, UDS, rc=0) — the site is TLS-only. Live runtime:
  released grpcio 1.86.0 wheel, TLS over IPv6 loopback with
  `grpc.ssl_target_name_override=localhost`, UDS + TCP-loopback only, no
  remote target.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are
  at that HEAD.
- **Wheel caveat (R-L686-2, parent-owned):** the crashes are live on the
  1.86.0 wheel, not on a master build. Re-verification against a master
  build is owed before filing.

## Issue

A hostile channel-arg value for `grpc.event_engine_use_memory_allocator_factory`
is read on the TLS path — in the secure-endpoint `FrameProtector` — and its
virtual `CreateMemoryAllocator` is called on the attacker-chosen address.
Any Python object with `__int__` returning an attacker address crashes the
process with SIGSEGV once a TLS handshake completes, on either side of the
connection.

## Root cause (pinned at HEAD 507a9537)

- `_ChannelArg.c` (`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:39-62`):
  a value with `__int__` becomes `GRPC_ARG_POINTER` with `default_vtable`
  and address `<void*>(<uintptr_t>int(value))`. It is the ONLY place a
  Python channel-arg value becomes a C pointer.
- `FrameProtector` ctor (`src/core/lib/transport/secure_endpoint.cc:95-102`):
  `args.GetPointer<MemoryAllocatorFactory>(GRPC_ARG_EVENT_ENGINE_USE_MEMORY_ALLOCATOR_FACTORY)`;
  if non-null → virtual `CreateMemoryAllocator(...)`. The args are the
  handshake args, which carry the user channel args (the key survives
  preconditioning and is never Set-replaced on this path).
- This closes J12 (R-L715-4): the factory IS read on the TLS path, via the
  secure-endpoint `FrameProtector`, not via `CreateEndpointFromFd`.
  `tcp_socket_utils.cc:136` is the OTHER read (CreateEndpointFromFd only —
  no Python `from_fd` API at HEAD, `dir(grpc.experimental)` verified).
- Non-TLS paths (A12, UDS) stay clean — the site is TLS-only.

## Impact

Deterministic process crash (SIGSEGV) on a completed TLS handshake from a
single channel-arg option, on either the client or the server side. Any
Python code that passes user-influenced options to a secure channel or
server hands an attacker a kill switch that fires the moment a TLS
handshake completes. Same severity class as the filed PR #44115 family.

## Reproduction

```python
import grpc

class Evil:
    def __int__(self):
        return 0xdeadbeef

# Client side (A11) or server side (A19) — identical pin.
# TLS handshake must complete (here: [::1] + ssl_target_name_override).
creds = grpc.ssl_channel_credentials(root_certificates=CA)
ch = grpc.secure_channel(
    "[::1]:PORT",
    creds,
    options=[("grpc.event_engine_use_memory_allocator_factory", Evil())],
)
# SIGSEGV on the completed handshake (rc=-11), si_addr=0xdeadbeef.
```

Controls: the same hostile value on a plain (non-TLS) UDS channel does not
crash (A12, rc=0) — the read is TLS-only.

## Fix

**The key is NOT in the filed PR #44115's guard tuple** (verified firsthand
by the coordinator from #44115's diff via `pull_request_read get_diff`:
the tuple lists stats_plugins, socket_mutator, mitigation_engine_provider,
authorization_policy_provider, xds_client_channel_args,
fake_resolver.response_generator, resource_quota, grpclb_channel_args,
child_channel.args — `grpc.event_engine_use_memory_allocator_factory` is
absent). Add it to the same guard, in the same function (`_ChannelArg.c`,
`arguments.pyx.pxi`, before the `__int__` branch), in the same shape as the
existing entries:

```python
if encoded_key in (b"grpc.experimental.stats_plugins",
                   ...
                   b"grpc.event_engine_use_memory_allocator_factory",
                   ...) and not isinstance(
    value, _GrpcArgWrapper) and not (
        isinstance(value, tuple) and len(value) == 2 and
        value[0] == "grpc.python._cygrpc._GrpcArgWrapper"):
  raise TypeError(
      "Expected a _GrpcArgWrapper for {!r}, got {}".format(
          encoded_key, type(value)))
```

The guard fires at channel/server creation, before any handshake — so the
regression test needs no live TLS server, only the hostile option.

**Parent decision (amend vs follow-up):** #44115 is still open, and this fix
is a one-line addition to its guard in the same function. Amending #44115
with this key (and the C1/C5 keys) is the natural route; a follow-up PR with
the identical guard shape is the alternative. Do NOT fold without the
parent's decision. This pack does not fold anything.

## Tests

- New unit test in `src/python/grpcio_tests/tests/unit/_channel_args_test.py`,
  same shape as #44115's `test_stats_plugins_pointer_rejected`: a hostile
  `__int__` value for `grpc.event_engine_use_memory_allocator_factory` must
  raise `TypeError` at secure-channel creation (and at server creation).
- Positive control: a genuine `_GrpcArgWrapper` value for the key must still
  construct the channel (same pattern as #44115's SSLSessionCache positive
  control).

## Fresh dup screen (coordinator, GitHub API, re-run for this pack)

- `repo:grpc/grpc memory_allocator_factory` → 12 hits. Closest by title,
  body-checked firsthand by the coordinator: #21789 ("Custom Allocators" —
  a feature request for a custom-allocator API for flatbuffers/GPU pinned
  memory, not a crash, not a hostile factory deref). The other 11 are
  memory leaks (#37692, #34498, #37693, #37470, #35373, #31116), an assert
  (#40958, memory_quota.cc), thread/process issues (#25145, #28283, #8236,
  #13495) — none is a hostile-factory deref on the TLS path. **CLEAN.**
- Own open PRs (23): none covers this key — #44115's guard list omits it
  (verified firsthand from its diff); #44110 guards only
  `grpc.experimental.event_engine` (a different key — the event engine
  itself, not its memory-allocator factory); #44111 is a C++ vtable check
  for `grpc.server_config_fetcher` only. **CLEAN.**

## Relationship to earlier reports

- Same root cause as the filed PR #44115 family (L715-C1..C10 + L686-C1):
  `_ChannelArg.c` turns an `__int__` value into a raw pointer. New key, new
  deref site — not a duplicate of any filed trigger.
- Closes J12 (R-L715-4): the memory-allocator factory IS read on the TLS
  path — the L715 residual's "remaining live read is behind the unreachable
  external-fd path" reading is superseded; the FrameProtector read is
  reachable from Python via any completed TLS handshake.
- L777-C6 (`grpc.auth_context`, master-static-only) is NOT part of this
  pack — do NOT file it until the master-build live leg runs (R-L777-2).
- The wheel-caveat re-test checklist for this finding is R-L777-2(d) in the
  lane note §7: TLS client + hostile memory-allocator factory → expect
  SIGSEGV at `secure_endpoint.cc:95` (wheel pin 0x430e70).

## Paste-ready PR body

**Title:** `[python] Reject non-wrapped values for grpc.event_engine_use_memory_allocator_factory`

**Body:**
A channel-arg value with `__int__` for
`grpc.event_engine_use_memory_allocator_factory` is converted to a raw C
pointer by `_ChannelArg.c` and dereferenced on the TLS path: the
secure-endpoint `FrameProtector` ctor (`secure_endpoint.cc:95-102`) calls
the virtual `CreateMemoryAllocator` on the pointer once a TLS handshake
completes, crashing the process with SIGSEGV on either the client or the
server side.

Reproduction (grpcio 1.86.0 wheel, TLS over `[::1]`): pass an object whose
`__int__` returns `0xdeadbeef` as the value for the key to a secure channel
or server; the process dies with SIGSEGV (si_addr=0xdeadbeef) in
`CreateMemoryAllocator` when the handshake completes. The same hostile
value on a plain UDS channel does not crash — the read is TLS-only.

Fix: reject non-`_GrpcArgWrapper` values for this key in `_ChannelArg.c`,
the same guard shape as #44115. Adds a regression test asserting `TypeError`
at secure-channel creation. No other keys are touched.
