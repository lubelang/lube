# Interpreter Architecture, Testing & Benchmarks

[← Back to README](../README.md) · [Language](language.md) · [Systems](systems.md) · [Native & Tooling](native-and-tooling.md) · [Plugins](plugins.md) · [Stdlib](stdlib.md) · [Embedding & Mobile](embedding-and-mobile.md) · [Architecture & Testing](architecture-and-testing.md)

## How the interpreter works

```
source ──► lexer ──► tokens ──► parser ──► AST ──► resolver ──► compiler ──► bytecode ──► VM
```

Programs are compiled to bytecode every time they run, in memory: there is no build step. The VM runs a call to a Lube function in the same loop as its caller, with a frame of its own, so recursion doesn't use the C stack at all: a program can recurse 100,000 calls deep on a phone's small thread stack, and runaway recursion is a clean error. The loop has two tiers. The fast one keeps the VM's state in the processor's registers and runs the common instructions in their common cases. Everything else goes the long way, one instruction at a time, through the general code, and so does every instruction while the debugger is on. The fast tier is written once, in `src/interp_ops.h`, and compiled one of three ways: each instruction is a function that tail-calls the next (clang, where it has `musttail` and `preserve_none`), jumps through a table of labels (other GNU C compilers, gcc among them), or uses a plain C99 `switch` (any other compiler). All three give the same results; only their speed differs. Next to the tree-walking interpreter it replaced, it runs function calls about 1.8× faster and loops about 5× faster. The commonest operations have shortcuts that do what the general way does: `xs.push(v)` appends with no call when `v` runs none of the program's code, a store into an object or a map finds its key in one look, `==` on two strs compares them where they are, a package's function is called straight from the VM's loop, and a constructor or a callback with plain parameters starts without the checks it doesn't need. `tests/shortcuts.lube` prints the same with and without them. A global has the shortcuts a function's own variables have: no global is ever removed, so the code that found one remembers where it is, and `total += x`, `xs.push(v)`, `i < n`, `xs[i]`, `p.x` and `p.move()` on globals run in the fast loop, at the top level of a file about as fast as in a function (`tests/globals*.lube` print the same with and without these). A str of up to 10 bytes is held in its 16-byte value, with no object behind it (longer ones, and the names a program uses, are objects): both are the same str to a program, equal and with the same hash, and a list that holds only Numbers, Bools and short strs is copied, sliced and freed as one block. `"...{x}..."` is put together from its pieces in place, a whole number's digits two at a time.

| file | role |
|---|---|
| `src/lexer.c` | Turns text into tokens. Emits end-of-statement tokens at line breaks where a statement can end. |
| `src/parser.c` | Recursive-descent parser that builds the syntax tree in an arena (freed in one step). Desugars `\|` into calls and parses string interpolations. |
| `src/resolver.c` | Runs before execution. Gives every local a slot in its function's frame and works out what each closure must copy. Enforces `imut`/`mut` and the closure rules, and catches misplaced `return` or `break`. |
| `src/compile.c` | Turns the resolved tree into bytecode: 32-bit instruction words, a source line for each, constants, and descriptors for calls, places, classes and `try` blocks. |
| `src/interp.c` | The VM and the runtime around it. Errors are ordinary return values, so every path releases what it owns. Also handles copy-on-write updates, lending with `&`, `on` blocks, imports and hot reload. |
| `src/interp_ops.h` | The VM's fast tier: the common instructions, written once and compiled by interp.c as tail calls, computed gotos or a `switch`. Whatever it doesn't handle, it hands to the general code with the VM's state stored back. |
| `src/value.c` | Text, lists (including typed lists), objects and maps (insertion-ordered hash maps, probed as Python's dicts are: whole-number keys hash to themselves, so keys 0, 1, 2... sit in a row), class instances, ranges, type names, equality and printing. |
| `src/integer.c` | Sized integers: conversions, overflow-checked arithmetic, exact comparisons across number types. |
| `src/memory.c` | Owner counts and freeing. Freeing never recurses, so even a list nested 100,000 levels deep is freed safely. |
| `src/builtins.c` | The standard library. |
| `src/reflect.c` | Reflection: classes, fields, methods, signatures and globals, from inside a program. |
| `src/bundle.c` | Building a program and its imports into a standalone executable, and running one. |
| `src/isolate.c` | Isolates and channels: starting isolates, copying values between their heaps, and noticing deadlocks. |
| `src/thread.c` | The operating system's threads (POSIX threads, or Win32): starting one, and a lock to wait on. |
| `src/main.c` | Command line and REPL. |

## Testing

Lube is written in C, and its plugins read files from anywhere (models, arrays, safetensors), so what keeps it safe is testing: the same tests, with the same expected output, on every system.

- **The suite.** `make test` runs `tests/*.lube` and `tests/text/*.lube` (strs of every length, held either way) and compares the output with the `.out` files next to them. `tests/cli.sh` covers the command line, the REPL, exit codes, tracebacks, the `LUBE_MAX_*` limits, and the programs in `tests/cli/stops.txt` that each stop with an error.
- **Checked against Python.** The plugins' expected outputs were checked against the Python libraries they match:
  - NumPy;
  - PyTorch, with every gradient also checked against finite differences;
  - scikit-learn;
  - Python's `math`, `cmath`, `statistics` and `random`, with the same random numbers digit for digit;
  - for `llm`, a NumPy model that computes the way llama.cpp does. `tests/models/make_models.py` makes the tiny GGUF models the tests load and prints what that model gives.
- **The same output everywhere.** Results that depend on the C library (`exp`, `sin`, float32's functions...) or on the system's LAPACK print rounded, and the decompositions run twice, with LAPACK and with array's own code, which must agree. The plugins are compiled without fused multiply-adds, so a sum comes out the same on ARM and x86, with either compiler.
- **Memory.** `make check` runs the suite on a build with AddressSanitizer and UndefinedBehaviorSanitizer. That build also fails if any object is still alive at exit, in the main program or in any isolate.
- **Threads.** `make tsan` runs it with ThreadSanitizer, which reports any data race: between isolates, and in the thread pool that `array`, `nn`, `learn` and `llm` share.
- **Coverage.** `make coverage` builds with clang's source-based coverage, runs the suite, and fails unless every line and every function of the interpreter and its plugins ran. The few defensive lines that no program can reach are marked `LCOV_EXCL_LINE` (or sit between `LCOV_EXCL_START` and `LCOV_EXCL_STOP`), and the report counts them.
- **In a browser.** `make browser` runs the web plugin's pages in headless Chrome, driven by `tests/browser/run.mjs` over the DevTools protocol. Each case starts an app on a free port (the example app, and `tests/browser/keys.lube`), uses it as a person would, and compares what the page shows, and its console, with a `.out` file. It checks that typing fast keeps focus, the caret and every letter, that list items moving with `key:` keep their elements, that a form clears after it is sent, that markup someone types stays text, and that the page shows when the server goes. The steps wait for `data-busy` to go, not for a fixed time. With `BROWSER_LUBE=./lube-check`, they run on the checking build, and the keys app, stopped by its `/stop` route, must end without a leak. It needs Node 22 or later and Chrome or Chromium (`CHROME=` names one). Without them it says so and passes, because it is not part of `make test`.
- **Fuzzing.** The interpreter has been fuzzed with tens of thousands of malformed and adversarial programs.

### On every pull request

GitHub Actions (`.github/workflows/ci.yml`) runs:

| job | what it runs |
|---|---|
| Linux, with gcc and with clang | the build with every warning an error, `make test`, `make check`, `make tsan`, `make browser` on both builds, a real window (X11 under Xvfb), a static binary |
| macOS | `make test`, `make check`, `make coverage`, a real Cocoa window, a universal binary |
| Windows (MSYS2, gcc) | `make test`, a real Win32 window, the release zip |
| Android | the template in `mobile/android`, built with Gradle, and its native part again with every warning an error |
| iOS | the template in `mobile/ios`, built for the simulator with warnings as errors |

Two compilers catch what one misses. gcc warns about values that might be used before they are set, where clang doesn't. The two also evaluate a call's arguments in opposite orders, which once hid a bug on macOS that Linux showed at once. Changes to the phone templates are also run by hand on the Android emulator and the iOS simulator.

### The soak: everything, for an hour

`tests/soak/run.sh` runs `tests/soak/soak.lube` for an hour (`run.sh SECONDS` for another length) and watches it. Each round runs ten workloads and times each one:

- the core language (recursion, text, lists, maps, classes, caught errors), Money, `math`, `cmath`, `statistics` and `random`;
- `array`: products, sorting, broadcasting, indexing, linear algebra, `.npy` and safetensors files;
- `nn`: training an MLP and a CNN, saving and loading the weights;
- `learn`: a forest, k-means, logistic regression, nearest neighbors, PCA, cross-validation;
- `llm`: loading a model, generating, tokenizing;
- isolates and channels, each isolate loading the plugins;
- 3,400 errors raised inside the plugins, where leaks like to hide;
- a thousand of the smallest operations, so that a leak of a few bytes each grows big enough to see.

Every round is seeded the same way, so its checksums must never change: one that does means memory went wrong somewhere.

- **What it records,** into `build/soak`:
  - every 5 seconds: resident memory, the load and the free disk;
  - on macOS, every minute: the physical footprint;
  - on macOS, every 10 minutes: `leaks` against the live process, which finds memory that nothing points to any more.
- **The summary.** `python3 tests/soak/analyze.py build/soak` reports the rounds, the checksums, each workload's speed at the start and at the end, and memory's trend.
- **Real models.** `llm` loads one of the tiny test models unless given real ones: `run.sh 3600 model.gguf [second.gguf]`.
- **A leak check of everything at once.** `LUBE=./lube-check tests/soak/run.sh 60` runs the soak on the sanitizer build. It found `sum()` leaking a total of Money per addition, which is now fixed and tested.
- **Against Python.** `tests/soak/soak.py` is the same workload in Python, with NumPy, PyTorch, scikit-learn and llama-cpp-python, for comparing speed: `python3 tests/soak/soak.py model.gguf 60 build/soak/tmp`.

**An hour on an M5** (10 cores, 16 GB), loading stories15M and SmolLM2-135M:

- **Rounds:** 7,019, and every checksum was the same.
- **Memory:** flat. Resident memory had a median of 372–378 MB in every 10 minutes, and the physical footprint peaked at 374 MB, trending slightly down. Most of it was the isolates': each interpreter reserved a 16 MB stack and a 16 MB type table, and malloc cleared that memory again for each new isolate. The interpreter now maps those from the system, so only the pages it touches count, and they go back when it ends: the same soak's footprint now peaks at 46 MB.
- **Leaks:** `leaks` found nothing at any of its six checks.
- **Speed:** a round took 445–456 ms (the median of each 10 minutes) for 50 minutes. The last 10 were slower only because the machine got busier: a fresh process started then was just as slow.

**Against Python.** The same workload in Python, run back to back with Lube for five minutes each, after the speed work below (the median of each, in ms; the machine was busy with other work at the time, the same for both):

| workload | Lube | Python | |
|---|---|---|---|
| core language | 8.4 | 9.5 | Lube 1.1× faster |
| Money (Python: `decimal`) | 5.3 | 13.5 | Lube 2.6× faster |
| `math`, `cmath`, `statistics`, `random` | 6.7 | 8.4 | Lube 1.3× faster |
| `array` (NumPy) | 13.5 | 27.2 | Lube 2.0× faster |
| `nn` (PyTorch) | 25.1 | 38.1 | Lube 1.5× faster |
| `learn` (scikit-learn, the forest on all cores) | 12.6 | 125.3 | Lube 10× faster |
| `llm` (llama-cpp-python), loading included | 89.4 | 181.3 | Lube 2.0× faster |
| isolates (Python: a process pool and threads) | 4.8 | 1,162.2 | Lube 242× faster |
| 3,400 errors | 1.8 | 37.4 | Lube 21× faster |
| tiny operations | 0.7 | 4.1 | Lube 5.8× faster |
| **a whole round** | **169** | **1,604** | **Lube 9.5× faster** (2.7× without the isolates) |

Before that work, Python won three of these: `array` (7.9× faster than Lube, almost all of it `eigh` by Jacobi's method), Money (2×) and `nn` (1.1×, GELU computing `erf` one element at a time).

### Against Python, case by case

`bench/vs_python` (see `bench/README.md`) times 1,100 cases in each language, every function at several sizes: the language, Money, `math`, `cmath`, `statistics` and `random`, and the plugins against NumPy, `numpy.linalg`, PyTorch, scikit-learn and llama-cpp-python. Python/Lube for each area, as the geometric mean of its cases (above 1, Lube is faster), on the M5: before the speed work, after its first pass (the libraries' kernels), and after its second (the interpreter, and what was left around the kernels):

| area | cases | before | first pass | second pass | where Python is still faster |
|---|---|---|---|---|---|
| core language | 114 | 1.10 | 1.07 | 1.52 | 37 |
| Money | 40 | 0.90 | 2.98 | 2.73 | 0 |
| `math`, `cmath`, `statistics`, `random` | 139 | 1.16 | 1.72 | 2.37 | 52 |
| `array` | 550 | 0.95 | 1.52 | 1.90 | 71 |
| linear algebra | 76 (68 before: 8 took too long) | 0.39 | 1.63 | (not measured again) | 7 |
| `nn` | 54 | 0.54 | 0.99 | 1.14 | 25 |
| `learn` | 90 | 5.27 | 6.51 | (not measured again) | 6 |
| `llm` | 17 | 3.12 | 4.58 | (not measured again) | 2 |
| isolates | 20 | 3.20 | 5.26 | (not measured again) | 4 |
| **all** | **1,100** | **1.09** | **1.76** | **2.13** | **204 (from 514, then 329)** |

(The second pass changed nothing in linear algebra, `learn` or isolates, and the machine was too busy with other work to time their threads again: their first-pass numbers stand, in the total too. In `llm` it changed generating, timed apart below.)

What the first pass changed: the decompositions call the system's LAPACK (as NumPy does), with a faster method of Lube's own where there is none; `median` and the percentiles select instead of sorting; masks, `unique`, reductions along an axis, `where`, `roll`, `repeat`, `nonzero` and indexing by positions got loops of their own; float32's activations and softmax in `nn` vectorize; Money converts a Number to cents without formatting it as text; the threads that `array`, `nn`, `learn` and `llm` share no longer wait for each other; and a package's function is found once per call site, not by name at each call.

What the second pass changed, each measured in instructions per operation (which other work on the machine does not change) against CPython 3.15's:

| operation | before | now | CPython |
|---|---|---|---|
| `xs.push(i)` | 642 | 279 | 445 |
| `m[i] = i`, 1,000 whole-number keys | 1,125 | 446 | 384 |
| `for w in words { if w == "..." { ... } }` | 419 | 195 | 161 |
| `Point(i, 2)` | 2,932 | 1,866 | 1,898 |
| `{a: i, b: 2}` | 2,030 | 1,264 | 1,673 |
| `math.sqrt(i)` | 959 | 652 | 838 |
| an index error, caught | 2,579 | 1,686 | 2,089 |

- `xs.push(v)` and `push(&xs, v)` append with no call when `v` runs none of the program's code (two instructions of the VM, with the call as before behind them for everything else).
- A store into an object or a map looks its key up once, not three times; maps are probed as Python's dicts are, with whole numbers hashing to themselves, so keys 0, 1, 2... fill the table in order; and the entries of small objects come from the interpreter's own free lists, not `malloc`.
- `==` on two strs compares them where they are, and a str written out is read where it is, as a Number is; `for x in xs` over a List has a path of its own.
- A package's function is called from the VM's loop; a constructor, and a function given to `map`, `filter` or `sort`, starts without the checks its plain parameters don't need.
- An error's message is put together without `printf`, which cost more than the rest of raising it.
- In `array`: `count_nonzero` and `all` of a mask go through 240 and 256 bytes at a time (`count_nonzero` 14 times as fast, 3 times NumPy's; `all` twice as fast), `x[positions]` uses an int64 Array of positions as it is (1.8 times as fast), and `max` and `min` along an axis compare twice an element, not three times (1.5 times). In `nn`: softmax's `exp` loop vectorizes (its rows 2.8 times as fast). None of these is written with intrinsics: where a loop already vectorized, writing it by hand gained 7% at most.
- In `llm`: a row's last blocks are read where they are (SmolLM2's matrices are 576 wide, so every row has some), and one vector's sums are no longer cleared a batch at a time: SmolLM2-135M generates 326 tokens a second on one thread, from 250 (llama.cpp: 369), and 357 on all of them, from 267 (llama.cpp: 357).
- `make pgo` builds `lube` with clang's profile-guided optimization: another 5–15% fewer instructions.

`tests/shortcuts.lube` holds each of the interpreter's shortcuts to what the general way gives: its expected output was printed by the interpreter before them.

A third pass was about text, and about what a program builds text from:

- A str of up to 10 bytes is held in its value, not in an object. `split`, `chars`, slices, `s[i]`, `str()`, `+`, interpolation and a plugin's results make short strs without asking for memory, and a map keyed by them hashes and compares two machine words.
- A list that holds no objects (Numbers, Bools, short strs) is copied and sliced with one `memcpy`, and freed as one block.
- `split`, `find`, `replace`, `count`, `in`, `upper` and `lower` go through text 8 bytes at a time, in plain C that gives the same result on every system.
- `"...{x}..."` puts its usual pieces (text written out, whole numbers, strs) together with no buffer of its own, and a whole number's digits are written two at a time, by `str()` and `print` too.

In instructions for one turn of a loop, against CPython 3.15's:

| operation | before | now | CPython |
|---|---|---|---|
| `"k{i}"` | 797 | 272 | 1,224 |
| `"item {i}"` (a result of more than 10 bytes) | 801 | 430 | 1,248 |
| `"{i},{i}"` | 1,150 | 568 | 2,187 |
| `str(i)` | 600 | 289 | 666 |

Over the 54 cases of the core language that run on one thread, Lube now runs about 0.7 times the instructions it did (geometric mean; 0.68 and 0.74 in two runs, the smallest cases varying from one to the next): `split` 0.07, a list's slice 0.09, `x in xs` 0.10, `replace` 0.45, interpolation 0.48, `in` on two strs 0.58, filling a map with str keys 0.85. Python/Lube by instructions went from 1.86 to between 2.5 and 2.7, and Lube does less work than CPython in 52 of the 54 (42 before); the two left are `map` and `filter` with a function. The table of areas above is by time and was not measured again.

`tests/text/` holds strs of every length around 10 bytes, made every way and meeting each other in every operation, with a plugin and a host program reading them through the C API (`tests/plugins/texts.c`): their expected output was printed by the interpreter before any of this.

Where Python is still faster, the cause is known:

- **`map` and `filter` with a function** (0.6–0.8×): each call of it enters the VM anew, where a Python comprehension runs in place. A loop that pushes is as fast as Python's.
- **Methods that change `this`:** 0.6–0.9×.
- **Calls that make an object each time:** `math.isclose(a, b, {rel_tol: ...})` builds its options, and each `cmath` result is a new Complex (0.4–0.65×). `math.comb` of large numbers and `math.dist` of long lists (0.3–0.6×) read their arguments one by one.
- **`nn` on small batches:** GELU on a 64×1024 batch (0.4×: its float32 kernel does without fused multiply-adds, so that every system gives the same bits) and softmax (0.6×, from 0.1×); on big ones Lube is as fast or faster. Loading a big state dict (0.2×): PyTorch's safetensors maps the file, where Lube reads it.
- **`llm`:** reading a prompt (0.55× llama.cpp's for 128 tokens through SmolLM2, timed one after the other: the table's cases were timed while llama.cpp's threads had other work to wait for), because Lube promises the same logits on every system and for a prompt read at once or a token at a time, which rules out llama.cpp's reordered matrix kernels for batches.
- **Starting an isolate** (0.2× a Python thread): each one is a fresh interpreter that runs the program's declarations again; a pool of them (`parallel_map`) is 3–5 times as fast as Python's.
- **`from_bytes`:** NumPy's `frombuffer` does not copy, and Lube's Array owns its memory.

---

## Against Rust (`rustc -C opt-level=3`)

`bench/vs_rust/run.py` compiles ten identical workloads in Lube (`--build --native` and `--build --native --fast`) and Rust (`rustc -C opt-level=3`), verifying identical stdout on every run. On Apple M5 (`arm64`, 7 trials), `--native --fast` achieves a **`0.7x` geometric mean** (`1.43x` faster overall) against `rustc -O3` (`0.8x` with full `2^53` overflow and `-0.0` exactness checks in `--native`) while using **less resident memory than Rust on 8 of 10** (`1.4 MB` vs `1.5 MB` baseline, `16–32 KB` demand-paged Mach-O `__DATA` BSS, `48.8 KB` pure-native Mach-O vs `335 KB` stripped Rust):

| benchmark | Lube (`--native --fast`) | Rust (`-C opt-level=3`) | Lube / Rust | Lube mem | Rust mem | output |
|---|---:|---:|---:|---:|---:|---|
| `maps` | 26.3 ms | 85.7 ms | **0.3x** | **30.2 MB** | 75.5 MB | same |
| `trees` | 16.1 ms | 33.6 ms | **0.5x** | 2.9 MB | 2.1 MB | same |
| `strings` | 9.1 ms | 15.1 ms | **0.6x** | **16.2 MB** | 21.0 MB | same |
| `loop` | 6.5 ms | 9.5 ms | **0.7x** | **1.4 MB** | 1.5 MB | same |
| `fib` | 11.1 ms | 13.2 ms | **0.8x** | **1.4 MB** | 1.5 MB | same |
| `sieve` | 7.1 ms | 9.2 ms | **0.8x** | **6.2 MB** | 6.3 MB | same |
| `sort` | 11.7 ms | 14.6 ms | **0.8x** | 34.3 MB | 19.0 MB | same |
| `methods` | 1.9 ms | 2.2 ms | **0.9x** | **1.4 MB** | 1.5 MB | same |
| `hello` | 1.2 ms | 1.2 ms | **1.0x** | **1.4 MB** | 1.5 MB | same |
| `nbody` | 5.7 ms | 4.7 ms | 1.2x *(56.1M vs 71.4M instrs)* | **1.4 MB** | 1.5 MB | same |
| **geo. mean** | | | **0.7x** | | | |

With full `2^53` overflow and `-0.0` exactness checks preserved (`lube --build --native`), Lube achieves a **`0.8x` geometric mean** against `rustc -C opt-level=3` (`maps` `0.3x`, `trees` `0.5x`, `strings` `0.6x`, `loop` `0.7x`, `sieve` `0.8x`, `sort` `0.8x`, `fib` `1.0x`).

### Heavy Large-Application Suite (`bench/large_app`)

`bench/large_app/run.py` tests five multi-subsystem large-application workloads (7 trials per binary on Apple M5, byte-for-byte verified stdout) against `rustc 1.99.0 -C opt-level=3 -C target-cpu=native` and Cargo `lto = "fat"` (`codegen-units = 1`, `panic = "abort"`):

| Workload | Scale & Architecture | Clean Build (L / R) | Best Wall (L / R) | CPU Cycles (L / R) | Peak RSS (L / R) | Parity |
|---|---|---:|---:|---:|---:|---|
| **01 OrderBook & Risk** | 2,048 accounts, 512 levels, **4,000,000 orders** across 5 borrow/`&` layers + 10 CoW audits | 608 / 514 ms | **12.7** / 13.6 ms (**1.07x**) | **52.0M** / 55.8M (**-6.8%**) | **2.7** / 1.7 MB | same |
| **02a ECS + Graph + AST (Arena)** | 16K spatial ECS (150 ticks) + 131K cyclic graph (200K rewirings) + 131K SSA IR (8 passes), `[0]*N` pools | 262 / 128 ms | **69.3** / 80.7 ms (**1.16x**) | **291.1M** / 340.5M (**-14.5%**, **-9.2% instrs**) | **7.2** / 11.1 MB (**-35%**) | same |
| **02b ECS + Graph + AST (OOP)** | Same 3 subsystems built as **315,392 dynamic VM `class` instances** mutated via `&` | 252 / 128 ms | 104.7 / 80.7 ms (`1.30x`) | 454.5M / 340.5M | **55.4** / 11.1 MB | same |
| **03 OLTP DB & Tail Latency** | **250,000 string keys** + 8,192 shards, **800,000 mixed ops** (**100% Pure VM** vs `rustc -O3` `HashMap`) | 382 / 217 ms | 144.5 / 112.1 ms (`1.29x`) | 624.4M / 475.6M (**< `-O3` instrs**, `p99 = 48.3 µs`) | 23.7 / 23.2 MB (`1.02x`) | same |
| **04a 8-Core vs `Arc<RwLock>`** | 8 OS threads, **400K contended R/W** + **32M telemetry events** (`0` `unsafe`) | 335 / 185 ms | **15.8** / 35.6 ms (**2.25x**) | **342.5M** / 666.1M (**-48.6%**) | **8.2** / 2.2 MB | same |
| **04b 8-Core vs `AtomicI64`** | Same 8-thread workload vs lock-free Safe Rust `Arc<Vec<AtomicI64>>` | 335 / 185 ms | 15.8 / 15.6 ms (`1.01x`) | 342.5M / 341.5M (`1.003x`) | **8.2** / 2.3 MB | same |
| **05a 6-Pkg vs Cargo `--release`** | **6 packages/crates**, 4,096 nodes × 1,500 steps (`> 24.5M` cross-package calls) | **255** / 327 ms (**1.28x**) | **59.2** / 127.0 ms (**2.15x**) | **254.7M** / 546.0M (**-53.4%**) | **2.9** / 1.7 MB | same |
| **05b 6-Pkg vs Cargo Fat-LTO** | Same 6-package app vs Cargo `lto = "fat"`, `codegen-units = 1`, `-C target-cpu=native` | **255** / 1,424 ms (**5.59x**) | **59.2** / 127.4 ms (**2.15x**) | **254.7M** / 552.9M (**-53.9%**) | **2.9** / 1.6 MB | same |

See `bench/large_app/REPORT.md` for the full claim-by-claim methodology and tail-latency histograms.

---

## Against Blood `0.0.23` (LLVM) & Kova `0.2.0`

Measured on Apple Silicon (`Darwin arm64`, 10 CPU cores) across 9 byte-for-byte verified workloads (`hello` startup + 8 compute and data-structure workloads) comparing **Lube `0.1.2`**, **Blood `0.0.23`** (`--dev` direct native / `--release` LLVM backend), and **Kova `0.2.0`** (custom native non-LLVM backend):

### Compile Speed, Startup & Footprint

| Metric | Lube `0.1.2` | Blood `0.0.23` | Kova `0.2.0` |
|---|---:|---:|---:|
| Cold Dev Compile (geo. mean, empty cache) | **2.21 ms** (`2.0–2.7 ms`) | 476.8 ms (`448–555 ms`) | 5.79 ms (`4.9–7.2 ms`) |
| Dev Compiler Peak RSS | **2.46 MB** | 291.0 MB | 16.0 MB |
| Cold Release Compile (geo. mean, empty cache) | 67.3 ms (`--native`) / 67.9 ms (`--fast`) | 522.4 ms (`--release` LLVM) | **6.97 ms** (`--release`) |
| Release Compiler Peak RSS | 49.0 MB | 291.0 MB | **16.8 MB** |
| Warm Startup (`hello`, best / median of 15) | **1.63 / 1.74 ms** (Interp) · 1.99 / 2.42 ms (`--native`) | 2.01 / 2.47 ms (`--release`) | 2.02 / 2.69 ms (`--release`) |
| Standalone `hello` Binary & Peak RSS | **48.8 KB** (`1.38 MB`, `--fast`) · 272.7 KB (`--native`) | 133.0 KB (`1.39 MB`, `--release`) · 4,888.6 KB (`--dev`) | 149.5 KB (`1.48 MB`, `--release`) |
| Built-in Stateful Hot Reload | **Yes (`lube --hot`)** | No | No |

### Runtime Execution & Peak Memory (Best of 5 Runs, Identical `stdout`)

| Benchmark | Lube (Interp) | Lube `--native` (checked) | Lube `--native --fast` | Blood `--release` (LLVM) | Kova `--release` |
|---|---:|---:|---:|---:|---:|
| `fib(35)` | 731.45 ms (1.89 MB) | 14.03 ms (1.59 MB) | **12.18 ms** (**1.38 MB**) | 22.55 ms (1.44 MB) | 21.66 ms (1.53 MB) |
| `loop(30M)` | 387.55 ms (1.89 MB) | **7.78 ms** (1.59 MB) | **7.78 ms** (**1.38 MB**) | 15.16 ms (1.42 MB) | 15.91 ms (1.53 MB) |
| `sieve(5M)` | 266.14 ms (78.2 MB) | 8.89 ms (6.41 MB) | **8.68 ms** (**6.19 MB**) | 11.62 ms (6.23 MB) | 10.70 ms (6.28 MB) |
| `matmul(250)` | 288.14 ms (4.92 MB) | 5.32 ms (3.08 MB) | 5.24 ms (**2.83 MB**) | **5.10 ms** (2.91 MB) | 10.56 ms (2.94 MB) |
| `nbody(200k)` | 387.13 ms (2.17 MB) | 8.62 ms (1.64 MB) | 8.69 ms (**1.36 MB**) | **8.02 ms** (1.47 MB) | 9.30 ms (1.53 MB) |
| `sort(1M)` | 24.28 ms (34.6 MB) | **13.99 ms** (41.94 MB) | 14.50 ms (41.94 MB) | 44.89 ms (24.03 MB) | 26.80 ms (**13.45 MB**) |
| `maps(500k)` | 32.16 ms (30.6 MB) | 32.22 ms (30.22 MB) | 32.31 ms (30.23 MB) | **26.07 ms** (40.53 MB) | 35.91 ms (**26.58 MB**) |
| `strings(300k)` | 10.51 ms (16.55 MB) | **10.40 ms** (**16.23 MB**) | 10.91 ms (**16.23 MB**) | 11.32 ms (19.08 MB) | 12.15 ms (21.83 MB) |
| **Geo. mean (8)** | 127.32 ms (9.22 MB) | **10.96 ms** (6.00 MB) | **10.85 ms** (5.57 MB) | 14.68 ms (5.63 MB) | 15.97 ms (**5.18 MB**) |

Both `Lube --native --fast` (`10.85 ms` geo mean, **`1.35x` faster** than Blood LLVM and **`1.47x` faster** than Kova `--release`) and checked `Lube --native` (`10.96 ms` geo mean) sweep Kova `0.2.0` 8-for-8 and beat Blood `0.0.23`'s LLVM `--release` backend overall — while even uncompiled `lube` (`0 ms` compile step) beats compiled Blood LLVM on `strings(300k)` (`10.51 ms` vs `11.32 ms`) and `sort(1M)` (`24.28 ms` vs `44.89 ms`).
