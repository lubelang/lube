# Benchmark Report: Lube 0.1.1 vs. Blood 0.0.23 vs. Kova 0.2.0

**Environment:** macOS 26.7.1 (`Darwin arm64`, Apple Silicon, 10 CPU cores)
**Toolchains:**
- **Lube:** `lube 0.1.1` (`clang -O3`, `liblube_native.a`, zero-GC CoW + SSO, dual-tier VM + `--build --native [--fast]` C99/machine codegen, built-in `lube --hot` HMR)
- **Blood:** `blood 0.0.23` (`#d1b78d0b`, `--dev` direct native / `--release` LLVM backend)
- **Kova:** `kova 0.2.0` (`commit d5fbf30f0f47`, custom native non-LLVM backend)

**Parity & Safety Verification:** All 9 benchmarks verified **byte-for-byte identical stdout (`same`)** across all 5 runtime modes (`lube_interp`, `lube_native`, `lube_fast`, `blood_release`, `kova_release`).

---

## 1. Cold Dev Compile (Empty Cache, From Scratch — Best of 3)

| Target | Wall Range (9 Benches) | Geo. Wall | Geo. CPU | Compiler Peak RSS | Output Binary |Built-in HMR |
|---|---:|---:|---:|---:|---:|:---:|
| **Lube `--build`** | **2.0 – 2.7 ms** | **2.21 ms** | **1.48 ms** | **2.46 MB** | 622.5 KB | **Yes (`lube --hot`)** |
| **Kova `dev`** (`--no-cache`) | 4.9 – 7.2 ms | 5.79 ms | 4.74 ms | 16.0 MB | **178.1 KB** | No |
| **Blood `--dev`** | 448.4 – 555.1 ms | 476.8 ms | 755.5 ms | 291.0 MB | 4,888.6 KB | No |

---

## 2. Cold Release Compile (Empty Cache, From Scratch — Best of 3)

| Benchmark | Kova `--release` | Lube `--native` | Lube `--native --fast` | Blood `--release` (LLVM) |
|---|---:|---:|---:|---:|
| `hello` | **5.5 ms** / 4.5 CPU / **14.7 MB** (149.5 KB) | 52.8 ms / 100.0 CPU / 48.6 MB (272.7 KB) | 52.6 ms / 91.9 CPU / 48.5 MB (**48.8 KB**) | 495.6 ms / 737.7 CPU / 274.6 MB (133.0 KB) |
| `fib` | **5.6 ms** / 4.7 CPU / **15.2 MB** | 58.4 ms / 99.3 CPU / 48.6 MB | 60.3 ms / 109.7 CPU / 48.4 MB | 499.6 ms / 796.6 CPU / 290.5 MB |
| `loop` | **5.8 ms** / 4.8 CPU / **15.4 MB** | 62.0 ms / 109.7 CPU / 48.5 MB | 64.4 ms / 114.8 CPU / 48.6 MB | 514.3 ms / 800.1 CPU / 291.1 MB |
| `sieve` | **6.7 ms** / 5.7 CPU / **16.7 MB** | 73.1 ms / 121.3 CPU / 48.5 MB | 71.9 ms / 119.7 CPU / 48.6 MB | 514.2 ms / 815.8 CPU / 289.9 MB |
| `matmul` | **7.0 ms** / 6.1 CPU / **17.3 MB** | 105.5 ms / 148.8 CPU / 50.4 MB | 97.0 ms / 140.7 CPU / 50.2 MB | 511.9 ms / 826.6 CPU / 289.5 MB |
| `nbody` | **7.1 ms** / 6.2 CPU / **18.4 MB** | 104.9 ms / 136.1 CPU / 51.2 MB | 119.5 ms / 155.4 CPU / 52.0 MB | 524.2 ms / 850.7 CPU / 291.4 MB |
| `sort` | **8.9 ms** / 7.9 CPU / **18.1 MB** | 63.0 ms / 96.0 CPU / 48.5 MB | 62.9 ms / 98.1 CPU / 48.7 MB | 585.8 ms / 981.2 CPU / 300.6 MB |
| `maps` | **10.0 ms** / 9.0 CPU / **18.4 MB** | 53.8 ms / 101.8 CPU / 48.5 MB | 53.2 ms / 90.5 CPU / 48.7 MB | 539.7 ms / 997.4 CPU / 295.7 MB |
| `strings` | **7.2 ms** / 6.2 CPU / **17.2 MB** | 54.4 ms / 91.0 CPU / 48.6 MB | 54.1 ms / 93.3 CPU / 48.4 MB | 522.8 ms / 854.2 CPU / 296.9 MB |
| **Geo. mean (all 9)** | **6.97 ms** / 5.98 CPU / **16.8 MB** | 67.3 ms / 109.9 CPU / 49.0 MB | 67.9 ms / 110.8 CPU / 49.1 MB | 522.4 ms / 847.2 CPU / 291.0 MB |

*Lube `--native` cold release compile (`~67 ms` geo mean linking prebuilt `liblube_native.a`) is **7.7x faster** than Blood's cold LLVM compile (`522 ms`) and even faster than Blood's warm incremental DB build (`92.4–93.6 ms`).*

---

## 3. Startup Speed (`hello`, 15 Timed Runs)

| Target | 1st Launch (macOS AMFI) | Warm Best Wall | Warm Median Wall | Best CPU | Peak RSS | Binary Size |
|---|---:|---:|---:|---:|---:|---:|
| **Lube (Interpreter)** | **2.63 ms** | **1.63 ms** | **1.74 ms** | **1.06 ms** | 1.88 MB | 622.2 KB |
| **Lube `--native`** | 444.08 ms | 1.99 ms *(1.51 ms in run 4)* | **2.42 ms** | 1.20 ms | 1.55 MB | 272.7 KB |
| **Blood `--release`** | 371.56 ms | 2.01 ms | 2.47 ms | 1.25 ms | **1.39 MB** | 133.0 KB |
| **Kova `--release`** | 368.11 ms | 2.02 ms | 2.69 ms | 1.22 ms | 1.48 MB | 149.5 KB |
| **Lube `--build`** | 432.61 ms | 2.10 ms | 2.39 ms | 1.36 ms | 1.86 MB | 622.3 KB |
| **Kova `dev`** | 366.57 ms | 2.15 ms | 2.65 ms | 1.27 ms | 1.48 MB | 166.6 KB |
| **Blood `--dev`** | 424.94 ms | 2.23 ms | 2.93 ms | 1.52 ms | 1.61 MB | 4,878.2 KB |

*(Note: `lube --build --native --fast hello.lube` emits a **48.8 KB** Mach-O executable with **1.38 MB** peak RSS.)*

---

## 4. Calculations & Workloads Execution (Best of 5 Runs, All Outputs `same`)

| Benchmark | Lube (Interp) | Lube `--native` (checked) | Lube `--fast` | Blood `--release` (LLVM) | Kova `--release` |
|---|---:|---:|---:|---:|---:|
| **`fib(35)`** | 731.45 ms (729.9 CPU, 1.89 MB) | 14.03 ms (13.32 CPU, 1.59 MB) | **12.18 ms** (**11.49 CPU**, **1.38 MB**) | 22.55 ms (21.89 CPU, 1.44 MB) | 21.66 ms (20.94 CPU, 1.53 MB) |
| **`loop(30M)`** | 387.55 ms (386.3 CPU, 1.89 MB) | **7.78 ms** (7.11 CPU, 1.59 MB) | **7.78 ms** (**7.02 CPU**, **1.38 MB**) | 15.16 ms (14.45 CPU, 1.42 MB) | 15.91 ms (15.18 CPU, 1.53 MB) |
| **`sieve(5M)`** | 266.14 ms (263.5 CPU, 78.2 MB) | 8.89 ms (8.03 CPU, 6.41 MB) | **8.68 ms** (**7.89 CPU**, **6.19 MB**) | 11.62 ms (10.78 CPU, 6.23 MB) | 10.70 ms (9.98 CPU, 6.28 MB) |
| **`matmul(250)`** | 288.14 ms (286.8 CPU, 4.92 MB) | 5.32 ms (4.44 CPU, 3.08 MB) | 5.24 ms (4.34 CPU, **2.83 MB**) | **5.10 ms** (**4.19 CPU**, 2.91 MB) | 10.56 ms (9.88 CPU, 2.94 MB) |
| **`nbody(200k)`** | 387.13 ms (385.9 CPU, 2.17 MB) | 8.62 ms (7.99 CPU, 1.64 MB) | 8.69 ms (8.06 CPU, **1.36 MB**) | **8.02 ms** (**7.35 CPU**, 1.47 MB) | 9.30 ms (8.52 CPU, 1.53 MB) |
| **`sort(1M)`** | 24.28 ms (23.2 CPU, 34.6 MB) | **13.99 ms** (**12.83 CPU**, 41.94 MB) | 14.50 ms (13.27 CPU, 41.94 MB) | 44.89 ms (43.74 CPU, 24.03 MB) | 26.80 ms (25.97 CPU, **13.45 MB**) |
| **`maps(500k)`** | 32.16 ms (30.9 CPU, 30.6 MB) | 32.22 ms (31.02 CPU, 30.22 MB) | 32.31 ms (31.18 CPU, 30.23 MB) | **26.07 ms** (**24.91 CPU**, 40.53 MB) | 35.91 ms (34.89 CPU, **26.58 MB**) |
| **`strings(300k)`** | 10.51 ms (9.59 CPU, 16.55 MB) | **10.40 ms** (**9.57 CPU**, **16.23 MB**) | 10.91 ms (10.22 CPU, **16.23 MB**) | 11.32 ms (9.66 CPU, 19.08 MB) | 12.15 ms (11.28 CPU, 21.83 MB) |
| **Geo. mean (8)** | 127.32 ms (124.20 CPU, 9.22 MB) | **10.96 ms** (10.03 CPU, 6.00 MB) | **10.85 ms** (**9.93 CPU**, 5.57 MB) | 14.68 ms (13.51 CPU, 5.63 MB) | 15.97 ms (15.12 CPU, **5.18 MB**) |

### Key Takeaways (`Lube 0.1.1`)
- **8-for-8 sweep against Kova `0.2.0` (`1.47x` faster wall / `1.52x` faster CPU):** Both `Lube --native --fast` (`10.85 ms`) and checked `Lube --native` (`10.96 ms`, preserving full `2^53` & `-0.0` checks) beat `Kova --release` (`15.97 ms`) on every single workload (`2.04x` faster on `loop`, `2.02x` on `matmul`, `1.92x` on `sort`, `1.78x` on `fib`), and beat **Blood's LLVM `--release` backend** (`14.68 ms` — `1.35x` faster) too.
- **Uncompiled Lube Interpreter beats compiled `Kova --release` on data-structure workloads:** With **zero compile step (`0 ms`)**, raw `lube file.lube` runs faster than compiled `Kova --release` on `sort(1M)` (`24.28 ms` vs `26.80 ms`), `maps(500k)` (`32.16 ms` vs `35.91 ms`), and `strings(300k)` (`10.51 ms` vs both Blood LLVM `11.32 ms` and Kova `12.15 ms`).
- **Fastest cold dev builds + unique stateful HMR:** `lube --build` cold-compiles in **2.0–2.7 ms** (`2.46 MB` RSS — `2.6x` faster and `6.5x` leaner than Kova `dev`), and Lube is the only one of the three with built-in zero-boilerplate stateful hot reload (`lube --hot`).
