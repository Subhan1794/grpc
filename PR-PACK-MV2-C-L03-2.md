# PR PACK — MV2-C-L03-2: unbounded proxy-response header count -> memory DoS (CWE-400)

**Status: LIVE-VERIFIED, PR-READY. Parent opens the PR (this lane is report-only; no PR-creation tool). Parent must run a FRESH GitHub API dup screen (issues + PRs) immediately before filing (per the PR-direct rule) — the screen in the MV2 note (§4) is recorded there and must not be relied on stale. In particular, `search_pull_requests` was not runnable from this lane (needs write-capable approval) and must be covered by the parent's fresh screen.**

- Candidate: C-L03-2 (lane MV2, note `lanes/MV2-proxy-header-flood-NOTE.md`, model `lanes/MV2/mv2c_model.py`, 5 sections PASS, output `lanes/MV2/mv2c_model_output.txt`).
- Live PoC: released grpcio 1.86.0 wheel client + fake HTTP proxy on IPv6 loopback `::1`; drivers `lanes/MV2/mv2c_proxy_flood.py`, `lanes/MV2/mv2c_flood_client.py`, `lanes/MV2/mv2c_drip.py`; run dirs `lanes/MV2/runs/R0c-control/`, `R1c-flood10k/`, `R2c-flood100k/`, `R3c-flood200k/`, `R4c-flood1M/`, `R5c-drip/` (each with `summary.json`, `rss.csv`, `events.log`, `client.stdout`).
- Master HEAD: `bf2b94b0e05321450a1ed5dd2db4b6477b7fd83f` (2026-12-03).

## Proposed PR title

`[http parser] Cap header count, total header bytes and body size in grpc_http_parser`

## Proposed PR body (paste-ready, professional)

### Issue

`grpc_http_parser` (`src/core/util/http_client/parser.cc`) caps each header
*line* at 4096 bytes (`GRPC_HTTP_PARSER_MAX_HEADER_LENGTH`) but places no
cap on the *number* of headers, the total header bytes, or the body size.
`add_header` grows the header array whenever `hdr_count == capacity`
(`max(cap+1, cap*3/2)` via `gpr_realloc`) with no comparison against any
limit, and the parser struct carries `hdr_capacity` / `body_capacity` only
— no `max_header_count`, `max_total_header_length` or `max_body_length`
field exists. The HTTP CONNECT handshaker
(`http_connect_client_handshaker.cc`, `OnReadDoneLocked`) re-reads
unconditionally while the parser state is not BODY, with no counter, byte
total or quota; `HttpRequest::OnReadInternal` (`httpcli.cc`) likewise parses
every slice and re-reads with no deadline, timer or byte cap, and the
`resource_quota_` stored in `HttpRequest` is never consulted in the read
path. A peer that controls the HTTP/1.1 response can therefore make the
client allocate unboundedly: each tiny header costs 80 bytes of heap
(16-byte struct + two 32-byte malloc chunks) for 6 wire bytes.

### Impact

Unauthenticated remote memory exhaustion (CWE-400) against any gRPC client
behind an HTTP proxy: a malicious or compromised proxy (or a man-in-the-middle
on the proxy connection) can exhaust the client's memory during the CONNECT
handshake, before any gRPC traffic flows. The same parser is used by
`HttpRequest` (metadata-server probes, OAuth token fetches and similar
HTTP/1.1 client calls), where the read phase has no deadline at all once the
handshake completes, so the same unbounded accumulation applies there with
headers and body both uncapped. Medium severity: exploitation requires a
malicious/compromised proxy or MITM position, and one CONNECT attempt is
bounded by the ~20 s handshake deadline — but the subchannel retries
immediately (measured live: retry CONNECT in the same instant the attempt
is killed), so the exposure is sustained across attempts, and at loopback
rate a single attempt already absorbs 1,000,000 headers.

### Reproduction (live, loopback, released grpcio 1.86.0)

A fake HTTP proxy answers the client's CONNECT with `200` followed by N
tiny `K: v` headers (6 wire bytes each) and no terminating empty line,
holding the connection open; client RSS is sampled every 0.2 s:

| headers | wire | client RSS delta |
|--------:|-----:|-----------------:|
| 10,000 | 60,037 B | +1,000 KiB |
| 100,000 | 600,037 B | +7,896 KiB |
| 200,000 | 1,200,037 B | +15,708 KiB |
| 1,000,000 | 6,000,037 B | +78,216 KiB |

- 1,000,000 headers: 6.0 MB wire → **+76.4 MB RSS (13.3x wire
  amplification)**, sent in 0.206 s, held 8 s with RSS flat at the plateau
  (headers retained, never freed). No disconnect, no error, no cap hit.
- Measured slope **79.9 B/header**, matching the 80 B/header predicted from
  the parser's allocation shape.
- Control: a normal 200 (67 B, 1 header) is parsed and the client proceeds
  to the HTTP/2 preface + SETTINGS; RSS delta +524 KiB (setup noise).
- Drip at 200 headers/s: the client disconnects at 20.277 s (4,020 headers)
  — the ~20 s handshake deadline kills one attempt — and a retry CONNECT
  arrives in the same instant, proving attempts are unbounded.
- Version fidelity: `parser.cc`, `parser.h` and
  `http_connect_client_handshaker.cc` are byte-identical between v1.86.0
  and HEAD (md5-verified).

### Fix

Enforce caps in `grpc_http_parser`: at most 100 headers, at most 64 KiB
total header bytes, at most 1 MiB body. The checks belong in `add_header`
(count + running total of key/value lengths) and in the body-accumulation
path, failing the parse the same way the existing 4096 per-line cap already
does — a parse error fails the handshake through the existing error path,
so no new plumbing is needed at the handshaker. Worst-case parser heap
under the caps is ~1.6 MB (100 × 80 B headers + 64 KiB + 1 MiB body with
1.5x realloc slack), versus unbounded today. The caps leave 12–25x headroom
over legitimate traffic: a real CONNECT 200 carries 1–8 headers / ≤800 B
(measured: 1 header, 67 B); Apache defaults to 100 headers and nginx's
default header buffers total 32 KiB (this cap is 2x).

```cpp
    // In add_header(), after parsing key/value and before growing the array:
    if (GPR_UNLIKELY(*hdr_count >= kMaxHeaderCount ||
                     parser->total_header_length + key_len + value_len >
                         kMaxTotalHeaderLength)) {
      return absl::InvalidArgumentError(
          "grpc_http_parser: header count or total header length exceeded");
    }
```

(Exact constant names, the running-total field on `grpc_http_parser`, and
the body-cap check placement to be pinned against HEAD when writing the
PR — the draft above shows the check shape; the per-line cap's existing
error return is the reference for the error type.)

### Tests

- Unit test in the HTTP parser tests: a response with 101 headers is
  rejected with a parse error; a response with 100 headers parses; a
  response whose headers total over 64 KiB is rejected; a body over 1 MiB
  is rejected; a response at exactly the caps parses.
- Handshaker test: a proxy response exceeding the caps fails the CONNECT
  handshake (no HTTP/2 preface sent) instead of accumulating headers.
- Regression test mirroring the live PoC: 1,000,000 tiny headers are
  rejected after the 101st, with bounded memory.

## What NOT to include

- No claim that an OOM or process kill was reached live (it was not; max
  observed was +76.4 MB RSS delta, ~109 MB total client RSS).
- No claim about multi-GB heap in one attempt as a measurement (the
  deadline × line-rate figures are extrapolations, not measurements).
- No claim that the HttpRequest path was live-exercised (it shares the same
  parser and its unboundedness is source-verified, but only the CONNECT path
  was measured live).
- No claim about multi-channel / multi-attempt heap multiplication (the drip
  proves immediate retry, not cumulative heap across attempts).
- No claim that a legitimate proxy sends such responses (threat model is a
  malicious/compromised proxy or MITM on the proxy connection).
- No mention of the sandbox, the wheel, or the hunt. Professional wording only.
