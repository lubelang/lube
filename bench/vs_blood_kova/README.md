# Lube vs Blood vs Kova Benchmarks

External benchmark suite comparing **Lube**, **Blood**, and **Kova** across:

1. **Cold Dev Compile** (empty `XDG_CACHE_HOME` and fresh project store/output directory):
   - Lube: `lube --build` (standalone bytecode executable)
   - Blood: `blood build --dev` (direct native backend)
   - Kova: `kova build --no-cache` (dev backend)
2. **Cold Release Compile** (empty cache, from scratch) + **Warm/Cached Release Compile** comparison:
   - Lube: `lube --build --native` (checked native C/clang `-O2`) and `lube --build --native --fast` (wrapping ints / fast sums)
   - Blood: `blood build --release` (LLVM release backend)
   - Kova: `kova build --release --no-cache` (native release backend, no LLVM)
3. **Startup Speed** (`hello`, 15 timed runs after warmup): wall time, CPU time, peak RSS, and binary size.
4. **Calculations & Workloads** (verified byte-for-byte identical stdout across all languages):
   - `hello` — startup speed
   - `fib` — recursive `fib(35)`
   - `loop` — tight integer calculation loop (`30,000,000` iterations)
   - `sieve` — Sieve of Eratosthenes up to `5,000,000`
   - `matmul` — dense `250 × 250` `f64` matrix multiplication (`i-k-j`)
   - `nbody` — 5-body orbital simulation (`200,000` steps, `f64` + `sqrt`)
   - `sort` — LCG generating and sorting `1,000,000` numbers
   - `maps` — `500,000` string-key hash map inserts and lookups
   - `strings` — `300,000` string formats, join, split, and suffix scan

Every measurement captures **wall time (ms)**, **CPU time (user + sys ms & CPU %)**, and **peak RSS memory (MB)** via `os.wait4`.

## Usage

```sh
python3 run.py
python3 run.py --runs 5 --compile-runs 3 --startup-runs 15 --json results.json
python3 run.py hello fib matmul nbody
```
