# PR PACK — O-L466-3: PH2 server transport ignores grpc-timeout entirely (deadlines never enforced)

**Status: LIVE-VERIFIED Medium, PACK-READY. Parent decision on filing is
PENDING (sheet row 657) — do NOT file this PR until the parent decides.
Parent must run a FRESH GitHub API dup screen immediately before filing
(per the PR-direct rule) — the screen recorded here is this pack's
2026-12-05 screen and must not be relied on stale.**

- Candidate: O-L466-3 (lane L466, note
  `lanes/L466/L466-differential-testing-12-NOTE.md` §0a/§5, SHA-256
  `e2333d86e123ce0ab7bc4a11aa95c4c358cbc5a5a1343c37371cb0124b4d0e3d`;
  GRPC.xlsx row 657, Medium, proposed; sharpened by lane L873, note
  `lanes/L873/L873-differential-testing-18-NOTE.md`, SHA-256
  `e80a174e53fb06fc716521f7663bb49d89332869ecc9e5ab83e1eb996dfffbf5`,
  and batch-344 annotation on row 657).
- Live verification: L466 model `l466_model.py` **300/300 PASS, run twice,
  byte-identical logs** (md5 `06ecddded67508ca0fd150b95ca351a3`); L873 model
  `l873_model.py` **144/0/0 ×2** (PASS 144 FAIL 0 SKIP 0 TOTAL 144),
  coordinator re-ran once (coord1) — exit 0, 144/0/0, output byte-identical
  to the worker's run1 log (md5 `9a491bd6`). All probes raw-socket
  client vs fresh server per case per transport (`GRPC_EXPERIMENTS=ph2_server`
  vs legacy default), released grpcio 1.86.0 wheel, loopback only.
- Hunt HEAD: L466 brief HEAD `5bf167f6ea199b329435c0d8d8ddbc289049ed94`
  (origin HEAD == brief HEAD, no chttp2 diff); L873 HEAD `507a9537` =
  origin master, no drift. Fix-site pins below were verified firsthand
  in this pack at HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` via
  `raw.githubusercontent.com/grpc/grpc/507a9537/...` (curl, default UA).
- Fix site: `src/core/ext/transport/chttp2/transport/http2_server_transport.cc`
  (`ProcessMetadata` / `IncomingStream`) — the PH2 server transport never
  reads the `grpc-timeout` header and arms no per-stream deadline. No
  diff is attached to this pack (fix wording only, see "Fix"); the parent
  or a diff-builder owns the `git diff` from a worktree at 507a9537.

## Proposed PR title

`[ph2] Enforce the grpc-timeout deadline on server streams`

## Proposed PR body (paste-ready, professional)

### Issue

The promise-based HTTP/2 server transport (PH2, enabled with
`GRPC_EXPERIMENTS=ph2_server`) ignores the `grpc-timeout` header
entirely: a call carrying any deadline is executed in full and
answered with status OK, where the legacy server transport returns
status 4 `DEADLINE_EXCEEDED` (`grpc-message: Deadline Exceeded`) at
the deadline. A client that sets a deadline to bound server work gets
no bound at all.

### Reproduction (live, loopback, released grpcio 1.86.0)

Raw-socket client, fresh server per case per transport, slow handler
where noted. Legacy vs PH2 on the same wire bytes:

**Deadline-firing-time law — nineteen slow points, all 2/2.**
Handler sleeps longer than the deadline; legacy fires status 4 at the
deadline, PH2 serves status 0 after the handler finishes:

| Deadline | Legacy | PH2 |
|---|---|---|
| 0u / 0H (instant handler) | status 4 @ t=0.0 | status 0 @ t≈0.5 |
| 100m / 250m / 500m / 750m | status 4 @ deadline | status 0 @ handler end |
| 1S / 2S / 3S / 4S / 5S / 6S / 7S / 8S / 10S / 12S / 15S | status 4 @ deadline | status 0 @ handler end |
| 20S (32 s handler) | status 4 @ t=20.004 / 20.032 | status 0 @ t≈32.502–32.505 |
| 30S (32 s handler) | status 4 @ t=30.002 / 30.002 | status 0 @ t≈32.502–32.505 |

Worst legacy firing deviation across all nineteen points: +32 ms
(20S rep2 at 20.032). The law holds to 30 s with no weakening — the
30S deadline fires 2 s before the 32 s handler would finish, and PH2
still serves the call.

**Two-stream mixed matrix (sid1 5S + sid3 12S, 16 s handler, 2/2).**
Legacy kills each stream at its own deadline — sid1 status 4
@5.002–5.003, sid3 status 4 @12.002 (per-stream firing). PH2 serves
both: status 0 @16.502–16.503. The deadline ignorance is per-stream,
not a single global timer omission.

**Instant-handler shapes (L466, 11 shapes × 2/2, plus 0n re-verified
4/4 across batteries k+n).** Any short `grpc-timeout` — `0n`, `0u`,
`0H`, `1n`, `1u`, `100u`, `1m`, `" 5m"` (leading space, parsed as 5 ms
by legacy) — legacy status 4, PH2 status 0. Note on units: in the
`grpc-timeout` encoding lowercase `m` is milliseconds (`M` is
minutes), so `1m` = 1 ms — legacy's status 4 there is correct, not a
legacy bug. Control: a huge timeout (`99999999999999999999H`) returns
status 0 on both (far-future deadline, nothing to enforce).

### Root cause

All pins are at HEAD `507a9537` unless noted.

1. The `grpc-timeout` header is a parsed metadata trait,
   `GrpcTimeoutMetadata` (`src/core/call/metadata_batch.h:69-83`,
   key `"grpc-timeout"`, SHA-256 of the file at HEAD
   `83a1007d9c84ef2306495392c756f8d37fb4990037d889274528984133df3ae4`),
   decoded by `ParseTimeout` (`src/core/lib/transport/timeout_encoding.cc:232`,
   declared `timeout_encoding.h:67`). The parser and the trait exist
   and are used by the legacy path: the legacy transport references
   the trait when applying a client call's deadline
   (`src/core/ext/transport/chttp2/transport/chttp2_transport.cc:1632`,
   `s->deadline = std::min(s->deadline, ...GrpcTimeoutMetadata()...)`),
   and the legacy server live-returns status 4 with the exact
   `Deadline Exceeded` message.
2. The PH2 server transport never consults the trait. In
   `src/core/ext/transport/chttp2/transport/http2_server_transport.cc`
   (2374 lines at HEAD, SHA-256
   `7080195f632c9e41b50e5ef693963b30e4ed76c7f83237ace15ca51b5268fd89`),
   a grep for `GrpcTimeoutMetadata`, `grpc-timeout`, and `deadline`
   returns **zero hits**. The only timeouts in the file are
   ping/settings/keepalive timeouts (e.g. `:947-949`, `:1133-1150`,
   `:1715-1725`, `:2123-2161`) — none of them is a per-stream call
   deadline.
3. The entry point is `Http2ServerTransport::ProcessMetadata`
   (:715-760): incoming client metadata is read via
   `HeaderAssembler::ReadMetadata` and handed straight to
   `IncomingStream()` with no deadline extraction. `IncomingStream`
   (:1545-1580) does `MakeCallPair(metadata, ...)`, `MakeStream`,
   then `call_destination_->StartCall(...)` — no per-stream deadline
   timer is armed anywhere on that path, and no later stage revisits
   the metadata for a deadline. The call therefore runs to completion
   regardless of the header.
4. The same gap explains the sibling stall: an *invalid*
   `grpc-timeout` (`xyz`, `-5m`, `5` with no unit) also stalls on PH2
   (no status, no RST, no GOAWAY) where legacy returns status 13
   `Error parsing 'grpc-timeout' metadata` — PH2 never parses the
   header at all, valid or invalid. That stall is the separate Low
   O-L466-4; see "Relationship".

### Impact

A documented resource bound is silently removed for every call served
by the PH2 server transport: deadlines set by the client to bound
server work are not enforced, calls that should fail fast instead
execute fully and return OK, and (at the long end) a 30 s deadline
against a 32 s handler still runs the handler to completion. The
divergence is deterministic on every deadline-bearing call, per
stream, on a single connection or many. No crash, no memory growth,
no auth bypass — hence Medium, not High.

### Why Medium, not High / not Low

- Not High: no crash, no memory growth, no auth bypass; the
  observable is the status code and the un-bounded execution of work
  the client asked to bound, not runaway resource exhaustion by
  itself.
- Not Low: it is a deterministic, outcome-changing (OK vs
  DEADLINE_EXCEEDED) removal of a documented bound on every
  deadline-bearing call, proven across nineteen firing points plus a
  two-stream matrix — not a surfacing or wording divergence.

### Fix

In the PH2 server transport, parse the `grpc-timeout` header on the
incoming-metadata path and enforce it as a per-stream deadline:

- In `Http2ServerTransport::ProcessMetadata` (or `IncomingStream`,
  where the metadata handle is still available before `StartCall`),
  read `GrpcTimeoutMetadata` from the incoming `ClientMetadataHandle`
  and resolve it with the existing `ParseTimeout` helper
  (`timeout_encoding.cc:232`) — do not invent a second parser; the
  legacy path already parses this exact trait.
- Arm a per-stream deadline for the resolved duration (deadline =
  receive time + timeout). When it fires, fail the stream with
  `DEADLINE_EXCEEDED` (status 4, `grpc-message: Deadline Exceeded`)
  and RST the stream, matching the legacy server's observable
  behaviour at every firing point in the table above.
- On an unparseable value, return status 13 with
  `Error parsing 'grpc-timeout' metadata`, matching legacy — this
  also closes the O-L466-4 invalid-timeout stall, but only if the
  parent folds that Low into this PR; by default O-L466-4 stays a
  separate record-only Low.
- The fix must be per-stream (the mixed matrix proves legacy fires
  each stream at its own deadline on one connection), and must cover
  the zero-timeout shapes (`0u`/`0H` fire immediately on legacy even
  with an instant handler).

The fix is wording-only in this pack — no diff is attached. A
diff-builder must generate it from a worktree at 507a9537 and confirm
`git apply --check` against a pristine copy before filing.

### Tests

Proposed regression test (requirement, not a claim that it runs as
written — no C++ build exists in-sandbox, so CI must validate it and
adjust the harness plumbing if needed): a PH2-server end-to-end test
with a slow handler (e.g. 2 s) and a short `grpc-timeout` (e.g. `500m`)
asserting the call fails with `DEADLINE_EXCEEDED` at ~0.5 s instead
of returning OK at ~2 s; a second case with two concurrent streams
carrying different timeouts asserting each fails at its own deadline;
a zero-timeout case asserting immediate `DEADLINE_EXCEEDED`. Before
the fix, all three return OK after the handler completes. The live
raw-socket reproducers in `lanes/L466/` (`l466_probe.py` batteries
k/n) and `lanes/L873/` (`l873_probe.py` batteries s/t, `l873_slow_server.py`)
already encode exactly these scenarios at the wire level and can be
re-run against a patched build as the end-to-end check.

### Honest limits (read before merging)

- **The fix itself is source-level wording and NOT build-verified
  in-sandbox**: there is no Bazel/C++ build in this environment, so
  no diff was generated, compiled, or run against a patched build
  here. CI must validate the fix and the regression test.
- **The legacy server-side enforcement line is NOT pinned to a
  single line in this pack**: the legacy transport file references
  `GrpcTimeoutMetadata` only on the client-send path
  (`chttp2_transport.cc:1632`); where the legacy *server* applies
  the trait to the call deadline (above the transport, in the
  call/server layer) was not pinned firsthand here. The defect
  itself does not depend on that line — the PH2 absence (zero
  references in the whole 2374-line server transport file) is pinned
  firsthand, and the legacy behaviour is live-proven at nineteen
  firing points. Do not claim the legacy enforcement site in the PR
  body beyond what is written above.
- **The real-grpcio-client cross-check was attempted and is
  INCONCLUSIVE** (L466 §0a): `l466_timeout_client.py` is unusable
  in-sandbox (connection flaps with `UNAVAILABLE: Failed parsing
  HTTP/2 (Expected SETTINGS frame as the first frame, got frame type
  101)` even with proxy vars unset), and a real client enforces its
  own deadline locally anyway, so its `DEADLINE_EXCEEDED` would prove
  nothing about the server. Do NOT cite that script as verification;
  it is retained only as the record of the attempt. The raw-socket
  evidence stands on its own.
- **L466's pins were taken at brief HEAD `5bf167f6`**; L873
  re-verified the finding at `507a9537` and this pack's fix-site pins
  are all at `507a9537`. The `5bf167f6` → `507a9537` drift check for
  the chttp2 tree was empty at L466 (§10); no drift was reported by
  L873 either (origin master 507a9537 = brief HEAD).

## What NOT to include

- Do NOT claim the fix is build-verified or that a diff was
  generated — it was not; the diff is owed by a diff-builder.
- Do NOT claim the legacy server-side enforcement line — it is not
  pinned in this pack (see "Honest limits").
- Do NOT cite the real-client cross-check script (`l466_timeout_client.py`)
  as verification — it is inconclusive in-sandbox.
- Do NOT fold O-L466-4 (invalid-timeout stall, Low) into this PR
  unless the parent explicitly says so; by default it stays a
  separate record-only Low.
- Do NOT present this as a client-side deadline bug — the client
  sends the header correctly; the PH2 *server* never reads it.
- Do NOT file until the parent decides (row 657: decision pending).

## Dup-family analysis

Fresh GitHub API dup screen, 2026-12-05, `search_issues`
(`per_page: 10`, unauthenticated). Totals:

- `"repo:grpc/grpc grpc-timeout ignored deadline"` → **102 results**.
  Top 10 reviewed, none about a PH2 server ignoring `grpc-timeout`:
  #26236 (client `ctx.time_remaining()`), #34547 (service-config
  timeout off by ~1 s), #40633 (Python service-config timeout too
  early), #39622 (retry-policy timeout), #35619 (Ruby intermittent
  DEADLINE_EXCEEDED), #22723, #38490, #38820, #32176 — all
  client-side or unrelated timeout complaints.
- `"repo:grpc/grpc PH2 timeout deadline not enforced"` → **19 results**.
  Top hit is our own **#44099** (open, PH2 client never sends
  END_STREAM — same PH2 family, different mechanism, not this
  finding). Others: #22387 (done_callback on timeout), #26236,
  #22999, #11945 (see below), #10418, #13316, #7472 — none about
  the PH2 server ignoring `grpc-timeout`.
- `"repo:grpc/grpc promise transport grpc-timeout"` → **277 results**.
  Top 10 reviewed, none matching (service-config / retry / language
  timeout issues, e.g. #34547, #40633, #39622, #26236).
- `"repo:grpc/grpc grpc-timeout server deadline exceeded"` → **230 results**.
  Top 10 reviewed, none matching (same client-side set as above).
- `"author:Subhan1794 grpc-timeout"` (our own filings) → **0 results**.
  None of our open PRs #44083–#44116 or issue #44099 concerns
  `grpc-timeout` or a PH2 server deadline.

**#11945 "[closed] Deadline is not respected" — ruled out firsthand:**
created 2017-07-26, node-grpc 1.4.1, client-side, and the *opposite*
direction — the reporter's 2000 ms deadline fired after only ~132 ms
(too early), not never. It predates the PH2 server transport by
about eight years and is about a Node client, not a C++ server
ignoring the header. **Not a duplicate.**

**Related, not duplicates:**
- **#44099** (ours, open): PH2 *client* never sends END_STREAM after
  the request iterator is exhausted. Same PH2 transport family,
  opposite side (client vs server) and different mechanism. A filing
  must distinguish from it explicitly.
- **O-L466-4** (Low, same lane): *invalid* `grpc-timeout` stalls on
  PH2 (legacy status 13) — same missing parse step, different
  observable (stall vs served-OK). Sibling, not the same finding;
  see "Fix" for the fold-in question.
- **O-L224-1 / O-L391-1 / O-L391-2** (stall family): PH2 leaves calls
  pending where legacy errors — same stall *family*, different
  triggers (unknown encodings / settings), not deadlines.
- **#34547 / #40633** (open): service-config timeout off by ~1 s /
  firing too early — client-side timeout computation, not a server
  ignoring the header.

No upstream issue or PR mentions the PH2 server transport ignoring
`grpc-timeout`, a missing server-side deadline in `http2_server_transport`,
or `ProcessMetadata`/`IncomingStream` dropping the timeout. **Dup
screen CLEAN to file as a new issue/PR (once the parent decides).**

## Verification status (this pack, 2026-12-05)

**Verified firsthand by the pack worker:**
- Lane notes read in full: L466 (SHA-256 `e2333d86...`, §0a/§5/§12
  evidence index) and L873 (SHA-256 `e80a174e...`, §0a long-deadline
  + mixed-matrix + instant-handler legs, §8/§9). Batch-344 annotation
  on row 657 read from `coord_batch344.py` and from the sheet itself
  (row 657 col 6 tail matches the annotation verbatim; row 657 col 1
  `O-L466-3`, col 3 `Medium`).
- Evidence SHAs spot-checked: L466 `l466_results_batteryk.jsonl`
  `4a1d196e...` and `l466_results_batteryn.jsonl` `4555563c...` match
  the L466 note §13; L466 model SHA `2623c87c...` matches.
- Fix-site pins fetched firsthand at HEAD 507a9537 via
  `raw.githubusercontent.com` (curl, default UA):
  `http2_server_transport.cc` 2374 lines, SHA-256
  `7080195f632c9e41b50e5ef693963b30e4ed76c7f83237ace15ca51b5268fd89`
  (zero `GrpcTimeoutMetadata` / `grpc-timeout` / `deadline` hits);
  `http2_server_transport.h` 829 lines, SHA-256
  `aac80289b5b15287f2744bf4a367655edb7b1950cd07322c6512eac281e4e3c6`;
  `metadata_batch.h` (`src/core/call/`) SHA-256
  `83a1007d9c84ef2306495392c756f8d37fb4990037d889274528984133df3ae4`,
  `GrpcTimeoutMetadata` at :76, key `"grpc-timeout"` at :83;
  `timeout_encoding.cc:232` `ParseTimeout`
  (`timeout_encoding.h:67`); legacy `chttp2_transport.cc` SHA-256
  `5f6db26ea65c66d9476243de7b2aa5b1b1f0a94090050200835f730cbef9f302`,
  `GrpcTimeoutMetadata` at :1632 and :1927/:1932.
- Fresh dup screen run firsthand (5 queries, totals above); #11945
  ruled out by reading the issue itself via the public REST API
  (2017-07-26, node-grpc 1.4.1, deadline fired too early).

**What is NOT verified / still owed:**
- No diff exists for this pack (fix wording only); a diff-builder
  must generate it from a worktree at 507a9537 with
  `git apply --check` against a pristine copy.
- No C++ build or patched-build re-run exists anywhere for this
  finding; CI must validate.
- A FRESH GitHub API dup screen is owed again immediately before
  filing (per the PR-direct rule).
- Parent filing decision is pending (row 657) — nothing was filed,
  pushed, or branched by this worker. No files were deleted, no
  credentials used, no schedules created, no git work done.
