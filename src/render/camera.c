/* camera.c - free-flight camera in double precision with smooth focus flights (camera.h).
 * Owner: platform-gl-camera.
 *
 * CONVENTIONS
 *   World: right-handed, +Y up. yaw rotates about +Y (yaw 0 looks along -Z, positive yaw turns left, i.e.
 *   counter-clockwise seen from above); pitch rotates about the camera's right axis (positive looks up).
 *       forward = (-sin(yaw) cos(pitch),  sin(pitch), -cos(yaw) cos(pitch))
 *       right   = ( cos(yaw),             0,          -sin(yaw))
 *       up      = ( sin(yaw) sin(pitch),  cos(pitch),  cos(yaw) sin(pitch))      (= right x forward)
 *   Screen: pixels, top-left origin, pixel (i, j) covers [i, i+1) x [j, j+1). camera_ray() goes through the
 *   centre of a pixel; camera_project() returns continuous coordinates (a point straight ahead lands on
 *   (w/2, h/2)), so project(point on the ray of pixel (i, j)) = (i + 0.5, j + 0.5).
 *
 * RELATIVE-TO-EYE RENDERING
 *   camera_view_rot() is the world->view rotation without translation. The renderer subtracts c->pos from world
 *   positions in double precision, converts the (small) difference to float and computes
 *       clip = proj * view_rot * vec4(world - cam_pos, 1)
 *   so a 1e6-unit universe and 1e-3-unit planets render without jitter.
 *
 * REVERSE-Z INFINITE PROJECTION (camera_proj)
 *   Column-major matrix with f = 1/tan(fov_y/2), a = aspect, n = near_plane:
 *       | f/a  0   0   0 |
 *       |  0   f   0   0 |     clip.z = n,  clip.w = -view.z = d (distance along the view axis)
 *       |  0   0   0   n |     =>  depth = n / d: 1 at the near plane, -> 0 at infinity (no far plane)
 *       |  0   0  -1   0 |
 *   Required GL state:
 *       glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);   once per context (GL 4.5): NDC z in [0, 1] as is
 *       glClearDepth(0.0); glClear(GL_DEPTH_BUFFER_BIT); cleared depth 0 = infinitely far
 *       glDepthFunc(GL_GREATER); glEnable(GL_DEPTH_TEST);
 *       depth attachment GL_DEPTH_COMPONENT32F           float depth + reverse Z: near-uniform relative precision
 *   (Without glClipControl the default [-1, 1] mapping squeezes depth into [0.5, 1] and most of the precision is
 *   lost; the renderer should require GL 4.5, which every supported NVIDIA/AMD driver provides.)
 *
 * CONTROLS (camera_update)
 *   W/S or Up/Down: forward/back along the view direction; A/D or Left/Right: strafe; Q/E: down/up along world +Y;
 *   Shift x5. Keys are ignored while Ctrl or Alt is held (shortcuts such as Ctrl+F) or when the UI owns the
 *   keyboard. Velocity = c->speed * c->near_dist units per second (near_dist clamped to [1e-6, 1e9]): with the
 *   default speed 1 you cover the distance to the nearest object in about a second, so flight is slow next to a
 *   planet and fast between galaxies, and you can never crash into what near_dist measures.
 *   Mouse wheel (pointer not over the UI): without a target it multiplies c->speed by 1.2 per notch (1e-3..1e3);
 *   with c->has_target it moves toward the point under the cursor at the target's depth (15% per notch).
 *   Right drag: look around (0.0025 rad per raw mouse count), or with c->has_target orbit c->target so that it
 *   keeps its place on screen. The drag must start outside the UI; it captures the mouse (plat_capture_mouse)
 *   until the button is released. A movement key, a look/orbit motion or a wheel zoom cancels a flight.
 *
 * FLIGHTS (camera_fly_to)
 *   The camera turns toward the target and travels along the line of sight until it is `distance` away. Position
 *   and orientation follow a cubic ease-in/ease-out; yaw takes the shortest way round. The distance to the
 *   target is interpolated geometrically (d0^(1-e) * d1^e), so a flight from 1e5 units to 1e-2 units looks like a
 *   steady zoom instead of a long cruise and a sudden stop. camera.h has no field for the flight target, so it
 *   is kept in a small side table keyed by the camera's address and validated against from_pos/to_pos; a
 *   camera struct that was copied mid-flight falls back to plain eased interpolation from from_pos to to_pos.
 */
#include <math.h>
#include <string.h>
#include "camera.h"

#define CAM_PI       3.14159265358979323846
#define PITCH_LIMIT  (CAM_PI * 0.5 - 1e-3)   /* never look exactly up/down (yaw would be undefined) */
#define LOOK_SENS    0.0025                  /* radians per raw mouse count */
#define SPEED_MIN    1e-3
#define SPEED_MAX    1e3
#define NEAR_MIN     1e-6
#define NEAR_MAX     1e9
#define WHEEL_SPEED  1.2                     /* speed factor per wheel notch (free flight) */
#define WHEEL_ZOOM   0.85                    /* remaining distance factor per wheel notch (orbit mode) */
#define DT_MAX       0.25                    /* longer frames (hitches, dialogs) are clamped */

/* ============================================================================================ helpers === */
static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static double dot3(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static double len3(const double a[3]) { return sqrt(dot3(a, a)); }
static bool   finite3(const double a[3]) { return isfinite(a[0]) && isfinite(a[1]) && isfinite(a[2]); }

/* angle in [-pi, pi) */
static double wrap_pi(double a)
{
    if (!isfinite(a)) return 0.0;
    a = fmod(a + CAM_PI, 2.0 * CAM_PI);
    if (a < 0.0) a += 2.0 * CAM_PI;
    return a - CAM_PI;
}

static double ease_in_out_cubic(double s)
{
    if (s <= 0.0) return 0.0;
    if (s >= 1.0) return 1.0;
    if (s < 0.5) return 4.0 * s * s * s;
    double t = -2.0 * s + 2.0;
    return 1.0 - t * t * t * 0.5;
}

/* Rodrigues rotation of v about the unit axis k by `ang` radians (right-hand rule). */
static void rotate_axis(double v[3], const double k[3], double ang)
{
    double c = cos(ang), s = sin(ang), kv = dot3(k, v);
    double kxv[3] = { k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2], k[0] * v[1] - k[1] * v[0] };
    for (int i = 0; i < 3; i++) v[i] = v[i] * c + kxv[i] * s + k[i] * kv * (1.0 - c);
}

/* yaw/pitch that look along d (any length); keeps cur_yaw when d is vertical */
static void dir_to_angles(const double d[3], double cur_yaw, double *yaw, double *pitch)
{
    double h = sqrt(d[0] * d[0] + d[2] * d[2]);
    *yaw = (h > 1e-12 * len3(d)) ? atan2(-d[0], -d[2]) : cur_yaw;
    *pitch = clampd(atan2(d[1], h), -PITCH_LIMIT, PITCH_LIMIT);
}

static double safe_fov(const camera *c)
{
    return (c->fov_y > 1e-6 && c->fov_y < CAM_PI - 1e-6) ? c->fov_y : CAM_PI / 3.0;
}

/* units per second before the Shift multiplier */
static double effective_speed(const camera *c)
{
    double nd = c->near_dist;
    if (!(nd > 0.0) || !isfinite(nd)) nd = 1.0;
    double s = c->speed;
    if (!(s > 0.0) || !isfinite(s)) s = 1.0;
    return s * clampd(nd, NEAR_MIN, NEAR_MAX);
}

/* ===================================================================================== flight side table === */
/* camera.h stores from_pos/to_pos but not the target, which the geometric distance profile needs. */
typedef struct {
    const camera *cam;
    double target[3];
    double dir[3];            /* unit vector from the camera path toward the target */
    double d0, d1;            /* start / end distance to the target (both > 0) */
    double from[3], to[3];    /* copies of from_pos / to_pos: validate that the entry belongs to this flight */
} flight_aux;

#define FLIGHT_SLOTS 8
static flight_aux s_flights[FLIGHT_SLOTS];
static unsigned   s_flight_next;

static flight_aux *flight_find(const camera *c)
{
    for (int i = 0; i < FLIGHT_SLOTS; i++) {
        flight_aux *f = &s_flights[i];
        if (f->cam == c && memcmp(f->from, c->from_pos, sizeof f->from) == 0 &&
            memcmp(f->to, c->to_pos, sizeof f->to) == 0)
            return f;
    }
    return NULL;
}

static flight_aux *flight_slot(const camera *c)
{
    for (int i = 0; i < FLIGHT_SLOTS; i++)
        if (s_flights[i].cam == c) return &s_flights[i];
    for (int i = 0; i < FLIGHT_SLOTS; i++)
        if (!s_flights[i].cam) return &s_flights[i];
    return &s_flights[s_flight_next++ % FLIGHT_SLOTS];
}

static void flight_release(const camera *c)
{
    for (int i = 0; i < FLIGHT_SLOTS; i++)
        if (s_flights[i].cam == c) memset(&s_flights[i], 0, sizeof s_flights[i]);
}

static void flight_finish(camera *c)
{
    memcpy(c->pos, c->to_pos, sizeof c->pos);
    c->yaw = wrap_pi(c->to_yaw);
    c->pitch = clampd(c->to_pitch, -PITCH_LIMIT, PITCH_LIMIT);
    c->flying = false;
    c->fly_t = c->fly_dur;
    flight_release(c);
}

static void flight_step(camera *c, double dt)
{
    c->fly_t += dt;
    double s = c->fly_dur > 0.0 ? c->fly_t / c->fly_dur : 1.0;
    if (!(s < 1.0)) { flight_finish(c); return; }
    double e = ease_in_out_cubic(s);
    const flight_aux *f = flight_find(c);
    if (f) {
        double d = f->d0 * pow(f->d1 / f->d0, e);          /* geometric: constant zoom rate */
        for (int i = 0; i < 3; i++) c->pos[i] = f->target[i] - f->dir[i] * d;
    } else {
        for (int i = 0; i < 3; i++) c->pos[i] = c->from_pos[i] + (c->to_pos[i] - c->from_pos[i]) * e;
    }
    c->yaw = c->from_yaw + (c->to_yaw - c->from_yaw) * e;
    c->pitch = c->from_pitch + (c->to_pitch - c->from_pitch) * e;
}

/* ============================================================================================ basics === */
void camera_init(camera *c)
{
    if (!c) return;
    flight_release(c);
    memset(c, 0, sizeof *c);
    c->fov_y = CAM_PI / 3.0;         /* 60 degrees */
    c->speed = 1.0;                  /* x near_dist per second */
    c->near_dist = 1.0;
}

void camera_forward(const camera *c, double out[3])
{
    double cp = cos(c->pitch), sp = sin(c->pitch), cy = cos(c->yaw), sy = sin(c->yaw);
    out[0] = -sy * cp;
    out[1] = sp;
    out[2] = -cy * cp;
}

void camera_right(const camera *c, double out[3])
{
    out[0] = cos(c->yaw);
    out[1] = 0.0;
    out[2] = -sin(c->yaw);
}

void camera_up(const camera *c, double out[3])
{
    double cp = cos(c->pitch), sp = sin(c->pitch), cy = cos(c->yaw), sy = sin(c->yaw);
    out[0] = sy * sp;
    out[1] = cp;
    out[2] = cy * sp;
}

void camera_look_at(camera *c, const double target[3])
{
    if (!c || !target) return;
    double d[3] = { target[0] - c->pos[0], target[1] - c->pos[1], target[2] - c->pos[2] };
    if (!finite3(d) || len3(d) <= 0.0) return;
    dir_to_angles(d, c->yaw, &c->yaw, &c->pitch);
    c->flying = false;
}

/* ============================================================================================ flights === */
void camera_fly_to(camera *c, const double target[3], double distance, double seconds)
{
    if (!c || !target || !finite3(target)) return;
    if (!(distance >= 0.0) || !isfinite(distance)) distance = 0.0;

    double d[3] = { target[0] - c->pos[0], target[1] - c->pos[1], target[2] - c->pos[2] };
    double L = len3(d);
    double dir[3];
    if (L > 0.0 && isfinite(L)) {
        for (int i = 0; i < 3; i++) dir[i] = d[i] / L;
    } else {
        camera_forward(c, dir);                            /* already at the target: keep the view direction */
        L = 0.0;
    }
    double to_yaw, to_pitch;
    dir_to_angles(dir, c->yaw, &to_yaw, &to_pitch);

    memcpy(c->from_pos, c->pos, sizeof c->pos);
    for (int i = 0; i < 3; i++) c->to_pos[i] = target[i] - dir[i] * distance;
    c->from_yaw = wrap_pi(c->yaw);
    c->to_yaw = c->from_yaw + wrap_pi(to_yaw - c->from_yaw);   /* shortest way round */
    c->from_pitch = c->pitch;
    c->to_pitch = to_pitch;
    c->fly_t = 0.0;
    c->fly_dur = (seconds > 0.0 && isfinite(seconds)) ? seconds : 0.0;

    flight_release(c);
    if (c->fly_dur <= 0.0) { flight_finish(c); return; }       /* jump */
    c->flying = true;

    /* geometric distance profile when both ends are at a meaningful distance from the target */
    if (L > 0.0 && distance > 0.0 && L / distance < 1e12 && distance / L < 1e12) {
        flight_aux *f = flight_slot(c);
        f->cam = c;
        memcpy(f->target, target, sizeof f->target);
        memcpy(f->dir, dir, sizeof f->dir);
        f->d0 = L;
        f->d1 = distance;
        memcpy(f->from, c->from_pos, sizeof f->from);
        memcpy(f->to, c->to_pos, sizeof f->to);
    }
}

/* ======================================================================================= interaction === */
static bool s_dragging;              /* right-button drag in progress (one mouse: module state) */

/* Orbit c->target by (dyaw, dpitch): the offset target->camera and the orientation get the same world rotation,
 * so the target keeps its view-space position (it stays where it is on screen). */
static void orbit(camera *c, double dyaw, double dpitch)
{
    double p1 = clampd(c->pitch + dpitch, -PITCH_LIMIT, PITCH_LIMIT);
    dpitch = p1 - c->pitch;
    double o[3] = { c->pos[0] - c->target[0], c->pos[1] - c->target[1], c->pos[2] - c->target[2] };
    double r[3];
    static const double y_axis[3] = { 0.0, 1.0, 0.0 };
    camera_right(c, r);
    rotate_axis(o, r, dpitch);          /* about the camera's right axis (before the yaw change) */
    rotate_axis(o, y_axis, dyaw);       /* then about world up */
    for (int i = 0; i < 3; i++) c->pos[i] = c->target[i] + o[i];
    c->yaw = wrap_pi(c->yaw + dyaw);
    c->pitch = p1;
}

/* Wheel in orbit mode: move toward the point under the cursor that lies at the target's depth, keeping
 * WHEEL_ZOOM^notches of the distance to it (never passes through it). */
static void zoom_toward_cursor(camera *c, const plat_input *in)
{
    double fw[3], org[3], dir[3];
    int w = 0, h = 0;
    camera_forward(c, fw);
    plat_get_size(&w, &h);
    if (w > 0 && h > 0) camera_ray(c, in->mx, in->my, w, h, org, dir);
    else memcpy(dir, fw, sizeof dir);
    double to_t[3] = { c->target[0] - c->pos[0], c->target[1] - c->pos[1], c->target[2] - c->pos[2] };
    double depth = dot3(to_t, fw), cosang = dot3(dir, fw);
    if (!(depth > 0.0) || cosang < 1e-3) {                 /* target behind the camera: dolly forward */
        depth = len3(to_t);
        memcpy(dir, fw, sizeof dir);
        cosang = 1.0;
    }
    if (!(depth > 0.0) || !isfinite(depth)) return;
    double t = depth / cosang;                              /* distance along the ray to the target's depth */
    double move = t * (1.0 - pow(WHEEL_ZOOM, (double)in->wheel));
    for (int i = 0; i < 3; i++) c->pos[i] += dir[i] * move;
}

void camera_update(camera *c, const plat_input *in, double dt, bool ui_mouse, bool ui_keyboard)
{
    if (!c) return;
    if (!(dt > 0.0)) dt = 0.0;                              /* also rejects NaN */
    if (dt > DT_MAX) dt = DT_MAX;

    if (in) {
        /* ---- right drag: look or orbit ---- */
        if (in->mpressed[1] && !ui_mouse && !s_dragging) {
            s_dragging = true;
            plat_capture_mouse(true);
        }
        if (s_dragging && !in->mbtn[1]) {
            s_dragging = false;
            plat_capture_mouse(false);
        }
        if (s_dragging && (in->dx != 0 || in->dy != 0)) {
            double dyaw = -(double)in->dx * LOOK_SENS;      /* drag right: turn right */
            double dpitch = -(double)in->dy * LOOK_SENS;    /* drag down: look down */
            c->flying = false;
            if (c->has_target) {
                orbit(c, dyaw, dpitch);
            } else {
                c->yaw = wrap_pi(c->yaw + dyaw);
                c->pitch = clampd(c->pitch + dpitch, -PITCH_LIMIT, PITCH_LIMIT);
            }
        }

        /* ---- wheel: speed, or zoom toward the cursor in orbit mode ---- */
        if (in->wheel != 0.0f && !ui_mouse) {
            if (c->has_target) {
                c->flying = false;
                zoom_toward_cursor(c, in);
            } else {
                double s = (c->speed > 0.0 && isfinite(c->speed)) ? c->speed : 1.0;
                c->speed = clampd(s * pow(WHEEL_SPEED, (double)in->wheel), SPEED_MIN, SPEED_MAX);
            }
        }

        /* ---- keys: fly ---- */
        if (!ui_keyboard && !in->ctrl && !in->alt) {
            double f = 0.0, s = 0.0, u = 0.0;
            if (in->down[PK_W] || in->down[PK_UP])    f += 1.0;
            if (in->down[PK_S] || in->down[PK_DOWN])  f -= 1.0;
            if (in->down[PK_D] || in->down[PK_RIGHT]) s += 1.0;
            if (in->down[PK_A] || in->down[PK_LEFT])  s -= 1.0;
            if (in->down[PK_E]) u += 1.0;
            if (in->down[PK_Q]) u -= 1.0;
            if (f != 0.0 || s != 0.0 || u != 0.0) {
                double fw[3], rt[3], mv[3];
                c->flying = false;
                camera_forward(c, fw);
                camera_right(c, rt);
                for (int i = 0; i < 3; i++) mv[i] = fw[i] * f + rt[i] * s;
                mv[1] += u;
                double l = len3(mv);
                if (l > 1.0) for (int i = 0; i < 3; i++) mv[i] /= l;   /* diagonals are not faster */
                double v = effective_speed(c) * (in->shift ? 5.0 : 1.0) * dt;
                for (int i = 0; i < 3; i++) c->pos[i] += mv[i] * v;
            }
        }
    }

    if (c->flying) flight_step(c, dt);
}

/* ========================================================================================= matrices === */
void camera_view_rot(const camera *c, float m[16])
{
    double r[3], u[3], f[3];
    camera_right(c, r);
    camera_up(c, u);
    camera_forward(c, f);
    /* rows: right, up, -forward (view space looks down -Z); column-major storage m[col * 4 + row] */
    m[0] = (float)r[0];  m[4] = (float)r[1];  m[8]  = (float)r[2];  m[12] = 0.0f;
    m[1] = (float)u[0];  m[5] = (float)u[1];  m[9]  = (float)u[2];  m[13] = 0.0f;
    m[2] = (float)-f[0]; m[6] = (float)-f[1]; m[10] = (float)-f[2]; m[14] = 0.0f;
    m[3] = 0.0f;         m[7] = 0.0f;         m[11] = 0.0f;         m[15] = 1.0f;
}

void camera_proj(const camera *c, float aspect, double near_plane, float m[16])
{
    double f = 1.0 / tan(safe_fov(c) * 0.5);
    double a = (aspect > 0.0f && isfinite(aspect)) ? (double)aspect : 1.0;
    double n = (near_plane > 0.0 && isfinite(near_plane)) ? near_plane : 1e-3;
    memset(m, 0, 16 * sizeof(float));
    m[0] = (float)(f / a);
    m[5] = (float)f;
    m[11] = -1.0f;              /* row 3, col 2: clip.w = -view.z */
    m[14] = (float)n;           /* row 2, col 3: clip.z = near */
}

/* ===================================================================================== picking / labels === */
void camera_ray(const camera *c, int px, int py, int w, int h, double origin[3], double dir[3])
{
    double f[3], r[3], u[3];
    memcpy(origin, c->pos, 3 * sizeof(double));
    camera_forward(c, f);
    if (w <= 0 || h <= 0) { memcpy(dir, f, 3 * sizeof(double)); return; }
    camera_right(c, r);
    camera_up(c, u);
    double t = tan(safe_fov(c) * 0.5), a = (double)w / (double)h;
    double nx = ((px + 0.5) / w) * 2.0 - 1.0;               /* pixel centre in NDC */
    double ny = 1.0 - ((py + 0.5) / h) * 2.0;
    for (int i = 0; i < 3; i++) dir[i] = f[i] + r[i] * (nx * a * t) + u[i] * (ny * t);
    double l = len3(dir);
    for (int i = 0; i < 3; i++) dir[i] /= l;
}

bool camera_project(const camera *c, const double world[3], int w, int h, float *sx, float *sy, double *dist)
{
    double d[3] = { world[0] - c->pos[0], world[1] - c->pos[1], world[2] - c->pos[2] };
    double f[3], r[3], u[3];
    camera_forward(c, f);
    double depth = dot3(d, f);
    if (dist) *dist = len3(d);                              /* Euclidean distance from the camera */
    if (!(depth > 0.0) || w <= 0 || h <= 0) {               /* behind (or on) the camera plane */
        if (sx) *sx = -1e9f;
        if (sy) *sy = -1e9f;
        return false;
    }
    camera_right(c, r);
    camera_up(c, u);
    double t = tan(safe_fov(c) * 0.5), a = (double)w / (double)h;
    double nx = dot3(d, r) / (depth * t * a);
    double ny = dot3(d, u) / (depth * t);
    if (sx) *sx = (float)((nx * 0.5 + 0.5) * w);
    if (sy) *sy = (float)((0.5 - ny * 0.5) * h);
    return true;
}
