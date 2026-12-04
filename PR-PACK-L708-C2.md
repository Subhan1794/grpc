# PR PACK — L708-C2: `grpc.server_config_fetcher` POINTER value segfaults the server at creation (SIGSEGV in `Server::Server`)

**Status: LIVE-VERIFIED HIGH, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — the coordinator/parent files; this worker only drafts.**

- Candidate: L708-C2 (lane L708, note
  `lanes/L708/L708-python-cygrpc-7-NOTE.md` §1/§4; GRPC.xlsx row — Medium/High
  counts per coordinator; severity assessed HIGH in the lane note, parent to
  confirm). Leg A4 in the lane's leg table.
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only, fresh
  subprocesses. Evidence: `lanes/L708/logs/gdb_A4.txt`,
  `lanes/L708/poc_l708.py` (leg A4), `lanes/L708/run_l708.py`,
  `lanes/L708/check_l708.py` (57/57 PASS ×2, byte-identical).
- Hunt HEAD (this pack): `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f`
  (local clone HEAD; the lane's task HEAD was
  `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` — all pins below were
  re-verified firsthand at `bf2b94b0`).

## Proposed PR title

`[core] Do not Ref() a grpc.server_config_fetcher pointer that lacks the fetcher vtable`

## Proposed PR body (paste-ready, professional)

### Issue

Passing an arbitrary integer-like object as the `grpc.server_config_fetcher`
server option crashes the server process with SIGSEGV at server creation —
no port binding, no call, no request needed:

```python
import grpc
from concurrent.futures import ThreadPoolExecutor

class CI:
    def __init__(self, v): self.v = v
    def __int__(self): return self.v

grpc.server(ThreadPoolExecutor(),
            options=[('grpc.server_config_fetcher', CI(0xdeadbeef))])
# Segmentation fault (SIGSEGV) at server creation
```

gdb proves the attacker-controlled value is dereferenced: fault address
`0xdeadbef7` (= `0xdeadbeef + 0x8`), faulting instruction
`lock addq $0x1,0x8(%rax)` with `rax = 0xdeadbeef` — an atomic refcount
increment at offset +0x8 of the supplied address.

### Reproduction (live, loopback, released grpcio 1.86.0)

Lane L708 leg A4, reproduced in fresh processes r1 = r2 (rc -11 /
SIGSEGV both runs), plus gdb (`lanes/L708/logs/gdb_A4.txt`). The same
trigger shape also crashes with a plain `Enum`, `Fraction`, or `Decimal`
`__int__` value (L708 legs B2–B4, same POINTER branch — extensions of
L686-C1, not separate rows). Controls that do NOT crash: `CustomInt(0)`
(null pointer is treated as absent), negative values, and `__index__`-only
objects (all rejected loudly before any pointer is formed).

### Root cause

Two layers combine:

1. **Python layer** (`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:53-61`):
   any option value that is not an `int`/`str`/`bytes`/`_GrpcArgWrapper`
   but has `__int__` is turned into a raw `GRPC_ARG_POINTER` with the
   generic `default_vtable`:
   `self.c_argument.value.pointer.address = <void*>(<uintptr_t>int(value))`.
   This is the documented "pointer objects must override `__int__()`"
   branch — it has legitimate users (`grpc.ssl_session_cache`,
   `grpc.experimental.server_call_tracer_factory`), so the branch itself
   is not removed by this fix.
2. **C-core layer** (`src/core/server/server.cc:1280`): the `Server`
   constructor does
   `config_fetcher_(channel_args_.GetObjectRef<ServerConfigFetcher>())`.
   `GetObjectRef` only null-checks the pointer
   (`src/core/lib/channel/channel_args.h`, `GetObjectImpl` RefCounted
   specialization: `if (p == nullptr) return nullptr; return
   p->RefAsSubclass<T>();`) and `GetPointer` performs no vtable check —
   so a non-null forged address is `Ref()`'d and the process dies on the
   refcount increment. The genuine fetcher always arrives with the
   `ServerConfigFetcher` channel-arg vtable (the xDS path in
   `server.pyx.pxi:67` wraps it with
   `grpc_server_config_fetcher_arg_vtable()`, which *is*
   `ChannelArgTypeTraits<ServerConfigFetcher>::VTable()`), while a forged
   pointer always carries `default_vtable` — the two are distinguishable.

### Fix

Validate the stored pointer's vtable in the `Server` constructor before
`Ref()`'ing it (`src/core/server/server.cc`, +24/-1): a new file-local
helper `GetValidatedConfigFetcher()` returns the fetcher only when the
`grpc.server_config_fetcher` arg is a pointer whose vtable is exactly
`ChannelArgTypeTraits<ServerConfigFetcher>::VTable()`; otherwise it logs
(`LOG(ERROR)`) and returns `nullptr`, so the server starts without a
config fetcher — the same state as a server built with no fetcher at all.
Genuine fetchers (xDS path, or C++ embedders using `SetObject`) carry
exactly that vtable and are unaffected. This closes C2 at the crash site
without touching the Python POINTER branch or any other channel-arg key.

### Tests

- Existing lane verification: L708 leg A4 (crash, 2/2 fresh processes) +
  gdb fault-address proof + `check_l708.py` 57/57 PASS ×2.
- New regression test (draft sketch, NOT compiled or run — no C++ build
  in this environment; CI must validate): a `grpc_cc_test` in
  `test/core/server/` that builds `ChannelArgs` carrying a POINTER arg
  under `grpc.server_config_fetcher` with a copy-identity/destroy-no-op
  vtable and address `0xdeadbeef` (the exact shape the Python layer
  produces), constructs a `grpc_core::Server` from it, and asserts
  construction succeeds and `config_fetcher()` is `nullptr`. Before the
  fix the test process dies with SIGSEGV in the `Server` constructor.
  A positive case (fetcher supplied via `SetObject` is still picked up)
  is covered by the existing xDS server tests.

## Fix-site pins (verified firsthand at HEAD `bf2b94b0`)

- Crash site: `src/core/server/server.cc:1280` —
  `config_fetcher_(channel_args_.GetObjectRef<ServerConfigFetcher>())`
  in `Server::Server`.
- Forged-pointer source: `src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:53-61`
  (`elif hasattr(value, '__int__'):` → `GRPC_ARG_POINTER` with
  `&default_vtable`); `default_vtable` copy = identity, destroy = no-op
  (`vtable.pyx.pxi:33-36`).
- Legitimate fetcher path: `server.pyx.pxi:67` appends
  `(GRPC_ARG_SERVER_CONFIG_FETCHER, _wrap_grpc_arg(fetcher_arg))` with
  `fetcher_arg.value.pointer.vtable =
  grpc_server_config_fetcher_arg_vtable()`; `server.cc:2530`
  `grpc_server_config_fetcher_arg_vtable()` returns
  `ChannelArgTypeTraits<ServerConfigFetcher>::VTable()` — the same
  vtable `SetObject` stores. Only these two producers carry it.
- No-validation chain: `ChannelArgs::GetObjectRef<T>()` →
  `GetObjectImpl<T>::GetReffed()` (`channel_args.h:262-266`) null-checks
  only, then `RefAsSubclass<T>()` → atomic increment at `ptr + 0x8`.
  `ChannelArgs::GetPointer()` → `GetVoidPointer()` performs no vtable
  check. `ChannelArgs::Set(grpc_arg)` / `FromC`
  (`channel_args.cc:137-141`) preserve the stored vtable verbatim, so
  the check in the `Server` constructor sees `default_vtable` for a
  forged arg after any copies.
- No legitimate in-tree Python user passes a bare `__int__` value under
  `grpc.server_config_fetcher` (only `_wrap_grpc_arg` user in the tree is
  `server.pyx.pxi:67`, which takes the wrapper branch, not POINTER).

## Diff

- File: `~/workspace/bounty-grpc/diffs/l708-c2.diff`
  (SHA256 `1fb4bdc55e6abb3906d7049762da6f34358f67e27a80e7de312be153192b88db`,
  43 lines; 1 file, `src/core/server/server.cc`, +24/-1).
- Built from a real file edit in worktree
  `~/workspace/bounty-grpc/worktrees/l708-c2` (detached HEAD `bf2b94b0`,
  `src/core/server` added to that worktree's sparse checkout).
- Verified: `git apply --check` CLEAN in a fresh scratch worktree
  (`worktrees/l708-c2-verify`, same HEAD); applied result byte-identical
  to the edited file (SHA256
  `136c5df5f03b8af5b4ef297a7320cb057e6c7d13f8cc7fc219bd84b396b48b64`).
- House rules in the worktree's `AGENTS.md` files were read before
  editing: `LOG(ERROR)` from `absl/log/log.h` is used for the error log
  (already included at `server.cc:87`, already used in the file); no new
  includes, no exceptions, no new BUILD files.

## Live verification (lane L708, firsthand from the note + evidence)

| Check | Result |
|---|---|
| A4 crash, r1 | rc -11 (SIGSEGV) at server creation |
| A4 crash, r2 (fresh process) | rc -11 (SIGSEGV), identical |
| gdb `logs/gdb_A4.txt` | `si_addr = 0xdeadbef7`, `lock addq $0x1,0x8(%rax)`, `rax = 0xdeadbeef` |
| `check_l708.py` ×2 | 57/57 PASS both runs, byte-identical |
| Controls (A2/A3/A5/A6, B1/B5–B11, D1–D4/D6/D7) | rc 0 or loud exception — no crash |

## Honest limits (read before filing)

- **Source-verified only, NOT build-verified.** No Bazel/C++ build exists
  in this environment, so the fix has not been compiled and the
  regression test has not been run. CI must compile it and run the new
  test; the PR body says so.
- **No HEAD-build live re-test of the crash.** The crash evidence is
  from the released grpcio 1.86.0 wheel; the fix site is pinned at
  master HEAD `bf2b94b0` and the code path is the same, but a live
  re-test against a HEAD build is still owed (laptop/CI only).
- **Dup screen owed.** No fresh GitHub API dup screen has been run for
  L708-C2 by this worker — the parent/coordinator must run one
  immediately before filing (upstream AND our own open PRs).
- **Scope is C2 only.** The same Python POINTER branch also feeds
  L708-C1 (`grpc.experimental.event_engine`, server + channel) and
  L686-C1 (`grpc.resource_quota`); this C-core fix closes C2 only. The
  sibling crashes need their own fixes (separate workers own C1/C3).
  Parent: coordinate filing order so no two PRs carry overlapping
  diffs, and do not file this PR if the C1 fix lands first with a shared
  branch-level change.
- **Threat-model caveat (from the lane note §1).** Channel-arg values are
  app-supplied, so a remote attacker needs the app to forward
  attacker-influenced values into `options`. The crash is equally
  reachable by ordinary programming error, and grpcio's contract for
  wrong-typed option values is a loud `TypeError` — a process SIGSEGV
  is not that contract. Severity HIGH as assessed in the lane note;
  parent to confirm.
- **What the fix does NOT do.** It validates only the vtable pointer,
  not the pointed-to object. A native (C/C++) caller that forges the
  vtable pointer itself is out of scope — native code is trusted. A
  forged fetcher is ignored (server runs without xDS config fetching),
  not rejected loudly at the API boundary — the `LOG(ERROR)` line is the
  only signal.
- **No files opened, pushed, filed, commented on, or merged by this
  worker.** No builds run. No MEMORY.md edits. No files deleted, no
  schedules created.
