/* app_script.c - scripted / offscreen mode (docs/APP.md section 4). Owner: app-core.
 *
 *   mgfe.exe --hidden --script "text E8 B5 FC C2;enc hex;explode;frames 120;shot u.png;quit"
 *   mgfe.exe --hidden --script @tour.txt          (commands from a file, one per line or ';'-separated; UTF-8, with or
 *                                                  without a byte order mark)
 *
 * Commands are separated by ';' or new lines; a line starting with '#' is a comment; double quotes keep ';' inside
 * an argument (text "a;b") but end at the end of their line (an unclosed quote is reported and its command - up to
 * the next ';' after the quote, or the end of the line - skipped; the commands after it still run).
 * One command runs per frame, after ui_end_frame (so 'shot' saves the frame just drawn:
 * scene + UI); 'wait' and 'frames' span frames. Errors go to stderr and the script continues; every command is
 * echoed to stdout. A script that ends with 'quit' exits with code 0; a hidden run whose script ends without
 * 'quit' exits with code 3 (it could never be closed otherwise).
 *
 *   text <string>                      set the input text (in explore mode: the row field's draft; no debounce)
 *   enc <auto|ascii|utf8|utf16|numbers|hex|a1z26|a0z25|pythagorean|chaldean|runes>   (aliases bytes, utf-8, utf-16, num)
 *   n <len|2..16>  map <direct|spread|pack|auto>  rule <inv|strict|frob|invfrob>      (defaults: auto, len, direct)
 *   explode                            create (or re-create) the universe (in the active galaxy layout) with the
 *                                      explosion; a text that cannot be applied (no symbols, only white space, a parse
 *                                      error) is refused: a script error, nothing changes
 *   row [<text>]                       (row editor) set the text when given, then apply it live exactly like Enter: no
 *                                      explosion, the place is kept (a galaxy that cannot hold it: back to the universe);
 *                                      logs what it did ("recomputing GF(97^2) x^2+5x+69", "up: ...", "heavy ...");
 *                                      without a universe it explodes one
 *   rowinfo                            print the applied row (encoding, symbols, n, largest), the fit, P_0, its structure,
 *                                      the note, the place and the draft
 *   vis <galaxy>                       whether the galaxy holds the applied row, and why not ("hidden (it holds ...)")
 *   numfmt <dec|hex|poly>              the number format of every math value (decimal by default)
 *   type <text>                        (test tooling) type the text one code point per frame (an ASCII letter or digit also
 *                                      presses its key); the script waits until it is typed
 *   extend                             (test tooling) what the empty state's Extend button does: rebuild with the smallest
 *                                      power of two above the row's largest number as the field range (added fields kept)
 *   show|hide seed / show|hide notes   the seed panel's body / its notes at the current level
 *   field <p> <k>                      add GF(p^k) (a field that cannot hold the row is added hidden: logged)
 *   galaxy <name or index>             open and fly to a galaxy ("GF(2^8)", "2^8", "256" is an index, "GF(256)");
 *                                      a heavy galaxy shows the estimate dialog: repeat the same 'galaxy' command
 *                                      to confirm it (after a row change it recomputes in place, no flight), or
 *                                      'key Escape' to cancel; a hidden galaxy is a script error (it cannot hold the row)
 *   solar <label or index>             open and fly to a solar system of the focused galaxy ("0x11B", "283",
 *                                      "x^3+2x+1", or the list index); waits for the listing if necessary
 *   planet <index>                     select and fly to a planet (chain index) of the open solar system
 *   tab <overview|streams|words|planet|math|export>
 *   wait                               until no job is running, no open is pending and no layout switch is being
 *                                      placed (max 120 s, then logged)
 *   frames <n>                         render n frames (hidden script runs advance the clock 1/60 s per frame)
 *   cam <x> <y> <z> <yaw> <pitch>      place the camera (world units, angles in DEGREES; yaw 0 looks along -Z)
 *   shot <path.png>                    save a screenshot of the last frame (scene + UI)
 *   quit                               exit (code 0)
 *   key <name>                         simulate a key press in the next frame: A..Z, 0..9, F1..F12, Escape, Enter,
 *                                      Backspace, Tab, Space, Home, End, PgUp, PgDn, Left/Right/Up/Down, Delete;
 *                                      with Ctrl+ / Shift+ / Alt+ prefixes (key Ctrl+F)
 *   select planet <i>                  select without flying (also: select solar <label>, select galaxy <name>)
 *   word <row|det|micro|0..2> <index>  select a word hit of the open solar system (Words tab, flies to it)
 *   log <text>                         print a line
 *   sleep <seconds>                    let real time pass (frames keep running; latency tests of jobs)
 *   size <w> <h>                       render size (hidden mode; a visible window is stretched)
 * Added by the leftovers pass:
 *   estimate <galaxy>                  print universe_estimate of a galaxy without opening it (the estimate dialog's
 *                                      numbers and text; measures the throughput first if it is not cached yet). The
 *                                      rate's source: small-job cost model, cost model (jobs running), measured now,
 *                                      measured earlier this session, or scaled from more chains; a GPU rate adds its
 *                                      chain count, the fixed cost of a call and "a lower bound" when the benchmark
 *                                      could not separate the two (the time then reads "up to")
 *   audio [status] | lose [s] | nodevice <s> | reset | mute | unmute | volume <0..100>
 *                                      the music device: print its state; simulate a device lost now (then none for s
 *                                      seconds) or "no device" for s seconds; end the simulation; mute and volume.
 *                                      The simulation goes through the code path of a real failure (platform_win32.c;
 *                                      MGFE_AUDIO_SIM=nodevice:S / lose:T[:S] / unclean does the same from the start).
 *                                      Hidden runs play music only with --audio.
 * Added by the integration pass (test tooling for every panel and dialog):
 *   search <query>                     open the search popup (Ctrl+F) with this query
 *   show|hide <help|search|settings|addfield|left|inspector|labels|orbits|filaments>
 *   helptab <controls|colours|concepts>  stream <row|det|micro>   (sub-tab of Streams and Words)
 *   set <heavy|sample|limit|cap|polycap|seed|shuffles|minword|maxq|device> <value>
 *                                      a setting of A->set (device/heavy/sample/limit apply to the next open,
 *                                      the others need 'explode')
 *   root                               walk the open (blocked or capped) chain back to its root
 *   click <x> <y> / dblclick <x> <y>   a left click at a pixel (picking, buttons)
 *   clickon|dblclickon <galaxy <name>|solar <label>|planet <i>>   a click where that object is on screen
 *   hover <x> <y> | hover off | hoveron <galaxy|solar|planet> <id>   hold the pointer there (hover card, picking)
 *   dump [all]                         print the numbers of the focused galaxy / solar system (compare with
 *                                      mgfe_cli galaxy / chain / words; 'all' lists every solar system)
 * Galaxy layout (SPEC 10; also hotkey L, Settings and --layout):
 *   layout <clusters|wheel>            switch the galaxy layout as the key L does (positions only; no job is touched;
 *                                      cached positions are swapped in at once, otherwise a pool task places the
 *                                      galaxies; once installed the camera flies to the new overview, or moves with the
 *                                      focused galaxy). The script waits until the switch is installed (or cancelled),
 *                                      so the next command sees the new positions; frames keep running meanwhile.
 *                                      'layout' alone prints the active one (and one being placed). The next 'explode'
 *                                      keeps it. 'key L' is the interactive path: the script does not wait.
 *   layoutcheck                        self-check of the active layout: over all galaxy pairs the minimum of distance
 *                                      minus the sum of radii, the pairs closer than the documented clearance,
 *                                      non-finite positions, the bounding radius, and the round trip to the other
 *                                      layout and back (bit-identical, with the time of both switches; they are placed
 *                                      on the main thread here); ends in PASS or FAIL
 *   layoutdump <path>                  (test tooling) every galaxy's index, p, k, position (%.17g) and radius
 *                                      (layoutcheck and layoutdump first wait for a switch being placed)
 *   framestat                          (test tooling) the real frame durations since the last 'framestat': count,
 *                                      longest (and its frame), mean, frames longer than 50 ms
 *   framelog <n>                       (test tooling) print the real duration of each of the next n frames
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include "app.h"
#include "app_panels_int.h"

typedef struct {
    int   no;            /* 1-based command number */
    char *verb;          /* lower case */
    char *arg;           /* trimmed, outer quotes removed */
} scmd;

struct app_script {
    char  *buf;
    scmd  *cmd;
    int    n, pc;
    int    frames_left;
    bool   waiting;
    double wait_t0;
    int    errors;
    bool   done;
    double t0;
    double sleep_until;  /* 'sleep <seconds>': real time (plat_time) until the next command, 0 = none */
    bool   wait_layout;  /* 'layout': until the switch is installed or dropped (since wait_layout_t0, real time) */
    double wait_layout_t0;
    bool   wait_type;    /* 'type': until every code point is typed */
};

/* ============================================================================================ helpers === */
static bool ieq(const char *a, const char *b)
{
    if (!a || !b) return false;
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    return *a == *b;
}

/* case-insensitive prefix followed by '+' or '-' (key modifiers) */
static bool modifier(const char *s, const char *name)
{
    size_t n = strlen(name);
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)s[i]) != name[i]) return false;
    return s[n] == '+' || s[n] == '-';
}

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    return s;
}

static bool parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) return false;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 0);
    if (!end || end == s || *trim(end) || v > 0xFFFFFFFFull) return false;
    *out = (uint32_t)v;
    return true;
}

static bool parse_double(const char *s, double *out)
{
    char *end = NULL;
    double v = strtod(s, &end);
    if (!end || end == s || !isfinite(v)) return false;
    *out = v;
    return true;
}

/* next whitespace-separated token of *p (modifies the string) */
static char *token(char **p)
{
    char *s = *p;
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) { *p = s; return NULL; }
    char *t = s;
    while (*s && !isspace((unsigned char)*s)) s++;
    if (*s) *s++ = '\0';
    *p = s;
    return t;
}

int app_set_option(universe_settings *set, const char *key, const char *value)
{
    if (!set || !key || !value) return -2;
    if (ieq(key, "enc")) {
        enc_kind k;
        /* every token and alias of the core (utf8 / bytes / utf-8, utf16, ascii, auto, numbers / num, hex, ...) */
        if (enc_from_name(value, &k)) { set->enc = k; return 0; }
        return -2;
    }
    if (ieq(key, "n")) {
        uint32_t n;
        if (ieq(value, "len") || ieq(value, "length")) { set->nmode = SIZE_STRING_LENGTH; return 0; }
        if (parse_u32(value, &n) && n >= 2 && n <= MAT_MAX_N) { set->nmode = SIZE_FIXED; set->fixed_n = n; return 0; }
        return -2;
    }
    if (ieq(key, "map")) {
        for (int m = 0; m <= (int)MAP_PACK; m++)
            if (ieq(value, map_name((map_kind)m))) { set->map = (map_kind)m; return 0; }
        return -2;
    }
    if (ieq(key, "rule")) {
        if (ieq(value, "inv") || ieq(value, "inverse")) set->rule = RULE_INV;
        else if (ieq(value, "strict") || ieq(value, "inverse-strict")) set->rule = RULE_INV_STRICT;
        else if (ieq(value, "frob") || ieq(value, "frobenius")) set->rule = RULE_FROB;
        else if (ieq(value, "invfrob") || ieq(value, "inverse-frobenius")) set->rule = RULE_INV_FROB;
        else return -2;
        return 0;
    }
    if (ieq(key, "letters")) {
        if (ieq(value, "mod26")) set->letters = LET_MOD26;
        else if (ieq(value, "a1") || ieq(value, "mod26-a1")) set->letters = LET_MOD26_A1;
        else if (ieq(value, "runes") || ieq(value, "runes29")) set->letters = LET_RUNES29;
        else return -2;
        return 0;
    }
    if (ieq(key, "layout")) {
        if (ieq(value, "clusters") || ieq(value, "cluster")) set->layout = LAYOUT_CLUSTERS;
        else if (ieq(value, "wheel") || ieq(value, "colour-wheel") || ieq(value, "color-wheel")) set->layout = LAYOUT_WHEEL;
        else return -2;
        return 0;
    }
    if (ieq(key, "numfmt")) {
        if (ieq(value, "dec") || ieq(value, "decimal")) set->numfmt = GFX_NUMFMT_DEC;
        else if (ieq(value, "hex")) set->numfmt = GFX_NUMFMT_HEX;
        else if (ieq(value, "poly") || ieq(value, "polynomial")) set->numfmt = GFX_NUMFMT_POLY;
        else return -2;
        return 0;
    }
    return -1;
}

static bool parse_key(const char *name, int *vk, bool *ctrl, bool *shift, bool *alt)
{
    static const struct { const char *n; int vk; } K[] = {
        { "esc", PK_ESCAPE }, { "escape", PK_ESCAPE }, { "enter", PK_ENTER }, { "return", PK_ENTER },
        { "backspace", PK_BACKSPACE }, { "bksp", PK_BACKSPACE }, { "tab", PK_TAB }, { "space", PK_SPACE },
        { "pgup", PK_PAGEUP }, { "pageup", PK_PAGEUP }, { "pgdn", PK_PAGEDOWN }, { "pagedown", PK_PAGEDOWN },
        { "home", PK_HOME }, { "end", PK_END }, { "left", PK_LEFT }, { "right", PK_RIGHT }, { "up", PK_UP },
        { "down", PK_DOWN }, { "delete", PK_DELETE }, { "del", PK_DELETE },
    };
    char buf[64];
    snprintf(buf, sizeof buf, "%s", name ? name : "");
    char *s = trim(buf);
    *ctrl = *shift = *alt = false;
    for (;;) {                                                /* modifiers: Ctrl+ Shift+ Alt+ (or '-') */
        if (modifier(s, "ctrl")) { *ctrl = true; s += 5; continue; }
        if (modifier(s, "shift")) { *shift = true; s += 6; continue; }
        if (modifier(s, "alt")) { *alt = true; s += 4; continue; }
        break;
    }
    if (!*s) return false;
    if (!s[1] && isalpha((unsigned char)s[0])) { *vk = toupper((unsigned char)s[0]); return true; }
    if (!s[1] && isdigit((unsigned char)s[0])) { *vk = s[0]; return true; }
    if ((s[0] == 'f' || s[0] == 'F') && isdigit((unsigned char)s[1])) {
        int k = atoi(s + 1);
        if (k >= 1 && k <= 12) { *vk = 0x70 + k - 1; return true; }
        return false;
    }
    for (size_t i = 0; i < sizeof K / sizeof K[0]; i++)
        if (ieq(s, K[i].n)) { *vk = K[i].vk; return true; }
    return false;
}

/* ============================================================================================ parsing === */
static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0 || n > (1L << 24)) { fclose(f); return NULL; }
    rewind(f);
    char *b = (char *)malloc((size_t)n + 1u);
    if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)n, f);
    fclose(f);
    b[got] = '\0';
    /* a UTF-8 byte order mark (Windows PowerShell 5.1 writes one with -Encoding utf8) is not part of the first command */
    if (got >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF)
        memmove(b, b + 3, got - 3 + 1);
    return b;
}

int app_script_create(app *A, const char *text)
{
    if (!A || !text) return GFX_ERR_ARG;
    struct app_script *S = (struct app_script *)calloc(1, sizeof *S);
    if (!S) return GFX_ERR_NOMEM;
    if (text[0] == '@') {
        S->buf = read_file(text + 1);
        if (!S->buf) {
            fprintf(stderr, "[script] cannot read the script file %s\n", text + 1);
            free(S);
            return GFX_ERR_IO;
        }
    } else {
        size_t n = strlen(text);
        S->buf = (char *)malloc(n + 1u);
        if (!S->buf) { free(S); return GFX_ERR_NOMEM; }
        memcpy(S->buf, text, n + 1u);
    }
    /* upper bound of the command count: separators + 1 */
    int cap = 1;
    for (const char *p = S->buf; *p; p++)
        if (*p == ';' || *p == '\n') cap++;
    S->cmd = (scmd *)calloc((size_t)cap, sizeof(scmd));
    if (!S->cmd) { free(S->buf); free(S); return GFX_ERR_NOMEM; }

    char *p = S->buf;
    while (*p) {
        char *start = p;
        bool q = false;
        {
            /* a comment runs to the end of its line, even across ';' */
            char *t = p;
            while (*t == ' ' || *t == '\t' || *t == '\r') t++;
            if (*t == '#') {
                while (*t && *t != '\n') t++;
                p = *t ? t + 1 : t;
                continue;
            }
        }
        /* a quote keeps ';' inside an argument but never a line break: a command ends at the end of its line */
        char *qopen = NULL;                                    /* the quote that is open, if any */
        while (*p && *p != '\n' && (q || *p != ';')) {
            if (*p == '"') { q = !q; qopen = q ? p : NULL; }
            p++;
        }
        if (q) {
            /* an opening quote with no closing quote on its line: only that command is skipped - it ends at the first
               ';' after the quote (or at the end of the line) and the scan goes on after it, so in a one-line --script
               the later commands, quit included, still run. (It used to run on into the next lines and swallow them:
               'text "h' put the following commands and their line breaks in the row.) */
            char *semi = qopen;
            while (semi < p && *semi != ';') semi++;
            if (semi < p) p = semi;
        }
        if (*p) *p++ = '\0';
        char *c = trim(start);
        if (!*c || *c == '#') continue;
        if (q) {
            fprintf(stderr, "[script] unclosed double quote (a quoted argument ends at its line or the next ';'); skipped: %s\n", c);
            fflush(stderr);
            S->errors++;                                       /* counted in "finished: N commands, E errors" */
            continue;
        }
        char *verb = c;
        while (*c && !isspace((unsigned char)*c)) {
            *c = (char)tolower((unsigned char)*c);
            c++;
        }
        if (*c) *c++ = '\0';
        char *arg = trim(c);
        size_t al = strlen(arg);
        if (al >= 2 && arg[0] == '"' && arg[al - 1] == '"') {   /* "quoted argument" */
            arg[al - 1] = '\0';
            arg++;
        }
        scmd *sc = &S->cmd[S->n++];
        sc->no = S->n;
        sc->verb = verb;
        sc->arg = arg;
    }
    S->t0 = plat_time();
    A->script = S;
    printf("[script] %d command%s\n", S->n, S->n == 1 ? "" : "s");
    fflush(stdout);
    return GFX_OK;
}

void app_script_destroy(app *A)
{
    if (!A || !A->script) return;
    free(A->script->cmd);
    free(A->script->buf);
    free(A->script);
    A->script = NULL;
}

bool app_script_waiting(const app *A)
{
    /* not 'type': it goes at one code point per frame, and the 3 ms nap of a waiting hidden run (main.c) became a
       15.6 ms timer tick per typed frame, which made 'framestat' report the nap instead of the frame */
    return A && A->script && (A->script->waiting || A->script->wait_layout || A->script->sleep_until > 0.0);
}

/* ========================================================================================== execution === */
static void serr(app *A, const scmd *c, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    A->script->errors++;
    fprintf(stderr, "[script] #%d %s%s%s: error: %s\n", c->no, c->verb, c->arg[0] ? " " : "", c->arg, buf);
    fflush(stderr);
}

static void slog(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("[script] ", stdout);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
    fflush(stdout);
}

static bool need_universe(app *A, const scmd *c)
{
    if (A->have_universe && A->U.ng) return true;
    serr(A, c, "no universe yet (use 'explode' first)");
    return false;
}

/* the galaxy a 'solar' command refers to: the focused one, else the selected one */
static bool context_galaxy(const app *A, uint32_t *gi)
{
    if (A->level >= VIEW_GALAXY && A->gi < A->U.ng) { *gi = A->gi; return true; }
    if (A->sel_kind != PICK_NONE && A->sel_gi < A->U.ng) { *gi = A->sel_gi; return true; }
    return false;
}

/* a hidden galaxy (it cannot hold the applied row) as a script error, M21 */
static bool refuse_hidden(app *A, const scmd *c, uint32_t gi)
{
    char why[200];
    if (gi >= A->U.ng || !A->U.g[gi].hidden) return false;
    app_hidden_reason(A, gi, why, sizeof why);
    serr(A, c, "%s is hidden: %s.", A->U.g[gi].name, why);
    return true;
}

static void cmd_galaxy(app *A, const scmd *c)
{
    uint32_t gi;
    if (!need_universe(A, c)) return;
    if (!app_find_galaxy(A, c->arg, &gi)) { serr(A, c, "no galaxy \"%s\"", c->arg); return; }
    if (refuse_hidden(A, c, gi)) return;
    if (A->est_modal && A->est_gi == gi && A->est_in_place) {
        /* (F5) the dialog of a recompute after a row change: confirm it in place (no flight, no level change) */
        slog("confirming the estimate of %s (recomputing in place)", A->U.g[gi].name);
        app_recompute_galaxy(A, gi, AC_RECOMPUTE_CONFIRMED);
        return;
    }
    if (A->est_modal && A->est_gi == gi) {
        slog("confirming the estimate of %s", A->U.g[gi].name);
        app_open_galaxy(A, gi, true);
    } else {
        app_open_galaxy(A, gi, false);
    }
    if (A->est_modal && A->est_gi == gi) {
        slog("%s: heavy estimate - the dialog is open (repeat 'galaxy %s' to confirm, 'key Escape' to cancel)\n%s",
             A->U.g[gi].name, c->arg, A->est.text);
    } else if (app_estimate_waiting(A)) {
        slog("%s: the open waits for the throughput measurement of its estimate ('wait' waits for it)", A->U.g[gi].name);
    } else if (A->level != VIEW_GALAXY || A->gi != gi) {
        serr(A, c, "%s was not opened", A->U.g[gi].name);
    }
}

static void cmd_solar(app *A, const scmd *c, bool open)
{
    uint32_t gi = 0, si = 0;
    if (!need_universe(A, c)) return;
    if (!context_galaxy(A, &gi)) { serr(A, c, "no galaxy is open or selected (open one first: galaxy <name>)"); return; }
    if (refuse_hidden(A, c, gi)) return;
    const galaxy *g = &A->U.g[gi];
    bool listed = universe_galaxy_listed(g);                  /* GS_IDLE with a kept listing (after a row change) counts */
    if (listed && !app_find_solar(A, gi, c->arg, &si)) {
        serr(A, c, "%s has no solar system \"%s\" (%u listed)", g->name, c->arg, g->n_solar);
        return;
    }
    if (!open) {
        if (!listed) { serr(A, c, "%s is not listed yet", g->name); return; }
        app_select_solar(A, gi, si);
        return;
    }
    app_open_solar_label(A, gi, c->arg);
}

static void cmd_planet(app *A, const scmd *c, const char *arg, bool fly)
{
    uint32_t i;
    if (!parse_u32(arg, &i)) { serr(A, c, "expected a planet index"); return; }
    const solar *s = app_focused_solar(A);
    if (!s) { serr(A, c, "no computed solar system is open (use 'solar' and 'wait')"); return; }
    if (i >= s->chain.count) { serr(A, c, "planet %u does not exist (the chain has %u planets)", i, s->chain.count); return; }
    app_select_planet(A, i, fly);
}

/* ============================================================================================ dump === */
/* the numbers on screen, in mgfe_cli's words and formats (galaxy table, chain header, words statistics) */
static const char *cli_status(uint32_t st)
{
    switch ((chain_status)st) {
    case CH_LOOP: return "loop";
    case CH_BLOCKED: return "blocked";
    case CH_BLOCKED_ZERO: return "blocked-strict";
    case CH_CAPPED: return "capped";
    case CH_CANCELLED: return "cancelled";
    case CH_RUNNING: return "running";
    default: return "-";
    }
}

static void dump_galaxy(const app *A, uint32_t gi, bool all)
{
    const galaxy *g = &A->U.g[gi];
    char cnt[64];
    uint32_t lim, si;
    pn_count(g->irr_log10, g->irr_exact, g->irr_exact_valid, cnt, sizeof cnt);
    printf("[dump] galaxy %s: %s IRRs (log10 %.4f)%s; %u listed, %u summarised; loops %u (fixed points %u), blocked %u, capped %u, "
           "other %u; planets %llu; %s %.3f s (listing %.3f s, batch %.3f s)%s; %s\n", g->name, cnt, g->irr_log10,
           g->sampled ? ", sampled" : "", g->n_solar, g->summaries_done, g->n_loops, g->n_fixed, g->n_blocked, g->n_capped, g->n_other,
           (unsigned long long)g->planets_total, g->device_used == BATCH_GPU ? "GPU" : "CPU", g->compute_seconds,
           g->list_seconds, g->batch_seconds, g->identical && g->n_solar > 1 ? "; identical chains: 1 computed" : "",
           g->hidden ? "hidden" : "visible");
    lim = all ? g->n_solar : (g->n_solar < 64u ? g->n_solar : 64u);
    for (si = 0; g->solars && si < lim; si++) {
        const solar *s = &g->solars[si];
        const bool fixed = s->summary.status == (uint32_t)CH_LOOP && s->summary.loop_len == 1u;
        if (!s->summary_valid) { printf("[dump]   %-14s not summarised\n", s->label); continue; }
        printf("[dump]   %-14s %s %u%s  zero ev. %u  %s\n", s->label, cli_status(s->summary.status),
               s->summary.status == (uint32_t)CH_LOOP ? s->summary.loop_len : s->summary.rounds, fixed ? " (fixed point)" : "",
               s->summary.zero_events, g->k <= 16 ? s->form : "");
    }
    if (g->solars && lim < g->n_solar) printf("[dump]   ... %u more ('dump all' lists them)\n", g->n_solar - lim);
}

static void dump_solar(const app *A, bool all)
{
    const solar *s = app_focused_solar(A);
    const galaxy *g = app_focused_galaxy(A);
    const chain_t *C;
    const gf_field *F;
    const dict *D = A->U.D ? A->U.D : A->D;
    int style, k;
    char row[1024], t[400];
    if (!s || !g) return;
    C = &s->chain;
    F = &s->F;
    /* the app's number format (decimal by default; mgfe_cli --fmt dec|hex|poly prints the same) */
    style = A->U.set.numfmt >= GFX_NUMFMT_DEC && A->U.set.numfmt <= GFX_NUMFMT_POLY ? A->U.set.numfmt : GFX_NUMFMT_DEC;
    printf("[dump] solar %s %s (%s): %s, rounds %u, loop length %u, planets %u, zero events %u, start index %u, "
           "back %u%s%s\n", g->name, s->label, s->form, cli_status((uint32_t)C->status), C->rounds, C->loop_len, C->count,
           C->zero_events, C->start_index, C->back_rounds, C->back_rounds ? (C->back_root_found ? " (root found)" : " (no root)") : "",
           C->status == CH_LOOP && C->loop_len == 1 ? ", fixed point (P_1 = P_0)" : "");
    {
        /* the IRR as mgfe_cli takes it: coefficients, constant first */
        size_t o = 0;
        uint32_t i;
        row[0] = '\0';
        for (i = 0; i <= g->k && o + 16 < sizeof row; i++)
            o += (size_t)snprintf(row + o, sizeof row - o, "%s%u", i ? "," : "", s->irr[i]);
        printf("[dump]   irr coefficients (constant first): %s\n", row);
    }
    pn_row_text(F, chain_row(C, C->start_index), C->n, style, row, sizeof row);
    {
        char nt[240];
        snprintf(nt, sizeof nt, "%s%s%s%s%s", s->sinfo.note, s->sinfo.note[0] && s->sinfo.singular ? ", " : "",
                 s->sinfo.singular ? "singular" : "", (s->sinfo.note[0] || s->sinfo.singular) && s->sinfo.repaired ? ", " : "",
                 s->sinfo.repaired ? "repaired" : "");
        printf("[dump]   start P_0 = %s%s%s%s\n", row, nt[0] ? " (" : "", nt, nt[0] ? ")" : "");
    }
    if (C->sym.found) {
        pn_symcopy_text(F, &C->sym, C->n, t, sizeof t);
        printf("[dump]   symmetric copy: round %u: P_%u = %s\n", C->sym.round, C->sym.round, t);
    }
    {
        char line[600];
        size_t o = 0;
        uint32_t i;
        gf_limb det[GF_MAX_K];
        line[0] = '\0';
        for (i = 0; i < 8u && C->start_index + i < C->count && o + 1 < sizeof line; i++) {
            char e[128];
            extrap_det_of_row(F, C->n, chain_row(C, C->start_index + i), det);
            pn_elem(F, det, style, false, e, sizeof e);
            /* polynomials contain spaces: commas between them (as the start row) */
            o += (size_t)snprintf(line + o, sizeof line - o, "%s%s", i ? (style == GFX_NUMFMT_POLY ? ", " : " ") : "", e);
        }
        printf("[dump]   DET from P_0: %s\n", line);
    }
    {
        gf_limb J[GF_MAX_K], K[GF_MAX_K], R[GF_MAX_K], u[GF_MAX_K];
        if (jk_compute(F, C->n, chain_row(C, C->start_index), J, K, R, u)) {
            char a[64], b[64], c[64], d[64];
            pn_elem(F, J, style, false, a, sizeof a);
            pn_elem(F, K, style, false, b, sizeof b);
            pn_elem(F, R, style, false, c, sizeof c);
            pn_elem(F, u, style, false, d, sizeof d);
            printf("[dump]   J = %s, K = %s at P_0 (R = %s, u = %s)\n", a, b, c, d);
        }
    }
    for (k = 0; k < XS_COUNT; k++) {
        const xstream *X = &s->xs[k];
        const dict_stats *st = s->stats ? &s->stats[k] : NULL;
        const dict_hits *H = &s->hits[k];
        size_t h, lim;
        int l;
        if (!X->text || !st) { printf("[dump]   %s: no stream\n", PN_STREAM_SHORT[k]); continue; }
        if (X->planets < C->count)
            printf("[dump]   %s covers planets %u..%u of %u only (limited to keep memory bounded)\n", PN_STREAM_SHORT[k],
                   X->first_planet, X->first_planet + (X->planets ? X->planets - 1u : 0u), C->count);
        printf("[dump]   %s: %llu letters%s; hits %.0f observed, %.2f expected (Poisson P %.3g); %u shuffles %.2f +- %.2f "
               "(z %+.2f), null %u, reps %u; IoC %.4f; chi2 EN %.1f (shift %d: %.1f), DE %.1f (shift %d: %.1f)\n",
               PN_STREAM_SHORT[k], (unsigned long long)X->text_len, X->cyclic ? " (cyclic)" : "", st->observed_total,
               st->expected_total, st->poisson_p, st->shuffles, st->shuffle_mean, st->shuffle_sd, st->z_shuffle,
               st->null_kind, st->period_reps, st->ioc, st->chi2_en, st->caesar_en, st->caesar_chi2_en, st->chi2_de,
               st->caesar_de, st->caesar_chi2_de);
        printf("[dump]     by length:");
        for (l = 2; l <= DICT_MAXLEN_STATS; l++)
            if (st->observed_by_len[l] || st->expected_by_len[l] >= 0.005)
                printf("  %d: %u / %.2f", l, st->observed_by_len[l], st->expected_by_len[l]);
        printf("\n");
        lim = all ? H->n : (H->n < 30u ? H->n : 30u);
        for (h = 0; h < lim; h++) {
            uint32_t planet = 0, slot = 0;
            const char *w = D ? dict_word(D, H->v[h].id) : NULL;
            xstream_locate(X, H->v[h].pos % (X->text_len ? X->text_len : 1u), &planet, &slot);
            printf("[dump]     %-12s P%lld:%u%s\n", w ? w : "?", pn_round(s, planet), slot, H->v[h].wraps ? " (wraps)" : "");
        }
        if (lim < H->n) printf("[dump]     ... %u more hits\n", (unsigned)(H->n - lim));
    }
    for (size_t i = 0; i < s->ins.n; i++)
        printf("[dump]   insight [%d] %s\n", (int)s->ins.v[i].level, s->ins.v[i].text);
    if (s->pv && C->count) {
        /* planet visuals (SPEC 10): how the MICRO-driven surfaces split under the shader's thresholds (banded giant
           band[0] > 2/3, polar caps band[3] > 3/4 on a rocky world) and how the atmosphere spreads (quintiles) */
        uint32_t i, nd = 0, giants = 0, rocky = 0, caps = 0, q5[5] = { 0, 0, 0, 0, 0 };
        float amin = 1.0f, amax = 0.0f;
        for (i = 0; i < C->count; i++) {
            const planet_vis *p = &s->pv[i];
            int b;
            if (!(p->flags & VIS_DETAIL_READY)) continue;
            nd++;
            if (p->band[0] > 2.0f / 3.0f) giants++;
            else {
                rocky++;
                if (p->band[3] > 0.75f) caps++;
            }
            b = (int)(p->atmo * 5.0f);
            q5[b < 0 ? 0 : b > 4 ? 4 : b]++;
            if (p->atmo < amin) amin = p->atmo;
            if (p->atmo > amax) amax = p->atmo;
        }
        if (nd)
            printf("[dump]   visuals: %u of %u planets with MICRO detail; banded giants %u (%.1f%%); polar caps on %u of %u rocky "
                   "(%.1f%%); atmosphere %.3f..%.3f, by fifths %u %u %u %u %u\n", nd, C->count, giants, 100.0 * giants / nd, caps,
                   rocky, rocky ? 100.0 * caps / rocky : 0.0, amin, amax, q5[0], q5[1], q5[2], q5[3], q5[4]);
        else
            printf("[dump]   visuals: no planet with MICRO detail (budget)\n");
    }
    {
        /* the Export tab's reproduction commands */
        static char cmd[4000], wcmd[4400];
        pn_cli_commands(A, g, s, cmd, sizeof cmd, wcmd, sizeof wcmd);
        printf("[dump]   cli: %s\n[dump]   cli: %s\n", cmd, wcmd);
    }
}

/* layoutcheck: the self-check of the active galaxy layout (universe_layout_check), printed like the dumps */
static void cmd_layoutcheck(app *A, const scmd *c)
{
    universe_layout_report r;
    char ng[32], np[32];
    const char *name, *other;
    int rc;
    if (!need_universe(A, c)) return;
    rc = universe_layout_check(&A->U, &r);
    name = universe_layout_name(r.layout);
    other = universe_layout_name(r.layout == LAYOUT_CLUSTERS ? LAYOUT_WHEEL : LAYOUT_CLUSTERS);
    pn_u64(r.n, ng, sizeof ng);
    pn_u64(r.pairs, np, sizeof np);
    printf("[layoutcheck] layout %s: %s galaxies, %s pairs (brute force)\n", name, ng, np);
    if (r.min_a < r.n && r.min_b < r.n)
        printf("[layoutcheck]   min over pairs of distance - (r_a + r_b): %.3f units (%s r %.1f and %s r %.1f)\n", r.min_gap,
               A->U.g[r.min_a].name, (double)A->U.g[r.min_a].radius, A->U.g[r.min_b].name, (double)A->U.g[r.min_b].radius);
    printf("[layoutcheck]   pairs closer than the documented clearance (%s): %llu%s\n",
           r.layout == LAYOUT_CLUSTERS ? "(r_a + r_b) x 1.12 + 4 within a cluster or with an added field, x 1.04 + 24 between "
                                         "clusters"
                                       : "(r_a + r_b) x 1.12 + 4",
           (unsigned long long)r.closer, r.closer ? "" : " - none");
    if (r.closer) printf("[layoutcheck]   largest shortfall: %.6g units\n", r.worst_short);
    printf("[layoutcheck]   non-finite positions: %u\n", r.nonfinite);
    printf("[layoutcheck]   bounding radius max(|pos| + r): %.3f (universe radius %.3f%s)\n", r.bound, r.radius,
           r.bound == r.radius ? ", equal" : ", DIFFERENT");
    printf("[layoutcheck]   round trip %s -> %s -> %s: %s (%u of %s positions differ; %.2f ms + %.2f ms)%s\n", name, other,
           name, r.roundtrip_ok ? "bit-identical" : "NOT identical", r.roundtrip_diff, ng, r.ms_other, r.ms_back,
           rc == GFX_OK ? "" : " - a switch failed");
    printf("[layoutcheck] %s\n", rc == GFX_OK && r.roundtrip_ok && !r.closer && !r.nonfinite && r.bound == r.radius ? "PASS" : "FAIL");
    fflush(stdout);
    if (rc != GFX_OK) serr(A, c, "a layout switch failed: %s", gfx_err_str(rc));
}

/* show / hide a panel or dialog */
static bool set_panel(app *A, const char *what, bool on)
{
    if (ieq(what, "help")) A->show_help = on;
    else if (ieq(what, "search")) A->show_search = on;
    else if (ieq(what, "settings")) A->show_settings = on;
    else if (ieq(what, "addfield") || ieq(what, "add")) A->show_add_field = on;
    else if (ieq(what, "left")) A->show_left_panel = on;
    else if (ieq(what, "inspector")) A->show_inspector = on;
    else if (ieq(what, "labels")) A->show_labels = on;
    else if (ieq(what, "orbits")) A->show_orbits = on;
    else if (ieq(what, "filaments")) A->show_filaments = on;
    else if (ieq(what, "seed")) A->seed_open = on;                 /* the seed panel's body (design B4.4) */
    else if (ieq(what, "notes")) A->seed_notes[A->level == VIEW_SOLAR ? 2 : A->level == VIEW_GALAXY ? 1 : 0] = on;   /* F14 */
    else return false;
    return true;
}

/* set <name> <value>: 0 ok, -1 unknown name, -2 bad value */
static int set_setting(app *A, const char *name, const char *value)
{
    universe_settings *s = &A->set;
    double d;
    uint32_t u;
    if (ieq(name, "device")) {
        if (ieq(value, "auto")) s->device = BATCH_AUTO;
        else if (ieq(value, "cpu")) s->device = BATCH_CPU;
        else if (ieq(value, "gpu")) s->device = BATCH_GPU;
        else return -2;
        if (A->have_universe) A->U.set.device = s->device;
        return 0;
    }
    if (ieq(name, "asyncest")) {                       /* test tooling: the interactive (task) path of the estimate */
        uint32_t on;
        if (!parse_u32(value, &on) || on > 1u) return -2;
        app_set_async_estimate(A, on != 0u);
        return 0;
    }
    if (ieq(name, "heavy") || ieq(name, "heavy_seconds")) {
        if (!parse_double(value, &d) || !(d > 0.0)) return -2;
        s->heavy_seconds = d;
        if (A->have_universe) A->U.set.heavy_seconds = d;
        return 0;
    }
    if (!parse_u32(value, &u)) return -2;
    if (ieq(name, "sample") || ieq(name, "sample_count")) { if (!u) return -2; s->sample_count = u; }
    else if (ieq(name, "limit") || ieq(name, "enum_limit")) { if (!u) return -2; s->enum_limit = u; }
    else if (ieq(name, "cap") || ieq(name, "planet_cap")) { if (!u) return -2; s->planet_cap = u; }
    else if (ieq(name, "polycap") || ieq(name, "poly_planet_cap")) { if (!u) return -2; s->poly_planet_cap = u; }
    else if (ieq(name, "seed") || ieq(name, "sample_seed")) s->sample_seed = u;
    else if (ieq(name, "shuffles")) s->shuffles = u;
    else if (ieq(name, "minword") || ieq(name, "min_word_len")) { if (u < 2 || u > 32) return -2; s->min_word_len = u; }
    else if (ieq(name, "maxq") || ieq(name, "max_q")) { if (u < 4) return -2; s->max_q = u; }
    else return -1;
    return 0;
}

/* "galaxy <name>" / "solar <label>" / "planet <i>" -> pixel where the object is on screen (false + error if not) */
static bool object_on_screen(app *A, const scmd *c, int *px, int *py)
{
    char tmp[160], *p = tmp, *what, *rest;
    double wpos[3], dist = 0.0;
    float sx = 0.0f, sy = 0.0f;
    bool ok = false;
    snprintf(tmp, sizeof tmp, "%s", c->arg);
    what = token(&p);
    rest = trim(p);
    if (!what || !*rest) { serr(A, c, "expected: %s galaxy|solar|planet <id>", c->verb); return false; }
    if (ieq(what, "galaxy")) {
        uint32_t gi;
        if (app_find_galaxy(A, rest, &gi)) {
            if (refuse_hidden(A, c, gi)) return false;              /* not drawn, not pickable (B3.2) */
            universe_galaxy_pos(&A->U, gi, wpos);
            ok = true;
        }
    } else if (ieq(what, "solar")) {
        uint32_t gi, si;
        if (context_galaxy(A, &gi) && app_find_solar(A, gi, rest, &si)) { universe_solar_pos(&A->U, gi, si, wpos); ok = true; }
    } else if (ieq(what, "planet")) {
        uint32_t i;
        const solar *s = app_focused_solar(A);
        if (s && parse_u32(rest, &i) && i < s->chain.count) { universe_planet_pos(&A->U, A->gi, A->si, i, wpos); ok = true; }
    }
    if (!ok) { serr(A, c, "no such object"); return false; }
    if (!camera_project(&A->cam, wpos, A->width, A->height, &sx, &sy, &dist) || sx < 0.0f || sy < 0.0f ||
        sx >= (float)A->width || sy >= (float)A->height) {
        serr(A, c, "the object is not on screen");
        return false;
    }
    *px = (int)(sx + 0.5f);
    *py = (int)(sy + 0.5f);
    return true;
}

/* estimate <galaxy>: universe_estimate as the next open would make it (the live settings of the open: device, heavy,
   sample, limit), printed with its raw numbers - the dialog's text is the same estimate in words */
static void cmd_estimate(app *A, const scmd *c)
{
    uint32_t gi;
    galaxy_estimate E;
    const galaxy *g;
    double t0;
    if (!need_universe(A, c)) return;
    if (!app_find_galaxy(A, c->arg, &gi)) { serr(A, c, "no galaxy \"%s\"", c->arg); return; }
    A->U.set.device = A->set.device;
    if (A->set.heavy_seconds > 0.0) A->U.set.heavy_seconds = A->set.heavy_seconds;
    if (A->set.sample_count > 0) A->U.set.sample_count = A->set.sample_count;
    if (A->set.enum_limit > 0) A->U.set.enum_limit = A->set.enum_limit;
    t0 = plat_time();
    universe_estimate(&A->U, gi, &E);
    g = &A->U.g[gi];
    /* the rate's source as universe_estimate reports it (leftovers review: a small-job model printed "measured or
       cached"); a GPU rate also gives the chain count it was measured with and the fixed cost of a call */
    {
        char gpu[96] = "";
        if (E.device == BATCH_GPU && E.rate_source != EST_RATE_SMALL && E.rate_source != EST_RATE_MODEL)
            snprintf(gpu, sizeof gpu, ", %u chains, fixed %.4g s per call%s", E.rate_chains, E.fixed_seconds,
                     E.rate_bound ? ", a lower bound" : "");
        printf("[estimate] %s: device %s; %u solar system%s%s; planet limit %u; P(singular) %.4g; rounds per chain %.6g "
               "(1/P capped); work %.6g rounds; rate %.6g rounds/s (%s%s); estimated %s%.4g s; %s (dialog above %.3g s); "
               "computed in %.3f s\n",
               g->name, E.device == BATCH_GPU ? "GPU" : "CPU", E.to_compute, E.to_compute == 1 ? "" : "s",
               E.sampled ? " (sampled)" : "", E.planet_cap, E.p_singular, E.expected_rounds, E.rounds_total, E.rounds_per_sec,
               est_rate_source_name(E.rate_source), gpu, E.rate_bound ? "up to " : "", E.est_seconds, E.heavy ? "heavy" : "light",
               A->U.set.heavy_seconds, plat_time() - t0);
    }
    printf("[estimate] %s\n", E.text);
    fflush(stdout);
}

/* audio [status] | lose [s] | nodevice <s> | reset | mute | unmute | volume <0..100> (leftovers): the music device and
   its test hook - plat_audio_simulate goes through the code paths of a real failure */
static void cmd_audio(app *A, const scmd *c)
{
    char tmp[96], *p = tmp, *what, *val;
    double sec = 0.0;
    snprintf(tmp, sizeof tmp, "%s", c->arg);
    what = token(&p);
    val = token(&p);
    if (!what || ieq(what, "status")) {
        uint32_t opens = 0;
        int err = 0;
        const int st = plat_audio_state(&opens, &err);
        printf("[audio] state %s; opens %u; last error %d%s; music %s; muted %s; volume %.0f%%\n",
               st == PLAT_AUDIO_PLAYING ? "playing" : st == PLAT_AUDIO_WAITING ? "waiting for a device" : "off", opens, err,
               err == PLAT_AUDIO_ERR_NODEVICE ? " (no device)" : err == PLAT_AUDIO_ERR_LOST ? " (lost while playing)" : "",
               A->audio_ok ? "wanted" : "off (hidden runs need --audio)", A->S && synth_muted(A->S) ? "yes" : "no",
               A->S ? 100.0 * synth_volume(A->S) : 0.0);
        fflush(stdout);
        return;
    }
    if (ieq(what, "lose") || ieq(what, "nodevice") || ieq(what, "reset")) {
        if (!A->audio_ok) { serr(A, c, "the music is off (hidden runs play it only with --audio)"); return; }
        if (ieq(what, "reset")) plat_audio_simulate(PLAT_AUDIO_SIM_RESET, 0.0);
        else if (ieq(what, "lose")) {
            if (val && (!parse_double(val, &sec) || sec < 0.0 || sec > 3600.0)) { serr(A, c, "expected: audio lose [seconds]"); return; }
            plat_audio_simulate(PLAT_AUDIO_SIM_LOSE, sec);
        } else {
            if (!val || !parse_double(val, &sec) || sec < 0.0 || sec > 3600.0) { serr(A, c, "expected: audio nodevice <seconds>"); return; }
            plat_audio_simulate(PLAT_AUDIO_SIM_NODEVICE, sec);
        }
        return;
    }
    if (!A->S) { serr(A, c, "no synthesiser"); return; }
    if (ieq(what, "mute") || ieq(what, "unmute")) synth_set_muted(A->S, ieq(what, "mute"));
    else if (ieq(what, "volume")) {
        if (!val || !parse_double(val, &sec) || sec < 0.0 || sec > 100.0) { serr(A, c, "expected: audio volume <0..100>"); return; }
        synth_set_volume(A->S, (float)(sec / 100.0));
    } else {
        serr(A, c, "expected: audio [status] | lose [s] | nodevice <s> | reset | mute | unmute | volume <0..100>");
    }
}

/* rowinfo (design B10.1): the applied row, its fit, P_0, structure, note, the place and the draft; counts with
   separators, math values decimal */
static void cmd_rowinfo(app *A, const scmd *c)
{
    universe *U = &A->U;
    const app_row_info *P;
    char ng[32], vis[32], hid[32], et[64];
    static char vals[4096];                                   /* P_0 of a 16x16 row of 20-digit values */
    const uint32_t n = U->row.n, m = U->row.m < n ? U->row.m : n;
    uint64_t v[MAT_MAX_N];
    uint32_t i, j;
    size_t used = 0;
    if (!need_universe(A, c)) return;
    P = app_row_preview(A);
    pn_u64(U->ng, ng, sizeof ng);
    pn_u64(U->n_visible, vis, sizeof vis);
    pn_u64(U->ng - U->n_visible, hid, sizeof hid);
    vals[0] = '\0';
    for (i = 0; i < U->sym.m && i < 20u && used < sizeof vals; i++)
        used += (size_t)snprintf(vals + used, sizeof vals - used, "%s%llu", i ? " " : "", (unsigned long long)U->sym.v[i]);
    if (U->sym.m > 20u && used + 5 < sizeof vals) snprintf(vals + used, sizeof vals - used, " ...");
    snprintf(et, sizeof et, "%s", enc_label(U->sym.kind));
    {
        char shape[160];
        size_t u = (size_t)snprintf(shape, sizeof shape, "n = %u (%s)", n, U->set.nmode == SIZE_FIXED ? "fixed" : "row length");
        if (U->row.capped && u < sizeof shape) u += (size_t)snprintf(shape + u, sizeof shape - u, ", capped: first %u used", U->row.m);
        if (U->row.padded && u < sizeof shape)
            snprintf(shape + u, sizeof shape - u, ", padded with %u zero%s", n - U->row.m, n - U->row.m == 1 ? "" : "s");
        if (U->sym.m == 0)
            printf("[row] applied \"%s\" | %s (%s) | 0 symbols | %s | largest 0\n", U->input ? U->input : "", et,
                   enc_name(U->sym.requested), shape);
        else
            printf("[row] applied \"%s\" | %s (%s) | %u %s: %s | %s | largest %llu\n", U->input ? U->input : "", et,
                   enc_name(U->sym.requested), U->sym.m, enc_unit(U->sym.kind, U->sym.m != 1), vals, shape,
                   (unsigned long long)U->row.max_sym);
    }
    if (U->set.map == MAP_SPREAD)
        printf("[row]   fit: %s of %s galaxies hold it (p > %llu for k >= 2)%s%s%s\n", vis, ng, (unsigned long long)U->row.max_sym,
               U->n_visible < U->ng ? "; " : "", U->n_visible < U->ng ? hid : "", U->n_visible < U->ng ? " hidden" : "");
    else
        printf("[row]   fit: %s of %s galaxies hold it (q > %llu)%s%s%s\n", vis, ng, (unsigned long long)U->row.max_sym,
               U->n_visible < U->ng ? "; " : "", U->n_visible < U->ng ? hid : "", U->n_visible < U->ng ? " hidden" : "");
    for (j = 0; j < n && j < MAT_MAX_N; j++) v[j] = (j < m && j < U->sym.m) ? U->sym.v[j] : 0u;
    if (U->set.map == MAP_DIRECT) {
        used = 0;
        vals[0] = '\0';
        for (i = 0; i < n && used < sizeof vals; i++) {
            for (j = 0; j < n && used < sizeof vals; j++)
                used += (size_t)snprintf(vals + used, sizeof vals - used, "%s%llu", j ? " " : (i ? " / " : ""),
                                         (unsigned long long)v[(j + n - i) % n]);
        }
        printf("[row]   P_0 = [%s]\n", vals);
    } else if (A->level >= VIEW_GALAXY && A->gi < U->ng && !U->g[A->gi].hidden) {
        gf_field F;
        gf_limb *row = NULL;
        if (universe_galaxy_start(U, A->gi, &F, &row, NULL) == GFX_OK) {
            used = 0;
            vals[0] = '\0';
            for (i = 0; i < n && used < sizeof vals; i++)
                for (j = 0; j < n && used < sizeof vals; j++) {
                    char e[96];
                    pn_elem(&F, row + (size_t)((j + n - i) % n) * F.w, GFX_NUMFMT_DEC, true, e, sizeof e);
                    used += (size_t)snprintf(vals + used, sizeof vals - used, "%s%s", j ? " " : (i ? " / " : ""), e);
                }
            printf("[row]   P_0 in %s = [%s] (%s)\n", U->g[A->gi].name, vals, map_name(U->set.map));
            gf_free(&F);
            free(row);
        } else {
            printf("[row]   P_0 in %s: not available\n", U->g[A->gi].name);
        }
    } else {
        printf("[row]   P_0 differs per galaxy (%s)\n", map_name(U->set.map));
    }
    {
        uint64_t lam = 0;
        uint32_t per = 0;
        const row_structure rs = U->set.map == MAP_DIRECT ? enc_row_structure(v, m, n, &lam, &per) : ROW_PLAIN;
        /* the fixed point holds under the rule inverse (the identity also under the Frobenius rules); under the strict rule
           the inverse has 0 entries, so every chain is blocked after 0 rounds (CH_BLOCKED_ZERO) */
        const chain_rule rule = U->set.rule;
        static const char *const STRICT = "its inverse has 0 entries: blocked after 0 rounds in every field under the rule inverse-strict";
        switch (rs) {
        case ROW_IDENTITY:
            if (rule == RULE_INV_STRICT) printf("[row]   structure: identity (%s)\n", STRICT);
            else printf("[row]   structure: identity (P_1 = P_0 under the rule %s: a fixed point in every field)\n", chain_rule_name(rule));
            break;
        case ROW_SCALAR:
            if (rule == RULE_INV)
                printf("[row]   structure: scalar %llu (P_1 = P_0 under the rule inverse: a fixed point in every field)\n", (unsigned long long)lam);
            else printf("[row]   structure: scalar %llu (%s)\n", (unsigned long long)lam, rule == RULE_INV_STRICT ? STRICT : "invertible");
            break;
        case ROW_ZERO: printf("[row]   structure: zero (singular in every field)\n"); break;
        case ROW_PERIODIC: printf("[row]   structure: period %u (singular in every field)\n", per); break;
        default: printf("[row]   structure: none\n"); break;
        }
    }
    if (U->sym.note[0]) printf("[row]   note: %s\n", U->sym.note);
    {
        const galaxy *g = A->level >= VIEW_GALAXY && A->gi < U->ng ? &U->g[A->gi] : NULL;
        const solar *s = g && A->level == VIEW_SOLAR && g->solars && A->si < g->n_solar ? &g->solars[A->si] : NULL;
        if (!g) printf("[row]   place: universe\n");
        else if (!s) printf("[row]   place: galaxy %s\n", g->name);
        else if (A->sel_kind == PICK_PLANET && A->sel_gi == A->gi && A->sel_si == A->si && s->state == SS_READY)
            printf("[row]   place: planet %lld of %s %s\n", pn_round(s, A->sel_planet), g->name, s->label);
        else printf("[row]   place: solar %s %s\n", g->name, s->label);
    }
    switch (P->cls) {
    case ROWD_PENDING: printf("[row]   draft: \"%s\" pending\n", A->input); break;
    case ROWD_WAITING: printf("[row]   draft: \"%s\" waiting: %s\n", A->input, P->why); break;
    case ROWD_INVALID: printf("[row]   draft: \"%s\" invalid: %s\n", A->input, P->why); break;
    default: printf("[row]   draft: none\n"); break;
    }
    if (U->n_visible == 0) {
        /* only the ways out that exist (as mgfe_cli fit and the seed panel): no larger range up to 2^24 or no prime
           below 2^32 above the largest number leaves that suggestion out */
        enc_fit_help help;
        char line[200], qa[32];
        size_t o;
        memset(&help, 0, sizeof help);
        enc_fit_suggest(U->row.max_sym, U->set.max_q, &help);
        o = (size_t)snprintf(line, sizeof line, "[row]   no galaxy holds it:");
        if (help.raise_max_q > U->set.max_q && o < sizeof line) {
            pn_u64(help.raise_max_q, qa, sizeof qa);
            o += (size_t)snprintf(line + o, sizeof line - o, " raise the universe to q <= %s |", qa);
        }
        if (help.prime_p && o < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, " add GF(%u) |", help.prime_p);
        if (o < sizeof line) snprintf(line + o, sizeof line - o, " add GF(2^%u)", help.pow2_k);
        printf("%s\n", line);
    }
    fflush(stdout);
}

static void exec_cmd(app *A, struct app_script *S, const scmd *c)
{
    const char *v = c->verb, *a = c->arg;
    slog("#%d (frame %llu, t %.2f s, real %.2f s): %s%s%s", c->no, (unsigned long long)A->frame, A->time,
         plat_time() - S->t0, v, a[0] ? " " : "", a);

    if (!strcmp(v, "text")) {
        size_t n = strlen(a);
        if (n >= sizeof A->input) serr(A, c, "text truncated to %u bytes", (unsigned)(sizeof A->input - 1));
        snprintf(A->input, sizeof A->input, "%s", a);
    } else if (!strcmp(v, "enc") || !strcmp(v, "n") || !strcmp(v, "map") || !strcmp(v, "rule") || !strcmp(v, "letters")) {
        int rc = app_set_option(&A->set, v, a);
        if (rc != 0) serr(A, c, "unknown value \"%s\"", a);
    } else if (!strcmp(v, "explode")) {
        if (!app_explode(A)) {
            const app_row_info *P = app_row_preview(A);
            serr(A, c, "%s", P->rc != GFX_OK ? P->why : "the universe could not be created");
        }
    } else if (!strcmp(v, "row")) {
        /* the row editor: set the text when given, then apply it live exactly like Enter (design B10.1) */
        char why[240];
        if (a[0]) {
            if (strlen(a) >= sizeof A->input) serr(A, c, "text truncated to %u bytes", (unsigned)(sizeof A->input - 1));
            snprintf(A->input, sizeof A->input, "%s", a);
        }
        if (!A->have_universe) {
            if (!app_explode(A)) serr(A, c, "%s", app_row_preview(A)->why);
            return;
        }
        if (!app_apply_row(A, why, sizeof why)) { serr(A, c, "%s", why[0] ? why : "the row could not be applied"); return; }
        {
            char vis[32], ng[32];
            pn_u64(A->U.n_visible, vis, sizeof vis);
            pn_u64(A->U.ng, ng, sizeof ng);
            slog("row: applied \"%s\": %u %s, n = %u, largest %llu; %s of %s galaxies hold it%s", A->U.input ? A->U.input : "",
                 A->U.row.m_in, enc_unit(A->U.sym.kind, A->U.row.m_in != 1), A->U.row.n, (unsigned long long)A->U.row.max_sym, vis,
                 ng, A->row_note);
        }
    } else if (!strcmp(v, "rowinfo")) {
        cmd_rowinfo(A, c);
    } else if (!strcmp(v, "vis")) {
        uint32_t gi;
        if (!need_universe(A, c)) return;
        if (!app_find_galaxy(A, a, &gi)) { serr(A, c, "no galaxy \"%s\"", a); return; }
        if (A->U.g[gi].hidden) {
            char why[200];
            universe_hidden_text(&A->U, gi, why, sizeof why);
            printf("[vis] %s: hidden (%s)\n", A->U.g[gi].name, why);
        } else {
            printf("[vis] %s: visible\n", A->U.g[gi].name);
        }
        fflush(stdout);
    } else if (!strcmp(v, "numfmt")) {
        static const char *const NAMES[3] = { "decimal", "hex", "polynomial" };
        int f = -1;
        if (ieq(a, "dec") || ieq(a, "decimal")) f = GFX_NUMFMT_DEC;
        else if (ieq(a, "hex")) f = GFX_NUMFMT_HEX;
        else if (ieq(a, "poly") || ieq(a, "polynomial")) f = GFX_NUMFMT_POLY;
        if (f < 0) { serr(A, c, "expected: numfmt dec|hex|poly"); return; }
        app_set_number_format(A, f);
        slog("numbers: %s", NAMES[f]);
    } else if (!strcmp(v, "type")) {
        /* test tooling: one code point per frame (an ASCII letter or digit also presses its key); waits until typed */
        app_text_inject(A, a);
        S->wait_type = true;
    } else if (!strcmp(v, "extend")) {
        enc_fit_help help;
        char qa[32];
        if (!need_universe(A, c)) return;
        memset(&help, 0, sizeof help);
        enc_fit_suggest(A->U.row.max_sym, A->U.set.max_q, &help);
        if (!help.raise_max_q || help.raise_max_q <= A->U.set.max_q) {
            serr(A, c, "no larger field range up to 16,777,216 would add a field that holds the row (largest %llu)",
                 (unsigned long long)A->U.row.max_sym);
            return;
        }
        pn_u64(help.raise_max_q, qa, sizeof qa);
        slog("extend: rebuilding the universe with every q up to %s (the added fields are kept)", qa);
        A->set.max_q = help.raise_max_q;
        app_rebuild(A);
    } else if (!strcmp(v, "field")) {
        char tmp[128], *p = tmp, *tp, *tk;
        uint32_t pp, kk;
        snprintf(tmp, sizeof tmp, "%s", a);
        tp = token(&p);
        tk = token(&p);
        if (!tp || !tk || !parse_u32(tp, &pp) || !parse_u32(tk, &kk)) { serr(A, c, "expected: field <p> <k>"); return; }
        if (!need_universe(A, c)) return;
        app_add_field(A, pp, kk);
        bool found = false;
        uint32_t fgi = 0;
        for (uint32_t i = 0; i < A->U.ng && !found; i++) if (A->U.g[i].p == pp && A->U.g[i].k == kk) { found = true; fgi = i; }
        if (!found) serr(A, c, "GF(%u^%u) was not added", pp, kk);
        else if (A->U.g[fgi].hidden) {
            char why[200];
            app_hidden_reason(A, fgi, why, sizeof why);
            slog("field: %s is in the universe (hidden: %s)", A->U.g[fgi].name, why);
        }
    } else if (!strcmp(v, "galaxy")) {
        cmd_galaxy(A, c);
    } else if (!strcmp(v, "solar")) {
        cmd_solar(A, c, true);
    } else if (!strcmp(v, "planet")) {
        cmd_planet(A, c, a, true);
    } else if (!strcmp(v, "select")) {
        char tmp[256], *p = tmp, *what;
        snprintf(tmp, sizeof tmp, "%s", a);
        what = token(&p);
        char *rest = trim(p);
        if (!what) { serr(A, c, "expected: select planet|solar|galaxy <...>"); return; }
        if (ieq(what, "planet")) cmd_planet(A, c, rest, false);
        else if (ieq(what, "solar")) {
            scmd sub = *c;
            sub.arg = rest;
            cmd_solar(A, &sub, false);
        } else if (ieq(what, "galaxy")) {
            uint32_t gi;
            if (!need_universe(A, c)) return;
            if (!app_find_galaxy(A, rest, &gi)) serr(A, c, "no galaxy \"%s\"", rest);
            else if (!refuse_hidden(A, c, gi)) app_select_galaxy(A, gi);
        } else serr(A, c, "expected: select planet|solar|galaxy <...>");
    } else if (!strcmp(v, "tab")) {
        static const char *const names[TAB_COUNT] = { "overview", "streams", "words", "planet", "math", "export" };
        int t = -1;
        for (int i = 0; i < (int)TAB_COUNT; i++)
            if (ieq(a, names[i])) t = i;
        if (t < 0) { serr(A, c, "unknown tab (overview|streams|words|planet|math|export)"); return; }
        A->tab = (inspector_tab)t;
        A->show_inspector = true;
    } else if (!strcmp(v, "wait")) {
        S->waiting = true;
        S->wait_t0 = plat_time();
    } else if (!strcmp(v, "frames")) {
        uint32_t n;
        if (!parse_u32(a, &n)) { serr(A, c, "expected a frame count"); return; }
        S->frames_left = (int)(n > 1000000u ? 1000000u : n);
    } else if (!strcmp(v, "sleep")) {
        /* test tooling (polish-a): let real time pass while frames keep running (latency tests of jobs) */
        double sec;
        if (!parse_double(a, &sec) || sec < 0.0 || sec > 600.0) { serr(A, c, "expected: sleep <seconds> (0..600)"); return; }
        S->sleep_until = plat_time() + sec;
    } else if (!strcmp(v, "cam")) {
        char tmp[256], *p = tmp;
        double x[5];
        snprintf(tmp, sizeof tmp, "%s", a);
        for (int i = 0; i < 5; i++) {
            char *t = token(&p);
            if (!t || !parse_double(t, &x[i])) { serr(A, c, "expected: cam <x> <y> <z> <yaw> <pitch> (degrees)"); return; }
        }
        double pos[3] = { x[0], x[1], x[2] };
        app_camera_place(A, pos, x[3] * 3.14159265358979323846 / 180.0, x[4] * 3.14159265358979323846 / 180.0);
    } else if (!strcmp(v, "shot")) {
        if (!a[0]) { serr(A, c, "expected a file name"); return; }
        int rc = render_save_png(A->R, a);
        if (rc != 0) serr(A, c, "could not write the PNG (%d)", rc);
        else {
            char sel[160] = "";
            if (A->sel_kind == PICK_PLANET && A->have_universe) {
                double p[3];
                universe_planet_pos(&A->U, A->sel_gi, A->sel_si, A->sel_planet, p);
                snprintf(sel, sizeof sel, "; planet %u at %.9g %.9g %.9g", A->sel_planet, p[0], p[1], p[2]);
            }
            slog("saved %s (%dx%d; camera %.9g %.9g %.9g, near_dist %.4g%s)", a, A->width, A->height, A->cam.pos[0],
                 A->cam.pos[1], A->cam.pos[2], A->near_dist, sel);
        }
    } else if (!strcmp(v, "quit") || !strcmp(v, "exit")) {
        S->done = true;
        A->quit = true;
        A->exit_code = 0;
        slog("finished: %d command%s, %d error%s, %.1f s", S->n, S->n == 1 ? "" : "s", S->errors,
             S->errors == 1 ? "" : "s", plat_time() - S->t0);
    } else if (!strcmp(v, "key")) {
        int vk = 0;
        bool ctrl, shift, alt;
        if (!parse_key(a, &vk, &ctrl, &shift, &alt)) { serr(A, c, "unknown key name"); return; }
        app_key_inject(A, vk, ctrl, shift, alt);
    } else if (!strcmp(v, "word")) {
        char tmp[128], *p = tmp, *ts, *ti;
        uint32_t idx;
        int st = -1;
        snprintf(tmp, sizeof tmp, "%s", a);
        ts = token(&p);
        ti = token(&p);
        if (!ts || !ti || !parse_u32(ti, &idx)) { serr(A, c, "expected: word <row|det|micro> <index>"); return; }
        if (ieq(ts, "row") || !strcmp(ts, "0")) st = XS_ROW;
        else if (ieq(ts, "det") || !strcmp(ts, "1")) st = XS_DET;
        else if (ieq(ts, "micro") || !strcmp(ts, "2")) st = XS_MICRO;
        if (st < 0) { serr(A, c, "unknown stream (row|det|micro)"); return; }
        const solar *s = app_focused_solar(A);
        if (!s) { serr(A, c, "no computed solar system is open"); return; }
        if (idx >= s->hits[st].n) { serr(A, c, "the stream has %u word hits", (unsigned)s->hits[st].n); return; }
        app_set_word_hit(A, st, (int32_t)idx);
        A->tab = TAB_WORDS;
        A->show_inspector = true;
    } else if (!strcmp(v, "log")) {
        slog("%s", a);
    } else if (!strcmp(v, "estimate")) {
        cmd_estimate(A, c);
    } else if (!strcmp(v, "audio")) {
        cmd_audio(A, c);
    } else if (!strcmp(v, "size")) {
        char tmp[64], *p = tmp, *tw, *th;
        uint32_t w, h;
        snprintf(tmp, sizeof tmp, "%s", a);
        tw = token(&p);
        th = token(&p);
        if (!tw || !th || !parse_u32(tw, &w) || !parse_u32(th, &h) || w < 64 || h < 64 || w > 8192 || h > 8192) {
            serr(A, c, "expected: size <w> <h> (64..8192)");
            return;
        }
        A->size_w = (int)w;
        A->size_h = (int)h;
    } else if (!strcmp(v, "search")) {
        if (!need_universe(A, c)) return;
        pn_search_preset(a);
        A->show_help = false;
        A->show_search = true;
    } else if (!strcmp(v, "show") || !strcmp(v, "hide")) {
        if (!set_panel(A, a, v[0] == 's'))
            serr(A, c, "expected: show|hide help|search|settings|addfield|left|inspector|labels|orbits|filaments|seed|notes");
    } else if (!strcmp(v, "helptab")) {
        if (ieq(a, "controls")) pn_help_tab = 0;
        else if (ieq(a, "colours") || ieq(a, "colors")) pn_help_tab = 1;
        else if (ieq(a, "concepts")) pn_help_tab = 2;
        else { serr(A, c, "expected: helptab controls|colours|concepts"); return; }
        A->show_help = true;
    } else if (!strcmp(v, "stream")) {
        if (ieq(a, "row") || !strcmp(a, "0")) pn_stream_tab = XS_ROW;
        else if (ieq(a, "det") || !strcmp(a, "1")) pn_stream_tab = XS_DET;
        else if (ieq(a, "micro") || !strcmp(a, "2")) pn_stream_tab = XS_MICRO;
        else serr(A, c, "expected: stream row|det|micro");
    } else if (!strcmp(v, "set")) {
        char tmp[128], *p = tmp, *tn, *tv;
        int rc;
        snprintf(tmp, sizeof tmp, "%s", a);
        tn = token(&p);
        tv = token(&p);
        if (!tn || !tv) { serr(A, c, "expected: set <name> <value>"); return; }
        rc = set_setting(A, tn, tv);
        if (rc == -1) serr(A, c, "unknown setting (heavy|sample|limit|cap|polycap|seed|shuffles|minword|maxq|device)");
        else if (rc == -2) serr(A, c, "bad value \"%s\"", tv);
    } else if (!strcmp(v, "root")) {
        if (!app_focused_solar(A)) { serr(A, c, "no computed solar system is open"); return; }
        app_extend_backward(A);
    } else if (!strcmp(v, "clickon") || !strcmp(v, "dblclickon") || !strcmp(v, "hoveron")) {
        /* clickon / hoveron galaxy <name> | solar <label> | planet <i>: where the object is on screen */
        int x, y;
        if (!need_universe(A, c) || !object_on_screen(A, c, &x, &y)) return;
        if (v[0] == 'h') {
            slog("pointer held at %d %d (%s)", x, y, a);
            app_mouse_hold(A, x, y, true);
        } else {
            slog("click at %d %d (%s)", x, y, a);
            app_mouse_inject(A, x, y, v[0] == 'd');
        }
    } else if (!strcmp(v, "hover")) {
        char tmp[64], *p = tmp, *tx, *ty;
        uint32_t x, y;
        if (ieq(a, "off")) { app_mouse_hold(A, 0, 0, false); return; }
        snprintf(tmp, sizeof tmp, "%s", a);
        tx = token(&p);
        ty = token(&p);
        if (!tx || !ty || !parse_u32(tx, &x) || !parse_u32(ty, &y)) { serr(A, c, "expected: hover <x> <y> | hover off"); return; }
        app_mouse_hold(A, (int)x, (int)y, true);
    } else if (!strcmp(v, "click") || !strcmp(v, "dblclick")) {
        char tmp[64], *p = tmp, *tx, *ty;
        uint32_t x, y;
        snprintf(tmp, sizeof tmp, "%s", a);
        tx = token(&p);
        ty = token(&p);
        if (!tx || !ty || !parse_u32(tx, &x) || !parse_u32(ty, &y)) { serr(A, c, "expected: %s <x> <y>", v); return; }
        app_mouse_inject(A, (int)x, (int)y, v[0] == 'd');
    } else if (!strcmp(v, "dump")) {
        bool all = ieq(a, "all");
        if (!need_universe(A, c)) return;
        if (A->level >= VIEW_GALAXY && A->gi < A->U.ng) dump_galaxy(A, A->gi, all);
        else printf("[dump] universe: %u galaxies (%u hold the row), radius %.1f, %u symbols (%s), layout %s\n", A->U.ng,
                    A->U.n_visible, A->U.radius, A->U.sym.m, enc_name(A->U.sym.kind), universe_layout_name(A->U.set.layout));
        if (app_focused_solar(A)) dump_solar(A, all);
        fflush(stdout);
    } else if (!strcmp(v, "layout")) {
        universe_settings t = A->set;
        galaxy_layout pend;
        if (!a[0]) {
            if (app_layout_pending(A, &pend))
                slog("layout: %s (placing the %s)", universe_layout_name(A->U.set.layout), universe_layout_name(pend));
            else
                slog("layout: %s", universe_layout_name(A->have_universe ? A->U.set.layout : A->set.layout));
            return;
        }
        if (app_set_option(&t, "layout", a) != 0) { serr(A, c, "expected: layout clusters|wheel"); return; }
        app_set_layout(A, t.layout);
        if (app_layout_pending(A, NULL)) {                    /* placed by a task: the next command waits for it */
            S->wait_layout = true;
            S->wait_layout_t0 = plat_time();
        }
    } else if (!strcmp(v, "framestat")) {
        char buf[256];
        app_framestat(A, buf, sizeof buf);
        slog("framestat: %s", buf);
    } else if (!strcmp(v, "framelog")) {
        uint32_t n;
        if (!parse_u32(a, &n)) { serr(A, c, "expected: framelog <frames>"); return; }
        app_framelog(A, n);
    } else if (!strcmp(v, "layoutcheck")) {
        cmd_layoutcheck(A, c);
    } else if (!strcmp(v, "layoutdump")) {
        /* test tooling: every galaxy's position, exactly (%.17g), one line per galaxy */
        FILE *f;
        if (!need_universe(A, c)) return;
        if (!a[0]) { serr(A, c, "expected: layoutdump <path>"); return; }
        f = fopen(a, "w");
        if (!f) { serr(A, c, "cannot write %s", a); return; }
        for (uint32_t i = 0; i < A->U.ng; i++) {
            const galaxy *g = &A->U.g[i];
            fprintf(f, "%u %u %u %.17g %.17g %.17g %.9g\n", i, g->p, g->k, g->pos[0], g->pos[1], g->pos[2], (double)g->radius);
        }
        fclose(f);
        slog("layoutdump: %u galaxies (layout %s) written to %s", A->U.ng, universe_layout_name(A->U.set.layout), a);
    } else {
        serr(A, c, "unknown command");
    }
}

void app_script_step(app *A)
{
    struct app_script *S = A ? A->script : NULL;
    if (!S || S->done) return;
    if (S->frames_left > 0 && --S->frames_left > 0) return;
    if (S->sleep_until > 0.0) {
        if (plat_time() < S->sleep_until) return;
        S->sleep_until = 0.0;
    }
    if (S->waiting) {
        if (app_busy(A)) {
            if (plat_time() - S->wait_t0 <= 120.0) return;
            char what[256] = "";
            float pr = 0.0f;
            if (A->have_universe) universe_busy(&A->U, &pr, what, sizeof what);
            S->errors++;
            fprintf(stderr, "[script] wait: timed out after 120 s (still busy: %s)\n", what[0] ? what : "pending open");
            fflush(stderr);
        } else {
            slog("wait: done after %.2f s", plat_time() - S->wait_t0);
        }
        S->waiting = false;
    }
    if (S->wait_type) {
        if (app_text_pending(A)) return;                      /* 'type': one code point per frame */
        S->wait_type = false;
    }
    if (S->wait_layout) {
        /* 'layout': the switch is placed by a pool task while frames go on; the next command sees the new positions */
        if (app_layout_pending(A, NULL)) {
            if (plat_time() - S->wait_layout_t0 <= 600.0) return;
            S->errors++;
            fprintf(stderr, "[script] layout: still being placed after 600 s - going on\n");
            fflush(stderr);
        } else {
            slog("layout: %s after %.2f s", A->have_universe ? universe_layout_name(A->U.set.layout) : "-",
                 plat_time() - S->wait_layout_t0);
        }
        S->wait_layout = false;
    }
    if (S->pc < S->n && app_layout_pending(A, NULL) &&
        (!strcmp(S->cmd[S->pc].verb, "layoutcheck") || !strcmp(S->cmd[S->pc].verb, "layoutdump")))
        return;                                               /* they look at a settled layout */
    if (S->pc >= S->n) {
        S->done = true;
        if (A->hidden) {
            slog("the script ended without 'quit' (%d error%s) - exiting with code 3", S->errors, S->errors == 1 ? "" : "s");
            A->exit_code = 3;
            A->quit = true;
        } else {
            slog("the script ended; the window stays open");
        }
        return;
    }
    exec_cmd(A, S, &S->cmd[S->pc++]);
}
