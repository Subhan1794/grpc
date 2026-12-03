# PR PACK — MV3 host/:authority mismatch (V-L10-1 + V-L25-1, combined)

**Status: LIVE-VERIFIED, PR-READY WITH DISCLOSURE. Parent opens the PR (lane worker has no PR-creation route). Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen below is recorded 2026-12-04 ~20:0x PKT and must not be relied on stale.**

**DISCLOSURE — open adjacent PR #43388 (read first):** "[export] Reject duplicate host and authority headers and canonicalize host to authority" (copybara-service[bot], open, unmerged, created 2026-09-08, untouched since) touches the same code but is **NOT a duplicate of this issue and does NOT fix it**: its diff adds only same-key duplicate rejection plus end-of-parse canonicalisation that **discards** `host` when `:authority` is present — its own tests (`AuthorityThenHostDiscardsHost`, `HostThenAuthorityDiscardsHost`) assert `:authority: foo` + `host: bar` is **accepted** (`EXPECT_TRUE(err.ok())`). It never compares the two values. This pack proposes the stricter, RFC-grounded behaviour (reject unless equal); it **conflicts textually** with #43388 (same hunks in `hpack_parser.cc`) and, if #43388 lands first, removes the app-visible-`host` half of the impact (R4) while leaving the no-validation half in place. **Parent decision required:** file this as a stricter alternative referencing #43388, or hold. Do not file without naming #43388 in the PR body.

- Candidates: V-L10-1 (lane L10, note `lanes/L10-recent-fix-mining-NOTE.md` §V-L10-1) + V-L25-1 (lane L25, note `lanes/L25-recent-fix-mining-2-NOTE.md` §V-L25-1) — **same mechanism, same fix site**, combined into one pack.
- Model: `lanes/MV3/mv3_model.py` (sha256 `dc576a3cf77a99936f4a5c1a5a33c72813bd051c783469cde5179ea27fba2224`), **20/20 PASS**, run twice, logs identical (`mv3_model.run1.log` / `mv3_model.run2.log`, sha256 `eaa2a6e427312ccc245f8746ae5e8f54075da05ca236ee0e0402bd69c2941a83`).
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03). Fetched HEAD sources in `lanes/MV3/` re-verified byte-identical to a fresh `raw.githubusercontent.com` fetch at HEAD on 2026-12-04 (hpack_parser.cc, grpclb.cc, dns_resolver.cc).

## Proposed PR title

`[core] Reject requests where host and :authority differ`

## Proposed PR body (paste-ready, professional)

### Issue

A gRPC server accepts a request carrying one `host` header and one
`:authority` pseudo-header with **different** values, and never compares
them. This is the malformed-request case of RFC 9113 §8.3.1 ("if
`:authority` and `host` are both present they MUST be identical").

`src/core/ext/transport/chttp2/transport/hpack_parser.cc`:

- `EmitHeader` (~733-747) rejects a header only when the **same key**
  (`:authority` or `host`) is already present (duplicate-same-key-only).
  `host=X` + `:authority=Y` with X≠Y raises no error; both values are
  kept in the metadata batch.
- The end-of-headers step (~1182-1200) copies `host` into `:authority`
  **only when `:authority` is absent**. A present `:authority` is never
  checked against `host`.
- `src/core/ext/filters/http/server/http_server_filter.cc`
  (`OnClientInitialMetadata`, ~130-131) rejects only a **missing**
  `:authority` ("Missing :authority header"). There is no host-vs-
  `:authority` comparison anywhere in either file.

The 2023 fix (commit `07abe7dba7a7`, "host/:authority handling in the
HPACK parser") closed only the duplicate-same-key case; the mismatch case
survived it. The experiment `map_host_header_to_authority` is on by
default (`src/core/lib/experiments/rollouts.yaml:73-74`,
`default: true`), so the duplicate rejection is live — the gap is
strictly the mismatch case, not a disabled experiment.

Note on adjacent work: open PR #43388 ("Reject duplicate host and
authority headers and canonicalize host to authority") adds the same-key
duplicate check unconditionally and canonicalises `host` into
`:authority` (or discards `host` when `:authority` is present) per
gRFC A41. It does **not** reject a mismatched pair — its tests assert
`:authority: foo` + `host: bar` is accepted. This PR proposes the
stricter behaviour: reject the mismatched pair instead of silently
discarding one side of it.

### Impact

Medium. gRPC itself routes and authorises on `:authority`, so the
mismatch needs a downstream consumer that trusts `host` while another
layer trusts `:authority` to bite: a server handler or interceptor
reading `host`, or a proxy that re-serialises `host` while the backend
sees `:authority`. Measured live, the split is real and app-visible:
the handler's invocation metadata carries `host` but never
`:authority`, so application code that reads `host` sees
`allowed.com` while the transport's authority is `victim.internal`.

### Reproduction (live, loopback, released grpcio 1.86.0)

A raw-socket HTTP/2 client sends one unary call with controlled
`host` / `:authority` against a loopback server, on both the legacy
and the PH2 (`ph2_server`) transports, in three independent runs
(run1, run2, run3 — identical outcomes):

- `:authority=victim.internal` + `host=allowed.com`, in either header
  order, and with `host` encoded as a literal-with-new-name: **accepted,
  grpc-status 0**, handler invoked, in all 3 runs × 2 transports.
- Controls accepted with grpc-status 0: `host` == `:authority`,
  `:authority` only, `host` only (copied to `:authority`).
- Duplicate same key rejected: two `:authority` values, or two `host`
  values, give legacy grpc-status 13 ("Duplicate ':authority' header
  received" / "Duplicate 'host' header received"). On PH2 the same
  cases produced no response frames within the 5 s drain and never
  invoked the handler (rejection confirmed by the absent handler call,
  not by a status code).
- App-visible split (36 META lines across run1/run2/run3, both
  transports): in every mismatch case (3 forms × 2 transports × 3 runs
  = 18 handler calls) the handler saw exactly
  `[["user-agent", "mv3-raw"], ["host", "allowed.com"]]` — `:authority`
  was never published to the application.

### Fix

In the HPACK parser at end-of-headers (or equivalently in
`http_server_filter.cc`), when both `host` and `:authority` are
present, reject the stream unless they are equal case-insensitively
after stripping an optional `:port` and a single trailing dot
(the same normalisation the L07-C4 fix uses for name comparison).
The check must cover both transports: the mismatch is accepted live
on legacy **and** PH2. The existing same-key duplicate rejection and
the host→authority copy-when-absent are unchanged.

```cpp
    // After the header block is fully parsed, if both host and
    // :authority are present they MUST be identical (RFC 9113 §8.3.1).
    const Slice* host = metadata_buffer_->get_pointer(HostMetadata());
    const Slice* authority =
        metadata_buffer_->get_pointer(HttpAuthorityMetadata());
    if (host != nullptr && authority != nullptr &&
        !HostAndAuthorityEqual(*host, *authority)) {
      // Stream error: mismatched host / :authority.
    }
```

(`HostAndAuthorityEqual` is the normalising comparison — case-insensitive,
optional `:port`, one trailing dot — to be placed with the existing
authority helpers; exact error code per the existing duplicate-header
path, which surfaces grpc-status 13 at the call layer on legacy.)

### Tests

- Unit test in the HPACK parser test: `:authority: foo` + `host: bar`
  (both orders, plus the literal-new-name encoding of `host`) is
  rejected; `:authority: foo` + `host: foo` is accepted;
  case-differing (`Foo` / `foo`), trailing-dot (`foo.` / `foo`) and
  `:port` (`foo:443` / `foo`) pairs are accepted.
- Existing duplicate-same-key tests unchanged; `host`-only still copies
  to `:authority`; `:authority`-only still passes.

## Dup screen (fresh GitHub API search, 2026-12-04, unauthenticated)

The stored `custom.github` credential returns HTTP 401 (Bad credentials)
— dead, as previously recorded — so the screen ran unauthenticated
against `api.github.com/search/issues` (HTTP 200 throughout), results
saved in `lanes/MV3/mv3_dup_*.json`:

- `host authority mismatch` (repo:grpc/grpc): 3 hits, all closed,
  none on-point (#35539 docs example, #24618 AWS signer, #19186
  statuscodes doc).
- `"Duplicate ':authority'"`: 6 hits; the only open one is **#43388**
  (analysed in full above — discard, not reject; "DO NOT SUBMIT. This
  PR is for testing purposes only."; diff saved as
  `lanes/MV3/mv3_pr43388.diff`).
- No open issue or PR rejects a mismatched `host` / `:authority` pair.
  **Parent must re-run this screen immediately before filing.**

## What NOT to include

- No claim this is High/Critical or remotely exploitable on its own
  (it needs a `host`-trusting downstream consumer; Medium).
- No claim PH2 returns grpc-status 13 for duplicates (it does not —
  silent at 5 s drain, rejection confirmed by the absent handler call).
- No claim about TLS (all live work was insecure loopback).
- No claim #43388 is a duplicate of this issue (it is not — it
  discards instead of rejecting); disclose it as adjacent work with a
  textual conflict, per the disclosure above.
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.
