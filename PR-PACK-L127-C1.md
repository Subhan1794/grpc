# PR PACK — L127-C1: [xds] Fix client crash (SIGSEGV) on LoadStatsResponse without `load_reporting_interval`

**Status: VERIFIED HIGH — PR pack ready, parent files (fresh GitHub API dup screen DONE by parent 2026-12-04 ~12:31 PKT: 4 queries, all total 0 — CLEAN, see Dup screen update below).**
**Severity: High.** Remote client-process crash (SIGSEGV) from a control-plane message. No attacker-controlled endpoint data required.
**Target:** grpc/grpc, master HEAD `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f`.
**Files:** `src/core/xds/xds_client/lrs_client.cc` (fix site).

## Issue

`LrsClient::ParseLrsResponse` dereferences the result of
`envoy_service_load_stats_v3_LoadStatsResponse_load_reporting_interval()`
with no null check. The upb accessor returns NULL when field 2
(`load_reporting_interval`) is absent — and the field is **optional** in the
proto (`envoy/service/load_stats/v3/lrs.proto`: `google.protobuf.Duration
load_reporting_interval = 2;`). A `LoadStatsResponse` that omits it — e.g. a
2-byte message `{send_all_clusters: true}` — crashes every connected gRPC
client that has an `lrs_server` cluster.

Crash chain (all lines verified firsthand from HEAD-fetched source):

1. `src/core/xds/xds_client/lrs_client.cc:1269-1274` (`ParseLrsResponse`):
   ```cpp
   // Get the load report interval.
   const google_protobuf_Duration* load_reporting_interval_duration =
       envoy_service_load_stats_v3_LoadStatsResponse_load_reporting_interval(
           decoded_response);
   *load_reporting_interval = Duration::FromSecondsAndNanoseconds(
       google_protobuf_Duration_seconds(load_reporting_interval_duration),
       google_protobuf_Duration_nanos(load_reporting_interval_duration));
   ```
   No null check on `load_reporting_interval_duration`.
2. `lrs.upb.h:271-277`: the accessor returns `ret` from
   `_upb_Message_GetNonExtensionField` with `default_val = NULL` — NULL when
   field 2 is absent.
3. `duration.upb.h:70-77`: `google_protobuf_Duration_seconds(msg)` passes
   `msg` straight to `_upb_Message_GetNonExtensionField`, whose fast path
   reads via `(char*)msg + offset` (field 1, offset 16) — for msg=NULL that
   is a read at 0x10 → SIGSEGV.
4. The same file's own `mutable_` helper (`lrs.upb.h:349-350`) checks
   `if (sub == NULL)` — the codebase knows the accessor can return NULL;
   `ParseLrsResponse` just doesn't. Sibling guards exist elsewhere: grpclb
   checks its duration pointer for null; the cluster parser checks its
   duration fields.

The crash happens while COMPUTING the value, before the assign at
`lrs_client.cc:722` (`load_reporting_interval_ = new_load_reporting_interval`),
so no member default can save it.

## Impact

Client-process crash from a control-plane message. Any xDS deployment whose
LRS server omits the (optional) interval — or any compromised/misconfigured
control plane — kills every connected gRPC client that has an `lrs_server`
cluster. DoS via control plane. Only precondition: a CDS Cluster with
`lrs_server` (self). No backend RPCs needed, no attacker-controlled endpoint
data required.

## Reproduction (live, reproduced 3× — worker runs 1+2, coordinator re-run)

Fake ADS+LRS server on UDS (`unix:///tmp/l127-xds.sock`, hand-rolled protobuf
wire codec, proxy env vars unset), released grpcio 1.86.0 client
(`poc-venv`), loopback only. Server sends `LoadStatsResponse
{send_all_clusters: true}` with `load_reporting_interval` omitted (2 bytes).

- Run 1 (`lanes/L127/poc/run_lrs_omit2.log`): client exit **139** (128+11,
  SIGSEGV); bash: `Segmentation fault`. Last trace line before death:
  `lrs_client.cc:144 created locality stats ...`; server logged the
  `LoadStatsRequest`, response sent, client died ~ms later. All ADS resources
  ACKed first (LDS/RDS/CDS/EDS, EDS `127.0.0.1:18001`).
- Run 2 (`lanes/L127/poc/run_lrs_omit3.log`, fresh process, same scenario):
  exit **139** again, identical shape.
- Coordinator re-run (`lanes/L127/poc/coord-verify-client.log`, fresh server
  + fresh client, scenario `scenario-omit-coordverify.json`): exit **139**,
  bash: `Segmentation fault`, same last trace line
  (`lrs_client.cc:144 created locality stats`).
- Control A (`run_lrs_zero.log`, interval=0): exit **0**, no crash; the
  0→1000 ms clamp is live — the 2nd `LoadStatsRequest` arrived ~1.002 s after
  the 1st.
- Control B (`run_lrs_normal.log`, interval=5): exit **0**, no crash.

Harness: `lanes/L127/poc/` (`wire.py`, `fake_xds.py`, `run_client.py`,
`bootstrap_uds.json`, scenario files). Server start:
`poc-venv/bin/python fake_xds.py /tmp/l127-xds.sock $PWD/scenario.json`
(kill by PID file — never `pkill -f fake_xds.py`, it self-matches).
Client env: `env -u http_proxy -u https_proxy -u HTTP_PROXY -u HTTPS_PROXY
GRPC_XDS_BOOTSTRAP=$PWD/bootstrap_uds.json GRPC_TRACE=xds_client`
(proxy vars MUST be unset or the xDS path never engages).

## Fix (minimal, one site)

In `ParseLrsResponse`, return an error when the accessor is NULL instead of
dereferencing it. The caller (`LrsCall::OnRecvMessage`,
`lrs_client.cc:673-682`) already handles a non-OK status — it logs the error
and returns, keeping the previous interval/timer — so no caller change is
needed. This mirrors the existing `decoded_response == nullptr` error return
in the same function.

```diff
   // Get the load report interval.
   const google_protobuf_Duration* load_reporting_interval_duration =
       envoy_service_load_stats_v3_LoadStatsResponse_load_reporting_interval(
           decoded_response);
+  if (load_reporting_interval_duration == nullptr) {
+    return absl::UnavailableError(
+        "LoadStatsResponse missing load_reporting_interval.");
+  }
   *load_reporting_interval = Duration::FromSecondsAndNanoseconds(
       google_protobuf_Duration_seconds(load_reporting_interval_duration),
       google_protobuf_Duration_nanos(load_reporting_interval_duration));
```

## Tests

Add a new LRS client test — `test/core/xds/lrs_client_test.cc` plus
`test/core/xds/lrs_client_test_peer.h` (following the established
`XdsClientTestPeer` pattern; no LRS client test suite exists at HEAD) —
covering `ParseLrsResponse` with an encoded `LoadStatsResponse` that sets
only `send_all_clusters=true` (field 4) and omits field 2: expect a non-OK
status (not a crash). Positive control: the same message with
`load_reporting_interval` set returns OK with the expected interval. The
fake-xDS harness in `lanes/L127/poc/` provides the live end-to-end form of
both cases (omit → exit 139 before the fix, exit 0 after; interval=0/5 →
exit 0).

## Dup screen

- GitHub API: **transport-blocked in-sandbox at pack time** — `curl` to
  `api.github.com/search/issues?q=repo:grpc/grpc+load_reporting_interval`
  returns an empty reply (same blockage L140 hit on all 6 queries +
  `/rate_limit`). **Parent ran the fresh screen (see update below).**
- Web search (coordinator, 2026-12-04): **negative** — no grpc/grpc issue or
  PR about this crash; hits are only proto docs, grpc-go LRS internals, and
  DeepWiki overviews. No known upstream report found.

## Evidence

- Note: `lanes/L127-xds-5-NOTE.md` SHA
  `55519475ccf6287135097f61faf5dd26149ec592a0df9bc743980782ecc3d013`
  (305 lines).
- Model: `lanes/L127/l127_model.py` SHA
  `550bd38c8b5b2e855986ac0b9ec511d6366c714b61422ccdc14d653377415e30` —
  **78/78 PASS, 0 FAIL** (coordinator re-ran, exit 0).
- Logs: `lanes/L127/poc/run_lrs_omit2.log`, `run_lrs_omit3.log`,
  `coord-verify-client.log` (coordinator re-run, exit 139),
  `run_lrs_zero.log`, `run_lrs_normal.log` (controls, exit 0),
  `coord-verify-server.log`, `scenario-omit-coordverify.json`.
- Sources (HEAD-fetched): `lanes/L127/src/lrs_client.cc`,
  `lanes/L127/src/upb/lrs.upb.h`, `lanes/L127/src/upb/duration.upb.h`.

## Residuals (not in this PR)

- R-L127-1: sweep other upb-duration consumers in `src/core/xds/xds_client/`
  for the same unguarded-accessor pattern (cluster parser + grpclb checked;
  rest not swept).
- R-L127-2: LRS `send_all_clusters=false` + named `clusters` list path not
  exercised live.
- R-L127-3: RLS `MetadataInterface::Lookup` case-sensitivity (fetch of
  `src/core/client_channel/lb_metadata.cc` timed out twice under proxy
  contention; call site `rls.cc:926`).
- R-L127-5: backend RPC flow still blocked in-sandbox (TCP loopback intercept,
  frame 101); live-backend candidates need a UDS backend or off-sandbox run.

## Dup screen — UPDATE 2026-12-04 ~11:5x PKT (coordinator, fresh live GitHub API)

- `GET /search/issues?q=repo:grpc/grpc+load_reporting_interval` → **total_count 0**.
- `GET /search/issues?q=repo:grpc/grpc+LoadStatsResponse+crash` → 1 hit: PR **#19394** "Use LRS to do client-side load reporting" (closed, merged true, 2019) — the original LRS feature PR, NOT a fix for this crash. Ruled out.
- `GET /search/issues?q=repo:grpc/grpc+LRS+SIGSEGV` → 1 hit: issue **#21693** "SEGV in //test/cpp/end2end:xds_end2end_test@poller=epollex" (closed, 2019) — a test crash, unrelated to LoadStatsResponse without load_reporting_interval. Ruled out.
- **Screen CLEAN — no duplicate issue or open fix PR. Parent may file immediately.** Rate limit at screen time: core 53/60 remaining.

## Dup screen — UPDATE 2026-12-04 ~12:31 PKT (parent, fresh live GitHub API, immediately before filing)

- `LrsClient ParseLrsResponse load_reporting_interval` → total 0.
- `LoadStatsResponse load_reporting_interval null` → total 0.
- `lrs_client SIGSEGV` → total 0.
- `LoadStatsResponse missing load_reporting_interval` → total 0.
- **Screen CLEAN — no duplicate issue or open fix PR. Filing now.**

## Path correction (parent, 2026-12-04 ~12:4x PKT)

- The pack originally cited `src/core/xds/grpc/lrs_client.cc` — that file does
  not exist at HEAD. The real file is `src/core/xds/xds_client/lrs_client.cc`
  (verified firsthand: the only `lrs_client.cc` in the tree, same line numbers
  1269–1274, same caller at line 673, same assign at line 722). The fix was
  applied to the real path; the pack text above is corrected.
- The pack originally said "add a case to the existing LRS client test suite"
  — no LRS client test suite exists at HEAD, so the PR creates a new
  `lrs_client_test.cc` + `lrs_client_test_peer.h` instead.
