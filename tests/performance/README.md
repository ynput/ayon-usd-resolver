# Standalone resolver performance harness

This harness exercises the real C++ resolver and `AyonApi` from a standalone
executable. It does not start Maya, Houdini, or another DCC. The only runtime
dependency is the USD SDK used to build the resolver.

It measures:

- mapping-heavy resolver calls;
- cold, warm, streaming, and mixed AYON URI workloads;
- SDF-format-argument stripping on realistic URI traffic;
- resolver cache hits, misses, inserts, and mapping lookups;
- serial versus batched AYON API resolution;
- p50, p95, p99, minimum, maximum, wall-clock time, throughput, checksums, and
  request counts.

The Python runner starts a local AYON-compatible HTTP server by default. Its
latency is configurable, so a local machine can model a WAN-like AYON round
trip without requiring a DCC or a production server. The server is a controlled
test double, not a substitute for a live-server run.

## Build

Configure the repository with the same standalone USD SDK used for the
resolver, and enable the benchmark target:

```bash
cmake -S . -B build/performance \
  -DUSD_ROOT=/path/to/usd \
  -DAYON_USD_RESOLVER_BUILD_PERF_BENCHMARK=ON \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/performance --target ayon_resolver_perf -j
```

The resulting executable is usually:

```text
build/performance/tests/performance/ayon_resolver_perf
```

## Compare two implementations

Build the previous implementation and the candidate implementation into
separate build directories, then run:

```bash
python3 tests/performance/run_benchmark.py \
  --baseline /path/to/old/ayon_resolver_perf \
  --candidate build/performance/tests/performance/ayon_resolver_perf \
  --scenario resolver \
  --operations 10000 \
  --unique-uris 2000 \
  --hotset 512 \
  --threads 1 \
  --latency-ms 5 \
  --repeats 3 \
  --output performance-results.json
```

The report contains the raw repetitions, medians, and candidate-to-baseline
speedup for wall time and latency percentiles. It also checks every repetition
before aggregation: both builds must resolve the same number of operations and
produce the same checksum before a speedup is reported. The example selects
resolver phases only; run the mapping and API scenarios separately when using
large operation counts. Batch mode uses `batchResolvePathSerial` when the
linked AyonCppApi provides it and falls back to the legacy batch method for
older baseline revisions; compare its request count before treating those
batch timings as an apples-to-apples implementation comparison.

Run only one family when iterating:

```bash
python3 tests/performance/run_benchmark.py --candidate ./ayon_resolver_perf \
  --scenario resolver --phases warm mixed --repeats 5

python3 tests/performance/run_benchmark.py --candidate ./ayon_resolver_perf \
  --scenario api --api-modes serial batch --operations 1000 --latency-ms 80
```

Use `--no-sdf-args` to run the same resolver workload without SDF format
arguments when isolating the argument-stripping optimization.

Each benchmark subprocess has a 900-second timeout by default. Override it
with `--timeout` when intentionally running a larger workload.

## Use a production URI corpus

Pass a newline-delimited URI file captured from a real workload:

```bash
python3 tests/performance/run_benchmark.py \
  --baseline /path/to/old/ayon_resolver_perf \
  --candidate /path/to/new/ayon_resolver_perf \
  --uri-file production-uris.txt \
  --operations 200000 \
  --threads 1 \
  --repeats 5
```

Blank lines and lines beginning with `#` are ignored. The seed and workload
parameters are recorded in the JSON report so a result can be reproduced.
Resolver and mapping scenarios currently require one worker because the
production resolver's shared fallback/cache insertion path has unsynchronized
state; the harness refuses a larger value instead of producing undefined
measurements. For a genuinely cold run with `--uri-file`, provide at least as
many distinct URI lines as `--operations`; generated workloads expand their
corpus automatically for the cold phase.

## Run against a real AYON server

Set the normal `AYON_API_KEY`, `AYON_SERVER_URL`, `AYON_PROJECT_NAME`, and
`AYON_SITE_ID` variables, then add `--live-server`. No credentials are printed
by the runner. Server request counts are unavailable in live mode, so use the
server's own telemetry for request accounting.

```bash
AYON_API_KEY='...' \
AYON_SERVER_URL='https://ayon.example.com' \
AYON_PROJECT_NAME='project' \
AYON_SITE_ID='site' \
python3 tests/performance/run_benchmark.py \
  --live-server --candidate ./ayon_resolver_perf \
  --scenario resolver --uri-file production-uris.txt
```

## Interpreting results

The default mock latency is 20 ms per HTTP request. This is intentional: with
zero latency, batching and caching can look irrelevant even when they matter on
a real network. Test at several latencies, for example 0, 5, 20, 80, and 150
ms. Keep the same URI corpus, seed, operation count, thread count, and server
latency for both builds. A synthetic result establishes a controlled cost
difference; a live-server result establishes whether that difference matters
for a real AYON deployment. The local server speaks HTTP/1.1, so repeated API
requests can exercise connection reuse as well as request batching.
