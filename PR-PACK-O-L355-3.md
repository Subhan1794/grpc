# PR PACK — O-L355-3: PH2 retains ~56x RSS on DATA floods of empty messages (live PoC, parent decides filing)

**Status: LIVE-VERIFIED Medium, ISSUE-REPORT PACK — NOT A FIX-PR PACK.**
**Parent-decision dependency (row 509: "parent decides filing;
R-L355..."). This lane was report-only and filed nothing; the
coordinator/parent decides whether to file. The retaining layer is
UNPINNED (residual R-L355-3) and NO FIX IS WRITABLE from this pack —
the Fix section below is an investigation plan plus a candidate
mitigation direction, explicitly flagged as unproven. Do NOT file
this as a fix PR. If filed, file as an ISSUE describing the
amplification + retention, with the mechanism question open. No
PR/issue filed by this worker, no git work done, no diff generated.**

- Candidate: O-L355-3 (lane L355, note
  `lanes/L355/L355-differential-testing-9-NOTE.md` §0/§8;
  GRPC.xlsx row 509, Medium, "Verified — live (PR pack owed)",
  "parent decides filing").
- Live PoC: released grpcio 1.86.0 wheel in `poc-venv`, loopback
  only, fresh server per case per transport (`GRPC_EXPERIMENTS=
  ph2_server` vs legacy default); raw-socket client. Evidence:
  `lanes/L355/l355_followup.py` (RSS retention series),
  `lanes/L355/l355_stack.py` (3-flood stacking),
  `lanes/L355/l355_results_battery6.jsonl`,
  `lanes/L355/l355_results_battery7.jsonl`,
  `lanes/L355/l355_battery6.log`, `lanes/L355/l355_battery7.log`,
  `lanes/L355/l355_battery7_stack.log`,
  `lanes/L355/l355_battery7_stack2.log`; model
  `lanes/L355/l355_model.py` **143/143 PASS, run twice**.
- Hunt HEAD: `5bf167f6ea199b329435c0d8d8ddbc289049ed94` at lane time
  (no drift; 44/44 anchors in the sibling lane L372 at the same
  HEAD line; this pack's HEAD is `507a9537` per the task brief —
  the PH2 server transport file
  `src/core/ext/transport/chttp2/transport/http2_server_transport.cc`
  fetched firsthand at `507a9537` is 101,078 B, matching the lane
  era's byte size, i.e. no observable drift in the transport file).
  No fix site is pinned, so no line-level pin is claimed here.

## Proposed issue title (if the parent decides to file)

`[PH2] DATA flood of empty messages retains ~56x RSS after the call completes`

## Proposed issue body (paste-ready, professional)

### Issue

On the PH2 server transport, a single 5 MB DATA flood made of empty
gRPC messages pins ~316 MB of server RSS — a ~56x amplification —
and the memory is retained after the call completes. The same flood
on the legacy (chttp2) transport costs ~1x. An unauthenticated
client can pin ~316 MB of PH2 server RSS with one 5 MB valid flood
and reach ~597 MB with overlapping floods. The server stays alive
and every call completes with status 0; there is no crash, no
GOAWAY, and no protocol violation in the flood.

### Reproduction (live, loopback, released grpcio 1.86.0)

Raw-socket client vs a PH2 server (`GRPC_EXPERIMENTS=ph2_server`).
One stream, 5,000,000 B of DATA in 16,384 B frames, each 5-byte
group an empty gRPC message, all inside the advertised window, no
protocol violation. Drivers: `lanes/L355/l355_followup.py` (B7
retention series), `lanes/L355/l355_stack.py` (stacking).

| Leg | Shape | Legacy RSS | PH2 RSS |
|---|---|---|---|
| B6/B7 control | 5 MB DATA, empty messages | 33,556 → 35,908 KB (+2,352 KB, ~1x) | **33,372 → 315,968 KB (+282,596 KB, 56.5 KB of RSS per flood KB)** |
| B7 retention | same 5 MB flood, sampled +0/+5/+10/+30 s after the call completed (status 0) | — | **34,172 → 315,964 KB, flat at every sample — retained, not freed** |
| B7 scaling | 1 MB flood | — | **34,148 → 90,928 KB (+56,780 KB, 56.8x — linear)** |
| B7 stacking | one server, three sequential 5 MB floods | — | **33,164 → 315,844 → 315,876 → 597,164 KB**, flat after +15 s idle — flood 2 plateaus (arena reuse, +32 KB) but flood 3 steps up +281,288 KB when it overlaps the drain backlog |
| B6 legacy control | 5 MB flood | 34,160 → 39,020 KB, flat | — |

Per-message state is ~281 B per empty message (5,000,000 B / 5 B
= ~1M messages → +282 MB). Server stays ALIVE throughout; every
call completes grpc 0; no GOAWAY anywhere.

### Root cause

**NOT PINNED.** The exact retaining layer (transport read buffer vs
call-handler queue vs arena) is not identified — no instrumented
build was attempted in this lane. What is established:

- The amplification is PH2-specific (legacy streams/discards the
  same messages at ~1x), so the retaining structure lives on the
  PH2 path, not in the shared call handler.
- The memory is retained after the call completes with status 0
  (flat at +0/+5/+10/+30 s), so it is not transient per-call
  buffering that drains on completion.
- Stacking is step-wise, not per-flood linear: sequential
  well-separated floods plateau at ~316 MB (arena reuse), and a
  second step needs overlap with the drain backlog.
- Harness note: the first stacking attempt showed the server still
  draining flood 1 when flood 2's send timed out at the 0.5 s
  socket timeout (sendall blocked — server not reading); with a
  30 s send timeout all three floods completed. The B6
  `data-5mb-overflow` legacy EOF at t=1.508 is NOT claimed (single
  occurrence, unreproduced in the B7 rep, likely a transient
  server-side race).

### Impact

Medium. Resource-exhaustion DoS: unauthenticated, valid,
in-window traffic; linear 56x amplification; retained memory
(does not drain after the call); ~597 MB reachable with
overlapping floods from one client connection. No crash was
observed and PH2 is the opt-in experimental transport, which caps
the severity below High — but the amplification is real, live, and
differential against legacy, and a server running PH2 in
production inherits it.

### Why Medium, not High / not Low

- Not High: no crash observed; PH2 is opt-in experimental, not
  the default transport; the retaining layer is unpinned, so the
  worst case (unbounded growth under sustained flooding) is
  unproven — stacking plateaus between well-separated floods.
- Not Low: 56x retained amplification from valid traffic is a real
  availability defect, not a cosmetic deviation; it reproduces
  exactly across reps (315,964/315,968 KB in B6 and B7) and scales
  linearly (56.8x at 1 MB).

### Fix

**NOT WRITABLE — no fix is proposed as a patch.** The retaining
layer must be pinned first (residual R-L355-3):

1. Vary message size/count and watch RSS per message to separate
   per-message state from per-frame/per-connection state.
2. Test sustained-rate growth (continuous flooding — does RSS climb
   past 597 MB or plateau?).
3. Test whether the retained memory is per-connection (does closing
   the connection release it? B7 kept the connection open during
   sampling; the stack run closed each flood connection and RSS
   still stepped up, suggesting it is NOT per-connection, but that
   was not isolated cleanly).
4. An instrumented build or heap profile would settle which layer
   retains (transport read buffer vs handler queue vs arena).

Candidate mitigation direction (UNPROVEN — do not present as the
fix): bound the per-stream/per-connection queued message state on
the PH2 read path, or process inbound DATA incrementally instead of
materialising per-message state for the whole flood. Either change
needs the pinned retaining layer first, plus a regression test that
replays the 5 MB empty-message flood and asserts RSS stays within
a small multiple of the flood size after the call completes.
No diff was generated for this pack (git work forbidden for this
worker).

### Tests

- Regression test (to be written once the retaining layer is
  pinned): replay the B7 shape (5 MB DATA of empty messages on one
  stream, PH2 server) and assert server RSS after call completion
  stays within (e.g.) 2x of the flood size, and stays flat-or-falling
  over a +30 s retention window.
- Scaling test: 1 MB flood must stay ~linear-or-better with the
  5 MB result (no super-linear step).
- Existing PH2 transport tests
  (`test/core/transport/chttp2/http2_server_transport_test.cc`)
  must keep passing.

### Honest limits (read before filing)

- **The mechanism is unpinned.** Do not present any retaining
  layer as the cause; the issue must state the layer as unknown.
- **PH2 is opt-in experimental** — say so in the filing; do not
  present this as a default-transport defect.
- **No crash observed.** Do not overstate as a crash/High.
- **Stacking is step-wise, not per-flood linear.** Do not claim
  every additional 5 MB flood adds ~282 MB.
- **The B6 legacy EOF is not claimed** (single occurrence,
  unreproduced).
- **Parent decision required** (row 509): this pack does not
  authorise filing by itself.
- **No dup screen was run by the lane** (web search only, per the
  lane note §0 — actually the lane note records no dup screen at
  all for O-L355-3); the GitHub API screen in this pack is the
  first API screen (see Dup screen).

### Relationship to earlier reports

- **Base lane L288 (differential-testing-8, NO-HIGH + 3 Lows):**
  this lane reuses L288's builders/runner and extends them; all
  five L288/L264/L224 re-verification legs reproduce exactly in B5
  (O-L288-1a DTS-huge → PH2 GOAWAY-2; O-L288-1b prio-len4-idle →
  PH2 GOAWAY-1; O-L288-2 set-enablepush2 → PH2 silent close 5.009
  s; O-L264-1 wu-zero-open → PH2 GOAWAY-1; O-L224-1 c2-key-ffff →
  PH2 stalls 3/3). O-L355-3 is a NEW finding in the same
  differential-testing program, not a re-grade of any of those.
- **Same-lane siblings (L355):** O-L355-1 (Low, DTS 4097 →
  GOAWAY-2 not COMPRESSION_ERROR 9) and O-L355-2 (Low, unsolicited
  SETTINGS ACK → PH2 GOAWAY-2 vs legacy silent close) are the
  wrong-code family — O-L355-3 is a different class (resource
  exhaustion, not a wrong error code) and must not be folded into
  a combined wrong-code report. O-L355-4/O-L355-5 are legacy-side
  observations (legacy rejects all padded frames; legacy GOAWAY
  for bad SETTINGS is first-frame-only), not PH2 findings.
- **O-L288-2 root-caused this lane (§0a)** to the GOAWAY-vs-5 s
  race (`kGoawaySendTimeoutSeconds = 5u`) — a separate PH2 defect
  with its own fix site; not part of this pack.
- **Nearest prior reports (dup screen):** #13250 (closed,
  "memory is not free properly in streaming mode if we don't read
  all data sent from clients") — closest in spirit (retained
  memory on streaming), but the trigger there is unread data on
  legacy, not PH2 empty-message amplification; #8187 (closed,
  "Memory-based server flow control" — a feature request, not a
  defect); #33645 (closed, high memory usage streaming gNMI).
  None matches this finding; cite #13250 as the nearest neighbour
  if filing.

## What NOT to include

- Do NOT present a fix — none is writable until R-L355-3 pins the
  retaining layer.
- Do NOT claim a crash, unbounded growth under sustained flooding,
  or per-flood-linear stacking — all unproven.
- Do NOT present this as a default-transport defect — PH2 is
  opt-in experimental.
- Do NOT fold O-L355-3 into the wrong-code family (O-L355-1/2) or
  into O-L288-2's GOAWAY race — different classes, different fix
  sites.
- Do NOT claim the B6 legacy EOF — unreproduced single occurrence.
- Do NOT file without the parent decision (row 509) and a fresh
  GitHub API dup screen immediately before filing.

## Dup screen

Fresh GitHub API `search_issues` screen run by this worker,
2026-12-05 ~16:55 PKT (queries contain no parens; result JSON
unescaped from the double-escaped envelope before parsing).
Upstream AND our own open PRs screened.

| # | Query | total_count | Verdict |
|---|---|---|---|
| 1 | `repo:grpc/grpc PH2 memory DATA flood empty messages RSS` | **0** | No hits at all. |
| 2 | `repo:grpc/grpc http2 memory amplification DATA frames retained` | **24** | No match. All 24 closed. Nearest: #13250 [closed] memory not freed in streaming mode if we don't read all data (unread-data trigger on legacy, not PH2 empty-message amplification); #8187 [closed] memory-based server flow control (feature request); #33645 [closed] high memory usage streaming gNMI; #14175 [closed] multiple HEADERS crash (different). Rest are flakes, flow-control, or unrelated memory issues. |
| 3 | `repo:grpc/grpc author:Subhan1794 PH2 memory` | **0** | No own-PR overlap. |

**Dup screen verdict: CLEAN — no matching open upstream report and
no overlap with our own open PRs (#44083–#44116) or issue #44099.**
Nearest neighbour to cite in the filing: #13250 (closed,
distinguished above). NOTE: this screen was run at pack time; the
PR-direct rule still requires a FRESH screen immediately before
filing.

## Live verification (this pack, 2026-12-05 ~16:5x PKT)

- Lane note read in full
  (`lanes/L355/L355-differential-testing-9-NOTE.md`, §0–§11);
  numbers re-confirmed from the note (B6/B7 315,964/315,968 KB,
  1 MB +56,780 KB, stacking 315,844 → 315,876 → 597,164 KB,
  legacy +2,352 KB, model 143/143 ×2).
- Transport file existence checked firsthand at HEAD `507a9537`
  via raw.githubusercontent.com:
  `src/core/ext/transport/chttp2/transport/http2_server_transport.cc`
  101,078 B (matches the lane-era size). No fix site pinned — none
  claimed.
- No files deleted, no PR/issue filed, no git work, no credentials
  used, no schedules created, no C++ build attempted.
