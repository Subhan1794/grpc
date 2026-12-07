# PR PACK — C-L1563-1 (High candidate)

## 1. Issue

**Finding:** C-L1563-1 — flag-off gzip-bomb arena retained and stacking
(repeated 256 MiB bombs grow server RSS ~+280 MiB per bomb, no release
in 60 s).

**Severity:** High CANDIDATE — parent severity assessment owed before any
filing. This pack presents the evidence for High AND the honest limits
(see §7); it does not claim the severity is settled.

**Live evidence** (lane L1563, grpcio 1.86.0 wheel server over UDS,
`GRPC_EXPERIMENTS=-message_size_refactoring`, default max_recv 4 MiB,
256 MiB gzip bomb = 260,939 B on the wire; full note
`lanes/L1563/NOTE-L1563.md`, SHA
`7b22e333979c98bdd377331ed1fe6db92a437e15f66ca77c348201c14c669627`):

| Leg | Shape | Result |
|---|---|---|
| 1, 2T, 6 (3 separate servers) | 1 bomb, then settle + normal 1 KiB call | RSS baseline ~32.8 MiB → ~296.4 MiB after the bomb; NO release after 5 s settle, NO release after 60 s idle settle (leg 2T: 296,416 KiB), NO release after serving a normal call (status 0). Retained for the server's lifetime on every timescale tested. |
| 2 (3 bombs, 1 server) | 3× bomb, 5 s settle | 296,860 → **575,612** → 577,236 KiB |
| 2R (3 bombs, fresh server) | exact re-run of leg 2 | 296,748 → 314,968 → **593,848** KiB |
| 2S (5 bombs, 1 server) | 5× bomb, 5 s settle, 30 s hold | 296,604 → **575,356** → 577,032 → **855,820** → **1,134,428** KiB (1.08 GiB). Three growth events, no plateau; the last bomb still grew. |
| Controls | flag ON (L1554 leg 3e, same bomb) | sampler peak 36,728 KiB, final 34,836 KiB — no retention, no stacking. The behavior is entirely gated on the operator disabling `message_size_refactoring`. |

Each growth event adds ~+279 MiB (one full 256 MiB bomb + ~23 MiB
overhead). Growth is stochastic per bomb (sometimes the arena reuses:
leg 2 bomb 3 +1.6 MiB; leg 2R bomb 2 +18 MiB; leg 2S bomb 3 +1.7 MiB),
but the net drift over 5 bombs is +837 MiB (~209 MiB/bomb average).
Every bomb was rejected with status 8 (`RESOURCE_EXHAUSTED`); the
finding is not a delivery bypass but retained and stacking memory.
Server alive after every bomb (rc −15 = driver SIGTERM only); normal
1 KiB calls still return status 0 after the pressure event. No crash
and no OOM were observed — the endpoint was deliberately NOT tested
(see §7).

**Threat model:** unauthenticated remote client vs a CHTTP2 server whose
operator disabled `message_size_refactoring` (non-default). One 261 KiB
request pins ~280 MiB of server RSS forever; repeated requests stack
linearly toward OOM-kill (remote memory-exhaustion DoS). No
authentication, no special headers, no large bandwidth needed.

**Relation to C-L09-1 (Low, static-only, no PR):** L1554 characterized
C-L09-1 as "transient memory pressure proportional to decompressed
size". That characterization is now superseded in one respect: the
pressure is NOT transient — the bomb's buffer is retained for the
server's lifetime and stacks across bombs. The Low's impact statement
needs revision; whether this ships as a new High or an escalation of
C-L09-1 is the coordinator's/parent's decision.

## 2. Root cause (pinned firsthand at fork master 47536d69f640)

The inbound decompression path caps the inflated output ONLY when the
`message_size_refactoring` experiment is enabled:

- `src/core/ext/filters/http/message_compress/compression_filter.cc:197-198`
  (`ChannelCompression::DecompressMessage`):
  ```cpp
  std::optional<uint32_t> max_output_size = IsMessageSizeRefactoringEnabled()
                                                ? args.max_recv_message_length
                                                : std::nullopt;
  ```
  With the flag off, `max_output_size` is `nullopt`, so
  `MessageDecompress` inflates the FULL message before any size check.
- `src/core/lib/compression/message_compress.cc:74` (`ZlibBody`): the
  incremental cap ("Decompressed message larger than max") fires during
  inflation ONLY when `max_output_size` is set. Flag on: a 256 MiB bomb
  fails after ~4 MiB inflated. Flag off: all 256 MiB is materialized
  (262,144 × 1 KiB slices) and moved into the message payload.
- `src/core/ext/filters/message_size/message_size_filter.cc:74`
  (`CheckPayload`): the post-decompression check then rejects the call
  ("SERVER: Received message larger than max (268435456 vs. 4194304)"),
  but only AFTER the whole bomb is already in memory — and the inflated
  buffer is retained afterwards (live evidence §1).
- `src/core/ext/transport/chttp2/transport/frame_data.cc:127`: the
  early wire-length check is likewise gated on the same experiment, but
  it cannot catch this bomb anyway (wire length is 260,939 B < 4 MiB);
  the decompression cap is the fix site, not the deframe check.

The experiment (`src/core/lib/experiments/rollouts.yaml:79-80`) defaults
to **true**, so default-config servers are protected. The vulnerable
configuration is any server whose operator explicitly disables the
experiment (`GRPC_EXPERIMENTS=-message_size_refactoring`); the
experiment expires 2027/01/16, after which the flag disappears — but
until then the opt-out path carries the exact vulnerability upstream
issue #43012 described.

## 3. Fix

`src/core/ext/filters/http/message_compress/compression_filter.cc`
— pass `args.max_recv_message_length` as `max_output_size`
unconditionally (drop the experiment gate on the cap):

```cpp
std::optional<uint32_t> max_output_size = args.max_recv_message_length;
```

Effect: with the flag off, the incremental cap now fires during
inflation exactly as it already does with the flag on — a 256 MiB bomb
fails after ~max_recv + 1 KiB inflated, so there is no 256 MiB buffer
to retain at all, and the stacking in §1 cannot occur. When no receive
limit is configured at all (`max_recv_message_length` unset),
`max_output_size` is still `nullopt` — behavior unchanged. The fix is
the experiment's own end state: once the experiment fully rolls out and
the flag is removed, this is the code that remains.

Behaviour change to state in the PR body: on the flag-off path the
failure message for an oversize compressed message changes from
"Received message larger than max" (post-decompression check) to
"Decompressed message larger than max" (incremental cap during
inflation); the RPC still fails with the same `RESOURCE_EXHAUSTED`
code. No change for messages under the limit, and no change at all on
the flag-on path.

## 4. Tests

New `FILTER_TEST(CompressionFilterTest,
ServerFilterCapsDecompressedBombSize)` in
`test/core/filters/compression_filter_test.cc`: server filter, max_recv
100, gzip-compressed 1000-byte payload (compressed form ~29 bytes <
100, decompressed form 1000 bytes > 100). Asserts the message is
rejected during decompression (`RESOURCE_EXHAUSTED`, "Decompressed
message larger than max"), never delivered.

- With the fix: passes with the experiment enabled AND disabled.
- Without the fix: passes with the experiment enabled (incremental cap
  already fires), FAILS with it disabled (bomb inflates in full and is
  delivered). **Run this test both ways
  (`GRPC_EXPERIMENTS=-message_size_refactoring` for the disabled leg);**
  the test comment states this.
- Existing coverage: `TEST(MessageCompressTest, MaxOutputSizeExceeded)`
  already covers the `MessageDecompress` cap itself; the new test covers
  the gate in `DecompressMessage`, which is the defect site.

Not run in-sandbox (no C++ build here; same standard as the other
filed PRs): master-build re-test owed, CI must compile/run the new
test. The fix was verified by diff-level checks only (§8).

## 5. Dup screen (fresh, 2026-12-07 ~12:0x PKT, driver 5)

Raw JSONs in `dup-screens/2026-12-07/cl1563-*.json`; stdout log
`cl1563-stdout.log`. Unauthenticated GitHub search API (direct curl).

- `message_size_refactoring decompress`: **0 hits**.
- `decompressed message larger than max`: 3 hits — **#44129** (our own
  open PH2 issue: decompressed streaming messages retained for the life
  of the channel — PH2 transport message assembly, DIFFERENT site and
  mechanism from this CHTTP2 compression-filter finding; cited as
  related, not a dup), **#43012** (closed — see below), **#22575**
  (closed, 2019-era "Move decompression into gRPC Core" — unrelated).
- `gzip bomb decompression memory`: **0 hits**.
- `decompression bomb retained memory`: **0 hits**.
- `message_size_refactoring`: 1 hit — **#44084** (our own open PH2 PR,
  max_recv enforcement on inbound message assembly — different site).
- Own open PRs enumerated: **73 grpc/grpc + 6 grpc-node = 79**, all
  titles scanned — none caps decompression output or touches
  `DecompressMessage` / the `message_size_refactoring` gate. Own open
  issues: #44099, #44129, #44130 — none matches.

**#43012 — NOT clean, read firsthand (issue page HTML, 2026-12-07;
core API 403 rate-limited):** "CHTTP2: `grpc.max_receive_message_length`
not enforced until the whole message is buffered" (christianscott,
2026-07-17, CLOSED): "gRPC servers should reject messages that exceed
the max message size before loading the full message. For uncompressed
messages this should happen as soon as the length is read in the header,
and for compressed messages this should happen as soon as the
decompressed message exceeds the max message size." Closed as "fixed
by #43227" (the message_size_refactoring change). **Distinction claimed
for this finding:** #43227 fixed #43012 only for the experiment-ON
path. With the experiment explicitly disabled, the exact defect #43012
described is still live — proven live on the 1.86.0 wheel in lane
L1563 — PLUS new evidence #43012 never had: the inflated buffer is
retained for the server's lifetime and stacks across bombs
(§1). Whether this files as a new High or as a follow-up/reopen of
#43012 is the parent's call; the PR body must cite #43012 and #43227
and state the residual plainly. **Do NOT file as a silent new bug.**

## 6. Status

- Pack written by driver 5 (2026-12-07). Diff + test verified (§8).
- **NOT filed — parent severity assessment owed** (High vs escalation
  of C-L09-1 vs follow-up to #43012). File ONLY after the parent
  confirms High.
- Master-build re-test owed (proof is wheel-only, grpcio 1.86.0).

## 7. Honest limits / residuals

- **Unboundedness is extrapolated, not demonstrated to the endpoint:**
  5 bombs is the longest run (1.13 GiB and still growing on the last
  bomb). A longer run could in principle plateau; lane residual
  R-L1563-1 (extend to 8–10 bombs) is owed for the linearity claim.
- **No OOM kill was produced:** the shared sandbox VM could not be
  driven to OOM without risking other lanes' processes. The OOM-kill
  endpoint is inferred from linear retained growth, not observed.
- **Non-default flag:** default (flag ON) servers are unaffected. How
  often operators disable `message_size_refactoring` in production is
  unknown.
- **Retaining holder NOT pinned:** the exact object holding the inflated
  buffer after the call fails was not traced to a single site. Two
  live-consistent hypotheses: (a) per-thread glibc malloc arenas
  retaining freed heap (each bomb handled by a different server-pool
  thread grows a fresh arena; reuse steps of +1.6/+1.7 MiB fit this);
  (b) a lingering reference to the rejected message. The fix bounds the
  allocation to ~max_recv regardless of holder, so the retained amount
  is bounded to ~max_recv per bomb either way — but the pack does not
  claim to have fixed a specific leak site. Per-call arenas ARE
  destroyed (`Arena::Destroy` frees zones), so the call arena is ruled
  out as the holder.
- **PH2 unchecked:** PH2 has its own message assembly
  (`message_assembler.h`); whether it shares an uncapped decompression
  path was not investigated — residual, out of scope for this pack.
- **Growth is stochastic per bomb** (reuse vs fresh allocation); the
  mechanism of the reuse/fresh decision was not traced to source.
- **Missing-trailers anomaly** (legs 2/2R, one step each, no trailers
  within the 3 s hold on a growth step; leg 2S with a 30 s hold saw
  prompt trailers on all 5 steps): recorded, not claimed; residual
  R-L1563-3.

## 8. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-C-L1563-1.md` (this file).
- **Diff:** `diffs/cl1563-1.diff` — 68 lines, 2 files, **+43/−3**,
  SHA256 `9a6d0b38d2a63756d89d51e8f224a30e2c8465e1738008511f5a07ea3eb8b493`.
- **Files changed:**
  - `src/core/ext/filters/http/message_compress/compression_filter.cc`
    (+10/−3; unconditional decompression cap in `DecompressMessage`)
    — fixed SHA256
    `7ce034a957a0d4bb16d1c12becdd49150953af2e3bfb3781e0d10590c2334e30`
    (pre-fix `78f36ab7890c3aada9ed1824363090cfafc9b11d913853b9aa9cf2ad6c032a8b`).
  - `test/core/filters/compression_filter_test.cc` (+33/−0; new
    `ServerFilterCapsDecompressedBombSize` FILTER_TEST) — fixed SHA256
    `a1355dd8ec6455b910b2ac9fdfd5ec31f409079aca444dc9b1f3ef30b8db26c0`
    (pre-fix `7883483ca53582e722ab11c5e36483e49bb1f26e47767cfaf946b8b0a15e8d3f`).
- **Base identity:** both changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69f640` before the fix (SHAs
  above match `git show <commit>:<path> | sha256sum` for both commits,
  run firsthand this turn).
- **Apply checks** (pristine fork-master checkout in a throwaway
  worktree `worktrees/cl1563-1-verify-parent`, removed after):
  `git apply --check` CLEAN; `git apply` OK and both resulting files
  BYTE-IDENTICAL to the fixed worktree files (post-fix SHAs above
  reproduced); `git apply -R --check` CLEAN; reverse apply OK and the
  tree returned to clean (0 dirty files).
- **Worktree:** `pr-work/cl1563-fix` (detached HEAD fork master
  `47536d69f640`, only the 2 fix files modified).
- **Proposed PR title:** `[core] Cap decompression output at max_recv_message_length regardless of message_size_refactoring`
- **Branch (to be pushed):** `fix/cl1563-1-decompression-cap`
