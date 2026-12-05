/* synth.h - procedural ambient "space music" (original, generated in real time; no recorded audio).
 * Runs on the audio thread via plat_audio_start; all setters are thread-safe (atomics) and cheap. */
#ifndef SYNTH_H
#define SYNTH_H

#include <stdint.h>
#include <stdbool.h>

typedef struct synth synth;

synth *synth_create(uint32_t sample_rate, uint64_t seed);
void   synth_destroy(synth *S);
/* Fill `frames` stereo frames (interleaved L R, range about -1..1). Called from the audio thread. */
void   synth_render(synth *S, float *out, uint32_t frames);

void   synth_set_volume(synth *S, float v01);       /* master volume 0..1 */
void   synth_set_muted(synth *S, bool muted);       /* fades out/in over ~0.5 s */
bool   synth_muted(const synth *S);
float  synth_volume(const synth *S);
/* Musical context: root note (MIDI number, e.g. 45 = A2), scale id (0 minor pentatonic, 1 dorian,
 * 2 lydian, 3 whole tone, 4 hirajoshi), intensity 0..1 (density/brightness), changed smoothly. */
void   synth_set_mood(synth *S, int root_midi, int scale_id, float intensity);
/* Seed the slow melodic patterns (e.g. from the input string / the selected solar system). */
void   synth_reseed(synth *S, uint64_t seed);
/* (leftovers) The output resumes after a gap (an audio device came back): the next block fades in from silence like
 * the first start and the UI events queued meanwhile are dropped. Volume and mute are kept. Thread-safe. */
void   synth_restart(synth *S);

typedef enum {
    SYN_EV_SELECT = 0,     /* soft click/bell */
    SYN_EV_ENTER_GALAXY,   /* swell + chord change */
    SYN_EV_ENTER_SOLAR,
    SYN_EV_DISCOVERY,      /* word found / notable insight: bright chime */
    SYN_EV_BLOCKED,        /* low muted tone */
    SYN_EV_RING,           /* consonant shimmer */
    SYN_EV_WARNING
} synth_event_kind;
void   synth_event(synth *S, synth_event_kind kind, float strength01);

#endif
