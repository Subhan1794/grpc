# PR PACK — L688-C1: service config naming `xds_cluster_impl` aborts the client process (SIGABRT)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L688-C1 (lane L688, note `lanes/L688/L688-connectivity-state-machine-4-NOTE.md`, Findings row 840, Medium).
- Live verification: lane L688 `live_legs.py` (SHA `68a12f780d5372e3bca48ebe15e2dc2c0694dfbb83d6e91464743c0b59dbf49b`), model checker `check_model.py` 46/46 PASS byte-identical x2 (SHA `626ada5af704b3e5f5b54a4dff050193ade37256df237dd914fc2db34379c18d`); live results `logs/live_run1.json` / `logs/live_run2.json`; isolated probe `logs/probe_p1_isolated.json` (SHA `1829d61ce6f1b4e49a6cf6a6b598b5f0ccbf52c425714b9bbc074e1f0dea3b80`).
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (2026-12-04). All pins below verified firsthand at that HEAD via `raw.githubusercontent.com/grpc/grpc/507a9537/...` (2026-12-05).

## Proposed PR title

`[lb] Return an error instead of aborting when xds_cluster_impl has no XdsClient`

## Proposed PR body (paste-ready, professional)

### Issue

A channel whose service config names the `xds_cluster_impl` LB policy
aborts the whole client process with `Check failed: policy_to_update !=
nullptr` instead of reporting an error. No RPC is needed: merely
connecting (or naming the policy top-level, or nested under
`xds_cluster_manager`) is enough. The abort is uncatchable, kills every
channel and RPC in the process, and recurs on restart because the
config is re-fetched.

### Root cause

The `xds_cluster_impl` factory is the only in-tree LB factory that can
return `nullptr`. When no `GrpcXdsClient` is present in the channel
args it logs an error and returns null
(`src/core/load_balancing/xds/xds_cluster_impl.cc:891-895`):

```cpp
    if (xds_client == nullptr) {
      LOG(ERROR) << "XdsClient not present in channel args -- cannot "
                    "instantiate xds_cluster_impl LB policy";
      return nullptr;
    }
```

The caller, `ChildPolicyHandler::CreateChildPolicy`
(`src/core/load_balancing/child_policy_handler.cc:269-282`), handles
that return gracefully — it logs `could not create LB policy
"xds_cluster_impl_experimental"` and returns `nullptr` — but its
caller does not. `ChildPolicyHandler::UpdateLocked`
(`:240`) hard-checks the result:

```cpp
  GRPC_CHECK_NE(policy_to_update, nullptr);
```

`UpdateLocked` returns `absl::Status`, so the failure could have been
propagated as an error; instead it is a hard abort. The root LB policy
is wrapped in a `ChildPolicyHandler` (`client_channel.cc:1325`), so the
top-level path is affected, not just nesting. A factory audit of all 15
in-tree LB factories found every other factory unconditionally returns
`MakeOrphanable<...>` — only `xds_cluster_impl` can return `nullptr`.

### Impact

Client-process denial of service from service-config content. The
trigger reaches a channel three ways: (a) the application's own
`grpc.service_config` channel arg (self-inflicted); (b)
resolver-provided config, i.e. DNS `_grpc_config` TXT records
(`dns_resolver.cc:260`) — a party able to influence DNS for the target
(or a misconfigured zone) can crash every client resolving that target;
(c) an xDS control plane naming the policy for a non-xDS channel. The
abort kills all channels/RPCs in the process and recurs until the
config changes. No memory corruption, no data leak, no privilege
boundary crossed — hence Medium, not High. Precedent in kind:
GHSA-6628-q6j9-w8vg / CVE-2023-1428 (gRPC reachable assertion, fixed
1.53.0) was treated as a security advisory for the same class
(reachable CHECK abort).

### Reproduction (live, loopback, released grpcio 1.86.0)

Fresh Python process, server on `::1`, channel with service config:

```json
{"loadBalancingConfig": [{"xds_cluster_impl_experimental":
  {"clusterName": "test", "childPolicy": [{"pick_first": {}}]}}]}
```

then `subscribe(try_to_connect=True)` and wait — the process aborts
(SIGABRT). Observed, each in an isolated subprocess:

- `xds_cluster_impl` top-level: returncode −6 (x2 counted runs + 2
  isolated-probe runs)
- nested under `xds_cluster_manager`: returncode −6
- connect-only (no RPC issued): returncode −6

Stderr in every case, verbatim:

```
xds_cluster_impl.cc:891] XdsClient not present in channel args --
  cannot instantiate xds_cluster_impl LB policy
child_policy_handler.cc:281] could not create LB policy
  "xds_cluster_impl_experimental"
child_policy_handler.cc:240] Check failed: policy_to_update !=
  nullptr (0 vs. (null))
```

Controls that do NOT crash: unknown policy names fail gracefully at
config-parse time (`No known policies in list`, INVALID_ARGUMENT);
`priority` and `xds_cluster_manager` instantiate fine and fail
gracefully without xDS-shaped resolution (TF `empty address list` /
INTERNAL `xds cluster manager picker: unknown cluster ""`);
`xds_cluster_resolver` fails gracefully. The crash needs a KNOWN name
+ valid config + a factory that returns null — `xds_cluster_impl` is
the only such policy in-tree.

### Fix

In `ChildPolicyHandler::UpdateLocked`, return an
`absl::UnavailableError` (or the factory's error) when
`CreateChildPolicy` returns `nullptr` instead of CHECK-failing; and/or
make the `xds_cluster_impl` factory fail config validation when no
XdsClient can be present. Either keeps the channel in TRANSIENT_FAILURE
with an error instead of aborting the process. The sibling
`resolving_lb_policy.cc` carries the same CHECK shape
(`GPR_ASSERT(policy_to_update != nullptr)`) and deserves the same
treatment.

```cpp
  // In ChildPolicyHandler::UpdateLocked, case 1 (create path),
  // replacing the GRPC_CHECK_NE at :240:
  if (policy_to_update == nullptr) {
    return absl::UnavailableError(
        "could not create LB policy ...");
  }
```

### Tests

- End-to-end regression test: a channel whose service config names
  `xds_cluster_impl_experimental` without an XdsClient must enter
  TRANSIENT_FAILURE with an error status instead of aborting the
  process; same for the nested-under-`xds_cluster_manager` shape and
  the connect-only shape.
- The fix is source-verified only, NOT build-verified in this
  environment (no C++ build available here); CI must validate the fix
  and the regression test.

### Relationship to earlier reports (dup screen)

No upstream issue or PR describes this abort. A web search for
`"policy_to_update != nullptr"` + `child_policy_handler` and for
`xds_cluster_impl "XdsClient not present"` returned only source
mirrors of the CHECK and the unrelated 2023 assertion GHSA above.

## Filing notes

- Fresh GitHub API dup screen run 2026-12-05 (this pack, must be
  re-run immediately before filing):
  - `repo:grpc/grpc xds_cluster_impl XdsClient not present` — total 22.
    Titles reviewed: #41513 (open, XdsDependencyManager missing dynamic
    clusters — different mechanism), #43523, #39187, #38898, #38094,
    #22277 (LB policy fails RPCs on cluster-name change — RPC failure,
    not a process abort), #19549 (closed, old child-policy-update fix),
    plus test flakes and unrelated xDS reports. None matches.
  - `repo:grpc/grpc policy_to_update nullptr` — total 3 (#37673, #20034,
    #1051, all closed, unrelated). None matches.
  - `repo:grpc/grpc child_policy_handler abort` — total 3 (#24510 open,
    "Clean up child policy handler" — a cleanup issue, not a crash
    report; #31095, #19549, unrelated). None matches.
  - `author:Subhan1794 xds_cluster_impl` (own open PRs) — total 0.
  - **Verdict: CLEAN. No matching open upstream fix, no own-PR overlap.**
- Suggested branch name: `fix/l688-c1-xds-cluster-impl-null`.
- Honest limits to keep in the PR (already in the body): the fix is
  source-verified only here; CI must build and run the regression test.
  Live legs ran against the grpcio 1.86.0 wheel, not a locally built
  master binary; static pins are at master HEAD 507a9537.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not;
  no C++ build in this environment).
- No claim about `priority` / `xds_cluster_manager` state aggregation
  (untestable live without an xDS control plane; see lane note
  R-L688-4).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.
