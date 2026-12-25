<div align="center">

# Lube

**A fast, general-purpose and systems programming language written from scratch in pure C99.**

*No garbage collector · No borrow checker · No null · Zero external dependencies*

<p>
  <img src="https://img.shields.io/badge/Written%20in-Pure%20C99-00599C?style=for-the-badge&logo=c&logoColor=white" alt="Pure C99" />
  <img src="https://img.shields.io/badge/Memory-No%20GC%20%C2%B7%20No%20Lifetimes-10B981?style=for-the-badge" alt="No GC, No Lifetimes" />
  <img src="https://img.shields.io/badge/Native%20Speed-~1.05x%20Rust-F59E0B?style=for-the-badge" alt="~1.05x Rust" />
  <img src="https://img.shields.io/badge/Systems-unsafe%20%2B%20FFI%20%2B%20Atomics-EF4444?style=for-the-badge" alt="Systems Programming" />
  <img src="https://img.shields.io/badge/Plugins-17%20Built--in-8B5CF6?style=for-the-badge" alt="17 Built-in Plugins" />
  <img src="https://img.shields.io/badge/Dependencies-Zero-06B6D4?style=for-the-badge" alt="Zero Dependencies" />
</p>

<p>
  <img src="https://img.shields.io/badge/Linux-FCC624?style=flat-square&logo=linux&logoColor=black" alt="Linux" />
  <img src="https://img.shields.io/badge/macOS-111827?style=flat-square&logo=apple&logoColor=white" alt="macOS" />
  <img src="https://img.shields.io/badge/Windows-0078D6?style=flat-square&logo=windows&logoColor=white" alt="Windows" />
  <img src="https://img.shields.io/badge/Android-3DDC84?style=flat-square&logo=android&logoColor=black" alt="Android" />
  <img src="https://img.shields.io/badge/iOS-000000?style=flat-square&logo=ios&logoColor=white" alt="iOS" />
  <img src="https://img.shields.io/badge/Sanitizers-ASan%20%C2%B7%20UBSan%20%C2%B7%20TSan%20Clean-22C55E?style=flat-square" alt="Sanitizers Clean" />
  <a href="https://github.com/lubelang/lube-editors"><img src="https://img.shields.io/badge/VS%20Code-lube--editors-007ACC?style=flat-square&logo=visualstudiocode&logoColor=white" alt="VS Code Extension" /></a>
</p>

[Language Guide](docs/language.md) · [Systems Programming](docs/systems.md) · [Native & Tooling](docs/native-and-tooling.md) · [Plugins](docs/plugins.md) · [Stdlib](docs/stdlib.md) · [Embedding & Mobile](docs/embedding-and-mobile.md) · [Benchmarks](docs/architecture-and-testing.md)

</div>

---

Lube gives you the ergonomics of a modern high-level language—no semicolons, string interpolation, closures, classes, a `|` pipe operator, UFCS method calls, reactivity (`on`), and live web components—while scaling cleanly to **standalone native executables** (`--build --native`) and **low-level systems programming** (`unsafe`, raw memory, C FFI, OS/POSIX primitives, and shared-memory concurrency).

Every value has **deterministic value semantics** with copy-on-write and short-string optimization: there are no reference cycles, no GC pauses, no lifetimes, and memory is freed the exact instant its owner lets go.

---

## Why Lube?

| Pillar | What you get |
|---|---|
| ![Memory](https://img.shields.io/badge/MEMORY-No%20GC%20%C2%B7%20CoW-10B981?style=flat-square) | Deterministic single-owner value semantics with copy-on-write, inline short strings (≤ 10 B), and immediate deallocation—no pauses, no cycles, no borrow checker. |
| ![Safety](https://img.shields.io/badge/SAFETY-Safe%20by%20Default-3B82F6?style=flat-square) | No `null`, bounds-checked indexing, overflow-checked `int8..uint64` math, and explicit `unsafe { ... }` blocks for raw pointers, arenas, C structs, and FFI. |
| ![Native](https://img.shields.io/badge/NATIVE-~1.05x%20Rust-F59E0B?style=flat-square) | Run instantly as a script, bundle standalone binaries with `--build`, shrink to ~142 KB with `--small`, or compile hot numeric, record, and sized-integer functions with `--native`. |
| ![Concurrency](https://img.shields.io/badge/CONCURRENCY-Multi--Core-EC4899?style=flat-square) | Isolated threads + channels with automatic deadlock detection, plus lock-free atomics, mutexes, rwlocks, barriers, and zero-copy `SharedBuf`/`Mmap`. |
| ![Plugins](https://img.shields.io/badge/BATTERIES-17%20C%20Plugins-8B5CF6?style=flat-square) | Files, TCP/UDP sockets, 2D graphics & gamepads, audio, NumPy-style `array`, PyTorch-style `nn`, scikit-learn-style `learn`, GGUF `llm`, live `web`, and `mem`/`ffi`/`sys`/`sync`. |
| ![Portable](https://img.shields.io/badge/PORTABLE-Pure%20C99-06B6D4?style=flat-square) | Zero third-party dependencies. Builds in seconds with `cc` on Linux, macOS, Windows, Android, and iOS—and embeds cleanly into C and C++. |

---

## A Taste of Lube

### Smooth, safe, and expressive

![Value Semantics](https://img.shields.io/badge/Value%20Semantics-10B981?style=flat-square) ![Pipes](https://img.shields.io/badge/Pipe%20Operator-3B82F6?style=flat-square) ![Copy on Write](https://img.shields.io/badge/Copy--on--Write-6366F1?style=flat-square) ![No Null](https://img.shields.io/badge/No%20Null-0EA5E9?style=flat-square)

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

![Native Codegen](https://img.shields.io/badge/----build%20----native-F59E0B?style=flat-square) ![Unsafe](https://img.shields.io/badge/unsafe%20%7B%20...%20%7D-EF4444?style=flat-square) ![C Structs](https://img.shields.io/badge/mem.Struct-DC2626?style=flat-square) ![C FFI](https://img.shields.io/badge/ffi.open-F97316?style=flat-square) ![Atomics](https://img.shields.io/badge/sync.AtomicInt-EC4899?style=flat-square)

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

### Batteries included: Money, Arrays, Neural Nets, LLMs & Web

![Money](https://img.shields.io/badge/Exact%20Money-10B981?style=flat-square) ![Array](https://img.shields.io/badge/array%20%28NumPy%29-8B5CF6?style=flat-square) ![NN](https://img.shields.io/badge/nn%20%28PyTorch%29-A855F7?style=flat-square) ![LLM](https://img.shields.io/badge/llm%20%28GGUF%29-EC4899?style=flat-square) ![Web](https://img.shields.io/badge/web%20%28Live%20WS%29-06B6D4?style=flat-square)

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

## 17 Built-in Plugins

| Category | Plugins |
|---|---|
| **Systems & Concurrency** | [![mem](https://img.shields.io/badge/mem-Ptr%20%C2%B7%20Arena%20%C2%B7%20Struct-EF4444?style=flat-square)](docs/systems.md) [![ffi](https://img.shields.io/badge/ffi-dlopen%20%C2%B7%20C%20ABI-F97316?style=flat-square)](docs/systems.md) [![sys](https://img.shields.io/badge/sys-POSIX%20%C2%B7%20Proc%20%C2%B7%20Mmap-EA580C?style=flat-square)](docs/systems.md) [![sync](https://img.shields.io/badge/sync-Atomics%20%C2%B7%20Locks-EC4899?style=flat-square)](docs/systems.md) |
| **I/O, Media & Web** | [![fs](https://img.shields.io/badge/fs-Files%20%26%20Dirs-3B82F6?style=flat-square)](docs/plugins.md#files-and-folders-fs) [![net](https://img.shields.io/badge/net-TCP%20%C2%B7%20UDP-2563EB?style=flat-square)](docs/plugins.md#sockets-net) [![audio](https://img.shields.io/badge/audio-WAV%20Mixer-0EA5E9?style=flat-square)](docs/plugins.md#sound-audio) [![gfx](https://img.shields.io/badge/gfx-2D%20%C2%B7%20PNG%20%C2%B7%20Gamepad-06B6D4?style=flat-square)](docs/plugins.md#graphics-gfx) [![web](https://img.shields.io/badge/web-Live%20Components-14B8A6?style=flat-square)](docs/plugins.md#web-pages-web) |
| **Math & Statistics** | [![math](https://img.shields.io/badge/math-Python%203.15-10B981?style=flat-square)](docs/plugins.md#maths-math-and-cmath) [![cmath](https://img.shields.io/badge/cmath-Complex-059669?style=flat-square)](docs/plugins.md#maths-math-and-cmath) [![statistics](https://img.shields.io/badge/statistics-Exact%20%C2%B7%20KDE-16A34A?style=flat-square)](docs/plugins.md#statistics-and-random-numbers-statistics-and-random) [![random](https://img.shields.io/badge/random-MT19937-22C55E?style=flat-square)](docs/plugins.md#statistics-and-random-numbers-statistics-and-random) |
| **Scientific & AI** | [![array](https://img.shields.io/badge/array-NumPy%20%2B%20BLAS-8B5CF6?style=flat-square)](docs/plugins.md#arrays-array) [![nn](https://img.shields.io/badge/nn-Autograd%20%2B%20PyTorch-7C3AED?style=flat-square)](docs/plugins.md#neural-networks-nn) [![learn](https://img.shields.io/badge/learn-scikit--learn-9333EA?style=flat-square)](docs/plugins.md#machine-learning-learn) [![llm](https://img.shields.io/badge/llm-GGUF%20Inference-A855F7?style=flat-square)](docs/plugins.md#language-models-llm) |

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

```sh
make check                                  # AddressSanitizer + UBSan + leak check
make tsan                                   # ThreadSanitizer (zero data races)
make coverage                               # line/function coverage (100% check)
make pgo                                    # profile-guided optimization (+5–15% VM speed)
```

> [!TIP]
> Add `--native` and `--small` together (`./lube --build --small --native --fast app.lube`) for compact standalone binaries that keep full machine-code speed on hot loops and statically embed only the plugins you import.

---

## Performance & Safety at a Glance

| Benchmark / Check | Result | Details |
|---|---|---|
| **vs. Rust** (`bench/vs_rust`, 10 tests) | ![1.2x](https://img.shields.io/badge/----native-1.2x%20Rust-F59E0B?style=flat-square) ![1.05x](https://img.shields.io/badge/----fast-1.05x%20Rust-10B981?style=flat-square) | Geometric mean across `fib`, `loop`, `sieve`, `nbody`, `methods`, `trees`, `sort`, `maps`, `strings`, `collatz` |
| **vs. Python** (1,100 cases & 1-hr soak) | ![2.1x](https://img.shields.io/badge/1%2C100%20cases-2.1x%20faster-3B82F6?style=flat-square) ![9.5x](https://img.shields.io/badge/1--hr%20soak-9.5x%20faster-8B5CF6?style=flat-square) | Core language, `Money`, `array` vs NumPy, `nn` vs PyTorch, `learn` vs scikit-learn, `llm` vs llama.cpp, isolates |
| **Minimal binary** (`--build --small`) | ![142 KB](https://img.shields.io/badge/hello.lube-142%20KB-06B6D4?style=flat-square) ![8x](https://img.shields.io/badge/startup-8x%20faster-0EA5E9?style=flat-square) | Tree-shaken, precompiled bytecode; ~1.7 MB RAM on large multi-file programs (macOS arm64) |
| **Memory stability** (1-hr soak) | ![46 MB](https://img.shields.io/badge/peak%20footprint-46%20MB-10B981?style=flat-square) ![0 leaks](https://img.shields.io/badge/leaks-0-22C55E?style=flat-square) | 7,019 rounds with identical checksums; zero leaks under macOS `leaks` and `-DLUBE_CHECK_LEAKS` |
| **Sanitizers** (`make check` & `make tsan`) | ![94/94](https://img.shields.io/badge/ASan%20%2B%20UBSan-94%2F94%20pass-22C55E?style=flat-square) ![TSan](https://img.shields.io/badge/TSan-0%20data%20races-10B981?style=flat-square) | Full suite verified under AddressSanitizer, UndefinedBehaviorSanitizer, leak detection, and ThreadSanitizer |

See [Architecture, Testing & Benchmarks](docs/architecture-and-testing.md) for the complete tables and methodology.

---

## Documentation

| Topic | Guide | What's inside |
|---|---|---|
| ![Core](https://img.shields.io/badge/CORE-3B82F6?style=flat-square) | **[Language Guide](docs/language.md)** | Memory model (value semantics, CoW, SSO), `imut`/`mut`, types, no `null`, sized integers, operators, functions, `#strict`, classes, reflection, reactivity (`on`), components, isolates & channels, `Bytes`, `Money`, errors, modules & packages. |
| ![Systems](https://img.shields.io/badge/SYSTEMS-EF4444?style=flat-square) | **[Systems Programming](docs/systems.md)** | Bitwise/wrapping/saturating/bit-cast operations, explicit `unsafe { ... }` blocks, `mem` (`Ptr`, `Buffer`, `Slice`, `Arena`, `Struct`), `ffi` (`dlopen`/`dlsym`), `sys` (processes, fds, pipes, `poll`, shareable `Mmap`, signals), and `sync` (atomics, locks, `CondVar`, `WaitGroup`, `Barrier`, `SharedBuf`). |
| ![Tooling](https://img.shields.io/badge/TOOLING-F59E0B?style=flat-square) | **[Building, Native Code & Tooling](docs/native-and-tooling.md)** | All `make` targets, CLI flags, standalone `--build`, `--native` & `--native --fast` compilation rules, `--small` tree-shaking, `--hot` live reload, and the `--debug` terminal debugger. |
| ![Plugins](https://img.shields.io/badge/PLUGINS-8B5CF6?style=flat-square) | **[Built-in Plugins & Authoring](docs/plugins.md)** | Complete guides to `fs`, `net`, `audio`, `gfx`, `math`, `cmath`, `statistics`, `random`, `array`, `nn`, `learn`, `llm`, and `web` (live WebSocket components & security policy), plus writing C plugins (`lube_plugin.h`, API v1–v4). |
| ![Reference](https://img.shields.io/badge/REF-06B6D4?style=flat-square) | **[Standard Library Reference](docs/stdlib.md)** | Complete quick-reference table of every core global, method, and plugin symbol. |
| ![Embed](https://img.shields.io/badge/EMBED-10B981?style=flat-square) | **[Embedding & Mobile](docs/embedding-and-mobile.md)** | Embedding Lube inside C (`lube_embed.h`), C++ (`lube_embed.hpp`), custom graphics hosts (`lube_gfx.h`), and Android / iOS app templates (`mobile/`). |
| ![Internals](https://img.shields.io/badge/INTERNALS-6366F1?style=flat-square) | **[Architecture, Testing & Benchmarks](docs/architecture-and-testing.md)** | Bytecode compiler & dual-tier VM internals, C source map, CI matrix, 1-hour soak report, and full Python/Rust benchmark breakdowns. |

---

## Editor Support

Official VS Code support lives in **[lubelang/lube-editors](https://github.com/lubelang/lube-editors)** (`vscode/`):

![Syntax](https://img.shields.io/badge/TextMate%20Grammar-007ACC?style=flat-square) ![Diagnostics](https://img.shields.io/badge/Live%20lube%20----check-10B981?style=flat-square) ![IntelliSense](https://img.shields.io/badge/Hover%20%C2%B7%20Complete%20%C2%B7%20Signatures-8B5CF6?style=flat-square) ![Debugger](https://img.shields.io/badge/lube%20----debug%20Breakpoints-F59E0B?style=flat-square)

- TextMate syntax highlighting for `.lube` files and Markdown ` ```lube ` blocks
- Live diagnostics via `lube --check` as you type (never executes your code)
- Hover docs, autocomplete, signature help, Go to Definition, outline, snippets, tasks, REPL, and `lube --debug` breakpoint integration for all 147 built-ins and all 17 plugins
