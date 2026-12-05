# PR PACK — L240-C1: Oversized NACK generalises to CDS, LDS and RDS — a giant INVALID resource of any type makes the client unable to NACK

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — a fresh dup screen WAS run for this pack (see "Dup screen"
below, 2026-12-05); the coordinator/parent files; this worker only drafts
(no git work, no diff built — the fix below is a sketched change, not a
built/tested diff).**

- Candidate: L240-C1 (lane L240, note `lanes/L240-xds-11-NOTE.md`;
  GRPC.xlsx row 391: Medium, "Verified — live (PR pack owed, parent files)").
- Live PoC: released grpcio 1.86.0 wheel (`poc-venv`), raw-socket HTTP/2
  fake xDS on UDS, loopback only. Evidence: `lanes/L240/poc/run_l240_{rds,cds,lds}_mb_{under,over}.log`,
  `poc/ads_requests_{rds,cds,lds}_mb_{under,over}.jsonl`,
  `poc/scenario_{rds,cds,lds}_mb_{under,over}.json`, checker
  `lanes/L240/l240_checker.py` (**46 checks, PASS ×2**, byte-identical runs).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (fix site verified
  firsthand at this HEAD by this worker via raw.githubusercontent.com —
  see "Live verification (this pack)").

## Proposed PR title

`[xDS] Cap/truncate the NACK error_detail so an oversized invalid resource can still be NACKed`

## Proposed PR body (paste-ready, professional)

### Issue

The oversized-NACK failure (L219-C2, EDS) is type-universal: a giant
invalid resource of ANY ADS type — RDS, CDS or LDS — makes the xDS
client unable to NACK it. The NACK's `error_detail` grows with the
invalid resource until the NACK itself exceeds the server's 4 MiB
receive cap and is rejected. The client keeps re-parsing, re-NACKing,
and re-dying; the control plane never receives a NACK, so it cannot
see the rejection or roll back.

### Reproduction (live, loopback, released grpcio 1.86.0)

Calibration (N=200 each, all NACKs land, all 200 errors present):
per-error cost ≈ 118 B/route (RDS), ≈ 143 B/cluster (CDS),
≈ 495 B/listener (LDS — each bad listener yields *two* errors: missing
`route_config`/`rds` + unsupported filter type). Exact message builders
were validated byte-for-byte against the observed N=200 NACKs
(reconstruction == observed for all three types), then used to pick
under/over pairs straddling the cap.

| Type | Invalid shape | Under N | Predicted NACK | Observed | Over N | Observed |
|---|---|---|---|---|---|---|
| RDS | N routes, each bad-denominator `runtime_fraction` | 35,500 | 4,178,015 B | **NACK lands, 4,178,015 B exactly** | 35,800 | **0 NACKs**, server rejects `4213501 vs. 4194304` (predicted wire 4,213,509; Δ8 B) |
| CDS | N clusters, each `lb_policy=1` (unsupported) | 29,400 | 4,182,011 B | **NACK lands, 4,182,011 B exactly** | 29,600 | **0 NACKs**, server rejects `4210690 vs. 4194304` (predicted 4,210,705; Δ15 B) |
| LDS | N listeners, each unsupported-filter HCM | 8,400 | 4,155,815 B | **NACK lands, 4,155,815 B exactly** | 8,500 | **0 NACKs**, server rejects `4205400 vs. 4194304` (predicted 4,205,409; Δ9 B) |

In every over leg the invalid resource's DiscoveryResponse itself stays
well under the cap (RDS DR ≈ 1.22 MB, CDS DR ≈ 2.56 MB, LDS DR ≈ 2.38 MB),
so the client parses it, builds the giant NACK, and the *send* fails —
this is the C2 shape, not the L203-C1 receive-cap shape. Retry timers
in all three over legs stay flat ~1 s (a good response is decoded on
each stream before the killer NACK send fails, resetting backoff —
see L240 §R-L219-4: `OnCallFinishedLocked` resets the backoff iff the
dying stream delivered at least one decodable response).

Per-type knife-edges (±1, L286): K_RDS = 86, K_CDS = 79, K_LDS = 85,
K_EDS = 94 (EDS edge: N=39,302 lands, N=39,303 dies). All four types
now have ±1 knife-edges; the K model is byte-exact at 7 points
(L298: N=1,000 → 104,896; 5,000 → 528,896; 20,000 → 2,128,896).

### Root cause

Same as L219-C2 (shared fix site): `ValidationErrors` caps errors at
20 **per field key only** (`kMaxErrorCount = 20`,
`src/core/util/validation_errors.h:67`; `AddError`,
`src/core/util/validation_errors.cc:38-46` at HEAD `507a9537`), and
`message()` joins *all* field keys with no global cap and no truncation.
`XdsClient::XdsChannel::AdsCall::CreateAdsRequest`
(`src/core/xds/xds_client/xds_client.cc:840-879` at HEAD `507a9537`)
copies the whole `status.message()` into the NACK's `error_detail`
verbatim (`google_rpc_Status_set_message(error_detail, error_description)`,
:875-877). There is no client-side NACK-size guard to raise or tune —
the fix must be a truncation/summary in the error construction itself
(code + live: NACKs of 4,178,015 / 4,182,011 / 4,155,815 B landed
untruncated on RDS/CDS/LDS; only the 4 MiB transport cap on the *server*
side stops larger ones).

### Impact

Identical impact class to L219-C2, now shown to be type-universal
rather than EDS-specific: any large invalid resource on any of the four
ADS types wedges the client (no config at all) while the control plane
receives no NACK and so cannot see the rejection or roll back — silent
on both sides except log lines — plus ~1 Hz ADS churn with a full
re-parse per cycle. Capped at Medium for the same reasons as C2: the
trigger is a large *invalid* config from the trusted control plane, no
crash, no wrong routing.

### Why Medium, not High / not Low

- Not High: trusted-control-plane trigger, no crash, no wrong routing.
- Not Low: the client wedges permanently with no config while the
  control plane is blind to the rejection — now proven on all four ADS
  types, with byte-exact live proof on each.

### Fix

Same fix as L219-C2 (one fix covers all four types): cap/truncate the
NACK `error_detail` — e.g. honour the 20-error cap globally in
`ValidationErrors::message()`, or summarise "N validation errors, first
20 shown" in `CreateAdsRequest` — and/or raise the ADS max receive
length (same fix as L203-C1). A truncated NACK still informs the control
plane; an untruncatable one never arrives.

```cpp
// Sketch (not a built/tested diff): in CreateAdsRequest, truncate
// error_description to a bounded size (e.g. 64 KiB) with a
// "... (N bytes truncated)" suffix before set_message; or enforce a
// global error cap in ValidationErrors::message().
```

### Tests

- Regression test (one per type): an invalid RDS/CDS/LDS resource just
  over the NACK cliff must produce a NACK the server accepts
  (error_detail bounded, well under 4 MiB) instead of 0 NACKs with
  server-side `Received message larger than max` rejects.
- Boundary tests: RDS N=35,500 / CDS N=29,400 / LDS N=8,400 still NACK
  with the full byte-exact error_detail (no behaviour change under the
  cap); the over-leg N values NACK with a truncated error_detail.
- Control: the DiscoveryResponse sizes stay under the cap in all legs
  (this is the send-side shape, not L203-C1).

### Honest limits (read before merging)

- **The fix itself is source-level and NOT build-verified in-sandbox**:
  no diff was built by this worker (no git work per the pack brief);
  CI must validate the truncation and the regression tests.
- The live proof is on the released grpcio 1.86.0 wheel; the source
  pins are at HEAD `507a9537` (verified firsthand by this worker).
- The exact truncation bound is a maintainer choice; this pack only
  proves the unbounded growth and the 4 MiB cliff on all four types.

## What NOT to include

- Do NOT claim the fix is build-verified — it is a sketched change only.
- Do NOT conflate with L203-C1 (valid resource over the 4 MiB *receive*
  cap) — here every DiscoveryResponse is under the cap and only the
  *NACK* is over it.
- Do NOT claim L219-C3 (valid giant EDS, slow LB-policy application,
  Low — no pick at 10k in 180 s, 30k in 180 s, 75k in 240 s) is fixed
  by this — different mechanism.
- Do NOT file without a fresh GitHub API dup screen immediately before
  filing (one was run for this pack; re-run at filing time per the
  PR-direct rule).

## Relationship to earlier reports

- **L219-C2** (separate pack): the same mechanism proven first on EDS
  (duploc 40,000 → 0 NACKs, 7× `4268990 vs. 4194304`). L240-C1 is its
  generalisation to the other three types. One fix covers all four;
  whether to file one combined PR or two is the parent's call.
- **L203-C1** (filed as PR #44102, ADS 4 MiB limit): the receive-cap
  sibling.
- **L173-C2** (stale resolution_note): the RDS storm leg in L240
  (good → bad → good-identical → good-different → bad → good;
  `no×5 YES×10 no×6 YES×5 no×5`) proves the stale-note shape for RDS
  too, so the C2 fix shape now covers CDS (L203), EDS (L219) **and**
  RDS — but that is a separate finding, not fixed by this change.

## Dup screen

Fresh GitHub API dup screen run by this worker, 2026-12-05 ~16:52–16:57 PKT,
via `/opt/hatch/bin/github search_issues` (`per_page: 10`, result JSON
unescaped, `total_count` read firsthand). Queries contained no parens.
The L219-C2 screen (same mechanism) is also cited, since one fix covers
both.

| # | Query | total_count | Result |
|---|---|---|---|
| 1 | `repo:grpc/grpc NACK CDS LDS RDS invalid resource` | 0 | No match. |
| 2 | `repo:grpc/grpc error_detail too large DiscoveryRequest` | 2 | No match. Hits: #37852 (closed, "Received metadata size exceeds hard limit" — a metadata limit, not a NACK) and #32983 (closed, log-entry size limit — unrelated). |
| 3 | `repo:grpc/grpc author:Subhan1794 xds NACK` | 0 | No overlap with our own open PRs/issues. |
| 4 | `repo:grpc/grpc oversized NACK error_detail` (L219 screen) | 0 | No match. |
| 5 | `repo:grpc/grpc NACK larger than max 4194304` (L219 screen) | 1 | No match. Sole hit: #10657 (closed, 2017, C# receive-cap question). |
| 6 | `repo:grpc/grpc ValidationErrors error_detail truncate` (L219 screen) | 0 | No match. |
| 7 | `repo:grpc/grpc duplicate locality NACK` (L219 screen) | 0 | No match. |

**Verdict: CLEAN.** No matching upstream report and no overlap with our
own filings.

## Live verification (this pack, 2026-12-05 ~16:47–17:05 PKT)

- Lane note read in full (`lanes/L240-xds-11-NOTE.md`, 313 lines);
  sheet row 391 read
  (finding text + L286/L298 knife-edge and K-table annotations).
- Fix site verified firsthand at HEAD `507a9537` via
  raw.githubusercontent.com (curl, default UA) — same files/lines as
  L219-C2: `validation_errors.cc` `AddError` :38-46,
  `validation_errors.h:67` `kMaxErrorCount = 20`, `xds_client.cc`
  `CreateAdsRequest` :840-879 with verbatim `set_message` at :875-877.
- Dup screen run fresh as tabulated above.
- No files deleted, no PR/issue filed, no credentials used, no schedules
  created, no git work done, no diff built. No `MEMORY.md` edit.
