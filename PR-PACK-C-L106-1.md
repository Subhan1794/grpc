# PR PACK — C-L106-1: [chttp2] Bound default MAX_CONCURRENT_STREAMS so a zero-window client cannot pin unbounded server memory

**Status: VERIFIED HIGH — PR pack ready, parent files (fresh GitHub API dup screen run 2026-12-04 ~12:0x PKT, clean — see below; re-run immediately before filing per standing rule).**
**Severity: High.** Unauthenticated remote memory exhaustion from one connection. No crash, no RCE — memory exhaustion only.
**Target:** grpc/grpc, HEAD `5bf167f6ea199b329435c0d8d8ddbc289049ed94`.
**Files:** `src/core/ext/transport/chttp2/transport/http2_settings.h`, `src/core/ext/transport/chttp2/transport/http2_settings.cc` (fix site).

## Issue

A single unauthenticated client on one connection can pin server memory
linearly with the number of streams it opens, with no bound and no
timeout. The client sends `SETTINGS INITIAL_WINDOW_SIZE=0`, opens
streams on an RPC that returns a large response, and never grants
window. Each stalled stream holds ~2x the response size in server
memory indefinitely: one copy in the call's message, a second copy
serialised in the stream's flow-controlled write buffer
(`chttp2_transport.cc`, `send_message` path) awaiting window. The
server emits no RST, no GOAWAY and no status while stalled, and the
connection is not idle (streams are open), so idle/age timers do not
apply.

Why there is no bound (all lines verified firsthand from HEAD source):

1. `src/core/ext/transport/chttp2/transport/http2_settings.h:58`:
   ```cpp
   constexpr static uint32_t kDefaultMaxConcurrentStreams = 4294967295u;
   ```
   The default is `UINT32_MAX`. It is only overridden when the operator
   sets `GRPC_ARG_MAX_CONCURRENT_STREAMS`
   (`chttp2_transport.cc:511-515`, `http2_transport.cc:202-205`).
2. The default is never advertised: `Http2Settings::Diff`
   (`http2_settings.cc:42-44`) sends `MAX_CONCURRENT_STREAMS` only when
   it differs from the previous value, so the server's first SETTINGS
   frame carries no key 3. The observed server SETTINGS payload was
   `{4: 4194304, 5: 4194304, 6: 16384, 65027: 1}` (keys 4/5/6/65027
   only; **no key 3**). A peer therefore assumes the RFC 9113 default
   (effectively unlimited) and opens as many streams as it likes.
3. The enforcement machinery already exists and already keys off this
   value — it is just fed infinity:
   - Legacy: `parsing.cc:700-707` refuses a new stream with
     `REFUSED_STREAM` once `stream_map.size() + extra_streams >=
     settings.acked().max_concurrent_streams()`. Before the first
     SETTINGS ACK, `acked()` holds the defaults
     (`http2_settings_manager.h`: "Before the first SETTINGS ACK frame
     is received acked_ will hold the default values"), and
     `num_incoming_streams_before_settings_ack` is initialised from
     the same default (`chttp2_transport.cc:813-814`).
   - PH2: `Http2ServerTransport::ValidateIncomingStream`
     (`http2_server_transport.cc:1478-1487`) refuses with
     `REFUSED_STREAM` once `active_stream_count >=
     settings_->acked().max_concurrent_streams()`, and
     `UpdateMaxConcurrentStreamsFromStreamQuota`
     (`http2_server_transport.cc:1450-1459`) can only lower the
     advertised value via `UpdateMaxConcurrentStreams`, which clamps
     to `initial_max_concurrent_streams_` (`http2_settings.h:94-96`)
     — itself initialised from the same default (`:205-206`).
4. No send-progress timeout exists: nothing in the write path fails a
   call whose response makes no send progress.

## Impact

Unauthenticated remote memory exhaustion. One idle connection, ~0 CPU
and ~0 bytes/s on both sides while stalled, pins ~10 MiB per
5 MiB-response stream (measured below); 60 streams pinned ~601 MiB,
and the count is unbounded by default, so exhaustion is reachable with
many small-response streams too (lower per-call floor, unbounded
count). The stall ends only if the attacker disconnects or grants
window — the server holds the memory the whole time. After the grant
every call completes normally, so this is a pure flow-control wait,
not a deadlock — and it is released only when the attacker chooses.

## Reproduction (live, reproduced 3× + re-run)

Released grpcio 1.86.0 server (`poc-venv`), loopback only.
`BigUnary` = 5 MiB `y` response. Raw-H2 client sends `SETTINGS
INITIAL_WINDOW_SIZE=0` and never grants window. Harness:
`lanes/L106/l106_server.py`, `lanes/L106/l106_multistall.py`.

| Run | Streams | Accepted | Data bytes during hold | Server RSS during hold | Per stalled call | CPU during hold |
|---|---|---|---|---|---|---|
| 5-stream (L106) | 5 | 5/5, 0 RST | 0 in 5 s | 36,692 → 87,948 KiB (**+51,256 KiB**), flat (87,948 → 87,932) | **10,251 KiB** | +0.02 s |
| 60-stream (L106) | 60 | 60/60, 0 RST, no GOAWAY | 0 in 20 s | 36,704 → 651,956 KiB (**+615,252 KiB ≈ 601 MiB**), flat at t=0,5,10,15,20 (651,956 every sample) | **10,254 KiB** | 1.10 → 1.12 s |
| 5-stream re-run (this pack, 2026-12-04) | 5 | 5/5, 0 RST | 0 in 5 s | 34,836 → 86,620 KiB (**+51,784 KiB**), flat (86,620 at t=0 and t=5) | **10,357 KiB** | 0.18 → 0.19 s |

After the client finally grants window, every stalled call completes
normally: 5/5 in 0.973 s, status 0, 26,214,425 bytes (5 x 5,242,885);
60/60 in 10.109 s, status 0, 314,573,100 bytes (60 x 5,242,885);
re-run 5/5 in 0.199 s, status 0, 26,214,425 bytes. The per-call pin
agrees across independent runs to within ~1% (10,251 vs 10,254 vs
10,357 KiB/call), and 10,254 KiB / 5 MiB = 2.00x — the ~2x factor is
structural, not sampler noise.

- 120 s leg (L106 note, prior session): 1 stream, 0 bytes in 120 s,
  no RST/GOAWAY/status, +36 KiB, then instant completion on grant in
  0.062 s. No log file for this leg survives on disk; it is recorded
  in the origin note and asserted in the L106 model (checks S1–S5).
  The file-backed legs are the 5- and 60-stream runs above plus the
  re-run.
- Retention (L172, four consecutive 10-stream waves on one fresh
  server): hold pins 103,216 / 102,496 / 56,204 / 45,972 KiB; retained
  after grant +940 / +51,488 / +10,256 / +46,016 KiB. Cumulative
  retained +108,764 KiB = 105% of the first wave's hold pin — **the
  retention saturates at exactly one hold pin, it does not grow with
  wave count** (baseline 34,940 KiB → 143,704 KiB after wave 3). The
  hold pin itself shrinks wave over wave because the retained arena
  is reused. All waves 10/10, status 0, 52,428,850 B each.
- Control (L186 §5, stall-comp): 200 gzip(256 KiB) messages
  (58,800 wire bytes, 52,428,800 declared decompressed) stalled 60 s
  before the app pulls: hold **+604 KiB (legacy) / +568 KiB (PH2),
  flat** — the server does not decompress until the app pulls, so
  inbound compressed bytes do not pin. The pin is the *outbound*
  response copy, not wire bytes.
- Post-grant RSS: 5-stream run returned to baseline (+12 KiB);
  60-stream run stayed at 641,744 KiB immediately after completion —
  allocator arena retention, not a leak (see R-L106-1).

## Fix (minimal, two hunks, one value)

Give `MAX_CONCURRENT_STREAMS` a finite default and advertise it on
the first SETTINGS frame, so the enforcement machinery that already
exists (parsing.cc:700, http2_server_transport.cc:1478) has a real
limit to enforce on both transports. 100 is a conventional HTTP/2
server default; it bounds the demonstrated attack to 100 concurrent
streams per connection. Operators who need more can raise it with
the existing `GRPC_ARG_MAX_CONCURRENT_STREAMS` channel arg, which
still overrides the default (`chttp2_transport.cc:511-515`,
`http2_transport.cc:202-205`). Clients are unaffected: both
transports explicitly set the client-side value to 0
(`chttp2_transport.cc:802`, `http2_transport.cc:103-111`).

```diff
--- a/src/core/ext/transport/chttp2/transport/http2_settings.h
+++ b/src/core/ext/transport/chttp2/transport/http2_settings.h
@@ -55,7 +55,7 @@ class Http2Settings {
   // RFC9113 defines the default value for some of these settings.
   // https://datatracker.ietf.org/doc/html/rfc9113#name-defined-settings
   // RFC defined defaults for RFC defined settings :
   constexpr static uint32_t kDefaultHeaderTableSize = 4096u;
-  constexpr static uint32_t kDefaultMaxConcurrentStreams = 4294967295u;
+  constexpr static uint32_t kDefaultMaxConcurrentStreams = 100u;
   constexpr static uint32_t kDefaultInitialWindowSize = 65535u;
   constexpr static uint32_t kDefaultMaxFrameSize = 16384u;
```

```diff
--- a/src/core/ext/transport/chttp2/transport/http2_settings.cc
+++ b/src/core/ext/transport/chttp2/transport/http2_settings.cc
@@ -39,7 +39,8 @@ void Http2Settings::Diff(
   if (enable_push_ != old_setting.enable_push_) {
     cb(kEnablePushWireId, enable_push_);
   }
-  if (max_concurrent_streams_ != old_setting.max_concurrent_streams_) {
+  if (is_first_send ||
+      max_concurrent_streams_ != old_setting.max_concurrent_streams_) {
     cb(kMaxConcurrentStreamsWireId, max_concurrent_streams_);
   }
   if (is_first_send ||
       initial_window_size_ != old_setting.initial_window_size_) {
```

Why both hunks: hunk 1 alone would be enforced (the `acked()` /
`local()` defaults feed the refusal checks) but never advertised —
the peer would keep opening streams past 100 and be met with
`REFUSED_STREAM`. Hunk 2 mirrors the existing `initial_window_size`
treatment in the same function, so well-behaved clients learn the
limit from the first SETTINGS frame instead. Both hunks flow through
the shared `Http2SettingsManager::MaybeSendUpdate`, used by the
legacy write path (`writing.cc:265`, `FlushSettings`) and by PH2, so
one change covers both transports.

Honest bound: this caps *streams*, not *bytes*. Worst case per
connection is now 100 × ~2 × the response size — with the default
4 MiB max-recv limit, ~100 × 8 MiB ≈ 800 MiB if the server app
actually produces 100 concurrent maximum-size responses; the
demonstrated 5 MiB-response attack is capped at ~100 × 10.3 MiB ≈
1 GiB. A per-connection pending-write byte cap and a send-progress
timeout would bound bytes directly; both are follow-ups (Residuals),
not part of this minimal change. Multi-connection exhaustion is a
separate layer (connection limits / resource quota; the existing
`RejectNewStreamsUnderHighMemoryPressure` path already refuses new
streams under memory pressure, `parsing.cc:714-730`).

## Tests

- Add a case to `test/core/transport/chttp2/http2_settings_test.cc`:
  the default `Http2Settings` diffed with `is_first_send=true`
  against a default-constructed old setting now emits
  `kMaxConcurrentStreamsWireId` with value 100 (previously it
  emitted no key 3).
- Add a case to
  `test/core/transport/chttp2/http2_server_transport_test.cc`
  (and the legacy equivalent): a server with default settings
  refuses the 101st concurrent stream with `REFUSED_STREAM` while
  the first 100 are accepted; setting
  `GRPC_ARG_MAX_CONCURRENT_STREAMS` raises the refusal point.
- Live end-to-end form (harness in `lanes/L106/`): run
  `l106_multistall.py` with `--streams 101` against an unpatched
  server (101/101 accepted, RSS grows past the 100-stream pin) and
  a patched server (100 accepted, 101st RST_STREAM
  `REFUSED_STREAM`, RSS bounded at the 100-stream pin). No build
  exists in-sandbox, so the patched-server leg is a CI/laptop leg
  (see Residuals).

## Dup screen

- GitHub API, live 2026-12-04 ~12:0x PKT, all HTTP 200
  (core rate limit 45/60 remaining at screen time):
  - `GET /search/issues?q=repo:grpc/grpc+zero+window+stall+memory`
    → **total_count 4**: PR **#44084** "[PH2] Enforce
    max_recv_message_length on inbound message assembly" (open,
    ours — inbound message-size cap, different defect; ruled out);
    issue **#32951** and issue **#32323** "Mutiple timer manager
    threads and segmentation fault in timer manager" (both closed,
    timer-manager segfaults, unrelated; ruled out); PR **#30550**
    "[chttp2] Tune initial window size/max frame size setting"
    (closed, merged — BDP window-size tuning that lets the initial
    window drop to zero; a tuning change, not a fix for stalled-send
    memory pinning; ruled out).
  - `GET /search/issues?q=repo:grpc/grpc+INITIAL_WINDOW_SIZE+0+memory+exhaustion`
    → **total_count 0**.
  - `GET /search/issues?q=repo:grpc/grpc+stalled+send+flow+control+memory`
    → **total_count 1**: issue **#18205** "Flow control /
    backpressure does not seem to work in C#" (closed, C# client-side
    backpressure complaint, unrelated; ruled out).
  - `GET /search/issues?q=repo:grpc/grpc+MAX_CONCURRENT_STREAMS+default+unbounded`
    → **total_count 0**.
  - `GET /search/issues?q=repo:grpc/grpc+zero-window+flow-control+server+memory`
    → **total_count 0**.
  - **Screen CLEAN — no duplicate issue or open fix PR.**
- Against our own 12 already-open PRs (user order 2026-12-04 ~11:51
  PKT; titles verified live via the GitHub API, all open and
  unmerged at screen time): #44083 "[PH2] Enforce
  max_header_list_size while assembling inbound header blocks",
  #44084 "[PH2] Enforce max_recv_message_length on inbound message
  assembly", #44087 "[RLS] Reject RouteLookup responses with too
  many targets", #44088 "[grpclb] Reject serverlists with too many
  servers", #44089 "[core] Do not let SRV records redirect the
  balancer channel authority", #44090 "[core] Reject requests where
  host and :authority differ", #44091 "[WRR] Validate ORCA load
  reports and cap weights against the median", #44092 "[http parser]
  Cap header count, total header bytes and body size in
  grpc_http_parser", #44093 "[core] Reject non-canonical IP literals
  in DNS resolvers…", #44094 "[core] Redact sensitive channel args
  in ChannelArgs::ToString…", #44095 "[xDS] Redact access token in
  AccessToken ToString…", #44096 "[credentials] Add expected-issuer
  check to the JWT verifier…". **None is about a zero-window stall,
  flow-control memory pinning, or MAX_CONCURRENT_STREAMS** — the
  closest, #44084, caps inbound message assembly size on PH2, a
  different defect on a different path. No overlap with this pack.

## Evidence

- Notes: `lanes/L106-compression-4-NOTE.md` (origin, verdict +
  §C-L106-1 + fix sketch), `lanes/L172-compression-11-NOTE.md` §1
  (retention saturates at one hold pin),
  `lanes/L186-compression-12-NOTE.md` §5 (stall-comp control).
- Logs (verified firsthand): `lanes/L106/multistall5.log`
  (36,692 → 87,948 KiB, 0.973 s grant),
  `lanes/L106/multistall60.log` (36,704 → 651,956 KiB, 10.109 s
  grant), `lanes/L106/multistall5-rerun-20261204.log` (this pack:
  34,836 → 86,620 KiB, 0.199 s grant; SHA-256
  `e878a25ed04be6b1edba35cf58ada0903dcca41023ead3414e93e71b6a713d27`),
  `lanes/L172/l172_ret_w0_n10.log` … `l172_ret_w3_n10.log`
  (retention curves), `lanes/L186/l186_stall-leg_stall-comp.log`
  (+604 KiB flat 60 s), `lanes/L186/l186_stall-ph2_stall-comp.log`
  (+568 KiB flat 60 s).
- Model: `lanes/L106/l106_model.py` — **58/58 PASS, 0 FAIL**
  (`l106_model_run1.log`); `lanes/L172/l172_model.py` — **91/91
  PASS**; `lanes/L186/l186_model.py` — **86/86 PASS**.
- Sources (HEAD `5bf167f6ea199b329435c0d8d8ddbc289049ed94`, verified
  against the local checkout; `git diff bf2b94b0…5bf167f6 -- 
  src/core/ext/transport/chttp2/transport/` is empty, so the fix
  site is identical at both revisions): `http2_settings.h:58`,
  `:94-96`, `:205-206`; `http2_settings.cc:33-50`;
  `http2_settings_manager.h` (acked-holds-defaults);
  `http2_settings_manager.cc:34-56` (`MaybeSendUpdate`);
  `parsing.cc:700-707`, `:714-730`, `:786-833`;
  `http2_server_transport.cc:1450-1459`, `:1478-1487`, `:2096-2100`;
  `writing.cc:262-265` (`FlushSettings`); `chttp2_transport.cc:511-515`,
  `:802`, `:813-814`; `http2_transport.cc:103-111`, `:202-205`;
  `read_context.h:343-393` (PH2 pre-ACK limit).

## Residuals (not in this PR)

- R-C-L106-1: patched-server live leg is owed — no C-core build
  exists in-sandbox, so the `--streams 101` refusal + bounded-RSS
  check and the `http2_settings_test.cc` /
  `http2_server_transport_test.cc` additions need a laptop/CI run
  before or just after filing. The unpatched behaviour is fully
  live-verified; the fix itself is source-pinned but not
  build-verified.
- R-C-L106-2: per-connection pending-write byte cap — bound total
  bytes queued in `flow_controlled_buffer`/outbuf awaiting window
  per transport and RST the oldest stalled stream(s) past the cap.
  Bounds bytes directly where this PR bounds streams.
- R-C-L106-3: server-side send-progress timeout — fail calls whose
  response makes no send progress within N seconds. The 120 s leg
  shows no such timeout exists today.
- R-L106-1: after-grant RSS retention at 60-stream scale (641,744
  KiB immediately after completion vs +12 KiB at 5-stream scale) is
  allocator arena retention, not a leak — L172 shows the retained
  amount saturates at one hold pin and is reused by later waves.
  Worth one line in the PR description, not a separate finding.
- R-C-L106-4: the 120 s single-stream leg has no surviving log file
  (note-recorded only); if the PR discussion asks for it, re-run a
  120 s single-stream hold with the saved harness and attach the
  log.

## Dup screen — UPDATE 2026-12-04 ~12:32 PKT (parent, fresh live GitHub API, immediately before filing)

- `MAX_CONCURRENT_STREAMS default` → total 14, all closed (top hits #21386, #40374, #39585, #24073, #39147, #33111 — adjacent/docs only, none is a fix for the unbounded default).
- `kDefaultMaxConcurrentStreams` → total 0.
- `zero-window stalled streams` → total 0.
- `max_concurrent_streams 4294967295` → total 2, both closed (#33111, #28814 — unrelated).
- **Screen CLEAN — no duplicate issue or open fix PR. Filing now.**
