# PR PACK — C-L747-1: PH2 client RST_STREAM NO_ERROR → false RPC success (CWE-754 / CWE-20)

**Status: LIVE-VERIFIED, PACK-READY — EXCEPT the git-correct diff is NOT built.**
A system execution-risk notice in this session prohibits git / build / test /
import / extract operations on repo checkouts, so no worktree, no
`git apply --check`, no reverse-apply and no byte-identity check could be
performed by the coordinator. **The parent must authorize the git work or
reroute it before the diff is built.** What this pack DOES contain, verified
firsthand by the coordinator: the fix-site pin, the fresh GitHub API dup
screen (CLEAN), the proposed fix text, and the paste-ready PR body. Do NOT
file on the proposed diff text alone — the diff must be generated from a
real file edit and verified before filing.

- Candidate: C-L747-1 (lane L747, note
  `lanes/L747/L747-c-core-server-call-lifecycle-8-NOTE.md`, SHA `cfa8301b`,
  429 lines, Medium). Findings row in GRPC.xlsx: row 943, "Verified — live
  (PR pending — dup screen CLEAN 2026-12-05)" (status updated by the
  coordinator after the fresh screen below).
- Repo: **grpc/grpc**. HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`.
  All pins below are at that HEAD.
- Live verification: fake raw server vs live grpcio client over UDS;
  RST_STREAM on the open stream sid 1 mid-call. d11 (PH2 run1 + run2,
  identical) + independent re-check `d11_probe.py` (10 runs: ec0/2/8 ×
  legacy/PH2 + message-first variants on both stacks, with explicit
  `code()` / `details()` / `cancelled()` assertions). Model 16/16 PASS
  ×2 byte-identical (coordinator re-ran firsthand rc=0, 16/16).

## Proposed PR title

`[PH2] Do not treat RST_STREAM NO_ERROR as success on the client`

## Proposed PR body (paste-ready, professional)

### Issue

When a peer sends RST_STREAM with error code NO_ERROR (0) on an open
call, the PH2 client reports the RPC as a **success** — `StatusCode.OK`,
no error, `result()` returning `None` — instead of failing it:

```python
# fake raw server sends RST_STREAM error code 0 on the open stream mid-call
future = channel.unary_unary(...)(request)
future.result()  # None — no exception
future.code()    # StatusCode.OK
future.cancelled()  # False
```

Worse, if a response HEADERS + DATA message was already delivered,
the call succeeds with the message and **no trailers / grpc-status
ever received** (`val=b'ok', code()=OK`) — a partial response
presented as a complete successful RPC. The legacy transport fails
the same legs correctly (`INTERNAL "Stream removed (RST_STREAM
(Received RST_STREAM with error code 0))"`).

### Root cause

Client `src/core/ext/transport/chttp2/transport/http2_client_transport.cc`,
`ProcessIncomingFrame(RstStreamFrame)` (~394), builds
`absl::Status(ErrorCodeToAbslStatusCode(error_code), "Reset stream
frame received.")` with no `kNoError` special case.
`FrameErrorCodeToHttp2ErrorCode(0)` returns `kNoError` (0 ≤ max), and
`ErrorCodeToAbslStatusCode(kNoError)` returns
`absl::StatusCode::kOk` (`http2_status.h:58-63`). The OK status flows
into `stream->OnResetReceived(status)` and the call completes as a
success with no response (or with a partial message and no trailing
status). **The server already has the fix:**
`http2_server_transport.cc:521-527` special-cases it —
`error_code == kNoError ? absl::UnavailableError("RST_STREAM frame
received with no error.") : ...` — and the server side was confirmed
live (RST NO_ERROR mid-handler → handler completes with
`active=false`, no response sent). The client path was simply missed.

### Impact

Silent false success / response suppression: a peer that sends
RST_STREAM NO_ERROR on an open call makes the PH2 client believe the
RPC succeeded with status OK when the server aborted it without
trailers. Severity is Medium, not High: no crash, no connection kill,
no DoS — integrity of RPC results only — and exploitation needs a
malicious/buggy server or a MITM (normal servers send trailers, never
RST NO_ERROR on an open call). The fix is a one-line mirror of the
server-side special case.

### Reproduction (live, loopback, released grpcio 1.86.0)

| RST errcode | Stack | RPC outcome |
|---|---|---|
| 0 (NO_ERROR) | PH2 client | **future done, exc=None, val=None; `code()=StatusCode.OK`, `cancelled()=False`, `result()=None`; NO GOAWAY; channel stays READY** |
| 0, after response HEADERS + DATA | PH2 client | **`val=b'ok', code()=OK`** — succeeds with the message and NO trailers / grpc-status |
| 8 (CANCEL) | PH2 client | CANCELLED "Reset stream frame received." (correct) |
| 2 (INTERNAL) | PH2 client | INTERNAL "Reset stream frame received." (correct) |
| 0 / 2 / 8, with and without a delivered message | legacy client | INTERNAL "Stream removed (RST_STREAM …)" (ec0/ec2) / CANCELLED (ec8) — the call FAILS even when a message was delivered |

### Fix

Mirror the server-side special case in the client
`ProcessIncomingFrame(RstStreamFrame)` — map `kNoError` to
`absl::UnavailableError("RST_STREAM frame received with no error.")`
instead of letting it become `kOk`. The proposed change (not
git-verified — see the status line):

```cpp
// in ProcessIncomingFrame(RstStreamFrame), where the status is built:
absl::Status status =
    error_code == kNoError
        ? absl::UnavailableError("RST_STREAM frame received with no error.")
        : absl::Status(ErrorCodeToAbslStatusCode(error_code),
                       "Reset stream frame received.");
```

The fix is source-verified only here; CI must build and run the
regression tests.

### Tests

- One new test in the PH2 transport tests: a raw peer sending
  RST_STREAM NO_ERROR on an open stream mid-call must fail the call
  (UNAVAILABLE, not OK), both without a delivered message and after
  a delivered message. Controls: error codes 2 and 8 must keep their
  current behaviour (INTERNAL / CANCELLED).

### Relationship to earlier reports (dup screen)

Fresh GitHub API dup screen run by the coordinator 2026-12-05
(search API, `repo:grpc/grpc`):

| Query | Total | Result |
|---|---|---|
| `RST_STREAM NO_ERROR false success` | 0 | — |
| `RST_STREAM StatusCode OK trailers` | 2 | #44013 (open, C++ server ends a streaming RPC with OK instead of INTERNAL when a request message fails to DESERIALIZE — different mechanism, server side, not a dup); #19895 (closed, Python client UNAVAILABLE/deadline — unrelated) |

**Conclusion: CLEAN — no upstream issue or PR covers the client-side
`kNoError` RST mapping.** Own open PRs checked: #44108 (PH2 PRIORITY
on an idle stream — different frame, different site) and #44110/#44111/
#44112 are adjacent, not dups. Related in-repo findings, NOT
duplicates: C-L704-1 (PR #44108 — single PRIORITY frame on an idle
stream kills the whole connection; different frame, server-side fix in
`frame.cc`); C-L718-1 (PH2 CLIENT single PRIORITY frame kills the
whole connection — pack ready, separate PR; the parent decided NOT to
fold C-L718-1 into C-L704-1 without a decision, and the same applies
here — this RST mapping is a third, distinct site).

## Filing notes

- Repo is **grpc/grpc**; suggested branch name:
  `fix/c-l747-1-rst-noerror-client`.
- **Diff BLOCKED — do not file until the diff is built and verified**
  (see the status line). The implementation worker (or parent) must:
  generate the diff from a real file edit in a worktree at HEAD
  `507a9537`; `git apply --check` clean; reverse-apply OK; changed
  files byte-identical between hunt HEAD `507a9537` and fork master
  `47536d69`. Files touched:
  `src/core/ext/transport/chttp2/transport/http2_client_transport.cc`
  (+ fix) and the regression tests.
- This PR conflicts in spirit (not in text) with C-L704-1 (#44108) and
  C-L718-1 only in that all three are PH2 frame-handling fixes — the
  sites are distinct (`http2_client_transport.cc` RST handling vs
  `frame.cc` PRIORITY handling), so no rebase is needed between them.
- Honest limits to keep in the PR (already in the body):
  source-verified only here; CI must build and run the regression
  tests.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not).
- No claim this fixes the server side (it does not — the server
  already handles it) or the PRIORITY-frame findings (#44108 /
  C-L718-1).
- No claim a normal server triggers this (normal servers send
  trailers, never RST NO_ERROR on an open call).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.

## Pack-only notes (not for the PR body)

- **Diff blocker (parent action owed):** a system execution-risk
  notice in this session prohibits git/build/test/import/extract
  operations on repo checkouts. The coordinator did not perform the
  git work and did not ask a worker to do it silently. The parent
  must authorize the git work or reroute it, then verify the diff
  firsthand before filing.
- **Residuals carried (parent-owned):** R-L718-3 (this dup screen —
  now CLOSED by the screen above); R-L718-1/2 (CG legs / C++ build
  blockers, unchanged); the L747 folds onto rows 865 (C-L718-1
  family) and 858 (C-L704-1 family) are recorded in the sheet and are
  NOT part of this PR.
- **Files:** this pack only. No diff file exists yet (blocked, see
  above). Lane evidence: `lanes/L747/` (`L747_client.py`,
  `L747_depth.py`, `L747_model_check.py`, d11/d11_probe logs).
