/* platform.h - window, OpenGL context, input, clipboard, dialogs, audio device. Win32 implementation in
 * platform_win32.c. Everything else in the app talks to the OS only through this header (and threads.h). */
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* ---- window + GL ---- */
typedef struct {
    const char *title;
    int width, height;       /* client size; 0 = 80% of the primary monitor */
    bool hidden;             /* offscreen mode: create the window but never show it (screenshots, tests) */
    bool fullscreen;
    bool vsync;
    int gl_major, gl_minor;  /* requested core profile, e.g. 4.6; falls back to 4.3 */
    int msaa;                /* samples for the default framebuffer, 0 = none */
} plat_config;

int    plat_init(const plat_config *cfg);   /* 0 on success; creates window + core GL context, loads GL (gl_load) */
void   plat_shutdown(void);
bool   plat_pump(void);                     /* process OS messages and update input; false when the app should quit */
void   plat_swap(void);
void   plat_set_vsync(bool on);
void   plat_get_size(int *w, int *h);       /* client size in pixels */
float  plat_dpi_scale(void);                /* 1.0 at 96 dpi */
void   plat_set_title(const char *utf8);
void   plat_toggle_fullscreen(void);
bool   plat_is_fullscreen(void);
void   plat_request_quit(void);
double plat_time(void);                     /* seconds since plat_init (monotonic) */
const char *plat_gl_version_string(void);   /* GL_VERSION + renderer, for the about box */

/* ---- input ---- (key codes are Windows virtual-key codes; the PK_* names cover what the app uses) */
enum {
    PK_BACKSPACE = 0x08, PK_TAB = 0x09, PK_ENTER = 0x0D, PK_SHIFT = 0x10, PK_CTRL = 0x11, PK_ALT = 0x12,
    PK_ESCAPE = 0x1B, PK_SPACE = 0x20, PK_PAGEUP = 0x21, PK_PAGEDOWN = 0x22, PK_END = 0x23, PK_HOME = 0x24,
    PK_LEFT = 0x25, PK_UP = 0x26, PK_RIGHT = 0x27, PK_DOWN = 0x28, PK_DELETE = 0x2E,
    PK_0 = 0x30, PK_A = 0x41, PK_C = 0x43, PK_D = 0x44, PK_E = 0x45, PK_F = 0x46, PK_H = 0x48, PK_L = 0x4C, PK_M = 0x4D,
    PK_N = 0x4E, PK_Q = 0x51, PK_R = 0x52, PK_S = 0x53, PK_V = 0x56, PK_W = 0x57, PK_X = 0x58, PK_Z = 0x5A,
    PK_F1 = 0x70, PK_F2 = 0x71, PK_F5 = 0x74, PK_F11 = 0x7A, PK_F12 = 0x7B
};
typedef struct {
    bool  down[256], pressed[256], released[256];  /* per virtual key; pressed/released are edge flags for this frame (auto-repeat sets pressed again) */
    int   mx, my;                  /* mouse position, client pixels, origin top-left */
    int   dx, dy;                  /* mouse motion this frame (raw, also valid while captured) */
    float wheel;                   /* wheel notches this frame (+ = away from user) */
    bool  mbtn[3], mpressed[3], mreleased[3];  /* left, right, middle */
    bool  mdouble[3];              /* double click this frame */
    uint32_t text[32];             /* Unicode code points typed this frame (WM_CHAR, surrogates combined) */
    int   ntext;
    bool  ctrl, shift, alt;
    bool  focused;
    bool  resized;                 /* window size changed this frame */
} plat_input;
const plat_input *plat_input_state(void);
void plat_capture_mouse(bool relative);   /* relative mode: cursor hidden and confined, dx/dy still reported */
void plat_set_cursor(int kind);            /* 0 arrow, 1 text beam, 2 hand, 3 move, 4 wait */

/* ---- clipboard, dialogs, shell ---- */
bool plat_clipboard_get(char *utf8, size_t cap);
void plat_clipboard_set(const char *utf8);
/* filter like "Word lists (*.txt;*.dic)\0*.txt;*.dic\0All files\0*.*\0" */
bool plat_open_file_dialog(const char *title, const char *filter, char *path, size_t cap);
bool plat_save_file_dialog(const char *title, const char *filter, const char *default_ext, char *path, size_t cap);
void plat_message_box(const char *title, const char *utf8_text);
void plat_open_url(const char *url);

/* ---- (label polish; additive) ---- */
void     plat_hide_window(void);            /* hide the window at once (shutdown: a slow job never leaves it frozen on screen) */
uint64_t plat_memory_bytes(void);           /* installed physical memory in bytes (0 if unknown) */

/* ---- audio: a stereo float stream pulled by a dedicated thread (waveOut) ----
 * plat_audio_start starts that thread and returns at once: 0, or a negative error (bad arguments, no thread). The thread
 * opens the default device; while none can be opened (none connected, or it went away while playing) it retries every
 * 2 s, so the music starts whenever a device appears. The fill callback runs on that thread. */
typedef void (*plat_audio_fill)(void *user, float *interleaved_stereo, uint32_t frames);
int  plat_audio_start(uint32_t sample_rate, uint32_t frames_per_buffer, plat_audio_fill fill, void *user);
bool plat_audio_stop(void);                 /* joins the thread (it closes the device); false: it did not stop within 5 s */
bool plat_audio_running(void);              /* a device is open and playing */
/* (leftovers) the device state: PLAT_AUDIO_OFF (not started or stopped), _WAITING (no device: retrying), _PLAYING.
 * opens (may be NULL): devices opened since plat_audio_start (a reconnect makes it 2, 3, ...); last_error (may be NULL):
 * the PLAT_AUDIO_ERR_* of the last failure, 0 for none (WAITING with 0: the first open is still under way) */
enum { PLAT_AUDIO_OFF = 0, PLAT_AUDIO_WAITING = 1, PLAT_AUDIO_PLAYING = 2 };
enum {
    PLAT_AUDIO_ERR_ARG      = -1,   /* bad sample rate / callback */
    PLAT_AUDIO_ERR_NODEVICE = -2,   /* no waveOut device */
    PLAT_AUDIO_ERR_OPEN     = -3,   /* the device refused both float and 16-bit PCM */
    PLAT_AUDIO_ERR_NOMEM    = -4,
    PLAT_AUDIO_ERR_THREAD   = -5,
    PLAT_AUDIO_ERR_WRITE    = -6,   /* preparing the buffers failed */
    PLAT_AUDIO_ERR_LOST     = -7    /* the device went away while playing */
};
int  plat_audio_state(uint32_t *opens, int *last_error);
/* test hook, through the code paths of a real failure (also MGFE_AUDIO_SIM, see platform_win32.c): LOSE = the device is
 * lost now (seconds > 0: and none can be opened for that long); NODEVICE = no device for `seconds` (a playing one is
 * lost now); RESET = the simulation ends and the thread retries at once */
enum { PLAT_AUDIO_SIM_RESET = 0, PLAT_AUDIO_SIM_LOSE = 1, PLAT_AUDIO_SIM_NODEVICE = 2 };
void plat_audio_simulate(int what, double seconds);

#endif
