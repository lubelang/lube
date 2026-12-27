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
