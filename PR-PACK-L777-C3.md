# PR PACK — L777-C3 (HIGH): bare `cygrpc._GrpcArgWrapper()` as ANY option value → SIGSEGV (NULL key → strlen(NULL))

**Status: LIVE-VERIFIED, PACK-READY — the git-correct diff is NOT built.**
The coordinator session cannot do git/build/import work on the repo checkout
(system execution-risk notice), so no worktree, no `git apply --check`, no
reverse-apply and no byte-identity check could be performed by the
coordinator. **The parent must build the diff** (same route as the #44115
diff) before filing. What this pack DOES contain, verified firsthand by the
coordinator: the live evidence (from the lane note, re-verified in batch 250),
the exact fix site, the proposed fix text, the regression-test list, the fresh
GitHub API dup screen (CLEAN, re-run for this pack), and the paste-ready PR
body. Do NOT file on the proposed fix text alone.

- Candidate: L777-C3 (lane L777, note
  `lanes/L777/NOTE-L777-python-cygrpc-10.md`, body SHA256 `e1405b2f…`, 488
  lines, High). Findings row in GRPC.xlsx: **1009**. Status: "Verified —
  live (PR pending)".
- Live verification (L777, re-verified firsthand by the coordinator in batch
  250): `poc_l777.py` / `run_l777.py`, fresh subprocess per test, r1 = r2;
  model `check_l777.py` **362/362 PASS ×2, byte-identical logs**. Three crash
  legs, all **rc=-11 ×2** with the same pin: C20 (stats_plugins), C26
  (unknown key `"arg6"`), C27 (server create) — si_addr=(nil), libc
  rip_off 0x173c5c, called from cygrpc +0x444225 (strlen-family AVX op).
  Key-independent: even an unknown key crashes. Live runtime: released
  grpcio 1.86.0 wheel, UDS + TCP-loopback only, no remote target.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are
  at that HEAD.
- **Wheel caveat (R-L686-2, parent-owned):** the crashes are live on the
  1.86.0 wheel, not on a master build. Re-verification against a master
  build is owed before filing.

## Issue

A bare `cygrpc._GrpcArgWrapper()` — constructed directly, never passed
through `_wrap_grpc_arg`, the only initializer — carries `arg.key == NULL`
and `type == 0`. Passed as ANY option value, it segfaults the process:
`_ChannelArg.c` copies the whole struct on the wrapper branch, discarding
the valid encoded key, and core then does `string_view(NULL)` →
`strlen(NULL)`. No hostile value is needed; no special key is needed.

## Root cause (pinned at HEAD 507a9537)

- `_ChannelArg.c` (`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:50-53`):
  the `_GrpcArgWrapper` branch copies the whole struct
  (`self.c_argument = value.arg`), including `arg.key`. A bare instance
  (never passed through `_wrap_grpc_arg`, which is the only initializer)
  carries `key == NULL` and `type == 0` — so the valid encoded key that
  `_ChannelArg` computed is thrown away and replaced by NULL.
- Core `ChannelArgs::FromC` → `Set` → `string_view(NULL)` → `strlen(NULL)`.
  The wheel's `cygrpc.so` is stripped; the faulting libc frame is a
  strlen-family AVX op called from cygrpc +0x444225.
- **Bypasses #44115 by construction:** the guard explicitly ALLOWS
  `_GrpcArgWrapper` instances (`not isinstance(value, _GrpcArgWrapper)` →
  raise; a wrapper passes). The magic-tuple form with a bare wrapper (C19
  diagnostic) raises TypeError — only the direct form crashes.

## Impact

Deterministic process crash (SIGSEGV) from a single option value, with no
hostile pointer and no special key — any key, including an unknown one,
crashes. Any Python code that constructs channel args from untrusted or
mis-typed data (e.g. a wrapper object deserialized or default-constructed
by mistake) hands an attacker a process kill switch, and the filed #44115
guard cannot stop it because the guard is designed to let wrappers through.

## Reproduction

```python
import grpc
from grpc._cython import cygrpc

# Bare wrapper: never initialized through _wrap_grpc_arg, arg.key == NULL.
grpc.insecure_channel(
    "localhost:8080",
    options=[("grpc.experimental.stats_plugins", cygrpc._GrpcArgWrapper())],
)  # SIGSEGV here (rc=-11), si_addr=(nil)
```

Also crashes: unknown key `"arg6"` (C26) and server creation (C27). The
magic-tuple form with a bare wrapper raises TypeError instead (C19) — only
the direct form crashes.

## Fix

**In the same function as #44115's guard** (`_ChannelArg.c`,
`arguments.pyx.pxi`), on the `_GrpcArgWrapper` branch, validate the
wrapper before copying it — a wrapper with a NULL key is never a legitimate
value — and always keep the encoded key:

```python
# _GrpcArgWrapper branch: reject a never-initialized wrapper, and never
# let the copied struct discard the encoded key.
if value.arg.key == NULL:
  raise TypeError(
      "Invalid _GrpcArgWrapper: uninitialized (NULL key)")
self.c_argument = value.arg
self.c_argument.key = encoded_key
```

Either half alone fixes the crash (the NULL check is the loud rejection;
the key overwrite is defense-in-depth against any other stale field in the
copied struct); both together are the robust fix.

**Parent decision (amend vs follow-up):** #44115 is still open, and this fix
lives in the exact function its guard lives in. Amending #44115 with the
wrapper validation is the natural route; a follow-up PR is the alternative.
Do NOT fold without the parent's decision. This pack does not fold anything.

## Tests

- New unit tests in `src/python/grpcio_tests/tests/unit/_channel_args_test.py`:
  a bare `_GrpcArgWrapper()` as the value for (a) a guarded key
  (stats_plugins), (b) an unknown key (`"arg6"`), (c) a server option —
  each must raise `TypeError` at channel/server creation, not crash.
- Positive control: a properly initialized wrapper (via `_wrap_grpc_arg`)
  must still construct a channel (same pattern as #44115's SSLSessionCache
  positive control).

## Fresh dup screen (coordinator, GitHub API, re-run for this pack)

- `repo:grpc/grpc _GrpcArgWrapper` → 7 hits. Closest by title, both
  body-checked firsthand by the coordinator: #26654 ("coredump in
  grpc_security_connector_from_arg()", gRPC 1.36.1, 2021 — a C++ coredump
  in `security_connector.cc:113` on reconnect, a different site and a
  different mechanism) and #7723 ("Invalid memory access in GRPC" —
  valgrind invalid read in `grpc_byte_buffer_destroy` / `Server::SyncRequest`,
  a different site). The other 5 (#33035, #32554, #34053, #20230, #2109)
  are unrelated by title. **CLEAN.**
- Own open PRs (23): #44115's guard explicitly allows `_GrpcArgWrapper`
  instances (verified firsthand from its diff), so it cannot catch this
  vector; no other open PR touches the wrapper branch. **CLEAN.**

## Relationship to earlier reports

- Same function as the filed PR #44115 (L715-C1..C10 + L686-C1), but a
  DIFFERENT vector: the guard's allow-list is the hole. Not a duplicate —
  no filed PR validates wrapper initialization.
- The magic-tuple form already raises TypeError (C19) — the direct form is
  the only crashing path, and this fix closes it.
- L777-C6 (`grpc.auth_context`, master-static-only) is NOT part of this
  pack — do NOT file it until the master-build live leg runs (R-L777-2).
- The wheel-caveat re-test checklist for this finding is R-L777-2(c) in the
  lane note §7: bare `_GrpcArgWrapper()` as any option value → expect
  SIGSEGV strlen(NULL) (the filed guard allows wrappers).

## Paste-ready PR body

**Title:** `[python] Reject uninitialized _GrpcArgWrapper values (NULL-key crash)`

**Body:**
A bare `cygrpc._GrpcArgWrapper()` — constructed directly, never passed
through `_wrap_grpc_arg` — carries `arg.key == NULL`. Passed as any option
value, `_ChannelArg.c` copies the whole struct on the wrapper branch,
discarding the valid encoded key, and core then does `string_view(NULL)` →
`strlen(NULL)`, crashing the process with SIGSEGV. No hostile value or
special key is needed: an unknown key (`"arg6"`) and server creation crash
the same way.

Reproduction (grpcio 1.86.0 wheel): pass a bare `_GrpcArgWrapper()` as the
value for any option to `grpc.insecure_channel` or `grpc.server`; the
process dies with SIGSEGV (si_addr=(nil)) in a strlen-family frame called
from cygrpc. The filed #44115 guard cannot stop this — it explicitly allows
`_GrpcArgWrapper` instances.

Fix: validate the wrapper on the `_GrpcArgWrapper` branch in `_ChannelArg.c`
(reject a NULL key with `TypeError`) and always keep the encoded key after
the struct copy. Adds regression tests asserting `TypeError` for a bare
wrapper as a guarded-key, unknown-key, and server-option value.

---
## Extensions (L805/L812/L817/L824/L828/L839/L845/L868) — appended 2026-12-05 ~16:45 PKT by the pack updater

All original pack text above is intact and unchanged. This section adds the
extension evidence from lanes L800, L805, L812, L817, L824, L828, L839, L845
and L868, so the pack is fileable without further extension. Every claim
below is grounded in the lane note cited; no extension form is asserted
without a lane-note source. All extension legs are live on the released
grpcio 1.86.0 wheel (the R-L686-2 wheel caveat carries to every leg below);
HEAD is 507a9537 throughout (no drift in any lane). Fix sites re-verified
firsthand by the updater at HEAD via raw.githubusercontent.com:
`arguments.pyx.pxi` wrapper/tuple branches (`_ChannelArg.c`),
`ChannelArgs::Set` / `FromC` (`channel_args.cc:130-153` — `Set` POINTER case
copies through `vtable->copy(p)` and stores whatever the copy returns;
`FromC` null-checks only the top pointer, then loops `num_args`),
`grpc_channel_args_find` strcmp (`:561`), strlen-based key build (`:694`),
`grpc.internal.*` drop (`:705-706`).

### L800 — magic-tuple form + 5 more keys (annotation to L777-C3)

Source: `lanes/L800/NOTE-L800-python-cygrpc-11.md` (check_l800.py PASS=506
FAIL=0 x2). L800-C4: H6/H7/H8 (magic tuple
`("grpc.python._cygrpc._GrpcArgWrapper", bare())` as channel / server /
unknown-key value) rc=-11 x2 + pin (si_addr=(nil), libc rip_off 0x173c5c —
identical to C20). Root cause: the tuple branch (`arguments.pyx.pxi:50-53`)
calls `_unwrap_grpc_arg`, which returns the bare wrapper's never-initialized
`arg` (key == NULL) and copies the whole struct — the same NULL-key
strlen(NULL) as the base pack, via the second encoding path. H1
(socket_factory), H2 (auth_context), H3 (internal.config_selector), H4
(server "arg7"), H5 (server socket_factory) all rc=-11 x2 — key-independence
confirmed on 5 more keys (H1 pinned, same libc offset). (No conflict with
the base pack's C19: C19 was a magic tuple with a NON-wrapper element[1] —
`EXC TypeError "Cannot convert CI to ... _GrpcArgWrapper"` — i.e. the
tuple's second element was type-checked; H6/H7/H8 carry a bare wrapper as
element[1] and crash.)

### L805 — magic-tuple bare wrapper extends to 6 more keys on SERVER options + 1 call-path form (annotation to L777-C3)

Source: `lanes/L805/NOTE-L805-python-cygrpc-12.md` (check_l805.py PASS=615
FAIL=0 x2). L805-C2: K1 (socket_mutator), K2 (server_call_tracer_factory), K3
(ssl_session_cache), K4 (xds_resource_name_generator), K5
(memory_allocator_factory), K6 (fake_resolver.response_generator) — all
server options, all rc=-11 x2 + pin (si_addr=(nil), libc rip_off 0x173c5c,
identical to H6/C20); K7 (socket_mutator + call) same pin. The crash is in
the Python option-encoding layer (strlen(NULL) on the bare wrapper's
never-initialized key), so it is key-independent and fires at server creation
for ANY key — with H7 (stats_plugins, L800) the remaining guarded keys are
now all covered on the server path. (L805-C3/K8 is the fetcher NUL leg — see
the L777-C2 pack.)

### L812 — magic form on the call path for the two remaining keys; NUL+magic combination (annotation to L777-C3)

Source: `lanes/L812/NOTE-L812-python-cygrpc-13.md` (check_l812.py PASS=534
FAIL=0 x2). L812-C1: L4 (client create+call, server_call_tracer_factory), L5
(client create+call, ssl_session_cache), L6 (server create+call,
server_call_tracer_factory), L7 (server create+call, ssl_session_cache) — all
rc=-11 x2 + pin (si_addr=(nil), libc 0x173c5c, insn `62 f1 7d 20`, identical
to H6/C20/K1–K7). With K7, the magic-tuple form now crashes on every guarded
key on both the client and the server call paths. L812-C2: L8 (server create,
NUL socket_mutator + magic), L9 (client create), L10 (server + call), L11
(client + call, NUL stats_plugins + magic), L12 (server + call, NUL
xds_client_channel_args + magic) — all rc=-11 x2 with the SAME magic pin.
The NUL truncation never gets a chance: option-value encoding (bare wrapper
→ NULL key → strlen(NULL)) fires first, so the combination does NOT escape
the #44115/#44110 guards differently from the plain magic form. Bound:
R-L800-5 CLOSED — nested `grpc.child_channel.args` construction does not
exist from Python (N1 list, N2 nested list inside `grpc.xds_client_channel_args`,
N3 dict — all encoder TypeErrors, x2); the read site is pinned at
`xds_transport_factory_grpc.cc:68` (null-checked; top-level key dropped at
creation, I14 rc=0). That bound is superseded for FORGED structs by L839-C1
below — the encoder rejects containers, but a ctypes-forged struct never
passes through the encoder.

### L817 — magic form on seven more shapes, incl. `external:`-value forms (annotation to L777-C3)

Source: `lanes/L817/NOTE-L817-python-cygrpc-14.md` (check_l817.py PASS=582
FAIL=0 x2). L817-C1: M4 (client, server_config_selector_provider key), M5
(server, same key), M7 (server, parent_call_arena key), M13 (grpclb path,
grpclb_balancer_addresses key), M15 (bare wrapper as an `external:` option
value), M17 (magic tuple as an `external:` option value), M21 (RLS path,
child_channel.args key) — all rc=-11 x2 + pin (signo=11, si_addr=(nil), libc
rip_off 0x173c5c, insn `62 f1 7d 20`, cygrpc return +0x444225 — the L777-C3
encoder site). No new guard is needed for these shapes: the crash is the
option-encoding strlen(NULL), which fires before any core read site is
reached. M15 is NOT a new chaotic-good trigger: its stack return is cygrpc
+0x444225, the encoder site — the crash happens while encoding the server
options, before `add_insecure_port` / BindExternal is ever reached (L805-C1
stays master-only, R-L805-2). L817-C2 reframes K11: ANY
`grpc.preferred_transport_protocols` value breaks binding in the wheel, not
just `cg3`. Closes (read sites, not magic forms): (a) ServerConfigSelectorProvider
read — M1/M2/M3 rc=0 CALL_OK:9, provider created only inside the xds fetcher
(`xds_server_config_fetcher.cc:1195`); (b) Arena reads — M6/M10/M11 rc=0,
M8/M9 TypeError, only Set site is C++ `server_callback.cc:92`; (c)
grpclb_balancer_addresses read — M12/M14 rc=0, only Set site is core
`SetGrpcLbBalancerAddresses`; (e) RLS `child_channel.args` read
(`rls.cc:1564`) — M19 rc=0 RPCERR:INVALID_ARGUMENT, identical to the M23
control. CORRECTION (L839-C3, below): the M19/M23 INVALID_ARGUMENT is the
service-config validation error (`No known policies in list: rls`) — the RLS
policy is absent from the wheel, so M19 proves nothing about RLS-code reach.
M21 itself stands: the magic-tuple crash fires at the encoder before any
policy code is involved.

### L824 — N23 subclass form, N28/N29 call-path forms, N33/N34/N37 xds-server-path forms (annotation to L777-C3)

Source: `lanes/L824/NOTE-L824-python-cygrpc-15.md` (check_l824.py PASS=673
FAIL=0 x2). L824-C1: N23 (a Python *subclass* of `_GrpcArgWrapper`, bare,
client option), N28 (magic tuple on the CALL path, client, stats_plugins key),
N29 (magic tuple on the CALL path, server, stats_plugins key), N33 (bare
wrapper as an `external:` option value on the xds-server path), N34 (magic
tuple as an `external:` option value on the xds-server path), N37 (bare
wrapper as a plain option value on the xds-server path, socket_mutator key)
— all rc=-11 x2 + pin (signo=11, si_code=1, si_addr=(nil), libc rip_off
0x173c5c, insn `62 f1 7d 20`, cygrpc return +0x444225). N23 proves the
`isinstance(value, _GrpcArgWrapper)` branch at `arguments.pyx.pxi:49-50`
catches subclasses too — subclassing does not escape the branch, so the
guard must cover subclasses, not just the exact type. N33/N34/N37 are NOT
new chaotic-good triggers (encoder crash before `add_insecure_port` /
BindExternal). Slice 2 note (NUL keys): the L824 claim that NUL-suffixed keys
cannot match (`"key\x00junk" != "key"`) is CORRECTED by L828-C3 — see the
L777-C2 pack; the N12–N22 legs stay clean for drop / null-check /
not-reached reasons. Slice 3: only bare/subclassed wrappers and the magic
tuple crash; `__int__`-returning-non-int / huge / negative objects and
`__index__`-only objects are clean encoder errors (N24/N25/N26/N30), and a
bare wrapper inside a nested dict is a clean dict-TypeError (N27) — the
encoder rejects the dict before touching the wrapper.

### L828 — O18–O20/O22 subclass forms, O5–O7 credentials-path forms, O12–O15 NUL-key forms, O67 forge equivalence (annotation to L777-C3)

Source: `lanes/L828/NOTE-L828-python-cygrpc-16.md` (check_l828.py PASS=1100
FAIL=0 x2). L828-C1: seventeen more magic-form legs, all rc=-11 x2 + the
identical magic pin (cygrpc return +0x444225): O1–O4 (magic tuple on the
xds-server path, stats_plugins / server_config_fetcher / auth_context /
resource_quota keys), O5–O7 (magic tuple on the credentials path: TLS client,
TLS server-side, composite channel credentials), O12–O13 (NUL-suffixed key +
magic tuple, xds-server path), O14–O15 (NUL-suffixed key + bare subclass
wrapper, xds-server path and client create), O16 (magic tuple, xds-server
path, server_call_tracer_factory key), O17 (bare wrapper, TLS server-side),
O18–O20/O22 (subclass forms: `__init__` trying `self.arg = 1`, `__new__`
override, `__int__` override, harmless `__init__` setting `self.x = 1`).
O18 proves the subclass `__init__` cannot touch the C struct: `self.arg = 1`
only sets a Python `__dict__` entry (verified live: struct bytes 16:48 stay
all zero), so the instance stays bare. List/tuple-container forms (O8–O11)
are clean TypeErrors — the encoder rejects lists/tuples before touching the
wrapper. L828-C5 (forge equivalence — the guard requirement): O67 (ctypes-forged
arg: key `grpc.experimental.stats_plugins`, type POINTER, value 0xdeadbeef,
VALID fake vtable built from CFUNCTYPEs) crashes rc=-11 x2 with the pin
BYTE-IDENTICAL to R1 (rip_off 0x66ad47, si_addr=0xdeadbeef, insn `48 8b 00`)
— the forged key reaches the exact `metrics.cc:184-188` client read site,
proving the wrapper path is equivalent to the `__int__` path once the struct
is non-zero. **Consequence for this pack's fix: a key-only NULL check would
NOT stop O67 — the guard must treat the wrapper struct as untrusted input
(validate key AND pointer/vtable provenance).** O68 (same forge, key
`grpc.internal.config_selector`) is CALL_OK:9 x2 — the forged internal key is
dropped by the precondition (L828-C4, `channel_args.cc:705-706`). O24 (same
forge with a NULL vtable) crashes at a DIFFERENT pin (cygrpc +0x440cea,
`call [r14]` with r14=0, si_addr=(nil)) — `ChannelArgs::Set(grpc_arg)` calling
`vtable->copy(p)` at FromC time (`channel_args.cc` Set POINTER case), i.e. a
construction artifact of the NULL vtable, NOT a new core read site. L828-C3
NUL correction is filed in the L777-C2 pack (NUL-suffixed option keys DO match
the exact lookup for C-originated args — strlen truncation at `:694`, strcmp
finder at `:561`).

### L839 — C1 nested-struct reach (P20/P21/P25/Q3/Q4) + C2 forge depth + C4/C5 encoder mechanism

Source: `lanes/L839/NOTE-L839-python-cygrpc-17.md` (check_l839.py PASS=1346
FAIL=0 x2). L839-C1: a ctypes-forged nested `grpc_channel_args` struct reaches
the known crash sites on three paths that bypass the top-level precondition.
P20/Q3 (nested `stats_plugins` hostile under `grpc.xds_client_channel_args`,
no-server and live-server) crash with the byte-identical R1 pin (cygrpc
+0x66ad47, si_addr=0xdeadbeef); P25 (nested `stats_plugins` hostile under
`grpc.experimental.grpclb_channel_args`) crashes with the same R1 pin — the
grpclb LB-channel creation reads it; P21/Q4 (nested `grpc.child_channel.args`
hostile under `xds_client_channel_args`) crash with the G3 FromC pin
(+0x440d61, si_addr=0xdeadbeef) — the `xds_transport_factory_grpc.cc:68`
read; P27 (nested entry with a NULL vtable) crashes at the FromC copy
(+0x440d89, `call [r14=0]`, si_addr=(nil) — a new offset, same shape as
O24's +0x440cea). The clean nested legs prove the shielding mechanism:
P22/P26/P29 (nested `grpc.internal.*` hostile) are clean because the drop
fires at the subsequent `grpc_channel_create` precondition, NOT at FromC —
and P28 (nested NUL-suffixed internal key) is clean too, proving the drop
sees the NUL-truncated key. No new primitive: every crash pin is byte-identical
to a known family pin — but the reach is new, and any guard that only
validates top-level encoder values leaves this path open to an in-process
struct forger (same threat model as the O67 forge). P23/P24 (nested structs
under RLS `child_channel.args`) are clean by NOT-REACHED — the RLS policy is
absent from the wheel (L839-C3), so no RLS code ever consumes the nested
struct. L839-C2 (forge depth): P30 (forged wrapper, `server_config_fetcher`,
server+call) and P55 (Decimal hostile, same key) crash with the fetcher Ref
pin (+0x615717, si_addr=0xdeadbef7 — the O64 pin, +8 address); P31/P32
(forged wrapper, factory key, TLS server-side and TLS client) crash with the
L777-C4 pin (+0x430e70, si_addr=0xdeadbeef); P33 (forged wrapper as an
`external:` value) crashes with the chttp2 write pin (+0x29b97e,
si_addr=0xdeadbeef). P34 (copy returns 0x11111111, input 0xdeadbeef) crashes
at R1 with si_addr=0x11111111 and P36 (input 0x22222222, copy returns
0xdeadbeef) crashes at R1 with si_addr=0xdeadbeef — **the read site sees the
COPIED pointer, never the input pointer**; P35 (copy returns NULL) is
CALL_OK:9 — the null-check sees the copied pointer too. Q1 (forged wrapper
under the fake-resolver key, LOGICAL_DNS) crashes with the pin byte-identical
to E1 (+0x5fb3b2, si_addr=0xdeadbef7); Q2 (copy returns 0x11111111 on the
same site) crashes with si_addr=0x11111119 — the copied pointer +8, i.e. the
Ref() increment dereferences the copied pointer. P37 (forged fetcher wrapper
on the CLIENT path) is CALL_OK:9 — the fetcher read is server-side only.
**Guard consequence (R-L839-3): the guard must validate the COPIED
pointer/vtable provenance (P34/P36/Q2) and cover FromC-arriving pointers,
not just top-level encoder values.** L839-C4/C5 (encoder mechanism): the int
branch is C-int-capped (P56/P58 clean INTEGERs at 2**31-1; P57/P44 clean
OverflowErrors at 2**31/2**40); Decimal/Fraction/numpy reach POINTER via
`__int__` (P40/P42/P46 crash at R1); NaN/±inf are clean encoder errors
(P49/P51/P52/P53); a bool subclass is impossible in Python (P54). L839-C3
corrections (filed in the L777-C2 pack): the L824 slice-2 close text is
corrected (N12/N15 were EXACT keys all along; legs stay closed for drop /
not-reached / policy-absence, never key mismatch) and the L817 M19 reading
is corrected (RLS/autosharding policies absent from the wheel — M19's
INVALID_ARGUMENT is the validation error, not a policy baseline).

### L845 — C1 two-level nested reach (R1/R4/S2/S4) + C2 valid-object pass-through

Source: `lanes/L845/NOTE-L845-python-cygrpc-18.md` (check_l845.py PASS=1346
FAIL=0 x2; check_l845_new.py PASS=438 FAIL=0 x2). L845-C1: a ctypes-forged
nested `grpc_channel_args` struct reaches the known crash sites TWO LEVELS
deep, on the client AND the server path, and nothing validates the nested
pointer before the read. R1 (outer `child_channel.args` → inner
`{stats_plugins: hostile}`, no-server xds path) crashes with the byte-identical
R1 pin (+0x66ad47, si_addr=0xdeadbeef); S4 is the same two-level reach on the
live-xds client path (same pin). R2 (the `child_channel.args` VALUE itself
hostile) crashes at the level-2 FromC loop head (+0x440d61, si_addr=0xdeadbeef).
R4 (child copy returns a DIFFERENT struct carrying `stats_plugins` hostile)
crashes at R1 — the copy decides the level-2 struct. R3 (child entry with a
NULL vtable) crashes at the level-1 Set copy call (+0x440d89, `call [r14=0]`,
si_addr=(nil)). R5 (child copy returns NULL) is clean (RPCERR:UNAVAILABLE —
the level-2 FromC is skipped). R19 (inner struct with a hostile entry PLUS an
int entry) crashes at R1; R18 (inner `num_args=0`) and R20 (inner int-entry
only) are clean — FromC honors `num_args` exactly. R9/R10 (NUL-suffixed keys
INSIDE the forged struct) crash at R1 — NUL matches at both lookup levels.
R61 (nested struct with a NUL internal key PLUS `stats_plugins` hostile)
crashes at R1 — FromC copies every entry including internal ones; the drop
fires later, at channel creation. R11 (two-level nesting under
`grpclb_channel_args`) is clean — the inner struct is never re-read (the LB
channel runs pick_first). Server side: R25 (exact hostile
`xds_client_channel_args` on an xds server) crashes at the SAME FromC pin
(+0x440d61) at construction; S1 is the same on the started-server path; S2
(nested `stats_plugins` on the started xds server) crashes at R1 and S3
(nested `child_channel.args` hostile-ptr) crashes at +0x440d61. The guard
implication: PR #44115 guards the ENCODER (`arguments.pyx.pxi`); nested
structs never pass through the encoder, and a forged wrapper WITH a valid
fake vtable passes any "has a vtable" check — the only gate is the vtable
copy indirection itself, and it forwards whatever the copy returns. L845-C2
(valid-object pass-through): R14 (top-level `stats_plugins`, copy returns
page1 whose [0] points at a second zeroed page — a well-formed EMPTY
`StatsPluginList`) is CALL_OK:9; R32 is the same on the server path; R15 is
the nested form. R13/R16 (copy returns a single zeroed page) crash at the
SECOND deref of `**stats_plugin_list` — a NEW offset, client +0x66ad4a
(`48 8b 18`, si_addr=(nil)); R33 is the server form at +0x66b388. S6 (forged
fake-resolver wrapper, copy returns an mmap-backed page1[0]=page2 object)
PASSES the :754 Ref and dies only at teardown with `free(): invalid pointer`
(SIGABRT, rc=-6, twice); S7 (same forgery, malloc-backed heap buffers)
traverses the whole :754 path with NO crash at all (RPCERR:DEADLINE_EXCEEDED
twice) — proving the :754 read executed and passed. R35 (factory copy returns
a zeroed page, TLS client) crashes at a NEW offset +0x430e94 (`48 8b 58 10`,
si_addr=0x10) — the vtable-slot load for `CreateMemoryAllocator` (slot
+0x10) through a NULL vtable. **Guard consequence (R-L845-1): the guard must
validate vtable/pointer provenance at FromC/Set, not just top-level encoder
values.** L845-C3 corrects L839-C4: the `__int__` path IS capped by `size_t`
(smuggle range exactly [0, 2**64-1]; R42/R59 Decimal 2**63 crash with
si_code=128, non-canonical #GP).

### L868 — C1 :754 vtable dead + C2 LOGICAL_DNS completed call + C3 guard-shape matrix

Source: `lanes/L868/NOTE-L868-python-cygrpc-19.md` (check_l868_new.py PASS=50
FAIL=0 x2; L845 checkers re-run PASS=1346/438). L868-C1: a forged
fake-resolver object whose C++ vtable slot holds garbage traverses the whole
:754 path exactly like the well-formed S7 forgery — no virtual dispatch ever
touches the object. T1 (malloc-backed, vtable slot 0x11111111) is
RPCERR:DEADLINE_EXCEEDED, clean exit, zero `free()` errors, x2 — byte-identical
to S7. T2 (mmap-backed, same garbage vtable) is rc=-6 with `free(): invalid
pointer`, x2 — byte-identical to S6. If any virtual call had touched the
object, T1/T2 would SIGSEGV at 0x11111111; instead T2 dies in `free()` exactly
as S6 did, proving the teardown death is the `delete`/`free()` of the adopted
address, not a vtable dispatch. Mechanism at HEAD: `FakeResolverResponseGenerator`
is `final : public RefCounted<...>`; `Ref()`/`Unref()` are non-virtual
(`ref_counted.h`, `Unref()` → `UnrefDelete` → `delete p` — a `delete` on a
final-class pointer devirtualizes the destructor call, so the object vtable is
never read); `SetFakeResolver` and `ReresolutionRequested` are non-virtual.
A real vtable is UNOBTAINABLE from the wheel (stripped cygrpc `.so`: `nm`
reports 0 `FakeResolverResponseGenerator` symbols) AND UNOBSERVABLE. **Guard
consequence: any provenance check must target the `grpc_arg_pointer_vtable`,
never the C++ object vtable.** L868-C2: a LOGICAL_DNS call CAN complete
in-sandbox when DNS yields a reachable address — T3 (no forgery; hostname
`ip6-localhost`, echo server on `[::1]:18001`) is CALL_OK:10, x2 — the 10
bytes are exactly `echo:` + the 5-byte request. c-ares consulted `/etc/hosts`
(`::1 ip6-localhost`). The only missing step for a forged completed call is
feeding the generator a response via `SetResponseAndNotify`, blocked on two
independent grounds: no symbol access (stripped wheel) and no
Python-constructible `Resolver::Result` (passed by value, no exported
factory). Feed leg carried as R-L868-1 (C++ helper against a master build,
parent-owned). L868-C3 (guard-shape matrix — the decisive evidence for this
pack): the #44115 encoder guard stops only top-level non-wrapper POINTER
values for its 9 listed keys (`stats_plugins`, `socket_mutator`,
`mitigation_engine_provider`, `authorization_policy_provider`,
`xds_client_channel_args`, `fake_resolver.response_generator`,
`resource_quota`, `grpclb_channel_args`, `child_channel.args`) and does NOT
stop nested structs (R1/R4/S2/S4), forged wrappers WITH a valid fake vtable
(Q1/S6/S7/T1/T2 pass), or NUL-suffixed keys (R9/R10 crash at R1). The
L777-C1/C4/C5 keys are absent from the tuple, so even the top level is
incomplete. A "has a vtable" check (reject NULL vtable only) stops only the
R3-shaped level-1 NULL-vtable crash (+0x440d89, `call [r14=0]`, si_addr=(nil))
and nothing else — every forgery in this family carries a non-NULL
ctypes-built vtable and passes it. **ONLY FromC/Set recursive validation of
each entry AND the struct a copy returns stops R1/R4/S2/S4** — G3 proves the
guard must validate the RETURNED struct (a copy returning a struct whose
header says `num_args=0`, hostile entry bytes present, is clean —
RPCERR:UNAVAILABLE — FromC honors the returned struct's `num_args`, not the
pointer's); G4 proves a benign copy-return passes (RPCERR:UNAVAILABLE) — the
guard must be per-entry, and the copy-return is the unit of validation; G2
proves benign nested content (int + string entries) passes live, so
recursive validation has no false positive on structure alone — the
discriminator is pointer provenance, not nesting; G1 proves reach stops at 2
levels (three-level nesting is RPCERR:UNAVAILABLE, never read — the created
channel is plain), so per-FromC-call validation suffices and no separate
depth limit is needed. **A `num_args` cap cannot be the guard**: core has no
size information for the returned buffer (which is exactly why R-L845-4 has
no deterministic harness — carried unchanged).

### Updated guard-shape statement (L777-C3)

The base fix stands and is extended, not replaced. The encoder-side half
(`_ChannelArg.c`, `arguments.pyx.pxi`) must: (1) reject a wrapper with a NULL
key (`TypeError`) and always keep the encoded key after the struct copy —
this closes the direct form (C20/C26/C27), the magic-tuple form (H6/H7/H8,
K1–K7, L4–L7, M4/M5/M7/M13/M15/M17/M21, N28/N29, O1–O7/O12–O17), the
subclass forms (N23, O18–O20/O22 — `isinstance` already catches subclasses;
a subclass `__init__` cannot write the C struct, O18), the NUL-key + magic
combos (L8–L12, O12–O15), and every option-accepting entry point the legs
cover (client, server, xds-server, TLS client/server-side, composite
credentials, call path). (2) It must NOT be a key-only NULL check: O67
proves a forged wrapper with a valid fake vtable and a hostile pointer
reaches the exact R1 read site, so the check must validate the wrapper
struct's pointer/vtable provenance. But the encoder half alone is
INCOMPLETE, and this pack now says so explicitly: it cannot stop pointers
arriving inside a forged nested `grpc_channel_args` (L839-C1 P20/P21/P25/Q3/Q4,
L845-C1 R1/R4/S2/S4 — nested structs never pass through the encoder), and it
cannot stop a forged wrapper whose fake vtable's copy returns a different
pointer (L839-C2 P34/P36/Q2 — the read site sees the COPIED pointer). The
complete fix therefore ALSO needs FromC/Set-level recursive validation:
validate each entry's pointer/vtable provenance AND the struct a copy
returns, per FromC call (L868-C3 — the ONLY shape that stops R1/R4/S2/S4).
A has-a-vtable check stops only R3; a `num_args` cap cannot be the guard; the
provenance check must target the `grpc_arg_pointer_vtable`, never the C++
object vtable (L868-C1 — the :754 object vtable is dead). Valid-object
pass-through (L845-C2 R14/R32/S6/S7) shows there is no validation beyond
dereference anywhere on these paths today — a well-formed forged object
passes the reads outright, which is why provenance validation (not shape
validation) is the required guard. The amend-vs-follow-up decision for #44115
remains parent-owned; this pack does not fold anything. Regression tests to
add (extending the base list): magic-tuple bare wrapper on the call path
(L4–L7/N28/N29), on the credentials path (O5–O7), on the xds-server path
(O1–O4/N33/N34/N37/O12–O16), subclass forms (N23/O18–O20/O22), NUL-key +
magic combos (L8–L12/O12–O15), and `external:`-value forms (M15/M17/N33/N34)
— each must raise `TypeError` at channel/server creation, not crash.

### Fresh dup screen (pack updater, GitHub API, re-run for this extension, 2026-12-05 ~16:4x PKT)

- `repo:grpc/grpc _GrpcArgWrapper` → **7 hits** — the same set as the base
  pack (#33035, #32554, #34053, #7723, #20230, #26654, #2109); closest
  #26654 and #7723 were already body-checked in the base pack as different
  sites/mechanisms.
- `repo:grpc/grpc ChannelArgs FromC NUL` → **0 hits**.
- `repo:grpc/grpc forged channel args nested` → **6 hits**, all unrelated
  by title (#17935, #21417, #33174, #7458, #19670, #466 — docs / channel-arg
  plumbing, none a nested-struct crash or a wrapper forgery).
- `repo:grpc/grpc NUL channel arg key` → **2 hits**, both unrelated by
  title (#17935, #2817).
- Own open PRs: the `search_issues` tool forces `is:issue`, so it cannot
  list PRs (it returned only issue #44099); the own-PRs count was confirmed
  by a direct unauthenticated `api.github.com/search/issues` call with
  `type:pr state:open` (same method as the L845/L868 lane dup screens):
  **24 open PRs**, including #44115 (open, encoder-only guard — the
  extensions bypass/extend it by construction: nested structs never pass
  the encoder, forged wrappers WITH a valid fake vtable pass it, NUL keys
  bypass it), #44116, #44112 (NULL-key strlen — the base vector, different
  from the nested/forge extensions), #44111 (C++ fetcher-vtable Ref guard,
  different site), #44110 (event_engine guard, different key). No own PR
  validates wrapper initialization, nested-struct provenance, or
  FromC/Set copy-returned structs. **CLEAN.**
- Note: one own-PRs search hit a 403 rate limit mid-screen; retried after
  ~35 s and succeeded. The upstream queries above were unaffected. (The
  L845 and L868 lanes ran their own fresh dup screens with the same
  conclusion: no upstream coverage of the nested-struct reach or the
  FromC-validation question; #44115 is encoder-only and does not
  dup-block these extensions.)

### Ungrounded items

None. Every extension form listed in the coordinator's brief for this pack
was grounded in a lane note read firsthand (L800, L805, L812, L817, L824,
L828, L839, L845, L868). No form was asserted without a source.
