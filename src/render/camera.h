/* camera.h - free-flight camera in double precision with smooth focus flights.
 * Rendering is camera-relative ("relative to eye"): world positions are doubles; the renderer subtracts the
 * camera position in double precision before converting to float, so a universe of 1e6 units and planets of
 * 1e-3 units render without jitter. */
#ifndef CAMERA_H
#define CAMERA_H

#include <stdbool.h>
#include "platform.h"

typedef struct {
    double pos[3];           /* world position */
    double yaw, pitch;       /* radians; yaw 0 looks along -Z, pitch + looks up */
    double fov_y;            /* radians */
    double speed;            /* units per second (scaled automatically by distance to the nearest object) */
    double near_dist;        /* distance to the nearest object of interest, set by the app every frame */
    /* flight animation */
    bool   flying;
    double fly_t, fly_dur;
    double from_pos[3], to_pos[3];
    double from_yaw, to_yaw, from_pitch, to_pitch;
    /* orbit mode: rotate around a target with the right mouse button when a target is set */
    bool   has_target;
    double target[3];
} camera;

void camera_init(camera *c);
/* WASD/arrow keys move, Q/E down/up, Shift x5 speed, right mouse drag looks around, wheel changes speed.
 * ui_mouse/ui_keyboard: the UI owns that input this frame (camera ignores it). */
void camera_update(camera *c, const plat_input *in, double dt, bool ui_mouse, bool ui_keyboard);
/* Fly so that `target` is centred at `distance` from the camera, over `seconds` (smooth ease in/out). */
void camera_fly_to(camera *c, const double target[3], double distance, double seconds);
void camera_look_at(camera *c, const double target[3]);
void camera_forward(const camera *c, double out[3]);
void camera_right(const camera *c, double out[3]);
void camera_up(const camera *c, double out[3]);
/* Column-major 4x4 matrices for OpenGL. The view matrix has NO translation (relative-to-eye rendering). */
void camera_view_rot(const camera *c, float out16[16]);
/* Reverse-Z infinite perspective (depth 1 at near, 0 at infinity) for huge depth ranges; near plane in units. */
void camera_proj(const camera *c, float aspect, double near_plane, float out16[16]);
/* Ray through pixel (px, py) of a w x h viewport: origin = camera position, dir normalised. */
void camera_ray(const camera *c, int px, int py, int w, int h, double origin[3], double dir[3]);
/* Project a world point to pixels; false if behind the camera. */
bool camera_project(const camera *c, const double world[3], int w, int h, float *sx, float *sy, double *dist);

#endif
