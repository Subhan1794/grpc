# PR PACK — L1185-NEST-HF: Listener with >~14,100 HTTP filters → client SIGSEGV (stack overflow) at RPC time (HIGH)

**Status: LIVE-VERIFIED HIGH, PR-READY. The coordinator/parent files;
this worker only drafts. A fresh GitHub API dup screen was run by this
worker 2026-12-07 ~11:4x PKT (see §8) — a fresh screen is still owed
immediately before filing per the standing rule. The fix + test were
NOT compiled in-sandbox (no C++ core build exists here); CI must
compile and run the new test (see §6, §9).**

- Candidate: L1185-NEST-HF (lane L1185, leg NEST-HF). Lane note
  `lanes/L1185/NOTE-L1185-rce-xds-parse-13.md` §1 (note SHA256
  `4af4a462f92d19a5e4dbff42c7e5eaffecceabdc320ea66c94f92daef35a7c04`,
  verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel (Python client) against a
  local xDS control plane. Server builder:
  `lanes/L1185/poc/l1185_server.py:1686-1699` (NEST-HF-<n> is generic
  in n). Evidence: `lanes/L1185/logs/leg-NEST-HF-{5000,10000,12000,
  14000,14100,14200,14400,14500,14800,15000}-r1.json` +
  `leg-NEST-HF-{14000,14200,14500}-r2.json`, probes
  `HF20000-READY-30` / `HF20000-STACK64` (see §1, §4).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files are
  byte-identical between hunt HEAD and fork master before the fix (see
  §11 for the SHAs).
- Fix diff: `diffs/l1185-nest-hf.diff` (SHA-256
  `c493665ac8c8e9c5195567b9f83f76180154454845b2f80b561dd528d6553662`,
  83 lines, 2 files, +54/−0), generated from a real edit in worktree
  `pr-work/l1185-fix` (detached fork master `47536d69`);
  `git apply --check` CLEAN and reverse-apply CLEAN in a pristine
  fork-master worktree (`pr-work/l1185-verify`, left in place),
  applied files byte-identical to the worktree fix (verified
  firsthand by this worker — see §11).

## Proposed PR title

`[xds] Cap the number of HTTP filters in a Listener so a giant filter chain cannot overflow the client stack`

## 1. Issue

**DETERMINISTIC — not heap-reuse-dependent.** A Listener whose
HttpConnectionManager carries more than ~14,100 non-terminal `fault`
http_filters (each with an EMPTY typed_config) is fully accepted by
the xDS client — the whole LDS→CDS→EDS chain ACKs, no NACK, no
validation error — and then the client process SIGSEGVs (rc=-11)
when an RPC is attempted. No special configuration, no experimental
flag (flag OFF), no client user interaction.

| filters | rc | wall | peak RSS |
|---|---|---|---|
| 5,000 | 0 | 12.19 s | 47,048 KB |
| 10,000 | 0 | 14.84 s | 57,744 KB |
| 12,000 | 0 | 16.32 s | 61,564 KB |
| 14,000 | 0 (r1+r2) | 15.41 / 14.20 s | 67,684 / 61,208 KB |
| 14,100 | 0 | 13.69 s | 59,180 KB |
| 14,200 | **-11 (r1+r2)** | 4.40 / 6.56 s | 66,744 / 57,368 KB |
| 14,400 | **-11** | 6.22 s | 49,920 KB |
| 14,500 | **-11 (r1+r2)** | 5.63 / 5.00 s | 51,520 / 53,248 KB |
| 14,800 | **-11** | 7.39 s | 56,804 KB |
| 15,000 | **-11** | 8.04 s | 65,100 KB |
| 20,000 | **-11 (batch E r1+r2, probe CORE)** | 5.88 / 8.03 / 7.58 s | 73,776 / 64,300 / 37,204 KB |

Phase discriminator (probe `HF20000-READY-30`): a client that
triggers full xDS resolution (full LDS→CDS→EDS exchange, 1,769,394-
byte Listener parsed and ACKed) but issues NO RPC survives 30 s,
rc=0, RSS 57,324 KB. The crash is NOT at parse/config time — it
happens only when an RPC is attempted (filter-chain instantiation
for the call).

Stack-overflow proof (probe `HF20000-STACK64`,
`L1185_STACK_MB=64`): with a 64 MB stack, NEST-HF-20000 SURVIVES —
rc=0, RPC fails cleanly UNAVAILABLE (dead EDS backend), wall
38.7 s, peak RSS 69,208 KB. Same binary, same config, only the
stack limit changed. The per-RPC filter-chain work stacks frames
proportional to the filter count and exhausts the default 8 MB
main-thread stack at ~14,150 filters. No gdb and no core dumps
exist in this sandbox (`gdb` absent; core hard limit is 0 and
cannot be raised), so the exact crashing frame is NOT pinned —
stated as stack overflow on the stack-size evidence, not on a
backtrace. The PR body must say so.

## 2. Root cause

No bound anywhere on the HTTP filter list. `HttpConnectionManagerParse`
(`src/core/xds/grpc/xds_listener_parser.cc`, http_filters block
~:249-344 at HEAD `507a9537`) parses every `http_filters` entry the
Listener carries into `http_connection_manager.http_filters` with no
count limit, and validates only names (non-empty, unique), the
filter type (known, supported on client/server), and the
terminal-filter placement (last filter terminal, earlier ones not).
A 14,200-entry list passes every check and is ACKed.

At resolution time, `XdsResolver::RouteConfigData::BuildFilterChains`
(`src/core/resolver/xds/xds_resolver.cc:440-494`) builds a
`FilterChain` per route by iterating `hcm.http_filters` through
`RouteConfigFilterChainBuilder`, and the per-RPC chain
instantiation/call stacks frames proportional to the chain length
(proven by the stack-size evidence in §1: 8 MB crashes at 14,200,
64 MB survives 20,000). The trigger resource is fully VALID — no
validation error anywhere — which is why the client ACKs it and
then dies on the first RPC.

## 3. Impact

Deterministic client-process crash (SIGSEGV) from one
control-plane Listener; every RPC attempt after the config lands
crashes the process. Severity HIGH (reliable process crash / DoS),
not Critical: no memory corruption beyond the crash was
demonstrated, and the threat model is the trusted-control-plane
one (a misconfigured or malicious control plane), the same model
as C-L925-1 (also filed High). No data exposure, no RCE shown.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in
`~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`),
Python xDS client + local control-plane server
(`lanes/L1185/poc/l1185_server.py`, NEST-HF-<n> variant). Full
leg JSONs under `lanes/L1185/logs/` (see §1).

```sh
cd ~/workspace/bounty-grpc/lanes/L1185
V=~/workspace/bounty-grpc/poc-venv/bin/python
# server serves a Listener with N fault http_filters (empty config),
# client resolves the full chain and attempts one RPC:
$V poc_l1185.py NEST-HF-14200   # rc=-11 (r1+r2)
$V poc_l1185.py NEST-HF-14100   # rc=0
$V poc_l1185.py NEST-HF-20000   # rc=-11
L1185_STACK_MB=64 $V poc_l1185.py NEST-HF-20000   # rc=0, RPC UNAVAILABLE
```

Observed: deterministic SIGSEGV at ≥14,200 filters on the default
8 MB stack; survival at the same count with a 64 MB stack.

## 5. Fix

Minimal, in the Listener parser only — a count cap at parse time,
so an over-long filter list is rejected with a validation error
(LDS NACK) and the client never builds the giant chain. No chain-
construction rewrite, no API change, no new files. The same parse
function serves both client (`is_client=true`) and server
(`is_client=false`) listeners, so the cap protects both sides.

`src/core/xds/grpc/xds_listener_parser.cc` (constant :65-73
post-fix; check :327-332 post-fix):

```diff
 namespace grpc_core {
 
 namespace {
 
+// Maximum number of HTTP filters allowed in a single HttpConnectionManager.
+// Each filter in the chain adds stack frames when the filter chain is
+// instantiated for an RPC, so an unbounded filter list lets a control plane
+// crash the process with a stack overflow: a Listener with ~14,100 fault
+// filters segfaults a client using the default 8 MB stack (the crash goes
+// away with a 64 MB stack, and no RPC is needed for the config to be
+// accepted). Realistic configurations use a handful of filters; 100 leaves
+// ample headroom while staying far below the observed crash threshold.
+constexpr size_t kMaxHttpFilters = 100;
+
 struct FilterChain {
```

```diff
     }
+    if (http_connection_manager.http_filters.size() > kMaxHttpFilters) {
+      errors->AddError(absl::StrCat(
+          "too many HTTP filters: ",
+          http_connection_manager.http_filters.size(), " (max ",
+          kMaxHttpFilters, ")"));
+    }
     if (errors->size() == original_error_size &&
         http_connection_manager.http_filters.empty()) {
       errors->AddError("expected at least one HTTP filter");
```

Design points, all deliberate:

1. **Parse-time cap, not a chain-builder change.** The exact
   recursive frame is NOT pinned (no gdb in-sandbox, §1), so
   rewriting the chain construction would be speculative. The
   cap is a verifiable mitigation at the single choke point where
   the list enters the client: an over-long list is NACKed with
   a clear error (`too many HTTP filters: N (max 100)`) instead
   of being ACKed and crashing the first RPC. Precedent in-tree:
   `xds_lb_policy_registry.cc` caps LB-policy recursion at
   `kMaxRecursionDepth = 16` with a validation error the same
   way.
2. **Cap = 100.** Observed crash threshold is ~14,150 filters
   on an 8 MB stack (~570 stack bytes per filter); 100 filters
   costs ~57 KB worst case — safe even on small stacks — while
   real deployments use a handful of filters (router + a few).
   100 is 10x headroom over any realistic chain and ~140x below
   the observed crash threshold.
3. **Counts the parsed list, not the proto list.** Filters that
   fail parsing (unknown type, unsupported on this side) are
   dropped before the check, so only filters that would actually
   reach the chain count toward the cap. The check sits after the
   parse loop and before the terminal-filter check, in the same
   `.http_filters` validation scope, so the error renders as
   `...HttpConnectionManager].http_filters error:too many HTTP
   filters: N (max 100)` (see §6).
4. **No new includes.** `size_t` and `absl::StrCat` are already
   used in this file.
5. **Honest residual:** the cap bounds the flat filter list; it
   does NOT bound nesting depth inside a single composite filter
   — that is C-L925-1, a different trigger with its own fix (see
   §7). The PR body must not claim this fixes C-L925-1.

## 6. Tests

One regression test added in the diff (not run in-sandbox — no C++
core build exists here; CI must run it):

`test/core/xds/xds_listener_resource_type_test.cc`,
`TEST_P(HttpConnectionManagerTest, TooManyHttpFilters)` (:591-629
post-fix, inserted after `DuplicateHttpFilterName`):

- Builds an HCM with 101 non-terminal filters + 1 router filter
  (102 total): fault filters on the client parameterisation
  (`HTTPFault()`, client-only), RBAC filters on the server
  parameterisation (fault is client-only —
  `IsSupportedOnServers() == false` in
  `src/core/xds/grpc/xds_http_fault_filter.h:49`; RBAC is the
  server-side non-terminal filter the existing
  `TerminalFilterNotLast` test already uses). Router is last and
  terminal, so the ONLY validation error is the count error.
- Expects `kInvalidArgument` with the exact message
  `...HttpConnectionManager].http_filters error:too many HTTP
  filters: 102 (max 100)` (field path and message format derived
  firsthand from `src/core/util/validation_errors.cc`:
  single error renders `field:<path> error:<msg>`, wrapped as
  `<prefix>: [<errors>]` — the same construction the neighbouring
  `DuplicateHttpFilterName` / `EmptyHttpFilterName` tests assert).
- Without the fix this test FAILS (decode succeeds — the list is
  accepted); with the fix it passes. It runs under both
  parameterisations (client ApiListener + server Listener) via the
  existing `TEST_P` fixture.

What was checked in-sandbox (and what was not):

- The `.cc` fix uses only constructs already present in the same
  file (`size_t`, `absl::StrCat`, `errors->AddError` in a
  `ScopedField` block) and no new includes — but it was **not**
  compiled: no Bazel/C++ core build exists in this environment.
  CI must compile it.
- The new test was **not** executed (no built test binary). Its
  construction mirrors the neighbouring tests in the same file
  (same fixture, same `MakeListener` / `Decode` / `EXPECT_EQ`
  shape, fault/RBAC split copied from `TerminalFilterNotLast`);
  CI must validate it, including the exact expected message.
- No `clang-format` run was available; the diff follows the
  surrounding style (2-space indent, `StrCat` multi-line).

## 7. Relationship to earlier reports — what this does NOT cover

- **C-L925-1 (already-rowed High, NO PR yet — queue item 3).**
  Different trigger (nested composite `ExtensionWithMatcher`
  matcher tree, flag `GRPC_EXPERIMENTAL_XDS_COMPOSITE_FILTER=1`
  ON), different phase (parse-time, wall 0.3–0.8 s vs RPC-time,
  wall 4–8 s), different response to the flag (NEST-HF crashes
  with the flag OFF; COMP-NEST-2-OFF is a clean LDS NACK). A
  single composite filter with deep nesting is ONE entry in the
  flat list, so this count cap does NOT fix C-L925-1 — it needs
  its own fix (a nesting-depth cap in the composite-filter
  parser, same pattern as the LB-policy `kMaxRecursionDepth`).
  Do NOT claim otherwise in the PR body.
- **Open PR #44146** (RN-NUL cluster name, `[xds] Escape cluster
  names...`): different site (resolver service-config JSON), not
  this defect.
- **Open PR #44123** (ADS read re-arm): different site (ADS
  stream wedge), not this defect.
- **Open PR #44145** (NACK `error_detail` cap): a different cap
  (error payload size), not this defect.
- **Open PR #44102** (ADS 4 MiB receive limit): a different cap
  (transport receive size), not this defect.

## 8. Dup screen (this worker, fresh GitHub API, 2026-12-07 ~11:4x PKT)

Fresh `api.github.com/search/issues` queries run by this worker
this turn via direct curl (not MCP `search_issues` — its
`total_count` is UNRELIABLE per the 2026-12-06 lesson; the totals
below are the API's `total_count` as returned by curl, cross-checked
against the items actually returned). Raw JSON saved under
`dup-screens/2026-12-07/` (`l1185-q*.json`, `l1185-own-*.json`);
script `dup-screens/2026-12-07/l1185-dup-screen.py`, stdout log
`dup-screens/2026-12-07/l1185-stdout.log`. Verdict: **CLEAN for
this finding.**

- **Q1** (`repo:grpc/grpc http_filters crash segfault`): total
  **0**.
- **Q2** (`repo:grpc/grpc "http_filters" "stack overflow"`): total
  **0**.
- **Q3** (`repo:grpc/grpc xds fault filter crash client`): total
  **9**. All nine title-checked, all unrelated: #44115 (our own
  open PR, POINTER channel args — the search matched "filter"
  loosely), #42751/#42659 (ExtProc filter implementation, closed),
  #37969 (Windows fd check, closed), #32486 (WeightedTargetLb
  Pick crash, closed), #29343 (outlier detection, closed), #26537
  (old Python segfault, closed), #24354 (fault-injection support,
  closed), #25310 (HTTP filter support, closed). None is a filter-
  count/stack crash.
- **Q4** (`repo:grpc/grpc "too many" http_filters`): total **2**.
  Both closed feature issues, unrelated: #27388 (server-side http
  filter support), #24354 (client-side fault injection support).
- **Q5** (`repo:grpc/grpc http_filters limit maximum listener`):
  total **0** — no upstream cap discussion exists.
- **Own open PRs** (`repo:grpc/grpc author:Subhan1794 type:pr
  state:open`): total_count **72**, items returned **72**, all 72
  titles scanned this turn (plus the 6 grpc-node PRs, all
  scanned). None caps http_filters or touches the Listener
  parser's filter list. Closest are #44145 (NACK error_detail
  cap — different site), #44102 (ADS 4 MiB limit — different
  site), #44146/#44123 (different xDS sites, §7). No already-
  filed PR of ours covers this fix site.
- **Own open issues** (`repo:grpc/grpc author:Subhan1794
  type:issue state:open`): total_count **3**, items returned **3**
  — #44130, #44129, #44099, all PH2. None is this defect.
- Conclusion: no open upstream issue or PR matches a many-
  filter Listener crashing the client, and no already-filed PR
  of ours covers this fix site. A fresh dup screen is still owed
  immediately before filing (per standing rule).

## 9. Master-build re-test status — OWED (and infeasible in-sandbox)

- **OWED, not done.** All proof so far (lane NEST-HF legs ×2 per
  count, STACK64 probe) is on the released grpcio 1.86.0 wheel,
  not on a master build (wheel caveat R-L686-2, parent-owned).
  The 1.86.0 wheel's C++ core predates recent fixes, but the
  parser code path is unguarded at HEAD too (read firsthand from
  hunt HEAD `507a9537` and fork master `47536d69` — both changed
  files byte-identical between the two).
- A master-build re-test here means building the C++ core from
  source and driving the NEST-HF leg against it — there is no
  Bazel/C++ core build in this sandbox, so it cannot be run here.
  The regression test in §6 is the vehicle for that re-test once
  a master build exists (it must fail pre-fix and pass post-fix).
- If a master-build re-test does NOT crash pre-fix, that
  contradicts the HEAD source read and the wheel evidence and
  must be reported, not papered over.

## 10. What NOT to include

- Do NOT claim the exact crashing frame is known — it is NOT
  pinned (no gdb in-sandbox); the stack-overflow claim rests on
  the stack-size evidence (§1).
- Do NOT claim this fixes C-L925-1 — it does not (§7; nested
  composite filters are one flat-list entry).
- Do NOT claim a master-build re-test — none has been run (owed,
  §9).
- Do NOT claim the fix or the test was compiled/run — no C++
  core build exists in-sandbox; CI must validate both.
- Do NOT claim this worker re-ran the NEST-HF legs — the legs
  were not re-run here (logs + note re-confirmed firsthand from
  disk); the live proof is the lane's.
- Do NOT file C-L925-1's fix in this PR — separate defect,
  separate PR (queue item 3).

## 11. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L1185-NEST-HF.md` (this file).
- **Diff:** `diffs/l1185-nest-hf.diff` — 83 lines, 2 files, **+54/−0**,
  SHA256 `c493665ac8c8e9c5195567b9f83f76180154454845b2f80b561dd528d6553662`.
- **Files changed:**
  - `src/core/xds/grpc/xds_listener_parser.cc` (+16/−0; cap
    constant :65-73 post-fix, count check :327-332 post-fix) —
    fixed SHA256
    `29b0531e03752637371e4a2a33a97bf59894295dd40ba50f8c610e685d79e64e`
    (pre-fix `2bb887806daa89e652157a4d055341b145a09f39050e42a949fbdbf4111411db`).
  - `test/core/xds/xds_listener_resource_type_test.cc` (+38/−0;
    `TooManyHttpFilters` test :591-629 post-fix) — fixed SHA256
    `83cdcdef02e499a52c48a7bd5058af3fa7d0a3ebe08cd9e5b6e99f47658ef358`
    (pre-fix `c3fbe3e6d6e162941ce40bedf704c70fb75b49d9ef2526c8b32a1d4196f06753`).
- **Base identity:** both changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix (SHAs
  above match `git show <commit>:<path> | sha256sum` for both
  commits, run firsthand this turn).
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree `pr-work/l1185-verify`, left in place per the
  no-delete rule): `git apply --check` CLEAN; `git apply` OK and
  both resulting files BYTE-IDENTICAL to the fixed worktree files
  (post-fix SHAs match the fix worktree exactly); `git apply -R
  --check` CLEAN; reverse apply OK and the tree returned to clean
  (0 dirty files). The diff applies to hunt HEAD `507a9537` as
  well (changed files byte-identical between the two bases), but
  apply was verified against fork master only.
- **Worktree:** `pr-work/l1185-fix` (detached HEAD fork master
  `47536d69f6`, only the 2 fix files modified; sparse-checkout
  `src/core/xds/grpc`, `src/core/util`, `test/core/xds`).
- **Rebase risk:** none known. No open PR of ours touches
  `xds_listener_parser.cc` or the `TooManyHttpFilters` anchor in
  `xds_listener_resource_type_test.cc` (own-PRs title scan, §8;
  the nearest xDS PRs #44146/#44123/#44145/#44102 touch different
  files). If an upstream change lands in the http_filters block
  before this merges, the hunk re-anchors trivially (it sits
  between the parse loop and the "expected at least one" check).
- **Evidence re-confirmed firsthand this turn:** the lane note
  read in full (§1 threshold table, STACK64 probe, dup screen,
  C-L925-1 distinctness); the parse site read at HEAD
  (`HttpConnectionManagerParse`, http_filters block); the
  `BuildFilterChains` call site read in `xds_resolver.cc`; the
  fault-filter client-only flag read in
  `xds_http_fault_filter.h:49`; the `kMaxRecursionDepth = 16`
  precedent read in `xds_lb_policy_registry.cc:39-44`; the
  `ValidationErrors::message` format read in
  `validation_errors.cc:57-73`; the neighbouring tests
  (`DuplicateHttpFilterName`, `TerminalFilterNotLast`) read for
  the test construction.
- **Rules observed:** no PR/issue opened, pushed, or commented on;
  no `git push` of any kind; no crons/schedules; no files deleted
  (verify worktrees left in place); no credentials used; no live
  probe run by this worker; no `MEMORY.md` edit.
