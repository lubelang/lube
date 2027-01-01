# Benchmarks

Small programs for timing the interpreter (`time ./lube bench/fib.lube`).
`p_serial.lube` and `p_parallel.lube` do the same work with `map` and with
`parallel_map`, to see what the isolates gain on this machine's cores.

## Lube against Rust

`vs_rust/` has the same programs in Lube and in Rust: calls (`fib`), loops,
floating point and fields (`nbody`), allocation (`trees`), list indexing
(`sieve`), hash maps, strings, method calls, sorting, and starting up. Each
pair prints the same output.

```sh
python3 bench/vs_rust/run.py              # every pair: CPU time, peak memory, Lube/Rust
python3 bench/vs_rust/run.py fib nbody    # some of them
python3 bench/vs_rust/run.py --base OLD   # this lube against another build of it
python3 bench/vs_rust/run.py --native     # each program built with lube --build --native
python3 bench/vs_rust/run.py --native --fast  # ... with --native --fast (wrapping integers, reordered sums)
```

Rust is built with `rustc -C opt-level=3`. `--base` runs the two lubes
alternately; on macOS it counts CPU cycles and instructions, which other
programs running at the same time barely affect.

## Lube against Python

`vs_python/` does the same computations in Lube and in Python, case by case
and at several sizes: the language, Money against `decimal`, `math`, `cmath`,
`statistics` and `random`, and the plugins against the libraries they match
(numpy, `numpy.linalg`, PyTorch, scikit-learn, llama-cpp-python), and
isolates against threads and processes. Each case prints its time and a
checksum, so the table shows both who is faster and whether the two computed
the same thing.

```sh
python3 bench/vs_python/run.py                        # every area: Lube, Python, Python/Lube, checksums
python3 bench/vs_python/run.py array --json new.json  # one area, results kept
python3 bench/vs_python/run.py --compare old.json     # each case's Lube time before and after
```

See `vs_python/README.md` for how it measures and what it needs.

## Lube against Blood and Kova

`vs_blood_kova/` compares **Lube** (`lube`, `lube --build`, `lube --build --native`, and `lube --build --native --fast`), **Blood** (`--dev` and `--release` LLVM), and **Kova** (`dev` and `--release` native) across cold dev compile, cold & warm release compile, startup latency (`hello`), and 8 runtime calculation workloads (`fib`, `loop`, `sieve`, `matmul`, `nbody`, `sort`, `maps`, `strings`) with byte-for-byte stdout parity verification and `os.wait4` wall/CPU/RSS measurement.

```sh
python3 bench/vs_blood_kova/run.py                       # full 9-benchmark compile, startup & runtime suite
python3 bench/vs_blood_kova/run.py hello fib matmul      # run specific workloads
```

See `vs_blood_kova/REPORT.md` and `vs_blood_kova/results.json` for full Apple Silicon tables and raw metrics.

## Lube's web server against others

`vs_http/` asks ten web servers for the same six answers (plain text, a route, a form, JSON, an HTML page and a file): Lube, Node, Bun, Deno, Go, Rust (axum), Python, Blood, Kova and V. It checks that they all answer the same bytes, then measures requests a second, processor time for a request, waiting times and memory with `wrk`.

```sh
python3 bench/vs_http/run.py --lube ./lube --tmp /tmp/vs_http            # everything
python3 bench/vs_http/run.py --lube ./lube --tmp /tmp/vs_http --quick    # one short round, to see that it all works
```

See `vs_http/README.md` for the results and how it measures.

## Heavy Large-Application Suite (CoW & `&` vs. Rust Scaling)

`large_app/` benchmarks Lube (`lube --build --native --fast` and pure VM dynamic maps) against optimized Rust (`rustc -C opt-level=3 -C target-cpu=native` and a 6-crate Cargo workspace with `lto = "fat"` + `codegen-units = 1`) across 5 multi-subsystem workloads:

1. **`01_orderbook_risk`** — 5-layer limit order book, margin risk & settlement engine (2,048 accounts, 512 price levels, 4,000,000 order events + periodic CoW snapshot audits).
2. **`02_ecs_graph_ast`** — 16,384-entity spatial-hash game ECS (150 ticks), 32,768-vertex / 131,072-edge dynamic cyclic graph (200,000 live edge rewirings + 25 sweeps), and 131,072-node multi-pass compiler AST/SSA IR optimizer (8 passes), in both flat SoA arena (`02b_ecs_graph_ast_arena.lube`) and 315,392-instance OOP `class` form.
3. **`03_oltp_db_latency`** — 250,000-record dynamic string-keyed OLTP database & merchant ledger (800,000 mixed lookups, transfers, multi-point reads, and dynamic insert/delete churn across 4,000 timed request windows with `p50`/`p95`/`p99`/`p99.9` tail latency).
4. **`04_multicore_shared_state`** — 8-core concurrent shared-state telemetry engine (400,000 contended live shared-memory reads/writes + 32,000,000 parallel events across `sync.SharedBuf`, `sync.AtomicInt`, and `sync.Barrier` with **0 lines of `unsafe`**) vs Safe Rust `Arc<RwLock<Vec<i64>>>` and `Arc<Vec<AtomicI64>>`.
5. **`05_multimodule_6pkg`** — 6-package Lube simulation pipeline (`> 24.5M` cross-package calls & stencil borrows) vs a 6-crate Cargo workspace (`cargo build --release` and `lto = "fat"` + `codegen-units = 1`).

```sh
python3 bench/large_app/run.py --runs 5
```

See `large_app/REPORT.md` and `large_app/results.json` for the complete claim-by-claim empirical refutation and hardware counter tables.

`vs_bloodstat/` is the two busiest paths of Bloodstat, an analytics server
written in Blood, ported to Lube twice: function by function, and tuned.
They import a million events and answer ten questions about them. The runner
checks that all write the same files and give the same answers:

```sh
python3 bench/vs_bloodstat/run.py --bloodstat ./bloodstat --lube ./lube --events ev.jsonl --tmp DIR
```
