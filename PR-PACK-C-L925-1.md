# PR PACK — C-L925-1: nested composite-filter ExecuteFilterAction (depth >= 2) segfaults the xDS client — reject nesting at parse time

**Status: LIVE-VERIFIED HIGH (experiment-gated), PR-READY. DO NOT FILE
FROM THIS PACK WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY
BEFORE FILING — a fresh dup screen WAS run for this pack (see "Dup
screen"), but it must be re-run immediately before filing in case
something lands upstream in the meantime. The coordinator/parent
files; this worker only drafts. No PR/issue filed, no branch pushed
yet, nothing deleted, no crons created.**

- Candidate: C-L925-1. Lane L925, note
  `lanes/L925/L925-rce-xds-parse-1-NOTE.md`, SHA-256
  `a34eb02fcaa72a9a6ea646dd80b081b877ac85de30f7e15d65bada6483eeddbc`
  (verified firsthand by the filing driver from the note footer).
  GRPC.xlsx row: C-L925-1 (High).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only, fake ADS
  server on `[::1]:0`, fake markers only. Evidence:
  `lanes/L925/poc/l925_server.py`, `lanes/L925/poc/l925_run.py`,
  `lanes/L925/logs/leg-COMP-NEST-*.json` + `*.clog` (incl. the
  LD_PRELOAD backtrace handler `poc/segv_bt.c` / `poc/segv_bt.so`).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fork master:
  `47536d69f6`. Both base files are byte-identical between hunt HEAD
  and fork master (verified firsthand via `git show` SHA-256 — see
  "Live verification"; the composite-filter source SHA also matches
  the lane note's pinned source SHA).
- Fix diff: `diffs/c-l925-1.diff` (SHA-256
  `ee3be6efbf5b7b6b041fe829a4fe3ebc11b0ff555beadcfab839bc843a99540c`,
  110 lines, 2 files, +77/−0), generated from a real edit in
  worktree `grpc/pr-work/c-l925-1` (detached HEAD `47536d69`, fork
  master); `git apply --check` CLEAN against a pristine `47536d69`
  worktree and the applied result is byte-identical to the worktree
  fix (verified firsthand by this worker); reverse-apply restores the
  pre-fix files exactly (verified firsthand).

## Proposed PR title

`[xds] Reject nested composite filters at parse time instead of segfaulting the client`

## Proposed PR body (paste-ready, professional)

### Issue

A nested composite filter — an `ExecuteFilterAction` whose
`typed_config` is itself a composite filter
(`envoy.extensions.common.matching.v3.ExtensionWithMatcher`) — makes
the xDS client process die with SIGSEGV (null function-pointer call,
RIP=0), triggered by a single hostile ADS Listener response. The
client ACKs the whole LDS→CDS→EDS chain first, then dies when the
RPC/filter stack is built. No NACK, no CHECK log, empty stderr — a
raw segfault.

### Reproduction (live, fake ADS server, released grpcio 1.86.0)

Listener → HCM `http_filters[0]` = composite filter whose `xds_matcher`
is a MatcherList with one FieldMatcher (predicate: `:path` exact
`"x"`; on_match.action = `ExecuteFilterAction` wrapping one inner
composite filter whose on_match.action is `SkipFilter`). That is all:
**one ExecuteFilterAction wrapping one inner composite filter**
(1,281-byte LDS response). The predicate does NOT match the RPC — the
crash happens at filter-stack construction, not at match time, so any
RPC attempt through the channel triggers it.

| Depth | Client rc | Outcome |
|---|---|---|
| 1 (Exec→Skip) | 0 | no crash |
| 2 | -11 (SIGSEGV) | **CRASH** |
| 3, 10, 25, 50, 100 | -11 | **CRASH** (each run) |
| 100 (re-run) | -11 | **CRASH (verify-twice)** |
| 2, instrumented ×3 | 139 (handler `_exit`) | `signal=11 fault_addr=(nil) rip=0x0` |

Fault signature (LD_PRELOAD backtrace handler, 3 instrumented runs):
`signal=11 fault_addr=(nil) rip=0x0` — a jump/call through a **null
function pointer** (RIP itself is 0; not a null data deref at a valid
instruction). Return address resolves to cygrpc.so file offset
`0x1a726a`, the instruction immediately after `call *%rax` at
`0x1a726a`: the code loads a function pointer from a slot and calls it
with **no null check on the loaded value**.

### Root cause

The nesting path has no depth limit and no null guard:

1. `XdsHttpCompositeFilterFactory::MergeConfigs`
   (`src/core/xds/grpc/xds_http_composite_filter.cc`): for each
   `ExecuteFilterAction` it recurses into
   `factory->MergeConfigs(...)` on the inner filter — for an inner
   composite filter this recurses.
2. `CompositeFilter::Init` (`src/core/filter/composite/composite_filter.cc`):
   for each `ExecuteFilterAction` it calls
   `factory->AddFilter(builder_wrapper, filter_config)` and
   `builder.Build(wrapped_destination())`. `Init` runs from the
   `CompositeFilter` constructor whenever the V3 stack is not in use —
   i.e. **during filter-chain construction**, so an inner composite
   filter's `Init` runs while the outer chain is still being built.

Each `ExecuteFilterAction` level is a fresh
`ExtensionWithMatcher_parse` with a fresh upb depth budget, so the
matcher-tree depth cap (16) cannot bound this recursion.

Why depth 2 crashes and depth 1 does not: at depth 1 the inner
composite's `Init` is a no-op (its matcher holds only `SkipFilter`,
so no `ExecuteFilterAction` is found and `Build` is never called).
At depth ≥ 2 the middle composite's `Init` *does* call
`builder.Build(wrapped_destination())` while being constructed inside
the outer `Build()`. Concretely, the inner composite is added to the
outer chain as an *interceptor* (`InterceptionChainBuilder::Add` takes
the interceptor overload for `V3InterceptorToV2Bridge` subclasses),
and `InterceptionChainBuilder::Build` walks the chain with
`previous = DownCast<Interceptor*>(previous->wrapped_destination_.get())`.
But a bridge interceptor's `wrapped_destination_` is pre-set by its
ctor to a `CallDestinationToNextV2Filter` — a call destination, not an
interceptor — so the walk reinterpret-casts it to `Interceptor*` and
calls through a null/garbage function pointer. (The faulting function
could not be named from the stripped wheel; the trigger, the
threshold, the fault signature and the post-ACK timing are proven —
see "Honest limits".)

### Impact

A client-process crash (SIGSEGV) from a single 1,281-byte hostile ADS
Listener response, after the config is ACKed as valid. Any RPC attempt
through the channel triggers it; the predicate does not even need to
match. The same shape also fires when the depth-2 leaf is a FAULT
filter, an RBAC filter, or a matcher-TREE with two
`ExecuteFilterAction` branches (breadth extension, live-verified x2
each).

### Why High, not Critical / not Medium

- Not Critical: the composite filter is registered only when the
  experiment `GRPC_EXPERIMENTAL_XDS_COMPOSITE_FILTER=1` is set
  (default off); default clients NACK the config instead of crashing
  (see "Gate" below). The trigger also needs a hostile (or
  compromised) control plane, not a peer.
- Not Medium: deterministic SIGSEGV on every run at depths 2–100, a
  null function-pointer call with no NACK and no log, from a single
  small ADS response. That is a memory-safety defect, not a
  robustness nit.

### Gate (honest limit — read this first)

The composite filter is registered only when the experiment
`GRPC_EXPERIMENTAL_XDS_COMPOSITE_FILTER=1` is set
(`xds_bootstrap_grpc_builder.cc:106`, `IsExperimentEnvVarEnabled`,
no default → off by default in 1.86.0). Default clients NACK the
config instead of crashing (`unsupported filter type`, clean NACK —
verified live, flag-off legs rc=0). The defect is in shipped code
behind an opt-in experiment flag. Severity is proposed HIGH with the
gate stated.

### Fix

A parse-time nesting cap in
`src/core/xds/grpc/xds_http_composite_filter.cc`
(`diffs/c-l925-1.diff`, 2 files, +77/−0): `ParseTopLevelConfig`
now rejects any composite filter nested inside another composite
filter with `"composite filters cannot be nested"`, so the resource
is NACKed instead of crashing the client. A composite filter wrapping
a concrete filter (the legitimate use — depth 1) is unaffected.

The cap is enforced with a thread-local nesting-depth counter
(`CompositeFilterParseDepthGuard`, RAII increment/decrement around
`ParseTopLevelConfig`): the recursion re-enters `ParseTopLevelConfig`
through the virtual `ParseAndCreateAction` / `ParseFilter` boundary,
so the depth cannot be threaded as a parameter, and the parse runs on
a single thread, so a thread-local counter measures exactly the
nesting depth; sequential (non-nested) filters see it back at 0. A
cap of 16 (like the matcher-tree cap) would NOT fix this bug — the
crash fires at depth 2 — so the cap is 1: composite-in-composite
serves no documented purpose.

```cpp
  // Reject nested composite filters: a composite filter inside another
  // composite filter segfaults the client when the filter chain is
  // built (see above), so the config is NACKed instead of crashing.
  CompositeFilterParseDepthGuard depth_guard;
  if (depth_guard.depth() > 1) {
    errors->AddError("composite filters cannot be nested");
    return nullptr;
  }
```

No behavior change for legitimate configs: depth-1 nesting (composite
wrapping a concrete filter) parses exactly as before.

### Tests

Regression test added in the same diff,
`test/core/xds/xds_http_filters_test.cc`
(`XdsCompositeFilterTest.ParseTopLevelConfigNestedCompositeRejected`):
builds an inner `ExtensionWithMatcher` (SkipFilter action) wrapped as
the `typed_config` of an outer `ExecuteFilterAction` and asserts the
parse is rejected (`errors_.ok()` false — the error is what NACKs the
resource). The test was NOT run in-sandbox (no build toolchain here —
see "Honest limits"); CI must build and run
`//test/core/xds:xds_http_filters_test`.

## Relationship to earlier reports

- **L173-C1 (Low, live-proven) — same file family, different defect.**
  Unknown `FractionalPercent` denominator in
  `ExecuteFilterAction.sample_percent` silently defaults to HUNDRED.
  Different fix site (`ParseFractionalPercent` vs nested-filter
  construction), different effect (silent mis-sampling vs process
  SIGSEGV). Not a duplicate.
- **#44183 (L1185-NEST-HF) — same area, different defect.** That PR
  caps the number of HTTP filters in a Listener; this one caps
  composite-filter nesting. Different sites, different triggers.

## Dup screen

**RUN FRESH by this worker, 2026-12-07 ~12:5x PKT, GitHub API
`search/issues`, repo `grpc/grpc`. CLEAN — no duplicate. Re-run
immediately before filing.**

Search queries (all `repo:grpc/grpc`, `per_page=100`); raw JSONs in
`dup-screens/2026-12-07/cl925-*.json`:

| Query | Total | Hits |
|---|---|---|
| `composite filter ExecuteFilterAction segfault` | 0 | — |
| `ExtensionWithMatcher nested composite crash` | 0 | — |
| `XdsHttpCompositeFilterFactory MergeConfigs null` | 1 | #41715 (ExtAuthz impl) |
| `composite filter nesting depth` | 2 | #44183 (ours), #13103 (Ruby) |
| own open PRs (`author:Subhan1794 type:pr state:open`) | 74 | all titles scanned |
| own open issues (`author:Subhan1794 type:issue state:open`) | 3 | #44099, #44129, #44130 |
| own grpc-node PRs | 6 | #3145–#3150 |

Closest hits, each read firsthand (title + body) and ruled
related-not-dup:

- **#44183** (open, ours) — caps the number of HTTP filters in a
  Listener. Same area (xDS Listener parsing), different defect and
  different fix site.
- **#41715** (open) — ExtAuthz client & server implementation. A
  feature request; nothing about composite filters or nesting.
- **#13103** (closed) — Ruby segfault querying Cloud Datastore.
  Unrelated language and surface.

Our own open PRs were enumerated and all titles scanned: #44183
caps HTTP-filter count per Listener; none touches composite-filter
nesting.


## Master-build re-test status

**OWED — wheel-only proof so far (R-L686-2 caveat, parent-owned).**
All crashes above are live on the released grpcio 1.86.0 wheel, not
on a master build. Re-verification against a master build is owed
before filing, same as the other filed families. The wheel is the
built C-core evidence for the defect; the source analysis (the
unbounded `MergeConfigs`/`Init` recursion at the two pinned sites,
confirmed byte-identical at hunt HEAD and fork master) explains it,
but the fix's live behavior on master is unverified until that
re-test runs — in particular, re-run COMP-NEST-2/10/100 against the
fix and expect a clean NACK. **Do not file until the master-build
re-test passes and a fresh dup screen runs.**

## Honest limits (read before merging)

- **The fix is source-level and NOT build-verified in-sandbox**: no
  build toolchain exists in this environment, so the C++ changes
  were verified by source analysis and diff mechanics only — not by
  compiling or running them. CI must build and run
  `//test/core/xds:xds_http_filters_test`
  (`ParseTopLevelConfigNestedCompositeRejected`).
- **The defect IS confirmed in built C-core**: the released grpcio
  1.86.0 wheel segfaults deterministically at depths 2–100 (8 crash
  runs + 3 instrumented runs), with the null-function-pointer fault
  signature and per-leg logs on disk. The wheel is the built
  evidence; only the master-build re-test is owed.
- **The faulting function is not named** (R-L925-1): the wheel is
  stripped, so the `call *%rax` site at cygrpc offset `0x1a726a`
  could not be named. The mechanism section above pins the
  defective code path (the `Build` walk's `DownCast` of a bridge's
  V2-bridge destination) from firsthand source analysis at HEAD,
  but a debug-build backtrace is still owed to confirm it.
- **The test's exact error field path is not asserted**: the test
  asserts `errors_.ok()` is false (the resource is NACKed), not the
  full field-scoped message, so it does not depend on the exact
  `ValidationErrors` field path.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified
  only; CI must build and run the test (see "Honest limits").
- Do NOT claim the master-build re-test passed — it is OWED
  (R-L686-2 / R-L925-2).
- Do NOT claim the faulting function is named — it is NOT (R-L925-1);
  the mechanism is source analysis, the crash is live-proven.
- Do NOT file without the fresh GitHub API dup screen immediately
  before filing.
- Do NOT conflate with L173-C1 (silent mis-sampling, different site)
  or #44183 (filter-count cap, different site).

## Live verification (this pack, 2026-12-07 ~12:4x PKT)

- Lane note read in full (`lanes/L925/L925-rce-xds-parse-1-NOTE.md`,
  §1 trigger/legs/fault signature/mechanism hypotheses + §2 negative
  results + residuals); note SHA verified from the footer:
  `a34eb02fcaa72a9a6ea646dd80b081b877ac85de30f7e15d65bada6483eeddbc`.
  Sheet row read firsthand (GRPC.xlsx, C-L925-1): trigger, threshold,
  gate, dup-screen note, breadth extension (FAULT/RBAC/tree leaves),
  and the r9 correction (only r10/r11 show `rip=0x0` explicitly).
- Source pinned firsthand at HEAD `507a9537`:
  `XdsHttpCompositeFilterFactory::MergeConfigs`
  (`xds_http_composite_filter.cc:275-318`), `CompositeFilter::Init`
  (`composite_filter.cc:101-158`, ctor calls `Init` when not V3
  stack), `InterceptionChainBuilder::Build` / `AddInterceptor`
  (`interception_chain.cc:100-160`, the `DownCast<Interceptor*>`
  walk), `V3InterceptorToV2Bridge` ctor
  (`promise_based_filter.h:1252-1262`, `wrapped_destination_ =
  MakeRefCounted<CallDestinationToNextV2Filter>()`), the `Add`
  overloads (`interception_chain.h:198-230`, interceptor vs
  stack-filter dispatch), `ParseXdsMatcherRecursive` depth cap 16
  (`xds_matcher_parse.cc:297-300`), `ExecuteFilterActionFactory::ParseFilter`
  → `factory->ParseTopLevelConfig` recursion
  (`xds_http_composite_filter.cc:157-182`), and the experiment gate
  (`xds_bootstrap_grpc_builder.cc:106`, cited from the lane note).
  `thread_local` has precedent in core (`timer_manager.cc:33`,
  `static thread_local bool g_timer_thread`).
- Overlap analysis firsthand: read `diffs/l965-c1.diff`,
  `diffs/l965-c2.diff`, `diffs/l965-c3.diff`, `diffs/l965-c4.diff`,
  `diffs/l965-c6.diff`, `diffs/l965-c7.diff`, `diffs/l947-c4.diff`
  hunk-by-hunk, and the L978-C1 pack. Result: L928-C1 covered by
  #44157, C3 by #44158, C6 by #44157, C8 by #44151, C9 by #44148 +
  #44161, C11 by the L978-C1 pack; still open and now packed: C2 +
  C10 (leftovers-B pack), C4-peer + C5 + C7-add_http2_port
  (leftovers-A pack). With this pack, all 11 L928 findings + C-L925-1
  are covered.
- Fix built from a real edit in worktree `grpc/pr-work/c-l925-1`
  (detached HEAD `47536d69`, fork master; sparse checkout extended
  with the two xDS dirs). Pre-fix SHAs match hunt HEAD exactly
  (xds_http_composite_filter.cc `69cf3844…` — also the lane note's
  pinned source SHA; xds_http_filters_test.cc `cc263889…`);
  post-fix SHAs: xds_http_composite_filter.cc
  `b377e312884ccb17dd455ceb3e634ab570718ad4031395c0ee8ea936f170501c`,
  xds_http_filters_test.cc
  `6b728cee2a6721a495c8ea8ae2af3989f6ccf6d26979e28f2b7b3eaf92001b7c`.
  No new headers (C++17, `thread_local` needs none); no new BUILD
  files (test goes in the existing `xds_http_filters_test` target);
  no unused named parameters.
- Diff verified firsthand: `git apply --check` CLEAN against a
  pristine `47536d69` worktree
  (`worktrees/c-l925-1-verify-parent`, left in place per the
  no-delete rule); applied result byte-identical to the worktree fix
  (both SHAs match); `git apply --check --reverse` CLEAN and
  reverse-apply restores the pre-fix SHAs exactly.
- Fresh dup screen run firsthand (this worker, GitHub API, see "Dup
  screen"); CLEAN.
- Main checkout HEAD untouched (`bf2b94b0`); no files deleted, no
  PR/issue filed, no branch pushed yet, no credentials used, no
  schedules created, no builds attempted. No `MEMORY.md` edit.
