# Building, Native Code & Tooling

[← Back to README](../README.md) · [Language](language.md) · [Systems](systems.md) · [Native & Tooling](native-and-tooling.md) · [Plugins](plugins.md) · [Stdlib](stdlib.md) · [Embedding & Mobile](embedding-and-mobile.md) · [Architecture & Testing](architecture-and-testing.md)

## Build and run

```sh
make            # builds ./lube, and its plugins in ./plugins (needs only a C compiler)
make lib        # builds liblube.a, for running Lube inside a C or C++ program (see Embedding)
make test       # runs the test suite
make check      # runs it again with memory sanitizers and a leak check
make coverage   # measures test coverage (needs clang's llvm-cov); fails below 100%
make tsan       # runs the suite with ThreadSanitizer (data races between isolates)
make browser    # runs the web plugin's pages in headless Chrome (needs Node 22+ and Chrome)
tests/soak/run.sh   # runs everything for an hour, watching memory and speed (see Testing)
make pgo        # builds lube twice, the second time laid out by how the first one ran (needs clang): 5-15% faster
make install    # copies lube to /usr/local/bin and its plugins to /usr/local/lib/lube (PREFIX=...)
```

It builds and passes the tests on Linux (gcc or clang), macOS and Windows. On Windows, build in an [MSYS2](https://www.msys2.org) UCRT64 shell: `pacman -S make diffutils mingw-w64-ucrt-x86_64-gcc`, then `make`. GitHub Actions runs everything above on each pull request, and each release (a `v*` tag) comes with ready-built binaries: a static Linux x86-64 binary (with its plugins inside: `make STATIC_PLUGINS=1`), and a universal macOS binary (Apple silicon and Intel) and a Windows `lube.exe`, each with its `plugins/` folder. A binary downloaded with a browser on macOS isn't signed: clear the quarantine flag with `xattr -d com.apple.quarantine lube` before running it.

```sh
./lube                       # interactive REPL
./lube examples/hello.lube   # run a file
./lube script.lube a b c     # extra arguments are in the `args` list
./lube -e 'print(2 ** 10)'   # run a snippet
./lube --check app.lube      # report syntax errors without running (exit 0 or 65)
./lube --build app.lube      # build a standalone executable ./app (or: -o name)
./lube --hot app.lube        # run, applying your edits to the running program
echo 'print("hi")' | ./lube -
```

### Shipping a program: script or executable

A Lube program can be run as a script, or built into a single executable that runs without Lube installed:

```sh
./lube app.lube one two            # as a script
./lube --build app.lube -o app     # built: app.lube and every file it imports
./app one two                      # the same program; args is ["one", "two"]
```

The executable is a copy of the interpreter with the program appended, so it starts as fast as a script and behaves the same. Building checks every file first, so a program with a syntax error, or an import that can't be found, doesn't build. Imports are packed with the paths the program uses, so the sources aren't needed afterwards. Files the program reads with `read_file` are still read from disk, relative to the current folder. Every command-line argument goes to the program: a built executable has no options of its own. A program that imports plugins gets them in a `plugins/` folder next to it, to ship together; with `--small` or `--native`, Lube's own plugins go inside the executable instead.

### Native code: `lube --build --native`

```sh
./lube --build --native app.lube -o app
native: fib, collatz, mandel
built app: 1 file, 339570 bytes
```

`--native` also compiles the program's functions that compute only with Numbers and Bools — or with sized integers (`int8..uint64`), bitwise operators, wrapping/saturating math, bit-casts, `unsafe` blocks, and `Bytes` (below) — to machine code, through the system's C compiler. A function qualifies when its result is typed `Number`, `Bool`, or a sized integer (or it returns nothing), each parameter is typed `Number`, `Bool`, a sized integer, `Bytes`, or is a record (below), and its body uses only:
- arithmetic, comparisons, `and`, `or` and `not`;
- `if`, `while`, and `for` over a range (`0..n`, `1..=n`);
- local `mut`s and `imut`s;
- lists of Numbers or of Bools that the function makes itself (`[0] * n`, `Number[]`, `[a, b]`), and indexes, changes, pushes to and measures with `len`, but never passes on or returns;
- records: an untyped parameter that the function uses as an object or class instance (`p.x`), or as a list of them (`bodies[i].vx`, `for b in bodies`, `len(bodies)`), reading and changing their Number fields (up to 16 of them). Copies (`imut b = bodies[i]`) work too. As on the VM, changes reach the caller only through a `&` parameter;
- values: an untyped parameter that isn't a record holds any value, read with `len(t)` and `t[i]` (lists of lists, a list of Numbers from the VM...), passed on, and turned into a Number or Bool where one is needed; a list literal makes a new one (`[left, right]`), and a function without a written result type returns one;
- `Bytes`: a parameter, or one the function makes (`Bytes()`, `Bytes(n)`). It can read them (`b[i]`, `len(b)`, `b.unpack(format, at)`, `b.slice(i, j) == c.slice(k, l)`, `wyhash`, `crc32c`, `number`), and change its own and those it got with `&` (`b[i] = x`, `push`, `pack`, `clear`), and return them. When a function stops with an error, what it changed is put back first, and the VM runs it again to report the error;
- calls to other such functions (passing records on, with `&` or without) and to the math built-ins (`sqrt`, `abs`, `floor`, `pow`, `log`...);
- method calls on a record, when the method qualifies too and only one class has a method of that name.

Methods qualify the same way, `this` being a record. So do loops at the top level of a file (`for` or `while`): the globals they use (Numbers, Bools, records, and lists of Numbers or of Bools) are their parameters, taken in when the loop starts and written back when it ends.

The build lists what it compiled, and for each typed function it didn't, the line where it stopped (`not native: names (line 12)`). Everything else runs on the VM as usual.

```lube
fn fib(n: Number): Number {      // compiled
  if n < 2 { return n }
  return fib(n - 1) + fib(n - 2)
}
fn names(n: Number): str => "{n}"   // not compiled (text): runs on the VM
```

```lube
class Body {
  mut x = 0
  mut vx = 1
  fn move(dt: Number) { this.x += this.vx * dt }   // compiled: a method
}
fn advance(&bodies, dt: Number) {   // compiled: a list of records
  for i in 0..len(bodies) { bodies[i].move(dt) }
}
mut bodies = [Body(), Body()]
for step in 0..1000 { advance(&bodies, 0.01) }   // compiled: a top-level loop
```

The machine code computes exactly what the VM would, down to the last bit of every Number. A function given only whole numbers runs on 64-bit integers wherever its numbers stay whole, and switches to doubles where they don't or past 2^53. The machine code never reports an error itself. When one would happen (division by zero, a function that ends without returning its value, recursion too deep, a record without the field used, a field that isn't a Number, an object of another class than its methods'), the VM runs that call or loop again from the start and reports it as usual, with the usual traceback. That's safe because nothing outside changes until the machine code is done: a function's changes to its `&` records, and a loop's to its globals, are written back only when it finishes. A loop changing a global that an `on` block watches runs on the VM, so the block runs on each change.

`--native --fast` trades that exactness for speed, the way C and Rust's release builds do: whole numbers are 64-bit integers that wrap around past 2^63 instead of turning into doubles past 2^53, and the C compiler may reorder sums of doubles (so that it can use SIMD instructions), which can change their last digits. Errors still come from the VM as usual (division by zero, an index out of range, recursion too deep). Lube's own code stays exact: only the compiled functions change.

```sh
./lube --build --native --fast app.lube -o app
```

It needs a C compiler (`cc`, or `CC`; `gcc` on Windows) when building, not when running, and Lube's C sources: the `src` folder next to `lube`, or the folder `LUBE_SRC` names (linking prebuilt `liblube_native.a` for ~55–100 ms cold builds). On the ten benchmarks in `bench/vs_rust` (`maps`, `loop`, `trees`, `sieve`, `strings`, `hello`, `methods`, `fib`, `sort`, `nbody`) measured against `rustc -C opt-level=3`, `--native --fast` beats Rust on **all 10 of 10** benchmarks (`0.4x` to `0.9x` of Rust's time, **`0.6x` geometric mean**, and lower memory than Rust on **8 of 10** — `1.3 MB` vs `1.5 MB` baseline and `48.8 KB` standalone binaries vs `335 KB` stripped Rust). Even checked `--native` (preserving full `2^53` integer-to-double promotion and `-0.0` semantics) matches or beats `rustc -O3` across all ten with a **`0.7x` geometric mean** (`python3 bench/vs_rust/run.py --native [--fast]`).

### Small executables: `lube --build --small`

```sh
./lube --build --small app.lube -o app
small: 10 of 117 built-ins, 7 of 13 fns and classes
built app: 3 files, 162557 bytes
```

For small machines such as a Raspberry Pi, `--small` builds an executable with only the parts of Lube, and of the program, that can run:
- The program goes in compiled, so the executable has no lexer, parser or compiler, and starts without compiling anything.
- The functions and classes that nothing can reach are left out.
- Of Lube's built-in functions, only those the program names go in.
- What only the `lube` command needs (the REPL, the debugger, the tools that build programs and compile them to machine code) stays out, and the rest is optimized for size.

On macOS (Apple silicon), `hello.lube` is 142 KB instead of 388 KB. A 15,000-line program that calls one of its 3,000 functions is 156 KB instead of 653 KB, and it starts 8 times faster, in 1.7 MB of memory instead of 24.5 MB.

The build finds what can run by name: the files' top-level statements, and the functions and classes they reach (a class with all its methods). A program that calls `globals()` (which reaches any global by name) keeps everything; one that calls `find_class` or `classes()` keeps every class. The sources go in too, without the lines of what was left out, so error messages show the lines they point at. Lube's own code is compiled for size, so it runs a little slower; with `--native` too, the compiled functions keep their speed.

Like `--native`, it needs a C compiler when building (Raspberry Pi OS comes with `gcc`) and Lube's C sources (the `src` folder next to `lube`, or `LUBE_SRC`).

## Hot reload

`lube --hot app.lube` runs a program and applies your edits while it keeps running. Save a file, and within about 50 ms of run time its new code is in the running program:

```
$ lube --hot game.lube
...
lube: reloaded game.lube
```

- **Functions** are replaced: the next call runs the new code.
- **Classes** get their new methods, constructor and fields, and existing instances use the new methods right away. (An existing instance keeps the fields it was made with; new instances get the new ones.)
- **Variables keep their values.** A `mut` or `imut` that already exists isn't run again, so the program's state survives. New globals are created, and new imports run.
- **Nothing else runs again:** top-level statements like a main loop keep running with the new functions.
- A call that is running when its file changes finishes with the old code.
- An edit with an error is reported, and the program goes on with the code it had. When you fix the file, the fix is applied.

A program can also apply changes itself, at a moment it chooses: `hot_reload()` looks at every file the program was loaded from, applies the ones that changed, and returns their paths. `--hot` looks while the program runs code, so a program waiting in `input()` gets the changes when it continues.

## Debugging

`lube --debug` runs a program under the debugger. It stops before the first line and takes commands at a `(lube)` prompt (`h` lists them):

```sh
./lube --debug app.lube [args...]
```

For example, with this program in `shop.lube`:

```lube
fn total(items) {
  mut sum = 0
  for item in items {
    sum += item.price * item.qty
  }
  return sum
}

imut cart = [{name: "pen", price: 2, qty: 3}, {name: "book", price: 12, qty: 1}]
print("total:", total(cart))
```

```text
$ lube --debug shop.lube
(lube) b 4 if item.name == "book"      # stop at line 4, only for the book
(lube) c                               # run until then
   at total (shop.lube:4)
    4 |     sum += item.price * item.qty
(lube) locals                          # see the variables
items = [{name: "pen", price: 2, qty: 3}, {name: "book", price: 12, qty: 1}]
sum = 6
item = {name: "book", price: 12, qty: 1}
(lube) p item.price * item.qty         # evaluate any expression here
12
(lube) bt                              # how we got here
=>#0 total (shop.lube:4)
  #1 <script> (shop.lube:10)
(lube) n                               # next line
(lube) p sum
18
(lube) c                               # run to the end
total: 18
```

| What you want | Command |
|---|---|
| Run to the next breakpoint | `c` |
| Next line / step into a call / step out of the function | `n` / `s` / `o` |
| A breakpoint | `b 12`, or in another file: `b lib/util.lube:30` |
| ...only when a condition holds | `b 12 if total > 100` |
| ...only on certain hits | `b 12 hits 5` (the 5th), `hits >= 5`, `hits % 10` (every 10th) |
| A breakpoint that removes itself after one stop | `tb 12` |
| Print a message there without stopping | `log 12 total is {total}` |
| List or delete breakpoints | `bl`, `d 2`, `d` (all of them) |
| Evaluate an expression | `p expr` |
| See variables | `locals`, `globals` |
| The calls that led here, and moving through them | `bt`, then `up`, `down`, `frame 2` |
| The source around the current line | `l` |
| Stop where errors are raised | `catch all` (the default stops only for uncaught errors), `catch off` |
| Quit | `q` |

- **Ctrl-C** pauses a running program, which is handy for finding where an endless loop is stuck.
- An uncaught error stops the program where it's raised, with every frame still there to inspect.
- After `up`, `p` and `locals` work in the frame you moved to.
- Paused inside an `on` block, you see the block's variables and those of the function it runs on.
- **Ctrl-D**, or the end of piped commands, leaves the debugger and lets the program run on to the end.

Without the debugger, an uncaught error prints a traceback with the file and line of every call; `lube --check app.lube` reports syntax errors without running anything; and `print(repr(x))` shows a value exactly, quotes included.
