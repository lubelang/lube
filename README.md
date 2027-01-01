<div align="center">

# Lube

**A general-purpose and systems programming language written from scratch that lets you code in script with hot reload you can keep coding while keeping your application state.**

*No garbage collector · No borrow checker · No null · Zero external dependencies*

<p>
  <img src="https://img.shields.io/badge/Language-Pure%20C99-1D4ED8?style=for-the-badge&labelColor=1E293B&logo=c&logoColor=white" alt="Pure C99" />&nbsp;
  <img src="https://img.shields.io/badge/Memory-No%20GC-047857?style=for-the-badge&labelColor=1E293B" alt="No GC" />&nbsp;
  <img src="https://img.shields.io/badge/Native-0.6x%20Rust%20(10%2F10)-047857?style=for-the-badge&labelColor=1E293B" alt="0.6x Rust (10/10 faster)" />&nbsp;
  <img src="https://img.shields.io/badge/Systems-unsafe%20%2B%20FFI-B91C1C?style=for-the-badge&labelColor=1E293B" alt="Systems + FFI" />&nbsp;
  <img src="https://img.shields.io/badge/Plugins-19%20Built--in-6D28D9?style=for-the-badge&labelColor=1E293B" alt="19 Built-in Plugins" />
</p>

<p>
  <img src="https://img.shields.io/badge/Linux-334155?style=flat&logo=linux&logoColor=white" alt="Linux" />&nbsp;
  <img src="https://img.shields.io/badge/macOS-334155?style=flat&logo=apple&logoColor=white" alt="macOS" />&nbsp;
  <img src="https://img.shields.io/badge/Windows-1D4ED8?style=flat&logo=windows&logoColor=white" alt="Windows" />&nbsp;
  <img src="https://img.shields.io/badge/Android-15803D?style=flat&logo=android&logoColor=white" alt="Android" />&nbsp;
  <img src="https://img.shields.io/badge/iOS-334155?style=flat&logo=ios&logoColor=white" alt="iOS" />&nbsp;
  <img src="https://img.shields.io/badge/Sanitizers-ASan%20%2B%20UBSan%20%2B%20TSan-047857?style=flat&labelColor=1E293B" alt="Sanitizers Clean" />&nbsp;
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-4338CA?style=flat&labelColor=1E293B" alt="MIT License" /></a>&nbsp;
  <a href="https://github.com/lubelang/lube-editors"><img src="https://img.shields.io/badge/VS%20Code-lube--editors-1D4ED8?style=flat&labelColor=1E293B&logo=visualstudiocode&logoColor=white" alt="VS Code Extension" /></a>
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
| ![Memory](https://img.shields.io/badge/Memory-No%20GC-047857?style=flat&labelColor=1E293B) | Deterministic single-owner value semantics with copy-on-write, inline short strings (≤ 10 B), and immediate deallocation—no pauses, no cycles, no borrow checker. |
| ![Safety](https://img.shields.io/badge/Safety-No%20Null-1D4ED8?style=flat&labelColor=1E293B) | Bounds-checked indexing, overflow-checked `int8..uint64` math, and explicit `unsafe { ... }` blocks for raw pointers, arenas, C structs, and FFI. |
| ![Native](https://img.shields.io/badge/Native-0.6x%20Rust-047857?style=flat&labelColor=1E293B) | Run instantly as a script, bundle standalone binaries in ~2 ms with `--build`, shrink to ~49 KB (`--native --fast`) or ~142 KB (`--small`), and beat `rustc -O3` 10/10 (`0.6x` geo mean; `0.7x` checked `--native`). |
| ![Concurrency](https://img.shields.io/badge/Concurrency-Multi--Core-BE185D?style=flat&labelColor=1E293B) | Isolated threads + channels with automatic deadlock detection, plus lock-free atomics, mutexes, rwlocks, barriers, and zero-copy `SharedBuf`/`Mmap`. |
| ![Plugins](https://img.shields.io/badge/Batteries-19%20Plugins-6D28D9?style=flat&labelColor=1E293B) | Files, TCP/UDP sockets, 2D & 3D graphics + gamepads, audio, NumPy-style `array`, PyTorch-style `nn`, scikit-learn-style `learn`, GGUF `llm`, live `web`, `json`, and `mem`/`ffi`/`sys`/`sync`. |
| ![Portable](https://img.shields.io/badge/Portable-Pure%20C99-0E7490?style=flat&labelColor=1E293B) | Zero third-party dependencies. Builds in seconds with `cc` on Linux, macOS, Windows, Android, and iOS—and embeds cleanly into C and C++. |

---

## A Taste of Lube

### Smooth, safe, and expressive

![Value Semantics](https://img.shields.io/badge/Value%20Semantics-047857?style=flat) &nbsp;![Pipes](https://img.shields.io/badge/Pipe%20Operator-1D4ED8?style=flat) &nbsp;![Copy on Write](https://img.shields.io/badge/Copy--on--Write-4338CA?style=flat) &nbsp;![No Null](https://img.shields.io/badge/No%20Null-0E7490?style=flat)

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

![Native Codegen](https://img.shields.io/badge/----build%20----native-B45309?style=flat) &nbsp;![Unsafe](https://img.shields.io/badge/unsafe%20blocks-B91C1C?style=flat) &nbsp;![C Structs](https://img.shields.io/badge/mem.Struct-991B1B?style=flat) &nbsp;![C FFI](https://img.shields.io/badge/ffi.open-C2410C?style=flat) &nbsp;![Atomics](https://img.shields.io/badge/sync.AtomicInt-BE185D?style=flat)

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

![Money](https://img.shields.io/badge/Exact%20Money-047857?style=flat) &nbsp;![Array](https://img.shields.io/badge/array-NumPy-6D28D9?style=flat&labelColor=1E293B) &nbsp;![NN](https://img.shields.io/badge/nn-PyTorch-7E22CE?style=flat&labelColor=1E293B) &nbsp;![LLM](https://img.shields.io/badge/llm-GGUF-BE185D?style=flat&labelColor=1E293B) &nbsp;![Web](https://img.shields.io/badge/web-Live%20WS-0E7490?style=flat&labelColor=1E293B)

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

## 19 Built-in Plugins

| Category | Plugins |
|---|---|
| **Systems & Concurrency** | [![mem](https://img.shields.io/badge/mem-Raw%20Memory-B91C1C?style=flat&labelColor=1E293B)](docs/systems.md) &nbsp;[![ffi](https://img.shields.io/badge/ffi-C%20ABI-C2410C?style=flat&labelColor=1E293B)](docs/systems.md) &nbsp;[![sys](https://img.shields.io/badge/sys-POSIX%20%26%20OS-B45309?style=flat&labelColor=1E293B)](docs/systems.md) &nbsp;[![sync](https://img.shields.io/badge/sync-Atomics%20%26%20Locks-BE185D?style=flat&labelColor=1E293B)](docs/systems.md) |
| **I/O, Graphics, Media & Web** | [![fs](https://img.shields.io/badge/fs-Files-1D4ED8?style=flat&labelColor=1E293B)](docs/plugins.md#files-and-folders-fs) &nbsp;[![net](https://img.shields.io/badge/net-TCP%20%26%20UDP-1E40AF?style=flat&labelColor=1E293B)](docs/plugins.md#sockets-net) &nbsp;[![audio](https://img.shields.io/badge/audio-WAV%20Mixer-0369A1?style=flat&labelColor=1E293B)](docs/plugins.md#sound-audio) &nbsp;[![gfx](https://img.shields.io/badge/gfx-2D%20%26%20Gamepad-0E7490?style=flat&labelColor=1E293B)](docs/plugins.md#graphics-gfx) &nbsp;[![gfx3d](https://img.shields.io/badge/gfx3d-3D%20Rasterizer-0284C7?style=flat&labelColor=1E293B)](docs/plugins.md#3d-graphics-gfx3d) &nbsp;[![web](https://img.shields.io/badge/web-Live%20UI-0F766E?style=flat&labelColor=1E293B)](docs/plugins.md#web-pages-web) &nbsp;[![json](https://img.shields.io/badge/json-Read%20%26%20Write-115E59?style=flat&labelColor=1E293B)](docs/plugins.md#json-json) |
| **Math & Statistics** | [![math](https://img.shields.io/badge/math-Python%203.15-047857?style=flat&labelColor=1E293B)](docs/plugins.md#maths-math-and-cmath) &nbsp;[![cmath](https://img.shields.io/badge/cmath-Complex-065F46?style=flat&labelColor=1E293B)](docs/plugins.md#maths-math-and-cmath) &nbsp;[![statistics](https://img.shields.io/badge/statistics-Exact%20Stats-15803D?style=flat&labelColor=1E293B)](docs/plugins.md#statistics-and-random-numbers-statistics-and-random) &nbsp;[![random](https://img.shields.io/badge/random-MT19937-166534?style=flat&labelColor=1E293B)](docs/plugins.md#statistics-and-random-numbers-statistics-and-random) |
| **Scientific & AI** | [![array](https://img.shields.io/badge/array-NumPy%20%2B%20BLAS-6D28D9?style=flat&labelColor=1E293B)](docs/plugins.md#arrays-array) &nbsp;[![nn](https://img.shields.io/badge/nn-PyTorch%20Autograd-5B21B6?style=flat&labelColor=1E293B)](docs/plugins.md#neural-networks-nn) &nbsp;[![learn](https://img.shields.io/badge/learn-scikit--learn-7E22CE?style=flat&labelColor=1E293B)](docs/plugins.md#machine-learning-learn) &nbsp;[![llm](https://img.shields.io/badge/llm-GGUF%20Models-9D174D?style=flat&labelColor=1E293B)](docs/plugins.md#language-models-llm) |

---

## Quick Start

Needs only a C99 compiler (`cc` / `gcc` / `clang`) and `make`:

```sh
git clone https://github.com/lubelang/lube.git
cd lube
make                                        # builds ./lube, liblube.a, and plugins/*
make test                                   # runs the full test suite (95 tests)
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
> Combine `--small` and `--native` (`./lube --build --small --native --fast app.lube`) for compact standalone binaries that keep full machine-code speed on hot loops and statically embed only the plugins you import.

---

## Performance & Safety at a Glance

| Benchmark / Check | Result | Details |
|---|---|---|
| **vs. Rust** (`bench/vs_rust`, 10 tests) | ![0.7x](https://img.shields.io/badge/----native-0.7x%20Rust-0369A1?style=flat&labelColor=1E293B) &nbsp;![0.6x](https://img.shields.io/badge/----fast-0.6x%20Rust%20(10%2F10)-047857?style=flat&labelColor=1E293B) | Beats `rustc -C opt-level=3` 10/10 & uses less RAM on 8/10 (`maps`, `loop`, `trees`, `sieve`, `strings`, `hello`, `methods`, `fib`, `sort`, `nbody`) |
| **vs. Blood & Kova** (8 workloads + compile) | ![1.35x vs Blood](https://img.shields.io/badge/vs%20Blood%20LLVM-1.35x%20faster-047857?style=flat&labelColor=1E293B) &nbsp;![1.47x vs Kova](https://img.shields.io/badge/vs%20Kova%200.2.0-1.47x%20(8%2F8)-0369A1?style=flat&labelColor=1E293B) | `10.85 ms` geo mean vs Blood LLVM `14.68 ms` & Kova `15.97 ms`; `215x` faster cold dev build (`2.21 ms`) & `7.7x` faster cold release build (`67.3 ms`) than Blood |
| **vs. Python** (1,100 cases & 1-hr soak) | ![2.1x](https://img.shields.io/badge/1%2C100%20cases-2.1x%20faster-1D4ED8?style=flat&labelColor=1E293B) &nbsp;![9.5x](https://img.shields.io/badge/1--hr%20soak-9.5x%20faster-6D28D9?style=flat&labelColor=1E293B) | Core language, `Money`, `array` vs NumPy, `nn` vs PyTorch, `learn` vs scikit-learn, `llm` vs llama.cpp, isolates |
| **Standalone binary** (`--native --fast` / `--small`) | ![49 KB](https://img.shields.io/badge/----native%20----fast-48.8%20KB-047857?style=flat&labelColor=1E293B) &nbsp;![142 KB](https://img.shields.io/badge/----small-142%20KB-0E7490?style=flat&labelColor=1E293B) | Pure-native 48.8 KB Mach-O (`0.8 ms` CPU startup, `1.3 MB` RSS) & tree-shaken 142 KB bytecode binaries (macOS arm64) |
| **Memory stability** (1-hr soak) | ![46 MB](https://img.shields.io/badge/footprint-46%20MB%20peak-047857?style=flat&labelColor=1E293B) &nbsp;![0 leaks](https://img.shields.io/badge/leaks-0-15803D?style=flat&labelColor=1E293B) | 7,019 rounds with identical checksums; zero leaks under macOS `leaks` and `-DLUBE_CHECK_LEAKS` |
| **Sanitizers** (`make check` & `make tsan`) | ![95/95](https://img.shields.io/badge/ASan%20%2B%20UBSan-95%2F95%20pass-15803D?style=flat&labelColor=1E293B) &nbsp;![TSan](https://img.shields.io/badge/TSan-0%20races-047857?style=flat&labelColor=1E293B) | Full suite verified under AddressSanitizer, UndefinedBehaviorSanitizer, leak detection, and ThreadSanitizer |

See [Architecture, Testing & Benchmarks](docs/architecture-and-testing.md) for the complete tables and methodology.

---

## Documentation

| Topic | Guide | What's inside |
|---|---|---|
| ![Core](https://img.shields.io/badge/Core-1D4ED8?style=flat) | **[Language Guide](docs/language.md)** | Memory model (value semantics, CoW, SSO), `imut`/`mut`, types, no `null`, sized integers, operators, functions, `#strict`, classes, reflection, reactivity (`on`), components, isolates & channels, `Bytes`, `Money`, errors, modules & packages. |
| ![Systems](https://img.shields.io/badge/Systems-B91C1C?style=flat) | **[Systems Programming](docs/systems.md)** | Bitwise/wrapping/saturating/bit-cast operations, explicit `unsafe { ... }` blocks, `mem` (`Ptr`, `Buffer`, `Slice`, `Arena`, `Struct`), `ffi` (`dlopen`/`dlsym`), `sys` (processes, fds, pipes, `poll`, shareable `Mmap`, signals), and `sync` (atomics, locks, `CondVar`, `WaitGroup`, `Barrier`, `SharedBuf`). |
| ![Tooling](https://img.shields.io/badge/Tooling-B45309?style=flat) | **[Building, Native Code & Tooling](docs/native-and-tooling.md)** | All `make` targets, CLI flags, standalone `--build`, `--native` & `--native --fast` compilation rules, `--small` tree-shaking, `--hot` live reload, and the `--debug` terminal debugger. |
| ![Plugins](https://img.shields.io/badge/Plugins-6D28D9?style=flat) | **[Built-in Plugins & Authoring](docs/plugins.md)** | Complete guides to `fs`, `net`, `audio`, `gfx`, `gfx3d` (3D software rasterizer), `math`, `cmath`, `statistics`, `random`, `array`, `nn`, `learn`, `llm`, and `web` (live WebSocket components & security policy), plus writing C plugins (`lube_plugin.h`, API v1–v4). |
| ![Reference](https://img.shields.io/badge/Stdlib-0E7490?style=flat) | **[Standard Library Reference](docs/stdlib.md)** | Complete quick-reference table of every core global, method, and plugin symbol. |
| ![Embed](https://img.shields.io/badge/Embed-047857?style=flat) | **[Embedding & Mobile](docs/embedding-and-mobile.md)** | Embedding Lube inside C (`lube_embed.h`), C++ (`lube_embed.hpp`), custom graphics hosts (`lube_gfx.h`), and Android / iOS app templates (`mobile/`). |
| ![Internals](https://img.shields.io/badge/Internals-4338CA?style=flat) | **[Architecture, Testing & Benchmarks](docs/architecture-and-testing.md)** | Bytecode compiler & dual-tier VM internals, C source map, CI matrix, 1-hour soak report, and full Python/Rust benchmark breakdowns. |

---

## Editor Support

Official VS Code support lives in **[lubelang/lube-editors](https://github.com/lubelang/lube-editors)** (`vscode/`):

![Syntax](https://img.shields.io/badge/Grammar-TextMate-1D4ED8?style=flat&labelColor=1E293B) &nbsp;![Diagnostics](https://img.shields.io/badge/Diagnostics-lube%20----check-047857?style=flat&labelColor=1E293B) &nbsp;![IntelliSense](https://img.shields.io/badge/IntelliSense-Hover%20%26%20Complete-6D28D9?style=flat&labelColor=1E293B) &nbsp;![Debugger](https://img.shields.io/badge/Debug-lube%20----debug-B45309?style=flat&labelColor=1E293B)

- TextMate syntax highlighting for `.lube` files and Markdown ` ```lube ` blocks
- Live diagnostics via `lube --check` as you type (never executes your code)
- Hover docs, autocomplete, signature help, Go to Definition, outline, snippets, tasks, REPL, and `lube --debug` breakpoint integration for all 147 built-ins and all 19 plugins

---

## License

Lube is open-source software licensed under the [MIT License](LICENSE).
