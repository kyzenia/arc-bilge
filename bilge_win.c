// bilge_win.c
// https://github.com/kyzenia
//
// Bilge's window on Windows, made with Windows' own controls, so bilge.exe
// is one file with nothing next to it. (Linux uses bilge_gui.c, made with
// GTK 4.) It looks and works like the GTK window:
//   - one text box, with Paste, Copy and Clear
//   - seed and key fields that hide what you type (the eye button shows it)
//   - Encrypt and Decrypt, which run on a worker thread so the window keeps
//     responding during the half second Argon2id takes
// The cipher itself is in bilge_core.c.
//
// Safety choices:
//   - Nothing is written to disk and nothing goes over the network.
//   - The seed and key can't be copied out of their fields while hidden.
//   - The text box and the fields keep no undo copy of earlier text.
//   - Plain text copied from Bilge (or a seed or key, once shown) is kept out
//     of clipboard history (Win+V) and cloud sync, and cleared from the
//     clipboard after 30 seconds, and when Bilge closes, unless something
//     else was copied since. Encrypted text is left alone: it's meant to be
//     shared.
//   - Every copy of the text, seed and key that Bilge itself makes is wiped
//     before it's freed. (The text box's own memory belongs to Windows.)
//   - Error messages never depend on whether the seed or key is right.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601        // Windows 7 headers; newer calls are looked up at run time
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <process.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "bilge_core.h"

#define CLEAR_SECONDS 30
#define WIDE2(s) L##s
#define WIDE(s) WIDE2(s)

#define SEED_HELP L"The seed must be a whole number of up to 4,000 digits, with an optional minus sign."
#define KEY_HELP L"The key must be numbers with single dots between them, like 987.1.242 " \
                 L"(up to 256 numbers of up to 18 digits)."
#define BROKEN L"Bilge’s built-in character lists are broken. Please download Bilge again."

enum {
    ID_BOX = 101, ID_PASTE, ID_COPY, ID_CLEAR, ID_SEED_LABEL, ID_SEED, ID_SEED_EYE, ID_KEY_LABEL, ID_KEY,
    ID_KEY_EYE, ID_ENCRYPT, ID_DECRYPT, ID_STATUS,
};
enum { IDM_ABOUT = 0x0010 };                 // in the window's system menu
enum { TIMER_CLEAR = 2 };
#define WM_JOB_DONE (WM_APP + 1)

/* ---------- GDI+, for smooth rounded shapes (part of every Windows) ---------- */

typedef float REAL;
typedef struct {
    UINT32 version;
    void *debugCallback;
    BOOL noBackgroundThread, noExternalCodecs;
} GdiplusStartupInput;
// GDI+ isn't linked in: its functions are looked up in Windows' own copy
// (see loadSystemDlls), so a gdiplus.dll planted next to the .exe, say in
// Downloads, is never loaded.
#define GDIPLUS_FUNCTIONS(X) \
    X(int, GdiplusStartup, (ULONG_PTR *token, const GdiplusStartupInput *input, void *output)) \
    X(void, GdiplusShutdown, (ULONG_PTR token)) \
    X(int, GdipCreateFromHDC, (HDC dc, void **graphics)) \
    X(int, GdipDeleteGraphics, (void *graphics)) \
    X(int, GdipSetSmoothingMode, (void *graphics, int mode)) \
    X(int, GdipSetPixelOffsetMode, (void *graphics, int mode)) \
    X(int, GdipCreatePath, (int fillMode, void **path)) \
    X(int, GdipDeletePath, (void *path)) \
    X(int, GdipClosePathFigure, (void *path)) \
    X(int, GdipAddPathArc, (void *path, REAL x, REAL y, REAL w, REAL h, REAL start, REAL sweep)) \
    X(int, GdipAddPathLine, (void *path, REAL x1, REAL y1, REAL x2, REAL y2)) \
    X(int, GdipAddPathBezier, (void *path, REAL x1, REAL y1, REAL x2, REAL y2, REAL x3, REAL y3, REAL x4, REAL y4)) \
    X(int, GdipCreateSolidFill, (DWORD argb, void **brush)) \
    X(int, GdipDeleteBrush, (void *brush)) \
    X(int, GdipFillPath, (void *graphics, void *brush, void *path)) \
    X(int, GdipFillEllipse, (void *graphics, void *brush, REAL x, REAL y, REAL w, REAL h)) \
    X(int, GdipCreatePen1, (DWORD argb, REAL width, int unit, void **pen)) \
    X(int, GdipDeletePen, (void *pen)) \
    X(int, GdipSetPenLineJoin, (void *pen, int join)) \
    X(int, GdipSetPenStartCap, (void *pen, int cap)) \
    X(int, GdipSetPenEndCap, (void *pen, int cap)) \
    X(int, GdipDrawPath, (void *graphics, void *pen, void *path)) \

#define DECLARE(ret, name, args) typedef ret(WINAPI *name##Fn) args; static name##Fn p##name;
GDIPLUS_FUNCTIONS(DECLARE)
#undef DECLARE
#define GdiplusStartup pGdiplusStartup
#define GdiplusShutdown pGdiplusShutdown
#define GdipCreateFromHDC pGdipCreateFromHDC
#define GdipDeleteGraphics pGdipDeleteGraphics
#define GdipSetSmoothingMode pGdipSetSmoothingMode
#define GdipSetPixelOffsetMode pGdipSetPixelOffsetMode
#define GdipCreatePath pGdipCreatePath
#define GdipDeletePath pGdipDeletePath
#define GdipClosePathFigure pGdipClosePathFigure
#define GdipAddPathArc pGdipAddPathArc
#define GdipAddPathLine pGdipAddPathLine
#define GdipAddPathBezier pGdipAddPathBezier
#define GdipCreateSolidFill pGdipCreateSolidFill
#define GdipDeleteBrush pGdipDeleteBrush
#define GdipFillPath pGdipFillPath
#define GdipFillEllipse pGdipFillEllipse
#define GdipCreatePen1 pGdipCreatePen1
#define GdipDeletePen pGdipDeletePen
#define GdipSetPenLineJoin pGdipSetPenLineJoin
#define GdipSetPenStartCap pGdipSetPenStartCap
#define GdipSetPenEndCap pGdipSetPenEndCap
#define GdipDrawPath pGdipDrawPath
#define SMOOTHING_ANTIALIAS 4
#define PIXEL_OFFSET_HALF 4
#define UNIT_PIXEL 2
#define JOIN_ROUND 2
#define CAP_ROUND 2

/* ---------- Windows DLLs that aren't linked in ---------- */

// Windows looks for the DLLs a program is linked to in the program's own
// folder first. For most system DLLs it doesn't (they're "known DLLs"), but
// for GDI+, dwmapi and uxtheme it does, so a file with one of those names
// left next to the .exe (in Downloads, say) would run inside the app. So
// they aren't linked in: they're loaded by their full path in System32.
static HMODULE systemDll(const wchar_t *name) {
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (n == 0 || n + 1 + wcslen(name) >= MAX_PATH) return NULL;
    path[n] = L'\\';
    wcscpy(path + n + 1, name);
    return LoadLibraryW(path);
}

typedef HRESULT(WINAPI *DwmSetWindowAttributeFn)(HWND, DWORD, LPCVOID, DWORD);
typedef HRESULT(WINAPI *SetWindowThemeFn)(HWND, LPCWSTR, LPCWSTR);
static DwmSetWindowAttributeFn dwmSetWindowAttribute;      // NULL if missing: no dark title bar
static SetWindowThemeFn setWindowTheme;                    // NULL if missing: light scroll bar

// Returns 0 if GDI+ is missing (it's part of every Windows since XP).
static int loadSystemDlls(void) {
    // Anything loaded later by name (by Windows itself too) comes from
    // System32 only, never from the program's folder or the current one.
    typedef BOOL(WINAPI * SetDefaultDllDirectoriesFn)(DWORD);
    SetDefaultDllDirectoriesFn setDirs = (SetDefaultDllDirectoriesFn)(void *)GetProcAddress(
        GetModuleHandleW(L"kernel32.dll"), "SetDefaultDllDirectories");
    if (setDirs) setDirs(0x00000800);       // LOAD_LIBRARY_SEARCH_SYSTEM32
    SetDllDirectoryW(L"");

    HMODULE dwm = systemDll(L"dwmapi.dll"), theme = systemDll(L"uxtheme.dll");
    if (dwm) dwmSetWindowAttribute = (DwmSetWindowAttributeFn)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (theme) setWindowTheme = (SetWindowThemeFn)(void *)GetProcAddress(theme, "SetWindowTheme");
    HMODULE gdiplus = systemDll(L"gdiplus.dll");
    if (!gdiplus) return 0;
#define LOOK_UP(ret, name, args) \
    if (!(p##name = (name##Fn)(void *)GetProcAddress(gdiplus, #name))) return 0;
    GDIPLUS_FUNCTIONS(LOOK_UP)
#undef LOOK_UP
    return 1;
}

/* ---------- colors: the Android app's steel gray, in a light and a dark set ---------- */

typedef struct {
    COLORREF bg, field, border, text, dim;
    COLORREF button, buttonHover, buttonPressed;
    COLORREF primary, primaryHover, primaryPressed, onPrimary;
    COLORREF tonal, tonalHover, tonalPressed, onTonal;
    COLORREF disabled, onDisabled, error, good, focus;
} Theme;

static const Theme LIGHT = {
    RGB(0xF6, 0xF7, 0xF8), RGB(0xFF, 0xFF, 0xFF), RGB(0xC4, 0xCA, 0xCE), RGB(0x1D, 0x21, 0x24), RGB(0x5F, 0x68, 0x6D),
    RGB(0xE6, 0xE9, 0xEB), RGB(0xDC, 0xE0, 0xE3), RGB(0xD0, 0xD5, 0xD9),
    RGB(0x53, 0x60, 0x68), RGB(0x5E, 0x6B, 0x73), RGB(0x47, 0x54, 0x5C), RGB(0xFF, 0xFF, 0xFF),
    RGB(0xDC, 0xE4, 0xE9), RGB(0xD2, 0xDA, 0xDF), RGB(0xC6, 0xCE, 0xD3), RGB(0x40, 0x48, 0x4C),
    RGB(0xEB, 0xED, 0xEE), RGB(0xA3, 0xA9, 0xAD), RGB(0xBA, 0x1A, 0x1A), RGB(0x53, 0x60, 0x68),
    RGB(0x53, 0x60, 0x68),
};

static const Theme DARK = {
    RGB(0x1E, 0x21, 0x23), RGB(0x2A, 0x2E, 0x31), RGB(0x4A, 0x52, 0x57), RGB(0xE1, 0xE4, 0xE6), RGB(0xA3, 0xAC, 0xB1),
    RGB(0x33, 0x39, 0x3C), RGB(0x3C, 0x43, 0x46), RGB(0x46, 0x4D, 0x51),
    RGB(0xBA, 0xC9, 0xD1), RGB(0xC6, 0xD3, 0xDA), RGB(0xA9, 0xB8, 0xC0), RGB(0x25, 0x32, 0x39),
    RGB(0x40, 0x48, 0x4C), RGB(0x4A, 0x52, 0x56), RGB(0x36, 0x3E, 0x42), RGB(0xDC, 0xE4, 0xE9),
    RGB(0x2A, 0x2F, 0x31), RGB(0x6B, 0x73, 0x77), RGB(0xFF, 0xB4, 0xAB), RGB(0xBA, 0xC9, 0xD1),
    RGB(0xBA, 0xC9, 0xD1),
};

/* ---------- state ---------- */

typedef enum { NOTE, GOOD, BAD } Tone;

// One Encrypt or Decrypt, handed to the worker thread.
typedef struct {
    char *text, *seed, *key;        // copies (UTF-8), wiped by jobFree()
    size_t len;
    int decrypt;
    BilgeResult result;
    BilgeError err;
    char *out;
    size_t outLen;
    HWND window;
} Job;

typedef struct {
    HWND window, box, paste, copy, clear, seedLabel, seed, seedEye, keyLabel, key, keyEye;
    HWND encrypt, decrypt, status;
    HWND hover;                     // the button under the mouse
    BilgeResult ready;              // what bilge_init() said
    int busy, closeWhenDone;
    int holdsEncrypted;             // the box holds encrypted text Bilge just wrote
    int settingText;                // Bilge is changing the box, not the user
    HANDLE thread;
    UINT dpi;
    int dark;
    Theme c;
    HBRUSH bgBrush, fieldBrush, disabledBrush;
    HFONT font, boxFont, small;
    HICON bigIcon, smallIcon;
    int seedShown, keyShown, seedError, keyError, seedFocus, keyFocus, boxFocus;
    Tone tone;
    int copied;                     // plain text Bilge put on the clipboard
    DWORD copiedSeq;
    RECT boxFrame, seedFrame, keyFrame;
    ULONG_PTR gdiplus;
} App;

static App app;

/* ---------- small helpers ---------- */

static int S(int v) { return MulDiv(v, (int)app.dpi, 96); }

static DWORD argb(COLORREF c) {
    return 0xFF000000u | ((DWORD)GetRValue(c) << 16) | ((DWORD)GetGValue(c) << 8) | GetBValue(c);
}

static void wipe(void *p, size_t n) { if (p && n) bilge_wipe(p, n); }

static void wipeFree(char *s) {
    if (!s) return;
    wipe(s, strlen(s));
    free(s);
}

static void wipeFreeW(wchar_t *s) {
    if (!s) return;
    wipe(s, wcslen(s) * sizeof(wchar_t));
    free(s);
}

// UTF-16 to UTF-8, or NULL (also for text with a broken surrogate pair).
static char *toUtf8(const wchar_t *w, size_t *len) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *s = malloc((size_t)n);
    if (s && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, s, n, NULL, NULL) <= 0) {
        free(s);
        s = NULL;
    }
    if (s && len) *len = (size_t)n - 1;
    return s;
}

// UTF-8 to UTF-16 for the text box, with Windows' "\r\n" line breaks.
static wchar_t *forBox(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof(wchar_t));
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    size_t breaks = 0;
    for (int i = 0; i < n; i++)
        if (w[i] == L'\n') breaks++;
    wchar_t *out = malloc(((size_t)n + breaks) * sizeof(wchar_t));
    if (out) {
        size_t j = 0;
        for (int i = 0; i < n; i++) {
            if (w[i] == L'\n') out[j++] = L'\r';
            out[j++] = w[i];
        }
    }
    wipe(w, (size_t)n * sizeof(wchar_t));
    free(w);
    return out;
}

// The text of a control, in a new buffer (wipe it when done).
static int readingOwnText;      // see WM_GETTEXT in the fields' window procedure

static wchar_t *textOf(HWND control) {
    readingOwnText = 1;
    int n = GetWindowTextLengthW(control);
    wchar_t *w = calloc((size_t)n + 1, sizeof(wchar_t));
    if (w) GetWindowTextW(control, w, n + 1);
    readingOwnText = 0;
    return w;
}

static UINT dpiOf(HWND window) {
    typedef UINT(WINAPI * GetDpiForWindowFn)(HWND);
    static GetDpiForWindowFn fn;
    static int looked;
    if (!looked) {
        looked = 1;
        fn = (GetDpiForWindowFn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    }
    if (fn && window) return fn(window);
    HDC dc = GetDC(NULL);
    UINT dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
    return dpi;
}

// Windows' "app mode": light or dark.
static int systemDark(void) {
    DWORD value = 1, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &value, &size) != ERROR_SUCCESS)
        return 0;
    return value == 0;
}

static int textWidth(HFONT font, const wchar_t *text) {
    HDC dc = GetDC(app.window);
    HFONT old = SelectObject(dc, font);
    RECT r = {0, 0, 0, 0};
    DrawTextW(dc, text, -1, &r, DT_CALCRECT | DT_SINGLELINE);
    SelectObject(dc, old);
    ReleaseDC(app.window, dc);
    return r.right;
}

static int lineHeight(HFONT font) {
    HDC dc = GetDC(app.window);
    HFONT old = SelectObject(dc, font);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(app.window, dc);
    return tm.tmHeight;
}

// How tall a control's text is when wrapped to width.
static int wrappedHeight(HWND control, HFONT font, int width) {
    wchar_t *text = textOf(control);
    HDC dc = GetDC(app.window);
    HFONT old = SelectObject(dc, font);
    RECT r = {0, 0, width, 0};
    DrawTextW(dc, text && *text ? text : L" ", -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    ReleaseDC(app.window, dc);
    free(text);
    return r.bottom;
}

/* ---------- drawing ---------- */

static void *roundedPath(REAL x, REAL y, REAL w, REAL h, REAL r) {
    void *path = NULL;
    GdipCreatePath(0, &path);
    REAL d = 2 * r;
    if (d > w) d = w;
    if (d > h) d = h;
    GdipAddPathArc(path, x, y, d, d, 180, 90);
    GdipAddPathArc(path, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(path, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(path, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(path);
    return path;
}

static void *smooth(HDC dc) {
    void *g = NULL;
    GdipCreateFromHDC(dc, &g);
    GdipSetSmoothingMode(g, SMOOTHING_ANTIALIAS);
    GdipSetPixelOffsetMode(g, PIXEL_OFFSET_HALF);
    return g;
}

static void fillRounded(void *g, RECT r, int radius, COLORREF color) {
    void *path = roundedPath((REAL)r.left, (REAL)r.top, (REAL)(r.right - r.left), (REAL)(r.bottom - r.top), (REAL)radius);
    void *brush = NULL;
    GdipCreateSolidFill(argb(color), &brush);
    GdipFillPath(g, brush, path);
    GdipDeleteBrush(brush);
    GdipDeletePath(path);
}

// An outline whose outer edge is r.
static void strokeRounded(void *g, RECT r, int radius, REAL width, COLORREF color) {
    REAL half = width / 2;
    void *path = roundedPath(r.left + half, r.top + half, r.right - r.left - width, r.bottom - r.top - width, radius - half);
    void *pen = NULL;
    GdipCreatePen1(argb(color), width, UNIT_PIXEL, &pen);
    GdipDrawPath(g, pen, path);
    GdipDeletePen(pen);
    GdipDeletePath(path);
}

// The eye on the seed and key fields; crossed out while the text is shown.
static void drawEye(void *g, RECT r, COLORREF color, int crossed) {
    REAL cx = (r.left + r.right) / 2.0f, cy = (r.top + r.bottom) / 2.0f, s = (REAL)S(18);
    void *pen = NULL;
    GdipCreatePen1(argb(color), (REAL)S(15) / 10, UNIT_PIXEL, &pen);
    GdipSetPenLineJoin(pen, JOIN_ROUND);
    GdipSetPenStartCap(pen, CAP_ROUND);
    GdipSetPenEndCap(pen, CAP_ROUND);
    void *path = NULL;
    GdipCreatePath(0, &path);
    GdipAddPathBezier(path, cx - s * 0.47f, cy, cx - s * 0.22f, cy - s * 0.4f, cx + s * 0.22f, cy - s * 0.4f, cx + s * 0.47f, cy);
    GdipAddPathBezier(path, cx + s * 0.47f, cy, cx + s * 0.22f, cy + s * 0.4f, cx - s * 0.22f, cy + s * 0.4f, cx - s * 0.47f, cy);
    GdipClosePathFigure(path);
    GdipDrawPath(g, pen, path);
    void *brush = NULL;
    GdipCreateSolidFill(argb(color), &brush);
    REAL p = s * 0.15f;
    GdipFillEllipse(g, brush, cx - p, cy - p, 2 * p, 2 * p);
    GdipDeleteBrush(brush);
    if (crossed) {
        GdipDeletePath(path);
        GdipCreatePath(0, &path);
        GdipAddPathLine(path, cx - s * 0.42f, cy + s * 0.42f, cx + s * 0.42f, cy - s * 0.42f);
        GdipDrawPath(g, pen, path);
    }
    GdipDeletePath(path);
    GdipDeletePen(pen);
}

typedef struct {
    HDC dc, target;
    HBITMAP bitmap, old;
    RECT r;
} Buffer;

static void bufferStart(Buffer *b, HDC target, RECT r) {
    b->target = target;
    b->r = r;
    b->dc = CreateCompatibleDC(target);
    b->bitmap = CreateCompatibleBitmap(target, r.right - r.left, r.bottom - r.top);
    b->old = SelectObject(b->dc, b->bitmap);
    SetWindowOrgEx(b->dc, r.left, r.top, NULL);
}

static void bufferEnd(Buffer *b) {
    SetWindowOrgEx(b->dc, 0, 0, NULL);
    BitBlt(b->target, b->r.left, b->r.top, b->r.right - b->r.left, b->r.bottom - b->r.top, b->dc, 0, 0, SRCCOPY);
    SelectObject(b->dc, b->old);
    DeleteObject(b->bitmap);
    DeleteDC(b->dc);
}

// The frames around the text box and the seed and key fields (the boxes
// themselves sit inside).
static void paintWindow(HDC target) {
    RECT client;
    GetClientRect(app.window, &client);
    Buffer b;
    bufferStart(&b, target, client);
    FillRect(b.dc, &client, app.bgBrush);
    void *g = smooth(b.dc);
    RECT *frames[] = {&app.boxFrame, &app.seedFrame, &app.keyFrame};
    int focus[] = {app.boxFocus, app.seedFocus, app.keyFocus}, error[] = {0, app.seedError, app.keyError};
    for (int i = 0; i < 3; i++) {
        fillRounded(g, *frames[i], S(6), app.busy ? app.c.disabled : app.c.field);
        if (error[i]) strokeRounded(g, *frames[i], S(6), (REAL)S(2), app.c.error);
        else if (focus[i]) strokeRounded(g, *frames[i], S(6), (REAL)S(2), app.c.focus);
        else strokeRounded(g, *frames[i], S(6), (REAL)S(1), app.c.border);
    }
    GdipDeleteGraphics(g);
    bufferEnd(&b);
}

typedef enum { FLAT, FILLED, TONAL, EYE } Look;

static Look lookOf(HWND button) {
    if (button == app.seedEye || button == app.keyEye) return EYE;
    if (button == app.encrypt) return FILLED;
    if (button == app.decrypt) return TONAL;
    return FLAT;
}

static void drawButton(const DRAWITEMSTRUCT *d) {
    HWND button = d->hwndItem;
    RECT r = d->rcItem;
    Buffer b;
    bufferStart(&b, d->hDC, r);
    HDC dc = b.dc;
    Look look = lookOf(button);
    int disabled = (d->itemState & ODS_DISABLED) != 0, pressed = (d->itemState & ODS_SELECTED) != 0;
    int hover = app.hover == button && !disabled;
    int focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);

    COLORREF under = look == EYE ? (app.busy ? app.c.disabled : app.c.field) : app.c.bg;
    HBRUSH underBrush = CreateSolidBrush(under);
    FillRect(dc, &r, underBrush);
    DeleteObject(underBrush);
    void *g = smooth(dc);

    COLORREF fill = under, ink = app.c.text;
    switch (look) {
    case FILLED:
        fill = pressed ? app.c.primaryPressed : hover ? app.c.primaryHover : app.c.primary;
        ink = app.c.onPrimary;
        break;
    case TONAL:
        fill = pressed ? app.c.tonalPressed : hover ? app.c.tonalHover : app.c.tonal;
        ink = app.c.onTonal;
        break;
    case FLAT:                  // Paste, Copy, Clear: no fill until the mouse is on them
        fill = pressed ? app.c.buttonPressed : hover ? app.c.buttonHover : under;
        ink = app.c.text;
        break;
    case EYE:
        fill = pressed ? app.c.buttonPressed : hover ? app.c.buttonHover : under;
        ink = hover ? app.c.text : app.c.dim;
        break;
    }
    if (disabled) {
        fill = (look == EYE || look == FLAT) ? under : app.c.disabled;
        ink = app.c.onDisabled;
    }
    fillRounded(g, r, S(6), fill);
    if (focus) {
        RECT ring = r;
        InflateRect(&ring, -S(2), -S(2));
        strokeRounded(g, ring, S(5), (REAL)S(2), look == FILLED ? app.c.onPrimary : app.c.focus);
    }
    if (look == EYE) {
        int shown = button == app.seedEye ? app.seedShown : app.keyShown;
        drawEye(g, r, ink, shown);
        GdipDeleteGraphics(g);
    } else {
        GdipDeleteGraphics(g);
        wchar_t label[64];
        GetWindowTextW(button, label, 64);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, ink);
        HFONT old = SelectObject(dc, app.font);
        UINT flags = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
        if (d->itemState & ODS_NOACCEL) flags |= DT_HIDEPREFIX;
        DrawTextW(dc, label, -1, &r, flags);
        SelectObject(dc, old);
    }
    bufferEnd(&b);
}

/* ---------- layout ---------- */

// Moves a control, and has it redrawn in full if it moved (copying its old
// pixels along, as Windows does by default, can leave bits of old text).
static void place(HWND control, int x, int y, int w, int h) {
    RECT now;
    GetWindowRect(control, &now);
    MapWindowPoints(NULL, app.window, (POINT *)&now, 2);
    if (now.left == x && now.top == y && now.right - now.left == w && now.bottom - now.top == h) return;
    SetWindowPos(control, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    InvalidateRect(control, NULL, TRUE);
}

static void layout(void) {
    if (!app.window) return;
    RECT client;
    GetClientRect(app.window, &client);
    int W = client.right, H = client.bottom, margin = S(18), gap = S(12);
    int x = margin, w = W - 2 * margin, rowH = S(36), buttonH = S(36), toolH = S(32);
    if (w < S(240)) w = S(240);

    int statusH = wrappedHeight(app.status, app.font, w);
    int fixed = S(6) + toolH + gap + rowH + S(8) + rowH + gap + buttonH + gap + statusH;
    int boxH = H - 2 * margin - fixed;
    if (boxH < S(180)) boxH = S(180);

    // The text box, in a rounded frame, with room inside for the text.
    int y = margin;
    SetRect(&app.boxFrame, x, y, x + w, y + boxH);
    place(app.box, x + S(3), y + S(3), w - S(6), boxH - S(6));
    RECT inside;
    GetClientRect(app.box, &inside);
    InflateRect(&inside, -S(9), -S(7));
    SendMessageW(app.box, EM_SETRECTNP, 0, (LPARAM)&inside);
    InvalidateRect(app.box, NULL, TRUE);
    y += boxH + S(6);

    // Paste, Copy and Clear under the box, on the right.
    HWND tools[] = {app.clear, app.copy, app.paste};
    int right = x + w;
    for (int i = 0; i < 3; i++) {
        wchar_t label[32];
        GetWindowTextW(tools[i], label, 32);
        int tw = textWidth(app.font, label) + S(28);
        place(tools[i], right - tw, y, tw, toolH);
        right -= tw + S(6);
    }
    y += toolH + gap;

    // Seed and key: a label, then a frame with the text box and the eye.
    int labelW = textWidth(app.font, L"Seed");
    int keyW = textWidth(app.font, L"Key");
    if (keyW > labelW) labelW = keyW;
    int textH = lineHeight(app.font), fieldX = x + labelW + S(12), eyeW = S(32), eyeH = S(28);
    HWND labels[] = {app.seedLabel, app.keyLabel}, edits[] = {app.seed, app.key}, eyes[] = {app.seedEye, app.keyEye};
    RECT *frames[] = {&app.seedFrame, &app.keyFrame};
    for (int i = 0; i < 2; i++) {
        place(labels[i], x, y + (rowH - textH) / 2, labelW, textH);
        SetRect(frames[i], fieldX, y, x + w, y + rowH);
        place(edits[i], fieldX + S(10), y + (rowH - textH) / 2, x + w - fieldX - S(10) - eyeW - S(8), textH);
        place(eyes[i], x + w - S(4) - eyeW, y + (rowH - eyeH) / 2, eyeW, eyeH);
        y += rowH + (i == 0 ? S(8) : gap);
    }

    // Encrypt and Decrypt, side by side.
    int half = (w - gap) / 2;
    place(app.encrypt, x, y, half, buttonH);
    place(app.decrypt, x + w - half, y, half, buttonH);
    y += buttonH + gap;

    place(app.status, x, y, w, statusH);
    InvalidateRect(app.window, NULL, FALSE);
}

/* ---------- messages ---------- */

static void status(Tone tone, const wchar_t *format, ...) {
    wchar_t text[1024];
    va_list args;
    va_start(args, format);
    _vsnwprintf(text, 1023, format, args);
    va_end(args);
    text[1023] = 0;
    app.tone = tone;
    SetWindowTextW(app.status, text);
    layout();
    InvalidateRect(app.status, NULL, TRUE);
}

/* ---------- the text box ---------- */

static void setBoxText(const wchar_t *text, int encrypted) {
    app.settingText = 1;
    SetWindowTextW(app.box, text);
    app.settingText = 0;
    app.holdsEncrypted = encrypted;
    SendMessageW(app.box, EM_SETSEL, 0, 0);
    SendMessageW(app.box, EM_SCROLLCARET, 0, 0);
    SendMessageW(app.box, EM_EMPTYUNDOBUFFER, 0, 0);
}

// Selects the character that is offset characters (Unicode code points)
// into the box.
static void pointAt(size_t offset) {
    wchar_t *text = textOf(app.box);
    if (!text) return;
    size_t i = 0, n = wcslen(text);
    for (size_t k = 0; k < offset && i < n; k++) i += (IS_HIGH_SURROGATE(text[i]) && i + 1 < n) ? 2 : 1;
    // A surrogate pair, or the box's "\r\n", is selected whole.
    size_t end = i;
    if (i < n) {
        int two = i + 1 < n && (IS_HIGH_SURROGATE(text[i]) || (text[i] == L'\r' && text[i + 1] == L'\n'));
        end = i + (two ? 2 : 1);
    }
    wipeFreeW(text);
    SetFocus(app.box);
    SendMessageW(app.box, EM_SETSEL, (WPARAM)i, (LPARAM)end);
    SendMessageW(app.box, EM_SCROLLCARET, 0, 0);
}

static void fieldError(HWND field, const wchar_t *help) {
    if (field == app.seed) app.seedError = 1;
    else app.keyError = 1;
    SetFocus(field);
    SendMessageW(field, EM_SETSEL, 0, -1);
    status(BAD, L"%ls", help);
}

static void setBusy(int on) {
    app.busy = on;
    if (on) SetFocus(app.box);      // not on a field that's about to be disabled
    HWND controls[] = {app.paste, app.copy, app.clear, app.encrypt, app.decrypt, app.seed, app.key,
                       app.seedEye, app.keyEye};
    for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); i++) EnableWindow(controls[i], !on);
    SendMessageW(app.box, EM_SETREADONLY, on, 0);
    RedrawWindow(app.window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

/* ---------- the clipboard ---------- */

static void forgetCopied(void) {
    KillTimer(app.window, TIMER_CLEAR);
    app.copied = 0;
}

// Clears plain text that Bilge copied, if nothing else was copied since.
// Returns whether it did.
static int clearCopied(void) {
    int cleared = 0;
    if (app.copied && GetClipboardSequenceNumber() == app.copiedSeq && OpenClipboard(app.window)) {
        EmptyClipboard();
        CloseClipboard();
        cleared = 1;
    }
    forgetCopied();
    return cleared;
}

static void mark(const wchar_t *format) {
    UINT id = RegisterClipboardFormatW(format);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!id || !h) {
        if (h) GlobalFree(h);
        return;
    }
    DWORD *value = GlobalLock(h);
    *value = 0;
    GlobalUnlock(h);
    if (!SetClipboardData(id, h)) GlobalFree(h);
}

// Puts text on the clipboard. Encrypted text goes as it is; plain text is
// kept out of clipboard history (Win+V) and cloud sync, and cleared again
// after CLEAR_SECONDS.
static int putOnClipboard(const wchar_t *text, size_t length, int encrypted) {
    forgetCopied();
    if (!OpenClipboard(app.window)) return 0;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (length + 1) * sizeof(wchar_t));
    if (h) {
        wchar_t *copy = GlobalLock(h);
        memcpy(copy, text, length * sizeof(wchar_t));
        copy[length] = 0;
        GlobalUnlock(h);
        if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    }
    if (!encrypted) {
        mark(L"ExcludeClipboardContentFromMonitorProcessing");
        mark(L"CanIncludeInClipboardHistory");
        mark(L"CanUploadToCloudClipboard");
    }
    CloseClipboard();
    if (!encrypted) {
        app.copied = 1;
        app.copiedSeq = GetClipboardSequenceNumber();
        SetTimer(app.window, TIMER_CLEAR, CLEAR_SECONDS * 1000, NULL);
    }
    return 1;
}

static void onCopy(void) {
    wchar_t *text = textOf(app.box);
    if (!text || !*text) {
        status(NOTE, L"There’s no text to copy.");
    } else if (putOnClipboard(text, wcslen(text), app.holdsEncrypted)) {
        if (app.holdsEncrypted) status(NOTE, L"Copied.");
        else status(NOTE, L"Copied. Bilge clears it from the clipboard in %d seconds.", CLEAR_SECONDS);
    }
    wipeFreeW(text);
}

// Ctrl+C, Ctrl+X or the right-click menu in the text box or a field: a
// copied selection gets the same care as the Copy button. While the seed or
// key is hidden, nothing is copied.
static void copySelection(HWND edit, int cut) {
    int shown = edit == app.seed ? app.seedShown : edit == app.key ? app.keyShown : 1;
    if (!shown) return;
    int encrypted = edit == app.box && app.holdsEncrypted;
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
    if (end <= start) return;
    wchar_t *text = textOf(edit);
    if (!text) return;
    size_t length = wcslen(text);
    if (end > length) end = (DWORD)length;
    if (start < end && putOnClipboard(text + start, end - start, encrypted)) {
        if (!encrypted) status(NOTE, L"Copied. Bilge clears it from the clipboard in %d seconds.", CLEAR_SECONDS);
        if (cut && !app.busy) SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)L"");
    }
    wipeFreeW(text);
}

static void onPaste(void) {
    wchar_t *text = NULL;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT) && OpenClipboard(app.window)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        const wchar_t *data = h ? GlobalLock(h) : NULL;
        if (data) {
            size_t max = GlobalSize(h) / sizeof(wchar_t), n = 0;
            while (n < max && data[n]) n++;
            text = calloc(n + 1, sizeof(wchar_t));
            if (text) memcpy(text, data, n * sizeof(wchar_t));
            GlobalUnlock(h);
        }
        CloseClipboard();
    }
    if (!text || !*text) {
        status(NOTE, L"There’s no text to paste.");
    } else {
        setBoxText(text, 0);
        status(NOTE, L"Pasted.");
    }
    wipeFreeW(text);
}

static void onClear(void) {
    setBoxText(L"", 0);
    status(NOTE, L"");
    SetFocus(app.box);
}

/* ---------- encrypting and decrypting ---------- */

static void jobFree(Job *job) {
    if (job->text) {
        wipe(job->text, job->len);
        free(job->text);
    }
    wipeFree(job->seed);
    wipeFree(job->key);
    bilge_free(job->out);
    wipe(job, sizeof(*job));
    free(job);
}

static unsigned __stdcall jobRun(void *data) {
    Job *job = data;
    job->result = bilge_crypt(job->text, job->len, job->seed, job->key, job->decrypt, &job->out, &job->outLen, &job->err);
    PostMessageW(job->window, WM_JOB_DONE, 0, (LPARAM)job);
    return 0;
}

// How a character is named in messages.
static const wchar_t *nameOf(uint32_t cp, wchar_t buffer[16]) {
    if (cp == ' ') return L"a space";
    if (cp == '\n' || cp == '\r') return L"a line break";
    if (cp == '\t') return L"a tab";
    _snwprintf(buffer, 15, L"U+%04X", (unsigned)cp);
    buffer[15] = 0;
    return buffer;
}

static void jobDone(Job *job) {
    WaitForSingleObject(app.thread, INFINITE);
    CloseHandle(app.thread);
    app.thread = NULL;
    setBusy(0);
    if (app.closeWhenDone) {
        jobFree(job);
        PostMessageW(app.window, WM_CLOSE, 0, 0);
        return;
    }

    const BilgeError *e = &job->err;
    wchar_t name[16];
    switch (job->result) {
    case BILGE_OK: {
        wchar_t *text = forBox(job->out);
        if (text) {
            setBoxText(text, !job->decrypt);
            wipeFreeW(text);
            status(GOOD, job->decrypt ? L"Decrypted." : L"Encrypted.");
        } else {
            status(BAD, L"Not enough free memory. Bilge needs about 300 MB. Close some apps and try again.");
        }
        SetFocus(app.box);
        break;
    }
    case BILGE_BAD_SEED:
        fieldError(app.seed, SEED_HELP);
        break;
    case BILGE_BAD_KEY:
        fieldError(app.key, KEY_HELP);
        break;
    case BILGE_BAD_UTF8:
        status(BAD, L"Couldn’t %ls your text: it isn’t valid text.", job->decrypt ? L"decrypt" : L"encrypt");
        break;
    case BILGE_BAD_CHAR:
        pointAt(e->offset);
        status(BAD, L"Couldn’t encrypt: Bilge doesn’t support the character %ls (selected, line %llu, column %llu).",
               nameOf(e->badChar, name), e->line, e->column);
        break;
    case BILGE_NOT_PACKED:
        pointAt(e->offset);
        status(BAD, L"Couldn’t decrypt: Bilge never writes %ls (selected, line %llu, column %llu). "
               L"Was the text changed while copying, or isn’t it encrypted yet?",
               nameOf(e->badChar, name), e->line, e->column);
        break;
    case BILGE_DAMAGED:
        pointAt(e->offset);
        status(BAD, L"Couldn’t decrypt: the text is damaged at line %llu, column %llu "
               L"(a ※ there should be followed by another character).", e->line, e->column);
        break;
    case BILGE_NO_MEMORY:
        status(BAD, L"Not enough free memory. Bilge needs about 300 MB. Close some apps and try again.");
        break;
    case BILGE_KDF_FAILED:
        status(BAD, L"Argon2id failed, so nothing was changed. Try again.");
        break;
    case BILGE_BROKEN_LISTS:
        status(BAD, BROKEN);
        break;
    }
    jobFree(job);
}

// The seed or key as the engine wants it (UTF-8), or NULL.
static char *fieldText(HWND field) {
    wchar_t *w = textOf(field);
    if (!w) return NULL;
    char *s = toUtf8(w, NULL);
    wipeFreeW(w);
    return s;
}

static void startJob(int decrypt) {
    if (app.busy) return;
    if (app.ready != BILGE_OK) {
        status(BAD, BROKEN);
        return;
    }
    app.seedError = app.keyError = 0;
    InvalidateRect(app.window, NULL, FALSE);

    // The same checks bilge_crypt() makes, but before the slow part.
    char *seed = fieldText(app.seed), *key = fieldText(app.key);
    int seedOk = seed && bilge_check_seed(seed) == BILGE_OK;
    int keyOk = key && bilge_check_key(key) == BILGE_OK;
    if (!seedOk || !keyOk) {
        if (!seedOk) fieldError(app.seed, SEED_HELP);
        else fieldError(app.key, KEY_HELP);
        wipeFree(seed);
        wipeFree(key);
        return;
    }

    Job *job = calloc(1, sizeof(Job));
    wchar_t *text = textOf(app.box);
    if (!job || !text) {
        free(job);
        wipeFreeW(text);
        wipeFree(seed);
        wipeFree(key);
        status(BAD, L"Not enough free memory. Bilge needs about 300 MB. Close some apps and try again.");
        return;
    }
    job->seed = seed;
    job->key = key;
    job->decrypt = decrypt;
    job->window = app.window;
    if (!*text) {
        status(NOTE, L"There’s no text to %ls.", decrypt ? L"decrypt" : L"encrypt");
        wipeFreeW(text);
        jobFree(job);
        return;
    }
    job->text = toUtf8(text, &job->len);
    wipeFreeW(text);
    if (!job->text) {
        status(BAD, L"Couldn’t %ls your text: it isn’t valid text.", decrypt ? L"decrypt" : L"encrypt");
        jobFree(job);
        return;
    }

    setBusy(1);
    status(NOTE, decrypt ? L"Decrypting…" : L"Encrypting…");
    app.thread = (HANDLE)_beginthreadex(NULL, 0, jobRun, job, 0, NULL);
    if (!app.thread) {
        setBusy(0);
        status(BAD, L"Couldn’t start the work. Nothing was changed.");
        jobFree(job);
    }
}

/* ---------- about ---------- */

static HRESULT CALLBACK onAboutLink(HWND dialog, UINT note, WPARAM w, LPARAM l, LONG_PTR data) {
    (void)w;
    (void)data;
    if (note == TDN_HYPERLINK_CLICKED) ShellExecuteW(dialog, L"open", (const wchar_t *)l, NULL, NULL, SW_SHOWNORMAL);
    return S_OK;
}

static void about(void) {
    static const wchar_t *text =
        L"Text encryption with your own seed and key. Nothing leaves your computer.\n\n"
        L"<a href=\"https://github.com/kyzenia/arc-bilge\">Source code</a>\n\n"
        L"© 2026 kyzenia. MIT License.";
    static const wchar_t *credits =
        L"Argon2 reference code by Daniel Dinu, Dmitry Khovratovich, Jean-Philippe Aumasson and Samuel Neves "
        L"(CC0 / Apache 2.0).\n"
        L"xoshiro256** and splitmix64 by David Blackman and Sebastiano Vigna.";
    typedef HRESULT(WINAPI * TaskDialogFn)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
    TaskDialogFn taskDialog = (TaskDialogFn)(void *)GetProcAddress(GetModuleHandleW(L"comctl32.dll"), "TaskDialogIndirect");
    if (taskDialog) {
        TASKDIALOGCONFIG c;
        memset(&c, 0, sizeof(c));
        c.cbSize = sizeof(c);
        c.hwndParent = app.window;
        c.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_HICON_MAIN |
                    TDF_POSITION_RELATIVE_TO_WINDOW;
        c.dwCommonButtons = TDCBF_CLOSE_BUTTON;
        c.pszWindowTitle = L"About Bilge";
        c.hMainIcon = app.bigIcon;
        c.pszMainInstruction = L"Bilge " WIDE(BILGE_VERSION);
        c.pszContent = text;
        c.pszExpandedInformation = credits;
        c.pszCollapsedControlText = L"Built with";
        c.pszExpandedControlText = L"Built with";
        c.pfCallback = onAboutLink;
        if (SUCCEEDED(taskDialog(&c, NULL, NULL, NULL))) return;
    }
    MessageBoxW(app.window,
                L"Bilge " WIDE(BILGE_VERSION) L"\n\nText encryption with your own seed and key. Nothing leaves your "
                L"computer.\n\nhttps://github.com/kyzenia/arc-bilge\n© 2026 kyzenia. MIT License.",
                L"About Bilge", MB_OK | MB_ICONINFORMATION);
}

/* ---------- looks: colors, fonts, icons ---------- */

static void applyTheme(void) {
    app.dark = systemDark();
    app.c = app.dark ? DARK : LIGHT;
    HBRUSH old[] = {app.bgBrush, app.fieldBrush, app.disabledBrush};
    app.bgBrush = CreateSolidBrush(app.c.bg);
    app.fieldBrush = CreateSolidBrush(app.c.field);
    app.disabledBrush = CreateSolidBrush(app.c.disabled);
    for (int i = 0; i < 3; i++)
        if (old[i]) DeleteObject(old[i]);
    // A dark title bar and scroll bar to match (Windows 10 2004 and later;
    // older ones ignore it).
    BOOL dark = app.dark;
    if (dwmSetWindowAttribute && FAILED(dwmSetWindowAttribute(app.window, 20, &dark, sizeof(dark))))
        dwmSetWindowAttribute(app.window, 19, &dark, sizeof(dark));
    if (app.box && setWindowTheme) setWindowTheme(app.box, app.dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
    RedrawWindow(app.window, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static HICON loadIcon(int size) {
    return LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR);
}

static void applyDpi(void) {
    HFONT old[] = {app.font, app.boxFont, app.small};
    NONCLIENTMETRICSW metrics;
    memset(&metrics, 0, sizeof(metrics));
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
    LOGFONTW lf = metrics.lfMessageFont;     // Segoe UI, Windows' own text
    lf.lfHeight = -MulDiv(10, (int)app.dpi, 72);
    lf.lfWeight = FW_NORMAL;
    app.font = CreateFontIndirectW(&lf);
    lf.lfHeight = -MulDiv(11, (int)app.dpi, 72);
    app.boxFont = CreateFontIndirectW(&lf);
    lf.lfHeight = -MulDiv(9, (int)app.dpi, 72);
    app.small = CreateFontIndirectW(&lf);

    HWND normal[] = {app.paste, app.copy, app.clear, app.seedLabel, app.seed, app.keyLabel, app.key,
                     app.encrypt, app.decrypt, app.status};
    for (size_t i = 0; i < sizeof(normal) / sizeof(normal[0]); i++) SendMessageW(normal[i], WM_SETFONT, (WPARAM)app.font, FALSE);
    SendMessageW(app.box, WM_SETFONT, (WPARAM)app.boxFont, FALSE);
    for (size_t i = 0; i < 3; i++)
        if (old[i]) DeleteObject(old[i]);

    HICON icons[] = {app.bigIcon, app.smallIcon};
    app.bigIcon = loadIcon(S(32));
    app.smallIcon = loadIcon(S(16));
    SendMessageW(app.window, WM_SETICON, ICON_BIG, (LPARAM)app.bigIcon);
    SendMessageW(app.window, WM_SETICON, ICON_SMALL, (LPARAM)app.smallIcon);
    for (size_t i = 0; i < 2; i++)
        if (icons[i]) DestroyIcon(icons[i]);
    layout();
}

/* ---------- the window ---------- */

static LRESULT CALLBACK buttonProc(HWND button, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
    (void)id;
    (void)data;
    switch (message) {
    case WM_MOUSEMOVE:
        if (app.hover != button) {
            HWND before = app.hover;
            app.hover = button;
            TRACKMOUSEEVENT t = {sizeof(t), TME_LEAVE, button, 0};
            TrackMouseEvent(&t);
            InvalidateRect(button, NULL, FALSE);
            if (before) InvalidateRect(before, NULL, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (app.hover == button) {
            app.hover = NULL;
            InvalidateRect(button, NULL, FALSE);
        }
        break;
    case WM_LBUTTONDBLCLK:      // a quick second click is just another click
        return DefSubclassProc(button, WM_LBUTTONDOWN, w, l);
    case WM_ERASEBKGND:
        return 1;
    }
    return DefSubclassProc(button, message, w, l);
}

// Whether a seed or key field is hiding its text. Bilge's own flag, not the
// field's password character, which another program could change.
static int isHidden(HWND edit) {
    return (edit == app.seed && !app.seedShown) || (edit == app.key && !app.keyShown);
}

// The text box and the seed and key fields: copying goes through Bilge, and
// there's no undo (it would keep the earlier text).
static LRESULT CALLBACK editProc(HWND edit, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
    (void)id;
    (void)data;
    switch (message) {
    case WM_COPY:
        copySelection(edit, 0);
        return 0;
    case WM_CUT:
        copySelection(edit, 1);
        return 0;
    case EM_UNDO:
    case WM_UNDO:
        return 0;
    case WM_GETTEXT:
    case WM_GETTEXTLENGTH:
    case EM_GETLINE:
        // Only Bilge itself reads a hidden seed or key: other programs get
        // nothing (Windows' own password fields do the same; Wine's don't).
        if (!readingOwnText && isHidden(edit)) {
            if (message == WM_GETTEXT && w > 0) ((wchar_t *)l)[0] = 0;
            return 0;
        }
        break;
    case WM_CHAR:
        if (w == 1) {           // Ctrl+A: select everything
            SendMessageW(edit, EM_SETSEL, 0, -1);
            return 0;
        }
        if (w == 26) return 0;  // Ctrl+Z: nothing to undo
        break;
    case WM_PAINT:
        if (edit == app.box && GetWindowTextLengthW(edit) == 0) {
            // The hint while the box is empty.
            LRESULT r = DefSubclassProc(edit, message, w, l);
            HDC dc = GetDC(edit);
            RECT inside;
            SendMessageW(edit, EM_GETRECT, 0, (LPARAM)&inside);
            HFONT old = SelectObject(dc, app.boxFont);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, app.c.dim);
            DrawTextW(dc, L"Paste or type your text here", -1, &inside, DT_LEFT | DT_TOP | DT_NOPREFIX | DT_SINGLELINE);
            SelectObject(dc, old);
            ReleaseDC(edit, dc);
            return r;
        }
        break;
    }
    return DefSubclassProc(edit, message, w, l);
}

static HWND control(const wchar_t *type, const wchar_t *text, DWORD style, int id) {
    return CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, app.window,
                           (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static HWND button(const wchar_t *text, int id, DWORD more) {
    HWND h = control(L"BUTTON", text, BS_OWNERDRAW | more, id);
    SetWindowSubclass(h, buttonProc, 1, 0);
    return h;
}

static HWND field(int id, const wchar_t *placeholder) {
    HWND h = control(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD, id);
    SendMessageW(h, EM_SETPASSWORDCHAR, 0x25CF, 0);
    SendMessageW(h, EM_SETCUEBANNER, FALSE, (LPARAM)placeholder);
    SendMessageW(h, EM_SETLIMITTEXT, 8000, 0);
    SetWindowSubclass(h, editProc, 1, 0);
    return h;
}

static void build(void) {
    app.box = control(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN |
                      ES_NOHIDESEL, ID_BOX);
    SendMessageW(app.box, EM_SETLIMITTEXT, 0, 0);       // as much as Windows allows
    SetWindowSubclass(app.box, editProc, 1, 0);
    app.paste = button(L"&Paste", ID_PASTE, WS_TABSTOP);
    app.copy = button(L"&Copy", ID_COPY, WS_TABSTOP);
    app.clear = button(L"C&lear", ID_CLEAR, WS_TABSTOP);
    app.seedLabel = control(L"STATIC", L"&Seed", SS_RIGHT, ID_SEED_LABEL);
    app.seed = field(ID_SEED, L"A whole number");
    app.seedEye = button(L"Show the seed", ID_SEED_EYE, 0);
    app.keyLabel = control(L"STATIC", L"&Key", SS_RIGHT, ID_KEY_LABEL);
    app.key = field(ID_KEY, L"Like 987.1.242");
    app.keyEye = button(L"Show the key", ID_KEY_EYE, 0);
    app.encrypt = button(L"&Encrypt", ID_ENCRYPT, WS_TABSTOP);
    app.decrypt = button(L"&Decrypt", ID_DECRYPT, WS_TABSTOP);
    app.status = control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, ID_STATUS);

    HMENU menu = GetSystemMenu(app.window, FALSE);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_ABOUT, L"&About Bilge");
}

static void toggleShown(HWND edit) {
    int *shown = edit == app.seed ? &app.seedShown : &app.keyShown;
    HWND eye = edit == app.seed ? app.seedEye : app.keyEye;
    *shown = !*shown;
    SendMessageW(edit, EM_SETPASSWORDCHAR, *shown ? 0 : 0x25CF, 0);
    SetWindowTextW(eye, *shown ? (edit == app.seed ? L"Hide the seed" : L"Hide the key")
                               : (edit == app.seed ? L"Show the seed" : L"Show the key"));
    InvalidateRect(edit, NULL, TRUE);
    InvalidateRect(eye, NULL, FALSE);
}

static void onCommand(int id, int code, HWND from) {
    switch (id) {
    case ID_PASTE:
        if (!app.busy) onPaste();
        break;
    case ID_COPY:
        onCopy();
        break;
    case ID_CLEAR:
        if (!app.busy) onClear();
        break;
    case ID_ENCRYPT:
        startJob(0);
        break;
    case ID_DECRYPT:
        startJob(1);
        break;
    case ID_SEED_EYE:
        toggleShown(app.seed);
        break;
    case ID_KEY_EYE:
        toggleShown(app.key);
        break;
    case IDOK: {                // Enter on a button presses it
        HWND focus = GetFocus();
        if (focus == app.paste || focus == app.copy || focus == app.clear || focus == app.encrypt ||
            focus == app.decrypt)
            SendMessageW(focus, BM_CLICK, 0, 0);
        break;
    }
    case ID_BOX:
        if (code == EN_CHANGE) {
            if (!app.settingText) app.holdsEncrypted = 0;
            SendMessageW(from, EM_EMPTYUNDOBUFFER, 0, 0);
            InvalidateRect(app.box, NULL, TRUE);     // the hint comes and goes
        } else if (code == EN_SETFOCUS || code == EN_KILLFOCUS) {
            app.boxFocus = code == EN_SETFOCUS;
            InvalidateRect(app.window, &app.boxFrame, FALSE);
        }
        break;
    case ID_SEED:
    case ID_KEY:
        if (code == EN_CHANGE) {
            SendMessageW(from, EM_EMPTYUNDOBUFFER, 0, 0);
            if (id == ID_SEED) app.seedError = 0;
            else app.keyError = 0;
            InvalidateRect(app.window, id == ID_SEED ? &app.seedFrame : &app.keyFrame, FALSE);
        } else if (code == EN_SETFOCUS || code == EN_KILLFOCUS) {
            int on = code == EN_SETFOCUS;
            if (id == ID_SEED) app.seedFocus = on;
            else app.keyFocus = on;
            InvalidateRect(app.window, id == ID_SEED ? &app.seedFrame : &app.keyFrame, FALSE);
        }
        break;
    }
}

static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_CREATE:
        app.window = window;
        app.dpi = dpiOf(window);
        build();
        applyTheme();
        applyDpi();
        if (app.ready != BILGE_OK) {
            status(BAD, BROKEN);
            EnableWindow(app.encrypt, FALSE);
            EnableWindow(app.decrypt, FALSE);
        }
        return 0;
    case WM_SIZE:
        layout();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *m = (MINMAXINFO *)l;
        if (app.dpi) {
            m->ptMinTrackSize.x = S(460);
            m->ptMinTrackSize.y = S(480);
        }
        return 0;
    }
    case WM_DPICHANGED: {
        app.dpi = HIWORD(w);
        const RECT *r = (const RECT *)l;
        applyDpi();
        SetWindowPos(window, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (l && wcscmp((const wchar_t *)l, L"ImmersiveColorSet") == 0) applyTheme();
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        paintWindow(dc);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w;
        HWND from = (HWND)l;
        if (from == app.seed || from == app.key || from == app.box) {     // disabled or read-only
            SetTextColor(dc, from == app.box ? app.c.dim : app.c.onDisabled);
            SetBkColor(dc, app.c.disabled);
            return (LRESULT)app.disabledBrush;
        }
        COLORREF ink = app.c.text;
        if (from == app.status) ink = app.tone == BAD ? app.c.error : app.tone == GOOD ? app.c.good : app.c.dim;
        SetTextColor(dc, ink);
        SetBkColor(dc, app.c.bg);
        return (LRESULT)app.bgBrush;
    }
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, app.c.text);
        SetBkColor((HDC)w, app.c.field);
        return (LRESULT)app.fieldBrush;
    case WM_DRAWITEM:
        drawButton((const DRAWITEMSTRUCT *)l);
        return TRUE;
    case WM_COMMAND:
        onCommand(LOWORD(w), HIWORD(w), (HWND)l);
        return 0;
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) == IDM_ABOUT) {
            about();
            return 0;
        }
        break;
    case WM_TIMER:
        if (w == TIMER_CLEAR && clearCopied() && !app.busy)
            status(NOTE, L"Bilge cleared the copied text from the clipboard.");
        return 0;
    case WM_JOB_DONE:
        jobDone((Job *)l);
        return 0;
    case WM_CLOSE:
        if (app.busy) {         // let the job finish, so its memory gets wiped
            app.closeWhenDone = 1;
            return 0;
        }
        clearCopied();          // copied plain text doesn't outlive Bilge
        setBoxText(L"", 0);
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR commandLine, int show) {
    (void)previous;
    (void)commandLine;
    app.ready = bilge_init();
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    if (!loadSystemDlls()) {
        MessageBoxW(NULL, L"Bilge couldn’t load GDI+, which is part of Windows.", L"Bilge", MB_OK | MB_ICONERROR);
        return 1;
    }
    GdiplusStartupInput gdiplus = {1, NULL, FALSE, FALSE};
    GdiplusStartup(&app.gdiplus, &gdiplus, NULL);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.hIcon = LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                          GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                            GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"io.github.kyzenia.Bilge";
    RegisterClassExW(&wc);

    HWND window = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName, L"Bilge",
                                  WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 640, 620,
                                  NULL, NULL, instance, NULL);
    if (!window) return 1;
    RECT size = {0, 0, S(640), S(600)};
    AdjustWindowRectEx(&size, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_CONTROLPARENT);
    SetWindowPos(window, NULL, 0, 0, size.right - size.left, size.bottom - size.top, SWP_NOMOVE | SWP_NOZORDER);

    ShowWindow(window, show);
    UpdateWindow(window);
    SetFocus(app.box);
    SendMessageW(window, WM_CHANGEUISTATE, MAKEWPARAM(UIS_INITIALIZE, 0), 0);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(window, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    forgetCopied();
    GdiplusShutdown(app.gdiplus);
    return (int)msg.wParam;
}
