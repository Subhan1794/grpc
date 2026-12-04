# PR PACK — L708-C1: `grpc.experimental.event_engine` POINTER value segfaults at channel AND server creation (CWE-476 / CWE-824)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — no dup screen is recorded in this pack; the lane note records the screen as owed (R-L708-1) and must not be relied on stale.**

- Candidate: L708-C1 (lane L708, note `lanes/L708/L708-python-cygrpc-7-NOTE.md`, High). Findings row in GRPC.xlsx: rowed by the coordinator (verify the row number at filing — not verified by this worker).
- Live verification: L708 `poc_l708.py` (31 tests), `run_l708.py` (fresh subprocess per test, r1 = r2 exactly), `check_l708.py` **57/57 PASS, byte-identical across 2 runs** (`logs/check_r1.log` == `logs/check_r2.log`, `cmp` clean). Crash legs A1 (client) + A8 (server) rc=-11 ×2 each; gdb `logs/gdb_A1.txt` (si_addr `0xdeadbef7`, `mov 0x8(%rax),%rdx`, rax=0xdeadbeef) and `logs/gdb_A8.txt` (si_addr exactly `0xdeadbeef`, `mov (%rax),%rax`, rax=0xdeadbeef). Live runtime: released grpcio 1.86.0 wheel, UDS + TCP-loopback only, no remote target.
- Master HEAD: task HEAD `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are at that HEAD. `arguments.pyx.pxi` is blob-identical between that HEAD, local clone HEAD `bf2b94b0`, and fork master `47536d69` (blob `f12ff18929bfe1ce9ee063e50271f422667acce2`) — snapshot-push safe on any of the three bases.
- Diff: `diffs/l708-c1.diff` — 3 files, +32/−0. SHA256 `02513c729af26b793fbe4b9bd809bd32a48ff3e3cde88abf6658a0b7c30c42f6`. Verified to apply cleanly against a pristine checkout of 507a9537 (`git apply --check` passed; re-applied files byte-identical to the fixed files — SHA256 `f33cda58…` arguments.pyx.pxi, `ac8f5cfe…` grpc.pxi, `6d695acb…` _channel_args_test.py). Worktree: `worktrees/l708-c1` (detached HEAD 507a9537, fix applied, only the 3 fix files modified); verify worktree `worktrees/l708-c1-verify`.

## Proposed PR title

`[python] Reject non-wrapped values for grpc.experimental.event_engine`

## Proposed PR body (paste-ready, professional)

### Issue

Passing an arbitrary object with `__int__` as the value of the
`grpc.experimental.event_engine` channel option crashes the whole
process with SIGSEGV at channel creation — and at server creation —
before any call is made:

```python
import grpc
class CI:
    def __init__(self, v): self.v = v
    def __int__(self): return self.v
grpc.insecure_channel('unix:/tmp/x.sock',
    options=[('grpc.experimental.event_engine', CI(0xdeadbeef))])  # SIGSEGV
grpc.server(ThreadPoolExecutor(), options=[('grpc.experimental.event_engine', CI(0xdeadbeef))])  # SIGSEGV
```

The value is taken as a raw C pointer to the event engine, and core
dereferences it when the channel/server is created. The process dies,
not just the call. grpcio's contract for a wrong-typed option value
is a loud `TypeError`; here the bad value instead reaches core
unchecked.

### Root cause

`_ChannelArg.c` (`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:53-62`)
converts any non-`int` value with `__int__` into a `GRPC_ARG_POINTER`
with `default_vtable` and address `<void*>(<uintptr_t>int(value))` —
no check that the value is a genuine C-backed pointer object. The
key `grpc.experimental.event_engine`
(`include/grpc/impl/channel_arg_names.h:456`) is consumed by core as
a ref-counted `EventEngine` object:

- Client: `ClientChannel::Create` checks `GetObject<EventEngine>()
  == nullptr` (`src/core/client_channel/client_channel.cc:596`) and
  returns a loud `InternalError` for a *missing* engine — but a
  non-null hostile address passes that check, and the `ClientChannel`
  constructor then does
  `event_engine_(channel_args_.GetObjectRef<EventEngine>())`
  (`client_channel.cc:645`), which takes a reference to the hostile
  address: a ref-count read at +0x8. Subchannels do the same
  (`subchannel.cc:1034,1036`).
- Server: the engine is read from channel args in
  `Server::ListenerState` (`src/core/server/server.cc:186-188`,
  `GetObject<EventEngine>()`), and server creation itself crashes
  (gdb: fault address exactly `0xdeadbeef`, `mov (%rax),%rax` — a
  vtable-pointer load from the hostile address).

gdb (released grpcio 1.86.0 wheel; the `.so` is stripped, so frames
are addresses, not names): client fault `0xdeadbef7`
(= 0xdeadbeef + 0x8), `mov 0x8(%rax),%rdx`, `rax = 0xdeadbeef`;
server fault exactly `0xdeadbeef`, `mov (%rax),%rax`,
`rax = 0xdeadbeef`. Both crashes are deterministic at construction,
reproduced in fresh processes, with 0 false negatives across the
neighbouring legs (other POINTER-typed keys that core replaces or
guards — `grpc.socket_factory`, `grpc.client_channel_factory`,
`grpc.internal.no_subchannel.channelz_channel_node` — all pass
cleanly, and plain `IntEnum`/`bool` values take the INTEGER branch
and are safe).

### Impact

Deterministic process crash (SIGSEGV) from a one-line public-API
trigger, at channel or server construction, with no call needed.
Blast radius is the whole process. The threat-model caveat, stated
honestly: channel options are app-supplied, so a remote attacker
needs the app to forward attacker-influenced values into `options`
— but the crash is equally reachable by ordinary programming error
(e.g. passing any `__int__` object by mistake), and the documented
contract for a wrong-typed option value is a loud `TypeError`, not a
segfault. The same unchecked conversion also affects other
ref-counted-object keys (`grpc.server_config_fetcher`,
`grpc.resource_quota`); this PR fixes the event-engine key, which
has no legitimate non-wrapped producer in the Python layer.

### Reproduction (live, loopback, released grpcio 1.86.0)

- Client: `grpc.insecure_channel('unix:/tmp/x.sock', options=[('grpc.experimental.event_engine', CI(0xdeadbeef))])` → **exit -11 (SIGSEGV) ×2** (driver r1/r2, fresh processes); gdb `0xdeadbef7`.
- Server: `grpc.server(ThreadPoolExecutor(), options=[('grpc.experimental.event_engine', CI(0xdeadbeef))])` → **exit -11 (SIGSEGV) ×2**; gdb `0xdeadbeef`.
- Controls, all exit 0: same hostile value under `grpc.socket_factory`, `grpc.client_channel_factory`, `grpc.internal.no_subchannel.channelz_channel_node`, `grpc.event_engine_use_memory_allocator_factory`; `IntEnum`/`bool` values; `CustomInt(0)` (null pointer = absent, default engine installed); `__int__` raising, returning non-int, or overflowing (all loud exceptions, no crash).

### Fix

Reject the value in `_ChannelArg.c` unless it is a genuine wrapped
`grpc_arg` — the only legitimate way to supply an event engine from
the Python layer (there is no Python-side EventEngine producer; the
server-config-fetcher precedent in `server.pyx.pxi:67` uses exactly
this wrapped form). The guard runs before the `__int__` branch, so
the hostile value never becomes a pointer. The `__int__` branch
itself is deliberately left intact: it is the legitimate path for
`grpc.ssl_session_cache` (`SSLSessionCacheLRU.__int__`,
`credentials.pyx.pxi:180`, via the public
`grpc.experimental.session_cache` API) and for the existing
`_channel_args_test.py` dummy-pointer legs under unknown keys, none
of which core dereferences.

```cython
    if encoded_key == GRPC_ARG_EVENT_ENGINE and not isinstance(
        value, _GrpcArgWrapper) and not (
            isinstance(value, tuple) and len(value) == 2 and
            value[0] == "grpc.python._cygrpc._GrpcArgWrapper"):
      # The event engine is a ref-counted C++ object: core takes a
      # reference to it when the channel/server is created (see
      # ClientChannel's constructor and Server listener setup). Only a
      # genuine wrapped grpc_arg may supply it: an arbitrary object
      # with __int__ would be taken as a raw pointer by the branch
      # below and dereferenced by core (SIGSEGV).
      raise TypeError(
          "Expected a _GrpcArgWrapper for 'grpc.experimental.event_engine', "
          "got {}".format(type(value)))
```

`GRPC_ARG_EVENT_ENGINE` is declared in `grpc.pxi` next to the
existing `GRPC_ARG_SERVER_CONFIG_FETCHER` declaration (same
`cdef extern from "grpc/grpc.h"` block, same header
`channel_arg_names.h`). The guard covers both `str` and `bytes`
keys (`_encode(bytes)` returns bytes as-is) and the aio path, which
uses the same `_ChannelArgs` conversion.

### Tests

- Two new tests in `src/python/grpcio_tests/tests/unit/_channel_args_test.py`
  (`test_event_engine_pointer_rejected`,
  `test_event_engine_pointer_rejected_server`): the hostile
  `__int__` value under `grpc.experimental.event_engine` must raise
  `TypeError` at channel creation and at server creation
  (previously SIGSEGV in both).
- The fix is source-verified only, NOT build-verified in this
  environment (no Cython/C++ build available here); CI must build
  the extension and run the new tests. The guard's branch logic was
  additionally checked by simulating it in pure Python over 9
  cases (hostile value / genuine wrapper / magic tuple / int /
  str / other keys / ssl_session_cache key) — all 9 behave as
  intended — but that is a logic check, not a build verification.

### Relationship to earlier reports (dup screen)

No GitHub API dup screen has been run for this finding yet — it is
owed immediately before filing (lane residual R-L708-1). The lane
did not repeat a web search: the sibling lane L686 already
web-screened this `__int__`-POINTER family and found no prior
report. Related in-repo findings, NOT duplicates of this PR:

- **L686-C1** (same `__int__` branch, `grpc.resource_quota` key):
  same conversion, different deref site. Not filed as far as this
  pack knows; if it is filed first with a blanket branch fix, this
  PR's guard overlaps it and the two must be reconciled — the
  parent should sequence them.
- **L708-C2** (`grpc.server_config_fetcher` key, `server.cc:1280`):
  same branch, different key/site; separate PR in preparation.
- **L708-C3** (directly-constructed zeroed `_GrpcArgWrapper`,
  `strlen(NULL)`): different branch (the `_GrpcArgWrapper` /
  magic-tuple path), separate PR in preparation. Note the guard in
  this PR deliberately lets magic tuples through — a zeroed wrapper
  smuggled in a magic tuple under the event-engine key is L708-C3's
  hole, not this PR's.

## Filing notes

- File as ONE PR; suggested branch name: `fix/l708-c1-event-engine-arg`.
- Fresh GitHub API dup screen owed immediately before filing (search `event_engine` + `__int__` / `POINTER` / segfault, and the L686-C1 / L708-C2 / L708-C3 family for any new fix PR). Do NOT file on this pack's word alone.
- Honest limits to keep in the PR (already in the body): source-verified only here; CI must build and run the regression tests. The exact server-creation C++ frame is unmapped (stripped wheel) — the server crash is proven empirically (A8 gdb), the known server-side consumption point is `server.cc:186-188`.
- The diff touches the same function (`_ChannelArg.c`) that the L708-C2 and L686-C1 fixes will also touch. If either lands first, rebase this guard onto it (the guards are independent `if` blocks; they compose, but the diff will conflict textually).

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not; no Cython/C++ build in this environment).
- No claim about the exact server-creation C++ frame (unmapped in the stripped wheel — only the fault address/instruction are proven).
- No claim the fix covers `grpc.server_config_fetcher` or `grpc.resource_quota` (separate findings, separate PRs).
- No claim that a remote attacker can trigger this without the app forwarding a value into `options` (state the caveat as written in Impact).
- No mention of the sandbox, the wheel, or the hunt. Professional wording only.

## Pack-only notes (not for the PR body)

- **Fix-shape judgment call (read before filing):** the lane note's
  suggested fix ("reject non-`_GrpcArgWrapper` POINTER values") read
  literally would delete the `__int__` branch. That blanket change
  breaks a public API and two existing tests: `grpc.ssl_session_cache`
  is legitimately supplied through this branch
  (`SSLSessionCache.__int__` → `SSLSessionCacheLRU.__int__`,
  `credentials.pyx.pxi:180`, exercised by `_session_cache_test.py`
  and `_auth_context_test.py`), and `_channel_args_test.py` /
  `channel_argument_test.py` (aio) both pass a dummy `__int__`
  wrapper under `"arg6"` and assert creation succeeds. This pack
  therefore uses a **key-scoped** guard (event-engine key only),
  which preserves both. The same guard generalizes trivially to
  `server_config_fetcher` (C2) and `resource_quota` (L686-C1) — the
  parent may ask for a combined family PR instead, but that is a
  filing decision, not a correctness one; do not silently widen
  this diff without re-running the leg table for the widened keys.
- **C3 interplay:** a magic tuple carrying a zeroed `_GrpcArgWrapper`
  under the event-engine key passes this guard by design (it is a
  genuine tuple shape; the hole is in `_unwrap_grpc_arg`, fixed by
  the L708-C3 PR). If the C3 PR lands first, this guard is still
  needed — C3's fix does not stop the `__int__` path.
- **Why not a C-core fix:** core cannot distinguish a valid
  `EventEngine*` from a hostile address — the check has to be where
  the pointer is fabricated, i.e. `_ChannelArg.c`.
- **Files:** diff `diffs/l708-c1.diff` (SHA256
  `02513c729af26b793fbe4b9bd809bd32a48ff3e3cde88abf6658a0b7c30c42f6`);
  worktree `worktrees/l708-c1` (detached HEAD 507a9537); verify
  worktree `worktrees/l708-c1-verify` (apply-check OK,
  byte-identical). Only the 3 fix files are modified in the
  worktree; no other files were touched.
- **Residuals carried (parent-owned):** R-L708-1 (dup screen, owed
  before filing); R-L708-2 (xDS client-channel-args deref statically
  pinned but live-unreached — not this finding); R-L708-3 (numpy-int
  live leg owed — same branch, unproven live); exact server-creation
  frame (debug-build confirmation owed).
