# PR PACK — C-L902-1 (Medium)

**Finding:** AWS external-account credentials — after a transient STS 500 on the
first attempt, every retry sends a self-referentially invalid SigV4 signature,
so the transient failure becomes a permanent credential-fetch failure for that
channel.

**Severity:** Medium (availability). No attacker needed; no privilege gain; no
data exposure.

**Repo / files:**
- `src/core/credentials/call/external/aws_request_signer.cc`
- `src/core/credentials/call/external/aws_external_account_credentials.cc`

**HEAD verified:** `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`
(`git diff v1.86.0 507a9537 -- aws_request_signer.cc
aws_external_account_credentials.cc` is EMPTY — the released grpcio 1.86.0
wheel and HEAD behave identically here.)

## Issue

A gRPC client using AWS external-account credentials (workload identity
federation via STS `AssumeRoleWithWebIdentity`-style token exchange) that hits
a transient STS 5xx on its FIRST credential-fetch attempt never recovers:
every retry is rejected by a signature-verifying STS with
`SignatureDoesNotMatch`, and the channel never obtains a token. The call fails
with UNAVAILABLE and the credential layer keeps retrying with invalid
signatures until the channel gives up.

## Root cause

`AwsRequestSigner` keeps a persistent member map `request_headers_`
(`aws_request_signer.h:67`). `GetSignedRequestHeaders()` appends the computed
Authorization header INTO that map (`aws_request_signer.cc:244`):

```cpp
request_headers_["Authorization"] = authorization_header;
```

Both the canonical-headers loop (`:186`) and the SignedHeaders loop (`:198`)
iterate the whole map, and there is no erase/clear of Authorization anywhere
in the signer (verified firsthand from raw source at HEAD — `Authorization`
appears only at :244).

`AwsExternalAccountCredentials::AwsFetchBody::BuildSubjectToken()` calls
`GetSignedRequestHeaders()` outside / after the signer-null guard
(`aws_external_account_credentials.cc:391` vs `:378`) and puts the NEW
Authorization value into the subject-token JSON (`:400-401`).

Consequence, by construction: on a retry, the signer signs a canonical request
whose `authorization` header value is the PREVIOUS attempt's Authorization — a
value no verifier can recover from the received request (the request carries
only the NEW Authorization). The retry's signature is unverifiable by any
verifier that takes header values from the received request.

The scope and URL are correct on every attempt (L865 P-C1 still stands) — the
signature itself is the broken part.

## Reproduction (live, loopback, released grpcio 1.86.0)

Signature-verifying fake STS on :19340 (`l902_sigv4_sts.py`, script
`{"first": 500, "rest": "verify"}`); AWS doc with
`token_url=http://localhost:19340/token`, region body rotating
us-east-1a/us-west-2b. All legs in `lanes/L902/`, loopback/UDS only,
locally-built fake servers only.

- **Q-A1 `Q-A1-RETRY-SIG-INVALID-AFTER-500` — PASS x3** (run1/run2/run3).
  Every run: `bearer=False sigv4_attempts=6 decisions=['scripted-500',
  'reject', 'reject', 'reject', 'reject', 'reject']
  reasons=['scripted-status', 'signature-mismatch' x5]`. The client retried
  5 times after the scripted 500; every retry was rejected; no token was ever
  issued. Archived token-logs
  `logs/sigv4-tokens-Q-A1-RETRY-SIG-INVALID-AFTER-500-run{1,2,3}.jsonl`
  (SHAs `50a8026d`, `ef7a62ae`, `0bf3e748`).
- **Q-A2 `Q-A2-FIRST-TRY-SIG-VALID` — PASS x3** (control). Every run:
  `bearer=True sigv4_attempts=1 decisions=['accept'] reasons=['match']`.
  The verifier accepts a well-formed first-attempt signature and the client
  takes the token.
- **Q-A3 `Q-A3-OFFLINE-VERIFY-TWICE` — PASS x3.** Offline strict SigV4
  verifier (`l902_sigv4_verify.py`, spec-built, mirrors the signer's
  canonicalization exactly) over the Q-A1 token-log: attempt 1 ACCEPT,
  attempts 2-6 REJECT with `override_with_prev_auth_matches=True` (recomputing
  with the previous attempt's Authorization value reproduces the signature).
- **Botocore cross-check (1.44.19):** my canonical request bytes are identical
  to botocore's `canonical_request()` for the same inputs, and my signature
  computed over botocore's string-to-sign equals the live gRPC signature
  `9ee09de067c3f0ece4c3656624c4ab96975fb86c61e7eadb506dea34503eeba6`.

Q RESULT SHAs (all RESULT lines): run1
`ff2b14f05d01b51d8355e9a154c7784fd2be4368d835a57a5597de35bf1ed3d4`, run2
`8ad5743acc81a02e889661857f7ee76db4634042aaa7919c6149676be2e60fe3`, run3
`dd506630606429d6de9adf213230a1bc39a80d1431f166ea23128afa766e992c`.

Note: the xds client JSON `call` field is `ERR:StatusCode.UNAVAILABLE` even on
success legs — it is NOT a success indicator; BEARER stream auth is the
signal. Q-A assertions do not use `call`.

## Fix (direction — diff owed, implementation worker)

Clear or rebuild `request_headers_` (or exclude the `Authorization` entry from
the canonical-headers / SignedHeaders set) before re-signing on a retry; or
construct a fresh signer per attempt. Any fix must keep the first-attempt
signature byte-identical — Q-A2 is the regression guard.

## Tests (for the fix)

- Q-A1 shape: fake STS scripted first-500-then-verify must now yield a token
  (BEARER) on a retry attempt — the retry's signature must verify.
- Q-A2 shape (regression guard): first-try signature must remain
  byte-identical to today (same token bytes for the same inputs).
- Q-A3 shape: offline strict verifier must ACCEPT every attempt's token, not
  just the first.

## Relationship to earlier reports

- Closes residual **R-L865-1** (the P-C1 SignedHeaders quirk from lane L865) —
  it was NOT cosmetic.
- L865 P-C1 still stands: the scope and URL are correct on every attempt; only
  the signature is broken.
- **L799-C1 (PR #44116, open)** is a different EAC defect (non-string field
  values abort credential creation) — unrelated, do not fold.
- No relationship to the retry-filter wedge family (#44124, C-L680-1/C-L649-1)
  — different layer (credentials vs retry filter), different mechanism.

## Dup screen

- Worker (GitHub MCP `search_issues` + `search_code`, 2026-12-05, repo
  grpc/grpc): "AwsRequestSigner retry signature" → 0 hits;
  "aws external account credentials SignatureDoesNotMatch" → 6 hits, all
  unrelated (closest #43555, closed, "UrlExternalAccountCredentials drops the
  credential_source URL's query string" — a different EAC issue; others #7804,
  #15261, #21407, #24636, #2290); "AwsRequestSigner" → 0 hits; `search_code`
  "AwsRequestSigner GetSignedRequestHeaders" → 4 hits (the source files
  themselves). Web search: no gRPC-specific report.
- **Coordinator PR search (direct GitHub API, 2026-12-05 ~20:2x PKT, repo
  grpc/grpc, `is:pr`): CLEAN.**
  - `AwsRequestSigner` → total 3: #43804 (closed, "[auth] Strip -fips suffix
    from AWS service name in SigV4 request signer" — a different signer fix),
    #24733 (closed, "[3PI Support] Add aws-sourced external account
    credentials" — the original feature PR), #24618 (closed, "[3PI Support]
    Add aws signature v4 signer" — the original feature PR).
  - `external account SigV4 signature` → total 1: #24618 (same feature PR).
  - `SignatureDoesNotMatch` → total 1: #43804 (same -fips fix).
  - `aws request signer retry` → total 0.
  - Own open PRs checked by hand from the sheet + diffs on disk: none is an
    EAC SigV4 retry fix (closest #44116 is L799-C1, non-string field values
    abort — a different defect).

## Evidence

- Lane note: `lanes/L902/L902-external-account-credentials-19-NOTE.md`, 674
  lines, SHA-256 `7f4f842f4a6b461f0254ec2a64317bf6096ed62abdf30da8db0f314edb7b029e`
  (head -n -1).
- Models (run logs byte-identical run1/run2; log SHAs): main 480/480 PASS
  (`0d2d103d`), S18 114/114 (`06722c9c`), S19 47/47 (`29f51220`), S20 27/27
  (`e3164cc3`), S21 40/40 (`26600537`), S22 35/35 (`a2a21e03`). Total 743
  static checks x2.
- Coordinator firsthand: note SHA matches; source pins re-verified from raw
  source at HEAD 507a9537 (Authorization append :244 only, no erase/clear;
  canonical + SignedHeaders loops iterate the whole map; scope without AKID
  at :221-222; BuildSubjectToken :391/:378/:400-401); Q-A1 decisions read from
  the raw run logs (all 3 runs: 1 scripted-500 + 5 signature-mismatch, 0
  BEARER); Q RESULT SHAs match; token-log SHAs match; coord1 model re-runs
  from `lanes/L902-coordrun/` — main 480/480 PASS (log md5 `27857233`,
  byte-identical to worker run1), S22 35/35 PASS (log sha256 `a2a21e03`,
  byte-identical to worker run1). HEAD ls-remote 507a9537 (coordinator
  re-check). No stray L902 processes. No execution-risk notice.
- Honest limits: live proof is against the released grpcio 1.86.0 wheel
  (source-verified identical to HEAD for these two files); no C++ build; fix
  diff owed (implementation worker); master-build live re-test owed after the
  fix. The botocore cross-check lives at ephemeral `/tmp/botocheck` (may vanish
  on restart; the signature-equality result is recorded in the note and does
  not depend on re-running it).

## Sheet

- GRPC.xlsx Findings row 1066: C-L902-1, Medium, "Verified — live (PR pack
  ready — parent filing)".
- Residuals: R-L865-1 CLOSED as C-L902-1; new R-L902-1 (fake ADS drops
  CONTINUATION frames — verbatim receipt above one 16,384 B frame
  unobservable; fix the fake ADS to reassemble header-block fragments before
  decoding if a future lane needs wire-level proof above 16 KiB); R-L902-2
  CLOSED by this pack's PR search. Carried: R-L844-1, R-L799-1, R-L822-1/2,
  R-L799-2/3, R-L740-1/2/3, R-L776-1..5, R-L689-1.
- Successor: L920 (external-account-credentials-20) — take R-L902-1
  (CONTINUATION reassembly, then re-prove D7-D9 verbatim receipt at 64 KiB /
  1 MiB / 8 MiB) and re-check HEAD for drift.
