/* main.c - entry point of the Multi-Galois Field Explorer (bin\mgfe.exe): command line, start-up of every
 * subsystem, the frame loop (app_frame in app_core.c) and a clean shutdown in reverse order. Owner: app-core.
 *
 *   mgfe.exe [--text "..."] [--enc auto|ascii|utf8|utf16|numbers|hex|...] [--n len|2..16] [--map direct|spread|pack|auto]
 *            [--rule inv|strict|frob|invfrob] [--letters mod26|a1|runes] [--numfmt dec|hex|poly]
 *            [--layout clusters|wheel] [--fullscreen] [--width W --height H]
 *   mgfe.exe --hidden --script "<commands>" [--width W --height H] [--audio]       (docs/APP.md section 4)
 *
 * --hidden    offscreen: the window is never shown (default size 1920x1080), no audio unless --audio
 * --script    ';'-separated commands, or @file (app_script.c); stdout/stderr go to the console that started us
 * --text/--enc/--n/--map/--rule preset the title screen (the string is exploded with Enter / Explode); the defaults are
 *             enc auto (numbers for digits and separators, else UTF-8 bytes), n len (the row length), map direct,
 *             rule inv.
 * --letters   how stream values become letters (SPEC 7.1): mod26 (default), a1 (= mod26-a1: 0 is '.', 1 is A),
 *             runes (= runes29: value mod 29 as a Gematria Primus rune, written in Latin letters).
 * --numfmt    the number format of every math value: dec (default), hex, poly (Settings and the Planet tab switch it).
 * --layout    the galaxy layout of the universe: clusters (default) or wheel (SPEC 10; L switches it at run time).
 * Options also accept --name=value. Exit code: 0 normally (and after a script 'quit'), 1 when start-up failed,
 * 2 for a bad command line, 3 when a hidden script ended without 'quit'. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"

typedef struct {
    bool hidden, fullscreen, audio;
    int  width, height;
    const char *text, *script;
    const char *opt_key[8], *opt_val[8];   /* enc / n / map / rule / letters / layout / numfmt, applied in order */
    int  nopt;
} options;

static app g_app;                          /* large (input buffer, universe, plat_input): not on the stack */

/* ---- console: a GUI-subsystem process has no stdout/stderr unless they were redirected; attach to the console
 *      of the parent (cmd / PowerShell) so scripted runs print their log there ---- */
static bool handle_ok(DWORD which)
{
    HANDLE h = GetStdHandle(which);
    return h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
}

static void attach_console(void)
{
    bool out_ok = handle_ok(STD_OUTPUT_HANDLE), err_ok = handle_ok(STD_ERROR_HANDLE);
    if (out_ok && err_ok) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    if (!out_ok) (void)freopen("CONOUT$", "w", stdout);
    if (!err_ok) (void)freopen("CONOUT$", "w", stderr);
}

/* ---- UTF-8 argv from the wide command line (the input string may be any Unicode text, e.g. runes) ---- */
static char **utf8_argv(int *argc_out)
{
    int argc = 0;
    LPWSTR *wv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wv) return NULL;
    char **av = (char **)calloc((size_t)argc + 1u, sizeof(char *));
    if (!av) { LocalFree(wv); return NULL; }
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, NULL, 0, NULL, NULL);
        av[i] = (char *)malloc(n > 0 ? (size_t)n : 1u);
        if (!av[i]) continue;
        if (n <= 0 || !WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, av[i], n, NULL, NULL)) av[i][0] = '\0';
    }
    LocalFree(wv);
    *argc_out = argc;
    return av;
}

static void free_argv(char **av, int argc)
{
    if (!av) return;
    for (int i = 0; i < argc; i++) free(av[i]);
    free(av);
}

static void usage(const char *msg)
{
    char buf[1400];
    snprintf(buf, sizeof buf,
             "%s%s"
             "usage: mgfe.exe [--text \"...\"] [--enc auto|ascii|utf8|utf16|numbers|hex|a1z26|a0z25|pythagorean|chaldean|runes]\n"
             "                [--n len|2..16] [--map direct|spread|pack|auto] [--rule inv|strict|frob|invfrob]\n"
             "                [--letters mod26|a1|runes] [--numfmt dec|hex|poly] [--layout clusters|wheel]\n"
             "                [--fullscreen] [--width W --height H]\n"
             "                (defaults: --enc auto, --n len, --map direct, --rule inv, --letters mod26, --numfmt dec,\n"
             "                 --layout clusters)\n"
             "       mgfe.exe --hidden --script \"text E8 B5 FC C2;enc hex;explode;frames 120;shot u.png;quit\"\n"
             "                (--script @file reads the commands from a file; --audio plays music in hidden mode)\n",
             msg ? msg : "", msg ? "\n\n" : "");
    fputs(buf, stderr);
    fflush(stderr);
    if (!handle_ok(STD_ERROR_HANDLE)) MessageBoxA(NULL, buf, "Multi-Galois Field Explorer", MB_OK | MB_ICONINFORMATION);
}

/* returns 0, or 2 for a bad command line (message printed) */
static int parse_args(int argc, char **argv, options *o)
{
    memset(o, 0, sizeof *o);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        char key[64];
        const char *val = NULL;
        if (a[0] != '-' || a[1] != '-') { char m[256]; snprintf(m, sizeof m, "unexpected argument \"%s\"", a); usage(m); return 2; }
        const char *eq = strchr(a, '=');
        size_t kl = eq ? (size_t)(eq - a) : strlen(a);
        if (kl >= sizeof key) kl = sizeof key - 1;
        memcpy(key, a, kl);
        key[kl] = '\0';
        if (eq) val = eq + 1;
        bool flag = !strcmp(key, "--hidden") || !strcmp(key, "--fullscreen") || !strcmp(key, "--audio") ||
                    !strcmp(key, "--help") || !strcmp(key, "--h");
        if (!flag && !val) {
            if (i + 1 >= argc) { char m[128]; snprintf(m, sizeof m, "%s needs a value", key); usage(m); return 2; }
            val = argv[++i];
        }
        if (!strcmp(key, "--hidden")) o->hidden = true;
        else if (!strcmp(key, "--fullscreen")) o->fullscreen = true;
        else if (!strcmp(key, "--audio")) o->audio = true;
        else if (!strcmp(key, "--help") || !strcmp(key, "--h")) { usage(NULL); return 2; }
        else if (!strcmp(key, "--text")) o->text = val;
        else if (!strcmp(key, "--script")) o->script = val;
        else if (!strcmp(key, "--width")) o->width = atoi(val);
        else if (!strcmp(key, "--height")) o->height = atoi(val);
        else if (!strcmp(key, "--enc") || !strcmp(key, "--n") || !strcmp(key, "--map") || !strcmp(key, "--rule") ||
                 !strcmp(key, "--letters") || !strcmp(key, "--layout") || !strcmp(key, "--numfmt")) {
            static const char *const names[] = { "enc", "n", "map", "rule", "letters", "layout", "numfmt" };
            for (size_t k = 0; k < sizeof names / sizeof names[0]; k++)
                if (!strcmp(key + 2, names[k]) && o->nopt < 8) {
                    o->opt_key[o->nopt] = names[k];
                    o->opt_val[o->nopt] = val;
                    o->nopt++;
                }
        } else {
            char m[256];
            snprintf(m, sizeof m, "unknown option %s", key);
            usage(m);
            return 2;
        }
    }
    if (o->width < 0 || o->height < 0 || o->width > 16384 || o->height > 16384) { usage("bad --width / --height"); return 2; }
    return 0;
}

/* the audio thread's fill callback; every device opened (plat_audio_state counts the opens) makes the synth fade in
   afresh and drop the UI events queued while nothing played - a device that appears late, or again after a gap, would
   otherwise start mid-phrase with a burst of stale bells (leftovers) */
static void audio_fill(void *user, float *out, uint32_t frames)
{
    static uint32_t seen;                                     /* audio thread only */
    uint32_t opens = 0;
    (void)plat_audio_state(&opens, NULL);
    if (opens != seen) {
        synth_restart((synth *)user);
        seen = opens;
    }
    synth_render((synth *)user, out, frames);
}

static void shutdown_all(app *A)
{
    /* the window goes first: universe_destroy below cancels and waits for the jobs, and a job that is slow to see its
       cancel (a sampled listing of a huge field) must not leave a frozen "Not Responding" window on screen */
    plat_hide_window();
    if (A->have_universe) universe_cancel(&A->U, UINT32_MAX);  /* every job starts stopping while the rest shuts down */
    /* joins the audio thread (it closes the device, also while it waits for one) before the synth goes; a thread stuck
       in a dying driver for 5 s is left alone, and so is the synth it may still read (the process is exiting) */
    if (A->audio_ok) {
        const double t0 = plat_time();
        const int st = plat_audio_state(NULL, NULL);
        const bool ok = plat_audio_stop();
        if (A->hidden || A->script)
            printf("[mgfe] audio thread %s in %.1f ms (it was %s)\n", ok ? "stopped" : "NOT stopped", 1000.0 * (plat_time() - t0),
                   st == PLAT_AUDIO_PLAYING ? "playing" : st == PLAT_AUDIO_WAITING ? "waiting for a device" : "off");
        if (!ok) A->S = NULL;
    }
    A->audio_ok = false;
    app_script_destroy(A);
    app_core_destroy(A);                                      /* universe_destroy: cancels and waits for jobs */
    if (A->R) render_destroy(A->R);
    A->R = NULL;
    if (A->ui) ui_destroy(A->ui);
    A->ui = NULL;
    if (A->S) synth_destroy(A->S);
    A->S = NULL;
    if (A->D) dict_free(A->D);
    A->D = NULL;
    if (A->pool) gfx_pool_destroy(A->pool);
    A->pool = NULL;
    gpu_unload();
    plat_shutdown();
}

static int run(int argc, char **argv)
{
    options o;
    int rc = parse_args(argc, argv, &o);
    if (rc) return rc;
    if (o.script || o.hidden) attach_console();
    if (o.script || o.hidden) { setvbuf(stdout, NULL, _IOLBF, 4096); }

    app *A = &g_app;
    memset(A, 0, sizeof *A);
    A->hidden = o.hidden;
    universe_settings_default(&A->set);
    for (int i = 0; i < o.nopt; i++) {
        int r = app_set_option(&A->set, o.opt_key[i], o.opt_val[i]);
        if (r != 0) {
            char m[256];
            snprintf(m, sizeof m, "bad value \"%s\" for --%s", o.opt_val[i], o.opt_key[i]);
            usage(m);
            return 2;
        }
    }
    if (o.text) snprintf(A->input, sizeof A->input, "%s", o.text);

    /* ---- window + GL 4.6 core (vsync; hidden for offscreen runs) ---- */
    plat_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.title = "Multi-Galois Field Explorer";
    cfg.width = o.width;
    cfg.height = o.height;
    if (o.hidden && cfg.width <= 0) cfg.width = 1920;
    if (o.hidden && cfg.height <= 0) cfg.height = 1080;
    cfg.hidden = o.hidden;
    cfg.fullscreen = o.fullscreen && !o.hidden;
    cfg.vsync = true;
    cfg.gl_major = 4;
    cfg.gl_minor = 6;
    cfg.msaa = 0;
    rc = plat_init(&cfg);
    if (rc != 0) {
        char m[512];
        snprintf(m, sizeof m, "Could not create the OpenGL 4.5+ window (error %d):\n%s", rc, plat_gl_version_string());
        fprintf(stderr, "[mgfe] %s\n", m);
        if (!o.hidden) MessageBoxA(NULL, m, "Multi-Galois Field Explorer", MB_OK | MB_ICONERROR);
        return 1;
    }
    A->dpi = plat_dpi_scale();
    A->ui = ui_create(A->dpi);
    A->R = A->ui ? render_create() : NULL;
    if (!A->ui || !A->R) {
        char m[512];
        snprintf(m, sizeof m, "The %s could not be initialised.\nOpenGL: %s", A->ui ? "renderer (OpenGL 4.5 required)" : "user interface",
                 plat_gl_version_string());
        plat_message_box("Multi-Galois Field Explorer", m);
        shutdown_all(A);
        return 1;
    }

    /* ---- worker threads, dictionary, GPU backend ---- */
    A->pool = gfx_pool_create(0);
    if (!A->pool) {
        plat_message_box("Multi-Galois Field Explorer", "Could not start the worker threads.");
        shutdown_all(A);
        return 1;
    }
    {
        char data[1024];
        const char *dir = gfx_exe_dir();
        snprintf(data, sizeof data, "%sdata", dir ? dir : "");
        A->D = dict_new();
        if (A->D) {
            int n = dict_load_default(A->D, data);           /* a missing list is tolerated (words of the other stay) */
            if (n < 0) fprintf(stderr, "[mgfe] word lists in %s: %s (continuing with %u words)\n", data, gfx_err_str(n),
                               dict_size(A->D, -1));
            if (dict_size(A->D, -1) == 0 || dict_build(A->D) != GFX_OK) {
                if (dict_size(A->D, -1)) fprintf(stderr, "[mgfe] the dictionary could not be built - no word search\n");
                dict_free(A->D);
                A->D = NULL;
            }
        }
        A->dict_words_en = A->D ? dict_size(A->D, LANG_EN) : 0;
        A->dict_words_de = A->D ? dict_size(A->D, LANG_DE) : 0;
    }
    A->gpu_ok = gpu_load(NULL, &A->gpu) == GFX_OK;

    /* ---- music (not in hidden mode unless --audio). The audio thread opens the device in the background and keeps
       retrying while there is none (USB speakers that come back later): audio_ok = the music is wanted and the thread
       runs; plat_audio_state says whether it plays (app_core.c shows the transitions, the Music button the state) ---- */
    A->S = synth_create(48000, 3301);
    if (A->S && (!o.hidden || o.audio)) {
        synth_set_volume(A->S, 0.8f);
        A->audio_ok = plat_audio_start(48000, 1024, audio_fill, A->S) == 0;
        if (!A->audio_ok) fprintf(stderr, "[mgfe] the audio thread could not start - the music is off\n");
    }

    /* ---- camera, view defaults, script ---- */
    camera_init(&A->cam);
    if (!app_core_create(A)) {
        plat_message_box("Multi-Galois Field Explorer", "Out of memory.");
        shutdown_all(A);
        return 1;
    }
    if (o.script || o.hidden) {
        printf("[mgfe] %s | %s | GPU: %s | dictionary %u EN + %u DE words | %d threads | dpi %.2f\n", MGFE_VERSION_STR,
               plat_gl_version_string(), A->gpu_ok ? A->gpu.name : (A->gpu.error[0] ? A->gpu.error : "none (CPU)"),
               A->dict_words_en, A->dict_words_de, (int)gfx_pool_threads(A->pool), A->dpi);
        fflush(stdout);
    }
    if (o.script && app_script_create(A, o.script) != GFX_OK) {
        fprintf(stderr, "[mgfe] the script could not be loaded\n");
        shutdown_all(A);
        return 2;
    }
    if (o.hidden && !o.script) fprintf(stderr, "[mgfe] --hidden without --script: nothing to do, exiting\n");

    /* ---- frame loop ---- */
    while (!A->quit && !(o.hidden && !o.script)) {
        if (!plat_pump()) break;
        app_frame(A);
        if (A->hidden && app_script_waiting(A)) gfx_sleep_ms(3);   /* leave the cores to the jobs */
    }
    int code = A->exit_code;
    shutdown_all(A);
    return code;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    (void)inst;
    (void)prev;
    (void)cmdline;
    (void)show;
    int argc = 0;
    char **argv = utf8_argv(&argc);
    if (!argv) return 1;
    int code = run(argc, argv);
    free_argv(argv, argc);
    return code;
}
