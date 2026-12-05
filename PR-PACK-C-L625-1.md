# PR PACK — C-L625-1: `failure_percentage_threshold` > 100 is accepted by the xDS cluster parser (wrong-variable check) and then rejected by the OD LB parser — whole-cluster outage with a CDS ACK

**Status: LIVE-VERIFIED Medium, PR-READY. The dup screen below was run FRESH for this pack (2026-12-05) — CLEAN. A fresh dup screen must still run immediately before filing, per the PR-direct rule. No diff is attached to this pack (no git work was done by this worker, per task); the fix is a one-line change given below and must be turned into a real diff + `git apply --check` by the parent/coordinator before filing.**

- Candidate: C-L625-1 (lane L625, note `lanes/L625/L625-health-28-NOTE.md` §1/§1b; GRPC.xlsx row 801, Medium, "Verified — live (PR pack owed)").
- Live PoC: fake ADS + real C-core clients over `[::1]`, released grpcio 1.86.0 wheel. Evidence: `lanes/L625/l625_od_matrix2.py` (19-variant OD boundary driver), `l625_od_recover.py` (bad-CDS → fix-CDS recovery); logs `logs/od-matrix2.out`, `logs/od-recover1.out`, per-variant `.ads.log` files; model `l625_model.py` (86 checks; run1 PASS=77 FAIL=9, all 9 dispositioned standalone in note §6).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fix sites verified firsthand by this worker via curl from `raw.githubusercontent.com/grpc/grpc/507a9537…` (curl default UA). The lane verified at `5bf167f6`; later lanes re-verified this finding live **at HEAD `507a9537`** (sheet row 801 annotations: L672, L693, L743, L785, L807, L851, L859, L866 — see "Re-verification history").

## Proposed PR title

`[xds] Validate failure_percentage_threshold (not enforcement_percentage) in the cluster parser`

## Proposed PR body (paste-ready, professional)

### Issue

`failure_percentage_threshold` > 100 in an xDS cluster's outlier-detection config is **accepted** by the xDS cluster parser — it checks the wrong variable — and then **rejected** by the outlier-detection LB policy parser. The failed child-policy parse fails the whole cluster: **every RPC on the cluster fails with INTERNAL "error parsing child policy config", including RPCs to healthy endpoints — while the control plane holds a CDS ACK** (no NACK), so it has no signal anything is wrong. The outage lasts as long as the bad CDS is live.

### Reproduction (live, fake ADS, real C-core client)

19-variant OD boundary matrix (`l625_od_matrix2.py`, fake ADS, P0–P4 + fail phase per variant). The contrast is the finding — two sibling misconfigurations, two opposite client behaviours:

| Variant | Config | Result |
|---|---|---|
| `fp-thresh0` | threshold=0, reqvol=10, fail 40 | eject, final_A=0 (any failure% > 0 ejects) |
| `fp-thresh100` | threshold=100, fail 40 | NO eject, final_A=10 (boundary: (100−success) > 100 never true) |
| **`fp-thresh101`** | **threshold=101, fail 40** | **OUTAGE: final_A=0 final_B=0 ERR=20, INTERNAL "error parsing child policy config … [field:failurePercentageEjection.threshold error:value must be <= 100]", NACK=False (client ACKed the CDS)** |
| **`fp-thresh200`** | **threshold=200, fail 40** | **OUTAGE, same INTERNAL error, NACK=False** |
| `fp-enf101` | enforcing_failure_percentage=101 | **NACK-clean: NACK=True, old config retained, final_A=10, no INTERNAL error** |
| `fp-maxpct101` | max_ejection_percent=101 | **NACK-clean: NACK=True, final_A=10** |
| `fp-interval-neg` | interval=−1 s | **NACK-clean: NACK=True, final_A=10** (xDS validation: seconds in [0, 315576000000]) |
| `fp-base-neg` | base=−1 s | **NACK-clean: NACK=True, final_A=10** |

Reproduced end-to-end ×3 (driver thresh101, driver thresh200, standalone debug thresh101b). **Recovery leg** (`l625_od_recover.py`, `logs/od-recover1.out`): same channel, bad CDS → 20/20 INTERNAL; corrected CDS (threshold=50, `force_cds()` re-push) → 10/10 then 10/10 again, `recovered=True`. The ADS log for the outage shows `ADS-REQ type=Cluster nonce='2'`, no `error_detail` — the client ACKed the bad CDS.

**Re-verification history at HEAD `507a9537` (sheet row 801 annotations — all live, all still reproducing):**
- L672: OD matrix 19/19; thresh101/200 reproduce exactly (final_A=0 final_B=0 ERR=20, INTERNAL threshold error, CDS ACK with zero ERR= lines in the ADS log); recovery reproduced (corrected CDS threshold=50 → 10/10 ×2). Parser check still wrong-variable; #43990 did not touch the file.
- L693: threshold=4294967295 (2³²−1) OUTAGE (same INTERNAL error, NACK=False — the wrong-variable check passes any uint32); enf=100 + thresh=101 OUTAGE (the check passes at the enf=100 boundary too).
- L743: enf=0 drops the FP block (no eject, no outage even with threshold=101); enf=1 + threshold=101 OUTAGE; FP+SR threshold=101 OUTAGE; maxpct=2³²−1 NACKs. Static: the OD block is the ONLY proto-derived verbatim-numeric path into LB JSON (`cds.cc:576-640`), and the FP-threshold line is the SOLE wrong-variable `> 100` check in the xds/LB parsers (8 sites audited).
- L785: thresh=99 ejects / thresh=100 never ejects (strict `>` — failure% can never exceed 100, the exact boundary); thresh=101 + enf=100 outages (canonical). `> 100` audit re-confirms exactly L743's 8 sites, zero drift.
- L807: FP+SR blocks independent/OR'd (FP-thresh=100 inert + SR-stdev=500 ejects); FP-thresh=101 + SR-stdev=500 still outages (wholesale LB rejection dominates). Matrix6 re-run 9/9 (third 9/9).
- L851/L859/L866: matrix7/od6-matrix re-verified 8/8; `> 100` audit zero-drift (exactly L743's 8 sites, full-tree sweep zero new sites).

### Root cause

`src/core/xds/grpc/xds_cluster_parser.cc`, threshold block, verified firsthand at HEAD `507a9537` (`:680-690`):

```cpp
auto threshold = ParseUInt32Value(
    envoy_config_cluster_v3_OutlierDetection_failure_percentage_threshold(
        outlier_detection));
if (threshold.has_value()) {
  failure_percentage_ejection.threshold = *threshold;
  if (*enforcement_percentage > 100) {          // <-- WRONG VARIABLE: should be *threshold
    ValidationErrors::ScopedField field(
        &errors, ".failure_percentage_threshold");
    errors.AddError("value must be <= 100");
  }
}
```

The check tests `*enforcement_percentage` under a `.failure_percentage_threshold` error scope. So a `failure_percentage_threshold` of 101..4294967295 passes xDS validation silently whenever `enforcing_failure_percentage <= 100` (including the enf=100 boundary and the enf=0 case — though enf=0 drops the FP block entirely, so no outage there). The sibling fields are validated correctly in the same function (`:626` enforcing_failure_percentage, `:658` max_ejection_percent — both `> 100` → error), which is why they NACK cleanly.

The LB JSON parser validates the threshold **correctly** — `src/core/load_balancing/outlier_detection/outlier_detection.cc`, `FailurePercentageEjection::JsonPostLoad` (`:1188-1195`, verified firsthand):

```cpp
if (enforcement_percentage > 100) { … errors->AddError("value must be <= 100"); }
if (threshold > 100) {
  ValidationErrors::ScopedField field(errors, ".threshold");
  errors->AddError("value must be <= 100");
}
```

…but a failed child-policy parse fails the **whole** cluster config, so the LB-level rejection — which should have been caught one layer up — takes down every RPC on the cluster instead of just rejecting the bad field.

### Impact

One bad OD field (accepted by any control plane that does not itself validate threshold ≤ 100 — note Envoy's own PGV for this field is what a control plane would rely on, and gRPC's xDS parser is the client's last validation line) takes down the whole cluster for **all** gRPC xDS clients, silently: the control plane sees an ACK and has no signal anything is wrong, while every RPC — including to healthy endpoints — fails INTERNAL. The outage is reversible by a config correction (recovery leg: corrected CDS → 10/10, ×2). Severity reasoning (Medium, not High): the trigger is a control-plane/operator misconfiguration, not remote-attacker input; the cluster recovers on a corrected push; no data corruption, no privilege or bypass. The ACK-with-outage combination is what lifts this above a mere validation nit.

### Fix

One line in the xDS parser — check `*threshold > 100` instead of `*enforcement_percentage`:

```diff
--- a/src/core/xds/grpc/xds_cluster_parser.cc
+++ b/src/core/xds/grpc/xds_cluster_parser.cc
@@ -682,7 +682,7 @@
         if (threshold.has_value()) {
           failure_percentage_ejection.threshold = *threshold;
-          if (*enforcement_percentage > 100) {
+          if (*threshold > 100) {
             ValidationErrors::ScopedField field(
                 &errors, ".failure_percentage_threshold");
             errors.AddError("value must be <= 100");
```

After the fix, threshold=101 is NACKed like its siblings (enforcing=101, maxpct=101), the previous good config stays live, and RPCs keep working. **No diff is attached to this pack** (no git work by this worker, per task) — the diff + `git apply --check` are owed by the parent/coordinator, and CI must validate it (no C++ build exists in-sandbox). The one-line change is trivially reviewable; the risk is essentially nil beyond the test below.

### Tests

Natural home: `test/core/xds/xds_cluster_parser_test.cc` (or the xDS cluster-parser unit tests — confirm the exact file in CI/review). Proposed regression test (DRAFT sketch — not compiled or run in-sandbox; CI must validate):

1. Cluster with `failure_percentage_threshold=101`, `enforcing_failure_percentage=100` → parser must produce a validation error on `.failure_percentage_threshold` (before the fix: parses cleanly, no error).
2. Control: threshold=100 + enforcing=100 → parses cleanly (boundary: 100 is valid).
3. Control: threshold=50 + enforcing=101 → error on `.enforcing_failure_percentage` (unchanged behaviour — the sibling check still works).
4. End-to-end (the live shape): fake ADS pushes threshold=101 CDS → client must NACK (not ACK) and RPCs to healthy endpoints must keep succeeding (before the fix: ACK + 20/20 INTERNAL).

### Relationship to earlier reports

- **C-L625-2 (Medium, pack-supporting for C-L187-1 — NOT a new row):** stock `HealthServicer.Watch` wedges on simultaneous Watch opens (n=200: only 3–26 of 200 streams get a first frame within 30 s, ×5; n=20: 2–6 of 20; n=10: 3 of 4 runs wedge; corrected fix serves 200/200 in ≤0.65 s, ×3). Same root cause as C-L187-1 (initial send under `_lock`), new trigger — annotation on C-L187-1 (row 319), NOT a separate bug, and NOT fixed by this diff. Its PR-pack decision (R-L601-1/R-L625-1) is coordinator-owned and separate.
- **L562 propose-rows (interval=0 spin, max_pct=0 loophole):** re-verified in the L625 model, stand unchanged, not part of this PR.
- **Note-only companions (do NOT file):** (a) `minimum_hosts` default 5 (2-endpoint clusters never eject unless the operator lowers it — sourced default, arguably intended); (b) `consecutive_5xx` / `split_external_local_origin` silently ignored by the xDS parser and the OD LB (structural — zero references in either file, only the generated upb accessor — no demonstrated impact); (c) the NACK re-send loop (~190/s when an ADS harness re-sends a rejected CDS on every NACK — largely a harness artifact; fixed in both ADS harnesses by L693, all four nack variants now draw exactly 1 ERR= line).

### Honest limits (read before merging)

- **The fix is a one-line source change, NOT build-verified and NOT diffed in-sandbox** — no C++ build exists here; CI must validate.
- **Two harness bugs in the original L625 lane are disclosed in the lane note (§1a) and do not affect this finding:** (a) the ADS `_watcher` used bare `state` instead of `self.state` and died after its first push, voiding the first matrix run's thresh0/thresh100 lines — the thresh101/200 outage legs ran from a debug copy made BEFORE that patch landed, so their watcher was intact (ADS logs show the full push sequence); (b) the matrix driver overwrote the neg-duration variants' interval/base with defaults, voiding the first run's two "mismatch" lines — both re-ran 1/1 MATCH after the fix. The outage itself was reproduced ×3 plus the recovery leg, and re-verified live at HEAD `507a9537` by six later lanes (L672–L866).
- **The `fp-reqvol1-thresh1` variant was removed from the L693 matrix** (a coin flip by construction — a single RPC round-robins to B half the time); its f10 sibling ejects deterministically and is the proof. Not a finding.

## What NOT to include

- Do NOT claim the fix is build-verified or attach a diff from this pack — none exists.
- Do NOT file C-L625-2 / C-L187-1 in this PR — separate pack decision (R-L625-1), same file area but a Python health-service fix, not a C++ parser fix.
- Do NOT row `minimum_hosts` default-5, `consecutive_5xx`/`split_external_local_origin` ignored, or the NACK-storm observation as defects — all note-only.
- Do NOT claim the outage is attacker-triggerable — the trigger is a control-plane/operator misconfiguration.

## Dup screen (fresh, this pack, 2026-12-05 ~17:0x PKT, GitHub API `search_issues`, per_page 10, no parens in queries)

| Query | total_count | Top hits (all inspected) |
|---|---|---|
| `repo:grpc/grpc failure_percentage_threshold outlier detection` | 1 | #32967 [closed] "Segfault when using outlier detection LB with pick_first" — a segfault in OD+pick_first, not a threshold-validation split-brain |
| `repo:grpc/grpc xds_cluster_parser threshold 100` | 3 | #24092 [closed] "xds_end2end_test flake"; #29583 [closed] "Request failed and ResourceTimer report timeout when restart XDS server"; #25897 [closed] "xds_end2end_test crash" — all test flakes/crashes, none about threshold validation |
| `repo:grpc/grpc outlier detection child policy parse failure` | 1 | #32967 (above) |
| `repo:grpc/grpc author:Subhan1794 outlier detection` | 0 | No own open PR/issue on this surface |

**Dup verdict: CLEAN.** No open upstream issue/PR and none of our own open PRs matches the wrong-variable threshold check / ACK-with-outage split-brain. (One query hit a transient 403 during the screen and was retried after ~30 s; the totals above are from successful retries.)

## Live verification (this pack, 2026-12-05)

- Lane note read in full (`lanes/L625/L625-health-28-NOTE.md`, 664 lines); sheet row 801 read firsthand (including L672–L866 re-verification annotations at HEAD `507a9537`).
- Fix sites verified firsthand via curl from `raw.githubusercontent.com/grpc/grpc/507a953784e9ea8e02b2bae95f0c0568eb1b6ac1/…`: `xds_cluster_parser.cc` threshold block `:680-690` (`if (*enforcement_percentage > 100)` under the `.failure_percentage_threshold` scope; sibling correct checks `:626`, `:658`), `outlier_detection.cc` `JsonPostLoad` `:1188-1195` (`threshold > 100` → error).
- No files deleted, no PR/issue filed, no git work, no credentials used, no schedules created.
