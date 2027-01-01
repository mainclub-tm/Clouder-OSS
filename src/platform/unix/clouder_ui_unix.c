#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <locale.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include "clouder_ext.h"
#include "clouder_gpu.h"
#include "clouder_gpu_unix.h"

#define MAX_ITEMS 1024
enum { K_FREE, K_WINDOW, K_CANVAS };

typedef struct {
    int kind;
    Window win;
    int w, h;
    int moves, hand, dirty;
    int anchor_l, anchor_r, anchor_t, anchor_b;
    Cursor cursor_arrow, cursor_hand;
    CldXCanvas gpu;
    XIC ic;                     /* turns key presses into typed text */
} XItem;

static Display *dpy;
static XIM xim;
static Atom wm_delete, xa_clipboard, xa_targets, xa_utf8;
static XItem items[MAX_ITEMS];
static int started, dpi = 96;

static void x_start(void) {
    if (started) return;
    started = 1;
    XInitThreads();
    setlocale(LC_CTYPE, "");    /* the input method follows the user's locale */
    dpy = XOpenDisplay(NULL);
    if (!dpy) die("ui: cannot open X11 display", 0);
    wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    xa_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    xa_targets = XInternAtom(dpy, "TARGETS", False);
    xa_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    XSetLocaleModifiers("");
    xim = XOpenIM(dpy, 0, 0, 0);
    if (!xim) {                 /* the configured input method is not running */
        XSetLocaleModifiers("@im=none");
        xim = XOpenIM(dpy, 0, 0, 0);
    }
    gpu_unix_scale(dpi);
}

static int find_id(Window w) {
    int i;
    for (i = 1; i < MAX_ITEMS; i++) if (items[i].kind != K_FREE && items[i].win == w) return i;
    return 0;
}

static XItem *item_of(i64 id, const char *ctx) {
    if (id < 1 || id >= MAX_ITEMS || items[id].kind == K_FREE) die(ctx, 0);
    return &items[id];
}

static void post_ev(const char *kind, int id, int x, int y, int key) {
    Event e = { 0 };
    e.kind = kind;
    e.id = id;
    e.win = id;
    e.x = x;
    e.y = y;
    e.key = key;
    cld_post(e);
}

/* event "char", key = Unicode code, the same as WM_CHAR on Windows */
static void post_chars(XItem *it, XKeyEvent *key, int id) {
    char small[64], *buf = small;
    KeySym ks;
    Status status = 0;
    int n, i = 0;
    if (it->ic) {
        n = Xutf8LookupString(it->ic, key, buf, sizeof small, &ks, &status);
        if (status == XBufferOverflow) {
            buf = malloc((size_t)n);
            if (!buf) return;
            n = Xutf8LookupString(it->ic, key, buf, n, &ks, &status);
        }
        if (status != XLookupChars && status != XLookupBoth) n = 0;
    } else {                    /* no input method: Latin-1 only */
        n = XLookupString(key, buf, sizeof small, &ks, 0);
    }
    while (i < n) {
        unsigned char c = (unsigned char)buf[i++];
        int code = c, more = 0;
        if (it->ic && c >= 0xC0) {
            more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            code = c & (0x3F >> more);
            while (more-- > 0 && i < n) code = (code << 6) | (buf[i++] & 0x3F);
        }
        post_ev("char", id, 0, 0, code);
    }
    if (buf != small) free(buf);
}

static int spawn_player(const char *cmd, const char *path) {
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        execlp(cmd, cmd, path, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return 0;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void *play_worker(void *arg) {
    char *path = (char *)arg;
    static const char *players[] = {
        "pw-play", "paplay", "aplay", "ffplay", "mpv",
        "audioplay", "wavplay", NULL
    };
    for (int i = 0; players[i]; i++) {
        if (spawn_player(players[i], path)) break;
    }
    free(path);
    return NULL;
}

void ui_pump(void) {
    if (!dpy) return;
    while (XPending(dpy)) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        if (XFilterEvent(&ev, None)) continue;   /* taken by the input method */
        int id = find_id(ev.xany.window);
        if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == wm_delete) {
            post_ev("close", id, 0, 0, 0);
        } else if (ev.type == Expose) {
            if (id) gpu_unix_present(&items[id].gpu);
        } else if (ev.type == ConfigureNotify) {
            if (id) {
                items[id].w = ev.xconfigure.width;
                items[id].h = ev.xconfigure.height;
                gpu_unix_resize(&items[id].gpu, items[id].w, items[id].h);
                post_ev("resize", id, items[id].w, items[id].h, 0);
            }
        } else if (ev.type == ButtonPress || ev.type == ButtonRelease) {
            int btn = ev.xbutton.button == Button1 ? 1 : ev.xbutton.button == Button3 ? 2 : 0;
            if (ev.xbutton.button == Button4 || ev.xbutton.button == Button5) {
                post_ev("wheel", id, 0, 0, ev.xbutton.button == Button4 ? 1 : -1);
            } else {
                post_ev(ev.type == ButtonPress ? "mousedown" : "mouseup",
                        id, ev.xbutton.x, ev.xbutton.y, btn);
            }
        } else if (ev.type == MotionNotify) {
            if (id && items[id].moves)
                post_ev("mousemove", id, ev.xmotion.x, ev.xmotion.y, (ev.xmotion.state & Button1Mask) ? 1 : 0);
        } else if (ev.type == FocusIn || ev.type == FocusOut) {
            if (id && items[id].ic) {
                if (ev.type == FocusIn) XSetICFocus(items[id].ic);
                else XUnsetICFocus(items[id].ic);
            }
        } else if (ev.type == KeyPress) {
            /* an input method sends finished text with keycode 0 */
            if (ev.xkey.keycode) {
                KeySym ks = XLookupKeysym(&ev.xkey, 0);
                if (ks == XK_Return) post_ev("enter", id, 0, 0, 13);
                post_ev("key", id, 0, 0, (int)ks);
            }
            if (id) post_chars(&items[id], &ev.xkey, id);
        }
    }
    for (int i = 1; i < MAX_ITEMS; i++) {
        if (items[i].kind != K_FREE && items[i].dirty) {
            items[i].dirty = 0;
            gpu_unix_present(&items[i].gpu);
        }
    }
}

void ui_idle(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    if (ms > 0) nanosleep(&ts, 0);
}

void CLD_ABI cld_on_die(const char *message, const char *extra) {
    (void)message; (void)extra;
}

void *ui_canvas_window(i64 id) {
    XItem *it = item_of(id, "ui: no such canvas");
    it->dirty = 1;
    return &it->gpu;
}
void *ui_window_handle(i64 id) {
    XItem *it = item_of(id, "ui: no such window");
    return &it->gpu;
}

FN(f_window) {
    x_start();
    int w = (int)INT(1), h = (int)INT(2), id = -1;
    for (int i = 1; i < MAX_ITEMS; i++) if (items[i].kind == K_FREE) { id = i; break; }
    if (id < 0) die("ui: too many windows", 0);

    Window win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, (unsigned)w, (unsigned)h,
                                     0, BlackPixel(dpy, DefaultScreen(dpy)), WhitePixel(dpy, DefaultScreen(dpy)));
    XStoreName(dpy, win, STR(0));
    XSetWMProtocols(dpy, win, &wm_delete, 1);
    XSelectInput(dpy, win, ExposureMask | StructureNotifyMask | KeyPressMask |
                 ButtonPressMask | ButtonReleaseMask | PointerMotionMask | FocusChangeMask);
    XIC ic = xim ? XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                             XNClientWindow, win, XNFocusWindow, win, (char *)NULL) : 0;
    XMapWindow(dpy, win);
    XFlush(dpy);

    memset(&items[id], 0, sizeof items[id]);
    items[id].kind = K_WINDOW;
    items[id].win = win;
    items[id].ic = ic;
    items[id].w = w;
    items[id].h = h;
    items[id].anchor_l = 1;
    items[id].anchor_t = 1;
    items[id].cursor_arrow = XCreateFontCursor(dpy, XC_left_ptr);
    items[id].cursor_hand = XCreateFontCursor(dpy, XC_hand2);
    if (items[id].cursor_arrow) XDefineCursor(dpy, win, items[id].cursor_arrow);
    gpu_unix_init_canvas(&items[id].gpu, dpy, win, w, h);
    ret_int(out, id);
}

FN(f_canvas) { ret_int(out, INT(0)); }
FN(f_rgb) { (void)argc; ret_int(out, ((INT(0) & 255) << 16) | ((INT(1) & 255) << 8) | (INT(2) & 255)); }

FN(f_anchor) {
    XItem *it = item_of(INT(0), "ui_anchor: no such window or control");
    const char *s = STR(1);
    it->anchor_l = strchr(s, 'l') != 0;
    it->anchor_r = strchr(s, 'r') != 0;
    it->anchor_t = strchr(s, 't') != 0;
    it->anchor_b = strchr(s, 'b') != 0;
    ret_int(out, 0);
}

FN(f_focus) {
    XItem *it = item_of(INT(0), "ui_focus: no such window or control");
    if (dpy && it->win) {
        XSetInputFocus(dpy, it->win, RevertToParent, CurrentTime);
        XFlush(dpy);
    }
    ret_int(out, 0);
}

FN(f_active) {
    XItem *it = item_of(INT(0), "ui_active: no such window");
    Window focus = 0;
    int revert = 0;
    if (!dpy || !it->win) { ret_int(out, 0); return; }
    XGetInputFocus(dpy, &focus, &revert);
    ret_int(out, focus == it->win);
}

FN(f_key_down) {
    x_start();
    int code = (int)INT(0);
    char keys[32];
    XQueryKeymap(dpy, keys);

    KeySym syms[2];
    syms[0] = (KeySym)code;
    syms[1] = 0;
    if (code >= 'a' && code <= 'z') syms[1] = (KeySym)(code - 32);
    else if (code >= 'A' && code <= 'Z') syms[1] = (KeySym)(code + 32);

    int down = 0;
    for (int s = 0; s < 2 && !down; s++) {
        if (!syms[s]) continue;
        KeyCode kc = XKeysymToKeycode(dpy, syms[s]);
        if (kc && (keys[kc >> 3] & (1 << (kc & 7)))) down = 1;
    }
    ret_int(out, down);
}

FN(f_cursor) {
    XItem *it = item_of(INT(0), "ui_cursor: no such canvas");
    int hand = INT(1) != 0;
    it->hand = hand;
    if (dpy && it->win) {
        Cursor cur = hand ? it->cursor_hand : it->cursor_arrow;
        if (!cur) cur = XCreateFontCursor(dpy, hand ? XC_hand2 : XC_left_ptr);
        if (cur) {
            XDefineCursor(dpy, it->win, cur);
            XFlush(dpy);
        }
    }
    ret_int(out, 0);
}

FN(f_beep) {
    (void)argc; (void)v; (void)t;
    x_start();
    XBell(dpy, 0);
    XFlush(dpy);
    ret_int(out, 0);
}

FN(f_play) {
    const char *path = STR(0);
    char *copy = strdup(path);
    pthread_t th;
    (void)argc; (void)v; (void)t;
    if (!copy) { ret_int(out, 0); return; }
    if (pthread_create(&th, NULL, play_worker, copy) != 0) {
        free(copy);
        ret_int(out, 0);
        return;
    }
    pthread_detach(th);
    ret_int(out, 1);
}

FN(f_draw_clear) {
    CldXCanvas *c = (CldXCanvas *)ui_canvas_window(INT(0));
    gpu_unix_clear(c, (unsigned)INT(1));
    ret_int(out, 0);
}
FN(f_draw_line) {
    CldXCanvas *c = (CldXCanvas *)ui_canvas_window(INT(0));
    gpu_unix_line(c, (float)INT(1), (float)INT(2), (float)INT(3), (float)INT(4),
                  (unsigned)INT(5), argc > 6 ? (float)INT(6) : 1.0f, 255);
    ret_int(out, 0);
}
FN(f_draw_rect) {
    CldXCanvas *c = (CldXCanvas *)ui_canvas_window(INT(0));
    gpu_unix_rect(c, (float)INT(1), (float)INT(2), (float)INT(3), (float)INT(4), 0, (unsigned)INT(5), 255);
    ret_int(out, 0);
}
FN(f_draw_circle) {
    CldXCanvas *c = (CldXCanvas *)ui_canvas_window(INT(0));
    gpu_unix_ellipse(c, (float)INT(1), (float)INT(2), (float)INT(3), (float)INT(4), (unsigned)INT(5), 255);
    ret_int(out, 0);
}
FN(f_draw_round) {
    CldXCanvas *c = (CldXCanvas *)ui_canvas_window(INT(0));
    gpu_unix_rect(c, (float)INT(1), (float)INT(2), (float)INT(3), (float)INT(4), 8, (unsigned)INT(5), 255);
    ret_int(out, 0);
}
FN(f_draw_frame) {
    CldXCanvas *c = (CldXCanvas *)ui_canvas_window(INT(0));
    gpu_unix_border(c, (float)INT(1) + 0.5f, (float)INT(2) + 0.5f, (float)INT(3) - 1, (float)INT(4) - 1,
                    0, (unsigned)INT(5), 1, 255);
    ret_int(out, 0);
}
FN(f_draw_text) {
    CldXCanvas *c = (CldXCanvas *)ui_canvas_window(INT(0));
    gpu_unix_text(c, STR(3), (float)INT(1), (float)INT(2), 10000, 10000,
                  argc > 5 ? (float)INT(5) : 14.0f, 0, (unsigned)INT(4), 0, 0);
    ret_int(out, 0);
}
FN(f_draw_measure) {
    float w = 0, h = 0;
    Arr *a = cld_array();
    (void)argc;
    gpu_unix_measure(STR(1), (float)INT(2), 0, (float)INT(3), &w, &h);
    cld_push_val(a, (i64)(w + 0.999f), V_INT);
    cld_push_val(a, (i64)(h + 0.999f), V_INT);
    ret_arr(out, a);
}
FN(f_draw_wrap) {
    CldXCanvas *c = (CldXCanvas *)ui_canvas_window(INT(0));
    gpu_unix_text(c, STR(4), (float)INT(1), (float)INT(2), (float)INT(3), 10000,
                  (float)INT(6), 0, (unsigned)INT(5), 0, 0);
    ret_int(out, 0);
}
FN(f_mouse_moves) {
    XItem *it = item_of(INT(0), "ui_mouse_moves: no such canvas");
    it->moves = INT(1) != 0;
    ret_int(out, 0);
}
FN(f_close) {
    i64 id = INT(0);
    if (id >= 1 && id < MAX_ITEMS && items[id].kind != K_FREE) {
        gpu_unix_drop(&items[id].gpu);
        if (items[id].cursor_arrow) XFreeCursor(dpy, items[id].cursor_arrow);
        if (items[id].cursor_hand) XFreeCursor(dpy, items[id].cursor_hand);
        if (items[id].ic) XDestroyIC(items[id].ic);
        XDestroyWindow(dpy, items[id].win);
        XFlush(dpy);
        memset(&items[id], 0, sizeof items[id]);
    }
    ret_int(out, 0);
}

/* HTTP helpers from clouder_unix.c */
extern void f_http_get_impl(i64 argc, const i64 *v, const i64 *t, Val *out);
extern void f_http_post_impl(i64 argc, const i64 *v, const i64 *t, Val *out);

FN(wrap_get) { f_http_get_impl(argc, v, t, out); }
FN(wrap_post) { f_http_post_impl(argc, v, t, out); }

const CldEntry ui_functions[] = {
    { "ui_window", f_window, 3, 3 },
    { "ui_canvas", f_canvas, 5, 5 },
    { "ui_close", f_close, 1, 1 },
    { "ui_mouse_moves", f_mouse_moves, 2, 2 },
    { "ui_anchor", f_anchor, 2, 2 },
    { "ui_focus", f_focus, 1, 1 },
    { "ui_active", f_active, 1, 1 },
    { "ui_key_down", f_key_down, 1, 1 },
    { "ui_cursor", f_cursor, 2, 2 },
    { "ui_beep", f_beep, 0, 0 },
    { "ui_play", f_play, 1, 1 },
    { "rgb", f_rgb, 3, 3 },
    { "draw_clear", f_draw_clear, 2, 2 },
    { "draw_line", f_draw_line, 6, 7 },
    { "draw_rect", f_draw_rect, 6, 6 },
    { "draw_circle", f_draw_circle, 6, 6 },
    { "draw_round", f_draw_round, 6, 6 },
    { "draw_frame", f_draw_frame, 6, 6 },
    { "draw_text", f_draw_text, 5, 6 },
    { "draw_measure", f_draw_measure, 4, 4 },
    { "draw_wrap", f_draw_wrap, 7, 7 },
    { "http_get", wrap_get, 1, 1 },
    { "http_post", wrap_post, 2, 3 },
    { 0, 0, 0, 0 }
};
