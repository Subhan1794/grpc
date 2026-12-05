# PR PACK — L874-C1 + L880-C2 (combined): a forged `grpc_arg.type` aborts the client process in `ChannelArgs::Set` — one shared fix site closes both

**Status: LIVE-VERIFIED, PACK READY. Parent builds the diff and files the PR. DO NOT FILE before the master-build live re-verification passes (R-L874-1 / R-L880-1, R-L686-2) — both live legs ran on the released grpcio 1.86.0 wheel only. A FRESH GitHub API dup screen must be run immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidates: L874-C1 (lane L874, note `lanes/L874/L874-python-cygrpc-20-NOTE.md`, Findings row 1047, High) + L880-C2 (lane L880, note `lanes/L880/NOTE-L880-python-cygrpc-21.md`, Findings row 1050, High).
- Live verification (both lanes, released grpcio 1.86.0 wheel, loopback only, ptrace-pinned):
  - L874-C1 V1: a forged `grpc_channel_args` copy returning `num_args=3` over a 1-entry buffer — reached via `xds_client_channel_args` → `child_channel.args` on the noproxy xDS path, `FromC(child_args)` in the xDS transport factory (`xds_transport_factory_grpc.cc:70`) — aborts the client process, **rc=-6, no RESULT, x2 runs**, stderr `channel_args.cc:142] UNREACHABLE CODE: return ChannelArgs()` (1 occurrence per run), ptrace pin 10x `signal 6`.
  - L880-C2 U17/U18/U19: a directly forged `grpc_arg.type` field — type=3 (U17, copy-returned struct), type=0xFFFFFFFF (U18, same vehicle), type=3 in the struct passed directly as `xds_client_channel_args` (U19, first `FromC` at `xds_client_grpc.cc:277`) — aborts the client process, **rc=-6, no RESULT, x3 runs each**, stderr `channel_args.cc:142] UNREACHABLE CODE` (1 occurrence per run), ptrace pin 10x `signal 6`. **No overrun is involved** — the :142 abort is reachable by type alone.
  - Model checkers: L874 `check_l874.py` PASS=176 FAIL=0 x2 (coordinator re-ran firsthand, byte-identical); L880 `check_l880_new.py` PASS=176 FAIL=0 + `check_l880_u.py` PASS=210 FAIL=0, each x2 (coordinator re-ran both firsthand, byte-identical logs, md5 3008feb0 / b9ab89a1).
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are firsthand from `raw.githubusercontent.com/grpc/grpc/507a9537/...` at HEAD (coordinator, 2026-12-05).
- Diff: NOT built — the coordinator session cannot do git work (no git/build/import on the checkout). Parent builds the diff the same way as #44115/#44116 (implementation worker + parent verification: `git apply --check` forward + reverse, changed files byte-identical between hunt HEAD 507a9537 and fork master 47536d69).

## Proposed PR title

`[core] Add a default case to ChannelArgs::Set so a forged grpc_arg.type cannot abort the client`

## Shared fix-site evidence (one fix closes both — verified firsthand at HEAD)

`ChannelArgs::Set(grpc_arg)` (`src/core/lib/channel/channel_args.cc:130-143`) switches on `arg.type` with exactly three cases — `GRPC_ARG_INTEGER`, `GRPC_ARG_STRING`, `GRPC_ARG_POINTER` — and **no `default` case**. Any value outside those three falls through to `GPR_UNREACHABLE_CODE(return ChannelArgs());` at **line 142**, which aborts the process. The enum (`include/grpc/impl/grpc_types.h:75-81`) has only three values — `GRPC_ARG_STRING` (0), `GRPC_ARG_INTEGER` (1), `GRPC_ARG_POINTER` (2) — so `type=3` and `type=0xFFFFFFFF` are both out of range, and there is no other producer of an out-of-range type in core: the encoder only writes types 0/1/2 (L880 static sweep).

`ChannelArgs::FromC` (`channel_args.cc:145-153`) null-checks only the top pointer, then loops `i < args->num_args` calling `Set(args->args[i])`. It trusts the header count — it cannot know the true buffer size from the struct alone. That is the L874-C1 overrun vector: a copy function returning `num_args=3` over a 1-entry buffer makes `FromC` read two garbage entries past the 32-byte buffer, and a garbage entry whose `type` field is out of range hits the same `:142` abort. L880-C2 needs no overrun at all: the forged type sits in a real entry and reaches the same `Set` switch directly.

## Proposed PR body (paste-ready, professional)

### Issue

`ChannelArgs::Set(grpc_arg)` has no `default` case for its `type` switch, so any `grpc_arg` whose `type` field is outside `{STRING, INTEGER, POINTER}` aborts the client process via `GPR_UNREACHABLE_CODE` (`channel_args.cc:142`). The `type` field is attacker-controlled wherever channel args arrive from an untrusted producer — in particular, a Python caller passing a crafted nested channel-args struct to an xDS channel (the same capability as the L777-C1..C5 family). Two live triggers, one fix site:

- A directly forged type (`type=3` or `type=0xFFFFFFFF`) in a nested struct aborts the client process with no overrun involved.
- A copy function returning `num_args` larger than its entry buffer makes `FromC` read garbage entries past the buffer; a garbage entry with an out-of-range type aborts at the same line.

Observed, live, against the released client (loopback, crafted nested channel args to an xDS channel):

- Forged type, copy-returned struct (`type=3` and `type=0xFFFFFFFF`): process aborts, rc=-6, no result, 3/3 runs each; stderr carries exactly one `channel_args.cc:142] UNREACHABLE CODE` line per run; ptrace confirms signal 6 (10 pids).
- Forged type, struct passed directly as `xds_client_channel_args` (`type=3`, first `FromC` at `xds_client_grpc.cc:277`): same abort, 3/3 runs.
- Overrun copy (`num_args=3` over a 1-entry buffer, xDS transport factory `FromC` at `xds_transport_factory_grpc.cc:70`): process aborts, rc=-6, no result, 2/2 runs; same `:142` stderr line; ptrace confirms signal 6.

### Root cause

`Set` (`src/core/lib/channel/channel_args.cc:130-143`):

```cpp
ChannelArgs ChannelArgs::Set(grpc_arg arg) const {
  switch (arg.type) {
    case GRPC_ARG_INTEGER:
      return Set(arg.key, arg.value.integer);
    case GRPC_ARG_STRING:
      if (arg.value.string != nullptr) return Set(arg.key, arg.value.string);
      return Set(arg.key, "");
    case GRPC_ARG_POINTER:
      return Set(arg.key,
                 Pointer(arg.value.pointer.vtable->copy(arg.value.pointer.p),
                         arg.value.pointer.vtable));
  }
  GPR_UNREACHABLE_CODE(return ChannelArgs());
}
```

`FromC` (`:145-153`) loops `i < args->num_args` and calls `Set(args->args[i])` with no bound against the real buffer. The enum (`include/grpc/impl/grpc_types.h:75-81`) defines only `GRPC_ARG_STRING` (0), `GRPC_ARG_INTEGER` (1), `GRPC_ARG_POINTER` (2).

### Fix

Add a `default` case to `Set`'s switch that drops the entry (return the unmodified `ChannelArgs`, or return an empty `ChannelArgs` — matching the existing `return ChannelArgs()` shape) instead of reaching `GPR_UNREACHABLE_CODE`. This is a one-line-class change in `src/core/lib/channel/channel_args.cc` only.

**Scope of the fix, stated plainly.** The `default` case fully closes L880-C2 (the type is directly forged; `Set` is the only consumer of the `type` field, and dropping the entry is safe). It closes the `:142` abort mode of L874-C1. It does **not** by itself close the overrun's other death modes: a garbage entry whose `type` happens to be in range can still crash — via the `POINTER` path (`vtable->copy` on a garbage vtable; observed as a segfault at cygrpc `+0x440d89`, see below) or the `STRING` path (a garbage `char*` read). `FromC` cannot validate `num_args` against the true buffer size from the struct alone, so the overrun read itself needs the copy-return validation guard (L874-C5 / L868-C3 shape: validate each entry of the struct a copy returns, memoize against cycles, gate reads on `/proc/self/maps`) as defense in depth. That guard is a separate, larger change; this PR is the minimal core fix, and the residual is recorded here rather than hidden.

### Death-mode correction (L880-C1 — must be reflected in the PR description)

The L874-C1 V1 abort is **not** deterministic across heap states and shapes. Per-shape outcomes are identical across runs but vary by shape and consumer:

- SIGABRT via `:142`: V1, U3 (`num_args=5`), U4 (`num_args=10`), U7 (`num_args=3` + heap churn).
- SIGSEGV through a garbage vtable at cygrpc `+0x440d89`: U1 (`num_args=2`), U5 (`num_args=2`, benign entry 0), U6 (`num_args=3`, benign entry 0; pin `si_addr=0x1df4b21644120`), U8 (`num_args=2`, benign, churn).
- CLEAN PASS on the grpclb consumer: U14 (`num_args=2`, benign entry 0; rc=0, `RPCERR:UNAVAILABLE`, x3 runs); U9's overrun entries likewise passed `Set`, and that process died later on the already-known entry-0 `stats_plugins` deref (`si_addr=0xdeadbeef`, `rip_off=0x66ad47`, the L845 R34 site).

On the xDS transport-factory consumer the overrun kills the process in 7/7 shapes. Heap churn did not flip outcomes; the OOB dumps (`logs/oob_dump.txt` vs `oob_dump2.txt`, which differ run to run) show the garbage entry's `type` field taking values 1 (passes), 3 (aborts), and large ASCII garbage (aborts) depending on allocation history. Whether an attacker can heap-groom the OOB entry to a chosen type was not attempted (R-L880-2).

### Tests

Add to `test/core/channel/channel_args_test.cc` (exists at HEAD):

- `FromC` on a struct carrying a `type=3` entry returns without aborting, and the entry is absent from the result.
- `FromC` on a struct carrying a `type=0xFFFFFFFF` entry returns without aborting, and the entry is absent.
- `Set` called directly with an out-of-range type returns the unmodified `ChannelArgs`.
- Regression: the existing valid-type entries (INTEGER / STRING / POINTER) still round-trip unchanged.

The overrun shape (V1) cannot be a C++ unit test — it relies on heap layout past a 1-entry buffer. The wheel PoCs (V1 x2, U17/U18/U19 x3 each, with ptrace pins) are the regression evidence for that shape.

### Bounds (negatives — the fix must not break these)

- V2 (copy returns NULL): `RPCERR:UNAVAILABLE` x2 — `Set` stores `Pointer(NULL, vtable)` and the consumer treats the entry as absent; the `default` case does not touch this path.
- V3 (cycle: copy returns the struct itself): `RPCERR:UNAVAILABLE` x2 — no hang, no recursion; the transport factory `FromC`s the returned struct once.
- V4 (two child entries sharing one benign copy-return) and V5 (copy-NULL on the grpclb path): `RPCERR:UNAVAILABLE` x2 — aliasing alone is benign.

### Relationship to earlier reports

- **L777-C1..C5 family (same attacker capability):** a Python caller passing crafted channel args to an xDS channel. The L777 triggers forge *values* (NUL-byte keys, empty wrappers, nested structs); these two forge the *type field* / the *header count*. Same impact class (client-process abort / DoS), same filing route.
- **#44115 (L715-C1..C10, encoder-side guard):** does NOT cover this. The `#44115` guard rejects non-wrapper values for 9 POINTER keys at the Python encoder; the `Set` abort is C-core-side and is reachable via the copy-return path, which bypasses the encoder entirely (the copy returns a struct core `FromC`s directly).
- **L845 / L868 (FromC consumer enumeration + guard-shape matrix):** L874-C3 enumerates all 9 `FromC` call sites and 4 nested-struct consumers at HEAD — grpclb, RLS, xDS client `:277`/`:308`, transport factory `:70` — and all 4 were already covered; no new nested read was found. L874-C5's test-only Python shim proves the guard shape (layer A encoder + layer B recursive FromC/Set validation) stops every crash leg and passes every benign leg, with four pack-critical findings the implementation must honor if the validation guard is ever built in core: (a) the CARRIER vtable is not the gate for nested keys — validate the struct the copy RETURNS (call the copy, recurse on the return), while the vtable-in-core check applies only to non-nested pointer entries; (b) memoize (seen-set) — a naive inline-recursive guard loops on the V3 cycle; (c) never crash on hostile input — gate every read on `/proc/self/maps` readability before touching it, and check the copy-function target is mapped before calling it; (d) genuine-wrapper PASS legs for the 9 keys are NOT constructible from Python (only `SSLSessionCacheLRU` is a genuine object) — the positive control is that object.
- **L880-C4 (grpclb consumer, proven live):** `BuildBalancerChannelArgs` (`grpclb.cc:1352-1355`) DOES `FromC` the nested struct — the U9C marker control (copy writes a marker file) is rc=-11 x3 with the marker present after every run. The grpclb overrun entries passed `Set`; the death there is the entry-0 hostile `stats_plugins` deref, not the overrun.
- **L880-C5 (RLS consumer, proven wheel-untestable):** U10/U11/U13 are `RPCERR:INVALID_ARGUMENT` x3 and U10C is `MARKER:NO` with the marker file absent — the RLS LB policy is absent from the 1.86.0 wheel, `RlsLb` is never created, and the `RlsChannel` ctor `FromC` (`rls.cc:1567`) never runs. The master-build live leg is carried (R-L845-2).
- **L874-C2 / L880-C3 (not findings):** copy-NULL / cycle / shared-copy negatives (above); NULL-vtable re-probe U15/U16 (rc=-11 x3, U15 pin byte-for-byte the L868 R3 shape) is a re-confirmation, not a new finding.

## Dup screen (fresh, coordinator, GitHub API, 2026-12-05)

Script `dup_l874_l880.py` (run log `dup_l874_l880_run1.log` + `dup_l874_l880_retry.log`). Totals **15/0/0/10/1/0/0/0/3/0/0/9/0 — CLEAN**. No open issue or PR covers either finding; no own-PR overlap (Q6/Q7/Q8/Q13 all 0).

- Q1 `"UNREACHABLE CODE" ChannelArgs`: 15 — only #36927 [open] ("Detect channel deadlock", unrelated deadlock detection); the rest closed, none matching.
- Q2 `FromC num_args`: 0. Q3 `channel_args copy num_args`: 0. Q4 `GPR_UNREACHABLE_CODE`: 10 — all closed (iOS/Xcode compile warnings, #30791 stream-after-finish assert, #8945 malformed HTTP response, #15555 ObjC OOB, #19029 corrupted return — none a `Set` abort).
- Q5 `"child_channel.args"`: 1 — #7458 [closed] (docs). Q6/Q7/Q8 own PRs (`channel_args` / `FromC` / `num_args`): 0 each.
- Q9 `grpc_arg_type`: 3 — all closed, unrelated (#17224, #19461, #2461).
- Q10 `"ChannelArgs::Set"`: 0. Q11b `ChannelArgs Set switch default`: 0. (The first Q11 query, `"Set(grpc_arg"`, returned 422 invalid syntax — paren in the query — and was replaced by Q11b.)
- Q12 `forged channel args type`: 9 — all closed. Closest: #8694 [closed] ("Wrong-typed value of a channel argument gets silently ignored" — opposite behavior, silent ignore, different layer) and #16549 [closed] ("Eagerly type check channel args in Python" — a Python-side feature request; this fix is C-core-side). Neither is this abort.
- Q13 own PRs `grpc_arg`: 0.
- Rate-limit note: the first Q11–Q13 run hit a 403 API rate limit (reset ~30 s); all three were retried after the window and returned (Q12=9, Q13=0, Q11 replaced by Q11b=0). The Q1–Q8 totals reproduce the batch-338 screen exactly (15/0/0/10/1/0/0/0).

## Caveats (stated plainly — parent decides filing)

1. **Master-build live re-verification is owed (R-L874-1 / R-L880-1, R-L686-2).** All live legs ran on the released grpcio 1.86.0 wheel only; the fix site is pinned at HEAD 507a9537 in source, but no master-built client has reproduced either abort. Do NOT file before the master leg passes.
2. **The `default` case is a partial fix for L874-C1** (see "Scope of the fix" above): it removes the deterministic `:142` abort, but a garbage in-range entry can still crash via the POINTER/STRING paths. The overrun read needs the copy-return validation guard as a follow-up; the pack recommends filing the `Set` default as the combined PR with the residual stated, and the parent decides whether a second validation-guard PR follows.
3. **Heap-grooming (R-L880-2) is untested:** whether an attacker can arrange the OOB entry to a chosen type was not attempted.
4. Nothing was filed, pushed, or PR'd by the lanes. Diff owed by parent (implementation worker + parent verification).
