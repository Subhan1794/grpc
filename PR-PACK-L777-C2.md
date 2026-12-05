# PR PACK — L777-C2 (HIGH): NUL-byte option keys bypass the filed Python-side guards (#44115 / #44110)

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

- Candidate: L777-C2 (lane L777, note
  `lanes/L777/NOTE-L777-python-cygrpc-10.md`, body SHA256 `e1405b2f…`, 488
  lines, High). Findings row in GRPC.xlsx: **1008**. Status: "Verified —
  live (PR pending)".
- Live verification (L777, re-verified firsthand by the coordinator in batch
  250): `poc_l777.py` / `run_l777.py`, fresh subprocess per test, r1 = r2;
  model `check_l777.py` **362/362 PASS ×2, byte-identical logs**. Six crash
  legs, all **rc=-11 ×2** with ptrace pins: B1 stats_plugins (0x66ad47),
  B2 socket_mutator (0x6c5560, si_addr=0xdeadbef7), B3 resource_quota
  (0x4fc438, si_addr=0xdeadbf0f — the L686-C1 pin), B5 event_engine
  (0x4485ba), B6 grpclb_channel_args (0x440d61, the L757-C2 pin), B7 str-key
  stats_plugins (0x66ad47). Control B9 (mid-NUL key
  `grpc.server\x00_config_fetcher`) rc=0 — the crash comes from truncation
  TO the real key, not from the junk suffix. Live runtime: released grpcio
  1.86.0 wheel, UDS + TCP-loopback only, no remote target.
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. All pins below are
  at that HEAD.
- **Wheel caveat (R-L686-2, parent-owned):** the crashes are live on the
  1.86.0 wheel, not on a master build. Re-verification against a master
  build is owed before filing.

## Issue

The Python-side guards filed in #44115 and #44110 compare the FULL option
key bytes, but core truncates keys at the first NUL byte. A key such as
`b"grpc.experimental.stats_plugins\x00junk"` misses every exact-match guard
while core reads it as the real key `grpc.experimental.stats_plugins` — so
the hostile `__int__` value reaches the POINTER branch and crashes the
process exactly as if the guard did not exist.

## Root cause (pinned at HEAD 507a9537)

- `ChannelArgs::FromC` (`src/core/lib/channel/channel_args.cc:145-150`) →
  `Set(grpc_arg)` (`:130-144`) → `Set(absl::string_view, ...)` with
  `string_view(const char*)` — a C-string view, i.e. **strlen-truncated at
  the first NUL**. The Python guards never see the truncated key.
- #44115's guard: `encoded_key in (...)` (exact bytes) and
  `encoded_key.startswith(b"external:")` (prefix). A NUL-suffixed key is
  not `in` the tuple, so it passes. #44110's guard:
  `encoded_key == GRPC_ARG_EVENT_ENGINE` (exact bytes) — same miss.
- What is NOT a bypass (verified live in the lane): B4
  (`server_config_fetcher` NUL key) also crashes on the wheel, but it is
  NOT a #44111 bypass — #44111's C++ vtable check looks the arg up AFTER
  truncation, so it still catches it. B8 (`external:` NUL key) also crashes
  on the wheel but is NOT a #44115 bypass — that guard uses
  `startswith(b"external:")`, which a NUL-suffixed key still satisfies.
- `_encode` (`grpc_string.pyx.pxi:32-40`): bytes pass through unchanged
  (NULs included); str → utf-8 (NULs preserved). NUL keys reach core
  intact.

## Impact

The #44115/#44110 guards — the fix for a deterministic SIGSEGV family —
are bypassable with a single `\x00` byte appended to the key. Six guarded
keys crash again (stats_plugins, socket_mutator, resource_quota,
event_engine, grpclb_channel_args, plus the str-key form). The bypass is
not theoretical: every leg is a live rc=-11 with the same pins as the
original findings.

## Reproduction

```python
import grpc

class Evil:
    def __int__(self):
        return 0xdeadbeef

# Bypasses the #44115 guard (exact-match tuple) — crashes with SIGSEGV.
grpc.insecure_channel(
    "localhost:8080",
    options=[(b"grpc.experimental.stats_plugins\x00junk", Evil())],
)
```

Any of the six keys above, bytes or str form, with a NUL-suffixed key,
crashes the same way. Control: a mid-NUL key that truncates to an unknown
key (`grpc.server\x00_config_fetcher`) does not crash (B9, rc=0).

## Fix

**In the same function as #44115's guard** (`_ChannelArg.c`,
`arguments.pyx.pxi`), reject any key containing a NUL byte before the guard
comparisons — a NUL can never appear in a legitimate channel-arg key, and
loud rejection is safer than silently truncating:

```python
if b"\x00" in encoded_key:
  raise TypeError(
      "Channel-arg keys must not contain NUL bytes: {!r}".format(
          encoded_key))
```

(Alternative, equivalent: truncate `encoded_key` at the first NUL before
the guard comparisons, so the guards see exactly the key core will see.
Rejection is preferred — it is loud, and it closes the whole class rather
than one comparison.)

**Parent decision (amend vs follow-up):** #44115 is still open, and this fix
lives in the exact function its guard lives in. Amending #44115 with the
NUL-key rejection is the natural route; a follow-up PR is the alternative.
Do NOT fold without the parent's decision. This pack does not fold anything.
Note: the fix must ALSO cover #44110's event_engine guard (same function,
same NUL check covers both — one check before both guards).

## Tests

- New unit tests in `src/python/grpcio_tests/tests/unit/_channel_args_test.py`,
  one per bypassed key (stats_plugins, socket_mutator, resource_quota,
  event_engine, grpclb_channel_args, plus the str-key form): a NUL-suffixed
  key with a hostile `__int__` value must raise `TypeError` at channel /
  server creation.
- Negative control: a NUL-suffixed key for an UNGUARDED key (e.g.
  `b"grpc.server\x00_config_fetcher"`) must also raise `TypeError` (the
  rejection is key-independent) — or, if the truncation alternative is
  chosen, must not crash.

## Fresh dup screen (coordinator, GitHub API, re-run for this pack)

- `repo:grpc/grpc ChannelArgs FromC NUL` → **0 hits**.
- `repo:grpc/grpc _GrpcArgWrapper` → 7 hits. Closest by title, both
  body-checked firsthand by the coordinator: #26654 ("coredump in
  grpc_security_connector_from_arg()", gRPC 1.36.1, 2021 — a C++ coredump
  in `security_connector.cc:113` on reconnect, a different site and a
  different mechanism) and #7723 ("Invalid memory access in GRPC" —
  valgrind invalid read in `grpc_byte_buffer_destroy` / `Server::SyncRequest`,
  a different site). The other 5 (#33035, #32554, #34053, #20230, #2109)
  are unrelated by title. **CLEAN.**
- Own open PRs (23): #44115's exact-match guard is bypassed by construction
  (verified firsthand from its diff — `encoded_key in (...)` on full
  bytes); #44110's `==` guard likewise; #44111's C++ check is NUL-proof
  by design (post-truncation lookup) and is not bypassed. **CLEAN.**

## Relationship to earlier reports

- Direct follow-on to the filed PR #44115 (L715-C1..C10 + L686-C1) and
  #44110 (L708-C1): same guard, same function, bypassed by a NUL byte.
  Not a duplicate — no filed PR rejects NUL-containing keys.
- B4/B8 are explicitly NOT bypasses of #44111/#44115 and are recorded here
  so a reviewer does not over-claim.
- L777-C6 (`grpc.auth_context`, master-static-only) is NOT part of this
  pack — do NOT file it until the master-build live leg runs (R-L777-2).
- The wheel-caveat re-test checklist for this finding is R-L777-2(b) in the
  lane note §7: any NUL-suffixed guarded key + hostile `__int__` → expect
  TypeError ONLY IF the merged guard also rejects NUL-suffixed keys (the
  filed guards do not — this is the point of the row).

## Paste-ready PR body

**Title:** `[python] Reject NUL bytes in channel-arg keys (guard bypass)`

**Body:**
The Python-side guards in #44115 and #44110 compare the full option key
bytes, but core truncates keys at the first NUL byte
(`ChannelArgs::FromC` → `absl::string_view(const char*)`). A key such as
`b"grpc.experimental.stats_plugins\x00junk"` therefore misses every
exact-match guard while core reads it as the real key — the hostile
`__int__` value reaches the POINTER branch and the process crashes with
SIGSEGV exactly as if the guard did not exist.

Reproduction (grpcio 1.86.0 wheel): six guarded keys crash live with a
NUL-suffixed key (stats_plugins, socket_mutator, resource_quota,
event_engine, grpclb_channel_args, str-key stats_plugins), all rc=-11
with the same pins as the original findings. A mid-NUL key truncating to
an unknown key does not crash.

Fix: reject any channel-arg key containing a NUL byte in `_ChannelArg.c`,
before the guard comparisons — a NUL can never appear in a legitimate key.
Adds a regression test per bypassed key asserting `TypeError`. The
`external:` prefix guard and the C++ #44111 check are unaffected (the
former already catches NUL-suffixed `external:` keys; the latter looks the
arg up post-truncation).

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
`arguments.pyx.pxi` wrapper/tuple branches (`_ChannelArg.c`), `ChannelArgs::Set`
/ `FromC` (`channel_args.cc:130-153`), `grpc_channel_args_find` strcmp
(`:561`), strlen-based key build (`:694`), `grpc.internal.*` drop (`:705-706`).

### L800 — NUL bypass extends to 7 more keys + the whole server path (annotation to L777-C2)

Source: `lanes/L800/NOTE-L800-python-cygrpc-11.md` (check_l800.py PASS=506
FAIL=0 x2). Fourteen new live legs, all rc=-11 x2 + pins — G3
xds_client_channel_args (0x440d61, E12 pin), G4 fake_resolver.response_generator
(0x5dfb13, FakeResolverResponseGenerator::Ref), G6 server_call_tracer_factory
(0x64c1a3), G7 ssl_session_cache (0x68ed70, SslSessionLRUCache::Ref), G8
xds_resource_name_generator (0x63fb62, A13 pin), G9 memory_allocator_factory
(0x430e70, A11 pin), E14 TEST_ONLY fake-generator + LOGICAL_DNS (0x5fb3b2,
E1 pin), and server-side legs G12 mitigation_engine_provider (0x29b464),
G13 event_engine (0x4711c6), G14 authorization_policy_provider (0x4e53ef),
G16 resource_quota (0x61590c), G17 stats_plugins (0x66b385), G18 socket_mutator
(0x6c5560, B2 pin). Same bypass as the base pack: the filed guards compare
full Python bytes while `ChannelArgs::FromC` truncates at the first NUL.
Bound: G2/G19 (client authorization_policy_provider, plain + NUL) are rc=0
CALL_OK:9 — L715-C5 was server-only; no client-side reader exists for the
provider key.

### L805 — server_config_fetcher NUL key on the server path WITH a call (annotation to L777-C2)

Source: `lanes/L805/NOTE-L805-python-cygrpc-12.md` (check_l805.py PASS=615
FAIL=0 x2). L805-C3: K8 rc=-11 x2 + pin (si_addr=0xdeadbef7, rip_off
0x615717, the I15 pin). The base pack's B4 was create-only; K8 confirms the
call path too. (L805-C2/K1–K7 are magic-tuple legs — see the L777-C3 pack.)

### L812 — NUL keys on the reading paths; NUL+magic combination; path-dependence bound

Source: `lanes/L812/NOTE-L812-python-cygrpc-13.md` (check_l812.py PASS=534
FAIL=0 x2). L812-C3: L13 (xds server + call, NUL xds_resource_name_generator)
rc=-11 x2 + pin (si_addr=0xdeadbef7, rip_off 0x63fb62 — the G8 pin, which was
create-only); L14 (TLS server-side + call, NUL memory_allocator_factory)
rc=-11 x2 + pin (si_addr=0xdeadbeef, rip_off 0x430e70 — the G9 pin, which was
client-side). L812-C2: L8–L12 (NUL key + magic-tuple bare wrapper, server/client
create and call paths) all rc=-11 x2 with the MAGIC pin (libc 0x173c5c,
si_addr=(nil)) — value encoding (strlen(NULL)) fires before key truncation,
so the combination escapes the guards no differently from the plain magic
form (filed under L777-C3, recorded here so the NUL fix is not over-claimed
as covering it). Bound (L812-N1): L1 (NUL xds_client_channel_args, plain
server + call), L2 (NUL xds_resource_name_generator), L3 (NUL
memory_allocator_factory), L15 (xds server + call, NUL memory_allocator_factory)
are all rc=0 CALL_OK:9 x2 — the NUL bypass fires only where the truncated key
is actually READ on that path. The bypass is path-dependent, not universal.

### L817 — NUL-provider close; K11 reframe (no new NUL crash legs)

Source: `lanes/L817/NOTE-L817-python-cygrpc-14.md` (check_l817.py PASS=582
FAIL=0 x2). M3 (NUL server_config_selector_provider key, server + call) is
rc=0 CALL_OK:9 — the provider is created only inside the xds fetcher and no
Python option key sets it (close (a)). L817-C2 corrects the L805 K11 reading:
ANY `grpc.preferred_transport_protocols` value (including plain `"http2"`,
M22) breaks `add_insecure_port` in the 1.86.0 wheel — K11 never proved "cg3
is unregistered"; the L805-C1 BindExternal write stays wheel-unreachable
either way.

### L824 — slice-2 NUL keys: legs clean, mechanism claim CORRECTED (see L828-C3/L839-C3 below)

Source: `lanes/L824/NOTE-L824-python-cygrpc-15.md` (check_l824.py PASS=673
FAIL=0 x2). N12–N22 (NUL forms of grpclb_balancer_addresses, child_channel.args,
config_selector, retry_throttler, xds_certificate_provider, lame_filter_error,
sidechannel.channel_factory, subchannel_pool, service_config_obj — server,
call and xds paths) are all rc=0 with CALL_OK:9 or the path baseline. The
L824 note explained this as "ChannelArgs keys are length-delimited
string_views, so `"key\x00junk" != "key"` at `GetVoidPointer`" — that
mechanism claim is WRONG and is corrected by L828-C3 (below) and L839-C3
(below). The legs stay CLOSED as live results; only the reason changes.

### L828 — L828-C3 CORRECTION: NUL-suffixed option keys DO match the exact lookup for C-originated args

Source: `lanes/L828/NOTE-L828-python-cygrpc-16.md` (check_l828.py PASS=1100
FAIL=0 x2). The base pack's own mechanism text (core truncates keys at the
first NUL in `FromC`) was already correct; the correction targets the L824
slice-2 close text, which this pack now adopts in corrected form. Static
mechanism at HEAD: `ChannelArgsBuiltinPrecondition` builds the key as
`absl::string_view key = src->args[i].key` (`channel_args.cc:694` — `char*`
→ `string_view` is strlen-based, NUL-truncating), `ChannelArgs::Set(grpc_arg)`
takes `arg.key` (`char*`, same truncation), and the C finder
`grpc_channel_args_find` uses `strcmp` (`channel_args.cc:561`). Live proof:
G3 (NUL `xds_client_channel_args`, hostile int) crashes in
`ChannelArgs::FromC(0xdeadbeef)` (pin rip_off 0x440d61, si_addr=0xdeadbeef);
O35/O37 (NUL `stats_plugins`, hostile int, xds-server / TLS client) crash
with the metrics-deref pins (0x66b385 / 0x66ad47), same as the exact-key
O34/O36; O33 (NUL factory key, xds-server TLS) crashes with the L777-C4 pin
(+0x430e70). The N12–N22 legs stay CLEAN, but the reason is (a) the
`grpc.internal.*` drop (L828-C4: `channel_args.cc:705-706`, applied at
`channel_create.cc:168/198/260`, `server.cc:2423`,
`xds_server_config_fetcher.cc:1352`), (b) null-checked reads, (c)
read-not-reached on those paths — NOT key mismatch. Any pack text relying
on "NUL keys can't match" is wrong; this pack contains no such claim.
Related L828 legs: O30 (NUL `external:` name + hostile int, xds-server path)
and O31 (`add_secure_port("external:...")` + hostile int) crash with the
chttp2 write pin (+0x29b97e, si_addr=0xdeadbeef, `chttp2_server.cc:551`) —
the NUL-suffixed external name matches because the stored key truncates at
conversion (L777-C1 family annotation, not a C2 leg).

### L839 — L839-C3 corrections to the L824 slice-2 close; NUL-matching positive controls on five paths

Source: `lanes/L839/NOTE-L839-python-cygrpc-17.md` (check_l839.py PASS=1346
FAIL=0 x2). (a) N12/N15 were EXACT keys all along — the L824 note
misdescribed them as NUL (the L824 poc code has no `\x00junk` there). The
exact forms P1–P10 are all clean, and the NUL forms P1/P4 are clean too.
Re-explanation: internal.* keys (P1/P4/P5/P6/P7/P8/P9) are dropped;
`child_channel.args` (P2/P3) is not-reached on plain client/server paths
(its only consumers are the xds-transport and RLS FromC sites);
`sidechannel.channel_factory` (P10) is policy-absent (see (b)). Positive
controls P11–P14 (NUL `stats_plugins` hostile) crash with the R1 pin on the
client, server, RLS-config and autosharding-config paths, proving NUL keys
match on every one of those paths; P15 (NUL `stats_plugins` on the `""` lame
target) ALSO crashes with the R1 pin — user args ARE read on the lame path
(the metrics read at channel creation precedes the lame fallback); only the
`lame_filter_error` arg itself is discarded (fresh args in
`grpc_lame_client_channel_create`, `channel_create.cc:234`). (b) The RLS and
autosharding LB policies are NOT in the 1.86.0 wheel at all (live:
`INVALID_ARGUMENT: ... No known policies in list: rls/autosharding`) — so
M19/M20/M23/P66 (RLS) and N20/P10/E16/E17 (autosharding) never ran a line of
policy code; their INVALID_ARGUMENT is the service-config validation error,
not a policy baseline. (c) The L812 NUL legs need no correction (already
path-dependent); G11 (NUL `socket_factory`, clean) is re-explained as
not-reached (a UDS call never opens a TCP socket), with P11 as the same-path
NUL-matching control. Further NUL-matching confirmations this lane: P63 (NUL
external name + hostile int, `add_secure_port`) crashes with the chttp2 pin
(L757-C1 annotation); P64 (NUL `grpclb_channel_args` hostile, grpclb static
path) crashes with the FromC pin (+0x440d61, R9 annotation); P70 (exact
`xds_client_channel_args` hostile, bootstrap-option route) crashes with the
FromC pin (G3 annotation).

### L845 — NUL keys match at BOTH lookup levels inside forged nested structs

Source: `lanes/L845/NOTE-L845-python-cygrpc-18.md` (check_l845.py PASS=1346
FAIL=0 x2; check_l845_new.py PASS=438 FAIL=0 x2). R9 (nested NUL
`stats_plugins` key, xds no-server) and R10 (nested NUL `child_channel.args`
key, inner `stats_plugins`) crash at R1 (+0x66ad47, si_addr=0xdeadbeef) —
NUL matches at both lookup levels. R61 (nested struct with a NUL internal
key PLUS `stats_plugins` hostile) crashes at R1 — `FromC` copies every entry
including internal ones; the drop fires later, at channel creation. P28
(L839) proves the same for the drop: the forged nested key
`"grpc.internal.config_selector\x00junk"` becomes
`"grpc.internal.config_selector"` at the `string_view` conversion and is
dropped by the `StartsWith` check. Consequence for this pack's fix: the
encoder-side NUL rejection (below) closes every top-level NUL form, but
nested NUL-keyed hostile entries never pass through the encoder — they need
the FromC/Set-level validation shared with the L777-C3 guard (see the
L777-C3 pack's guard-shape statement).

### L868 — guard-shape matrix: the #44115 encoder guard does NOT stop NUL-suffixed keys

Source: `lanes/L868/NOTE-L868-python-cygrpc-19.md` (check_l868_new.py PASS=50
FAIL=0 x2; L845 checkers re-run PASS=1346/438). L868-C3: the filed #44115
encoder guard stops only top-level non-wrapper POINTER values for its 9
listed keys and does NOT stop NUL-suffixed keys (R9/R10 crash at R1), nested
structs (never pass the encoder), or forged wrappers WITH a valid fake vtable
(Q1/S6/S7/T1/T2 pass). The L777-C1/C4/C5 keys are absent from the #44115
tuple, so even the top level is incomplete. Only FromC/Set recursive
validation of each entry AND the struct a copy returns stops R1/R4/S2/S4;
a `num_args` cap cannot be the guard (core has no size information for the
returned buffer; R-L845-4 stays unprobed for the same reason). Full matrix
in the L777-C3 pack.

### Encoder-type bounds (L839-C4/C5, L845-C3 — value-side context, does not change this pack's fix)

L839-C4: no `int`/`IntEnum` value ≥ 2**31 can reach a read site as INTEGER
(`arguments.pyx.pxi:40-42` assigns to the C `int` field; P56/P58 clean
INTEGERs at 2**31-1, P57/P44 clean OverflowErrors at 2**31/2**40). L839-C5:
Decimal/Fraction/numpy reach POINTER via `__int__` (P40/P42/P46 crash at R1).
L845-C3 corrects L839-C4's "not capped" reading: the `__int__` path IS capped
by `size_t` — negatives (R41/R44/R46/R53) and values ≥ 2**64 (R43/R45/R52)
are clean encoder OverflowErrors; the smuggle range is exactly [0, 2**64-1]
(R42/R59 Decimal 2**63 crash with si_code=128, non-canonical #GP; R58
np.uint64 2**64-1 crashes canonically). This bounds the hostile-value surface
the NUL fix must assume; the fix itself is key-side and value-type
independent.

### Updated guard-shape statement (L777-C2)

The base fix stands and is extended, not replaced: reject any channel-arg
key containing a NUL byte in `_ChannelArg.c` (`arguments.pyx.pxi`), before
the guard comparisons — this closes every top-level NUL form in L800
(G3/G4/G6/G7/G8/G9/E14/G12–G18), L805 (K8), L812 (L13/L14), L828 (O33/O35/O37)
and L839 (P11–P15, P63/P64), on client, server, xds-server, TLS and call
paths. Two honest limits, both grounded above: (1) the NUL+magic combination
(L812 L8–L12, L828 O12–O15) crashes with the magic pin, not the NUL pin —
the NUL rejection does not need to cover it, but the L777-C3 wrapper
validation must (it is filed under L777-C3); (2) nested NUL-keyed hostile
entries inside a forged `grpc_channel_args` (L845 R9/R10/R61) never pass
through the encoder, so they are NOT stopped by the encoder-side NUL
rejection — they require the FromC/Set-level recursive validation of each
entry and the struct a copy returns (L868-C3), which is the L777-C3 guard
shape. The NUL bypass itself is path-dependent (L812 L1–L3/L15, L800 G2/G19):
the fix is still a blanket rejection because a NUL can never appear in a
legitimate key, and the rejection must be key-independent.

### Fresh dup screen (pack updater, GitHub API, re-run for this extension, 2026-12-05 ~16:4x PKT)

- `repo:grpc/grpc ChannelArgs FromC NUL` → **0 hits**.
- `repo:grpc/grpc NUL channel arg key` → **2 hits**, both unrelated by
  title: #17935 ("Untested compression channel arguments"), #2817
  ("Expose channel_arg \"grpc.compression_level\" in core.").
- `repo:grpc/grpc _GrpcArgWrapper` → **7 hits** — the same set as the base
  pack (#33035, #32554, #34053, #7723, #20230, #26654, #2109); closest
  #26654 and #7723 were already body-checked in the base pack as different
  sites/mechanisms.
- `repo:grpc/grpc forged channel args nested` → **6 hits**, all unrelated
  by title (#17935, #21417, #33174, #7458, #19670, #466 — docs / channel-arg
  plumbing, none a nested-struct crash or a NUL-key bypass).
- Own open PRs: the `search_issues` tool forces `is:issue`, so it cannot
  list PRs (it returned only issue #44099); the own-PRs count was confirmed
  by a direct unauthenticated `api.github.com/search/issues` call with
  `type:pr state:open` (same method as the L845/L868 lane dup screens):
  **24 open PRs**, including #44115 (open, encoder-only guard — bypassed by
  construction by every NUL leg above), #44116, #44112 (NULL-key strlen,
  different site), #44111 (C++ fetcher-vtable Ref guard, different site),
  #44110 (event_engine guard, bypassed the same way). No own PR rejects
  NUL-containing keys. **CLEAN.**
- Note: one own-PRs search hit a 403 rate limit mid-screen; retried after
  ~35 s and succeeded. The upstream queries above were unaffected.

### Ungrounded items

None. Every extension form listed in the coordinator's brief for this pack
was grounded in a lane note read firsthand (L800, L805, L812, L817, L824,
L828, L839, L845, L868). No form was asserted without a source.
