# PR PACK — L947-C8: `compression_algorithm_name()` with an invalid algorithm returns uninitialized stack bytes (info leak, CWE-908 / CWE-200)

**Status: LIVE-VERIFIED (wheel only), PR-READY. Parent opens the PR. Parent must run a FRESH GitHub API dup screen immediately before filing (per the PR-direct rule) — the screen recorded here must not be relied on stale.**

- Candidate: L947-C8 (lane L947, note `lanes/L947/L947-rce-python-cext-2-NOTE.md` §1, Findings row — coordinator to add, Medium).
- Live verification: lane L947 legs K1/K3 (harness `poc_l947.py`, runner `run_l947.py`, logs `lanes/L947/logs/k1_r1.log`, `k1_r2.log`, `k3_r1.log`, `k3_r2.log`); note SHA256 `9b2fe2b9954d7ab876e34add79c5783332a5a5c2b0daac454ce8d78b8e120383` (note body lines 1–374).
- Master HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. Fork master: `47536d69f640e3cab2fd79eb67800537db9cb51c`. Both changed files are byte-identical between hunt HEAD and fork master (records.pyx.pxi SHA256 `0650fdb924472949f335284f10898c38d253e56335e6038f7b8b0ccd6108a78a`; cygrpc_test.py SHA256 `88c0666d1fdbcb69bea6cb926f66a315301db890eceb9eddb389590f23e30d98`).
- Diff: `diffs/l947-c8.diff` — SHA256 `7685398da2a0774e8f8c38f405268b5ee42a2fe547f2623c6b4a9ff04132e149`, 2 files, +29/−2. Worktree: `pr-work/l947-c8` (detached HEAD 47536d69, fix applied, only the two fix/test files modified). Verified to apply cleanly against a pristine fork-master checkout (`git apply --check` passed; applied files byte-identical to the worktree; `git apply --reverse --check` passed and the tree reversed clean).

## Proposed PR title

`[Python] Raise ValueError for an invalid algorithm in compression_algorithm_name()`

## Proposed PR body (paste-ready, professional)

### Issue

`grpc._cython.cygrpc.compression_algorithm_name()` returns
uninitialized stack memory as `bytes` when called with an
out-of-range compression algorithm, instead of raising an error.

```python
from grpc._cython import cygrpc
cygrpc.compression_algorithm_name(999)    # b'\xf0\x8e\x10\x94\xb2q' — varies every run
cygrpc.compression_algorithm_name(2**31)  # b'\xf0\x0e\x24\x66\xd4\x75' — varies every run
```

Every call returns 6 varying bytes starting with `0xf0` — a
stack-pointer fragment read via `strlen` — so the leaked bytes
differ on every run. Valid algorithms are unaffected
(`0` → `b'identity'`, `1` → `b'deflate'`, `2` → `b'gzip'`).

### Root cause

The core function returns a success flag and only writes `*name`
on success (`src/core/lib/compression/compression.cc:53-64`,
verified verbatim):

```cpp
int grpc_compression_algorithm_name(grpc_compression_algorithm algorithm,
                                    const char** name) {
  const char* result = grpc_core::CompressionAlgorithmAsString(algorithm);
  if (result != nullptr) {
    *name = result;
    return 1;
  }
  return 0;
}
```

But the Cython wrapper
(`src/python/grpcio/grpc/_cython/_cygrpc/records.pyx.pxi:192-197`)
ignored the return value and returned the pointer unconditionally:

```python
def compression_algorithm_name(grpc_compression_algorithm algorithm):
  cdef const char* name
  with nogil:
    grpc_compression_algorithm_name(algorithm, &name)
  # Let Cython do the right thing with string casting
  return name
```

`name` is never initialized, so for an invalid algorithm the
`return name` line converts whatever garbage the stack slot holds
into a `bytes` object (strlen-terminated read). Out-of-range values
that fit the C enum reach the core function (e.g. `999`,
`2**31`); values outside the enum range are already rejected
earlier by Cython's enum conversion with `OverflowError`
(`-1`, `2**40`).

### Impact

Uninitialized stack disclosure (CWE-908 / CWE-200) through a
publicly importable Cython entry point: any Python code in the
process that passes an attacker-influenced integer to
`compression_algorithm_name()` receives 6 bytes of stack content
per call, with fresh bytes on every call. No crash, no
authentication needed, no server involved. The leaked bytes are
stack-pointer fragments in the observed runs; the underlying
defect is an uninitialized-pointer return, so the content is
whatever the stack slot happens to hold. Severity is Medium:
information disclosure only, no memory-safety crash demonstrated.

### Reproduction (live, released grpcio 1.86.0 wheel, no server needed)

Fresh subprocess per leg (`poc_l947.py` legs K1–K7,
`run_l947.py`, 2 rounds):

```python
from grpc._cython import cygrpc
cygrpc.compression_algorithm_name(999)    # K1
cygrpc.compression_algorithm_name(2**31)  # K3
cygrpc.compression_algorithm_name(-1)     # K2
cygrpc.compression_algorithm_name(2**40)  # K4
cygrpc.compression_algorithm_name(0)      # K7
cygrpc.compression_algorithm_name(1)      # K7
cygrpc.compression_algorithm_name(2)      # K7
```

Observed (logs `lanes/L947/logs/k1_r1.log`, `k1_r2.log`,
`k3_r1.log`, `k3_r2.log`):

- K1 `compression_algorithm_name(999)`:
  `b'\xf0\x8e\x10\x94\xb2q'` (r1),
  `b'\xf0\x8e\xae\xb2\x12v'` (r2) — 6 bytes, first byte `0xf0`,
  remaining bytes differ per run.
- K3 `compression_algorithm_name(2**31)`:
  `b'\xf0\x0e\x24\x66\xd4\x75'` (r1),
  `b'\xf0\x0e\x7e\xda\xbf\x7f'` (r2) — same 6-byte `0xf0`-first shape.
- 14/14 runs across the lane (12-run sweep + 2 runner rounds)
  returned varying 6-byte values starting `0xf0`; 0 crashes.
- Controls, all clean: K2 `(-1)` → `OverflowError: value too
  large to convert to grpc_compression_algorithm`; K4 `(2**40)` →
  same `OverflowError` (Cython enum range check); K7 `(0/1/2)` →
  `b'identity'` / `b'deflate'` / `b'gzip'`.

### Fix

In `compression_algorithm_name()`, check the core call's return
value and raise `ValueError` for an invalid algorithm; initialize
`name` to `NULL` so the pointer can never be returned
uninitialized even if the core contract ever changes
(`src/python/grpcio/grpc/_cython/_cygrpc/records.pyx.pxi:192-201`
post-patch):

```python
def compression_algorithm_name(grpc_compression_algorithm algorithm):
  cdef const char* name = NULL
  cdef int success
  with nogil:
    success = grpc_compression_algorithm_name(algorithm, &name)
  if not success:
    raise ValueError(
        "Invalid compression algorithm: {}".format(algorithm))
  # Let Cython do the right thing with string casting
  return name
```

The fix is Python/Cython-layer only; core
`grpc_compression_algorithm_name()` is untouched, so the existing
core test (`test/core/compression/compression_test.cc:74-83`,
which already asserts the 0-return for
`GRPC_COMPRESS_ALGORITHMS_COUNT`) is unaffected. No internal
Python caller passes an invalid algorithm — a repo-wide search
finds no other caller of `compression_algorithm_name()` outside
its declaration (`grpc.pxi:815`) and this wrapper — so no
in-tree caller can newly raise.

### Tests

- New regression test `test_compression_algorithm_name_invalid`
  in `src/python/grpcio_tests/tests/unit/_cython/cygrpc_test.py:87-108`
  (`TypeSmokeTest`, next to the existing
  `test_next_call_event_after_close` guard): asserts `ValueError`
  for `999` and `2**31`, and asserts the valid names
  `b'identity'` / `b'deflate'` / `b'gzip'` for `0` / `1` / `2`.
  A regression here fails the test instead of leaking stack
  bytes; the pre-fix wheel returns garbage instead of raising.
- No other existing test covers this function (repo-wide search:
  no Python test references `compression_algorithm_name`).

### Relationship to earlier reports (dup screen)

Distinct site — this is not a duplicate of any known report:

- **#23191** (open): "server should not use a compression
  algorithm the client does not support" — a compression
  *negotiation* issue, not an uninitialized read; different
  mechanism, different layer.
- **#17935** (closed): untested compression channel arguments —
  test-coverage gap, not a memory-safety defect.
- PR-scoped search found no matching fix PR: our own open PRs
  #44112, #44115, #44110 fix different sites, and closed #42247
  and #20805 are unrelated.
- No upstream issue or PR mentions an uninitialized read, stack
  disclosure, or garbage return from
  `compression_algorithm_name()`.

## Filing notes

- File as ONE PR with the title/body above. Suggested branch
  name: `fix/l947-c8-compression-algorithm-name`.
- Fresh GitHub API dup screen owed immediately before filing
  (search `compression_algorithm_name`, `CompressionAlgorithmAsString`
  uninitialized, and the #23191 / #17935 family for any new fix PR).
- Honest limits to keep in the PR (already in the body): the live
  proof is on the released grpcio 1.86.0 wheel, not on a master
  build — see "Master-build re-test status" below. The fix is
  source-verified only here; CI must build the Cython extension
  and run the new regression test.

## What NOT to include

- No claim the fix was build- or test-verified locally (it was
  not — no Cython/C-extension build in this environment; see
  "Verification performed" below).
- No claim of a crash (there is none — 0 crashes in 14/14 runs)
  and no claim about what else the stack slot could hold (only
  the observed 6-byte `0xf0`-first fragments are evidence).
- No claim the master build reproduces the leak (owed — see
  below).
- No mention of the sandbox, the wheel harness, or the hunt.
  Professional wording only.

## Pack-only notes (not for the PR body)

- **Fix-shape judgment call:** the task brief allows either
  "raise `ValueError`" or "initialize `name = NULL` and return
  `None`". The pack does BOTH halves that are compatible:
  `name` is initialized to `NULL` AND the return value is
  checked with `ValueError` raised. Raising is preferred over
  returning `None` because (a) it matches the neighbouring
  guard in this file's test class
  (`test_next_call_event_after_close` raises `ValueError` for a
  bad Cython state), (b) a silent `None` would change the return
  type and could mask caller bugs, and (c) the `OverflowError`
  precedent for out-of-range enum values (K2/K4) already
  establishes that this function raises rather than returning a
  sentinel for bad input.
- **Why `ValueError`, not `OverflowError`:** the value DID fit
  the C enum (that is how it reached core); the failure is a
  semantically invalid algorithm, not a conversion overflow.
- **Scope boundary, stated plainly:** `CompressionOptions.enable_algorithm(999)`
  (lane leg K5) silently sets bitset 135 with no crash — a
  core-side oddity, noted only (residual R-L947-4); this PR does
  not touch it. `disable_algorithm` / `is_algorithm_enabled`
  take the same unvalidated enum but only read/write a bitset,
  so they have no uninitialized-read path; out of scope.
- **Core-test note:** the core already has a test asserting the
  0-return for an out-of-range algorithm
  (`test/core/compression/compression_test.cc:83`); the defect
  is purely that the Python wrapper ignored that return value.
  The core behaviour is correct and unchanged.

## Verification performed (by this worker, firsthand)

- `records.pyx.pxi` and `cygrpc_test.py` byte-identical between
  hunt HEAD `507a9537` and fork master `47536d69` before editing
  (SHA256s in the header).
- Edit made by real file edit in worktree `pr-work/l947-c8`
  (detached HEAD `47536d69`); diff regenerated from that edit,
  never hand-written.
- Diff `diffs/l947-c8.diff`: 2 files, +29/−2
  (`records.pyx.pxi` +6/−2, `cygrpc_test.py` +23/−0).
- `git apply --check` PASSED against a pristine fork-master
  checkout (temp worktree, removed afterwards); applied files
  byte-identical to the worktree files (`cmp` clean).
- `git apply --reverse --check` PASSED; reverse-apply restored
  a clean tree.
- `python3 -m py_compile` PASSED on the touched test file
  `cygrpc_test.py` (both in the worktree and on the applied copy
  in the pristine checkout).
- Cython is NOT installed in this environment (no `cython`
  binary, `import Cython` fails), so the `.pyx.pxi` change could
  not be Cython-compiled here; no C-extension build was attempted
  (per brief). The `.pyx.pxi` syntax was instead checked against
  in-repo idioms it mirrors exactly: `cdef int result` assigned
  inside `with nogil:` (same file, `is_algorithm_enabled`,
  line 179), `cdef char *x = NULL` initialization
  (`call.pyx.pxi:56,77`), `.format(...)` inside a raise in this
  package (`arguments.pyx.pxi:63`, `grpc_string.pyx.pxi:24,40`),
  and `raise ValueError(...)` (`call.pyx.pxi:26,51`,
  `channel.pyx.pxi:47,58,62`).

## Dup screen (recorded in the pack; re-run fresh before filing)

- Run by the coordinator 2026-12-05 ~22:2x PKT: 10 MCP
  `search_issues` queries. Verdict: **CLEAN**.
- C8 query total: **7**. Closest hits: #23191 (open — server
  should not use a compression algorithm the client does not
  support; negotiation, not an uninitialized read) and #17935
  (closed — untested compression channel arguments).
- PR-scoped query total: **7**. Hits: our own open PRs #44112,
  #44115, #44110 (different fix sites) + closed #42247, #20805
  — no matching fix PR.
- No upstream issue or PR matches an uninitialized-read / stack
  disclosure from `compression_algorithm_name()`.

## Master-build re-test status: OWED

- **All proof so far is wheel-only** (released grpcio 1.86.0
  wheel in `~/workspace/bounty-grpc/poc-venv`). Wheel caveat
  R-L686-2 applies: re-verification against a master build is
  owed before filing, same as the L715/L777/L928 families. This
  pack does NOT claim master proof.
- The fix itself is version-robust: the vulnerable wrapper and
  the core 0-without-setting-`*name` contract are byte-identical
  between hunt HEAD `507a9537` and fork master `47536d69`
  (verified firsthand), and the core contract is also what the
  existing core test asserts — but a live master-build leg
  (pre-fix leak + post-fix `ValueError`) is still the owed step.
