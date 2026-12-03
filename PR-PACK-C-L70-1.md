# PR PACK — C-L70-1: JWT verifier trusts the token-declared issuer (no expected-issuer check)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR (coordinator has no PR-creation tool). Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — MV7's screen is recorded in the MV7 note and must not be relied on stale.**

- Candidate: C-L70-1 (lanes L70 → L85 → MV7; MV7 note `lanes/MV7-jwt-issuer-NOTE.md`, model `lanes/MV7/mv7_model.py`).
- Live PoC: MV7 model, 67/67 checks pass (two independent invocations; each runs the loopback live PoC twice with fresh RSA-2048 keys — 4 live executions total, all agreeing). L85's original 12/12 live confirmation reproduced firsthand, plus new cases 13–15.
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03).
- Dup screen (MV7, 2026-12-03, `api.github.com/search/issues`, repo `grpc/grpc`): clean. `jwt_verifier expected issuer` → 0; `JWT issuer allowlist` → 0; `enforce https token_url` → 0; `STS http token exchange insecure` → 0. `jwt verifier issuer` → 6, all closed; the only adjacent item is #2832 (2015 enhancement request for an issuer→key-URL mapping, closed stale 2019 with no fix and no PR — prior art, not a duplicate). `grpc_jwt_claims_check` → 3, all closed mass-refactor PRs.

## Proposed PR title

`[credentials] Add expected-issuer check to the JWT verifier and require https for token-exchange URLs`

## Proposed PR body (paste-ready, professional)

### Issue

The JWT verifier (`src/core/credentials/call/jwt/jwt_verifier.cc`)
validates a token's signature, expiry and audience, but never checks its
issuer against anything the caller expects.

`grpc_jwt_claims_check` (`jwt_verifier.cc:315-355`) validates only `nbf` /
`exp` (60 s skew), the email-issuer `iss == sub` rule, and exact audience
match. There is no check of `iss` against any allowlist, and the API
exposes no expected-issuer parameter — the header documents the contract
as audience-only: "Verifies for the JWT for the given expected audience"
(`jwt_verifier.h:109-112`).

`retrieve_key_and_verify` (`jwt_verifier.cc:850-910`) derives the key
location from the token's own `iss`: for a non-email issuer the token's
`iss` is used verbatim as the HTTPS host and
`https://<iss>/.well-known/openid-configuration` is fetched, then the
JWKS is fetched from the `jwks_uri` in that document. The issuer is
therefore the trust root: anyone who can serve HTTPS at a domain of
their choice can mint a token with `iss=https://<their-domain>`,
`aud=<the victim's expected audience>`, a valid `exp`, signed by their
own key, and it verifies **OK**.

Separately, the credential-bearing token exchanges silently accept
plaintext `http` endpoint URLs: STS (`oauth2_credentials.cc:504`, and
the validator at `:564-575` accepts both schemes while its own error
string says "must be https to http"), external-account token exchange
and impersonation (`external_account_credentials.cc:281,362` — the
latter sends the client secret as HTTP Basic auth), GDCH
(`gdch_service_account_credentials.cc:482`), and the URL credential
source (`url_external_account_credentials.cc:159`). The URL always comes
from application-supplied configuration and Google's own endpoints are
`https`-only, so this is a misconfiguration footgun rather than a
bypass — but the STS validator's stated intent is already https-only.

### Impact

Any downstream C/C++ application that vendors this verifier and uses it
as its auth gate while assuming the issuer is constrained will accept
tokens minted by an arbitrary HTTPS domain owner for its expected
audience. The verifier is internal (`src/core`, not a public header)
and its only in-tree consumers are the test binary and its test suite,
so there is no in-tree victim; the severity of the issuer issue is
accordingly moderate, not critical. But the verifier is shipped in the
library, the in-tree `verify_jwt` CLI tool demonstrates exactly this
use as an auth gate, and — critically — the API gives an embedder no
way to express an expected issuer at all. The flaw is in the API
design, not in a caller mistake: the fix is to add that parameter.

The `http` token-URL issue is lower severity (application-supplied
configuration), and is fixed in the same change because it is the same
credentials area and the same review audience; the two commits are
separable if the maintainer prefers them split.

### Reproduction (live, loopback, faithful transcription + TLS JWKS server)

A loopback TLS JWKS server (fresh RSA-2048 key, fresh self-signed cert
for 127.0.0.1) stands in for an attacker-controlled issuer; the model
verifier is a line-by-line transcription of `jwt_verifier.cc`
(`retrieve_key_and_verify`, `on_openid_config_retrieved`,
`on_keys_retrieved`, `find_verification_key`, `grpc_jwt_claims_check`,
`jose_header_from_json`). The only modelled element is the trust root:
the model verifier trusts the attacker's CA file, standing in for the
public Web PKI (a real attacker owns the domain and holds a valid DV
certificate; no public CA issues for 127.0.0.1). The trust logic under
test — issuer derives the key URL; audience-only claims check — is
identical either way. Reproduced 4 times with fresh keys; all runs agree.

- Attacker issuer `https://127.0.0.1:<port>`, attacker JWKS,
  `aud=victim-svc`, `exp=+3600` → **verifies OK**.
- Same token, expected audience `other-svc` → `BAD_AUDIENCE`.
- Same `kid`, signed by a different key → `BAD_SIGNATURE`.
- Unknown `kid` → `KEY_RETRIEVAL_ERROR`. `alg=none` → rejected at the
  header. Expired → `TIME_CONSTRAINT_FAILURE`.
- `jwks_uri` over plaintext `http` → `KEY_RETRIEVAL_ERROR` (https is
  already enforced on the JWKS hop).
- Email issuer without a mapping → `KEY_RETRIEVAL_ERROR`.
- Also confirmed live: a token with no `exp` verifies OK (missing `exp`
  defaults to +inf), `iat` 10 years in the future verifies OK
  (`iat` unchecked), and a bare-host `iss` (no scheme) verifies OK.
- A token with `iss=http://...` fails today with
  `KEY_RETRIEVAL_ERROR` — but only because the `http://` prefix is not
  stripped and the host string is mangled, not because of any explicit
  scheme check. That accidental fail-closed behaviour is not a policy.

### Fix

Two commits (separable).

**Commit 1 — expected-issuer parameter.** Add an optional
`expected_issuer` parameter to `grpc_jwt_verifier_verify` (and to the
testing-only `grpc_jwt_claims_check`), enforced in
`grpc_jwt_claims_check` with exact-string comparison against
`claims->iss`, returning a new `GRPC_JWT_VERIFIER_BAD_ISSUER` status.
`nullptr` means "no constraint" (legacy behaviour preserved — opt-in
hardening). The check is also short-circuited in
`retrieve_key_and_verify` before the discovery fetch, so a mismatched
issuer never touches the attacker's JWKS endpoint at all.

The parameter threads exactly like `audience` already does:
`verifier_cb_ctx` carries `char* audience`, `strdup`'d in
`verifier_cb_ctx_create`, freed in destroy, and passed to
`grpc_jwt_claims_check` — the expected-issuer field follows the same
three steps. The new status needs an explicit case in
`grpc_jwt_verifier_status_to_string` (which currently falls through to
`"UNKNOWN"` for unlisted values).

```cpp
  // In grpc_jwt_claims_check, after the time/subject checks:
  if (expected_issuer != nullptr && claims->iss != nullptr &&
      strcmp(expected_issuer, claims->iss) != 0) {
    LOG(ERROR) << "Issuer mismatch: expected " << expected_issuer
               << " and found " << claims->iss;
    return GRPC_JWT_VERIFIER_BAD_ISSUER;
  }
```

(Exact identifiers to be pinned against HEAD when writing the PR —
the draft above is the design, validated against the fresh source; the
`nullptr`-issuer behaviour and the `BAD_ISSUER` enum value are the
parts to pin. Note: `grpc_jwt_verifier_verify` currently
`GRPC_CHECK`s `audience != nullptr`; the new parameter is nullable by
design, so no new check is needed there.)

Two semantics the tests force on the design, verified firsthand:
- Comparison must be **exact-string on the `iss` as presented**, with
  no scheme normalisation: the existing tests treat bare-host issuers
  as legitimate (`ClaimsSuccess` uses `iss="blah.foo.com"`;
  `JwtVerifierUrlIssuerSuccess` uses `iss=accounts.google.com`), so a
  caller using bare-host issuers passes the bare form as the expected
  issuer. (Modelled: bare-host iss vs `https://...` expected issuer
  correctly mismatches.)
- The signature change is mechanical and test-local: the only callers
  in-tree are the 16 `grpc_jwt_verifier_verify` calls in
  `jwt_verifier_test.cc`, the 4 direct `grpc_jwt_claims_check` calls
  there, and the 1 call in the `verify_jwt.cc` CLI tool. No production
  caller exists. The test file's `verifier_test_config` struct already
  declares an (unused) `expected_issuer` field — the fix can wire that
  field up rather than inventing a new one.

**Commit 2 — require https for token-exchange URLs, with a carve-out.**
Enforce `https` by default for the STS token URL, the external-account
`token_url` / `service_account_impersonation_url`, and the GDCH
`token_uri` (fix the STS validator's error string to "must be https",
delete the `http` branches). Keep an `http` branch only at the URL
credential source, behind a host check allowing `http` solely for
loopback / link-local / metadata hosts: `localhost`, `127.0.0.0/8`,
`::1`, `169.254.169.254`, `metadata.google.internal`, `[fd20:ce::254]`,
`fd00:ec2::254` (the AWS IPv6 IMDS endpoint — a ULA in the same trust
class as the link-local metadata address; included so the host
predicate is complete if the policy is ever extended to AWS
credential-source URLs, whose IMDS fetches are out of scope here).
A hard https-only break would silently break the GCE metadata use and
loopback test servers; the host carve-out closes the footgun for
arbitrary hosts while preserving both.

### Tests

- JWT verifier: attacker-issuer token rejected with `BAD_ISSUER` when
  an expected issuer is set; legitimate issuer accepted; `nullptr`
  expected issuer preserves legacy acceptance; bare-host issuer vs
  bare-host expected issuer accepted; `verify_jwt` gains an optional
  `--iss` flag, exercised end-to-end. The existing 16 + 4 + 1 call
  sites are updated to pass the new parameter (test-local change).
- Token URLs: `http://sts.example.com` as an STS token URL → creation
  error; `http://metadata.google.internal/...` and
  `http://169.254.169.254/...` as URL-source URLs → still accepted;
  `http://[fd00:ec2::254]/...` → still accepted under the amended
  carve-out. **Zero existing tests break**: the only `http://` fixtures
  in `call_credentials_test.cc` are the two AWS IMDS fixtures
  (`:264`, `:274`), both outside the enforcement sites (verified
  firsthand at HEAD).
- Prior art: #2832 (2015, "JWT Verifier: Implement hard-coded URL
  mapping between issuer URL and key URL") asked for an issuer→key-URL
  mapping and was closed stale in 2019 with no implementation. It is
  adjacent, not a duplicate: this PR adds expected-issuer *enforcement*,
  which that issue never proposed.

## What NOT to include

- No claim that this is High or Critical (it is not — internal API, no
  in-tree victim; the pack argues the moderate case honestly).
- No claim of a C++ binary PoC (the harness leg is blocked on build
  cost — sparse checkout, no Bazel/absl/BoringSSL; the live proof is
  the faithful transcription + loopback TLS server, run 4× with fresh
  keys). Do not present the model as executing the C++ binary.
- No claim that `http://` issuers are rejected by policy today (they
  fail only accidentally, by host-string mangling — no explicit scheme
  check on `iss` exists).
- No claim that https-enforcement on `iss` would fix anything (an
  attacker holds a valid DV cert on their own domain; only the
  expected-issuer check closes the hole).
- No claim that the fix normalises issuers (it must not — bare-host
  issuers are legitimate in-tree behaviour; comparison is exact-string
  on the `iss` as presented).
- No mention of the sandbox, the wheel, or the hunt. Professional wording only.
