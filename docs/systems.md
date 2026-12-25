# Systems Programming in Lube

[← Back to README](../README.md) · [Language](language.md) · [Systems](systems.md) · [Native & Tooling](native-and-tooling.md) · [Plugins](plugins.md) · [Stdlib](stdlib.md) · [Embedding & Mobile](embedding-and-mobile.md) · [Architecture & Testing](architecture-and-testing.md)

Lube is memory-safe by default and lets you drop down to low-level systems code when needed: sized integers and bitwise/wrapping/saturating arithmetic (compiled to machine code with `--build --native`), explicit `unsafe { ... }` blocks, raw memory and C structs (`mem`), dynamic C FFI (`ffi`), OS/POSIX primitives (`sys`), and shared-memory concurrency across isolates (`sync`).

## Bitwise, wrapping, saturating & bit-cast operations

- `/` divides and rounds down, and `%` takes the divisor's sign: `int32(-7) / 2` is `-4`, and `int32(-7) % 2` is `1`.
- Comparisons and `==` work across all number types by exact value: `int32(5) == 5` and `int8(-1) < uint64(0)` are both true. Equal numbers are the same object key.

Plain numbers are exact only up to 2⁵³, so write larger 64-bit values as strings: `int64("9223372036854775807")`.

Bitwise and low-level integer operations work on all eight sized integer types (preserving the operand's type and width):

```lube
imut flags = uint32(0x0f)
print(flags & 0x05, flags ^ 0xff, ~uint8(0), uint16(1) << 8, uint16(256) >> 4)
print(flags.bor(0xf0), uint32(1).rotl(3), popcount(flags), bswap(uint32(0x12345678)))
print(uint8(250).wrapping_add(10), uint8(250).saturating_add(10))   // 4, 255
print(bit_cast_u32(1.0), bit_cast_f64(bit_cast_u64(3.14)))          // 1065353216, 3.14
```

- Operators: `&` (AND), `^` (XOR), `~` (NOT), `<<` (left shift), `>>` (logical right shift on unsigned, arithmetic on signed), and compound assignments `&=`, `^=`, `<<=`, `>>=`. Because `|` is Lube's pipe operator, bitwise OR is `bor(a, b)` (or `a.bor(b)` / `a | bor(b)`). Shifts validate `0 <= shift < bit_width`.
- Built-ins (all callable in method style via UFCS): `band`, `bor`, `bxor`, `bnot`, `shl`, `shr`, `rotl`, `rotr`, `clz`, `ctz`, `popcount`, `bswap`, `wrapping_add`, `wrapping_sub`, `wrapping_mul`, `wrapping_neg`, `saturating_add`, `saturating_sub`, `saturating_mul`, and float bit-casts `bit_cast_f32`, `bit_cast_u32`, `bit_cast_f64`, `bit_cast_u64`.
- All of these compile to direct machine instructions under `lube --build --native` (with overflow checking on regular arithmetic, and wrapping arithmetic under `--native --fast`).

See [Language Guide — Sized integers](language.md#sized-integers) and [Native code](native-and-tooling.md#native-code-lube---build---native) for checked vs. `--native --fast` compilation details.

## `unsafe`, `mem`, `ffi`, `sys` and `sync`

Lube stays memory-safe by default and opts into low-level systems operations through explicit `unsafe { ... }` blocks and four built-in plugins (`mem`, `ffi`, `sys`, `sync`). `unsafe { ... }` works as both a statement and an expression (returning its last expression), and raw pointer dereferences, C FFI calls, raw file-descriptor adoption, and extracting raw pointers from `Buffer`, `Slice`, `Mmap`, or `SharedBuf` raise a runtime error unless called inside `unsafe { ... }`.

```lube
import mem
import ffi
import sys
import sync

// Raw memory & C-compatible structs (safe Buffer/Slice/StructView, unsafe Ptr)
imut Point = mem.Struct([["x", "i32"], ["y", "i32"], ["tag", "u8"]])
imut buf = mem.Buffer(Point.size)
mut v = Point.view(buf)
v["x"] = int32(10); v["y"] = int32(-20); v["tag"] = uint8(7)

imut p = unsafe { mem.calloc(1, 16) }
unsafe {
  p.write_u64(0, uint64("1234605616436508552"))
  print(p.read_u64(0))
  p.free()
}

// Dynamic C FFI (dlopen / dlsym)
imut libc = unsafe { ffi.open() }
imut c_abs = unsafe { libc.fn("abs", "i32", ["i32"]) }
print(unsafe { c_abs.call(-42) })            // 42

// Shared-memory concurrency across isolates (lock-free atomics, locks, shared buffers)
fn bump(counter, wg) {
  for i in 0..1000 { counter.add(1) }
  wg.done()
}
imut counter = sync.AtomicInt(0)
imut wg = sync.WaitGroup(2)
imut t1 = spawn(bump, counter, wg)
imut t2 = spawn(bump, counter, wg)
wg.wait()
t1.join(); t2.join()
print(counter.load())                        // 2000
```

- **`mem` (raw memory, arenas, zero-copy slices, C structs):**
  - **Safe types:** `Buffer(size_or_bytes?)` (owned heap buffer with `len(b)`, `b[i]`, `b[i] = v`, `b.slice(off, len?)`, `b.get_i8..u64/f32/f64(off, be?)`, `b.set_i8..u64/f32/f64(off, val, be?)`, `b.read_bytes`, `b.write_bytes`, `b.fill`, `b.zero`, `b.copy_from`, `b.to_bytes()`, and `b.ptr()` in `unsafe`), `Slice` (zero-copy sub-view keeping its backing buffer alive), `Arena(chunk_size?)` (bump allocator returning generation-checked `Ptr`s and `Slice`s; `a.alloc(size, align?)`, `a.slice(size, align?)`, `a.reset()`, `a.used()`, `a.capacity()` — dereferencing a pointer or slice after `reset()` raises an error), and `Struct(fields, opts?)` / `StructView` (C ABI alignment and padding for `i8..u64`, `f32`, `f64`, `ptr`, fixed arrays `[T; N]`, and nested structs; `S.size`, `S.align`, `S.fields`, `S.offset(field)`, `S.pack(obj)`, `S.unpack(buf, off?)`, `S.view(buf_or_slice, off?)`, `S.at(ptr, off?)`, `v[field]`, `v.to_object()`).
  - **Unsafe raw pointers (`Ptr`):** `alloc(size)`, `calloc(count, size)`, `realloc(ptr, size)`, `null()`, `from_addr(uint64)`, `copy(dst, src, n)`, `move(dst, src, n)`, `set(dst, byte, n)`, `zero(dst, n)`, `cmp(a, b, n)`, plus `ptr_size()`, `page_size()`, `endian()`. `Ptr` supports `+`, `-`, `==`, `!=`, and methods `free()`, `addr()`, `is_null()`, `offset(n)`, `diff(other)`, `read_i8..u64/f32/f64/ptr/bytes/cstr`, `write_i8..u64/f32/f64/ptr/bytes/cstr`. Double-free and null dereference are caught and reported as errors.
- **`ffi` (dynamic C FFI):**
  - `open(path?)` (`dlopen` / `LoadLibrary`; omitting `path` opens the current process's symbols), `lib.sym(name)` (`Ptr`), `lib.fn(name, ret_type, arg_types)` (`CFn`, supporting `void`, `bool`, `i8..u64`, `isize`, `usize`, `f32`, `f64`, `ptr`, `cstr`), `lib.close()`, `cfn.call(...)`, `errno()`, `strerror(code)`, `sizeof(type)`, `alignof(type)`, `cstr(str)` (unsafe; allocates a NUL-terminated `Ptr` freed with `.free()`).
- **`sys` (OS & POSIX layer):**
  - Environment & process info: `env(name, default?)`, `has_env(name)`, `set_env(name, val)`, `unset_env(name)`, `env_all()`, `cwd()`, `chdir(path)`, `pid()`, `ppid()`, `uid()`, `gid()`, `platform()`, `arch()`, `hostname()`, `clock_ns()`, `wall_ns()`, `sleep_ns(ns)`.
  - Filesystem & descriptors: `stat(path)`, `lstat(path)`, `chmod(path, mode)`, `symlink(target, link)`, `readlink(path)`, `realpath(path)`, `umask(mask)`, `isatty(fd)`. `open_fd(path, flags, mode?)`, `fd_from_raw(n, owned?)` (unsafe), `pipe()` (`[read_fd, write_fd]`), `poll(fds, timeout_ms?)`, and `Fd` properties/methods `fd.num`, `fd.is_open`, `read(n)`, `write(data)`, `seek(off, whence?)`, `sync()`, `truncate(size)`, `dup()`, `close()`.
  - Subprocesses: `run(argv, options?)` (returns `{status, stdout, stderr}` with optional `cwd`, `env`, `stdin`) and `spawn(argv, options?)` returning a `Process` (`p.pid`, `write(data)`, `close_stdin()`, `read(n?)`, `read_err(n?)`, `wait()`, `poll()`, `kill(sig?)`).
  - Memory maps & signals: `mmap(size)` (anonymous), `mmap_file(path, mode?)` (`Mmap` is shareable across isolates; `len(m)`, `m[i]`, `m[i] = v`, `read_bytes(off, n)`, `write_bytes(off, data)`, `get_u32`/`set_u32`, `get_i64`/`set_i64`, `sync()`, `close()`, `ptr()` in `unsafe`); `signal_trap(sig)`, `signal_poll(sig)` (async-signal-safe atomic flag polling), `kill(pid, sig?)`, and constants `STDIN`, `STDOUT`, `STDERR`, `O_*`, `SEEK_*`, `SIGINT`, `SIGTERM`, `SIGHUP`, `SIGUSR1`, `SIGUSR2`, `SIGKILL`.
- **`sync` (shared-memory concurrency across isolates):**
  - Every `sync` type is shareable across `spawn()` isolates and `Channel`s without copying underlying state, and is backed by atomic operations and OS primitives (`pthread` / Win32):
  - `AtomicInt(init?)` (`load`, `store`, `add`, `sub`, `swap`, `cas`, `band`, `bor`, `bxor`, `min`, `max`), `AtomicBool(init?)` (`load`, `store`, `swap`, `cas`), `Mutex()` (`lock`, `try_lock`, `unlock`, `with(fn)`), `RwLock()` (`read_lock`, `read_unlock`, `write_lock`, `write_unlock`, `with_read(fn)`, `with_write(fn)`), `CondVar()` (`wait(mutex)`, `notify_one()`, `notify_all()`), `WaitGroup(count?)` (`add(n)`, `done()`, `wait()`), `Barrier(n)` (`wait()`), `SharedBuf(size)` (`len(b)`, `b[i]`, `b[i] = v`, `read_bytes`, `write_bytes`, `atomic_load_i64`, `atomic_store_i64`, `atomic_add_i64`, `atomic_cas_i64`, `atomic_load_u32`, `atomic_store_u32`, `atomic_add_u32`, `ptr()` in `unsafe`), `fence()`, and `yield()`.
