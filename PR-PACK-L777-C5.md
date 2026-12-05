# PR PACK — L777-C5 (HIGH): hostile `grpc.TEST_ONLY.xds_logical_dns_cluster_fake_resolver_response_generator` + LOGICAL_DNS cluster → SIGSEGV in XdsDependencyManager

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

- Candidate: L777-C5 (lane L777, note
  `lanes/L777/NOTE-L777-python-cygrpc-10.md`, body SHA256 `e1405b2f…`, 488
  lines, High). Findings row in GRPC.xlsx: **1011**. Status: "Verified —
  live (PR pending)".
- Live verification (L777, re-verified firsthand by the coordinator in batch
  250): `poc_l777_xds.py` / `run_l777_xds.py`, fake xDS server on a UDS
  socket serving a LOGICAL_DNS CDS cluster, runs e1 = e2; model
  `check_l777.py` **362/362 PASS ×2, byte-identical logs**. Crash leg **E1
  rc=-11 ×2**, ptrace pin: si_addr=0xdeadbef7, rip_off 0x5fb3b2,
  `lock addq $0x1,0x8(%r8)` — `FakeResolverResponseGenerator::Ref()`.
  Controls E2 (int 123) / E3 (absent) / E11 (same key, EDS cluster — the
  generator is never read without a LOGICAL_DNS cluster) rc=0. Live
  runtime: released grpcio 1.86.0 wheel, UDS + TCP-loopback only, no remote
  target.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are
  at that HEAD.
- **Wheel caveat (R-L686-2, parent-owned):** the crash is live on the 1.86.0
  wheel, not on a master build. Re-verification against a master build is
  owed before filing.

## Issue

A hostile channel-arg value for the key
`grpc.TEST_ONLY.xds_logical_dns_cluster_fake_resolver_response_generator`
is read by the xDS dependency manager when a LOGICAL_DNS cluster is
resolved, and its `Ref()` is called on the attacker-chosen address. Any
Python object with `__int__` returning an attacker address crashes the
client process with SIGSEGV when an xDS LOGICAL_DNS cluster is served.

## Root cause (pinned at HEAD 507a9537)

- `_ChannelArg.c` (`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:39-62`):
  a value with `__int__` becomes `GRPC_ARG_POINTER` with `default_vtable`
  and address `<void*>(<uintptr_t>int(value))`. It is the ONLY place a
  Python channel-arg value becomes a C pointer.
- `XdsDependencyManager` LogicalDns branch
  (`src/core/xds/xds_dependency_manager.cc:754-761`):
  `args_.GetPointer<FakeResolverResponseGenerator>(GRPC_ARG_XDS_LOGICAL_DNS_CLUSTER_FAKE_RESOLVER_RESPONSE_GENERATOR)`;
  if non-null → `->Ref()`. `args_` is the resolver's channel args (full
  user args, preconditioned). Key
  `"grpc.TEST_ONLY.xds_logical_dns_cluster_fake_resolver_response_generator"`
  (`xds_channel_args.h:30`) does not start with `grpc.internal.`, so it
  survives preconditioning and reaches the read.
- The generator is read ONLY for a LOGICAL_DNS cluster (E11: the same key
  with an EDS cluster does not crash — the generator is never read without
  LOGICAL_DNS).

## Impact

Deterministic process crash (SIGSEGV) from a single channel-arg option
when an xDS LOGICAL_DNS cluster is served. Any Python code that passes
user-influenced options to an xDS client hands an attacker a kill switch
that fires on the next LOGICAL_DNS cluster update. Same severity class as
the filed PR #44115 family. The `TEST_ONLY` prefix does not mitigate it:
the key is accepted from ordinary Python channel args with no test-only
gate.

## Reproduction

```python
import grpc

class Evil:
    def __int__(self):
        return 0xdeadbeef

# xDS client with a bootstrap serving a LOGICAL_DNS CDS cluster.
ch = grpc.insecure_channel(
    "xds:///target",
    options=[(
        "grpc.TEST_ONLY.xds_logical_dns_cluster_fake_resolver_response_generator",
        Evil(),
    )],
)
# SIGSEGV when the LOGICAL_DNS cluster resolves (rc=-11),
# si_addr=0xdeadbef7 in FakeResolverResponseGenerator::Ref().
```

Full harness in the lane: `poc_l777_xds.py` / `xds/fake_xds.py` (copied from
L127 + LOGICAL_DNS CDS support; `Cluster.load_assignment` is field 33).
Controls: int 123 (E2), absent (E3), and the same key with an EDS cluster
(E11) all rc=0.

## Fix

**The key is NOT in the filed PR #44115's guard tuple** (verified firsthand
by the coordinator from #44115's diff via `pull_request_read get_diff`:
the tuple lists stats_plugins, socket_mutator, mitigation_engine_provider,
authorization_policy_provider, xds_client_channel_args,
fake_resolver.response_generator, resource_quota, grpclb_channel_args,
child_channel.args — the logical-DNS fake-generator key is absent). Add it
to the same guard, in the same function (`_ChannelArg.c`,
`arguments.pyx.pxi`, before the `__int__` branch), in the same shape as the
existing entries:

```python
if encoded_key in (b"grpc.experimental.stats_plugins",
                   ...
                   b"grpc.TEST_ONLY.xds_logical_dns_cluster_fake_resolver_response_generator",
                   ...) and not isinstance(
    value, _GrpcArgWrapper) and not (
        isinstance(value, tuple) and len(value) == 2 and
        value[0] == "grpc.python._cygrpc._GrpcArgWrapper"):
  raise TypeError(
      "Expected a _GrpcArgWrapper for {!r}, got {}".format(
          encoded_key, type(value)))
```

The guard fires at channel creation, before any xDS traffic — so the
regression test needs no live xDS server, only the hostile option.

**Parent decision (amend vs follow-up):** #44115 is still open, and this fix
is a one-line addition to its guard in the same function. Amending #44115
with this key (and the C1/C4 keys) is the natural route; a follow-up PR with
the identical guard shape is the alternative. Do NOT fold without the
parent's decision. This pack does not fold anything.

## Tests

- New unit test in `src/python/grpcio_tests/tests/unit/_channel_args_test.py`,
  same shape as #44115's `test_fake_resolver_response_generator_pointer_rejected`:
  a hostile `__int__` value for the logical-DNS fake-generator key must
  raise `TypeError` at channel creation.
- Positive control: a genuine `_GrpcArgWrapper` value for the key must still
  construct the channel (same pattern as #44115's SSLSessionCache positive
  control).

## Fresh dup screen (coordinator, GitHub API, re-run for this pack)

- `repo:grpc/grpc FakeResolverResponseGenerator` → 3 hits. Closest by
  title, body-checked firsthand by the coordinator: #19688 ("FakeResolver
  tsan issue" — a TSAN data race in the `FakeResolver` ctor during
  presubmit tests, not a hostile-generator `Ref()` deref). The other two
  (#10854 "custom Resolver ?", #21230 "FLAKE: XdsTest/DropTest.Update/
  FakeResolver") are unrelated by title. **CLEAN.**
- Own open PRs (23): none covers this key — #44115's guard list omits it
  (verified firsthand from its diff); #44115 does guard the DIFFERENT key
  `grpc.fake_resolver.response_generator` (the fake-resolver response
  generator, L715-C10) — that is a different key and a different read site.
  **CLEAN.**

## Relationship to earlier reports

- Same root cause as the filed PR #44115 family (L715-C1..C10 + L686-C1):
  `_ChannelArg.c` turns an `__int__` value into a raw pointer. New key, new
  deref site — not a duplicate of any filed trigger. Do not confuse with
  L715-C10 (`grpc.fake_resolver.response_generator`, row 932, filed in
  #44115): different key, different site (`fake_resolver.cc:83-86` vs
  `xds_dependency_manager.cc:754-761`).
- Closes M7 (R-L686 family).
- L777-C6 (`grpc.auth_context`, master-static-only) is NOT part of this
  pack — do NOT file it until the master-build live leg runs (R-L777-2).
- The wheel-caveat re-test checklist for this finding is R-L777-2(e) in the
  lane note §7: xds client + LOGICAL_DNS CDS + hostile fake-generator →
  expect SIGSEGV at `xds_dependency_manager.cc:761` (wheel pin 0x5fb3b2).

## Paste-ready PR body

**Title:** `[python] Reject non-wrapped values for the xDS logical-DNS fake-generator key`

**Body:**
A channel-arg value with `__int__` for
`grpc.TEST_ONLY.xds_logical_dns_cluster_fake_resolver_response_generator`
is converted to a raw C pointer by `_ChannelArg.c` and dereferenced by the
xDS dependency manager when a LOGICAL_DNS cluster is resolved
(`xds_dependency_manager.cc:754-761`, `GetPointer` then `->Ref()`), crashing
the client process with SIGSEGV. The `TEST_ONLY` prefix does not mitigate
it: the key is accepted from ordinary Python channel args with no test-only
gate.

Reproduction (grpcio 1.86.0 wheel, fake xDS server on UDS): pass an object
whose `__int__` returns `0xdeadbeef` as the value for the key to an xDS
client, serve a LOGICAL_DNS CDS cluster; the process dies with SIGSEGV
(si_addr=0xdeadbef7) in `FakeResolverResponseGenerator::Ref()`. Int-123 and
absent-value controls do not crash, and the same key with an EDS cluster
does not crash — the generator is read only for LOGICAL_DNS.

Fix: reject non-`_GrpcArgWrapper` values for this key in `_ChannelArg.c`,
the same guard shape as #44115. Adds a regression test asserting `TypeError`
at channel creation. No other keys are touched.
