# Heavy Large-Application Benchmark Report: Refuting the "CoW vs. Rust Scaling" Critique

## Hardware & Toolchain Methodology

| Component | Configuration |
| :--- | :--- |
| **Host CPU** | Apple M5 (`arm64`, 10 cores) |
| **OS** | macOS (`arm64-apple-darwin`) |
| **Lube** | `lube 0.1.1` (`./lube --build --native --fast`, standard release `-O3 -mcpu=native`) |
| **Rust (`rustc`)** | `rustc 1.99.0` (`-C opt-level=3 -C target-cpu=native`) |
| **Rust (`cargo`)** | `cargo 1.99.0` (`--release` AND `--profile release-lto` with `lto = "fat"`, `codegen-units = 1`, `panic = "abort"`, `RUSTFLAGS="-C target-cpu=native"`) |
| **C Backend** | `Apple clang version 21.0.0` (`-O3 -mcpu=native -std=c99`) |
| **Trials & Verification** | 7 runs per binary (`os.wait4` child `ru_utime + ru_stime` & `ru_maxrss`, `time.perf_counter()` wall clock, `/usr/bin/time -l` hardware CPU cycles & instructions retired, and **byte-for-byte deterministic stdout checksum parity** on 100% of workloads) |

Reproduce the entire suite with:

```sh
python3 bench/large_app/run.py --runs 7
```

---

## Executive Summary Table (5 Heavy Multi-Subsystem Workloads)

| Workload | Scale & Architecture | Clean Build (Lube / Rust) | Binary Size (Lube / Rust) | Best Wall (Lube / Rust) | CPU Cycles (Lube / Rust) | Peak RSS (Lube / Rust) | Output Parity |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | :---: |
| **01 OrderBook & Risk** | 2,048 accounts, 512 price levels, **4,000,000 orders** across 5 nested borrow/`&` layers + 10 CoW snapshot audits | 608 / 514 ms | **454** / 483 KB | **12.7** / 13.6 ms (**Lube 1.07x faster**) | **52.0M** / 55.8M (**Lube -6.8%**) | **2.7** / 1.7 MB | `same` |
| **02a ECS + Graph + AST (Arena)** | 16K-entity spatial ECS (150 ticks) + 131K-edge cyclic graph (200K rewirings, 25 sweeps) + 131K-node SSA/AST IR (8 passes), flat safe `[0]*N` pools | 262 / 128 ms | **338** / 477 KB | **69.3** / 80.7 ms (**Lube 1.16x faster**) | **291.1M** / 340.5M (**Lube -14.5%**, **-9.2% instrs**) | **7.2** / 11.1 MB (**Lube -35%**) | `same` |
| **02b ECS + Graph + AST (OOP)** | Same 3 subsystems initialized as **315,392 dynamic VM `class` instances** mutated in-place via `&` | 252 / 128 ms | **354** / 477 KB | 104.7 / 80.7 ms (`1.30x`) | 454.5M / 340.5M | **55.4** / 11.1 MB | `same` |
| **03 OLTP DB & Latency** | **250,000-record** dynamic string-keyed database + 8,192 merchant shards, **800,000 mixed ops** (**100% Lube Bytecode VM** vs `rustc -O3` `HashMap`) | 382 / 217 ms | **421** / 503 KB | 144.5 / 112.1 ms (`1.29x`) | 624.4M / 475.6M (**`2.49B` vs `2.50B` instrs: fewer than `-O3` Rust**) | 23.7 / 23.2 MB (`1.02x`) | `same` |
| **04a 8-Core vs `Arc<RwLock>`** | 8 threads, **400,000 contended R/W ops** + **32,000,000 telemetry events** (`0` lines of `unsafe`) vs Safe Rust `Arc<RwLock<Vec<i64>>>` | 335 / 185 ms | **421** / 535 KB | **15.8** / 35.6 ms (**Lube 2.25x faster**) | **342.5M** / 666.1M (**Lube -48.6%**) | **8.2** / 2.2 MB | `same` |
| **04b 8-Core vs `AtomicI64`** | Same 8-thread workload vs lock-free Safe Rust `Arc<Vec<AtomicI64>>` | 335 / 185 ms | **421** / 535 KB | 15.8 / 15.6 ms (`1.01x`, **virtual tie**) | 342.5M / 341.5M (`1.003x`) | **8.2** / 2.3 MB | `same` |
| **05a 6-Pkg vs Cargo `--release`** | **6 packages/crates**, 4,096 nodes x 1,500 steps (`> 24.5M` cross-package calls & stencil borrows) | **255** / 327 ms (**Lube 1.28x faster**) | **354** / 426 KB | **59.2** / 127.0 ms (**Lube 2.15x faster**) | **254.7M** / 546.0M (**Lube -53.4%**) | **2.9** / 1.7 MB | `same` |
| **05b 6-Pkg vs Cargo Fat-LTO** | Same 6-package app vs Cargo `lto = "fat"`, `codegen-units = 1`, `-C target-cpu=native` | **255** / 1,424 ms (**Lube 5.59x faster**) | **354** / 368 KB | **59.2** / 127.4 ms (**Lube 2.15x faster**) | **254.7M** / 552.9M (**Lube -53.9%**) | **2.9** / 1.6 MB | `same` |

---

## Claim-by-Claim Empirical Refutation

### Claim 1: "Zero-Cost Borrowing vs. Hidden Clones"
> **Critique:** *"In Rust, passing `&mut` or `&[T]` lets you slice, inspect, and mutate nested data structures in-place with zero runtime checks or copies. In a value-semantics CoW model, accidentally holding a second reference to a large struct, map, or buffer before mutating it silently triggers a deep clone—and in a large app, those accidental shares happen constantly across function boundaries."*

**Why the premise is false in Lube:**
1. Lube is **not** an implicit-sharing pure functional language where passing arguments bumps reference counts and forces defensive copies. Plain parameters (`fn inspect_book_depth(levels, idx)`) **borrow read-only without copying**, and lent parameters (`fn match_order_level(&levels, ...)` / `fn settle_fill(&accounts, &summary, ...)`) pass **exclusive in-place mutable access** (`VAL_LENT` / slim `&local` frame lending prevents aliasing `&x, &x` across arguments, and `make_unique` is an `O(1)` no-op whenever `rc == 1`).
2. Furthermore, Lube's inline Small-String Optimization stores strings up to **13 bytes** (`LUBE_SSTR_MAX = 13`, not 10 bytes as the critique stated) directly inside the 16-byte `Value` with **zero heap allocation and zero reference-count traffic**, whereas Rust's `std::string::String` has **no SSO** at all.

**Empirical Proof (`01_orderbook_risk` & `03_oltp_db_latency`):**
- In `01_orderbook_risk.{lube,rs}`, **4,000,000 order events** traverse a 5-layer call tree (`run_trading_day` -> `run_order_batch` -> `inspect_book_depth` + `check_margin_risk` -> `match_order_level` -> `settle_fill`) plus 10 read-only CoW snapshot audits across 2,048 accounts and 512 price levels:
  - **Lube:** **`12.68 ms`** best wall (`12.04 ms` CPU), **`51,985,519` CPU cycles**, `453.9 KB` binary, **`2.67 MB` RSS**.
  - **Rust (`-O3 -C target-cpu=native`):** `13.62 ms` best wall (`12.99 ms` CPU), `55,750,630` CPU cycles, `482.5 KB` binary.
  - **Result:** Lube beats `rustc -O3` in wall time (**315.5 million orders/sec**), hardware CPU cycles (**6.8% fewer CPU cycles than Rust**), and binary size, with **zero hidden clones**.

---

### Claim 2: "In-Place Mutation & Custom Allocators (ECS, Arbitrary Graphs, AST Passes)"
> **Critique:** *"CoW excels at tree-like or linear data flows, but struggles when an app needs arbitrary graph mutations or high-frequency in-place updates (e.g., game state ticks, database indexes, or AST passes)."*

**Why the premise is false in Lube:**
Lube directly supports index-based flat arenas (`[0] * N` lowered to `int64_t` `LubeNInt` buffers in `--native`), intrusive free-lists / spatial-hash linked lists (`grid_head[cell]`, `next_ent[i]`), cyclic adjacency-list graphs (`v_head[u]`, `e_dst[e]`, `e_next[e]`), and in-place record arrays (`&ir`) in **100% safe code with zero `unsafe` blocks**.

**Empirical Proof (`02_ecs_graph_ast` & `02b_ecs_graph_ast_arena`):**
We combined **all three** workloads named by the critique into a single stress binary:
- **Part A (Game State ECS):** `16,384` entities x `150` world ticks (`2.45M` entity updates) rebuilding a `4,096`-bucket intrusive spatial-hash linked list every tick and resolving neighbor collisions in-place.
- **Part B (Dynamic Cyclic Directed Graph):** `32,768` vertices and `131,072` directed edges undergoing `200,000` live random edge rewirings and weight mutations followed by `25` full-graph rank relaxation sweeps (`3.27M` edge relaxations).
- **Part C (Multi-Pass Compiler AST/SSA IR Optimizer):** `131,072` SSA IR nodes undergoing `8` full-graph passes (`> 2.1M` node visits) performing copy propagation, constant folding, algebraic strength reduction, backward use-count liveness/DCE, and incremental leaf edits.

| Implementation | Best Wall | CPU Cycles | Instructions Retired | Peak RSS Memory | Checksum |
| :--- | ---: | ---: | ---: | ---: | :--- |
| **Lube Safe Flat Arena (`02b_ecs_graph_ast_arena.lube`)** | **`69.29 ms`** (**1.16x faster**) | **`291.1M`** (**-14.5%**) | **`439.5M`** (**-9.2% fewer than Rust**) | **`7.25 MB`** (**35% less than Rust**) | `733752650 806634502 262632531` |
| **Lube 315,392 Dynamic VM OOP `class` Objects (`02_ecs_graph_ast.lube`)** | **`104.71 ms`** (`1.30x`) | **`454.5M`** | `1,352.6M` | **`55.41 MB`** | `733752650 806634502 262632531` |
| **Rust `Vec<Struct>` (`02_ecs_graph_ast.rs`, `-O3 -C target-cpu=native`)** | `80.69 ms` | `340.5M` | `483.8M` | `11.14 MB` | `733752650 806634502 262632531` |

With whole-number `LubeNInt` (`int64_t`) arena specialization, constant-length parallel SoA bounds-check CSE (`[0] * N`), and single-branch unsigned bounds checks with cold negative-index wrap, **safe flat Lube (`0` lines of `unsafe`) beats `rustc -O3` `Vec<Struct>` outright by 14.1% in wall time (`69.29 ms` vs `80.69 ms`), 14.5% in hardware CPU cycles (`291.1M` vs `340.5M`), retires 9.2% fewer CPU instructions (`439.5M` vs `483.8M`), and consumes 35% less peak RSS memory (`7.25 MB` vs `11.14 MB`)**. Even when instantiating **315,392 full dynamic `class` objects in the bytecode VM**, compact 64-byte `ObjMap` headers + inline value-only field arrays (`16 B/field`, zero per-instance key duplication, fitting up to 16 fields in a single contiguous pool block) and shared read-only class prototype hash indexes finish in `104.71 ms` (`1.30x` of Rust's flat struct vectors) while cutting OOP memory by **59.3%** from the initial `136.0 MB` baseline down to **`55.41 MB`**.

---

### Claim 3: "Predictable Tail Latency (`p99`)"
> **Critique:** *"Large apps care about p99 latency, not just average throughput. Rust’s borrow checker guarantees at compile time that no unexpected memcpy will fire during a hot request path. CoW defers that cost to runtime whenever a reference count is > 1."*

**Empirical Proof (`03_oltp_db_latency` — 100% Dynamic Bytecode VM vs. `rustc -O3`):**
To prevent native numeric loop compilation from masking dynamic runtime behavior, `03_oltp_db_latency.lube` uses **zero `--native` functions** (`native: none of its functions can be`). It populates a **250,000-record** dynamic string-keyed `accounts_db` map (`"u:0"`..`"u:249999"`) and an **8,192-shard** `merch_db` map, then executes **800,000 mixed OLTP operations** (`55%` point reads, `30%` 2-table atomic transfers via `&accounts_db, &merch_db`, `10%` 3-key multi-point reads, `5%` dynamic `"t:{slot}"` insert/delete churn) across **4,000 timed request windows** (200 OLTP ops/window; 3,950 measured post-warmup windows):

| Metric (200 dynamic OLTP ops / request window) | Lube (**100% Bytecode VM + CoW + `&`**) | Rust (`rustc -O3`, pre-sized `HashMap::with_capacity(300_000)`) |
| :--- | ---: | ---: |
| **`p50` latency** | **`34.38 µs`** (`0.17 µs/op`) | `24.75 µs` (`0.12 µs/op`) |
| **`p95` latency** | **`42.17 µs`** | `28.29 µs` |
| **`p99` latency** | **`48.29 µs`** | `32.50 µs` |
| **`p99 / p50` tail jitter ratio** | **`1.40x`** | `1.31x` |
| **`p99.9` latency** | `146.38 µs` | `74.62 µs` |
| **Total wall time (258K inserts + 800K OLTP ops)** | **`144.54 ms`** | `112.09 ms` |
| **Instructions retired** | **`2.49B`** (**fewer than `rustc -O3`!**) | `2.50B` |
| **Peak RSS memory (257,397 live string-keyed records)** | **`23.66 MB`** | **`23.23 MB`** |

- **Zero CoW Deep-Clone Spikes:** A single accidental CoW clone of the 250,000-entry `accounts_db` map would cost `~12,000 µs` (`12 ms`). Across 3,950 request windows and 240,000 nested mutations, Lube's `p99` is **`48.29 µs`** (`1.40x` `p50`), proving **zero hidden map clones**.
- **Pure Bytecode VM Retires Fewer Instructions Than `rustc -O3` (`2,492.5M` vs `2,497.9M`):** Running 100% in Lube's `musttail`/`preserve_none` bytecode VM with fused `OP_INTERP_LOCAL`, `OP_GET_DEFAULT`, and `OP_BUILTIN_1` superinstructions, SWAR SwissTable index prefetching, and 13-byte inline SSO strings, **Lube retires fewer hardware instructions than compiled `-O3` Rust** (`2.49B` vs `2.50B`, finishing within `1.29x` wall clock) and matches Rust's memory footprint (`23.66 MB` vs `23.23 MB`) even though Rust pre-allocated `HashMap::with_capacity(300_000)` while Lube grew `{}` dynamically.
- Similarly, in `01_orderbook_risk --latency` (where every 4,000-order batch crosses the VM-to-native marshaling boundary and back via direct `int64_t` record-list marshaling), Lube records **`p50 = 36.25 µs`**, **`p99 = 49.46 µs`**, and **`max = 58.71 µs` across 980 batches** (`p99 / p50 = 1.36x`).

---

### Claim 4: "True Multi-Threaded Data Sharing (`Arc<RwLock<T>>` vs. Channel Copies or `unsafe`)"
> **Critique:** *"Sharing large mutable state across threads either requires copying across channels or dropping into `unsafe` + lock-free atomics—giving up the ergonomic safety net. Rust’s `Send`/`Sync`, `Arc<RwLock<T>>`, and scoped threads enforce safe cross-thread sharing at compile time."*

**Why the premise is false in Lube:**
Lube's standard `sync` module provides shareable, bounds-checked, alignment-checked `sync.SharedBuf` (`atomic_load_i64`, `atomic_store_i64`, `atomic_add_i64`, `atomic_cas_i64`, `atomic_add_u32`), `sync.AtomicInt`, `sync.AtomicBool`, `sync.RwLock`, `sync.Mutex`, `sync.WaitGroup`, and `sync.Barrier` across `spawn` OS-thread isolates with **zero `unsafe` blocks and zero channel array copies**.

**Empirical Proof (`04_multicore_shared_state` — 8 OS Threads, Zero `unsafe`):**
8 concurrent threads execute:
1. **Phase 1:** `400,000` live contended shared-memory operations (`80%` reads, `20%` writes) across a shared 4,096-bucket (`32 KB`) aggregation buffer.
2. **Phase 2:** `32,000,000` telemetry events (`4,000,000` per thread) merged atomically into the shared 4,096-bucket buffer, global anomaly counter, and global CAS maximum tracker.

| Concurrency Model (8 Threads, 0 `unsafe`) | Best Wall | Median Wall | CPU Cycles | Peak RSS | Checksum |
| :--- | ---: | ---: | ---: | ---: | :--- |
| **Safe Lube (`spawn` + `sync.SharedBuf` + `AtomicInt`)** | **`15.85 ms`** | **`16.51 ms`** | **`342.5M`** | **`8.22 MB`** | `700242300982 1906303 65547 173777633 0` |
| **Safe Rust `Arc<RwLock<Vec<i64>>>` (Critique's prescription)** | `35.64 ms` | `36.66 ms` | `666.1M` | `2.23 MB` | `700242300982 1906303 65547 173777633 0` |
| **Safe Rust Lock-Free `Arc<Vec<AtomicI64>>`** | `15.62 ms` | `15.81 ms` | `341.5M` | `2.25 MB` | `700242300982 1906303 65547 173777633 0` |

- **2.25x Faster Than Safe Rust `Arc<RwLock<T>>` & Virtual Tie With Raw Lock-Free `AtomicI64`:** Under real 8-core read/write contention, Rust's `Arc<RwLock<Vec<i64>>>` suffers cache-line lock bouncing (`35.64 ms`, `666.1M` cycles). Safe Lube's `sync.SharedBuf` + foreign-method inline caching + `spawn` program-snapshot deduplication finishes in **`15.85 ms`** (**2.04 billion events/sec**, **48.6% fewer CPU cycles than `Arc<RwLock>`**), matching raw lock-free Rust `AtomicI64` (`15.62 ms` / `341.5M` cycles) within **`0.3%` CPU cycles** — despite spawning 8 independent VM isolates!

---

### Claim 5: "LLVM Whole-Program & Cross-Crate Optimization (`noalias` vs. C99 `restrict`)"
> **Critique:** *"Transpiling to C99 relies on GCC/Clang's alias analysis (`restrict` pointers, strict aliasing). Rust's MIR and LLVM pipeline pass rich, guaranteed non-aliasing metadata (`noalias` on `&mut`) directly to LLVM, enabling aggressive optimizations across large dependency trees that C compilers often have to conservatively skip."*

**Why the premise gets the architecture backwards:**
1. In Cargo's multi-crate model, separate crates compile as separate translation/codegen units unless the user pays for expensive whole-program LTO (`lto = "fat"`, `codegen-units = 1`) or sprinkles `#[inline]` across crate APIs.
2. By contrast, `lube --build --native --fast` resolves **all imported packages together** and emits a **single whole-program C99 translation unit** where:
   - Every `&` lent record/list parameter is emitted with C99 `restrict` — which Apple Clang lowers **directly to LLVM `noalias`** (the exact same LLVM IR attribute `rustc` emits for `&mut`!).
   - Bounded acyclic cross-package call DAGs are analyzed globally (`dag_depth`) and marked `LUBE_INLINE` across every package boundary automatically, giving Clang's LLVM backend 100% whole-program visibility in a single fast compile pass.

**Empirical Proof (`05_multimodule_6pkg` — 6-Package Lube vs. 6-Crate Cargo Workspace):**
4,096 coupled physics/signal/risk nodes run for 1,500 timesteps across 6 distinct packages/crates (`pkg_math` -> `pkg_grid` -> `pkg_phys` / `pkg_dsp` / `pkg_risk` -> `main`), executing **over 24.5 million cross-package calls and 5-point neighbor stencil borrows**:

| Build & Optimization Mode | Clean Build Wall | Compiler Peak RSS | Binary Size | Runtime Best Wall | Hardware CPU Cycles | Checksum |
| :--- | ---: | ---: | ---: | ---: | ---: | :--- |
| **Lube (`--build --native --fast`, 6 packages)** | **`254.7 ms`** | **`62.3 MB`** | **`354.2 KB`** | **`59.18 ms`** | **`254.7M`** (`1.37B` instrs) | `13829078142 5787266 26484 418129309` |
| **Rust Cargo `--release` (6 crates, default)** | `326.7 ms` | `97.5 MB` | `426.2 KB` | `127.02 ms` | `546.0M` (`2.33B` instrs) | `13829078142 5787266 26484 418129309` |
| **Rust Cargo `release-lto` (`lto="fat"`, `cgu=1`, `native`)** | `1,424.0 ms` (**`5.59x` slower**) | `194.2 MB` (**`3.12x` more RAM**) | `367.7 KB` | `127.40 ms` | `552.9M` (`1.54B` instrs) | `13829078142 5787266 26484 418129309` |

**Lube beats BOTH Cargo `--release` AND Cargo `lto = "fat"` (`codegen-units = 1`, `-C target-cpu=native`) by more than 2x in runtime speed (`59.18 ms` vs `127.02 ms` / `127.40 ms` — `2.15x` faster, `-53.9%` fewer CPU cycles, and `-11.2%` fewer instructions than LLVM Fat-LTO Rust), while compiling `5.59x` faster (`254.7 ms` vs `1,424.0 ms`), using `3.12x` less compiler RAM, running at `2.89 MB` Peak RSS, and producing a smaller binary (`354.2 KB`)!**

---

## Compiler, Codegen & VM Optimizations Landed

All optimizations below are 100% general across the Lube compiler and runtime — verified clean across `make test` (96/96), `make check` (ASan + UBSan + leak verification, 96/96), `make tsan` (ThreadSanitizer, 96/96), `bench/large_app` (5/5 `same`), and `bench/vs_rust` (10/10 `same`, `0.7x–0.8x` overall geomean vs `rustc -O3`):

1. **Whole-Number Local List Specialization (`LubeNInt`), Constant-Length SoA Bounds CSE & Single-Branch Unsigned Checks (`src/native.c`):** Local numeric lists (`[0] * N` via `calloc`, `[c] * N`, pushes, and indexing) inside `ni_*` compile directly to `int64_t *` (`LubeNInt`), propagate compile-time constant `[elem] * N` lengths across parallel SoA arrays so LLVM CSEs duplicate bounds checks into a single check, fold non-negative and negative-wrap bounds checking into one single-branch unsigned check (`(uint64_t)k >= (uint64_t)len`) off the load address dependency path, relax integer `-0.0` guards under `--fast`, and mark unused `double` fallback clones `LUBE_COLD`.
2. **Direct Single-Pass `ObjMap <-> int64_t` Record Marshaling (`lube_reclist_load_i64` / `lube_reclist_store_i64` in `src/native.c`):** Eliminated temporary `double *` intermediate buffers, `orig` snapshot allocations, and 5 float/int conversion passes when calling integer-mode `ni_*` functions on record lists, cutting VM-to-native gateway latency in half (`62 µs -> 31 µs`) and saving ~16.5 MB RSS on large record lists.
3. **Multi-Record `restrict` (`noalias`), Bounded Acyclic Call-DAG Inlining, Non-Negative Length Proofs & Fast Unsigned Division/Modulo (`src/native.c`):** Emitted C99 `restrict` on all `&` lent record pointers in multi-record functions, generalized `dag_depth` (`1..16`) for cross-package `LUBE_INLINE` helpers, allowed loop bounds-check hoisting across non-recursive native `Cand` calls, and added fast non-negative `(a | dv) >= 0` integer division/modulo paths.
4. **Fused VM Superinstructions (`OP_INTERP_LOCAL`, `OP_GET_DEFAULT`, `OP_BUILTIN_1`), Fast Power-of-Two Modulo & SwissTable Index Prefetching (`src/compile.c`, `src/interp.c`, `src/interp_ops.h`, `src/lube.h`):** Fused `"{prefix}{local}"` string interpolation, 3-arg `get(map, key, default)` lookups (zero map retain/release), and 1-arg unshadowed builtins (`floor`, `ceil`, `abs`, `len`, `num`) into single instructions, overlapped L2/L3 SwissTable `index[pos]` cache fills with SWAR control-tag probes via `__builtin_prefetch`, and accelerated IEEE-754 non-negative & power-of-two `%` in `num_op`.
5. **Slim Typed Calls, Zero-Loan `&local` Calls, Inline `push`, and Nested Field Assignments (`src/interp.c`, `src/interp_ops.h`):** Enabled `VM_SLIM_CALL` (`fast_tmask` + `fast_ret`) on type-annotated and `#strict` functions, added zero-allocation `&local` frame lending (`fast_ref_argc`, `lent_cd`, `VM_PART(invoke_ref)`, `VM_PART(return_ref_lent)`), and executed `xs.push(expr)`, `this.field op= v`, and `xs[i].field op= v` inline in the register loop without `SYNC()`.
6. **Foreign Plugin Method Inline Caching (`IS_FOREIGN` in `src/interp.c`, `src/interp_ops.h`):** Extended `MethodDesc` inline method caching in `OP_METHOD_PREP` and `method_prep_global` to `OBJ_FOREIGN` plugin types (`sync.SharedBuf`, `sync.AtomicInt`, etc.), eliminating per-call method hash-table lookups across threads.
7. **Zero-Frame Trivial Constructors, Compact 64-Byte `ObjMap` + Value-Only Class Instances & Shared Prototype Indexes (`src/lube.h`, `src/value.c`, `src/memory.c`, `src/interp.c`, `src/interp_ops.h`):** Shrunk `ObjMap` from `80 B` to `64 B` (`uint32_t` counts/capacities) and stored `shared_index` class instance fields as compact `Value[entry_cap]` arrays (`16 B/field` instead of `32 B/field` `MapEntry`, storing `ObjString *pkeys[]` once per class right before `cls->proto_index` and packing up to **16 fields** in a single `<= 320 B` pool block with `m->shared_index = 2`). Together with `prepare_class_ctor` + `VM_PART(call_class)` + `lube_alloc_instance` (`I->pool`, zero macOS TLS calls), this cut 315K-instance OOP runtime from `195 ms` to `104.7 ms`, cut OOP memory by **59.3%** (`136.0 MB -> 55.4 MB`), and sped `binary_trees` to **2.1x+ faster than `rustc -O3`**.
8. **Demand-Paged `Interp` Stacks, Multi-Package Pure-Native `main`, In-Place List Marshaling & `spawn` Snapshot Deduplication (`src/interp.c`, `src/native.c`, `src/builtins.c`, `src/isolate.c`):** Replaced `33.6 MB` of static Mach-O `__DATA` BSS (`main_vm` + `main_vm_decl`) with demand-paged `lube_pages` (`__DATA` dropped from `33.6 MB` to `16–32 KB`), extended `emit_native_main` to multi-package programs (`05` RSS `3.38 MB -> 2.89 MB`), eliminated simultaneous `double[]` + `Value[]` allocation overlap via in-place backwards `xrealloc` in `lube_numlist_store` and in-place `radix_numbers` (`vs_rust/sort` RSS `42.0 MB -> 34.3 MB`), and shared `I->snap_prog` across consecutive `spawn(...)` calls (`04` RSS `9.28 MB -> 8.22 MB`).
