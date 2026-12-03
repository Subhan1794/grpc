# PR PACK — L69-C1: broken access-token redaction leaks a raw bearer token into trace logs

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR (coordinator has no PR-creation tool). Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — MV6's screen is recorded in the MV6 note and must not be relied on stale.**

- Candidate: L69-C1 (lane L69, note `lanes/L69-xds-NOTE.md`, model `lanes/L69/l69_model.py` 26/26 PASS; fix design validated by L107, note `lanes/L107-xds-3-NOTE.md`, model 76/76 PASS; live verification by MV6, note `lanes/MV6-token-redaction-NOTE.md`, model `lanes/MV6/mv6_model.py` 31/31 PASS, live PoC runs 1–2).
- Live PoC: fake trusted xDS server over a Unix-domain socket serving a Listener whose ext_proc filter carries AccessTokenCredentials, against the released grpcio 1.86.0 wheel's C-core xDS client, `GRPC_TRACE=xds_client`. Artifacts `lanes/MV6/` (fake ADS server, client driver, run logs).
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03).

## Proposed PR title

`[xDS] Redact access token in AccessToken ToString and hash metadata values in GrpcXdsServerTarget::Key`

## Proposed PR body (paste-ready, professional)

### Issue

`AccessTokenCallCredsFactory::Config::ToString()`
(`src/core/credentials/call/call_creds_registry_init.cc:152-154`) does
not redact the access token — it prints the token after a `<redacted>`
label:

```cpp
std::string ToString() const override {
  return absl::StrCat("{token=<redacted>", token_, "\"}");
}
```

The output for a token is `{token=<redacted>ya29.… "}`. The label is
camouflage: a reader skimming logs for secrets sees `<redacted>` and
moves on while the full bearer token sits right behind it. This looks
like a botched redaction attempt — the marker was inserted and the token
operand was left in.

The string does not stay inside the credentials object. It flows into
`GrpcXdsServerTarget::Key()`
(`src/core/xds/grpc/xds_server_grpc.cc:229`), which embeds each call
creds config's `ToString()` verbatim, and `Key()` is itself embedded in
every log, error, and config dump that prints a server target:

- `ExtProcFilter::Config::ToString()` prints `grpc_service=<Key()>`
  (`src/core/filter/ext_proc/ext_proc_filter.cc:200-208`); the listener
  `ToString()` prints each filter's config, and the xDS client logs
  `parsed Listener <name>: <ToString()>` at `GRPC_TRACE xds_client`
  INFO on every LDS parse (`src/core/xds/grpc/xds_listener_parser.cc:1037`).
- `XdsClusterResource::ToString()` dumps the `lb_policy_config` JSON,
  which contains `channelFactoryKey` (the raw `Key()` string), and the
  `lb_policy_grpc_services` map keys (`src/core/xds/grpc/xds_cluster.cc:80-88`);
  the xDS client logs `parsed Cluster <name>: <ToString()>` at
  `GRPC_TRACE xds_client` INFO on every CDS parse
  (`src/core/xds/grpc/xds_cluster_parser.cc:778-782`). The autosharding
  LB policy puts the key there
  (`src/core/xds/grpc/xds_bootstrap_grpc_builder.cc:406-407`).
- The autosharding LB policy logs the key verbatim when it creates its
  client (`src/core/load_balancing/autosharding/autosharding.cc:826-831`:
  `... using channel factory key "<key>"`, `GRPC_TRACE autosharding_lb`).
- A channel-factory lookup miss returns a lame channel whose error
  embeds the key (`src/core/xds/grpc/xds_transport_factory_grpc.cc:226-227`:
  `channel key not allowed: <key>`).

`Key()` also embeds `initial_metadata` values verbatim, so a second
secret (e.g. an `authorization` metadata value supplied by the control
plane) leaks through exactly the same sinks. Fixing only `ToString()`
leaves that segment exposed, and hashing only `Key()` leaves the token
in the call-creds segment — both halves of the fix are required.

The token reaches the client only from a trusted xDS server: the
`GrpcService` proto's credentials are honoured only when the bootstrap
marks the server `trusted_xds_server`
(`src/core/xds/grpc/xds_grpc_service_parser.cc:61,93`); otherwise the
server must be listed in the bootstrap's `allowed_grpc_services`.

### Impact

A bearer token supplied by a trusted xDS server (via an autosharding
`GrpcService` or an ext_proc filter's `GrpcService`) is written in full
into local diagnostic logs whenever xDS tracing is enabled. Anyone with
read access to those logs — log aggregation, support bundles, CI output
— holds a live credential for the token's scope, and the `<redacted>`
label actively hides the leak from review. Preconditions (trusted
control plane, `AccessTokenCredentials` in a `GrpcService`, trace
logging enabled) keep this at Medium severity.

### Reproduction (live, loopback, released grpcio 1.86.0)

A fake trusted xDS server (Unix-domain socket) serves a Listener whose
HTTP connection manager carries an ext_proc filter with a
`GrpcService` holding `AccessTokenCredentials`. A client built on the
released grpcio 1.86.0 wheel connects with `xds:///` and
`GRPC_TRACE=xds_client`. On every LDS parse the client logs:

```
[xds_client ...] parsed Listener mv6-listener: {http_connection_manager={
  ..., http_filters=[{name=envoy.filters.http.ext_proc, ...,
  filter_config={grpc_service={server_uri=unix:///tmp/mv6-as.sock,
  channel_creds={type=insecure, config={}},
  call_creds={type=, config={token="ya29.…"}}, timeout=∞}, ...}}]}}
```

i.e. the raw bearer token inside the `call_creds` segment of the
`Key()` string. Reproduced in two independent runs with two distinct
tokens: 176/176 `parsed Listener` records contained the first token,
180/180 contained the second, with zero cross-contamination — the log
tracks the token the server supplied.

Version note: the released 1.86.0 binary prints the token as
`{token="ya29.…"}`, while current master prints
`{token=<redacted>ya29.… "}` (the label was added after the wheel was
cut). Both shapes leak the full token; the fix below covers both.

### Fix

Two changes, both required (neither alone suffices):

1. `src/core/credentials/call/call_creds_registry_init.cc` — delete the
   token operand from `AccessTokenCallCredsFactory::Config::ToString()`:

```cpp
std::string ToString() const override {
  return "{token=<redacted>}";
}
```

   This is a one-token deletion, and it is also what the existing test
   `CallCredsRegistryTest.AccessTokenCreds` already expects (see Tests).
   `Equals()` still compares the raw token — that is correct and must
   not change, since semantic equality needs the real value and it never
   reaches a log.

2. `src/core/xds/grpc/xds_server_grpc.cc` — hash the metadata values
   inside `GrpcXdsServerTarget::Key()`, keeping the metadata key names
   visible:

```cpp
// GrpcXdsServerTarget::Key(), metadata loop:
for (const auto& metadata : initial_metadata_) {
  if (!is_first) StrAppend(result, ", ");
  StrAppend(result, metadata.first);
  StrAppend(result, "=hash:");
  StrAppend(result, HashMetadataValue(metadata.second));  // FNV-1a hex
  is_first = false;
}
```

   plus a small `HashMetadataValue` helper (FNV-1a 64-bit, hex, ~10
   lines, no new dependency). Omitting the values is wrong: `Key()` is
   a dedup/map key (transport cache, channel map, ext_proc blackboard,
   `channelFactoryKey` change detection), and two targets differing
   only in a metadata value would collapse to one key — the second
   target would reuse the first target's transport and send the wrong
   bearer token on the wire, and a token rotation would no longer be
   detected as a change. Hashing preserves dedup (distinct values give
   distinct keys, identical targets give identical keys) while no
   log/error/JSON sink can recover the value from the hash. A hash is a
   verifier for low-entropy values, so this is strictly better than
   plaintext for high-entropy bearer tokens, not the same as redaction;
   SHA-256 (BoringSSL, already linked) is the alternative if reviewers
   prefer it.

No per-sink edits are needed: the autosharding trace log and the
lame-channel error both print the `Key()` string itself, so the hash
fixes them at source. `GrpcXdsBootstrap::ToString()` needs no separate
change (it has no caller, and every value it embeds is de-secreted by
these two changes). No shared redact helper is introduced — AccessToken
is the only secret-bearing creds `ToString()`.

### Tests

- Existing test `CallCredsRegistryTest.AccessTokenCreds`
  (`test/core/credentials/call/call_creds_registry_test.cc:131-139`)
  already asserts `ToString() == "{token=<redacted>"` for token
  `"foo"` — i.e. it asserts the fixed output. The current implementation
  returns `"{token=<redacted>foo\"}"`, so this test fails against
  current master as written; this fix makes it pass.
- New tests owed: (a) a `Key()` test — two targets differing only in a
  metadata value get distinct keys, neither key contains the value, and
  identical targets get identical keys; (b) extend
  `LbPolicyTest.AutoshardingPolicyFillsGrpcServiceMap`
  (`test/core/xds/xds_cluster_resource_type_test.cc`) with an
  access-token call creds plugin and assert the resulting key and the
  `lb_policy_config` JSON dump contain no token substring. The existing
  exact-`Key()` assertion in that test is unaffected by this change (its
  key has no metadata or call-creds segment).

## What NOT to include

- No claim that the CDS `parsed Cluster` log line was captured live (it
  was not — the released 1.86.0 wheel predates the autosharding xDS
  policy factory, so CDS with an autosharding policy NACKs there; the
  CDS leg is verified against current master source, and the live ext_proc
  capture proves the identical root cause).
- No claim that the autosharding trace-log line or the lame-channel error
  fired live (both are source-verified only, for the same wheel reason;
  the lame-channel error is latent in any case — it fires only on a key
  miss).
- No claim that this PR fixes the raw-proto VLOG(2) dumps (`MaybeLogCluster`,
  `MaybeLogListener`, `MaybeLogHttpConnectionManager`), which print the
  serialized resource bytes including the token. Those echo whatever the
  server sent and need a separate decision; they are out of scope here.
- No claim about multi-target dedup beyond what the tests cover, and no
  mention of the sandbox, the wheel, or the hunt. Professional wording only.
