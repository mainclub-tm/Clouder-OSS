/* clouder_ui.c - windows, controls, canvas, dialogs, sound and HTTP for Clouder */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <winhttp.h>
#include "clouder_ext.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

enum { K_FREE, K_WINDOW, K_BUTTON, K_LABEL, K_INPUT, K_TEXTAREA, K_LIST, K_COMBO,
       K_CHECK, K_RADIO, K_GROUP, K_PROGRESS, K_SLIDER, K_CANVAS, K_IMAGE };

#define MAX_ITEMS 1024
typedef struct {
    HWND h;
    int kind, win;                  /* win = id of the owner window */
    int x, y, w, hh;                /* design rectangle, unscaled */
    int left, top, right, bottom;   /* anchors */
    int base_w, base_h;             /* window size the rectangle belongs to */
    int min_w, min_h;               /* windows only */
    int colored;
    COLORREF fg, bg;
    HBRUSH brush;
    HFONT font;
    HDC dc;                         /* canvas */
    HBITMAP bmp;
    int cw, ch;                     /* canvas bitmap size in pixels */
    int moves;                      /* canvas reports mouse moves */
    int hand;                       /* canvas shows the hand cursor */
    int tracking;                   /* waiting for the mouse to leave */
} Item;

static Item items[MAX_ITEMS];
static HFONT ui_font_default;
static int dpi = 96, quiet, menu_next = 1000, started;
static NOTIFYICONDATAW tray;
static int tray_on;

#define S(n) MulDiv((int)(n), dpi, 96)      /* design units -> pixels */
#define U(n) MulDiv((int)(n), 96, dpi)      /* pixels -> design units */

/* ---------------------------------------------------------- text */

static WCHAR *wide(const char *s) {         /* UTF-8 -> UTF-16, "\n" -> "\r\n" */
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, 0, 0), i, j = 0;
    WCHAR *a = cld_alloc((size_t)n * sizeof(WCHAR));
    WCHAR *b = cld_alloc((size_t)n * 2 * sizeof(WCHAR));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, a, n);
    for (i = 0; i < n; i++) {
        if (a[i] == L'\n' && (i == 0 || a[i - 1] != L'\r')) b[j++] = L'\r';
        b[j++] = a[i];
    }
    cld_free(a);
    return b;
}

static char *narrow(const WCHAR *w) {       /* UTF-16 -> UTF-8 without "\r" */
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, 0, 0, 0, 0), i, j = 0;
    char *s = cld_alloc((size_t)n + 1);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, 0, 0);
    for (i = 0; s[i]; i++) if (s[i] != '\r') s[j++] = s[i];
    s[j] = 0;
    return s;
}

static void ret_wide(Val *out, const WCHAR *w) { out->v = (i64)narrow(w); out->t = V_STR; }

static char *window_text(HWND h) {
    int n = GetWindowTextLengthW(h);
    WCHAR *w = cld_alloc(((size_t)n + 1) * sizeof(WCHAR));
    char *s;
    GetWindowTextW(h, w, n + 1);
    s = narrow(w);
    cld_free(w);
    return s;
}

static void set_text(HWND h, const char *s) {
    WCHAR *w = wide(s);
    quiet++;
    SetWindowTextW(h, w);
    quiet--;
    cld_free(w);
}

/* ---------------------------------------------------------- items */

static Item *item(i64 id) {
    if (id < 1 || id >= MAX_ITEMS || items[id].kind == K_FREE) die("ui: no such window or control", 0);
    return &items[id];
}
static Item *window_item(i64 id) {
    Item *it = item(id);
    if (it->kind != K_WINDOW) die("ui: a window id is expected", 0);
    return it;
}
static int new_item(int kind) {
    int i;
    for (i = 1; i < MAX_ITEMS; i++)
        if (items[i].kind == K_FREE) {
            memset(&items[i], 0, sizeof items[i]);
            items[i].kind = kind;
            return i;
        }
    die("ui: too many controls", 0);
    return 0;
}
static int id_of(HWND h) {
    int i;
    if (!h) return 0;
    for (i = 1; i < MAX_ITEMS; i++) if (items[i].kind != K_FREE && items[i].h == h) return i;
    return 0;
}
static void release(Item *it) {
    if (it->brush) DeleteObject(it->brush);
    if (it->font) DeleteObject(it->font);
    if (it->dc) DeleteDC(it->dc);
    if (it->bmp) DeleteObject(it->bmp);
    memset(it, 0, sizeof *it);
}

static void post(const char *kind, int id, int x, int y, int key) {
    Event e = { 0 };
    e.kind = kind;
    e.id = id;
    e.win = id ? (items[id].kind == K_WINDOW ? id : items[id].win) : 0;
    e.x = x; e.y = y; e.key = key;
    cld_post(e);
}

/* ---------------------------------------------------------- canvas */

static void canvas_resize(Item *it, int w, int h) {
    HDC screen, dc;
    HBITMAP bmp;
    RECT all;
    if (w <= it->cw && h <= it->ch) return;
    if (w < it->cw) w = it->cw;
    if (h < it->ch) h = it->ch;
    screen = GetDC(0);
    dc = CreateCompatibleDC(screen);
    bmp = CreateCompatibleBitmap(screen, w, h);
    ReleaseDC(0, screen);
    SelectObject(dc, bmp);
    all.left = 0; all.top = 0; all.right = w; all.bottom = h;
    FillRect(dc, &all, (HBRUSH)GetStockObject(WHITE_BRUSH));
    if (it->dc) {
        BitBlt(dc, 0, 0, it->cw, it->ch, it->dc, 0, 0, SRCCOPY);
        DeleteDC(it->dc);
        DeleteObject(it->bmp);
    }
    it->dc = dc; it->bmp = bmp; it->cw = w; it->ch = h;
}

static LRESULT CALLBACK canvas_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    int id = id_of(h);
    int x = U(GET_X_LPARAM(lp)), y = U(GET_Y_LPARAM(lp));
    if (!id) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        BitBlt(dc, 0, 0, items[id].cw, items[id].ch, items[id].dc, 0, 0, SRCCOPY);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: SetFocus(h); SetCapture(h); post("mousedown", id, x, y, 1); return 0;
    case WM_RBUTTONDOWN: SetFocus(h); post("mousedown", id, x, y, 2); return 0;
    case WM_LBUTTONUP: ReleaseCapture(); post("mouseup", id, x, y, 1); return 0;
    case WM_RBUTTONUP: post("mouseup", id, x, y, 2); return 0;
    case WM_LBUTTONDBLCLK: post("dblclick", id, x, y, 1); return 0;
    case WM_MOUSELEAVE:
        items[id].tracking = 0;
        post("mouseleave", id, -1, -1, 0);
        return 0;
    case WM_SETCURSOR:
        if (items[id].hand && LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(0, (LPCWSTR)IDC_HAND));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE:
        if (items[id].moves && !items[id].tracking) {
            TRACKMOUSEEVENT track = { sizeof track, TME_LEAVE, 0, 0 };
            track.hwndTrack = h;
            items[id].tracking = TrackMouseEvent(&track);
        }
        if (items[id].moves) post("mousemove", id, x, y, (wp & MK_LBUTTON) ? 1 : 0);
        return 0;
    case WM_MOUSEWHEEL: post("wheel", id, 0, 0, GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA); return 0;
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ---------------------------------------------------------- windows */

static void layout(int win) {
    Item *w = &items[win];
    RECT r;
    int i, cw, ch;
    GetClientRect(w->h, &r);
    cw = U(r.right); ch = U(r.bottom);
    for (i = 1; i < MAX_ITEMS; i++) {
        Item *c = &items[i];
        int x, y, width, height, dx, dy;
        if (c->kind == K_FREE || c->kind == K_WINDOW || c->win != win) continue;
        dx = cw - c->base_w; dy = ch - c->base_h;
        x = c->x; y = c->y; width = c->w; height = c->hh;
        if (c->right) { if (c->left) width += dx; else x += dx; }
        if (c->bottom) { if (c->top) height += dy; else y += dy; }
        if (width < 1) width = 1;
        if (height < 1) height = 1;
        if (c->kind == K_CANVAS) canvas_resize(c, S(width), S(height));
        MoveWindow(c->h, S(x), S(y), S(width), S(c->kind == K_COMBO ? 300 : height), TRUE);
    }
    InvalidateRect(w->h, 0, TRUE);
}

static LRESULT CALLBACK window_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    int win = id_of(h);
    if (!win) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_CLOSE: post("close", win, 0, 0, 0); return 0;  /* the script decides */
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            layout(win);
            post("resize", win, U(LOWORD(lp)), U(HIWORD(lp)), 0);
        }
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *m = (MINMAXINFO *)lp;
        RECT r = { 0, 0, 0, 0 };
        r.right = S(items[win].min_w); r.bottom = S(items[win].min_h);
        AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtrW(h, GWL_STYLE), GetMenu(h) != 0, 0);
        m->ptMinTrackSize.x = r.right - r.left;
        m->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_COMMAND: {
        int id = id_of((HWND)lp), code = HIWORD(wp);
        if (!lp) { if (LOWORD(wp) >= 1000) post("menu", win, 0, 0, LOWORD(wp)); return 0; }
        if (!id || quiet) return 0;
        switch (items[id].kind) {
        case K_BUTTON: case K_CHECK: case K_RADIO:
            if (code == BN_CLICKED) post("click", id, 0, 0, 0);
            break;
        case K_INPUT: case K_TEXTAREA:
            if (code == EN_CHANGE) post("change", id, 0, 0, 0);
            break;
        case K_LIST:
            if (code == LBN_SELCHANGE) post("select", id, 0, 0, 0);
            if (code == LBN_DBLCLK) post("dblclick", id, 0, 0, 0);
            break;
        case K_COMBO:
            if (code == CBN_SELCHANGE) post("select", id, 0, 0, 0);
            break;
        case K_LABEL: case K_IMAGE:
            if (code == STN_CLICKED) post("click", id, 0, 0, 0);
            break;
        }
        return 0;
    }
    case WM_HSCROLL: {
        int id = id_of((HWND)lp);
        if (id) post("change", id, 0, 0, 0);
        return 0;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: {
        int id = id_of((HWND)lp);
        if (id && items[id].colored) {
            SetTextColor((HDC)wp, items[id].fg);
            SetBkColor((HDC)wp, items[id].bg);
            return (LRESULT)items[id].brush;
        }
        if (msg == WM_CTLCOLORSTATIC) {             /* match the window color */
            SetBkMode((HDC)wp, TRANSPARENT);
            if (items[win].colored) return (LRESULT)items[win].brush;
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    }
    case WM_ERASEBKGND:
        if (items[win].colored) {
            RECT r;
            GetClientRect(h, &r);
            FillRect((HDC)wp, &r, items[win].brush);
            return 1;
        }
        break;
    case WM_APP + 1:                                /* tray icon */
        if (LOWORD(lp) == NIN_BALLOONUSERCLICK || LOWORD(lp) == WM_LBUTTONUP) {
            ShowWindow(h, SW_RESTORE);
            SetForegroundWindow(h);
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void start(void) {
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES };
    WNDCLASSEXW wc = { 0 };
    HDC screen;
    if (started) return;
    started = 1;
    SetProcessDPIAware();
    screen = GetDC(0);
    dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(0, screen);
    InitCommonControlsEx(&icc);
    wc.cbSize = sizeof wc;
    wc.hInstance = GetModuleHandleW(0);
    wc.hCursor = LoadCursorW(0, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(0, (LPCWSTR)IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpfnWndProc = window_proc;
    wc.lpszClassName = L"CloudWindow";
    RegisterClassExW(&wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = canvas_proc;
    wc.lpszClassName = L"CloudCanvas";
    wc.hbrBackground = 0;
    RegisterClassExW(&wc);
    ui_font_default = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                  0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

/* ---------------------------------------------------------- message loop */

void ui_pump(void) {
    MSG m;
    while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) {
        HWND root = m.hwnd ? GetAncestor(m.hwnd, GA_ROOT) : 0;
        int win = id_of(root), id = id_of(m.hwnd);
        if (win && m.message == WM_KEYDOWN) {
            int kind = id ? items[id].kind : 0;
            int ctrl = GetKeyState(VK_CONTROL) < 0;
            /* Enter in a one line input, Ctrl+Enter in a text area */
            if (m.wParam == VK_RETURN && (kind == K_INPUT || (kind == K_TEXTAREA && ctrl))) {
                post("enter", id, 0, 0, VK_RETURN);
                TranslateMessage(&m);
                PeekMessageW(&m, m.hwnd, WM_CHAR, WM_CHAR, PM_REMOVE);  /* no beep */
                continue;
            }
            if (kind != K_INPUT && kind != K_TEXTAREA)
                post("key", id ? id : win, 0, 0, (int)m.wParam);
            if (ctrl && m.wParam == 'A' && (kind == K_INPUT || kind == K_TEXTAREA)) {
                SendMessageW(m.hwnd, EM_SETSEL, 0, -1);
                continue;
            }
        }
        /* dialog navigation (Tab), but not for the canvas */
        if (win && !(id && items[id].kind == K_CANVAS) && IsDialogMessageW(root, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

void ui_idle(int ms) { MsgWaitForMultipleObjects(0, 0, FALSE, (DWORD)ms, QS_ALLINPUT); }

/* the interpreter is stopping with an error */
void CLD_ABI cld_on_die(const char *message, const char *extra) {
    HWND console = GetConsoleWindow();
    if (tray_on) Shell_NotifyIconW(NIM_DELETE, &tray);
    if (started && console && !IsWindowVisible(console)) {
        char text[600];
        size_t n = strlen(message);
        WCHAR *w;
        if (n > 300) n = 300;
        memcpy(text, message, n);
        text[n] = ' ';
        text[n + 1] = 0;
        if (extra) strncat(text, extra, 250);
        w = wide(text);
        MessageBoxW(0, w, L"Clouder error", MB_ICONERROR);
    }
}

/* ---------------------------------------------------------- creating */

/* ui_window(title, width, height) */
FN(f_window) {
    int id, w = (int)INT(1), h = (int)INT(2);
    RECT r = { 0, 0, 0, 0 };
    WCHAR *title = wide(STR(0));
    start();
    id = new_item(K_WINDOW);
    items[id].min_w = 200; items[id].min_h = 120;
    items[id].base_w = w; items[id].base_h = h;
    r.right = S(w); r.bottom = S(h);
    AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
    items[id].h = CreateWindowExW(0, L"CloudWindow", title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                  CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                                  0, 0, GetModuleHandleW(0), 0);
    cld_free(title);
    if (!items[id].h) die("ui: cannot create a window", 0);
    ShowWindow(items[id].h, SW_SHOWNORMAL);
    ret_int(out, id);
}

static int control(int win, int kind, const WCHAR *cls, DWORD style, DWORD ex,
                   const char *text, int x, int y, int w, int h) {
    Item *parent = window_item(win);
    int id = new_item(kind);
    Item *c = &items[id];
    WCHAR *t = wide(text);
    c->win = win;
    c->x = x; c->y = y; c->w = w; c->hh = h;
    c->left = 1; c->top = 1;
    c->base_w = parent->base_w; c->base_h = parent->base_h;
    if (kind == K_CANVAS) canvas_resize(c, S(w), S(h));
    quiet++;
    c->h = CreateWindowExW(ex, cls, t, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w),
                           S(kind == K_COMBO ? 300 : h), parent->h, 0, GetModuleHandleW(0), 0);
    quiet--;
    cld_free(t);
    if (!c->h) die("ui: cannot create a control", 0);
    if (kind == K_CANVAS) SetWindowPos(c->h, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SendMessageW(c->h, WM_SETFONT, (WPARAM)ui_font_default, TRUE);
    layout(win);
    return id;
}

/* f(win, text, x, y, width, height) */
#define TEXT_CONTROL(fn, kind, cls, style, ex) \
    FN(fn) { ret_int(out, control((int)INT(0), kind, cls, style, ex, STR(1), \
                     (int)INT(2), (int)INT(3), (int)INT(4), (int)INT(5))); }

TEXT_CONTROL(f_button, K_BUTTON, L"BUTTON", WS_TABSTOP | BS_PUSHBUTTON, 0)
TEXT_CONTROL(f_label, K_LABEL, L"STATIC", SS_NOTIFY, 0)
TEXT_CONTROL(f_input, K_INPUT, L"EDIT", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE)
TEXT_CONTROL(f_password, K_INPUT, L"EDIT", WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD, WS_EX_CLIENTEDGE)
TEXT_CONTROL(f_checkbox, K_CHECK, L"BUTTON", WS_TABSTOP | BS_AUTOCHECKBOX, 0)
TEXT_CONTROL(f_radio, K_RADIO, L"BUTTON", WS_TABSTOP | BS_AUTORADIOBUTTON, 0)
TEXT_CONTROL(f_group, K_GROUP, L"BUTTON", BS_GROUPBOX, 0)

static void big_text(int id) { SendMessageW(items[id].h, EM_SETLIMITTEXT, 0x7FFFFFF, 0); }

FN(f_textarea) {
    int id = control((int)INT(0), K_TEXTAREA, L"EDIT", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE |
                     ES_AUTOVSCROLL | ES_WANTRETURN, WS_EX_CLIENTEDGE, STR(1),
                     (int)INT(2), (int)INT(3), (int)INT(4), (int)INT(5));
    big_text(id);
    ret_int(out, id);
}

/* f(win, x, y, width, height) */
#define PLAIN_CONTROL(kind, cls, style, ex) \
    control((int)INT(0), kind, cls, style, ex, "", (int)INT(1), (int)INT(2), (int)INT(3), (int)INT(4))

FN(f_log) {
    int id = PLAIN_CONTROL(K_TEXTAREA, L"EDIT", WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
                           WS_EX_CLIENTEDGE);
    big_text(id);
    ret_int(out, id);
}
FN(f_list) {
    ret_int(out, PLAIN_CONTROL(K_LIST, L"LISTBOX", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                               WS_EX_CLIENTEDGE));
}
FN(f_combo) {
    ret_int(out, PLAIN_CONTROL(K_COMBO, L"COMBOBOX", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 0));
}
FN(f_progress) { ret_int(out, PLAIN_CONTROL(K_PROGRESS, L"msctls_progress32", 0, 0)); }
FN(f_slider) { ret_int(out, PLAIN_CONTROL(K_SLIDER, L"msctls_trackbar32", WS_TABSTOP, 0)); }
FN(f_canvas) { ret_int(out, PLAIN_CONTROL(K_CANVAS, L"CloudCanvas", WS_TABSTOP | WS_CLIPSIBLINGS, 0)); }

/* ui_image(win, bmp_path, x, y, width, height) */
FN(f_image) {
    int id = control((int)INT(0), K_IMAGE, L"STATIC", SS_BITMAP | SS_NOTIFY | SS_REALSIZECONTROL, 0, "",
                     (int)INT(2), (int)INT(3), (int)INT(4), (int)INT(5));
    WCHAR *path = wide(STR(1));
    HANDLE b = LoadImageW(0, path, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE);
    if (b) SendMessageW(items[id].h, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)b);
    cld_free(path);
    ret_int(out, id);
}

/* ui_menu(win, title, ["Item", "-", "Other"]) -> ids of the items */
FN(f_menu) {
    Item *w = window_item(INT(0));
    WCHAR *title = wide(STR(1));
    HMENU bar = GetMenu(w->h), sub = CreatePopupMenu();
    Arr *a, *ids = cld_array();
    i64 i;
    if (argc < 3 || t[2] != V_ARR) die("ui_menu: a list of names is expected", 0);
    a = (Arr *)v[2];
    for (i = 0; i < a->n; i++) {
        const char *name;
        if (a->items[i].t != V_STR) die("ui_menu: names must be strings", 0);
        name = (const char *)a->items[i].v;
        if (strcmp(name, "-") == 0) {
            AppendMenuW(sub, MF_SEPARATOR, 0, 0);
            cld_push_val(ids, 0, V_INT);
        } else {
            WCHAR *n = wide(name);
            AppendMenuW(sub, MF_STRING, (UINT_PTR)menu_next, n);
            cld_push_val(ids, menu_next++, V_INT);
            cld_free(n);
        }
    }
    if (!bar) {
        RECT r;
        bar = CreateMenu();
        SetMenu(w->h, bar);
        GetWindowRect(w->h, &r);            /* make room so the client area stays */
        SetWindowPos(w->h, 0, 0, 0, r.right - r.left, r.bottom - r.top + GetSystemMetrics(SM_CYMENU),
                     SWP_NOMOVE | SWP_NOZORDER);
    }
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)sub, title);
    DrawMenuBar(w->h);
    cld_free(title);
    ret_arr(out, ids);
}

/* ---------------------------------------------------------- values */

FN(f_get) {
    Item *c = item(INT(0));
    LRESULT n;
    switch (c->kind) {
    case K_CHECK: case K_RADIO: ret_int(out, SendMessageW(c->h, BM_GETCHECK, 0, 0) == BST_CHECKED); return;
    case K_PROGRESS: ret_int(out, SendMessageW(c->h, PBM_GETPOS, 0, 0)); return;
    case K_SLIDER: ret_int(out, SendMessageW(c->h, TBM_GETPOS, 0, 0)); return;
    case K_LIST: case K_COMBO: {
        int list = c->kind == K_LIST;
        WCHAR *w;
        n = SendMessageW(c->h, list ? LB_GETCURSEL : CB_GETCURSEL, 0, 0);
        if (n < 0) { ret_str(out, ""); return; }
        w = cld_alloc((SendMessageW(c->h, list ? LB_GETTEXTLEN : CB_GETLBTEXTLEN, n, 0) + 1) * sizeof(WCHAR));
        SendMessageW(c->h, list ? LB_GETTEXT : CB_GETLBTEXT, n, (LPARAM)w);
        ret_wide(out, w);
        cld_free(w);
        return;
    }
    }
    out->v = (i64)window_text(c->h);
    out->t = V_STR;
}

FN(f_set) {
    Item *c = item(INT(0));
    switch (c->kind) {
    case K_CHECK: case K_RADIO: SendMessageW(c->h, BM_SETCHECK, INT(1) ? BST_CHECKED : BST_UNCHECKED, 0); break;
    case K_PROGRESS: SendMessageW(c->h, PBM_SETPOS, (WPARAM)INT(1), 0); break;
    case K_SLIDER: SendMessageW(c->h, TBM_SETPOS, TRUE, (LPARAM)INT(1)); break;
    default:
        if (t[1] == V_INT) {
            char number[24];
            unsigned long long u = v[1] < 0 ? 0ULL - (unsigned long long)v[1] : (unsigned long long)v[1];
            int n = 23;
            number[n] = 0;
            do { number[--n] = (char)('0' + u % 10); u /= 10; } while (u);
            if (v[1] < 0) number[--n] = '-';
            set_text(c->h, number + n);
        } else set_text(c->h, STR(1));
    }
    ret_int(out, 0);
}

/* add text at the end and scroll to it */
FN(f_append) {
    Item *c = item(INT(0));
    WCHAR *w = wide(STR(1));
    int end = GetWindowTextLengthW(c->h);
    quiet++;
    SendMessageW(c->h, EM_SETSEL, end, end);
    SendMessageW(c->h, EM_REPLACESEL, FALSE, (LPARAM)w);
    SendMessageW(c->h, EM_SCROLLCARET, 0, 0);
    quiet--;
    cld_free(w);
    ret_int(out, 0);
}

FN(f_range) {                       /* ui_range(id, min, max) */
    Item *c = item(INT(0));
    if (c->kind == K_SLIDER) {
        SendMessageW(c->h, TBM_SETRANGEMIN, FALSE, (LPARAM)INT(1));
        SendMessageW(c->h, TBM_SETRANGEMAX, TRUE, (LPARAM)INT(2));
    } else SendMessageW(c->h, PBM_SETRANGE32, (WPARAM)INT(1), (LPARAM)INT(2));
    ret_int(out, 0);
}

static Item *list_item(i64 id, int *list) {
    Item *c = item(id);
    if (c->kind != K_LIST && c->kind != K_COMBO) die("ui: a list or combo box is expected", 0);
    *list = c->kind == K_LIST;
    return c;
}
FN(f_list_add) {
    int list;
    Item *c = list_item(INT(0), &list);
    WCHAR *w = wide(STR(1));
    ret_int(out, SendMessageW(c->h, list ? LB_ADDSTRING : CB_ADDSTRING, 0, (LPARAM)w));
    cld_free(w);
}
FN(f_list_remove) {
    int list;
    Item *c = list_item(INT(0), &list);
    SendMessageW(c->h, list ? LB_DELETESTRING : CB_DELETESTRING, (WPARAM)INT(1), 0);
    ret_int(out, 0);
}
FN(f_list_clear) {
    int list;
    Item *c = list_item(INT(0), &list);
    SendMessageW(c->h, list ? LB_RESETCONTENT : CB_RESETCONTENT, 0, 0);
    ret_int(out, 0);
}
FN(f_list_count) {
    int list;
    Item *c = list_item(INT(0), &list);
    ret_int(out, SendMessageW(c->h, list ? LB_GETCOUNT : CB_GETCOUNT, 0, 0));
}
FN(f_selected) {
    int list;
    Item *c = list_item(INT(0), &list);
    ret_int(out, SendMessageW(c->h, list ? LB_GETCURSEL : CB_GETCURSEL, 0, 0));
}
FN(f_select) {
    int list;
    Item *c = list_item(INT(0), &list);
    SendMessageW(c->h, list ? LB_SETCURSEL : CB_SETCURSEL, (WPARAM)INT(1), 0);
    ret_int(out, 0);
}

/* ---------------------------------------------------------- appearance */

FN(f_show) { ShowWindow(item(INT(0))->h, INT(1) ? SW_SHOW : SW_HIDE); ret_int(out, 0); }
FN(f_enable) { EnableWindow(item(INT(0))->h, INT(1) != 0); ret_int(out, 0); }
FN(f_focus) { SetFocus(item(INT(0))->h); ret_int(out, 0); }

FN(f_move) {                        /* ui_move(id, x, y, width, height) */
    Item *c = item(INT(0));
    int x = (int)INT(1), y = (int)INT(2), w = (int)INT(3), h = (int)INT(4);
    if (c->kind == K_WINDOW) {
        RECT r = { 0, 0, 0, 0 };
        r.right = S(w); r.bottom = S(h);
        AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, GetMenu(c->h) != 0, 0);
        MoveWindow(c->h, S(x), S(y), r.right - r.left, r.bottom - r.top, TRUE);
    } else {
        Item *p = &items[c->win];
        RECT r;
        GetClientRect(p->h, &r);
        c->x = x; c->y = y; c->w = w; c->hh = h;
        c->base_w = U(r.right); c->base_h = U(r.bottom);
        layout(c->win);
    }
    ret_int(out, 0);
}

FN(f_size) {                        /* ui_size(id) -> [width, height] */
    Item *c = item(INT(0));
    Arr *a = cld_array();
    RECT r;
    GetClientRect(c->h, &r);
    cld_push_val(a, U(r.right), V_INT);
    cld_push_val(a, U(r.bottom), V_INT);
    ret_arr(out, a);
}

/* ui_anchor(id, "lrtb"): which window edges the control follows */
FN(f_anchor) {
    Item *c = item(INT(0));
    const char *s = STR(1);
    if (c->kind == K_WINDOW) die("ui_anchor: a control is expected", 0);
    c->left = strchr(s, 'l') != 0; c->right = strchr(s, 'r') != 0;
    c->top = strchr(s, 't') != 0; c->bottom = strchr(s, 'b') != 0;
    layout(c->win);
    ret_int(out, 0);
}

FN(f_min_size) {
    Item *w = window_item(INT(0));
    w->min_w = (int)INT(1); w->min_h = (int)INT(2);
    ret_int(out, 0);
}

/* ui_font(id, name, size, bold) */
FN(f_font) {
    Item *c = item(INT(0));
    WCHAR *name = wide(STR(1));
    HFONT f = CreateFontW(-S(INT(2)), 0, 0, 0, (argc > 3 && INT(3)) ? FW_BOLD : FW_NORMAL, 0, 0, 0,
                          DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, name);
    cld_free(name);
    SendMessageW(c->h, WM_SETFONT, (WPARAM)f, TRUE);
    if (c->font) DeleteObject(c->font);
    c->font = f;
    ret_int(out, 0);
}

static COLORREF color_of(i64 rgb) { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

/* ui_color(id, text_color, background) */
FN(f_color) {
    Item *c = item(INT(0));
    c->fg = color_of(INT(1));
    c->bg = color_of(INT(2));
    if (c->brush) DeleteObject(c->brush);
    c->brush = CreateSolidBrush(c->bg);
    c->colored = 1;
    RedrawWindow(c->h, 0, 0, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    ret_int(out, 0);
}

/* ui_close(window) or ui_close(control) removes it */
FN(f_close) {
    i64 id = INT(0);
    Item *c = item(id);
    HWND h = c->h;
    if (c->kind == K_WINDOW) {
        int i;
        for (i = 1; i < MAX_ITEMS; i++)
            if (items[i].kind != K_FREE && items[i].kind != K_WINDOW && items[i].win == id) release(&items[i]);
    }
    release(c);
    DestroyWindow(h);
    ret_int(out, 0);
}

/* ---------------------------------------------------------- dialogs and system */

static HWND active(void) {
    HWND h = GetActiveWindow();
    return id_of(h) ? h : 0;
}

static int box(const char *title, const char *text, UINT flags) {
    WCHAR *a = wide(title), *b = wide(text);
    int r;
    start();
    r = MessageBoxW(active(), b, a, flags);
    cld_free(a); cld_free(b);
    return r;
}
FN(f_message) { box(STR(0), STR(1), MB_ICONINFORMATION); ret_int(out, 0); }
FN(f_confirm) { ret_int(out, box(STR(0), STR(1), MB_YESNO | MB_ICONQUESTION) == IDYES); }

static void file_dialog(Val *out, int save) {
    WCHAR path[1024] = L"";
    OPENFILENAMEW o = { 0 };
    start();
    o.lStructSize = sizeof o;
    o.hwndOwner = active();
    o.lpstrFile = path;
    o.nMaxFile = 1024;
    o.lpstrFilter = L"All files\0*.*\0";
    o.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o)) ret_wide(out, path);
    else ret_str(out, "");
}
FN(f_open_file) { file_dialog(out, 0); }
FN(f_save_file) { file_dialog(out, 1); }

FN(f_pick_color) {                  /* -> 0xRRGGBB or -1 */
    static COLORREF custom[16];
    CHOOSECOLORW c = { 0 };
    start();
    c.lStructSize = sizeof c;
    c.hwndOwner = active();
    c.lpCustColors = custom;
    c.Flags = CC_FULLOPEN;
    if (!ChooseColorW(&c)) { ret_int(out, -1); return; }
    ret_int(out, ((i64)GetRValue(c.rgbResult) << 16) | (GetGValue(c.rgbResult) << 8) | GetBValue(c.rgbResult));
}

FN(f_clipboard_set) {
    WCHAR *w = wide(STR(0));
    size_t bytes = (wcslen(w) + 1) * sizeof(WCHAR);
    int ok = 0;
    if (OpenClipboard(0)) {
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
        EmptyClipboard();
        if (g) {
            memcpy(GlobalLock(g), w, bytes);
            GlobalUnlock(g);
            ok = SetClipboardData(CF_UNICODETEXT, g) != 0;
        }
        CloseClipboard();
    }
    cld_free(w);
    ret_int(out, ok);
}
FN(f_clipboard_get) {
    ret_str(out, "");
    if (OpenClipboard(0)) {
        HANDLE g = GetClipboardData(CF_UNICODETEXT);
        if (g) {
            const WCHAR *w = GlobalLock(g);
            if (w) { ret_wide(out, w); GlobalUnlock(g); }
        }
        CloseClipboard();
    }
}

/* ui_timer(ms) -> id; events "timer" with key = id. ui_timer_stop(id) */
static VOID CALLBACK on_timer(HWND h, UINT msg, UINT_PTR id, DWORD time) {
    (void)h; (void)msg; (void)time;
    post("timer", 0, 0, 0, (int)id);
}
FN(f_timer) { start(); ret_int(out, (i64)SetTimer(0, 0, (UINT)INT(0), on_timer)); }
FN(f_timer_stop) { KillTimer(0, (UINT_PTR)INT(0)); ret_int(out, 0); }

FN(f_key_down) { ret_int(out, (GetAsyncKeyState((int)INT(0)) & 0x8000) != 0); }
FN(f_active) { ret_int(out, GetForegroundWindow() == window_item(INT(0))->h); }
FN(f_console) { ShowWindow(GetConsoleWindow(), INT(0) ? SW_SHOW : SW_HIDE); ret_int(out, 0); }
FN(f_flash) {                       /* blink on the taskbar */
    FLASHWINFO f = { sizeof f, 0, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0 };
    f.hwnd = window_item(INT(0))->h;
    FlashWindowEx(&f);
    ret_int(out, 0);
}
FN(f_notify) {                      /* ui_notify(window, title, text) */
    Item *w = window_item(INT(0));
    WCHAR *title = wide(STR(1)), *text = wide(STR(2));
    if (tray_on) Shell_NotifyIconW(NIM_DELETE, &tray);
    memset(&tray, 0, sizeof tray);
    tray.cbSize = sizeof tray;
    tray.hWnd = w->h;
    tray.uID = 1;
    tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_INFO;
    tray.uCallbackMessage = WM_APP + 1;
    tray.hIcon = LoadIconW(0, (LPCWSTR)IDI_APPLICATION);
    tray.dwInfoFlags = NIIF_INFO;
    lstrcpynW(tray.szInfoTitle, title, 64);
    lstrcpynW(tray.szInfo, text, 256);
    tray_on = Shell_NotifyIconW(NIM_ADD, &tray);
    cld_free(title); cld_free(text);
    ret_int(out, tray_on);
}
FN(f_beep) { MessageBeep(MB_ICONASTERISK); ret_int(out, 0); }
FN(f_play) {                        /* play a .wav file */
    WCHAR *w = wide(STR(0));
    ret_int(out, PlaySoundW(w, 0, SND_FILENAME | SND_ASYNC | SND_NODEFAULT));
    cld_free(w);
}
FN(f_open) {                        /* open a file or link with its program */
    WCHAR *w = wide(STR(0));
    ret_int(out, (INT_PTR)ShellExecuteW(0, L"open", w, 0, 0, SW_SHOWNORMAL) > 32);
    cld_free(w);
}

/* ---------------------------------------------------------- drawing */

static Item *canvas(i64 id) {
    Item *c = item(id);
    if (c->kind != K_CANVAS) die("draw: a canvas is expected", 0);
    return c;
}
static void changed(Item *c) { InvalidateRect(c->h, 0, FALSE); }

FN(f_rgb) { ret_int(out, ((INT(0) & 255) << 16) | ((INT(1) & 255) << 8) | (INT(2) & 255)); }

FN(f_draw_clear) {
    Item *c = canvas(INT(0));
    RECT r = { 0, 0, 0, 0 };
    HBRUSH b = CreateSolidBrush(color_of(INT(1)));
    r.right = c->cw; r.bottom = c->ch;
    FillRect(c->dc, &r, b);
    DeleteObject(b);
    changed(c);
    ret_int(out, 0);
}

/* draw_line(canvas, x1, y1, x2, y2, color, width) */
FN(f_draw_line) {
    Item *c = canvas(INT(0));
    HPEN pen = CreatePen(PS_SOLID, argc > 6 ? S(INT(6)) : S(1), color_of(INT(5)));
    HGDIOBJ old = SelectObject(c->dc, pen);
    MoveToEx(c->dc, S(INT(1)), S(INT(2)), 0);
    LineTo(c->dc, S(INT(3)), S(INT(4)));
    SelectObject(c->dc, old);
    DeleteObject(pen);
    changed(c);
    ret_int(out, 0);
}

/* shape(canvas, x, y, width, height, color): filled */
static void shape(i64 argc, const i64 *v, const i64 *t, int kind) {
    Item *c = canvas(INT(0));
    int x = S(INT(1)), y = S(INT(2)), x2 = x + S(INT(3)), y2 = y + S(INT(4));
    COLORREF color = color_of(INT(5));
    HBRUSH brush = CreateSolidBrush(color);
    HPEN pen = CreatePen(PS_SOLID, 1, color);
    HGDIOBJ old_brush = SelectObject(c->dc, kind == 3 ? GetStockObject(NULL_BRUSH) : (HGDIOBJ)brush);
    HGDIOBJ old_pen = SelectObject(c->dc, pen);
    if (kind == 0 || kind == 3) Rectangle(c->dc, x, y, x2, y2);
    else if (kind == 1) Ellipse(c->dc, x, y, x2, y2);
    else RoundRect(c->dc, x, y, x2, y2, S(16), S(16));
    SelectObject(c->dc, old_brush);
    SelectObject(c->dc, old_pen);
    DeleteObject(brush);
    DeleteObject(pen);
    changed(c);
}
FN(f_draw_rect) { shape(argc, v, t, 0); ret_int(out, 0); }
FN(f_draw_circle) { shape(argc, v, t, 1); ret_int(out, 0); }
FN(f_draw_round) { shape(argc, v, t, 2); ret_int(out, 0); }
FN(f_draw_frame) { shape(argc, v, t, 3); ret_int(out, 0); }

static HFONT draw_font(int size) {
    return CreateFontW(-S(size), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                       0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

/* draw_text(canvas, x, y, text, color, size) */
FN(f_draw_text) {
    Item *c = canvas(INT(0));
    WCHAR *w = wide(STR(3));
    HFONT font = draw_font(argc > 5 ? (int)INT(5) : 14);
    HGDIOBJ old = SelectObject(c->dc, font);
    RECT r = { 0, 0, 0, 0 };
    r.left = S(INT(1)); r.top = S(INT(2)); r.right = r.left + 10000; r.bottom = r.top + 10000;
    SetBkMode(c->dc, TRANSPARENT);
    SetTextColor(c->dc, color_of(INT(4)));
    DrawTextW(c->dc, w, -1, &r, DT_LEFT | DT_TOP | DT_NOPREFIX | DT_EXPANDTABS);
    SelectObject(c->dc, old);
    DeleteObject(font);
    cld_free(w);
    changed(c);
    ret_int(out, 0);
}

/* draw_measure(canvas, text, size, max_width) -> [width, height] of wrapped text */
FN(f_draw_measure) {
    Item *c = canvas(INT(0));
    WCHAR *w = wide(STR(1));
    HFONT font = draw_font((int)INT(2));
    HGDIOBJ old = SelectObject(c->dc, font);
    RECT r = { 0, 0, 0, 0 };
    Arr *a = cld_array();
    r.right = S(INT(3));
    DrawTextW(c->dc, w, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EXPANDTABS);
    cld_push_val(a, U(r.right), V_INT);
    cld_push_val(a, U(r.bottom), V_INT);
    SelectObject(c->dc, old);
    DeleteObject(font);
    cld_free(w);
    ret_arr(out, a);
}

/* draw_wrap(canvas, x, y, width, text, color, size) */
FN(f_draw_wrap) {
    Item *c = canvas(INT(0));
    WCHAR *w = wide(STR(4));
    HFONT font = draw_font((int)INT(6));
    HGDIOBJ old = SelectObject(c->dc, font);
    RECT r = { 0, 0, 0, 0 };
    r.left = S(INT(1)); r.top = S(INT(2)); r.right = r.left + S(INT(3)); r.bottom = r.top + 10000;
    SetBkMode(c->dc, TRANSPARENT);
    SetTextColor(c->dc, color_of(INT(5)));
    DrawTextW(c->dc, w, -1, &r, DT_WORDBREAK | DT_NOPREFIX | DT_EXPANDTABS);
    SelectObject(c->dc, old);
    DeleteObject(font);
    cld_free(w);
    changed(c);
    ret_int(out, 0);
}

/* draw_image(canvas, bmp_path, x, y) */
FN(f_draw_image) {
    Item *c = canvas(INT(0));
    WCHAR *path = wide(STR(1));
    HBITMAP b = LoadImageW(0, path, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE);
    cld_free(path);
    if (b) {
        BITMAP info;
        HDC dc = CreateCompatibleDC(c->dc);
        HGDIOBJ old = SelectObject(dc, b);
        GetObjectW(b, sizeof info, &info);
        StretchBlt(c->dc, S(INT(2)), S(INT(3)), S(info.bmWidth), S(info.bmHeight),
                   dc, 0, 0, info.bmWidth, info.bmHeight, SRCCOPY);
        SelectObject(dc, old);
        DeleteDC(dc);
        DeleteObject(b);
        changed(c);
    }
    ret_int(out, b != 0);
}

FN(f_mouse_moves) { canvas(INT(0))->moves = INT(1) != 0; ret_int(out, 0); }

/* ---------------------------------------------------------- used by clouder_gfx.c */

void *ui_canvas_dc(i64 id, int *scale) { Item *c = canvas(id); *scale = dpi; return c->dc; }
void ui_canvas_changed(i64 id) { changed(canvas(id)); }
void *ui_window_handle(i64 id) { return window_item(id)->h; }

/* ui_cursor(canvas, hand) */
FN(f_cursor) {
    Item *c = canvas(INT(0));
    int hand = INT(1) != 0;
    if (c->hand != hand) {
        POINT at;
        c->hand = hand;
        if (GetCursorPos(&at) && WindowFromPoint(at) == c->h)
            SetCursor(LoadCursorW(0, (LPCWSTR)(hand ? IDC_HAND : IDC_ARROW)));
    }
    ret_int(out, 0);
}

/* ui_border(control, on): the sunken frame of inputs and lists */
FN(f_border_style) {
    Item *c = item(INT(0));
    LONG_PTR ex = GetWindowLongPtrW(c->h, GWL_EXSTYLE);
    ex = INT(1) ? ex | WS_EX_CLIENTEDGE : ex & ~(LONG_PTR)WS_EX_CLIENTEDGE;
    SetWindowLongPtrW(c->h, GWL_EXSTYLE, ex);
    SetWindowPos(c->h, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    ret_int(out, 0);
}

/* ---------------------------------------------------------- HTTP */

/* -> response body, or "" if the request failed */
static void request(Val *out, const char *url, const char *body, const char *type) {
    WCHAR *wurl = wide(url), host[256], path[2048];
    URL_COMPONENTS u = { 0 };
    HINTERNET session = 0, connect = 0, req = 0;
    char *data = malloc(1);        /* realloc needs the C heap */
    size_t size = 0;
    if (!data) die("out of memory", 0);
    ret_str(out, "");
    u.dwStructSize = sizeof u;
    u.lpszHostName = host; u.dwHostNameLength = 256;
    u.lpszUrlPath = path; u.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl, 0, 0, &u)) goto done;
    session = WinHttpOpen(L"Clouder", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, 0, 0, 0);
    if (!session) goto done;
    WinHttpSetTimeouts(session, 5000, 5000, 10000, 10000);
    connect = WinHttpConnect(session, host, u.nPort, 0);
    if (!connect) goto done;
    req = WinHttpOpenRequest(connect, body ? L"POST" : L"GET", path, 0, 0, 0,
                             u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!req) goto done;
    if (body) {
        WCHAR *ct = wide(type), header[300];
        DWORD n = (DWORD)strlen(body);
        lstrcpyW(header, L"Content-Type: ");
        lstrcpynW(header + 14, ct, 280);
        cld_free(ct);
        if (!WinHttpSendRequest(req, header, (DWORD)-1, (void *)body, n, n, 0)) goto done;
    } else if (!WinHttpSendRequest(req, 0, 0, 0, 0, 0, 0)) goto done;
    if (!WinHttpReceiveResponse(req, 0)) goto done;
    for (;;) {
        DWORD have = 0, got = 0;
        char *bigger;
        if (!WinHttpQueryDataAvailable(req, &have) || !have) break;
        bigger = realloc(data, size + have + 1);
        if (!bigger) break;
        data = bigger;
        if (!WinHttpReadData(req, data + size, have, &got) || !got) break;
        size += got;
    }
    data[size] = 0;
    ret_str(out, data);
done:
    if (req) WinHttpCloseHandle(req);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    free(data);
    cld_free(wurl);
}
FN(f_http_get) { request(out, STR(0), 0, 0); }
FN(f_http_post) { request(out, STR(0), STR(1), argc > 2 ? STR(2) : "application/json"); }

/* ---------------------------------------------------------- table */

const CldEntry ui_functions[] = {
    { "ui_window", f_window, 3, 3 },       { "ui_button", f_button, 6, 6 },
    { "ui_label", f_label, 6, 6 },         { "ui_input", f_input, 6, 6 },
    { "ui_password", f_password, 6, 6 },   { "ui_textarea", f_textarea, 6, 6 },
    { "ui_checkbox", f_checkbox, 6, 6 },   { "ui_radio", f_radio, 6, 6 },
    { "ui_group", f_group, 6, 6 },         { "ui_log", f_log, 5, 5 },
    { "ui_list", f_list, 5, 5 },           { "ui_combo", f_combo, 5, 5 },
    { "ui_progress", f_progress, 5, 5 },   { "ui_slider", f_slider, 5, 5 },
    { "ui_canvas", f_canvas, 5, 5 },       { "ui_image", f_image, 6, 6 },
    { "ui_menu", f_menu, 3, 3 },           { "ui_get", f_get, 1, 1 },
    { "ui_set", f_set, 2, 2 },             { "ui_append", f_append, 2, 2 },
    { "ui_range", f_range, 3, 3 },         { "ui_list_add", f_list_add, 2, 2 },
    { "ui_list_remove", f_list_remove, 2, 2 }, { "ui_list_clear", f_list_clear, 1, 1 },
    { "ui_list_count", f_list_count, 1, 1 },   { "ui_selected", f_selected, 1, 1 },
    { "ui_select", f_select, 2, 2 },       { "ui_show", f_show, 2, 2 },
    { "ui_enable", f_enable, 2, 2 },       { "ui_focus", f_focus, 1, 1 },
    { "ui_move", f_move, 5, 5 },           { "ui_size", f_size, 1, 1 },
    { "ui_anchor", f_anchor, 2, 2 },       { "ui_min_size", f_min_size, 3, 3 },
    { "ui_font", f_font, 3, 4 },           { "ui_color", f_color, 3, 3 },
    { "ui_close", f_close, 1, 1 },         { "ui_message", f_message, 2, 2 },
    { "ui_confirm", f_confirm, 2, 2 },     { "ui_open_file", f_open_file, 0, 0 },
    { "ui_save_file", f_save_file, 0, 0 }, { "ui_pick_color", f_pick_color, 0, 0 },
    { "ui_clipboard_set", f_clipboard_set, 1, 1 }, { "ui_clipboard_get", f_clipboard_get, 0, 0 },
    { "ui_timer", f_timer, 1, 1 },         { "ui_timer_stop", f_timer_stop, 1, 1 },
    { "ui_key_down", f_key_down, 1, 1 },   { "ui_active", f_active, 1, 1 },
    { "ui_console", f_console, 1, 1 },     { "ui_flash", f_flash, 1, 1 },
    { "ui_notify", f_notify, 3, 3 },       { "ui_beep", f_beep, 0, 0 },
    { "ui_play", f_play, 1, 1 },           { "ui_open", f_open, 1, 1 },
    { "ui_mouse_moves", f_mouse_moves, 2, 2 },
    { "ui_cursor", f_cursor, 2, 2 },       { "ui_border", f_border_style, 2, 2 },
    { "rgb", f_rgb, 3, 3 },                { "draw_clear", f_draw_clear, 2, 2 },
    { "draw_line", f_draw_line, 6, 7 },    { "draw_rect", f_draw_rect, 6, 6 },
    { "draw_circle", f_draw_circle, 6, 6 }, { "draw_round", f_draw_round, 6, 6 },
    { "draw_frame", f_draw_frame, 6, 6 },  { "draw_text", f_draw_text, 5, 6 },
    { "draw_measure", f_draw_measure, 4, 4 }, { "draw_wrap", f_draw_wrap, 7, 7 },
    { "draw_image", f_draw_image, 4, 4 },
    { "http_get", f_http_get, 1, 1 },      { "http_post", f_http_post, 2, 3 },
    { 0, 0, 0, 0 }
};
