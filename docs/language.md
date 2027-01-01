# Lube Language Guide

[← Back to README](../README.md) · [Language](language.md) · [Systems](systems.md) · [Native & Tooling](native-and-tooling.md) · [Plugins](plugins.md) · [Stdlib](stdlib.md) · [Embedding & Mobile](embedding-and-mobile.md) · [Architecture & Testing](architecture-and-testing.md)

## Memory: no garbage collector, no drama

Lube gives every value **value semantics**, the way numbers already behave in every language:

```lube
mut a = [1, 2, 3]
mut b = a          # b gets its own copy
b.push(4)
print(a, b)        # [1, 2, 3] [1, 2, 3, 4]
```

What follows from that:

- **Copies are cheap.** `b = a` doesn't copy anything yet. Both share the data until one of them changes it, and only then does the changer get its own copy (copy-on-write).
- **Short text needs no memory of its own.** A str of up to 10 bytes is held inside its value, as a Number is. Making one, copying it, comparing two and letting go of one touch no other memory, so the words of a split line, the characters of a str and keys like `"id"` or `"k42"` cost what numbers cost. Longer text is shared and counted like every other value, and a program can't tell the two apart.
- **Values can never form cycles.** A value can't contain itself (`box.self = box` stores a *copy* of `box`), closures capture copies (see below), and class instances are values too. Without cycles, a simple owner count is enough: when the last owner lets go, the memory is freed immediately.
- **Memory is freed deterministically.** Values are freed at the end of a block, when a variable is overwritten, or when a function returns. There's no collector running in the background, no pauses, and no leaks.
- **Iteration can't be broken.** A loop over a list keeps seeing the list as it was when the loop started, even if the body changes the variable.

Safe Lube programs can't corrupt memory: there are no raw pointers outside `unsafe { ... }`, every index is bounds-checked, integer arithmetic is overflow-checked, and nothing is ever freed by hand. Extreme input gets a clear error instead of a crash. That covers numbers like `1e300` or NaN used as sizes, code nested thousands of levels deep, and runaway recursion. A string can hold at most 1 GB and a list, object or map at most 268 million items, so one expression can't claim all of the machine's memory. To run untrusted scripts with less, set `LUBE_MAX_BYTES` (the longest string, and the largest source file) and `LUBE_MAX_ITEMS` (the most items in one list, object or map). They can lower the limits but never raise them. A program that goes over a limit stops with `lube: out of memory`.

The interpreter itself is written in C, so its safety rests on testing. `make check` runs the whole suite under AddressSanitizer and UndefinedBehaviorSanitizer and verifies at exit that every object was freed. `make coverage` checks that the suite runs every line and every function of the interpreter. The interpreter has also been fuzzed with tens of thousands of malformed and adversarial programs, and a soak test runs every part of Lube for an hour while watching its memory (see [Testing](architecture-and-testing.md#testing)).

## Language tour

### Variables: `imut` and `mut`

```lube
imut name = "Lube"     # imut: can never change
mut count = 0         # mut: can change
count += 1

name = "other"        # error, before the program even runs:
                      # cannot change 'name': it was declared with imut
```

`imut` freezes the whole value, so an `imut` list can't be pushed to and an `imut` object's fields can't be set. Function names, loop variables and caught errors also can't be reassigned.

A `mut` can change its value, but not its type:

```lube
mut count = 0
count = 10            // fine
count = "ten"         // error: 'count' is a Number, so it cannot hold a str:
                      //        a mut keeps the type it starts with

mut name = String()   // a String, starting as ""
name = ""             // error: 'name' is a String, so it cannot hold a str
                      //        ("" is a str: write String(""), see Text below)
```

A `mut` that starts as an `Object` accepts any object, and one that starts as a class instance accepts instances of its subclasses. A plain whole number adapts to a sized integer `mut`, so `count = 5` works for a `uint32` count.

Comments start with `#` or `//`. Statements end at the end of a line. Use `;` to put several on one line. A line that starts with `.`, `|`, `and` or `or` continues the previous one, and so does any line inside `( )` or `[ ]`.

### Values

| type       | examples                                 |
|------------|------------------------------------------|
| `Bool`     | `true`, `false`                          |
| `Number`   | `42`, `3.14`, `1_000_000`, `0xff`, `1e-3` (64-bit floats) |
| sized integers | `int32()` (0), `int64(23)`, `uint8(255)`: see below |
| `str`      | `"hello {name}"`, `'no {interpolation}'` (plain text) |
| `String`   | `String("hello")` (text with properties: see below) |
| `List`     | `[1, "two", [3]]`, or typed: `str["a", "b"]` |
| `Object`   | `{name: "Ada", "with space": 1, [1 + 1]: "computed key"}` |
| `Map`      | `Map[str, Number]`: keys of any type |
| `Range`    | `0..10` (excludes 10), `1..=10` (includes 10) |
| `Function` | `fn(x) => x * 2`                         |
| classes    | `Dog("rex")`: see Classes below          |
| `Channel`, `Isolate` | `channel()`, `spawn(f, x)`: see Concurrency below |
| `Bytes`    | `Bytes("hi")`, `Bytes(16)`: see Bytes and time below |
| `Money`    | `m(19.99)`, `m(5, "EUR")`, `m(5, "₱")`: see Money below |
| plugins' types | `File`, `Socket`, `Sound`, `Image`, `Complex`, `Array`, `Tensor`...: see [Plugins](plugins.md) and [Systems](systems.md) |

`Bool`, `Number`, `str` and the sized integers are *primitives*. Everything else is an object, so `x is Object` is true for a list, a map, a `String` or a class instance, and false for `5` or `"text"`.

Only `false` is falsy. `0`, `""` and `[]` are all truthy. There is no `nil`: see below.

### No null

Lube has no `nil`, `null` or "undefined". Every value you can hold is a real value, so a missing value can never quietly travel through a program and fail somewhere far away.

```lube
mut count = 0                        // every variable starts with a value
imut user = {name: "ada"}

user.email                           // error: the object has no field 'email'
user.has("email")                    // false
get(user, "email", "none")           // "none"

num("abc")                           // error: 'abc' is not a number
num("abc", 0)                        // 0: a fallback you chose

fn greet(who) { print("hi", who) }   // returns nothing
greet("bob")                         // fine as a statement
imut r = greet("eve")                 // error: greet() does not return a value
```

| where other languages give null | Lube |
|---|---|
| a variable declared without a value | not allowed: `mut x` needs a starting value |
| a missing object key | an error; check with `has()` or use `get(object, key, default)` |
| a function that returns nothing | can be called, but its result can't be stored, passed or printed |
| text that isn't a number | an error, or `num(text, fallback)` |
| no item matches a search | `find_index` gives -1; `find(xs, f, default)` |
| end of input | `input()` raises an error you can catch |

### Types

Every value has a type, and `type(x)` gives its name: `str`, `String`, `Number`, `Bool`, `Object`, `List`, `Map`, `Function`, `Range`, `Bytes`, `Money`, the sized integers such as `int32`, typed lists such as `String[]`, typed maps such as `Map[str, Number]`, and class names. `x is T` checks a type, including a class and its parents. Type names do three things:

```lube
mut o = Object               // a bare type name is its default value: {}
mut s = String("Hello")      // Type(x) converts a value
mut arrstring = String[]     // Type[] is an empty list that only holds that type
mut ids = int32[1, 2, 3]     // ...or one that starts with items
mut maps = Map[Object, String]   // a map with typed keys and values
```

| type | default | conversion |
|---|---|---|
| `str` | `""` | `str(42)` is `"42"`; `str(s)` takes a `String`'s text |
| `String` | `String("")` | `String(42)` is `String("42")` |
| `Number` | `0` | `Number("3.5")`; `Number("x", 0)` falls back to 0 |
| `Bool` | `false` | `Bool(x)` is `x`'s truthiness |
| `Object` | `{}` | `Object([["a", 1], ["b", 2]])` builds one from pairs |
| `Map` | an empty map | `Map([[1, "a"], [[2], "b"]])` builds one from pairs |
| `List` | `[]` | `List("abc")` is `["a", "b", "c"]` |
| `Range` | `0..0` | |
| `int32` (and the others) | `0` | `int32("42")`, with a range check |
| `Function` | none | `Function(f)` checks that `f` is a function |
| a class | `Dog()` | `Dog(...)` runs its constructor |

Conversion is never implicit: a `str` doesn't turn into a `String` or back on its own, and neither do numbers and text. `x.T()` is the same as `T(x)`, so `"5".String()` works too.

A typed list keeps its promise: every item always has its type. A `str[]` refuses a number whether it arrives by `push`, `insert`, `xs[i] = v`, `+=`, `+`, a `str[...]` literal, or a function that changes an element through `&`. Plain whole numbers adapt to integer lists, so `ids.push(5)` works for an `int32[]`, but nothing else converts: a `String[]` takes `String("a")`, not `"a"`. Lists derived from a typed list keep its type: `names.sort()`, `slice`, `filter`, `reverse`, `+` and `*` all return `str[]`. `List(x)` makes a plain list that accepts anything.

```lube
mut names = str["ada"]
names.push("bob")            // fine
names.push(5)                // error: this str[] can only hold str values, not a Number
```

Type names are reserved, so `imut String = 1` is an error.

### Sized integers

```lube
imut number1 = int32()       // default 0
imut number2 = int64(23)
mut count = uint32(0)
count += 1                  // a plain whole number takes the integer's type
print(number2 * 2, type(number2))   // 46 int64
```

There are eight types: `int8 int16 int32 int64 uint8 uint16 uint32 uint64`. With no argument each gives 0. Each converts a number (dropping any fraction), a numeric string such as `"42"`, `"0xff"` or `"1_000"`, a bool, or another integer type.

They never silently go wrong:

- A value that doesn't fit is an error: `int8(300)`, `uint8(-1)`.
- Arithmetic is checked: `int32(2147483647) + 1` is an overflow error, not a wraparound.
- Different integer types don't mix: `int32(1) + int64(1)` asks you to convert one. A fractional number doesn't mix either: `int32(5) * 1.5` suggests `num(x)`.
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

### Text: `str` and `String`

Lube has two text types. `str` is plain, primitive text: every string literal is a `str`. A `String` is an object holding text, with read-only properties:

```lube
imut s = String("héllo world")
print(s.length)      // 11: characters (len(s) counts bytes: 12)
print(s.upper)       // HéLLO WORLD: upper and lower change ASCII letters only
print(s.words)       // ["héllo", "world"]
print(s.chars)       // ["h", "é", "l", ...]
print(s.value)       // the text as a str
```

Both work with every text function (`split`, `upper`, `replace`, ...), and they compare equal when their text is the same: `String("a") == "a"` is true. They are still different types, so a `String` variable can't take a `str` (write `String("...")`), and a `str` variable can't take a `String` (use `s.value`).

```lube
imut who = "world"
print("Hello, {who}! 2 + 2 = {2 + 2}")    # interpolation runs any expression
print('single quotes: {not interpolated}')
print("escapes: \n \t \" \\ \{ \u{2764} \x41")
print("Lube"[0], len("Lube"), "a,b".split(","), "Hi".upper())
```

`+` joins text with anything: `"n = " + 5` gives `"n = 5"`.

### Operators

| precedence (low to high) | operators |
|---|---|
| assignment | `=` `+=` `-=` `*=` `/=` `%=` `&=` `^=` `<<=` `>>=` |
| pipe | `\|` |
| logic | `or` / `\|\|`, `and` / `&&`, `not` |
| equality | `==` `!=` (lists and objects compare by contents) |
| comparison | `<` `<=` `>` `>=` `in` |
| range | `..` `..=` |
| bitwise | `^`, then `&`, then `<<` `>>` |
| arithmetic | `+` `-`, then `*` `/` `%` `@`, then unary `-` `!` `~`, then `**` |

The pipe passes its left side as the first argument: `x | f(y)` is `f(x, y)`, and `x | f` is `f(x)`.

`%` follows the sign of the divisor (`-7 % 3` is `2`), and dividing by zero is an error.

`@` is the matrix product of Arrays and Tensors (the plugins `array` and `nn`): Lube's own values have none. A plugin's types can have any of the operators, and indexing with several indexes, `a[i, j]`, which lists, text and objects don't take. In brackets a range may leave out its start or its end: `a[2..]` runs to the end, `a[..3]` starts at 0, and `a[.., 1]` takes all of the first axis (`a..` before `,` or `]` is `a..inf`).

### Control flow

```lube
if score >= 90 {
  print("A")
} else if score >= 80 {
  print("B")
} else {
  print("keep going")
}

while running { ... }            # break and continue work as usual

for i in 0..5 { ... }            # ranges
for item in list { ... }
for i, item in list { ... }      # index and item
for key, value in object { ... }
for ch in "héllo" { ... }        # characters (UTF-8 aware)
```

### Functions

```lube
fn add(a, b) {
  return a + b
}

fn square(x) => x * x                  # one-expression form

fn greet(name, greeting = "Hello") {   # default parameters
  return "{greeting}, {name}!"
}

imut twice = fn(f, x) => f(f(x))        # functions are values
print(twice(square, 3))                # 81
```

Parameters can't be reassigned unless you mark them:

```lube
fn countdown(mut n) {        # mut: a changeable local copy
  while n > 0 { n -= 1 }
}

fn add_tax(&price) {         # &: changes the caller's variable
  price = price * 1.2
}
mut cost = 100
add_tax(&cost)               # cost is now 120
cost.add_tax()               # method style passes &cost automatically
```

`&` lends the variable to the function: the value is moved in (no copy), changed in place, and moved back when the function returns. Changes are kept even if the function raises an error. The language checks that `&` is used exactly where a function changes its argument.

### Typed functions and `#strict`

Parameters and return values can declare types, in functions, methods and lambdas alike:

```lube
fn scale(by: Number, &shape: Rect): Bool { ... }
fn greet(name: str = "you"): str => "hi " + name
fn next(n: int32): int32 => n + 1          // next(5) is int32(6)
imut double = fn(x: Number): Number => x * 2
```

A type is any type name (`str`, `String`, `Number`, `Bool`, `Object`, `Map`, `List`, `Function`, `Range`, the sized integers), a typed list such as `str[]`, `Map[K, V]`, or a class name. They are checked on every call:

- An argument of the wrong type is refused at the call: `scale("x")` gives *parameter 'by' of scale() is a Number, so it cannot take a str*.
- The result must have the return type, and a function with a return type must return a value on every path: *forgets() must return a Number, but it ended without returning a value*.
- `List` and `Map` accept any list or map, the way `x is List` does. `str[]` and `Map[str, Number]` accept only that exact kind, and a class accepts its subclasses.
- A plain whole number becomes the integer type a parameter or result asks for. Through `&` nothing converts: the caller's variable must already have the type.
- A typed `mut` parameter keeps its declared type, so `mut o: Object` can later hold any object.

Without types, a function accepts and returns anything, as before. To make types required, start a file with the line `#strict`:

```lube
#strict
fn area(w: Number, h: Number): Number => w * h
fn report(name: str) {                    // no return type: returns nothing
  print(name, area(2, 3))
}
```

In a `#strict` file every parameter needs a type, and a function without a return type returns nothing (`return value` in it is an error). `#strict` must come before any code (comments are fine) and applies to that file only, not to the files it imports. Run `lube --check file.lube` to find these errors without running the program.

### State and objects

State lives in plain values. Functions that change state take it with `&`, and method syntax supplies it:

```lube
fn account(owner) => {owner: owner, balance: 0}
fn deposit(&acct, amount) { acct.balance += amount }

mut acct = account("ada")
acct.deposit(50)              # same as deposit(&acct, 50)
print(acct.balance)           # 50
```

If an object has a key with the method's name, `obj.key()` calls the function stored there instead. A class instance's own methods come first.

### Closures

A closure captures a **copy** of each local variable it uses, made when the closure is created:

```lube
fn make_multiplier(factor) => fn(x) => x * factor
imut triple = make_multiplier(3)
print(triple(7))     # 21
```

Closures can read what they captured but not change it, because it's their own copy. Trying to is an error that explains this. Put changing state in a value and pass it with `&` instead.

Top-level variables are globals, which every function sees live. A global `mut` is the simple way to keep script-wide state, and top-level functions can call each other in any order.

### Lists and objects

```lube
mut xs = [1, 2, 3]
xs.push(4)
xs[0] = 10
print(xs[-1], len(xs), xs.slice(1, 3), 2 in xs)

mut user = {name: "Ada", tags: []}
user.email = "ada@example.com"          # add or change a field
user.tags.push("admin")                 # change a nested value in place
print(user.name, user["email"], get(user, "phone", "none"))   # user.phone alone is an error
```

Objects remember insertion order. Keys can be `str`, numbers or booleans. Reading a key that isn't there is an error, so use `has(obj, key)` or `get(obj, key, default)` when it might be missing.

A **map** is like an object, but its keys can be any value, including lists and objects, compared by contents (all but `nan`, which is not equal to itself: storing under it is an error). `Map[K, V]` makes one that checks its key and value types:

```lube
mut scores = Map[str, Number]
scores["ada"] = 3
scores[1] = 2            // error: this Map[str, Number] has str keys, not a Number
scores["bob"] = "high"   // error: this Map[str, Number] can only hold Number values, not a str

mut seen = Map           // any keys and values
seen[[1, 2]] = "pair"
print(seen[[1, 2]], keys(scores), values(scores))   // pair ["ada"] [3]
```

`keys` and `values` of a typed map are typed lists (`str[]` and `Number[]` here), and `for key, value in map` works as it does for objects.

### Classes

Every class is an object type: `Object` is the base of all classes.

```lube
class Animal {
  mut name = "animal"              // fields, each with a default value
  mut legs = 4
  fn speak() => "{this.name} makes a sound"
  fn rename(n) { this.name = n }   // methods can change this
}

class Dog extends Animal {
  mut tricks = str[]
  constructor(name) {              // optional; runs on Dog(...)
    super()                        // the parent's constructor
    this.name = name
  }
  fn speak() => super.speak() + ": woof"
  fn learn(trick) { this.tricks.push(trick) }
}

mut rex = Dog("rex")
rex.learn("sit")
print(rex)                  // Dog {name: "rex", legs: 4, tricks: ["sit"]}
print(rex.speak())          // rex makes a sound: woof
print(rex is Animal)        // true
```

- **Fields are fixed and typed.** An instance has exactly the fields its class declares, and each keeps the type of its default: `rex.age = 3` and `rex.name = 5` are both errors.
- **Instances are values.** `mut other = rex` copies (cheaply, with copy-on-write), so changing `other` leaves `rex` alone. Instances compare by contents.
- **A method can change `this` only when its receiver can change.** `rex.rename("max")` works on a `mut`, but on an `imut` it is an error.
- A bare class name is a default instance (`mut pet = Animal` calls `Animal()`), and a `mut` holding an `Animal` also accepts a `Dog`.
- Methods and constructors can declare parameter and return types like any function (see Typed functions above). `this` never needs one.
- `delete` and `clear` refuse instances: an instance always has every field its class declares.

### Reflection

A program can look at its own classes, functions and globals:

```lube
mut rex = Dog("rex")
imut C = class_of(rex)              // the class itself: prints as <class Dog>
print(C.name, type(C))             // Dog Class
print(parent_of(C))                // <class Animal>
print(fields(rex))                 // [{name: "name", type: "str"}, {name: "legs", type: "Number"}, ...]
print(methods(C))                  // ["speak", "learn", "rename"]: inherited ones too

fn scale(by: Number, &shape: Rect): Bool => ...
print(signature(scale))
// {name: "scale", params: [{name: "by", type: "Number", mode: "imut", has_default: false},
//  {name: "shape", type: "Rect", mode: "&", has_default: false}], returns: "Bool", builtin: false}
print(signature(C, "learn"))       // a method's (without `this`); signature(C) is the constructor's

imut f = "name"
print(get_field(rex, f))           // rex
set_field(&rex, f, "max")          // checked against the field's declared type
print(call_method(rex, "speak"))   // a method by name
print(has_method(rex, "fly"))      // false

print(classes())                   // [<class Animal>, <class Dog>, ...]
imut D = find_class("Dog")          // a class from its name
imut fido = D("fido")
print(globals())                   // the program's global names, in order: ["Animal", "Dog", ...]
```

- A class is a value: it prints as `<class Dog>`, `type()` calls it `Class`, `c.name` is its name, and calling it makes an instance. Classes compare by identity and can be map keys. A class's own name alone, `Dog`, still makes a default instance; a variable holding a class, like `C` above, is the class itself.
- `fields`, `methods`, `parent_of` and `signature(c, "method")` take a class or an instance.
- In `signature`, a parameter with no declared type has type `"any"`, and `returns` is `"any"` when no return type was written (`"nothing"` in a `#strict` file).
- `call_method(x, name, ...)` calls a method of `x`'s class, a function stored in one of its fields, or a global function as `x.name(...)` would. A method called this way can't change `x`.

### Reactivity: `on`

An `on` block runs whenever a `mut` changes, right after the change:

```lube
mut score = 0
mut lives = 3

on score (old, new) {                  // the value before and after
  if new > old { print("+", new - old) }
}

on score {
  print("score changed to", score)
}

on score, lives {                      // when any of these changes
  redraw()
}

on score (old, new) when new > old {   // only when the condition holds
  print("+", new - old)
}

on player.hp (old, new) {              // a field: runs only when hp itself changes
  if new <= 0 { print("game over") }
}

score += 10      // + 10, score changed to 10, redraw()...
score = 10       // the same value: nothing runs
```

`on` also works inside functions, methods and constructors, where it can watch local variables and fields of `this` as well as globals:

```lube
class Player {
  mut hp = 10
  mut name = "ada"
  fn fight(enemy) {
    mut hits = 0
    on this.hp (old, new) when new <= 0 { print(this.name, "is down after", hits, "hits") }
    on hits { print("hit", hits) }
    while this.hp > 0 {
      this.hp -= enemy.attack()
      hits += 1
    }
  }
}
```

A block inside a function runs on that function's own frame. It reads and changes the function's variables directly, not a copy as a closure would, so a block can keep a count or update other state. It lasts as long as the block of code it's declared in: until the function returns, or until the end of the `if`, loop body or `{ }` around it. Each call gets its own blocks.

- Any change counts: an assignment (`score = 5`, `score += 1`), a change inside the value (`items.push(x)`, `player.hp -= 1`, `grid[r][c] = 1`), or a function changing it through `&` (`heal(&player)`, `player.heal()`). Assigning the value it already has is not a change.
- Blocks run in the order they were declared, after everything a call lent with `&` is back.
- A block's own changes don't run it again, so `on count { count = 0 }` can't loop. A block can change other watched muts, and their blocks run.
- An error in a block reaches the code that made the change, like an error in a function it called. A change made by a call that then fails doesn't run the blocks.
- `on` watches `mut`s: globals, a function's own locals and `&` or `mut` parameters, and `this` in a method. Watching an `imut`, a function, a variable a closure captured (it can't change), or a variable that doesn't exist is an error. So is a field that isn't there when the block is declared. A field that's missing before or after a change is not a change.
- A block inside a function that watches a global also runs when another function changes it. If the block uses a variable the function has lent out with `&` at that moment, running it is an error.
- In a `#strict` file, `(old, new)` need types: `on score (old: Number, new: Number)`.
- With hot reload, a changed file's top-level `on` blocks replace the old ones.

### Components: `fn ... component`

A component is a function whose frame outlives its call. Its `mut`s are its state, the `fn`s in its body are its handlers, its `on` blocks are its effects, and what it returns is its view. The body runs once, when the component is made. The view is worked out again each time it's asked for, from the state as it is then, and so are the component's `imut`s:

```lube
fn Card(title) component {
  mut open = false
  mut clicks = 0
  on open (old, new) { print("open:", new) }       // an effect: runs when open changes
  on leave { print(title, "leaves") }              // runs once, at c.leave()
  fn toggle() {                                    // a handler: changes the card's own muts
    open = not open
    clicks += 1
  }
  fn add(n) => clicks += n
  imut label = "{title} ({clicks})"                 // an imut: worked out again with each view
  return {title: label, open: open, clicks: clicks, onclick: toggle}
}

imut c = Card("Lube")
c.toggle()                 // open: true
print(c.view())            // {title: "Lube (1)", open: true, clicks: 1, onclick: <handler toggle>}
imut h = c.toggle           // a handler is a function: kept, passed on, called later
h()                        // open: false
print(c.add(10))           // 12
c.leave()                  // Lube leaves
```

- A handler runs on the component's frame, as an `on` block in a function does, so it changes the component's muts themselves. A closure gets copies and can't. A handler can call the component's other handlers, wherever they are written, and the body can call them too.
- An `imut` at the top of the body belongs to the view: it is worked out again, in order, before each view. So `imut total = sum(prices)` is always up to date. Only the view sees it: a handler, an effect, or the body itself that uses one is an error. A value they need is a `mut`, or is worked out where it is used.
- `c.view()` runs the `return` expression again. `c.name(...)` calls a handler, and `c.name` is the handler as a function. A view that holds a handler, like `onclick: toggle` above, is how a page calls back into its component: the `web` plugin serves components as pages (see [Web pages](plugins.md#web-pages-web)).
- `c.leave()` runs its `on leave` blocks; after that, its view and handlers are gone. Leaving twice does nothing.
- A component can hold other components in its muts, a list of them for instance, and its handlers can call theirs.
- A handler doesn't keep its component alive: once nothing else holds the component, calling the handler is an error. So a component can keep its own handlers in its muts with no cycle, and with no garbage collector nothing is left over.
- The rules:
  - A component is declared at the top level of a file.
  - Its parameters, and its handlers', are plain: no `&`, `mut` or defaults. Neither has a return type.
  - Its body ends with `return` and the view, and returns nowhere else.
  - Its `on` blocks watch its own muts; a global is watched at the top level of the file.
  - A handler can't call itself, and a component can't leave while one of its blocks is running.
  - Inside a component, `view` and `leave` are its own names: a handler can't use them, and `on leave` is the leave block.
- A component isn't data, so it can't be sent to another isolate. It prints as `<component Card>`, and its type is `Component`.

### Concurrency: isolates and channels

A program can use every core. `spawn` runs a function in an *isolate*: a separate interpreter, with its own heap and globals, on its own thread. Isolates share no values (Lube's values are copies anyway), so there are no locks and no data races, and each one runs at full speed. They talk through *channels*:

```lube
fn worker(jobs: Channel, results: Channel) {
  for n in jobs {                       // until jobs is closed
    results.send(heavy(n))
  }
}

imut jobs = channel()
imut results = channel()
imut pool = [spawn(worker, jobs, results), spawn(worker, jobs, results)]
for n in 0..100 { jobs.send(n) }
jobs.close()
for w in pool { w.join() }
print(sum(results.take(100)))

imut squares = parallel_map(list(1..=1000), square)   // f on every core, results in order
print(spawn(add, 2, 3).join())                       // 5: join() gives the function's result
```

- `spawn(f, args...)` starts the top-level function `f` (declared with `fn` at the top of a file) and returns an `Isolate`. `iso.join()` waits for it and gives a copy of its result; if `f` failed, `join()` raises its error. An error nobody joins is reported when the isolate ends.
- `channel()` is a queue; `channel(n)` holds at most `n` values, so `send` waits while it is full. `ch.send(v)` copies `v` in; `ch.receive()` waits for a value; `ch.try_receive(default)` never waits; `ch.take(n)` gives `n` values as a list; `ch.close()` ends it, and `for v in ch` reads until then.
- What can be sent: numbers, text, bytes, lists, maps and objects, class instances, ranges, and channels themselves (that is how isolates find each other). Functions and open files can't, and sending deep values copies them.
- A new isolate runs the program's declarations: its functions, classes, imports and `on` blocks. A global variable gets its value the first time code in the isolate uses it, so a global that starts isolates or reads a big file costs nothing in a worker that doesn't touch it.
- **Deadlocks are errors, not hangs.** When an isolate would wait (on a channel, or a join) while every other isolate is already waiting, nothing could ever wake it, so it gets *deadlock: every isolate is waiting* instead. A forgotten `close()` shows up at once.
- The program ends when the main program and every isolate it started have finished. An isolate still waiting then gets the deadlock error.
- `cores()` tells how many cores the machine has. `Channel` and `Isolate` are types like any other (`fn worker(jobs: Channel)`), and `Channel` alone makes a new channel.

On a 10-core machine, `parallel_map` over 40 heavy calls runs 4.8× faster than `map`.

### Bytes and time

`Bytes` holds raw bytes: a save file, an asset, a network packet. It is a value like a list: `b[i]` is a byte (a whole Number from 0 to 255), it changes in place, and a copy is a separate value (copied only when one of them changes).

```lube
mut b = Bytes("hi")             // also Bytes(n) (n zeros), Bytes([1, 2, 3]), Bytes() or just Bytes
b[0] = 72
push(&b, 33, "!?")              // a byte, a str's bytes, or more Bytes
print(b, len(b), b.decode(), b.hex())   // Bytes(48 69 21 21 3f) 5 Hi!!? 486921213f
print(b + Bytes([0]), b.slice(1, 3), 33 in b, "!?" in b)
for x in b { print(x) }
```

Binary formats use `pack` and `unpack`, with a format: `u8`, `i8`, `u16`, `i16`, `u32`, `i32`, `u64`, `i64`, `f32` or `f64`. They are little-endian, the order of every common CPU; add `be` for big-endian (`u32be`), the order of network protocols. `u64` and `i64` read as `uint64` and `int64`, so no bit is lost.

```lube
mut packet = Bytes()
packet.pack("u16be", 0)                // room for its length, filled in below
packet.pack("u8", 7)                   // each one added at the end
packet.pack("f32", player.x)
packet.pack("u16be", len(packet), 0)   // written at a position, over what is there (past the end, it grows)
imut x = packet.unpack("f32", 3)        // the number at byte 3
```

For code that reads or writes much of it: `b.clear()` empties `b` and keeps its memory for what comes next, `b.number(fallback)` is `num(b.decode(), fallback)` without the str in between, `b.wyhash(seed?)` is a fast 64-bit hash (a `uint64`), and `b.crc32c()` is the checksum that many file formats and protocols use.

For a game loop, `now()` is a steady clock in seconds (to the microsecond), and `sleep(seconds)` waits:

```lube
mut last = now()
while running {
  imut t = now()
  update(t - last)
  last = t
  sleep(max(0, 1 / 60 - (now() - t)))
}
```

### Money: `m`

```lube
imut price = m(19.99)                   // $19.99: in the default currency, USD until currency() sets another
print(m(0.1) + m(0.2) == m(0.3))       // true: exact, as 0.1 + 0.2 == 0.3 is not
imut tax = price * 0.0725               // $1.45: a Number joins in, and the result rounds half up to the cent
print(price + tax, (price + tax) * 3)  // $21.44 $64.32
print(m(100).split(3))                 // [$33.34, $33.33, $33.33]: shares that add up to the cent
currency("PHP")                        // or currency("₱"): m() without a currency is in pesos now
print(m(1500), m(5, "EUR"), m(1234.5, "JPY"))   // ₱1,500.00 €5.00 ¥1,235
print(m(10, "USD").to("PHP", 58.25))   // ₱582.50
```

`m(amount, currency?)` (or `Money(...)`) makes an amount of money: a count of the currency's smallest unit (cents, yen, fils), held exactly in 64 bits, so sums never drift as floating point's do. The amount is a Number, a sized integer, or text (`m("19.99")`, `m("1,234.50")`). A Number counts as the decimal it is written as: `m(2.675)` is `$2.68`, though the double nearest 2.675 is a little less. The currency is an ISO code (`"EUR"`, any case) or a symbol (`"€"`, `"₱"`, `"R$"`); without one it is the default, which `currency("PHP")` sets and `currency()` gives (each isolate starts with its spawner's). `Money` alone is zero in the default currency.

- Money adds to and subtracts money of its currency, or a Number (in that currency): `price + 1`. It multiplies and divides by Numbers, rounding half up (away from zero) to the smallest unit; money divided by money of its currency is a Number (`m(10) / m(4)` is 2.5), and `%` works as for Numbers. It compares with money of its currency and with Numbers. Money of two currencies doesn't mix: `m(1) + m(1, "EUR")` is an error, and `to("EUR", 0.92)` converts at a rate.
- It prints as `$1,234.50`, `-€0.25`, `¥1,235`, `CHF 5.00`, in text and in interpolation; `format({symbol, code, thousands, decimal})` prints it another way (`{code: true}` gives `USD 1,234.50`, `{thousands: ".", decimal: ","}` gives `$1.234,50`, `{symbol: false}` leaves it out).
- `split(n)` gives n shares as equal as can be, and `allocate(ratios)` shares in proportion (`m(100).allocate([1, 2])` is `[$33.33, $66.67]`); both add up exactly to the amount, the leftover units going to the shares that lost most to rounding. `round(decimals?)` rounds to whole units (or that many decimals), half up.
- Properties: `amount` (a Number), `units` (in the smallest unit: `m(19.99).units` is 1999), `currency` (its code), `symbol` and `decimals`. `abs`, `sum`, `min`, `max` and `sort` take money, and `Number(x)` gives its amount.
- The currencies are ISO 4217's, with their decimals (JPY and KRW have none, BHD, KWD and JOD three). `add_currency("BTC", "₿", 8)` adds one of one's own: a code, a symbol and its decimals.
- An amount holds up to 2⁶³ of its smallest unit (92 quadrillion dollars); a result past that is an error, as is money that is nan or infinite.

### Errors

```lube
try {
  risky()
} catch err {
  print("failed:", err)
}

throw "something broke"                  # throw any value
throw {code: 404, message: "not found"}
```

Runtime errors such as `1 / 0`, a bad index or an undefined variable can be caught. The caught value is the message, as a `str`. An uncaught error prints its location and a traceback:

```
average.lube:2: error: division by zero
    2 |   return a / b
traceback (innermost call first):
  at divide (average.lube:2)
  at average (average.lube:5)
  at <script> (average.lube:8)
```

Runaway recursion is a catchable error too, and its traceback folds the repeats:

```
countdown.lube:3: error: stack overflow: too much recursion
    3 |   return countdown(n - 1)
traceback (innermost call first):
  at countdown (countdown.lube:3)
  ... repeated 106251 more times
  at launch (countdown.lube:5)
  at <script> (countdown.lube:6)
```

### Modules

```lube
import "vector"      # runs vector.lube (next to this file) once
```

Imported files share the global scope, so their top-level functions and variables become available. A file runs once, however its path is spelled (`lib/x` and `./lib/../lib/x` are the same file).

### Packages

A bigger program can keep its parts apart in packages. A package is a folder: every file in `lube/geometry/` starts with the line `package lube.geometry`, and together those files are the package. Its names belong to it, so two packages can both have a `Point` or a `len`:

```lube
// lube/geometry/point.lube
package lube.geometry
class Point { ... }
fn _round(x: Number) => ...          // names starting with _ stay inside the package

// lube/geometry/area.lube
package lube.geometry
fn area(p: Point): Number => ...     // the package's other files need no import

// main.lube
import lube.geometry.Point           // one name
import lube.geometry.area as size    // ...under another name
import lube.text.*                   // every public name of a package
import lube.geometry                 // the package itself: geometry.Point, geometry.area(p)
import lube.geometry as geo          // ...under another name

imut p = Point(3, 4)
print(size(p), geometry.area(p), p is geo.Point)
```

- Packages are found from the main program's folder, then from the folders listed in `LUBE_PATH` (separated by `:`, or `;` on Windows). Importing anything from a package loads its whole folder, once.
- Inside a package, a name means: an imported name, else one of the package's own, else a built-in. So a package can define its own `len` without affecting anyone else.
- A file's own top-level names come before those of `import x.*`: with `import web.*`, a file's own `header` or `mut b` is its own, and `web.header` is still there by name. Importing one name the file declares too (`import web.div` next to `fn div()`) is an error.
- `import "file"` still works as before: a file without a package line shares the importer's names. A file that has one keeps its names to itself, however it is imported.
- Package imports go at the top level of a file. A missing package or name, a private name, or a file in a package's folder whose package line disagrees, is an error before the program runs.
- Isolates, hot reload and `lube --build` all handle packages: a built executable carries the package files it uses.
