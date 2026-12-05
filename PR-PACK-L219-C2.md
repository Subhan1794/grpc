# PR PACK — L219-C2: Oversized NACK: a giant INVALID EDS resource makes the client unable to NACK, so the ADS stream cycles forever and the control plane never learns the config is bad

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — a fresh dup screen WAS run for this pack (see "Dup screen"
below, 2026-12-05); the coordinator/parent files; this worker only drafts
(no git work, no diff built — the fix below is a sketched change, not a
built/tested diff).**

- Candidate: L219-C2 (lane L219, note `lanes/L219-xds-10-NOTE.md`;
  GRPC.xlsx row 357: Medium, "Verified — live (PR pack owed)").
- Live PoC: released grpcio 1.86.0 wheel (`poc-venv`), raw-socket HTTP/2
  fake xDS on UDS, loopback only. Evidence: `lanes/L219/poc/run_l219_eds_duploc_{10001,40000}.log`,
  `poc/ads_requests_eds_duploc_{10001,40000}.jsonl`, checker
  `lanes/L219/l219_checker.py` (**39 checks, PASS ×2**, byte-identical runs).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (fix site verified
  firsthand at this HEAD by this worker via raw.githubusercontent.com —
  see "Live verification (this pack)").

## Proposed PR title

`[xDS] Cap/truncate the NACK error_detail so an oversized invalid resource can still be NACKed`

## Proposed PR body (paste-ready, professional)

### Issue

A giant invalid EDS resource makes the xDS client unable to NACK it:
the NACK's `error_detail` grows with the invalid resource until the
NACK itself exceeds the server's 4 MiB receive cap and is rejected.
The client keeps re-parsing, re-NACKing, and re-dying; the server never
receives a NACK, so the control plane never learns the config is bad.

### Reproduction (live, loopback, released grpcio 1.86.0)

Duplicate-locality EDS (distinct endpoints, every locality `r1/z1`):

| Localities | Predicted NACK error_detail | Observed |
|---|---|---|
| 10,001 | 1,059,003 B | **NACK lands**, error_detail **1,059,003 B exactly** (1 NACK, 8 ADS reqs, stable) |
| 40,000 | 4,268,896 B | **0 NACKs**, 56 ADS reqs (re-subscribe storm), client trace 7× `RESOURCE_EXHAUSTED: SERVER: Received message larger than max (4268990 vs. 4194304)` (4,268,990 = predicted + 94 B DiscoveryRequest overhead) |
| 80,640 | 8,617,376 B | **0 NACKs**, 42 ADS reqs, same storm |

Knife-edge (L286/L388): bad-from-start, N=39,302 lands (error_detail
4,194,210 B — wire exactly == cap 4,194,304, the cap is inclusive) and
N=39,303 dies (0 NACKs, 10× server rejects of 4,194,411). With a good
version ACKed first the NACK request is 19 bytes larger (version_info
field), so in good→bad config EDS LANDS at 39,301 and is BLOCKED at
39,302 (reconstructed request 4,194,323 vs the 4,194,304-byte cap).
Per-error cost K_EDS = 94 B, verified at two points.

Steady-state under a permanent wedge (L240 §4c, duploc-40000, 60 s):
**133 ADS requests, 21 stream cycles, 0 NACKs landed**, retry timers
flat 844–1178 ms (mean 1003 ms) — the client cycles forever at ~1 Hz
with no backoff growth and no give-up.

### Root cause

`ValidationErrors` caps errors at 20 **per field** (`kMaxErrorCount =
20`, `src/core/util/validation_errors.h:67`; `AddError` drops errors
only past the per-key cap, `src/core/util/validation_errors.cc:38-46`
at HEAD `507a9537`), but every `endpoints[i]` is a distinct field key,
so the NACK's `error_detail` grows linearly with the invalid resource —
roughly 1 byte of error text per byte of resource, slightly more.
`message()` joins *all* field keys with no global cap and no truncation.

`XdsClient::XdsChannel::AdsCall::CreateAdsRequest`
(`src/core/xds/xds_client/xds_client.cc:840-879` at HEAD `507a9537`)
then copies the full `status.message()` into the NACK's `error_detail`
verbatim (`google_rpc_Status_set_message(error_detail, error_description)`,
:875-877), with no truncation anywhere in that function. A 4.19 MB
invalid EDS resource therefore produces a ~4.27 MB NACK, which the
*server* rejects under its own 4 MiB receive cap.

### Impact

Same impact class as L203-C1 (client never converges, no xDS config at
all) but strictly worse in one respect: the control plane never receives
the NACK, so it cannot see the rejection or roll back — the failure is
silent on both sides except for log lines — plus ~1 Hz ADS churn with a
full 40k-locality re-parse per cycle (client RSS 275 MB). The trigger is
a large *invalid* config from the trusted control plane, so this is
Medium, not High: no crash, no wrong routing.

### Why Medium, not High / not Low

- Not High: the trigger is a large invalid config from the trusted
  control plane (narrower than L203-C1's valid-config growth), no
  crash, no wrong routing.
- Not Low: the client wedges permanently (no config at all) while the
  control plane is blind to the rejection — a real availability hole
  with byte-exact live proof, not a cosmetic wart.

### Fix

Cap/truncate the NACK `error_detail` — e.g. honour the 20-error cap
globally in `ValidationErrors::message()`, or summarise "N validation
errors, first 20 shown" in `CreateAdsRequest` — and/or raise the ADS
max receive length (same fix as L203-C1). A truncated NACK still informs
the control plane; an untruncatable one never arrives. One fix covers
all four ADS types: the same mechanism is proven on CDS, LDS and RDS
in L240-C1 (separate pack; the parent decides whether to file one
combined PR or two).

```cpp
// Sketch (not a built/tested diff): in CreateAdsRequest, truncate
// error_description to a bounded size (e.g. 64 KiB) with a
// "... (N bytes truncated)" suffix before set_message; or enforce a
// global error cap in ValidationErrors::message().
```

### Tests

- Regression test: an invalid EDS resource with 40,000 duplicate
  localities must produce a NACK that the server accepts (error_detail
  bounded, well under 4 MiB) instead of 0 NACKs with server-side
  `Received message larger than max` rejects.
- Boundary test: N=39,302 (bad-from-start) still NACKs; N=39,303 NACKs
  with a truncated error_detail rather than dying.
- Control: N=10,001 still NACKs with the full 1,059,003 B error_detail
  (no behaviour change under the cap).

### Honest limits (read before merging)

- **The fix itself is source-level and NOT build-verified in-sandbox**:
  no diff was built by this worker (no git work per the pack brief);
  CI must validate the truncation and the regression test.
- The live proof is on the released grpcio 1.86.0 wheel; the source
  pins are at HEAD `507a9537` (verified firsthand by this worker).
- The exact truncation bound is a maintainer choice; this pack only
  proves the unbounded growth and the 4 MiB cliff.

## What NOT to include

- Do NOT claim the fix is build-verified — it is a sketched change only.
- Do NOT conflate with L203-C1 (valid resource over the 4 MiB *receive*
  cap — the DiscoveryResponse itself is too big) — here the response is
  under the cap (4.19 MB resource) and only the *NACK* is over it.
- Do NOT claim L219-C3 (valid giant EDS, slow LB-policy application,
  Low) is fixed by this — different mechanism.
- Do NOT file without a fresh GitHub API dup screen immediately before
  filing (one was run for this pack; re-run at filing time per the
  PR-direct rule).

## Relationship to earlier reports

- **L203-C1** (filed as PR #44102, ADS 4 MiB limit): the receive-cap
  sibling — a *valid* resource over 4 MiB kills the stream. L219-C2 is
  the send-side shape: the resource parses (under the cap) but its
  NACK does not fit. Same ADS max-receive-length fix would help both;
  the error_detail truncation fixes only this one.
- **L240-C1** (separate pack): the identical mechanism proven on CDS,
  LDS and RDS (byte-exact under-leg NACKs; over-leg 0 NACKs). One fix
  covers all four types; whether to file one combined PR or two is the
  parent's call.
- **L173-C1/C2** (FractionalPercent silent-default; stale
  resolution_note): different xDS findings, not fixed by this change.

## Dup screen

Fresh GitHub API dup screen run by this worker, 2026-12-05 ~16:52–16:57 PKT,
via `/opt/hatch/bin/github search_issues` (`per_page: 10`, result JSON
unescaped, `total_count` read firsthand). Queries contained no parens.

| # | Query | total_count | Result |
|---|---|---|---|
| 1 | `repo:grpc/grpc oversized NACK error_detail` | 0 | No match. |
| 2 | `repo:grpc/grpc NACK larger than max 4194304` | 1 | No match. Sole hit: #10657 (closed, 2017, C# "Received message larger than max 4194304" — a user asking about the receive cap, not an oversized NACK). |
| 3 | `repo:grpc/grpc ValidationErrors error_detail truncate` | 0 | No match. |
| 4 | `repo:grpc/grpc duplicate locality NACK` | 0 | No match. |
| 5 | `repo:grpc/grpc author:Subhan1794 NACK` | 0 | No overlap with our own open PRs/issues. |

**Verdict: CLEAN.** No matching upstream report and no overlap with our
own filings.

## Live verification (this pack, 2026-12-05 ~16:47–17:05 PKT)

- Lane note read in full (`lanes/L219-xds-10-NOTE.md`, 295 lines);
  sheet row 357 read (finding text + L286/L388 knife-edge corrections
  and the L240 generalisation annotation).
- Fix site verified firsthand at HEAD `507a9537` via
  raw.githubusercontent.com (curl, default UA):
  `validation_errors.cc` `AddError` :38-46 (per-key cap only, no global
  cap), `validation_errors.h:67` `kMaxErrorCount = 20`,
  `xds_client.cc` `CreateAdsRequest` :840-879 with the verbatim
  `set_message` at :875-877 and no truncation in the function.
- Dup screen run fresh as tabulated above.
- No files deleted, no PR/issue filed, no credentials used, no schedules
  created, no git work done, no diff built. No `MEMORY.md` edit.
