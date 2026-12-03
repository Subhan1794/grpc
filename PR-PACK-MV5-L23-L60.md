# PR PACK — MV5 (L23-C1 + L60-C1): proxy credentials exposed via channelz and logs (CWE-532)

**Status: LIVE-VERIFIED (log leg), PR-READY. Parent opens the PR (this lane files nothing). Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — MV5-C's screen is recorded in the MV5 note and must not be relied on stale.**

- Candidates: L23-C1 + L60-C1, ONE PR, one shared fix (lane MV5, completion lane MV5-C; notes `lanes/L23-proxy-mapaddr-gaps-2-NOTE.md`, `lanes/L60-proxy-mapaddr-gaps-6-NOTE.md`, `lanes/MV5-channelz-secret-NOTE.md`; model `lanes/MV5/mv5_model.py`, 77 PASS / 0 FAIL).
- Live PoC: UDS loopback, released grpcio 1.86.0 wheel, fake creds only (`proxyuser:s3cret-pass`); logs `lanes/MV5/poc/uds_run_mv5c_headers.log` (secret 14×, RPC OK), `uds_run_mv5c_direct.log` (secret 8× + plaintext proxy URI 8×), `uds_run_mv5c_plain.log` (0×, control clean). MV5's original runs agree exactly.
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03). `channel_args.cc` is byte-identical between HEAD and v1.86.0 (sha256 `50e6e2bb…`).
- Severity: Medium. The parent decides whether to file.

## Proposed PR title

`[core] Redact sensitive channel args in ChannelArgs::ToString and ToPropertyList`

## Proposed PR body (paste-ready, professional)

### Issue

When a channel is configured to use an HTTP proxy with credentials, gRPC
stores the proxy credentials in the channel args and then prints those args
verbatim in two places:

1. `ChannelArgs::ToPropertyList()` (`src/core/lib/channel/channel_args.cc:295-308`)
   dumps every string arg verbatim, and `ChannelNode` / `SubchannelNode` /
   `ServerNode::AddNodeSpecificData` (`src/core/channelz/channelz.cc:446, :543, :615`)
   publish it as the `channel_args` staple of every channelz v2 entity.
   `ChannelzV2Service::GetEntity` / `QueryEntities`
   (`src/cpp/server/channelz/channelz_service.cc:267-322`) return the entity
   unfiltered — so a `GetEntity` on a subchannel returns the proxy credentials.
2. `ChannelArgs::ToString()` (`channel_args.cc:310-327`) dumps every arg
   verbatim (`"{k=v, k=v}"`, no key check), and `SubchannelKey::ToString()`
   (`src/core/client_channel/subchannel_pool_interface.cc:49-55`) embeds it
   as `"{address=..., args=<ToString()>}"`. It is printed at 23 log sites,
   including two unconditional `LOG(ERROR)` sites in `subchannel.cc:1429`
   and `:1469` ("error initializing subchannel stack"), one unconditional
   `LOG(ERROR)` in `endpoint_transport_client_channel_factory.cc:27`, one in
   `channel_init.cc:632,648`, and 15 trace-gated subchannel lifecycle sites.

The credential reaches the args in `HttpProxyMapper::MapName`
(`src/core/handshaker/http_connect/http_proxy_mapper.cc:267-271`), which sets

```cpp
GRPC_ARG_HTTP_CONNECT_HEADERS =
    "Proxy-Authorization:Basic " + Base64Escape(user_cred)
```

and the subchannel-key derivation (`subchannel.cc:1670-1686`) removes only
health-check / max-connections / channelz-node / channel-factory keys and the
`grpc.internal.no_subchannel.` prefix — `grpc.http_connect_headers` is not
removed, so it is present in every subchannel key and every subchannel log line.
`grpc.http_proxy` (the full proxy URI, including plaintext userinfo) is
likewise dumped verbatim.

### Impact

A proxy credential (base64 is not encryption — it decodes trivially) is
exposed to anyone who can read the deployment's trace logs or query its
channelz v2 service. The trace-gated sites fire on routine subchannel
lifecycle events whenever subchannel tracing is enabled to debug a connection
problem — exactly when an operator is most likely to paste logs into a ticket
or ship them to a central collector. The channelz leg requires the app to have
opted into the channelz v2 service with the debug/admin port reachable. The
unconditional `LOG(ERROR)` sites need no tracing at all, only a stack-init or
secure-naming failure. The exposed credential is the deployment's egress-proxy
credential, not the backend's, so this is Medium, not High.

### Reproduction (live, loopback, released grpcio 1.86.0)

A Python client creates an `insecure_channel` to a Unix-domain-socket server
with the exact args `MapName` would set on a proxied target
(`grpc.http_connect_headers = "Proxy-Authorization:Basic <base64>"`,
`grpc.http_connect_server = "example.com:443"`), with
`GRPC_VERBOSITY=DEBUG` and `GRPC_TRACE=subchannel`:

- The base64 credential appears **14 times** in the trace log (subchannel
  creation, `RequestConnection`, connectivity-state reports, shutdown), e.g.:

```
subchannel.cc:1046] subchannel 0x... {address=unix:/tmp/mv5-test.sock,
args={..., grpc.http_connect_headers=Proxy-Authorization:Basic
cHJveHl1c2VyOnMzY3JldC1wYXNz, ...}}: created
```

  The RPC itself succeeds (`resp=b'hi'`).
- With `grpc.http_proxy` also set, the credential appears 8 times as base64
  and the plaintext proxy URI (`http://proxyuser:s3cret-pass@127.0.0.1:1`)
  appears 8 times.
- Control (no secret args): 0 occurrences.
- The two unconditional `LOG(ERROR)` sites were not triggered live: firing
  them needs a channel-stack build failure (`subchannel.cc:1429,:1469`) or a
  secure-naming failure (`endpoint_transport_client_channel_factory.cc:27`),
  neither of which is reachable through the public API — they are covered by
  the same fix because they print the same `key_.ToString()` / `args.ToString()`.
  The channelz `GetEntity` leg is source-verified (the service returns the
  entity unfiltered); the Python wheel exposes no channelz v2 service, so
  that leg needs a C++ server to confirm end to end.

### Fix

Redact string values in `ChannelArgs::Value::ToString`'s string branch
unless the key is on a small allowlist of keys whose values are known-safe
(hostnames, user-agent strings, enum-like names, sockaddr strings). That one
fix point closes both sinks — every log site funnels through
`ChannelArgs::ToString()` and every channelz node funnels through
`ToPropertyList()`, which shares the same per-key string handling. Unknown
and application-chosen string keys redact (fail closed); integers still render
as decimal and pointers as `%p`, unchanged.

```cpp
// channel_args.cc, next to Value::ToString (string branch).
static bool IsSafeToPublishString(absl::string_view key) {
  static const char* kSafeKeys[] = {
      "grpc.http2_scheme", "grpc.default_authority",
      "grpc.primary_user_agent", "grpc.secondary_user_agent",
      "grpc.lb_policy_name", "grpc.optimization_target",
      "grpc.address_http_proxy", "grpc.address_http_proxy_enabled_addresses",
      "grpc.channel_pooling_domain", "grpc.http_connect_server",
      "grpc.internal.xds_http_proxy", "grpc.internal.xds_cluster_name",
      "grpc.address_name", "grpc.internal.backend_service",
      "grpc.internal.lb_locality",
      "grpc.internal.transport_protocols",
      "grpc.preferred_transport_protocols",
      "grpc.internal.no_subchannel.lb_weighted_target_child",
      "grpc.internal.no_subchannel.hash_key",
      "grpc.test-only.rls.instance_id",
      "grpc.internal.tcp_handshaker_resolved_address",
      "grpc.internal.health_check_service_name",
      "grpc.fake_security.expected_targets",
      "grpc.internal.endpoint_local_address",
      "grpc.internal.endpoint_peer_address",
      "grpc.chaotic_good.scheduler_config",
      "grpc.testing.google_c2p_resolver_metadata_server_override",
      "grpc.ssl_target_name_override",
  };
  for (const char* k : kSafeKeys) if (key == k) return true;
  return false;
}
// in Value::ToString string branch:
//   return IsSafeToPublishString(key) ? value : "REDACTED";
```

The allowlist (28 keys) was built from a whole-tree sweep of every channel-arg
key (178 `GRPC_ARG_` macros / 177 key strings, plus internal, literal and
non-macro keys). Keys that redact include `grpc.http_connect_headers`,
`grpc.http_proxy`, `grpc.service_config`, `grpc.server_uri`,
`grpc.mobile_log_context`, bootstrap-config JSON, and any unknown key.
`grpc.http_connect_server` stays published (allowlisted host:port — it is not
itself a credential). A denylist was rejected: it would miss `grpc.server_uri`,
`grpc.service_config`, bootstrap JSON, and arbitrary app-chosen string keys by
construction. Dropping the `channel_args` staple entirely, or redacting all
strings, were considered and rejected as losing too much debug data; redacting
per key preserves key presence for debugging.

### Tests

- Unit test on `ChannelArgs::ToString` / `ToPropertyList`: an args set
  containing `grpc.http_connect_headers` (`Proxy-Authorization:Basic <base64>`),
  `grpc.http_proxy` (URI with userinfo), `grpc.service_config` (JSON) and
  `grpc.server_uri` renders all of them as `REDACTED` in both outputs, while
  `grpc.default_authority`, `grpc.primary_user_agent` and
  `grpc.http_connect_server` still render verbatim and integer/pointer args
  render as before.
- Unit test that an unknown application-chosen string key redacts (fail closed).
- End-to-end: with subchannel tracing on, a proxied channel's trace log
  contains no base64 credential and no plaintext proxy userinfo.

## What NOT to include

- No claim that the channelz `GetEntity` leg was confirmed live (it was not —
  source chain only; the Python wheel exposes no channelz v2 service).
- No claim that the unconditional `LOG(ERROR)` sites were triggered live
  (they were not — trigger unreachable via the public API; source-only, same fix).
- No claim about multi-tenant or cross-user impact (the credential is the
  deployment's own egress-proxy credential).
- No mention of the sandbox, the wheel, or the hunt. Professional wording only.
