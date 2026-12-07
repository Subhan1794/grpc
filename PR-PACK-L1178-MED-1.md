# PR PACK — L1178-MED-1: aio stream_unary spawner raise returns OK and always executes server-side without auth (deterministic fail-open, MEDIUM)

**Status: LIVE-VERIFIED MEDIUM (wheel-only), PR-READY AS A FOLD. No
separate diff — this finding is fixed by the same diff as L1155-MED-1
(`diffs/l1155-med-1.diff`, SHA-256
`908f3f6681863d352844130df880e4dc00487ef9dae4286ce6f28c794b28d0dd`,
212 lines, 2 files, +172/−4). File ONE PR for L1155-MED-1 +
L1166-MED-1 + L1178-MED-1 (+ R-L1056-1); the PR body must cite all
four. Do NOT file a separate L1178 PR. The master-build re-test is
still owed (see §9) and a fresh GitHub API dup screen must run
immediately before filing (§8).**

- Candidate: L1178-MED-1 (lane L1178, leg M4). Lane note
  `lanes/L1178/NOTE-L1178-rce-credentials-18.md` (note SHA256
  `029da75547f74298f3919d35dc4b1d0d826dcdf99e8e7b66c80c77b32499f3fa`,
  verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel, UDS echo server only. Evidence:
  `lanes/L1178/aio1178.py` (M4) + `run_batch1178.sh`,
  `lanes/L1178/aio1178_run{1,2}_M4*.log/.err` (run 1 + run 2).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`.
- Fix: the L1155-MED-1 diff (`diffs/l1155-med-1.diff`) — the fix is in
  `_get_metadata` (`src/python/grpcio/grpc/_cython/_cygrpc/credentials.pyx.pxi`),
  the shared spawner-dispatch boundary for sync and aio. No separate
  L1178 diff exists or is needed; the diff's two regression tests cover
  the sync unary and sync stream-unary shapes. **No aio regression test
  is in the diff** (see §6/§10) — the aio coverage rests on the shared
  fix plus the M6a live fix-shape proof (§4).

## Proposed PR title

`[Python] Fail the call when a metadata-plugin spawner raises instead of running it unauthenticated`

(Combined PR: L1155-MED-1 + L1166-MED-1 + L1178-MED-1 + R-L1056-1 —
see the L1155 pack for the full title/body.)

## 1. Issue

An aio `stream_unary` call whose metadata-plugin spawner raises returns
`OK` (success) to the awaiting caller at 0.01 s — and the RPC ALWAYS
executes server-side without auth: 20 of 20 PYEXC-equivalent calls
landed across run1+run2 (22 of 22 executions including the two
fail-open call1s), every landed call carrying user-agent-only metadata.
The request iterator was never pulled for any call. The only
client-side signal is a `SystemError` traceback on stderr — no
return-value check ever sees it.

```
M4 aio stream_unary phantom: 10/10 landed, all OK, final_server_calls=11 (run1)
M4 aio stream_unary phantom: 10/10 landed, all OK, final_server_calls=11 (run2)
Aggregate: 20/20 = 1.00
```

## 2. Root cause

Two halves:

1. The L1155-MED-1 half, unchanged: `_get_metadata` is `except -1`
   (`credentials.pyx.pxi:38-66`), so a spawner raise returns `-1`,
   which C core (`plugin_credentials.cc:162-177`, `GetRequestMetadata`)
   reads as a synchronous OK with zero metadata — the call is
   authorised with NO plugin metadata. The initial batch submitted at
   `segregated_call` for stream_unary is `(SendInitialMetadata,
   ReceiveMessage, ReceiveStatusOnClient)` + `(ReceiveInitialMetadata)`
   (`_channel.py:1002-1015`), so the initial metadata is already
   queued when the exception surfaces.
2. The aio-only half: in aio the spawner raise is raised inside the
   event-loop callback chain (`_get_metadata` →
   `_spawn_callback_async` → spawner), and asyncio converts it to a
   `SystemError` on stderr (`TaskStepMethWrapper returned a result
   with an exception set`) instead of propagating it to the awaiting
   caller. Crucially, unlike the sync `_StreamUnaryMultiCallable.
   _blocking` path — where the exception unwinds out of
   `segregated_call` and the Python-side call object is dropped,
   racing its cancellation against the initial-metadata flush
   (L1166-MED-1, lossy) — the aio call object is NOT dropped on this
   path: the call stays alive, its initial metadata flushes, and the
   RPC runs to completion server-side every time. The nondeterminism
   of L1166-MED-1 is therefore sync-path-specific; the aio path is
   deterministic fail-open.

## 3. Impact

The caller-visible signal is strictly weaker than both prior MEDs:
sync at least returns PYEXC (the caller knows something failed, even
if not whether it executed); aio returns OK, so a programmatic caller
has no signal at all that auth was skipped (only a stderr traceback,
which no return-value check ever sees). A server cannot distinguish a
phantom from a legitimately unauthenticated call (L1166 K9: phantom
rows and legit-unauth rows byte-identical in metadata, auth_context,
peer) — so no server-side detection or mitigation is possible; the
fix must be client-side. Severity MEDIUM: same trigger (a buggy
custom spawner) and same harm class as L1155/L1166, not remotely
triggerable by a peer, and the server still authenticates the channel
(TLS) — only the per-call auth metadata is missing.

## 4. Why this fix closes it (live fix-shape proof, M6a)

The lane proved the fix shape live (M6a, sync, both runs): delivering
the spawner error through the metadata callback instead of letting it
propagate ELIMINATES the phantom entirely — 3/3 calls fail loudly
with `UNAVAILABLE, 'Getting metadata from plugin failed with error:
spawner boom'` at 0.0–0.01 s, 0 server executions. The L1155 diff does
exactly this at the same boundary: `_get_metadata` catches the spawner
raise and reports it synchronously through the out-params (`status =
GRPC_STATUS_UNAVAILABLE`, `num_creds_md = 0`, `error_details` = the
message, `return 1`), so C core fails the call with UNAVAILABLE
instead of authorising it with empty metadata. The aio call object
stays alive but the call is failed — there is nothing to flush, no
phantom. The `-1`-as-sync-OK read is the whole story for the
silent-execution half. Eager-pull (M6b) is a dead end and is NOT part
of the fix: the raise happens inside `segregated_call` before any
consumption, so pulling first cannot help (4/40, same band).

Note: `_Plugin.__call__` (`_plugin_wrapping.py`) ALREADY converts a
plugin raise inside `__call__` into an INTERNAL error delivered
through the metadata callback — that is why only a *spawner* raise
(which prevents `_Plugin.__call__` from ever running) produces the
phantom. This fix extends that same delivery to the spawner level.

## 5. Relationship to earlier reports

- **L1155-MED-1 / L1166-MED-1 — same fix, one PR.** Sync unary
  (deterministic phantom, caller sees PYEXC) and sync stream_unary
  (lossy phantom, 5/22 landed, caller sees PYEXC) share the `-1`
  root cause. L1178-MED-1 is the aio stream_unary form: deterministic
  20/20, caller sees OK. Distinct observable on a distinct path, so
  it carries its own ID — but the fix is shared, so ONE PR.
- **L1166 folded its aio mirrors A1/A2 (unary_stream + per-call,
  fail-open OK) into the R-L1155-1 closure without separate IDs.**
  M4 is the same observable on stream_unary — the call type whose
  sync form is lossy — and the deterministic 20/20 rate plus the OK
  (success) signal to the caller is the new information that earns
  the separate ID. The lane's own handoff offers the fold; this pack
  takes it (same PR, separate row).
- **#44148 — related, not overlapping.** Lying-`len()` metadata
  corruption in `_store_c_metadata`; different site.
- **R-L1178-1 (residual, owed, NOT in this PR):** M3 per-call
  stream_unary 0/20 and M2a second-invocation 1/20 sit at the low end
  of the sync lossy band — re-run both at n≈100 to confirm or deny a
  genuinely lower landing rate for per-call creds / warm channels.
- **M1/M2/M3/M5 (race characterisation, no new ID):** the sync lossy
  rate spans 0.00–0.275 across variants around a ~0.17 pooled rate;
  no variant tested drives it to 0 or 1. Retry does NOT duplicate a
  landed phantom (M5: 4/40, same band; a landed phantom never
  produces a retryable status).

## 6. Tests

**No aio regression test is in the diff.** The diff's two regression
tests cover the sync unary (`integrated_call`) and sync stream-unary
(`segregated_call`) shapes of the shared `_get_metadata` fix. The aio
coverage rests on (a) the fix being in the shared spawner-dispatch
boundary used by both sync and aio, and (b) the M6a live fix-shape
proof (§4: delivering the spawner error through the callback
eliminates the phantom, 0 executions). An aio Cython-level regression
test is a follow-up, not a blocker: the aio test harness differs from
`cygrpc_test.py` and was not built in-sandbox. The PR body must state
this honestly. CI must build the extension and run
`tests/unit/_cython/cygrpc_test.py`.

## 7. Fix (shared with L1155-MED-1)

One change in `_get_metadata`
(`src/python/grpcio/grpc/_cython/_cygrpc/credentials.pyx.pxi`): wrap
the spawner invocation in `try/except Exception`; on failure, report
it synchronously through the out-params (`status =
GRPC_STATUS_UNAVAILABLE`, `num_creds_md = 0`, `error_details` = the
message copied with `gpr_malloc`) and `return 1` (sync). See the
L1155 pack §5 for the code and the two details that matter
(`gpr_malloc` copy because C core `gpr_free`s `error_details`;
fix at the contract-violating layer, not in C core). The diff is
`diffs/l1155-med-1.diff` (SHA-256
`908f3f6681863d352844130df880e4dc00487ef9dae4286ce6f28c794b28d0dd`,
212 lines, 2 files, +172/−4), verified firsthand on a pristine
fork-master tree (apply fwd/rev CLEAN, post-fix SHAs match — see the
L1155 pack §11).

## 8. Dup screen

**RUN FRESH by this worker, 2026-12-07 ~15:xx–16:xx PKT, GitHub API
`search/issues`, repo `grpc/grpc`. CLEAN — no duplicate. Re-run
immediately before filing.**

Search queries (all `repo:grpc/grpc`, `per_page=10`); raw JSONs in
`dup-screens/2026-12-07/l1178-*-mcp.json` (MCP `search_issues` via
`github call-read-tool` — the unauthenticated curl route died with
egress timeouts, so the screen ran over the MCP route, same GitHub
API):

| Query | Total | Hits |
|---|---|---|
| `aio stream_unary metadata plugin spawner exception fail open` | 7 | aio hangs/API questions (#28213 aio.server hangs, #21430/#20485 aio streaming API, #22391 aio double-free, #21953 metadata type, #9167 interop flake, #3491 unhelpful error message). None is the aio spawner fail-open. |
| `asyncio stream_unary call credentials plugin raises call executes` | 16 | Closest #28394 "asyncio streaming will be coredump" (open — a crash, not a deterministic fail-open returning OK); #33618 "Python insecure channel doesn't support call credentials" (feature gap); #42065 Ruby callback proc (different language). Rest: closed aio streaming errors, credential composition questions. None matches. |
| `aio metadata plugin spawner raises unauthenticated` | 19 | Same plugin-callback hits as the L1155 screen (#30460 plugin `__call__` raise, #8994-adjacent, #41917 PHP) + C++/C# plugin issues. None is the aio spawner fail-open. |
| own open PRs (`author:Subhan1794 type:pr state:open`) | 76 | Same fresh curl result as the L1155 screen (`l1155-own-prs.json`): all 76 titles scanned; only #44148 (lying-`len()` — different site) and #44095 (xDS redaction — different) flag the family keywords. None matches. (The MCP re-query of this filter returned the 3 open issues instead — the MCP filter is unreliable here; the curl cross-check stands.) |
| own open issues (`author:Subhan1794 type:issue state:open`) | 3 | #44099 / #44129 / #44130 — all PH2. None matches. |

Lane-era screen (2026-12-06, §6 of the lane note) was also CLEAN; the
screen above re-runs it fresh. The L1155 family screen
(`l1155-*.json` / `l1155-*-mcp.json`, same day) is also CLEAN and covers the shared root
cause.

## 9. Master-build re-test status

**OWED — wheel-only proof so far (R-L686-2 caveat, parent-owned).** All
live legs are on the released grpcio 1.86.0 wheel, not on a master build.
Re-verification against a master build is owed before filing. The Cython
change was NOT compiled or run in-sandbox (no Cython toolchain here);
CI must compile the extension and run the new tests in
`tests/unit/_cython/cygrpc_test.py`.
**Do not file until the master-build re-test passes and a fresh dup screen
runs.**

## 10. Honest limits (read before merging)

- **The fix is source-level and NOT build-verified in-sandbox**: the
  `.pyx.pxi` change was verified by source analysis, diff mechanics and
  a `py_compile` of the test file only — not by compiling the Cython
  extension or running the patched code. CI must compile the extension
  and run the new tests.
- **The defect IS confirmed in built C-core**: the released grpcio 1.86.0
  wheel exhibits the deterministic aio fail-open (20/20, two fresh
  processes), with per-leg logs on disk. The wheel is the built
  evidence; only the master-build re-test is owed.
- **No aio regression test in the diff** (§6): the aio leg is covered
  by the shared fix + the M6a live fix-shape proof, not by a test in
  the diff. Say so in the PR body.
- **Scope**: the fix catches `Exception`, not `BaseException` — a spawner
  raising `SystemExit`/`KeyboardInterrupt` still takes the old `-1`
  path. That is deliberate (swallowing interpreter-lifecycle exceptions
  would be worse); the realistic buggy-spawner cases (`RuntimeError`,
  `ValueError`, `TypeError`) are covered. (L1166 K7c/K7d show
  BaseExceptions do propagate on the sync path; the aio path converts
  them to `SystemError` on stderr either way.)
- **M4 stderr count caveat**: 10 `SystemError` blocks per run for 11
  calls (both runs, identical) — one call's spawner raise produces no
  stderr block; which call is not attributable from the logs. The
  finding does not depend on it: all 11 executions per run are
  confirmed server-side with user-agent-only metadata, and all 11
  awaited calls returned OK.

## 11. Live verification (this pack, 2026-12-07 ~15:xx PKT)

- Lane note read in full (`lanes/L1178/NOTE-L1178-rce-credentials-18.md`,
  §L1178-MED-1 + M4/M6a legs + §4 mechanism); note SHA verified from
  the footer: `029da75547f74298f3919d35dc4b1d0d826dcdf99e8e7b66c80c77b32499f3fa`.
- Source pinned firsthand at HEAD `507a9537`: `_get_metadata` is
  `except -1` (`credentials.pyx.pxi:38-66`); the plugin contract says
  sync = non-zero, async = zero (`include/grpc/credentials.h:163-184`);
  C core takes the sync branch on any non-zero return
  (`plugin_credentials.cc:162-177`); the stream_unary initial batch is
  `(SendInitialMetadata, ReceiveMessage, ReceiveStatusOnClient)` +
  `(ReceiveInitialMetadata)` (`_channel.py:1002-1015`).
- The shared fix was verified firsthand on a pristine fork-master
  tree (see the L1155 pack §11): apply fwd/rev CLEAN, post-fix SHAs
  match, tree clean after reverse.
- Fresh dup screen run firsthand (this worker, GitHub API, see §8); CLEAN.
- Main checkout HEAD untouched (`bf2b94b0`); no files deleted, no PR/issue
  filed, no branch pushed yet, no credentials used, no schedules created,
  no builds attempted. No `MEMORY.md` edit.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified only; CI
  must compile and run the tests (see §9/§10).
- Do NOT claim the master-build re-test passed — it is OWED (R-L686-2).
- Do NOT file without the fresh GitHub API dup screen immediately before
  filing.
- Do NOT file a separate L1178 PR — ONE PR with L1155-MED-1 +
  L1166-MED-1 (+ R-L1056-1), citing all of them.
- Do NOT claim an aio regression test is in the diff — there is none (§6).
- Do NOT claim the fix covers `BaseException` spawners — it catches
  `Exception` only, by design (§10).
- Do NOT conflate with #44148 (different site) or with R-L1178-1
  (residual, needs n≈100, not in this PR).
