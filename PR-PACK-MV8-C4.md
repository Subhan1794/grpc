# PR PACK — MV8-C4: Validate ORCA reports and cap WRR weights by the median (CWE-400 / CWE-20)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR (coordinator has no
PR-creation tool). Parent must run a FRESH GitHub API dup screen immediately
before filing (per the PR-direct rule) — MV8's screen is recorded in the MV8
note and must not be relied on stale.**

- Candidate: L72-C4 (lane L72, note `lanes/L72-load-balancing-NOTE.md`; live-verified
  by L88 twice, L104 via OOB, L113 at the N=10/11 boundary; re-verified live by
  MV8 three times — per-call twice + OOB once — all at exactly the model share).
- Live PoC: loopback, released client library (see Reproduction). No build needed.
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03).
- Severity: Medium (a backend's ORCA reports are backend-supplied data, so the
  precondition is a compromised or malicious backend; ORCA backends are trusted
  by design under gRFC A48 — so not High).

## Proposed PR title

`[WRR] Validate ORCA load reports and cap weights against the median`

## Proposed PR body (paste-ready, professional)

### Issue

The weighted round robin policy trusts backend-supplied ORCA load reports
without any validation, and its weight cap is computed against a mean that a
single reporter dominates.

1. `ParseBackendMetricData` (`src/core/load_balancing/backend_metric_parser.cc`)
   copies every ORCA double (`cpu_utilization`, `mem_utilization`,
   `application_utilization`, `rps_fractional`, `eps`, named metrics) with no
   finite/range check at all.
2. `WeightedRoundRobin::EndpointWeight::MaybeUpdateWeight`
   (`src/core/load_balancing/weighted_round_robin/weighted_round_robin.cc`)
   computes `weight = qps / (utilization + penalty)` guarded only by
   `qps > 0 && utilization > 0`. A backend reporting qps=1e9 and
   utilization=1e-9 gets weight 1e18.
3. The scheduler's 10× cap (`StaticStrideScheduler::Make`,
   `src/core/load_balancing/weighted_round_robin/static_stride_scheduler.cc`)
   is `ratio = max / mean`, capped only if `ratio > 10`. With one attacker of
   weight Wa and N−1 honest backends of weight wh, `ratio → N` as Wa→∞ — so
   the cap never engages for N ≤ 10, whatever the attacker reports. And even
   when it engages (N ≥ 11), it caps rounds, not share: the 1% floor
   (`kMinRatio`) keeps honest backends from zero, not from starvation.

### Impact

Traffic monopolization by one backend (CWE-400-adjacent availability impact
via load-balancer manipulation; CWE-20 for the missing input validation).
Measured live, loopback, two backends (attacker weight 1e18, honest weight
200): pre-blackout share 50.0%, post-blackout attacker share **99.50%**
(22,736 vs 114 calls and 26,058 vs 130 in two per-call runs; 1,393/1,400
via the out-of-band reporting path — all three reproduce the scheduler
model's prediction of 0.9950 exactly, with zero errors). The model gives
99.0% at N=11 and 90.9% at N=100 honest backends. The honest backend must
itself report a weight within ~10× of the attacker's (i.e. itself forge
extreme metrics or genuinely run ~1000× normal load) to reach a 50/50 split.
A backend that has not yet reported is shielded (weight 0 receives the mean),
but that shelter lasts only until its first report — 10 s of blackout by
default — after which it collapses to the floor.

### Reproduction

Two backends on loopback, client channel with service config
`{"loadBalancingConfig": [{"weighted_round_robin": {}}]}`. The attacker
emits ORCA trailing metadata `endpoint-load-metrics-bin` =
`OrcaLoadReport{cpu_utilization=1e-9, rps_fractional=1e9}` (fields 1 and 6);
the honest backend emits `{cpu=0.5, rps_fractional=100}`. Drive ~50
requests/s for 30 s: the first 10 s (the default blackout period) split
50/50; after blackout the attacker takes 99.50% of calls. The same result
holds over the out-of-band path (`enableOobLoadReport: true`,
`oobReportingPeriod: "1s"`, `blackoutPeriod: "1s"`, one persistent
`StreamCoreMetrics` stream per backend, 30 reports each, no per-call
metadata emitted): post-blackout 1,393/1,400 = 0.9950.

### Fix

Two layers, both at choke points shared by the per-call and OOB paths:

**Layer 1 — validate at the parser** (`ParseBackendMetricData`, the single
parse site for both transports): reject reports containing non-finite
(NaN/±inf) or negative values (a report with an invalid value is ignored,
like an unparseable one); clamp `mem_utilization` and the `utilization`-map
values to [0, 1], the ranges the ORCA specification itself states for them.
`cpu_utilization` and `application_utilization` are deliberately NOT clamped
to [0, 1] — the specification allows them to exceed 1.0 when usage passes
soft limits. Layer 1 alone does not stop the demonstrated forgery (qps=1e9
and cpu=1e-9 are both in-spec values); it removes the absurd-value class and
is defence in depth for Layer 2.

**Layer 2 — cap against the median, not the mean** (`StaticStrideScheduler::Make`):
compute the median of the non-zero weights (lower median for even counts) and
cap the maximum at `kMaxRatio × median`, alongside the existing mean-based
cap. This preserves the documented intent of the cap ("we on average do at
most kMaxRatio rounds for picks") while making its reference point robust: a
single reporter can no longer drag the reference up with itself.

```cpp
// In StaticStrideScheduler::Make(), after unscaled_max / unscaled_mean
// are computed from the non-zero weights:
//   median of non-zero weights (lower median for even counts)
const double median = MedianOfNonZeroWeights(float_weights);
if (unscaled_max > kMaxRatio * median) {
  unscaled_max = kMaxRatio * median;
}
// ... existing mean-ratio cap and scaling unchanged
```

Quantified effect (scheduler model, exact re-implementation of `Make`,
cross-checked against live shares): attacker share with one forged reporter
(weight 1e18, honest weight 200) falls from 99.50% to **90.91%** (N=2), from
99.0% to **50.0%** (N=11), and from 90.9% to **9.2%** (N=100); two forged
reporters among 11 backends take 69.0% combined (down from ~99%).
Residuals, stated plainly: at N=2 the attacker still takes 90.9% — with two
backends and one compromised, no weight-proportional scheme can do better
without distrusting the report itself; and if forged reporters are the
majority, the median itself is forged (combined share 99.6%), which no
relative cap can fix. Absolute qps/utilization envelopes were considered as
an alternative share-bounding layer and rejected: any plausible envelope
still leaves a ~7-order gap against honest weights, so only a relative cap
bounds share.

Behaviour-change note: legitimate fleets with skew beyond 10× the median
are also flattened. The existing test `MaxIsClampedForHighRatio` encodes the
old behaviour (weights {81, 1×19} → attacker picked 50 of 69 picks) and must
be updated: under the median cap the attacker is picked 22 of 69 picks
(simulated with an exact re-implementation of `Pick()`).

### Tests

- Unit tests in `test/core/load_balancing/static_stride_scheduler_test.cc`:
  a median-cap test with forged-scale weights (`{1e18, 200, 200, …}` at
  N=2/11/100 — attacker pick share bounded as quantified above); update
  `MaxIsClampedForHighRatio` to the new expectation (22/69) with a comment
  recording the behaviour change.
- End-to-end tests in `test/core/load_balancing/weighted_round_robin_test.cc`:
  per-call and OOB runs with one backend reporting qps=1e9 / cpu=1e-9
  (attacker share ≤ ~91% at N=2, ≤ ~50% at N=11, within scheduler
  quantization tolerance — at 1,400 post-blackout calls the fourth decimal
  is not resolvable, so assert bounds, not exact decimals).
- Parser test: a report with NaN/±inf/negative values is ignored; a report
  with `mem_utilization` outside [0, 1] is clamped. There is currently no
  `backend_metric_parser_test.cc` — add one (with a BUILD entry) or place
  the test in `weighted_round_robin_test.cc`.

## What NOT to include

- No claim that the fourth decimal of any share is exact (at 1,400
  post-blackout calls the live shares span ±0.005 of model — scheduler
  quantization noise, not a weight error; the cap direction and the 0.9950
  at N=2 are the verified facts).
- No claim that input validation alone fixes the monopolization (it does
  not — the forged values are in-spec; the median cap is the fix).
- No claim about pick_first or cluster_resolver (they consume no ORCA
  metrics; WRR is the designed ORCA consumer).
- No mention of the sandbox, the wheel, or the hunt. Professional wording only.
