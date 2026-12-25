<div align="center">

# Lube

**A fast, general-purpose and systems programming language written from scratch in pure C99.**

*No garbage collector · No borrow checker · No null · Zero external dependencies*

[Language Guide](docs/language.md) · [Systems Programming](docs/systems.md) · [Native & Tooling](docs/native-and-tooling.md) · [Plugins](docs/plugins.md) · [Stdlib](docs/stdlib.md) · [Embedding & Mobile](docs/embedding-and-mobile.md) · [VS Code](https://github.com/lubelang/lube-editors)

</div>

---

Lube gives you the ergonomics of a high-level language—no semicolons, string interpolation, closures, classes, a `|` pipe operator, UFCS method calls, reactivity (`on`), and live web components—while scaling cleanly to **standalone native executables** (`--build --native`) and **low-level systems programming** (`unsafe`, raw memory, C FFI, OS/POSIX primitives, and shared-memory concurrency).

Every value has **deterministic value semantics** with copy-on-write and short-string optimization: there are no reference cycles, no GC pauses, no lifetimes, and memory is freed the exact instant its owner lets go.

---

## Why Lube?

| | |
|---|---|
| **No GC, no lifetimes** | Deterministic single-owner value semantics with copy-on-write, inline short strings (≤ 10 B), and immediate deterministic deallocation. |
| **Safe by default, systems when needed** | No `null`, bounds-checked indexing, overflow-checked `int8..uint64` arithmetic, and explicit `unsafe { ... }` blocks for raw pointers, arenas, C structs, and FFI. |
| **Scripts to native machine code** | Run immediately as a script, pack standalone binaries with `--build`, shrink to ~142 KB with `--small`, or compile hot numeric, record, and sized-integer functions with `--native` (`~1.05×` Rust). |
| **True multi-core concurrency** | Isolated threads + channels with automatic deadlock detection, plus lock-free atomics, mutexes, rwlocks, barriers, and zero-copy `SharedBuf`/`Mmap`. |
| **17 built-in C plugins** | Files, TCP/UDP sockets, 2D graphics & gamepads, audio, NumPy-style `array`, PyTorch-style `nn`, scikit-learn-style `learn`, GGUF `llm`, live `web` apps, and `mem` / `ffi` / `sys` / `sync`. |
| **Pure C99, builds anywhere** | Zero third-party dependencies. Builds in seconds with `cc` on Linux, macOS, Windows, Android, and iOS—and embeds cleanly into C and C++. |

---

## A Taste of Lube

### Smooth, safe, and expressive

```lube
imut words = "the quick brown fox jumps over the lazy dog".split()

imut longest = words
  | filter(fn(w) => len(w) > 3)
  | map(fn(w) => w.upper())
  | sort()

print("long words: {longest.join(", ")}")   // long words: BROWN, JUMPS, LAZY, OVER, QUICK

mut a = [1, 2, 3]
mut b = a                                   // cheap copy-on-write; no aliasing surprises
b.push(4)
print(a, b)                                 // [1, 2, 3] [1, 2, 3, 4]
```

### Compiled native & low-level systems

```lube
import mem
import ffi
import sync

// Compiled to direct machine instructions with `lube --build --native`
fn fnv1a(data: Bytes): uint64 {
  mut h = uint64("14695981039346656037")
  for i in 0..len(data) {
    h = (h ^ uint64(data[i])).wrapping_mul(uint64("1099511628211"))
  }
  return h
}

// C-compatible struct layout & explicit unsafe raw memory / C FFI
imut Point = mem.Struct([["x", "i32"], ["y", "i32"], ["tag", "u8"]])
imut buf = mem.Buffer(Point.size)
mut view = Point.view(buf)
view["x"] = int32(10); view["y"] = int32(-20); view["tag"] = uint8(7)

imut libc = unsafe { ffi.open() }
imut c_abs = unsafe { libc.fn("abs", "i32", ["i32"]) }
print(unsafe { c_abs.call(-42) })           // 42

// Shared-memory lock-free concurrency across isolates
fn bump(counter, wg) {
  for i in 0..1000 { counter.add(1) }
  wg.done()
}
imut counter = sync.AtomicInt(0)
imut wg = sync.WaitGroup(2)
imut t1 = spawn(bump, counter, wg)
imut t2 = spawn(bump, counter, wg)
wg.wait(); t1.join(); t2.join()
print(counter.load())                       // 2000
```

### Batteries included: exact Money, Arrays, Neural Nets, LLMs & Web

```lube
print(m(0.1) + m(0.2) == m(0.3))            // true — exact 64-bit decimal money ($0.30)
print(m(100).split(3))                      // [$33.34, $33.33, $33.33]

import array as np
imut a = np.array([[4, 1], [2, 3]])
print(np.solve(a, [1, 2]))                  // [0.1, 0.6] (uses Accelerate / OpenBLAS when present)

import llm
imut model = llm.load("stories15M-q8_0.gguf")
print(model.generate("Once upon a time", {max_tokens: 20, temperature: 0}))
```

---

## Quick Start

Needs only a C99 compiler (`cc` / `gcc` / `clang`) and `make`:

```sh
git clone https://github.com/lubelang/lube.git
cd lube
make                                        # builds ./lube, liblube.a, and plugins/*
make test                                   # runs the full test suite (94 tests)
```

Run scripts, build standalone native binaries, hot-reload, or debug:

```sh
./lube                                      # interactive REPL
./lube examples/hello.lube                  # run a script
./lube -e 'print(2 ** 10)'                  # run a snippet
./lube --check app.lube                     # syntax & static check without running
./lube --hot app.lube                       # live hot reload on save
./lube --debug app.lube                     # interactive terminal debugger
./lube --build app.lube -o app              # standalone executable
./lube --build --native --fast app.lube     # machine-code compiled executable
./lube --build --small app.lube             # tree-shaken minimal binary (~142 KB)
```

Verification targets:

```sh
make check                                  # AddressSanitizer + UBSan + leak check
make tsan                                   # ThreadSanitizer (zero data races)
make coverage                               # line/function coverage (100% check)
make pgo                                    # profile-guided optimization (+5–15% VM speed)
```

---

## Performance & Safety at a Glance

| Metric | Result | Details |
|---|---|---|
| **vs. Rust (`bench/vs_rust`, 10 benchmarks)** | **1.2×** (`--native`), **1.05×** (`--native --fast`) | Geometric mean across `fib`, `loop`, `sieve`, `nbody`, `methods`, `trees`, `sort`, `maps`, `strings`, `collatz` |
| **vs. Python (1,100 cases & 1-hr soak)** | **2.1×** (1,100 cases), **9.5×** (1-hr soak) | Covers core language, `Money`, `array` vs NumPy, `nn` vs PyTorch, `learn` vs scikit-learn, `llm` vs llama.cpp, isolates |
| **Minimal binary (`--build --small`)** | **142 KB** (`hello.lube`, macOS arm64) | Tree-shaken, precompiled bytecode; ~1.7 MB RAM, 8× faster startup on large projects |
| **Memory stability (1-hr soak)** | **46 MB peak footprint, 0 leaks** | 7,019 rounds with identical checksums; zero leaks verified by macOS `leaks` and `-DLUBE_CHECK_LEAKS` |
| **Sanitizers** | **0 errors, 0 races, 0 leaks** | Full suite passes `make check` (ASan + UBSan + leak detection) and `make tsan` (ThreadSanitizer) |

See [Architecture, Testing & Benchmarks](docs/architecture-and-testing.md) for the full tables and methodology.

---

## Documentation

| Guide | What's inside |
|---|---|
| **[Language Guide](docs/language.md)** | Memory model (value semantics, CoW, SSO), `imut`/`mut`, types, no `null`, sized integers, operators, functions, `#strict`, classes, reflection, reactivity (`on`), components, isolates & channels, `Bytes`, `Money`, errors, modules & packages. |
| **[Systems Programming](docs/systems.md)** | Bitwise/wrapping/saturating/bit-cast operations, explicit `unsafe { ... }` blocks, `mem` (`Ptr`, `Buffer`, `Slice`, `Arena`, `Struct`), `ffi` (`dlopen`/`dlsym`), `sys` (processes, fds, pipes, `poll`, shareable `Mmap`, signals), and `sync` (atomics, locks, `CondVar`, `WaitGroup`, `Barrier`, `SharedBuf`). |
| **[Building, Native Code & Tooling](docs/native-and-tooling.md)** | All `make` targets, CLI flags, standalone `--build`, `--native` & `--native --fast` compilation rules, `--small` tree-shaking, `--hot` live reload, and the `--debug` terminal debugger. |
| **[Built-in Plugins & Authoring](docs/plugins.md)** | Complete guides to `fs`, `net`, `audio`, `gfx` (with game controllers), `math`, `cmath`, `statistics`, `random`, `array`, `nn`, `learn`, `llm`, and `web` (live WebSocket components & security policy), plus writing C plugins (`lube_plugin.h`, API v1–v4). |
| **[Standard Library Reference](docs/stdlib.md)** | Complete quick-reference table of every core global, method, and plugin symbol. |
| **[Embedding & Mobile](docs/embedding-and-mobile.md)** | Embedding Lube inside C (`lube_embed.h`), C++ (`lube_embed.hpp`), custom graphics hosts (`lube_gfx.h`), and Android / iOS app templates (`mobile/`). |
| **[Architecture, Testing & Benchmarks](docs/architecture-and-testing.md)** | Bytecode compiler & dual-tier VM internals, C source map, CI matrix, 1-hour soak report, and full Python/Rust benchmark breakdowns. |

---

## Editor Support

Official VS Code support lives in **[lubelang/lube-editors](https://github.com/lubelang/lube-editors)** (`vscode/`):

- TextMate syntax highlighting for `.lube` files and Markdown ` ```lube ` blocks
- Live diagnostics via `lube --check` as you type (never executes your code)
- Hover docs, autocomplete, signature help, Go to Definition, outline, snippets, tasks, REPL, and `lube --debug` breakpoint integration for all built-ins and all 17 plugins
