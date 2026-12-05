# PR PACK — L691-ORCA-1: ORCA `report_interval` wraps to 0/1 ms and floods the client with ~900 metric messages/sec

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L691-ORCA-1 (lane L691, note `lanes/L691/L691-service-config-21-NOTE.md` §6, Findings row 842, Medium).
- Live verification: lane L691 `l691_orca.js` (SHA `118d9d230852314815007e358572a2f0bef4746dbf524340add38a315d746636`, 4 legs x2, verdict-identical; runs 3–4 are the authoritative runs, runs 1–2 died ENOENT on a wrong proto path and are superseded); model checker `l691_model.py` 232/232 PASS x2. Live results `l691_orca_run3.txt` / `l691_orca_run4.txt`.
- Build under test: grpc-js 1.14.0 build at `lanes/L188/node/node_modules/@grpc/grpc-js/build/src/`. Fix-site lines below verified firsthand in that build artifact (2026-12-05). NOTE: grpc-js TypeScript sources are NOT in the grpc/grpc monorepo at HEAD 507a9537 — they live in the grpc/grpc-node repo, and the filing route for grpc-js is the Subhan1794/grpc-node fork (established by the parent 2026-12-05). Line numbers below are the compiled-JS lines in the 1.14.0 build; confirm against grpc-node master at filing time. (Direct raw fetch of grpc-js v1.14.0 / master returned 404 from this sandbox, so the build artifact is the pinned source.)

## Proposed PR title

`[grpc-js] Clamp ORCA report_interval so a large or zero value cannot flood the client`

## Proposed PR body (paste-ready, professional)

### Issue

A grpc-js server exposing the ORCA service accepts a
`StreamCoreMetrics` call whose `report_interval` Duration has seconds
≥ 2^31/1000 (~24.85 days), or 0, and then writes metric reports to
that client at ~900 messages/sec indefinitely — for the lifetime of
the stream. Any client that can reach an ORCA-enabled server can do
this with a single call; N concurrent streams multiply it.

### Root cause

`ServerMetricRecorder` (`orca.js:138-143`) converts the
client-supplied interval and feeds it straight to `setInterval` with
no validation, no floor, and no clamp:

```js
StreamCoreMetrics: call => {
    const reportInterval = call.request.report_interval ?
        durationToMs(durationMessageToDuration(call.request.report_interval)) :
        DEFAULT_REPORT_INTERVAL_MS;
    const reportTimer = setInterval(() => {
        call.write(this.message);
    }, reportInterval);
```

`durationMessageToDuration` does `Number.parseInt(message.seconds)`
(no `| 0`), so huge seconds survive into `durationToMs`, whose
`(seconds * 1000 + nanos / 1000000) | 0` (`duration.js:39`) wraps:
2^31 s → 0 ms, 2,592,000 s (30 days) → −1,702,967,296 ms → Node clamps
the negative timeout to 1 ms. `setInterval(0)` / `setInterval(1)` is
the flood. The same `| 0` sits behind the client-side duration
handling (L674-TOWRAP-1); this is its server-side, remotely-supplied
instance.

### Impact

Per-connection server resource exhaustion: ~900 writes/sec + CPU for
the stream's lifetime, per stream. No data is exposed and no config is
bypassed — hence Medium, not High. Caveats, stated plainly: the server
must opt in to exposing ORCA (`ServerMetricRecorder.addToServer`;
`addAdminServicesToServer` does NOT include it), and the flood is
limited to the stream's lifetime. The 30-day value is a
realistic-looking one — an operator (or a client) can plausibly send
it without intending anything extreme.

### Reproduction (live, loopback, grpc-js 1.14.0)

ORCA-enabled server; client sends one `StreamCoreMetrics` call;
count metric messages received in a 3 s window (both runs):

| `report_interval` | messages / 3 s (run 1) | (run 2) |
|---|---|---|
| `{seconds: "10"}` (control) | 0 | 0 |
| `{seconds: "2147483648"}` (2^31 s) | 2,686 | 2,666 |
| `{seconds: "2592000"}` (30 days) | 2,663 | 2,723 |
| `{seconds: "0"}` | 2,565 | 2,649 |

The 30-day leg also produced Node's own `TimeoutNegativeWarning:
-1702967296 is a negative number. Timeout duration was set to 1.` on
the server side — the wrapped value printed by the runtime itself.

### Fix

Clamp the computed interval before `setInterval` — e.g. treat any
non-positive or overflowing result as the default
`DEFAULT_REPORT_INTERVAL_MS` (30 s), or floor it at a sane minimum
(1 s) — and/or fix `durationToMs` so it cannot wrap (drop the `| 0`,
or clamp the result to the safe-integer range). The ORCA-site clamp is
the minimal fix; the `durationToMs` fix closes the same wrap for every
other caller (outlier_detection / weighted_round_robin periods).

### Tests

- Unit test: `StreamCoreMetrics` with `report_interval` of 2^31 s,
  30 days, and 0 s must each result in at most the default-rate
  reporting (no sub-second timer); a normal 10 s interval must keep
  working.
- End-to-end test: message counts over a 3 s window must stay at the
  configured rate for the extreme intervals.
- The fix is source-verified only, NOT build-verified in this
  environment; CI must validate the fix and the tests.

### Relationship to earlier reports (dup screen)

No upstream issue or PR describes this flood. The `| 0` wrap in
`durationToMs` is the same primitive as the client-side timeout wrap
(L674-TOWRAP-1, already rowed), but the ORCA server flood is a
distinct, remotely-triggerable manifestation on a different surface —
not a duplicate of it.

## Filing notes

- Fresh GitHub API dup screen run 2026-12-05 (this pack, must be
  re-run immediately before filing):
  - `repo:grpc/grpc-node ORCA report_interval` — total 0.
  - `repo:grpc/grpc-node StreamCoreMetrics` — total 0.
  - `repo:grpc/grpc-node durationToMs` — total 0.
  - `author:Subhan1794 ORCA report_interval` (own open PRs) — total 0.
  - **Verdict: CLEAN. No matching open upstream fix, no own-PR overlap.**
- File against the grpc-js sources in the grpc/grpc-node repo (fork
  Subhan1794/grpc-node, the parent's established grpc-js filing route),
  NOT grpc/grpc — grpc-js is not in the grpc/grpc tree.
- Suggested branch name: `fix/l691-orca-1-report-interval-clamp`.
- Honest limits to keep in the PR (already in the body): the fix is
  source-verified only here; CI must build and run the tests. The
  flood with MANY concurrent streams (amplification factor) was not
  measured; the client-side mirror (WRR OOB reporting period wrapping
  to 0) is a chained shape only and was NOT live-probed. Live legs ran
  against the grpc-js 1.14.0 build artifact, not a master build.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not).
- No claim that any default server setup exposes ORCA (admin services
  do not; it requires an explicit `addToServer`).
- No mention of the sandbox, the build artifact path, or the hunt.
  Professional wording only.
