# PR PACK — L372-C1: WrrLocality wrapping a RingHash endpoint-picking policy wedges the channel (all RPCs hang to deadline)

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. PR-pack decision is
parent-owned (row 567: "PR pack decision parent-owned") — the
coordinator/parent decides whether to file; this worker only drafts.
DO NOT FILE FROM THIS PACK WITHOUT A FRESH GitHub API DUP SCREEN
IMMEDIATELY BEFORE FILING (per the PR-direct rule) — the screen in
this pack was run at pack time (2026-12-05 ~17:0x PKT). No PR/issue
filed, no git work done, no diff generated.**

- Candidate: L372-C1 (lane L372, note
  `lanes/L372/L372-load-balancing-19-NOTE.md` §2; GRPC.xlsx row 567,
  Medium, "Verified — live (PR pack owed)", "PR pack decision
  parent-owned").
- Live PoC: released grpcio 1.86.0 wheel in `poc-venv`, loopback
  `[::1]` only, fake ADS (xDS) harness. Evidence:
  `logs/l372_xds_rh_wrrloc_poc.log`,
  `logs/l372_ads_rh_wrrloc_poc.jsonl`, trace logs
  `l372_xds_rh_wrrloc_dbg{,2}.log`; model
  `lanes/L372/l372_model.py` **39/39 PASS run twice**.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fix sites
  verified firsthand at HEAD via raw.githubusercontent.com (see
  Live verification). Path correction: the lane note cites
  `xds_wrr_locality.cc` without a directory — at HEAD it is
  `src/core/load_balancing/xds/xds_wrr_locality.cc`.

## Proposed PR title

`[wrr_locality/ring_hash] Do not wedge the channel when WrrLocality wraps RingHash`

## Proposed PR body (paste-ready, professional)

### Issue

A valid, fully-ACKed xDS config — CDS `load_balancing_policy` =
WrrLocality wrapping RingHash as the endpoint-picking policy, with
an RDS header hash policy — wedges the channel: every RPC hangs to
its deadline forever (0 OK in 6 wedged runs), with no error signal
from the control plane (all ADS requests ACKed, 0 `error_detail`).

### Reproduction (live, loopback, released grpcio 1.86.0, fake ADS)

CDS `load_balancing_policy` = WrrLocality wrapping RingHash, RDS
header hash policy, EDS two localities r1 w300 → a / r2 w100 → b;
all ADS requests ACKed, 0 `error_detail`. Driver:
`lanes/L372/l372_xds.py` (`rh_wrrloc*` legs).

| Leg | Result |
|---|---|
| `rh_wrrloc` 60 s | **12 attempts, 12 DEADLINE_EXCEEDED, 0 OK** |
| trace debug 15 s | 3/3 DEADLINE_EXCEEDED, 2 RH children created, both IDLE, 0 backend subchannels |
| fixed-builder re-run 60 s | 12/12 DEADLINE_EXCEEDED |
| `rh_wrrloc_two` (single locality, 2 endpoints) 30 s | 6/6 DEADLINE_EXCEEDED |
| second trace debug 15 s | 3/3 DEADLINE_EXCEEDED, **zero** `55801`/`55802` subchannel lines |
| **`rh_wrrloc_poc` (clean confirmation, fresh ADS log, 60 s)** | **12/12 DEADLINE_EXCEEDED, 0 OK; ADS 8 requests, 0 errors** |

Controls (same harness/EDS/route): WrrLocality + RoundRobin child
works — 294 attempts, a=214/b=80 (**a-share 0.728 ≈ 300:100
locality weight**, i.e. locality weight scales the ring the same
way through the wrapper); legacy direct ring_hash works (L350 §6,
0.730). The wedge is specific to RingHash as the endpoint-picking
child.

### Root cause

Two missing links in the IDLE-exit chain, both verified at HEAD
`507a9537`:

1. **WrrLocality builds a `weighted_target_experimental` child
   internally** (`src/core/load_balancing/xds/xds_wrr_locality.cc:183-191`
   — constructs the `weighted_target_experimental` config with the
   child policy per locality).
2. **`WeightedTargetLb::UpdateStateLocked` installs a `QueuePicker`
   whenever children are IDLE or CONNECTING**
   (`src/core/load_balancing/weighted_target/weighted_target.cc:442`,
   inside the `GRPC_CHANNEL_CONNECTING` / `GRPC_CHANNEL_IDLE`
   cases of the connectivity switch) — picks queue without ever
   reaching a child picker.
3. **RingHash triggers endpoint connections only from its Picker**
   (`src/core/load_balancing/ring_hash/ring_hash.cc:367`,
   `RequestConnectionForEndpoint` on the IDLE branch of the pick
   loop) **and has no `ExitIdleLocked` override** — the base is a
   no-op (`src/core/load_balancing/lb_policy.h:428`,
   `virtual void ExitIdleLocked() {}`).
4. The `QueuePicker` does call the parent's `ExitIdleLocked` on
   first pick, but `WeightedTargetLb` also has no such override, so
   the call dies in the no-op at both links.

Deadlock: QueuePicker waits for a state change; the state change
needs a connection; the connection needs a pick to reach the RH
Picker; picks never reach it. RoundRobin escapes because its
endpoint handler calls `ExitIdleLocked()` on IDLE
(`src/core/load_balancing/round_robin/round_robin.cc:298`); the
legacy ring_hash path escapes because the channel's pick reaches
the RH Picker directly.

### Impact

Medium. Total channel blackhole from a valid, ACKed control-plane
config (both policies supported/documented, no error signal); no
crash/corruption; recoverable by config change; needs the specific
policy combination, not attacker-reachable from the data plane. Any
deployment combining WrrLocality with a RingHash child gets a
channel that never serves a single RPC.

### Why Medium, not High / not Low

- Not High: no crash, corruption, or data-plane trigger; the
  config is operator-supplied (control plane), the failure is
  recoverable by a config change, and the combination is specific
  (WrrLocality + RingHash child).
- Not Low: it is a total, silent blackhole — 0 OK in 6 wedged runs
  across two topologies, with the control plane reporting the
  config as valid (ACKed, 0 errors). A supported policy
  combination that can never serve traffic is a real defect, not a
  cosmetic deviation.

### Fix

Both links need fixing (source-level sketch — NOT build-verified
in-sandbox; no C++ build exists here, CI must validate it). No diff
was generated for this pack (git work forbidden for this worker).

1. **`WeightedTargetLb::ExitIdleLocked` forwarding:** add an
   `ExitIdleLocked()` override to `WeightedTargetLb` that forwards
   to its children (the weighted-target children holding the
   endpoint-picking policies), so a `QueuePicker` pick on an IDLE
   weighted-target child actually reaches the child policy.
2. **`RingHash::ExitIdleLocked` triggering connections:** add an
   `ExitIdleLocked()` override to `RingHash` that triggers
   connection attempts on IDLE endpoints (the same
   `RequestConnectionForEndpoint` call its Picker makes at
   `ring_hash.cc:367`), so the policy can leave IDLE without a
   pick reaching its Picker. Note the TF/CONNECTING-only workaround
   in `UpdateAggregatedConnectivityStateLocked` does not cover IDLE
   — the override must cover the IDLE case explicitly.

Either change alone leaves one dead link; both are required. An
alternative single-site fix — a delegating picker in
weighted_target for the IDLE case that forwards picks to the child
picker — would also close the wedge, but the two-override fix is
the one that matches how RoundRobin already escapes (its endpoint
handler calls `ExitIdleLocked()` on IDLE).

### Tests

- xDS end-to-end test (new): CDS WrrLocality + RingHash child,
  two localities, header hash policy — assert RPCs complete (and
  the locality split matches the configured weights, ~300:100)
  instead of all hanging to deadline. The `rh_wrrloc_poc` leg is
  the scenario; the fake-ADS harness in `lanes/L372/` is the
  shape to port.
- Single-locality variant (`rh_wrrloc_two` shape): 2 endpoints,
  one locality — assert RPCs complete.
- Unit test: `WeightedTargetLb::ExitIdleLocked` forwards to
  children; `RingHash::ExitIdleLocked` moves IDLE endpoints to
  CONNECTING (subchannels created).
- Existing tests must keep passing, in particular the
  WrrLocality + RoundRobin control (locality-weight split) and the
  legacy direct ring_hash tests.

### Honest limits (read before filing)

- **The fix is source-level and NOT build-verified in-sandbox.**
  CI must validate the sketch and the tests.
- **Service-config `weighted_target_experimental` +
  `ring_hash_experimental` is the same code path but was NOT
  tested live** — no hierarchical-address resolver exists in the
  Python client, so that shape is an inference from the shared
  `WeightedTargetLb`/`RingHash` code, not a live leg. The filing
  should state this as an expected-same-path note, not a verified
  reproduction.
- The wedge was re-proven 5× after two harness/builder bugs were
  fixed mid-lane (missing Cluster.type; legacy RingHash field
  numbers) — the first-run failures were harness bugs, not gRPC;
  only the post-fix runs are cited.
- L212-C2 was NOT reproduced this lane (0/1, clean) and is not
  part of this pack.

### Relationship to earlier reports

- **Predecessor L350 (load-balancing-18, NO-HIGH):** every L350
  residual was worked live except the two carried items. The
  legacy direct ring_hash control (0.730 split) and the WrrLocality
  + RoundRobin control both come from L350's harness line.
- **Same-lane inventory (§7):** 22 silently-ignored xDS fields
  (4 known + 18 new, incl. RingHash LB-policy
  `use_hostname_for_hashing` (4), `hash_balance_factor` (5),
  `consistent_hashing_lb_config` (6),
  `locality_weighted_lb_config` (7) — the converter reads only
  hash_function/minimum/maximum). The inventory is a separate
  coordinator decision; this pack does not file it.
- **Adjacent live results, same lane:** `weighted_target` as a CDS
  `load_balancing_policy` is **unreachable via xDS at all** (CDS
  NACK live — "no supported load balancing policy config found";
  no WeightedTarget factory in the xDS LB policy registry, no
  weighted_target upb header in-tree) — so WrrLocality is the only
  reachable locality-weight wrapper, which is why the wedge
  matters. 17 nested WrrLocality wrappers NACK at the max-recursion
  depth of 16 (`xds_lb_policy_registry.cc:39-42`).
- **Nearest upstream report (dup screen):** #31766 (closed,
  "Crash In RingHash Picker") — a picker crash, not a wedge; cite
  and distinguish. No other RingHash/WrrLocality hang report
  exists in the screen.

## What NOT to include

- Do NOT claim the fix is build-verified — it is a source-level
  sketch; CI must validate it.
- Do NOT claim the service-config weighted_target + ring_hash
  shape was tested live — it was not (inference only).
- Do NOT fold in the 22-field silently-ignored inventory or the
  L212-C2 non-reproduction — separate items, coordinator-owned.
- Do NOT file without the parent decision (row 567) and a fresh
  GitHub API dup screen immediately before filing.

## Dup screen

Fresh GitHub API `search_issues` screen run by this worker,
2026-12-05 ~17:0x PKT (queries contain no parens; result JSON
unescaped from the double-escaped envelope before parsing; the
first attempts hit the API rate limit and were retried after the
reset window, per the 403-retry rule). Upstream AND our own open
PRs screened.

| # | Query | total_count | Verdict |
|---|---|---|---|
| 1 | `repo:grpc/grpc WrrLocality RingHash hang wedge` | **1** | No match. Sole hit: #31766 [closed] "Crash In RingHash Picker" — a picker crash, not an IDLE wedge; different failure, different fix site. |
| 2 | `repo:grpc/grpc weighted_target RingHash IDLE ExitIdleLocked` | **0** | No hits at all. |
| 3 | `repo:grpc/grpc author:Subhan1794 WrrLocality RingHash` | **0** | No own-PR overlap. |

**Dup screen verdict: CLEAN — no matching open upstream report and
no overlap with our own open PRs (#44083–#44116) or issue #44099.**
Nearest neighbour to cite in the filing: #31766 (closed,
distinguished above). NOTE: this screen was run at pack time; the
PR-direct rule still requires a FRESH screen immediately before
filing.

## Live verification (this pack, 2026-12-05 ~17:0x PKT)

- Lane note read in full
  (`lanes/L372/L372-load-balancing-19-NOTE.md`, §2–§9); numbers
  re-confirmed from the note (6 wedged runs 12/12, 3/3, 12/12,
  6/6, 3/3, 12/12 DEADLINE_EXCEEDED; controls 294 attempts
  a-share 0.728, legacy 0.730; model 39/39 ×2).
- Fix sites verified firsthand at HEAD `507a9537` via
  raw.githubusercontent.com:
  - `src/core/load_balancing/xds/xds_wrr_locality.cc:183-191`
    builds the `weighted_target_experimental` child config
    (path found via GitHub code search — the lane's bare
    `xds_wrr_locality.cc` resolves here at HEAD).
  - `src/core/load_balancing/weighted_target/weighted_target.cc:442`
    `QueuePicker` installed for `GRPC_CHANNEL_CONNECTING` /
    `GRPC_CHANNEL_IDLE` (switch at :439-443; `UpdateStateLocked`
    at :362).
  - `src/core/load_balancing/ring_hash/ring_hash.cc:367`
    `RequestConnectionForEndpoint(endpoint_info.endpoint)` on the
    IDLE branch; NO `ExitIdleLocked` override anywhere in
    `ring_hash.cc` (only call site is `:569`
    `child_policy_->ExitIdleLocked()`).
  - `src/core/load_balancing/lb_policy.h:428`
    `virtual void ExitIdleLocked() {}` (no-op base).
  - `src/core/load_balancing/round_robin/round_robin.cc:298`
    `ExitIdleLocked()` called when a child reports IDLE.
- No files deleted, no PR/issue filed, no git work, no credentials
  used, no schedules created, no C++ build attempted.
