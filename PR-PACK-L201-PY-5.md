# PR PACK — L201-PY-5: Python sync `Channel.subscribe()` → `close()` → exit hangs the process at shutdown

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT. DO NOT FILE FROM THIS PACK
WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE FILING (per the
PR-direct rule) — a fresh dup screen WAS run for this pack (see "Dup screen"
below, 2026-12-05); the coordinator/parent files; this worker only drafts
(no git work, no diff built — the fix below is a sketched guard, not a
built/tested diff).**

- Candidate: L201-PY-5 (lane L201, note `lanes/L201-language-bindings-8-NOTE.md`,
  header + §5; GRPC.xlsx row 355: Medium, "Verified — live (PR pack owed)").
- Live PoC: stock grpcio 1.86.0 wheel (`poc-venv`), public API only, no
  server / no credentials / no internal classes. Evidence: `lanes/L201/l201_s5_freq.log`
  (VA 15/20 HANG), `l201_s5_freq_vbvc.log` (VB 9/10 HANG, VC 1/6 SIGABRT),
  `l201_s5_va_hang1.log` (faulthandler pin), `l201_vd_run*.log` (VD 6/6 clean),
  `l201_s5_run1.log` / `l201_s5_run2.log` (16-case close-then-use enumeration).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1` (fix site verified
  firsthand at this HEAD by this worker via raw.githubusercontent.com —
  see "Live verification (this pack)").

## Proposed PR title

`[Python] Do not let a dead connectivity-polling thread hang interpreter shutdown after Channel.subscribe() + close()`

## Proposed PR body (paste-ready, professional)

### Issue

A Python sync channel that had `subscribe()` called on it hangs the
process at interpreter shutdown if the channel is closed before exit.
The process must be SIGKILLed (or it aborts with SIGABRT). The trigger
is public API only, in a normal pattern (connectivity monitoring):

```python
import grpc
ch = grpc.insecure_channel('localhost:1')
ch.subscribe(lambda c: None, try_to_connect=True)
ch.close()
ch.unsubscribe(lambda c: None)  # optional — the hang happens with or without it
# process exit hangs here
```

### Reproduction (live, released grpcio 1.86.0, no server)

| Shape | Steps | Result |
|---|---|---|
| VA | subscribe → close → unsubscribe → exit | **15/20 HANG (75%)** |
| VB | subscribe → close → exit (no unsubscribe) | **9/10 HANG (90%)** |
| VC | close → subscribe → exit | 0/6 hang, but **1/6 rc=-6 SIGABRT** (`Fatal Python error` at interpreter shutdown) |
| VD | VA + `sleep(1.0)` before exit | 6/6 clean — the sleep closes the race window |

Pooled VA rate across re-verification lanes (L238, L302, L313, L316,
L327, L330, L335, L344, L348, L385, L399, L408, L442, L443): **115/178
≈ 65% hangs**. The finding is still live as of the latest re-verification
(L442/L443, 2026-12-04).

Faulthandler pin at hang time (`l201_s5_va_hang1.log`): the main thread
is stuck in `Channel.__del__` (`_channel.py:2254`) → `_unsubscribe_all`
(`_channel.py:2217`, `with state.lock:`), innermost frame
`Garbage-collecting` — the channel is collected during interpreter
finalization and `__del__` never returns.

### Root cause

`_poll_connectivity` (`src/python/grpcio/grpc/_channel.py:1895-1941` at
HEAD `507a9537`) calls `channel.check_connectivity_state(...)` (:1901,
:1931) and `channel.watch_connectivity_state(...)` (:1916) with **no
try/except**. On a closed channel cygrpc raises:

- `ValueError: Cannot invoke RPC: Channel closed!`
  (`src/python/grpcio/grpc/_cython/_cygrpc/channel.pyx.pxi:315` / `:616`
  at HEAD `507a9537`), or
- `ValueError: Cannot monitor channel state: Channel closed!`
  (`channel.pyx.pxi:440` at HEAD `507a9537`).

Both were observed live as uncaught `Exception in thread Thread-1`
noise (S5-07, S5-09, S5-10, S5-16 raw logs). The polling thread dies;
the channel's `__del__` then races interpreter finalization and hangs
(or aborts). The full all-threads faulthandler dump at hang time (L238)
shows the ONLY live thread is MainThread in `__del__` → `_unsubscribe_all`
on an RLock — a dead-holder lock; the polling/delivering threads are
dead by hang time.

### Impact

Local-only, shutdown-only, and it needs `subscribe()` to have been
called — but it is public API, a normal connectivity-monitoring pattern,
75–90% repro in the original lane (65% pooled across re-verifications),
and the process must be SIGKILLed or it aborts with SIGABRT. Any
long-lived Python process that subscribes to connectivity and closes
its channel before exit can wedge at shutdown instead of exiting.

Secondary symptom, same root cause (recorded inside this one finding,
not a separate issue): `grpc.channel_ready_future` on a closed channel
NEVER matures — `.result(timeout=3)` → `FutureTimeoutError` (the polling
thread is dead, `_ChannelReadyFuture._update` only matures on READY).
`subscribe()` on a closed channel likewise never delivers a callback,
only the thread-exception noise.

### Why Medium, not High / not Low

- Not High: local only, shutdown-only, requires `subscribe()` to have
  been called, no crash with corruption and no remote trigger.
- Not Low: public-API trigger, frequent (65–90%) hang, process must be
  SIGKILLed or aborts; stronger than L130-PY-3 (deterministic segfault
  on internal-class misuse, graded Low) because the trigger is public
  and the hang is frequent.

### Fix

In `_poll_connectivity`, wrap the `check_connectivity_state` /
`watch_connectivity_state` calls in `try/except ValueError: break`
(stop polling, `state.polling = False`, `state.connectivity = None`) —
mirroring the loop's existing clean-exit path when callbacks are empty.
That lets the polling thread exit normally instead of dying with an
uncaught exception, so `__del__` proceeds.

```python
# _channel.py, _poll_connectivity — sketch (not a built/tested diff)
try:
    connectivity = channel.check_connectivity_state(try_to_connect)
except ValueError:
    break
# ... and the same guard around watch_connectivity_state / the
# second check_connectivity_state call, breaking out with
# state.polling = False, state.connectivity = None.
```

### Tests

- Regression test: `subscribe()` → `close()` → exit (and the
  no-unsubscribe variant) must exit with code 0, repeated (e.g. 20
  runs — the hang is probabilistic, ~65–90%, so a single run cannot
  prove the fix; assert 0 hangs in 20 runs).
- Regression test: `channel_ready_future` on a closed channel must
  mature/fail promptly instead of hanging until its timeout.
- Control: `subscribe()` on an OPEN channel shows no thread noise
  (S5-15).

### Honest limits (read before merging)

- **The exact lock-holder / GC step inside `__del__` is NOT fully
  resolved.** The polling thread is dead by hang time, so whether it is
  a dead-thread-held RLock or a GC re-entrancy deadlock is an open
  question for the PR discussion (residual R-L201-2 / R-L238-1; the
  dead-holder identity needs gdb/py-spy off-sandbox). The fix shape
  does not depend on it: guarding the two calls removes the uncaught
  exception that kills the polling thread.
- **Heisenbug:** any sampling/heartbeat monitor suppresses the hang
  (42/42 clean with a monitor present; 8/8 clean when observed) —
  observation stretches the race window. Frequency numbers above come
  from unobserved runs.
- **The fix itself is source-level and NOT build-verified in-sandbox**:
  no diff was built by this worker (no git work per the pack brief);
  CI must validate the guard and the regression test.

## What NOT to include

- Do NOT claim the exact `__del__` lock-holder is known — it is not
  (see "Honest limits").
- Do NOT claim the fix is build-verified — it is a sketched guard only.
- Do NOT conflate with L130-PY-3 (internal-class `next()` segfault) or
  L98-PY-2 (aio stale registered-call-handle segfault) — different
  mechanisms, same binding.
- Do NOT file without a fresh GitHub API dup screen immediately before
  filing (one was run for this pack; re-run at filing time per the
  PR-direct rule).

## Relationship to earlier reports

- **#43866** (2026-11-05, `Channel.close()` blocks for a backward clock
  step while a connectivity watch is outstanding) — DIFFERENT bug:
  close() blocking *before* returning on a stretched watch deadline;
  it cites the same `_poll_connectivity` / TODO #3064 area but is not
  this subscribe→close→exit shutdown hang.
- **#3064** (cancel connectivity watching) is the background TODO.
- Neither describes subscribe→close→exit hanging in `__del__` at
  finalization.
- L130-PY-3 / L98-PY-2 are distinct Python-binding findings (see above).

## Dup screen

Fresh GitHub API dup screen run by this worker, 2026-12-05 ~16:52–16:57 PKT,
via `/opt/hatch/bin/github search_issues` (`per_page: 10`, result JSON
unescaped, `total_count` read firsthand). Queries contained no parens.

| # | Query | total_count | Result |
|---|---|---|---|
| 1 | `repo:grpc/grpc Channel subscribe close hang shutdown` | 40 | No match. Nearest: #43934 (server-side, call during shutdown), #28949 (singleton holding a channel), #29056 (channel shutdown waits, closed 2022). None is subscribe→close→exit hanging in `__del__`. |
| 2 | `repo:grpc/grpc _poll_connectivity ValueError Channel closed` | 64 | No match. Nearest: #20026 (open, 2019, "Deadlock during close in Python client", Python 1.17.1 — C-core close deadlock, different mechanism/era), #36927 (deadlock detection request), #42393 (channel_ready busy loop, closed). None describes the polling thread dying on `ValueError` and `__del__` hanging. |
| 3 | `repo:grpc/grpc channel_ready_future closed channel never matures` | 18 | No match. Nearest: #37949 (channel_ready test flake), #8229 (future raises after disconnect, closed 2016). None is the closed-channel never-matures symptom. |
| 4 | `repo:grpc/grpc subscribe unsubscribe exit hang _unsubscribe_all` | 0 | No match. |
| 5 | `repo:grpc/grpc author:Subhan1794 subscribe` | 0 | No overlap with our own open PRs/issues. |

**Verdict: CLEAN.** No matching upstream report and no overlap with our
own filings. Known neighbours #43866 and #3064 are distinguished above.

## Live verification (this pack, 2026-12-05 ~16:47–17:05 PKT)

- Lane note read in full (`lanes/L201-language-bindings-8-NOTE.md`,
  402 lines); sheet row 355 read (finding text + pooled-rate chain
  through L442/L443: 115/178 ≈ 65%).
- Fix site verified firsthand at HEAD `507a9537` via
  raw.githubusercontent.com (curl, default UA): `_channel.py`
  `_poll_connectivity` :1895-1941 with unguarded calls at :1901, :1916,
  :1931 and no try/except in the function; `channel.pyx.pxi` raises at
  :440 (`Cannot monitor channel state`) and :315/:616 (`Cannot invoke
  RPC`). (The lane note's `:595` numbering was at HEAD `5bf167f6`; at
  `507a9537` the invoke-RPC raise sits at :315/:616 — same message.)
- Dup screen run fresh as tabulated above (20 queries total across all
  five packs in this batch; no 403 — one transient search rate-limit
  hit during follow-ups, retried after the reset window).
- No files deleted, no PR/issue filed, no credentials used, no schedules
  created, no git work done, no diff built. No `MEMORY.md` edit.
