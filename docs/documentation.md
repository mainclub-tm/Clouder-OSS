# Clouder Language & Coding Guide (`v27.0.1`)

This guide documents how to write `.cld` programs using Clouder's actual syntax, control flow, data structures, modules, and platform APIs.

## 1. Comments & Imports

```clouder
// Line comment
/* Block
   comment */

use "stdlib.cld";
use "game.cld";
use "api.cld";
```

## 2. Variables & Constants

- `box` declares a mutable variable.
- `seal` declares a constant/binding (avoid reassigning `seal` bindings; see `tests/compat.cld`).

```clouder
seal LIMIT = 10;
box count = 0;
box name = "Clouder";
```

## 3. Literals, Operators & Optional Type Annotations

```clouder
act twice(x) = x * 2;
act add(a as int, b as int) gives int = a + b;

act greet(prefix) {
    give prefix + "!";
}

act nothing() {
    give;
}
```

Supported expression features seen in the test suite:
- Numeric literals: decimal with `_` separators (`1_000_000`), hex (`0xFF`), binary (`0b1010`), octal (`0o17`).
- Chars & escapes: `'A'`, `'\n'`, `"\x41\x42"`.
- Booleans & null: `true`, `false`, `null`.
- Arithmetic & bitwise: `+`, `-`, `*`, `/`, `%`, `**`, `&`, `|`, `^`, `~`, `<<`, `>>`, compound assignments (`+=`, `**=`, `&=`, `|=`, `^=`, `<<=`, `>>=`).
- Ternary: `cond ? a : b`.
- Membership: `2 inside [1, 2]`, `"ell" inside "hello"`, `"k" inside map("k", 1)`.
- Pipes: `5 |> twice |> add(1)`.

## 4. Conditionals

```clouder
act classify(n) {
    when n > 0 {
        give "pos";
    } orwhen n < 0 {
        give "neg";
    } otherwise {
        give "zero";
    }
}

act guard(x) {
    unless x == 0 {
        println("non-zero");
    }
}
```

## 5. Loops & Control Flow

```clouder
act loops_demo() {
    // Exclusive range (~>), inclusive range (~>=), optional step (`by`)
    each i : 0 ~> 5 { print(i); }
    each i : 1 ~>= 3 { print(i); }
    each i : 9 ~> 0 by -3 { print("", i); }

    // Lists, strings, maps, indexed iteration
    each x : [4, 5] { print(x); }
    each ix, v : ["p", "q"] {
        when ix == 0 { skip; }
        println(ix, v);
    }

    // Condition & infinite loops
    box n = 0;
    during n < 3 { n += 1; }
    until n == 0 { n -= 1; }
    repeat 3 { print("r"); }

    do {
        n += 1;
    } during n < 2;

    forever {
        n += 1;
        when n > 5 { stop; }
    }
}
```

## 6. `pick` Dispatch

```clouder
act describe_score(v) {
    pick v {
        is 0 -> { println("zero"); }
        is 1, 2 -> { println("low"); }
        is 3 ~> 5 -> { println("mid"); }
        is 6 ~>= 10 -> { println("high"); }
        otherwise -> { println("other"); }
    }
}
```

## 7. Lists, Maps & JSON

```clouder
act collections_demo() {
    box list = [3, 1, 2];
    push(list, 4);
    pop(list);
    remove(list, 0);
    sort(list);
    println(len(list), join(list, "-"));

    box m = map("a", 1, "b", [1, 2]);
    m.c = 5;
    m["a"] += 10;
    when has(m, "c") {
        println(type(m), keys(m), json_encode(m));
    }
}
```

## 8. Standard Library (`stdlib.cld`)

Key helpers provided by `stdlib.cld`:
- **Math:** `sign`, `clamp`, `is_even`, `is_odd`, `pow`, `sqrt`, `gcd`, `lcm`, `factorial`, `is_prime`, `rand_range`.
- **Lists:** `range`, `slice`, `copy`, `extend`, `swap`, `index_of`, `contains`, `count`, `sum`, `average`, `min_of`, `max_of`, `reverse`, `shuffle`, `choice`, `unique`, `sort`, `binary_search`.
- **Text:** `repeat`, `pad_left`, `pad_right`, `starts_with`, `ends_with`, `replace`, `count_text`, `reverse_text`, `capitalize`, `is_digit`, `is_int`.
- **Fixed-point decimals (4 fractional digits as int):** `dec`, `dec_str`, `dec_mul`, `dec_div`.
- **Prompts:** `input_int`, `confirm`, `menu`.
- **Files:** `read_lines`, `write_lines`, `save_map`, `load_map`.
- **Date/time & assertions:** `date_text`, `time_text`, `assert`.

## 9. HTTP & API Client (`api.cld`)

```clouder
use "api.cld";

act main() {
    API_URL = "http://127.0.0.1:3000";
    seal got = api_call("GET", "/api/data", 0);
    when got.ok {
        println(json_encode(got.data));
    } otherwise {
        println(got.error);
    }
}
```

## 10. 2D Games (`game.cld`)

Angles are in degrees; `g_sin`/`g_cos` are scaled by 1000. See `GAME.md` and `game_demo.cld` for the full function list.

```clouder
use "game.cld";

act main() {
    g_open("Coins", 800, 600);
    seal player = g_entity(390, 290, 24, 24);
    box sparks = [];

    during g_next() {
        when g_key_pressed(KEY_ESC) { g_quit(); }
        g_set_velocity(player, g_axis_x() * 5, g_axis_y() * 5);
        g_move(player);
        g_keep_inside(player, g_width(), g_height());
        g_particles_update(sparks, 0);

        g_clear(rgb(18, 20, 32));
        g_draw_entity(player, GREEN());
        g_particles_draw(sparks, 4);
    }
}
```

## 11. Cross-Platform UI & Canvas (`paint.cld` pattern)

UI/canvas APIs (`ui_*`, `draw_*`, `kit_*`) are implemented on Windows (Win32 / Direct2D / Direct3D) and on Linux/BSD (X11 / GLX / OpenGL / Cairo / Pango) so `.cld` apps do not need OS-specific rewrites.

```clouder
act main() {
    seal win = ui_window("Clouder Paint", 800, 560);
    seal wipe = ui_button(win, "Clear", 10, 8, 90, 28);
    seal area = ui_canvas(win, 10, 46, 780, 504);
    ui_mouse_moves(area, 1);

    box down = 0;
    box x = 0;
    box y = 0;
    box color = rgb(30, 90, 200);

    during 1 {
        seal e = ui_wait(-1);
        when e.kind == "close" { stop; }
        orwhen e.kind == "click" && e.id == wipe {
            draw_clear(area, rgb(255, 255, 255));
        }
        orwhen e.kind == "mousedown" && e.key == 1 {
            down = 1; x = e.x; y = e.y;
        }
        orwhen e.kind == "mouseup" { down = 0; }
        orwhen e.kind == "mousemove" && down {
            draw_line(area, x, y, e.x, e.y, color, 4);
            x = e.x; y = e.y;
        }
    }
    ui_close(win);
}
```

## 12. Compiling & Testing Workflow

- Compile an executable: `clouderc app.cld -o app` (or `app.exe`).
- Compile an object file only: `clouderc -c app.cld -o app.o`.
- Run regression tests: `sh tests/run.sh`.
- Check error fixtures in `tests/errors/` when debugging parser/runtime diagnostics.
