# Embedding (C / C++) & Mobile (Android / iOS)

[← Back to README](../README.md) · [Language](language.md) · [Systems](systems.md) · [Native & Tooling](native-and-tooling.md) · [Plugins](plugins.md) · [Stdlib](stdlib.md) · [Embedding & Mobile](embedding-and-mobile.md) · [Architecture & Testing](architecture-and-testing.md)

## Embedding: Lube inside C and C++

A C or C++ program can run Lube: a game's scripts, a tool's configuration, a program's own plugins. `make lib` builds `liblube.a` (all of Lube but its command line), and `src/lube_embed.h` is the API:

```c
// game.c
#include "lube_embed.h"
#include <stdio.h>

static LubeValue add(LubeVM *vm, int argc, const LubeValue *argv) {  // a function of the program's, for Lube
    const LubeAPI *lube = lube_api();
    (void)vm;
    (void)argc;
    return lube->number_value(lube->number(argv[0]) + lube->number(argv[1]));
}

int main(void) {
    const LubeAPI *lube = lube_api();
    LubeVM *vm = lube_open();
    lube_function(vm, "add", add, 2, 2, NULL);
    if (lube_run(vm, "fn update(dt) => add(dt, 1)\nprint(\"loaded\")", "game.lube") != LUBE_OK)
        fprintf(stderr, "%s", lube_error_message(vm));
    LubeValue dt = lube->number_value(0.5), result;
    if (lube_call_global(vm, "update", 1, &dt, &result) == LUBE_OK) {
        printf("%g\n", lube->number(result));  // 1.5
        lube->release(result);                  // what a call gives you is yours
    }
    lube_close(vm);
    return 0;
}
```

```sh
cc game.c -I lube/src lube/liblube.a -lm -lpthread   # Linux: add -ldl. Windows: -lm (and with the plugins
                                                     # inside: -lws2_32 -lgdi32 -luser32)
```

- Code runs as files do, one after another in the same interpreter, so what one run defines the next can use. `lube_run(vm, code, name)` runs text and `lube_run_script(vm, path)` a file. Both return `LUBE_OK`, `LUBE_ERROR` or `LUBE_EXIT`.
- An error never ends the program. `lube_error_message(vm)` gives the message as Lube prints it, with the line and traceback. A script's `exit(n)` ends the script, not the program: no `catch` stops it, the call returns `LUBE_EXIT`, and `lube_exit_code(vm)` gives `n`. Only running out of memory ends the process, after calling the function given to `lube_on_fatal`.
- `lube_get` and `lube_set` read and set globals. `lube_call_global` and `lube_call_value` call Lube's functions (built-ins too). Values are `LubeValue`, read and made with `lube_api()`, the same functions plugins use (see [Writing a plugin](plugins.md#writing-a-plugin)).
- `lube_function(vm, name, fn, min, max, data)` gives Lube a function of the program's, and `lube_api()->function_data(vm)` gives `data` back inside it. For types with methods (a game's entities), write a plugin in the program itself and add it with `lube_plugin_add("game", lube_plugin_init_game)`: scripts then `import game`.
- `lube_set_output` sends what Lube prints to the program. Without it, what scripts print goes to stdout, and errors only to `lube_error_message`.
- Each call into Lube measures the stack the calling thread has left, so a script that recurses too deeply gets an error, even on a thread with a small stack. One thread uses an interpreter at a time; several interpreters can run side by side, and a script's isolates run on threads of their own.
- Plugins come along as for `lube`: as files (`plugins/` next to the program, or `LUBE_PLUGINS`), or inside the library with `make clean lib STATIC_PLUGINS=1`.

From C++, `lube_embed.h` works as it is, since it is `extern "C"`. `src/lube_embed.hpp` adds classes over it: `lube::VM` closes itself, `lube::Value` lets go of its value, functions can be lambdas, and errors are exceptions:

```cpp
#include "lube_embed.hpp"

int score = 0;
lube::VM vm;  // (before the values: they go first)
vm.def("add_score", [&score](lube::VM &, const std::vector<lube::Value> &args) {
    score += static_cast<int>(args[0].number());
    return lube::Value(score);
}, 1, 1);
try {
    vm.run_script("level1.lube");
    vm.call("on_hit", {vm.str("goblin"), lube::Value(3)});
} catch (const lube::Error &e) {
    std::cerr << e.what();  // as Lube says it: the line and the traceback
}
```

A C++ exception thrown in a function given with `def` becomes a Lube error, which the script can catch. `tests/embed/host.c` and `host.cpp` use every part of the API.

A program can also show Lube's windows itself, on a surface of its own (a game engine's texture, a phone's screen): with `src/lube_gfx.h`, `window()` opens on the host, which is given each frame's pixels and gives the script its events. The `gfx` plugin must be inside the program.

```c
#include "lube_gfx.h"

static void show(void *user, const uint32_t *pixels, int w, int h) { /* 0xAARRGGBB, rows top first */ }

LubeGfxHost host = {0};
host.present = show;               // also: pump (called for events), opened and closed (optional)
lube_gfx_set_host(&host);          // window() now opens here

LubeGfxEvent e = {LUBE_GFX_TOUCH_DOWN};
e.x = 10, e.y = 20;                // in the window's pixels: lube_gfx_fit(...) says where it is on the surface
lube_gfx_post(&e);                 // from any thread

LubeGfxEvent pad = {LUBE_GFX_PAD_AXIS};  // a game controller: PAD_CONNECTED (text: its name), PAD_DOWN and
pad.id = 0, pad.key = "left_x";          // PAD_UP (key: a button), PAD_AXIS (key: an axis, value: where it is),
pad.value = -0.5;                        // PAD_DISCONNECTED; id says which
lube_gfx_post(&pad);
```

`tests/embed/gfx_host.c` uses all of it.

## Phones: Android and iOS

`mobile/` has a template app for each: a Lube program that fills the screen, with touches as its input. Both run `mobile/game/main.lube` (a sample: tap to add a ball, with a sound from `sounds/pop.wav`), which also runs on a computer as it is (`lube mobile/game/main.lube`). Put your program there, as `main.lube`, with the files it reads beside it, in folders or not.

- **Android** (`mobile/android`): a NativeActivity, with no Java. Open the folder in Android Studio, or build it with Gradle (`gradle -p mobile/android assembleDebug`, or `installDebug` for a phone plugged in; a program in another folder: `-PlubeGame=/path/to/it`); it needs the NDK. The program's files are copied to the app's own storage, where it runs, when the app is new or has changed (so files the program writes there stay), and what it prints goes to the log (`adb logcat -s lube`). The back button is the `escape` key.
- **iOS** (`mobile/ios`): `cmake -G Xcode -S mobile/ios -B build/ios -DCMAKE_SYSTEM_NAME=iOS` (a program in another folder: `-DLUBE_GAME=/path/to/it`), then open `build/ios/LubeApp.xcodeproj` and run it (on a phone, after choosing a signing team). What it prints goes to Xcode's console.
- The program's window is shown as large as fits, in whole pixels where it can, with black around it: 180 by 320 fills a phone held upright. Touches come as `touch_down`, `touch_move` and `touch_up`, the first finger as the mouse too, so a program written for a mouse works with a finger. A hardware keyboard's keys come as keys, and game controllers as controllers. When the app goes to the background, the program gets `blur`, and on Android it waits there until the app comes back.
- Lube and its plugins are built into the app from `src/` (the templates find it from where they are: elsewhere, give its path with `-DLUBE_SRC=...`). Files, sockets, sound and graphics work as on a computer: sound with Audio Queue on iOS, and AAudio on Android 8 and later (in silence before that).
