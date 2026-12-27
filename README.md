# Clouder

[![License](https://img.shields.io/badge/License-BSD_3--Clause-blue.svg)](LICENSE)
![Release](https://img.shields.io/badge/version-beta--1.0.1-orange.svg)

**Clouder** (Clouder-OSS) is an open-source programming language exploring an alternative to **Rust** — combining a native C/C++/Assembly core, built-in garbage collection, `.cld` modules, and a lightweight standard library.

> **Status:** Early Beta (`beta-1.0.1`). Syntax, standard library APIs, and build tooling are actively evolving.

## Language Overview

- **Syntax & Bindings:** Functions via `fn`, mutable bindings via `var`, immutable bindings via `let`, range-based `for i in a..b`, `while`, and `if / else if / else`.
- **Data Structures & Helpers:** Dynamic lists (`[]`, `push`, `pop`, `remove`, `len`), maps (`map()`, `keys`), strings, and fixed-point decimal helpers (`dec`, `dec_str`, `dec_mul`, `dec_div` with 4 fractional digits).
- **Standard Library (`stdlib.cld`):** Math utilities (`gcd`, `lcm`, `is_prime`, `sqrt`, `clamp`), list operations (`sort`, `quick_sort`, `binary_search`, `shuffle`, `unique`), text helpers, CLI prompts (`input_int`, `confirm`, `menu`), file I/O (`read_lines`, `write_lines`, `save_map`, `load_map`), date/time formatting, and `assert`.
- **Native & Platform Layer:**
  - **Unix/Linux/Android (Termux):** `clouder_core.c`, `clouder_unix.c`, `clouder_ext.c`, `clouder_http.c`, `clouder_crypto.c`, `clouder_files.c`, `clouder_gc.c` -> `./clouder`.
  - **Windows (x64):** `clouder.asm` (`ml64`), `clouder_gpu.cpp` (`cl`), `clouder_ui.c`, `clouder_gfx.c`, `clouder_ext.c`, `clouder_http.c`, `clouder_crypto.c`, `clouder_files.c`, `clouder_gc.c` -> `clouder.exe` (16 MB stack, console subsystem), plus bundled runtime DLLs in the beta archive.

## Example

```clouder
// Task list persisted to tasks.txt
import "stdlib.cld"

let FILE = "tasks.txt";

fn show(tasks) {
    if len(tasks) == 0 {
        println("The list is empty.");
        return 0;
    }
    for i in 0..len(tasks) { println(pad_left(i + 1, 3) + ". " + tasks[i]); }
}

fn main() {
    var tasks = read_lines(FILE);
    while 1 {
        let c = menu("Tasks " + date_text(), ["Show", "Add", "Delete", "Exit"]);
        if c == 0 {
            show(tasks);
        } else if c == 1 {
            let t = trim(input("New task: "));
            if t != "" { push(tasks, t); }
        } else if c == 2 {
            show(tasks);
            if len(tasks) > 0 {
                let n = input_int("Number: ");
                if n >= 1 && n <= len(tasks) { remove(tasks, n - 1); }
            }
        } else {
            break;
        }
        write_lines(FILE, tasks);
    }
}
```

## Building from Source

Clone the repository:

```bash
git clone [https://github.com/mainclub-tm/Clouder-OSS.git](https://github.com/mainclub-tm/Clouder-OSS.git)
cd Clouder-OSS/clouder_oss
```

### Linux, FreeBSD, and Android (Termux) — 64-bit

Requires a C11-capable compiler (`cc` / `gcc` / `clang`) and pthreads (`-ldl` is linked automatically on Linux).

```sh
sh build.sh
```

Output binary: `./clouder`.

### Windows (x64)

Run inside **x64 Native Tools Command Prompt for VS** from the project folder (requires MSVC `cl`, MASM `ml64`, and `link`):

```bat
build.bat
```

Output binary: `clouder.exe` (linked against `kernel32.lib` and `msvcrt.lib` with `/stack:16777216`).

## Project Structure

```text
clouder_oss/
├── clouder.asm              # x64 MASM assembly module (Windows build)
├── clouder_core.c           # Core runtime (Unix/Linux build)
├── clouder_unix.c           # Unix/Linux/Termux platform layer
├── clouder_call.c           # Call & dispatch logic
├── clouder_gc.c             # Garbage collector
├── clouder_ext.c/.h         # Extension API
├── clouder_files.c/.h       # File I/O layer
├── clouder_crypto.c         # Cryptography
├── clouder_http.c/.h        # HTTP networking
├── clouder_gfx.c            # Graphics subsystem (Windows build)
├── clouder_gpu.cpp/.h       # GPU subsystem (Windows build)
├── clouder_ui.c             # UI subsystem (Windows build)
├── stdlib.cld               # Standard library (math, lists, text, dec, I/O)
├── api.cld / auth_*.cld / kit.cld / paint.cld / plus.cld / todo.cld
├── build.sh                 # POSIX / Termux build script
├── build.bat                # MSVC x64 build script
├── server.js                # Companion Node.js script
└── LICENSE                  # BSD 3-Clause License
```

## Contributing

1. Fork the repository.
2. Create a feature branch (`git checkout -b feat/your-feature`).
3. Commit your changes (`git commit -m "feat: describe your change"`).
4. Push your branch (`git push origin feat/your-feature`).
5. Open a Pull Request.

## License

Licensed under the **BSD 3-Clause License** — see [LICENSE](LICENSE) for details.
````[cite: 1, 2, 3, 4, 5]
