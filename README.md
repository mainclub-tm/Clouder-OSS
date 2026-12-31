# Clouder (`v27.0.1`)

[![License](https://img.shields.io/badge/License-BSD_3--Clause-blue.svg)](LICENSE)
[![Version](https://img.shields.io/badge/version-27.0.1-orange.svg)](#)
[![Architecture](https://img.shields.io/badge/arch-x86--64-informational.svg)](#building)

**Clouder (Clouder-OSS)** is an open-source systems and application language with an ahead-of-time x86-64 compiler (`clouderc`), a built-in garbage collector, C/C++ runtime modules, `.cld` standard/game/API libraries, and a test suite.

## Highlights

- **Direct native output:** `clouderc` compiles `.cld` programs to x86-64 machine code and emits COFF/ELF executables or object files (`-c`) without requiring `gcc` or `ld` at compile time.
- **Expressive Clouder syntax:** `act` functions (block and one-line `=` forms), `box` (mutable) and `seal` (constant) bindings, `when` / `orwhen` / `otherwise`, `unless`, `each` range/collection loops (`~>`, `~>=`, `by`), `pick` pattern/range dispatch, `inside`, and `|>` pipes.
- **Built-in runtime & GC:** Arrays, maps, strings, JSON helpers, GC stats (`gc_runs()`), and runtime error reporting.
- **Batteries-included `.cld` libraries:** `stdlib.cld`, `game.cld` (2D game helpers), `kit.cld` (UI kit), `api.cld` (HTTP client & token helpers).
- **Cross-platform modules:** File I/O, HTTP (`http_request`, `http_start`, `http_poll`), crypto, Unix/BSD GUI & GPU layers (`clouder_unix.c`, `clouder_ui_unix.c`, `clouder_gfx_unix.c`, `clouder_gpu_unix.cpp`, `clouder_gpu_unix.h`), and Windows UI/graphics/GPU modules (`clouder_ui.c`, `clouder_gfx.c`, `clouder_gpu.cpp`, `glass_blur.h`).

## Quick Example

```clouder
use "stdlib.cld";

seal FILE = "tasks.txt";

act show(tasks) {
    when len(tasks) == 0 {
        println("The list is empty.");
        give 0;
    }
    each i : 0 ~> len(tasks) {
        println(pad_left(i + 1, 3) + ". " + tasks[i]);
    }
}

act main() {
    box tasks = read_lines(FILE);
    during 1 {
        seal c = menu("Tasks " + date_text(), ["Show", "Add", "Delete", "Exit"]);
        when c == 0 {
            show(tasks);
        } orwhen c == 1 {
            seal t = trim(input("New task: "));
            when t != "" { push(tasks, t); }
        } orwhen c == 2 {
            show(tasks);
            when len(tasks) > 0 {
                seal n = input_int("Number: ");
                when n >= 1 && n <= len(tasks) { remove(tasks, n - 1); }
            }
        } otherwise {
            stop;
        }
        write_lines(FILE, tasks);
    }
}
```

## Building

### Linux / BSD (x86-64)

Requires `gcc`/`g++` (or `clang`), `pkg-config`, X11/OpenGL/GLX, Cairo, and Pango development headers. `http_*` features load `libcurl` at runtime via `dlopen` (including `/usr/local/lib` on FreeBSD/OpenBSD/DragonFly and `/usr/pkg/lib` on NetBSD).

```sh
bash build_native.sh
./clouderc todo.cld -o todo
./todo
```

### Windows (x86-64)

Requires 64-bit MinGW-w64 (`gcc`, `g++`, `windres`, `ar`) in `PATH`.

```bat
build_native.bat
clouderc.exe game_demo.cld -o game_demo.exe
game_demo.exe
```

### Tests & Migration

```sh
sh tests/run.sh
python3 migrate.py old_file.cld
```

## Repository Layout

| Path | Role |
| --- | --- |
| `clouderc.c` | Compiler frontend/codegen, COFF/ELF emitter |
| `clouder_front.c` | Lexer / tokenizer |
| `clouder_core.c` | Core compiler/runtime support |
| `clouder_runtime.c` | Values, operators, built-in functions |
| `clouder_rt.c` / `clouder_rt.h` | Runtime entry point and helpers called by generated code |
| `clouder_gc.c` | Garbage collector |
| `clouder_files.c`, `clouder_http.c`, `clouder_crypto.c`, `clouder_ext.c` | I/O, HTTP, crypto, and extension modules |
| `clouder_unix.c` | Unix/BSD HTTP (`libcurl`) transport layer |
| `clouder_ui_unix.c`, `clouder_gfx_unix.c`, `clouder_gpu_unix.cpp`, `clouder_gpu_unix.h` | Linux/BSD X11 + GLX/OpenGL + Cairo/Pango UI, canvas, and 3D GPU backend |
| `clouder_ui.c`, `clouder_gfx.c`, `clouder_gpu.cpp`, `glass_blur.h` | Windows Win32/Direct2D/Direct3D UI, canvas, and GPU/blur backend |
| `build_native.sh` / `build_native.bat` | Native cross-platform build scripts (Linux, BSD, Windows) |
| `stdlib.cld` | Standard library (math, lists, text, fixed-point `dec_*`, prompts, files, date/time, `assert`) |
| `game.cld` / `GAME.md` | 2D game library and API reference |
| `kit.cld` / `fps.cld` | UI kit and FPS benchmark |
| `api.cld` / `auth_console.cld` / `auth_app.cld` | HTTP API client and auth examples |
| `paint.cld` / `gallery.cld` / `messenger.cld` | Sample GUI applications |
| `migrate.py` | Syntax migration helper |
| `tests/` | `.cld` test suites, expected `.out` files, error cases, and `run.sh` |

## Documentation

See [documentation.md](documentation.md) for the Clouder language guide and module usage examples.

## License

BSD 3-Clause License — see [LICENSE](LICENSE) and [LICENSE.txt](LICENSE.txt).
