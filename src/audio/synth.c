/* synth.c - procedural ambient "space music" for the Multi-Galois Field Explorer (implements synth.h).
 *
 * ORIGINAL MATERIAL ONLY. Every sound is computed in real time from sine / band-limited saw oscillators,
 * two-operator FM and noise. There are no samples, no recordings and no pre-composed melodies: the
 * "composition" is a handful of slow, seeded random processes held together by consonance and
 * voice-leading rules.
 *
 * LAYERS
 *   drone    additive tone on the key root (+ fifth); every partial breathes on its own slow LFO
 *   pad      3-4 note chords drawn from the current scale, voice-led (common tones held, smallest motion),
 *            4-8 s equal-power attacks, a new chord every ~10-20 s; three detuned saws + TPT low-pass / voice
 *   bells    soft FM bells on a 5-note subset of the scale: seeded motifs (with transposition, retrograde,
 *            inversion, dropped notes) separated by long rests, plus single "sparkles"; random pans
 *   shimmer  quiet high sine partials on chord tones that slowly fade in and out ("air")
 *   wind     band-passed noise with slow sweeps and gusts ("solar wind")
 *   events   one-shots for the UI (select, enter galaxy / solar system, discovery, blocked, ring, warning)
 *   form     slow "sections" (open / bells / deep / glow, 70-150 s each) re-balance the layers so the music
 *            keeps evolving over hours; chord "phrases" of 4-6 chords return to a chord on the key root
 *
 * SIGNAL FLOW
 *   pad + shimmer -> stereo chorus -----------+
 *   drone, bells, wind, swell, events --------+--> dry bus ------------------------------+
 *   sends -> HP/LP -> 4 all-pass diffusers -> 8-line FDN (Hadamard, damping, modulation)  +-> wet bus
 *   dry + wet -> DC blocker -> gentle low-pass -> volume / mute / start fades -> soft saturation
 *             -> look-ahead-free peak limiter (threshold 0.9) -> clamp (+-0.95)
 *
 * THREADING
 *   synth_render runs on the audio thread. Setters only touch atomics: volume, mute and mood are
 *   "latest value wins" words, the seed is a 64-bit word plus a generation counter, events go through a
 *   bounded lock-free MPSC queue (Vyukov). synth_render never allocates, locks or does I/O.
 *   Rendering happens in fixed 32-frame blocks (control rate = sr / 32) through a small FIFO, so the output
 *   does not depend on the host's buffer size. FTZ/DAZ is enabled while synth_render runs (denormals).
 *
 * VOLUME uses a squared taper: gain = v01^2 (perceptually even slider). At v01 = 1 the long-term level is
 * about -21 dBFS RMS with peaks well below the limiter.
 *
 * MOOD: the pitch class of root_midi sets the key; registers are fixed (drone ~49-92 Hz, pad D3-D5,
 * bells D4-A6) so every key sits in the same comfortable range.
 */
#include "synth.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
#define SYN_X86 1
#else
#define SYN_X86 0
#endif

/* ============================================================================================== */
/* Atomics                                                                                        */
/* ============================================================================================== */
#if defined(_MSC_VER)
/* x64 MSVC (/volatile:ms, the default) gives volatile loads acquire semantics; stores use full barriers */
static long syn_load(const volatile long *p) { return *p; }
static void syn_store(volatile long *p, long v) { (void)_InterlockedExchange(p, v); }
static long syn_cas(volatile long *p, long expect, long desired) { return _InterlockedCompareExchange(p, desired, expect); }
static long syn_incr(volatile long *p) { return _InterlockedIncrement(p); }
static long long syn_load64(volatile long long *p) { return _InterlockedCompareExchange64(p, 0, 0); }
static void syn_store64(volatile long long *p, long long v)
{
    long long old = *p;
    for (;;) {
        long long prev = _InterlockedCompareExchange64(p, v, old);
        if (prev == old) break;
        old = prev;
    }
}
#else
static long syn_load(const volatile long *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void syn_store(volatile long *p, long v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
static long syn_cas(volatile long *p, long expect, long desired)
{
    __atomic_compare_exchange_n(p, &expect, desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expect;
}
static long syn_incr(volatile long *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static long long syn_load64(volatile long long *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static void syn_store64(volatile long long *p, long long v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
#endif

/* ============================================================================================== */
/* Tunables                                                                                       */
/* ============================================================================================== */
#define SYN_BLOCK   32            /* frames per control step                                    */
#define SINE_BITS   12
#define SINE_N      (1 << SINE_BITS)
#define SAW_BITS    11
#define SAW_N       (1 << SAW_BITS)
#define SAW_MIPS    4             /* band-limited saws with 64 / 32 / 16 / 8 harmonics          */
#define N_PAD       24            /* pad voices (up to ~5 chord generations overlap)            */
#define N_BELL      24            /* FM voices shared by ambient bells and events               */
#define N_BELL_FADE 8             /* extra slots where stolen bell voices fade out in ~4 ms    */
#define N_SHIM      5             /* shimmer partials                                           */
#define N_DPART     7             /* drone partials                                             */
#define FDN_N       8             /* reverb delay lines                                         */
#define N_DIFF      4             /* input all-pass diffusers per channel                       */
#define EVQ_SIZE    64            /* event queue capacity (power of two)                        */
#define MOTIF_MAX   8
#define PAD_LO      50            /* pad register D3..D5, the same for every key               */
#define PAD_HI      74
#define PAD_CENTER  61
#define N_MOTIF     3
#define N_EVKIND    7

#define SYN_PI      3.14159265358979f
#define SYN_TWO_PI  6.28318530717959f
#define PH_PER_RAD  683565275.576431f   /* 2^32 / (2 pi): radians -> 32-bit phase units          */

/* layer levels (linear, before the master stage) */
#define DRONE_GAIN  0.070f
#define PAD_GAIN    0.043f
#define BELL_GAIN   0.060f
#define SHIM_GAIN   0.016f
#define WIND_GAIN   0.220f
#define SWELL_GAIN  0.080f
#define WET_GAIN    0.21f
/* reverb sends */
#define SEND_DRONE  0.10f
#define SEND_PAD    0.55f
#define SEND_SHIM   0.90f
#define SEND_WIND   0.50f
#define LIM_THR     0.90f
#define MASTER_GAIN 1.25f         /* overall level: about -21 dBFS RMS at volume 1 */

/* ============================================================================================== */
/* Small helpers                                                                                  */
/* ============================================================================================== */
static float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
static int   clampi(int x, int lo, int hi) { return x < lo ? lo : (x > hi ? hi : x); }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static float mtof(float midi) { return 440.0f * exp2f((midi - 69.0f) * (1.0f / 12.0f)); }
static float onepole_a(float fc, float sr) { return 1.0f - expf(-SYN_TWO_PI * fc / sr); }
static float wrap01(float x) { return x - floorf(x); }
static int   popcount12(int m) { int c = 0; while (m) { c += m & 1; m >>= 1; } return c; }
static float smooth_k(float dt, float tau) { return 1.0f - expf(-dt / tau); }

/* ---- PRNG: SplitMix64 ---- */
typedef struct { uint64_t s; } syn_rng;
static uint64_t rng_u64(syn_rng *r)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static float rng_f(syn_rng *r) { return (float)(rng_u64(r) >> 40) * (1.0f / 16777216.0f); }   /* [0,1) */
static float rng_range(syn_rng *r, float a, float b) { return a + (b - a) * rng_f(r); }
static int   rng_int(syn_rng *r, int n) { return n <= 1 ? 0 : (int)((rng_u64(r) >> 33) % (uint64_t)n); }
static int   rng_chance(syn_rng *r, float p) { return rng_f(r) < p; }

/* ---- audio-rate white noise (xorshift32), uniform in [-1, 1) ---- */
static float noise_next(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *s = x;
    return (float)(int32_t)x * (1.0f / 2147483648.0f);
}

/* ---- table oscillators: 32-bit phase, linear interpolation ---- */
static float lut_sine(const float *t, uint32_t ph)
{
    uint32_t i = ph >> (32 - SINE_BITS);
    float f = (float)(ph & ((1u << (32 - SINE_BITS)) - 1u)) * (1.0f / (float)(1u << (32 - SINE_BITS)));
    return t[i] + (t[i + 1] - t[i]) * f;
}
static float lut_saw(const float *t, uint32_t ph)
{
    uint32_t i = ph >> (32 - SAW_BITS);
    float f = (float)(ph & ((1u << (32 - SAW_BITS)) - 1u)) * (1.0f / (float)(1u << (32 - SAW_BITS)));
    return t[i] + (t[i + 1] - t[i]) * f;
}

/* ---- TPT state-variable filter (Zavalishin / Simper), stable under modulation ---- */
typedef struct { float a1, a2, a3, k; } svf_c;
typedef struct { float s1, s2; } svf_s;
static void svf_design(svf_c *c, float fc, float q, float sr)
{
    float g;
    fc = clampf(fc, 10.0f, 0.45f * sr);
    g = tanf(SYN_PI * fc / sr);
    c->k = 1.0f / q;
    c->a1 = 1.0f / (1.0f + g * (g + c->k));
    c->a2 = g * c->a1;
    c->a3 = g * c->a2;
}
/* band-pass normalised to unity gain at the centre frequency */
static float svf_bpn(const svf_c *c, svf_s *s, float x)
{
    float v3 = x - s->s2;
    float v1 = c->a1 * s->s1 + c->a2 * v3;
    float v2 = s->s2 + c->a2 * s->s1 + c->a3 * v3;
    s->s1 = 2.0f * v1 - s->s1;
    s->s2 = 2.0f * v2 - s->s2;
    return c->k * v1;
}

/* soft saturation: transparent below 0.5, smooth knee towards 1.0 (rational tanh) */
static float soft_sat(float x)
{
    float ax = x < 0.0f ? -x : x, u, t;
    if (ax <= 0.5f) return x;
    u = (ax - 0.5f) * 2.0f;                 /* knee width 0.5 */
    if (u > 3.0f) u = 3.0f;
    t = u * (27.0f + u * u) / (27.0f + 9.0f * u * u);
    t = 0.5f + 0.5f * t;
    return x < 0.0f ? -t : t;
}

/* ============================================================================================== */
/* Musical data                                                                                   */
/* ============================================================================================== */
static const int SCALE_STEPS[5][8] = {
    { 0, 3, 5, 7, 10 },           /* 0 minor pentatonic */
    { 0, 2, 3, 5, 7, 9, 10 },     /* 1 dorian           */
    { 0, 2, 4, 6, 7, 9, 11 },     /* 2 lydian           */
    { 0, 2, 4, 6, 8, 10 },        /* 3 whole tone       */
    { 0, 2, 3, 7, 8 },            /* 4 hirajoshi        */
};
static const int SCALE_LEN[5] = { 5, 7, 7, 6, 5 };
/* dissonance of an interval class in open voicings (0 = unison ... 6 = tritone) */
static const float IC_DISS[7] = { 0.0f, 1.0f, 0.25f, 0.08f, 0.0f, 0.02f, 0.55f };

typedef struct {
    int key;          /* root MIDI note as requested (clamped 0..127)          */
    int root_pc;      /* pitch class of the key (0 = C)                        */
    int scale_id;     /* 0..4                                                  */
    int nsc, sc[8];   /* scale steps in semitones above the root               */
    int npen, pen[6]; /* the 5-note subset used by the bells                   */
    int fifth;        /* second drone tone (7 = fifth, 5 = fourth, 0 = none)   */
    int drone_note;   /* MIDI note of the drone fundamental (31..42)           */
    int bell_base;    /* origin of the bell register (62..73)                  */
} harmony;

typedef struct {
    int   len;
    int   deg[MOTIF_MAX];     /* degrees of the 5-note subset (may leave the octave) */
    float beats[MOTIF_MAX];   /* time to the next note, in beats                     */
    float vel[MOTIF_MAX];
} motif;

/* section mix weights */
typedef struct { float pad, bells, shimmer, wind, drone, bright; } mixw;
static const mixw SECTIONS[4] = {
    /*  pad    bells  shimmer wind   drone  bright */
    { 1.00f, 0.75f, 0.80f, 0.85f, 1.00f,  0.00f },   /* open  */
    { 0.85f, 1.25f, 0.90f, 0.60f, 0.90f,  0.08f },   /* bells */
    { 0.92f, 0.40f, 0.55f, 1.15f, 1.20f, -0.12f },   /* deep  */
    { 1.08f, 0.90f, 1.30f, 0.70f, 0.90f,  0.12f },   /* glow  */
};

/* FM bell patches: modulator ratio, index, index decay (s), index floor, partial ratio / level / decay,
 * amplitude decay (s, at 440 Hz) */
typedef struct { float mr, idx, idx_tau, floor, p2r, p2a, p2tau, tau; } bell_patch;
static const bell_patch PATCHES[4] = {
    { 3.0f, 1.10f, 0.35f, 0.05f, 2.00f, 0.10f, 1.00f, 3.2f },   /* glass   (harmonic)         */
    { 1.0f, 0.90f, 0.25f, 0.10f, 4.00f, 0.06f, 0.30f, 2.6f },   /* celesta (harmonic)         */
    { 3.5f, 0.80f, 0.40f, 0.05f, 2.76f, 0.07f, 0.45f, 4.2f },   /* bell    (soft inharmonic)  */
    { 2.0f, 0.70f, 0.50f, 0.08f, 3.00f, 0.05f, 0.60f, 3.6f },   /* hollow  (odd harmonics)    */
};

/* ============================================================================================== */
/* Voices and effects                                                                             */
/* ============================================================================================== */
enum { ENV_OFF = 0, ENV_ATTACK, ENV_SUSTAIN, ENV_RELEASE };

typedef struct {
    int      stage;
    int      note;
    float    freq;
    float    t, dur;            /* stage progress 0..1, stage length in seconds          */
    float    rel_from;          /* envelope level when the release began                 */
    float    level;             /* envelope level 0..1                                   */
    float    amp0, amp1;        /* output amplitude at the start / end of this block     */
    float    gain, gain_target; /* note gain (chord size, register)                      */
    float    gl, gr;            /* pan gains                                             */
    uint32_t ph[3], inc[3];     /* three detuned oscillators                             */
    const float *wt;            /* band-limited saw for this pitch                       */
    svf_c    fc;
    svf_s    fl, fr;
    float    lfo_a, lfo_a_hz;   /* amplitude drift                                       */
    float    lfo_f, lfo_f_hz;   /* filter drift                                          */
    float    bright;            /* per-voice brightness factor                           */
} pad_voice;

typedef struct {
    int      active;
    int      is_event;          /* started by synth_event (test layer masks)             */
    int      delay;             /* frames before the note starts                         */
    uint32_t phc, incc, phm, incm, ph2, inc2;
    double   incc_f, incm_f, inc2_f;   /* unglided increments                            */
    float    idx, idx_floor, idx_dec;  /* FM index (radians) = floor + idx, idx decays   */
    float    amp, amp_dec;
    float    att, att_inc;
    float    p2, p2_dec;               /* additive partial                               */
    float    glide, glide_dec;         /* pitch offset (fraction), decays per block      */
    float    lp_a, lp_z;               /* one-pole low-pass ("muted"), 1 = bypass        */
    float    gl, gr, send;
} bell_voice;

typedef struct {
    float freq, mod_ratio, idx0, idx_floor, idx_tau;
    float p2_ratio, p2_amp, p2_tau;
    float att, tau, glide0, glide_tau, lp_hz;
    float pan, send, gain, delay;
    int   is_event;
} bell_params;

typedef struct {
    int      stage;             /* 0 wait, 1 fade in, 2 hold, 3 fade out                 */
    float    t, dur, wait;
    float    amp0, amp1;
    int      pc;                    /* pitch class (leaves when it is no longer a chord tone) */
    uint32_t ph, inc, ph2, inc2;    /* the tone and a soft octave above it ("air")          */
    float    oct;                   /* level of the octave partial                          */
    float    gl, gr;
    float    tw, tw_hz, tw_depth;   /* slow "twinkle" amplitude modulation               */
} shim_voice;

typedef struct {
    int      active;
    int      note;
    float    x, target, rate;   /* crossfade position, target, rate (1/s)                */
    uint32_t phl[N_DPART], phr[N_DPART], incl[N_DPART], incr[N_DPART];
    float    base[N_DPART];
    float    amp0[N_DPART], amp1[N_DPART];
} drone_voice;

typedef struct {
    float   *buf;
    uint32_t mask, w;
    float    len, depth, ph, hz;   /* base delay (samples), modulation depth / phase / rate */
    float    d0, d1;               /* modulated delay at block start / end                  */
    float    g, lp;                /* feedback gain (incl. Hadamard norm), damping state     */
} fdn_line;

typedef struct { float *buf; uint32_t mask, w, len; float g; } allpass;

typedef struct {
    int      active, m, pos, transpose, retro, invert, octave, patch;
    uint32_t drop;
    float    wait, beat, pan, pan_step, vel;
} bell_seq;

typedef struct {
    volatile long seq;
    int           kind;
    float         strength;
} syn_evcell;

struct synth {
    /* ---- shared with other threads (accessed only through syn_load / syn_store / syn_cas) ---- */
    volatile long      vol_bits;    /* float bits of the volume 0..1                         */
    volatile long      muted;
    volatile long      mood_word;   /* packed mood, see mood_pack                            */
    volatile long      seed_gen;    /* incremented after seed_val is written                 */
    volatile long long seed_val;
    volatile long      evq_head;    /* producers: next slot to claim                         */
    syn_evcell         evq[EVQ_SIZE];
    volatile long      restart_gen; /* synth_restart: incremented (leftovers)                */

    /* ---- audio thread only ---- */
    long     restart_seen;
    long     evq_tail;
    float    sr, dt;                /* dt = one control step in seconds                      */
    double   ph_per_hz;             /* 2^32 / sr                                             */
    double   time;                  /* seconds of music rendered                             */
    float   *mem;                   /* all delay-line memory                                 */

    float    fifo[SYN_BLOCK * 2];
    int      fifo_pos;              /* frames consumed from fifo (SYN_BLOCK = empty)         */

    /* parameters as applied */
    long     mood_seen, gen_seen;
    int      started;               /* a block has been rendered                              */
    float    vol, vol_target;
    float    mute_gain;
    int      mute_target;
    float    start_t;
    float    inten, inten_target;
    float    g0, g1;                /* master gain ramp                                      */
    float    k_inten, k_mix, k_vol, k_gust, k_gain, k_swell, k_rise, dec_bloom, dec_boost;

    syn_rng  rpat;                  /* motifs, phrases, sections (reseed)                    */
    syn_rng  rchord;                /* chord progression (reseed)                            */
    syn_rng  ramb;                  /* pans, phases, jitter                                  */
    uint64_t pat_seed;
    uint32_t nz1, nz2;

    /* harmony */
    harmony  harm;
    int      harm_changed;
    int      enter_pending;         /* 1 solar / 2 galaxy: swell chord change requested         */
    float    enter_amp;
    int      chord_n, chord_note[6], chord_mask, prev_chord_mask;
    float    chord_timer, since_chord;
    int      phrase_pos, phrase_len;
    uint32_t chord_count;

    /* form */
    mixw     mix, mix_target;
    int      section;
    float    section_timer;

    /* drone */
    drone_voice drone[2];
    int      drone_cur, drone_pending;
    float    dlfo[N_DPART], dlfo_hz[N_DPART];
    float    drone_bph, drone_boost, boost_tgt;   /* enter-galaxy drone swell (smooth)   */

    /* pad */
    pad_voice pad[N_PAD];
    float    bloom, bloom_tgt;      /* pad filter opening after enter events (smooth)         */

    /* bells */
    bell_voice bell[N_BELL + N_BELL_FADE];
    motif    motifs[N_MOTIF];
    float    beat_base;
    int      patch_pref;
    bell_seq bs;
    unsigned sel_rot;               /* SELECT walks through the chord tones                  */
    double   ev_last[N_EVKIND];

    /* shimmer */
    shim_voice shim[N_SHIM];

    /* wind */
    float    wind_ph, wind_period, gust, gust_target, gust_timer;
    svf_c    wc_l, wc_r;
    svf_s    ws_l, ws_r;
    float    wind_a0, wind_a1;

    /* swell (enter events) */
    int      sw_active;
    float    sw_t, sw_rise, sw_tau, sw_peak, sw_fc0, sw_fc1, sw_lvl, sw_a0, sw_a1;
    svf_c    swc;
    svf_s    sws_l, sws_r;

    /* chorus */
    float   *ch_l, *ch_r;
    uint32_t ch_mask, ch_w;
    float    ch_ph1, ch_ph2, ch_d0[2], ch_d1[2];

    /* reverb */
    fdn_line line[FDN_N];
    allpass  apl[N_DIFF], apr[N_DIFF];
    float    rv_hpl, rv_hpr, rv_lpl, rv_lpr, rv_hp_a, rv_lp_a, rv_damp_a;

    /* master */
    float    dc_xl, dc_yl, dc_xr, dc_yr, dc_r;
    float    mlp_l, mlp_r, mlp_a;
    float    lim_env, lim_rel;

    unsigned layer_mask;            /* test hook: 1 drone 2 pad 4 bells 8 shimmer 16 wind 32 events 64 wet */
#ifdef SYNTH_TEST_HOOKS
    uint32_t dbg_notes;             /* ambient bell notes started; log of the last 256 (time, MIDI, patch) */
    float    dbg_t[256];
    int      dbg_midi[256], dbg_patch[256];
#endif

    /* tables */
    float    sine[SINE_N + 1];
    float    saw[SAW_MIPS][SAW_N + 1];
};

/* ============================================================================================== */
/* Tables                                                                                         */
/* ============================================================================================== */
static void build_tables(synth *S)
{
    int i, m, h;
    for (i = 0; i <= SINE_N; i++) S->sine[i] = (float)sin(6.283185307179586 * (double)i / (double)SINE_N);
    for (m = 0; m < SAW_MIPS; m++) {
        int nh = 64 >> m;
        double peak = 0.0, w[65];
        for (h = 1; h <= nh; h++) {          /* 1/h amplitudes with a Lanczos sigma factor (soft Gibbs ripple) */
            double sx = 3.141592653589793 * (double)h / (double)(nh + 1);
            w[h] = sin(sx) / sx / (double)h;
        }
        for (i = 0; i < SAW_N; i++) {
            double x = (double)i / (double)SAW_N, v = 0.0;
            for (h = 1; h <= nh; h++) v += sin(6.283185307179586 * (double)h * x) * w[h];
            S->saw[m][i] = (float)v;
            if (fabs(v) > peak) peak = fabs(v);
        }
        for (i = 0; i < SAW_N; i++) S->saw[m][i] = (float)(S->saw[m][i] / peak);
        S->saw[m][SAW_N] = S->saw[m][0];
    }
}

static const float *saw_for(const synth *S, float freq)
{
    int m;
    for (m = 0; m < SAW_MIPS; m++)
        if (freq * (float)(64 >> m) < 0.42f * S->sr) return S->saw[m];
    return S->saw[SAW_MIPS - 1];
}

static uint32_t inc_hz(const synth *S, double hz)
{
    double maxhz = 0.45 * (double)S->sr;
    if (hz < 0.0) hz = 0.0;
    if (hz > maxhz) hz = maxhz;
    return (uint32_t)(hz * S->ph_per_hz);
}

/* sine of a phase given in cycles, through the table (control rate) */
static float sin_cyc(const synth *S, float cyc)
{
    return lut_sine(S->sine, (uint32_t)(int64_t)((double)wrap01(cyc) * 4294967296.0));
}

/* ============================================================================================== */
/* Harmony                                                                                        */
/* ============================================================================================== */
static int in_scale(const harmony *H, int step)
{
    int i;
    for (i = 0; i < H->nsc; i++) if (H->sc[i] == step) return 1;
    return 0;
}

static void harmony_build(synth *S, int key, int scale_id)
{
    harmony *H = &S->harm;
    int i;
    H->key = clampi(key, 0, 127);
    H->root_pc = H->key % 12;
    H->scale_id = clampi(scale_id, 0, 4);
    H->nsc = SCALE_LEN[H->scale_id];
    for (i = 0; i < H->nsc; i++) H->sc[i] = SCALE_STEPS[H->scale_id][i];

    /* bells: the most consonant 5-note subset containing the root (no semitones, prefer a fifth and a
     * third); ties are broken by the pattern seed so different seeds colour the melody differently */
    if (H->nsc <= 5) {
        H->npen = H->nsc;
        for (i = 0; i < H->nsc; i++) H->pen[i] = H->sc[i];
    } else {
        float best = -1e9f;
        int bestm = 0, m;
        syn_rng tie;
        tie.s = S->pat_seed ^ 0x70656E7461ull;
        for (m = 1; m < (1 << H->nsc); m++) {
            int a, b, k = 0, st[8];
            float score = 0.0f;
            if (!(m & 1) || popcount12(m) != 5) continue;
            for (a = 0; a < H->nsc; a++) if (m >> a & 1) st[k++] = H->sc[a];
            for (a = 0; a < k; a++)
                for (b = a + 1; b < k; b++) {
                    int ic = st[b] - st[a];
                    if (ic > 6) ic = 12 - ic;
                    if (ic == 1) score -= 3.0f;
                    if (ic == 6) score -= 0.5f;
                }
            for (a = 0; a < k; a++) {
                if (st[a] == 7) score += 1.0f;
                if (st[a] == 3 || st[a] == 4) score += 0.6f;
            }
            score += 0.3f * rng_f(&tie);
            if (score > best) { best = score; bestm = m; }
        }
        H->npen = 0;
        for (i = 0; i < H->nsc; i++) if (bestm >> i & 1) H->pen[H->npen++] = H->sc[i];
    }
    H->fifth = in_scale(H, 7) ? 7 : (in_scale(H, 5) ? 5 : 0);
    H->drone_note = 31 + ((H->root_pc - 7 + 12) % 12);   /* G1..F#2: 49-92 Hz */
    H->bell_base  = 62 + ((H->root_pc - 2 + 12) % 12);   /* D4..C#5           */
}

/* MIDI note of degree `deg` of the bell subset (degrees may leave the octave in both directions) */
static int pen_note(const harmony *H, int deg)
{
    int n = H->npen, oct, i;
    oct = deg >= 0 ? deg / n : -((-deg + n - 1) / n);
    i = deg - oct * n;
    return H->bell_base + 12 * oct + H->pen[i];
}

/* lowest MIDI note >= lo with pitch class pc */
static int note_at_or_above(int pc, int lo)
{
    return lo + (((pc - lo % 12) % 12) + 12) % 12;
}

/* pitch classes of the current chord, starting from the one closest above the key root */
static int chord_pcs(const synth *S, int *pcs)
{
    int n = 0, i;
    for (i = 0; i < 12; i++) {
        int pc = (S->harm.root_pc + i) % 12;
        if (S->chord_mask >> pc & 1) pcs[n++] = pc;
    }
    if (n == 0) { pcs[0] = S->harm.root_pc; n = 1; }
    return n;
}

/* a semitone neighbour of `midi` is sounding in the pad chord */
static int clashes(const synth *S, int midi)
{
    int pc = midi % 12;
    return (S->chord_mask >> ((pc + 1) % 12) & 1) || (S->chord_mask >> ((pc + 11) % 12) & 1);
}

static float pcset_dissonance(int mask)
{
    float d = 0.0f;
    int a, b;
    for (a = 0; a < 12; a++) {
        if (!(mask >> a & 1)) continue;
        for (b = a + 1; b < 12; b++) {
            int ic;
            if (!(mask >> b & 1)) continue;
            ic = b - a;
            if (ic > 6) ic = 12 - ic;
            d += IC_DISS[ic];
        }
    }
    return d;
}

/* Pick the next chord (pitch-class mask) from the scale: consonant 3/4-note subsets, weighted towards
 * 1-2 common tones with the sounding chord, away from ping-pong, towards the root at phrase starts. */
static int choose_chord(synth *S, int home)
{
    static const float COMMON_W[5] = { 0.35f, 1.0f, 1.0f, 0.55f, 0.3f };
    const harmony *H = &S->harm;
    int cand[128];
    float w[128], wsum = 0.0f, r;
    int nc = 0, m, i, want = S->inten > 0.45f ? 4 : 3;
    for (m = 1; m < (1 << H->nsc) && nc < 128; m++) {
        int cnt = popcount12(m), mask = 0, common, has_root;
        float diss, wt;
        if (cnt < 3 || cnt > 4) continue;
        for (i = 0; i < H->nsc; i++) if (m >> i & 1) mask |= 1 << ((H->root_pc + H->sc[i]) % 12);
        if (mask == S->chord_mask) continue;
        diss = pcset_dissonance(mask);
        if (diss > 1.3f) continue;
        wt = expf(-2.6f * diss);
        common = popcount12(mask & S->chord_mask);
        wt *= COMMON_W[common > 4 ? 4 : common];
        if (mask == S->prev_chord_mask) wt *= 0.3f;
        has_root = mask >> H->root_pc & 1;
        if (home) wt *= has_root ? 5.0f : 0.25f;
        else      wt *= has_root ? 0.8f : 1.25f;
        wt *= cnt == want ? 1.0f : 0.5f;
        cand[nc] = mask; w[nc] = wt; wsum += wt; nc++;
    }
    if (nc == 0) {   /* cannot happen with the built-in scales; root + fifth + octave as a fallback */
        return (1 << H->root_pc) | (1 << ((H->root_pc + (H->fifth ? H->fifth : 7)) % 12));
    }
    r = rng_f(&S->rchord) * wsum;
    for (i = 0; i < nc; i++) {
        r -= w[i];
        if (r <= 0.0f) return cand[i];
    }
    return cand[nc - 1];
}

/* Cost of a sorted voicing: open spacing (no clusters, no muddy low seconds/thirds, an open interval at
 * the bottom), a comfortable centre, and small voice-leading motion from the sounding chord. */
static float voicing_cost(const synth *S, const int *n, int k)
{
    float c = 0.0f, mean = 0.0f;
    int j, i, span = n[k - 1] - n[0];
    for (j = 1; j < k; j++) {
        int gap = n[j] - n[j - 1];
        if (gap <= 1) c += 8.0f;                                   /* semitone cluster          */
        else if (gap == 2) c += n[j - 1] < 60 ? 3.5f : 2.5f;       /* seconds: open them up     */
        else if (gap <= 4 && n[j - 1] < 55) c += 1.5f;             /* low close thirds: muddy   */
    }
    if (k > 1 && n[1] - n[0] < 5 && n[0] < 58) c += 1.5f;          /* prefer a 4th/5th at the bottom */
    if (span < 7) c += 6.0f;                                       /* too close: spread the chord */
    if (span > 19) c += 0.5f * (float)(span - 19);
    for (j = 0; j < k; j++) mean += (float)n[j];
    mean /= (float)k;
    c += 0.25f * fabsf(mean - (float)PAD_CENTER);
    if (S->chord_n > 0) {                                          /* voice leading: small motion */
        for (j = 0; j < k; j++) {
            int dmin = 99;
            for (i = 0; i < S->chord_n; i++) { int d = abs(n[j] - S->chord_note[i]); if (d < dmin) dmin = d; }
            c += 0.5f * (float)dmin;
        }
        for (i = 0; i < S->chord_n; i++) {
            int dmin = 99;
            for (j = 0; j < k; j++) { int d = abs(n[j] - S->chord_note[i]); if (d < dmin) dmin = d; }
            c += 0.2f * (float)dmin;
        }
    }
    return c;
}

/* Place the pitch classes of `mask` in the pad register with the cheapest voicing. Returns the count. */
static int voice_chord(synth *S, int mask, int *out)
{
    int pcs[6], np = 0, pc, j;
    int opt[6][3], nopt[6], idx[6], cur[6];
    const int lo = PAD_LO, hi = PAD_HI;
    float best = 1e30f;
    for (pc = 0; pc < 12 && np < 6; pc++) if (mask >> pc & 1) pcs[np++] = pc;
    if (np == 0) return 0;
    for (j = 0; j < np; j++) {
        int n;
        nopt[j] = 0;
        for (n = lo; n <= hi; n++) if (n % 12 == pcs[j] && nopt[j] < 3) opt[j][nopt[j]++] = n;
        idx[j] = 0;
    }
    for (j = 0; j < np; j++) out[j] = opt[j][0];
    for (;;) {
        int a, b;
        float cost;
        for (j = 0; j < np; j++) cur[j] = opt[j][idx[j]];
        for (a = 1; a < np; a++) {                         /* insertion sort */
            int v = cur[a];
            b = a - 1;
            while (b >= 0 && cur[b] > v) { cur[b + 1] = cur[b]; b--; }
            cur[b + 1] = v;
        }
        cost = voicing_cost(S, cur, np) + 0.25f * rng_f(&S->ramb);
        if (cost < best) { best = cost; for (j = 0; j < np; j++) out[j] = cur[j]; }
        j = 0;                                             /* next combination */
        while (j < np && ++idx[j] >= nopt[j]) { idx[j] = 0; j++; }
        if (j == np) break;
    }
    return np;
}

/* ============================================================================================== */
/* Pad                                                                                            */
/* ============================================================================================== */
static void pad_start(synth *S, pad_voice *p, int note, float gain, float pan, float att)
{
    static const float DET[3] = { -3.5f, 0.0f, 3.2f };    /* cents: slow (~0.3-0.7 Hz) beating */
    float th;
    int k;
    memset(p, 0, sizeof *p);
    p->stage = ENV_ATTACK;
    p->note = note;
    p->freq = mtof((float)note);
    p->dur = att;
    p->gain = p->gain_target = gain;
    p->wt = saw_for(S, p->freq * 1.01f);
    for (k = 0; k < 3; k++) {
        float c = DET[k] + (k == 1 ? 0.0f : rng_range(&S->ramb, -0.7f, 0.7f));
        p->inc[k] = inc_hz(S, (double)p->freq * exp2((double)c / 1200.0));
        p->ph[k] = (uint32_t)rng_u64(&S->ramb);
    }
    th = (clampf(pan, -1.0f, 1.0f) + 1.0f) * (SYN_PI * 0.25f);
    p->gl = cosf(th) * 1.41421356f;
    p->gr = sinf(th) * 1.41421356f;
    p->lfo_a = rng_f(&S->ramb); p->lfo_a_hz = rng_range(&S->ramb, 0.04f, 0.11f);
    p->lfo_f = rng_f(&S->ramb); p->lfo_f_hz = rng_range(&S->ramb, 0.025f, 0.07f);
    p->bright = rng_range(&S->ramb, 0.85f, 1.15f);
}

static int pad_alloc(synth *S)
{
    int v, best = 0;
    float lv = 1e9f;
    for (v = 0; v < N_PAD; v++) if (S->pad[v].stage == ENV_OFF && S->pad[v].amp1 <= 0.0f) return v;
    for (v = 0; v < N_PAD; v++) if (S->pad[v].stage == ENV_OFF) return v;
    for (v = 0; v < N_PAD; v++)
        if (S->pad[v].stage == ENV_RELEASE && S->pad[v].level < lv) { lv = S->pad[v].level; best = v; }
    return best;
}

/* Shimmer partials that are no longer chord tones fade out over 2.5-4 s (continuing from their current
 * level), so a long shimmer cycle never lingers against a new chord or key. */
static void shimmer_follow_chord(synth *S)
{
    int k;
    for (k = 0; k < N_SHIM; k++) {
        shim_voice *v = &S->shim[k];
        float s, lvl;
        if (v->stage == 0 || (S->chord_mask >> v->pc & 1)) continue;
        s = sinf(0.5f * SYN_PI * v->t);
        lvl = v->stage == 1 ? s * s : (v->stage == 2 ? 1.0f : 1.0f - s * s);
        v->stage = 3;
        v->dur = rng_range(&S->ramb, 2.5f, 4.0f);
        v->t = (2.0f / SYN_PI) * asinf(sqrtf(clampf(1.0f - lvl, 0.0f, 1.0f)));   /* 1 - sin^2 = lvl */
    }
}

/* Move the pad to a new voiced chord: common tones keep sounding (or are revived from their release),
 * new tones fade in over [att_lo, att_hi] s, the others release over 6-9.5 s. */
static void pads_set_chord(synth *S, const int *notes, int n, int mask, float att_lo, float att_hi)
{
    int keep[N_PAD], j, v;
    float gnorm = sqrtf(4.0f / (float)(n > 0 ? n : 1));
    memset(keep, 0, sizeof keep);
    for (j = 0; j < n; j++) {
        int note = notes[j], found = -1;
        float reg = 1.0f / (1.0f + 0.025f * (float)(note > 57 ? note - 57 : 0));
        float pan = (n > 1 ? ((float)j / (float)(n - 1) - 0.5f) * 0.8f : 0.0f) + rng_range(&S->ramb, -0.1f, 0.1f);
        for (v = 0; v < N_PAD; v++)
            if (!keep[v] && S->pad[v].stage != ENV_OFF && S->pad[v].note == note) { found = v; break; }
        if (found >= 0) {
            pad_voice *p = &S->pad[found];
            keep[found] = 1;
            p->gain_target = gnorm * reg;
            if (p->stage == ENV_RELEASE) {           /* revive from the current level */
                p->stage = ENV_ATTACK;
                p->dur = rng_range(&S->ramb, att_lo, att_hi);
                p->t = asinf(clampf(p->level, 0.0f, 1.0f)) * (2.0f / SYN_PI);
            }
            continue;
        }
        v = pad_alloc(S);
        keep[v] = 1;
        pad_start(S, &S->pad[v], note, gnorm * reg, pan, rng_range(&S->ramb, att_lo, att_hi));
    }
    for (v = 0; v < N_PAD; v++) {
        pad_voice *p = &S->pad[v];
        if (keep[v] || (p->stage != ENV_ATTACK && p->stage != ENV_SUSTAIN)) continue;
        p->stage = ENV_RELEASE;
        p->rel_from = p->level;
        p->t = 0.0f;
        p->dur = rng_range(&S->ramb, 6.0f, 9.5f);
    }
    S->prev_chord_mask = S->chord_mask;
    S->chord_mask = mask;
    shimmer_follow_chord(S);
    S->chord_n = n;
    for (j = 0; j < n; j++) S->chord_note[j] = notes[j];
}

static void chord_change(synth *S, int swell, int force_home)
{
    int mask, n, notes[6], home;
    float base;
    S->phrase_pos++;
    if (S->phrase_pos >= S->phrase_len) S->phrase_pos = 0;
    if (S->phrase_pos <= 0) {                  /* a new phrase of 4-6 chords starts at "home" */
        S->phrase_pos = 0;
        S->phrase_len = 4 + rng_int(&S->rchord, 3);
    }
    home = force_home || S->phrase_pos == 0;
    mask = choose_chord(S, home);
    n = voice_chord(S, mask, notes);
    if (swell) pads_set_chord(S, notes, n, mask, 2.2f, 3.4f);
    else       pads_set_chord(S, notes, n, mask, 4.0f, 8.0f);
    S->since_chord = 0.0f;
    S->harm_changed = 0;                       /* this chord already follows the current key */
    base = lerpf(18.0f, 11.0f, S->inten);
    S->chord_timer = base * rng_range(&S->rchord, 0.85f, 1.15f) * (home ? 1.2f : 1.0f);
    S->chord_count++;
}

/* The chord change requested by an "enter" event, made with its swell (at most every 2.5 s); then a soft arrival
 * tone on the new chord (galaxy: one warm bell an octave above the chord's lowest note; solar system:
 * three quiet high chimes), timed to the top of the swell. */
static void ev_bell(synth *S, float freq, float mr, float idx0, float floor_, float idx_tau,
                    float p2r, float p2a, float p2tau, float att, float tau, float gain, float pan,
                    float send, float delay);
static void enter_chord(synth *S)
{
    int galaxy = S->enter_pending == 2, j;
    float a = S->enter_amp;
    S->enter_pending = 0;
    S->enter_amp = 0.0f;
    chord_change(S, 1, galaxy);
    if (galaxy) {
        const bell_patch *P = &PATCHES[0];
        ev_bell(S, mtof((float)(S->chord_note[0] + 12)), P->mr, 0.8f, P->floor, P->idx_tau, P->p2r, P->p2a,
                P->p2tau, 0.01f, 3.8f, 0.045f * a, 0.0f, 0.6f, 2.7f);
    } else {
        for (j = 0; j < 3 && j < S->chord_n; j++)
            ev_bell(S, mtof((float)(S->chord_note[S->chord_n - 1 - j] + 24)), 1.0f, 0.3f, 0.05f, 0.3f,
                    2.0f, 0.05f, 0.5f, 0.004f, 2.4f, 0.014f * a, -0.5f + 0.5f * (float)j, 0.75f,
                    2.0f + 0.09f * (float)j);
    }
}

static void ctl_pads(synth *S)
{
    float bright = clampf(0.25f + 0.75f * S->inten + S->mix.bright, 0.05f, 1.3f);
    float level = PAD_GAIN * S->mix.pad;
    int v;
    for (v = 0; v < N_PAD; v++) {
        pad_voice *p = &S->pad[v];
        float lvl, fc;
        p->amp0 = p->amp1;
        if (p->stage == ENV_OFF) { p->amp1 = 0.0f; continue; }
        if (p->stage == ENV_ATTACK) {
            p->t += S->dt / p->dur;
            if (p->t >= 1.0f) { p->t = 1.0f; p->stage = ENV_SUSTAIN; }
            lvl = sinf(0.5f * SYN_PI * p->t);              /* equal-power crossfade shape */
        } else if (p->stage == ENV_SUSTAIN) {
            lvl = 1.0f;
        } else {
            p->t += S->dt / p->dur;
            if (p->t >= 1.0f) p->t = 1.0f;
            lvl = p->rel_from * cosf(0.5f * SYN_PI * p->t);
        }
        p->level = lvl;
        p->gain += (p->gain_target - p->gain) * S->k_gain;
        p->lfo_a = wrap01(p->lfo_a + p->lfo_a_hz * S->dt);
        p->lfo_f = wrap01(p->lfo_f + p->lfo_f_hz * S->dt);
        p->amp1 = lvl * (1.0f + 0.10f * sin_cyc(S, p->lfo_a)) * p->gain * level;
        if (p->stage == ENV_RELEASE && p->t >= 1.0f) { p->stage = ENV_OFF; p->amp1 = 0.0f; }
        fc = p->freq * (1.8f + 3.4f * bright * p->bright) * (0.5f + 0.5f * lvl)
           * (1.0f + 0.22f * sin_cyc(S, p->lfo_f)) * (1.0f + S->bloom);
        svf_design(&p->fc, clampf(fc, 100.0f, 6000.0f), 0.7f, S->sr);
    }
}

static void render_pads(synth *S, float *bl, float *br)
{
    int v, i;
    for (v = 0; v < N_PAD; v++) {
        pad_voice *p = &S->pad[v];
        const float *wt = p->wt;
        uint32_t p0, p1, p2, i0, i1, i2;
        float a1, a2, a3, l1, l2, r1, r2, a, da, gl, gr;
        if (p->amp0 <= 0.0f && p->amp1 <= 0.0f) continue;
        p0 = p->ph[0]; p1 = p->ph[1]; p2 = p->ph[2];
        i0 = p->inc[0]; i1 = p->inc[1]; i2 = p->inc[2];
        a1 = p->fc.a1; a2 = p->fc.a2; a3 = p->fc.a3;
        l1 = p->fl.s1; l2 = p->fl.s2; r1 = p->fr.s1; r2 = p->fr.s2;
        a = p->amp0; da = (p->amp1 - p->amp0) * (1.0f / (float)SYN_BLOCK);
        gl = p->gl; gr = p->gr;
        for (i = 0; i < SYN_BLOCK; i++) {
            float s0 = lut_saw(wt, p0), s1 = lut_saw(wt, p1), s2 = lut_saw(wt, p2);
            float xl = s0 + 0.5f * s1, xr = s2 + 0.5f * s1, v1, v2, v3;
            p0 += i0; p1 += i1; p2 += i2;
            v3 = xl - l2; v1 = a1 * l1 + a2 * v3; v2 = l2 + a2 * l1 + a3 * v3;   /* TPT low-pass L */
            l1 = 2.0f * v1 - l1; l2 = 2.0f * v2 - l2; xl = v2;
            v3 = xr - r2; v1 = a1 * r1 + a2 * v3; v2 = r2 + a2 * r1 + a3 * v3;   /* TPT low-pass R */
            r1 = 2.0f * v1 - r1; r2 = 2.0f * v2 - r2; xr = v2;
            a += da;
            bl[i] += xl * a * gl;
            br[i] += xr * a * gr;
        }
        p->ph[0] = p0; p->ph[1] = p1; p->ph[2] = p2;
        p->fl.s1 = l1; p->fl.s2 = l2; p->fr.s1 = r1; p->fr.s2 = r2;
    }
}

/* ============================================================================================== */
/* Drone                                                                                          */
/* ============================================================================================== */
static void drone_start(synth *S, drone_voice *d, int note, float rate)
{
    static const float RATIO[N_DPART] = { 1.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f, 1.5f };
    static const float AMP[N_DPART]   = { 0.60f, 0.65f, 0.30f, 0.15f, 0.07f, 0.035f, 0.28f };
    float f = mtof((float)note);
    int k;
    memset(d, 0, sizeof *d);
    d->active = 1;
    d->note = note;
    d->x = 0.0f;
    d->target = 1.0f;
    d->rate = rate;
    for (k = 0; k < N_DPART; k++) {
        float r = RATIO[k];
        if (k == N_DPART - 1) {                     /* the "fifth" partial follows the scale */
            if (S->harm.fifth == 0) { d->base[k] = 0.0f; r = 1.0f; }
            else r = exp2f((float)S->harm.fifth / 12.0f);
        }
        if (k != N_DPART - 1 || S->harm.fifth != 0) d->base[k] = AMP[k];
        /* Same frequency in both channels (a detuned pair would cancel periodically in mono); width comes
         * from a static 60-120 degree phase offset on the upper partials. The low end stays mono. */
        d->incl[k] = d->incr[k] = inc_hz(S, (double)(f * r));
        d->phl[k] = (uint32_t)rng_u64(&S->ramb);
        d->phr[k] = d->phl[k] + (k < 2 ? 0u : (uint32_t)(rng_range(&S->ramb, 0.17f, 0.33f) * 4294967296.0f));
    }
}

/* Cross-fade the drone to the current key (two slots; a third change waits for a free slot). */
static void drone_retarget(synth *S)
{
    drone_voice *cur = &S->drone[S->drone_cur], *oth = &S->drone[1 - S->drone_cur];
    int note = S->harm.drone_note;
    S->drone_pending = 0;
    if (cur->active && cur->target > 0.0f && cur->note == note) return;
    if (oth->active && oth->x > 0.02f) { S->drone_pending = 1; return; }
    drone_start(S, oth, note, 1.0f / 7.0f);
    cur->target = 0.0f;
    cur->rate = 1.0f / 8.0f;
    S->drone_cur = 1 - S->drone_cur;
}

static void ctl_drone(synth *S)
{
    float db, lvl;
    int s, k;
    if (S->drone_pending) drone_retarget(S);
    S->drone_bph = wrap01(S->drone_bph + S->dt / 97.0f);
    db = clampf((0.55f + 0.45f * sin_cyc(S, S->drone_bph)) * (1.0f + 0.8f * (S->mix.drone - 1.0f)), 0.2f, 1.3f);
    for (k = 0; k < N_DPART; k++) S->dlfo[k] = wrap01(S->dlfo[k] + S->dlfo_hz[k] * S->dt);
    lvl = DRONE_GAIN * S->mix.drone * (1.0f + S->drone_boost);
    for (s = 0; s < 2; s++) {
        drone_voice *d = &S->drone[s];
        float xf;
        if (!d->active) continue;
        if (d->x < d->target) { d->x += d->rate * S->dt; if (d->x > d->target) d->x = d->target; }
        else if (d->x > d->target) { d->x -= d->rate * S->dt; if (d->x < d->target) d->x = d->target; }
        xf = sinf(0.5f * SYN_PI * d->x);
        for (k = 0; k < N_DPART; k++) {
            float lfo = 0.6f + 0.4f * sin_cyc(S, S->dlfo[k]);
            d->amp0[k] = d->amp1[k];
            d->amp1[k] = d->base[k] * lfo * (k ? db : 1.0f) * xf * lvl;
        }
        if (d->x <= 0.0f && d->target <= 0.0f) {
            int done = 1;
            for (k = 0; k < N_DPART; k++) if (d->amp0[k] > 0.0f) done = 0;
            if (done) d->active = 0;
        }
    }
}

static void render_drone(synth *S, float *bl, float *br)
{
    int s, k, i;
    for (s = 0; s < 2; s++) {
        drone_voice *d = &S->drone[s];
        if (!d->active) continue;
        for (k = 0; k < N_DPART; k++) {
            uint32_t pl = d->phl[k], pr = d->phr[k];
            const uint32_t il = d->incl[k], ir = d->incr[k];
            float a = d->amp0[k];
            const float da = (d->amp1[k] - d->amp0[k]) * (1.0f / (float)SYN_BLOCK);
            if (d->amp0[k] <= 0.0f && d->amp1[k] <= 0.0f) {
                d->phl[k] = pl + il * SYN_BLOCK;
                d->phr[k] = pr + ir * SYN_BLOCK;
                continue;
            }
            for (i = 0; i < SYN_BLOCK; i++) {
                a += da;
                bl[i] += lut_sine(S->sine, pl) * a;
                br[i] += lut_sine(S->sine, pr) * a;
                pl += il; pr += ir;
            }
            d->phl[k] = pl; d->phr[k] = pr;
        }
    }
}

/* ============================================================================================== */
/* Bells (FM voices, also used by events)                                                         */
/* ============================================================================================== */
static void bell_set_incs(bell_voice *v)
{
    double g = 1.0 + (double)v->glide;
    double maxinc = 0.45 * 4294967296.0;
    double c = v->incc_f * g, m = v->incm_f * g, p = v->inc2_f * g;
    v->incc = (uint32_t)(c < maxinc ? c : maxinc);
    v->incm = (uint32_t)(m < maxinc ? m : maxinc);
    v->inc2 = (uint32_t)(p < maxinc ? p : maxinc);
}

static bell_voice *bell_alloc(synth *S)
{
    int v, best = -1;
    float lv = 1e9f;
    for (v = 0; v < N_BELL; v++) if (!S->bell[v].active) return &S->bell[v];
    for (v = 0; v < N_BELL; v++) {                 /* steal the quietest sounding voice */
        float l = S->bell[v].amp * S->bell[v].att;
        if (S->bell[v].delay > 0) continue;
        if (l < lv) { lv = l; best = v; }
    }
    if (best < 0) best = 0;
    if (lv > 5e-5f) {                              /* still audible: move it to a fade-out slot */
        for (v = N_BELL; v < N_BELL + N_BELL_FADE; v++)
            if (!S->bell[v].active) {
                bell_voice *f = &S->bell[v];
                *f = S->bell[best];
                f->amp_dec = f->p2_dec = expf(-1.0f / (0.004f * S->sr));
                f->att = 1.0f;
                break;
            }
    }
    return &S->bell[best];
}

static void bell_start(synth *S, const bell_params *p)
{
    bell_voice *v = bell_alloc(S);
    float f = clampf(p->freq, 20.0f, 0.4f * S->sr), th;
    memset(v, 0, sizeof *v);
    v->active = 1;
    v->is_event = p->is_event;
    v->delay = (int)(p->delay * S->sr);
    v->incc_f = (double)f * S->ph_per_hz;
    v->incm_f = (double)(f * p->mod_ratio) * S->ph_per_hz;
    v->inc2_f = (double)(f * p->p2_ratio) * S->ph_per_hz;
    v->glide = p->glide0;
    v->glide_dec = p->glide_tau > 0.0f ? expf(-S->dt / p->glide_tau) : 0.0f;
    bell_set_incs(v);
    v->idx_floor = p->idx_floor;
    v->idx = p->idx0 > p->idx_floor ? p->idx0 - p->idx_floor : 0.0f;
    v->idx_dec = expf(-1.0f / (p->idx_tau * S->sr));
    v->amp = p->gain;
    v->amp_dec = expf(-1.0f / (p->tau * S->sr));
    v->att = 0.0f;
    v->att_inc = 1.0f / ((p->att > 0.0005f ? p->att : 0.0005f) * S->sr);
    v->p2 = p->p2_amp;
    v->p2_dec = expf(-1.0f / ((p->p2_tau > 0.001f ? p->p2_tau : 0.001f) * S->sr));
    v->lp_a = p->lp_hz > 0.0f ? onepole_a(p->lp_hz, S->sr) : 1.0f;
    th = (clampf(p->pan, -1.0f, 1.0f) + 1.0f) * (SYN_PI * 0.25f);
    v->gl = cosf(th) * 1.41421356f;
    v->gr = sinf(th) * 1.41421356f;
    v->send = p->send;
}

/* an ambient bell note with one of the patches */
static void bell_note(synth *S, int midi, float vel, float pan, int patch, float delay)
{
    const bell_patch *P = &PATCHES[clampi(patch, 0, 3)];
    bell_params b;
    float f = mtof((float)midi);
    float bright = clampf(0.75f + 0.8f * S->inten + S->mix.bright, 0.4f, 1.7f);
    memset(&b, 0, sizeof b);
    b.freq = f;
    b.mod_ratio = P->mr;
    b.idx0 = P->idx * bright;
    b.idx_floor = P->floor;
    b.idx_tau = P->idx_tau;
    b.p2_ratio = P->p2r;
    b.p2_amp = P->p2a;
    b.p2_tau = P->p2tau;
    b.att = 0.004f;
    b.tau = P->tau * powf(440.0f / f, 0.3f);
    b.gain = BELL_GAIN * vel * S->mix.bells;
    b.pan = pan;
    b.send = 0.6f;
    b.delay = delay;
    bell_start(S, &b);
#ifdef SYNTH_TEST_HOOKS
    S->dbg_t[S->dbg_notes & 255u] = (float)S->time + delay;
    S->dbg_midi[S->dbg_notes & 255u] = midi;
    S->dbg_patch[S->dbg_notes & 255u] = patch;
    S->dbg_notes++;
#endif
}

static void ctl_bells(synth *S)
{
    int v;
    for (v = 0; v < N_BELL + N_BELL_FADE; v++) {
        bell_voice *b = &S->bell[v];
        if (!b->active || b->delay > 0 || b->glide == 0.0f) continue;
        b->glide *= b->glide_dec;
        if (fabsf(b->glide) < 1e-5f) b->glide = 0.0f;
        bell_set_incs(b);
    }
}

static void render_bells(synth *S, float *dl, float *dr, float *sl, float *sr, int ambient, int events)
{
    int v, i;
    for (v = 0; v < N_BELL + N_BELL_FADE; v++) {
        bell_voice *b = &S->bell[v];
        int i0 = 0, mute;
        uint32_t phc, phm, ph2, incc, incm, inc2;
        float idx, fl, idec, amp, adec, att, ainc, p2, p2dec, lpa, lpz, gl, gr, snd;
        if (!b->active) continue;
        if (b->delay > 0) {
            if (b->delay >= SYN_BLOCK) { b->delay -= SYN_BLOCK; continue; }
            i0 = b->delay;
            b->delay = 0;
        }
        mute = b->is_event ? !events : !ambient;
        phc = b->phc; phm = b->phm; ph2 = b->ph2; incc = b->incc; incm = b->incm; inc2 = b->inc2;
        idx = b->idx; fl = b->idx_floor; idec = b->idx_dec; amp = b->amp; adec = b->amp_dec;
        att = b->att; ainc = b->att_inc; p2 = b->p2; p2dec = b->p2_dec; lpa = b->lp_a; lpz = b->lp_z;
        gl = mute ? 0.0f : b->gl; gr = mute ? 0.0f : b->gr; snd = b->send;
        for (i = i0; i < SYN_BLOCK; i++) {
            float m = lut_sine(S->sine, phm);
            float pm = (fl + idx) * m;
            float c = lut_sine(S->sine, phc + (uint32_t)(int64_t)(pm * PH_PER_RAD));
            float s2 = lut_sine(S->sine, ph2);
            float y = (c + p2 * s2) * amp * att, yl, yr;
            phm += incm; phc += incc; ph2 += inc2;
            lpz += lpa * (y - lpz);
            yl = lpz * gl; yr = lpz * gr;
            dl[i] += yl; dr[i] += yr;
            sl[i] += yl * snd; sr[i] += yr * snd;
            idx *= idec; amp *= adec; p2 *= p2dec;
            att += ainc;
            if (att > 1.0f) att = 1.0f;
        }
        b->phc = phc; b->phm = phm; b->ph2 = ph2;
        b->idx = idx; b->amp = amp; b->att = att; b->p2 = p2; b->lp_z = lpz;
        if (att >= 1.0f && amp < 5e-5f) b->active = 0;         /* -86 dBFS: done */
    }
}

/* ---- ambient bell sequencer: seeded motifs with variations, long rests, single sparkles ---- */
static void gen_motifs(synth *S)
{
    static const float BEATS[6] = { 1.0f, 1.0f, 1.5f, 2.0f, 2.0f, 3.0f };
    static const int STEP[6] = { 1, 1, 1, 2, 2, 3 };
    syn_rng r;
    int m, i;
    r.s = S->pat_seed ^ 0x6D6F74696673ull;
    for (m = 0; m < N_MOTIF; m++) {
        motif *M = &S->motifs[m];
        int d = rng_int(&r, 3), dir = rng_chance(&r, 0.5f) ? 1 : -1;
        M->len = 3 + rng_int(&r, 4);
        for (i = 0; i < M->len; i++) {
            int st = STEP[rng_int(&r, 6)];
            M->deg[i] = d;
            M->beats[i] = BEATS[rng_int(&r, 6)];
            M->vel[i] = rng_range(&r, 0.65f, 0.95f);
            if (i + 1 == (M->len + 1) / 2) dir = -dir;           /* arch contour */
            d += rng_chance(&r, 0.2f) ? -st * dir : st * dir;   /* occasional counter-step */
            d = clampi(d, -2, 8);
        }
        M->vel[0] = 1.0f;
        M->beats[M->len - 1] = 2.0f + (float)rng_int(&r, 2);
    }
    S->beat_base = rng_range(&r, 0.5f, 0.85f);
    S->patch_pref = rng_int(&r, 4);
}

static void bells_start_phrase(synth *S)
{
    static const int TR[6] = { 0, 0, 0, 1, -1, 2 };
    bell_seq *b = &S->bs;
    float u = rng_f(&S->rpat);
    int i;
    b->m = u < 0.5f ? 0 : (u < 0.8f ? 1 : 2);
    b->transpose = TR[rng_int(&S->rpat, 6)];
    b->retro = rng_chance(&S->rpat, 0.15f);
    b->invert = rng_chance(&S->rpat, 0.15f);
    b->drop = 0;
    for (i = 1; i < MOTIF_MAX; i++) if (rng_chance(&S->rpat, 0.12f)) b->drop |= 1u << i;
    b->octave = rng_chance(&S->rpat, 0.12f) ? 1 : 0;
    b->beat = S->beat_base * rng_range(&S->rpat, 0.9f, 1.15f);
    b->patch = rng_chance(&S->rpat, 0.6f) ? S->patch_pref : rng_int(&S->rpat, 4);
    b->pan = rng_range(&S->ramb, -0.6f, 0.6f);
    b->pan_step = rng_range(&S->ramb, -0.25f, 0.25f);
    b->vel = rng_range(&S->ramb, 0.75f, 1.0f);
    b->active = 1;
    b->pos = 0;
    b->wait = 0.0f;
}

static void sparkle(synth *S)
{
    int pcs[6], n = chord_pcs(S, pcs);
    int note = note_at_or_above(pcs[rng_int(&S->ramb, n)], S->harm.bell_base + 12);
    bell_note(S, note, rng_range(&S->ramb, 0.3f, 0.5f), rng_range(&S->ramb, -0.8f, 0.8f), 1, 0.0f);
}

static void seq_bells(synth *S)
{
    bell_seq *b = &S->bs;
    const motif *M;
    float density = clampf(S->inten * S->mix.bells, 0.0f, 1.0f);
    int i;
    b->wait -= S->dt;
    if (b->wait > 0.0f) return;
    if (!b->active) {
        if (rng_chance(&S->ramb, 0.3f)) {
            sparkle(S);
            b->wait = rng_range(&S->ramb, 2.0f, 6.0f) * lerpf(1.6f, 0.8f, density);
            return;
        }
        bells_start_phrase(S);
    }
    M = &S->motifs[b->m];
    if (b->pos >= M->len) {
        b->active = 0;
        b->wait = lerpf(16.0f, 5.0f, density) * rng_range(&S->ramb, 0.6f, 1.4f);
        return;
    }
    i = b->retro ? M->len - 1 - b->pos : b->pos;
    if (!(b->drop >> b->pos & 1u)) {
        int deg = (b->invert ? 2 * M->deg[0] - M->deg[i] : M->deg[i]) + b->transpose;
        int note = pen_note(&S->harm, deg) + 12 * b->octave;
        if (clashes(S, note)) {                     /* nudge to a neighbouring degree, else rest */
            int alt = pen_note(&S->harm, deg + 1) + 12 * b->octave;
            if (!clashes(S, alt)) note = alt;
            else {
                alt = pen_note(&S->harm, deg - 1) + 12 * b->octave;
                note = clashes(S, alt) ? -1 : alt;
            }
        }
        if (note > 0) {                             /* fold into D4..A6: no muddy or piercing bells */
            while (note > 93) note -= 12;
            while (note < 62) note += 12;
            bell_note(S, note, b->vel * M->vel[i], clampf(b->pan, -0.85f, 0.85f), b->patch, 0.0f);
        }
        b->pan += b->pan_step;
        if (b->pan > 0.85f || b->pan < -0.85f) b->pan_step = -b->pan_step;
    }
    b->wait = M->beats[i] * b->beat;
    b->pos++;
}

/* ============================================================================================== */
/* Shimmer                                                                                        */
/* ============================================================================================== */
static void ctl_shimmer(synth *S)
{
    float level = SHIM_GAIN * S->mix.shimmer * lerpf(0.45f, 1.0f, S->inten);
    int k;
    for (k = 0; k < N_SHIM; k++) {
        shim_voice *v = &S->shim[k];
        float lvl = 0.0f, s;
        v->amp0 = v->amp1;
        if (v->stage == 0) {
            v->wait -= S->dt;
            if (v->wait <= 0.0f) {                       /* pick a chord tone, high up */
                int pcs[6], n = chord_pcs(S, pcs), note;
                float th;
                note = note_at_or_above(pcs[rng_int(&S->ramb, n)], 81 + rng_int(&S->ramb, 7));
                if (note > 96) note -= 12;                   /* A5..C7, octave partial up to ~4 kHz */
                v->pc = note % 12;
                v->inc = inc_hz(S, (double)mtof((float)note));
                v->inc2 = inc_hz(S, 2.0 * (double)mtof((float)note));
                v->oct = rng_range(&S->ramb, 0.25f, 0.5f);
                v->stage = 1; v->t = 0.0f; v->dur = rng_range(&S->ramb, 3.0f, 7.0f);
                th = (rng_range(&S->ramb, -0.8f, 0.8f) + 1.0f) * (SYN_PI * 0.25f);
                v->gl = cosf(th) * 1.41421356f;
                v->gr = sinf(th) * 1.41421356f;
                v->tw_hz = rng_range(&S->ramb, 0.15f, 0.6f);
                v->tw_depth = rng_range(&S->ramb, 0.1f, 0.35f);
            }
        } else {
            v->t += S->dt / v->dur;
            if (v->t >= 1.0f) {
                v->t = 0.0f;
                if (v->stage == 1)      { v->stage = 2; v->dur = rng_range(&S->ramb, 2.0f, 9.0f); }
                else if (v->stage == 2) { v->stage = 3; v->dur = rng_range(&S->ramb, 4.0f, 9.0f); }
                else { v->stage = 0; v->wait = rng_range(&S->ramb, 1.0f, 8.0f) * (1.5f - S->inten); }
            }
        }
        s = sinf(0.5f * SYN_PI * v->t);
        if (v->stage == 1) lvl = s * s;
        else if (v->stage == 2) lvl = 1.0f;
        else if (v->stage == 3) lvl = 1.0f - s * s;
        v->tw = wrap01(v->tw + v->tw_hz * S->dt);
        v->amp1 = lvl * (1.0f + v->tw_depth * sin_cyc(S, v->tw)) * level;
    }
}

static void render_shimmer(synth *S, float *bl, float *br)
{
    int k, i;
    for (k = 0; k < N_SHIM; k++) {
        shim_voice *v = &S->shim[k];
        uint32_t ph = v->ph, ph2 = v->ph2;
        const uint32_t inc = v->inc, inc2 = v->inc2;
        float a = v->amp0;
        const float da = (v->amp1 - v->amp0) * (1.0f / (float)SYN_BLOCK), gl = v->gl, gr = v->gr, oct = v->oct;
        if (v->amp0 <= 0.0f && v->amp1 <= 0.0f) continue;
        for (i = 0; i < SYN_BLOCK; i++) {
            float s = lut_sine(S->sine, ph) + oct * lut_sine(S->sine, ph2);
            ph += inc;
            ph2 += inc2;
            a += da;
            bl[i] += s * a * gl;
            br[i] += s * a * gr;
        }
        v->ph = ph;
        v->ph2 = ph2;
    }
}

/* ============================================================================================== */
/* Solar wind and the event swell                                                                 */
/* ============================================================================================== */
static void ctl_wind(synth *S)
{
    float center, q, amp;
    S->wind_ph = wrap01(S->wind_ph + S->dt / S->wind_period);
    S->gust_timer -= S->dt;
    if (S->gust_timer <= 0.0f) {
        S->gust_target = rng_range(&S->ramb, 0.25f, 1.0f);
        S->gust_timer = rng_range(&S->ramb, 3.0f, 9.0f);
    }
    S->gust += (S->gust_target - S->gust) * S->k_gust;
    center = 180.0f * exp2f(3.0f * (0.5f + 0.5f * sin_cyc(S, S->wind_ph)) + 0.8f * (S->gust - 0.5f));
    q = 1.4f + 0.8f * S->gust;
    svf_design(&S->wc_l, center * 0.92f, q, S->sr);
    svf_design(&S->wc_r, center * 1.09f, q, S->sr);
    amp = WIND_GAIN * (0.35f + 0.65f * S->gust) * S->mix.wind * lerpf(0.8f, 1.1f, S->inten)
        * sqrtf(500.0f / center);
    S->wind_a0 = S->wind_a1;
    S->wind_a1 = amp;
}

static void render_wind(synth *S, float *bl, float *br)
{
    float a = S->wind_a0;
    const float da = (S->wind_a1 - S->wind_a0) * (1.0f / (float)SYN_BLOCK);
    int i;
    for (i = 0; i < SYN_BLOCK; i++) {
        float l = svf_bpn(&S->wc_l, &S->ws_l, noise_next(&S->nz1));
        float r = svf_bpn(&S->wc_r, &S->ws_r, noise_next(&S->nz2));
        a += da;
        bl[i] += l * a;
        br[i] += r * a;
    }
}

static void swell_start(synth *S, float peak, float rise, float fc0, float fc1)
{
    float u = clampf(S->sw_lvl / (peak > 1e-6f ? peak : 1e-6f), 0.0f, 1.0f);
    S->sw_active = 1;
    S->sw_rise = rise;
    S->sw_tau = 2.2f;
    S->sw_peak = peak;
    S->sw_fc0 = fc0;
    S->sw_fc1 = fc1;
    /* a retrigger continues from the current level instead of dipping to silence */
    S->sw_t = rise * (2.0f / SYN_PI) * asinf(sqrtf(u));
}

static void ctl_swell(synth *S)
{
    float target = 0.0f, fc;
    S->sw_a0 = S->sw_a1;
    if (!S->sw_active && S->sw_lvl < 1e-5f) { S->sw_a1 = 0.0f; S->sw_lvl = 0.0f; return; }
    if (S->sw_active) {
        float s;
        S->sw_t += S->dt;
        if (S->sw_t < S->sw_rise) {
            s = sinf(0.5f * SYN_PI * S->sw_t / S->sw_rise);
            target = s * s;
        } else {
            target = expf(-(S->sw_t - S->sw_rise) / S->sw_tau);
            if (S->sw_t > S->sw_rise + 8.0f * S->sw_tau) S->sw_active = 0;
        }
        target *= S->sw_peak;
    }
    S->sw_lvl += (target - S->sw_lvl) * S->k_swell;    /* smooth retriggers */
    fc = S->sw_fc0 * powf(S->sw_fc1 / S->sw_fc0, clampf(S->sw_t / S->sw_rise, 0.0f, 1.0f));
    svf_design(&S->swc, fc, 2.0f, S->sr);
    S->sw_a1 = S->sw_lvl * SWELL_GAIN * sqrtf(500.0f / fc);   /* constant loudness across the sweep */
}

static void render_swell(synth *S, float *bl, float *br)
{
    float a = S->sw_a0;
    const float da = (S->sw_a1 - S->sw_a0) * (1.0f / (float)SYN_BLOCK);
    int i;
    if (S->sw_a0 <= 0.0f && S->sw_a1 <= 0.0f) return;
    for (i = 0; i < SYN_BLOCK; i++) {
        float l = svf_bpn(&S->swc, &S->sws_l, noise_next(&S->nz1));
        float r = svf_bpn(&S->swc, &S->sws_r, noise_next(&S->nz2));
        a += da;
        bl[i] += l * a;
        br[i] += r * a;
    }
}

/* ============================================================================================== */
/* Chorus, reverb, master                                                                         */
/* ============================================================================================== */
static void ctl_chorus(synth *S)
{
    float base = 0.013f * S->sr, depth = 0.0035f * S->sr;
    S->ch_ph1 = wrap01(S->ch_ph1 + 0.11f * S->dt);
    S->ch_ph2 = wrap01(S->ch_ph2 + 0.037f * S->dt);
    S->ch_d0[0] = S->ch_d1[0];
    S->ch_d0[1] = S->ch_d1[1];
    S->ch_d1[0] = base + depth * (0.75f * sin_cyc(S, S->ch_ph1) + 0.25f * sin_cyc(S, S->ch_ph2));
    S->ch_d1[1] = base + depth * (0.75f * sin_cyc(S, S->ch_ph1 + 0.25f) + 0.25f * sin_cyc(S, S->ch_ph2 + 0.5f));
}

/* in place: x = 0.8 * x + 0.5 * x(t - d(t)) per channel */
static void render_chorus(synth *S, float *xl, float *xr)
{
    float dl = S->ch_d0[0], dr = S->ch_d0[1];
    const float sl = (S->ch_d1[0] - S->ch_d0[0]) * (1.0f / (float)SYN_BLOCK);
    const float sr = (S->ch_d1[1] - S->ch_d0[1]) * (1.0f / (float)SYN_BLOCK);
    const uint32_t mask = S->ch_mask;
    uint32_t w = S->ch_w;
    int i;
    for (i = 0; i < SYN_BLOCK; i++) {
        int il, ir;
        float fl, fr, a, b, yl, yr;
        S->ch_l[w & mask] = xl[i];
        S->ch_r[w & mask] = xr[i];
        dl += sl; dr += sr;
        il = (int)dl; fl = dl - (float)il;
        ir = (int)dr; fr = dr - (float)ir;
        a = S->ch_l[(w - (uint32_t)il) & mask]; b = S->ch_l[(w - (uint32_t)il - 1u) & mask];
        yl = a + (b - a) * fl;
        a = S->ch_r[(w - (uint32_t)ir) & mask]; b = S->ch_r[(w - (uint32_t)ir - 1u) & mask];
        yr = a + (b - a) * fr;
        xl[i] = 0.8f * xl[i] + 0.5f * yl;
        xr[i] = 0.8f * xr[i] + 0.5f * yr;
        w++;
    }
    S->ch_w = w;
}

static float ap_tick(allpass *a, float x)
{
    float vd = a->buf[(a->w - a->len) & a->mask];
    float v = x + a->g * vd;
    a->buf[a->w & a->mask] = v;
    a->w++;
    return vd - a->g * v;
}

static void ctl_reverb(synth *S)
{
    int k;
    for (k = 0; k < FDN_N; k++) {
        fdn_line *l = &S->line[k];
        l->ph = wrap01(l->ph + l->hz * S->dt);
        l->d0 = l->d1;
        l->d1 = l->len + l->depth * sin_cyc(S, l->ph);
    }
}

static void render_reverb(synth *S, const float *inl, const float *inr, float *outl, float *outr)
{
    float dcur[FDN_N], dstep[FDN_N];
    const float hpa = S->rv_hp_a, lpa = S->rv_lp_a, damp = S->rv_damp_a;
    int i, k, d;
    for (k = 0; k < FDN_N; k++) {
        dcur[k] = S->line[k].d0;
        dstep[k] = (S->line[k].d1 - S->line[k].d0) * (1.0f / (float)SYN_BLOCK);
    }
    for (i = 0; i < SYN_BLOCK; i++) {
        float xl = inl[i], xr = inr[i], y[FDN_N], a, b;
        /* input conditioning: high-pass ~110 Hz (no boomy tail), low-pass ~6 kHz (dark, no hiss) */
        S->rv_hpl += hpa * (xl - S->rv_hpl); xl -= S->rv_hpl;
        S->rv_hpr += hpa * (xr - S->rv_hpr); xr -= S->rv_hpr;
        S->rv_lpl += lpa * (xl - S->rv_lpl); xl = S->rv_lpl;
        S->rv_lpr += lpa * (xr - S->rv_lpr); xr = S->rv_lpr;
        for (d = 0; d < N_DIFF; d++) { xl = ap_tick(&S->apl[d], xl); xr = ap_tick(&S->apr[d], xr); }
        for (k = 0; k < FDN_N; k++) {          /* modulated fractional read + damping */
            fdn_line *l = &S->line[k];
            float dd = dcur[k];
            int di = (int)dd;
            float fr = dd - (float)di;
            uint32_t r0 = (l->w - (uint32_t)di) & l->mask;
            float v;
            dcur[k] += dstep[k];
            a = l->buf[r0];
            b = l->buf[(r0 - 1u) & l->mask];
            v = a + (b - a) * fr;
            l->lp += damp * (v - l->lp);
            y[k] = l->lp;
        }
        outl[i] = y[0] - y[1] + y[2] - y[3] + y[4] - y[5] + y[6] - y[7];
        outr[i] = y[0] + y[1] - y[2] - y[3] + y[4] + y[5] - y[6] - y[7];
        /* 8-point fast Hadamard transform (the 1/sqrt(8) is folded into the line gains) */
        for (k = 0; k < 8; k += 2) { a = y[k]; b = y[k + 1]; y[k] = a + b; y[k + 1] = a - b; }
        for (k = 0; k < 8; k += 4) {
            a = y[k];     b = y[k + 2]; y[k] = a + b;     y[k + 2] = a - b;
            a = y[k + 1]; b = y[k + 3]; y[k + 1] = a + b; y[k + 3] = a - b;
        }
        for (k = 0; k < 4; k++) { a = y[k]; b = y[k + 4]; y[k] = a + b; y[k + 4] = a - b; }
        for (k = 0; k < FDN_N; k++) {
            fdn_line *l = &S->line[k];
            float in = (k & 1) ? xr : xl;
            if (k & 2) in = -in;
            l->buf[l->w & l->mask] = y[k] * l->g + in;
            l->w++;
        }
    }
}

static void render_master(synth *S, const float *dl, const float *dr, const float *wl, const float *wr,
                          float wet, float *out)
{
    float g = S->g0;
    const float gs = (S->g1 - S->g0) * (1.0f / (float)SYN_BLOCK);
    int i;
    for (i = 0; i < SYN_BLOCK; i++) {
        float l = (dl[i] + wl[i] * wet) * MASTER_GAIN, r = (dr[i] + wr[i] * wet) * MASTER_GAIN, yl, yr, pk, lg;
        yl = l - S->dc_xl + S->dc_r * S->dc_yl; S->dc_xl = l; S->dc_yl = yl;   /* DC blocker */
        yr = r - S->dc_xr + S->dc_r * S->dc_yr; S->dc_xr = r; S->dc_yr = yr;
        S->mlp_l += S->mlp_a * (yl - S->mlp_l); yl = S->mlp_l;                 /* gentle top roll-off */
        S->mlp_r += S->mlp_a * (yr - S->mlp_r); yr = S->mlp_r;
        g += gs;
        yl = soft_sat(yl * g);
        yr = soft_sat(yr * g);
        pk = fabsf(yl) > fabsf(yr) ? fabsf(yl) : fabsf(yr);                     /* instant-attack limiter */
        S->lim_env *= S->lim_rel;
        if (pk > S->lim_env) S->lim_env = pk;
        lg = S->lim_env > LIM_THR ? LIM_THR / S->lim_env : 1.0f;
        yl *= lg; yr *= lg;
        out[2 * i]     = clampf(yl, -0.95f, 0.95f);
        out[2 * i + 1] = clampf(yr, -0.95f, 0.95f);
    }
}

/* clear every recursive state (used if a non-finite value ever shows up) */
static void reset_effects(synth *S)
{
    int k, v;
    size_t n;
    for (k = 0; k < FDN_N; k++) { memset(S->line[k].buf, 0, (S->line[k].mask + 1u) * sizeof(float)); S->line[k].lp = 0.0f; }
    for (k = 0; k < N_DIFF; k++) {
        memset(S->apl[k].buf, 0, (S->apl[k].mask + 1u) * sizeof(float));
        memset(S->apr[k].buf, 0, (S->apr[k].mask + 1u) * sizeof(float));
    }
    n = (size_t)S->ch_mask + 1u;
    memset(S->ch_l, 0, n * sizeof(float));
    memset(S->ch_r, 0, n * sizeof(float));
    for (v = 0; v < N_PAD; v++) { memset(&S->pad[v].fl, 0, sizeof(svf_s)); memset(&S->pad[v].fr, 0, sizeof(svf_s)); }
    for (v = 0; v < N_BELL + N_BELL_FADE; v++) S->bell[v].lp_z = 0.0f;
    memset(&S->ws_l, 0, sizeof(svf_s)); memset(&S->ws_r, 0, sizeof(svf_s));
    memset(&S->sws_l, 0, sizeof(svf_s)); memset(&S->sws_r, 0, sizeof(svf_s));
    S->rv_hpl = S->rv_hpr = S->rv_lpl = S->rv_lpr = 0.0f;
    S->dc_xl = S->dc_yl = S->dc_xr = S->dc_yr = 0.0f;
    S->mlp_l = S->mlp_r = 0.0f;
    S->lim_env = 0.0f;
}

/* ============================================================================================== */
/* Events                                                                                         */
/* ============================================================================================== */
static void ev_bell(synth *S, float freq, float mr, float idx0, float floor_, float idx_tau,
                    float p2r, float p2a, float p2tau, float att, float tau, float gain, float pan,
                    float send, float delay)
{
    bell_params b;
    memset(&b, 0, sizeof b);
    b.freq = freq; b.mod_ratio = mr; b.idx0 = idx0; b.idx_floor = floor_; b.idx_tau = idx_tau;
    b.p2_ratio = p2r; b.p2_amp = p2a; b.p2_tau = p2tau; b.att = att; b.tau = tau;
    b.gain = gain; b.pan = pan; b.send = send; b.delay = delay; b.is_event = 1;
    bell_start(S, &b);
}

static void handle_event(synth *S, int kind, float strength)
{
    static const float MIN_GAP[N_EVKIND] = { 0.08f, 0.5f, 0.5f, 0.4f, 0.25f, 0.3f, 0.8f };
    const harmony *H = &S->harm;
    int pcs[6], n, j;
    float a;
    if (kind < 0 || kind >= N_EVKIND) return;
    if (S->time - S->ev_last[kind] < (double)MIN_GAP[kind]) return;   /* no machine-gun repeats */
    S->ev_last[kind] = S->time;
    a = 0.3f + 0.7f * clampf(strength, 0.0f, 1.0f);
    n = chord_pcs(S, pcs);
    switch (kind) {
    case SYN_EV_SELECT: {            /* soft glassy click-bell on a chord tone */
        int note = note_at_or_above(pcs[S->sel_rot++ % (unsigned)n], H->bell_base + 10);
        ev_bell(S, mtof((float)note), 3.0f, 1.1f, 0.04f, 0.05f, 5.43f, 0.30f, 0.006f, 0.0015f, 0.38f,
                0.060f * a, rng_range(&S->ramb, -0.3f, 0.3f), 0.35f, 0.0f);
        break;
    }
    case SYN_EV_ENTER_GALAXY:        /* slow swell into a new chord (the chord change itself is made by */
    case SYN_EV_ENTER_SOLAR: {       /* seq_chords as soon as the last chord is >= 2.5 s old)          */
        int galaxy = kind == SYN_EV_ENTER_GALAXY;
        if (galaxy) swell_start(S, a, 2.8f, 220.0f, 1600.0f);
        else        swell_start(S, 0.65f * a, 2.2f, 400.0f, 2600.0f);
        S->bloom_tgt = clampf(S->bloom_tgt + (galaxy ? 1.1f : 0.75f) * a, 0.0f, 1.4f);
        if (galaxy) S->boost_tgt = clampf(S->boost_tgt + 0.6f * a, 0.0f, 0.9f);
        if (S->enter_pending != 2) S->enter_pending = galaxy ? 2 : 1;
        S->enter_amp = a > S->enter_amp ? a : S->enter_amp;
        break;
    }
    case SYN_EV_DISCOVERY: {         /* bright ascending chime triad */
        int tri[3], best = -1, x, y, z, n0, n1, n2;
        float bd = 1e9f;
        if (n >= 3) {
            for (x = 0; x < n; x++)
                for (y = x + 1; y < n; y++)
                    for (z = y + 1; z < n; z++) {
                        float d = pcset_dissonance((1 << pcs[x]) | (1 << pcs[y]) | (1 << pcs[z]));
                        if (d < bd) { bd = d; best = x * 36 + y * 6 + z; }
                    }
            tri[0] = pcs[best / 36]; tri[1] = pcs[(best / 6) % 6]; tri[2] = pcs[best % 6];
        } else {
            tri[0] = (H->root_pc + H->pen[0]) % 12;
            tri[1] = (H->root_pc + H->pen[2 % H->npen]) % 12;
            tri[2] = (H->root_pc + H->pen[4 % H->npen]) % 12;
        }
        n0 = note_at_or_above(tri[0], H->bell_base + 5);
        n1 = note_at_or_above(tri[1], n0 + 1);
        n2 = note_at_or_above(tri[2], n1 + 1);
        ev_bell(S, mtof((float)n0), 2.0f, 1.5f, 0.1f, 0.3f, 4.0f, 0.12f, 0.4f, 0.002f, 2.6f, 0.045f * a * 0.85f, -0.45f, 0.55f, 0.0f);
        ev_bell(S, mtof((float)n1), 2.0f, 1.5f, 0.1f, 0.3f, 4.0f, 0.12f, 0.4f, 0.002f, 2.6f, 0.045f * a * 0.92f, 0.0f, 0.55f, 0.14f);
        ev_bell(S, mtof((float)n2), 2.0f, 1.5f, 0.1f, 0.3f, 4.0f, 0.12f, 0.4f, 0.002f, 2.8f, 0.045f * a, 0.45f, 0.55f, 0.28f);
        ev_bell(S, mtof((float)(n2 + 12)), 1.0f, 0.4f, 0.05f, 0.3f, 2.0f, 0.05f, 0.3f, 0.003f, 1.8f, 0.02f * a, 0.6f, 0.7f, 0.42f);
        break;
    }
    case SYN_EV_BLOCKED: {           /* low muted gong: inharmonic FM, pitch sag, low-passed */
        bell_params b;
        memset(&b, 0, sizeof b);
        b.freq = mtof((float)note_at_or_above(H->root_pc, 40));
        b.mod_ratio = 1.41f; b.idx0 = 1.8f; b.idx_floor = 0.3f; b.idx_tau = 0.15f;
        b.p2_ratio = 0.5f; b.p2_amp = 0.5f; b.p2_tau = 1.4f;
        b.att = 0.014f; b.tau = 1.6f; b.glide0 = 0.03f; b.glide_tau = 0.2f; b.lp_hz = 650.0f;
        b.gain = 0.12f * a; b.pan = 0.0f; b.send = 0.45f; b.is_event = 1;
        bell_start(S, &b);
        break;
    }
    case SYN_EV_RING: {              /* consonant shimmer: fast rising arpeggio of chord tones */
        int note = H->bell_base - 3;
        for (j = 0; j < 6; j++) {
            note = note_at_or_above(pcs[j % n], note + 1);
            ev_bell(S, mtof((float)note), 2.0f, 0.35f, 0.05f, 0.3f, 3.0f, 0.05f, 0.5f, 0.003f,
                    2.2f - 0.15f * (float)j, 0.032f * a * (1.0f - 0.07f * (float)j), -0.6f + 0.24f * (float)j,
                    0.65f, 0.055f * (float)j);
        }
        break;
    }
    case SYN_EV_WARNING: {           /* two soft low tones, a falling fourth/fifth */
        bell_params b;
        int n1 = note_at_or_above((H->root_pc + (H->fifth ? H->fifth : 7)) % 12, 50);
        int n2 = note_at_or_above(H->root_pc, n1 - 11);
        memset(&b, 0, sizeof b);
        b.mod_ratio = 1.0f; b.idx0 = 0.9f; b.idx_floor = 0.35f; b.idx_tau = 0.5f;
        b.p2_ratio = 2.0f; b.p2_amp = 0.2f; b.p2_tau = 0.6f;
        b.att = 0.02f; b.tau = 0.55f; b.lp_hz = 1400.0f; b.send = 0.35f; b.is_event = 1;
        b.freq = mtof((float)n1); b.gain = 0.09f * a; b.pan = -0.1f; b.delay = 0.0f;
        bell_start(S, &b);
        b.freq = mtof((float)n2); b.pan = 0.1f; b.delay = 0.42f;
        bell_start(S, &b);
        break;
    }
    default:
        break;
    }
}

/* ============================================================================================== */
/* Parameters from the main thread                                                                */
/* ============================================================================================== */
static long mood_pack(int root, int scale, float inten)
{
    long q;
    if (!(inten >= 0.0f)) inten = 0.0f;   /* also catches NaN */
    if (inten > 1.0f) inten = 1.0f;
    q = (long)(inten * 65535.0f + 0.5f);
    return (long)clampi(root, 0, 127) | ((long)clampi(scale, 0, 4) << 7) | (q << 10) | (1L << 26);
}

/* A mood set before anything was rendered (the usual "create, set mood, start audio") starts the music
 * directly in that mood instead of cross-fading away from the default one. */
static void restart_music(synth *S)
{
    memset(S->pad, 0, sizeof S->pad);
    memset(S->drone, 0, sizeof S->drone);
    S->chord_n = 0;
    S->chord_mask = S->prev_chord_mask = 0;
    S->drone_cur = 0;
    S->drone_pending = 0;
    drone_start(S, &S->drone[0], S->harm.drone_note, 1.0f / 6.0f);
    S->phrase_pos = -1;
    chord_change(S, 0, 1);
    S->inten = S->inten_target;
}

static void apply_mood(synth *S, long w)
{
    int root = (int)(w & 127), scale = (int)((w >> 7) & 7);
    int old_pc = S->harm.root_pc, old_scale = S->harm.scale_id;
    S->inten_target = (float)((w >> 10) & 0xFFFF) * (1.0f / 65535.0f);
    if (!S->started) S->inten = S->inten_target;
    if (root == S->harm.key && scale == S->harm.scale_id) return;
    harmony_build(S, root, scale);
    if (S->harm.root_pc != old_pc || S->harm.scale_id != old_scale) {
        if (!S->started) { restart_music(S); return; }
        S->harm_changed = 1;
        drone_retarget(S);
    }
}

static void apply_seed(synth *S, uint64_t seed)
{
    syn_rng r;
    r.s = seed;
    S->pat_seed = rng_u64(&r);
    S->rpat.s = rng_u64(&r);
    S->rchord.s = rng_u64(&r);
    gen_motifs(S);
    harmony_build(S, S->harm.key, S->harm.scale_id);   /* the bell subset tie-break depends on the seed */
    if (!S->bs.active && S->bs.wait > 2.0f) S->bs.wait = 2.0f;   /* let the new pattern be heard soon */
}

static int evq_push(synth *S, int kind, float strength)
{
    long pos = syn_load(&S->evq_head);
    for (;;) {
        syn_evcell *c = &S->evq[(unsigned long)pos & (EVQ_SIZE - 1)];
        long seq = syn_load(&c->seq);
        long dif = (long)((unsigned long)seq - (unsigned long)pos);
        if (dif == 0) {
            if (syn_cas(&S->evq_head, pos, (long)((unsigned long)pos + 1u)) == pos) {
                c->kind = kind;
                c->strength = strength;
                syn_store(&c->seq, (long)((unsigned long)pos + 1u));
                return 1;
            }
            pos = syn_load(&S->evq_head);
        } else if (dif < 0) {
            return 0;                                    /* full: drop the event */
        } else {
            pos = syn_load(&S->evq_head);
        }
    }
}

static int evq_pop(synth *S, int *kind, float *strength)
{
    long pos = S->evq_tail;
    syn_evcell *c = &S->evq[(unsigned long)pos & (EVQ_SIZE - 1)];
    long seq = syn_load(&c->seq);
    if (seq != (long)((unsigned long)pos + 1u)) return 0;
    *kind = c->kind;
    *strength = c->strength;
    syn_store(&c->seq, (long)((unsigned long)pos + (unsigned long)EVQ_SIZE));
    S->evq_tail = (long)((unsigned long)pos + 1u);
    return 1;
}

static void poll_shared(synth *S, int frozen)
{
    long vb = syn_load(&S->vol_bits), mw, g;
    int32_t vi = (int32_t)vb;
    float v;
    int kind, guard;
    float st;
    memcpy(&v, &vi, sizeof v);
    S->vol_target = v * v;                               /* squared (perceptual) taper */
    S->mute_target = syn_load(&S->muted) != 0;
    mw = syn_load(&S->mood_word);
    if (mw != S->mood_seen) { S->mood_seen = mw; apply_mood(S, mw); }
    g = syn_load(&S->seed_gen);
    if (g != S->gen_seen) { S->gen_seen = g; apply_seed(S, (uint64_t)syn_load64(&S->seed_val)); }
    for (guard = 0; guard < EVQ_SIZE && evq_pop(S, &kind, &st); guard++)
        if (!frozen) handle_event(S, kind, st);
}

/* ============================================================================================== */
/* Control step and block rendering                                                               */
/* ============================================================================================== */
static void seq_form(synth *S)
{
    S->section_timer -= S->dt;
    if (S->section_timer <= 0.0f) {
        int next = rng_int(&S->rpat, 3);
        if (next >= S->section) next++;
        S->section = next;
        S->mix_target = SECTIONS[next];
        S->section_timer = rng_range(&S->rpat, 70.0f, 150.0f);
    }
    S->mix.pad     += (S->mix_target.pad     - S->mix.pad)     * S->k_mix;
    S->mix.bells   += (S->mix_target.bells   - S->mix.bells)   * S->k_mix;
    S->mix.shimmer += (S->mix_target.shimmer - S->mix.shimmer) * S->k_mix;
    S->mix.wind    += (S->mix_target.wind    - S->mix.wind)    * S->k_mix;
    S->mix.drone   += (S->mix_target.drone   - S->mix.drone)   * S->k_mix;
    S->mix.bright  += (S->mix_target.bright  - S->mix.bright)  * S->k_mix;
}

static void seq_chords(synth *S)
{
    S->since_chord += S->dt;
    S->chord_timer -= S->dt;
    if (S->enter_pending) {                    /* "enter" swell: new chord as soon as allowed */
        if (S->since_chord >= 2.5f) enter_chord(S);
        return;
    }
    if (S->harm_changed) {                     /* new key / scale: re-harmonise soon, from "home" */
        S->harm_changed = 0;
        S->phrase_pos = -1;
        if (S->chord_timer > 1.5f) S->chord_timer = 1.5f;
    }
    if (S->chord_timer <= 0.0f && S->since_chord >= 4.0f) chord_change(S, 0, 0);
}

static void control_step(synth *S)
{
    float st, mg;
    S->inten += (S->inten_target - S->inten) * S->k_inten;
    S->vol += (S->vol_target - S->vol) * S->k_vol;
    if (S->mute_target) { S->mute_gain -= S->dt * 2.0f; if (S->mute_gain < 0.0f) S->mute_gain = 0.0f; }
    else                { S->mute_gain += S->dt * 2.0f; if (S->mute_gain > 1.0f) S->mute_gain = 1.0f; }
    if (S->start_t < 4.0f) S->start_t += S->dt;
    S->bloom += (S->bloom_tgt - S->bloom) * S->k_rise;            /* rise over ~1.5 s ...      */
    S->drone_boost += (S->boost_tgt - S->drone_boost) * S->k_rise;
    S->bloom_tgt *= S->dec_bloom;                                  /* ... then fade over 6-8 s  */
    S->boost_tgt *= S->dec_boost;

    seq_form(S);
    seq_chords(S);
    seq_bells(S);

    ctl_drone(S);
    ctl_pads(S);
    ctl_bells(S);
    ctl_shimmer(S);
    ctl_wind(S);
    ctl_swell(S);
    ctl_chorus(S);
    ctl_reverb(S);

    st = clampf(S->start_t / 4.0f, 0.0f, 1.0f);
    mg = S->mute_gain;
    S->g0 = S->g1;
    S->g1 = S->vol * (mg * mg * (3.0f - 2.0f * mg)) * (st * st * (3.0f - 2.0f * st));
    S->time += (double)S->dt;
    S->started = 1;
}

static void render_block(synth *S, float *out)
{
    float dl[SYN_BLOCK], dr[SYN_BLOCK], sl[SYN_BLOCK], sr[SYN_BLOCK];
    float cl[SYN_BLOCK], cr[SYN_BLOCK], tl[SYN_BLOCK], tr[SYN_BLOCK], wl[SYN_BLOCK], wr[SYN_BLOCK];
    const unsigned lm = S->layer_mask;
    float chk = 0.0f;
    int i, restart = 0;

    {
        /* synth_restart (an audio device came back after a gap): fade in from silence like the first start, and drop the
           UI events queued while nothing was rendered (a burst of stale bells otherwise) */
        const long rg = syn_load(&S->restart_gen);
        if (rg != S->restart_seen) {
            S->restart_seen = rg;
            S->start_t = 0.0f;
            S->g0 = S->g1 = 0.0f;
            restart = 1;
        }
    }
    poll_shared(S, restart || (S->mute_target && S->mute_gain <= 0.0f));
    if (S->mute_target && S->mute_gain <= 0.0f) {      /* fully muted: freeze the music, output silence */
        memset(out, 0, sizeof(float) * 2 * SYN_BLOCK);
        S->g0 = S->g1 = 0.0f;
        return;
    }
    control_step(S);

    memset(dl, 0, sizeof dl); memset(dr, 0, sizeof dr);
    memset(sl, 0, sizeof sl); memset(sr, 0, sizeof sr);
    memset(cl, 0, sizeof cl); memset(cr, 0, sizeof cr);

    /* drone: dry + a little reverb */
    memset(tl, 0, sizeof tl); memset(tr, 0, sizeof tr);
    render_drone(S, tl, tr);
    if (lm & 1u)
        for (i = 0; i < SYN_BLOCK; i++) {
            dl[i] += tl[i]; dr[i] += tr[i];
            sl[i] += tl[i] * SEND_DRONE; sr[i] += tr[i] * SEND_DRONE;
        }
    /* pad and shimmer share the chorus */
    if (lm & 2u) render_pads(S, cl, cr);
    else { memset(tl, 0, sizeof tl); memset(tr, 0, sizeof tr); render_pads(S, tl, tr); }
    memset(tl, 0, sizeof tl); memset(tr, 0, sizeof tr);
    render_shimmer(S, tl, tr);
    if (lm & 8u)
        for (i = 0; i < SYN_BLOCK; i++) {
            cl[i] += 0.35f * tl[i]; cr[i] += 0.35f * tr[i];
            sl[i] += SEND_SHIM * tl[i]; sr[i] += SEND_SHIM * tr[i];
        }
    render_chorus(S, cl, cr);
    for (i = 0; i < SYN_BLOCK; i++) {
        dl[i] += cl[i]; dr[i] += cr[i];
        sl[i] += SEND_PAD * cl[i]; sr[i] += SEND_PAD * cr[i];
    }
    /* bells and event voices (per-voice pan and send) */
    render_bells(S, dl, dr, sl, sr, (lm & 4u) != 0, (lm & 32u) != 0);
    /* solar wind and the enter swell */
    memset(tl, 0, sizeof tl); memset(tr, 0, sizeof tr);
    render_wind(S, tl, tr);
    if (!(lm & 16u)) { memset(tl, 0, sizeof tl); memset(tr, 0, sizeof tr); }
    if (lm & 32u) render_swell(S, tl, tr);
    else { memset(wl, 0, sizeof wl); memset(wr, 0, sizeof wr); render_swell(S, wl, wr); }
    for (i = 0; i < SYN_BLOCK; i++) {
        dl[i] += 0.7f * tl[i]; dr[i] += 0.7f * tr[i];
        sl[i] += SEND_WIND * tl[i]; sr[i] += SEND_WIND * tr[i];
    }
    render_reverb(S, sl, sr, wl, wr);

    /* NaN / Inf / runaway guard on the buses (cannot happen by design; if it ever does, the recursive
     * states are cleared so it cannot persist, and the device never receives it) */
    for (i = 0; i < SYN_BLOCK; i++) chk += dl[i] * dl[i] + dr[i] * dr[i] + wl[i] * wl[i] + wr[i] * wr[i];
    if (!(chk < 1e6f)) {
        reset_effects(S);
        memset(out, 0, sizeof(float) * 2 * SYN_BLOCK);
        return;
    }
    render_master(S, dl, dr, wl, wr, (lm & 64u) ? WET_GAIN : 0.0f, out);
}

/* ============================================================================================== */
/* Public API                                                                                     */
/* ============================================================================================== */
static uint32_t pow2_at_least(uint32_t n)
{
    uint32_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

synth *synth_create(uint32_t sample_rate, uint64_t seed)
{
    /* reverb geometry at 48 kHz (scaled to the actual rate) */
    static const float LINE_MS[FDN_N] = { 37.02f, 43.98f, 51.60f, 59.23f, 67.77f, 77.10f, 88.98f, 101.27f };
    static const float DIFF_L_MS[N_DIFF] = { 4.77f, 3.60f, 12.73f, 9.31f };
    static const float DIFF_R_MS[N_DIFF] = { 5.02f, 3.90f, 11.90f, 8.52f };
    const float t60 = 8.5f;
    synth *S;
    uint32_t sr, line_cap[FDN_N], apl_cap[N_DIFF], apr_cap[N_DIFF], ch_cap, total = 0, k;
    float *mem, fs;
    syn_rng r;
    long mood;
    int i;

    sr = sample_rate < 8000u ? 8000u : (sample_rate > 192000u ? 192000u : sample_rate);
    fs = (float)sr / 48000.0f;
    S = (synth *)calloc(1, sizeof *S);
    if (!S) return NULL;
    S->sr = (float)sr;
    S->dt = (float)SYN_BLOCK / S->sr;
    S->ph_per_hz = 4294967296.0 / (double)sr;

    /* delay memory, one allocation */
    for (k = 0; k < FDN_N; k++) {
        float len = LINE_MS[k] * 48.0f * fs, depth = (3.0f + 1.2f * (float)k) * fs;
        line_cap[k] = pow2_at_least((uint32_t)(len + depth) + 4u);
        total += line_cap[k];
    }
    for (k = 0; k < N_DIFF; k++) {
        apl_cap[k] = pow2_at_least((uint32_t)(DIFF_L_MS[k] * 48.0f * fs) + 2u);
        apr_cap[k] = pow2_at_least((uint32_t)(DIFF_R_MS[k] * 48.0f * fs) + 2u);
        total += apl_cap[k] + apr_cap[k];
    }
    ch_cap = pow2_at_least((uint32_t)(0.03f * S->sr) + 4u);
    total += 2u * ch_cap;
    mem = (float *)calloc(total, sizeof(float));
    if (!mem) { free(S); return NULL; }
    S->mem = mem;
    for (k = 0; k < FDN_N; k++) {
        fdn_line *l = &S->line[k];
        l->buf = mem; mem += line_cap[k];
        l->mask = line_cap[k] - 1u;
        l->len = (float)(int)(LINE_MS[k] * 48.0f * fs);
        l->depth = (3.0f + 1.2f * (float)k) * fs;
        l->hz = 0.09f + 0.07f * (float)k;
        l->ph = 0.125f * (float)k;
        l->d0 = l->d1 = l->len;
        /* T60 gain for this length, times the Hadamard normalisation 1/sqrt(8) */
        l->g = powf(10.0f, -3.0f * l->len / (S->sr * t60)) * 0.35355339f;
    }
    for (k = 0; k < N_DIFF; k++) {
        S->apl[k].buf = mem; mem += apl_cap[k];
        S->apl[k].mask = apl_cap[k] - 1u;
        S->apl[k].len = (uint32_t)(DIFF_L_MS[k] * 48.0f * fs);
        S->apl[k].g = 0.6f;
        S->apr[k].buf = mem; mem += apr_cap[k];
        S->apr[k].mask = apr_cap[k] - 1u;
        S->apr[k].len = (uint32_t)(DIFF_R_MS[k] * 48.0f * fs);
        S->apr[k].g = 0.6f;
    }
    S->ch_l = mem; mem += ch_cap;
    S->ch_r = mem; mem += ch_cap;
    S->ch_mask = ch_cap - 1u;
    S->ch_d0[0] = S->ch_d1[0] = S->ch_d0[1] = S->ch_d1[1] = 0.013f * S->sr;

    build_tables(S);

    /* filters and smoothing constants */
    S->rv_hp_a = onepole_a(110.0f, S->sr);
    S->rv_lp_a = onepole_a(6000.0f, S->sr);
    S->rv_damp_a = onepole_a(7500.0f, S->sr);
    S->dc_r = 1.0f - SYN_TWO_PI * 10.0f / S->sr;
    S->mlp_a = onepole_a(12000.0f, S->sr);
    S->lim_rel = expf(-1.0f / (0.3f * S->sr));
    S->k_inten = smooth_k(S->dt, 3.0f);
    S->k_mix = smooth_k(S->dt, 12.0f);
    S->k_vol = smooth_k(S->dt, 0.05f);
    S->k_gust = smooth_k(S->dt, 2.5f);
    S->k_gain = smooth_k(S->dt, 0.1f);
    S->k_swell = smooth_k(S->dt, 0.05f);
    S->k_rise = smooth_k(S->dt, 1.5f);
    S->dec_bloom = expf(-S->dt / 6.0f);
    S->dec_boost = expf(-S->dt / 8.0f);

    /* shared state */
    {
        float one = 1.0f;
        int32_t bits;
        memcpy(&bits, &one, sizeof bits);
        S->vol_bits = (long)bits;
    }
    S->muted = 0;
    mood = mood_pack(45, 0, 0.35f);
    S->mood_word = mood;
    S->seed_gen = 0;
    S->seed_val = (long long)seed;
    S->evq_head = 0;
    for (i = 0; i < EVQ_SIZE; i++) S->evq[i].seq = i;
    S->evq_tail = 0;

    /* audio state */
    S->fifo_pos = SYN_BLOCK;
    S->vol = S->vol_target = 1.0f;
    S->mute_gain = 1.0f;
    S->layer_mask = 0x7Fu;
    r.s = seed ^ 0xA0761D6478BD642Full;
    S->ramb.s = rng_u64(&r);
    S->nz1 = (uint32_t)rng_u64(&r) | 1u;
    S->nz2 = (uint32_t)rng_u64(&r) | 1u;
    for (i = 0; i < N_EVKIND; i++) S->ev_last[i] = -1e9;
    S->harm.key = 45;                                    /* default mood: A, minor pentatonic */
    S->harm.scale_id = 0;
    apply_seed(S, seed);                                 /* builds the harmony too */
    S->mood_seen = mood;
    S->gen_seen = 0;
    S->inten = S->inten_target = 0.35f;

    S->section = rng_int(&S->rpat, 4);
    S->mix = S->mix_target = SECTIONS[S->section];
    S->section_timer = rng_range(&S->rpat, 60.0f, 120.0f);
    for (k = 0; k < N_DPART; k++) {
        S->dlfo[k] = rng_f(&S->ramb);
        S->dlfo_hz[k] = rng_range(&S->ramb, 0.008f, 0.04f);
    }
    S->drone_cur = 0;
    drone_start(S, &S->drone[0], S->harm.drone_note, 1.0f / 6.0f);
    S->phrase_pos = -1;
    S->phrase_len = 4;
    chord_change(S, 0, 1);
    S->bs.wait = rng_range(&S->ramb, 6.0f, 10.0f);
    for (k = 0; k < N_SHIM; k++) S->shim[k].wait = rng_range(&S->ramb, 2.0f, 12.0f);
    S->wind_period = rng_range(&S->ramb, 45.0f, 80.0f);
    S->wind_ph = rng_f(&S->ramb);
    S->gust = S->gust_target = 0.5f;
    S->sw_fc0 = 300.0f; S->sw_fc1 = 2000.0f; S->sw_rise = 2.5f;
    svf_design(&S->swc, 300.0f, 2.0f, S->sr);
    svf_design(&S->wc_l, 400.0f, 1.5f, S->sr);
    svf_design(&S->wc_r, 400.0f, 1.5f, S->sr);
    return S;
}

void synth_destroy(synth *S)
{
    if (!S) return;
    free(S->mem);
    free(S);
}

void synth_render(synth *S, float *out, uint32_t frames)
{
#if SYN_X86
    unsigned int csr;
#endif
    if (!out || frames == 0) return;
    if (!S) { memset(out, 0, sizeof(float) * 2u * frames); return; }
#if SYN_X86
    csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040u);           /* flush-to-zero + denormals-are-zero */
#endif
    while (frames > 0) {
        uint32_t n, avail;
        if (S->fifo_pos >= SYN_BLOCK) { render_block(S, S->fifo); S->fifo_pos = 0; }
        avail = (uint32_t)(SYN_BLOCK - S->fifo_pos);
        n = frames < avail ? frames : avail;
        memcpy(out, S->fifo + 2 * S->fifo_pos, sizeof(float) * 2u * n);
        out += 2u * n;
        frames -= n;
        S->fifo_pos += (int)n;
    }
#if SYN_X86
    _mm_setcsr(csr);
#endif
}

void synth_set_volume(synth *S, float v01)
{
    int32_t bits;
    if (!S) return;
    if (!(v01 >= 0.0f)) v01 = 0.0f;
    if (v01 > 1.0f) v01 = 1.0f;
    memcpy(&bits, &v01, sizeof bits);
    syn_store(&S->vol_bits, (long)bits);
}

void synth_set_muted(synth *S, bool muted)
{
    if (!S) return;
    syn_store(&S->muted, muted ? 1L : 0L);
}

bool synth_muted(const synth *S)
{
    return S ? syn_load(&S->muted) != 0 : true;
}

float synth_volume(const synth *S)
{
    int32_t bits;
    float v;
    if (!S) return 0.0f;
    bits = (int32_t)syn_load(&S->vol_bits);
    memcpy(&v, &bits, sizeof v);
    return v;
}

void synth_set_mood(synth *S, int root_midi, int scale_id, float intensity)
{
    if (!S) return;
    syn_store(&S->mood_word, mood_pack(root_midi, scale_id, intensity));
}

void synth_reseed(synth *S, uint64_t seed)
{
    if (!S) return;
    syn_store64(&S->seed_val, (long long)seed);
    (void)syn_incr(&S->seed_gen);
}

void synth_restart(synth *S)
{
    if (!S) return;
    (void)syn_incr(&S->restart_gen);
}

void synth_event(synth *S, synth_event_kind kind, float strength01)
{
    if (!S || (int)kind < 0 || (int)kind >= N_EVKIND) return;
    if (!(strength01 >= 0.0f)) strength01 = 0.5f;   /* NaN */
    (void)evq_push(S, (int)kind, strength01 > 1.0f ? 1.0f : strength01);
}

#ifdef SYNTH_TEST_HOOKS
/* Test-only helpers (not part of synth.h; call them only while synth_render is not running). */
void synth_test_layers(synth *S, unsigned mask) { S->layer_mask = mask; }
unsigned synth_test_chord_changes(const synth *S) { return S->chord_count; }
int synth_test_section(const synth *S) { return S->section; }
int synth_test_chord(const synth *S, int *notes, int cap)
{
    int i, n = S->chord_n < cap ? S->chord_n : cap;
    for (i = 0; i < n; i++) notes[i] = S->chord_note[i];
    return n;
}
/* ambient bell notes started so far; copies up to cap of the most recent (time, midi, patch) */
uint32_t synth_test_bell_log(const synth *S, float *t, int *midi, int *patch, int cap)
{
    uint32_t n = S->dbg_notes, i, first = n > 256u ? n - 256u : 0u;
    int k = 0;
    for (i = first; i < n && k < cap; i++, k++) {
        t[k] = S->dbg_t[i & 255u]; midi[k] = S->dbg_midi[i & 255u]; patch[k] = S->dbg_patch[i & 255u];
    }
    return n;
}
int synth_test_active_voices(const synth *S, int *pads, int *bells)
{
    int v, p = 0, b = 0;
    for (v = 0; v < N_PAD; v++) if (S->pad[v].stage != ENV_OFF) p++;
    for (v = 0; v < N_BELL + N_BELL_FADE; v++) if (S->bell[v].active) b++;
    *pads = p; *bells = b;
    return p + b;
}
#endif
