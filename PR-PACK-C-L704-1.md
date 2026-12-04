# PR PACK — C-L704-1: PH2 kills a whole connection on one PRIORITY frame for an idle stream (GOAWAY PROTOCOL_ERROR)

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the dup screen was NOT run for this pack (parent-owned
R-L704-3); the coordinator/parent files; this worker only drafts.**

- Candidate: C-L704-1 (lane L704, note
  `lanes/L704/L704-c-core-server-call-lifecycle-5-NOTE.md` §3.1/§4;
  GRPC.xlsx row: Medium, proposed).
- Live PoC: raw socket vs released grpcio 1.86.0 PH2 server, loopback
  only. Evidence: `lanes/L704/diag_prio_ph2_run{1,2}.txt`,
  `lanes/L704/depth2_e17_prio_kill_ph2_run{1,2}.txt`,
  `lanes/L704/depth_e12_prio_unknown_ph2_run{1,2}.txt`,
  `lanes/L704/depth2_summary.txt` (runners `lanes/L704/L704_diag.py`,
  `L704_depth.py`, `L704_depth2.py`).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (verified via
  `git ls-remote` by lane L704 at start AND end, no drift).
  `src/core/ext/transport/chttp2/transport/frame.cc` is byte-identical
  between hunt HEAD `507a9537` and fork master `bf2b94b0`
  (`git diff 507a9537 bf2b94b0 -- <file>` empty) — the fix site pins at
  both.
- Fix diff: `diffs/c-l704-1.diff` (SHA-256
  `52c39df01d8ce9097f2211aec65d20cb990e506c3fd175e8ea539c8de42cdc18`,
  39 lines, 1 file, +16/−1), generated from a real edit in worktree
  `worktrees/c-l704-1` (detached HEAD `507a9537`); `git apply --check`
  CLEAN in the main repo and the applied result is byte-identical to
  the worktree fix (verified firsthand by this worker).

## Proposed PR title

`[PH2] Do not treat a PRIORITY frame on an idle stream as a connection error`

## Proposed PR body (paste-ready, professional)

### Issue

A single PRIORITY frame for an idle stream kills the whole PH2 server
connection with GOAWAY `PROTOCOL_ERROR`, aborting every in-flight RPC
on that connection.

A PRIORITY frame is the one frame type RFC 9113 §5.1 explicitly
permits on an idle stream ("An endpoint that receives any frame other
than PRIORITY on a stream in [idle] state MUST treat it as a
connection error of type PROTOCOL_ERROR"). The PH2 frame validator
rejects it anyway — and the GOAWAY debug text it sends states the
very rule the code violates: the message says an idle stream may
receive "HEADERS or PRIORITY", while the check that produced it
exempts only HEADERS (and CONTINUATION).

### Reproduction (live, loopback, released grpcio 1.86.0)

Raw socket to a PH2 server (`GRPC_EXPERIMENTS=ph2_client` /
`ph2_server`). One 14-byte PRIORITY frame — header length 5, type 2,
flags 0, stream id 5; payload `\x00\x00\x00\x00\x10` — on a stream id
greater than the last stream id the server has seen (trivially true
on a fresh connection: sid 5 with no streams at all).

Driver: `lanes/L704/L704_depth2.py e17_prio_kill` (frame bytes in
`leg_e17`: `frame(2, 0x0, 5, b"\x00\x00\x00\x00\x10")`).

| Leg | Shape | Legacy | PH2 |
|---|---|---|---|
| e12 | PRIORITY on unknown sid 5, no streams | timeout, connection open, exit 0 | **GOAWAY `last_sid=0 err=1`, connection closed, exit 0** (×2) |
| e17 | slow unary in flight on sid 1; PRIORITY on idle sid 5 mid-call | status 0, handler done `active=true` @3.035s | **client read `('closed', None)`, no status; handler runs to completion with `active=false` @3.053s — its response is undeliverable** (×2) |
| e18 | PRIORITY on the OPEN stream sid 1 mid-call | status 0 | status 0 (×2, harmless) |
| e19 | PRIORITY on the CLOSED stream sid 1 after a completed call | status 0, then timeout | status 0, then timeout (×2, connection stays open) |

So the trigger is exactly "PRIORITY on a stream id greater than the
last seen stream id". A fresh connection to the same port after the
kill stays OPEN and the server process exits 0 — the kill is
per-connection, not server-wide.

### Trace proof (frame-level diagnostic)

`lanes/L704/diag_prio_ph2_run1.txt` (PH2, run 1; run 2 identical):

```
DIAG prio mode=ph2_client_server t=0.02 frame=SETTINGS flags=0x0 sid=0 len=18 ...
DIAG prio mode=ph2_client_server t=0.02 frame=SETTINGS flags=0x1 sid=0 len=0 ...
DIAG prio mode=ph2_client_server t=0.02 frame=GOAWAY flags=0x0 sid=0 len=160 last_sid=0 err=1 ...
DIAG prio mode=ph2_client_server t=0.02 CLOSED-BY-PEER
```

The GOAWAY payload is the `kIdleStreamError` string verbatim
(`frame.h:414-417`):

```
Stream Idle : Receiving any frame other than HEADERS or PRIORITY on a
stream in this state MUST be treated as a connection error of type
PROTOCOL_ERROR.
```

### Root cause

`src/core/ext/transport/chttp2/transport/frame.cc`,
`ValidateFrameHeader` (:895–911 at HEAD `507a9537`):

```cpp
if (GPR_UNLIKELY(current_frame_header.stream_id > last_stream_id)) {
  const bool is_metadata_frame =
      current_frame_header.type == static_cast<uint8_t>(FrameType::kHeader) ||
      is_continuation_frame;
  if (GPR_UNLIKELY(is_client)) {
    return Http2Status::Http2ConnectionError(
        Http2ErrorCode::kProtocolError,
        std::string(RFC9113::kUnknownStreamId));
  } else if (GPR_UNLIKELY(!is_metadata_frame)) {
    // For servers, if the stream id is not known, it means the Headers have
    // not been received for this stream yet. This means that the stream is
    // still in idle state. A stream in idle state cannot receive any frames
    // other than HEADERS or PRIORITY.
    return Http2Status::Http2ConnectionError(
        Http2ErrorCode::kProtocolError,
        std::string(RFC9113::kIdleStreamError));
  }
}
```

`is_metadata_frame` is HEADERS-or-CONTINUATION only. PRIORITY
(type 2) is neither, so it falls into the error branch — even though
the comment directly above the return restates the exemption the code
fails to implement, and even though RFC 9113 §5.1 exempts exactly
PRIORITY. `FrameType` has no `kPriority` enumerator ("type 2 was
Priority which has been deprecated", `frame.cc:99`), which is
presumably how the exemption was lost when the validator was written:
the frame type exists on the wire but not in the enum.

The validator is shared: `ReadContext::ValidateHeader`
(`read_context.h:313-330`) forwards to it with `is_client_`, and it
is called from both transports (`http2_server_transport.cc:780`,
`http2_client_transport.cc:633`). It runs on the raw frame header
before the payload is read (`frame.h:297`: "The checks in this
function MUST be done before the frame payload is read"), so this
branch is the only gate the PRIORITY frame hits.

### Impact

Unauthenticated single-frame remote trigger; aborts all in-flight
RPCs on the victim connection (verified live: a slow unary in flight
is killed mid-call, its response undeliverable). The server process
survives and other connections are unaffected, so the blast radius is
one connection, not the server. Legitimate HTTP/2 peers also send
PRIORITY for not-yet-open streams as part of normal priority
signaling, so this is additionally a live interop hazard: a
standards-compliant peer can kill its own connection by doing
something the RFC permits.

### Why Medium, not High / not Low

- Not High: per-connection only — the server process survives, other
  connections are unaffected, and a connection is normally
  per-client, so an attacker mostly kills their own connection's
  RPCs. Cross-tenant impact needs a shared-connection intermediary
  (a proxy/gateway multiplexing many users onto one upstream
  connection).
- Not Low: it is a real, twice-reproduced, single-frame remote
  connection kill in the shipped 1.86.0 PH2 server with the root
  cause pinned to the exact statement, the code contradicting its own
  comment and the RFC, plus a genuine interop hazard for compliant
  peers.

### Fix

Exempt PRIORITY in the idle-stream check. The frame then flows to
`ParseFramePayload`, whose `default:` case returns
`Http2UnknownFrame{}`, and `ProcessIncomingFrame(Http2UnknownFrame&&)`
(`http2_server_transport.cc:702-706`) returns Ok — "RFC9113:
Implementations MUST ignore and discard frames of unknown types."
No stream is looked up and nothing is dereferenced on that path, so
the exempted frame is silently ignored, exactly as the RFC requires.

The change is server-scoped by construction: the client branch
returns `kUnknownStreamId` before consulting `is_metadata_frame`,
so adding PRIORITY to the allowed set does not alter client
behavior. (Whether the client side should likewise exempt PRIORITY
on idle streams is an open question for the maintainer — see
"Honest limits"; it was not live-verified.)

```diff
diff --git a/src/core/ext/transport/chttp2/transport/frame.cc b/src/core/ext/transport/chttp2/transport/frame.cc
index a6f8b94b5b..c25f5e82ec 100644
--- a/src/core/ext/transport/chttp2/transport/frame.cc
+++ b/src/core/ext/transport/chttp2/transport/frame.cc
@@ -107,6 +107,13 @@ enum class FrameType : uint8_t {
   kCustomSecurity = 200,  // Custom Frame Type
 };
 
+// RFC 9113 §5.1: PRIORITY (type 2) is the one frame type an idle stream
+// may receive besides HEADERS. Priority signaling was removed from the
+// wire format (hence no kPriority enumerator above), but peers still send
+// PRIORITY frames; retain the type number so ValidateFrameHeader can
+// exempt it from the idle-stream connection error.
+constexpr uint8_t kPriorityFrameType = 2;
+
 constexpr uint8_t kFlagEndStream = 1;
 constexpr uint8_t kFlagAck = 1;
 constexpr uint8_t kFlagEndHeaders = 4;
@@ -896,11 +903,19 @@ Http2Status ValidateFrameHeader(const uint32_t max_frame_size_setting,
     const bool is_metadata_frame =
         current_frame_header.type == static_cast<uint8_t>(FrameType::kHeader) ||
         is_continuation_frame;
+    // RFC 9113 §5.1: an idle stream may receive HEADERS or PRIORITY. A
+    // PRIORITY frame on an idle stream is not a connection error; once it
+    // passes validation it is parsed as Http2UnknownFrame and ignored
+    // (ParseFramePayload / ProcessIncomingFrame), matching how this
+    // transport already treats unknown frame types.
+    const bool is_allowed_frame_on_idle_stream =
+        is_metadata_frame ||
+        current_frame_header.type == kPriorityFrameType;
     if (GPR_UNLIKELY(is_client)) {
       return Http2Status::Http2ConnectionError(
           Http2ErrorCode::kProtocolError,
           std::string(RFC9113::kUnknownStreamId));
-    } else if (GPR_UNLIKELY(!is_metadata_frame)) {
+    } else if (GPR_UNLIKELY(!is_allowed_frame_on_idle_stream)) {
       // For servers, if the stream id is not known, it means the Headers have
       // not been received for this stream yet. This means that the stream is
       // still in idle state. A stream in idle state cannot receive any frames
```

Diff stat: 1 file changed,
`src/core/ext/transport/chttp2/transport/frame.cc`, 16 insertions,
1 deletion. A named constant is used instead of re-adding a
`kPriority` enumerator, so no `switch (FrameType)` needs a new case
(`ParseFramePayload` already routes type 2 through its `default:`
unknown-frame path; `Http2FrameTypeString` already reports it as
`UNKNOWN(2)`).

### Tests

Natural home (per `src/core/ext/transport/chttp2/AGENTS.md`):
`test/core/transport/chttp2/http2_server_transport_test.cc` — the
must-run PH2 server test suite. A unit test on `ValidateFrameHeader`
is the most direct regression test, since the defect and the fix
both live there.

Proposed regression test (DRAFT sketch — not compiled or run
in-sandbox; no C++ build exists here, so CI must validate it and
adjust the harness plumbing if needed):

```cpp
// Regression test: a PRIORITY frame (type 2) on an idle stream must
// NOT be a connection error (RFC 9113 §5.1 exempts exactly PRIORITY).
// Before the fix, ValidateFrameHeader returned PROTOCOL_ERROR with
// kIdleStreamError here, killing the whole connection.
TEST(ValidateFrameHeaderTest, PriorityOnIdleStreamIsNotAnError) {
  Http2FrameHeader priority_header{/*length=*/5, /*type=*/2,
                                  /*flags=*/0, /*stream_id=*/5};
  Http2FrameCountTracker tracker;
  // No header block in progress, no streams seen yet (last_stream_id 0),
  // server side, first SETTINGS already processed.
  EXPECT_TRUE(ValidateFrameHeader(
                  /*max_frame_size_setting=*/16384,
                  /*incoming_header_in_progress=*/false,
                  /*incoming_header_stream_id=*/0, priority_header,
                  /*last_stream_id=*/0, /*is_client=*/false,
                  /*is_first_settings_processed=*/true, tracker,
                  /*max_security_frame_size=*/0)
                  .IsOk());
  // Control: DATA on the same idle stream MUST still be a connection
  // error of type PROTOCOL_ERROR.
  Http2FrameHeader data_header{/*length=*/5, /*type=*/0, /*flags=*/0,
                              /*stream_id=*/5};
  EXPECT_FALSE(ValidateFrameHeader(
                   /*max_frame_size_setting=*/16384,
                   /*incoming_header_in_progress=*/false,
                   /*incoming_header_stream_id=*/0, data_header,
                   /*last_stream_id=*/0, /*is_client=*/false,
                   /*is_first_settings_processed=*/true, tracker,
                   /*max_security_frame_size=*/0)
                   .IsOk());
}
```

What the test must establish: PRIORITY on an idle stream passes
validation (and is then ignored downstream), while DATA on the same
idle stream still fails validation with PROTOCOL_ERROR. The exact
`Http2FrameCountTracker` construction and the `Http2Status::IsOk()`
accessor need confirmation against the test harness in CI/review —
the scenario above is the requirement, not a claim that the sketch
runs as written. An end-to-end variant (raw PRIORITY frame mid-call,
asserting the in-flight RPC still completes with status 0) would
cover the live shape from §Reproduction.

### Honest limits (read before merging)

- **The fix itself is source-level and NOT build-verified
  in-sandbox**: there is no Bazel/C++ build in this environment, so
  the diff was verified by source analysis against HEAD plus the
  live trace — not by compiling or running the patched C-core. CI
  must validate the fix and the regression test. The must-run PH2
  suites are `test/core/transport/chttp2/http2_server_transport_test.cc`
  and `http2_client_transport_test.cc`.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel (PH2 server, loopback) sends the GOAWAY and closes
  the connection on one PRIORITY frame (e12 ×2, e17 ×2, diagnostics
  ×2), with legacy controls agreeing throughout. The wheel is the
  built C-core evidence; the source analysis only explains it.
- **No dup screen has been run for this finding** (R-L704-3,
  parent-owned). A fresh GitHub API dup screen must run immediately
  before filing; a fix PR touching `frame.cc`'s idle branch would
  be the duplicate to look for.
- **Client-side impact is static-only inference, not
  live-verified**: the shared validator gates the PH2 client too
  (N28; `http2_client_transport.cc:633`), but no fake-raw-server vs
  live grpcio client leg was run (R-L704-4). This fix deliberately
  does not change client behavior.
- The sibling idle-stream GOAWAYs for DATA, RST_STREAM and
  WINDOW_UPDATE under PH2 are RFC-correct (§5.1 treats those as
  connection errors on idle streams) and are NOT part of this fix.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must validate it (see "Honest limits").
- Do NOT claim a dup screen was run — none was; it is owed
  immediately before filing.
- Do NOT claim client-side impact is live-verified — it is a
  static-only inference (R-L704-4).
- Do NOT row the sibling DATA/RST/WINDOW_UPDATE idle-stream GOAWAYs
  as defects — they are RFC-correct divergences, recorded for
  completeness in the lane note (§3.1).
- Do NOT conflate with L647-C1 (trailers-only SIGSEGV, dup-blocked
  by #43519) or the CallV3 deadline-enforcement skip (L647-C2/C3 /
  O-L466-3 family) — both are widenings in the same lane note, not
  this finding, and neither is fixed by this diff.
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.

## Dup screen

**NOT RUN.** Parent-owned residual R-L704-3: a fresh GitHub API dup
screen is owed immediately before any filing of C-L704-1. The fix
PR, if any exists upstream, would touch `frame.cc`'s idle branch
(`ValidateFrameHeader`, `is_metadata_frame` / `kIdleStreamError`).

## Live verification (this pack, 2026-12-05 ~00:31–00:45 PKT)

- Lane note read in full (`lanes/L704/L704-c-core-server-call-lifecycle-5-NOTE.md`,
  18,466 B); model pins N27/N28 re-confirmed firsthand from source at
  HEAD `507a9537`: idle branch `frame.cc:895-911`, `kIdleStreamError`
  text `frame.h:414-417` byte-matches the live GOAWAY debug text,
  `ReadContext::ValidateHeader` forwarding `read_context.h:313-330`,
  `ParseFramePayload` `default:` → `Http2UnknownFrame`
  (`frame.cc:751-752`), `ProcessIncomingFrame(Http2UnknownFrame&&)`
  returns Ok (`http2_server_transport.cc:702-706`).
- Evidence files spot-checked firsthand: `diag_prio_ph2_run1.txt`
  (GOAWAY `last_sid=0 err=1` + `CLOSED-BY-PEER`),
  `depth2_e17_prio_kill_ph2_run1.txt` (handler `active=false`
  @3.053s, `fresh_connect=OPEN`), `depth_e12_prio_unknown_ph2_run1.txt`
  (`read=('closed', None)`), `depth2_summary.txt` (e17/e18/e19 all
  exit 0).
- Fix built from a real edit in worktree `worktrees/c-l704-1`
  (detached HEAD `507a9537`); diff `diffs/c-l704-1.diff` generated
  with `git diff`; `git apply --check` CLEAN in the main repo
  (`bf2b94b0`, where `frame.cc` is byte-identical to `507a9537`);
  applied result byte-identical to the worktree fix.
- No files deleted, no PR/issue filed, no credentials used, no
  schedules created, no C++ build attempted. No `MEMORY.md` edit.
