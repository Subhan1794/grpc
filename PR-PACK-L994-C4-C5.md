# PR PACK — L994-C4 + L994-C5: None channel credentials → SIGSEGV in `Channel.__cinit__` (HIGH, combined)

**Status: LIVE-VERIFIED HIGH (wheel-only), PR-READY DRAFT. File only after
the owed master-build re-test + ASan confirmation (see "Master-build
re-test status") and a fresh GitHub API dup screen immediately before
filing (the dup screen in this pack was run by this worker 2026-12-06
~09:2x PKT — see "Dup screen"). The coordinator/parent files; this
worker only drafts.**

- Candidates: L994-C4 (lane leg b07) + L994-C5 (lane leg b09), lane L994,
  note `lanes/L994/NOTE-L994-rce-python-cext-9.md` (note SHA256
  `1a213e3d1a4ab4158aeea7ce1aef30e6653677e7e416cfac4c6a549a735d49ab`,
  verified firsthand this turn).
- Live PoC: released grpcio 1.86.0 wheel, loopback/UDS only. Evidence:
  `lanes/L994/poc_l994.py` (`b07()`, `b09()`), `lanes/L994/run_l994.py`,
  `lanes/L994/logs/b07_r1.log`, `b07_r2.log`, `b09_r1.log`, `b09_r2.log`,
  `lanes/L994/pins/b07-pin.txt`, `b09-pin.txt`.
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`; fork master
  `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files are
  byte-identical between hunt HEAD and fork master before the fix
  (`credentials.pyx.pxi` SHA256
  `ac61c7bc2997f7d6f3973446df0e1e42d1b58c9eb6d370bbcadc1dee5cb10146`;
  `cygrpc_test.py` SHA256
  `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- Fix diff: `diffs/l994-c4-c5.diff` (SHA-256
  `359a4005625c372dc71cbba8a35826d252baae148e958330aeef57b478572edf`,
  82 lines, 2 files, +53/−0), generated from a real edit in worktree
  `pr-work/l994-c4-c5` (detached fork master `47536d69`); `git apply
  --check` CLEAN and reverse-apply CLEAN in a pristine fork-master
  worktree (`pr-work/l994-c4-c5-verify`, left in place per task — not
  deleted), applied files byte-identical to the worktree fix (verified
  firsthand by this worker).
- Combined-vs-separate: COMBINED into one PR by this pack (see §7 for
  the evidence). Both findings are the same defect pattern in the same
  file (`credentials.pyx.pxi`), 20 lines apart, crashing at the same
  sink (`Channel.__cinit__` → `credentials.c()`). The two hunks are
  independent, so the parent may still split them into two PRs with no
  rework — but one PR is the coherent unit for review. (This answers
  the lane's open question R-L994-3 / "L994-C5 fold-into-L994-C4 vs
  separate" as combined, with evidence; the parent decides.)

## Proposed PR title

`[Python] Reject None credentials in XDSChannelCredentials and CompositeChannelCredentials instead of segfaulting`

## 1. Issue

**DETERMINISTIC — not heap-reuse-dependent.** Both crashes are NULL
pointer derefs on directly-constructed credentials objects, not
use-after-free: a None credential is stored unchecked and its `.c()`
cdef method is dispatched on a NULL pointer when a `Channel` is
built. Each crashed rc=-11 ×2 on the lane's runs. Both are
init-independent by construction: `Channel.__cinit__` calls
`fork_handlers_and_grpc_init()` before `.c()`, so grpc IS initialized
by crash time.

**L994-C4 (b07):** `Channel(target, (), XDSChannelCredentials(None))`
segfaults at channel creation. `XDSChannelCredentials.__cinit__`
stores None unchecked; `Channel.__cinit__` calls `credentials.c()`
→ `self._fallback_credentials.c()` on NULL.

```python
from grpc._cython import cygrpc
ch = cygrpc.Channel(b"127.0.0.1:1", (), cygrpc.XDSChannelCredentials(None))  # SIGSEGV
```

| Run | Observed |
|-----|----------|
| b07 r1/r2 (`logs/b07_r1.log`, `b07_r2.log`) | **rc=-11 (SIGSEGV) ×2** — each log shows the `xds built:` line, then the process dies in `Channel.__cinit__` |
| b07 pin (`pins/b07-pin.txt`, verified firsthand) | **signo=11, si_code=1, si_addr=(nil), rip_off `0x7b118f`, insn `ff 10` (`call *(%rax)` with `rax=0x0` — cdef `.c()` dispatch on NULL)**, return chain `+0x7f0358` (the `Channel.__cinit__` credentials-invocation site) |

**L994-C5 (b09):** `Channel(target, (),
CompositeChannelCredentials(None, None))` segfaults at channel
creation. `CompositeChannelCredentials.__cinit__` stores both args
unchecked; `.c()` calls `self._channel_credentials.c()` on NULL.
(The `_composition(None)` path for the call-credentials half is NOT
a crash: leg b08 shows it raises `TypeError` cleanly at `iter(None)`
— only the channel-credentials half crashes.)

```python
from grpc._cython import cygrpc
ch = cygrpc.Channel(b"127.0.0.1:1", (), cygrpc.CompositeChannelCredentials(None, None))  # SIGSEGV
```

| Run | Observed |
|-----|----------|
| b09 r1/r2 (`logs/b09_r1.log`, `b09_r2.log`) | **rc=-11 (SIGSEGV) ×2** — each log shows the `comp built:` line, then the process dies in `Channel.__cinit__` |
| b09 pin (`pins/b09-pin.txt`, verified firsthand) | **signo=11, si_code=1, si_addr=(nil), rip_off `0x7b0ad0`, insn `ff 10` (`call *(%rax)`)**, return chain `+0x7f0358` (the same `Channel.__cinit__` caller as b07 — same sink, different fix site, different faulting address) |

## 2. Root cause

`src/python/grpcio/grpc/_cython/_cygrpc/credentials.pyx.pxi`
(at hunt HEAD `507a9537`) and the shared sink in
`channel.pyx.pxi`:

- **C4 — `XDSChannelCredentials.__cinit__` (:272–273 pre-fix):**
  `def __cinit__(self, fallback_credentials)` does
  `self._fallback_credentials = fallback_credentials` with no check.
  `.c()` (:276) calls `self._fallback_credentials.c()` on the NULL
  pointer.
- **C5 — `CompositeChannelCredentials.__cinit__` (:253–255
  pre-fix):** `def __cinit__(self, call_credentialses,
  channel_credentials)` stores both args unchecked. `.c()` (:258)
  calls `self._channel_credentials.c()` first, then
  `_composition(self._call_credentialses)` — the NULL channel
  credential is dereferenced before the call-credentials half is
  even reached.
- **Shared sink — `Channel.__cinit__`
  (`channel.pyx.pxi:533-551`):** `c_channel_credentials = (
  channel_credentials.c() if channel_credentials is not None else
  grpc_insecure_credentials_create())`. The `is not None` check
  covers a None *credentials object*; it cannot cover a credentials
  object that was itself built around None. The fix therefore belongs
  in the two credentials `__cinit__`s, not in `Channel.__cinit__`.
- Precedent in the same file: `ComputeEngineChannelCredentials`
  (:513–515) raises `ValueError("Call credentials may not be
  None.")` for its None argument, and `xds_server_credentials`
  (:464–466) raises `ValueError("Fallback credentials may not be
  None.")` for a None fallback. This fix mirrors those two
  established idioms — the C4 message is verbatim the
  `xds_server_credentials` message. It introduces no new pattern.
- **Why raising in `__cinit__` is safe here (checked firsthand):**
  neither `CompositeChannelCredentials` nor `XDSChannelCredentials`
  defines a `__dealloc__` — the `__dealloc__`s in
  `credentials.pyx.pxi` are `SSLSessionCacheLRU` (:183),
  `SSLChannelCredentials` (:202), `ServerCertificateConfig` (:291),
  `ServerCredentials` (:307) and `ALTSChannelCredentials` (:488).
  A `__cinit__` raise therefore cannot trigger the L983-C1/L987-C1
  failure-cleanup class (`__dealloc__` → `grpc_shutdown()` with no
  prior `grpc_init()`).
- **Public API cannot reach these crashes** (checked firsthand at
  HEAD, `src/python/grpcio/grpc/__init__.py`): `xds_channel_credentials`
  defaults a None fallback to `ssl_channel_credentials()` (:1740–1755),
  and `composite_channel_credentials` dereferences
  `channel_credentials._credentials` first (:1825), raising
  `AttributeError` on None before any cygrpc constructor runs. The
  exposure is direct-cygrpc use only — which is the same exposure as
  every other finding in this family.

## 3. Impact

Deterministic SIGSEGV (process crash) in the Python C extension
(`cygrpc`) from one-line, pure-Python triggers against the importable
`grpc._cython.cygrpc` API — no RPC, no network needed (the target
`127.0.0.1:1` is never connected; the crash happens while building
the channel). The faulting instruction is an indirect call through a
NULL pointer (`call *(%rax)`, `rax=0x0`), i.e. the NULL deref itself,
not control flow through attacker-influenced heap contents — so the
severity is High (reliable local-process crash / DoS), not Critical:
no memory corruption beyond the crash was demonstrated, and the
trigger is cygrpc-level (the public `grpc.Channel` API never passes
None through to these cygrpc constructors; see §2). Threat model is
the same as L708/L715/L777/L928/L947/L959/L965: Python code in the
process calls the importable cygrpc entry points with
attacker-influenced objects.

## 4. Reproduction

Runtime: released grpcio 1.86.0 wheel in
`~/workspace/bounty-grpc/poc-venv` (`grpc.__version__ == 1.86.0`).
Harness: `lanes/L994/poc_l994.py` (`b07()`, `b09()`) +
`run_l994.py` (fresh subprocess ×2).

```sh
cd ~/workspace/bounty-grpc/lanes/L994
V=~/workspace/bounty-grpc/poc-venv/bin/python

$V poc_l994.py b07   # rc=-11, log shows "xds built:" then dies in Channel()
$V poc_l994.py b07   # rc=-11 again
$V poc_l994.py b09   # rc=-11, log shows "comp built:" then dies in Channel()
$V poc_l994.py b09   # rc=-11 again
```

Minimal triggers (the whole PoCs — see §1). Observed pins (lane,
re-confirmed firsthand from `pins/b07-pin.txt` / `b09-pin.txt`):
b07: signo=11, si_addr=(nil), rip_off `0x7b118f`, insn `ff 10`, ret
`+0x7f0358`. b09: signo=11, si_addr=(nil), rip_off `0x7b0ad0`, insn
`ff 10`, ret `+0x7f0358`.

## 5. Fix

Minimal, in the two `__cinit__`s only — mirrors the
`ComputeEngineChannelCredentials` / `xds_server_credentials`
None-guard idiom. No core changes, no API changes, no new files.

`src/python/grpcio/grpc/_cython/_cygrpc/credentials.pyx.pxi`,
`CompositeChannelCredentials.__cinit__` (:253–259 post-fix; pre-fix
:253–255):

```diff
@@ -251,6 +251,10 @@ cdef class SSLChannelCredentials(ChannelCredentials):
 cdef class CompositeChannelCredentials(ChannelCredentials):
 
   def __cinit__(self, call_credentialses, channel_credentials):
+    if call_credentialses is None:
+      raise ValueError('Call credentials may not be None.')
+    if channel_credentials is None:
+      raise ValueError('Channel credentials may not be None.')
     self._call_credentialses = call_credentialses
     self._channel_credentials = channel_credentials
```

`XDSChannelCredentials.__cinit__` (:272–277 post-fix; pre-fix
:272–273):

```diff
@@ -270,6 +274,8 @@ cdef class CompositeChannelCredentials(ChannelCredentials):
 cdef class XDSChannelCredentials(ChannelCredentials):
 
     def __cinit__(self, fallback_credentials):
+        if fallback_credentials is None:
+            raise ValueError('Fallback credentials may not be None.')
         self._fallback_credentials = fallback_credentials
```

1. **C4: refuse a None `fallback_credentials`.** Entry guard in
   `__cinit__`: raise `ValueError('Fallback credentials may not be
   None.')` — verbatim the `xds_server_credentials` message.
2. **C5: refuse None `call_credentialses` and None
   `channel_credentials`.** Entry guards in `__cinit__`: raise
   `ValueError('Call credentials may not be None.')` /
   `ValueError('Channel credentials may not be None.')` — the first
   verbatim the `ComputeEngineChannelCredentials` message.
3. **Deliberate tightening, stated plainly:** the
   `call_credentialses=None` half did NOT crash — `_composition(None)`
   raised `TypeError` at `.c()` time via `iter(None)` (lane leg b08).
   It now raises `ValueError` at construction instead. That is a
   behaviour change for a previously-clean (if late) error, made so
   both required arguments are validated at the same place and time;
   no in-tree caller passes None there (the public wrapper always
   passes a tuple, §2), and no test expects the `TypeError`.
4. Nothing else changes: no guard in `Channel.__cinit__` (it cannot
   see inside a built credentials object), no `__dealloc__` added.

## 6. Tests

Regression tests added in the diff (not run in-sandbox — no Cython
build exists here; CI must run them):

`src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`,
`TypeSmokeTest` (inserted after `testServerStartNoExplicitShutdown`,
post-fix :108–154):

- `test_xds_channel_credentials_none_fallback` — the exact b07
  trigger (`Channel(b"127.0.0.1:1", (),
  XDSChannelCredentials(None))`) asserts `ValueError("Fallback
  credentials may not be None")`. The inner constructor raises
  before the `Channel` is even built. Without the fix this test
  crashes the test runner (SIGSEGV in `Channel.__cinit__`) rather
  than failing — the docstring says so.
- `test_composite_channel_credentials_none` — two asserts: the exact
  b09 trigger (`CompositeChannelCredentials(None, None)`) asserts
  `ValueError("Call credentials may not be None")` (the first guard
  fires), and `CompositeChannelCredentials((), None)` — an empty
  call-credentials tuple, which the public wrapper itself can pass —
  asserts `ValueError("Channel credentials may not be None")`
  (the crashing half). Without the fix the second form crashes the
  runner.

What was checked in-sandbox (and what was not):

- `python3 -m py_compile` on the touched test file: **OK**.
- The `.pyx.pxi` fix was **not** compiled: Cython is not installed in
  this environment (system python and `poc-venv` both lack it), and no
  C-extension build exists here. The edit uses only constructs already
  present in the same file (`is None` check, `ValueError` — verbatim
  the `ComputeEngineChannelCredentials` / `xds_server_credentials`
  idiom) — but CI must compile it. Do not claim a build check.
- The new tests were **not** executed (no built `cygrpc` with the
  fix). Their constructions are copied from the lane's live b07/b09
  legs, which ran on the wheel; CI must validate them.

## 7. Relationship to earlier reports — fold vs separate (evidence only)

**The fold decision itself is the PARENT's. This section supplies
evidence only; it does not decide the filing. This pack is built
combined: its diff contains both the C4 and the C5 guard.**

### C4 + C5 combined — why one PR

- **Same file, same defect pattern, same sink:** both guards live
  in `credentials.pyx.pxi` (20 lines apart), both reject a None
  credential that would otherwise be stored as a NULL C pointer,
  and both crash at the same call site — `Channel.__cinit__` →
  `credentials.c()`, return address `+0x7f0358` in both pins.
- **Different fix sites, proven distinct:** the faulting addresses
  differ (`0x7b118f` for C4, `0x7b0ad0` for C5) because the NULL
  dispatch happens in two different `.c()` methods
  (`XDSChannelCredentials.c` vs
  `CompositeChannelCredentials.c`). Neither guard fixes the other
  finding — a C4-only PR would still crash on C5's trigger and vice
  versa. The combined PR fixes both because it contains both guards.
- **Independent hunks:** the C5 hunk is `@@ -251,6 +251,10 @@`,
  the C4 hunk is `@@ -270,6 +274,8 @@`. They do not overlap, so
  the parent may split them into two PRs with no rework if that is
  preferred. The combined PR is the default because the review is
  one logical change ("None channel credentials must not reach C as
  NULL").

### Same-area neighbours that are NOT folded here

- **L130-RB-4:** Ruby `XdsChannelCredentials.allocate.compose` —
  different language, different defect.
- **C-L27-1a:** a C-core CRL-directory wrinkle that happens to
  mention `fallback_credentials` — different defect.
- **R-L955-2 (Low, record-only):** the TLS signer + NULL cert-chain
  crash (`SSLChannelCredentials(..., signer=...)`) — same sink file
  area, different class and trigger (a signer with a NULL chain,
  not a None credential object). No PR is filed for Lows.
- **L983-C7 (`_AioCall` channel=None):** the same None-typed-arg
  pattern in a different class/file — precedent, not a duplicate.
- **L994-C2/C3 (sibling pack `PR-PACK-L994-C2-C3.md`):** the same
  None-typed-arg pattern in `aio/server.pyx.pxi` — different file,
  separate pack/PR.

### Rebase-risk map (for the parent's filing step)

- `credentials.pyx.pxi`: **no prior diff touches it at all**
  (checked across all of `diffs/*.diff`), and no open PR of ours
  touches it — this file is conflict-free.
- `cygrpc_test.py` `TypeSmokeTest`: this diff's test hunk is
  `@@ -106,6 +106,53 @@` (after
  `testServerStartNoExplicitShutdown`). Neighbours: #44163
  (L969-C2, filed — `@@ -130,6`, below, no overlap); L969-C4
  (pack-only, NOT filed — `@@ -89,6`, above, no context overlap);
  #44153 (L969-C1, filed — `@@ -84,6`, above, no overlap);
  #44147/L978-C2 (filed — `@@ -61,6`, above, no overlap). The
  sibling L994-C2-C3 pack's test hunk is `@@ -89,6` (after
  `test_metadata_plugin_call_credentials_up_down`) — a different
  anchor with disjoint context, so the two L994 packs do not
  conflict with each other even if one merges first.

## 8. Dup screen (this worker, fresh GitHub API via direct curl, 2026-12-06 ~09:2x PKT)

Fresh `api.github.com/search/issues` queries run by this worker this
turn (unauthenticated search API; totals are the API's
`total_count`, cross-checked by enumerating returned items — MCP
`search_issues` `total_count` is UNRELIABLE per the 2026-12-06
lesson, so live counts were verified with direct curl).
Verdict: **CLEAN for both findings.**

- **Q-C4a** (`repo:grpc/grpc XDSChannelCredentials None crash`):
  total **0**.
- **Q-C4b** (`repo:grpc/grpc xds credentials fallback None segfault`):
  total **0**.
- **Q-C5a** (`repo:grpc/grpc CompositeChannelCredentials None crash`):
  total **1**. **#35957** (closed — `[surface] Add an API to inject
  connected endpoints into servers`, an API-addition issue, not a
  crash, not None credentials). Different.
- **Q-C5b** (`repo:grpc/grpc composite channel credentials segfault
  None`): total **4**, all Ruby: **#42065** (open — `Ruby call
  credentials callback proc swept prematurely`), **#11762**
  (closed — `Ruby Segmentation Fault`), **#15227** (closed — `Ruby
  bindings, Segmentation faults`), **#13103** (closed — `[Ruby]
  Reporting a Segmentation fault in grpc when querying Google Cloud
  Datastore`). All different language, none a Python None-credential
  crash.
- **#43519 verified directly** (`/repos/grpc/grpc/pulls/43519`):
  state open, merged false — `[PH2] Fix null pointer dereference
  on initial HEADERS with END_STREAM`. Neither C4 nor C5 is a PH2
  END_STREAM crash; NOT relevant to either finding.
- **Our own open PRs:** `repo:grpc/grpc is:pr author:Subhan1794
  is:open` returned total_count **66** at ~09:2x PKT, and all 66
  items were enumerated across 3 pages (numbers #44083–#44163).
  Closest are #44100 (`[xds] Fix client crash (SIGSEGV) on
  LoadStatsResponse without load_reporting_interval` — C-core xDS
  LRS, different), #44102 (`[xds] Do not apply the 4 MiB receive
  limit to the ADS channel` — different), #44118 (`[python] Reject
  non-wrapped values for the xDS logical-DNS fake-generator key` —
  different), #44096 (`[credentials] Add expected-issuer check to
  the JWT verifier` — different). No already-filed PR of ours covers
  either fix site. (Note: #44164, L969-C3, was filed ~09:20 PKT
  *after* this enumeration, bringing grpc/grpc open PRs to 67 — 73
  total with the 6 grpc-node PRs. #44164 touches only
  `aio/completion_queue.pyx.pxi`, 1 file, no test — no overlap with
  this pack.)
- **Our own open issues:** 3 (#44130, #44129, #44099 — all PH2,
  different defects).
- Conclusion: no open upstream issue or PR matches an
  `XDSChannelCredentials(None)` or
  `CompositeChannelCredentials(None, None)` crash or a fix to
  `credentials.pyx.pxi`'s channel-credentials `__cinit__`s; no
  already-filed PR of ours covers these fix sites. A fresh dup
  screen is still owed immediately before filing (per standing
  rule).

## 9. Master-build re-test status — OWED

- **OWED, not done, for BOTH findings.** All proof so far (lane
  b07/b09, ×2 each) is on the released grpcio 1.86.0 wheel, not on a
  master build (wheel caveat R-L686-2 / R-L994-1, parent-owned). No
  master-build proof is claimed anywhere in this pack. **ASan
  confirmation is likewise OWED** — no ASan-built wheel exists here.
- Both legs are blocked in-sandbox (from-source build infeasible:
  sparse checkout, no Cython/setuptools, low free RAM), so the legs
  stay owed, never claim they ran.
- The source-level root cause is pinned at HEAD (both `__cinit__`s
  and the `Channel.__cinit__` sink byte-identical between hunt HEAD
  and fork master; the unguarded paths read firsthand from the HEAD
  source), and both defects are deterministic on the wheel — but a
  master-build re-test (rebuild `cygrpc` from hunt HEAD `507a9537`,
  drive the b07/b09 legs, confirm the crashes, then confirm the fix
  raises `ValueError`) is still the required confirmation before
  filing. The regression tests in §6 are the vehicle for that
  re-test once a master build exists (they should crash the runner
  pre-fix and pass post-fix).
- If a master-build re-test does NOT crash pre-fix, that
  contradicts the HEAD source read and must be reported, not
  papered over.

## 10. What NOT to include

- Do NOT claim the crashes are heap-reuse-dependent — both are
  deterministic (NULL derefs, rc=-11 ×2 each, init-independent by
  construction).
- Do NOT claim a master-build re-test or ASan confirmation — none
  has been run (owed, §9).
- Do NOT claim the fix or the tests were compiled/run — Cython and
  the C-extension build are absent in-sandbox; CI must validate
  both.
- Do NOT claim this worker ran a live re-run of b07/b09 — the legs
  were not re-run here (logs + pins re-confirmed firsthand from
  disk); the live proof is the lane's.
- Do NOT conflate with L130-RB-4 (Ruby), C-L27-1a (CRL wrinkle),
  R-L955-2 (TLS signer — Low, no PR), or L983-C7 (different class).
- Do NOT claim the public `grpc` API is affected — it is not (§2:
  the public wrappers never pass None through). The exposure is
  direct-cygrpc use.
- Do NOT hide the §5(3) tightening: `call_credentialses=None` went
  from `TypeError` at `.c()` time to `ValueError` at construction.
- Do NOT claim either guard fixes the other finding — C4's guard
  does not fix C5's trigger and vice versa; the combined PR fixes
  both only because it contains both guards.

## 11. Verification footer (this turn, firsthand)

- **Pack:** `PR-PACK-L994-C4-C5.md` (this file).
- **Diff:** `diffs/l994-c4-c5.diff` — 82 lines, 2 files,
  **+53/−0**, SHA256
  `359a4005625c372dc71cbba8a35826d252baae148e958330aeef57b478572edf`.
- **Files changed:**
  - `src/python/grpcio/grpc/_cython/_cygrpc/credentials.pyx.pxi`
    (+6/−0; C5 guards :253–259, C4 guard :272–277 post-fix) — fixed
    SHA256
    `50b3b5a9fd2bf1e8788b7ecc00d6d196e6b333d9716a8d106152e433186b1f75`
    (pre-fix `ac61c7bc2997f7d6f3973446df0e1e42d1b58c9eb6d370bbcadc1dee5cb10146`).
  - `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py`
    (+47/−0; C4 test + C5 test, :108–154 post-fix) — fixed SHA256
    `4be61d608a59774dd7f2fb395f98ce1d69324f38e65c5c76df2a4dba6fc9841a`
    (pre-fix `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- **Base identity:** both changed files byte-identical between hunt
  HEAD `507a9537` and fork master `47536d69` before the fix (SHAs
  above; verified via `git show <commit>:<path> | sha256sum` for
  both commits, and the worktree files matched before editing).
- **Apply checks** (pristine fork-master checkout in worktree
  `pr-work/l994-c4-c5-verify`, left in place per task):
  `git apply --check` CLEAN; `git apply` OK and both resulting
  files BYTE-IDENTICAL to the fixed worktree files (`cmp` clean);
  `git apply -R --check` CLEAN; reverse apply OK and the tree
  returned to clean (0 diff lines). The diff applies to hunt HEAD
  `507a9537` as well (changed files byte-identical between the two
  bases), but apply was verified against fork master only.
- **Worktree:** `pr-work/l994-c4-c5` (detached HEAD fork master
  `47536d69f6`, only the 2 fix files modified; sparse-checkout
  extended with `src/python/grpcio/grpc/_cython/_cygrpc` and
  `src/python/grpcio_tests/tests/unit`, same pattern as the
  L969-C1 worktree).
- **Evidence re-confirmed firsthand this turn:** lane note read in
  full (SHA verified `1a213e3d...`); b07 pin (`pins/b07-pin.txt`:
  signo=11, si_addr=(nil), rip_off `0x7b118f`, insn `ff 10`, ret
  `+0x7f0358`); b09 pin (`pins/b09-pin.txt`: signo=11, si_addr=
  (nil), rip_off `0x7b0ad0`, insn `ff 10`, ret `+0x7f0358`); b07/b09
  logs (`logs/b07_r1.log`, `b07_r2.log`, `b09_r1.log`, `b09_r2.log`,
  each showing the `built:` line then ending mid-leg, consistent
  with SIGSEGV in `Channel.__cinit__`); the b08
  `TypeError`-at-`iter(None)` control (lane note); the unguarded
  `__cinit__`s, the `Channel.__cinit__` sink and the absence of
  `__dealloc__` on both classes read from the HEAD source; the
  `ComputeEngineChannelCredentials` / `xds_server_credentials`
  guard precedents read from `credentials.pyx.pxi` at HEAD; the
  public-wrapper None handling read from `grpc/__init__.py` at
  HEAD; #44163's files read via the GitHub API.
- **Rules observed:** no PR/issue opened, pushed, or commented on;
  no `git push` of any kind; no crons/schedules; no files deleted
  (verify worktrees left in place per task); no credentials used;
  no live probe run by this worker; no `MEMORY.md` edit.
