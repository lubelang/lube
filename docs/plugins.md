# Built-in Plugins & Plugin Authoring

[← Back to README](../README.md) · [Language](language.md) · [Systems](systems.md) · [Native & Tooling](native-and-tooling.md) · [Plugins](plugins.md) · [Stdlib](stdlib.md) · [Embedding & Mobile](embedding-and-mobile.md) · [Architecture & Testing](architecture-and-testing.md)

## Plugins: files, sockets, sound, graphics, maths, machine learning, JSON and web pages

Some of Lube comes as plugins: packages written in C, loaded when a program imports them, so a program that uses none of them doesn't load them. `make` builds those that come with Lube into `plugins/` next to `lube`: `fs` for files and folders, `net` for sockets, `audio` for sound, `gfx` for 2D graphics, and `gfx3d` for 3D software rendering; `math`, `cmath`, `statistics` and `random`, Python's modules of those names; `array`, `nn`, `learn` and `llm`, which do what numpy, PyTorch, scikit-learn and llama.cpp do; `json` for JSON; `web` for web pages; and `mem`, `ffi`, `sys` and `sync` for systems-level programming. They are imported as any package is:

```lube
import fs.*                // open, exists, list_dir...: their names, bare
import net                 // net.tcp_listen(7777), net.Socket
import audio as sfx        // sfx.Sound("jump.wav")
import gfx.*               // window(320, 180), image(16, 16), rgb(255, 128, 0)...
import math.*              // sqrt, gamma, fsum, comb... as Python's math
import array as np         // np.zeros(3, 4), np.solve(a, b): Arrays, as numpy's
```

A plugin's types (`File`, `Socket`, `Sound`, `Voice`, `Image`, `Window`, `Complex`, `Array`, `Tensor`...) work as classes do: `x is Socket`, `fn send_all(s: Socket)`, `class_of(x)`, `methods(x)`. Their objects are the plugin's: a copy shares the one file or socket, and they stay in the isolate that made them. Anyone can write a plugin: see Writing a plugin below.

## Files and folders: `fs`

```lube
import fs.*                     // or import fs: fs.open(...), fs.File
```

`open(path, mode)` gives a `File`. The mode is `"r"` (read, the default), `"w"` (write, emptied first), `"a"` (add at the end) or `"r+"`, `"w+"`, `"a+"` (read and write). Files are always read and written as bytes, with no translation of line endings.

```lube
imut f = open("level1.dat")
imut header = f.read(16)         // up to 16 bytes, as Bytes; f.read() reads the rest
imut name = f.read_line()        // a line as a str, without "\n" or "\r\n"; an error at the end
f.seek(-4, "end")               // from "start" (the default), "current" or "end"; f.tell() says where
print(f.size(), f.eof())
f.close()                       // or let it go: a file closes when nothing holds it

imut log = open("log.txt", "a")
log.write("started\n")          // a str or Bytes; returns how many bytes were written
log.flush()
```

Copies of a `File` share one open file; `close()` closes it for all of them, and using it after that is an error. Whole files: `read_bytes(path)` and `write_bytes(path, bytes)`, or `read_file`, `write_file` and `append_file` for text.

To read much of a file in pieces, `read_into(&b, f, n)` adds up to `n` bytes of `f` to the end of `b`, with no copy in between, and returns how many there were (fewer at the end of the file). `read_into(&b, f, n, at)` takes them from position `at`, and `f` goes on reading where it was.

Folders: `exists(path)`, `is_dir(path)`, `list_dir(path)` (the names in it, sorted), `make_dir(path)` (with the folders above it, and nothing to do if it is there), `remove_file(path)` (a file or an empty folder), `rename_file(from, to)` (replacing `to`) and `file_size(path)`. An error says what went wrong: *cannot open 'save.bin': No such file or directory*.

## Sockets: `net`


TCP for connections and UDP for packets, made for game loops (`import net.*`, or `import net` for `net.tcp_listen(...)`). Nothing waits unless asked to: `accept()`, `receive()` and `packets()` give what has arrived, and an empty list or `Bytes` when nothing has. Each takes the seconds to wait for something first, and `poll(sockets, seconds)` waits until any of them has something to read, so a server sleeps between frames instead of spinning:

```lube
import net.*
imut server = tcp_listen(7777)            // every address of this machine; tcp_listen(7777, "127.0.0.1") for just this one
mut clients = []
while true {
  for c in server.accept() { push(&clients, c) }
  for c in clients {
    imut msg = c.receive()                // Bytes: what has arrived, maybe part of a message, maybe nothing
    if len(msg) > 0 { c.send(msg) }      // send takes Bytes or a str
  }
  clients = clients.filter(fn(c) => c.is_open())   // closed by the other side: is_open() is false
  poll(clients + [server], 1 / 60)       // wait for the next message or the next frame
}
```

```lube
imut c = tcp_connect("example.com", 80)   // waits up to 10 seconds; tcp_connect(host, port, seconds)
c.send("GET / HTTP/1.0\r\nHost: example.com\r\n\r\n")
mut page = Bytes()
while c.is_open() { page += c.receive(INF) }   // INF: wait as long as it takes
print(page.decode())
```

- TCP is a stream: one `send` can arrive as several `receive`s, and several as one. Put the length first (`b.pack("u16be", len(msg))`) and collect `Bytes` until a whole message is there.
- `c.send(data)` sends all of it and returns `true`, or `false` once the other side has closed the connection; then `c.receive()` is empty and `c.is_open()` is `false`. Connections send at once (no Nagle delay), as games want.
- UDP: `udp_open(port?, host?)` (port 0, the default, lets the system choose), `u.send_to(host, port, data)`, and `u.packets(seconds?)`, every packet that has arrived as `{data, host, port}`: reply with `u.send_to(p.host, p.port, ...)`. `u.receive()` gives just the next packet's bytes. Packets can be lost or come out of order, and should stay under about 1200 bytes.
- `s.port()` is the socket's own port (useful after port 0), `c.peer()` the other side of a connection (`"203.0.113.9:52431"`), `s.close()` closes it, and a socket also closes when nothing holds it.
- An isolate can wait as long as it likes (`receive(INF)`, `accept(INF)`) without holding up the others. A socket stays in the isolate that made it: it cannot be sent.
- `tcp_connect` tries a host's IPv4 addresses first, then IPv6; to listen on IPv6, give the host `"::"`. Errors say what happened: *tcp_connect(): cannot connect to 127.0.0.1 port 7777: Connection refused*.

## Sound: `audio`


A `Sound` holds samples: from a WAV file, or made by the program (`import audio.*`, or `import audio` for `audio.Sound(...)`). Playing one gives a `Voice`, and any number of voices (up to 64 at once) are mixed on a thread of their own, so the game loop never waits for sound.

```lube
import audio.*
imut jump = Sound("jump.wav")            // or Sound(bytes): a WAV file read some other way
imut music = Sound("theme.wav").loop(0.6)   // loops until stopped; 0.6 is its volume
jump.play()                             // fire and forget: it plays on, held or not
imut engine = Sound("engine.wav").loop()
engine.set_speed(1 + speed / 100)       // faster is higher, as on tape
engine.set_pan(-0.5)                    // -1 left, 0 both sides, 1 right
engine.set_volume(0.3)                  // changes take a few milliseconds: no clicks
music.stop()                            // fades out at once
```

Sounds can be made from numbers, from -1 to 1, 44100 a second unless told otherwise:

```lube
mut samples = Number[]
for i in 0..4410 { push(&samples, sin(2 * PI * 880 * i / 44100) * (1 - i / 4410)) }  // a falling ping
imut ping = Sound(samples)               // Sound(samples, rate, 2) for stereo: left, right, left, ...
ping.play(0.5, 1)                       // volume 0.5, on the right
write_bytes("ping.wav", ping.to_wav())  // a 16-bit WAV file of it
```

- `Sound(...)` reads WAV files of 8, 16, 24 or 32-bit PCM or 32 or 64-bit floats, mono or stereo, at any rate (each voice is resampled as it plays). `s.duration()` (seconds), `s.rate()`, `s.channels()` and `s.samples()` describe it; `Sound()` is silence.
- `s.play(volume?, pan?)` and `s.loop(volume?, pan?)` give a `Voice`: `v.stop()`, `v.is_playing()`, `v.set_volume(x)`, `v.set_pan(x)` and `v.set_speed(x)` (0 holds it where it is). A volume goes from 0 to 1 (as recorded), or up to 16 for louder. With 64 playing, a new voice takes the place of the oldest that would end on its own.
- `stop_all()` stops them all, `set_volume(x)` sets the volume of everything, and `device()` says what sound comes out of.
- Sound needs no library to build Lube: it uses what the system has, loaded when the first sound plays (so a program that plays none never touches it). That is Audio Queue on macOS, ALSA on Linux and the Raspberry Pi, and waveOut on Windows. Without one (a server, no sound card, or `LUBE_AUDIO=none`), sounds play in silence, taking their time and ending as they would. The static Linux binary from the releases is always silent (its plugins are inside it, and a static program cannot load ALSA): build Lube with `make` to have sound there.
- When the program ends, its sounds stop: a script that only plays a sound should wait for it with `sleep(s.duration())`. Sounds and voices belong to the isolate that made them, but any isolate can play sounds.

## Graphics: `gfx`

2D graphics drawn by Lube itself, pixel by pixel: shapes, images (scaled, flipped, turned, faded), text in a built-in pixel font, and PNG files read and written. An `Image` is pixels in memory, so a server with no screen can draw too. A `Window` is an image the screen shows: on a computer, in a window of its own; on a phone, filling the screen (see [Phones: Android and iOS](embedding-and-mobile.md#phones-android-and-ios)).

```lube
import gfx.*
imut win = window(320, 180, "Space", 3)               // 320 by 180 pixels, each shown as 3 by 3
imut ship = load_image("ship.png")                    // or load_image(bytes)
mut x = 160
while win.is_open() {
  for e in win.events() {                            // what happened since the last frame
    if e.kind == "key_down" and e.key == "escape" { win.close() }
    if e.kind == "mouse_down" { x = e.x }            // a click, or a finger on a phone
  }
  if win.key_down("left") { x -= 2 }                 // held down now
  win.clear()                                        // black
  win.draw(ship, x, 80, {rotate: 90, scale: 2})
  win.fill_circle(40, 40, 10, color("orange"))
  win.text("score: 10", 4, 4, rgb(255, 255, 0))
  win.present()                                      // shows the frame, then waits for the next (60 a second)
}
```

- Colors are Numbers, `0xAARRGGBB`: `rgb(255, 128, 0)`, `rgba(255, 128, 0, 128)` (half transparent), or `color("orange")` (black, white, red, green, blue, yellow, cyan, magenta, gray, orange, purple, brown, pink, transparent) and `color("#ff8000")` (`#rgb`, `#rrggbb` or `#rrggbbaa`). What is drawn goes over what is there, as its transparency says.
- `image(w, h, color?)` makes an image (transparent, unless given a color). Images and windows draw the same way: `clear(color?)`, `pixel(x, y)` (0 outside the edges), `set_pixel(x, y, color)`, `line`, `rect` and `fill_rect(x, y, w, h, color)`, `circle` and `fill_circle(x, y, r, color)`, `fill_triangle(x1, y1, x2, y2, x3, y3, color)`, and `text(s, x, y, color?, scale?)` (white, 1). What falls outside the edges is left out.
- `draw(img, x, y, options?)` draws an image (or a window) with its top left at `x, y`. The options: `part: [x, y, w, h]` (a sprite of a sheet), `scale`, `scale_x`, `scale_y`, `flip_x`, `flip_y`, `rotate` (degrees, clockwise, around its middle) and `alpha` (0 to 1).
- `copy()`, `crop(x, y, w, h)`, `width()` and `height()`; `to_png()` gives the PNG file's `Bytes`, and `save_png(path)` writes it. `load_image` reads every kind of PNG (gray, RGB, palette, with alpha, 1 to 16 bits, interlaced), and says what is wrong with one it can't. `text_size(s, scale?)` is `[width, height]` in pixels (6 by 10 a letter).
- One window at a time: `window(w, h, title?, scale?)`. `win.events()` is a list of `{kind, ...}`: `key_down` (`key`, `repeat`), `key_up`, `text` (`text`, what was typed), `mouse_move`, `mouse_down` and `mouse_up` (`x`, `y` in the window's pixels, `button`: 1 left, 2 right, 3 middle), `wheel` (`dx`, `dy`), `touch_down`, `touch_move` and `touch_up` (`id`, `x`, `y`: on a phone the first finger works the mouse too), `focus`, `blur` and `close` (the close button: the window closes). `win.key_down(name)` and `win.mouse()` (`{x, y, left, right, middle}`) say what is held now, and `keys()` lists the keys' names.
- `win.present()` keeps to 60 frames a second (`win.set_fps(n)`; 0 for no waiting). `win.set_title(s)`, `win.close()`, `win.is_open()`. A window is drawn by the program, so it stays sharp at any scale: the screen shows each pixel as a square of whole pixels where it can.
- `win.set_fullscreen(true)` fills the screen with it (its pixels as large as fit, black around them), and `false` makes it a window again; `win.is_fullscreen()` says which (on macOS, the window's green button changes it too). `win.show_cursor(false)` hides the mouse's arrow over the window.

Game controllers are numbered from 0, in the order they connect, and their buttons are named by where they are, as on an Xbox controller: `a` at the bottom, `b` on the right, `x` on the left, `y` at the top (on a PlayStation controller, cross, circle, square and triangle):

```lube
for e in win.events() {
  if e.kind == "pad_connected" { print("controller", e.pad, "is", e.name) }
  if e.kind == "pad_down" and e.button == "a" { jump() }
}
imut p = win.pad(0)                                   // controller 0 now
x += p.left_x * speed                                // a stick: -1 to 1 (right and down are more)
if p.right_trigger > 0.5 { fire() }                  // a trigger: 0 to 1
```

- Events: `pad_connected` (`pad`, `name`), `pad_disconnected` (`pad`), `pad_down` and `pad_up` (`pad`, `button`). Controllers already connected when the window opens come as `pad_connected` too, in its first events.
- `win.pads()` lists the numbers of those connected. `win.pad(n)` is `{connected, name}`, a Bool for each button (`a`, `b`, `x`, `y`, `left_shoulder`, `right_shoulder`, `back`, `start`, `guide`, `left_stick`, `right_stick`, `up`, `down`, `left`, `right`), and the axes as Numbers: `left_x`, `left_y`, `right_x`, `right_y` (with the middle fifth of each stick, where a stick at rest is never quite still, as 0) and `left_trigger`, `right_trigger`. A trigger pressed past half way is also a button, `left_trigger` or `right_trigger`, for `pad_down`. `pad_buttons()` lists the names.
- They come from what each system has: XInput on Windows (Xbox controllers, and the many that work as one), GameController on macOS and iOS (Xbox, PlayStation, Switch and MFi controllers), the kernel's own on Linux (the controllers it knows: Xbox, PlayStation, Switch, Steam and most others), and Android's.
- Windows need no library to build Lube: they use what the system has, loaded when the first window opens. That is Cocoa on macOS, X11 on Linux and the Raspberry Pi, and Win32 on Windows. With `LUBE_GFX=none` a window is shown nowhere (on a server, or in tests: everything works but the screen), and the static Linux binary from the releases has no windows (it can still draw images and save them).

## 3D Graphics: `gfx3d`

A deterministic, zero-dependency C99 software 3D pipeline that renders directly onto any `gfx.Window` or `gfx.Image` (`import gfx3d.*` or `import gfx3d`) and samples `gfx.Image` buffers directly as UV textures—so live 3D windows, mobile apps, and headless server PNG renders (`img.save_png(...)`) produce pixel-identical results everywhere.

```lube
import gfx.*
import gfx3d.*

imut win = window(320, 200, "3D Cube", 3)
imut ren = Renderer()
imut cam = Camera({fov: 1.0, near: 0.1, far: 50.0})
imut box = cube(1.4)
mut t = 0.0

while win.is_open() {
  for e in win.events() {
    if e.kind == "key_down" and e.key == "escape" { win.close() }
  }
  t += 1.0 / 60.0
  cam.orbit(t * 0.7, 0.35, 4.0, [0, 0, 0])
  ren.clear(win, rgb(16, 20, 32))
  ren.draw_mesh(win, box, cam, {
    transform: rotate_x(t * 0.5),
    color: rgb(240, 140, 60),
    mode: "lit"
  })
  win.present()
}
```

- **Vectors & Matrices (`Vec3`, `Mat4`):** Every function accepting a 3D vector takes either a `Vec3(x, y, z)` or a `[x, y, z]` list. `Vec3` supports `+`, `-`, unary `-`, `*` (scalar or component-wise), `/`, `==`, `!=`, `.x`/`.y`/`.z`, `v[0..2]`, `dot`, `cross`, `length`, `length_sq`, `normalize`, `distance`, `lerp`, `reflect`, and `to_list()`. `Mat4` builders include `identity()`, `translate(v_or_xyz)`, `scale(s_or_xyz)`, `rotate_x(rad)`, `rotate_y(rad)`, `rotate_z(rad)`, `rotate_axis(axis, rad)`, `trs(pos, euler_xyz, scale)`, `look_at(eye, target, up?)`, `perspective(fov_y, aspect, near, far)`, and `ortho(l, r, b, t, near, far)`, with `Mat4 * Mat4`, `Mat4 * Vec3`, `m[row, col]`, `at`, `transpose`, `inverse`, `transform_point`, and `transform_dir`.
- **Cameras (`Camera`):** `Camera({pos, target, up, fov, near, far, ortho, size})` supports both perspective and orthographic projection, `look_at`, `set_pos`, `set_target`, `set_perspective`, `set_ortho`, `orbit(yaw, pitch, distance, target?)`, FPS camera helpers `forward()`, `right()`, `move_fps(fwd, right, up?)`, `rotate_fps(dyaw, dpitch)`, `view_matrix()`, `proj_matrix(aspect)`, `project(point, w, h)` (`{x, y, depth, visible}`), and `unproject(x, y, depth, w, h)`.
- **Meshes & Wavefront `.obj` (`Mesh`):** Built-in generators `cube(size?)`, `plane(w?, d?, sx?, sz?)`, `sphere(radius?, segments?, rings?)`, and `cylinder(radius?, height?, segments?, capped?)`; custom `Mesh(vertices, indices?)` from `[x, y, z, ...]` lists or `{pos, normal, uv, color}` objects; Wavefront OBJ loaders `load_obj(path, flip_v?)` and `parse_obj(text, flip_v?)` (triangles, quads/polygons, and negative indices); plus `vertex_count`, `triangle_count`, `bounds()`, `compute_normals()`, `transform(mat4)`, and `merge(other)`.
- **Z-Buffered Pipeline (`Renderer`):** `Renderer(w?, h?)` automatically resizes its depth buffer to match any target `gfx.Window` or `gfx.Image`. Features 6-plane homogeneous Sutherland-Hodgman frustum clipping, perspective-correct barycentric UV & color interpolation, `gfx.Image` texturing (`bilinear: true/false`, `wrap: "repeat" | "clamp"`), per-pixel Blinn-Phong `"phong"` shading (with tangent-space `normal_map`, `normal_strength`, `specular_map`, subsurface skin scattering `sss` + `sss_color`, and 2×2 PCF soft directional shadow maps via `begin_shadow_pass`, `draw_shadow`, `clear_shadows`), Gouraud `"lit"`, `"flat"`, `"unlit"`, and `"wireframe"` modes, `"back"`/`"front"`/`"none"` face culling, alpha blending, up to 8 directional & point lights (`set_ambient`, `set_light`, `add_dir_light`, `add_point_light`, `clear_lights`), linear distance fog (`set_fog`, `clear_fog`), `depth_at(x, y)`, and frustum-clipped depth-tested 3D lines (`draw_line_3d`).

## Maths: `math` and `cmath`

`math` is Python's math module, all of it, and `cmath` is Python's cmath module, with complex numbers (`import math.*`, or `import math` for `math.sqrt(2)`). Their answers are Python's: the same algorithms, and the same last bit wherever the C library's `exp`, `log`, `sin`... allow.

```lube
import math.*
print(sqrt(2), hypot(3, 4), log(8, 2), degrees(pi))   // 1.4142135623730951 5 3 180
print(fsum([0.1, 0.2, 0.3]), sum([0.1, 0.2, 0.3]))    // 0.6 0.6000000000000001: fsum rounds once, exactly
print(factorial(15), comb(52, 5), gcd(12, 18, 27))    // 1307674368000 2598960 3
print(isclose(1, 1.0000001, {rel_tol: 1e-6}))         // true: Python's keyword arguments come in an object
sqrt(-1)                                              // error: sqrt() of a negative number (-1): cmath.sqrt gives complex roots
```

```lube
import cmath.*
imut z = Complex(3, 4)                                 // or Complex("3+4j")
print(z, abs(z), z.conjugate(), z * 2 + 1)            // (3+4j) 5 (3-4j) (7+8j)
print(sqrt(-4), log(-1), exp(Complex(0, pi)))         // 2j 3.141592653589793j (-1+1.2246467991473532e-16j)
print(polar(Complex(0, 2)), rect(2, 0))               // [2, 1.5707963267948966] (2+0j)
```

- `math` has every name of Python 3.15's: `sqrt`, `cbrt`, `exp`, `exp2`, `expm1`, `log(x, base?)`, `log2`, `log10`, `log1p`, `pow`; `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh`, `degrees`, `radians`, `hypot(x, y, ...)`, `dist(p, q)`; `floor`, `ceil`, `trunc`, `modf`, `frexp`, `ldexp`, `fmod`, `remainder`, `copysign`, `fabs`, `fma`, `fmax`, `fmin`, `nextafter`, `ulp`; `isfinite`, `isinf`, `isnan`, `isnormal`, `issubnormal`, `signbit`, `isclose`; `fsum`, `prod`, `sumprod`; `factorial`, `comb`, `perm`, `gcd`, `lcm`, `isqrt`; `gamma`, `lgamma`, `erf`, `erfc`; and `pi`, `e`, `tau`, `inf`, `nan`. (Python's `math.integer` is not there: its functions are math's own.)
- Where Python raises an error, so does `math`: `sqrt(-1)`, `log(0)`, `acos(2)`, `exp(1000)` (*exp(1000): the result is too large for a Number*), `factorial(1.5)`. Lube's own `sqrt`, `log`, `pow`... give nan or inf there instead; `import math.*` replaces them. `floor`, `ceil` and `trunc` give Numbers, and keep inf, nan and sized integers as they are, as Lube's own `floor` does.
- Python's keyword arguments come as an object at the end: `isclose(a, b, {rel_tol: 1e-6, abs_tol: 0})`, `prod(xs, {start: 2})`, `nextafter(x, y, {steps: 3})`. Its sequences are Lists (`fsum`, `prod`, `sumprod`, `dist`), and `gcd`, `lcm` and `hypot` take any number of arguments.
- `factorial`, `comb`, `perm`, `gcd`, `isqrt`, and `prod` of whole numbers, work out the exact integer, as Python does, and give the Number nearest it: exact up to 2⁵³, and right to 17 digits beyond (`comb(1000, 500)` is `2.7028824094543655e+299`). An answer past the largest Number, such as `factorial(171)`, is an error. `isqrt` is exact below 2¹⁰⁶ and `lcm` below 2⁵³.
- `fsum` is exactly rounded, `hypot` and `dist` nearly always are, `sumprod` adds in extended precision, and `fma(x, y, z)` rounds once: these give the same last bit on every system. What comes from the C library (`exp`, `log`, `sin`, `erf`, and `gamma` through `pow`) may differ in its last bit from one system to another, as Python's does.
- `cmath`'s `Complex(re, im?)` makes a complex number; `Complex("1+2j")` reads Python's forms (`"2j"`, `"(1-2.5e3J)"`, `"inf+nanj"`). It has `z.real`, `z.imag`, `z.conjugate()`, the operators `+ - * / **`, `==`, `!=` and `-z`, with Numbers on either side, and prints as Python prints a complex: `(1+2j)`, `2j`, `(1-0j)`. A Number with a Complex is a real number, as in Python: `2 * Complex(inf, 1)` is `(inf+2j)`, not nan. `Complex(1) / 0` is an error, as is `%` or `<` (complex numbers have no order).
- `cmath`'s `sqrt`, `exp`, `log(z, base?)`, `log10`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `sinh`, `cosh`, `tanh`, `asinh`, `acosh` and `atanh` take a Number or a Complex and give a Complex, with Python's branch cuts and its answers for infinities: `sqrt(-4)` is `2j`. Then `phase(z)`, `polar(z)` (`[r, phi]`), `rect(r, phi)`, `abs(z)` (which takes Numbers too, as the `abs` it replaces), `isfinite`, `isinf`, `isnan` and `isclose`; `pi`, `e`, `tau`, `inf` and `nan`; and `infj()` and `nanj()`, functions (a package's constants are Numbers).
- The two share names (`sqrt`, `log`, `pi`...): with both, import one with `.*` and the other by name (`import math.*` and `import cmath`, then `cmath.sqrt(-1)`); with both as `.*`, the names of the one imported last win.

## Statistics and random numbers: `statistics` and `random`

Python's `statistics` and `random` modules, as two plugins that give Python's answers. The same seed gives the same random numbers as in Python, digit for digit, and the statistics come out as Python's do: `mean`, `harmonic_mean`, the variances and the standard deviations are worked out exactly (Python uses fractions for them) and rounded once, so even data that would trip up a running total gets the right last digit.

```lube
import random
random.seed(42)
print(random.random())                  // 0.6394267984578837, as in Python
print(random.randint(1, 6), random.choice(["rock", "paper", "scissors"]))
imut deck = random.shuffle(cards)        // a new list: cards stays as it was
imut hand = random.sample(deck, 5)       // 5 cards, none twice
imut rolls = random.choices([1, 2, 3, 4, 5, 6], {weights: [1, 1, 1, 1, 1, 5], k: 10})
imut r = random.Random(7)                // a generator of its own: r.random(), r.gauss(0, 1)...
```

```lube
import statistics.*
imut times = [2.75, 1.75, 1.25, 0.25, 0.5, 1.25, 3.5]
print(mean(times), median(times), stdev(times))      // 1.6071428571428572 1.25 1.171334200612195
print(quantiles(times, {n: 4, method: "inclusive"}))  // [0.875, 1.25, 2.25]
print(correlation(xs, ys), linear_regression(xs, ys).slope)
imut iq = NormalDist(100, 15)
print(iq.cdf(130), iq + 5)        // 0.9772498680518208 NormalDist(mu=105, sigma=15): it works with + - * / ==
imut f = kde(times, 0.5)                              // f.pdf(x), f.cdf(x)
```

- Python's keyword arguments come in an object at the end: `quantiles(data, {n: 10})`, `correlation(x, y, {method: "ranked"})`, `linear_regression(x, y, {proportional: true})`, `choices(xs, {cum_weights: cw, k: 3})`, `sample(xs, 5, {counts: [4, 2]})`, `NormalDist().samples(10, {seed: 1})`. Positional arguments stay positional: `fmean(data, weights)`, `variance(data, xbar)`, `choices(xs, weights, {k: 5})`.
- `random`'s functions share one generator, under a lock, so isolates can call them at once; a `Random(seed?)` has one of its own (its methods are the same functions), and `SystemRandom()` draws the system's random bytes (it has no seed and no state). With `import random`, the name `random` is the package, so Lube's own `random()` is `random.random()` in that file, as in Python.
- A seed is a whole Number (seeding as Python's int does: `seed(42)`), another Number (as Python's float), a str or `Bytes` (through SHA-512, as Python does; `seed(text, 1)` for Python 2's way), or nothing: `seed()` takes the system's randomness.
- What differs from Python: `shuffle(xs)` gives a new list in the order Python's `shuffle` would leave `xs` (a plugin can't change a list in place); `getrandbits(k)` takes `k` up to 53, the bits a Number holds whole (`randbytes(n)` gives more); `getstate()` is a List, `[3, [625 Numbers], gauss]`, with `false` where Python has `None`, and `setstate` takes it back (or Python's, written as a list). `gammavariate`, `betavariate` and `vonmisesvariate` refuse a NaN or infinite shape, which makes Python's loop forever.
- Python's `kde` returns a function and `kde_random` a function to call; here `kde(data, h, kernel?)` gives a `Kde` with `k.pdf(x)` and `k.cdf(x)` (Python's `cumulative=True` is `k.cdf`), and `kde_random(data, h, kernel?, {seed})` a `KdeRandom` with `r.sample()` and `r.samples(n)`. The kernels are Python's: `"normal"` (or `"gauss"`), `"logistic"`, `"sigmoid"`, `"rectangular"` (`"uniform"`), `"triangular"`, `"parabolic"` (`"epanechnikov"`), `"quartic"` (`"biweight"`), `"triweight"` and `"cosine"`.
- `NormalDist.from_samples(data)` is `from_samples(data)`. A `NormalDist` has the properties `mean`, `median`, `mode`, `stdev` and `variance`, the methods `pdf`, `cdf`, `inv_cdf`, `overlap`, `quantiles`, `samples` and `zscore`, and works with `+` and `-` (a Number or another `NormalDist`), `*` and `/` (a Number), `-d` and `==`. Its draws, and `kde_random`'s, come from `random`'s generator, so `random.seed(1)` and a seed option give Python's numbers.
- `StatisticsError` is a Lube error that says what is wrong: *variance() needs at least two data points*, *correlation(): at least one of the inputs is constant*. `mode` and `multimode` count Numbers, text and Bools.

## Arrays: `array`

```lube
import array as np                     // (or import array.*: its names bare)
imut a = np.array([[1, 2, 3], [4, 5, 6]])
print(a.shape, a.dtype, a.T.shape)     // [2, 3] float64 [3, 2]
print(a * 2 + 1, a @ a.T)              // elementwise, broadcasting; @ is the matrix product
print(a[0, 1], a[.., 0], a[1, 1..])    // 2 [1, 4] [5, 6]
print(a[a > 2], a.sum(0), a.mean())    // [3, 4, 5, 6] [5, 7, 9] 3.5
print(np.solve(np.array([[4, 1], [2, 3]]), [1, 2]))   // [0.1, 0.6]
np.seed(0)
print(np.rand(3))                      // [0.5488135039273248, 0.7151893663724195, 0.6027633760716439], as numpy's
```

An `Array` is n-dimensional (up to 16) and of one dtype: `"float64"` unless asked, `"float32"`, `"int64"`, `"int32"`, `"uint8"` or `"bool"`. Lube's Numbers don't split into ints and floats, so `array([1, 2])` is float64 where numpy's would be int64; what gives positions (`argmax`, `argsort`, `nonzero`, `randint`, `bincount`) gives int64.

- Making them: `array(x, dtype?)` (Numbers, Bools, nested lists, ranges, Bytes, other Arrays), `asarray`, `zeros(2, 3)` or `zeros([2, 3])` (a dtype after the shape: `zeros(2, 3, "float32")`), `ones`, `empty`, `full(shape, value)`, `zeros_like`, `ones_like`, `full_like`, `arange(start?, stop, step?)`, `linspace(a, b, n?, {endpoint})`, `logspace`, `eye(n, m?, k?)`, `identity`, `diag`, `from_bytes(b, dtype?, shape?)`; and joined: `concatenate(xs, axis?)`, `stack`, `vstack`, `hstack`, `tile`, `repeat`.
- The operators are elementwise and broadcast as numpy's: `+ - * / % **`, `-a`, and the comparisons, which give Arrays of Bools: `if a > 0` is an error (*a condition needs a Bool*): ask `any()` or `all()`, or `array_equal(a, b)`. `@` is `matmul`. `len(a)` is the length of the first axis, and `for row in a` goes over it.
- Indexing: `a[i]`, `a[i, j]`, negative from the end; ranges are slices (`a[1..]`, `a[..3]`, `a[.., 0]`, `a[range(0, 10, 2)]`), lists or Arrays of positions pick those (`a[[0, 2]]`, `a[[0, 1], [2, 0]]`), and an Array of Bools picks where it is true (`a[a > 0]`). Numbers and slices give a view, in no time; the others give a copy. All of them can be assigned to: `a[a < 0] = 0`, `a[.., 0] = [7, 8]`.
- Arrays are values, as lists are: after `mut b = a`, `b[0, 0] = 100` leaves `a` as it was. They share their memory until one of them changes, so views and copies cost nothing until then; `a += 1` changes `a` in place when nothing else holds it.
- Properties `shape`, `ndim`, `size`, `dtype`, `T`, `itemsize`, `nbytes`; methods `reshape(...)` (one axis may be `-1`), `flatten`, `ravel`, `transpose(axes?)`, `swapaxes`, `squeeze`, `astype(dtype)`, `copy`, `to_list`, `to_bytes`, `item(i?)`, `dot`, `clip`, `round`, `sort`, `argsort`, `nonzero`, and the reductions.
- Elementwise functions, which take Numbers too (so `import array.*` can replace Lube's own `sqrt`, `abs`...): `abs`, `sqrt`, `cbrt`, `exp`, `exp2`, `expm1`, `log(x, base?)`, `log2`, `log10`, `log1p`, `sin`, `cos`, `tan`, `arcsin`, `arccos`, `arctan`, `sinh`, `cosh`, `tanh`, `arcsinh`, `arccosh`, `arctanh`, `erf`, `floor`, `ceil`, `trunc`, `rint`, `round(x, decimals?)` (half to even, as numpy's and Python's), `sign`, `square`, `reciprocal`, `negative`, `isnan`, `isinf`, `isfinite`, `logical_not`; and of two: `add`, `subtract`, `multiply`, `divide`, `mod`, `power`, `maximum`, `minimum`, `arctan2`, `hypot`, `fmod`, `floor_divide`, `copysign`, the comparisons by name (`less`, `equal`...), `logical_and`, `logical_or`, `logical_xor`, `where(cond, x, y)`, `clip`, `isclose`, `allclose`.
- Reductions over everything or along an axis (`a.sum(0)`, `{keepdims: true}`): `sum`, `prod`, `mean`, `var` and `std` (`{ddof: 1}`), `min`, `max`, `argmin`, `argmax`, `any`, `all`, `ptp`, `cumsum`, `cumprod`, `count_nonzero`, `average(a, axis?, {weights})`, `median`, `percentile(a, q, axis?)`, `quantile`. `min` and `max` of several Numbers are still their smallest and largest. Then `sort` and `argsort` (along an axis; argsort keeps equal ones in order), `unique(a, {return_index, return_inverse, return_counts})`, `searchsorted`, `bincount`, `nonzero`, `flip`, `roll`.
- Linear algebra: `matmul`, `dot`, `inner`, `outer`, `trace`, `det`, `slogdet`, `inv`, `solve`, `lstsq` (`[x, residuals, rank, s]`), `pinv`, `matrix_rank`, `qr` (`[q, r]`), `svd` (`[u, s, vh]`, `{full_matrices, compute_uv}`), `eigh` and `eigvalsh` (symmetric matrices), `cholesky`, `norm(x, ord?, axis?)`. Decompositions work in float64 and give float32 for float32. They call the system's LAPACK where there is one, as numpy does (Accelerate's on macOS, the one inside OpenBLAS, or `liblapack`), on the matrices by columns as numpy passes them, so they give numpy's answers to the last digit when both use the same LAPACK; `use_blas(false)` turns to array's own code (Householder tridiagonalization and the QL method for `eigh`, one-sided Jacobi for `svd`), which gives the same answers on every system.
- Random Arrays give numpy's numbers for the same seed (its `RandomState`): `seed(n?)`, `rand(shape...)`, `randn`, `random(size?)`, `uniform(low, high, size?)`, `normal(loc, scale, size?)`, `standard_normal`, `exponential`, `randint(low, high?, size?)`, `choice(a, size?, {replace, p})`, `permutation(x)`, and `shuffle(x)` (a new Array). One generator for the process, under a lock.
- Files: `save(path, a)` and `load(path)` write and read numpy's `.npy`, both ways; `loadtxt(path, {delimiter, skiprows, dtype})` and `savetxt(path, a, {fmt, delimiter, header})` numbers in columns; `load_safetensors(path)` and `save_safetensors(path, {name: a})` the format models come in (float16 and bfloat16 become float32).
- Speed: the matrix product and the decompositions use the system's BLAS and LAPACK where there is one (Accelerate on macOS, OpenBLAS on Linux or Windows when it is installed: `blas()` says which, and `use_blas(false)` turns to array's own kernel, blocked and packed), and loops over big Arrays share out among threads (`threads(n)`; their results don't depend on how many). `median`, `percentile` and `quantile` select the elements they need (Floyd and Rivest's way) instead of sorting; a bool mask of the Array's own shape is counted and copied in one go; reductions along an axis that is not the last go row by row, so that they read memory in order. Against numpy 2.5 on an M5: `exp` of 10 million numbers 5 times as fast, `median` of a million twice as fast and along an axis 5 times, `x[x > 0]` 4 to 19 times, `unique` up to 6 times, sorting a million 1.2 times, small Arrays' operations about twice as fast (Lube's calls cost less), and big matrix products and decompositions the same (both are Accelerate's). `bench/vs_python` compares every function at several sizes.
- What numpy has and this hasn't: complex Arrays (see `cmath` for complex numbers), the smaller dtypes (int8, int16, float16), structured dtypes, `np.linalg.eig` for matrices that aren't symmetric, and numpy's keyword arguments, which come as an object at the end.

## Neural networks: `nn`

```lube
import nn
imut x = nn.tensor([2, 3], {requires_grad: true})
imut y = (x * x).sum()
y.backward()
print(y.item(), x.grad)                 // 13 [4, 6]

nn.manual_seed(0)
imut model = nn.Sequential([nn.Linear(2, 8), nn.Tanh(), nn.Linear(8, 1)])
imut opt = nn.Adam(model.parameters(), {lr: 0.05})
imut X = nn.tensor([[0, 0], [0, 1], [1, 0], [1, 1]])
imut Y = nn.tensor([[0], [1], [1], [0]])
for step in 0..500 {
    opt.zero_grad()
    imut loss = nn.binary_cross_entropy_with_logits(model.forward(X), Y)
    loss.backward()
    opt.step()
}
print(nn.no_grad(fn() => nn.sigmoid(model.forward(X))))   // XOR: about 0, 1, 1, 0
```

`nn` is PyTorch's core: Tensors that record how they were computed, `backward()` that gives each leaf its gradient, and the layers, losses and optimizers to train with. A Tensor holds an Array (`t.data`, float32 unless asked), so everything `array` does applies to it.

- Making them: `tensor(x, {requires_grad, dtype})`, `zeros`, `ones`, `rand`, `randn`, `full(shape, value)`, `arange`, each with those options; `manual_seed(n)` seeds the generator their random numbers come from (array's).
- Operators `+ - * / ** @`, `-t`, indexing (`t[0]`, `t[.., 1]`, `t[[0, 2]]`, `t[mask]`), and the comparisons (which give Arrays of Bools, and no gradient). Methods `sum`, `mean`, `max` (`dim?`, `{keepdim}`), `argmax`, `exp`, `log`, `sqrt`, `tanh`, `sigmoid`, `relu`, `abs`, `softmax(dim)`, `log_softmax(dim)`, `pow`, `matmul`, `clamp(lo, hi)`, `reshape`/`view`, `flatten`, `transpose(d0, d1)`, `permute(...)`, `unsqueeze`, `squeeze`, `T`; `item()`, `numpy()` (the data as an Array), `to_list()`, `detach()`, `astype(dtype)`.
- `t.backward(grad?, {retain_graph})` fills `.grad` (an Array) of every leaf with `requires_grad` it came from, adding to what is there; `zero_grad()` clears it. The graph is let go of as backward goes (as PyTorch's is: a second backward through it is an error unless the first kept it), so training loops don't grow. `no_grad(f)` runs `f` without recording anything (`set_grad_enabled(on)` too), and in-place updates, `add_(x, alpha?)`, `sub_`, `mul_`, `copy_`, `fill_`, `zero_`, record nothing either.
- Functions: `relu`, `leaky_relu(x, slope?)`, `gelu`, `silu`, `sigmoid`, `tanh`, `softmax`, `log_softmax`, `exp`, `log`, `sqrt`, `abs`, `clamp`, `sum`, `mean`, `max`, `matmul`, `cat(ts, dim?)`, `stack`, `linear(x, w, b?)`, `conv2d(x, w, b?, {stride, padding})`, `max_pool2d(x, k, {stride})`, `avg_pool2d`, `dropout(x, p?, training?)`, `layer_norm(x, w?, b?, {eps})`, `embedding(indices, w)`; losses `mse_loss`, `l1_loss`, `cross_entropy(logits, classes)`, `nll_loss`, `binary_cross_entropy`, `binary_cross_entropy_with_logits`, each with `{reduction: "mean" | "sum" | "none"}`.
- Modules, each with `forward(x)`, `parameters()`, `train()`, `eval()`, `state_dict()`, `load_state_dict(state)` and `zero_grad()`: `Linear(in, out, {bias})`, `Conv2d(in, out, k, {stride, padding, bias})`, `Embedding(n, dim)`, `LayerNorm(dim, {eps})`, `Dropout(p?)`, `ReLU`, `LeakyReLU`, `GELU`, `SiLU`, `Sigmoid`, `Tanh`, `Softmax(dim?)`, `LogSoftmax`, `Flatten`, `MaxPool2d(k, {stride})`, `AvgPool2d`, `Sequential([...])`, and the losses as modules (`MSELoss`, `L1Loss`, `CrossEntropyLoss`, `BCELoss`, `BCEWithLogitsLoss`: `forward(input, target)`). Starting weights are drawn as PyTorch draws them. A `Sequential` can hold objects of your own classes too: anything with `forward(x)` and `parameters()` methods.
- Optimizers `SGD(params, {lr, momentum, dampening, weight_decay, nesterov})`, `Adam(params, {lr, betas, eps, weight_decay})` and `AdamW` (decoupled weight decay), with `step()`, `zero_grad()`, `lr` and `set_lr(x)`. `params` is a list of Tensors or a module.
- `save(path, tensors)` writes an object of Tensors by name (or a module's `state_dict()`) as safetensors, the format of Hugging Face's models; `load(path)` reads one back as Tensors.
- Every operation's gradient is checked against PyTorch's (and against finite differences in the tests), and to the 6th decimal they are the same. Training is faster: an MNIST-sized network (784, 256, 10, batches of 64) trains twice as fast as PyTorch 2.15 on an M5, a small CNN 1.4 times, and a tiny network 14 times (Lube's calls cost less than Python's). float32's activations (sigmoid, tanh, GELU, SiLU) and softmax run without the C library, in loops that vectorize, on array's threads: within a few units in the last place, and GELU stays accurate far into its tail, where PyTorch's float32 GELU loses everything below -5.
- What PyTorch has and this hasn't: GPUs, recurrent layers (LSTM, GRU) and attention as modules (build them from the operations: `softmax(q @ k.T / 8) @ v`), BatchNorm, learning-rate schedulers, and higher-order gradients.

## Machine learning: `learn`

```lube
import array as np
import learn
imut iris = learn.load_iris()
imut split = learn.train_test_split(iris.data, iris.target, {test_size: 0.25, random_state: 0})
imut X_train = split[0]
imut X_test = split[1]
imut y_train = split[2]
imut y_test = split[3]
imut forest = learn.RandomForestClassifier({n_estimators: 200, random_state: 0}).fit(X_train, y_train)
print(forest.score(X_test, y_test))     // 0.9736842105263158
imut scale = learn.StandardScaler().fit(X_train)
imut logit = learn.LogisticRegression().fit(scale.transform(X_train), y_train)
print(logit.predict(scale.transform(X_test[..3])))                   // [2, 1, 0]
print(np.round(logit.predict_proba(scale.transform(X_test[..1])), 3))  // [[0, 0.031, 0.969]]
print(learn.confusion_matrix(y_test, logit.predict(scale.transform(X_test))))
print(learn.cross_val_score(learn.KNeighborsClassifier(5), iris.data, iris.target))
                                        // [0.9666666666666667, 1, 0.9333333333333333, 0.9666666666666667, 1]
imut km = learn.KMeans({n_clusters: 3, random_state: 0}).fit(iris.data)
print(np.bincount(km.labels_), np.round(km.inertia_, 4))             // [61, 50, 39] 78.8557
```

`learn` is scikit-learn's core on top of `array`: the same models, with the same names, methods, options and fitted attributes, taking and giving Arrays (nested lists of Numbers work too). Every number the example prints is the one sklearn prints for the same program (the forest's trees are its own, though its score is the same here).

- A model is made with its options in an object, sklearn's keyword arguments: `Ridge({alpha: 0.5})`, `KMeans({n_clusters: 3, random_state: 0})`; the one sklearn takes first may come bare: `Ridge(0.5)`, `KMeans(3)`, `PCA(2)`. An option it doesn't have, or a value it can't take, is an error that says which: *Ridge(): there is no option "alfa" (it has alpha, fit_intercept)*. `m.get_params()` gives them as an object and `m.set_params({...})` changes them; a model prints as sklearn's do, with the options given: `Ridge(alpha=0.5)`.
- `m.fit(X, y)` (`fit(X)` for what learns without labels) returns the model, so `m.fit(X, y).predict(X)` works. Then, as each model has them: `predict`, `predict_proba`, `predict_log_proba`, `decision_function`, `score` (accuracy for classifiers, R² for regressors, minus the inertia for KMeans), `transform`, `fit_transform`, `inverse_transform`, `fit_predict`. What fit found is a property: `coef_`, `intercept_`, `classes_`, `n_iter_`, `feature_importances_`, `cluster_centers_`, `labels_`, `inertia_`, `components_`, `explained_variance_ratio_`, `mean_`, `scale_`, `n_features_in_`... Using a model before `fit` is an error (*predict(): this Ridge is not fitted yet: call fit() first*), as is X with other features than fit had.
- Labels can be any Numbers: `classes_` are y's distinct values, sorted, and predictions come in y's dtype. `LabelEncoder` turns text labels (or any) into 0, 1, 2...
- Linear models: `LinearRegression`, `Ridge`, `Lasso`, `ElasticNet` (coordinate descent, stopping on the duality gap as sklearn does), each with one target or several (y with a column per target); `LogisticRegression` (L2, binary or multinomial, L-BFGS: `C`, `max_iter`, `tol`, `fit_intercept`) and `LinearSVC` (the squared hinge, one class against the rest).
- Neighbors: `KNeighborsClassifier` and `KNeighborsRegressor` (`n_neighbors`, `weights: "uniform"` or `"distance"`, `p: 1` or `2`), and `m.kneighbors(X, k?)`: `[distances, indexes]`. Up to 15 features they search a k-d tree; past that, a matrix product finds candidates and exact distances rank them. Equally near samples come in the order of the training data.
- Trees: `DecisionTreeClassifier` (`criterion: "gini"`, `"entropy"` or `"log_loss"`) and `DecisionTreeRegressor` (`"squared_error"`, `"friedman_mse"`), with `max_depth`, `min_samples_split`, `min_samples_leaf`, `max_features`, `random_state`; `get_depth()`, `get_n_leaves()`, `apply(X)` and `tree_` (sklearn's arrays: `feature`, `threshold`, `children_left`, `value`...). `RandomForestClassifier` and `RandomForestRegressor` add `n_estimators` and `bootstrap`, and build their trees on all the cores.
- And `GaussianNB` (`var_smoothing`), `KMeans` (k-means++ or `init: "random"`, `n_init`, `max_iter`, `tol`), `DBSCAN` (`eps`, `min_samples`), `PCA` (`n_components` a count or a share of the variance, `whiten`); `StandardScaler`, `MinMaxScaler` (`feature_range: [0, 1]`, `clip`), `OneHotEncoder` (`handle_unknown`, `drop`; its output is dense), `PolynomialFeatures` (`degree`, `interaction_only`, `include_bias`).
- Choosing models: `train_test_split(X, y..., {test_size, train_size, shuffle, random_state, stratify})` gives `[X_train, X_test, y_train, y_test...]` (lists stay lists); `KFold` and `StratifiedKFold` (`n_splits`, `shuffle`, `random_state`) have `split(X, y?)`, a list of `[train, test]` index Arrays; `cross_val_score(model, X, y, {cv, scoring})` fits a copy of the model on each fold (`cv` a count, stratified for classifiers as sklearn's is, or a KFold), scoring with `score()`, a metric's name (`"accuracy"`, `"f1_macro"`, `"neg_mean_squared_error"`...) or `fn(model, X, y)`. An object of your own class with `fit` and `score` works too; as an instance can't change itself when a plugin calls it, its `fit` returns the fitted model.
- Metrics: `accuracy_score`, `balanced_accuracy_score`, `precision_score`, `recall_score`, `f1_score`, `fbeta_score` (`{average: "binary" | "micro" | "macro" | "weighted" | "none", pos_label, labels, zero_division}`), `confusion_matrix`, `classification_report` (sklearn's table, as text), `log_loss`, `roc_auc_score` (two classes, or one against the rest), `mean_squared_error`, `root_mean_squared_error`, `mean_absolute_error`, `r2_score`, `explained_variance_score`, `silhouette_score`, `adjusted_rand_score`.
- Data: `load_iris({return_X_y})` (`{data, target, feature_names, target_names}`), `make_blobs`, `make_classification`, `make_regression`, `make_moons`, each `[X, y]`.
- Random numbers: each call that draws has a generator of its own, numpy's (array's kind). `random_state` seeds it, and gives the numbers `RandomState(random_state)` gives: the splits of `train_test_split`, `KFold` and `StratifiedKFold`, the data of `make_blobs`, `make_regression` and `make_moons`, and KMeans's starts are sklearn's. Without `random_state`, it is seeded from array's generator, so `np.seed(n)` makes a run repeat. Isolates fitting at once don't disturb each other.
- Speed, against scikit-learn 1.9 on an M5, with the same data: a random forest of 100 trees on 10,000 x 20 3 times as fast as sklearn's on all cores (18 times its default, one core), a decision tree 4 times, KMeans on 100,000 points 2.6 times, k nearest neighbors 2 times (50 features) to 5 times (4 features), multinomial logistic regression 1.7 times, binary the same, linear regression 10 times. Big products use the system's BLAS through array's `matmul`, and loops run on array's threads in fixed blocks, so results don't depend on how many there are.
- What differs from sklearn: when two splits of a tree (or two neighbors) are exactly as good, the first feature (or sample) wins, where sklearn draws at random, so a tree on data with such ties can differ; forests and the made-up `make_classification` draw their own numbers; LogisticRegression and LinearSVC reach sklearn's optimum to about `tol` (scale X for a fast, exact fit); `n_init` is `"auto"` as sklearn's is (one k-means++ start, ten random ones). Left out: sparse matrices, sample weights, `GridSearchCV`, `SGDClassifier`, `SVC` with kernels, gradient boosting, and the models beyond those above.

## Language models: `llm`

```lube
import llm
imut m = llm.load("stories15M-q8_0.gguf")   // or llm.Model(path)
print(m.architecture, m.layers, m.vocab_size, m.context_length, m.quantization)   // llama 6 32000 128 Q8_0
print(m.generate("Once upon a time", {max_tokens: 24, temperature: 0}))
                                        // , there was a little girl named Lily. She loved to play outside in the sunshine. One day,
imut ids = m.tokenize("Hello world")     // [1, 15043, 3186]: <s>, ▁Hello, ▁world
imut logits = m.forward(ids)             // a float32 Array, one number for each token of the vocabulary
print(m.detokenize([logits.argmax()]))  // !

m.generate("The little dog", {temperature: 0.8, seed: 42, stop: ".", on_token: fn(piece) => write(piece)})
                                        //  was curious and loved to explore
imut q = llm.load("qwen2.5-0.5b-instruct-q4_k_m.gguf")
print(q.generate("<|im_start|>user\nName three colors of the rainbow.<|im_end|>\n<|im_start|>assistant\n", {temperature: 0}))
                                        // The three colors of the rainbow are:
                                        //
                                        // 1. Red
                                        // 2. Orange
                                        // 3. Yellow
```

`llm` runs language models on the CPU, as llama.cpp does (and Hugging Face's transformers, for running a model): the GGUF files llama.cpp reads, which is what most downloads of open models are (`*.Q4_K_M.gguf`, `*-q8_0.gguf`...). It runs the llama family: Llama 1, 2 and 3, Mistral, TinyLlama, SmolLM, Qwen 2 and 3, Phi-3 and Gemma. The file is mapped into memory, its weights stay as they are (F32, F16, BF16, Q4_0, Q4_1, Q5_0, Q5_1, Q8_0, Q4_K, Q5_K or Q6_K), and the products run on array's threads.

- `load(path, options?)` gives a `Model`. The options: `threads` (0, the default: array's, so `array.threads(n)` sets it; or that many), `context` (how many tokens the model can hold at once: the model's own context length unless asked; the memory for them is taken as they come) and `mmap` (true: the file is mapped into memory, not read; false reads it, once).
- `m.generate(prompt, options?)` gives the text the model writes after the prompt: a str (with the model's BOS token, and special tokens in it, such as `<|im_start|>`, read as those tokens) or a List of token ids. It stops at the end of the text (the model's EOS, or a token such as `<|im_end|>` or `<|eot_id|>`), after `max_tokens` (256), when the context is full, or before a `stop` string (a str or a List of them). Then `temperature` (0.8; 0 takes the likeliest token every time), `top_k` (40; 0 for all), `top_p` (0.95) and `repeat_penalty` (1, none; 1.1 makes the last 64 tokens less likely), applied in that order, as transformers does. The draw is from array's generator: `seed` sets it first, and without it `array.seed(n)` makes a run repeat. `on_token` is a function given each piece of text as it comes (whole characters: a piece is never half of one), and false from it stops.
- A model keeps what it has read (the attention's cache). `m.forward(tokens)` reads tokens after those, and gives the logits for the token after the last; `m.tokens` lists what the cache holds, and `m.reset()` empties it. `generate` starts from its prompt alone, but what the cache holds of the prompt already is not read again, so a chat that grows turn by turn only reads what is new.
- `m.tokenize(text, {bos, eos, special})` gives token ids: with the model's BOS (and EOS) as the model has them, unless asked; `special: true` reads special tokens' text in it as those tokens. `m.detokenize(tokens, {special})` gives the text back (`special: true` shows tokens such as `</s>`). The tokenizer is the model's own, from the file: SentencePiece's (llama, mistral, phi3, gemma) or GPT-2's byte-level BPE with the model's rules for splitting text (llama 3, qwen2, smollm), and gives the token ids llama.cpp gives.
- What the file says of the model: `m.architecture`, `m.name`, `m.vocab_size`, `m.context_length` (what it was trained with), `m.context` (what it holds), `m.layers`, `m.embedding_length`, `m.heads`, `m.kv_heads`, `m.feed_forward_length`, `m.parameters`, `m.size` (the weights' bytes), `m.quantization` (`"Q4_K_M"`...), `m.bos` and `m.eos` (-1 if it has none), and `m.metadata`, all of it as an object. `m.tensors` lists the weights (`{name, type, shape}`) and `m.tensor(name)` gives one as a float32 Array.
- The products give the same numbers on every system, to the last bit: they multiply integers (the weights' and the vector's, quantized to 8 bits as llama.cpp does) and add up floats in a fixed order, in their NEON (ARM), SSE2 (x86-64) and plain C versions alike, so only the system's `exp`, `sin` and `cos` can make a last bit differ. Any number of threads gives the same logits, and so does a prompt read at once or a token at a time.
- An error says what is wrong with a file: *load(): 'model.gguf' has tensor 'blk.0.attn_q.weight' of type IQ2_XS, which llm cannot use*, *load(): 'old.gguf' is a GGUF file of version 1 (this reads versions 2 and 3)*.
- Speed, against llama-cpp-python 0.3 (llama.cpp's C++ underneath) on an M5, with the same files: TinyLlama 1.1B Q4_K_M generates 85 tokens a second to its 111 and reads a prompt at 307 to its 491; Qwen2.5 0.5B Q4_K_M generates 109 to its 163; stories15M about 2,000 to 3,100. A model in numpy (its weights in float32, products by Accelerate) generates 15 tokens a second with TinyLlama, and 700 with stories15M.
- Left out: GPUs, the architectures beyond those above (Gemma 2 and 3, Phi-2, mixtures of experts such as Mixtral), the formats Q2_K, Q3_K and the IQ ones, Hugging Face's own checkpoints (safetensors: convert them with llama.cpp's `convert_hf_to_gguf.py`), chat templates (write the prompt as the model expects it), and YaRN's long contexts.

## JSON: `json`

`json.parse(text)` gives the value that JSON text (or `Bytes`) holds, and `json.stringify(value)` gives the text for a value.

```lube
import json

imut user = json.parse(read_file("user.json"))      // {name: "Ada", tags: ["a", "b"], email: null}
print(user.name, user.tags.len())                   // Ada 2
if user.email == json.null() { print("no email") }

json.stringify({id: 7, tags: ["x", "y"]})           // {"id":7,"tags":["x","y"]}
json.stringify({id: 7, tags: ["x", "y"]}, 2)        // the same over several lines, two spaces a level
imut settings = json.parse(read_file("settings.json"), {comments: true})
```

- **What becomes what.** Objects, lists, text, Numbers and Bools are the same things in both. Lube has no `null`, so JSON's is a value of its own, of type `Null`: `json.null()` makes one, and `x == json.null()` finds it. It is written back as `null`. A key that isn't there is still an error to read, as in any object (`has`, or `get` with a default).
- **Numbers.** A Number holds whole numbers exactly up to 2^53 (9,007,199,254,740,992), and JSON may hold longer ones, such as some services' ids: those come out rounded, as in JavaScript. Ask such a service for its ids as text. An `int64` or `uint64` is written with all its digits.
- **Errors.** Text that isn't JSON is an error that says where: `json.parse(): line 3, column 8: ',' or ']' was expected`. So is a value JSON has no way to write (a function, a socket, `Bytes`, `INF`), with its place: `a Function can't be written as JSON, at users[1].tell`. Lists and objects can be 500 deep.
- **Comments.** `{comments: true}` also takes `//` and `/* */` comments and a comma after the last item, as settings files often have.
- **Writing.** A class's instance is written as an object of its fields, and a Map's Number and Bool keys as text. The second argument is how many spaces to set each level in by (0 to 16); without it, everything is on one line with no spaces.
- **Text.** What is read is as it was in the JSON, with its escapes worked out. Half of a surrogate pair, and bytes that are not UTF-8 in text being written, become U+FFFD (�): JSON can't hold them.
- Speed, on an M5: a 4 MB list of 12,000 records is read at 810 MB/s and written at 1,010 MB/s (Python 3.15's `json`: 330 and 310; Node 24: 670 and 960; Bun: 1,230 and 1,980). Numbers with 17 digits are read at 640 MB/s and written at 320 (Python: 170 and 84; Node: 840 and 400).

## Web pages: `web`

Pages made of components, served by Lube itself over HTTP, safe by default. A page's view is HTML from the server. Its handlers stay on the server: the page's small script sends each event over a WebSocket, the handler runs, and the page gets the new view.

```lube
import web.*
import json

fn Todos() component {
  mut items = str[]
  fn add(fields) {                                 // submit: the form's fields
    if trim(fields.item) != "" { items.push(trim(fields.item)) }
  }
  fn clear() { items = str[] }
  return main(
    h1("To do ({len(items)})"),
    form({onsubmit: add}, field({name: "item"}), button("Add")),
    ul(items.map(fn(item) => li(item))),           // text is escaped: "<b>" shows as <b>
    button({onclick: clear, disabled: len(items) == 0}, "Clear")
  )
}

imut app = App()                                    // 127.0.0.1 unless told otherwise
app.page("/", fn(req) => Todos(), {title: "To do", styles: ["/assets/app.css"]})
app.get("/hello/:name", fn(req) => "hello {req.params.name}")
app.post("/api/add", fn(req) {
  imut n = json.parse(req.body)
  return {type: "application/json", body: json.stringify({sum: n.a + n.b})}
})
app.static("/assets", "public")
app.serve(8080)                                    // until a handler calls app.stop()
```

- **Views.** `div(attributes?, children...)`, and the same for `p`, `span`, `a`, `button`, `form`, `ul`, `li`, `table`, `h1` to `h6` and the rest of HTML's elements. `<input>` is `field()`, because `input` is Lube's own. `el("svg", ...)` makes any other element. A child is text, a Number, a Node, a component (its view), a List of those, or nothing. Attributes are text, Numbers or Bools (`true` gives the attribute alone, `false` leaves it out). `html(view)` gives the HTML as text.
- **Lists.** `key:` on a list's items (`li({key: item.id}, ...)`) lets the page move them as the list changes, instead of rewriting them.
- **In the browser.** The page's script, under 5 KB, makes the page match each new view in place, changing only what differs. Focus, the caret and what's being typed stay as they are. A field takes the server's value when that value changes, but not while someone types in it, unless its form was just sent: so a form whose view leaves its fields empty clears after it is sent. Events go one at a time, at most one every 60 ms. A field's latest value replaces one still waiting, so typing fast sends what was typed, not every key. While an event waits to go or for its answer, the page's root has `data-busy`. When the server goes away, it gets `data-closed`. Both are there for styles to show.
- **Handlers.** `onclick`, `ondblclick`, `oninput`, `onchange`, `onsubmit`, `onkeydown`, `onkeyup`, `onfocus`, `onblur`, `onmouseenter` and `onmouseleave` take a function: a component's handler, or a closure. `input` and `change` give it the element's value (a Bool for a checkbox), `submit` the form's fields as an object, and the key events the key's name. The other events give nothing.
- **Pages.** `app.page(path, fn(req), {title, styles, scripts}?)` serves what `fn` gives, a component or a view, as a page. A page with a component or handlers is live: it keeps its component until its browser tab goes, and then runs its `on leave` blocks. `styles` and `scripts` are paths on the site.
- **Other routes.** `app.get`, `post`, `put`, `patch` and `delete` take `fn(req)`. It returns text (`text/plain`), `Bytes`, a view (HTML), nothing (204), or `{status, body, type, headers}`. Paths take `:name` for one part and `*rest` at the end for the rest. The request is `{method, path, params, query, headers, body, text, form, ip}`: `body` is its `Bytes`, `text` the same as text, and `form` a urlencoded form's fields.
- **Static files.** `app.static(prefix, folder)` serves the folder's files under `prefix`, with their content types.
- **Serving.** `app.serve(port?)` serves until `app.stop()`, or until Ctrl-C (or SIGTERM), which stops it the same way: its pages leave, running their `on leave` blocks, and `serve()` returns, so the program can finish its own way. Another Ctrl-C before that is done ends the program at once. (When the program, a debugger or a host program has its own handler for the signal, or ignores it, `serve()` leaves it so.) `app.start(port)` listens (port 0 picks a free one, and `start` returns it) and `app.step(seconds)` serves what has come, so a program can serve from its own loop. All of it runs on the program's thread, inside `step()`. `app.pages()` counts the live pages. Errors go to standard error, as `web: GET /path: what happened`.

`examples/web/todo.lube` is a whole app: a to-do list with items that are components of their own, a filter that updates as you type, and a stylesheet. Run `lube examples/web/todo.lube` in Lube's folder, then open http://localhost:8080/. (`lube examples/web/todo.lube 3000` serves on port 3000.)

The policy is on from the start. `App({policy: {...}})` loosens a rule by name, and an unknown name is an error, so a typo can't weaken one:

- **Strict requests.** Lines end with CRLF. There's no space before a header's colon and no folded header, one `Host` and one `Content-Length` of digits, no `Transfer-Encoding`, and no `..` or `.` in a path. %-escapes must be well formed and the text UTF-8. These are the gaps that request smuggling and path tricks use.
- **Limits.** 16 KB of head, 100 headers, an 8 KB URL and a 1 MB body. A client has 10 seconds for a head, 30 for a body, and 5 idle between requests. There are 512 connections in all and 64 from one address. A client that stops reading its answer is dropped. Policy: `max_header`, `max_headers`, `max_url`, `max_body`, `header_timeout`, `body_timeout`, `keep_alive`, `max_connections`, `max_per_ip`.
- **Security headers.** Every answer carries a Content-Security-Policy (scripts, styles and images from the site only, no inline code, no framing by other sites), `X-Content-Type-Options: nosniff`, `Referrer-Policy: same-origin`, Cross-Origin-Opener-Policy, Cross-Origin-Resource-Policy and `X-Frame-Options: DENY`. A handler can't set these, nor a header that holds a line break. Policy: `csp`, and `inline_styles: true` for `style="..."`, which is refused otherwise.
- **Escaping.** Text and attribute values are escaped, and only `raw(html)` goes out as it is. Nodes come from the helpers alone, so data such as a request's JSON can't become markup. `<script>`, `<style>` and `<base>` are refused. `on...` attributes take functions, never code. URLs in `href`, `src`, `action` and the like keep only `http:`, `https:`, `mailto:`, `tel:` and paths on the site: `javascript:`, `data:` and the rest become `about:invalid#refused`.
- **Static files.** A static file comes from its folder only: no `..`, no names that start with `.` (such as `.env` or `.git`), no symbolic links, and no folder listings.
- **WebSockets.** A page's WebSocket must come from the page's own site (`Origin`), name the page's secret, and carry the session's cookie, which is `HttpOnly` and `SameSite=Strict`. Handler ids are secret per page. Events are limited to 20 a second (bursts of 50) and 64 KB each, and a socket that breaks the protocol is closed. Policy: `origins` (other sites allowed, such as `["https://example.com"]`), `events_per_second`, `event_burst`, `max_message`, `ws_idle`, `max_pages`, `page_wait`, `secure_cookies`.
- **Host names.** The server answers to addresses (`127.0.0.1`, `[::1]`, `10.0.0.5`), to `localhost`, and to the names in policy `hosts` (such as `["example.com"]`, or `["*"]` for any). Any other `Host` gets 421. A page of another site whose name was made to lead here (DNS rebinding) gets nothing.
- **Forgery.** A POST, PUT, PATCH or DELETE from a page of another site gets 403. That covers an `Origin` that isn't this site's or one of policy `origins`, and `Sec-Fetch-Site: cross-site`. Clients that aren't browsers send neither header, and pass.
- **Errors.** A handler's error answers a bare `500 Internal Server Error`. The error itself goes to the log, and to the browser only with `App({dev: true})`.
- **TLS and proxies.** The server listens on `127.0.0.1` unless `App({host: "0.0.0.0"})` says otherwise. It doesn't speak TLS: put it behind a proxy that does, and say `trust_proxy: true`. Then `req.ip` comes from `X-Forwarded-For`, and `X-Forwarded-Proto: https` makes the cookie `Secure`. Without `trust_proxy`, those headers mean nothing.

## Systems programming plugins: `mem`, `ffi`, `sys` and `sync`

For raw memory, arenas, C structs (`mem`), dynamic C FFI (`ffi`), OS/POSIX processes, descriptors, memory maps and signals (`sys`), and isolate-shareable atomics, locks and shared buffers (`sync`), see the dedicated [Systems Programming Guide](systems.md).

## Writing a plugin

A plugin is a shared library with one entry point. It includes `lube_plugin.h` (in Lube's `src/`), which is all it needs: everything goes through the API table that Lube passes it, so it links against no part of Lube.

```c
// maths.c
#include "lube_plugin.h"

static const LubeAPI *lube;

static LubeValue twice(LubeVM *vm, int argc, const LubeValue *argv) {
    (void)argc;  /* (always 1: declared below) */
    if (lube->kind(argv[0]) != LUBE_NUMBER)
        return lube->error(vm, "twice() needs a Number, not %s", lube->a_type(argv[0]));
    return lube->number_value(2 * lube->number(argv[0]));
}

LUBE_PLUGIN(maths) {                      // the plugin "maths": maths.so, .dylib or .dll
    lube = api;
    lube->function(plugin, "twice", twice, 1, 1);
    return LUBE_PLUGIN_API;
}
```

```sh
cc -shared -fPIC -I lube/src -o plugins/maths.so maths.c   # Linux; macOS: -dynamiclib -o plugins/maths.dylib;
                                                            # Windows: -shared -o plugins/maths.dll
```

```lube
import maths
print(maths.twice(21))   // 42
```

- Lube looks for `maths.so` (`.dylib`, `.dll`) in the folders of `LUBE_PLUGINS`, then in `plugins/` next to `lube` (or next to a built program), then in `../lib/lube/plugins/` from `lube` (where `make install` puts Lube's own). A package folder of the same name comes first.
- A function gets its arguments borrowed and returns a new value, or `lube->error(vm, ...)` to raise an error. The API reads values (`kind`, `number`, `str`, `bytes`, `list_get`, `object_get`...) and makes them (`new_str`, `new_bytes`, `new_list`, `new_object`...).
- `lube->type(plugin, "Counter", size, release, describe)` declares a type whose objects carry `size` bytes of the plugin's own data: `release` lets go of what that data holds when the last owner lets go, and `describe` says how it prints. `lube->method(...)` adds its methods and `lube->constructor(...)` makes `Counter(...)` work.
- The entry point runs once per process; its functions can run in any isolate, so shared state goes under a lock (`lube->lock_new()`). `LUBE_PLUGIN_API` is the version of the API the plugin was made for: a newer Lube loads it, and an older one says it needs a newer Lube.
- Version 2 of the API added what Arrays and Tensors needed. `lube->op(type, "+", fn)` gives a type an operator: `+ - * / % ** @`, the comparisons, `"neg"`, `"[]"` and `"[]="` (indexing, with several indexes as several arguments), `"len"` (and with `"[]"`, `for x in t`), `"copy"` (which makes `x[i] = v` copy a shared object first, as lists do), and `+= -= *= /= %=` in place when nothing else holds the object. `lube->property(type, "shape", fn)` makes `x.shape` work, `lube->constant(plugin, "pi", 3.14...)` gives the package a Number, and `lube->range(v, ...)` reads a range. `lube->call(vm, f, argc, argv)` and `lube->call_method(vm, obj, "forward", ...)` call back into Lube (`lube->failed(r)` says whether that raised an error), and `lube->object_keys(vm, obj)` lists an object's keys.
- One plugin can use another's: `lube->provide(plugin, &table)` gives other plugins a table of the plugin's own, and `lube->require(plugin, "array")` loads that plugin and returns its table (`src/plugins/array.h` is array's: `nn` makes and reads Arrays through it). A program built with `lube --build` takes along the plugins its plugins require.
- Version 3 added `lube->take_error(vm, buf, size)`: it catches the error a `call` failed with, as text (`file:line: message`), so a plugin can carry on (the web plugin answers 500 and goes on serving). `call_method` reaches a component's handlers, `view` and `leave` too.
- Version 5 added functions that change their first argument, as `push(&xs, x)` does: `lube->changer(plugin, "read_into", fn, 3, 4)` declares one. It is called with `&`, and `argv[0]` is then a value nobody else holds. `lube->bytes_room(argv[0], n)` gives the place for `n` more bytes at the end of Bytes, and `lube->bytes_added(argv[0], n)` says how many were written there.
- Version 6 added what reading and making large things needs (the `json` plugin uses all of it). `lube->object_next(object, &at, &key, &value)` goes through an object's (or Map's) entries in order with no List made of its keys: `at` starts at 0, and it returns 0 after the last entry. `lube->list_items(list, &n)` gives a List's items as they lie in memory, and `lube->str_at(&v, &len)` reads text where `v` is. What these give is borrowed, and the object or List must not change meanwhile. `lube->object_put(object, key, value)` sets a key made by `new_str`, so that many objects can share it.
- Version 4 added `lube->in_unsafe(vm)` (whether the VM is inside an `unsafe { ... }` block), exact 64-bit integer helpers (`int64`, `uint64`, `int_kind`, `sized_int`), and `lube->shareable(type, share, retain_h, unshare, attach)` so plugin handles (`Mmap`, `AtomicInt`, `Mutex`, `SharedBuf`...) can be shared across isolates.
- `src/lube_plugin.h` describes every function, and Lube's own plugins (`src/plugins/fs.c`, `net.c`, `audio.c`, `gfx.c`, `mem.c`, `ffi.c`, `sys.c`, `sync.c` and the rest) are complete examples; `tests/plugins/vec.c` uses every part of version 2.
