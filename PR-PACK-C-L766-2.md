# PR PACK — C-L766-2: PH2 client fails in-flight calls with UNAVAILABLE on ANY server GOAWAY and never transparently retries

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT (fix sketch only — NO diff
built by this worker: git work was forbidden to this worker, so the diff
must be produced by the diff builder / parent from the Fix sketch below).
DO NOT FILE FROM THIS PACK WITHOUT A FRESH GitHub API DUP SCREEN
IMMEDIATELY BEFORE FILING (per the PR-direct rule) — a fresh dup screen
WAS run for this pack (see "Dup screen", 2026-12-05 ~16:37–16:45 PKT,
CLEAN), but the PR-direct rule requires it to be re-run immediately
before filing; the coordinator/parent files; this worker only drafts.**

- Candidate: C-L766-2 (lane L766, note
  `lanes/L766/L766-c-core-server-call-lifecycle-9-NOTE.md` §3.2/§4;
  GRPC.xlsx row 963: Medium, "Verified — live (PR pending — dup screen
  CLEAN 2026-12-05)").
- Live PoC: fake raw server vs released grpcio 1.86.0 PH2 client over a
  unix-domain socket (sandbox TCP intercept forces UDS for client legs;
  see the lane note §0(c) / L718 note §0(c)), loopback only. Evidence:
  `lanes/L766/client_g_last0_ph2_run{1,2}.txt`,
  `lanes/L766/client_g_last5_ph2_run{1,2}.txt`,
  `lanes/L766/client_g_lastmax_ph2_run{1,2}.txt`,
  `lanes/L766/client_g_eyc_pings_ph2_run{1,2}.txt`,
  `lanes/L766/client_g_eyc_other_ph2_run{1,2}.txt`,
  `lanes/L766/client_g_noerr_debug_ph2_run{1,2}.txt`,
  `lanes/L766/goaway_resp_a0_ph2.txt`, `lanes/L766/goaway_resp_a5_ph2.txt`,
  `lanes/L766/goaway_resp_amax_ph2.txt` (and the legacy controls
  `goaway_resp_a0_legacy.txt`, `goaway_resp_a5_legacy.txt`,
  `goaway_resp_amax_legacy.txt`, `goaway_resp_b_legacy.txt`),
  `lanes/L766/client_g_last0_legacy.txt` (transparent-retry control),
  `lanes/L766/analysis.txt` (runners `lanes/L766/L766_client.py`,
  `lanes/L766/goaway_resp_probe.py`).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (verified via
  `git ls-remote` by lane L766 at start AND end, no drift).
  `src/core/ext/transport/chttp2/transport/http2_client_transport.cc`
  is the fix site; its GOAWAY handler is quoted verbatim below from a
  fresh fetch at HEAD `507a9537` (this worker, 2026-12-05).

## Proposed PR title

`[PH2] Do not fail in-flight calls on GOAWAY; let processed streams finish and transparently retry unprocessed ones`

## Proposed PR body (paste-ready, professional)

### Issue

The PH2 client fails every in-flight call with `UNAVAILABLE`
("Orphaned") the moment the server sends a GOAWAY — including a
graceful GOAWAY, which is the routine server-drain signal used on
every deploy and restart — and it never transparently retries the
calls the server never processed.

RFC 9113 §5.4.1 is explicit about what a GOAWAY means: the server
keeps processing streams with stream id at or below
`last_stream_id`, and the client "can" retry requests that were not
processed (stream id above `last_stream_id`) on a new connection.
The PH2 client does neither: it reports a disconnection on any
GOAWAY, which orphans the transport and fails all in-flight calls
at once, and it closes the connection immediately — a response the
server sends 0.5 s after the GOAWAY hits a broken pipe. The legacy
client gets this right: the same call completes OK when the server
sends its response after the GOAWAY, and on `last_stream_id=0` it
transparently retries the unprocessed stream (RST, new connection,
re-sent HEADERS).

### Reproduction (live, loopback, released grpcio 1.86.0)

Fake raw server over a unix-domain socket vs a PH2 client
(`GRPC_EXPERIMENTS=ph2_client`), one open call on sid 1; then a
single well-formed GOAWAY; observe for 4 s. Legacy ×1 + PH2 ×2 per
leg, both PH2 runs identical everywhere.

Driver: `lanes/L766/L766_client.py` (legs g_last0/g_last5/g_lastmax/
g_eyc_pings/g_eyc_other/g_noerr_debug) and
`lanes/L766/goaway_resp_probe.py` (legs a0/a5/amax/b — GOAWAY, then a
full OK response on sid 1 after 0.5 s).

| Leg | Shape | Legacy client | PH2 client |
|---|---|---|---|
| g_last0 | GOAWAY last_sid=0, err=0 | call pending; **transparent retry: conns=2, HEADERS re-sent on a new connection** | **UNAVAILABLE "Orphaned", conns=1, hdrs=1 — no retry**; client sends GOAWAY err=2 "Orphaned" |
| g_last5 | GOAWAY last_sid=5, err=0 | call pending, conns=1 | **UNAVAILABLE "Orphaned"**; client sends GOAWAY err=2 "Orphaned" |
| g_lastmax | GOAWAY last_sid=2^31−1, err=0 (graceful) | call pending, conns=1 | **UNAVAILABLE "Orphaned"**; client sends GOAWAY err=2 "Orphaned" |
| g_eyc_pings | GOAWAY err=11, debug "too_many_pings" | call pending, conns=1 | **UNAVAILABLE "Orphaned"** |
| g_eyc_other | GOAWAY err=11, debug "custom-debug-data" | call pending, conns=1 | **UNAVAILABLE "Orphaned"** — the debug text does NOT surface to the app |
| g_noerr_debug | GOAWAY err=0, debug "bye" | call pending, conns=1 | **UNAVAILABLE "Orphaned"** |
| a5 (probe) | GOAWAY last_sid=5, then OK response 0.5 s later | **call completes OK** (val=b'ok') | **UNAVAILABLE "Orphaned"**; response send → BrokenPipe (client already closed the connection) |
| amax (probe) | graceful GOAWAY, then OK response 0.5 s later | **call completes OK** | **UNAVAILABLE "Orphaned"**; BrokenPipe |
| a0 (probe) | GOAWAY last_sid=0, then OK response 0.5 s later | call pending on the original attempt, but **transparent retry**: client RSTs sid 1, opens conn #2, re-sends HEADERS | **UNAVAILABLE "Orphaned"** (conns=1, hdrs=1, no retry); BrokenPipe |
| b (probe) | new call after GOAWAY | new call completes OK | new call completes OK — no channel poisoning |

Malformed GOAWAYs are NOT part of this finding: PH2 answers them
with byte-exact RFC GOAWAYs of its own (4-byte payload →
FRAME_SIZE_ERROR err=6; GOAWAY on sid=1 → PROTOCOL_ERROR err=1),
which is correct behavior. New calls after a GOAWAY work fine on
both stacks.

### Trace proof (frame-level diagnostic)

`lanes/L766/goaway_resp_a5_ph2.txt` (PH2; run 1 of the probe):

```
GOAWAY-RESP sent GOAWAY last_sid=5 err=0
GOAWAY-RESP t=0.60 rx type=7 flags=0x0 sid=0 len=16
GOAWAY-RESP t=0.60 rx type=3 flags=0x0 sid=1 len=4
GOAWAY-RESP t=0.60 client closed conn
... respond_ok ...
BrokenPipeError: [Errno 32] Broken pipe
```

The client answers the server's GOAWAY with its own GOAWAY (type 7)
and an RST_STREAM (type 3) for sid 1, then closes the connection —
all within the same instant (t=0.60) — so the server's response 0.5 s
later has nowhere to go. Contrast the legacy control
(`goaway_resp_a0_legacy.txt`): after the GOAWAY the client RSTs sid 1
and opens conn #2, re-sending HEADERS — the transparent retry the
PH2 client never attempts.

### Root cause

`src/core/ext/transport/chttp2/transport/http2_client_transport.cc`,
`ProcessIncomingFrame(Http2GoawayFrame&&)` (:465–519 at HEAD
`507a9537`), verified firsthand from source at HEAD by this worker:

```cpp
Http2Status Http2ClientTransport::ProcessIncomingFrame(
    Http2GoawayFrame&& frame) {
  // https://www.rfc-editor.org/rfc/rfc9113.html#name-goaway
  ...
  uint32_t last_stream_id = 0;
  absl::Status status(ErrorCodeToAbslStatusCode(
                          FrameErrorCodeToHttp2ErrorCode(frame.error_code)),
                      frame.debug_data.empty()
                          ? absl::string_view("GOAWAY received")
                          : frame.debug_data.as_string_view());
  if (GoawayManager::IsGracefulGoaway(frame)) {
    const uint32_t next_stream_id = PeekNextStreamId();
    last_stream_id = (next_stream_id > 1) ? next_stream_id - 2 : 0;
  } else {
    last_stream_id = frame.last_stream_id;
  }
  SetMaxAllowedStreamId(last_stream_id);
  ...
  // lie: use transient failure from the transport to indicate goaway has been
  // received.
  ReportDisconnection(status, disconnect_info, "got_goaway");
  return Http2Status::Ok();
}
```

The handler does the bookkeeping correctly — it computes the right
`last_stream_id` (graceful GOAWAYs are recognised via
`GoawayManager::IsGracefulGoaway`, `goaway.h:375-379`: err==NO_ERROR
AND last_stream_id==2^31−1, and `SetMaxAllowedStreamId` caps new
streams) — and then throws it all away: it reports a disconnection
unconditionally, for every GOAWAY, with no distinction between
streams at/below `last_stream_id` (which the server is still
processing and which should be allowed to finish) and streams above
it (which were never processed and should be transparently retried).
The code even labels the shortcut a "lie" in its own comment:
transient failure is used to signal "GOAWAY received".

The disconnection is what the app sees: `ReportDisconnection`
(:155-160) → `ReportDisconnectionLocked` (:162-170) sets the channel
to `GRPC_CHANNEL_TRANSIENT_FAILURE` and notifies the state watcher
(`NotifyStateWatcherOnDisconnectLocked`, :194-204); the watcher path
orphans the transport — `Orphan()` (:222-231) closes it with
`ToHttpOkOrConnError(absl::UnavailableError("Orphaned"))`
(`MaybeSpawnCloseTransport`, :229) — which is exactly the
UNAVAILABLE/"Orphaned" status and the immediate connection close the
live legs show. The transport-level status built from the GOAWAY's
error code and debug data (N68/N75 in the lane model) never reaches
the app: it is overridden by the "Orphaned" disconnect handling
(lane note §3.5 / residual R-L766-3).

### Impact

A graceful GOAWAY is the routine server-drain signal (deploys,
restarts, load-balancer rotation). On the PH2 client every such
drain becomes a user-visible failure of all in-flight calls on the
connection, and every unprocessed call loses the transparent retry
that the HTTP/2 contract promises — the app must retry by hand, if
it retries at all. The failure is deterministic (every well-formed
GOAWAY tested, ×2 runs each) and the blast radius is one connection
(the client process survives; new calls after a GOAWAY work fine).

### Why Medium, not High / not Low

- Not High: the app-visible code is the retryable UNAVAILABLE, so a
  retrying app recovers; there is no crash, no corruption and no
  security impact; the surface is the opt-in experimental client.
- Not Low: it is a deterministic, twice-reproduced-per-leg break of
  the core HTTP/2 graceful-drain contract in the shipped 1.86.0 PH2
  client, with the root cause pinned to the exact statement (the
  unconditional `ReportDisconnection("got_goaway")`), plus a genuine
  interop/robustness hazard for every server drain.

### Fix

Fix sketch (for the diff builder — NO diff was built by this worker;
git work was forbidden to this worker, so the diff must be produced
from this sketch and `git apply --check`ed against a pristine
`507a9537` copy before filing):

In `ProcessIncomingFrame(Http2GoawayFrame&&)`
(`http2_client_transport.cc:465-519`), stop reporting a disconnection
on GOAWAY receipt. Instead:

1. Keep the transport open for in-flight streams with
   `sid <= last_stream_id` (already computed, including the graceful
   case) until those streams complete — do not orphan/close the
   transport while they are still deliverable. `SetMaxAllowedStreamId`
   already prevents new streams above the cap, so no new work can
   start on the draining connection.
2. For streams with `sid > last_stream_id` — never processed by the
   server — route them to the transparent-retry path (new connection,
   re-sent HEADERS), matching the legacy client's observed behavior
   (RST sid 1, conn #2, re-sent HEADERS in `goaway_resp_a0_legacy.txt`)
   instead of failing them with UNAVAILABLE.
3. Report the disconnection only once the in-flight streams have
   settled (or, for the graceful case, when the transport would
   otherwise go idle) — the "got_goaway" disconnect notification,
   and the "Orphaned" close that follows it, must not fire while
   deliverable responses are still possible.

The change is client-transport-scoped by construction: only the
GOAWAY handler in `http2_client_transport.cc` is touched. The
server-side GOAWAY handler (`is_goaway_received_=true` +
`ReportDisconnection(TRANSIENT_FAILURE)` without closing the
transport, lane model N72) is a different path and is not changed by
this fix.

### Tests

Natural home (per `src/core/ext/transport/chttp2/AGENTS.md`):
`test/core/transport/chttp2/http2_client_transport_test.cc` — the
must-run PH2 client test suite. A transport-level regression test is
the most direct, since the defect and the fix both live in the
GOAWAY handler.

Proposed regression test (DRAFT sketch — not compiled or run
in-sandbox; no C++ build exists here, so CI must validate it and
adjust the harness plumbing if needed):

```cpp
// Regression test: a GOAWAY must not fail in-flight calls that the
// server is still processing (sid <= last_stream_id), and must
// transparently retry calls the server never processed
// (sid > last_stream_id). Before the fix, any GOAWAY reported a
// disconnection ("got_goaway") that orphaned the transport with
// UNAVAILABLE/"Orphaned" and closed the connection at once.
TEST(Http2ClientTransportTest, GoawayLetsProcessedStreamsFinish) {
  // Open a call on sid 1; deliver GOAWAY last_stream_id=5, err=NO_ERROR;
  // then deliver the response on sid 1. The call MUST complete OK.
  // (Mirrors live probe leg a5: legacy completes OK, PH2 failed
  // UNAVAILABLE/"Orphaned" with a BrokenPipe on the response.)
}
TEST(Http2ClientTransportTest, GoawayRetriesUnprocessedStreams) {
  // Open a call on sid 1; deliver GOAWAY last_stream_id=0, err=NO_ERROR.
  // The call MUST be transparently retried on a new connection
  // (re-sent HEADERS), not failed with UNAVAILABLE.
  // (Mirrors live probe leg a0: legacy retried, PH2 failed.)
}
TEST(Http2ClientTransportTest, GracefulGoawayDoesNotDisconnect) {
  // Deliver a graceful GOAWAY (err=NO_ERROR, last_stream_id=2^31-1)
  // with a call in flight. The transport MUST NOT report a
  // disconnection until the in-flight streams settle.
}
```

What the tests must establish: (a) a response arriving after a
GOAWAY on a stream at/below `last_stream_id` still completes the
call; (b) a stream above `last_stream_id` is retried, not failed;
(c) a graceful GOAWAY alone does not disconnect the transport. The
exact harness plumbing needs confirmation against the test suite in
CI/review — the scenarios above are the requirement, not a claim
that the sketch runs as written.

### Honest limits (read before merging)

- **The fix itself is a sketch and NOT build-verified in-sandbox**:
  there is no Bazel/C++ build in this environment, no diff was built
  by this worker (git work forbidden), so the diff must be produced
  from the sketch and validated by CI. The must-run PH2 suites are
  `test/core/transport/chttp2/http2_client_transport_test.cc` and
  `http2_server_transport_test.cc`.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel (PH2 client, loopback over UDS) fails in-flight calls
  with UNAVAILABLE/"Orphaned" on every well-formed GOAWAY tested
  (g_last0/g_last5/g_lastmax/g_eyc_pings/g_eyc_other/g_noerr_debug
  ×2 each, plus probes a0/a5/amax), with legacy controls agreeing
  throughout. The wheel is the built C-core evidence; the source
  analysis only explains it.
- **Dup screen WAS run for this pack** (see "Dup screen" below) and
  is CLEAN as of 2026-12-05 ~16:45 PKT — but the PR-direct rule
  still requires a fresh screen immediately before filing.
- **The exact internal starvation point for the sibling C-L766-1
  finding is a separate open question** (R-L766-2: whether the
  half-close is never re-enqueued vs only enqueued at `OnDone`) and
  is NOT part of this fix.
- **Whether the transport-level GOAWAY status (error-code mapping +
  debug-data message) is *intended* to be overridden by "Orphaned"**
  is an open question for the fix author (R-L766-3); this fix
  removes the override for the in-flight case by not disconnecting,
  but the author should confirm the intended app-visible status for
  a GOAWAY that genuinely ends the connection.
- Malformed GOAWAYs (short payload, non-zero stream id) are
  RFC-correct on PH2 and are NOT part of this fix.

## What NOT to include

- Do NOT claim the fix is build-verified — it is a sketch only; the
  diff must be built from it and CI must validate it (see "Honest
  limits").
- Do NOT claim a diff exists for this finding — none was built by
  this worker.
- Do NOT claim malformed GOAWAYs are broken — PH2 answers them with
  byte-exact RFC GOAWAYs (FRAME_SIZE_ERROR / PROTOCOL_ERROR).
- Do NOT claim the GOAWAY debug data reaches the app — it does not;
  the app sees UNAVAILABLE/"Orphaned" (R-L766-3).
- Do NOT row the HPACK-failure GOAWAY code observation (err=2
  INTERNAL_ERROR instead of COMPRESSION_ERROR 9) as a defect — both
  PH2 stacks terminate the connection, so the impact is the label
  alone (lane note §3.7).
- Do NOT conflate with C-L766-1 (PH2 client never sends END_STREAM;
  different fix site: `CallOutboundLoop` / `send_half_closed` /
  `MaybeAddStreamToWritableStreamList`), C-L747-1 (RST NO_ERROR
  false-success), or C-L718-1/C-L704-1 (PRIORITY on an idle stream;
  different trigger and fix site — see "Relationship to earlier
  reports").
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.

## Dup screen

**RUN — CLEAN (fresh, 2026-12-05 ~16:37–16:45 PKT, this pack).**
GitHub API `search_issues` via `/opt/hatch/bin/github` (result JSON
double-escaped in the envelope; unescaped whole stdout first, then
`total_count` parsed). Queries contained no parens. One 403 rate
limit hit on the 4th query; waited ~45 s and retried — succeeded.
Re-run immediately before filing per the PR-direct rule.

| Query | Total | Notes |
|---|---|---|
| `repo:grpc/grpc GOAWAY client transparent retry` | 21 | Closest: #31733 (Ruby client GOAWAY errors with max_connection_age, open, Ruby stack, not PH2 C-core), #24069 (see below), #14088 (legacy client stuck INTERNAL/GOAWAY after server restart, closed, legacy stack), #19969 (client creates new streams after GOAWAY, closed, legacy). None is a PH2 `http2_client_transport.cc` GOAWAY-handling defect. |
| `repo:grpc/grpc PH2 GOAWAY Orphaned` | 0 | Narrow query — zero hits. |
| `repo:grpc/grpc GOAWAY graceful drain client` | 4 | #38767 (ping_timeout, closed), #24237 (server graceful GOAWAY on shutdown, closed), #8695 (GOAWAY from intermediary, closed), #15514 (Ruby, closed). None matches. |
| `repo:grpc/grpc http2_client_transport GOAWAY` | 41 | Broad semantic query; top hits are legacy chttp2 issues, flakes and unrelated GOAWAY reports. Closest: #24069 (see below). None is a PH2 client GOAWAY defect. |
| `repo:grpc/grpc author:Subhan1794 GOAWAY` | 0 | Own-PR screen — no filed PR/issue of ours concerns GOAWAY handling. (Closest filed item overall is #44108 / C-L704-1, server-side PRIORITY — a different defect, cited as related, not a duplicate.) |

Closest hit checked firsthand: **#24069** ("Python gRPC client can't
handle HTTP/2 GOAWAY frame properly", closed, published 2020-09-08,
grpcio 1.26.0/1.31.0, legacy Python client, Nginx reload → "Socket
closed") — verified via page fetch this pack. It predates the PH2
transport entirely, concerns the legacy client stack, and reports a
different symptom (reconnect failure after Nginx reload, "Socket
closed") rather than the PH2 handler orphaning in-flight calls with
"Orphaned" on any GOAWAY. Not a duplicate.

## Relationship to earlier reports

- **C-L766-1 (same lane, same sheet family) — NOT a duplicate.**
  Different defect (PH2 client never sends END_STREAM until a
  response arrives; streaming calls hang to deadline), different fix
  site (`CallOutboundLoop` / `send_half_closed` /
  `MaybeAddStreamToWritableStreamList`, `stream_data_queue.h:590`),
  different live shape. Cite it as the sibling finding from the same
  lane, not as the same bug.
- **C-L747-1 — NOT a duplicate.** RST_STREAM with error code
  NO_ERROR falsely succeeds on the PH2 client; different frame,
  different handler, different fix site.
- **C-L718-1 / C-L704-1 (PRIORITY on an idle stream) — NOT
  duplicates.** Different trigger (server-sent PRIORITY vs
  server-sent GOAWAY), different fix site (`frame.cc`
  `ValidateFrameHeader` vs `http2_client_transport.cc`
  `ProcessIncomingFrame(GoawayFrame)`). Note the surface similarity
  (both are "PH2 client kills a connection on one server frame") and
  cite them so the two are linked, not mistaken for duplicates.
  C-L704-1 is filed as PR #44108 (server-side only); it does not
  touch the GOAWAY handler and does not fix this finding.
- **Upstream #24069 (2020, legacy Python GOAWAY handling, closed) —
  NOT a duplicate** (see "Dup screen": pre-PH2, legacy stack,
  different symptom).
- **Upstream #31733 (Ruby GOAWAY with max_connection_age, open) —
  NOT a duplicate.** Ruby client stack, not the PH2 C-core client
  transport.
- No other GOAWAY-handling issue in this family is known to this
  worker; the fresh dup screen immediately before filing is the
  check that decides it.

## Live verification (this pack, 2026-12-05 ~16:36–16:50 PKT)

- Lane note read in full (`lanes/L766/L766-c-core-server-call-lifecycle-9-NOTE.md`,
  540 lines; note SHA-256 `0610e23e90725d7396057629bad9ad4aa6ed18eddb28c47677f273b6d5fb986e`
  as recorded in the note itself); GRPC.xlsx row 963 confirmed as
  stated in the task (Medium, "Verified — live (PR pending — dup
  screen CLEAN 2026-12-05)").
- Fix-site pins re-confirmed firsthand from source at HEAD `507a9537`
  (fresh `curl` from `raw.githubusercontent.com/grpc/grpc/507a9537...`,
  default UA): GOAWAY handler `http2_client_transport.cc:465-519`
  (unconditional `ReportDisconnection(status, disconnect_info,
  "got_goaway")` at :517, with the "// lie: use transient failure
  ..." comment at :515-516); `ReportDisconnection` :155-160,
  `ReportDisconnectionLocked` :162-170 (sets
  `GRPC_CHANNEL_TRANSIENT_FAILURE` + notifies watcher),
  `NotifyStateWatcherOnDisconnectLocked` :194-204, `Orphan()` :222-231
  (`UnavailableError("Orphaned")` at :229), `SetMaxAllowedStreamId`
  :1738-1753 (only ever decreases, RFC 9113), `IsGracefulGoaway`
  `goaway.h:375-379` (err==NO_ERROR AND last_stream_id==2^31−1).
- Evidence spot-checked firsthand: `goaway_resp_a5_ph2.txt`
  (client GOAWAY + RST sid 1 + close at t=0.60, then BrokenPipe on
  the late response) and `goaway_resp_a0_legacy.txt` (legacy RSTs
  sid 1, opens conn #2, re-sends HEADERS — the transparent retry).
- Fresh GitHub API dup screen run for this pack (see "Dup screen"):
  totals 21 / 0 / 4 / 41 / 0, CLEAN; closest hit #24069 verified
  firsthand via page fetch (2020-09-08, legacy, closed — not a dup).
- No diff built (git work forbidden to this worker); no files
  deleted, no PR/issue filed, no branch pushed, no credentials used,
  no schedules created, no C++ build attempted, `build-src-l448/`
  never opened. No `MEMORY.md` edit. No existing pack modified.
