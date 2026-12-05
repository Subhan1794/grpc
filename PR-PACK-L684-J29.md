# PR PACK — L684-J29: a JSON-breaking xDS Cluster name sends the resolver into an infinite loop (1 CPU core + ~10–14 MB/s logs, forever)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L684-J29 (lane L684, note `lanes/L684/L684-error-log-paths-19-NOTE.md` §J29, Findings row 845, Medium).
- Live verification: lane L684 formal main run `poc/run_l684.sh` r1 + r2 (EXIT=0, ~7 min / ~6.7 min; `logs/run1_stdout.txt`, `logs/run2_stdout.txt`, `logs/l684_count_r1.txt`, `logs/l684_count_r2.txt`) + supplementary b-run (`poc/run_l684b.sh` r1 + r2); model checker `l684_model.py` **173 PASS / 0 FAIL** run twice byte-identical (`logs/l684_model_run1.txt`, `logs/l684_model_run2.txt`); J36 default-verbosity CPU pilot x2 (`poc/j36_pilot.py`, `logs/j36-client-1.log`, `logs/j36-client-2.log`).
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (2026-12-04). All pins below verified firsthand at that HEAD via `raw.githubusercontent.com/grpc/grpc/507a9537/...` (2026-12-05).

## Proposed PR title

`[xds] Escape cluster names when synthesising the resolver service config`

## Proposed PR body (paste-ready, professional)

### Issue

A single xDS Cluster whose name contains a JSON-breaking character
(newline `\n`, double-quote `"`) sends the client's xDS resolver into
a tight infinite loop that burns ~1 CPU core forever and floods logs
at ~10–14 MB/s, until the channel is destroyed. The cluster itself may
be fully VALID — invalidity is not required. Every RPC on the channel
fails while the loop runs. One control-plane resource, no client user
interaction, no special client configuration.

### Root cause

`XdsResolver::CreateServiceConfig()`
(`src/core/resolver/xds/xds_resolver.cc:964`) interpolates the cluster
name RAW into JSON via `StrFormat` — the map key `"%s":{…}` and the
`"cluster": "%s"` value (`:979-986`) — with no JSON escaping:

```cpp
      clusters.push_back(
          absl::StrFormat("      \"%s\":{\n"
                          "        \"childPolicy\":[ {\n"
                          "          \"cds_experimental\":{\n"
                          "            \"cluster\": \"%s\"\n"
                          "          }\n"
                          "        } ]\n"
                          "       }",
                          child_name, cluster_name));
```

A newline or quote in the name makes `ServiceConfigImpl::Create` fail
with `JSON parsing failed: [JSON parse error at index 116]`.
`GenerateResult()` (`:1003`) reports the failed service config anyway;
the channel discards the result; the `XdsConfigSelector` is destroyed;
its destructor posts `MaybeRemoveUnusedClusters()` (`:172`, `:643`),
which erases the dead `ClusterRef` and calls `GenerateResult()` again
(`:1045-1056`) — regenerating the same broken config. Tight infinite
loop for the channel lifetime. The ADS exchange stays quiet (only 4 ADS
requests in the repro) — the loop is resolver-side, not ADS-side. RDS
and EDS with the same newline names do NOT loop (RDS hard-fails via
`ReportError`).

### Impact

Per-channel client denial of service: one CPU core spun forever +
unbounded log growth at DEBUG verbosity; every RPC on the channel fails
(`INTERNAL`, `Illegal status code from resolver; original status:
INVALID_ARGUMENT: JSON parsing failed: [JSON parse error at index
116]`). Persists until the channel/process is destroyed. Cap: the
trigger is a control-plane resource name. The xDS control plane is a
trusted component in gRPC's threat model, so this is a
misconfigured/malicious-control-plane DoS, not a
remote-unauthenticated one. No data exposure, no RCE, no
cross-channel/process impact — hence Medium, not High.

### Reproduction (live, loopback, released grpcio 1.86.0)

Fake xDS control plane serving a RouteConfiguration whose route
references a Cluster named `L684-CL-NL-1\nL684-FAKELOG-INJECT-6`
(newline) or `L684-CL-Q-1"X` (double-quote); client subscribes and
waits 14 s. Formal pair, r1 + r2:

| Leg | Trigger | Selectors created | JSON failures | Log size (14 s) |
|---|---|---|---|---|
| J29 r1 | invalid Cluster, `\n` name | 213,928 | 213,928 | 142,261,490 B |
| J29 r2 | invalid Cluster, `\n` name | 292,764 | 292,764 | 194,686,719 B |
| J34 r1 | VALID Cluster, `\n` name | 282,847 | 282,848 | 188,103,602 B |
| J34 r2 | VALID Cluster, `\n` name | 307,327 | 307,328 | 204,382,431 B |
| J35 r1 | VALID Cluster, `"` name | 229,756 | 229,757 | 147,972,628 B |
| J35 r2 | VALID Cluster, `"` name | 323,596 | 323,597 | 208,405,685 B |
| J33 r1/r2 | invalid Cluster, PLAIN name (control) | 1 | 0 | 10,528 B |

Loop unit (DEBUG log, 4 lines/iteration): RouteConfigData log →
`creating XdsConfigSelector` → `generated service config:
INVALID_ARGUMENT: JSON parsing failed: [JSON parse error at index 116]`
→ destroying selector. Rate ~15,000–23,000 iterations/s; log growth
~10–14 MB/s at DEBUG verbosity. `will NACK 0` in all loop legs — the
client never NACKs; it just spins.

Default-verbosity CPU pilot (no `GRPC_TRACE`/`GRPC_VERBOSITY`, 10 s
settle, child CPU via `RUSAGE_CHILDREN`, x2): run 1: wall 10.5 s, child
user 8.3 s + sys 1.3 s = **9.6 s CPU (~91% of one core)**, log 633
bytes; run 2: wall 10.2 s, child user 10.0 s + sys 2.1 s = **12.1 s CPU
(>1 core)**, log 632 bytes. `creating XdsConfigSelector` count in the
log: 0 (INFO suppressed) — the spin is invisible in the log at default
verbosity; only the CPU burn betrays it.

### Fix

JSON-escape `cluster_name` / `child_name` in `CreateServiceConfig`
(escape `"`, `\`, and control characters), or build the config with a
JSON writer instead of `StrFormat`. Either breaks the loop at its
source: the synthesised config parses, the selector survives, and the
channel proceeds normally. A secondary hardening — do not re-drive
`GenerateResult()` from `MaybeRemoveUnusedClusters()` when the previous
result failed to parse — would bound the damage class even if another
synthesis path breaks in future.

### Tests

- End-to-end regression test: an xDS Cluster named with an embedded
  newline and one with an embedded double-quote must each resolve
  without looping (selector creation count stays bounded; RPCs proceed
  or fail cleanly exactly once, no repeated `JSON parsing failed`
  lines). The plain-name control must be unchanged.
- The fix is source-verified only, NOT build-verified in this
  environment (no C++ build available here); CI must validate the fix
  and the regression test.

### Relationship to earlier reports (dup screen)

No upstream issue or PR describes this loop. The nearest hit,
#23985 "xdsResolver run() in a loop, consume a lot of CPU" (closed),
is Go grpc-go v1.31.0, a different language and a different mechanism
(an `xdsResolver.run()` loop in the Go resolver) — verified by reading
the issue body firsthand; it is not this C-core
`CreateServiceConfig` → `MaybeRemoveUnusedClusters` →
`GenerateResult` cycle.

## Filing notes

- Fresh GitHub API dup screen run 2026-12-05 (this pack, must be
  re-run immediately before filing):
  - `repo:grpc/grpc CreateServiceConfig JSON cluster` — total 0.
  - `repo:grpc/grpc XdsConfigSelector infinite loop` — total 8.
    Titles reviewed: #39187, #24092, #20381, #23123, #20788, #23985
    (Go grpc-go, ruled out above by reading the body), #24549, #25897.
    None matches.
  - `repo:grpc/grpc MaybeRemoveUnusedClusters` — total 2 (#41513 open,
    XdsDependencyManager missing dynamic clusters; #29583 closed,
    ResourceTimer timeout on XDS restart). None matches.
  - `repo:grpc/grpc JSON parsing failed xds` — total 7 (#38264, #32513,
    #29583, #9956, #23123, #20788, #3799 — test flakes, OpenSSL
    failures, unrelated parse errors). None matches.
  - `author:Subhan1794 CreateServiceConfig` (own open PRs) — total 0.
  - **Verdict: CLEAN. No matching open upstream fix, no own-PR overlap.**
  - Consistent with the lane's own 2026-12-04 screen (5 searches,
    3/0/0/1/0 hits, all unrelated).
- Suggested branch name: `fix/l684-j29-xds-cluster-name-escape`.
- Honest limits to keep in the PR (already in the body): the fix is
  source-verified only here; CI must build and run the regression test.
  Live legs ran against the grpcio 1.86.0 wheel, not a locally built
  master binary; static pins are at master HEAD 507a9537.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not;
  no C++ build in this environment).
- No claim about the Low log-forgery siblings from the same lane
  (J20/J26/J28/J30/J37) — they are separate, Low-tier, log-echo
  observations, not part of this finding.
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.
