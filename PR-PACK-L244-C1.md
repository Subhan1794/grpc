# PR PACK — L244-C1: PH2 client retains the entire decompressed streaming response in memory (CWE-400)

**Status: LIVE-VERIFIED Medium, PR-READY DRAFT (as an issue report). DO NOT
FILE FROM THIS PACK WITHOUT A FRESH GitHub API DUP SCREEN IMMEDIATELY BEFORE
FILING (per the PR-direct rule) — a fresh dup screen WAS run for this pack
(see "Dup screen" below, 2026-12-05); the coordinator/parent files; this
worker only drafts (no git work, no diff built).**

- **Fix-site caveat: NO single root-cause file/line is traced in this
  pack.** The retention is in the PH2 decompression path (gzip-only,
  plain streaming unaffected) and the fix belongs wherever the PH2 client
  accumulates decompressed inbound messages — that site is owed to
  maintainer/core investigation (see "Fix" and "Honest limits"). The
  pack is fileable as an issue; a fix PR needs the site pinned first.
- Candidate: L244-C1 (lane L244, note `lanes/L244/L244-compression-15-NOTE.md`
  §4; GRPC.xlsx row 392: Medium, "Verified — live (PR pack owed, parent files)").
  Prior draft: `lanes/L404/PR-PACK-L244-C1.md` (161 lines, L404 lane) —
  this pack supersedes it, carrying its numbers forward plus the L480
  cap-law correction and the L502-C2 delivery-lag mechanism.
- Live PoC: fake UDS server + real released grpcio 1.86.0 client,
  loopback/UDS only. Evidence: `lanes/L244/l244_rss.log`,
  `l244_rss2.log`, `l244_rss_bidi.log`, `l244_bomb_many2.log`;
  `lanes/L293/l293_rss3*.log`, `lanes/L356/l356_rss3_ph2.log`,
  `lanes/L363/l363_rss3_*.log`, `lanes/L373/l373_rss3_*.log`,
  `lanes/L404/l404_rss500_ph2.log`, `l404_rss100_ph2.log` (+ legacy
  controls), `lanes/L480` 300/750 MB legs; models `l244_model.py`
  (**240/240 PASS ×2**), `l404_model.py` (**92/92 PASS ×2**).
- Hunt HEAD: `507a953784e9ea8e02b2bae95f0c0568eb1b6ac1`. No drift-checked
  fix site exists for this finding (see caveat above); the six
  L244 drift files were byte-identical at `5bf167f6`/`bf2b94b`.

## Proposed PR title

`[PH2] Release decompressed streaming messages after delivery instead of retaining them for the life of the channel`

## Proposed PR body (paste-ready, professional)

### Issue

The PH2 (experimental HTTP/2) client retains the entire decompressed
server-streaming response in memory, even though the application consumes
and drops each message. A server can therefore grow a PH2 client's RSS
without bound by streaming many small gzip messages, despite the
per-message `max_receive_message_length` cap — the cap is enforced per
message (see below) but nothing bounds the aggregate retained across
messages of one call, and the retained buffer outlives the call itself.

### Reproduction (live, loopback, released grpcio 1.86.0)

A fake HTTP/2 server streams gzip-compressed 1 MiB messages to a real
grpcio client that iterates the stream and drops each message; RSS is
sampled from `/proc/self/status`:

| Stream (decompressed) | Wire | Legacy client RSS | PH2 client RSS |
|---|---|---|---|
| 100 × 1 MiB = 100 MB | ~105 KB | flat ~39.7 MB | peak **146,932 KiB**, DONE 103,344 KiB |
| 200 × 1 MiB = 200 MB | ~211 KB | flat ~42 MB | peak **256,624 KiB** (L373; L293: 256,648; L356: 256,044; L363: 256,496), DONE 234,528 KiB |
| 300 × 1 MiB = 300 MB | ~315 KB | flat ~39.3 MB | peak **365,984 KiB**, DONE 366,172 KiB (L480) |
| 500 × 1 MiB = 500 MB | ~528 KB | flat ~39.5 MB | peak **585,064 KiB**, DONE 497,232 KiB |
| 750 × 1 MiB = 750 MB | ~792 KB | flat ~40.7 MB | peak **859,000 KiB**, DONE 825,224 KiB (L480) |

Original L244 runs (200 MB): run 1 gzip legacy DONE 43,304 KiB vs PH2
peak 249,144 KiB, DONE 236,908 KiB, AFTER_GC 237,036 KiB, AFTER_CLOSE
41,644 KiB; run 2 gzip PH2 peak 157,424 KiB, DONE 121,604 KiB,
AFTER_GC 121,604 KiB, AFTER_CLOSE 46,320 KiB; bidi PH2 peak 246,160 KiB,
DONE 182,616 KiB, AFTER_GC 182,616 KiB, AFTER_CLOSE 45,020 KiB; plain
both flat ~42–45 MB.

Readings:

- The PH2 client reads ahead and buffers the stream before the application
  consumes it: at 500 MB scale the RSS is already 585,064 KiB by the time
  the application has consumed 50 of 500 messages (the fake had sent the
  whole stream within 0.07 s). Legacy delivers the same 500 MB in 6.26 s
  at a flat ~39.5 MB.
- Retention scales with TOTAL BYTES, not with message count or size:
  retained-at-DONE is ~1× the stream size at every scale (100 MB →
  103,344 KiB; 200 MB → 234,528 KiB; 500 MB → 497,232 KiB). Peak is
  1.1–1.4× the stream size.
- Gzip-only: plain (uncompressed) streaming of the same 200 MB is flat
  ~42–45 MB on PH2, identical to legacy. The retention sits in the PH2
  decompression path.
- The buffer outlives the call: after DONE + `gc.collect()` the RSS is
  unchanged (497,232 KiB at 500 MB scale). It is released only on channel
  close.
- Delivery-lag mechanism (L502-C2, same retention viewed through
  latency): eager read-ahead + synchronous decompression on the transport
  path starving the app iterator (per-byte, not per-message;
  window-independent: 16 KiB == 4 MiB == default, 2.08/2.00/2.09 s; plain
  legs PH2 == legacy 0.06 s both; fake SENT_ALL ≤ 0.9 s everywhere; B3
  signature cliff n=1 at 0.05 s, n=2 at 3.40 s; repeats per stream).
  Throughput is NOT hurt (PH2 DONE ≤ legacy) — this is retention, not
  a stall. No separate filing.
- The per-message cap does NOT bound this: the client enforces
  `max_receive_message_length` exactly per message (pinned live, L404,
  cap 1024, gzip and deflate, identical on both clients) — decompressed
  1023 and 1024 accepted, 1025 rejected with `RESOURCE_EXHAUSTED
  "CLIENT: Received message larger than max (1025 vs. 1024)"`,
  2048/2049 rejected with `"Decompressed message larger than max"`.
  A 500 MB stream of 1 MiB messages is therefore fully compliant with
  the cap, message by message, while retaining ~500 MB.
- **Cap-law correction (L450-C2, confirmed L480 at a fresh cap): the
  second-check boundary is M(cap) = cap + min(cap, 1024), NOT 2·cap.**
  Pinned live at caps 100, 512, 1024, 2048, 4096, 8192 and 16384
  (e.g. cap 16384: N=17407 → "Received message larger than max",
  N=17408 → "Decompressed message larger than max", gzip + deflate,
  both clients; cap 4096: 5119/5120; cap 2048: 3071/3072; extended by
  L502 to M(777)=1554, M(32768)=33792, M(65536)=66560 — now at 10 caps).
  The 2·cap form holds only for cap ≤ 1024, where the two laws agree —
  the cap-1024 numbers above are unchanged. Server-side confirmation
  (L643-I1, info only): limit 4096, decompressed 5119 → `SERVER:
  Received message larger than max (5119 vs. 4096)`, 5120 →
  `Decompressed message larger than max`; acceptance is exactly cap on
  both sides.
- Bidi shows the same retention (L244: peak 246,160 KiB for 200 MB).
  A single legitimately accepted 50 MB message costs ~197 MB RSS on
  BOTH transports (L244 §3C) — that is expected; this issue is about the
  aggregate across messages, not single-message size.

### Impact

Unauthenticated remote memory exhaustion (CWE-400) against any PH2-enabled
client, from a malicious server or a man-in-the-middle feeding one: ~528 KB
of gzip wire becomes ~500 MB of client RSS (~1000× amplification), growing
~1× with every further streamed byte, with no application consumption
required to trigger it and no per-message-cap violation involved. The
buffer is held until the channel closes, so even a completed call leaves
~1× the stream size held.

### Why Medium, not High / not Low

- Not High: the attacker must be the server (or a MITM feeding a PH2
  client), the PH2 client is opt-in experimental
  (`GRPC_EXPERIMENTS=ph2_client`), and growth is ~1× the decompressed
  stream size rather than an unbounded multiple of it.
- Not Low: it is a real, verified, client-side memory-exhaustion
  primitive with a concrete wedge — the per-message cap is the documented
  guard and PH2 defeats the streaming release that makes that cap
  sufficient on legacy (legacy proves the intended design holds ~40 MB
  flat for the same 500 MB stream).

### Drain behaviour — do NOT overstate

Post-close RSS at +30 s varied run to run and must NOT be cited as a
pinned number: at 200 MB scale the +30 s readings were 38 / 225 / 38 /
234 MB across L293 / L356 / L363 / L373 (one run showed NO drain at
all at +30 s); at 500 MB scale L404 measured a full drain by +5 s
(497,232 → 46,328 KiB); at 100 MB scale L404 measured a full drain by
+5 s (103,344 → 39,044 KiB). L480 adds two more points, both full
drains by +5 s: at 300 MB (366,172 → 39,348 KiB) and at 750 MB
(825,288 → 45,692 KiB). L502 adds drain points 10–16 (300 MB): all
four outcomes across runs (full / mostly / partial / none at +10 s) —
allocator-dependent. What is pinned is that the buffer is held
until channel close; the drain timing after close is allocator-dependent
and run-variable.

### Fix

In the PH2 client inbound path, release each decompressed message's
buffer once it has been delivered to the application, instead of
retaining it for the life of the call/channel — matching the legacy
client transport, which holds ~40 MB flat for the same streams.
(Root-cause line not yet traced to a single site in this pack; the
retention is in the PH2 decompression path — gzip-only, plain streaming
unaffected — and the fix belongs wherever the PH2 client accumulates
decompressed inbound messages. If the retention turns out to be
deliberate read-ahead buffering, bound the aggregate buffered
decompressed bytes per call — e.g. by the per-message cap — and apply
backpressure / fail the call when the bound is exceeded, rather than
buffering without limit.)

### Tests

- RSS test: fake server streams 200 × 1 MiB gzip to a real PH2 client
  that consumes and drops each message; assert client RSS stays bounded
  (e.g. < 100 MB) after all messages are delivered, and after channel
  close — matching legacy behaviour.
- Per-message cap boundary test (already pinned live): with
  `max_receive_message_length` = 1024, a response of decompressed size
  1024 is accepted and 1025 is rejected with `RESOURCE_EXHAUSTED`
  `"CLIENT: Received message larger than max (1025 vs. 1024)"`, for both
  gzip and deflate. Second-check boundary M(cap) = cap + min(cap, 1024):
  cap 4096 → 5119/5120; cap 16384 → 17407/17408.

### Honest limits (read before merging)

- **No root-cause file/line is traced.** The retention is localised
  only to "the PH2 decompression path" by the gzip-only/plain-flat
  contrast. A fix PR needs that site pinned; this pack is fileable as
  an issue, not as a fix PR, until then.
- **The fix itself is source-level and NOT build-verified in-sandbox**:
  no diff was built by this worker (no git work per the pack brief);
  CI must validate any fix and the regression test.
- Growth law is timing-dependent (run 1 peaked 249 MB, run 2 peaked
  157 MB for the same 200 MB stream — read-ahead timing). Untested:
  deflate retention, slow-read/backpressure shape, whether the buffer
  releases on channel reuse vs only channel close.
- Post-close drain timing is run-variable (see "Drain behaviour") —
  never cite one drain number as pinned.

## What NOT to include

- Do NOT cite any single +30 s drain number as pinned (see "Drain
  behaviour" above — the drain is run-variable; one 200 MB run showed
  no drain at all at +30 s).
- Do NOT claim a root-cause file/line — none is traced in this pack.
- Do NOT use the 2·cap form of the second-check boundary — the correct
  law is M(cap) = cap + min(cap, 1024) (L450-C2, confirmed L480).
- Do NOT conflate with the server-side slack law (L356-C1: the PH2
  *server* accepts decompressed messages up to M(cap)−1) — the *client*
  enforces the cap strictly (cap accepted, cap+1 rejected); the two
  behaviours are different and both are pinned live.
- Do NOT conflate with L186-C4 (PH2 client never sends END_STREAM —
  our issue #44099) or L244-C2 (PH2 hangs on `grpc-encoding`
  case/whitespace + invalid `te` — Low, L186-C2 family): different
  PH2 findings, not fixed by this change.
- Do NOT file without a fresh GitHub API dup screen immediately before
  filing (one was run for this pack; re-run at filing time per the
  PR-direct rule).

## Relationship to earlier reports

- **L404 draft** (`lanes/L404/PR-PACK-L244-C1.md`): this pack supersedes
  it, carrying its numbers forward with the L480/L502 corrections.
- **L502-C2** (info, not a finding): delivery-lag mechanism pinned —
  eager read-ahead + synchronous decompression starving the app iterator.
  Same retention viewed through latency; no separate filing.
- **L643-I1** (info, not a finding): server-side confirmation of the
  M(cap) error boundary.
- **L356-C1**: PH2 *server* decompressed-message slack law — different
  side, different behaviour (see above).

## Dup screen

Fresh GitHub API dup screen run by this worker, 2026-12-05 ~16:52–16:57 PKT,
via `/opt/hatch/bin/github search_issues` (`per_page: 10`, result JSON
unescaped, `total_count` read firsthand). Queries contained no parens.

| # | Query | total_count | Result |
|---|---|---|---|
| 1 | `repo:grpc/grpc PH2 client retains decompressed streaming memory` | 23 | No match. Nearest: #44099 (open, OUR OWN issue — L186-C4, PH2 client never sends END_STREAM; different bug), #38499 (open, 2025, "Memory leaks at Python clients when requesting streaming after connection broken" — legacy Python client, broken-connection leak; different transport, different trigger). The rest are server-side or legacy-client memory leaks. |
| 2 | `repo:grpc/grpc ph2_client memory retention gzip streaming` | 58 | No match. Same nearest hits (#44099 ours, #38499 legacy). The rest are generic memory leaks across languages/years, none PH2, none gzip-retention. |
| 3 | `repo:grpc/grpc max_receive_message_length aggregate streaming retained` | 21 | No match. Nearest: #43012 (closed, "CHTTP2: `grpc.max_receive_message_length` not enforced until the whole message is buffered" — single-message enforcement timing on legacy, different from aggregate retention across messages), #31506 (closed, single oversized message). None is aggregate retention. |
| 4 | `repo:grpc/grpc author:Subhan1794 PH2 retain` | 0 | No overlap with our own open PRs/issues on this wording. (Our #44099 surfaced in queries 1–2 as the nearest PH2 item and is a different bug.) |

**Verdict: CLEAN.** No matching upstream report and no overlap with our
own filings (nearest own item #44099 is a different PH2 bug).

## Live verification (this pack, 2026-12-05 ~16:47–17:10 PKT)

- Lane note read in full (`lanes/L244/L244-compression-15-NOTE.md`,
  347 lines); sheet row 392 read (finding text + L356/L363/L373 drain
  corrections, L450 M(cap) correction, L480 pack correction, L502-C2,
  L643-I1 annotations). Prior draft `lanes/L404/PR-PACK-L244-C1.md`
  (161 lines) read in full and carried forward with corrections.
- Fix site: NONE traced — verified honestly: neither the lane note nor
  the L404 draft pins a file/line, and this worker did not invent one.
  (The six L244 drift files were byte-identical at `5bf167f6`/`bf2b94b`
  per the lane note §6; no fix-site curl was applicable.)
- Dup screen run fresh as tabulated above.
- No files deleted, no PR/issue filed, no credentials used, no schedules
  created, no git work done, no diff built. No `MEMORY.md` edit.
