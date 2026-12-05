/* platform_win32.c - Win32 implementation of platform.h: DPI-aware window, OpenGL 4.x core context (via a dummy
 * context for the WGL extensions), input (keyboard edges, mouse buttons + double click, wheel, Raw Input deltas,
 * UTF-16 text), relative mouse mode, cursors, borderless fullscreen, clipboard, file dialogs, message boxes,
 * URLs, a QueryPerformanceCounter clock and a waveOut audio thread. Owner: platform-gl-camera.
 *
 * Notes for users of platform.h
 *  - plat_init() returns 0 or a negative PLAT_ERR_* code (below). platform.h has no error getter, so after a
 *    failed plat_init() plat_gl_version_string() returns the reason as text (e.g. for plat_message_box).
 *  - Context: core profile, requested version (default 4.6), falling back to 4.5 and then 4.3; a debug context in
 *    debug builds (NDEBUG not defined) or when the environment variable MGFE_GL_DEBUG=1 (MGFE_GL_DEBUG=0 turns it
 *    off). With a debug context, GL errors go to OutputDebugString and stderr (first 64; performance and other
 *    hints have their own budget of 16, so they cannot mute a later error).
 *  - Hidden mode (cfg.hidden): the window is created but never shown and the context works normally (render
 *    into FBOs). plat_get_size() reports the requested size, plat_swap() only flushes, vsync is off, message
 *    boxes are printed to stderr, file dialogs return false and URLs are not opened, so scripted runs never block.
 *  - Input: plat_pump() publishes everything that arrived since the previous plat_pump(). down[]/mbtn[] are
 *    levels, pressed/released/mpressed/mreleased/mdouble/wheel/dx/dy/text/resized are per-frame edges. A key held
 *    down repeats `pressed` at the keyboard auto-repeat rate. Left/right modifier keys are also reported
 *    (VK_LSHIFT ... VK_RMENU) besides PK_SHIFT/PK_CTRL/PK_ALT. Focus loss releases every key and button (with
 *    released edges). text[] contains printable code points only (no control characters; Backspace/Enter/Tab are
 *    keys); more than 32 per frame carry over to the next frame. dx/dy are raw mouse counts (Raw Input).
 *  - plat_capture_mouse(true) hides the cursor and pins it where it is (a 1-pixel ClipCursor rectangle), so a
 *    right-drag look leaves the cursor where the drag started; dx/dy keep arriving. Focus loss suspends it.
 *  - Clipboard text, dialog paths and titles are UTF-8. File-dialog `path` is in/out: a NUL-terminated string in
 *    it on entry is used as the initial file name. Filters use the double-NUL format shown in platform.h.
 *  - plat_open_url() only opens http://, https:// and mailto: URLs.
 *  - Default framebuffer: RGBA8 + depth 24 / stencil 8, double buffered; cfg.msaa > 0 asks for a multisampled one
 *    (halving the sample count until the driver accepts it). Note that glBlitFramebuffer into a multisampled draw
 *    framebuffer is an error in core GL, so a renderer that presents by blitting its final target should keep
 *    cfg.msaa = 0 and do MSAA in its own FBOs.
 *  - Audio: plat_audio_start() returns 0 or a negative PLAT_AUDIO_ERR_* at once: the audio thread opens the device,
 *    retries every 2 s while there is none and reopens one that went away (see the audio section; plat_audio_state,
 *    MGFE_AUDIO_SIM). The fill callback runs on the audio thread, is given zeroed memory, and its output is sanitised
 *    (NaN -> 0, clamped to [-1, 1]). If the device refuses 32-bit float, 16-bit PCM is used (MGFE_AUDIO_FORCE_PCM16=1
 *    forces that path for testing). Call plat_audio_stop() from the main thread, never from inside the callback (it
 *    joins the audio thread).
 *  - Everything except the audio callback runs on the thread that called plat_init (the GL thread). */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>     /* GET_X_LPARAM, GET_Y_LPARAM */
#include <mmsystem.h>     /* waveOut (excluded by WIN32_LEAN_AND_MEAN) */
#include <commdlg.h>      /* GetOpenFileNameW */
#include <cderr.h>        /* FNERR_INVALIDFILENAME */
#include <shellapi.h>     /* ShellExecuteW */
#include <objbase.h>      /* CoInitializeEx */
#include <process.h>      /* _beginthreadex */
#include <stdarg.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "platform.h"
#include "gl.h"

/* ---- error codes ---- */
enum {
    PLAT_ERR_STATE       = -1,   /* already initialised / invalid configuration */
    PLAT_ERR_WINDOW      = -2,   /* window class or window creation failed */
    PLAT_ERR_PIXELFORMAT = -3,   /* no accelerated pixel format */
    PLAT_ERR_CONTEXT     = -4,   /* no OpenGL 4.3+ core context */
    PLAT_ERR_GLLOAD      = -5,   /* required GL entry points missing */
    PLAT_ERR_GLVERSION   = -6    /* context version below 4.3 */
};
/* the PLAT_AUDIO_ERR_* codes are in platform.h (plat_audio_state reports them since the leftovers pass) */

#if !defined(NDEBUG) || defined(DEBUG) || defined(_DEBUG)
#define PLAT_GL_DEBUG_DEFAULT 1
#else
#define PLAT_GL_DEBUG_DEFAULT 0
#endif

/* ---- WGL extension constants (WGL_ARB_pixel_format, WGL_ARB_multisample, WGL_ARB_create_context(_profile)) ---- */
#define WGL_DRAW_TO_WINDOW_ARB           0x2001
#define WGL_ACCELERATION_ARB             0x2003
#define WGL_SUPPORT_OPENGL_ARB           0x2010
#define WGL_DOUBLE_BUFFER_ARB            0x2011
#define WGL_PIXEL_TYPE_ARB               0x2013
#define WGL_COLOR_BITS_ARB               0x2014
#define WGL_ALPHA_BITS_ARB               0x201B
#define WGL_DEPTH_BITS_ARB               0x2022
#define WGL_STENCIL_BITS_ARB             0x2023
#define WGL_FULL_ACCELERATION_ARB        0x2027
#define WGL_TYPE_RGBA_ARB                0x202B
#define WGL_SAMPLE_BUFFERS_ARB           0x2041
#define WGL_SAMPLES_ARB                  0x2042
#define WGL_CONTEXT_MAJOR_VERSION_ARB    0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB    0x2092
#define WGL_CONTEXT_FLAGS_ARB            0x2094
#define WGL_CONTEXT_PROFILE_MASK_ARB     0x9126
#define WGL_CONTEXT_DEBUG_BIT_ARB        0x0001
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x0001

typedef HGLRC (WINAPI *PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int *);
typedef BOOL  (WINAPI *PFN_wglChoosePixelFormatARB)(HDC, const int *, const FLOAT *, UINT, int *, UINT *);
typedef BOOL  (WINAPI *PFN_wglSwapIntervalEXT)(int);

/* ---- DPI functions, resolved at run time (Windows 10 1607/1703+; graceful fallback on older systems) ---- */
typedef BOOL    (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef HRESULT (WINAPI *PFN_SetProcessDpiAwareness)(int);
typedef BOOL    (WINAPI *PFN_SetProcessDPIAware)(void);
typedef UINT    (WINAPI *PFN_GetDpiForWindow)(HWND);
typedef UINT    (WINAPI *PFN_GetDpiForSystem)(void);
typedef BOOL    (WINAPI *PFN_AdjustWindowRectExForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
#define DPI_CTX_PER_MONITOR_AWARE_V2 ((HANDLE)(intptr_t)-4)
#define DPI_CTX_PER_MONITOR_AWARE    ((HANDLE)(intptr_t)-3)
#define PROCESS_PER_MONITOR_AWARE    2

/* ---- MMCSS (avrt.dll, optional) for the audio thread ---- */
typedef HANDLE (WINAPI *PFN_AvSetMmThreadCharacteristicsW)(LPCWSTR, LPDWORD);
typedef BOOL   (WINAPI *PFN_AvRevertMmThreadCharacteristics)(HANDLE);

#ifndef WAVE_FORMAT_IEEE_FLOAT
#define WAVE_FORMAT_IEEE_FLOAT 0x0003
#endif

#define TEXT_QUEUE_CAP   256      /* typed code points waiting to be published (32 per frame) */
#define DEBUG_MSG_LIMIT  64       /* GL debug errors printed before muting */
#define DEBUG_HINT_LIMIT 16       /* GL performance/portability/other hints printed before muting */
#define MAX_PATH_W       4096     /* file dialog buffer, UTF-16 units */

static const wchar_t k_class_name[] = L"MGFE_MainWindow";
static const wchar_t k_dummy_class_name[] = L"MGFE_DummyGL";

/* ================================================================================================= state === */
typedef struct {
    bool       inited;
    HINSTANCE  inst;
    HWND       hwnd;
    HDC        hdc;
    HGLRC      glrc;
    bool       class_registered;
    bool       com_init;
    bool       hidden, fullscreen, quit, vsync;
    int        width, height;              /* client size in pixels (hidden: the requested size) */
    float      dpi_scale;
    WINDOWPLACEMENT restore;               /* placement before entering fullscreen */

    /* input */
    plat_input in;                         /* published state (stable between plat_pump calls) */
    plat_input acc;                        /* edges accumulated since the last plat_pump */
    uint32_t   text_queue[TEXT_QUEUE_CAP];
    int        text_queue_n;
    WCHAR      high_surrogate;             /* pending UTF-16 high surrogate from WM_CHAR */
    bool       raw_ok;                     /* Raw Input mouse registered */
    bool       have_abs;  LONG abs_x, abs_y;          /* absolute raw devices (remote desktop, tablets) */
    bool       have_last; int last_mx, last_my;       /* WM_MOUSEMOVE deltas when Raw Input is unavailable */

    /* cursor / relative mode */
    HCURSOR    cursors[5];
    int        cursor_kind;
    bool       want_relative;              /* what the app asked for */
    bool       rel_applied;                /* clip + hidden cursor currently in effect */
    bool       cursor_hidden;              /* we hold one ShowCursor(FALSE) */
    POINT      rel_anchor;                 /* screen position the cursor is pinned to */

    /* timing */
    LARGE_INTEGER qpc_freq, qpc_start;

    /* GL */
    PFN_wglCreateContextAttribsARB create_context_attribs;
    PFN_wglChoosePixelFormatARB    choose_pixel_format;
    PFN_wglSwapIntervalEXT         swap_interval;
    int        gl_debug_count, gl_debug_hints;
    char       gl_info[512];               /* "GL_VERSION - GL_RENDERER" or the init failure reason */
    GLsync     frame_fence;                /* plat_swap: end of the previous frame's GL work (frame pacing) */
} plat_state;

static plat_state G;

/* ============================================================================================== helpers === */
static void plat_log(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
    fputs(buf, stderr);
}

static void set_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(G.gl_info, sizeof G.gl_info, fmt, ap);
    va_end(ap);
}

static void timer_init(void)
{
    if (!G.qpc_freq.QuadPart) QueryPerformanceFrequency(&G.qpc_freq);
    QueryPerformanceCounter(&G.qpc_start);
}

/* GetProcAddress into a typed pointer without data/function pointer warnings */
typedef void (*generic_fn)(void);
static generic_fn module_proc(const wchar_t *module, const char *name, bool load)
{
    HMODULE m = load ? LoadLibraryW(module) : GetModuleHandleW(module);
    return m ? (generic_fn)GetProcAddress(m, name) : NULL;
}

/* wglGetProcAddress returns 0, 1, 2, 3 or -1 on failure on some drivers */
static generic_fn wgl_proc(const char *name)
{
    PROC p = wglGetProcAddress(name);
    intptr_t v = (intptr_t)p;
    if (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) return NULL;
    return (generic_fn)p;
}

/* ---- UTF-8 <-> UTF-16 ---- */
static size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F)); return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F)); return 4;
}

/* UTF-16 (len units, or -1 for NUL-terminated) to UTF-8, truncated at a code point boundary so that the result
 * always fits in cap bytes including the NUL. Unpaired surrogates become U+FFFD. Returns the bytes written. */
static size_t wide_to_utf8(const WCHAR *w, int len, char *out, size_t cap)
{
    size_t o = 0;
    if (!out || cap == 0) return 0;
    if (w) {
        for (int i = 0; len < 0 ? w[i] != 0 : i < len; i++) {
            uint32_t cp = w[i];
            if (cp >= 0xD800 && cp <= 0xDBFF && (len < 0 || i + 1 < len) && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + ((uint32_t)w[i + 1] - 0xDC00u);
                i++;
            } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            char buf[4];
            size_t n = utf8_encode(cp, buf);
            if (o + n + 1 > cap) break;
            memcpy(out + o, buf, n);
            o += n;
        }
    }
    out[o] = 0;
    return o;
}

/* Bytes needed for the UTF-8 form of a NUL-terminated UTF-16 string, including the NUL. */
static size_t wide_utf8_size(const WCHAR *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    return n > 0 ? (size_t)n : 1;
}

/* UTF-8 to a newly allocated UTF-16 string (invalid bytes become U+FFFD). NULL on allocation failure. */
static WCHAR *utf8_to_wide_alloc(const char *s)
{
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) n = 1;
    WCHAR *w = (WCHAR *)malloc((size_t)n * sizeof(WCHAR));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) w[0] = 0;
    return w;
}

/* UTF-8 into a fixed UTF-16 buffer (cap units incl. NUL). Returns false (and an empty string) if it does not fit. */
static bool utf8_to_wide_buf(const char *s, WCHAR *out, int cap)
{
    if (!out || cap <= 0) return false;
    out[0] = 0;
    if (!s) return true;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap) <= 0) { out[0] = 0; return false; }
    return true;
}

/* ================================================================================================ input === */
static void key_set(int vk, bool down)
{
    if (vk <= 0 || vk > 255) return;
    if (down) {
        G.in.down[vk] = true;
        G.acc.pressed[vk] = true;               /* every WM_KEYDOWN, auto-repeat included */
    } else if (G.in.down[vk]) {
        G.in.down[vk] = false;
        G.acc.released[vk] = true;
    }
}

/* generic modifier (VK_SHIFT ...) = left || right */
static void modifier_sync(int generic, int left, int right, bool down)
{
    if (down) key_set(generic, true);
    else if (!G.in.down[left] && !G.in.down[right]) key_set(generic, false);
}

static void handle_key(WPARAM wp, LPARAM lp, bool down)
{
    int vk = (int)(wp & 0xFF);
    UINT scancode = (UINT)((lp >> 16) & 0xFF);
    bool extended = (lp & (1 << 24)) != 0;
    switch (vk) {
    case VK_SHIFT: {
        int side = (int)MapVirtualKeyW(scancode, MAPVK_VSC_TO_VK_EX);
        if (side != VK_LSHIFT && side != VK_RSHIFT) side = VK_LSHIFT;
        key_set(side, down);
        modifier_sync(VK_SHIFT, VK_LSHIFT, VK_RSHIFT, down);
        return;
    }
    case VK_CONTROL:
        key_set(extended ? VK_RCONTROL : VK_LCONTROL, down);
        modifier_sync(VK_CONTROL, VK_LCONTROL, VK_RCONTROL, down);
        return;
    case VK_MENU:
        key_set(extended ? VK_RMENU : VK_LMENU, down);
        modifier_sync(VK_MENU, VK_LMENU, VK_RMENU, down);
        return;
    default:
        key_set(vk, down);
        return;
    }
}

static void push_text(uint32_t cp)
{
    if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) return;   /* control characters are keys */
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return;
    if (G.text_queue_n < TEXT_QUEUE_CAP) G.text_queue[G.text_queue_n++] = cp;
}

static bool any_mouse_button(void)
{
    return G.in.mbtn[0] || G.in.mbtn[1] || G.in.mbtn[2];
}

static void mouse_button(int i, bool down, bool dbl)
{
    if (down) {
        if (!any_mouse_button() && G.hwnd) SetCapture(G.hwnd);   /* keep receiving the release outside */
        G.in.mbtn[i] = true;
        G.acc.mpressed[i] = true;
        if (dbl) G.acc.mdouble[i] = true;
    } else {
        if (G.in.mbtn[i]) G.acc.mreleased[i] = true;
        G.in.mbtn[i] = false;
        if (!any_mouse_button() && GetCapture() == G.hwnd) ReleaseCapture();
    }
}

static void release_all_input(void)
{
    for (int vk = 1; vk < 256; vk++)
        if (G.in.down[vk]) key_set(vk, false);
    for (int i = 0; i < 3; i++)
        if (G.in.mbtn[i]) { G.in.mbtn[i] = false; G.acc.mreleased[i] = true; }
    if (G.hwnd && GetCapture() == G.hwnd) ReleaseCapture();
    G.high_surrogate = 0;
    G.have_abs = false;
    G.have_last = false;
}

/* ---- relative mouse mode ---- */
static void relative_off(void)
{
    if (!G.rel_applied) return;
    ClipCursor(NULL);
    if (G.cursor_hidden) { ShowCursor(TRUE); G.cursor_hidden = false; }
    G.rel_applied = false;
}

static void relative_on(void)
{
    if (!G.hwnd || G.hidden) return;
    if (!G.rel_applied) {
        POINT p;
        RECT cr;
        GetCursorPos(&p);
        GetClientRect(G.hwnd, &cr);
        MapWindowPoints(G.hwnd, NULL, (POINT *)&cr, 2);
        if (!PtInRect(&cr, p)) {                 /* pin to the client centre if the cursor is outside */
            p.x = (cr.left + cr.right) / 2;
            p.y = (cr.top + cr.bottom) / 2;
            SetCursorPos(p.x, p.y);
        }
        G.rel_anchor = p;
        if (!G.cursor_hidden) { ShowCursor(FALSE); G.cursor_hidden = true; }
        G.rel_applied = true;
    }
    RECT clip = { G.rel_anchor.x, G.rel_anchor.y, G.rel_anchor.x + 1, G.rel_anchor.y + 1 };
    RECT cur;
    if (!GetClipCursor(&cur) || !EqualRect(&cur, &clip)) ClipCursor(&clip);   /* re-assert (the system may reset it) */
}

/* modal dialogs need a free, visible cursor; the drag that asked for relative mode ends with the focus loss */
static void release_mouse_for_modal(void)
{
    G.want_relative = false;
    relative_off();
    if (G.hwnd && GetCapture() == G.hwnd) ReleaseCapture();
}

static float window_dpi_scale(HWND hwnd)
{
    PFN_GetDpiForWindow get_dpi = (PFN_GetDpiForWindow)module_proc(L"user32.dll", "GetDpiForWindow", false);
    UINT dpi = (get_dpi && hwnd) ? get_dpi(hwnd) : 0;
    if (!dpi) {
        HDC dc = GetDC(NULL);
        dpi = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : 96;
        if (dc) ReleaseDC(NULL, dc);
    }
    return dpi ? (float)dpi / 96.0f : 1.0f;
}

/* ========================================================================================== window proc === */
static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCCREATE:
        G.hwnd = hwnd;
        break;
    case WM_CLOSE:
        G.quit = true;                               /* plat_shutdown destroys the window */
        return 0;
    case WM_DESTROY:
        G.quit = true;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        /* a client area of at least 960 x 600 (x dpi): below that the HUD, the side panels and the inspector overlap
           and cannot be used. The frame is added for the window's own style. Hidden windows keep any size. */
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        if (G.hidden) {
            mmi->ptMinTrackSize.x = 320;
            mmi->ptMinTrackSize.y = 200;
            mmi->ptMaxTrackSize.x = 16384;
            mmi->ptMaxTrackSize.y = 16384;
        } else {
            const float s = G.dpi_scale > 0.25f ? G.dpi_scale : 1.0f;
            RECT r = { 0, 0, (LONG)(960.0f * s + 0.5f), (LONG)(600.0f * s + 0.5f) };
            const DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE), ex = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if (!(style & WS_POPUP)) AdjustWindowRectEx(&r, style, FALSE, ex);
            mmi->ptMinTrackSize.x = r.right - r.left;
            mmi->ptMinTrackSize.y = r.bottom - r.top;
        }
        return 0;
    }
    case WM_SIZE:
        if (!G.hidden && wp != SIZE_MINIMIZED) {
            int w = LOWORD(lp), h = HIWORD(lp);
            if (w > 0 && h > 0 && (w != G.width || h != G.height)) {
                G.width = w;
                G.height = h;
                G.acc.resized = true;
            }
        }
        return 0;
    case WM_DPICHANGED:
        G.dpi_scale = (float)HIWORD(wp) / 96.0f;
        if (!G.hidden && !G.fullscreen) {
            const RECT *r = (const RECT *)lp;
            SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_SETFOCUS:
        G.in.focused = true;
        if (G.want_relative) relative_on();
        return 0;
    case WM_KILLFOCUS:
        G.in.focused = false;
        release_all_input();
        relative_off();                              /* want_relative is kept: restored on WM_SETFOCUS */
        return 0;
    case WM_CAPTURECHANGED:
        if ((HWND)lp != hwnd)                        /* capture taken away: buttons would otherwise stick */
            for (int i = 0; i < 3; i++)
                if (G.in.mbtn[i]) { G.in.mbtn[i] = false; G.acc.mreleased[i] = true; }
        return 0;
    case WM_SYSCOMMAND:
        /* Alt or F10 alone would enter the (absent) menu bar and swallow the next key; Alt+Space still opens the
         * system menu. */
        if ((wp & 0xFFF0) == SC_KEYMENU && LOWORD(lp) != ' ') return 0;
        break;
    case WM_KEYDOWN:
    case WM_KEYUP:
        handle_key(wp, lp, msg == WM_KEYDOWN);
        return 0;
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
        handle_key(wp, lp, msg == WM_SYSKEYDOWN);
        break;                                       /* DefWindowProc: Alt+F4, Alt+Space */
    case WM_CHAR: {
        WCHAR c = (WCHAR)wp;
        if (c >= 0xD800 && c <= 0xDBFF) { G.high_surrogate = c; return 0; }
        uint32_t cp = c;
        if (c >= 0xDC00 && c <= 0xDFFF) {
            if (!G.high_surrogate) return 0;         /* unpaired low surrogate */
            cp = 0x10000u + (((uint32_t)G.high_surrogate - 0xD800u) << 10) + ((uint32_t)c - 0xDC00u);
        }
        G.high_surrogate = 0;
        push_text(cp);
        return 0;
    }
    case WM_UNICHAR:
        if (wp == UNICODE_NOCHAR) return TRUE;
        push_text((uint32_t)wp);
        return FALSE;
    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (!G.raw_ok) {
            if (G.have_last) { G.acc.dx += x - G.last_mx; G.acc.dy += y - G.last_my; }
            G.last_mx = x; G.last_my = y; G.have_last = true;
        }
        G.in.mx = x;
        G.in.my = y;
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK:
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        int b = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || msg == WM_LBUTTONUP) ? 0
              : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK || msg == WM_RBUTTONUP) ? 1 : 2;
        bool down = !(msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP);
        bool dbl = (msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDBLCLK);
        G.in.mx = GET_X_LPARAM(lp);
        G.in.my = GET_Y_LPARAM(lp);
        mouse_button(b, down, dbl);
        return 0;
    }
    case WM_MOUSEWHEEL:
        G.acc.wheel += (float)GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA;
        return 0;
    case WM_INPUT: {
        RAWINPUT raw;
        UINT size = sizeof raw;
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
            raw.header.dwType == RIM_TYPEMOUSE) {
            const RAWMOUSE *m = &raw.data.mouse;
            if (m->usFlags & MOUSE_MOVE_ABSOLUTE) {        /* remote desktop / pen: convert to deltas */
                bool virt = (m->usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
                int sw = GetSystemMetrics(virt ? SM_CXVIRTUALSCREEN : SM_CXSCREEN);
                int sh = GetSystemMetrics(virt ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);
                LONG ax = (LONG)((double)m->lLastX / 65535.0 * sw);
                LONG ay = (LONG)((double)m->lLastY / 65535.0 * sh);
                if (G.have_abs) { G.acc.dx += (int)(ax - G.abs_x); G.acc.dy += (int)(ay - G.abs_y); }
                G.abs_x = ax; G.abs_y = ay; G.have_abs = true;
            } else {
                G.acc.dx += (int)m->lLastX;
                G.acc.dy += (int)m->lLastY;
            }
        }
        break;                                       /* DefWindowProc performs the required cleanup */
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(G.cursor_hidden ? NULL : G.cursors[G.cursor_kind]);
            return TRUE;
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ========================================================================================= GL creation === */
static void GLAPIENTRY gl_debug_callback(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
                                         const GLchar *message, const void *user)
{
    (void)source; (void)length; (void)user;
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) return;
    /* errors and hints have separate budgets so that driver performance hints (NVIDIA reports shader
     * recompiles and buffer migrations) cannot mute a later real error */
    bool serious = type == GL_DEBUG_TYPE_ERROR || type == GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR ||
                   severity == GL_DEBUG_SEVERITY_HIGH;
    int *count = serious ? &G.gl_debug_count : &G.gl_debug_hints;
    int limit = serious ? DEBUG_MSG_LIMIT : DEBUG_HINT_LIMIT;
    if (*count >= limit) return;
    (*count)++;
    const char *sev = severity == GL_DEBUG_SEVERITY_HIGH ? "HIGH" : severity == GL_DEBUG_SEVERITY_MEDIUM ? "MEDIUM" : "LOW";
    const char *ty = type == GL_DEBUG_TYPE_ERROR ? "error"
                   : type == GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR ? "deprecated"
                   : type == GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR ? "undefined behaviour"
                   : type == GL_DEBUG_TYPE_PERFORMANCE ? "performance"
                   : type == GL_DEBUG_TYPE_PORTABILITY ? "portability" : "other";
    plat_log("[gl %s %s #%u] %s\n", sev, ty, id, message ? message : "");
    if (*count == limit) plat_log("[gl] further %s messages are muted\n", serious ? "error" : "hint");
}

/* Dummy window + legacy context: the only way to obtain wglCreateContextAttribsARB, wglChoosePixelFormatARB and
 * wglSwapIntervalEXT (a window's pixel format can be set only once, hence the throw-away window). */
static bool load_wgl_extensions(void)
{
    WNDCLASSW wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = G.inst;
    wc.lpszClassName = k_dummy_class_name;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    bool ok = false;
    HWND w = CreateWindowExW(0, k_dummy_class_name, L"", WS_OVERLAPPEDWINDOW, 0, 0, 32, 32, NULL, NULL, G.inst, NULL);
    if (w) {
        HDC dc = GetDC(w);
        PIXELFORMATDESCRIPTOR pfd;
        memset(&pfd, 0, sizeof pfd);
        pfd.nSize = sizeof pfd;
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.cAlphaBits = 8;
        pfd.cDepthBits = 24;
        pfd.cStencilBits = 8;
        pfd.iLayerType = PFD_MAIN_PLANE;
        int fmt = dc ? ChoosePixelFormat(dc, &pfd) : 0;
        if (fmt && SetPixelFormat(dc, fmt, &pfd)) {
            HGLRC rc = wglCreateContext(dc);
            if (rc && wglMakeCurrent(dc, rc)) {
                G.create_context_attribs = (PFN_wglCreateContextAttribsARB)wgl_proc("wglCreateContextAttribsARB");
                G.choose_pixel_format = (PFN_wglChoosePixelFormatARB)wgl_proc("wglChoosePixelFormatARB");
                G.swap_interval = (PFN_wglSwapIntervalEXT)wgl_proc("wglSwapIntervalEXT");
                ok = true;
                wglMakeCurrent(NULL, NULL);
            }
            if (rc) wglDeleteContext(rc);
        }
        if (dc) ReleaseDC(w, dc);
        DestroyWindow(w);
    }
    UnregisterClassW(k_dummy_class_name, G.inst);
    return ok;
}

/* Pixel format for the real window: RGBA8, depth 24, stencil 8, double buffered, MSAA if requested (halving the
 * sample count until the driver accepts it). Returns the format index, 0 on failure. */
static int choose_pixel_format(HDC dc, int msaa, int *samples_out, PIXELFORMATDESCRIPTOR *pfd)
{
    int fmt = 0;
    *samples_out = 0;
    if (G.choose_pixel_format) {
        int s = msaa > 1 ? msaa : 0;
        for (;;) {
            int a[32], n = 0;
            a[n++] = WGL_DRAW_TO_WINDOW_ARB; a[n++] = 1;
            a[n++] = WGL_SUPPORT_OPENGL_ARB; a[n++] = 1;
            a[n++] = WGL_DOUBLE_BUFFER_ARB;  a[n++] = 1;
            a[n++] = WGL_ACCELERATION_ARB;   a[n++] = WGL_FULL_ACCELERATION_ARB;
            a[n++] = WGL_PIXEL_TYPE_ARB;     a[n++] = WGL_TYPE_RGBA_ARB;
            a[n++] = WGL_COLOR_BITS_ARB;     a[n++] = 24;
            a[n++] = WGL_ALPHA_BITS_ARB;     a[n++] = 8;
            a[n++] = WGL_DEPTH_BITS_ARB;     a[n++] = 24;
            a[n++] = WGL_STENCIL_BITS_ARB;   a[n++] = 8;
            a[n++] = WGL_SAMPLE_BUFFERS_ARB; a[n++] = s > 0 ? 1 : 0;
            a[n++] = WGL_SAMPLES_ARB;        a[n++] = s;
            a[n++] = 0;
            UINT count = 0;
            int f = 0;
            if (G.choose_pixel_format(dc, a, NULL, 1, &f, &count) && count > 0 && f > 0) {
                fmt = f;
                *samples_out = s;
                break;
            }
            if (s == 0) break;
            s = s > 2 ? s / 2 : 0;
        }
    }
    if (!fmt) {                                      /* legacy path (no WGL_ARB_pixel_format): no MSAA */
        PIXELFORMATDESCRIPTOR want;
        memset(&want, 0, sizeof want);
        want.nSize = sizeof want;
        want.nVersion = 1;
        want.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        want.iPixelType = PFD_TYPE_RGBA;
        want.cColorBits = 32;
        want.cAlphaBits = 8;
        want.cDepthBits = 24;
        want.cStencilBits = 8;
        want.iLayerType = PFD_MAIN_PLANE;
        fmt = ChoosePixelFormat(dc, &want);
    }
    if (fmt && !DescribePixelFormat(dc, fmt, sizeof *pfd, pfd)) fmt = 0;
    return fmt;
}

static bool want_debug_context(void)
{
    char v[8];
    DWORD n = GetEnvironmentVariableA("MGFE_GL_DEBUG", v, sizeof v);
    if (n > 0 && n < sizeof v) return v[0] != '0';
#if PLAT_GL_DEBUG_DEFAULT
    return true;
#else
    return false;
#endif
}

/* Core context: the requested version, then 4.5, then 4.3 (never above the request). */
static HGLRC create_core_context(int req_major, int req_minor, bool debug, int *got_major, int *got_minor)
{
    int tries[3][2] = { { req_major, req_minor }, { 4, 5 }, { 4, 3 } };
    int req = req_major * 10 + req_minor;
    for (int t = 0; t < 3; t++) {
        int v = tries[t][0] * 10 + tries[t][1];
        if (t > 0 && (v >= req || v == tries[t - 1][0] * 10 + tries[t - 1][1])) continue;
        int attr[] = {
            WGL_CONTEXT_MAJOR_VERSION_ARB, tries[t][0],
            WGL_CONTEXT_MINOR_VERSION_ARB, tries[t][1],
            WGL_CONTEXT_PROFILE_MASK_ARB,  WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
            WGL_CONTEXT_FLAGS_ARB,         debug ? WGL_CONTEXT_DEBUG_BIT_ARB : 0,
            0
        };
        HGLRC rc = G.create_context_attribs(G.hdc, NULL, attr);
        if (rc) { *got_major = tries[t][0]; *got_minor = tries[t][1]; return rc; }
    }
    return NULL;
}

/* ============================================================================================== cleanup === */
static void destroy_all(void)
{
    relative_off();
    if (G.glrc) {
        if (wglGetCurrentContext() == G.glrc) wglMakeCurrent(NULL, NULL);
        wglDeleteContext(G.glrc);
        G.glrc = NULL;
    }
    if (G.hdc && G.hwnd) ReleaseDC(G.hwnd, G.hdc);
    G.hdc = NULL;
    if (G.hwnd) DestroyWindow(G.hwnd);
    G.hwnd = NULL;
    if (G.class_registered) UnregisterClassW(k_class_name, G.inst);
    G.class_registered = false;
    if (G.com_init) CoUninitialize();
    G.com_init = false;
}

static void set_dpi_awareness(void)
{
    PFN_SetProcessDpiAwarenessContext set_ctx =
        (PFN_SetProcessDpiAwarenessContext)module_proc(L"user32.dll", "SetProcessDpiAwarenessContext", false);
    if (set_ctx) {
        if (set_ctx(DPI_CTX_PER_MONITOR_AWARE_V2)) return;            /* Windows 10 1703+ */
        if (GetLastError() == ERROR_ACCESS_DENIED) return;           /* already set (manifest / earlier call) */
        if (set_ctx(DPI_CTX_PER_MONITOR_AWARE)) return;
    }
    PFN_SetProcessDpiAwareness set_aw =
        (PFN_SetProcessDpiAwareness)module_proc(L"shcore.dll", "SetProcessDpiAwareness", true);   /* 8.1+ */
    if (set_aw) {
        HRESULT hr = set_aw(PROCESS_PER_MONITOR_AWARE);
        if (SUCCEEDED(hr) || hr == E_ACCESSDENIED) return;
    }
    PFN_SetProcessDPIAware set_old = (PFN_SetProcessDPIAware)module_proc(L"user32.dll", "SetProcessDPIAware", false);
    if (set_old) set_old();                                          /* Vista: system DPI aware */
}

/* =========================================================================================== fullscreen === */
static void set_fullscreen(bool on)
{
    if (on == G.fullscreen) return;
    if (!G.hwnd || G.hidden) { G.fullscreen = on; return; }
    LONG_PTR style = GetWindowLongPtrW(G.hwnd, GWL_STYLE);
    if (on) {
        MONITORINFO mi;
        mi.cbSize = sizeof mi;
        G.restore.length = sizeof G.restore;
        if (!GetWindowPlacement(G.hwnd, &G.restore)) return;
        if (!GetMonitorInfoW(MonitorFromWindow(G.hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
        SetWindowLongPtrW(G.hwnd, GWL_STYLE, (style & ~(LONG_PTR)WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(G.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        G.fullscreen = true;
    } else {
        SetWindowLongPtrW(G.hwnd, GWL_STYLE, (style & ~(LONG_PTR)WS_POPUP) | WS_OVERLAPPEDWINDOW);
        if (G.restore.showCmd != SW_SHOWMAXIMIZED) G.restore.showCmd = SW_SHOWNORMAL;
        SetWindowPlacement(G.hwnd, &G.restore);
        SetWindowPos(G.hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        G.fullscreen = false;
    }
    if (G.rel_applied) { relative_off(); relative_on(); }   /* re-pin inside the new client area */
}

/* ================================================================================================ init === */
int plat_init(const plat_config *cfg)
{
    if (G.inited || !cfg) return PLAT_ERR_STATE;
    LARGE_INTEGER freq = G.qpc_freq;
    memset(&G, 0, sizeof G);
    G.qpc_freq = freq;
    timer_init();
    G.inst = GetModuleHandleW(NULL);
    G.hidden = cfg->hidden;
    G.vsync = cfg->vsync;
    G.dpi_scale = 1.0f;
    set_info("OpenGL not initialised");

    set_dpi_awareness();                                         /* before any window exists */
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    G.com_init = SUCCEEDED(hr);                                  /* S_OK or S_FALSE: balance with CoUninitialize */

    G.cursors[0] = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    G.cursors[1] = LoadCursorW(NULL, (LPCWSTR)IDC_IBEAM);
    G.cursors[2] = LoadCursorW(NULL, (LPCWSTR)IDC_HAND);
    G.cursors[3] = LoadCursorW(NULL, (LPCWSTR)IDC_SIZEALL);
    G.cursors[4] = LoadCursorW(NULL, (LPCWSTR)IDC_WAIT);

    /* ---- WGL extensions through a dummy context ---- */
    if (!load_wgl_extensions()) plat_log("[platform] dummy OpenGL context failed; trying the legacy path\n");

    /* ---- window class + window ---- */
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_OWNDC | CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = G.inst;
    wc.hIcon = LoadIconW(G.inst, MAKEINTRESOURCEW(1));          /* the exe's icon if it has one */
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.hCursor = G.cursors[0];
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = k_class_name;
    if (!RegisterClassExW(&wc)) {
        set_info("RegisterClassEx failed (error %lu)", GetLastError());
        destroy_all();
        return PLAT_ERR_WINDOW;
    }
    G.class_registered = true;

    /* client size: requested, else 80% of the primary monitor; centred in the primary work area */
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    POINT origin = { 0, 0 };
    if (!GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        SetRect(&mi.rcMonitor, 0, 0, 1920, 1080);
        mi.rcWork = mi.rcMonitor;
    }
    int mon_w = mi.rcMonitor.right - mi.rcMonitor.left, mon_h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    int cw = cfg->width > 0 ? cfg->width : (int)(mon_w * 0.8);
    int ch = cfg->height > 0 ? cfg->height : (int)(mon_h * 0.8);
    if (cw < 64) cw = 64;
    if (ch < 64) ch = 64;

    DWORD style = WS_OVERLAPPEDWINDOW, ex_style = WS_EX_APPWINDOW;
    RECT wr = { 0, 0, cw, ch };
    PFN_AdjustWindowRectExForDpi adjust_dpi =
        (PFN_AdjustWindowRectExForDpi)module_proc(L"user32.dll", "AdjustWindowRectExForDpi", false);
    PFN_GetDpiForSystem dpi_sys = (PFN_GetDpiForSystem)module_proc(L"user32.dll", "GetDpiForSystem", false);
    if (adjust_dpi && dpi_sys) adjust_dpi(&wr, style, FALSE, ex_style, dpi_sys());
    else AdjustWindowRectEx(&wr, style, FALSE, ex_style);
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    int work_w = mi.rcWork.right - mi.rcWork.left, work_h = mi.rcWork.bottom - mi.rcWork.top;
    int x = mi.rcWork.left + (ww < work_w ? (work_w - ww) / 2 : 0);
    int y = mi.rcWork.top + (wh < work_h ? (work_h - wh) / 2 : 0);

    WCHAR *wtitle = utf8_to_wide_alloc(cfg->title ? cfg->title : "Multi-Galois Field Explorer");
    G.hwnd = NULL;
    HWND hwnd = CreateWindowExW(ex_style, k_class_name, wtitle ? wtitle : L"MGFE", style, x, y, ww, wh,
                                NULL, NULL, G.inst, NULL);
    free(wtitle);
    if (!hwnd) {
        set_info("CreateWindowEx failed (error %lu)", GetLastError());
        destroy_all();
        return PLAT_ERR_WINDOW;
    }
    G.hwnd = hwnd;
    G.dpi_scale = window_dpi_scale(hwnd);
    if (G.hidden) {
        G.width = cw;
        G.height = ch;
    } else {
        RECT cr;
        GetClientRect(hwnd, &cr);
        G.width = cr.right > 0 ? cr.right : cw;
        G.height = cr.bottom > 0 ? cr.bottom : ch;
    }
    G.acc.resized = false;

    /* ---- pixel format ---- */
    G.hdc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof pfd);
    int samples = 0;
    int fmt = G.hdc ? choose_pixel_format(G.hdc, cfg->msaa, &samples, &pfd) : 0;
    if (!fmt || !SetPixelFormat(G.hdc, fmt, &pfd)) {
        set_info("no suitable OpenGL pixel format (error %lu)", GetLastError());
        destroy_all();
        return PLAT_ERR_PIXELFORMAT;
    }

    /* ---- context ---- */
    int req_major = cfg->gl_major > 0 ? cfg->gl_major : 4;
    int req_minor = cfg->gl_major > 0 ? cfg->gl_minor : 6;
    bool debug = want_debug_context();
    int got_major = 0, got_minor = 0;
    if (G.create_context_attribs) {
        G.glrc = create_core_context(req_major, req_minor, debug, &got_major, &got_minor);
    } else {
        G.glrc = wglCreateContext(G.hdc);                       /* no WGL_ARB_create_context: legacy context */
        plat_log("[platform] WGL_ARB_create_context missing; using a legacy context\n");
    }
    if (!G.glrc || !wglMakeCurrent(G.hdc, G.glrc)) {
        set_info("could not create an OpenGL %d.%d (or 4.5 / 4.3) core context - update the graphics driver",
                 req_major, req_minor);
        destroy_all();
        return PLAT_ERR_CONTEXT;
    }

    /* ---- entry points ---- */
    if (!gl_load()) {
        set_info("OpenGL functions missing: %.400s", gl_missing());
        destroy_all();
        return PLAT_ERR_GLLOAD;
    }
    if (!gl_version_at_least(4, 3)) {
        set_info("OpenGL 4.3 or newer is required; the driver provides %s", (const char *)glGetString(GL_VERSION));
        destroy_all();
        return PLAT_ERR_GLVERSION;
    }
    if (gl_missing()[0]) plat_log("[platform] optional GL functions missing: %s\n", gl_missing());
    {
        const char *ver = (const char *)glGetString(GL_VERSION);
        const char *ren = (const char *)glGetString(GL_RENDERER);
        set_info("%s - %s", ver ? ver : "?", ren ? ren : "?");
    }
    (void)got_major; (void)got_minor;

    /* ---- debug output ---- */
    GLint flags = 0;
    glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
    if ((flags & GL_CONTEXT_FLAG_DEBUG_BIT) && glDebugMessageCallback) {
        glEnable(GL_DEBUG_OUTPUT);
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(gl_debug_callback, NULL);
        glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DEBUG_SEVERITY_NOTIFICATION, 0, NULL, GL_FALSE);
    }
    while (glGetError() != GL_NO_ERROR) {}

    if (G.swap_interval) G.swap_interval(G.hidden ? 0 : (G.vsync ? 1 : 0));

    /* ---- input + show ---- */
    if (!G.hidden) {
        RAWINPUTDEVICE rid;
        rid.usUsagePage = 0x01;                                  /* generic desktop */
        rid.usUsage = 0x02;                                      /* mouse */
        rid.dwFlags = 0;
        rid.hwndTarget = hwnd;
        G.raw_ok = RegisterRawInputDevices(&rid, 1, sizeof rid) != FALSE;

        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);                     /* no garbage before the first frame */
        glClear(GL_COLOR_BUFFER_BIT);
        SwapBuffers(G.hdc);
        if (cfg->fullscreen) set_fullscreen(true);
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        SetFocus(hwnd);
        if (!G.fullscreen) {
            RECT cr;
            GetClientRect(hwnd, &cr);
            if (cr.right > 0 && cr.bottom > 0) { G.width = cr.right; G.height = cr.bottom; }
        }
    } else {
        G.fullscreen = cfg->fullscreen;                          /* flag only */
    }
    G.acc.resized = false;
    G.inited = true;
    timer_init();                                                /* plat_time() counts from here */
    return 0;
}

void plat_shutdown(void)
{
    (void)plat_audio_stop();
    destroy_all();
    LARGE_INTEGER freq = G.qpc_freq;
    memset(&G, 0, sizeof G);
    G.qpc_freq = freq;
}

/* ================================================================================================ frame === */
bool plat_pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { G.quit = true; continue; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (G.inited && G.in.focused) {
        /* key-ups can be lost (both Shifts held, Win+L, ...): trust the system state for modifiers */
        static const int mods[] = { VK_SHIFT, VK_CONTROL, VK_MENU, VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL,
                                    VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN };
        for (size_t i = 0; i < sizeof mods / sizeof mods[0]; i++)
            if (G.in.down[mods[i]] && !(GetKeyState(mods[i]) & 0x8000)) key_set(mods[i], false);
        if (G.want_relative) relative_on();                      /* re-assert the clip if the system reset it */
    }

    /* publish this frame's edges */
    memcpy(G.in.pressed, G.acc.pressed, sizeof G.in.pressed);
    memcpy(G.in.released, G.acc.released, sizeof G.in.released);
    memcpy(G.in.mpressed, G.acc.mpressed, sizeof G.in.mpressed);
    memcpy(G.in.mreleased, G.acc.mreleased, sizeof G.in.mreleased);
    memcpy(G.in.mdouble, G.acc.mdouble, sizeof G.in.mdouble);
    G.in.dx = G.acc.dx;
    G.in.dy = G.acc.dy;
    G.in.wheel = G.acc.wheel;
    G.in.resized = G.acc.resized;
    int n = G.text_queue_n < 32 ? G.text_queue_n : 32;
    memcpy(G.in.text, G.text_queue, (size_t)n * sizeof G.text_queue[0]);
    G.in.ntext = n;
    G.text_queue_n -= n;
    if (G.text_queue_n > 0) memmove(G.text_queue, G.text_queue + n, (size_t)G.text_queue_n * sizeof G.text_queue[0]);

    memset(G.acc.pressed, 0, sizeof G.acc.pressed);
    memset(G.acc.released, 0, sizeof G.acc.released);
    memset(G.acc.mpressed, 0, sizeof G.acc.mpressed);
    memset(G.acc.mreleased, 0, sizeof G.acc.mreleased);
    memset(G.acc.mdouble, 0, sizeof G.acc.mdouble);
    G.acc.dx = G.acc.dy = 0;
    G.acc.wheel = 0.0f;
    G.acc.resized = false;

    G.in.ctrl = G.in.down[VK_CONTROL];
    G.in.shift = G.in.down[VK_SHIFT];
    G.in.alt = G.in.down[VK_MENU];
    return !G.quit;
}

void plat_swap(void)
{
    if (!G.inited) return;
    if (G.hidden) glFlush();                                     /* nothing to present */
    else SwapBuffers(G.hdc);
    /* at most one frame of GL work in flight: wait for the previous frame's fence (done long ago with vsync). Without a
       vsync to pace them (hidden runs, vsync off) and since the UI no longer reads GL state back each frame, the frames
       queued back to back kept the GPU busy and starved the CUDA batches: their throughput benchmark read 2 x 10^5
       instead of 10^9 rounds/s (polish-c) */
    if (glFenceSync && glClientWaitSync && glDeleteSync) {
        if (G.frame_fence) {
            glClientWaitSync(G.frame_fence, GL_SYNC_FLUSH_COMMANDS_BIT, 250000000ull);   /* at most 0.25 s */
            glDeleteSync(G.frame_fence);
        }
        G.frame_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
}

void plat_set_vsync(bool on)
{
    G.vsync = on;
    if (G.inited && !G.hidden && G.swap_interval) G.swap_interval(on ? 1 : 0);
}

void plat_get_size(int *w, int *h)
{
    if (w) *w = G.width;
    if (h) *h = G.height;
}

float plat_dpi_scale(void) { return G.dpi_scale > 0.0f ? G.dpi_scale : 1.0f; }

void plat_set_title(const char *utf8)
{
    if (!G.hwnd) return;
    WCHAR *w = utf8_to_wide_alloc(utf8);
    if (!w) return;
    SetWindowTextW(G.hwnd, w);
    free(w);
}

void plat_toggle_fullscreen(void) { set_fullscreen(!G.fullscreen); }
bool plat_is_fullscreen(void) { return G.fullscreen; }
void plat_request_quit(void) { G.quit = true; }

void plat_hide_window(void)
{
    if (!G.hwnd || G.hidden) return;
    if (G.hwnd && GetCapture() == G.hwnd) ReleaseCapture();
    ShowWindow(G.hwnd, SW_HIDE);
}

uint64_t plat_memory_bytes(void)
{
    MEMORYSTATUSEX ms;
    memset(&ms, 0, sizeof ms);
    ms.dwLength = sizeof ms;
    return GlobalMemoryStatusEx(&ms) ? (uint64_t)ms.ullTotalPhys : 0u;
}

double plat_time(void)
{
    if (!G.qpc_freq.QuadPart) timer_init();                      /* used before plat_init (tests) */
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - G.qpc_start.QuadPart) / (double)G.qpc_freq.QuadPart;
}

const char *plat_gl_version_string(void) { return G.gl_info[0] ? G.gl_info : "OpenGL not initialised"; }

/* ================================================================================================ input === */
const plat_input *plat_input_state(void) { return &G.in; }

void plat_capture_mouse(bool relative)
{
    G.want_relative = relative;
    if (!G.inited || G.hidden) return;
    if (relative) {
        if (G.in.focused) relative_on();
    } else {
        relative_off();
    }
}

void plat_set_cursor(int kind)
{
    if (kind < 0 || kind > 4) kind = 0;
    if (kind == G.cursor_kind) return;
    G.cursor_kind = kind;
    if (!G.inited || G.hidden || G.cursor_hidden) return;
    POINT p;
    RECT cr;
    if (GetCursorPos(&p) && WindowFromPoint(p) == G.hwnd && ScreenToClient(G.hwnd, &p) &&
        GetClientRect(G.hwnd, &cr) && PtInRect(&cr, p))
        SetCursor(G.cursors[kind]);
}

/* ==================================================================================== clipboard, shell === */
static bool open_clipboard(void)
{
    for (int i = 0; i < 10; i++) {                               /* another process may hold it briefly */
        if (OpenClipboard(G.hwnd)) return true;
        Sleep(2);
    }
    return false;
}

bool plat_clipboard_get(char *utf8, size_t cap)
{
    if (!utf8 || cap == 0) return false;
    utf8[0] = 0;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !open_clipboard()) return false;
    bool ok = false;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const WCHAR *w = (const WCHAR *)GlobalLock(h);
        if (w) {
            size_t units = GlobalSize(h) / sizeof(WCHAR);        /* bound the scan: data may lack the NUL */
            size_t len = 0;
            while (len < units && w[len]) len++;
            wide_to_utf8(w, (int)(len < INT_MAX ? len : INT_MAX), utf8, cap);
            GlobalUnlock(h);
            ok = true;
        }
    }
    CloseClipboard();
    return ok;
}

void plat_clipboard_set(const char *utf8)
{
    if (!utf8) utf8 = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0) return;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (size_t)n * sizeof(WCHAR));
    if (!mem) return;
    WCHAR *w = (WCHAR *)GlobalLock(mem);
    if (!w) { GlobalFree(mem); return; }
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n);
    GlobalUnlock(mem);
    if (!open_clipboard()) { GlobalFree(mem); return; }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem); /* on success the system owns `mem` */
    CloseClipboard();
}

/* "Name\0*.ext\0...\0" (double-NUL terminated, UTF-8) to UTF-16; NULL for no filter or on failure. */
static WCHAR *filter_to_wide(const char *filter)
{
    if (!filter || !filter[0]) return NULL;
    size_t len = 0;
    while (filter[len] || filter[len + 1]) len++;
    len += 2;                                                    /* both terminating NULs */
    if (len > (size_t)INT_MAX) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, filter, (int)len, NULL, 0);
    if (n <= 0) return NULL;
    WCHAR *w = (WCHAR *)malloc((size_t)n * sizeof(WCHAR));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, filter, (int)len, w, n) <= 0) { free(w); return NULL; }
    return w;
}

static bool file_dialog(bool save, const char *title, const char *filter, const char *default_ext,
                        char *path, size_t cap)
{
    if (!path || cap == 0) return false;
    if (G.hidden) { path[0] = 0; return false; }                 /* scripted runs must not block */

    WCHAR *file = (WCHAR *)calloc(MAX_PATH_W, sizeof(WCHAR));
    if (!file) return false;
    if (memchr(path, 0, cap) && path[0]) utf8_to_wide_buf(path, file, MAX_PATH_W);   /* initial name (in/out) */
    WCHAR *wfilter = filter_to_wide(filter);
    WCHAR *wtitle = title ? utf8_to_wide_alloc(title) : NULL;
    WCHAR wext[32] = { 0 };
    if (default_ext) utf8_to_wide_buf(default_ext[0] == '.' ? default_ext + 1 : default_ext, wext, 32);

    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = G.inited ? G.hwnd : NULL;
    ofn.lpstrFilter = wfilter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH_W;
    ofn.lpstrTitle = wtitle;
    ofn.lpstrDefExt = wext[0] ? wext : NULL;
    ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY |
                (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);

    release_mouse_for_modal();
    BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    if (!ok && CommDlgExtendedError() == FNERR_INVALIDFILENAME) {   /* bad initial name: retry without it */
        file[0] = 0;
        ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    }
    bool result = false;
    path[0] = 0;
    if (ok && wide_utf8_size(file) <= cap) {                    /* a truncated path would be useless */
        wide_to_utf8(file, -1, path, cap);
        result = true;
    }
    free(file);
    free(wfilter);
    free(wtitle);
    return result;
}

bool plat_open_file_dialog(const char *title, const char *filter, char *path, size_t cap)
{
    return file_dialog(false, title, filter, NULL, path, cap);
}

bool plat_save_file_dialog(const char *title, const char *filter, const char *default_ext, char *path, size_t cap)
{
    return file_dialog(true, title, filter, default_ext, path, cap);
}

void plat_message_box(const char *title, const char *utf8_text)
{
    if (G.hidden) {
        fprintf(stderr, "[%s] %s\n", title ? title : "MGFE", utf8_text ? utf8_text : "");
        return;
    }
    WCHAR *wt = utf8_to_wide_alloc(title ? title : "MGFE");
    WCHAR *wm = utf8_to_wide_alloc(utf8_text);
    release_mouse_for_modal();
    MessageBoxW(G.inited ? G.hwnd : NULL, wm ? wm : L"", wt ? wt : L"MGFE", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
    free(wt);
    free(wm);
}

void plat_open_url(const char *url)
{
    if (!url || G.hidden) return;
    if (_strnicmp(url, "http://", 7) != 0 && _strnicmp(url, "https://", 8) != 0 && _strnicmp(url, "mailto:", 7) != 0) {
        plat_log("[platform] refusing to open a non-web URL: %.200s\n", url);
        return;
    }
    WCHAR *w = utf8_to_wide_alloc(url);
    if (!w) return;
    ShellExecuteW(G.inited ? G.hwnd : NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    free(w);
}

/* ================================================================================================ audio === */
/* One thread owns the device for as long as audio is wanted (leftovers pass). It opens the default device and keeps
 * AUDIO_BUFFERS buffers queued. When no device can be opened (none at start: USB speakers that did not come back
 * after a power cut) or the one in use goes away - waveOutWrite fails (MMSYSERR_NODRIVER, or an invalid handle after
 * the driver closed it: WOM_CLOSE), no buffer comes back for AUDIO_STALL_MS (longer with long buffers; a wake after
 * the system slept starts a new wait), or waveOutGetNumDevs() drops to 0 - it
 * closes what it holds and tries again every AUDIO_RETRY_MS. The main thread never waits for waveOutOpen (tens of ms)
 * or a dying driver: plat_audio_start only starts the thread, plat_audio_state reads atomics, plat_audio_stop wakes and
 * joins it. Only this thread touches the HWAVEOUT, and audio_close forgets every handle it closes, so none is closed
 * twice or left open. Volume and mute live in the synth, so they survive a reconnect.
 *
 * Test hook, through the same code paths as a real failure: MGFE_AUDIO_SIM="nodevice:S" (every open fails as with no
 * device during the first S seconds), "lose:T[:S]" (T seconds after the first open the device is lost as if waveOutWrite
 * had failed, then no device for S more seconds), "unclean" (the first close is treated as one the driver refused: its
 * buffers and headers are left, the next open allocates new ones); several separated by ','. plat_audio_simulate does
 * the same at run time (script commands: audio lose / audio nodevice S / audio reset). */
#define AUDIO_BUFFERS  4
#define AUDIO_RETRY_MS 2000u
#define AUDIO_STALL_MS 2000u             /* at least: 2 x the queued audio for long buffers (audio_thread) */

typedef struct {
    /* the audio thread's own */
    HWAVEOUT        wo;
    WAVEHDR        *hdr;                 /* AUDIO_BUFFERS headers at the start of mem: allocated per open with the
                                            buffers and left to the driver with them (leftovers review) */
    unsigned char  *mem;                 /* the headers, then AUDIO_BUFFERS buffers of the open device */
    float          *scratch;             /* fill target when the device takes 16-bit PCM */
    bool            pcm16;
    /* set by plat_audio_start, fixed while the thread runs */
    HANDLE          wake;                /* auto-reset: the device's CALLBACK_EVENT, stop and simulation requests */
    HANDLE          thread;
    uint32_t        frames, rate;
    plat_audio_fill fill;
    void           *user;
    double          sim_lose_at, sim_lose_for;   /* MGFE_AUDIO_SIM lose:T:S (seconds after the first open) */
    bool            abandoned;           /* plat_audio_stop timed out: the thread is left alone */
    /* shared (Interlocked*) */
    volatile LONG   stop;
    volatile LONG   state;               /* PLAT_AUDIO_OFF / _WAITING / _PLAYING */
    volatile LONG   opens;               /* devices opened since plat_audio_start */
    volatile LONG   last_error;          /* PLAT_AUDIO_ERR_* of the last failure, 0 = none yet */
    volatile LONG   leaks;               /* closes the driver refused: their buffers are left to it */
    volatile LONG   sim_lose;            /* plat_audio_simulate: the device is lost at the next refill */
    volatile LONG   sim_unclean;         /* MGFE_AUDIO_SIM "unclean": the next close counts as refused by the driver */
    volatile LONG   retry_now;           /* plat_audio_simulate(RESET): try to open at once */
    volatile LONG64 sim_nodev_until;     /* GetTickCount64 ms: every open fails as with no device until then */
} plat_audio;

static plat_audio A;

static const char *audio_err_text(int e)
{
    switch (e) {
    case PLAT_AUDIO_ERR_NODEVICE: return "no audio device";
    case PLAT_AUDIO_ERR_OPEN: return "the device refused 32-bit float and 16-bit PCM";
    case PLAT_AUDIO_ERR_NOMEM: return "out of memory";
    case PLAT_AUDIO_ERR_WRITE: return "preparing the buffers failed";
    case PLAT_AUDIO_ERR_LOST: return "the device was lost";
    default: return "audio error";
    }
}

/* Fill one buffer from the callback and queue it. Runs on the audio thread. */
static MMRESULT audio_submit(int i)
{
    WAVEHDR *h = &A.hdr[i];
    size_t samples = (size_t)A.frames * 2;
    float *dst = A.pcm16 ? A.scratch : (float *)h->lpData;
    memset(dst, 0, samples * sizeof(float));
    A.fill(A.user, dst, A.frames);
    if (A.pcm16) {
        int16_t *out = (int16_t *)h->lpData;
        for (size_t k = 0; k < samples; k++) {
            float v = dst[k];
            if (!(v == v)) v = 0.0f;                             /* NaN */
            if (v > 1.0f) v = 1.0f;
            if (v < -1.0f) v = -1.0f;
            out[k] = (int16_t)lrintf(v * 32767.0f);
        }
    } else {
        for (size_t k = 0; k < samples; k++) {
            float v = dst[k];
            if (!(v == v)) v = 0.0f;
            dst[k] = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
        }
    }
    h->dwFlags &= ~(DWORD)WHDR_DONE;
    return waveOutWrite(A.wo, h, sizeof *h);
}

/* Close the open device, if any, and free its buffers. A driver that does not let go cleanly (a removed device) may
 * still own the buffers and their WAVEHDRs, so both are left to it then (counted in A.leaks) and the next open
 * allocates new ones (leftovers review: the headers were a static array, reused by the next open while the old
 * driver could still mark them done); the handle is forgotten either way. The 16-bit scratch is only ever this
 * thread's, so it is always freed. */
static void audio_close(void)
{
    bool clean = true;
    if (A.wo) {
        waveOutReset(A.wo);                                      /* returns every queued buffer */
        for (int i = 0; A.hdr && i < AUDIO_BUFFERS; i++)
            if ((A.hdr[i].dwFlags & WHDR_PREPARED) &&
                waveOutUnprepareHeader(A.wo, &A.hdr[i], sizeof A.hdr[i]) != MMSYSERR_NOERROR)
                clean = false;
        if (waveOutClose(A.wo) != MMSYSERR_NOERROR) clean = false;
        A.wo = NULL;
    }
    if (A.mem && InterlockedExchange(&A.sim_unclean, 0)) clean = false;   /* test hook: MGFE_AUDIO_SIM=unclean */
    if (clean) {
        free(A.mem);
    } else if (A.mem) {
        InterlockedIncrement(&A.leaks);
        plat_log("[platform] audio: the driver did not release the device cleanly; its buffers and headers are left to it\n");
    }
    free(A.scratch);
    A.mem = NULL;
    A.hdr = NULL;
    A.scratch = NULL;
    A.pcm16 = false;
}

/* Open the default device and prepare its buffers: 0, or a PLAT_AUDIO_ERR_* with nothing left open. */
static int audio_open(void)
{
    WAVEFORMATEX wf;
    MMRESULT r;
    char force[8];
    DWORD fn;
    bool force_pcm;
    size_t bytes;
    A.pcm16 = false;
    if ((LONG64)GetTickCount64() < InterlockedCompareExchange64(&A.sim_nodev_until, 0, 0) || waveOutGetNumDevs() == 0)
        return PLAT_AUDIO_ERR_NODEVICE;
    memset(&wf, 0, sizeof wf);
    wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels = 2;
    wf.nSamplesPerSec = A.rate;
    wf.wBitsPerSample = 32;
    wf.nBlockAlign = (WORD)(wf.nChannels * wf.wBitsPerSample / 8);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
    fn = GetEnvironmentVariableA("MGFE_AUDIO_FORCE_PCM16", force, sizeof force);   /* =1: test the fallback */
    force_pcm = fn > 0 && fn < sizeof force && force[0] != '0';
    r = force_pcm ? WAVERR_BADFORMAT : waveOutOpen(&A.wo, WAVE_MAPPER, &wf, (DWORD_PTR)A.wake, 0, CALLBACK_EVENT);
    if (r != MMSYSERR_NOERROR) {                                 /* float refused: 16-bit PCM */
        A.wo = NULL;
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = (WORD)(wf.nChannels * wf.wBitsPerSample / 8);
        wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
        r = waveOutOpen(&A.wo, WAVE_MAPPER, &wf, (DWORD_PTR)A.wake, 0, CALLBACK_EVENT);
        if (r != MMSYSERR_NOERROR) {
            A.wo = NULL;
            return (r == MMSYSERR_BADDEVICEID || r == MMSYSERR_NODRIVER) ? PLAT_AUDIO_ERR_NODEVICE : PLAT_AUDIO_ERR_OPEN;
        }
        A.pcm16 = true;
    }
    bytes = (size_t)A.frames * wf.nBlockAlign;
    {
        /* one block per open: the headers (zeroed), then the buffers 16-byte aligned */
        const size_t hb = (sizeof(WAVEHDR) * AUDIO_BUFFERS + 15u) & ~(size_t)15u;
        A.mem = (unsigned char *)calloc(1, hb + bytes * AUDIO_BUFFERS);
        if (A.mem) A.hdr = (WAVEHDR *)A.mem;
        if (A.pcm16) A.scratch = (float *)malloc((size_t)A.frames * 2 * sizeof(float));
        if (!A.mem || (A.pcm16 && !A.scratch)) {
            audio_close();
            return PLAT_AUDIO_ERR_NOMEM;
        }
        for (int i = 0; i < AUDIO_BUFFERS; i++) A.hdr[i].lpData = (LPSTR)(A.mem + hb + (size_t)i * bytes);
    }
    for (int i = 0; i < AUDIO_BUFFERS; i++) {
        A.hdr[i].dwBufferLength = (DWORD)bytes;
        if (waveOutPrepareHeader(A.wo, &A.hdr[i], sizeof A.hdr[i]) != MMSYSERR_NOERROR) {
            audio_close();
            return PLAT_AUDIO_ERR_WRITE;
        }
    }
    return 0;
}

static void audio_set_state(LONG state, LONG err)
{
    InterlockedExchange(&A.last_error, err);
    InterlockedExchange(&A.state, state);
}

static bool audio_stopping(void) { return InterlockedCompareExchange(&A.stop, 0, 0) != 0; }

static unsigned __stdcall audio_thread(void *arg)
{
    ULONGLONG next_try = 0, last_back = 0, next_count = 0, lose_at = 0;
    /* a device that returns no buffer for this long is lost: 2 s, or twice the audio queued with long buffers (four
       buffers of 65,536 frames at 8 kHz last 33 s; leftovers review) */
    const ULONGLONG queued_ms = (ULONGLONG)AUDIO_BUFFERS * A.frames * 1000u / (A.rate ? A.rate : 1u);
    const ULONGLONG stall_ms = 2u * queued_ms > AUDIO_STALL_MS ? 2u * queued_ms : AUDIO_STALL_MS;
    HANDLE mmcss = NULL;
    HMODULE avrt;
    PFN_AvRevertMmThreadCharacteristics av_revert = NULL;
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    avrt = LoadLibraryW(L"avrt.dll");                            /* optional: Multimedia Class Scheduler */
    if (avrt) {
        PFN_AvSetMmThreadCharacteristicsW av_set =
            (PFN_AvSetMmThreadCharacteristicsW)(generic_fn)GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW");
        av_revert = (PFN_AvRevertMmThreadCharacteristics)(generic_fn)GetProcAddress(avrt, "AvRevertMmThreadCharacteristics");
        DWORD task = 0;
        if (av_set) mmcss = av_set(L"Audio", &task);
    }

    while (!audio_stopping()) {
        ULONGLONG now = GetTickCount64();
        MMRESULT bad = MMSYSERR_NOERROR;
        const char *why = "device lost";
        if (InterlockedExchange(&A.retry_now, 0)) next_try = now;
        if (!A.wo) {
            /* no device: try now, then every AUDIO_RETRY_MS (a stop or simulation request ends the wait at once) */
            InterlockedExchange(&A.sim_lose, 0);                 /* "lose" means nothing without a device */
            if (now >= next_try) {
                const int rc = audio_open();
                if (rc == 0) {
                    const LONG n = InterlockedIncrement(&A.opens);
                    audio_set_state(PLAT_AUDIO_PLAYING, 0);
                    if (n == 1 && A.sim_lose_at > 0.0) lose_at = now + (ULONGLONG)(A.sim_lose_at * 1000.0);
                    if (n > 1) plat_log("[platform] audio: a device is open again (open %ld)\n", (long)n);
                    last_back = now;
                    next_count = now + 1000u;
                    for (int i = 0; i < AUDIO_BUFFERS && bad == MMSYSERR_NOERROR && !audio_stopping(); i++) bad = audio_submit(i);
                    if (bad != MMSYSERR_NOERROR) why = "waveOutWrite failed";
                } else {
                    if (InterlockedCompareExchange(&A.last_error, 0, 0) != rc)
                        plat_log("[platform] audio: %s; trying again every %u s\n", audio_err_text(rc), AUDIO_RETRY_MS / 1000u);
                    audio_set_state(PLAT_AUDIO_WAITING, rc);
                    next_try = now + AUDIO_RETRY_MS;
                }
            }
            if (!A.wo) {
                const ULONGLONG t = GetTickCount64();
                WaitForSingleObject(A.wake, next_try > t ? (DWORD)(next_try - t) : 0u);
                continue;
            }
        } else {
            /* playing: refill the buffers the device has returned */
            const ULONGLONG before = GetTickCount64();
            WaitForSingleObject(A.wake, 100);
            if (audio_stopping()) break;
            now = GetTickCount64();
            /* this thread did not run for over a second although it waited at most 0.1 s: the system slept (the tick
               count includes sleep and hibernation) or stalled. The device gets a fresh stall window rather than being
               declared lost at its first wake (leftovers review) */
            if (now - before > 1000u) last_back = now;
            if (InterlockedExchange(&A.sim_lose, 0) || (lose_at && now >= lose_at)) {
                /* simulated loss: handled exactly like a waveOutWrite that failed with MMSYSERR_NODRIVER */
                if (lose_at && now >= lose_at && A.sim_lose_for > 0.0)
                    InterlockedExchange64(&A.sim_nodev_until, (LONG64)(now + (ULONGLONG)(A.sim_lose_for * 1000.0)));
                if (lose_at && now >= lose_at) lose_at = 0;
                bad = MMSYSERR_NODRIVER;
                why = "device lost (simulated: MGFE_AUDIO_SIM / plat_audio_simulate)";
            }
            for (int i = 0; i < AUDIO_BUFFERS && bad == MMSYSERR_NOERROR && !audio_stopping(); i++) {
                const DWORD flags = *(volatile DWORD *)&A.hdr[i].dwFlags;
                if (flags & WHDR_DONE) {
                    last_back = now;
                    bad = audio_submit(i);
                    if (bad != MMSYSERR_NOERROR) why = "waveOutWrite failed";
                }
            }
            if (bad == MMSYSERR_NOERROR && now - last_back > stall_ms) {
                bad = MMSYSERR_NODRIVER;
                why = "no buffer came back in time";
            }
            if (bad == MMSYSERR_NOERROR && now >= next_count) {
                next_count = now + 1000u;
                if (waveOutGetNumDevs() == 0) {
                    bad = MMSYSERR_NODRIVER;
                    why = "no audio device any more";
                }
            }
        }
        if (bad != MMSYSERR_NOERROR) {
            plat_log("[platform] audio: %s (MMRESULT %u); closed, opened again when a device is there\n", why, (unsigned)bad);
            audio_close();
            audio_set_state(PLAT_AUDIO_WAITING, PLAT_AUDIO_ERR_LOST);
            next_try = GetTickCount64() + AUDIO_RETRY_MS;
        }
    }
    audio_close();
    InterlockedExchange(&A.state, PLAT_AUDIO_OFF);
    if (mmcss && av_revert) av_revert(mmcss);
    if (avrt) FreeLibrary(avrt);
    return 0;
}

int plat_audio_start(uint32_t sample_rate, uint32_t frames_per_buffer, plat_audio_fill fill, void *user)
{
    char sim[96];
    DWORD sn;
    if (!fill || sample_rate < 8000 || sample_rate > 384000) return PLAT_AUDIO_ERR_ARG;
    if (frames_per_buffer == 0) frames_per_buffer = 1024;
    if (frames_per_buffer < 64) frames_per_buffer = 64;
    if (frames_per_buffer > 65536) frames_per_buffer = 65536;
    if (!plat_audio_stop()) return PLAT_AUDIO_ERR_THREAD;       /* an earlier thread is stuck in its driver */

    memset(&A, 0, sizeof A);
    A.frames = frames_per_buffer;
    A.rate = sample_rate;
    A.fill = fill;
    A.user = user;
    sn = GetEnvironmentVariableA("MGFE_AUDIO_SIM", sim, sizeof sim);
    if (sn > 0 && sn < sizeof sim) {
        char *ctx = NULL, *tok;
        plat_log("[platform] audio: MGFE_AUDIO_SIM=%s\n", sim);
        for (tok = strtok_s(sim, ", ;", &ctx); tok; tok = strtok_s(NULL, ", ;", &ctx)) {
            double a = 0.0, b = 0.0;
            if (sscanf(tok, "nodevice:%lf", &a) == 1 && a > 0.0 && a <= 86400.0)
                A.sim_nodev_until = (LONG64)(GetTickCount64() + (ULONGLONG)(a * 1000.0));
            else if (sscanf(tok, "lose:%lf:%lf", &a, &b) >= 1 && a > 0.0 && a <= 86400.0) {
                A.sim_lose_at = a;
                A.sim_lose_for = b > 0.0 && b <= 86400.0 ? b : 0.0;
            } else if (_stricmp(tok, "unclean") == 0) {
                A.sim_unclean = 1;                               /* the first close is treated as refused */
            } else {
                plat_log("[platform] audio: MGFE_AUDIO_SIM: ignoring \"%s\" (nodevice:S, lose:T[:S], unclean)\n", tok);
            }
        }
    }
    A.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!A.wake) return PLAT_AUDIO_ERR_NOMEM;
    A.state = PLAT_AUDIO_WAITING;                                /* last_error 0: opening, nothing failed yet */
    A.thread = (HANDLE)_beginthreadex(NULL, 0, audio_thread, NULL, 0, NULL);
    if (!A.thread) {
        CloseHandle(A.wake);
        memset(&A, 0, sizeof A);
        return PLAT_AUDIO_ERR_THREAD;
    }
    return 0;
}

bool plat_audio_stop(void)
{
    if (A.abandoned) return false;
    if (!A.thread) return true;
    InterlockedExchange(&A.stop, 1);
    SetEvent(A.wake);
    if (WaitForSingleObject(A.thread, 5000) != WAIT_OBJECT_0) {
        /* stuck in a dying driver (waveOutReset / waveOutClose): leave it alone - it checks the stop flag before every
           fill, so it never calls back into the caller's (soon freed) state; the caller keeps that state alive */
        A.abandoned = true;
        plat_log("[platform] audio: the audio thread did not stop within 5 s; it is left alone\n");
        return false;
    }
    CloseHandle(A.thread);
    CloseHandle(A.wake);
    memset(&A, 0, sizeof A);
    return true;
}

bool plat_audio_running(void)
{
    return A.thread != NULL && InterlockedCompareExchange(&A.state, 0, 0) == PLAT_AUDIO_PLAYING;
}

int plat_audio_state(uint32_t *opens, int *last_error)
{
    if (opens) *opens = (uint32_t)InterlockedCompareExchange(&A.opens, 0, 0);
    if (last_error) *last_error = (int)InterlockedCompareExchange(&A.last_error, 0, 0);
    return A.thread ? (int)InterlockedCompareExchange(&A.state, 0, 0) : PLAT_AUDIO_OFF;
}

void plat_audio_simulate(int what, double seconds)
{
    const ULONGLONG now = GetTickCount64();
    if (!(seconds >= 0.0) || seconds > 86400.0) seconds = 0.0;
    switch (what) {
    case PLAT_AUDIO_SIM_LOSE:                                    /* the device is lost now (+ no device for a while) */
        if (seconds > 0.0) InterlockedExchange64(&A.sim_nodev_until, (LONG64)(now + (ULONGLONG)(seconds * 1000.0)));
        InterlockedExchange(&A.sim_lose, 1);
        break;
    case PLAT_AUDIO_SIM_NODEVICE:                                /* unplugged for `seconds` */
        InterlockedExchange64(&A.sim_nodev_until, (LONG64)(now + (ULONGLONG)(seconds * 1000.0)));
        InterlockedExchange(&A.sim_lose, 1);
        break;
    default:                                                     /* the simulation ends; retry at once */
        InterlockedExchange64(&A.sim_nodev_until, 0);
        InterlockedExchange(&A.sim_lose, 0);
        InterlockedExchange(&A.retry_now, 1);
        break;
    }
    if (A.thread && A.wake) SetEvent(A.wake);
}
