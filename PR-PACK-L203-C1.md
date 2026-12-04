# PR PACK — L203-C1: a single xDS resource larger than 4 MiB kills the ADS stream; client retries forever, never converges

**Status: FILEABLE AS A FIX PR.**
The defect is VERIFIED live, multiple times, on the released wheel, the
boundary re-pins at exactly 4,194,304 bytes, the root cause is pinned to one
site at HEAD, and the dup screen is clean. The fix diff is identified from
source at HEAD and is minimal (one file,
`src/core/xds/grpc/xds_transport_factory_grpc.cc`, plus the regression
test) — but it is **NOT compiled or run in-sandbox** (no C++ build is
available here), so CI must build it and run the xDS end-to-end tests
before merge. The diff was verified mechanically: `git apply --check`
passes and it applies cleanly against pristine HEAD copies of both
touched files.

- **Severity:** Medium
- **Repo:** grpc/grpc
- **Target HEAD:** `5bf167f6ea199b329435c0d8d8ddbc289049ed94`
  ("[security] Lifetime adjustments with SSL_CTX and factories (#44071)",
  2026-12-03 14:41 -0800)
- **Tracker:** GRPC.xlsx row 314 (L203-C1, Medium, "Verified — live (PR pack
  owed, parent decides; fresh GitHub API dup screen owed before filing)")
- **Environment:** grpcio 1.86.0 (released wheel), local loopback/UDS fake
  xDS servers only
- **Labels (suggested):** `type/bug`, `area/xds`

## Issue

A single xDS resource larger than 4 MiB kills the ADS stream. The client
logs `RESOURCE_EXHAUSTED: Stream removed (CLIENT: Received message larger
than max (... vs. 4194304))`, re-subscribes, receives the same oversized
response, and is killed again — forever. The xDS dependency chain stalls
at RDS, so CDS and EDS are never even subscribed: the client has no config
at all, and every RPC fails with `DEADLINE_EXCEEDED`.

Scope: any resource type, any single resource whose serialized
`DiscoveryResponse` exceeds 4,194,304 bytes. Measured with route shape
`/p000000`-style prefix routes (~26 bytes/route on the wire): ~161,312
routes cross the line; fatter routes cross it with fewer. The trigger is a
large-but-valid config from the trusted control plane — no attacker, no
malformed input, no crash.

## Impact

Medium. A control plane that grows one resource past 4 MiB takes out xDS
config entirely for every affected client channel, persistently and
silently (only a log line; the client keeps retrying forever). There is no
production knob to raise the limit: the only escape hatch is the test-only
channel-args bootstrap arg (see Mechanism). Capped at Medium because the
trigger is a large-but-valid config from the trusted control plane, not
remote unauthenticated input, and the client fails closed-ish (no crash,
no wrong routing — it just never gets config; client RSS stays ~37 MB at
170k/250k/1M routes, the oversized message is rejected before parsing).

## Reproduction

All runs in-sandbox against local loopback/UDS fake xDS servers only
(raw-socket HTTP/2 fake ADS on `/tmp/l203-xds.sock`, released grpcio
1.86.0 wheel in `~/workspace/bounty-grpc/poc-venv`). Harness for this
pack: `lanes/L203-pack/l203_pack_rerun.py` (origin
`lanes/L203/poc/run_many.sh` + `run_many_trace.sh`). Proxy env unset for
server and client (with `http_proxy` set the client routes backend dials
through the proxy and shows 0 ADS requests — see L203 note, harness
corrections).

Wire sizes below are measured, not assumed: the `DiscoveryResponse`
length was computed from the harness wire builder (`wire.py`:
`route_configuration_many` + `discovery_response`) and confirmed by the
client's own trace line, which prints the exact received length.

### Pack re-run (this session) — the boundary re-pins at exactly 4,194,304 B

| Leg | DiscoveryResponse | Result |
| --- | --- | --- |
| 150k routes | 3,900,195 B | ACK — 8 ADS reqs, RDS ACKed, RPCs dial 18001, maxrss 209,968 KiB |
| 161,311 routes | 4,194,281 B (23 under) | ACK — 8 ADS reqs, RDS ACKed, RPCs dial 18001 |
| 161,312 routes | 4,194,307 B (3 over) | **FAIL** — RDS never ACKed, 0 dials, `4194307 vs. 4194304` |
| 170k routes | 4,420,195 B | **FAIL** — RDS never ACKed, 0 dials, `4420195 vs. 4194304` ×3 |

Verify-twice (two independent saved runs per boundary leg, distinct SHAs):

- 161,311 run A (`pack_161311_client.log`): 8 ADS reqs, RDS ACKed, 4
  dials to 18001, maxrss 188,264 KiB. Run B (`pack_161311_client_run2.log`):
  8 ADS reqs, RDS ACKed, 4 dials, maxrss 221,868 KiB.
- 161,312 run A (`pack_161312_client.log`): 9 ADS reqs, RDS never ACKed,
  0 dials, `4194307 vs. 4194304` ×3, maxrss 38,128 KiB. Run B
  (`pack_161312_client_run2.log`): 11 ADS reqs, RDS never ACKed, 0 dials,
  `4194307 vs. 4194304` ×5, maxrss 38,756 KiB.
- Two earlier invocations in the same session agreed (161,311 ACK, 8 ADS
  reqs; 161,312 FAIL, `4194307 vs. 4194304` ×4) — their raw logs were
  overwritten by the driver's fixed filenames, so the numbers are quoted
  from the session record, not from files.

The 161,311 / 161,312 pair is the sharpest possible check: one route
(26 bytes) flips the outcome, and the trace line reports the exact
received length on both sides of the cap.

### Origin battery (L203, model `l203_model.py`, 44/44 PASS ×2)

| run | routes | DiscoveryResponse | result |
| --- | --- | --- | --- |
| 100k (L173) | 100,000 | ~2.6 MB | ACK ~1 s, RSS ~150 MB |
| 150k | 150,000 | ~3.9 MB | ACK, sub→RDS-ACK 1.67 s, RSS 211,676 KiB, RPCs dial 18001 |
| 170k | 170,000 | 4,420,195 B | **FAIL** — stream killed, re-subscribe loop, no CDS/EDS |
| 250k | 250,000 | 6,500,195 B | **FAIL** — same, `6500195 vs. 4194304` |
| 1M | 1,000,000 | 26,000,196 B | **FAIL** — same, `26000196 vs. 4194304`, 26/26 RPCs `DEADLINE_EXCEEDED`, RSS 37,748 KiB |

Failure mode, measured: 170k trace shows the exact error line 4× (one
per re-subscribe cycle); 9 ADS requests in 12 s, LDS+RDS pairs only, CDS
and EDS never subscribed. No crash, no OOM, no wedge beyond the retry
loop.

## Mechanism (all at HEAD `5bf167f6`, verified by `git show` this session)

1. The default is the generic RPC default, not an xDS choice.
   `include/grpc/impl/grpc_types.h:179-180`:
   `GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH (4 * 1024 * 1024)` = 4,194,304.
   (Its neighbour is instructive: `GRPC_DEFAULT_MAX_SEND_MESSAGE_LENGTH`
   is `-1`, unlimited — the send direction on the same ADS stream is
   already unlimited by default.)
2. The limit is read from channel args.
   `src/core/transport/message_size_service_config.cc:56-61`,
   `GetMaxRecvSizeFromChannelArgs`: `args.GetInt(
   GRPC_ARG_MAX_RECEIVE_MESSAGE_LENGTH).value_or(
   GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH)`; a value `< 0` returns
   `std::nullopt` (no limit). The per-call service-config path
   (`GetMaxRecvSizeFromCallContext`) can only tighten, never loosen, and
   ADS calls carry no service config.
3. The transport enforces it.
   `src/core/ext/transport/chttp2/transport/chttp2_transport.cc:866-867`:
   `t->max_recv_message_length = GetMaxRecvSizeFromChannelArgs(
   channel_args)`; `:2349-2350` copies it to each stream.
   `src/core/ext/transport/chttp2/transport/frame_data.cc:127-143`: when
   the message-size refactoring is enabled (it is in the 1.86.0 wheel —
   the live PoC produces this exact error), a message with `length >
   *s->max_recv_message_length` fails the whole stream with
   `RESOURCE_EXHAUSTED` (`"%s: Received message larger than max (%d vs.
   %u)"`, `message_size_limit_exceeded = true`). The oversized message is
   rejected before parsing — hence no OOM, and hence the silent retry
   loop: the stream dies, the client re-subscribes, the server re-sends
   the same bytes.
4. The ADS channel never sets the arg. `src/core/xds/grpc/
   xds_transport_factory_grpc.cc:59-75`, `CreateXdsChannel`, builds the
   channel from the factory args (unioned with `GRPC_ARG_CHILD_CHANNEL_ARGS`)
   with no max-receive setting; the factory ctor (`:154-164`) sets exactly
   one default on those args, `GRPC_ARG_KEEPALIVE_TIME_MS` (5 min).
   So the ADS channel silently inherits the 4 MiB generic default.
5. There is no production knob. In the global path,
   `src/core/xds/grpc/xds_client_grpc.cc:308`, the factory args are
   `ChannelArgs::FromC(g_channel_args)` — and `g_channel_args` (`:186`) is
   `nullptr` unless set by `SetXdsChannelArgsForTest` (`:454-457`). The
   data channel's own `grpc.max_receive_message_length` never reaches the
   ADS channel. The only escape hatch is the test-only pair
   `GRPC_ARG_TEST_ONLY_DO_NOT_USE_IN_PROD_XDS_BOOTSTRAP_CONFIG` (`:268-269`)
   with `GRPC_ARG_TEST_ONLY_DO_NOT_USE_IN_PROD_XDS_CLIENT_CHANNEL_ARGS`
   (`:275-276`).
6. Precedence is safe for a `SetIfUnset` default (verified at HEAD):
   `ChannelArgs::SetIfUnset` (`src/core/lib/channel/channel_args.h:509-513`)
   leaves an explicitly set value alone, and `UnionWith`
   (`src/core/lib/channel/channel_args.cc:327-346`) gives the receiver's
   values precedence — in `CreateXdsChannel`, child args win over factory
   args. So a default set in the factory ctor is honoured-iff-unset at
   every level: factory input, test-only args, and child args.

No cross-language precedent was found for the ADS-channel cap value
(web search for the grpc-go xDS client's `MaxRecvMsgSize` /
`MaxCallRecvMsgSize` returned no xDS-specific setting); the fix stands
on the C-core reasoning above alone, and says so.

## Fix

Full diff saved at `lanes/L203-pack/l203_fix.diff` (also reproduced
below). One file for the fix, one file for the regression test. No type,
API, or data-plane change; no behaviour change for any non-xDS channel.

### `src/core/xds/grpc/xds_transport_factory_grpc.cc` — do not apply the generic 4 MiB default to the ADS channel

In the `GrpcXdsTransportFactory` ctor, next to the existing
`KEEPALIVE_TIME_MS` default, set the ADS channel's max receive message
length to `-1` (unlimited) unless explicitly configured:

- `-1` is the documented "unlimited" sentinel for these limits
  (`grpc_types.h:176`: "Default send/receive message size limits in
  bytes. -1 for unlimited") and is exactly what
  `GetMaxRecvSizeFromChannelArgs` maps to "no limit" (`nullopt`).
- The xDS control plane is fully trusted: it already dictates all
  routing, TLS, and endpoint config, so a compromised control plane
  needs no giant message to harm clients. The aggregate config size is
  unbounded anyway (N resources × 4 MB), so a per-message cap bounds
  nothing in aggregate. Any finite cap would only move the cliff, not
  remove it.
- The send direction on the same stream already defaults to unlimited
  (`GRPC_DEFAULT_MAX_SEND_MESSAGE_LENGTH` = `-1`).
- The HTTP/2 transport still enforces per-frame limits (max frame size)
  and flow control; only the 4 MiB per-message cliff goes away.
- Explicit values still win: `SetIfUnset` honours a value set in the
  factory input or test-only channel args, and `GRPC_ARG_CHILD_CHANNEL_ARGS`
  wins over the factory default in `CreateXdsChannel` (see Mechanism §6).

If maintainers prefer a finite cap instead, it is a one-line change:
replace `-1` with e.g. `64 * 1024 * 1024`. The regression test passes
under either value (its ~5 MB response is under 64 MiB), so the test
does not lock in the choice. That fallback is recorded in Residuals.

### `test/cpp/end2end/xds/xds_routing_end2end_test.cc` — regression test

`LdsRdsTest.LargeRouteConfigurationOver4MibIsAccepted`, in the style of
the neighbouring `ChooseLastRoute` test: clone the default route 200,000
times with distinct prefixes, `SetRouteConfiguration`, `SendRpc`, then
assert the route-config response state is `ACKED`. Pre-fix the ADS
stream is killed and no ACK ever arrives (`response_state` stays
`nullopt`), so the test fails; post-fix it ACKs. Size estimate: the
Python-measured wire size is ~26 B/route at 8-char prefixes
(4,420,195 B at 170k routes); the test's shorter prefixes average
~25 B/route, so 200,000 routes give a ~5.0 MB `DiscoveryResponse` —
comfortably over the old cap (floor estimate at the shortest possible
prefix is ~21 B/route → ~4.2 MB, still over).

### Full diff

```diff
diff --git a/src/core/xds/grpc/xds_transport_factory_grpc.cc b/src/core/xds/grpc/xds_transport_factory_grpc.cc
--- a/src/core/xds/grpc/xds_transport_factory_grpc.cc
+++ b/src/core/xds/grpc/xds_transport_factory_grpc.cc
@@ -155,10 +155,21 @@ GrpcXdsTransportFactory::GrpcXdsTransportFactory(
     const ChannelArgs& args,
     RefCountedPtr<CertificateProviderStoreInterface> certificate_provider_store)
-    : args_(
-          args.Set(GRPC_ARG_KEEPALIVE_TIME_MS, Duration::Minutes(5).millis())),
+    : args_(args.Set(GRPC_ARG_KEEPALIVE_TIME_MS, Duration::Minutes(5).millis())
+                // The ADS channel talks to the trusted xDS control plane,
+                // which sends whole configuration resources. The generic
+                // 4 MiB per-message default would silently kill the stream
+                // when a single resource grows past it, and the client
+                // then retries forever without ever converging. Do not
+                // apply that default here: leave the receive limit unset
+                // (-1, unlimited), matching the send direction, which
+                // already defaults to unlimited. An explicitly configured
+                // value is still honoured (SetIfUnset), as is one supplied
+                // via GRPC_ARG_CHILD_CHANNEL_ARGS, which wins over these
+                // factory defaults in CreateXdsChannel.
+                .SetIfUnset(GRPC_ARG_MAX_RECEIVE_MESSAGE_LENGTH, -1)),
       certificate_provider_store_(std::move(certificate_provider_store)),
       interested_parties_(grpc_pollset_set_create()) {
   // Calling grpc_init to ensure gRPC does not shut down until the XdsClient is
   // destroyed.
   InitInternally();
 }
diff --git a/test/cpp/end2end/xds/xds_routing_end2end_test.cc b/test/cpp/end2end/xds/xds_routing_end2end_test.cc
--- a/test/cpp/end2end/xds/xds_routing_end2end_test.cc
+++ b/test/cpp/end2end/xds/xds_routing_end2end_test.cc
@@ -520,16 +520,38 @@ TEST_P(LdsRdsTest, ChooseLastRoute) {
   RouteConfiguration route_config = default_route_config_;
   *(route_config.mutable_virtual_hosts(0)->add_routes()) =
       route_config.virtual_hosts(0).routes(0);
   route_config.mutable_virtual_hosts(0)
       ->mutable_routes(0)
       ->mutable_route()
       ->mutable_cluster_header();
   SetRouteConfiguration(balancer_.get(), route_config);
   (void)SendRpc();
   auto response_state = RouteConfigurationResponseState(balancer_.get());
   ASSERT_TRUE(response_state.has_value());
   EXPECT_EQ(response_state->state, AdsServiceImpl::ResponseState::ACKED);
 }
+
+// Regression test for L203-C1: a single xDS resource larger than the 4 MiB
+// default receive limit used to kill the ADS stream (RESOURCE_EXHAUSTED:
+// "Received message larger than max (... vs. 4194304)"), and the client
+// retried forever without ever converging, so no CDS/EDS config was ever
+// obtained. The ADS channel must not apply the generic 4 MiB default (see
+// GrpcXdsTransportFactory). 200,000 cloned routes make the serialized
+// DiscoveryResponse ~5 MB, comfortably over the old cap.
+TEST_P(LdsRdsTest, LargeRouteConfigurationOver4MibIsAccepted) {
+  RouteConfiguration route_config = default_route_config_;
+  for (int i = 0; i < 200000; ++i) {
+    auto* route = route_config.mutable_virtual_hosts(0)->add_routes();
+    *route = route_config.virtual_hosts(0).routes(0);
+    route->mutable_match()->set_prefix(absl::StrCat("/p", i));
+  }
+  SetRouteConfiguration(balancer_.get(), route_config);
+  (void)SendRpc();
+  auto response_state = RouteConfigurationResponseState(balancer_.get());
+  ASSERT_TRUE(response_state.has_value())
+      << "timed out waiting for RDS ACK: the ADS stream never converged";
+  EXPECT_EQ(response_state->state, AdsServiceImpl::ResponseState::ACKED);
+}
 
 TEST_P(LdsRdsTest, NoMatchingRoute) {
   EdsResourceArgs args({{"locality0", {MakeNonExistentEndpoint()}}});
```

**Build status of this diff: NOT compiled or run in-sandbox.** No C++
build is available in this sandbox, so the diff is source-verified at
HEAD only: every removed/context line was verified verbatim against
`git show 5bf167f6:<path>`, the hunk counts were verified mechanically,
and `git apply --check` passes plus the diff applies cleanly against
pristine HEAD copies of both files (checked in `/tmp/l203-applycheck`,
throwaway copies). The six pinned source files are byte-identical
between the local checkout (`bf2b94b`) and target HEAD (`5bf167f6`),
verified by `git diff` (empty). CI must build it and run the tests below
before merge. This is stated plainly because an uncompiled diff in xDS
transport code must not be presented as tested.

API notes for the diff (all verified at HEAD): `GRPC_ARG_MAX_RECEIVE_MESSAGE_LENGTH`
is declared in `<grpc/impl/channel_arg_names.h>`, already included by
`xds_transport_factory_grpc.cc`; `ChannelArgs::SetIfUnset` exists at
`channel_args.h:509-513` and is used with an `int` value exactly as the
existing tests use `ChannelArgs().Set(GRPC_ARG_MAX_RECEIVE_MESSAGE_LENGTH,
kMessageSize)`; the test uses only helpers already present in
`xds_routing_end2end_test.cc` (`SetRouteConfiguration`, `SendRpc`,
`RouteConfigurationResponseState`, `default_route_config_`,
`absl::StrCat`, `mutable_match()->set_prefix(...)`).

## Tests

Existing coverage at HEAD: `test/core/xds/xds_transport_grpc_test.cc`
(606 lines) covers transport sharing, call orphaning, and the
`XdsTransportFactoryWrapper` — but never runs a live ADS server and has
no test of the factory's channel-arg defaults (the `KEEPALIVE_TIME_MS`
default is untested too). The new test above
(`LdsRdsTest.LargeRouteConfigurationOver4MibIsAccepted`) is the exact
regression test for this defect, in the file's existing style
(`TEST_P(LdsRdsTest, ...)`, `SetRouteConfiguration` + `SendRpc` +
`RouteConfigurationResponseState`, following `ChooseLastRoute`).
Discriminator: pre-fix the test FAILS — the stream is killed, no ACK
ever arrives, `response_state` is nullopt; post-fix it passes with the
route config ACKed and the RPC routed.

No C++ test was run in-sandbox for this pack (no build available). The
live Python legs in Reproduction are the verification of the defect; the
C++ regression test is part of the fix PR and must run in CI, together
with: `xds_routing_end2end_test` (full suite), `xds_transport_grpc_test`,
and the xDS end-to-end suites that exercise the ADS channel
(`xds_end2end_test`, `xds_cluster_end2end_test`).

## Dup screen

GitHub API search, run 2026-12-04 ~12:53–12:55 PKT, HTTP 200
throughout, via the search endpoint (search resource 10/10 remaining at
screen time; core resource was 0/60, reset 13:34:27 PKT — the screen
does not depend on the core budget, and no core call was made).
Queries against `repo:grpc/grpc`:

| Query | total_count | Hits and ruling |
| --- | --- | --- |
| `xds 4194304` | 3 | #39147 (closed, `Google::Cloud::CanceledError` after upgrade), #32172 (closed, custom CA + HTTP proxy), #23103 (closed, hpack-size test flake) — keyword noise, all ruled out. |
| `Received message larger than max xds` | 2 | #23313 (closed PR, Keepalive Throttling), #24354 (closed PR, xDS Client-Side Fault Injection) — keyword matches, neither about a size cap on xDS resources. Ruled out. |
| `max_receive_message_length xds` | 0 | — |
| `ADS stream large resource xds` | 2 | #25038 (closed PR, CSDS implementation), #24354 (see above). Ruled out. |
| `xds resource larger than 4MB` | 0 | — |
| `DiscoveryResponse too large xds client` | 0 | — |
| `type:pr xds max receive message length` | 1 | #24354 (see above). Ruled out. |
| `type:pr xds large resource` | 28 | Top 10 shown: #43742 (open, "[xDS] Add xDS CelProgram and CelStringExtractor"), #42751 (closed, Ext Proc filter), #43202 (closed, CSDS memory leak), #42320 (closed, WRR pick_first), #39877 (closed, Matcher API), #35855 (closed, zlib bump), #25321 (closed, xDS status notifier), #24834 (closed, SANs matching), #24956 (closed, ServerConfigFetcher), #28315 (closed, interop cleanup script) — keyword noise, all ruled out. |

**Screen CLEAN — no duplicate issue or open fix PR for this defect.**

Own-12 check (verified via API `repo:grpc/grpc author:Subhan1794
type:pr`, `total_count: 12`, all open): #44083 (PH2 max header list
size), #44084 (PH2 max recv message length — the PH2 transport's inbound
assembly, NOT the ADS channel; different fix site), #44087 (RLS targets),
#44088 (grpclb serverlist), #44089 (SRV authority), #44090
(host/:authority), #44091 (ORCA weights), #44092 (header count), #44093
(inet_aton), #44094 (channelz secret), #44095 (token redaction), #44096
(JWT issuer). None matches an xDS ADS-channel size-cap defect.

## Evidence

- Pack re-run (this session): `lanes/L203-pack/l203_pack_rerun.py`
  `ca984f6e977d27b67c8d0d9f53fd0d86f30ac10774205120d3c07d72f1850850`
  + logs `lanes/L203-pack/pack_150k_client.log`
  `e23a8d07cbb30c7ca2028746575f9b3c8ff2d63804850a62478736ea095eb7ae`
  · `pack_170k_client.log`
  `f9bc0c22bb56f56d137db6f2cc3c3ac25eee8e090b5a4efe2b5fcda61dc7009b`
  · `pack_161311_client.log`
  `514fbae809c645f7a9b232c72fa1c985513164dde28856431c81e874d568c704`
  · `pack_161311_client_run2.log`
  `1b177a03f74f679af354dd71bb92dc7d1b9659b7901cdc09b89093f80192ed09`
  · `pack_161312_client.log`
  `34d28de8bf8555e2582ff73c5ca212d11b0ca4727dd2909db4c5dcf0f2d0d3f1`
  · `pack_161312_client_run2.log`
  `c45f7f92c75022721dc1ad2be2e93bfdb702b66cceab953c20758fad3b4cf609`
  + ADS snapshots `pack_150k_ads.jsonl`
  `21d17541fe9a22bc77271237d3455a77d5dec5773e2427ca3b2f0e1e40f0677b`
  · `pack_170k_ads.jsonl`
  `d7b091dc35341e134bf1e7d991757447957951325e3bcf8d49464c0605c2c0f8`
  · `pack_161311_ads.jsonl`
  `d55091cb68938cc25060751bc03d5465dab36eb8f8e4ea005ed1dc16861bdc61`
  · `pack_161311_ads_run2.jsonl`
  `b651d0b0a3b3085137dfca4ceeefcd0c56539a3584ebeed38df9533d4a36e279`
  · `pack_161312_ads.jsonl`
  `12c5ec953e39613fc31568da7cae0a5e11f6cc6f1c93dd38edaae04077e34f30`
  · `pack_161312_ads_run2.jsonl`
  `42c1c499027ae21065fee8341b88ecdcb4f75455bc1c60a6bc820293c13967eb`
  (boundary re-pinned in four separate invocations; two saved runs per
  boundary leg with distinct SHAs)
- Fix diff: `lanes/L203-pack/l203_fix.diff`
  `531a1c215033501b70fbe77cdf38df35a3ef524a43fd5c19062e7c34a79642b8`
  (`git apply --check` PASS; applies cleanly against pristine HEAD
  copies of both files)
- Dup screen: `lanes/L203-pack/l203_dup_screen.py`
  `1e769eb1cda60c0d5416bdc29e9ad81c188bc24cab078e5adac3411786865888`
  + log `lanes/L203-pack/l203_dup_screen.log`
  `8a50e4b4caac7c8e1c1c95d4cd6b635e5da24ac405996c80a4fb7e42d404e909`
  (8 queries + own-12, all HTTP 200)
- Notes: `lanes/L203-xds-9-NOTE.md` §L203-C1 (origin)
  `9e4da82f53ad3a18fbb3fe1f52fb91d1127e13f36ad24adc21d715653240be88`
  · model `lanes/L203/l203_model.py`
  `765ccddeda3d759883d5a79d459643a73a3f9f80c633c1521dad070093923672`
  (44/44 PASS ×2)
- Source pins (all `git show 5bf167f6:…`, HEAD verified live this session
  via `git ls-remote origin refs/heads/master` → `5bf167f6…`; local
  checkout is at `bf2b94b` but the target commit exists as a git object
  and all six pinned files are byte-identical between the two):
  `src/core/xds/grpc/xds_transport_factory_grpc.cc` :59-75
  (`CreateXdsChannel`), :154-164 (ctor); `src/core/xds/grpc/
  xds_client_grpc.cc` :186 (`g_channel_args`), :268-277 (test-only args),
  :308 (global path); `include/grpc/impl/grpc_types.h:179-180`
  (defaults); `src/core/transport/message_size_service_config.cc:56-61`;
  `src/core/ext/transport/chttp2/transport/chttp2_transport.cc:866-867,
  2349-2350`; `src/core/ext/transport/chttp2/transport/frame_data.cc:
  127-143`; `src/core/lib/channel/channel_args.h:509-513`
  (`SetIfUnset`); `src/core/lib/channel/channel_args.cc:327-346`
  (`UnionWith`); `test/cpp/end2end/xds/xds_routing_end2end_test.cc:519-532`
  (`ChooseLastRoute`), :457-461 (`LdsRdsTest` fixture).
- Tracker: GRPC.xlsx row 314 (L203-C1, Medium, Verified — live).
- No files were filed, pushed, or opened; nothing deleted; no crons
  created; no live/remote targets touched (loopback/UDS only). No
  execution-risk notice occurred during this pack build; the dwell
  fixture was not touched (dead, not restarted); `build-src-l448/` was
  not opened.

## Residuals

1. **CI build + test (blocks merge, not filing):** the fix diff is
   source-verified only — no C++ build exists in-sandbox. CI must build
   and run `xds_routing_end2end_test` (incl. the new
   `LargeRouteConfigurationOver4MibIsAccepted`), `xds_transport_grpc_test`,
   and the other xDS end-to-end suites. If CI shows the `-1` (unlimited)
   choice breaking a sentinel assumption anywhere, fall back to the
   finite cap (`64 * 1024 * 1024` in place of `-1`, one line) — do not
   reintroduce the 4 MiB default.
2. **Finite-cap alternative (maintainer's call):** if reviewers prefer a
   bound against a buggy control plane sending a multi-GB message, the
   one-line fallback is `64 * 1024 * 1024` (covers ~2.6M routes of the
   measured shape). The regression test passes under either value.
3. **Post-merge verification:** re-run the pack legs against a
   master-built core — 170k and 161,312 routes should ACK and RPCs
   should route to the backend; re-run the 150k leg as a control. The
   released grpcio wheel keeps showing the bug until a release picks the
   fix up.
4. **Surface the failure (follow-up, not this PR):** even with the cap
   removed, a stream killed for any reason still retries silently. The
   L203 note's second fix shape — surfacing an ADS failure as a
   persistent resolver error instead of a silent retry loop — is a
   separate, larger behavioural change; it is not attempted here.
5. **LRS shares the fix:** the LRS stream runs over the same shared ADS
   channel, so the same default covers it; no separate change is needed.
   No data-plane limit changes: the fix touches only the xDS control
   channel, never a data channel's `max_receive_message_length`.
6. **Test-size note:** the regression test's ~5 MB estimate rests on the
   Python-measured ~25–26 B/route; the C++ default route may carry
   slightly different fields, but the floor estimate (~21 B/route →
   ~4.2 MB at 200k routes) is still over the old cap. If CI ever shows
   the test passing pre-fix (i.e. the response came in under 4 MiB),
   bump the route count, do not weaken the assertion.

## Dup screen — UPDATE 2026-12-04 ~14:23 PKT (parent, fresh live GitHub API, immediately before filing)

- `xds_transport_factory_grpc MAX_RECEIVE_MESSAGE_LENGTH` → total 0.
- `LargeRouteConfiguration 4 MiB ADS` → total 1: #4 (closed, unrelated compile fix).
- `xDS resource larger than 4 MiB` → total 1: #4 (closed, unrelated).
- `GRPC_ARG_MAX_RECEIVE_MESSAGE_LENGTH xds` → total 1: #19734 (closed, unrelated channel-arg proposal).
- **Screen CLEAN — no duplicate issue or open fix PR. Filing as fix PR now.**
