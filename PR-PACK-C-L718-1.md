# PR PACK — C-L718-1: PH2 client kills a whole connection on one PRIORITY frame for an idle stream (GOAWAY PROTOCOL_ERROR)

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the dup screen was NOT run for this pack (parent-owned
R-L718-3); the coordinator/parent files; this worker only drafts.**

- Candidate: C-L718-1 (lane L718, note
  `lanes/L718/L718-c-core-server-call-lifecycle-6-NOTE.md` §3.1/§4;
  GRPC.xlsx row 865: Medium, "Verified — live (PR pending — GitHub API
  dup screen owed)").
- Live PoC: fake raw server vs released grpcio 1.86.0 PH2 client over a
  unix-domain socket (sandbox TCP intercept forces UDS for client legs;
  see the lane note §0(c)), loopback only. Evidence:
  `lanes/L718/client_c1_prio_idle2_ph2_run{1,2}.txt`,
  `lanes/L718/client_c3_prio_idle2_nc_ph2_run{1,2}.txt`,
  `lanes/L718/client_c5_prio_idle4_ac_ph2_run{1,2}.txt`,
  `lanes/L718/client_c4_wu_idle2_nc_ph2_run{1,2}.txt`,
  `lanes/L718/client_c0/c2_*` (controls),
  `lanes/L718/client_summary.txt`, `client_summary_r2.txt`
  (runners `lanes/L718/L718_client.py`).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (verified via
  `git ls-remote` by lane L718 at start AND end, no drift).
  `src/core/ext/transport/chttp2/transport/frame.cc` is byte-identical
  between hunt HEAD `507a9537` and fork master `bf2b94b0`
  (`git diff 507a9537 bf2b94b0 -- <file>` empty) — the fix site pins at
  both.
- Fix diff: `PR-C-L718-1.patch` (SHA-256
  `66ad3ec0556703f4ff896bc01f4ac36930e02452fe7c645ec23e8c214d135e85`,
  42 lines, 1 file, +17/−3), generated from a real edit in worktree
  `pr-work/c-l718-1` (detached HEAD `507a9537`); `git apply --check`
  CLEAN against a pristine `507a9537` copy of the file and the applied
  result is byte-identical to the worktree fix (SHA-256
  `fde93e31e33d356e9535a34a2dbac8b380902e4cda3cd03125905789219bbdf2`,
  verified firsthand by this worker).

## Proposed PR title

`[PH2] Do not treat a PRIORITY frame on an idle stream as a connection error on the client`

## Proposed PR body (paste-ready, professional)

### Issue

A single PRIORITY frame for an idle stream kills the whole PH2 client
connection with GOAWAY `PROTOCOL_ERROR`, failing every in-flight RPC
on that connection.

A PRIORITY frame is the one frame type RFC 9113 §5.1 explicitly
permits on an idle stream ("An endpoint that receives any frame other
than PRIORITY on a stream in [idle] state MUST treat it as a
connection error of type PROTOCOL_ERROR"). The PH2 frame validator
rejects it anyway — on the client side it does not even consult the
exemption: the `is_client` branch returns the connection error for ANY
frame type with a stream id greater than the last stream id the client
created, while the server-side branch at least consults
`is_metadata_frame` (and gets it wrong for PRIORITY — see the
server-side twin, C-L704-1). The GOAWAY debug text the client sends
states the very rule the code violates: "an endpoint that receives an
unexpected stream identifier MUST respond with a connection error".

### Reproduction (live, loopback, released grpcio 1.86.0)

Fake raw server over a unix-domain socket vs a PH2 client
(`GRPC_EXPERIMENTS=ph2_client`). One 14-byte PRIORITY frame — header
length 5, type 2, flags 0, stream id 2; payload
`\x00\x00\x00\x00\x10` — on a stream id greater than the last stream id
the client created (trivially true on a fresh connection: sid 2 with
no streams at all; sid 4 after one completed call).

Driver: `lanes/L718/L718_client.py` (legs c1/c3/c5; frame bytes in the
PRIORITY trigger: 9-byte header + 5-byte payload).

| Leg | Shape | Legacy client | PH2 client |
|---|---|---|---|
| c0 | PING mid-call (control) | RPC pending, no GOAWAY | RPC pending, no GOAWAY (×2) |
| c1 | PRIORITY sid 2 mid-call | RPC pending, no GOAWAY | **GOAWAY `last_sid=0 err=1` + RST sid 1 err=1 + RPC INTERNAL** (×2) |
| c2 | PRIORITY sid 1 (open stream) | RPC pending, no GOAWAY | RPC pending, no GOAWAY (×2, harmless) |
| c3 | PRIORITY sid 2, no call, conn up | conn stays READY, no GOAWAY | **GOAWAY `err=1` + channel → IDLE** (×2) |
| c4 | WINDOW_UPDATE sid 2, no call (RFC-correct contrast) | conn stays READY, no GOAWAY | GOAWAY `err=1` + channel → IDLE (×2) |
| c5 | PRIORITY sid 4 after a completed call | call `b'ok'`, conn stays READY | **GOAWAY `err=1` + channel → IDLE** (×2; the call itself returned `b'ok'`) |

So the trigger is exactly "PRIORITY on a stream id greater than the
last stream id the client created". The client process survives and
can reconnect — the kill is per-connection, not client-wide — but
every in-flight RPC on the connection fails, and no reconnect is
attempted (`conns=1`, channel READY → IDLE).

### Trace proof (frame-level diagnostic)

`lanes/L718/client_c1_prio_idle2_ph2_run1.txt` (PH2, run 1; run 2
identical):

```
L718-RAW t=0.52 rx frame=GOAWAY flags=0x0 sid=0 len=111 last_sid=0 err=1 debug=b'RFC9113: An endpoint that receives an unexpected stream identifier MUST respond with a connection error'
L718-RAW t=0.52 rx frame=RST flags=0x0 sid=1 len=4 errcode=1
L718-RAW t=0.52 client closed conn
L718-CLIENT connectivity=ChannelConnectivity.IDLE t=0.52
L718-CLIENT after-trigger: goaway_seen=True fut_done=True fut_exc=_MultiThreadedRendezvous: <_MultiThreadedRendezvous of RPC that terminated with:
	status = StatusCode.INTERNAL
	details = "RFC9113: An endpoint that receives an unexpected stream identifier MUST respond with a connection error"
```

The GOAWAY debug text is the `kUnknownStreamId` constant verbatim
(`frame.h:338`). The client's error GOAWAY always carries
`last_stream_id=0` by construction (`kLastIncomingStreamIdClient = 0`,
`http2_client_transport.cc:100`, passed at `:1484`) — clients have no
incoming streams in gRPC, and 0 is the safe (understating) direction.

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
        std::string(RFC9113::kUnknownStreamId));  // ANY frame type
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

The client branch returns the connection error unconditionally — it
never consults the exemption at all. The server-side branch at least
consults `is_metadata_frame` (and gets it wrong for PRIORITY,
C-L704-1); the client branch does not even try. RFC 9113 §5.1: "An
endpoint that receives any frame other than PRIORITY on a stream in
[idle] state MUST treat it as a connection error of type
PROTOCOL_ERROR" — PRIORITY is the single exempted frame type, for
clients as well as servers. `FrameType` has no `kPriority`
enumerator ("type 2 was Priority which has been deprecated",
`frame.cc:99`), which is presumably how the exemption was lost when
the validator was written: the frame type exists on the wire but not
in the enum.

The validator is shared: `ReadContext::ValidateHeader`
(`read_context.h:313-330`) forwards to it with `is_client_`, and it
is called from both transports (`http2_server_transport.cc:780`,
`http2_client_transport.cc:633`, where `GetLastStreamId()` is the
last stream id the client created — 0 if none). It runs on the raw
frame header before the payload is read (`frame.h:297`: "The checks
in this function MUST be done before the frame payload is read"), so
this branch is the only gate the PRIORITY frame hits.

### Impact

Single-frame trigger from the peer; kills the client's connection and
fails every in-flight RPC on it with INTERNAL (verified live: a call
in flight is killed mid-call; a connection with no call in flight
still drops to IDLE). The client process survives and can reconnect,
so the blast radius is one connection, not the client. The attacker
must control the server side (a malicious/compromised server, or a
proxy/MITM on the path) — a server can DoS all of its own clients'
connections at will. Any conforming server or priority-signaling
intermediary that emits PRIORITY for not-yet-open streams trips it as
an interop hazard: a standards-compliant peer can kill its own
clients' connections by doing something the RFC permits. (Contrast
leg c4: PH2 treats PRIORITY exactly like WINDOW_UPDATE — both
connection errors — while RFC 9113 §5.1 exempts only PRIORITY. The
legacy client ignores both: lenient, and RFC-correct for PRIORITY.)

### Why Medium, not High / not Low

- Not High: per-connection only — the client process survives, other
  connections are unaffected, and it can reconnect; the attacker must
  control the server/peer side; and the PH2 client is experimental
  (default off; client rollout expected August 2027).
- Not Low: it is a real, twice-reproduced-per-leg, single-frame
  remote connection kill in the shipped 1.86.0 PH2 client with the
  root cause pinned to the exact statement, the code contradicting
  the RFC, plus a genuine interop hazard for compliant peers.

### Fix

Exempt PRIORITY in the idle-stream check on the client branch. The
frame then flows to `ParseFramePayload`, whose `default:` case returns
`Http2UnknownFrame{}`, and `ProcessIncomingFrame(Http2UnknownFrame&&)`
on the client (`http2_client_transport.cc:572-577`) returns Ok —
"RFC9113: Implementations MUST ignore and discard frames of unknown
types." No stream is looked up and nothing is dereferenced on that
path, so the exempted frame is silently ignored, exactly as the RFC
requires.

The change is client-scoped by construction: only the `is_client`
branch is touched; the server branch (`!is_metadata_frame`) is
byte-identical to HEAD. The server-side twin is fixed separately by
C-L704-1 — see "Fold vs separate" below; this diff does not fix it
and does not depend on it.

```diff
diff --git a/src/core/ext/transport/chttp2/transport/frame.cc b/src/core/ext/transport/chttp2/transport/frame.cc
index a6f8b94b5b..7098e3bda3 100644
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
@@ -897,9 +904,16 @@ Http2Status ValidateFrameHeader(const uint32_t max_frame_size_setting,
         current_frame_header.type == static_cast<uint8_t>(FrameType::kHeader) ||
         is_continuation_frame;
     if (GPR_UNLIKELY(is_client)) {
-      return Http2Status::Http2ConnectionError(
-          Http2ErrorCode::kProtocolError,
-          std::string(RFC9113::kUnknownStreamId));
+      // RFC 9113 §5.1: an idle stream may receive HEADERS or PRIORITY. A
+      // PRIORITY frame on an idle stream is not a connection error; once it
+      // passes validation it is parsed as Http2UnknownFrame and ignored
+      // (ParseFramePayload / ProcessIncomingFrame), matching how this
+      // transport already treats unknown frame types.
+      if (GPR_UNLIKELY(current_frame_header.type != kPriorityFrameType)) {
+        return Http2Status::Http2ConnectionError(
+            Http2ErrorCode::kProtocolError,
+            std::string(RFC9113::kUnknownStreamId));
+      }
     } else if (GPR_UNLIKELY(!is_metadata_frame)) {
       // For servers, if the stream id is not known, it means the Headers have
       // not been received for this stream yet. This means that the stream is
```

Diff stat: 1 file changed,
`src/core/ext/transport/chttp2/transport/frame.cc`, 17 insertions,
3 deletions. A named constant is used instead of re-adding a
`kPriority` enumerator, so no `switch (FrameType)` needs a new case
(`ParseFramePayload` already routes type 2 through its `default:`
unknown-frame path; `Http2FrameTypeString` already reports it as
`UNKNOWN(2)`). The constant and its comment are identical to the
ones in the C-L704-1 diff — that is the overlap the parent must
decide on (see "Fold vs separate").

### Tests

Natural home (per `src/core/ext/transport/chttp2/AGENTS.md`):
`test/core/transport/chttp2/frame_test.cc` — the
`ValidateFrameHeaderTest` suite is already parameterized on
`is_client` and already asserts that DATA on an idle stream is a
connection error with `kUnknownStreamId` on the client side
(`frame_test.cc:1382-1397`), so the PRIORITY case slots in beside
it. A unit test on `ValidateFrameHeader` is the most direct
regression test, since the defect and the fix both live there.

Proposed regression test (DRAFT sketch — not compiled or run
in-sandbox; no C++ build exists here, so CI must validate it and
adjust the harness plumbing if needed):

```cpp
// Regression test: a PRIORITY frame (type 2) on an idle stream must
// NOT be a connection error on the client (RFC 9113 §5.1 exempts
// exactly PRIORITY). Before the fix, ValidateFrameHeader returned
// PROTOCOL_ERROR with kUnknownStreamId here, killing the whole
// client connection.
TEST(ValidateFrameHeaderTest, PriorityOnIdleStreamIsNotAnErrorClient) {
  Http2FrameCountTracker tracker;
  // PRIORITY on an idle stream (sid 5 > last stream id 1), client side,
  // first SETTINGS already processed. Length 5 is the real PRIORITY
  // payload size.
  Http2FrameHeader priority_header{/*length=*/5, /*type=*/2,
                                  /*flags=*/0, /*stream_id=*/5};
  EXPECT_TRUE(ValidateFrameHeader(
                  /*max_frame_size_setting=*/100,
                  /*incoming_header_in_progress=*/false,
                  /*incoming_header_stream_id=*/0, priority_header,
                  /*last_stream_id=*/1, /*is_client=*/true,
                  /*is_first_settings_processed=*/true, tracker,
                  GrpcErrors::kMaxSecurityFrameSize)
                  .IsOk());
  // Control: DATA on the same idle stream MUST still be a connection
  // error of type PROTOCOL_ERROR with kUnknownStreamId.
  Http2FrameHeader data_header{/*length=*/10, /*type=*/0, /*flags=*/0,
                              /*stream_id=*/5};
  EXPECT_THAT(ValidateFrameHeader(
                  /*max_frame_size_setting=*/100,
                  /*incoming_header_in_progress=*/false,
                  /*incoming_header_stream_id=*/0, data_header,
                  /*last_stream_id=*/1, /*is_client=*/true,
                  /*is_first_settings_processed=*/true, tracker,
                  GrpcErrors::kMaxSecurityFrameSize),
              Http2StatusIs(Http2Status::Http2ErrorType::kConnectionError,
                            Http2ErrorCode::kProtocolError,
                            RFC9113::kUnknownStreamId));
}
```

What the test must establish: PRIORITY on an idle stream passes
validation on the client (and is then ignored downstream), while DATA
on the same idle stream still fails validation with PROTOCOL_ERROR /
`kUnknownStreamId`. The exact `Http2FrameCountTracker` construction
and the `Http2Status::IsOk()` accessor need confirmation against the
test harness in CI/review — the scenario above is the requirement,
not a claim that the sketch runs as written. The sketch mirrors the
existing client-side DATA case in the same file (`frame_test.cc`
TEST_P `ValidateFrameHeaderTest`, `is_client` branch) with only the
frame type/length and the expected outcome changed. An end-to-end
variant (raw PRIORITY frame mid-call, asserting the in-flight RPC
still completes with status 0) would cover the live shape from
§Reproduction; the must-run PH2 suites are
`test/core/transport/chttp2/http2_client_transport_test.cc` and
`http2_server_transport_test.cc`.

### Honest limits (read before merging)

- **The fix itself is source-level and NOT build-verified
  in-sandbox**: there is no Bazel/C++ build in this environment, so
  the diff was verified by source analysis against HEAD plus the
  live trace — not by compiling or running the patched C-core. CI
  must validate the fix and the regression test. The must-run PH2
  suites are `test/core/transport/chttp2/http2_client_transport_test.cc`
  and `http2_server_transport_test.cc`.
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel (PH2 client, loopback over UDS) sends the GOAWAY and
  closes the connection on one PRIORITY frame (c1 ×2, c3 ×2, c5 ×2,
  diagnostics ×2), with legacy controls agreeing throughout. The
  wheel is the built C-core evidence; the source analysis only
  explains it.
- **No dup screen has been run for this finding** (R-L718-3,
  parent-owned). A fresh GitHub API dup screen must run immediately
  before filing; a fix PR touching `frame.cc`'s idle branch would
  be the duplicate to look for — and the server-side twin C-L704-1
  (same function, adjacent branch) must be cited in the filing so
  the two are not mistaken for duplicates of each other.
- **This diff does NOT fix the server side.** The server branch is
  byte-identical to HEAD after this diff; C-L704-1 fixes it
  separately. A server receiving PRIORITY on an idle stream still
  kills the connection until C-L704-1 lands (and vice versa for the
  client until this lands). See "Fold vs separate".
- The sibling idle-stream GOAWAYs for DATA, RST_STREAM and
  WINDOW_UPDATE under PH2 are RFC-correct (§5.1 treats those as
  connection errors on idle streams) and are NOT part of this fix —
  leg c4 (WINDOW_UPDATE) stays a connection error after this diff,
  by design.

## Fold vs separate (PARENT DECISION — not decided by this worker)

C-L704-1's fix is SERVER-ONLY by construction: its diff adds the
`kPriorityFrameType` constant and an `is_allowed_frame_on_idle_stream`
exemption used only by the server branch, and its pack states
explicitly that the client-side PRIORITY issue is NOT fixed by it.
This pack is the client-side twin: same function
(`ValidateFrameHeader`, `frame.cc:895-911`), adjacent branches, same
constant, same one-line exemption shape — but a separate diff
(`PR-C-L718-1.patch`, +17/−3) that touches only the `is_client`
branch and leaves the server branch byte-identical to HEAD. The two
standalone diffs CONFLICT with each other in either order (verified
firsthand by this worker: applying `diffs/c-l704-1.diff` then
`PR-C-L718-1.patch` fails at hunk 1, line 107 — the shared
`kPriorityFrameType` constant already exists; applying
`PR-C-L718-1.patch` first then `diffs/c-l704-1.diff` fails at the
same hunk for the same reason). So they cannot both land as-is: the
second to merge must be rebased onto the first (drop the duplicate
constant hunk, re-anchor the branch hunk). One combined PR would be
cleaner — a single constant plus one shared
`is_allowed_frame_on_idle_stream` boolean used by both branches
(`is_client && !is_allowed...` / `!is_allowed...`), one review, one
regression test parameterized on `is_client` covering both sides —
and it would close the whole `ValidateFrameHeader` idle-stream
PRIORITY defect in one merge instead of two sequential rebases. The
case for keeping them separate is only that the two findings were
verified on different stacks (server vs client legs) and carry
separate severity/impact write-ups; the code change itself is one
defect in one function. Parent decides: fold into one PR, or file
separately with the second rebased onto the first.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must validate it (see "Honest limits").
- Do NOT claim a dup screen was run — none was; it is owed
  immediately before filing.
- Do NOT claim the server side is fixed by this diff — it is not;
  C-L704-1 is the server-side fix.
- Do NOT claim WINDOW_UPDATE on an idle stream is fixed — it is
  RFC-correct as a connection error and stays one (leg c4).
- Do NOT row the sibling DATA/RST/WINDOW_UPDATE idle-stream GOAWAYs
  as defects — they are RFC-correct divergences, recorded for
  completeness in the lane note (§3.1/§3.6).
- Do NOT conflate with L647-C1 (trailers-only / END_STREAM-on-HEADERS
  SIGSEGV, dup-blocked by #43519) or the CallV3 deadline-enforcement
  skip (L647-C2/C3 / O-L466-3 family) — both are widenings in the
  same lane note, not this finding, and neither is fixed by this
  diff.
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.

## Dup screen

**NOT RUN.** Parent-owned residual R-L718-3: a fresh GitHub API dup
screen is owed immediately before any filing of C-L718-1. The fix
PR, if any exists upstream, would touch `frame.cc`'s idle branch
(`ValidateFrameHeader`, `is_client` / `kUnknownStreamId`).

## Dup-family analysis

- **C-L704-1 (GRPC.xlsx row 858) — server-side twin, NOT a
  duplicate.** Same function (`ValidateFrameHeader`,
  `frame.cc:895-911`), same RFC §5.1 exemption, same fix shape — but
  a different branch (`else if (!is_metadata_frame)`, server) and a
  different direction (server receiving PRIORITY vs client receiving
  PRIORITY), verified on different stacks (raw-socket client vs PH2
  server for C-L704-1; fake raw server vs PH2 client over UDS for
  C-L718-1). C-L704-1's diff does not change client behavior and
  this diff does not change server behavior; each finding needs its
  own fix. Cite C-L704-1 in the filing so the two are linked, not
  mistaken for duplicates.
- **L647-C1 (trailers-only / END_STREAM-on-HEADERS SIGSEGV,
  dup-blocked by upstream #43519)** — different defect (null-deref
  in `ProcessMetadata` on the server), different code path, not
  fixed by this diff.
- **C-L697-1 (retry buffer-overrun SIGABRT)** — different defect,
  different file, not fixed by this diff.
- **L13-C1/L18-C1 (PH2 null-deref, dup-blocked by upstream #43519)**
  — different defect, not fixed by this diff.
- No other PRIORITY/GOAWAY issue in this family is known to this
  worker; the fresh dup screen immediately before filing is the
  check that decides it.

## Live verification (this pack, 2026-12-05 ~01:2x–01:4x PKT)

- Lane note read in full (`lanes/L718/L718-c-core-server-call-lifecycle-6-NOTE.md`,
  385 lines, SHA-256 prefix `edb7181b` — matches the sheet); GRPC.xlsx
  row 865 confirmed firsthand (C-L718-1, Medium, "Verified — live (PR
  pending — GitHub API dup screen owed)").
- Fix-site pins re-confirmed firsthand from source at HEAD `507a9537`:
  idle branch `frame.cc:895-911`, `FrameType` has no `kPriority`
  enumerator (`frame.cc:99`), `kUnknownStreamId` text `frame.h:338`
  byte-matches the live GOAWAY debug text, `ReadContext::ValidateHeader`
  forwarding `read_context.h:313-330`, client call site
  `http2_client_transport.cc:633` (`GetLastStreamId()`),
  `ParseFramePayload` `default:` → `Http2UnknownFrame`
  (`frame.cc:751-752`), client `ProcessIncomingFrame(Http2UnknownFrame&&)`
  returns Ok (`http2_client_transport.cc:572-577`),
  `kLastIncomingStreamIdClient = 0` (`http2_client_transport.cc:100`,
  passed at `:1484`).
- Evidence spot-checked firsthand: `client_c1_prio_idle2_ph2_run1.txt`
  (GOAWAY `last_sid=0 err=1` + RST sid 1 errcode=1 + RPC INTERNAL with
  the exact `kUnknownStreamId` message + channel READY → IDLE,
  `conns=1`).
- C-L704-1 pack read in full (`PR-PACK-C-L704-1.md`); its diff
  (`diffs/c-l704-1.diff`, 1 file, +16/−1) inspected hunk by hunk.
  This pack's diff was NOT copied from it — it was built from a real
  edit in worktree `pr-work/c-l718-1` and differs in the branch it
  touches (client, not server).
- Fix built from a real edit in worktree `pr-work/c-l718-1`
  (detached HEAD `507a9537`); diff `PR-C-L718-1.patch` generated
  with `git diff`; `git apply --check` CLEAN against a pristine
  `507a9537` copy of the file; applied result byte-identical to the
  worktree fix (SHA-256 `fde93e31...`, both copies).
- Fold-conflict verified firsthand in scratch dirs: C-L704-1 then
  C-L718-1 fails (`patch failed: frame.cc:107`); C-L718-1 then
  C-L704-1 fails the same way. The shared `kPriorityFrameType`
  constant hunk is the collision point in both orders.
- Main repo `~/workspace/bounty-grpc/grpc` untouched (`git status`
  clean, no `kPriorityFrameType` present); the C-L704-1 pack and diff
  were not modified. No files deleted, no PR/issue filed, no branch
  pushed, no credentials used, no schedules created, no C++ build
  attempted, `build-src-l448/` never opened. No `MEMORY.md` edit.
