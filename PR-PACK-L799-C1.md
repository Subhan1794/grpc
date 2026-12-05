# PR PACK — L799-C1: non-string values in unguarded external-account credential fields abort the client process (SIGABRT) instead of failing credential creation

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L799-C1 (lane L799, note `lanes/L799/L799-external-account-credentials-14-NOTE.md` §4/§11, Findings row 1019, Medium).
- Live verification: L799 `l799_live_z.py` Z1A-1..Z1A-20, run1 20/20 + run2 20/20, every leg rc=-6, 0 streams, 0 STS hits, call NO-OUT; manual repro RC=134 with shell "Aborted"; coordinator live re-proved firsthand (probe P1/P3): `client_id: true` → rc=-6, `credential_source: "x"` → rc=-6, control `client_id: 42` → rc=0 with Basic `NDI6Y3NlYzE=` (base64 of `42:csec1`). Model checkers `l799_model.py` 480/480 PASS ×2 and `l799_model_s17.py` 87/87 PASS ×2 (coordinator re-ran firsthand, outputs SHA-identical).
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are `git show 507a9537:<path>`; the EAC files are byte-identical between that HEAD and the live-tested grpcio 1.86.0 wheel (`git diff upstream-v1.86.0 507a9537` is EMPTY for the six EAC files + `json.h`, re-verified this lane against the real upstream tag).
- Diff: `PR-L799-C1.patch` — 3 files, +204/−0. Verified to apply cleanly against a pristine checkout of 507a9537 (`git apply --check` passed; applied files byte-identical to the saved worktree files) AND against a pristine checkout of fork master 47536d69 (all three changed files byte-identical between 507a9537 and 47536d69; `git apply --check` passed; applied files byte-identical); reverse-apply checked and executed cleanly on both, restoring a clean tree. Worktree: `pr-work/l799-c1` (detached HEAD 507a9537, fix applied, only the three fix files modified). Copy at `diffs/l799-c1.diff` (same SHA256 `2c70ea0216b7eb319a9c92d186c8c7f579eb174e4ec8156900f1a5d391c68f17`).

## File list (+/− counts, post-fix SHAs)

| file | +/− | post-fix SHA256 |
|---|---|---|
| `src/core/credentials/call/external/external_account_credentials.cc` | +37/−0 | `a83ca56d2246252c16e21659cc1f2cf1af14ddb6d350be15ece6c79e3f50ceef` |
| `src/core/credentials/call/external/url_external_account_credentials.cc` | +9/−0 | `73aaedf3c7c7aa9e420d004ecbe945235b5bb00e943102bc668f9f5ee87a8412` |
| `test/core/credentials/call/call_credentials_test.cc` | +158/−0 | `8e39fb44e19969f45285c05e6a15a3d20bce20133de271e9efd3d467d024d172` |

## Proposed PR title

`[credentials] Fail external-account credential creation on non-string field values instead of aborting`

## Proposed PR body (paste-ready, professional)

### Issue

A non-string value (boolean, array, object, or null) in any unguarded
field of an external-account credentials document aborts the whole
client process with `SIGABRT` at channel creation, instead of failing
credential creation with an error.

Trigger (a malformed Application Default Credentials document — the
file `GOOGLE_APPLICATION_CREDENTIALS` points at — no attacker or
remote input needed): e.g. `"client_id": true`, `"client_secret": [1]`,
`"quota_project_id": {}`, `"token_info_url": null`,
`"service_account_impersonation_url": true`,
`"workforce_pool_user_project": true`, `"credential_source": "x"`,
`"token_lifetime_seconds": true`, or a URL `headers` member value of
`true` / `[1]`. The process dies before any ADS connect and before any
HTTP request, with no diagnostic — no error, no terminate message in a
release build; the client log ends at `creating channel`. The process
cannot start at all with such a document.

The same shapes in the guarded fields of the same file
(`audience`, `subject_token_type`, `token_url`, `type`) fail cleanly
with a creation error (and the caller falls back to metadata
credentials), so this is an inconsistency plus a crash, not a design
choice.

### Root cause

`ExternalAccountCredentials::Create()`
(`src/core/credentials/call/external/external_account_credentials.cc`)
reads `client_id`, `client_secret`, `quota_project_id`,
`token_info_url`, `service_account_impersonation_url`,
`workforce_pool_user_project`, and `token_lifetime_seconds` via
`Json::string()` with no type check, assigns `credential_source`
unchecked and then calls `.object()` on it for dispatch, and the URL
credential constructor
(`url_external_account_credentials.cc`) reads URL `headers` member
values the same way. `Json::string()`
(`include/grpc/support/json.h`) returns the raw text for numbers but
is `std::get<std::string>(value_)` otherwise, which throws
`std::bad_variant_access` for booleans, arrays, objects, and null.
There is no `try`/`catch` anywhere on the calling path:
`google_default_credentials.cc` calls `Create(*json, {})` with no
handler, and neither does the C API wrapper
`grpc_external_account_credentials_create`. gRPC core code does not
use C++ exceptions — a throw escaping `Create()` is a defect, not a
convention.

### Impact

Deterministic crash of the client process at startup on a malformed
local credentials document, with no diagnostic to point at the bad
field. Counter-weight, stated honestly: the trigger is a local
configuration file, not a remote input — no remote denial of service
was found — and the fix is the same one-line type check per field
that the guarded fields already have.

### Reproduction (live, loopback, released grpcio 1.86.0)

ADC document with `client_id: true` (and, separately, each of the
other shapes above), then create a channel with default credentials:
the client process exits with `SIGABRT` (return code -6 in-process,
134 from the shell, `Aborted`), 0 ADS streams, 0 STS requests.
Verified twice, 20/20 legs in each run, plus a manual repro.

Controls: the same shapes as numbers coerce and work
(`client_id: 42` produces the `Basic NDI6Y3NlYzE=` header, base64 of
`42:csec1`); the same shapes in the guarded fields fail cleanly with
a creation error and metadata fallback.

### Fix

Add the same type check the guarded fields already have to every
unguarded read in `Create()`, plus the URL headers loop — rejecting
booleans, arrays, objects, and null with an ordinary creation error
(`metadata fallback`, matching every other type error in the same
file), while still accepting strings **and numbers**: `Json::string()`
coerces numbers to their raw text, and existing behaviour
(`client_id: 42` → `"42"`) depends on that coercion, so the fix
deliberately preserves it instead of tightening to strings only.

In `external_account_credentials.cc`, a file-local helper in the
anonymous namespace next to `Create()`:

```cpp
// Json::string() returns the raw text for numbers but throws
// std::bad_variant_access for booleans, arrays, objects, and null, so a
// field read via .string() must first be checked to be a string or a
// number. Numbers are deliberately still accepted: Json::string() coerces
// them to their raw text, and existing behaviour (e.g. client_id: 42
// producing the Basic header for "42:...") depends on that coercion.
bool IsStringOrNumber(const Json& json) {
  return json.type() == Json::Type::kString ||
         json.type() == Json::Type::kNumber;
}
```

Applied at the eight unguarded sites in `Create()` (post-patch line
numbers): `service_account_impersonation_url` (:584),
`token_info_url` (:600), `quota_project_id` (:615), `client_id`
(:622), `client_secret` (:629), `workforce_pool_user_project` (:639,
inside the workforce-audience branch), `token_lifetime_seconds`
(:666, reusing the existing `"token_lifetime_seconds must be a
number"` message), and a `kObject` check on `credential_source`
(:610, `"credential_source field must be an object."`, which also
protects the `.object()` dispatch below it). Each rejection returns
`GRPC_ERROR_CREATE("<field> field must be a string.")`, matching the
error vocabulary of the guarded fields. In
`url_external_account_credentials.cc`, the same string-or-number
check guards each URL `headers` member value (:90–99).

No other file needed a change: the AWS and file credential
constructors were audited and every `.string()` they call is already
behind a `kString` check (required fields error, optional fields are
silently ignored when not strings — verified live: a number-typed
AWS `url` / `imdsv2_session_token_url` is ignored, a number-typed
`AccessKeyId` fails with `"Missing or invalid AccessKeyId"`).

### Tests

Two tests added to `ExternalAccountCredentialsTest` in
`test/core/credentials/call/call_credentials_test.cc`, following the
existing `CreateSuccess` / `CreateFailure*` shape (via
`grpc_external_account_credentials_create`, which returns `nullptr`
on a creation error):

- `CreateFailureNonStringFieldValues` (:4493): 12 malformed documents
  — `client_id: true`, `client_secret: [1]`, `quota_project_id: {}`,
  `token_info_url: null`, `service_account_impersonation_url: true`,
  `credential_source: "x"`, `credential_source: 42`,
  `headers` value `true` / `[1]`, `token_lifetime_seconds: true` /
  `[600]`, `workforce_pool_user_project: true` (workforce audience) —
  each must return `nullptr` instead of aborting. Before this fix the
  test process aborts on the first case (the C API wrapper has no
  `try`/`catch`); after it, all 12 return `nullptr`.
- `CreateSuccessNumericFieldValues` (:4579): the same 8 fields as
  numbers — `client_id: 42`, `client_secret: 42`,
  `quota_project_id: 42`, `token_info_url: 42`,
  `service_account_impersonation_url: 42`, `headers` value `42`,
  `token_lifetime_seconds: 600`, `workforce_pool_user_project: 42`
  (workforce audience) — each must still create credentials
  (non-`nullptr`), locking in the preserved number coercion.

The fix is source-verified only here; CI must build and run the
regression test.

### Relationship to earlier reports (dup screen)

No upstream issue or PR reports this abort. Dup screen CLEAN
(2026-12-05, fresh GitHub API, 4 queries, totals 4/2/14/5); closest
hits, all body-checked, all different defects:

- **#43555** (URL query string dropped, closed): different defect.
- **#38908** (perAttemptRecvTimeout crash, closed): different site.
- **#28764** (GoogleDefaultCredentials segfault on macOS/FreeBSD from
  commit d1297bcc, closed 2022): no ADC document involved, different
  defect.
- **#17082** (SIGSEGV from NULL bios_data in ALTS GCP env detection,
  closed 2018): different site.

Related family, not a duplicate: the number-coercion behaviour this
fix preserves (`client_id: 42` → `"42"`) is the same family as the
earlier lifetime coercion (number-typed `token_lifetime_seconds`
already works and is bounds-checked); this PR deliberately does not
change it.

## Filing notes

- File as ONE PR with the title and body above. Suggested branch name: `fix/l799-c1-external-account-nonstring-fields`.
- Fresh GitHub API dup screen owed immediately before filing (search the abort shapes: `bad_variant_access` + external account, `client_id` + SIGABRT, `ExternalAccountCredentials::Create` + abort, and the #28764 / #17082 family for any new fix PR).
- Honest limits to keep in the PR (already in the body): the fix is source-verified only here; CI must build and run the regression test. The 20-leg live table is in the lane note (`lanes/L799/L799-external-account-credentials-14-NOTE.md` §4) and should be attached or linked if the maintainer asks for the reproducer.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not; no C++ build in this environment).
- No claim of a remote trigger (none was found — the trigger is a local config file).
- No claim about the AWS signer URL validation: the lane observed that the released wheel signs every tested verification-URL shape verbatim while the local source says `URI::Parse` must reject some of them, but the mechanism is unproven (wheel-vs-source divergence) and it is NOT part of this PR — do not mention it in the PR.
- No mention of the sandbox, the wheel, or the hunt. Professional wording only.

## Pack-only notes (not for the PR body)

- **Fix-scope decision, recorded explicitly (task requirement): NUMBERS ARE KEPT.** The minimal fix rejects bool/array/object/null while keeping number coercion: every guard is `type() != kString && type() != kNumber` (via the `IsStringOrNumber` helper, or inline in the URL headers loop). Rationale: `client_id: 42` → `"42"` is the L456-C1 family behaviour (Findings row 633), live-verified this lane (Z1-2..Z1-5: `client_id`/`client_secret`/`workforce_pool_user_project` numbers coerce to raw text and are used verbatim; Z4-16: URL header values coerce too; R-L740-2: number-typed `token_lifetime_seconds` works, bounds honoured). Tightening to strings-only would silently change that established behaviour, so the pack does not do it. The `CreateSuccessNumericFieldValues` test locks the coercion in.
- **Scope boundary, stated plainly:** the fix removes the throw at its source (the unguarded reads). No `try`/`catch` was added in `google_default_credentials.cc` or the C API wrapper: the file's convention is error returns, not exceptions (and core's own guide says core code does not use exceptions), and a catch there would mask future throws from other sites. If a maintainer prefers defence-in-depth at the call site, that is a separate, additive change.
- **Audit completeness:** every `.string()` / `.object()` in the two changed files was checked post-fix — the remaining ones are all behind pre-existing `kString` checks (required guarded fields; the STS response parse; the fetched subject-token field; the URL `url` / `format.type` / `subject_token_field_name` reads). The AWS and file ctors were audited the same way and need no change (see Fix).
- **Test verification done here:** the 20 generated test documents were rebuilt in Python from the same construction logic and all parse as JSON; every `StrReplaceAll` fragment occurs exactly once in its base, so each replacement hits the intended site and no other. The C++ itself is not compiled here (no build in this environment) — CI must validate.
- **Not audited:** whether any other `Json::string()` caller elsewhere in core reads attacker- or config-controlled values without a type check. This pack covers only the external-account credential creation path the lane verified.
- **Also from lane L799 (not rows, for context):** R-L799-2 (AWS signer validation vacuous in the wheel — observation only, folds into R-L776-3), R-L799-3 (per-call scopes untestable in-sandbox — closed as a limit), R-L799-4 (RAB sibling chars `%`/`+`/`=`/`&`/`;` do not mangle — non-events). None is part of this PR.
