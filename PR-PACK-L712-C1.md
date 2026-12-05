# PR PACK — L712-C1: bad gRPC message-flag byte silently truncates a streaming response with status OK (deframe error swallowed)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L712-C1 (lane L712, note `lanes/L712/L712-slice-arena-message-parsing-6-NOTE.md` §4.2, Findings row 1026, Medium).
- Live verification: fake HTTP/2 server sends msg1, a bad-flag message (flag byte 0x02), a good msg3, then trailers with status 0. Bidi badflag2_then_good: OK + truncation in ALL 13 runs ([50, 0] in 11, [50] in 2 — msg3 NEVER delivered); bidi badflag1 (bad flag on FIRST message): OK, 0 msgs ×3 — the entire stream silently empty; server-streaming badflag1: OK, 0 msgs; unary badflag1: stub returns None (no exception) — silent null response; unary badflag2_then_good: DEADLINE_EXCEEDED (msg3 sits in frame_storage behind the trailing-metadata gate). Model `l712_model.py` 26/26 PASS, run ×2 byte-identical (sha256 `588f4005…` both; coordinator re-ran firsthand, 26/26 PASS). Live legs A/B agree except the documented [50] vs [50, 0] race.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are firsthand from `raw.githubusercontent.com/grpc/grpc/507a9537/...` at HEAD.
- Diff: NOT built — the coordinator session cannot do git work (no git/build/import on the checkout). Parent builds the diff the same way as #44115/#44116 (implementation worker + parent verification: `git apply --check` forward + reverse, changed files byte-identical between hunt HEAD 507a9537 and fork master 47536d69).

## Proposed PR title

`[core] Fail the call on a bad gRPC message-flag byte instead of silently truncating the stream`

## Proposed PR body (paste-ready, professional)

### Issue

A message whose 5-byte gRPC header carries a flag byte other than `0x00` (uncompressed) or `0x01` (compressed) is a deframe error — but the client swallows it. A streaming call then returns success with a truncated prefix of the messages, or with zero messages, and no error. A malicious or buggy server can make a client believe it received the complete stream.

Observed, live, against the released client (loopback, scripted HTTP/2 server sending msg1, a flag-`0x02` message, a good msg3, then trailers with status 0):

- Bidi streaming, bad flag on the second message: call returns OK with `[50, 0]` in 11 of 13 runs and `[50]` in 2 of 13 — the good third message is never delivered. The phantom empty message is produced by the error path itself (a run with no msg3 at all still returns `[50, 0]`).
- Bidi streaming, bad flag on the FIRST message: call returns OK with zero messages — the entire stream is silently empty.
- Server-streaming, bad flag on the first message: same — OK, zero messages.
- Unary, bad flag on the first message: the stub returns `None` with no exception — a silent null response.
- Unary, bad flag on the second message: the call hangs to deadline (the good message sits in the frame buffer behind the trailing-metadata gate).

### Root cause

`grpc_deframe_unprocessed_incoming_frames`
(`src/core/ext/transport/chttp2/transport/frame_data.cc`) switches on
the flag byte: `0` → uncompressed, `1` → compressed, anything else →
error `"Bad GRPC frame type 0x%02x"`.

`grpc_chttp2_maybe_complete_recv_message`
(`src/core/ext/transport/chttp2/transport/chttp2_transport.cc:2355`)
handles that error by setting `s->seen_error = true` and resetting
`frame_storage` — dropping all buffered bytes, including
subsequently-arrived good messages — and then, once trailing metadata
is published, schedules the pending receive closure as plain success
(`null_then_sched_closure(&s->recv_message_ready)`). The error value
is dropped on the floor, and the stream is never cancelled, so the
trailers complete normally with status 0.

The size-limit path in the same function does the opposite: a
max-length violation schedules the receive closure WITH the error
(`null_then_sched_closure_with_error`) and explicitly cancels the
stream (`grpc_chttp2_cancel_stream`), so the RPC fails. The plain
deframe-error path does neither — the two error paths are asymmetric,
and only the size path is correct.

### Impact

Silent data truncation with OK status on streaming responses (and a
silent null response on unary, a hang to deadline on unary when the
bad message is not first). Any client that trusts a streaming
response to be complete — e.g. a client that applies only the
messages it received — acts on a truncated prefix while believing
the stream finished normally. Counter-weight, stated honestly: the
trigger requires a malicious or buggy server (the same threat model
as the cardinality hang in #36769); there is no crash, no memory
unsafety, and no cross-call effect (the reset is per-stream; the
next call on a new stream is unaffected).

### Reproduction (live, loopback, released grpcio 1.86.0)

A scripted HTTP/2 server that, on one stream, sends a valid first
message, then a DATA frame whose 5-byte gRPC header has flag byte
`0x02`, then a valid third message, then trailers with `grpc-status:
0`. A bidi client reading the stream to completion receives OK and
only the first message (plus, usually, a phantom empty message) —
the third message never arrives. Verified twice, 13/13 runs
truncated, plus the first-message and unary variants above.

Controls: a corrupt gzip payload fails the call loudly with
INTERNAL `"Decompression failed due to zlib error"`; a message
over the max-recv cap fails loudly with RESOURCE_EXHAUSTED. Only
the deframe flag error is swallowed.

### Fix

Treat a non-size deframe error like the size error in
`grpc_chttp2_maybe_complete_recv_message`: schedule the receive
closure with the deframe error instead of plain success, and cancel
the stream so the RPC fails instead of returning a truncated OK
stream. The existing size path is the precedent in the same
function — the fix mirrors it. One caution from the existing code:
the cancellation must be delayed until after the receive closure is
scheduled (as the size path already does), because cancelling
immediately re-enters `maybe_complete_recv_message` while the
deframing loop is still on the stack and the error context is lost.

### Tests

A regression test that drives the receive path with a bad-flag frame
and asserts the call fails with the deframe error instead of
returning OK with a truncated stream — covering the bidi
bad-flag-on-second-message case (truncation + phantom empty
message), the bad-flag-on-first-message case (silently empty
stream), and the unary case (silent null response). The
implementation worker writes the test in the repo's existing
transport test shape; CI must build and run it.

### Relationship to earlier reports (dup screen)

No upstream issue or PR reports this silent truncation. Dup screen
CLEAN (2026-12-05, fresh GitHub API, 6 queries, totals 106/0/13/24/0/0);
closest hits, all body-checked, all different defects:

- **#36769** (open, cardinality hang — "Cardinality violations should use error code 'unimplemented'"): a stream with the wrong NUMBER of messages hangs; different bug, do NOT conflate.
- **#44013** (open, 2026-11-23, "[C++] Server ends a streaming RPC with OK instead of INTERNAL when a request message fails to deserialize"): server-side, application-deserialize layer, request direction; this report is client-side, transport-deframe layer, response direction, and a different trigger (frame flag byte vs protobuf payload).
- **#33580** (closed, 1.30.2, "grpc crash in grpc_deframe_unprocessed_incoming_frames"): a crash in deframe; different symptom, ancient.
- **#37992** (closed, Python client unexpected EOF after a streaming request), **#31712** (closed, stream read not responding), **#33037** (closed, client hangs and cannot return), **#23277** (closed, intermittent Stream Removed / Deadline Exceeded): hangs and EOFs that surface as errors — none is a silent OK truncation.
- Own open PRs: searches `author:Subhan1794 deframe` and `author:Subhan1794 "message flag"` both return 0 hits; none of the 24 open PRs touches the chttp2 deframe path.

Related family, not a duplicate: the decompression-error and
size-limit paths in the same function already fail loudly — this PR
brings the deframe-error path into line with them.

## Filing notes

- File as ONE PR with the title and body above. Suggested branch name: `fix/l712-c1-deframe-flag-error`.
- Fresh GitHub API dup screen owed immediately before filing (search the deframe shapes: `"Bad GRPC frame type"`, `deframe "message flag"`, `"maybe_complete_recv_message"`, and the #36769 / #44013 family for any new fix PR).
- Honest limits to keep in the PR (already in the body): the fix is source-verified only here; CI must build and run the regression test. The live leg table is in the lane note (`lanes/L712/L712-slice-arena-message-parsing-6-NOTE.md` §4.2).

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not; no C++ build in this environment, and the diff is not built yet).
- No claim of a remote trigger beyond a malicious or buggy server (the trigger is a server-sent frame; do not overstate it as a client-side remote exploit).
- No claim the phantom empty message is a separate bug (it is the same error path's scheduling race — [50, 0] in 11/13 runs vs [50] in 2/13).
- No mention of the sandbox, the wheel, or the hunt. Professional wording only.

## Pack-only notes (not for the PR body)

- **Fix-scope decision, recorded explicitly: mirror the size path, do not invent a new mechanism.** The fix is a two-line-shaped change in `grpc_chttp2_maybe_complete_recv_message`: (a) schedule the recv closure with the deframe error when `seen_error` is set by a non-size deframe failure, and (b) cancel the stream the same way the size path does. The re-entrancy caution in the existing comment (cancel delayed until after the closure is scheduled) applies equally — the implementation worker must keep that ordering, or the error context is discarded by a re-entrant invocation. The pack does NOT propose changing `grpc_deframe_unprocessed_incoming_frames` itself (its error is correct) or touching the legacy transport (its deframe path rejects bad flags differently and is out of this lane's scope).
- **What the fix must NOT change:** the size-limit path's behaviour (RESOURCE_EXHAUSTED on oversize messages, decompressed-length cap) and the decompression-error path (INTERNAL on corrupt gzip) both already fail loudly — the fix only brings the deframe-error path into line. The `message_size_limit_exceeded` flag must keep its existing meaning (set only by the size path); the deframe error must not be mislabelled as a size violation.
- **Test verification done here:** the lane's live legs (26/26 model PASS ×2, byte-identical; 13/13 badflag2 runs truncated) are the evidence base; the regression test itself is written by the implementation worker and validated by CI (no C++ build in this environment).
- **Not part of this PR:** R-L712-1 (server-side mirror — does a client sending a bad-flag message to a real server also get a silent OK end? Same swallow function is shared code, but the direction was not tested; separate question, do not fold it in without live proof); R-L712-2 (why PH2 client channels record zero channelz call counts); R-L712-3 (HPACK "Invalid HPACK index (62)" on a valid-looking block — harness artifact or real decoder edge, needs a from-HEAD C++ repro); R-L712-4 (phantom-empty-message scheduling race — same bug, not a separate finding). None is a row; R-L712-1..4 stay open residuals for the next lane.
- **Also from lane L712 (not rows, for context):** L712-I1 (PH2 client channels are channelz-blind), L712-I2 (max-recv cap applies to the decompressed length), L712-I3 (corrupt gzip fails loudly, unlike the deframe flag error) — Info rows 1027–1029, already rowed in batch 297. R-L696-1, R-L696-2, R-L679-4 all CLOSED in this lane.
- **Coordinator firsthand verification for this pack (2026-12-05 ~13:0x PKT):** re-fetched `frame_data.cc` and `chttp2_transport.cc` at HEAD 507a9537 from raw.githubusercontent.com — deframe switch confirmed (`case 0` → flags 0, `case 1` → GRPC_WRITE_INTERNAL_COMPRESS, `default` → `"Bad GRPC frame type 0x%02x"`); `maybe_complete_recv_message` confirmed at :2355 with the exact asymmetry (deframe error sets `seen_error` + resets `frame_storage`, then the closure is scheduled as plain success unless `message_size_limit_exceeded`, and the `grpc_chttp2_cancel_stream` block is gated on that flag only). Fresh dup screen run by the coordinator with `dup_l712.py` (totals 106/0/13/24/0/0; #36769/#44013/#33580 re-read via `issue_read` with clean JSON parsing — the first crude parse had grabbed a nested PR object for #36769 and is corrected here).
