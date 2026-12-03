# PR PACK — MV1: non-canonical IP literals bypass proxy policy and dial loopback (L8-M1, L14-M1, L22-C1, L32-C1)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR (coordinator has no PR-creation tool). Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — MV1's screen is recorded in the MV1 note and must not be relied on stale.**

- Candidates: L8-M1 (lane L08), L14-M1 (lane L14), L22-C1 (lane L22),
  L32-C1 (lane L32) — one family, one PR, two commits (see Fix).
- Live PoC: MV1, note `lanes/MV1-inet-aton-family-NOTE.md`, harness
  `lanes/MV1/mv1_live.py` + `lanes/MV1/mv1_dial.c`, all four items
  verified live twice (run 1 + run 2, identical).
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03).
- Release under test: grpcio 1.86.0 (loopback probes only).

## Proposed PR title

`[core] Reject non-canonical IP literals in DNS resolvers and canonicalise proxy-policy matching`

## Proposed PR body (paste-ready, professional)

### Issue

gRPC interprets non-canonical spellings of IP addresses as addresses
in its resolvers and proxy path, while every string-level policy in
the same path sees only the raw spelling. Four manifestations, one
root cause:

1. **Proxy bypass (L8-M1).** `StringToSockaddr` uses strict `inet_pton`
   and rejects legacy `inet_aton` IPv4 forms (`2130706433`, `127.1`,
   `0x7f.0.0.1`, `0177.0.0.1`, `127.000.0.1`), so `MapName`'s
   `no_proxy` CIDR check misses them and the target is forwarded to
   the configured HTTP proxy — whose `getaddrinfo`-based resolver
   dials them as internal addresses. With `no_proxy=127.0.0.0/8`, a
   target of `2130706433:443` is sent to the proxy as
   `CONNECT 2130706433:443`, and a proxy resolving via `getaddrinfo`
   connects to its own loopback.
2. **Native resolver dial (L14-M1).** With `GRPC_DNS_RESOLVER=native`,
   `dns:///2130706433:443` is resolved by `LookupHostnameBlocking`,
   which performs no literal pre-check and calls `getaddrinfo`
   directly — returning `127.0.0.1:443`, copied verbatim into the
   resolver result and dialed. No proxy is needed. The same holds for
   `127.1`, `127.0.1`, `0x7f.0.0.1`, `0x7f000001`, `0177.0.0.1`
   (octal → `127.0.0.1`), `127.000.0.1`, and `0`/`0x0` (→ `0.0.0.0`).
3. **Default resolver, leading-zero forms (L22-C1).** The default
   (c-ares) resolver also dials loopback for leading-zero forms read
   as decimal — `dns:///127.000.0.1:443`, `0127.0.0.1`, `127.0.0.01`
   → `127.0.0.1:443` with no DNS query, via `fake_addrinfo` and
   c-ares' decimal-lenient `ares_inet_pton`.
4. **Default resolver, short embedded-v4 tails (L32-C1).**
   `dns:///::ffff:127.1` → `::ffff:127.1.0.0` (in 127/8), no DNS
   query: `ares_inet_pton6` accepts 1–4-part embedded-v4 tails,
   zero-padded.

The same family also defeats string matching for hex-group spellings
of mapped loopback (`::ffff:7f00:1` parses to `::ffff:127.0.0.1` in
both resolvers) — a policy blind spot, not a resolver differential,
closed by the byte-level policy fix below.

### Impact

An attacker who influences a channel target string (e.g. a service
name from configuration, discovery data, or user input) can make a
gRPC client connect to loopback or other internal addresses while the
target string shows no recognisable loopback literal. Concretely:

- Against a `no_proxy` CIDR policy, the proxy leg turns the evasion
  into server-side request forgery against the proxy host's own
  loopback (the proxy dials the internal address).
- Against an application-level denylist on target strings (or audit
  logging that records the target string), the dial legs deliver a
  loopback connection for a string that passes the denylist — the
  recorded string (`2130706433`) differs from the dialed address
  (`127.0.0.1`).

Severity is Medium: the gain over writing `127.0.0.1` directly exists
only against a string-level policy, and the only in-grpc such policy
is `no_proxy`, which applies only when a proxy is configured. There is
no in-grpc check on the `dns:` path that rejects loopback literals at
all, so the fix below is defence of that policy surface and of
applications that rely on target strings being meaningful.

### Reproduction (live, loopback, released grpcio 1.86.0)

All four, verified live twice with identical results:

- **Proxy leg.** Fake HTTP CONNECT proxy on loopback + loopback gRPC
  server, `no_proxy=127.0.0.0/8`. Target `dns:///2130706433:<port>`:
  the proxy receives `CONNECT 2130706433:<port>`, `getaddrinfo`
  resolves it to `127.0.0.1`, the proxy dials the loopback server and
  the RPC succeeds (server sees peer `ipv4:127.0.0.1`). Control with
  the identical proxy env and target `dns:///127.0.0.1:<port>`: the
  proxy receives **zero** CONNECTs — the canonical form is correctly
  recognised as direct. That differential is the finding.
- **Native resolver.** `GRPC_DNS_RESOLVER=native`,
  `dns:///2130706433:9`: the resolver returns 1 address and the client
  creates a subchannel for `127.0.0.1:9` and attempts `Connect Peer:
  ipv4:127.0.0.1:9` — identical trace lines to the canonical
  `dns:///127.0.0.1:9` control.
- **Default resolver, leading-zero.** `dns:///127.000.0.1:9`: the
  resolver returns 2 addresses (both `127.0.0.1:9`) and dials
  `ipv4:127.0.0.1:9`. With the DNS server pointed at a logging fake
  server, **zero DNS queries** are sent; a positive control
  (`dns:///127.1:9`, which does need DNS) produces exactly one logged
  A query, proving the harness observes queries when they are sent.
- **Default resolver, short tail.** `dns:///[::ffff:127.1]:9`: the
  resolver returns `::ffff:127.1.0.0:9` and dials `ipv4:127.1.0.0:9`,
  again with **zero DNS queries** to the logging server.
- **Dial leg (C).** A C program performing the same `getaddrinfo` +
  `connect()` proves the kernel delivers these dials to a loopback
  listener: `2130706433`, `127.1`, `127.000.0.1` → accepted with peer
  `127.0.0.1`, 2-byte exchange; `127.1.0.0` → accepted, 2-byte
  exchange. (`0127.0.0.1` reads octal as `87.0.0.1` under the native
  resolver and decimal as `127.0.0.1` under c-ares — the
  cross-resolver disagreement itself; both readings are refused by
  the fix.)

### Fix

Two commits; neither subsumes the other, and they must stay separable
(the dial leg is a breaking change, the policy leg is fail-closed
tightening).

**Commit 1 — policy leg (proxy mapper).** In `AddressIncluded`
(`src/core/handshaker/http_connect/http_proxy_mapper.cc`), canonicalise
both sides to address bytes before matching: parse entries with
`StringToSockaddr`, normalise v4-mapped addresses to v4, compare the
bare-IP exact leg on normalised bytes (scope ignored, matching the CIDR
leg), and collapse mapped CIDR entries with prefix length ≤ 96 to an
explicit v4 wildcard with a loud parse-time warning (they cover all
mapped addresses). This closes the `no_proxy` evasion and the
hex-group blind spot at the policy layer. Also normalise inside
`IsLoopbackIp` (`src/core/server/xds_server_config_fetcher.cc`) so a
mapped loopback peer is classified as loopback.

**Commit 2 — dial leg (resolvers, reject-mode).** Add a shared helper
in `src/core/lib/address_utils/parse_address.{h,cc}` that recognises
any host either resolver reading treats as a non-canonical IP literal
(the union of the `inet_aton` reading and the c-ares decimal reading,
including 1–4-part embedded-v4 tails), and reject such hosts with an
error telling the user to write the canonical dotted-quad form. Call
it after `SplitHostPort`, before the literal early-out / `getaddrinfo`,
in all four leaf resolvers — `AresResolver::LookupHostname`
(`ares_resolver.cc`), `LookupHostnameBlocking`
(`native_posix_dns_resolver.cc`), `NativeWindowsDNSResolver`, and
`DNSServiceResolver` — plus the `dns_resolver.cc` choke point above
them (`StartRequest`, `LookupHostname`, and the SRV loop), so the
SRV-smuggling route is covered too.

REWRITE-to-canonical was considered and rejected as the fix: rewriting
`2130706433` to `127.0.0.1` still dials loopback (measured live — the
canonical control resolves and dials identically), so a string denylist
would still be defeated. Only REJECT restores the property that a
target string an application has vetted is the address that gets
dialed. Reject-mode breaks, loudly (resolution error, no dial), current
uses of shorthand literals (`127.1`, `1.2.3`), octal forms
(`0177.0.0.1`), integer/hex forms (`2130706433`, `0x7f.0.0.1`, `0`),
and the leading-zero family; the mechanical mitigation is to write the
canonical dotted quad. No legitimate hostname is affected: the reject
set is only strings a literal parser reads as an address.

Out of scope for this PR (follow-up): the RBAC/xDS mapped-CIDR parse
sites (`IpAuthorizationMatcher` ctor, `CidrRangeParse`) — same
normalisation shape, but a separate behaviour change (a previously
dead DENY rule starts firing; a previously dead ALLOW rule starts
matching) that deserves its own review and release note.

### Tests

- Resolver unit tests: every legacy form in the issue (`2130706433`,
  `127.1`, `127.0.1`, `0x7f.0.0.1`, `0x7f000001`, `0177.0.0.1`,
  `127.000.0.1`, `0127.0.0.1`, `127.0.0.01`, `0`, `0x0`,
  `::ffff:127.1`, `::ffff:127.000.0.1`, `::ffff:0177.0.0.1`) is
  rejected by both the ares and native resolvers; canonical literals
  (`127.0.0.1`, `::1`, `::ffff:127.0.0.1`) still resolve; ordinary
  hostnames (`localhost`, `example.com`) still resolve via DNS;
  trailing-dot numerics (`127.0.0.1.`) still pass through to DNS.
- Proxy-mapper tests: `no_proxy=127.0.0.0/8` now matches the legacy
  forms (routed direct, not to the proxy); `::ffff:7f00:1` matches
  `127.0.0.0/8`; canonical entries, `/32` and `/128` CIDR controls,
  uppercase v6, subdomain and leading-dot entries all behave as
  before; ported/hostname/`*` entries still never match an IP.
- End-to-end: a client with `no_proxy=127.0.0.0/8` and an HTTP proxy
  sends no `CONNECT 2130706433:<port>` for the legacy target.

## What NOT to include

- No claim that the final TCP leg to a loopback listener was observed
  from the gRPC client in the sandbox — it was not (see below); the
  dial is proven by grpc's own resolver trace plus the C dial proof.
- No claim about the `0`/`0x0` → `0.0.0.0` → loopback kernel behaviour
  as live-proven — it is documented Linux behaviour (RFC 1122
  §3.2.1.3/§4.2.4.4) only; under this fix those forms are rejected at
  the resolver regardless.
- No claim that REWRITE-to-canonical fixes anything (it does not —
  measured live).
- No RBAC/xDS mapped-CIDR changes in this PR (follow-up).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.

## Sandbox limit on the live proof (for the parent/coordinator, NOT for the PR body)

In the sandbox the gRPC client's final TCP leg to a loopback IPv4
address cannot land on a loopback listener: the EventEngine TCP client
maps IPv4 targets to v4-mapped IPv6 before `connect()`, and the sandbox
transparently redirects AF_INET6 v4-mapped connects to the egress
proxy (proven firsthand by strace + raw-socket controls — even the
canonical `127.0.0.1` control suffers it identically). The MV1 note
documents this with the exact evidence. It does not weaken the finding:
grpc's own trace shows the resolved address and the dial target, and
the C dial proof shows the kernel delivering that dial to a loopback
listener. The L8-M1 leg is proven end-to-end with a real RPC because
its last leg is the proxy's AF_INET dial, which is not intercepted.
