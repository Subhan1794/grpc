# PR PACK — L715-C1..C10 + L686-C1 (combined): arbitrary `__int__` values become raw C pointers for POINTER channel args → deterministic SIGSEGV (CWE-476 / CWE-824)

**Status: LIVE-VERIFIED, PACK-READY — EXCEPT the git-correct diff is NOT built.**
A system execution-risk notice in this session prohibits git / build / test /
import / extract operations on the repo checkout, so no worktree, no
`git apply --check`, no reverse-apply and no byte-identity check could be
performed by the coordinator, and no implementation worker was asked to do
the same git work (that would route around the notice). **The parent must
authorize the git work or reroute it before the diff is built.** What this
pack DOES contain, verified firsthand by the coordinator: the shared-fix
verification (one choke point covers all 11 findings), the fresh GitHub API
dup screen (CLEAN), the proposed fix text, the regression-test list, and the
paste-ready PR body. Do NOT file on the proposed diff text alone — the diff
must be generated from a real file edit and verified (`git apply --check`,
reverse-apply OK, files byte-identical between hunt HEAD `507a9537` and fork
master `47536d69`) before filing.

- Candidates: L715-C1..C10 (lane L715, note
  `lanes/L715/L715-python-cygrpc-8-NOTE.md`, SHA256 `691a7d82…`, 472 lines,
  High) + L686-C1 (lane L686, note
  `lanes/L686/L686-python-cygrpc-6-NOTE.md`, High) — **L686-C1 FOLDS INTO
  this combined PR; do NOT file it separately.** Findings rows in GRPC.xlsx:
  L715-C1..C10 rows 923–932; L686-C1 row 850. All 11 rows: "Verified — live
  (PR pending)".
- Live verification (L715): `poc_l715.py` (one test per fresh process),
  `run_l715.py` (fresh subprocess per test, r1 = r2), `check_l715.py`
  **145/145 PASS ×2, byte-identical**; 19 gdb logs; every crash leg rc=-11
  in fresh processes ×2, gdb fault address = the attacker-controlled
  `0xdeadbeef` (or +0x20/+0x30 field offset) with the faulting instruction
  dereferencing it. Live runtime: released grpcio 1.86.0 wheel, UDS +
  TCP-loopback only, no remote target. L686-C1: 3 shapes, all live
  (resource_quota SIGSEGV at channel creation, client + server, UDS +
  TCP-loopback; grpclb/child-channel SIGSEGV on first call); gdb fault
  `0xdeadbf0f` (= `0xdeadbeef`+0x20, `mov 0x20(%rax),%rbp`) and exactly
  `0xdeadbeef` on the call-time shapes.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are
  at that HEAD. `arguments.pyx.pxi` is byte-identical between that HEAD
  and fork master `47536d69` (blob `f12ff18929bfe1ce9ee063e50271f422667acce2`,
  SHA256 `09918672aa3b1b3743a7ef427cc4bb60d4540f7a3aa263ee9db59104c2ca1af7`,
  3216 bytes) — verified firsthand by the coordinator via the GitHub API
  (contents API + raw fetch at both refs). The local checkout is a sparse
  checkout that does not contain the file on disk; the file text was
  fetched, never executed.

## The 11 triggers (all one root cause, distinct deref sites)

| # | Finding / row | Channel-arg key | Crash point (live) | C++ deref site (HEAD 507a9537) |
|---|---|---|---|---|
| 1 | L715-C1 / 923 | `grpc.experimental.stats_plugins` | channel AND server creation (E1/E2; aio I2/I3); float H3; bytes-key H6 | `metrics.cc:212` (server) / `:185` (channel) |
| 2 | L715-C2 / 924 | `grpc.socket_mutator` | client connect/call + server add_port (E3/E4; aio I5); create-only OK | `posix_interface_posix.cc:432-439`, `posix_engine_listener.cc:215` |
| 3 | L715-C3 / 925 | `grpc.experimental.server_call_tracer_factory` | server creation (E18/K3) | `call_tracer.cc:125-136` (`ServerCallTracerFactory::Get`); `server.cc:1279` |
| 4 | L715-C4 / 926 | `grpc.mitigation_engine_provider` | client connect/call + server accept (E19/E19b); create-only OK | `chttp2_server.h:209` (`GetObject` + `provider->GetEngine()`) |
| 5 | L715-C5 / 927 | `grpc.authorization_policy_provider` | server call time (E20); create-only OK | `grpc_server_authz_filter.h:46,68`; filter registered `init.cc:89` |
| 6 | L715-C6 / 928 | `external:<name>` (listener address as key) | `add_insecure_port('external:…')` (E27) — a WRITE through the hostile pointer | `chttp2_server.cc:551` (`*arg_val = grpc_tcp_server_create_fd_handler(...)`); same pattern `chaotic_good_server.cc:274` (not tested — residual) |
| 7 | L715-C7 / 929 | `grpc.xds_client_channel_args` | xDS call (J2; closes R-L708-2) | `xds_client_grpc.cc:263-285` (`GetPointer<grpc_channel_args>` + `ChannelArgs::FromC` line 275); from `xds_resolver.cc:866` |
| 8 | L715-C8 / 930 | `grpc.ssl_session_cache` | TLS secure-channel call attempt (J10); creation-only OK (E10) | `ssl_credentials.cc:95` (`GetObject`); `ssl_transport_security.cc:3621` (`FromC(options->session_cache)->Ref()`) |
| 9 | L715-C9 / 931 | `grpc.experimental.event_engine` (aio server) | aio server start+call (J15) | same as L708-C1 (event engine `Ref()`); **already fixed by open PR #44110 — see below, do NOT re-guard** |
| 10 | L715-C10 / 932 | `grpc.fake_resolver.response_generator` | fake resolver start (L12); test-infra scheme — parent may rate lower or fold | `fake_resolver.cc:83-86` (`GetObjectRef` + `SetFakeResolver`); scheme `"fake"` line 234 |
| 11 | L686-C1 / 850 | `grpc.resource_quota` | SIGSEGV AT CHANNEL CREATION, client + server, UDS + TCP-loopback, no call needed | `api.cc` `EnsureResourceQuotaInChannelArgs` → `GetObject<ResourceQuota>()` returns the hostile address as non-null |
| 11a | L686-C1 / 850 | `grpc.experimental.grpclb_channel_args` | SIGSEGV on FIRST CALL (LB policy activation) | grpclb policy activation deref |
| 11b | L686-C1 / 850 | `grpc.child_channel.args` | SIGSEGV on first call | RLS/grpclb config deref |
| — | L686-C1 ext. | numpy ints / floats / bools | `np.int64(0xdeadbeef)`, `np.float64(50.9)`, `np.bool_(True)` all crash (G1–G6) | same branch — ANY object with `__int__` qualifies, not just custom classes |

Plain Python ints are NOT affected (they take the INTEGER branch);
`2**70` raises a loud `OverflowError`; `None` raises a loud `TypeError`.
Only the `__int__` → POINTER conversion is hostile.

## Shared-fix verification (coordinator, firsthand)

The parent asked: does ONE fix in `_ChannelArg.c` cover all 10 triggers
(+ L686-C1), or must any be split out? **Confirmed: one fix site covers
all of them. No trigger needs a different fix site.** Evidence, all read
firsthand by the coordinator (no lane claim taken on trust):

1. **The choke point is single.** `_ChannelArg.c`
   (`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:39-62` at
   `507a9537`, fetched via the GitHub API): `int` → INTEGER; `bytes/str`
   → STRING; `_GrpcArgWrapper`/magic tuple → copy; `hasattr(value,
   '__int__')` → `GRPC_ARG_POINTER` with `default_vtable` and address
   `<void*>(<uintptr_t>int(value))`. It is the ONLY place a Python
   channel-arg value becomes a C pointer. Every trigger's gdb fault is
   the attacker address, proving each flowed through this branch. Sync
   channel/server, aio channel (`aio/channel.pyx.pxi:33`
   `cdef _ChannelArgs channel_args = _ChannelArgs(options)`) and aio
   server (delegates to the sync Cython `Server`, `aio/server.pyx.pxi:942`,
   which builds `_ChannelArgs`, `server.pyx.pxi:42-68`) all funnel through
   the same `_ChannelArg.c`.
2. **The C++ side cannot be the fix.** `channel_args.h`
   `Value::GetIfPointer()` returns non-null for ANY vtable except
   int/string — no validation by design; `GetPointer<T>` is a bare
   `static_cast` and `GetObject<T>` dereferences it. A typed-vtable
   check in core would also break the legitimate `default_vtable`
   users (C3/C8 below), whose values carry `default_vtable` too. The
   check has to be where the pointer is fabricated, i.e. `_ChannelArg.c`
   — the same conclusion as the L708-C1 pack.
3. **The fix pattern is proven by our own open PR #44110** (L708-C1,
   filed 2026-12-05 ~01:49 PKT): a per-key guard in `_ChannelArg.c`,
   placed before the `__int__` branch, rejecting non-wrapped values
   for `grpc.experimental.event_engine` with `TypeError`. That guard
   covers the aio path too (same `_ChannelArgs`), so **L715-C9 is
   already fixed by #44110 — the combined PR must NOT add a second
   event_engine guard**; C9 is listed here as evidence that the shared
   guard covers the aio path, and the combined PR's body cites #44110.
4. **Per-key legitimate types (the guard must be per-key, never
   blanket).** A blanket "reject all non-wrapped `__int__` values"
   would break a public API and existing tests, so each key gets the
   guard its legitimate producers need:
   - **Wrapped-only** (no legitimate `__int__` producer exists anywhere
     in grpcio's Python/Cython — swept all `_cygrpc` `.pyx` files
     including `aio/`, all wheel `.py` files, and the
     `grpcio_observability` package `.py` files; the repo's own
     `_channel_args_test.py` uses a raw `__int__` wrapper only for a
     GENERIC unknown key `"arg6"`, which the guard must not break):
     C1 stats_plugins, C2 socket_mutator, C4 mitigation_engine_provider,
     C5 authorization_policy_provider, C7 xds_client_channel_args, C10
     fake_resolver.response_generator, L686 resource_quota,
     grpclb_channel_args, child_channel.args. Legitimate values for
     these keys, if any, are `_GrpcArgWrapper`-wrapped (created by C++
     internals). C6 needs a key-PREFIX guard (keys starting with
     `external:`) because the key is the listener address itself.
   - **C3 server_call_tracer_factory — distinct clause:** the legitimate
     value IS a `__int__` object: `ServerCallTracerFactory` in
     `grpc/_observability.py:52-64` (`__int__` returns the address from
     `_cygrpc.get_server_call_tracer_factory_address`, itself the only
     producer, `_observability.py:298-311`). The guard for this key must
     accept `ServerCallTracerFactory` instances (or wrapped values) and
     reject everything else. Same file/function as the other guards, so
     it stays in this PR — but the implementation must resolve how
     `_ChannelArg.c` references that Python class without a circular
     import (`grpc._observability` imports `_cygrpc`; a lazy import
     inside `c()` is proposed below — the implementation worker must
     verify it). If the class check proves unworkable in Cython, split
     C3 out into its own PR and file the rest first.
   - **C8 ssl_session_cache — distinct clause:** the legitimate value IS
     a `__int__` object: `SSLSessionCache` in
     `grpc/experimental/session_cache.py:33-45` (`__int__` delegates to
     `SSLSessionCacheLRU.__int__`, `credentials.pyx.pxi:180`, returning
     `<uintptr_t>self._cache`). Same treatment as C3: accept
     `SSLSessionCache` instances (or wrapped), reject the rest; same
     file/function, stays in this PR, same import caveat; split out
     alone if the class check proves unworkable.
5. **The existing-test constraint.** `_channel_args_test.py` (HEAD)
   passes a dummy `__int__` wrapper under unknown key `"arg6"` and
   asserts channel/server creation succeeds; `channel_argument_test.py`
   (aio) does the same. The per-key design preserves both — the guard
   touches only the listed POINTER keys, never unknown keys.

## Proposed PR title

`[python] Reject non-vtable __int__ values for POINTER channel args`

## Proposed PR body (paste-ready, professional)

### Issue

Passing an arbitrary object with `__int__` as the value of a
POINTER-typed channel option crashes the whole process with SIGSEGV —
at channel or server creation, or on the first call — before any
useful error is delivered:

```python
import grpc
class CI:
    def __init__(self, v): self.v = v
    def __int__(self): return self.v
grpc.insecure_channel('unix:/tmp/x.sock',
    options=[('grpc.experimental.stats_plugins', CI(0xdeadbeef))])  # SIGSEGV
grpc.server(ThreadPoolExecutor(),
    options=[('grpc.experimental.server_call_tracer_factory', CI(0xdeadbeef))])  # SIGSEGV
grpc.insecure_channel('unix:/tmp/x.sock',
    options=[('grpc.resource_quota', CI(0xdeadbeef))])  # SIGSEGV
```

Eleven option keys are affected (ten new findings plus the earlier
`grpc.resource_quota` family): `grpc.experimental.stats_plugins`,
`grpc.socket_mutator`, `grpc.experimental.server_call_tracer_factory`,
`grpc.mitigation_engine_provider`, `grpc.authorization_policy_provider`,
any `external:<name>` listener key, `grpc.xds_client_channel_args`,
`grpc.ssl_session_cache`, `grpc.experimental.event_engine` (aio server
path), `grpc.fake_resolver.response_generator`, `grpc.resource_quota`,
`grpc.experimental.grpclb_channel_args`, and `grpc.child_channel.args`.
The value is taken as a raw C pointer to the corresponding core object,
and core dereferences it. The process dies, not just the call.
grpcio's contract for a wrong-typed option value is a loud `TypeError`;
here the bad value instead reaches core unchecked. (The
`grpc.experimental.event_engine` key is already guarded by PR #44110;
this PR extends the same guard to the remaining keys and cites #44110
rather than duplicating it.)

### Root cause

`_ChannelArg.c`
(`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:39-62`)
converts any non-`int` value with `__int__` into a `GRPC_ARG_POINTER`
with `default_vtable` and address `<void*>(<uintptr_t>int(value))` —
no check that the value is a genuine C-backed pointer object. Core
then treats the address as a typed object pointer: `GetIfPointer()`
(`src/core/lib/channel/channel_args.h`) returns non-null for any
vtable except int/string, and `GetPointer<T>` / `GetObject<T>` are
bare casts that dereference it. The deref sites differ per key (see
the table in the pack — stats plugins `metrics.cc:212/:185`,
socket mutator `posix_interface_posix.cc:432-439`, call-tracer factory
`call_tracer.cc:125-136`, mitigation engine `chttp2_server.h:209`,
authz provider `grpc_server_authz_filter.h:46,68`, fd handler
`chttp2_server.cc:551` (a WRITE through the pointer), xDS client args
`xds_client_grpc.cc:275`, session cache
`ssl_transport_security.cc:3621`, resource quota
`EnsureResourceQuotaInChannelArgs`), but the fabrication point is
one: the `__int__` branch. gdb proves it — every crash faults on the
attacker-supplied address (`0xdeadbeef`, or a field offset from it).

### Impact

Deterministic process crash (SIGSEGV) from a one-line public-API
trigger, at construction or on the first call, with no call needed
for the creation-time keys. Blast radius is the whole process. The
threat-model caveat, stated honestly: channel options are app-supplied,
so a remote attacker needs the app to forward attacker-influenced
values into `options` — but the crash is equally reachable by ordinary
programming error (e.g. passing a float, a numpy integer, or any
`__int__` object by mistake), and the documented contract for a
wrong-typed option value is a loud `TypeError`, not a segfault.

### Reproduction (live, loopback, released grpcio 1.86.0)

- `grpc.experimental.stats_plugins` + `CI(0xdeadbeef)` → **exit -11
  (SIGSEGV) ×2** at channel creation and at server creation; gdb
  `si_addr = 0xdeadbeef`, `mov (%rax),%rax`.
- `grpc.socket_mutator` + `CI(0xdeadbeef)` → **exit -11 ×2** on
  client connect/call and server add_port; gdb `0xdeadbef7` on the
  event-engine thread.
- `grpc.experimental.server_call_tracer_factory` + `CI(0xdeadbeef)` →
  **exit -11 ×2** at server creation; gdb `mov (%r12),%rax`.
- `grpc.mitigation_engine_provider` / `grpc.authorization_policy_provider`
  + `CI(0xdeadbeef)` → **exit -11 ×2** on call/accept.
- `external:l715x` key + `CI(0xdeadbeef)`, `add_insecure_port(
  'external:l715x')` → **exit -11 ×2**; gdb `mov %rax,(%r12)` — a
  write through the hostile pointer.
- `grpc.xds_client_channel_args` + `CI(0xdeadbeef)` → **exit -11 ×2**
  on xDS call; gdb `cmpq $0x0,(%rsi)`, `rsi=0xdeadbeef`.
- `grpc.ssl_session_cache` + `CI(0xdeadbeef)` → **exit -11 ×2** on TLS
  call attempt; gdb `lock addq $0x1,0x8(%rdi)`, `rdi=0xdeadbeef`.
- `grpc.experimental.event_engine` (aio server) + `CI(0xdeadbeef)` →
  **exit -11 ×2** at aio server start+call (covered by PR #44110).
- `grpc.fake_resolver.response_generator` + `CI(0xdeadbeef)` → **exit
  -11 ×2** when the fake resolver starts.
- `grpc.resource_quota` + `CI(0xdeadbeef)` (or `50.9`, or
  `np.int64(0xdeadbeef)`) → **exit -11 ×2** at channel creation,
  client + server; gdb `0xdeadbf0f` (`mov 0x20(%rax),%rbp`).
- Controls, all exit 0: plain `int` 123 under every key above
  (INTEGER branch, ignored); `None` (loud `TypeError`); `2**70`
  (loud `OverflowError`).

### Fix

Reject the value in `_ChannelArg.c` unless it is a genuine
pointer-supplying value for that key — a wrapped `grpc_arg` for the
keys with no Python-side `__int__` producer, the documented wrapper
class for the two keys that have one — before the `__int__` branch
can turn it into a pointer. The `__int__` branch itself is
deliberately left intact: it is the legitimate path for unknown keys
(the existing `_channel_args_test.py` dummy-pointer legs under
`"arg6"`) and for the two documented wrapper classes below. The
guard covers both `str` and `bytes` keys and the aio path, which uses
the same `_ChannelArgs` conversion.

```cython
    # POINTER-typed channel args: only a genuine pointer-supplying
    # value may reach the __int__ branch below. An arbitrary object
    # with __int__ would be taken as a raw C pointer and dereferenced
    # by core (SIGSEGV). Keys with no Python-side __int__ producer
    # accept only a wrapped grpc_arg; server_call_tracer_factory and
    # ssl_session_cache additionally accept their documented wrapper
    # classes (imported lazily to avoid a circular import:
    # grpc._observability imports _cygrpc).
    if encoded_key in (b"grpc.experimental.stats_plugins",
                       b"grpc.socket_mutator",
                       b"grpc.mitigation_engine_provider",
                       b"grpc.authorization_policy_provider",
                       b"grpc.xds_client_channel_args",
                       b"grpc.fake_resolver.response_generator",
                       b"grpc.resource_quota",
                       b"grpc.experimental.grpclb_channel_args",
                       b"grpc.child_channel.args") and not isinstance(
        value, _GrpcArgWrapper) and not (
            isinstance(value, tuple) and len(value) == 2 and
            value[0] == "grpc.python._cygrpc._GrpcArgWrapper"):
      raise TypeError(
          "Expected a _GrpcArgWrapper for {!r}, got {}".format(
              encoded_key, type(value)))
    if encoded_key.startswith(b"external:") and not isinstance(
        value, _GrpcArgWrapper) and not (
            isinstance(value, tuple) and len(value) == 2 and
            value[0] == "grpc.python._cygrpc._GrpcArgWrapper"):
      raise TypeError(
          "Expected a _GrpcArgWrapper for {!r}, got {}".format(
              encoded_key, type(value)))
    if encoded_key in (b"grpc.experimental.server_call_tracer_factory",
                       b"grpc.ssl_session_cache"):
      from grpc._observability import ServerCallTracerFactory
      from grpc.experimental.session_cache import SSLSessionCache
      if not isinstance(value, _GrpcArgWrapper) and not (
              isinstance(value, tuple) and len(value) == 2 and
              value[0] == "grpc.python._cygrpc._GrpcArgWrapper") and not (
              encoded_key == b"grpc.experimental.server_call_tracer_factory"
              and isinstance(value, ServerCallTracerFactory)) and not (
              encoded_key == b"grpc.ssl_session_cache"
              and isinstance(value, SSLSessionCache)):
        raise TypeError(
            "Expected a _GrpcArgWrapper or the documented wrapper class "
            "for {!r}, got {}".format(encoded_key, type(value)))
```

(Prefer the `GRPC_ARG_*` constants from
`include/grpc/impl/channel_arg_names.h`, declared in `grpc.pxi` as PR
#44110 did for `GRPC_ARG_EVENT_ENGINE`, over the literal byte strings
above — the implementation worker is to use the constants. The
`event_engine` key is intentionally NOT re-guarded here: PR #44110
already guards it. The `startswith(b"external:")` clause is the
narrowest form that covers the fd-handler key, whose suffix is the
listener address.)

### Tests

- One new test per guarded key in
  `src/python/grpcio_tests/tests/unit/_channel_args_test.py`, following
  the `test_event_engine_pointer_rejected` pattern from PR #44110: the
  hostile `__int__` value under the key must raise `TypeError` at
  channel creation (and at server creation where the key is
  server-side), previously SIGSEGV. Keys: stats_plugins (channel +
  server), socket_mutator (channel), server_call_tracer_factory
  (server), mitigation_engine_provider (channel), authorization_policy_
  provider (server), `external:` (server + `add_insecure_port`),
  xds_client_channel_args (channel, with a bootstrap config),
  ssl_session_cache (secure channel), fake_resolver.response_generator
  (channel), resource_quota (channel + server), grpclb_channel_args
  (channel), child_channel.args (channel).
- Positive controls in the same tests: a genuine `SSLSessionCache`
  (`grpc.experimental.session_cache.ssl_session_cache_lru`) under
  `grpc.ssl_session_cache` must still construct; and the existing
  `"arg6"` dummy-pointer legs must still pass unchanged. The
  observability `ServerCallTracerFactory` positive control is NOT in
  this diff (parent correction): no real C factory is constructible
  from Python without `observability_init`, and a fake address would
  segfault at server creation — it is covered by the existing
  observability tests in CI, not by a test in this file.
- The fix is source-verified only, NOT build-verified in this
  environment (no Cython/C++ build available here); CI must build the
  extension and run the new tests.

### Relationship to earlier reports (dup screen)

Fresh GitHub API dup screen run by the coordinator 2026-12-05
(search API, `repo:grpc/grpc` + `repo:grpc/grpc-node`):

| Query | Total | Result |
|---|---|---|
| `"__int__" channel arg POINTER` | 5 | #44110, #44111, #44112 (all OURS, open); #14879 (closed, TLS session-resumption feature request); #8127 (closed, 2017 feature issue "Allow pointer channel args python" — the issue that INTRODUCED pointer args, not a fix) |
| `stats_plugins crash segfault` | 0 | — |
| `socket_mutator crash segfault` | 0 | — |
| `server_call_tracer_factory crash` | 0 | — |
| `ssl_session_cache crash segfault` | 1 | #44110 (ours — matched on the branch description, not a dup) |
| `resource_quota segfault crash` | 0 | — |
| `fake_resolver crash` | 1 | #13671 (closed, "grpclb re-resolution" — unrelated) |
| `mitigation_engine_provider authorization_policy_provider crash` | 0 | — |
| `xds_client_channel_args crash` | 0 | — |
| `event_engine pointer crash` | 16 | no `__int__`-POINTER crash report among them (fork support, GIL, call-creds, DNS, etc.); our #44110 is the event-engine fix |

**Conclusion: CLEAN — no upstream issue or PR fixes this family.**
Own open PRs checked: none of the 22 open PRs by Subhan1794 covers
these keys except #44110 (event_engine — cited, not duplicated) and
#44112 (arguments.pyx.pxi, but the `_GrpcArgWrapper` NULL-key strlen
hole — a different branch). Related in-repo findings, NOT duplicates:
L708-C2 (`grpc.server_config_fetcher`, PR #44111, same branch,
different key/site); L708-C3 (zeroed `_GrpcArgWrapper`, PR #44112,
different branch — note this PR's guards deliberately let magic
tuples through; a zeroed wrapper smuggled in a magic tuple under any
of these keys is L708-C3's hole, not this PR's).

## Filing notes

- File as ONE PR; suggested branch name:
  `fix/l715-c1-c10-pointer-channel-args`.
- **Diff BLOCKED — do not file until the diff is built and verified**
  (see the status line at the top). The implementation worker (or
  parent) must: generate the diff from a real file edit in a worktree
  at HEAD `507a9537`; `git apply --check` clean; reverse-apply OK;
  changed files byte-identical between hunt HEAD `507a9537` and fork
  master `47536d69`. Files touched: `arguments.pyx.pxi` (+ guards),
  `grpc.pxi` (+ `GRPC_ARG_*` declarations if the constants form is
  used), `_channel_args_test.py` (+ regression tests).
- The diff touches the same function (`_ChannelArg.c`) as open PRs
  #44110 and #44112. If either lands first, rebase these guards onto
  it (the guards are independent `if` blocks; they compose, but the
  diff will conflict textually). Do NOT duplicate #44110's
  event_engine guard.
- L715-C10 (`fake_resolver.response_generator`) is a test-infra
  scheme — the parent may rate it lower or fold it; it is included
  as evidence because the same guard covers it, not as a separate
  severity claim.
- L686-C1 folds into this PR (same branch, same guard). Do NOT file
  it separately.
- Honest limits to keep in the PR (already in the body):
  source-verified only here; CI must build and run the regression
  tests. The exact server-creation C++ frames are unmapped (stripped
  wheel) — the crashes are proven empirically (gdb fault addresses),
  the consumption points are the pinned sites above.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was not;
  no Cython/C++ build in this environment, and the diff itself is not
  yet built — see the status line).
- No claim about a remote attacker triggering this without the app
  forwarding a value into `options` (state the caveat as written in
  Impact).
- No claim the fix covers `grpc.server_config_fetcher` (PR #44111)
  or the zeroed-wrapper hole (PR #44112).
- No blanket claim that all `__int__` values are rejected — the
  guard is per-key by design, and unknown keys plus the two
  documented wrapper classes still use the `__int__` branch.
- No mention of the sandbox, the wheel, or the hunt. Professional
  wording only.

## Pack-only notes (not for the PR body)

- **Shared-fix verification (coordinator, firsthand — see the section
  above):** choke point single; C++ cannot be the fix; #44110 proves
  the pattern and already covers C9; per-key legitimate types
  established by reading the wheel's pure-Python producers
  (`_observability.py:52-64,298-311`, `session_cache.py:33-45`),
  the Cython `SSLSessionCacheLRU.__int__` (`credentials.pyx.pxi:180`),
  the aio funnel (`aio/channel.pyx.pxi:33`,
  `aio/server.pyx.pxi:942`, `server.pyx.pxi:42-68`), the unvalidated
  `GetIfPointer` (`channel_args.h`), and a full sweep of the
  `_cygrpc` `.pyx` files (incl. `aio/`), the wheel `.py` files and
  the `grpcio_observability` `.py` files finding NO other legitimate
  `__int__` producer. The two distinct-clause keys (C3/C8) stay in
  this PR because their fix site is the same function — split them
  out only if the class check proves unworkable in Cython.
- **Diff blocker (parent action owed):** a system execution-risk
  notice in this session prohibits git/build/test/import/extract
  operations on the repo checkout. The coordinator did not perform
  the git work and did not ask a worker to do it silently. The parent
  must authorize the git work or reroute it (e.g. build the diff on
  the laptop/CI route, or re-authorize in a fresh session), then
  verify the diff firsthand before filing.
- **Residuals carried (parent-owned):** R-L715-1..6 (per the L715
  note); R-L686-1/2 (per the L686 note); L715-C6 chaotic-good twin
  (`chaotic_good_server.cc:274`, same write pattern, not live-tested
  — chaotic-good is not the default transport); L715-C10 rating/fold
  (parent may rate lower); the C3/C8 lazy-import verification
  (implementation worker); exact server-creation C++ frames
  (debug-build confirmation owed).
- **Files:** this pack only. No diff file exists yet (blocked, see
  above). Lane evidence: `lanes/L715/` (`poc_l715.py`, `run_l715.py`,
  `check_l715.py`, 19 gdb logs) and `lanes/L686/`.
