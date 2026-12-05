# PR PACK — C-L243-1 (MEDIUM, VERIFIED live)

**Title (proposed):** `[python] Reject float values for INTEGER channel args instead of turning them into bogus pointers`

**Finding:** C-L243-1 — a float channel-arg (e.g. `grpc.max_receive_message_length=10.5`)
is silently accepted by the Python binding, converted into a bogus
`GRPC_ARG_POINTER` with address `(void*)10`, and poisons the process-wide
subchannel pool so a LATER channel to the same target that sets the same
arg correctly as an int (`10`) has its message-size limit silently
unenforced (fail-open) for as long as the shared subchannel lives.

**Severity:** Medium (fail-open of an explicitly configured resource
limit; transient — subchannel lifetime; needs same-process, same-target
channels, which keeps it from High).

**Status:** Pack ready 2026-12-05 ~19:51 PKT. Fresh GitHub API dup screen
CLEAN (coordinator-run, this turn — see §Dup screen). Diff NOT built
(coordinator session is git-blocked — parent/implementation worker to
build the git-correct diff from the fix below, then parent verifies +
files). Do NOT file before the diff is verified firsthand by the parent.

## Issue

A plausible typo (`10.5` for `10`) or any object with `__int__`
(numpy ints, enums, decimals take the same branch) silently disables a
resource-exhaustion guard the operator explicitly set — and the failure
is fail-open, not fail-closed: a server can push arbitrarily large
messages into a client that configured a 10-byte cap. The poison is
not limited to the mistyped channel: a later, correctly-configured
channel to the same target inherits the unlimited subchannel.

## Root cause (all pins verified firsthand by the coordinator at live HEAD 507a9537)

1. **Python binding, wrong branch.** `_ChannelArg.c`
   (`src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi:33-63`,
   shown verbatim at HEAD 507a9537):
   `isinstance(value, int)` → INTEGER; `isinstance(value, (bytes, str))`
   → STRING; then `elif hasattr(value, '__int__'):` → **POINTER** with
   `vtable = &default_vtable` and
   `address = (void*)(<uintptr_t>int(value))`. A float HAS `__int__`,
   so `10.5` becomes a `GRPC_ARG_POINTER` with address `(void*)10`.
   No `TypeError` is ever raised. (`bool` is a subclass of `int`, so
   `True` correctly takes the INTEGER branch as 1.)
2. **C-core reads it as unset.** `ChannelArgs::Value::GetIfInt()`
   (`src/core/lib/channel/channel_args.h:382-383`, HEAD 507a9537)
   returns nullopt unless `c_vtable() == &int_vtable_`. The Python
   `default_vtable` is a different vtable, so
   `MessageSizeParsedConfig::GetFromChannelArgs` sees no limit and the
   float channel's calls are unlimited.
3. **The limit lives in the subchannel stack.** `ClientMessageSizeFilter`
   is registered on `GRPC_CLIENT_SUBCHANNEL`, built from the subchannel's
   args — not per call, not per channel.
4. **Subchannels are shared process-wide.** The default pool is the
   `GlobalSubchannelPool` (`client_channel_filter.cc:974-979`, unless
   `GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL` is set).
5. **The key-equality confusion.** `PointerCompare`
   (`channel_args.h:73-81`, HEAD 507a9537) returns 0 as soon as the
   ADDRESSES match — the vtable is never consulted when the pointers
   are equal (`int c = QsortCompare(a_ptr, b_ptr); if (c == 0) return 0;`).
   An int value `N` is stored as `Pointer((void*)N, int_vtable_)`, so an
   int arg `10` and a pointer arg with address `10` compare EQUAL.
   `SubchannelKey::Compare` (`subchannel_pool_interface.cc:41-47`)
   compares address then args, so the int channel's key matches the
   float channel's key and the pool hands it the float channel's
   subchannel — whose filter has no limit. Trace proof
   (`GRPC_TRACE=client_channel`, float-int-x5 run): the float channel
   creates subchannel `0x75beac001930`; the next three channels all
   create wrappers "for subchannel `0x75beac001930`" — the SAME object.
6. **It heals.** Once the pooled subchannel goes idle and is
   unregistered, a later channel builds a fresh subchannel from its own
   args and enforcement resumes — hence 0–5 poisoned ints per run.

The reverse direction also holds: an int-first subchannel (max 10)
makes a later float call fail with `RESOURCE_EXHAUSTED` — the float
channel inherits a limit it never set. The collision is symmetric; the
fail-open direction is the severe one.

## Reproduction (minimal; loopback only, grpcio 1.86.0 wheel)

Server returns a 100,000-byte response on every RPC.

```python
import grpc
def call(args):
    ch = grpc.insecure_channel("localhost:PORT", options=[args])
    try:
        r = ch.unary_unary("/test.Test/Call")(b"x", timeout=5)
        return ("ok", len(r))
    except grpc.RpcError as e:
        return (e.code().name, 0)
    finally:
        ch.close()

call(("grpc.max_receive_message_length", 10.5))  # -> ('ok', 100000)
call(("grpc.max_receive_message_length", 10))    # -> ('ok', 100000) !!
call(("grpc.max_receive_message_length", 10))    # -> ('RESOURCE_EXHAUSTED', 0)
# (fresh process, int alone: always ('RESOURCE_EXHAUSTED', 0))
```

Quantified (worker, fresh process each): float `10.5` alone (x3) →
`ok` 100000 B every time; int `10` alone (x3) → `RESOURCE_EXHAUSTED`
every time; float `10.5` then int `10` x5 (6 fresh processes) → 1st int
`ok` in 4/6 processes, poison lasting 0–5 int calls; float `100.5`
then int `100` → same confusion at a second value; int `1000000`
then int `10` (x6 calls, 4 processes) → **24/24 `RESOURCE_EXHAUSTED`**
(int/int pairs never misbehave); no-arg / str `"100"` / float-keepalive
/ cross-target controls → int always `RESOURCE_EXHAUSTED` (only a float
on the SAME arg poisons); float `max_send` then int `max_send` → int
`ok` twice (same effect on the send side); float then int
`default_authority` / retry policy → unaffected. In-model A11 (4 fresh
subprocesses): float `ok` 4/4, int `ok` 1/4. Pooled first-int-ok after
a float: **5/10 processes** (worker).

Coordinator firsthand re-run (this turn, `lanes/L243-coordrun/`,
`debug_a5b.py` float-int-x5, 6 fresh processes, poc-venv grpcio
1.86.0): 1st int `ok` (poisoned) in **2/6** runs (run3: 1 poisoned int;
run6: 2 poisoned ints); pooled with the worker **6/12 processes**.
Controls: int-alone → `RESOURCE_EXHAUSTED`; float-alone → `ok` 100000.
The effect reproduces; it is probabilistic by nature (poison window =
subchannel lifetime).

## Fix (proposed; diff to be built by parent/implementation worker)

Primary (Python binding, same file as #44115 — minimal, fail-closed):
in `_ChannelArg.c`, the `hasattr(value, '__int__')` → POINTER branch
must not accept values that are not genuine pointer producers. The
cleanest minimal form: reject `float` explicitly in that branch
(`raise TypeError` for `isinstance(value, float)` before the
`__int__` fallback), or — stronger and closer to #44115's approach —
only allow the `__int__` branch for keys that are known pointer-valued
(the #44115 key list) and raise `TypeError` for any other key whose
value is not int/bytes/str/wrapper. Either form makes `10.5` fail
loudly at channel construction instead of silently becoming
`(void*)10`.

Defense-in-depth (C-core, follow-up or same PR if the maintainer
prefers): make `PointerCompare` consult the vtable before declaring
equality, so a pointer arg can never collide with an int arg in
subchannel keys even if a bogus pointer is constructed by another
route. This is a separate, larger change — do NOT bundle it silently;
present it as the second half of the fix or a follow-up.

## Tests

- New unit test in `_channel_args_test.py` (same file #44115 extends):
  `grpc.max_receive_message_length` with `10.5` (and `100.5`) raises
  `TypeError` at channel construction; int `10` still enforced
  (`RESOURCE_EXHAUSTED` on a 100 KB response); a float-then-int
  sequence in one process enforces the int limit on the first int call.
- Regression: the existing #44115 tests (14 rejection tests + positive
  controls) must keep passing — the new guard must not break genuine
  wrapped-pointer args.

## Relationship to earlier reports — READ BEFORE FILING

- **NOT covered by #44115 (open).** #44115's guard is KEY-SCOPED:
  it rejects non-wrapper values only for 9 named pointer-valued keys
  (`grpc.experimental.stats_plugins`, `grpc.socket_mutator`,
  `grpc.mitigation_engine_provider`, `grpc.authorization_policy_provider`,
  `grpc.xds_client_channel_args`, `grpc.fake_resolver.response_generator`,
  `grpc.resource_quota`, `grpc.experimental.grpclb_channel_args`,
  `grpc.child_channel.args`) + `external:`-prefixed keys + 2
  documented-wrapper keys (`server_call_tracer_factory`,
  `ssl_session_cache`). `grpc.max_receive_message_length` is NOT in
  that list, so a float `10.5` for it would still fall through to the
  `__int__` → POINTER branch even after #44115 merges. Verified
  firsthand by the coordinator from `diffs/l715-c1-c10.diff` (lines
  1–63). C-L243-1 needs its OWN fix in the general `__int__` branch
  (or the C-core `PointerCompare` fix) — do not fold it onto #44115,
  and do not close it as fixed-by-#44115.
- **NOT #44110 / #44112.** #44110 rejects non-wrapped values for
  `grpc.experimental.event_engine` (a pointer-valued key, same family
  as #44115); #44112 rejects empty `_GrpcArgWrapper` (NULL key). Both
  are different triggers in the same file; neither touches float values
  for int-valued keys.
- **NOT L777-C2/C3.** Those are KEY-shape bypasses (NUL-byte keys,
  NULL keys) of the #44115/#44110 guards; C-L243-1 is a VALUE-type
  confusion (float → pointer), a different defect.
- **C-L217-1 / C-L217-2 (rows 362/363):** C-L243-1's live proof USES
  the C-L217-1 1 ms hang as its readout for C-L243-2 only; C-L243-1
  itself is independent. L243 also extends C-L217-1 (streaming S1/S2,
  xDS X4) and C-L217-2 (streaming S5/S6) — recorded as annotations on
  rows 362/363, not new rows. C-L217-1 stays DUP-BLOCKED by #41036 —
  do NOT file it.

## Dup screen (FRESH, coordinator-run 2026-12-05 ~19:5x PKT, GitHub MCP search_issues, repo grpc/grpc)

- "float channel arg max_receive_message_length pointer subchannel":
  total 20. Closest: #43012 (max_receive_message_length not enforced
  until the whole message is buffered — enforcement TIMING, not
  float/pointer/pool), #40415 (C++ max message size not working),
  #10573 (Node max_send ignored), #11299 (int overflow ~30 MB),
  #27996 (no logging on limit exceed). NONE matches.
- "PointerCompare vtable subchannel key collision pointer int arg":
  total 1 — #12560 (memory leakage about subchannel_index, closed).
  No match.
- "python ChannelArg float __int__ pointer default vtable": total 0.
- Own open PRs (checked firsthand from the sheet + the #44115 diff):
  #44115 (key-scoped, does NOT cover this key — see above), #44110,
  #44112, #44119, #44120 — none covers a float value for an int arg or
  the PointerCompare collision.
- **Verdict: CLEAN.** No duplicate issue or open fix PR exists for
  C-L243-1. (Note: MCP search forces `is:issue`, so PRs are invisible
  to it — the own-PR check above was done by hand from the sheet and
  the diff on disk.)

## Evidence

- Lane note: `lanes/L243-channel-args-service-config-5-NOTE.md`
  (SHA256 `3226cc0093e99db377da465523346b8e6c7b00a58e5352a11396a74504d6c5a1`,
  516 lines). Main model `lanes/L243/l243_model.py` (SHA256
  `9df3df2b260bc9e60f1d36d7f05a872aa8146a4c6184f1a019bc6f621df40358`,
  57/57 PASS, run2 log). xDS model `lanes/L243/l243_xds_model.py`
  (SHA256 `66399121a83841bdb044c080e262a31d3c510b0c6419340b61cfb19615c28900`,
  5/5 PASS). Debug trail `lanes/L243/debug_a5*.py`,
  `debug_p11*.py`. Coordinator re-runs: `lanes/L243-coordrun/`
  (`debug_a5b.py` copy + `coord1_p6.py`/`coord1_p6b.py`).
- Source pins re-verified by the coordinator at live HEAD 507a9537
  (`git show 507a9537:...`): `arguments.pyx.pxi` `__int__` branch,
  `channel_args.h` `PointerCompare` early-return + `GetIfInt` vtable
  check, `json_object_loader.cc` `LoadDuration` seconds-only range
  check, `subchannel_pool_interface.cc` `SubchannelKey::Compare`.
  Lane drift was verified at hunt HEAD `5bf167f6` (10/10 L197 files
  byte-identical); the coordinator re-pinned the four C-L243-1/2
  mechanism files at live HEAD 507a9537 — all hold verbatim.
