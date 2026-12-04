# PR PACK — L708-C3: directly-constructed zeroed `_GrpcArgWrapper` segfaults the process (`strlen(NULL)`) at channel creation

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L708-C3 (lane L708, note `lanes/L708/L708-python-cygrpc-7-NOTE.md` §1/§5, High).
- Live verification: L708 `poc_l708.py` (31 tests) / `run_l708.py` (fresh subprocess per test, r1 = r2 exactly) / `check_l708.py` **57 checks, ALL PASS, byte-identical across 2 runs** (`logs/check_r1.log` == `logs/check_r2.log`, `cmp` clean). Legs C3 and C4 both rc **-11 (SIGSEGV) ×2 in fresh processes**; gdb `logs/gdb_C3.txt`: fault address `0x0` inside `__strlen_evex`, `rdi = 0x0`. Live runtime: released grpcio **1.86.0** wheel in `~/workspace/bounty-grpc/poc-venv`.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (verified current via `git ls-remote` at pack time — still master HEAD). All pins below are `git show 507a9537:<path>`.
- Diff: `diffs/l708-c3.diff` — 1 file, `src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi`, **+6/−0**, SHA256 `54c3714275faa87d93ad81093a502b945fb3a60776077b4bcf8d4cc183313714`. Verified to apply cleanly against a pristine checkout of 507a9537 (`git apply --check` forward passed; reverse check passed; re-applied file byte-identical to the worktree fix, SHA256 `79449afcb4278002640e542a87392b1cba40936002f8c63704fad2b058a1f600`). Worktree: `worktrees/l708-c3` (detached HEAD 507a9537, fix applied, only the fix file modified).

## Proposed PR title

`[Python] Reject empty _GrpcArgWrapper channel arguments (NULL-key strlen crash)`

## Proposed PR body (paste-ready, professional)

### Issue

A directly-constructed, zeroed `_GrpcArgWrapper` passed as a channel
option crashes the whole process with `SIGSEGV` at channel creation:

```python
from grpc._cython import cygrpc
w = cygrpc._GrpcArgWrapper()  # zeroed grpc_arg: key NULL, type 0
grpc.insecure_channel('unix:/tmp/x.sock', options=[('grpc.foo', w)])
# Segmentation fault (SIGSEGV), exit 139
```

The same crash happens through the magic-tuple form
(`('grpc.python._cygrpc._GrpcArgWrapper', w)`). No call, no traffic,
no server is needed — the process dies at construction. The trigger
needs no knowledge of any magic string and no tuple: a bare
private-class instance suffices. (The class is importable from the
private-but-shipped `grpc._cython.cygrpc` module, and its default
constructor leaves the inner `grpc_arg` zeroed.)

### Root cause

`_GrpcArgWrapper` is a Cython extension class holding one C struct
(`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:16-18`):

```cython
cdef class _GrpcArgWrapper:
  cdef grpc_arg arg
```

A default-constructed instance has a zeroed `grpc_arg`: `key == NULL`,
`type == 0` (`GRPC_ARG_INTEGER`), value `0`. `_ChannelArg.c`
(`:49-50`) copies it wholesale into the C channel args with no
validation:

```cython
elif isinstance(value, _GrpcArgWrapper):
  self.c_argument = (<_GrpcArgWrapper>value).arg
```

The magic-tuple branch (`:51-52`) has the same hole via
`_unwrap_grpc_arg` (`:27-30`), which returns `wrapped.arg` with no
`None` check and no key check.

The NULL key then reaches core at channel creation:
`grpc_insecure_channel_create` → `ChannelCreate` →
`PreconditionChannelArgs`
(`src/core/lib/channel/channel_args_preconditioning.cc:33-40`) →
`ChannelArgsBuiltinPrecondition`
(`src/core/lib/channel/channel_args.cc:688`), which does, at `:694`:

```cpp
absl::string_view key = src->args[i].key;
```

The implicit `string_view(const char*)` constructor calls
`strlen(NULL)` — gdb confirms the fault is `si_addr 0x0` inside
`__strlen_evex` with `rdi = 0x0`. (The same pattern waits one step
downstream in `ChannelArgs::Set(grpc_arg)` (`channel_args.cc:130-141`),
which passes `arg.key` straight into `Set(absl::string_view, ...)`
for every arg type — but `ChannelArgsBuiltinPrecondition` is the
first touch, so that is the crash site.)

### Impact

Deterministic process crash at channel construction from a two-line
public-API trigger. Any process embedding grpcio dies; the crash is
equally reachable by ordinary programming error (a default-constructed
wrapper, or a `None` in the tuple slot), and grpcio's contract for
wrong-typed option values is a loud `TypeError` — not a segfault.
Channel options are application-supplied, so a remote attacker would
need the application to forward attacker-influenced values into
`options`; the crash itself is unconditional once the value is there.

### Reproduction (live, loopback, released grpcio 1.86.0)

```python
from grpc._cython import cygrpc
import grpc
w = cygrpc._GrpcArgWrapper()
grpc.insecure_channel('unix:/tmp/x.sock', options=[('grpc.foo', w)])
```

Result: `SIGSEGV`, subprocess rc -11 (shell 139), reproduced in fresh
processes in two independent driver runs (r1 = r2 exactly), plus gdb
(`si_addr 0x0` in `__strlen_evex`, `rdi = 0x0`). The tuple variant
(`('grpc.python._cygrpc._GrpcArgWrapper', w)`) crashes identically.
The target address is irrelevant — the crash happens before any
connection attempt. Controls: a channel with ordinary int/bytes/str
options, and a server created the same way, both succeed (lane legs
B1/B5, `test_client`/`test_server` in `_channel_args_test.py`).

### Fix

Validate the wrapped argument at the Python/Cython boundary, before
it can reach core — 1 file, +6/−0,
`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi`:

```cython
cdef grpc_arg _unwrap_grpc_arg(tuple wrapped_arg):
  cdef _GrpcArgWrapper wrapped = wrapped_arg[1]
  if wrapped is None or wrapped.arg.key == NULL:
    raise TypeError(
        'Invalid _GrpcArgWrapper: wrapped channel argument has no key')
  return wrapped.arg
```

```cython
    elif isinstance(value, _GrpcArgWrapper):
      if (<_GrpcArgWrapper>value).arg.key == NULL:
        raise TypeError(
            'Invalid _GrpcArgWrapper: wrapped channel argument has no key')
      self.c_argument = (<_GrpcArgWrapper>value).arg
```

Both entry points into the wholesale copy are guarded: the direct
`_GrpcArgWrapper` branch and the magic-tuple branch (via
`_unwrap_grpc_arg`). The `None` check comes first and short-circuits:
reading `.arg` off a `None` wrapper would read struct fields out of
the `None` singleton instead of raising, so the `None` case must be
rejected before any struct access. The error is a `TypeError`,
matching this module's existing convention for bad option values
(`_ChannelArg.c`'s `else` branch raises `TypeError: Expected int,
bytes, or behavior, ...`).

Why this layer: the invalid arg is created in the Python layer and
only the Python layer knows it is empty — a core-side NULL-key guard
would also work but would change the C API's contract for every
caller. Boundary validation is minimal and cannot break legitimate
use: the only production `_wrap_grpc_arg` call site is
`server.pyx.pxi:67`, which sets `fetcher_arg.key` explicitly to
`GRPC_ARG_SERVER_CONFIG_FETCHER` before wrapping, so a genuine
wrapper always has a non-NULL key. (A default-constructed
`_GrpcArgWrapper()` has no Python-visible way to set `.arg`, so
there is no legitimate empty wrapper.)

This fix does NOT touch the `__int__` POINTER branch
(`arguments.pyx.pxi:53-62`) — the hostile-pointer crashes
(L708-C1, L708-C2, L686-C1 family) are separate findings with their
own PRs.

### Tests

- Regression test (sketch, to be added to
  `src/python/grpcio_tests/tests/unit/_channel_args_test.py`,
  alongside the existing `test_invalid_client_args` which already
  asserts loud errors for malformed options):

```python
def test_invalid_grpc_arg_wrapper_client_args(self):
    from grpc._cython import cygrpc
    # Direct zeroed wrapper: must raise, not segfault.
    self.assertRaises(
        TypeError,
        grpc.insecure_channel,
        "localhost:8080",
        options=[("grpc.foo", cygrpc._GrpcArgWrapper())],
    )
    # Magic-tuple form with a zeroed wrapper: same.
    self.assertRaises(
        TypeError,
        grpc.insecure_channel,
        "localhost:8080",
        options=[
            (
                "grpc.foo",
                ("grpc.python._cygrpc._GrpcArgWrapper",
                 cygrpc._GrpcArgWrapper()),
            )
        ],
    )
    # Magic-tuple form with None: same.
    self.assertRaises(
        TypeError,
        grpc.insecure_channel,
        "localhost:8080",
        options=[
            ("grpc.foo", ("grpc.python._cygrpc._GrpcArgWrapper", None))
        ],
    )
```

  Positive control (already covered by the file's existing
  `test_client` / `test_server`): ordinary int/bytes/str options and
  a server created with valid options must keep working — the fix
  only rejects wrappers whose key is NULL.
- The fix is source-verified only, NOT build-verified in this
  environment (no Cython/C++ build available here); CI must validate
  the fix and the regression test.

### Relationship to earlier reports (dup screen)

- **L686-C2 (same zeroed-arg deref, different trigger):** the
  earlier finding used the magic tuple with `None` under
  `grpc.lb_policy_name`. L708-C3 is the same downstream deref
  (`strlen(NULL)` on the key) reached through a strictly simpler
  trigger — a bare `_GrpcArgWrapper()` instance, no magic string,
  no tuple — and the fix here covers both branches, so it closes
  the L686-C2 shape as well. Whether to file this as its own PR or
  fold it into L686-C2 is the filer's call; this pack proposes its
  own PR because the trigger is distinct and strictly simpler, and
  the fix is one self-contained boundary check.
- **L708-C4** (magic tuple with a zeroed wrapper) is the same deref
  via the tuple branch and is covered by the same fix — folded into
  this PR, not a separate row.
- **No upstream issue or PR for this crash was found by the lane**
  (the lane's web screen for the L686 family found no prior report;
  a fresh GitHub API dup screen is still owed immediately before
  filing — see Filing notes).

## Filing notes

- File as ONE PR; the title and body above are paste-ready. Do not
  file it as a new issue — a verified fix exists.
- Fresh GitHub API dup screen owed immediately before filing
  (search `_GrpcArgWrapper`, `strlen NULL channel arg`,
  `grpc_arg NULL key`, and the L686-C2 family for any new fix PR or
  issue). If the screen finds L686-C2 already fixed upstream, fold
  this PR's description into that fix instead of filing separately.
- Suggested branch name: `fix/l708-c3-grpc-arg-wrapper`.
- Honest limits to keep in the PR (already in the body): the fix is
  source-verified only here; CI must build and run the regression
  test. The lane note (`lanes/L708/L708-python-cygrpc-7-NOTE.md`
  §1/§3) holds the full 31-leg driver table, the 57-check model
  checker results, and the gdb pins — attach or link it if the
  maintainer asks for the reproducer.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not;
  no Cython/C++ build in this environment).
- No claim the fix covers the `__int__` POINTER branch (L708-C1 /
  L708-C2 / L686-C1) — those are separate findings, separate PRs.
- No claim about whether this should be folded into L686-C2 (the
  filer's call; the pack argues for a separate PR but does not
  decide it).
- No claim about the exact garbage-vs-NULL key read when the tuple
  slot holds `None` (unpinned — the fix rejects `None` before any
  struct access, so the detail does not matter).
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.

## Pack-only notes (not for the PR body)

- **Fix-shape judgment call (read before filing):** the lane note's
  R-L708-1 also floated vtable/object-type checks in core
  `GetObject`/`GetObjectRef` as an alternative. The pack deliberately
  does NOT do that: the crash here is not a vtable/object-type
  problem at all — it is a NULL key, and the zeroed wrapper's type
  field is 0 (`GRPC_ARG_INTEGER`), i.e. "valid", so a type-only check
  would miss it. The NULL-key check at the boundary is the exact
  minimal guard. A core-side NULL-key guard in
  `ChannelArgsBuiltinPrecondition` / `ChannelArgs::Set` would be a
  reasonable defense-in-depth follow-up, but it is not in this PR.
- **Cython detail:** `NULL` is a Cython builtin constant (no import
  needed); `wrapped.arg.key` is the `char*` field of the `grpc_arg`
  struct, so `== NULL` is a plain pointer comparison. The
  short-circuit order in `_unwrap_grpc_arg` (`wrapped is None` first)
  is load-bearing — do not reorder it.
- **Scope boundary, stated plainly:** the fix rejects wrappers with
  a NULL key. It does not validate the rest of a wrapped arg (e.g. a
  non-NULL key with a garbage POINTER vtable/address smuggled in via
  a hand-built wrapper — not constructible from Python today, since
  `.arg` is a `cdef` attribute with no Python setter). If a
  maintainer asks, that is a separate hardening discussion, not this
  crash.
- **Also from lane L708 (not rows in this PR, for context):**
  L708-C1 (event_engine POINTER, channel + server) and L708-C2
  (server_config_fetcher POINTER, server) are separate HIGH findings
  with their own packs/diffs from sibling workers; the L686-C1
  extensions (plain Enum / Fraction / Decimal `__int__` values, aio
  channel, bytes keys) widen the POINTER-branch trigger class and
  belong with the C1/C2 filing, not here.
- **Residuals carried (parent-owned):** R-L708-1 (this pack + fresh
  dup screen + severity confirmation), R-L708-2 (xDS
  client-channel-args deref at `xds_client_grpc.cc:275` — statically
  pinned but live UNREACHED, not a verdict), R-L708-3 (numpy-int
  live leg owed — numpy not installed in the lane venv).
