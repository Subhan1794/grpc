# PR PACK — MV8-C2: Cap the grpclb serverlist size (CWE-400)

**Status: VERIFIED (model + wire + bounded live), PR-READY. Parent opens the PR
(coordinator has no PR-creation tool). Parent must run a FRESH GitHub API dup
screen immediately before filing (per the PR-direct rule) — MV8's screen is
recorded in the MV8 note and must not be relied on stale.**

- Candidate: L72-C2 (lane L72, note `lanes/L72-load-balancing-NOTE.md`; re-verified
  by L88 (wire-exact, port-dependent maxima), L104 (byte-exact maxima, off-by-one
  corrections), L113 (76 B struct layout, drop-only maximum), MV8 (this pack:
  model 49/49 PASS ×2 + bounded live discovery attempt)).
- Live PoC: bounded only (see Reproduction) — a full-size live flood needs
  working DNS SRV discovery, off-sandbox. The wire size, the per-server work,
  and a live per-endpoint cost proxy are all established firsthand.
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03).
- Severity: Medium (malicious/compromised balancer reachable via the victim's
  DNS SRV required; grpclb is legacy/deprecated in favor of xDS — so not High).

## Proposed PR title

`[grpclb] Reject serverlists with too many servers`

## Proposed PR body (paste-ready, professional)

### Issue

`ParseServerList` (`src/core/load_balancing/grpclb/load_balancer_api.cc`)
parses a balancer's `ServerList` with no upper bound: it calls
`server_list->reserve(server_count)` and then loops over every entry. Each
valid server becomes an endpoint in the child (round_robin) policy, which
creates a pick_first child — and a subchannel as it connects — per endpoint.
`Serverlist::operator==` additionally does a full-vector comparison on every
balancer update, so the cost recurs per response.

A single response at the default 4 MiB maximum receive size can carry
381,299 distinct valid IPv4 servers (11 wire bytes each at ports below
16384; 349,524 at port 50000, where the port varint is 3 bytes; 174,762
IPv6 servers at 24 bytes each). The 76-byte `GrpcLbServer` vector alone is
~29 MiB for the IPv4 case and ~76 MiB for the 1,048,574 drop-only servers
that fit in the same budget. A malicious balancer can therefore make the
client fan out to ~380,000 attacker-chosen IP:ports from one response.

### Impact

Client-side resource exhaustion (CWE-400) from a malicious or compromised
balancer: endpoint/subchannel fan-out of ~381,000 × 1 KiB = ~390 MB,
× 4 KiB = ~1.6 GB, × 64 KiB (connected, socket + HTTP/2 state) = ~25 GB,
plus file-descriptor exhaustion and a client-side connection fan-out to
attacker-chosen addresses. Precondition: the attacker controls the balancer
reachable via the victim's DNS SRV record for `_grpclb._tcp.<name>` (balancer
discovery is DNS-SRV-only; a plain target address is treated as a fallback
backend, never as a balancer). The grpclb policy is legacy and deprecated in
favor of xDS, which bounds the severity to Medium — but the policy still
ships, is still selectable, and is still reachable by any client whose DNS
zone serves the SRV record.

### Reproduction

Wire-level (verified firsthand): hand-built `LoadBalanceResponse`
messages (server_list = field 2, servers = field 1, ip_address = 1,
port = 2, token = 3, drop = 4) decode-validate at 1,000 and 10,000 servers
(12,005 and 120,006 bytes at port 50000; the 5-byte server_list field header
applies at full size, where the length varint needs 4 bytes). Byte-exact
maxima: 349,524 IPv4 servers at port 50000 (349,525 totals 4,194,307 bytes,
over 4 MiB), 381,299 at ports below 16384 (381,300 totals 4,194,307 bytes),
174,762 IPv6. A live discovery attempt with a fake balancer serving a
1,000-server list and a client with SRV queries enabled observed zero
`BalanceLoad` streams in this environment (DNS SRV resolution is not
available here), and a plain-target control confirmed the client treats such
a target as a fallback backend, not a balancer — so a live flood needs an
environment with working DNS SRV. As a live proxy for the per-endpoint cost,
a round_robin channel over dead endpoints measured ~17 KB per endpoint
(RSS 39.2 MiB at 100 endpoints vs 46.0 MiB at 500), i.e. the fan-out is
gigabytes at full size, before any connection state.

### Fix

Cap the server count at the parse layer — the single choke point, so the
response never reaches the child policy. Reject the whole response
(truncation is wrong: silently keeping the first 1024 servers would let the
balancer choose which servers survive).

```cpp
// File-static, next to ParseServerList:
constexpr size_t kMaxGrpclbServers = 1024;

// In ParseServerList(), before server_list->reserve(server_count):
if (server_count > kMaxGrpclbServers) return false;
```

On rejection, `GrpcLbResponseParse` returns false and the policy enters its
existing fallback mode, using only resolver (operator) addresses — fail-open
to trusted backends, never to attacker-supplied addresses.

The value 1024: legitimate serverlists are tens to low hundreds of entries;
1024 bounds the endpoint/subchannel fan-out to ~1024 while leaving large
legitimate deployments room (more than 3× a 300-entry list).

Note on scope: grpclb is deprecated in favor of the xDS policy, and the
code itself notes that some grpclb shortcomings are not worth fixing for
that reason. This fix is three lines plus a test, at the parse layer, with
fail-safe fallback behaviour — the policy still ships and is still
reachable via DNS SRV, so the exposure is live until the policy is removed.

### Tests

- End-to-end test in `test/cpp/end2end/grpclb_end2end_test.cc` (fake balancer
  already exists in the test): the balancer streams a 1,025-entry serverlist
  → the client enters fallback mode and calls reach the resolver backends;
  a 1,024-entry serverlist → the serverlist is honored.

## What NOT to include

- No claim that a full-size live flood was run (it was not; balancer
  discovery needs DNS SRV, which is unavailable in the test environment).
- No claim that a plain target address reaches the balancer (it does not —
  it is treated as a fallback backend, verified live).
- No claim that the vector allocation (~29–76 MiB) is the main impact (it is
  not — the endpoint/subchannel fan-out is).
- No mention of the sandbox, the wheel, or the hunt. Professional wording only.
