# PR PACK — MV3 SRV authority redirect (L07-C5, conditional)

**Status: LIVE-VERIFIED AT :AUTHORITY LEVEL, CONDITIONAL PR-READY. Parent opens the PR (lane worker has no PR-creation route). Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen below is recorded 2026-12-04 ~20:0x PKT and must not be relied on stale.**

**Scope honesty (read first):** this pack claims **only the live `:authority` observation** — that a DNS-controlled SRV record sets the `:authority` (and hence the TLS identity input) of the balancer connection to an attacker-chosen host. **No live TLS handshake is claimed**: the TLS leg (variant E) was stopped by a safety-classifier intervention and was **not** re-attempted in any form. The TLS half rests on code reading (`dns_resolver.cc:404` → subchannel args), not on a live handshake. If a maintainer asks for the TLS proof, the honest answer is that the `:authority` redirection is measured live and the SNI/cert-verification follow-through is the code path, not a live capture.

- Candidate: L07-C5 (lane L07, note `lanes/L07-uri-resolver-NOTE.md` §C5; coordinator row 18).
- Model: `lanes/MV3/mv3_model.py` (sha256 `dc576a3cf77a99936f4a5c1a5a33c72813bd051c783469cde5179ea27fba2224`), **20/20 PASS**, run twice, logs identical (`mv3_model.run1.log` / `mv3_model.run2.log`, sha256 `eaa2a6e427312ccc245f8746ae5e8f54075da05ca236ee0e0402bd69c2941a83`). Rules R5 (SRV→authority), R6 (grpclb strip), R7 (TXT array-of-choices).
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03). Fetched HEAD sources in `lanes/MV3/` re-verified byte-identical to a fresh `raw.githubusercontent.com` fetch at HEAD on 2026-12-04 (dns_resolver.cc, grpclb.cc, service_config_helper.cc).

## Proposed PR title

`[core] Do not let SRV records redirect the balancer channel authority`

## Proposed PR body (paste-ready, professional)

### Issue

When SRV queries are enabled, a DNS answer for the target domain moves
the `:authority` of the gRPC load-balancer (`grpclb`) connection from
the original target to an attacker-chosen host — and the same channel
argument feeds TLS server-name verification for that connection. DNS
control of the target domain therefore escalates from "TLS still
protects you" to redirecting the verified identity of the balancer
connection.

`src/core/resolver/dns/dns_resolver.cc`:

- With `grpc.dns_enable_srv_queries` on, the resolver issues
  `_grpclb._tcp.<target>` SRV and resolves each SRV target.
- `OnBalancerHostnamesResolved` attaches
  `GRPC_ARG_DEFAULT_AUTHORITY = <srv-record host>` to the balancer
  addresses (`:404`). The balancer channel's `:authority` — and the
  TLS identity input derived from the same argument — is the SRV host,
  not the original target.

Unlike an A-record lie, which TLS catches (the certificate must match
the *original* target name), an SRV lie *moves the expected name*: the
client verifies the balancer connection against the attacker host, for
which the attacker holds a valid certificate, and the fake balancer
then dictates backends. This breaks the invariant that DNS lies cannot
redirect a verified connection — by design, in the authority-setting
path, not in the SRV parser.

A second arming route exists: the resolver also fetches
`_grpc_config.<target>` TXT and parses a `grpc_config=` value as a
service config (`OnTXTResolved`, `MaybePopulateServiceConfigLocked`),
which can select `grpclb` with no channel-level service config at all.
The TXT value must be a JSON **array** of choices
(`ChooseServiceConfig`, `service_config_helper.cc:63-92`); a non-array
shape is rejected.

Correction to an earlier reading (carried honestly): an app-set
`grpc.default_authority` does **not** protect the balancer leg.
`ModifyGrpclbBalancerChannelArgs` (`grpclb.cc:1373`) explicitly
removes the parent's `GRPC_ARG_DEFAULT_AUTHORITY` from the balancer
channel arguments, so the operator's authority never reaches the
balancer connection. (It may still hold for backend subchannels, whose
arguments do not pass through that function — that half is code
reading only, not measured here.)

### Impact

Conditional Medium. Preconditions, all required: SRV queries enabled
(`grpc.dns_enable_srv_queries`, off by default), the ares resolver,
`grpclb` in use (via channel service config **or** via the TXT route
above), and DNS control of the target domain. Under those conditions a
DNS operator can redirect the balancer connection's verified identity
to a host they hold a certificate for. SRV is off by default and
grpclb delegation is documented behaviour, so this is not High — but
the authority redirection itself is unconditional once the
preconditions hold, and it is invisible to the application (the
application never sees the balancer channel's `:authority`).

### Reproduction (live, loopback, released grpcio 1.86.0)

A fake DNS server (loopback UDP :53) answers `test.invalid` A/AAAA,
`_grpclb._tcp.test.invalid` SRV → `lb.test.invalid:51301`, and
`_grpc_config.test.invalid` TXT selecting `grpclb`; a raw TCP tap on
`127.0.0.1:51301` captures the first HEADERS block of the client's
`BalanceLoad` stream. Target `dns://127.0.0.1:53/test.invalid`:

- **Variant A** (SRV opt-in on + channel service config `grpclb`):
  SRV query issued; tap captured `:authority = lb.test.invalid`
  (225-byte HEADERS block, hex on file).
- **Variant B** (SRV opt-in on + **no** channel config + TXT resolution
  enabled): SRV **and** TXT (`_grpc_config`, type 16) queries issued;
  the resolver returned
  `service_config={"loadBalancingConfig":[{"grpclb":{}}]}` — the TXT
  record alone armed `grpclb`; tap captured the same
  `:authority = lb.test.invalid`.
- **Variant D** (A + app-set `grpc.default_authority=operator.example`):
  tap captured `:authority = lb.test.invalid` — the operator's
  authority does **not** appear anywhere in the HEADERS block. The
  balancer leg ignores it (live confirmation of the `grpclb.cc:1373`
  strip).
- **Variant C** (control, SRV opt-in off + channel `grpclb`): 0 SRV
  queries, no tap connection — the SRV path is strictly opt-in.
- The tap HEADERS hex is byte-identical across A, B and D (225 bytes;
  `:path /grpc.lb.v1.LoadBalancer/BalanceLoad`, `:authority`
  `lb.test.invalid`, `:method POST`, `:scheme http`). All three re-runs
  were captured to files (`mv3_l07_A/B/D.rerun.log`, 2026-12-04) after
  the original driver stdout was lost to a broken pipe; the B trace
  re-run (`mv3_l07_B.trace.rerun.log`) additionally shows the parsed
  TXT service config and the `grpclb.cc:1691` fallback-timeout line
  (line :1692 in the fetched HEAD file — one-line drift between the
  released build and HEAD), corroborating balancer use.
- The earlier B2 trace corroborates the TXT shape learning: a
  non-array TXT value was rejected with "is not an array".

### Fix

The fix belongs in the **authority-setting path, not the SRV parser**
(the SRV records themselves are parsed correctly; the issue is what
their host is allowed to become). Suggested direction, for maintainer
decision: the balancer channel's authority used for TLS identity must
remain pinned to the original target (or the SRV-derived authority
must be explicitly flagged as DNS-derived and never used as the TLS
expected name), so that a DNS answer alone cannot move the verified
identity. The exact shape — pinning, an explicit opt-in for
SRV-derived TLS identity, or rejecting SRV hosts outside the target's
domain — is for the maintainers; the invariant to restore is that DNS
control of the target domain cannot redirect a verified connection.

```cpp
    // In OnBalancerHostnamesResolved (dns_resolver.cc): the SRV host must
    // not silently become the TLS identity of the balancer channel.
    // Pin the balancer channel's TLS authority to the original target,
    // or mark the SRV-derived authority as DNS-derived and exclude it
    // from TLS server-name verification. (Exact shape per maintainer
    // decision; the SRV parsing itself needs no change.)
```

### Tests

- Unit/integration test: with SRV enabled and a fake DNS answering a
  foreign SRV host, the balancer channel's TLS authority stays the
  original target (or the connection is refused); the SRV host is
  never used as the verified name.
- Test that an app-set `grpc.default_authority` is honoured-or-
  explicitly-rejected on the balancer leg, rather than silently
  stripped while the SRV host takes its place.
- Test the TXT arming route: a well-formed `grpc_config=` TXT array
  selecting `grpclb` arms the policy; a non-array value is rejected.

## Dup screen (fresh GitHub API search, 2026-12-04, unauthenticated)

The stored `custom.github` credential returns HTTP 401 (Bad credentials)
— dead, as previously recorded — so the screen ran unauthenticated
against `api.github.com/search/issues` (HTTP 200 throughout), results
saved in `lanes/MV3/mv3_dup_*.json`:

- `SRV authority grpclb`: 12 hits, all closed, none on-point (nearest
  are historical infrastructure: #23582 "Remove TargetAuthorityTable in
  favor of a per-address channel arg", #30078 "Add SRV and TXT record
  lookup methods to the iomgr API", #13639 "Added resolver for grpclb").
- `default_authority balancer`: 2 hits, both closed (#27246 WIP DNS
  resolver API; #14615 "Secure channels: use the right authority",
  merged 2018-03-28 — the ancestor change that stopped explicitly
  setting the grpclb-call authority and introduced the target-authority
  table; not a fix for this issue).
- No open issue or PR addresses SRV-derived balancer authority.
  **Parent must re-run this screen immediately before filing.**

## What NOT to include

- No claim of a live TLS handshake (variant E was stopped by a safety
  intervention and never re-attempted); the `:authority` redirection
  is measured live, the SNI/cert follow-through is the code path.
- No claim SNI was observed live (it was not — the tap is plaintext
  HTTP/2 by design).
- No claim app-set `grpc.default_authority` protects backend
  subchannels (code-read only, unmeasured live).
- No claim SRV is on by default (it is off by default; the pack is
  conditional on the opt-in).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.
