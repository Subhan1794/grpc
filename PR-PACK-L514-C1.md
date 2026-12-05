# PR PACK — L514-C1: Nested `wrr_locality(wrr_locality(RingHash))` wedges identically to flat `wrr_locality(RingHash)` — CDS swap into it does not recover

**Status: LIVE-VERIFIED Medium. PACK READY as a COMBINED PR with L372-C1 — DO NOT file standalone without the parent/coordinator decision (sheet row 688: "PR pack decision owed to parent; same fix family as L372-C1 — one PR may cover both"). The live wedge is verified; the lane note's mechanism statement is CORRECTED in this pack (see "Mechanism correction" — the fix site is NOT what the lane note said). No diff is attached to this pack (no git work was done by this worker, per task); the fix is given as a precise code sketch below and must be turned into a real diff + `git apply --check` by the parent/coordinator before filing.**

- Candidate: L514-C1 (lane L514, note `lanes/L514/L514-load-balancing-23-NOTE.md` §4/§5; GRPC.xlsx row 688, Medium, "Verified — live (PR pack decision owed to parent; same fix family as L372-C1 — one PR may cover both)").
- Live PoC: in-sandbox against locally-built servers only (grpcio 1.86.0 wheel, raw-socket HTTP/2 on loopback/UDS, PH2). Evidence: lane drivers `lanes/L514/l514_wrr.py`, `l514_xds.py`, `l514_fake_ads.py`; scenarios `scen_wedge_nested.json`, `plan_wedge_recover_nested.json`, `plan_wedge_nested.json`; logs `logs/l514_xds_*.log`; model `l514_model.py` 43/43 PASS ×2.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fix sites verified firsthand by this worker via curl from `raw.githubusercontent.com/grpc/grpc/507a9537…` (curl default UA). NOTE on HEAD: the lane itself verified at `5bf167f6`; the fix-site pins below are re-verified at the task HEAD `507a9537` and match.

## Proposed PR title

`[LB] Forward ExitIdle through weighted_target so RingHash under wrr_locality can connect`

(If filed combined with L372-C1, the title should name the flat case first; the nested case is the same fix.)

## Proposed PR body (paste-ready, professional)

### Issue

A cluster configured as nested `wrr_locality(wrr_locality(RingHash))` wedges identically to flat `wrr_locality(RingHash)`: every RPC hangs to its deadline forever, from the first RPC if the cluster is born in that configuration, and a CDS swap into the nested configuration does not recover an already-wedged cluster — even though the control plane ACKs every CDS update with zero errors.

### Reproduction (live, loopback, released grpcio 1.86.0, PH2)

60 s @ 1 rps, fixed hash `h1`, 5 s RPC timeout, single live backend `a`; CDS patch at t=20 s (driver applies it at the first loop iteration after t=20; a blocking 5 s-timeout attempt delays it to driver t≈24 s — recovery latency is measured from the scenario-file write, not from scheduled t=20).

| Leg | Shape | Result |
|---|---|---|
| `wedge_recover` (control) | mid-wedge recovery to `wrr_locality_pf` | RECOVERS: 4 DEADLINE_EXCEEDED, 36 OK; first OK t=24.10 s, 0.10 s after patch write |
| `wedge_recover_rr` | mid-wedge recovery to `wrr_locality_rr` | RECOVERS: 4 DEADLINE_EXCEEDED, 36 OK; first OK t=24.14 s |
| `wedge_recover_rh` | mid-wedge recovery to top-level `ringhash` | RECOVERS: 4 DEADLINE_EXCEEDED, 36 OK; first OK t=24.07 s |
| `wedge_recover_nested` | mid-wedge recovery to `wrr_locality(wrr_locality(RH))` | **DOES NOT RECOVER: 10/10 DEADLINE_EXCEEDED, first_ok None, a=0 hits, full 60 s; 12 ADS ACKs, 0 errors** |
| `wedge_nested_start` | nested config from birth (CDS v1) | **WEDGES FROM FIRST RPC: 10/10 DEADLINE_EXCEEDED, a=0** |
| `wedge_eds_only` | mid-wedge EDS-only patch (endpoints only) | DOES NOT RECOVER: 10/10 DEADLINE_EXCEEDED — the wedge lives in the LB policy, not the endpoint set |
| `wedge_swap_in` | start healthy `wrr_locality_pf`, patch to `wrr_locality_rh` at t=20 | **WEDGE APPEARS MID-RUN: attempts 1–21 OK (t=0–20.2 s), attempts 22–28 all DEADLINE_EXCEEDED (t=26.2–62.2 s), 0 OK after the swap** |

Re-verified still live 2026-12-05 (Batch 333, lane L543, sheet row 688 annotation): `wedge_recover_nested` 10/10 + `wedge_nested_start` 10/10 DEADLINE_EXCEEDED (12/8 ADS ACKs, 0 errors). Flat case L372-C1 re-verified the same day (`rh_wrrloc_poc` 10/10 DEADLINE_EXCEEDED, 8 ADS ACKs, 0 errors).

### Root cause

The ExitIdle chain from the channel to RingHash dead-ends at `weighted_target`, and RingHash itself has no ExitIdle override — so an idle RingHash child under `wrr_locality` never gets told to connect, picks queue forever in `weighted_target`'s `QueuePicker`, and the channel wedges. A second `wrr_locality` layer adds one more hop but does not change the outcome, because the hop that works is not the hop that is broken.

Chain, all verified firsthand at HEAD `507a9537`:

1. `xds_wrr_locality` **does** forward ExitIdle: `src/core/load_balancing/xds/xds_wrr_locality.cc:151-152` — `void XdsWrrLocalityLb::ExitIdleLocked() { if (child_policy_ != nullptr) child_policy_->ExitIdleLocked(); }` (declared `:113`). Its child is always `weighted_target_experimental` (`:183-191` in the L372-C1 row; `CreateChildPolicyLocked` builds `weighted_target_experimental`).
2. `weighted_target` **does not** forward ExitIdle: `src/core/load_balancing/weighted_target/weighted_target.cc` — `WeightedTargetLb` declares only `UpdateLocked` and `ResetBackoffLocked` overrides (`:121-122`); there is **no `ExitIdleLocked` override anywhere in the file** (the only `ExitIdleLocked` occurrence is `:607`, inside `WeightedChild::OnConnectivityStateUpdateLocked`, which forwards to the child only when the child *reports IDLE* via a connectivity-state update — not when the parent's `ExitIdleLocked()` is called). The base default applies: `src/core/load_balancing/lb_policy.h:428` — `virtual void ExitIdleLocked() {}` (no-op by default).
3. `weighted_target` installs a `QueuePicker` whenever its children are IDLE or CONNECTING (`weighted_target.cc:431-449`: `case GRPC_CHANNEL_CONNECTING: case GRPC_CHANNEL_IDLE: picker = MakeRefCounted<QueuePicker>(…)`), so picks never reach the RingHash picker — the only place RingHash triggers connections (`ring_hash.cc:367`, `RequestConnectionForEndpoint`; `ring_hash.cc:401-414`: IDLE endpoint → `RequestConnectionForEndpoint`, then `PickResult::Queue()`).
4. RingHash itself has **no `ExitIdleLocked` override** (`ring_hash.h`: zero occurrences, verified firsthand; the only `ExitIdleLocked` in `ring_hash.cc` is `:569`, inside `RingHashEndpoint::RequestConnectionLocked`, calling the *pick_first* child's ExitIdle). So even if ExitIdle reached RingHash, it would hit the base no-op.
5. Top-level RingHash recovers because of its own TF/CONNECTING workaround (`ring_hash.cc:925-955`, verified firsthand): when aggregated state is CONNECTING or TRANSIENT_FAILURE with no CONNECTING endpoint but an IDLE endpoint, it triggers a connection attempt on the idle endpoint — no ExitIdle needed. That workaround never fires under `wrr_locality`, because the aggregated state the channel sees is the `QueuePicker`'s, and picks never reach RingHash.

### Mechanism correction (read before filing — the lane note was wrong here)

The lane note (§1/§5) claimed "wrr_locality never forwards ExitIdle to its child (zero `ExitIdleLocked` references at HEAD)" and cited a `src/core/load_balancing/weighted_locality/` directory. **That directory does not exist.** The policy lives in `src/core/load_balancing/xds/xds_wrr_locality.cc`, and it **does** forward ExitIdle (`:151-152`, verified firsthand at `507a9537`). The lane's grep found nothing because it searched a nonexistent path — absence of a match is not evidence of absence of forwarding.

The corrected mechanism (above) is *consistent* with the live evidence and with the L372-C1 row, which already states the fix correctly: "Both ExitIdleLocked links are no-ops (neither weighted_target nor RingHash overrides the base no-op at lb_policy.h:428). Fix needs both links (or a delegating picker for the IDLE case)." The nested variant adds a working forwarding hop on top of the same two dead links, which is exactly why it wedges identically to the flat case. **Do NOT file a PR whose description says "wrr_locality does not forward ExitIdle" — that claim is false at HEAD and a maintainer will close it on that sentence alone.** The PR must say: `xds_wrr_locality` forwards, `weighted_target` drops it (no override), `RingHash` drops it too (no override).

### Impact

Total channel blackhole from a valid, fully-ACKed control-plane configuration: both policies are supported and documented, the CDS is accepted with zero errors, and every RPC on the cluster hangs to its deadline. A live cluster can be wedged mid-run by an ordinary CDS policy swap with no endpoint change (`wedge_swap_in`), and no endpoint-only (EDS) change can unstick it. Recoverable by a config change to a non-RingHash leaf (PF/RR/top-level-RH all recover in <0.2 s). No crash, no data corruption, no privilege issue — hence Medium, not High. The trigger is a control-plane configuration, not data-plane attacker input.

### Fix

Add the missing ExitIdle link(s). The minimal fix is an `ExitIdleLocked()` override on `WeightedTargetLb` that forwards to every (non-deactivated) `WeightedChild`'s child policy, mirroring the existing `ResetBackoffLocked()` forwarding (`weighted_target.cc:296`, `WeightedChild::ResetBackoffLocked` `:592`):

```cpp
// In WeightedTargetLb (weighted_target.cc), alongside ResetBackoffLocked():
void WeightedTargetLb::ExitIdleLocked() {
  for (const auto& [name, child] : target_map_) {
    if (child->child_policy() != nullptr) child->child_policy()->ExitIdleLocked();
  }
}
```

(Exact member names/iteration must be confirmed against `WeightedTargetLb`'s `target_map_` at filing time — the sketch above is the requirement, not a compile-tested diff; **no diff was produced by this worker and no C++ build exists in-sandbox, so CI must validate it.**)

The complementary fix — an `ExitIdleLocked()` override on `RingHash` that triggers `RequestConnectionLocked()` on its IDLE endpoints — closes the second dead link and makes the fix robust even when RingHash is nested under other non-forwarding parents. The L372-C1 row's recommendation stands: "Fix needs both links (or a delegating picker for the IDLE case)." One PR covering both L372-C1 (flat) and L514-C1 (nested) is coherent because the nested case exercises the same two dead links plus one working hop; the parent/coordinator decides whether to file them combined or separately. **Do not** file a fix that only adds forwarding to `xds_wrr_locality` — it already forwards, and such a diff would be a no-op.

### Tests

Natural home: `test/core/load_balancing/weighted_target_test.cc` (and/or `xds_wrr_locality` end-to-end tests). Proposed regression tests (DRAFT sketches — not compiled or run in-sandbox; CI must validate):

1. Unit: construct `weighted_target` with an IDLE child, call `ExitIdleLocked()` on the parent, assert the child's `ExitIdleLocked()` was invoked (before the fix it is never invoked — base no-op swallows it).
2. End-to-end (the live shape): xDS cluster `wrr_locality(wrr_locality(RingHash))` with one live backend; assert the first RPC completes OK instead of DEADLINE_EXCEEDED; and a mid-run CDS swap from `wrr_locality_pf` into the nested config still serves RPCs.
3. Control (must keep passing): flat `wrr_locality(RingHash)` recovers under the same fix (L372-C1), and `wrr_locality(RoundRobin)` / `wrr_locality(PickFirst)` behaviour is unchanged.

### Relationship to earlier reports

- **L372-C1 (row 567, Medium, VERIFIED live, pack decision parent-owned): the flat case of the same bug.** Same root cause (the two dead ExitIdle links), same fix. L514-C1 is the nested variant proving the dead links are the whole story: adding a *working* forwarding hop (`xds_wrr_locality`) changes nothing, because the chain still terminates at `weighted_target`'s no-op. File together if the parent agrees; do not file L514-C1 as if it were an independent bug.
- **L446-C1 (Low, SR max_pct=0 loophole, re-verified live §3):** unrelated — SR ejection cap, same lane only. Not fixed by this diff.
- **SR max_pct edges / zero-variance threshold degeneracy (§2):** no new row; the cap formula `max(1, ceil(max_pct·n/100))` is confirmed live at n=5 (pct 0, 1, 100) and n=100. The single/all-fail non-ejection is a threshold degeneracy (`0 < 0` false), not a cap effect — coordinator decision whether it deserves a doc note. Not part of this PR.
- **Aggregate depth boundary (§7):** deep15 OK, deep16/17 ERR `aggregate cluster graph exceeds max depth` (75/75 ERR UNAVAILABLE) — stands, unrelated.

### Honest limits (read before merging)

- **The fix is a source-level sketch, NOT build-verified and NOT diffed in-sandbox**: no C++ build exists here, no git work was done for this pack (per task), so CI must validate the fix and the regression tests.
- **The defect IS confirmed in built C-core**: the released grpcio 1.86.0 wheel wedges 10/10 on the nested config (and 10/10 from birth), with all controls recovering in <0.2 s in the same harness.
- **The lane note's mechanism was wrong** (see "Mechanism correction"); this pack re-pins the mechanism firsthand at HEAD `507a9537`. The live numbers are unaffected by the correction.
- **The t=20 s patch timing is a driver artifact** (blocking 5 s-timeout attempt delays the patch to driver t≈24 s); recovery latency is measured from the scenario-file write.
- **SR legs `sr_pct0_allfail` (first run) is VOID** (plan bug: backend "a" on port 56000 while EDS advertised 56001–56005) and `sr_pct100_2fail` (factor 1900) is CONFOUNDED (threshold −33.08, zero candidates regardless of max_pct) — both superseded by clean reruns; neither affects L514-C1.

## What NOT to include

- Do NOT claim `wrr_locality` / `xds_wrr_locality` does not forward ExitIdle — it does (`xds_wrr_locality.cc:151-152`). Do NOT cite the nonexistent `weighted_locality/` directory.
- Do NOT file L514-C1 standalone without the parent/coordinator's combined-vs-separate decision (row 688).
- Do NOT claim the fix is build-verified or attach a diff from this pack — none exists; the diff is owed by the parent/coordinator.
- Do NOT row the SR max_pct edges, the zero-variance degeneracy, or the aggregate-depth boundary as part of this PR.
- Do NOT conflate with L446-C1 (SR cap loophole, Low) — different mechanism, different fix.

## Dup screen (fresh, this pack, 2026-12-05 ~17:0x PKT, GitHub API `search_issues`, per_page 10, no parens in queries)

| Query | total_count | Top hits (all inspected) |
|---|---|---|
| `repo:grpc/grpc wrr_locality RingHash ExitIdle` | 1 | #35398 [closed] "Potential GRPC-go deadlock between exit and enterIdleMode" — grpc-go, unrelated |
| `repo:grpc/grpc RingHash weighted locality wedge idle` | 0 | — |
| `repo:grpc/grpc xds_wrr_locality ExitIdleLocked` | 4 | #37673 [closed] "Missed nullptr checks in MaybeUpdateConnectivityStateLocked() RR lb_policy functions"; #35398 (above); #408 [closed] "allocate_wfd/free_wfd lock is a high source of contention"; #3512 [closed] "rr_exit_idle is not tested" — none is a RingHash/wrr_locality wedge or an ExitIdle-forwarding fix |
| `repo:grpc/grpc author:Subhan1794 ring hash` | 0 | No own open PR/issue on this surface |

**Dup verdict: CLEAN.** No open upstream issue/PR and none of our own open PRs (#44083–#44116 + issue #44099) matches the nested (or flat) RingHash wedge. (Several queries hit transient 403s during the screen and were retried after ~30 s; the totals above are from successful retries.)

## Live verification (this pack, 2026-12-05)

- Lane note read in full (`lanes/L514/L514-load-balancing-23-NOTE.md`, 254 lines); sheet row 688 + L372-C1 row 567 read firsthand (row 567's mechanism statement cross-checked against source).
- Fix sites verified firsthand via curl from `raw.githubusercontent.com/grpc/grpc/507a953784e9ea8e02b2bae95f0c0568eb1b6ac1/…` (curl default UA): `xds_wrr_locality.cc` ExitIdleLocked `:113` decl / `:151-152` fwd; `weighted_target.cc` overrides `:121-122` (UpdateLocked, ResetBackoffLocked only), ExitIdle call site `:607` (state-update path only), QueuePicker `:431-449`, ResetBackoff fwd `:296`/`:592`; `lb_policy.h:428` base no-op; `ring_hash.h` zero `ExitIdleLocked` occurrences; `ring_hash.cc:569` (endpoint→pick_first), `:367`/`:401-414` (picker triggers connections), `:925-955` (TF/CONNECTING workaround).
- Evidence files spot-checked: model `l514_model.py` asserts 43 checks (§1: 2+5+9+8+19); lane logs directory `lanes/L514/logs/` (87 files) present.
- No files deleted, no PR/issue filed, no git work, no credentials used, no schedules created.
