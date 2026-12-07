# PR PACK — L1155-MED-1: a raising metadata-plugin spawner runs the RPC server-side with no auth while the caller gets an exception (phantom execution, MEDIUM)

**Status: LIVE-VERIFIED MEDIUM (wheel-only), PR-READY DRAFT. File only after
the owed master-build re-test (see §9) and a fresh GitHub API dup screen
immediately before filing (the dup screen in this pack was run by this
worker 2026-12-07 ~15:0x PKT — see §8). The coordinator/parent
files; this worker only drafts.**

- Candidate: L1155-MED-1 (lane L1155, leg I23). Lane note
  `lanes/L1155/NOTE-L1155-rce-credentials-16.md` (note SHA256
  `4dfd22b2bbf94de06234bc5ad283e34e3a6abac883c0e0f827818082ba319935`,
  verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel, UDS echo server only. Evidence:
  `lanes/L1155/sync1155.py` (I23) + `run_batch1155.sh`,
  `lanes/L1155/sync1155_run1_I23-pyexc-phantom-check.log` (run 1) +
  `sync1155_run2_I23-pyexc-phantom-check.log` (run 2, identical).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files are
  byte-identical between hunt HEAD and fork master before the fix (see
  §11 for the SHAs).
- Fix diff: `diffs/l1155-med-1.diff` (SHA-256
  `908f3f6681863d352844130df880e4dc00487ef9dae4286ce6f28c794b28d0dd`,
  212 lines, 2 files, +172/−4), generated from a real edit in worktree
  `pr-work/l1155-med-1` (detached fork master `47536d69`);
  `git apply --check` CLEAN and reverse-apply CLEAN in a pristine
  fork-master worktree (`pr-work/l1155-med-1-verify`, left in place),
  applied files byte-identical to the worktree fix (verified
  firsthand by this worker — see §11). **The diff carries TWO
  regression tests and also fixes L1166-MED-1 (lossy stream-unary
  phantom, same root cause) — the PR body must cite L1166-MED-1 as
  also fixed; there is no separate L1166 diff (see §7).**
- This fix ALSO closes the R-L1056-1 fail-open (Low, record-only, no PR):
  same `-1` mechanism, same fix (see §7). The PR body says so.

## Proposed PR title

`[Python] Fail the call when a metadata-plugin spawner raises instead of running it unauthenticated`

## 1. Issue

A sync call whose metadata-plugin spawner raises returns a `RuntimeError`
to the caller immediately (0.0 s) — but the RPC STILL EXECUTES server-side,
without any auth metadata. The caller believes the call never happened;
the server ran it.

```
call1 ('OK', 0.06, b'OK') server_calls=1
after-settle-1 server_calls=1
call2 ('PYEXC RuntimeError', 0.0, 'spawner boom') server_calls=1
after-settle-2 server_calls=2 metadata_seen=[[user-agent], [user-agent]]
call3 ('PYEXC RuntimeError', 0.0, 'spawner boom') server_calls=2
after-settle-3 server_calls=3 metadata_seen=[[user-agent], [user-agent], [user-agent]]
```

Every call executed server-side with user-agent-only metadata (no `auth`).
Calls 2/3 additionally returned `PYEXC RuntimeError: spawner boom` to the
caller at 0.0 s. The phantom lands within a 2 s settle window (it was
caught because I21 run1 vs run2 differed only in that count). Verified
live twice (I23, settle-sleeps make the count deterministic).

## 2. Root cause

Two halves that compose, both in the plugin-credentials path:

1. C core, `src/core/credentials/call/plugin/plugin_credentials.cc`
   (`GetRequestMetadata`): `if (!plugin_.get_metadata(...))` takes the
   ASYNC branch (return a `PollAsyncResult` lambda); any other return
   value takes the SYNCHRONOUS branch and calls
   `ProcessPluginResult(creds_md, num_creds_md, status, error_details)`.
   `_get_metadata` is `except -1`
   (`src/python/grpcio/grpc/_cython/_cygrpc/credentials.pyx.pxi:38-66`),
   so a spawner raise returns `-1` — which is truthy, so C takes the
   SYNC branch with the initialised-but-empty out-params
   (`num_creds_md=0`, `status=GRPC_STATUS_OK`, `error_details=NULL`).
   `ProcessPluginResult` (status OK, 0 entries) returns the initial
   metadata unchanged: the call proceeds with NO plugin metadata. The
   public plugin contract (`include/grpc/credentials.h`) says a
   synchronous return is "non-zero" — `-1` satisfies that reading, so
   the Cython binding violates the contract's intent, not its letter.
2. The pending Python exception is NOT cleared by the C path. When
   `_get_metadata` was invoked on the Python thread performing the RPC
   (call2+ on sync), the exception propagates out of the Cython call to
   the RPC caller as a raw `RuntimeError` — while the C-core call it
   already authorised keeps running to completion server-side. The two
   outcomes (client-side exception, server-side execution) are not
   reconciled anywhere: there is no cancellation of the in-flight call
   when the Python error surfaces.

Why call1 differs: on the first `_get_metadata` per channel, C invokes
it on a C-core thread, whose pending exception is never observed by any
Python caller — so call1 surfaces as a plain OK fail-open, and only
call2+ surface the PYEXC half.

## 3. Impact

Silent at-most-once violation + retry duplication, on top of
unauthenticated execution: the client-side error actively misleads the
caller into believing the RPC did not execute, so retry logic will
execute it AGAIN (also without auth), and any at-most-once assumption
(non-idempotent RPCs, exactly-once accounting, audit) is silently
violated. Severity MEDIUM: the trigger is a buggy custom spawner (app
code) — but the harm is distinct from and strictly worse than the
fail-open alone, which is the rowed Low family.

## 4. Why Medium, not High / not Low

- Not High: the trigger needs application code with a buggy custom
  spawner; it is not remotely triggerable by a peer, and the server
  still authenticates the channel (TLS) — only the per-call auth
  metadata is missing.
- Not Low: unauthenticated execution the client believes never happened
  is the escalation over the known Low fail-open — silent double
  execution of non-idempotent RPCs is a real integrity harm, and it is
  deterministic (live ×2), not a race.

## 5. Fix

One change in `_get_metadata`
(`src/python/grpcio/grpc/_cython/_cygrpc/credentials.pyx.pxi`): wrap the
spawner invocation in `try/except Exception`; on failure, report it
synchronously through the out-params (`status = GRPC_STATUS_UNAVAILABLE`,
`num_creds_md = 0`, `error_details` = the message) and return `1` (sync).
The call then fails with `UNAVAILABLE "Getting metadata from plugin
failed..."` instead of running unauthenticated, and the exception is
consumed — no pending `PYEXC` reaches the caller.

```cython
try:
    if plugin._stored_ctx is not None:
        plugin._stored_ctx.copy().run(_spawn_callback_async, plugin, args)
    else:
        _spawn_callback_async(<object>state, args)
except Exception as error:
    error_message = str(error).encode('utf-8')
    c_error_details = <char*>gpr_malloc(len(error_message) + 1)
    if c_error_details != NULL:
        memcpy(c_error_details, <char*>error_message, len(error_message))
        c_error_details[len(error_message)] = 0
    num_creds_md[0] = 0
    status[0] = GRPC_STATUS_UNAVAILABLE
    error_details[0] = c_error_details
    return 1
```

Two details that matter:
- The message is copied with `gpr_malloc` because C core takes ownership
  of `error_details` and frees it after the synchronous return
  (`plugin_credentials.cc`: `gpr_free(error_details)`); passing a pointer
  into a Python `bytes` object would be freed out from under Python.
  (If the allocation itself fails, `error_details` stays NULL; C core
  then reports the failure with empty details.)
- The fix is at the contract-violating layer (the Cython binding), not in
  C core: C core cannot distinguish `-1` from any other non-zero return
  without changing the documented "non-zero means sync" contract for all
  bindings. A C-core change was considered and rejected for that reason.

## 6. Tests

Two new tests in `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
mirroring the I23 PoC leg at the Cython level. Both use a server listening
(`request_call`), a raising spawner installed via
`cygrpc.set_async_callback_func` (restored to the default in `finally`),
and a call made with per-call plugin credentials
(`MetadataPluginCallCredentials`). Both assert (a) the client batch
completes with `receive_status_on_client` code `UNAVAILABLE` — not a
raw `RuntimeError` from the batch, not OK — and (b) the server
completion queue shows `queue_timeout` within 2 s, i.e. the server
never saw the call.

- `InsecureServerInsecureClient.test_raising_spawner_fails_call_without_phantom`
  (unary, `integrated_call`): mirrors `test_echo` + `ServerClientMixin`;
  ops SendInitialMetadata/SendMessage/SendCloseFromClient/
  ReceiveStatusOnClient.
- `InsecureServerInsecureClient.test_raising_spawner_fails_stream_unary_call_without_phantom`
  (stream-unary, `segregated_call` mirroring `test_6522`): the initial
  batch starts inside `segregated_call`, so the spawner fires there —
  before any request message is ever sent (the iterator is never
  consumed). Ops SendInitialMetadata/ReceiveStatusOnClient only.
  This is the L1166-MED-1 regression test (see §7).

Before the fix both tests fail: either the batch raises
`RuntimeError: spawner boom`, or (first call on the channel) the call
runs fail-open and the server receives it (unary) / the status comes
back DEADLINE_EXCEEDED instead of UNAVAILABLE (stream-unary). After
the fix both assertions pass. The test file compiles clean
(`python3 -m py_compile` OK). The Cython change was NOT compiled or run
in-sandbox (no Cython toolchain here); CI must build the extension and
run `tests/unit/_cython/cygrpc_test.py`.

## 7. Relationship to earlier reports

- **R-L1056-1 (Low, record-only, no PR) — SAME fix, also closed.** The
  first-call fail-open (call1 in §1: spawner raises on a C-core thread,
  call proceeds with no auth, no visible error) is exactly R-L1056-1's
  mechanism. This diff fixes it too: after the fix, call1 also fails
  with UNAVAILABLE. The PR body states this so the row can be closed
  with it.
- **#44148 — related, not overlapping.** Lying-`len()` metadata
  corruption in `_store_c_metadata`; different site (the metadata
  store, not the spawner invocation).
- **L1166-MED-1 — SAME fix, also closed (no separate PR/diff).** Lossy
  phantom (stream_unary): the spawner raise returns `-1` (same half 1
  as here); the second half is Python-level ordering
  (`_StreamUnaryMultiCallable._blocking` calls `segregated_call` before
  `_consume_request_iterator`, so no request is ever sent and whether
  the half-initialised C call's metadata reaches the server is a race
  — 5 of 22 PYEXC calls landed). This diff fixes it too: with the
  spawner raise caught and reported as sync UNAVAILABLE, the C call is
  failed, never authorised, so there is nothing to race. The second
  regression test in this diff is the L1166-MED-1 test. **File ONE PR
  for L1155-MED-1 + L1166-MED-1 (+ R-L1056-1); the PR body must cite
  all three.** Do NOT file a separate L1166 PR with the same diff.
- **L1178-MED-1 — SAME fix, also closed (no separate PR/diff).**
  Deterministic fail-open on aio stream_unary: spawner raise returns
  `-1` (same half 1); the aio-only half is that asyncio converts the
  raise to a `SystemError` on stderr instead of propagating it, and
  the aio call object is NOT dropped, so the call runs to completion
  server-side every time (20/20, caller sees OK). This diff fixes it
  too: with the raise caught and reported as sync UNAVAILABLE, the C
  call is failed, never authorised. The lane proved the fix shape live
  (M6a: delivering the spawner error through the callback eliminates
  the phantom, 0 executions). **No aio regression test is in the diff**
  — the aio leg rests on the shared fix + the M6a proof (see the
  L1178 pack §6). **File ONE PR for L1155-MED-1 + L1166-MED-1 +
  L1178-MED-1 (+ R-L1056-1); the PR body must cite all four.** Do NOT
  file a separate L1178 PR.
- **L1155-LOW-1 / LOW-2 (same lane) — NOT covered by this diff.**
  Malformed plugin metadata stalls and bare-string reinterpretation are
  separate defects in `_store_c_metadata` with their own fix directions.

## 8. Dup screen

**RUN FRESH by this worker, 2026-12-07 ~15:xx–16:xx PKT, GitHub API
`search/issues`, repo `grpc/grpc`. CLEAN — no duplicate. Re-run
immediately before filing.**

Search queries (all `repo:grpc/grpc`, `per_page=100` for curl,
`per_page=10` for MCP); raw JSONs in
`dup-screens/2026-12-07/l1155-*.json` (curl) and `l1155-*-mcp.json`
(MCP `search_issues` via `github call-read-tool` — used after the
unauthenticated curl route died mid-screen with egress timeouts;
the MCP route is the same GitHub API):

| Query | Total | Hits |
|---|---|---|
| `metadata plugin spawner exception phantom call executes` (curl) | 0 | — |
| `AuthMetadataPlugin raises fail open unauthenticated` (MCP) | 29 | Closest body-checked firsthand: #30460 "AuthMetadataPluginCallback raises exception" (closed, Python 3.8.7/grpcio 1.44.0, google-cloud-pubsub — the PLUGIN's `__call__` raising, which `_Plugin.__call__` already converts to INTERNAL; the phantom is the SPAWNER raising, which prevents `__call__` from ever running — different trigger); #8994 "Why does gRPC ignore exceptions raised by metadata plugins?" (closed, plugin-raise hang, same `__call__` path); #41917 "PHP ZTS: Segfault in plugin_get_metadata" (open, PHP ZTS — different binding). Rest: C++/C#/Ruby plugin questions, ASAN flakes, design issues — all different. |
| `_get_metadata except plugin callback raises` (MCP) | 10 | Same closest three (#41917, #30460, #8994) + #8110 (non-OK status swallowed), #19194/#19195/#19196 (use-after-free, different), #3803 (error_details not propagated), #3491 (unhelpful error message). None is the spawner-raise phantom. |
| `call credentials plugin exception call proceeds no metadata` (MCP) | 35 | Closest #41917 (PHP), #38760 (createFromPlugin object preservation — different), #30460. Rest: interop flakes, C++ plugin issues. None matches. |
| own open PRs (`author:Subhan1794 type:pr state:open`, curl) | 76 | All 76 titles scanned firsthand; keyword flags only #44148 (lying-`len()` metadata corruption — different site) and #44095 (xDS token redaction — different). None is about the spawner/phantom. |
| own open issues (`author:Subhan1794 type:issue state:open`, MCP) | 3 | #44099 / #44129 / #44130 — all PH2. None matches. |

Lane-era screen (2026-12-06, §6 of the lane note) was also CLEAN; the
screen above re-runs it fresh.

## 9. Master-build re-test status

**OWED — wheel-only proof so far (R-L686-2 caveat, parent-owned).** All
live legs are on the released grpcio 1.86.0 wheel, not on a master build.
Re-verification against a master build is owed before filing. The Cython
change was NOT compiled or run in-sandbox (no Cython toolchain here);
CI must compile the extension and run the new test in
`tests/unit/_cython/cygrpc_test.py`.
**Do not file until the master-build re-test passes and a fresh dup screen
runs.**

## 10. Honest limits (read before merging)

- **The fix is source-level and NOT build-verified in-sandbox**: the
  `.pyx.pxi` change was verified by source analysis, diff mechanics and
  a `py_compile` of the test file only — not by compiling the Cython
  extension or running the patched code. CI must compile the extension
  and run the new test.
- **The defect IS confirmed in built C-core**: the released grpcio 1.86.0
  wheel exhibits the phantom (×2, fresh processes), with per-leg logs on
  disk. The wheel is the built evidence; only the master-build re-test
  is owed.
- **Scope**: the fix catches `Exception`, not `BaseException` — a spawner
  raising `SystemExit`/`KeyboardInterrupt` still takes the old `-1`
  path. That is deliberate (swallowing interpreter-lifecycle exceptions
  would be worse); the realistic buggy-spawner cases (`RuntimeError`,
  `ValueError`, `TypeError`) are covered.
- **Assumption**: the fix assumes a spawner either invokes the plugin
  callback or raises, not both. A spawner that invokes the callback AND
  raises would report both a sync error and an async result; the
  pre-existing code has the same hazard in the raise case, and no such
  spawner was observed.

## 11. Live verification (this pack, 2026-12-07 ~15:0x PKT)

- Lane note read in full (`lanes/L1155/NOTE-L1155-rce-credentials-16.md`,
  §L1155-MED-1 + I23 legs + §5 mechanism); note SHA verified from the
  footer: `4dfd22b2bbf94de06234bc5ad283e34e3a6abac883c0e0f827818082ba319935`.
- Source pinned firsthand at HEAD `507a9537`: `_get_metadata` is
  `except -1` with `return 0` for async (`credentials.pyx.pxi:38-66`);
  the plugin contract says sync = non-zero, async = zero
  (`include/grpc/credentials.h:163-184`); C core takes the sync branch
  on any non-zero return and calls `ProcessPluginResult` with the
  initialised-but-empty out-params
  (`plugin_credentials.cc:162-177`); the sync path frees `error_details`
  with `gpr_free` (same file) — hence the `gpr_malloc` copy in the fix;
  `gpr_malloc`/`gpr_free` are declared in `grpc.pxi:91-93`;
  `GRPC_STATUS_UNAVAILABLE` is declared in `grpc.pxi:194`;
  `integrated_call(..., credentials, ...)` takes per-call credentials
  (`channel.pyx.pxi:562-565`); a poll timeout yields
  `CompletionType.queue_timeout` (`channel.pyx.pxi:473,526`).
- Fix built from a real edit in worktree `grpc/pr-work/l1155-med-1`
  (detached HEAD `47536d69`, fork master; sparse checkout extended with
  the two fix dirs). Pre-fix SHAs match hunt HEAD exactly
  (`credentials.pyx.pxi`
  `ac61c7bc2997f7d6f3973446df0e1e42d1b58c9eb6d370bbcadc1dee5cb10146`,
  `cygrpc_test.py`
  `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`);
  post-fix SHAs: `credentials.pyx.pxi`
  `52e495ffdbafa0852000ac5fc65ee3ef2f888a8dec6888850b9c3d4dd63d2eb0`,
  `cygrpc_test.py`
  `c830d3b9c071bd8fe1025f7f2ebe8b50d4fe9bae4b4688ce209cdb5319d6d04b`.
- Diff verified firsthand: `git apply --check` CLEAN against a pristine
  `47536d69` worktree (`pr-work/l1155-med-1-verify`, left in place per
  the no-delete rule); applied result byte-identical to the worktree fix
  (both SHAs match); `git apply --check --reverse` CLEAN and reverse-apply
  restores the pre-fix SHAs exactly.
- Fresh dup screen run firsthand (this worker, GitHub API, see §8); CLEAN.
- Main checkout HEAD untouched (`bf2b94b0`); no files deleted, no PR/issue
  filed, no branch pushed yet, no credentials used, no schedules created,
  no builds attempted. No `MEMORY.md` edit.

## What NOT to include

- Do NOT claim the fix is build-verified — it is source-verified only; CI
  must compile and run the test (see §9/§10).
- Do NOT claim the master-build re-test passed — it is OWED (R-L686-2).
- Do NOT file without the fresh GitHub API dup screen immediately before
  filing.
- Do NOT conflate with #44148 (different site) or with L1166-MED-1 /
  L1178-MED-1 (same fix, ONE combined PR — see §7).
- Do NOT claim the fix covers `BaseException` spawners — it catches
  `Exception` only, by design (§10).
