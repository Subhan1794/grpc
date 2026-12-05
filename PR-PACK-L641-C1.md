# PR PACK — L641-C1: Cross-channel message-size-limit confusion via subchannel-pool key collision (`Int(n) == Pointer(n)`)

**Status: LIVE-VERIFIED Medium, PR-READY. The dup screen below was run FRESH for this pack (2026-12-05) — CLEAN, with the related items distinguished. A fresh dup screen must still run immediately before filing, per the PR-direct rule. No diff is attached to this pack (no git work was done by this worker, per task); the fix is given as a precise code sketch below and must be turned into a real diff + `git apply --check` by the parent/coordinator before filing.**

- Candidate: L641-C1 (lane L641, note `lanes/L641/L641-python-cygrpc-1-NOTE.md` §1; GRPC.xlsx row 761, Medium, "Verified — live (PR pack owed)").
- Live PoC: in-sandbox, loopback Unix-socket server, released grpcio 1.86.0 wheel. Evidence: `lanes/L641/poc_l641.py` (39 tests A1–F2), `run_l641.py` (each test in a fresh subprocess, ×2), `check_l641.py` (model checker, 21/21 PASS ×2); ~150 ad-hoc floatptr probe runs isolating L641-C1. **Tag trap (lane §1/§7):** the local clone's `v1.86.0` tag points at fork HEAD `bf2b94b0`, NOT upstream — real upstream v1.86.0 is `a7de7690` (verified via `git ls-remote origin refs/tags/v1.86.0`). The wheel is real PyPI 1.86.0, not a build of master HEAD.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fix sites verified firsthand by this worker via curl from `raw.githubusercontent.com/grpc/grpc/507a9537…` (curl default UA). NOTE on HEAD: the lane verified at `5bf167f6`; the pins below are re-verified at the task HEAD `507a9537` (same code, same line numbers for the key sites).

## Proposed PR title

`[Python/C-core] Fix subchannel-pool key collision between int and pointer channel args (Int(n) == Pointer(n))`

## Proposed PR body (paste-ready, professional)

### Issue

A channel created with a **float** (or any `__int__`-returning) value for an integer channel option silently inherits — or silently drops — **another channel's** `grpc.max_send_message_length` limit, nondeterministically, when both channels target the same server in the same process. In the security-relevant direction, an application that sets `max_send_message_length=50` as a guard can have that guard silently dropped because another channel in the same process previously opened a subchannel to the same target with a colliding float/pointer arg.

### Reproduction (live, UDS server, grpcio 1.86.0 wheel)

**Deterministic repro (use this shape — lanes L664/L677, see below):** keep the first channel OPEN while the second channel makes its call. Close-shape repros are nondeterministic because the collision fires only while the first channel's subchannel-pool entry is still alive.

```python
import grpc
# Direction B (silent limit bypass): float channel FIRST, kept open.
ch1 = grpc.insecure_channel('unix:/tmp/sock', options=(('grpc.max_send_message_length', 50.9),))
# ... ch1 makes a call (creates an unlimited subchannel; 50.9 -> pointer (void*)50) ...
ch2 = grpc.insecure_channel('unix:/tmp/sock', options=(('grpc.max_send_message_length', 50),))
ch2.unary_unary('/svc/echo')(b'x' * 60)  # SUCCEEDS — the 50-byte guard is silently dropped
```

| Leg | Shape | Result |
|---|---|---|
| Direction A (spurious rejection) | int-50 channel first, then float-50.9 channel sends 60 B | `RESOURCE_EXHAUSTED "CLIENT: Sent message larger than max (60 vs. 50)"` — 9/12 trials (worker r1), 4/12 (r2); coordinator re-ran firsthand 6/12 / 3/12. Float-only control: 8/8 OK |
| Direction B (silent limit bypass) | float-50.9 channel first, then int-50 channel sends 60 B | **Succeeds** — 3/10 trials both worker runs (earlier batch 4/10); coordinator re-ran 0/10 (run1) / 5/10 (run2). Int-first control: 10/10 enforced |
| Target-keyed | same target vs different target (second server) | same target 8/10 EXC vs different target 0/10 |
| Trigger specificity | float 40.9 / 60.9 after an int-50 channel | 0/10 EXC each — fires only when `int(float) ==` the other channel's int value |
| Stale-args control | preceding int-777 + 800 B probe | 16/16 OK — enforced value is always exactly `(60 vs. 50)`, never a stale 777; the collision is specifically `int(float) == int(other)`, not wholesale stale-args inheritance |
| Timing gate (L664 B5) | delay between close of ch1 and creation of ch2 | 0 s delay: 46/60 bypass; 0.5 s delay: 0/60; 2 s delay: 0/60; **ch1 KEPT OPEN during ch2's call: 59/60** (single miss was trial 0, before ch1's first call had fully registered); ch1 created but never called: 0/60 |
| Deterministic repro (L664/L677) | keep-open shape, both stacks | sync 119/120 pooled (L664 59/60 + L677 60/60); **aio 60/60** (L677 B5a) — the keep-open shape is deterministic on BOTH stacks |
| Pooled close-shape rate | sync dirB, all batches pooled | ~25–33% (n=350); aio ~18–33% (n=200) — a single "rate" is misleading; the gate is pool-entry liveness (L664 B5) |
| Scope extension (L650/L660) | other `__int__` classes, other int keys | custom `__int__` classes trigger it (dirA 7/10, 9/10); `max_receive_message_length` collides too (receive-direction bypass 2/10, 1/10); keepalive int keys participate; four more int-key families collide live — `max_reconnect_backoff_ms`, `http2.max_frame_size`, `http2.max_pings_without_data`, `http2.min_recv_ping_interval_without_data_ms` (same-trunc positive + diff-trunc 0/10 ×2 each); reconnect-to-READY median 0.062/0.080 s (backoff 100 ms) vs 0.448/0.522 s (backoff 30000 ms), ~6–7× slower — a float-truncated collision on that key silently inherits the WRONG backoff |

### Root cause

Four links, all pinned statically at HEAD `507a9537` (verified firsthand by this worker):

1. **cygrpc** `src/python/grpcio/grpc/_cython/_cygrpc/arguments.pyx.pxi`, `_ChannelArg.c`: any value with `__int__` (including a plain `float`) becomes a `GRPC_ARG_POINTER` with address `int(value)` — no error, no warning:
   ```python
   elif hasattr(value, '__int__'):
     self.c_argument.type = GRPC_ARG_POINTER
     self.c_argument.value.pointer.vtable = &default_vtable
     self.c_argument.value.pointer.address = <void*>(<uintptr_t>int(value))
   ```
   `float 50.9` → pointer `(void*)50`, vtable `&default_vtable`. (`isinstance(value, int)` is checked first, so real ints — including `IntEnum` — are fine; `__index__`-only objects are rejected with `TypeError`, pinning the trigger to `hasattr(__int__)` exactly.)
2. **C-core** `src/core/lib/channel/channel_args.h`, `PointerCompare` (`:73-82`): compares raw pointers first and **returns 0 when they are equal — the vtables are never compared**:
   ```cpp
   inline int PointerCompare(void* a_ptr, const grpc_arg_pointer_vtable* a_vtable,
                             void* b_ptr, const grpc_arg_pointer_vtable* b_vtable) {
     int c = QsortCompare(a_ptr, b_ptr);
     if (c == 0) return 0;   // <-- early return: vtable comparison below is unreachable on equal pointers
     c = QsortCompare(a_vtable, b_vtable);
     if (c != 0) return c;
     return a_vtable->cmp(a_ptr, b_ptr);
   }
   ```
   Hence `Value(int 50)` (`rep_ = Pointer((void*)50, &int_vtable_)`, `channel_args.h:373-377`) compares EQUAL to `Value(Pointer (void*)50)` (`rep_ = Pointer((void*)50, &default_vtable)`), because `Value::operator==` (`:401`) is just `rep_ == rhs.rep_` → `Pointer::operator==` (`:341`) → `PointerCompare`. (R-L641-4 is CLOSED: this is a BUG, not intentional — `Value` discriminates int vs pointer everywhere except equality: `GetIfInt` (`:382-385`) and `GetIfPointer` (`:391-396`) are vtable-checked, and the legacy C `cmp_arg` compares type first (int != pointer).)
3. `SubchannelKey::Compare` (`src/core/client_channel/subchannel_pool_interface.cc`, verified firsthand) compares `ChannelArgs` with `QsortCompare(args_, other.args_)`, so a float-arg channel and an int-arg channel to the **same target** produce the **same subchannel key**. The pool reuses the existing subchannel ("we reuse (instead of update) any existing subchannel already registered with key").
4. `ClientMessageSizeFilter` is registered on the **`GRPC_CLIENT_SUBCHANNEL`** stack (`src/core/ext/filters/message_size/message_size_filter.cc:155`, verified firsthand: `->RegisterFilter<ClientMessageSizeFilter>(GRPC_CLIENT_SUBCHANNEL)`), so the reused subchannel carries the **first** channel's parsed size limits. Note `GetInt` itself is vtable-checked (`Value::GetIfInt`), so the float channel on its own correctly has NO limit — the confusion enters only through the pool-key equality in steps 2–3. Aio-vs-aio collides via the same `_ChannelArg` code (dirA 10/10, dirB 6/10), but sync→aio is 0/8 — pools are separate because aio appends a `grpc-python-asyncio/1.86.0` user-agent arg.

### Impact

Requires two channels in one process to the same target, one with a float/`__int__` arg whose truncated value equals the other's int option. No crash, no memory unsafety, no remote trigger (attacker must influence in-process channel args). Direction B silently drops an application-configured size guard (and, per L650/L660, can silently inherit a wrong reconnect backoff or wrong HTTP/2 flow-control/ping settings); Direction A is a nondeterministic availability failure (spurious `RESOURCE_EXHAUSTED`). Medium.

### Fix

Either (or both) of these closes it; the C-core fix is the deeper one:

(a) **`PointerCompare` must compare vtables when raw pointers are equal** (or `Value::operator==` must distinguish int vs pointer reps) — e.g. compare the vtables *before* returning on equal raw pointers in `channel_args.h:73-82`. This fixes the collision for every language and every int key at once.
(b) **cygrpc `_ChannelArg.c` should reject `float` (and non-pointer-intent `__int__` objects) with `TypeError`** instead of silently minting a pointer arg. Note `TODO(grpc/grpc#15662): Reform this` already sits above `_copy_pointer`/`_destroy_pointer` in `vtable.pyx.pxi` — the intended contract for pointer args is wrapper objects, not arbitrary `__int__` values.

**No diff is attached to this pack** (no git work by this worker, per task) — the diff + `git apply --check` are owed by the parent/coordinator, and CI must validate it (no C++ build exists in-sandbox). If both (a) and (b) are implemented, the PR should say so; (a) alone fixes the pool-key collision, (b) alone stops floats at the Python boundary.

### Tests

Natural homes: `test/core/lib/channel/channel_args_test.cc` (C-core) and `src/python/grpcio_tests/tests/unit/_channel_args_test.py`-style Python tests (confirm the exact test file names in CI/review). Proposed regression tests (DRAFT sketches — not compiled or run in-sandbox; CI must validate):

1. C-core: `ChannelArgs::Value(50) != ChannelArgs::Value(Pointer((void*)50, &default_vtable))` — before the fix they compare equal; also `QsortCompare` ordering must distinguish them.
2. C-core: two `SubchannelKey`s differing only by int-vs-pointer rep of the same numeric value must compare non-equal.
3. Python (the deterministic live shape): float-50.9 channel kept OPEN, int-50 channel sends 60 B → must get `RESOURCE_EXHAUSTED (60 vs. 50)` in 30/30 trials (before the fix: succeeds ~100% in the keep-open shape — L677 sync 119/120 bypass pooled, aio 60/60).
4. Python: `grpc.insecure_channel(target, options=(('grpc.max_send_message_length', 50.9),))` must raise `TypeError` if fix (b) is implemented (before the fix: created OK, silently a pointer arg).

### Relationship to earlier reports

- **L641-D3 (Low, FOLDED into this row — coordinator decision, parent may overrule and split):** float/`__int__` channel-arg values silently coerced to `GRPC_ARG_POINTER` instead of `TypeError` — the trigger mechanism, not a separate finding. If the parent splits it, fix (b) is its PR.
- **L641-B1 (Low):** out-of-range compression algorithm ints (999/-1) silently accepted at channel level; calls proceed uncompressed. Separate row, not part of this PR.
- **L641-E3 (Low):** a blocking done-callback serializes all completion delivery on its channel (second call completes only when the callback returns, t=8.0 s). Separate row, not part of this PR.
- **F1 (NOT a row):** direct-cygrpc `Channel.close()` → `next_call_event()` SIGSEGVs (rc=-11) ×2 on the released 1.86.0 wheel — but master HEAD contains the #43942 guard (`channel.pyx.pxi:592`, `"Cannot get next call event"`; the wheel's `.so` lacks the fix string). Do NOT file F1 against master; residual R-L641-1 (live-verify the guarded path on a master-built wheel, parent-owned).
- **L708-C1/C2/C3 (Python API SIGSEGVs, PRs filed):** different code paths (`event_engine` pointer, `server_config_fetcher`, `_GrpcArgWrapper` strlen(NULL)) — not this collision. Not fixed by this diff.

### Honest limits (read before merging)

- **The fix is a source-level sketch, NOT build-verified and NOT diffed in-sandbox** — no C++ build exists here; CI must validate.
- **The close-shape repro rate is nondeterministic by construction** (the gate is subchannel-pool entry liveness — L664 B5). Quote the keep-open deterministic shape (sync 119/120, aio 60/60), not a single close-shape percentage; the pooled close-shape dirB rate is ~25–33% sync (n=350), ~18–33% aio (n=200).
- **Live proof is on the released 1.86.0 wheel, not a master-HEAD build** (no master build exists in-sandbox). The C-core and cygrpc code paths are pinned at HEAD `507a9537` firsthand and match the lane's `5bf167f6` pins; the wheel's `.so` behaviour is the live evidence for the mechanism.
- **R-L641-3 is CLOSED** (trigger surface beyond floats probed: custom `__int__` classes, `max_receive_message_length`, keepalive + 4 more int-key families, aio stack). What remains untested: other languages' arg paths into the same `PointerCompare` (the C-core fix covers them by construction).

## What NOT to include

- Do NOT claim the fix is build-verified or attach a diff from this pack — none exists.
- Do NOT file F1 (the `next_call_event` SIGSEGV) against master — it is fixed at HEAD by #43942.
- Do NOT quote a single close-shape bypass percentage as "the rate" — it is pool-liveness-gated; use the keep-open deterministic shape.
- Do NOT conflate with L708-C1/C2/C3 (Python SIGSEGVs) — different paths.
- Do NOT file L641-B1 / L641-E3 in this PR — separate Low rows.

## Dup screen (fresh, this pack, 2026-12-05 ~17:0x PKT, GitHub API `search_issues`, per_page 10, no parens in queries)

| Query | total_count | Top hits (all inspected) |
|---|---|---|
| `repo:grpc/grpc PointerCompare subchannel pool` | 15 | #40835 [open] "Implement subchannel metrics (A94) in C-core"; #35873 [closed] async API failing after upgrade; #32172 [closed] custom CA cert bundle with HTTP proxy; #12560 [closed] memory leakage about subchannel_index; #28771 [closed] pick_first not watching channel connectivity; #14260 [closed] gRPC client caches connection through LB; #14168 / #14138 [closed] TIMEOUT flakes; #13581 [closed] use after free in pick first; #16218 [closed] check whether subchannel should connect when backoff fires; #22711 [closed] unaligned operations; #22474 [closed] C# ALPN; #25062 [closed] LocalSubchannelPool/GlobalSubchannelPool more than one instance; #21969 [closed] data race in subchannel code; #2930 [closed] channel connectivity APIs — none is an int-vs-pointer equality collision |
| `repo:grpc/grpc python float channel arg pointer` | 1 | **#16549 [closed] "Eagerly type check channel args in Python"** (see below — distinguished, not a dup) |
| `repo:grpc/grpc max_send_message_length subchannel reuse` | 24 | #39073 [open] "recvmsg encountered uncommon error: Message too long"; #43012 [closed] max_receive_message_length not enforced until buffered; #40415 [closed] max message size not working in C++ 1.71.0; #38871 [closed] memory leak with more than one subchannel for same backend; #27996 [closed] max_receive_message_length doesn't log; #12560 (above); #11839 [closed] max message size not exposed for Python server; #10573 [closed] max_send_message_length ignored: must be >= 0; #7187 [closed] reduce default max message size; #6411 / #7927 / #9160 / #11014 / #11299 / #13497 [closed] message-size config questions; #15738 [closed] Python max receive message length not respected; #16448 [closed] hangs/timeout; #21424 / #22711 / #23149 / #26293 / #422 / #1286 [closed] misc size/config — none is a pool-key collision between int and pointer reps |
| `repo:grpc/grpc author:Subhan1794 python channel arg` | 0 | No own open PR/issue on this surface |

**Related items inspected firsthand via `issue_read`:**
- **#16549 [closed] — NOT a duplicate.** "Eagerly type check channel args in Python" (2018, grpcio 1.14.2): a wrong argument type caused a segfault; closed 2018-10-15 by mehrdada with no closing PR. It is the *ancestor* of the type-checking ask, but it is about a segfault on malformed args, not about float→pointer coercion colliding with int args in the subchannel-pool key, and it predates the current `_ChannelArg.c` code by years. **The filing should cite #16549 as prior art for the type-checking half (fix (b)) so a triager sees the lineage.**
- **#15662 (referenced in-code as `TODO(grpc/grpc#15662): Reform this` above `_copy_pointer`/`_destroy_pointer` in `vtable.pyx.pxi`)** — not returned by the searches above (it is a TODO reference, not a search hit); the parent should check whether #15662's scope covers the `_ChannelArg` reform before filing, per R-L641-2.

**Dup verdict: CLEAN.** No open upstream issue/PR and none of our own open PRs matches the `Int(n) == Pointer(n)` subchannel-pool key collision. (Several queries hit transient 403s during the screen and were retried after ~30 s; the totals above are from successful retries.)

## Live verification (this pack, 2026-12-05)

- Lane note read in full (`lanes/L641/L641-python-cygrpc-1-NOTE.md`, 273 lines); sheet row 761 read firsthand (including L650/L660/L664/L677 extension annotations, coordinator-verified).
- Fix sites verified firsthand via curl from `raw.githubusercontent.com/grpc/grpc/507a953784e9ea8e02b2bae95f0c0568eb1b6ac1/…`: `arguments.pyx.pxi` `__int__` branch (float → `GRPC_ARG_POINTER`, address `int(value)`, `&default_vtable`); `channel_args.h` `PointerCompare` `:73-82` (early `return 0` on equal raw pointers), `Value` int ctor `:373-377`, `GetIfInt` `:382-385`, `GetIfPointer` `:391-396`, `operator==` `:401`, `Pointer::operator==` `:341`; `subchannel_pool_interface.cc` `SubchannelKey::Compare` (`QsortCompare(args_, other.args_)`); `message_size_filter.cc:155` (`GRPC_CLIENT_SUBCHANNEL` registration).
- No files deleted, no PR/issue filed, no git work, no credentials used, no schedules created.
