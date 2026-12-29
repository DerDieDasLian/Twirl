// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Lian (whirlybyte). Additional terms: see NOTICE
// twirl: animated pointer overlay for Wayland compositors with
// layer-shell and the org.gnome.Mutter.ScreenCast interface (niri).
// Only cursor metadata is read from the screencast; image data is never mapped.
#define _GNU_SOURCE
#include <cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <linux/input.h>
#include <math.h>
#include <pipewire/pipewire.h>
#include <signal.h>
#include <spa/buffer/meta.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>
#include <stddef.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <X11/Xcursor/Xcursor.h>
#include "model.h"
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1.h"
#undef namespace
#include "xdg-output-unstable-v1.h"

#define SIZE 512 // overlay surface edge in logical px
#define NBUF 3
#define SC "org.gnome.Mutter.ScreenCast"

enum mode { FLOW, TILT, STRETCH, NONE };
static struct { enum mode mode; double ox, oy; int seconds; const char *dump; int hide, size; enum look { L_DROP, L_GLASS, L_JELLY, L_BEADS, L_OUTLINE, L_3D, L_ARROW, L_CRYSTAL, L_ROCKET, L_GHOST, L_CUSTOM } look; const char *theme; } opt = { FLOW, 0, 0, 0, NULL, 0, 24, L_DROP, "default" };

// Shapes drawn by flow mode; K_IMAGE falls back to the theme's picture, K_HIDDEN is the idle dot.
enum kind { K_IMAGE, K_ARROW, K_LINK, K_TEXT, K_VTEXT, K_EW, K_NS, K_NWSE, K_NESW, K_MOVE, K_GRAB, K_NO, K_CROSS, K_BUSY, K_ZOOMIN, K_ZOOMOUT, K_HELP, K_COPY, K_MENU, K_ALIAS, K_PEN, K_HIDDEN, K_NONE };
// User settings, see load_config().
static struct { double scale, bounce, c[3], rim[3]; int click, scroll, shake, turn, hold, arrows, dot, idle, rimmode;
    double turnspeed, length, squash, rimw, shadow, alpha, shine, shakesize, shakesens, nap, fxsize, fxcount, fxtime, scrollkick, linkgrow, pull; } cfg = { 1, .5, { .08, .08, .10 }, { 1, 1, 1 }, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 3.5, 1, 6, 1, 1, .45, 1, 1, 1 };
#define REST 1.02 // default direction from the tip to the body, radians
static const char *looks[] = { "drop", "glass", "jelly", "beads", "outline", "3d", "arrow", "crystal", "rocket", "ghost", "custom" };
#define PET (opt.look == L_GHOST || (opt.look == L_CUSTOM && pack.follow)) // a figure that follows the pointer dot
static int held[3]; // left, right, middle
// A cursor added by the user: ~/.local/share/twirl/cursors/<id>/cursor.conf plus a model or picture.
enum { A_NONE, A_IDLE, A_WALK, A_RUN, A_LEFT, A_RIGHT, A_MIDDLE, A_SCROLL, A_LINK, A_SLEEP, A_SHAKE, A_N };
static const char *acts[A_N] = { "", "idle", "walk", "run", "left", "right", "middle", "scroll", "link", "sleep", "shake" };
static struct { struct model *model; cairo_surface_t *sheet; int follow, tint, rotate, flip, cols, rows, clip[A_N], frames[A_N], bone[2]; double size, turn, fps, hotx, hoty, swing, speed, lo[3], hi[3]; } pack;
static double packsize(void) { return pack.follow ? fmin(pack.size, 104 / cfg.scale) : pack.size; } // big figures must still fit into the overlay
static double act_len(int a);
// Click effects, chosen per button.
enum { FX_NONE, FX_SPLASH, FX_RING, FX_STARS, FX_HEARTS, FX_CONFETTI, FX_BUBBLES, FX_PIXELS, FX_RAYS, FX_WAVE, FX_IMAGE };
static const char *fxnames[] = { "squash", "splash", "ring", "stars", "hearts", "confetti", "bubbles", "pixels", "rays", "wave" };
static struct { int type; char file[200]; cairo_surface_t *img; } fxs[3] = { { FX_SPLASH, "", NULL }, { FX_SPLASH, "", NULL }, { FX_SPLASH, "", NULL } };
static double fxlife(int b);
struct output; static void ripple_end(struct output *o);
struct buf { struct wl_buffer *wl; void *px; int busy; };
struct output {
    struct output *next;
    uint32_t name_id; char name[64]; int lw, lh;
    struct wl_output *wl; struct zxdg_output_v1 *xdg;
    struct wl_surface *surf; struct zwlr_layer_surface_v1 *layer; struct wl_callback *frame;
    struct wl_surface *oldsurf; struct zwlr_layer_surface_v1 *oldlayer; double raised; // being replaced, see overlay_raise()
    struct buf bufs[NBUF]; int configured, visible, drawn; double frame_t;
    struct pw_stream *stream; struct spa_hook hook; uint32_t node; int sw;
    int valid, last; double x, y;            // latest pointer position, logical px
    double t, px, py, vx, vy;          // last rendered state and smoothed velocity
    enum kind kind, prev; double ha, hav, hta; struct { double x, y, vx, vy; } n[4]; // heading, chain of joints from tip to body
    int alive; double cx, cy, cvx, cvy, psi, psiv, psit, walk, walkv, phase, wag, wagv; // figure: position, facing, gait
    int dragging; double dx, dy, pl, plv, pc, ps; // rubber stretch while dragging: start, amount, axis as cos/sin of the double angle
    double sct; double yaw, yawv, pit, pitv; // 3D attitude
    double hand[2], handv[2]; int act; double act_t; // left/right paw, running one-shot action
    double pr, prv, sc, scv, scg; int scdir, schor;    // press, scroll
    struct { double t, x, y, asked, first; int b, shown; } rip[6]; int nrip; // click ripples
    double mix, mixv, lk, lkv, gr, grv, rx, ry, rvx, rvy; // shape cross-fade, lagging ring
    double ang, angv, str, strv, zoom, zoomv, nap, napv; int asleep;
    struct { double t, x, y; } trail[64]; int ntrail;
};
static struct output *outputs;
static struct wl_display *dpy; static struct wl_compositor *comp; static struct wl_shm *shm;
static struct zwlr_layer_shell_v1 *shell; static struct zxdg_output_manager_v1 *xdgm;
static struct pw_main_loop *loop; static GDBusConnection *bus; static char *session;
static cairo_surface_t *image; static int hotx, hoty; // current pointer shape
static double iscale = 1; static int changed;            // image px to logical px
static enum kind kind = K_IMAGE;
static struct { cairo_surface_t *s; double delay; } anim[128]; static int nanim, shape_id = -1;
static char names[256][64]; static int nnames;           // shapes known to the hidden theme
static long frames; static struct spa_source *naptimer, *idletimer;

static int started, status;
static void quit(int code, const char *why) { fprintf(stderr, "stopping: %s\n", why); status = code; if (loop) pw_main_loop_quit(loop); }
// systemd readiness and watchdog messages; a hung main loop stops sending them and gets killed.
static void notify(const char *msg) {
    const char *p = getenv("NOTIFY_SOCKET"); struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (!p || strlen(p) >= sizeof a.sun_path) return;
    strcpy(a.sun_path, p); if (*p == '@') a.sun_path[0] = 0;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0); if (fd < 0) return;
    sendto(fd, msg, strlen(msg), MSG_NOSIGNAL, (void *)&a, offsetof(struct sockaddr_un, sun_path) + strlen(p)); close(fd);
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static double clamp(double v, double a, double b) { return v < a ? a : v > b ? b : v; }

/* ---- animation ---- */
static void spring(double *v, double *vel, double target, double k, double damp, double dt) {
    int n = (int)ceil(dt / 0.004);
    for (int i = 0; i < n; i++) { double h = dt / n; *vel += (k * (target - *v) - damp * *vel) * h; *v += *vel * h; }
}
static int shaking(struct output *o, double t) {
    double path = 0, x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9; int first = 1; double lx = 0, ly = 0;
    for (int i = 0; i < o->ntrail; i++) {
        if (t - o->trail[i].t > 0.6) continue;
        double x = o->trail[i].x, y = o->trail[i].y;
        if (!first) path += hypot(x - lx, y - ly);
        first = 0; lx = x; ly = y; x0 = fmin(x0, x); x1 = fmax(x1, x); y0 = fmin(y0, y); y1 = fmax(y1, y);
    }
    return path > 700 / cfg.shakesens && path > 3.5 * hypot(x1 - x0, y1 - y0);
}
static double seg(void) { return (opt.look == L_BEADS ? 8.2 : 4.6) * cfg.length; }
static void follow(struct output *o, double speed, double dt) {
    if (!o->hta) o->ha = o->hta = REST;
    if (!cfg.turn) o->hta = REST;
    else if (speed > 90) o->hta = atan2(-o->vy, -o->vx); // body trails behind the tip
    else if (!cfg.hold) o->hta = REST;
    double calm = 1 - clamp(o->zoom, 0, .9), target = o->ha + remainder(o->hta - o->ha, 2 * M_PI);
    spring(&o->ha, &o->hav, target, (70 + 190 * clamp(speed / 1200, 0, 1)) * calm * cfg.turnspeed, 9 + 15 * (1 - cfg.bounce), dt);
    double L = seg(), ux = cos(o->ha) * L, uy = sin(o->ha) * L; o->n[0].x = o->x; o->n[0].y = o->y;
    for (int i = 1; i < 4; i++) {
        if (!o->visible) { o->n[i].x = o->x + ux * i; o->n[i].y = o->y + uy * i; o->n[i].vx = o->n[i].vy = 0; continue; }
        double k = 620 - 110 * i, c = (30 - 3 * i) * (1.35 - .8 * cfg.bounce), px = o->n[i - 1].x, py = o->n[i - 1].y;
        spring(&o->n[i].x, &o->n[i].vx, px + ux, k, c, dt); spring(&o->n[i].y, &o->n[i].vy, py + uy, k, c, dt);
        double dx = o->n[i].x - px, dy = o->n[i].y - py, d = hypot(dx, dy), lim = L * 1.45, lo = L * .55;
        if (d > lim || (d < lo && d > .01)) { double q = (d > lim ? lim : lo) / d; o->n[i].x = px + dx * q; o->n[i].y = py + dy * q; }
    }
}
static int following(struct output *o) {
    double m = fabs(o->hav) + fabs(remainder(o->hta - o->ha, 2 * M_PI)) * 5; for (int i = 1; i < 4; i++) m += hypot(o->n[i].vx, o->n[i].vy) * .01;
    return m > .02;
}
// Ghost and cat: walk after the pointer and turn on the ground plane. psi 0 = facing right, pi/2 = towards the viewer.
static int figure_step(struct output *o, double dt) {
    if (!o->psi) o->psi = o->psit = 1.0;
    double far0 = opt.look == L_CUSTOM ? packsize() * .58 : 27, gx = o->x - far0 * cos(o->psi), gy = o->y + 13 - far0 * .52 * sin(o->psi);
    if (!o->visible) { o->cx = gx; o->cy = gy; o->cvx = o->cvy = o->walk = o->walkv = 0; }
    spring(&o->cx, &o->cvx, gx, 130, 19, dt); spring(&o->cy, &o->cvy, gy, 130, 19, dt);
    double far = hypot(o->cx - gx, o->cy - gy), v = hypot(o->cvx, o->cvy), w = clamp((v - 15) / 70, 0, 1), sp = hypot(o->vx, o->vy);
    double lag = 40 / fmax(cfg.scale, 1); if (far > lag) { o->cx = gx + (o->cx - gx) * lag / far; o->cy = gy + (o->cy - gy) * lag / far; }
    if (sp > 90 && o->zoom < .3 && cfg.turn) o->psit = atan2(o->vy, o->vx);
    else if (o->walk < .3) o->psit = cos(o->psi) >= 0 ? 1.0 : M_PI - 1.0; // sits down facing us
    double tgt = o->psi + remainder(o->psit - o->psi, 2 * M_PI); spring(&o->psi, &o->psiv, tgt, 110 * cfg.turnspeed, 17, dt);
    spring(&o->walk, &o->walkv, w, w > o->walk ? 350 : 60, w > o->walk ? 30 : 14, dt);
    spring(&o->wag, &o->wagv, clamp(-o->psiv * .12, -1, 1), 60, 6 + 4 * (1 - cfg.bounce), dt);
    o->phase = fmod(o->phase + fmin(v * .13, 24) * dt, 2 * M_PI);
    return v > 2 || far > .3 || o->walk > .004 || fabs(o->walkv) > .02 || fabs(tgt - o->psi) > .004 || fabs(o->psiv) > .02 || fabs(o->wag) > .004 || fabs(o->wagv) > .02 ;
}
static int pointer(enum kind k) { return k == K_ARROW || k == K_LINK || k == K_GRAB || (k >= K_HELP && k <= K_ALIAS); } // one body that morphs
// Advances the state; returns nonzero while still animating.
static int step(struct output *o, double t) {
    double dt = o->t ? clamp(t - o->t, 0.001, 0.05) : 0.016;
    if (!o->visible) { o->px = o->x; o->py = o->y; o->vx = o->vy = 0; o->ntrail = 0; o->rx = o->x; o->ry = o->y; o->rvx = o->rvy = 0; o->kind = o->prev = kind; o->mix = 1; o->dragging = 0; o->pl = o->plv = 0; }
    if (o->kind != kind) { int morph = pointer(o->kind) && pointer(kind); o->prev = o->kind; o->kind = kind; if (!morph) o->mix = o->mixv = 0; }
    double a = 1 - exp(-dt / 0.035);
    o->vx += a * ((o->x - o->px) / dt - o->vx); o->vy += a * ((o->y - o->py) / dt - o->vy);
    o->px = o->x; o->py = o->y; o->t = t;
    if (o->ntrail == 64) memmove(o->trail, o->trail + 1, sizeof o->trail[0] * --o->ntrail);
    o->trail[o->ntrail].t = t; o->trail[o->ntrail].x = o->x; o->trail[o->ntrail++].y = o->y;
    double speed = hypot(o->vx, o->vy); int more = 0;
    if (opt.mode == FLOW) spring(&o->ang, &o->angv, .38 * tanh(o->vx / 2200), 300, 20, dt);
    else spring(&o->ang, &o->angv, opt.mode == TILT ? 1.05 * tanh(o->vx / 2500) : 0, 320, 22, dt);
    spring(&o->str, &o->strv, opt.mode == STRETCH ? 0.9 * tanh(speed / 3500) : 0, 380, 28, dt);
    int shake = cfg.shake && shaking(o, t);
    if (PET && !shake) spring(&o->zoom, &o->zoomv, 0, 6, 5, dt); // dizziness wears off slowly
    else spring(&o->zoom, &o->zoomv, shake ? cfg.shakesize - 1 : 0, 140, 20, dt);
    if (PET && figure_step(o, dt)) o->alive = 1; else o->alive = 0;
    spring(&o->mix, &o->mixv, 1, 420, 30, dt);
    follow(o, speed, dt); if (opt.mode == FLOW && (following(o) || o->alive)) more = 1;
    double q = 28 - 16 * cfg.bounce; // attitude springs follow the bounce setting too
    spring(&o->yaw, &o->yawv, .6 * tanh(o->vx / 1500), 210, q, dt); spring(&o->pit, &o->pitv, .6 * tanh(o->vy / 1500), 210, q, dt);
    if ((opt.look == L_3D || opt.look >= L_CRYSTAL) && (fabs(o->yaw) + fabs(o->pit) > .004 || fabs(o->yawv) + fabs(o->pitv) > .02)) more = 1;
    double pr = (cfg.click && (held[0] || held[1] || held[2])) * (1 - .85 * clamp(o->pl / .12, 0, 1)); // being pulled long wins over being pressed
    for (int h = 0; h < 2; h++) { double tg = cfg.click && (held[h] || held[2]); spring(&o->hand[h], &o->handv[h], tg, 420, 21, dt); if (fabs(o->hand[h] - tg) > .004 || fabs(o->handv[h]) > .02) more = 1; }
    if (o->act && t - o->act_t > act_len(o->act)) o->act = 0;
    if (o->act) more = 1;
    spring(&o->pr, &o->prv, pr, 520, 24, dt); spring(&o->sc, &o->scv, 0, 260, 16, dt); if (t - o->sct > .05) o->scg = fmax(0, o->scg - dt / .45);
    for (int i = 0; i < o->nrip; i++) { double dx = o->rip[i].x - o->x, dy = o->rip[i].y - o->y, d = hypot(dx, dy), far = 150; if (d > far) { o->rip[i].x = o->x + dx / d * far; o->rip[i].y = o->y + dy / d * far; } } // on a leash: stays inside the overlay however fast the pointer leaves
    while (o->nrip && t - o->rip[0].t > fxlife(o->rip[0].b) + (o->rip[0].shown || !started ? 0 : 1)) ripple_end(o); // one that is not on the screen yet waits for its first picture
    if (o->nrip || o->scg > 0 || fabs(o->pr - pr) > .004 || fabs(o->prv) > .02 || fabs(o->sc) > .02 || fabs(o->scv) > .2) more = 1;
    int drag = cfg.pull > 0 && (kind == K_GRAB || ((pointer(kind) || kind == K_MOVE) && (held[0] || held[1] || held[2]))); double pull = 0; // not while selecting text
    if (drag) {
        if (!o->dragging) { o->dx = o->x; o->dy = o->y; }
        double ax = o->dx - o->x, ay = o->dy - o->y, d = hypot(ax, ay), k = d > 6 ? .20 * tanh((d - 6) / 70) / d : 0, f = speed > 1 ? .17 * tanh(speed / 1300) / speed : 0; // towards the start, more when it goes fast
        ax = ax * k - o->vx * f; ay = ay * k - o->vy * f; pull = hypot(ax, ay) * cfg.pull;
        if (pull > .004) { double w = 1 - exp(-dt / .05), n = ax * ax + ay * ay; o->pc += w * ((ax * ax - ay * ay) / n - o->pc); o->ps += w * (2 * ax * ay / n - o->ps); }
    }
    o->dragging = drag; spring(&o->pl, &o->plv, pull, 230, 22 - 14 * cfg.bounce, dt); if (fabs(o->pl - pull) > .002 || fabs(o->plv) > .02) more = 1;
    double lk = kind == K_LINK, gr = kind == K_GRAB;
    spring(&o->lk, &o->lkv, lk, 380, 22, dt); spring(&o->gr, &o->grv, gr, 380, 22, dt);
    if (fabs(o->lk - lk) + fabs(o->gr - gr) > .004 || fabs(o->lkv) + fabs(o->grv) > .02) more = 1;
    spring(&o->rx, &o->rvx, o->x, 260, 21 * (1.5 - cfg.bounce), dt); spring(&o->ry, &o->rvy, o->y, 260, 21 * (1.5 - cfg.bounce), dt);
    double lag = hypot(o->rx - o->x, o->ry - o->y);
    if (lag > 45) { o->rx = o->x + (o->rx - o->x) * 45 / lag; o->ry = o->y + (o->ry - o->y) * 45 / lag; }
    if (opt.mode == FLOW && (kind == K_BUSY || lag > .2 || hypot(o->rvx, o->rvy) > 3 || fabs(o->mix - 1) > .004 || fabs(o->mixv) > .02)) more = 1;
    spring(&o->nap, &o->napv, o->asleep, o->asleep ? 30 : 400, o->asleep ? 11 : 24, dt);
    return more || fabs(o->nap - o->asleep) > .004 || fabs(o->napv) > .02 || speed > 2 || fabs(o->ang) > .004 || fabs(o->angv) > .02 || fabs(o->str) > .004 || fabs(o->strv) > .02 ||
           fabs(o->zoom) > .004 || fabs(o->zoomv) > .02;
}
static void shadow(cairo_t *cr, double w) { // soft drop shadow of the current path, which is kept
    cairo_path_t *p = cairo_copy_path(cr); cairo_save(cr); cairo_new_path(cr); cairo_translate(cr, 0, 1.6); cairo_append_path(cr, p);
    for (int i = 0; i < 12; i++) { cairo_set_source_rgba(cr, 0, 0, 0, (.006 + .0022 * (12 - i)) * cfg.shadow); cairo_set_line_width(cr, w + .6 + i * .6); cairo_stroke_preserve(cr); }
    cairo_new_path(cr); cairo_restore(cr); cairo_append_path(cr, p); cairo_path_destroy(p);
}
static void ink(cairo_t *cr, double w) { // current path as a dark line with a white rim
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND); shadow(cr, w + 2.4 * cfg.rimw);
    cairo_set_source_rgb(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2]); cairo_set_line_width(cr, w + 2.4 * cfg.rimw); cairo_stroke_preserve(cr);
    cairo_set_source_rgb(cr, cfg.c[0], cfg.c[1], cfg.c[2]); cairo_set_line_width(cr, w); cairo_stroke(cr);
}
static void dot(cairo_t *cr, double rad) {
    cairo_new_path(cr); cairo_arc(cr, 0, 0, rad, 0, 2 * M_PI); cairo_close_path(cr); shadow(cr, 2.4 * cfg.rimw);
    cairo_set_source_rgb(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2]); cairo_set_line_width(cr, 2.4 * cfg.rimw); cairo_stroke_preserve(cr);
    cairo_set_source_rgb(cr, cfg.c[0], cfg.c[1], cfg.c[2]); cairo_fill(cr);
}
static void body(cairo_t *cr, double x, double y, double rad) { // rim and fill for the current closed path
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND); shadow(cr, 2.8 * cfg.rimw);
    cairo_set_source_rgb(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2]); cairo_set_line_width(cr, 2.8 * cfg.rimw); cairo_stroke_preserve(cr);
    cairo_pattern_t *g = cairo_pattern_create_radial(x - rad * .35, y - rad * .45, 0, x, y, rad * 1.5);
    cairo_pattern_add_color_stop_rgb(g, 0, cfg.c[0] + (1 - cfg.c[0]) * .2 * cfg.shine, cfg.c[1] + (1 - cfg.c[1]) * .2 * cfg.shine, cfg.c[2] + (1 - cfg.c[2]) * .2 * cfg.shine);
    cairo_pattern_add_color_stop_rgb(g, 1, cfg.c[0] * .72, cfg.c[1] * .72, cfg.c[2] * .72);
    cairo_set_source(cr, g); cairo_pattern_destroy(g); cairo_fill(cr);
}
static void body_at(struct output *o, int i, double *x, double *y) { // joint i relative to the tip, with press and scroll applied
    double q = 1 - .16 * o->pr * cfg.squash, s = o->sc * i / 3.; *x = (o->n[i].x - o->x) * q + (o->schor ? s : 0); *y = (o->n[i].y - o->y) * q + (o->schor ? 0 : s);
}
// A drop: the tip is the hotspot, the round body swings behind it. Over links it swells and opens up like a map pin.
static void drop(cairo_t *cr, struct output *o) {
    double lk = clamp(o->lk, -.2, 1.3), gr = clamp(o->gr, -.2, 1.3), bx, by; body_at(o, 3, &bx, &by); bx *= 1 + .2 * lk; by *= 1 + .2 * lk;
    double len = fmax(hypot(bx, by), .01), rest = 13.8 * cfg.length * (1 + .2 * lk), r0 = 1, r1 = (6.2 + (2.3 * lk + 1.2 * gr) * cfg.linkgrow) * (1 + .06 * o->pr) * clamp(sqrt(rest / len), .82, 1.08);
    cairo_new_path(cr);
    if (len < r1 + 1) cairo_arc(cr, bx, by, r1, 0, 2 * M_PI);
    else {
        double a = atan2(by, bx), b = acos((r0 - r1) / len), in = clamp((len - rest) * .12, 0, 1), mx, my; body_at(o, 1, &mx, &my);
        double bend = clamp((-sin(a) * mx + cos(a) * my) * 1.1, -3, 3), nx = -sin(a), ny = cos(a); // the neck follows the first joint
        double p[4] = { bx + r1 * cos(a + b), by + r1 * sin(a + b), r0 * cos(a + b), r0 * sin(a + b) };
        double q[4] = { r0 * cos(a - b), r0 * sin(a - b), bx + r1 * cos(a - b), by + r1 * sin(a - b) }, i1 = bend - in, i2 = bend + in;
        cairo_arc(cr, bx, by, r1, a - b, a + b);
        cairo_curve_to(cr, p[0] * .6 + p[2] * .4 + nx * i1, p[1] * .6 + p[3] * .4 + ny * i1, p[0] * .3 + p[2] * .7 + nx * i1, p[1] * .3 + p[3] * .7 + ny * i1, p[2], p[3]);
        cairo_arc(cr, 0, 0, r0, a + b, a - b + 2 * M_PI);
        cairo_curve_to(cr, q[2] * .3 + q[0] * .7 + nx * i2, q[3] * .3 + q[1] * .7 + ny * i2, q[2] * .6 + q[0] * .4 + nx * i2, q[3] * .6 + q[1] * .4 + ny * i2, q[2], q[3]);
    }
    cairo_close_path(cr);
    if (opt.look == L_OUTLINE) { // hollow; fills up over links
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND); cairo_set_source_rgba(cr, cfg.c[0], cfg.c[1], cfg.c[2], .12 + .88 * clamp(o->lk + o->gr, 0, 1)); cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2]); cairo_set_line_width(cr, 2.2 + 2.4 * cfg.rimw); cairo_stroke_preserve(cr);
        cairo_set_source_rgb(cr, cfg.c[0], cfg.c[1], cfg.c[2]); cairo_set_line_width(cr, 2.2); cairo_stroke(cr); return;
    }
    body(cr, bx, by, r1);
    if (lk > .05) { cairo_new_path(cr); cairo_arc(cr, bx, by, r1 * .45 * lk, 0, 7); cairo_set_source_rgb(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2]); cairo_fill(cr); }
}
static void beads(cairo_t *cr, struct output *o) { // loose pearls on an invisible string
    static const double rad[4] = { 2.2, 3.2, 4.3, 5.4 };
    for (int i = 3; i >= 0; i--) { double x, y, q = rad[i] * (1 + .3 * cfg.linkgrow * clamp(o->lk + o->gr, -.2, 1.3) * i / 3.); body_at(o, i, &x, &y);
        cairo_new_path(cr); cairo_arc(cr, x, y, q, 0, 2 * M_PI); cairo_close_path(cr); body(cr, x, y, q); }
}
static void plain_arrow(cairo_t *cr, struct output *o) {
    double lk = clamp(o->lk, 0, 1); cairo_rotate(cr, o->ha - REST); cairo_scale(cr, (1 + .12 * o->lk * cfg.linkgrow) * (1 - .18 * o->pr * cfg.squash), (1 + .12 * o->lk * cfg.linkgrow) * (1 - .18 * o->pr * cfg.squash) * (1 + .03 * o->sc)); cairo_new_path(cr);
    cairo_move_to(cr, .8, 1.2); cairo_line_to(cr, .8, 17.2); cairo_line_to(cr, 5, 13.2); cairo_line_to(cr, 11.8, 12.8); cairo_close_path(cr);
    body(cr, 4, 9, 7);
    if (lk > .02) { cairo_new_path(cr); cairo_arc(cr, 12.5, 19, 2.6 * lk, 0, 2 * M_PI); cairo_close_path(cr); body(cr, 12.5, 19, 2.6); }
}
static void arrows(cairo_t *cr, double a) { // double-headed arrow at angle a
    cairo_save(cr); cairo_rotate(cr, a); cairo_new_path(cr);
    cairo_move_to(cr, -11, 0); cairo_line_to(cr, 11, 0);
    cairo_move_to(cr, -7, -4); cairo_line_to(cr, -11, 0); cairo_line_to(cr, -7, 4);
    cairo_move_to(cr, 7, -4); cairo_line_to(cr, 11, 0); cairo_line_to(cr, 7, 4); cairo_restore(cr);
}
static void solid(cairo_t *cr, struct output *o, double px);
static void flame(cairo_t *cr, struct output *o);
static void custom(cairo_t *cr, struct output *o);
static void badge(cairo_t *cr, struct output *o, enum kind k) { // small sign next to the pointer
    cairo_save(cr); cairo_translate(cr, cos(o->ha) >= 0 ? 24 : -24, 4); cairo_new_path(cr);
    cairo_arc(cr, 0, 0, 7, 0, 2 * M_PI); cairo_close_path(cr); body(cr, 0, 0, 7); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_new_path(cr);
    if (k == K_COPY) { cairo_move_to(cr, -3, 0); cairo_line_to(cr, 3, 0); cairo_move_to(cr, 0, -3); cairo_line_to(cr, 0, 3); }
    else if (k == K_MENU) for (int i = -1; i < 2; i++) { cairo_move_to(cr, -3, i * 2.7); cairo_line_to(cr, 3, i * 2.7); }
    else if (k == K_ALIAS) { cairo_move_to(cr, -2.6, 2.6); cairo_line_to(cr, 2.4, -2.4); cairo_move_to(cr, -1.2, -2.6); cairo_line_to(cr, 2.6, -2.6); cairo_line_to(cr, 2.6, 1.2); }
    else { cairo_arc(cr, 0, -1.7, 2, M_PI, 2.4 * M_PI); cairo_line_to(cr, 0, 1.2); cairo_move_to(cr, 0, 3.7); cairo_line_to(cr, 0, 3.75); }
    cairo_set_source_rgb(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2]); cairo_set_line_width(cr, k == K_MENU ? 1.3 : 1.7); cairo_stroke(cr); cairo_restore(cr);
}
static void glyph(cairo_t *cr, struct output *o, enum kind k) {
    switch (k) {
    case K_ARROW: case K_LINK: case K_GRAB: case K_HELP: case K_COPY: case K_MENU: case K_ALIAS: if (PET) dot(cr, 2.4 + 1.4 * clamp(o->lk, 0, 1.2) - .5 * o->pr); else if (opt.look == L_CUSTOM) custom(cr, o); else if (opt.look == L_3D || opt.look == L_GLASS || opt.look == L_JELLY || opt.look >= L_CRYSTAL) { if (opt.look == L_ROCKET) flame(cr, o); double ux = 1, uy = 0; cairo_user_to_device_distance(cr, &ux, &uy); solid(cr, o, hypot(ux, uy)); } else if (opt.look == L_ARROW) plain_arrow(cr, o); else if (opt.look == L_BEADS) beads(cr, o); else drop(cr, o);
        if (k >= K_HELP && k <= K_ALIAS) badge(cr, o, k);
        break;
    case K_ZOOMIN: case K_ZOOMOUT: { // magnifier: the lens centre is the hotspot, the handle swings behind it
        double a = o->ha; cairo_new_path(cr); cairo_move_to(cr, 9.5 * cos(a), 9.5 * sin(a)); cairo_line_to(cr, 18 * cos(a), 18 * sin(a)); ink(cr, 4);
        cairo_new_path(cr); cairo_arc(cr, 0, 0, 8.5, 0, 2 * M_PI); cairo_close_path(cr); cairo_set_source_rgba(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2], .28); cairo_fill_preserve(cr); ink(cr, 2.4);
        cairo_new_path(cr); cairo_move_to(cr, -3.6, 0); cairo_line_to(cr, 3.6, 0); if (k == K_ZOOMIN) { cairo_move_to(cr, 0, -3.6); cairo_line_to(cr, 0, 3.6); } ink(cr, 1.8); break; }
    case K_PEN: { // pencil / colour picker: slim body with the point on the hotspot
        cairo_rotate(cr, o->ha - M_PI / 2); cairo_new_path(cr); cairo_move_to(cr, 0, .5); cairo_line_to(cr, 3.6, 7); cairo_line_to(cr, 3.6, 21); cairo_line_to(cr, -3.6, 21); cairo_line_to(cr, -3.6, 7); cairo_close_path(cr); body(cr, 0, 13, 9);
        cairo_new_path(cr); cairo_move_to(cr, -3.6, 17); cairo_line_to(cr, 3.6, 17); cairo_set_source_rgb(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2]); cairo_set_line_width(cr, 1.4); cairo_stroke(cr); break; }
    case K_TEXT: case K_VTEXT:
        cairo_rotate(cr, .3 * tanh(o->vx / 2000) + (k == K_VTEXT ? M_PI / 2 : 0)); cairo_new_path(cr);
        cairo_move_to(cr, 0, -9); cairo_line_to(cr, 0, 9); ink(cr, 2); break;
    case K_EW: arrows(cr, 0); ink(cr, 2); break;
    case K_NS: arrows(cr, M_PI / 2); ink(cr, 2); break;
    case K_NWSE: arrows(cr, M_PI / 4); ink(cr, 2); break;
    case K_NESW: arrows(cr, -M_PI / 4); ink(cr, 2); break;
    case K_MOVE: { cairo_path_t *h; arrows(cr, 0); h = cairo_copy_path(cr); arrows(cr, M_PI / 2); cairo_append_path(cr, h); cairo_path_destroy(h); ink(cr, 2); break; }
    case K_NO: cairo_new_path(cr); cairo_arc(cr, 0, 0, 10, 0, 2 * M_PI); cairo_close_path(cr); cairo_move_to(cr, -7, -7); cairo_line_to(cr, 7, 7);
        cairo_set_source_rgb(cr, .95, .93, 1); cairo_set_line_width(cr, 6); cairo_stroke_preserve(cr);
        cairo_set_source_rgb(cr, .80, .30, .45); cairo_set_line_width(cr, 3); cairo_stroke(cr); break;
    case K_CROSS: cairo_new_path(cr); for (int i = 0; i < 4; i++) { double a = i * M_PI / 2; cairo_move_to(cr, 5 * cos(a), 5 * sin(a)); cairo_line_to(cr, 12 * cos(a), 12 * sin(a)); }
        ink(cr, 2); cairo_arc(cr, 0, 0, 1, 0, 7); cairo_set_source_rgb(cr, .80, .30, .45); cairo_fill(cr); break;
    case K_BUSY: { double a = fmod(o->t * 5, 2 * M_PI); cairo_new_path(cr); cairo_arc(cr, 0, 0, 10, a, a + 4.2); ink(cr, 2); dot(cr, 3); break; }
    case K_HIDDEN: dot(cr, 2.6); break;
    default: break;
    }
}
/* ---- 3D: ray-marched signed distance fields ---- */
typedef struct { double x, y, z; } v3;
static const double poly[7][2] = { { 1.6, 2.6 }, { 1.6, 20.4 }, { 6.0, 16.6 }, { 8.9, 22.6 }, { 12.0, 21.2 }, { 9.3, 15.3 }, { 14.8, 14.6 } };
static double sdf(v3 p) {
    double d = 1e9, sg = 1; // exact polygon distance, then extrude and round
    for (int i = 0, j = 6; i < 7; j = i++) {
        double ex = poly[j][0] - poly[i][0], ey = poly[j][1] - poly[i][1], wx = p.x - poly[i][0], wy = p.y - poly[i][1];
        double t = clamp((wx * ex + wy * ey) / (ex * ex + ey * ey), 0, 1), bx = wx - ex * t, by = wy - ey * t; d = fmin(d, bx * bx + by * by);
        int a = p.y >= poly[i][1], b = p.y < poly[j][1], c = ex * wy > ey * wx; if ((a && b && c) || (!a && !b && !c)) sg = -sg;
    }
    double w = sg * sqrt(d) + .3, h = fabs(p.z) - 1.5, ow = fmax(w, 0), oh = fmax(h, 0);
    return fmin(fmax(w, h), 0) + sqrt(ow * ow + oh * oh) - 1.7;
}
enum { M_MAIN, M_LIGHT, M_DARK, M_PINK, M_GOLD, M_EYE, M_SKY, M_ACC };
static int mat; // material of the nearest part, set by field()
static double chain[4][3]; // joints x, y, radius for the chain shapes
static double smin(double a, double b, double k) { double h = clamp(.5 + .5 * (b - a) / k, 0, 1); return b + (a - b) * h - k * h * (1 - h); }
static double ball(v3 p, double x, double y, double z, double r) { x -= p.x; y -= p.y; z -= p.z; return sqrt(x * x + y * y + z * z) - r; }
static double egg(v3 p, double x, double y, double z, double rx, double ry, double rz) {
    x = (p.x - x) / rx; y = (p.y - y) / ry; z = (p.z - z) / rz; double k = sqrt(x * x + y * y + z * z);
    x /= rx; y /= ry; z /= rz; double g = sqrt(x * x + y * y + z * z); return g < 1e-6 ? -fmin(rx, fmin(ry, rz)) : k * (k - 1) / g;
}
static double bone(v3 p, double ax, double ay, double az, double ra, double bx, double by, double bz, double rb) { // round cone between two joints
    bx -= ax; by -= ay; bz -= az; double qx = p.x - ax, qy = p.y - ay, qz = p.z - az, L = sqrt(bx * bx + by * by + bz * bz) + 1e-6;
    double al = (qx * bx + qy * by + qz * bz) / L, off = sqrt(fmax(0, qx * qx + qy * qy + qz * qz - al * al)), sl = clamp((rb - ra) / L, -.95, .95);
    double h = clamp((al + off * sl / sqrt(1 - sl * sl)) / L, 0, 1); al -= h * L; return sqrt(al * al + off * off) - (ra + (rb - ra) * h);
}
#define PART(D, M) do { double d_ = (D); if (d_ < res) { res = d_; mat = M; } } while (0)

static double fig[5]; // ghost: wave phase, -, blink, right and left arm
static double ghost_field(v3 p) { // hovers; x forward, y up
    double far = ball(p, 0, 17, 0, 17); if (far > 5) { mat = M_MAIN; return far; }
    double a = atan2(p.z, p.x), rr = sqrt(p.x * p.x + p.z * p.z), low = 6 + 1.5 * sin(a * 5 + fig[0]), res, flare = clamp((15 - p.y) / 9, 0, 1); mat = M_MAIN;
    res = p.y > 18 ? ball(p, 0, 18, 0, 9.4) : rr - 9.4 - 1.5 * flare * flare; res = fmax(res, low - p.y) * .8; v3 m = { p.x, p.y, fabs(p.z) };
    res = smin(res, bone(m, 1, 15, 8.6, 2.1, 5, 13 + (p.z > 0 ? fig[3] : fig[4]), 11.6, 1.5), 1.5);
    PART(egg(m, 8.3, 20.5, 3.3, 1.6, 2.5 * fig[2], 1.6), M_DARK); PART(egg(m, 9.1, 16.3, 0, 1, 1.5, 1.4), M_DARK); PART(egg(m, 8.1, 17.6, 5.6, .8, .8, 1.3), M_PINK);
    return res;
}
static double field(v3 p) {
    double res = 1e9;
    switch (opt.look) {
    case L_3D: mat = M_MAIN; return sdf(p);
    case L_CRYSTAL: { // six-sided gem, tip at the origin, along +y
        double side = -1e9; mat = M_MAIN; for (int k = 0; k < 3; k++) side = fmax(side, fabs(p.x * cos(k * M_PI / 3 + .3) + p.z * sin(k * M_PI / 3 + .3)));
        double a = (side - .52 * p.y) * .887, b = (side - 6.6 + .75 * (p.y - 14.5)) * .8; return fmax(fmax(a, side - 6.4), fmax(b, p.y - 20)) - .35; }
    case L_ROCKET: { // nose at the origin, along +y
        double rr = sqrt(p.x * p.x + p.z * p.z), y = p.y, prof = y < 12 ? 5.4 * sqrt(clamp(1 - (12 - y) * (12 - y) / 146., 0, 1)) : 5.4 - .022 * (y - 12) * (y - 12);
        res = fmax(rr - prof, fmax(-y - .1, y - 21)) * .62; mat = y < 6.2 ? M_ACC : M_LIGHT; if (y > 17.6 && y < 19) mat = M_ACC;
        for (int k = 0; k < 3; k++) { double a = k * 2 * M_PI / 3 + M_PI / 2, u = p.x * cos(a) + p.z * sin(a), v = -p.x * sin(a) + p.z * cos(a);
            PART(fmax(fmax(fabs(v) - .8, fabs(u - 5.2) - 4.8), fmax((13.2 + u * .55) - y, y - 19.4 - u * .5)) * .8 - .3, M_MAIN); }
        PART(bone(p, 0, 20.5, 0, 3.2, 0, 22.4, 0, 3.7), M_DARK); PART(egg(p, 0, 11, -5.0, 2.7, 2.7, 1), M_MAIN); PART(egg(p, 0, 11, -5.5, 1.9, 1.9, .95), M_SKY); return res; }
    case L_GHOST: return ghost_field(p);
    default: mat = M_MAIN; // drop made of three joints, melted together
        for (int i = 0; i < 3; i++) { double d = bone(p, chain[i][0], chain[i][1], 0, chain[i][2], chain[i + 1][0], chain[i + 1][1], 0, chain[i + 1][2]); res = i ? smin(res, d, 3.5) : d; }
        return res * .92;
    }
}
static void spin_matrix(struct output *o, int flat, double m[3][3]) { // body hanging from the tip: tilt, heading, turn about its own axis
    double a = 2 * M_PI * o->lk * (cfg.linkgrow > 0), ca = cos(a), sa = sin(a), ax = flat ? .48 : 0, ay = flat ? .877 : 1, t[3][3], z[3][3];
    double cy = cos(o->yaw - .34), sy = sin(o->yaw - .34), kx = cos(.30 - o->pit + o->sc * .05), sx = sin(.30 - o->pit + o->sc * .05), hc = cos(o->ha - (flat ? REST : M_PI / 2)), hs = sin(o->ha - (flat ? REST : M_PI / 2));
    double rx[3][3] = { { 1, 0, 0 }, { 0, kx, -sx }, { 0, sx, kx } }, ry[3][3] = { { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } };
    double rr[3][3] = { { ca + ax * ax * (1 - ca), ax * ay * (1 - ca), ay * sa }, { ax * ay * (1 - ca), ca + ay * ay * (1 - ca), -ax * sa }, { -ay * sa, ax * sa, ca } };
    for (int j = 0; j < 3; j++) { z[0][j] = hc * rr[0][j] - hs * rr[1][j]; z[1][j] = hs * rr[0][j] + hc * rr[1][j]; z[2][j] = rr[2][j]; }
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { t[i][j] = 0; for (int k = 0; k < 3; k++) t[i][j] += ry[i][k] * z[k][j]; }
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { m[i][j] = 0; for (int k = 0; k < 3; k++) m[i][j] += rx[i][k] * t[k][j]; }
}
static void camera(struct output *o, double m[3][3]) { // looks down a little; local x forward, y up, z to the figure's right
    double e = .42, c = cos(o->psi), n = sin(o->psi);
    m[0][0] = c; m[0][1] = 0; m[0][2] = -n; m[1][0] = n * sin(e); m[1][1] = -cos(e); m[1][2] = c * sin(e); m[2][0] = -n * cos(e); m[2][1] = -sin(e); m[2][2] = -c * cos(e);
}
static int edgehits; // set by --cliptest: something touched the border of the raster window
static void solid(cairo_t *cr, struct output *o, double px) { // px: device pixels per unit
    enum { MAX = 400 }; static uint32_t buf[MAX * MAX]; int glass = opt.look == L_GLASS, gem = opt.look == L_CRYSTAL, spun = opt.look == L_3D || gem || opt.look == L_ROCKET;
    double x0 = -34, y0 = -34, span = 68, m[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }, sz = 1, lk = clamp(o->lk + o->gr, -.2, 1.3) * cfg.linkgrow;
    static const double rad[4] = { .7, 2.0, 4.0, 6.2 };
    for (int i = 0; i < 4; i++) { body_at(o, i, &chain[i][0], &chain[i][1]); chain[i][2] = rad[i] * (1 + .28 * lk * i / 3. + .05 * o->pr); }
    if (!spun && !PET) { double reach = 0; for (int i = 0; i < 4; i++) reach = fmax(reach, hypot(chain[i][0], chain[i][1]) + chain[i][2]); reach += 1.25 * cfg.rimw + 2; x0 = y0 = -reach; span = 2 * reach; }
    if (spun) {
        spin_matrix(o, opt.look == L_3D, m); sz = 1 - .14 * o->pr * cfg.squash + .1 * lk; span = 2 * (29 * fmax(sz, 1) + 1.25 * cfg.rimw + 2); x0 = y0 = -span / 2;
    } else if (PET) { // camera looks down a little; rows are screen right, screen down, into the screen
        x0 = -36; span = 72; y0 = -50; sz = 1; camera(o, m);
        { fig[0] = o->phase * 1.5 + (cfg.idle && !o->asleep ? o->t * 3 : 0); fig[2] = clamp(1 - o->nap * 1.4, .15, 1); if (cfg.idle && !o->asleep && fmod(o->t, 4.1) < .13) fig[2] = .15; double wv = 5 * clamp(o->lk, 0, 1.2) + 1.5 * o->wag; fig[3] = wv + 9 * clamp(o->hand[1], -.2, 1.2) * cfg.squash; fig[4] = wv * .3 + 9 * clamp(o->hand[0], -.2, 1.2) * cfg.squash; }
    }
    int n = (int)clamp(span * px * (PET ? 1.35 : 2), 48, getenv("DC_PREVIEW_SCALE") ? MAX : PET ? 116 : 160) & ~3; double u = span / n;
    #define INV(X, Y, Z) (v3){ (m[0][0] * (X) + m[1][0] * (Y) + m[2][0] * (Z)) / sz, (m[0][1] * (X) + m[1][1] * (Y) + m[2][1] * (Z)) / sz, (m[0][2] * (X) + m[1][2] * (Y) + m[2][2] * (Z)) / sz }
    const double edge = 1.25 * cfg.rimw, zn = PET ? -46 : -30, zf = PET ? 40 : 30;
    const double cm[3] = { cfg.c[0], cfg.c[1], cfg.c[2] }, lum = .3 * cm[0] + .59 * cm[1] + .11 * cm[2];
    double pal[8][3] = { { cm[0], cm[1], cm[2] }, { .97, .94, .90 }, { .07, .07, .10 }, { .95, .56, .62 }, { .98, .76, .25 }, { .72, .86, .30 }, { .45, .78, .98 }, { 0 } };
    for (int q = 0; q < 3; q++) pal[M_ACC][q] = lum > .45 ? cm[q] * .62 : cm[q] + (1 - cm[q]) * .38; // accent: shade of the main colour
    memset(buf, 0, sizeof buf);
    for (int bj = 0; bj < n; bj += 4) for (int bi = 0; bi < n; bi += 4) { // coarse pass: skip empty 4x4 tiles, share the start depth
        double BX = x0 + (bi + 2) * u, BY = y0 + (bj + 2) * u, rd = 2.9 * u, z0 = zn; int any = 0;
        for (int k = 0; k < 50 && z0 < zf; k++) { double d = field(INV(BX, BY, z0)) * sz; if (d < rd + edge + u) { any = 1; break; } z0 += d - rd; }
        if (!any) continue;
        for (int j = bj; j < bj + 4; j++) for (int i = bi; i < bi + 4; i++) {
            double X = x0 + (i + .5) * u, Y = y0 + (j + .5) * u, z = z0, near = 1e9; int hit = 0;
            for (int k = 0; k < 36 && z < zf; k++) { double d = field(INV(X, Y, z)) * sz; if (d < near) near = d; if (d < .06) { hit = 1; break; } z += d; }
            double cov = clamp((edge + u * .5 - near) / u, 0, 1), c[3]; if (!hit && cov <= 0) continue;
            if (hit) {
                const double e = .12; double c0 = field(INV(X, Y, z)); int mt = mat; double nx = field(INV(X + e, Y, z)) - c0, ny = field(INV(X, Y + e, z)) - c0, nz = field(INV(X, Y, z + e)) - c0;
                double l = sqrt(nx * nx + ny * ny + nz * nz) + 1e-9; nx /= l; ny /= l; nz /= l;
                double dif = fmax(0, -.30 * nx - .48 * ny - .82 * nz), sky = .5 - .5 * ny, h = fmax(0, -.23 * nx - .34 * ny - .91 * nz), *b = pal[mt];
                double spec = (pow(h, 60) * .75 + pow(h, 12) * .12) * cfg.shine, fr = pow(1 - fmin(1, fabs(nz)), 3) * .35;
                for (int q = 0; q < 3; q++) c[q] = clamp((b[q] * .93 + .05) * (.34 + .26 * sky + .74 * dif) + spec + fr * (.4 + .6 * b[q]), 0, 1);
                cov = 1;
                if (glass || gem) { // tinted water: clear centre, bright edge, light collecting on the far side
                    double f2 = pow(1 - fmin(1, fabs(nz)), 1.6), glow = pow(fmax(0, .45 * nx + .6 * ny - .25 * nz), 1.5);
                    for (int q = 0; q < 3; q++) c[q] = clamp((b[q] * .85 + .12) * ((gem ? .42 : .62) + (gem ? .8 : .5) * dif) + glow * (.35 + .5 * b[q]) + spec * 1.5, 0, 1);
                    cov = clamp((gem ? .72 : .42) + .5 * f2 + .35 * glow + spec * 1.2, 0, 1);
                }
            } else for (int q = 0; q < 3; q++) c[q] = cfg.rim[q];
            if (cov > .1 && (!i || !j || i == n - 1 || j == n - 1)) edgehits++;
            buf[j * n + i] = (uint32_t)(cov * 255 + .5) << 24 | (uint32_t)(c[0] * cov * 255 + .5) << 16 | (uint32_t)(c[1] * cov * 255 + .5) << 8 | (uint32_t)(c[2] * cov * 255 + .5);
        }
    }
    cairo_surface_t *im = cairo_image_surface_create_for_data((void *)buf, CAIRO_FORMAT_ARGB32, n, n, n * 4);
    cairo_save(cr); double lift = 1 - .7 * o->pr; // pressed: closer to the ground, tighter shadow
    if (!PET) for (int i = 0; i < 6; i++) { cairo_save(cr); cairo_translate(cr, (.8 + i * .45) * lift, (1.6 + i * .8) * lift); cairo_scale(cr, u, u); cairo_set_source_rgba(cr, 0, 0, 0, (glass ? .035 : .06) * cfg.shadow); cairo_mask_surface(cr, im, x0 / u, y0 / u); cairo_restore(cr); }
    cairo_scale(cr, u, u); cairo_set_source_surface(cr, im, x0 / u, y0 / u); cairo_paint(cr); cairo_restore(cr); cairo_surface_destroy(im);
}
static void flame(cairo_t *cr, struct output *o) { // rocket exhaust, grows with speed
    double v = clamp(hypot(o->vx, o->vy) / 1500, 0, 1), L = (3 + 15 * v) * clamp(v * 12, 0, 1) * (1 + .15 * sin(o->t * 60)); if (L < 1) return;
    cairo_save(cr); cairo_rotate(cr, o->ha);
    for (int i = 0; i < 2; i++) { double l = L * (i ? .6 : 1), w = i ? 1.9 : 3.4; cairo_new_path(cr); cairo_move_to(cr, 21, -w); cairo_curve_to(cr, 24 + l * .4, -w * 1.3, 24 + l * .7, -w * .3, 24 + l, 0); cairo_curve_to(cr, 24 + l * .7, w * .3, 24 + l * .4, w * 1.3, 21, w); cairo_close_path(cr);
        if (i) cairo_set_source_rgb(cr, 1, .90, .45); else cairo_set_source_rgb(cr, 1, .50, .12); cairo_fill(cr); }
    cairo_restore(cr);
}
/* ---- cursors added by the user ---- */
static double fxlife(int b) { static const double f[] = { 1, 1.1, 1.1, 1.6, 2, 2.2, 2, 1.3, 1, 1.3, 1.8 }; return cfg.fxtime * f[fxs[b].type]; } // slow effects need more time to be seen
static double act_len(int a) {
    if (opt.look != L_CUSTOM || pack.clip[a] < 0) return .3;
    return clamp(pack.model ? model_clip_len(pack.model, pack.clip[a]) / pack.speed : pack.frames[a] / pack.fps, .15, 1.6);
}
static void custom_model(cairo_t *cr, struct output *o, double px) {
    static uint32_t buf[400 * 400]; struct layer l[8]; int nl = 0; double w = clamp(o->walk, 0, 1), run = clamp((hypot(o->cvx, o->cvy) - 420) / 500, 0, 1), t = o->t * pack.speed, gait = o->phase / (2 * M_PI);
    #define LOOP(A, T, W) do { int c_ = pack.clip[A]; if (c_ >= 0 && (W) > .002) { double n_ = fmax(model_clip_len(pack.model, c_), .01); l[nl++] = (struct layer){ c_, fmod((T), n_), nl ? (W) : 1 }; } } while (0)
    LOOP(A_IDLE, cfg.idle && !o->asleep ? t : 0, 1);
    if (pack.follow) { LOOP(A_WALK, gait * fmax(model_clip_len(pack.model, fmax(pack.clip[A_WALK], 0)), .01), pack.clip[A_WALK] >= 0 && model_clips(pack.model) ? w : 0);
        LOOP(A_RUN, gait * fmax(model_clip_len(pack.model, fmax(pack.clip[A_RUN], 0)), .01), w * run); }
    LOOP(A_LINK, t, clamp(o->lk + o->gr, 0, 1)); LOOP(A_SLEEP, 0, clamp(o->nap, 0, 1)); LOOP(A_SHAKE, t, clamp(o->zoom / 1.2, 0, 1));
    if (o->act && pack.clip[o->act] >= 0) { double p = (o->t - o->act_t) / act_len(o->act); l[nl++] = (struct layer){ pack.clip[o->act], clamp(p, 0, 1) * model_clip_len(pack.model, pack.clip[o->act]), nl ? clamp(fmin(p, 1 - p) * 7, 0, 1) : 1 }; }
    struct swing sw[2] = { { pack.bone[0], -pack.swing * clamp(o->hand[0], -.3, 1.3) * cfg.squash }, { pack.bone[1], -pack.swing * clamp(o->hand[1], -.3, 1.3) * cfg.squash } };
    model_pose(pack.model, l, nl, sw, 2);
    double m[3][3], v[3][3], org[3] = { (pack.lo[0] + pack.hi[0]) / 2, pack.follow ? pack.lo[1] : pack.hi[1], (pack.lo[2] + pack.hi[2]) / 2 }, x0, y0, u, c = cos(pack.turn), n = sin(pack.turn);
    double tall = pack.hi[1] - pack.lo[1], wide = fmax(pack.hi[0] - pack.lo[0], pack.hi[2] - pack.lo[2]), k = packsize() / fmax(fmax(tall, wide * .7), 1e-9) * (1 - .06 * o->pr * cfg.squash);
    if (pack.follow) { camera(o, m); for (int i = 0; i < 3; i++) { double f = m[i][0], up = m[i][1], sd = m[i][2]; v[i][0] = -sd * c + f * n; v[i][1] = up; v[i][2] = f * c + sd * n; } } // glTF: +z is the front, +x its left
    else { spin_matrix(o, 0, m); for (int i = 0; i < 3; i++) { double a = m[i][0], b = -m[i][2]; v[i][0] = a * c + b * n; v[i][1] = -m[i][1]; v[i][2] = b * c - a * n; } }
    int e = model_draw(pack.model, v, org, k, px * 1.6, getenv("DC_PREVIEW_SCALE") ? 400 : 170, buf, cfg.rim, 1.25 * cfg.rimw, cfg.shine, pack.tint ? cfg.c : NULL, &x0, &y0, &u); if (!e) return;
    cairo_surface_t *im = cairo_image_surface_create_for_data((void *)buf, CAIRO_FORMAT_ARGB32, e, e, e * 4); cairo_save(cr);
    if (!pack.follow) for (int i = 0; i < 6; i++) { cairo_save(cr); cairo_translate(cr, x0 + .8 + i * .45, y0 + 1.6 + i * .8); cairo_scale(cr, u, u); cairo_set_source_rgba(cr, 0, 0, 0, .06 * cfg.shadow); cairo_mask_surface(cr, im, 0, 0); cairo_restore(cr); }
    cairo_translate(cr, x0, y0); cairo_scale(cr, u, u); cairo_set_source_surface(cr, im, 0, 0); cairo_paint(cr); cairo_restore(cr); cairo_surface_destroy(im);
}
static void custom_sprite(cairo_t *cr, struct output *o) {
    double w = clamp(o->walk, 0, 1), run = hypot(o->cvx, o->cvy) > 600; int a = A_IDLE, cw = cairo_image_surface_get_width(pack.sheet) / pack.cols, ch = cairo_image_surface_get_height(pack.sheet) / pack.rows;
    if (pack.follow && w > .25) a = run && pack.clip[A_RUN] >= 0 ? A_RUN : A_WALK;
    if (o->lk > .5 && w < .3 && pack.clip[A_LINK] >= 0) a = A_LINK;
    if (o->nap > .5 && pack.clip[A_SLEEP] >= 0) a = A_SLEEP;
    if (o->zoom > .5 && pack.clip[A_SHAKE] >= 0) a = A_SHAKE;
    if (o->act && pack.clip[o->act] >= 0) a = o->act;
    if (pack.clip[a] < 0) a = A_IDLE;
    int n = pack.frames[a] > 0 ? pack.frames[a] : 1, f = o->act == a ? (int)((o->t - o->act_t) * pack.fps) : a == A_WALK || a == A_RUN ? (int)(o->phase / (2 * M_PI) * n) : (cfg.idle && !o->asleep) || a != A_IDLE ? (int)fmod(o->t * pack.fps, n) : 0;
    if (f >= n) f = n - 1;
    if (f < 0) f = 0;
    double k = packsize() / fmax(ch, 1), sq = o->pr * cfg.squash, x = pack.hotx * cw, y = pack.hoty * ch; cairo_save(cr);
    if (pack.follow) { cairo_translate(cr, 0, -fabs(sin(o->phase)) * w * 2.5); cairo_rotate(cr, .06 * sin(o->phase) * w); if (pack.flip && cos(o->psi) < 0) cairo_scale(cr, -1, 1); }
    else if (pack.rotate) cairo_rotate(cr, o->ha - REST);
    cairo_scale(cr, k * (1 + .08 * sq), k * (1 - .14 * sq)); cairo_rectangle(cr, -x, -y, cw, ch); cairo_clip(cr);
    cairo_set_source_surface(cr, pack.sheet, -x - f % pack.cols * cw, -y - (fmax(pack.clip[a], 0) + f / pack.cols) * ch); cairo_pattern_set_filter(cairo_get_source(cr), k >= 1.5 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD); cairo_paint(cr); cairo_restore(cr);
}
static void custom(cairo_t *cr, struct output *o) { double ux = 1, uy = 0; cairo_user_to_device_distance(cr, &ux, &uy); if (pack.model) custom_model(cr, o, hypot(ux, uy)); else if (pack.sheet) custom_sprite(cr, o); }
static int pack_load(const char *dir, char *err, size_t en) { // returns 0 and leaves nothing loaded on failure
    char p[700], l[400], file[256] = "", name[A_N][128] = { "" }, bone[2][128] = { "", "" }; snprintf(p, sizeof p, "%s/cursor.conf", dir); FILE *f = fopen(p, "r");
    if (pack.model) model_free(pack.model);
    if (pack.sheet) cairo_surface_destroy(pack.sheet);
    memset(&pack, 0, sizeof pack); pack.follow = pack.flip = pack.cols = pack.rows = 1; pack.size = 46; pack.fps = 12; pack.speed = 1; pack.swing = 1; pack.hotx = -1; pack.hoty = -1; pack.bone[0] = pack.bone[1] = -1; for (int i = 0; i < A_N; i++) pack.clip[i] = -1;
    if (!f) { snprintf(err, en, "cursor.conf missing"); return 0; }
    while (fgets(l, sizeof l, f)) { char *v = strchr(l, '='); if (!v) continue; *v++ = 0; v[strcspn(v, "\r\n")] = 0; double d = g_ascii_strtod(v, NULL);
        if (!strcmp(l, "file")) snprintf(file, sizeof file, "%s", v); else if (!strcmp(l, "kind")) pack.follow = strcmp(v, "pointer") != 0; else if (!strcmp(l, "tint")) pack.tint = d > 0; else if (!strcmp(l, "rotate")) pack.rotate = d > 0; else if (!strcmp(l, "flip")) pack.flip = d > 0;
        else if (!strcmp(l, "size")) pack.size = clamp(d, 10, 110); else if (!strcmp(l, "turn")) pack.turn = d * M_PI / 180; else if (!strcmp(l, "fps")) pack.fps = clamp(d, 1, 60); else if (!strcmp(l, "speed")) pack.speed = clamp(d, .1, 5); else if (!strcmp(l, "swing")) pack.swing = clamp(d, -180, 180) * M_PI / 180;
        else if (!strcmp(l, "cols")) pack.cols = (int)clamp(d, 1, 256); else if (!strcmp(l, "rows")) pack.rows = (int)clamp(d, 1, 256); else if (!strcmp(l, "hotx")) pack.hotx = clamp(d, 0, 1); else if (!strcmp(l, "hoty")) pack.hoty = clamp(d, 0, 1);
        else if (!strcmp(l, "bone.left")) snprintf(bone[0], 128, "%s", v); else if (!strcmp(l, "bone.right")) snprintf(bone[1], 128, "%s", v);
        else for (int i = 1; i < A_N; i++) { if (g_str_has_prefix(l, "anim.") && !strcmp(l + 5, acts[i])) snprintf(name[i], 128, "%s", v); if (g_str_has_prefix(l, "frames.") && !strcmp(l + 7, acts[i])) pack.frames[i] = (int)clamp(d, 1, 4096); } }
    fclose(f); if (!*file || strchr(file, '/')) { snprintf(err, en, "no file= in cursor.conf"); return 0; }
    snprintf(p, sizeof p, "%s/%s", dir, file);
    if (g_str_has_suffix(file, ".png")) {
        pack.sheet = cairo_image_surface_create_from_png(p); int ok = cairo_surface_status(pack.sheet) == CAIRO_STATUS_SUCCESS;
        if (!ok || cairo_image_surface_get_width(pack.sheet) < pack.cols || cairo_image_surface_get_height(pack.sheet) < pack.rows) { cairo_surface_destroy(pack.sheet); pack.sheet = NULL; snprintf(err, en, "picture unreadable or smaller than its grid"); return 0; }
        for (int i = 1; i < A_N; i++) { if (*name[i]) pack.clip[i] = (int)clamp(atoi(name[i]), 0, pack.rows - 1); if (!pack.frames[i]) pack.frames[i] = pack.cols; int room = (pack.rows - (pack.clip[i] > 0 ? pack.clip[i] : 0)) * pack.cols; if (pack.frames[i] > room) pack.frames[i] = room; }
        if (pack.hotx < 0) pack.hotx = pack.follow ? .5 : 0;
        if (pack.hoty < 0) pack.hoty = pack.follow ? 1 : 0;
        return 1;
    }
    if (!(pack.model = model_load(p, err, en))) return 0;
    model_bounds(pack.model, pack.lo, pack.hi); for (int i = 1; i < A_N; i++) if (*name[i]) pack.clip[i] = model_find_clip(pack.model, name[i]);
    for (int i = 0; i < 2; i++) pack.bone[i] = model_find_node(pack.model, bone[i]);
    if (pack.clip[A_IDLE] >= 0) { struct layer b = { pack.clip[A_IDLE], 0, 1 }; model_pose(pack.model, &b, 1, NULL, 0); }
    return 1;
}
static void rubber(cairo_t *cr, struct output *o, double x, double y) { // longer along the pull, slimmer across, around x,y
    double s = clamp(o->pl, -.3, .8), a = .5 * atan2(o->ps, o->pc); if (fabs(s) < .002) return;
    cairo_translate(cr, x, y); cairo_rotate(cr, a); cairo_scale(cr, 1 + s, 1 / sqrt(1 + s)); cairo_rotate(cr, -a); cairo_translate(cr, -x, -y);
}
static void figure(cairo_t *cr, struct output *o) {
    double ux = 1, uy = 0, n = clamp(o->nap, 0, 1), diz = clamp(o->zoom / 1.5, 0, 1), up = opt.look == L_GHOST ? 3 + 1.5 * (cfg.idle && !o->asleep ? sin(o->t * 2.2) : 0) + 2 * o->walk - 5 * n : 0; cairo_user_to_device_distance(cr, &ux, &uy);
    cairo_save(cr); cairo_translate(cr, o->cx - o->x, o->cy - o->y);
    for (int i = 0; i < 6; i++) { cairo_save(cr); cairo_scale(cr, (opt.look == L_GHOST ? 9 - up * .4 : packsize() * .24) + i * 1.5, (opt.look == L_GHOST ? 4.6 : packsize() * .1) + i * .9); cairo_new_path(cr); cairo_arc(cr, 0, 0, 1, 0, 7); cairo_restore(cr); cairo_set_source_rgba(cr, 0, 0, 0, .05 * cfg.shadow); cairo_fill(cr); }
    cairo_translate(cr, 0, -up); rubber(cr, o, 0, -10); if (opt.look == L_CUSTOM) custom(cr, o); else solid(cr, o, hypot(ux, uy));
    double hx = 0, hy = opt.look == L_CUSTOM ? -packsize() * .8 : -22;
    if (diz > .1) for (int i = 0; i < 3; i++) { double a = o->t * 5 + i * 2.1, x = hx + 13 * cos(a), y = hy - 13 + 3.5 * sin(a); cairo_new_path(cr);
        for (int k = 0; k < 10; k++) { double q = k & 1 ? 1.4 : 3.4; cairo_line_to(cr, x + q * sin(k * M_PI / 5), y - q * cos(k * M_PI / 5)); }
        cairo_close_path(cr); cairo_set_source_rgba(cr, .45, .33, .05, diz); cairo_set_line_width(cr, 1.2); cairo_stroke_preserve(cr); cairo_set_source_rgba(cr, 1, .82, .30, diz); cairo_fill(cr); }
    if (n > .5) for (int i = 0; i < 2; i++) { double x = hx + (cos(o->psi) >= 0 ? 1 : -1) * (9 + 6 * i), y = hy - 12 - 8 * i, q = 2 + i; cairo_new_path(cr); cairo_move_to(cr, x - q, y - q); cairo_line_to(cr, x + q, y - q); cairo_line_to(cr, x - q, y + q); cairo_line_to(cr, x + q, y + q); ink(cr, 1.3); }
    cairo_restore(cr);
}
static void effects(cairo_t *cr, struct output *o) {
    for (int i = 0; i < o->nrip; i++) {
        double p = clamp((o->t - o->rip[i].t) / fxlife(o->rip[i].b), 0, 1), e = 1 - pow(1 - p, 2.4), X = (o->rip[i].x - o->x) / cfg.scale, Y = (o->rip[i].y - o->y) / cfg.scale, seed = fmod(o->rip[i].t * 7, 2 * M_PI), q = cfg.fxsize; int b = o->rip[i].b, fx = fxs[b].type;
        int n = (int)((b == 1 ? 9 : b == 2 ? 5 : 7) * cfg.fxcount + .5); if (p >= 1 || fx == FX_NONE) continue;
        cairo_save(cr); cairo_translate(cr, X, Y); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        #define RIM(A) cairo_set_source_rgba(cr, cfg.rim[0], cfg.rim[1], cfg.rim[2], A)
        #define COL(A) cairo_set_source_rgba(cr, cfg.c[0], cfg.c[1], cfg.c[2], A)
        if (fx == FX_RING) for (int k = 0; k < (b == 1 ? 2 : 1); k++) { // right: two rings, middle: dashed
            double rad = (4 + 20 * e) * q * (k ? .55 : 1), dash = rad * M_PI / 6; cairo_save(cr); cairo_new_path(cr); cairo_arc(cr, 0, 0, rad, 0, 2 * M_PI); if (b == 2) cairo_set_dash(cr, &dash, 1, 0);
            RIM(.9 * (1 - p)); cairo_set_line_width(cr, 4); cairo_stroke_preserve(cr); COL(1 - p); cairo_set_line_width(cr, 2); cairo_stroke(cr); cairo_restore(cr); }
        else if (fx == FX_WAVE) { cairo_new_path(cr); cairo_arc(cr, 0, 0, 26 * e * q + 1, 0, 7); COL(.35 * (1 - p)); cairo_fill_preserve(cr); RIM(.8 * (1 - p)); cairo_set_line_width(cr, 1.5); cairo_stroke(cr); }
        else if (fx == FX_RAYS) for (int k = 0; k < n + 1; k++) { double a = 2 * M_PI * k / (n + 1) - M_PI / 2, r1 = (6 + 17 * e) * q, r0 = r1 - 8 * q * (1 - p) - .5; cairo_new_path(cr); cairo_move_to(cr, r0 * cos(a), r0 * sin(a)); cairo_line_to(cr, r1 * cos(a), r1 * sin(a));
            RIM(1); cairo_set_line_width(cr, (4.4 * (1 - p) + .4) * q); cairo_stroke_preserve(cr); COL(1); cairo_set_line_width(cr, 2.4 * (1 - p) * q); cairo_stroke(cr); }
        else for (int k = 0; k < n; k++) { // everything else: particles
            double a = 2 * M_PI * k / n + seed, v = ((b == 1 && k & 1 ? 14 : 22) + 3 * sin(k * 2.4)) * q, x = cos(a) * (3 + v * e), y = sin(a) * (3 + v * e) + 9 * p * p, z = q * (1 - p * p), fade = clamp((1 - p) * 3, 0, 1); cairo_save(cr);
            if (fx == FX_BUBBLES) { x = cos(a) * v * e * .8 + 2 * sin(p * 9 + k); y = sin(a) * v * e * .4 - 26 * p * q; }
            if (fx == FX_PIXELS) { x = round(x / (3 * q)) * 3 * q; y = round(y / (3 * q)) * 3 * q; }
            cairo_translate(cr, x, y); cairo_new_path(cr);
            switch (fx) {
            case FX_SPLASH: cairo_arc(cr, 0, 0, (2.5 + .6 * sin(k * 1.7)) * z + 1.1 * (1 - p), 0, 7); RIM(1); cairo_fill(cr); cairo_arc(cr, 0, 0, (2.5 + .6 * sin(k * 1.7)) * z, 0, 7); COL(1); cairo_fill(cr); break;
            case FX_STARS: cairo_rotate(cr, seed + p * 4 * (k & 1 ? 1 : -1)); for (int j = 0; j < 10; j++) { double w = (j & 1 ? 1.9 : 4.4) * z; cairo_line_to(cr, w * sin(j * M_PI / 5), -w * cos(j * M_PI / 5)); } cairo_close_path(cr); RIM(1); cairo_set_line_width(cr, 2 * z); cairo_stroke_preserve(cr); COL(1); cairo_fill(cr); break;
            case FX_HEARTS: cairo_translate(cr, 0, -16 * p * q); cairo_rotate(cr, .3 * sin(p * 8 + k)); cairo_scale(cr, z * 1.15, z * 1.15); cairo_move_to(cr, 0, 3.6); cairo_curve_to(cr, -6.5, -1, -3.2, -5.2, 0, -2); cairo_curve_to(cr, 3.2, -5.2, 6.5, -1, 0, 3.6); cairo_close_path(cr); RIM(1); cairo_set_line_width(cr, 1.8); cairo_stroke_preserve(cr); COL(1); cairo_fill(cr); break;
            case FX_CONFETTI: { static const double hue[6][3] = { { .95, .30, .35 }, { 1, .75, .20 }, { .25, .80, .50 }, { .25, .60, 1 }, { .70, .45, .95 }, { 1, .50, .75 } }; const double *h = hue[(k + (int)(seed * 9)) % 6]; cairo_translate(cr, 0, 14 * p * p * q); cairo_rotate(cr, seed + k + p * 9); cairo_scale(cr, 1, cos(p * 14 + k)); cairo_rectangle(cr, -2.4 * q, -1.4 * q, 4.8 * q, 2.8 * q); cairo_set_source_rgba(cr, h[0], h[1], h[2], fade); cairo_fill(cr); break; }
            case FX_BUBBLES: { double w = (2.4 + 1.6 * fabs(sin(k * 1.3))) * q * (.5 + .5 * e); cairo_arc(cr, 0, 0, w, 0, 7); COL(.25 * fade); cairo_fill_preserve(cr); RIM(.9 * fade); cairo_set_line_width(cr, 2.2); cairo_stroke_preserve(cr); COL(fade); cairo_set_line_width(cr, 1.1); cairo_stroke(cr); cairo_arc(cr, -w * .35, -w * .35, w * .2, 0, 7); RIM(fade); cairo_fill(cr); break; }
            case FX_PIXELS: { double w = (p < .5 ? 3 : p < .8 ? 2 : 1) * q; cairo_rectangle(cr, -w / 2 - .7, -w / 2 - .7, w + 1.4, w + 1.4); RIM(1); cairo_fill(cr); cairo_rectangle(cr, -w / 2, -w / 2, w, w); COL(1); cairo_fill(cr); break; }
            case FX_IMAGE: if (fxs[b].img) { double iw = cairo_image_surface_get_width(fxs[b].img), ih = cairo_image_surface_get_height(fxs[b].img), w = 12 * q * (.6 + .4 * (1 - p)) / fmax(iw, ih); cairo_rotate(cr, .5 * sin(p * 5 + k)); cairo_scale(cr, w, w); cairo_set_source_surface(cr, fxs[b].img, -iw / 2, -ih / 2); cairo_paint_with_alpha(cr, fade); } break;
            }
            cairo_restore(cr);
        }
        cairo_restore(cr);
    }
    if (cfg.arrows && o->scg > .02 && o->t - o->sct > .045) { // two chevrons gliding in scroll direction
        cairo_save(cr); cairo_translate(cr, PET ? (o->cx > o->x ? -18 : 18) : 30 * (cos(o->ha) > -.2 ? 1 : -1), 9); if (o->schor) cairo_rotate(cr, -M_PI / 2); cairo_scale(cr, 1, o->scdir); cairo_translate(cr, 0, 5 * (1 - o->scg) - 2);
        cairo_push_group(cr); cairo_new_path(cr);
        for (int i = 0; i < 2; i++) { cairo_move_to(cr, -4, i * 6 - 4); cairo_line_to(cr, 0, i * 6); cairo_line_to(cr, 4, i * 6 - 4); }
        ink(cr, 2); cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, fmin(1, o->scg * 1.6)); cairo_restore(cr);
    }
}
static double extent(void) { // farthest any pointer reaches from its tip, in units; keeps the enlarged pointer inside the overlay
    double len = fmax(cfg.length, .8);
    if (opt.look == L_CUSTOM) return pack.model ? pack.size * 1.5 + 6 : pack.sheet ? pack.size * 1.15 * hypot(1, (double)cairo_image_surface_get_width(pack.sheet) / pack.cols * pack.rows / cairo_image_surface_get_height(pack.sheet)) : 40;
    return opt.look == L_BEADS ? 43 * len + 4 : opt.look == L_ROCKET ? 46 : opt.look == L_3D || opt.look == L_ARROW || opt.look == L_CRYSTAL ? 36 : 27 * len + 4;
}
static void paint_flow(cairo_t *cr, struct output *o) {
    cairo_scale(cr, cfg.scale, cfg.scale); if (o->kind != K_NONE) effects(cr, o);
    if (PET && o->kind != K_NONE) figure(cr, o);
    double nap = clamp(o->nap, 0, 1), z = PET ? 1 : fmin(fmax(1 + o->zoom, .2), (SIZE / 2 - 6) / (extent() * cfg.scale * (1 + fmax(o->pl, 0)))) * (1 - .1 * nap), m = clamp(o->mix, 0, 1);
    for (int i = 0; i < 2; i++) { // old shape shrinks away while the new one pops in
        double f = i ? m : 1 - m; if (f < .02) continue;
        cairo_save(cr); cairo_scale(cr, z * (.5 + .5 * (i ? o->mix : f)), z * (.5 + .5 * (i ? o->mix : f)));
        cairo_push_group(cr); enum kind k = i ? o->kind : o->prev;
        if (!pointer(k)) { double q = 1 - .2 * o->pr * cfg.squash; cairo_translate(cr, o->schor ? o->sc * .6 : 0, o->schor ? 0 : o->sc * .6); cairo_scale(cr, q, q); }
        if (!PET && (pointer(k) || k == K_MOVE)) rubber(cr, o, 0, 0); // the tip stays where it points
        glyph(cr, o, k);
        cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, f * (1 - .2 * nap) * cfg.alpha); cairo_restore(cr);
    }
}
static void paint(cairo_t *cr, struct output *o, double cx, double cy) {
    if (opt.mode == FLOW && o->kind != K_IMAGE) { cairo_save(cr); cairo_translate(cr, cx, cy); paint_flow(cr, o); cairo_restore(cr); return; }
    if (opt.mode == FLOW) { cairo_save(cr); cairo_translate(cr, cx, cy); cairo_scale(cr, cfg.scale, cfg.scale); effects(cr, o); cairo_restore(cr); }
    if (!image) return;
    cairo_save(cr); cairo_translate(cr, cx, cy);
    if (o->str > .001) { double d = atan2(o->vy, o->vx);
        cairo_rotate(cr, d); cairo_scale(cr, 1 + o->str, 1 / (1 + o->str * .6)); cairo_rotate(cr, -d); }
    cairo_rotate(cr, o->ang); double z = fmax(1 + o->zoom, .2); cairo_scale(cr, z * iscale, z * iscale);
    if (nanim > 1) { // animated theme cursor
        double len = 0, t = now(); int i = 0; for (int k = 0; k < nanim; k++) len += anim[k].delay;
        for (t = fmod(t, len); i < nanim - 1 && t >= anim[i].delay; i++) t -= anim[i].delay;
        image = anim[i].s;
    }
    cairo_set_source_surface(cr, image, -hotx, -hoty); cairo_paint(cr); cairo_restore(cr);
}

/* ---- wayland ---- */
static void render(struct output *o);
static void frame_done(void *d, struct wl_callback *cb, uint32_t t) {
    struct output *o = d; wl_callback_destroy(cb); o->frame = NULL; render(o);
}
static const struct wl_callback_listener frame_l = { frame_done };
static void buf_release(void *d, struct wl_buffer *b) {
    ((struct buf *)d)->busy = 0;
    for (struct output *o = outputs; o; o = o->next) if (o->configured && !o->drawn && o->oldsurf) { // a fresh surface had no free buffer; it gets no frame events until it has one
        if (o->frame) { wl_callback_destroy(o->frame); o->frame = NULL; } render(o); }
}
static const struct wl_buffer_listener buf_l = { buf_release };

static void render(struct output *o) {
    if (o->frame && now() - o->frame_t > .1) { wl_callback_destroy(o->frame); o->frame = NULL; } // the answer got lost, for example because the surface was not shown
    if (!o->configured || o->frame) return;
    int show = opt.mode == FLOW && kind != K_IMAGE ? kind != K_NONE && (o->valid || (o->last && kind == K_HIDDEN)) : o->valid && image;
    if (!show && !o->visible && o->drawn) return;
    int busy = show ? step(o, now()) || nanim > 1 : 0;
    if (!busy && show && (PET || (opt.look == L_CUSTOM && (pack.model ? pack.clip[A_IDLE] >= 0 : pack.frames[A_IDLE] > 1))) && opt.mode == FLOW && cfg.idle && !o->asleep && idletimer) { struct timespec ts = { 0, opt.look == L_CUSTOM ? 40000000 : 80000000 }; pw_loop_update_timer(pw_main_loop_get_loop(loop), idletimer, &ts, NULL, false); }
    struct buf *b = NULL;
    for (int i = 0; i < NBUF; i++) if (!o->bufs[i].busy) { b = &o->bufs[i]; break; }
    if (b) {
        cairo_surface_t *s = cairo_image_surface_create_for_data(b->px, CAIRO_FORMAT_ARGB32, SIZE, SIZE, SIZE * 4);
        cairo_t *cr = cairo_create(s);
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR); cairo_paint(cr); cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        if (show) {
            double x = o->x + opt.ox - SIZE / 2, y = o->y + opt.oy - SIZE / 2, fx = floor(x), fy = floor(y);
            zwlr_layer_surface_v1_set_margin(o->layer, (int)fy, 0, 0, (int)fx);
            for (int i = 0; i < o->nrip; i++) if (!o->rip[i].shown++) { o->rip[i].first = now(); if (o->t) o->rip[i].t = o->t; } // the effect starts when it can be seen
            paint(cr, o, SIZE / 2 + x - fx, SIZE / 2 + y - fy);
        }
        cairo_destroy(cr); cairo_surface_flush(s); cairo_surface_destroy(s);
        wl_surface_attach(o->surf, b->wl, 0, 0); wl_surface_damage_buffer(o->surf, 0, 0, SIZE, SIZE);
        b->busy = 1; o->drawn = 1; frames++;
    }
    o->visible = show; if (!busy && !((PET || opt.look == L_CUSTOM) && cfg.idle)) o->t = 0;
    if (busy || !b) { o->frame = wl_surface_frame(o->surf); o->frame_t = now(); wl_callback_add_listener(o->frame, &frame_l, o); }
    wl_surface_commit(o->surf);
    if (o->oldsurf && b) { zwlr_layer_surface_v1_destroy(o->oldlayer); wl_surface_destroy(o->oldsurf); o->oldsurf = NULL; }
    wl_display_flush(dpy);
}
static void layer_conf(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    struct output *o = d; zwlr_layer_surface_v1_ack_configure(l, serial);
    if (l != o->layer) return; // still for the surface that is being replaced; drawing on the new one now would end the connection
    if (!o->configured) { o->configured = 1; render(o); }
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *l) { if (l == ((struct output *)d)->layer) { ((struct output *)d)->configured = 0; quit(75, "overlay closed"); } }
static const struct zwlr_layer_surface_v1_listener layer_l = { layer_conf, layer_closed };

static void surface_create(struct output *o) {
    o->surf = wl_compositor_create_surface(comp);
    struct wl_region *r = wl_compositor_create_region(comp); // empty: clicks pass through
    wl_surface_set_input_region(o->surf, r); wl_region_destroy(r);
    o->layer = zwlr_layer_shell_v1_get_layer_surface(shell, o->surf, o->wl, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "twirl");
    zwlr_layer_surface_v1_set_size(o->layer, SIZE, SIZE);
    zwlr_layer_surface_v1_set_anchor(o->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_exclusive_zone(o->layer, -1);
    zwlr_layer_surface_v1_add_listener(o->layer, &layer_l, o); wl_surface_commit(o->surf);
}
// Within the overlay layer the newest surface is on top. When a popup opened above us, put a fresh
// surface in front and drop the old one only after the new one has been drawn, so nothing flickers.
static void overlay_raise(struct output *o) {
    if (o->oldsurf || !o->configured || now() - o->raised < .15) return;
    if (o->frame) { wl_callback_destroy(o->frame); o->frame = NULL; }
    o->raised = now(); o->oldsurf = o->surf; o->oldlayer = o->layer; o->configured = o->drawn = 0; surface_create(o); wl_display_flush(dpy);
}
static void overlay_create(struct output *o) {
    int fd = memfd_create("twirl", MFD_CLOEXEC); size_t one = SIZE * SIZE * 4;
    if (fd < 0 || ftruncate(fd, one * NBUF) < 0) { perror("memfd"); exit(1); }
    char *px = mmap(NULL, one * NBUF, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (px == MAP_FAILED) { perror("mmap"); exit(1); }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, one * NBUF);
    for (int i = 0; i < NBUF; i++) {
        o->bufs[i].px = px + i * one;
        o->bufs[i].wl = wl_shm_pool_create_buffer(pool, i * one, SIZE, SIZE, SIZE * 4, WL_SHM_FORMAT_ARGB8888);
        wl_buffer_add_listener(o->bufs[i].wl, &buf_l, &o->bufs[i]);
    }
    wl_shm_pool_destroy(pool); close(fd);
    surface_create(o);
}

static void xo_pos(void *d, struct zxdg_output_v1 *x, int32_t a, int32_t b) {}
static void xo_size(void *d, struct zxdg_output_v1 *x, int32_t w, int32_t h) { struct output *o = d; o->lw = w; o->lh = h; }
static void xo_done(void *d, struct zxdg_output_v1 *x) {}
static void xo_name(void *d, struct zxdg_output_v1 *x, const char *n) { snprintf(((struct output *)d)->name, 64, "%s", n); }
static void xo_desc(void *d, struct zxdg_output_v1 *x, const char *n) {}
static const struct zxdg_output_v1_listener xo_l = { xo_pos, xo_size, xo_done, xo_name, xo_desc };

static void reg_add(void *d, struct wl_registry *r, uint32_t id, const char *i, uint32_t v) {
    if (started) { if (!strcmp(i, wl_output_interface.name)) quit(75, "monitor added"); return; }
    if (!strcmp(i, wl_compositor_interface.name)) comp = wl_registry_bind(r, id, &wl_compositor_interface, 4);
    else if (!strcmp(i, wl_shm_interface.name)) shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    else if (!strcmp(i, zwlr_layer_shell_v1_interface.name)) shell = wl_registry_bind(r, id, &zwlr_layer_shell_v1_interface, 1);
    else if (!strcmp(i, zxdg_output_manager_v1_interface.name)) xdgm = wl_registry_bind(r, id, &zxdg_output_manager_v1_interface, v < 3 ? v : 3);
    else if (!strcmp(i, wl_output_interface.name)) {
        struct output *o = calloc(1, sizeof *o); o->name_id = id;
        o->wl = wl_registry_bind(r, id, &wl_output_interface, 1); o->next = outputs; outputs = o;
    }
}
static void reg_del(void *d, struct wl_registry *r, uint32_t id) {
    for (struct output *o = outputs; o; o = o->next) if (o->name_id == id) quit(75, "monitor removed");
}
static const struct wl_registry_listener reg_l = { reg_add, reg_del };

/* ---- pipewire: pointer position and shape ---- */
static void on_param(void *d, uint32_t id, const struct spa_pod *p) {
    struct output *o = d; if (!p || id != SPA_PARAM_Format) return;
    struct spa_video_info_raw i = { 0 }; spa_format_video_raw_parse(p, &i); o->sw = i.size.width; if (getenv("DC_DEBUG")) printf("%s: picture layout %#llx\n", o->name, (unsigned long long)i.modifier);
    int dma = spa_pod_find_prop(p, NULL, SPA_FORMAT_VIDEO_modifier) != NULL;
    uint8_t b[1024]; struct spa_pod_builder B = SPA_POD_BUILDER_INIT(b, sizeof b); const struct spa_pod *ps[2];
    int head = sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap);
    ps[0] = spa_pod_builder_add_object(&B, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor),
        SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int(head + 256 * 256 * 4, head, head + 1024 * 1024 * 4));
    ps[1] = spa_pod_builder_add_object(&B, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_dataType,
        SPA_POD_CHOICE_FLAGS_Int(dma ? 1 << SPA_DATA_DmaBuf : (1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
    pw_stream_update_params(o->stream, ps, 2);
}
static void shape_clear(void) {
    if (nanim) { for (int i = 0; i < nanim; i++) cairo_surface_destroy(anim[i].s); nanim = 0; }
    else if (image) cairo_surface_destroy(image);
    image = NULL; iscale = 1; changed = 1;
}
// The hidden theme stores a shape id in almost invisible pixels; returns -1 for ordinary images.
static int code_at(const uint8_t *px, int stride, int w, int h, int x0, int y) {
    int code = 0; if (x0 < 0 || y < 0 || x0 + 16 > w || y >= h) return -1;
    for (int x = x0; x < x0 + 16; x++) { int a = px[y * stride + x * 4 + 3]; if (a > 2) return -1; code = code << 1 | (a != 0); }
    return code >> 8 == 0xA5 && (code & 255) < nnames ? code & 255 : -1;
}
static int marker(const uint8_t *px, int stride, int w, int h, int hx, int hy) {
    int id = code_at(px, stride, w, h, 0, 0), solid = 0; if (id >= 0) return id;
    for (int y = 0; y < h && !solid; y++) for (int x = 0; x < w; x++) if (px[y * stride + x * 4 + 3] > 2) { solid = 1; break; }
    if (!solid) return -2;
    // While something is dragged, its picture is part of the bitmap: look for our pointer around the hotspot.
    for (int d = 0; d <= 2; d++) for (int j = -d; j <= d; j++) for (int i = -d; i <= d; i++) if ((id = code_at(px, stride, w, h, hx - 12 + i, hy - 12 + j)) >= 0) return id;
    return -1;
}
static enum kind kind_of(const char *n) {
    static const struct { const char *n; enum kind k; } map[] = {
        { "left_ptr", K_ARROW }, { "hand2", K_LINK }, { "hand1", K_GRAB }, { "xterm", K_TEXT }, { "vertical-text", K_VTEXT },
        { "sb_h_double_arrow", K_EW }, { "col-resize", K_EW }, { "left_side", K_EW }, { "right_side", K_EW },
        { "sb_v_double_arrow", K_NS }, { "row-resize", K_NS }, { "top_side", K_NS }, { "bottom_side", K_NS },
        { "bd_double_arrow", K_NWSE }, { "top_left_corner", K_NWSE }, { "bottom_right_corner", K_NWSE },
        { "fd_double_arrow", K_NESW }, { "top_right_corner", K_NESW }, { "bottom_left_corner", K_NESW },
        { "move", K_MOVE }, { "all-scroll", K_MOVE }, { "crossed_circle", K_NO }, { "dnd_no_drop", K_NO },
        { "cross", K_CROSS }, { "plus", K_CROSS }, { "zoom-in", K_ZOOMIN }, { "zoom-out", K_ZOOMOUT }, { "question_arrow", K_HELP }, { "copy", K_COPY }, { "context-menu", K_MENU }, { "link", K_ALIAS },
        { "pencil", K_PEN }, { "color-picker", K_PEN }, { "sb_up_arrow", K_NS }, { "sb_down_arrow", K_NS }, { "sb_left_arrow", K_EW }, { "sb_right_arrow", K_EW }, { "wait", K_BUSY }, { "left_ptr_watch", K_BUSY } };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (!strcmp(map[i].n, n)) return map[i].k;
    return K_ARROW; // rare X11 leftovers
}
/* Programs that bring their own pointer pictures: compare them with every installed theme to learn what they mean. */
enum { DN = 16 };
struct look_of { enum kind k; char theme[40]; float a[DN * DN], i[DN * DN]; double na, ni; };
static struct look_of *tmpl; static int ntmpl = -1;
static int describe(const uint8_t *px, int stride, int w, int h, struct look_of *d) { // silhouette and drawing of a picture, independent of size and place
    int x0 = w, y0 = h, x1 = -1, y1 = -1; for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (px[y * stride + x * 4 + 3] > 90) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
    if (x1 < x0) return 0;
    double bw = x1 - x0 + 1, bh = y1 - y0 + 1, m = fmax(bw, bh), ox = x0 - (m - bw) / 2, oy = y0 - (m - bh) / 2, mean = 0; if (m < 6) return 0;
    for (int j = 0; j < DN; j++) for (int i = 0; i < DN; i++) { double a = 0, l = 0; enum { SS = 4 };
        for (int q = 0; q < SS; q++) for (int p = 0; p < SS; p++) { int x = (int)floor(ox + (i + (p + .5) / SS) * m / DN), y = (int)floor(oy + (j + (q + .5) / SS) * m / DN); if (x < 0 || y < 0 || x >= w || y >= h) continue; const uint8_t *c = px + y * stride + x * 4; a += c[3] / 255.; l += (.11 * c[0] + .59 * c[1] + .3 * c[2]) / 255; }
        a /= SS * SS; l /= SS * SS; d->a[j * DN + i] = a; d->i[j * DN + i] = 2 * l - a; mean += a / (DN * DN); } // ink: -1 dark, 1 light, 0 empty
    d->na = d->ni = 1e-9; for (int i = 0; i < DN * DN; i++) { d->a[i] -= mean; d->na += d->a[i] * d->a[i]; d->ni += d->i[i] * d->i[i]; }
    return 1;
}
static double alike(const struct look_of *p, const struct look_of *q) { double a = 0, i = 0; for (int k = 0; k < DN * DN; k++) { a += p->a[k] * q->a[k]; i += p->i[k] * q->i[k]; } return .5 * a / sqrt(p->na * q->na) + .5 * fabs(i) / sqrt(p->ni * q->ni); }
static void load_templates(void) {
    static const struct { const char *n; enum kind k; } want[] = { { "default", K_ARROW }, { "pointer", K_LINK }, { "text", K_TEXT }, { "vertical-text", K_VTEXT }, { "ew-resize", K_EW }, { "ns-resize", K_NS }, { "col-resize", K_EW }, { "row-resize", K_NS }, { "nwse-resize", K_NWSE }, { "nesw-resize", K_NESW }, { "move", K_MOVE }, { "all-scroll", K_MOVE }, { "grab", K_GRAB }, { "grabbing", K_GRAB }, { "not-allowed", K_NO }, { "no-drop", K_NO }, { "crosshair", K_CROSS }, { "zoom-in", K_ZOOMIN }, { "zoom-out", K_ZOOMOUT }, { "help", K_HELP }, { "copy", K_COPY }, { "alias", K_ALIAS }, { "context-menu", K_MENU } };
    char *dirs[] = { g_strdup("/usr/share/icons"), g_build_filename(g_get_user_data_dir(), "icons", NULL), g_build_filename(g_get_home_dir(), ".icons", NULL) }; int cap = 0; ntmpl = 0;
    for (int d = 0; d < 3; d++) { GDir *g = g_dir_open(dirs[d], 0, NULL); const char *t;
        while (g && (t = g_dir_read_name(g))) for (size_t i = 0; i < sizeof want / sizeof *want && strcmp(t, "twirl-hidden"); i++) for (int size = 24; size <= 48; size += 24) {
            char p[600]; snprintf(p, sizeof p, "%s/%s/cursors/%s", dirs[d], t, want[i].n); XcursorImage *x = access(p, R_OK) ? NULL : XcursorFilenameLoadImage(p, size); if (!x) break;
            if (ntmpl == cap) { cap = cap ? cap * 2 : 128; tmpl = realloc(tmpl, cap * sizeof *tmpl); }
            struct look_of *o = &tmpl[ntmpl]; if (x->width <= 256 && x->height <= 256 && describe((const uint8_t *)x->pixels, x->width * 4, x->width, x->height, o)) { o->k = want[i].k; snprintf(o->theme, sizeof o->theme, "%s", t); ntmpl++; }
            XcursorImageDestroy(x); }
        if (g) g_dir_close(g);
        g_free(dirs[d]); }
}
static enum kind recognise(const struct look_of *d, const char *skip, double *score) { // skip: ignore themes of this family (for the test)
    enum kind k = K_IMAGE; double best = 0; if (ntmpl < 0) load_templates();
    for (int i = 0; i < ntmpl; i++) { if (skip && !strncmp(tmpl[i].theme, skip, 5)) continue; double s = alike(d, &tmpl[i]); if (s > best) { best = s; k = tmpl[i].k; } }
    *score = best; return k;
}
static int sure(enum kind k, double score, double hx, double hy) { // magnifiers are unmistakable, but programs draw them in many ways
    if (k == K_IMAGE) return 0;
    if (k == K_ZOOMIN || k == K_ZOOMOUT) return score > .64 && hx > .2 && hy > .2;
    return score > (k == K_NO || k == K_MOVE || k == K_CROSS ? .94 : .85); // plain round and square things resemble these
}
static int matchtest(const char *file) {
    struct look_of d; double sc, t0 = now(); load_templates(); printf("%d templates in %.0f ms\n", ntmpl, (now() - t0) * 1000);
    cairo_surface_t *s = cairo_image_surface_create_from_png(file); cairo_surface_flush(s); if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS && describe(cairo_image_surface_get_data(s), cairo_image_surface_get_stride(s), cairo_image_surface_get_width(s), cairo_image_surface_get_height(s), &d)) { t0 = now(); enum kind k = recognise(&d, NULL, &sc); printf("picture: kind %d (zoom-in is %d) %.3f, %.2f ms\n", k, K_ZOOMIN, sc, (now() - t0) * 1000); for (int i = 0; i < ntmpl; i++) if (alike(&d, &tmpl[i]) > sc - .08) printf("   %d %s %.3f\n", tmpl[i].k, tmpl[i].theme, alike(&d, &tmpl[i])); }
    int n = 0, hit = 0; GDir *g = g_dir_open(file, 0, NULL); const char *f; while (g && (f = g_dir_read_name(g))) { char p[900]; snprintf(p, sizeof p, "%s/%s", file, f); s = cairo_image_surface_create_from_png(p); cairo_surface_flush(s);
        if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS && cairo_image_surface_get_format(s) == CAIRO_FORMAT_ARGB32 && describe(cairo_image_surface_get_data(s), cairo_image_surface_get_stride(s), cairo_image_surface_get_width(s), cairo_image_surface_get_height(s), &d)) { enum kind k = recognise(&d, NULL, &sc); n++; if (sure(k, sc, .5, .5)) { hit++; printf("   mistaken: %s -> %d %.2f\n", f, k, sc); } }
        cairo_surface_destroy(s); }
    if (g) { g_dir_close(g); printf("foreign pictures: %d of %d mistaken\n", hit, n); return 0; }
    for (double th = .7; th < .93; th += .05) { int ok = 0, no = 0, un = 0; static int bad[32][32]; memset(bad, 0, sizeof bad); for (int i = 0; i < ntmpl; i++) { enum kind k = recognise(&tmpl[i], tmpl[i].theme, &sc); if (sc < th) un++; else if (k == tmpl[i].k) ok++; else { no++; bad[tmpl[i].k][k]++; } }
        printf("%.2f: right %d wrong %d unknown %d |", th, ok, no, un); for (int a = 0; a < 32; a++) for (int b = 0; b < 32; b++) if (bad[a][b] > 1) printf(" %d->%d:%d", a, b, bad[a][b]); puts(""); }
    return 0;
}
// An application hid the pointer: show the idle dot, except over fullscreen windows (video, games).
static enum kind hidden_kind(void) {
    if (!cfg.dot) return K_NONE;
    FILE *f = popen("niri msg -j focused-window", "r"); if (!f) return K_HIDDEN;
    char b[8192]; size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; pclose(f);
    char *p = strstr(b, "\"window_size\":["); int w, h;
    if (p && sscanf(p + 15, "%d,%d", &w, &h) == 2) for (struct output *o = outputs; o; o = o->next) if (w == o->lw && h == o->lh) return K_NONE;
    return K_HIDDEN;
}
static void app_hidden(const char *how) {
    if (kind == K_HIDDEN || kind == K_NONE) return;
    shape_clear(); shape_id = -1; kind = hidden_kind(); if (getenv("DC_DEBUG")) printf("hidden (%s) -> %s\n", how, kind == K_NONE ? "nothing" : "dot");
}
static int load_named(int id) {
    XcursorImages *im = XcursorLibraryLoadImages(names[id], opt.theme, opt.size * 4); // large, so zooming stays sharp
    if (!im) { fprintf(stderr, "shape %s not found in theme %s\n", names[id], opt.theme); return 0; }
    for (int i = 0; i < im->nimage && i < 128; i++) {
        XcursorImage *x = im->images[i]; cairo_surface_t *c = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, x->width, x->height);
        for (uint32_t y = 0; y < x->height; y++)
            memcpy(cairo_image_surface_get_data(c) + y * cairo_image_surface_get_stride(c), x->pixels + y * x->width, x->width * 4);
        cairo_surface_mark_dirty(c); anim[nanim].s = c; anim[nanim++].delay = fmax(x->delay, 10) / 1000.;
        hotx = im->images[0]->xhot; hoty = im->images[0]->yhot; iscale = (double)opt.size / im->images[0]->size;
    }
    XcursorImagesDestroy(im); image = nanim ? anim[0].s : NULL; return image != NULL;
}
static void load_names(void) {
    char p[512]; snprintf(p, sizeof p, "%s/.local/share/icons/twirl-hidden/shapes", getenv("HOME"));
    FILE *f = fopen(p, "r"); if (!f) { fprintf(stderr, "hidden theme missing: %s\n", p); exit(1); }
    while (nnames < 256 && fscanf(f, "%63s", names[nnames]) == 1) nnames++;
    fclose(f);
}
// Swap niri to the invisible theme through an optional include in the runtime directory.
static void hide_pointer(int on) {
    static int state; if (!opt.hide || state == on) return; state = on;
    char p[512]; snprintf(p, sizeof p, "%s/twirl.kdl", getenv("XDG_RUNTIME_DIR"));
    if (on) { FILE *f = fopen(p, "w"); if (!f) { perror(p); return; }
        fprintf(f, "cursor {\n    xcursor-theme \"twirl-hidden\"\n    xcursor-size %d\n}\n", opt.size); fclose(f); }
    else unlink(p);
    if (system(on ? "niri msg action load-config-file &" : "niri msg action load-config-file")) fprintf(stderr, "niri reload failed\n");
}
static void set_shape(const struct spa_meta_cursor *c, size_t size) {
    if (c->bitmap_offset < sizeof *c || c->bitmap_offset + sizeof(struct spa_meta_bitmap) > size) return; // unchanged
    const struct spa_meta_bitmap *m = SPA_PTROFF(c, c->bitmap_offset, const struct spa_meta_bitmap);
    uint32_t w = m->size.width, h = m->size.height;
    int id = -1;
    if (w && h && m->stride >= (int)w * 4 && (size_t)c->bitmap_offset + m->offset + (size_t)m->stride * h <= size)
        id = marker(SPA_PTROFF(m, m->offset, const uint8_t), m->stride, w, h, c->hotspot.x, c->hotspot.y);
    if (id >= 0 && id == shape_id) return;
    if (id == -2 || !w || !h) { app_hidden(id == -2 ? "transparent" : "empty"); return; }
    if (id == -1 && opt.mode == FLOW && (w > 160 || h > 160 || ((w > 64 || h > 64) && (held[0] || held[1] || held[2])))) { // too big for a pointer: a dragged thing covers the mark; the compositor draws it already
        if (shape_id == -3) return;
        shape_clear(); shape_id = -3; kind = K_GRAB; load_named(0); if (getenv("DC_DEBUG")) printf("drag %ux%u\n", w, h); return;
    }
    shape_clear(); shape_id = id; kind = K_IMAGE;
    if (id >= 0) { if (getenv("DC_DEBUG")) printf("shape %s\n", names[id]); kind = kind_of(names[id]); if (load_named(id) || load_named(0)) return; }
    if (!w || !h || w > 1024 || h > 1024 || m->stride < (int)w * 4 ||
        (size_t)c->bitmap_offset + m->offset + (size_t)m->stride * h > size) return; // hidden pointer
    int swap = m->format == SPA_VIDEO_FORMAT_RGBA;
    image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    uint8_t *dst = cairo_image_surface_get_data(image); int ds = cairo_image_surface_get_stride(image);
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
        const uint8_t *s = SPA_PTROFF(m, m->offset + y * m->stride + x * 4, const uint8_t);
        uint8_t *q = dst + y * ds + x * 4;
        q[0] = s[swap ? 2 : 0]; q[1] = s[1]; q[2] = s[swap ? 0 : 2]; q[3] = s[3];
    }
    cairo_surface_mark_dirty(image); hotx = c->hotspot.x; hoty = c->hotspot.y;
    struct look_of d; double sc = 0; enum kind k = opt.mode == FLOW && w <= 128 && h <= 128 && describe(dst, ds, w, h, &d) ? recognise(&d, NULL, &sc) : K_IMAGE;
    if (sure(k, sc, (double)hotx / w, (double)hoty / h)) kind = k;
    else if (hotx < (int)w * .35 && hoty < (int)h * .35) kind = K_ARROW;
    if (kind == K_IMAGE) { char p[512]; snprintf(p, sizeof p, "%s/twirl-unknown.png", getenv("XDG_RUNTIME_DIR")); cairo_surface_write_to_png(image, p); } // kept in memory only, to teach it new pictures
    if (getenv("DC_DEBUG")) printf("bitmap %ux%u\n", w, h);
}
static void check_layers(double every);
// 1: the pointer is here, 0: on another monitor, 2: hidden here or in the very corner, so keep the place
static int here(double x, double y, int w, int h, int last) { if (x == 0 && y == 0) return last ? 2 : 0; return x >= 0 && y >= 0 && (!w || x < w) && (!h || y < h); }
static void on_process(void *d) {
    if (started) check_layers(.2);
    struct output *o = d; struct pw_buffer *b; int seen = 0;
    while ((b = pw_stream_dequeue_buffer(o->stream))) {
        struct spa_meta *m = spa_buffer_find_meta(b->buffer, SPA_META_Cursor);
        if (m && m->size >= sizeof(struct spa_meta_cursor)) {
            struct spa_meta_cursor *c = m->data; seen = 1; o->valid = spa_meta_cursor_is_valid(c);
            if (o->valid) {
                double s = o->sw && o->lw ? (double)o->sw / o->lw : 1;
                double x = c->position.x / s, y = c->position.y / s;
                // niri calls the pointer valid on every monitor and says 0,0 where it is not; believing that draws clicks on the wrong one
                int was = o->last, h = here(x, y, o->lw, o->lh, was);
                if (!h) { o->valid = 0; if (getenv("DC_DEBUG")) printf("not on %s\n", o->name); }
                else { if (h == 1) { o->x = x; o->y = y; } set_shape(c, m->size); }
            }
        }
        pw_stream_queue_buffer(o->stream, b);
    }
    if (seen && o->valid) { for (struct output *p = outputs; p; p = p->next) p->last = p == o; }
    else if (seen && o->last) { int any = 0; for (struct output *p = outputs; p; p = p->next) any |= p->valid; if (!any) app_hidden("no pointer"); }
    if (seen && o->valid && (image || kind == K_HIDDEN)) hide_pointer(1);
    if (seen && (changed || o->x != o->px || o->y != o->py || (o->valid != o->visible && !(o->last && kind == K_HIDDEN)))) {
        changed = 0;
        o->asleep = 0; render(o);
        struct timespec ts = { (time_t)cfg.nap, (long)(fmod(cfg.nap, 1) * 1e9) }; /* 0 = never */ pw_loop_update_timer(pw_main_loop_get_loop(loop), naptimer, &ts, NULL, false);
    }
}
static void on_state(void *d, enum pw_stream_state a, enum pw_stream_state s, const char *e) {
    if (s == PW_STREAM_STATE_ERROR) quit(75, e ? e : "screencast error");
    else if (s == PW_STREAM_STATE_UNCONNECTED && a != s) quit(75, "screencast ended");
}
static const struct pw_stream_events stream_ev = { PW_VERSION_STREAM_EVENTS, .state_changed = on_state, .param_changed = on_param, .process = on_process };

/* Which picture layouts the compositor can draw into depends on the graphics card, so take its own list.
   Offering others makes every frame fail there and floods the system log. */
static int64_t mods[128]; static int nmods;
static void on_node_param(void *d, int seq, uint32_t id, uint32_t index, uint32_t next, const struct spa_pod *p) {
    const struct spa_pod_prop *m = p && id == SPA_PARAM_EnumFormat ? spa_pod_find_prop(p, NULL, SPA_FORMAT_VIDEO_modifier) : NULL; if (!m) return;
    uint32_t n, choice; const struct spa_pod *v = spa_pod_get_values(&m->value, &n, &choice); if (SPA_POD_TYPE(v) != SPA_TYPE_Long) return;
    const int64_t *x = SPA_POD_BODY(v);
    for (uint32_t i = 0; i < n; i++) { int known = 0; for (int k = 0; k < nmods; k++) known |= mods[k] == x[i]; if (!known && nmods < 128) mods[nmods++] = x[i]; }
}
static const struct pw_node_events node_ev = { PW_VERSION_NODE_EVENTS, .param = on_node_param };
static int synced; static void on_core_done(void *d, uint32_t id, int seq) { if (id == PW_ID_CORE) synced = 1; }
static const struct pw_core_events core_ev = { PW_VERSION_CORE_EVENTS, .done = on_core_done };
static void ask_layouts(uint32_t node) {
    struct pw_loop *l = pw_main_loop_get_loop(loop); struct pw_context *cx = pw_context_new(l, NULL, 0); struct pw_core *co = cx ? pw_context_connect(cx, NULL, 0) : NULL;
    struct pw_registry *rg = co ? pw_core_get_registry(co, PW_VERSION_REGISTRY, 0) : NULL; struct pw_proxy *nd = rg ? pw_registry_bind(rg, node, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0) : NULL;
    if (nd) {
        struct spa_hook a = { 0 }, b = { 0 }; pw_core_add_listener(co, &a, &core_ev, NULL); pw_node_add_listener((struct pw_node *)nd, &b, &node_ev, NULL);
        pw_node_enum_params((struct pw_node *)nd, 0, SPA_PARAM_EnumFormat, 0, 64, NULL); synced = 0; pw_core_sync(co, PW_ID_CORE, 0);
        pw_loop_enter(l); for (double end = now() + 1; !synced && now() < end;) pw_loop_iterate(l, 50); pw_loop_leave(l);
        spa_hook_remove(&b); spa_hook_remove(&a); pw_proxy_destroy(nd);
    }
    if (rg) pw_proxy_destroy((struct pw_proxy *)rg);
    if (co) pw_core_disconnect(co);
    if (cx) pw_context_destroy(cx);
    if (getenv("DC_DEBUG")) printf("picture layouts: %d\n", nmods);
}
static void stream_connect(struct output *o) {
    if (!nmods) ask_layouts(o->node);
    o->stream = pw_stream_new_simple(pw_main_loop_get_loop(loop), "twirl",
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", NULL), &stream_ev, o);
    uint8_t b[4096]; struct spa_pod_builder B = SPA_POD_BUILDER_INIT(b, sizeof b); const struct spa_pod *ps[2];
    for (int dma = 0; dma < 2; dma++) {
        struct spa_pod_frame f, g; spa_pod_builder_push_object(&B, &f, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(&B, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA), 0);
        if (dma) {
            spa_pod_builder_prop(&B, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY); spa_pod_builder_push_choice(&B, &g, SPA_CHOICE_Enum, 0);
            static const int64_t common[] = { 0, 0x00ffffffffffffffLL }; const int64_t *x = nmods ? mods : common; int n = nmods ? nmods : 2;
            spa_pod_builder_long(&B, x[0]); for (int i = 0; i < n; i++) spa_pod_builder_long(&B, x[i]); // the first one is the default
            spa_pod_builder_pop(&B, &g);
        }
        spa_pod_builder_add(&B, SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(16384, 16384)),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&SPA_FRACTION(0, 1)),
            SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&SPA_FRACTION(240, 1), &SPA_FRACTION(1, 1), &SPA_FRACTION(1000, 1)), 0);
        ps[dma] = spa_pod_builder_pop(&B, &f);
    }
    pw_stream_connect(o->stream, PW_DIRECTION_INPUT, o->node, PW_STREAM_FLAG_AUTOCONNECT, ps, 2);
}
static GVariant *call(const char *path, const char *iface, const char *m, GVariant *a) {
    GError *e = NULL; GVariant *r = g_dbus_connection_call_sync(bus, SC, path, iface, m, a, NULL, 0, 5000, NULL, &e);
    if (!r) { fprintf(stderr, "%s failed: %s\n", m, e->message); exit(1); } return r;
}
static void on_node(GDBusConnection *c, const char *s, const char *p, const char *i, const char *n, GVariant *v, gpointer u) {
    g_variant_get(v, "(u)", &((struct output *)u)->node);
}
static void screencast_start(void) {
    GError *e = NULL; bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &e);
    if (!bus) { fprintf(stderr, "session bus: %s\n", e->message); exit(1); }
    g_variant_get(call("/org/gnome/Mutter/ScreenCast", SC, "CreateSession", g_variant_new("(a{sv})", NULL)), "(o)", &session);
    for (struct output *o = outputs; o; o = o->next) {
        GVariantBuilder b; g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&b, "{sv}", "cursor-mode", g_variant_new_uint32(2)); // metadata
        char *path; g_variant_get(call(session, SC ".Session", "RecordMonitor", g_variant_new("(sa{sv})", o->name, &b)), "(o)", &path);
        g_dbus_connection_signal_subscribe(bus, SC, SC ".Stream", "PipeWireStreamAdded", path, NULL, 0, on_node, o, NULL);
    }
    call(session, SC ".Session", "Start", NULL);
    double end = now() + 5; int missing = 1;
    while (missing && now() < end) {
        while (g_main_context_iteration(NULL, FALSE)) {}
        missing = 0; for (struct output *o = outputs; o; o = o->next) missing += !o->node;
        if (missing) usleep(5000);
    }
    for (struct output *o = outputs; o; o = o->next)
        if (o->node) stream_connect(o); else { fprintf(stderr, "%s: no stream\n", o->name); exit(1); }
}

/* ---- mouse buttons and wheel ---- */
static void poke(struct output *o) {
    o->asleep = 0; render(o);
    struct timespec ts = { (time_t)cfg.nap, (long)(fmod(cfg.nap, 1) * 1e9) }; /* 0 = never */ if (naptimer) pw_loop_update_timer(pw_main_loop_get_loop(loop), naptimer, &ts, NULL, false);
}
static double press_time = -9; static struct spa_source *clicktimer; static int clickstep;
static void check_layers(double every);
static void on_click_timer(void *d, uint64_t n) { // what a click opens may cover the pointer: look a few times right after it
    for (struct output *o = outputs; o; o = o->next) if (o->nrip) render(o);
    check_layers(.02); if (++clickstep < 8) { struct timespec ts = { 0, 40000000 }; pw_loop_update_timer(pw_main_loop_get_loop(loop), clicktimer, &ts, NULL, false); }
}
static void ripple_end(struct output *o) { // drop the oldest ripple; TWIRL_DEBUG tells how much of it was really on screen
    if (getenv("DC_DEBUG")) printf("click %d: %d frames, first after %.0f ms, kind %d valid %d visible %d\n", o->rip[0].b, o->rip[0].shown, o->rip[0].shown ? (o->rip[0].first - o->rip[0].asked) * 1000 : -1., kind, o->valid, o->visible), fflush(stdout);
    memmove(o->rip, o->rip + 1, sizeof o->rip[0] * --o->nrip);
}
static void button(struct output *o, int b, int down, double t) {
    held[b] = down; if (!cfg.click || !down) return;
    if (getenv("DC_DEBUG")) printf("press %d on %s: kind %d valid %d visible %d configured %d waiting %d\n", b, o->name, kind, o->valid, o->visible, o->configured, o->frame != NULL);
    if (o->nrip == 6) ripple_end(o);
    o->rip[o->nrip].t = t; o->rip[o->nrip].x = o->x; o->rip[o->nrip].y = o->y; o->rip[o->nrip].asked = t; o->rip[o->nrip].shown = 0; o->rip[o->nrip++].b = b; o->prv += 9;
    if (b != 1) o->handv[0] += 11;
    if (b != 0) o->handv[1] += 11;
    if (pack.clip[A_LEFT + b] >= 0 && opt.look == L_CUSTOM) { o->act = A_LEFT + b; o->act_t = t; }
}
static double wheel_time = -9, col_time = -9; // last wheel step, last one that moved between columns
static void wheel(struct output *o, int v, int horizontal) { // v > 0 is up / right
    if (!cfg.scroll || !v) return;
    double t = now(); int sideways = horizontal || t - col_time < 1.2; // still walking through columns
    if (o->scg <= .02) o->sct = t;
    o->scdir = horizontal ? (v > 0 ? 1 : -1) : v > 0 ? -1 : 1; o->schor = sideways; o->scg = 1; o->scv = clamp(o->scv + o->scdir * 110 * cfg.scrollkick, -220 * cfg.scrollkick, 220 * cfg.scrollkick);
    if (pack.clip[A_SCROLL] >= 0 && opt.look == L_CUSTOM && !o->act) { o->act = A_SCROLL; o->act_t = t; }
    wheel_time = t; if (sideways && !horizontal) col_time = t;
}
static struct spa_source *devs[256];
static void on_input(void *d, int fd, uint32_t mask) {
    struct input_event e[32]; ssize_t n = read(fd, e, sizeof e); int hit = 0;
    if (n <= 0 && !(n < 0 && errno == EAGAIN)) { int i = (int)(intptr_t)d; pw_loop_destroy_source(pw_main_loop_get_loop(loop), devs[i]); devs[i] = NULL; memset(held, 0, sizeof held); return; }
    struct output *o = outputs; while (o && !o->last) o = o->next;
    if (getenv("DC_DEBUG")) for (int i = 0; i < (int)(n / (ssize_t)sizeof *e); i++) if (e[i].type == EV_KEY && e[i].value == 1) printf("read %ld.%06ld button %d, pointer %s, effects %s\n", (long)e[i].input_event_sec, (long)e[i].input_event_usec, e[i].code - BTN_LEFT, o ? "known" : "unknown", cfg.click ? "on" : "off");
    for (int i = 0; o && i < (int)(n / (ssize_t)sizeof *e); i++) {
        if (e[i].type == EV_KEY && e[i].code >= BTN_LEFT && e[i].code <= BTN_MIDDLE && e[i].value < 2) { button(o, e[i].code - BTN_LEFT, e[i].value, now()); hit = 1; if (e[i].value && clicktimer) { struct timespec ts = { 0, 40000000 }; press_time = now(); clickstep = 0; pw_loop_update_timer(pw_main_loop_get_loop(loop), clicktimer, &ts, NULL, false); } }
        else if (e[i].type == EV_REL && (e[i].code == REL_WHEEL || e[i].code == REL_HWHEEL)) { wheel(o, e[i].value, e[i].code == REL_HWHEEL); hit = 1; }
    }
    if (hit) poke(o);
}
#define BIT(a, b) ((a)[(b) / 8] >> ((b) % 8) & 1)
// Opens mice we may read. Anything with letter keys is refused, and the kernel only sends us buttons and wheel.
static void scan_mice(void) {
    for (int i = 0; i < 256; i++) {
        char p[32]; snprintf(p, sizeof p, "/dev/input/event%d", i); if (devs[i]) continue;
        int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC); if (fd < 0) continue;
        uint8_t keys[KEY_MAX / 8 + 1] = { 0 }, rel[REL_MAX / 8 + 1] = { 0 };
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys); ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
        if (!BIT(keys, BTN_LEFT) || !BIT(rel, REL_X) || BIT(keys, KEY_A) || BIT(keys, KEY_ENTER)) { close(fd); continue; }
        uint8_t k[KEY_MAX / 8 + 1] = { 0 }, w[REL_MAX / 8 + 1] = { 0 };
        for (int b = BTN_LEFT; b <= BTN_MIDDLE; b++) k[b / 8] |= 1 << b % 8;
        w[REL_WHEEL / 8] |= 1 << REL_WHEEL % 8; w[REL_HWHEEL / 8] |= 1 << REL_HWHEEL % 8;
        struct input_mask mk = { EV_KEY, sizeof k, (uintptr_t)k }, mr = { EV_REL, sizeof w, (uintptr_t)w };
        ioctl(fd, EVIOCSMASK, &mk); ioctl(fd, EVIOCSMASK, &mr);
        devs[i] = pw_loop_add_io(pw_main_loop_get_loop(loop), fd, SPA_IO_IN | SPA_IO_ERR | SPA_IO_HUP, true, on_input, (void *)(intptr_t)i);
        printf("mouse: %s\n", p);
    }
}
/* ---- niri events: a wheel step that changes the focused column is a sideways scroll.
   This tells Mod+Shift+wheel apart without ever looking at the keyboard. ---- */
static struct { long id, ws; int col; } win[256]; static int nwin; static long focus = -1, last_ws = -1, last_col = -1;
static int win_at(long id) { for (int i = 0; i < nwin; i++) if (win[i].id == id) return i; if (nwin == 256) nwin = 0; win[nwin].id = id; win[nwin].ws = win[nwin].col = -1; return nwin++; }
static int column(const char *p, const char *end) { int c = -1; p = strstr(p, "\"pos_in_scrolling_layout\":["); if (p && (!end || p < end)) sscanf(p + 27, "%d", &c); return c; }
static void niri_event(const char *l) {
    if (g_str_has_prefix(l, "{\"WindowsChanged\"") || g_str_has_prefix(l, "{\"WindowOpenedOrChanged\"")) {
        if (l[8] == 's') nwin = 0;
        for (const char *p = strstr(l, "\"id\":"), *e; p; p = e) {
            e = strstr(p + 5, "\"id\":"); int i = win_at(atol(p + 5)); const char *w = strstr(p, "\"workspace_id\":"), *f = strstr(p, "\"is_focused\":true");
            if (w && (!e || w < e)) win[i].ws = atol(w + 15);
            win[i].col = column(p, e); if (f && (!e || f < e)) focus = win[i].id;
        }
    } else if (g_str_has_prefix(l, "{\"WindowLayoutsChanged\"")) {
        for (const char *p = l; (p = strchr(p, '[')); p++) { long id; int n = 0; if (sscanf(p, "[%ld,{%n", &id, &n) == 1 && n) win[win_at(id)].col = column(p, NULL); }
    } else if (g_str_has_prefix(l, "{\"WindowFocusChanged\"")) { const char *p = strstr(l, "\"id\":"); focus = p && p[5] != 'n' ? atol(p + 5) : -1; }
    else return;
    if (getenv("DC_DEBUG")) { int q = focus < 0 ? -1 : win_at(focus); printf("focus %ld ws %ld col %d\n", focus, q < 0 ? -1 : win[q].ws, q < 0 ? -1 : win[q].col); }
    if (focus < 0) return;
    int i = win_at(focus); long ws = win[i].ws, col = win[i].col;
    if (ws == last_ws && col != last_col && col > 0 && last_col > 0 && now() - wheel_time < .25) {
        struct output *o = outputs; while (o && !o->last) o = o->next;
        col_time = now(); if (o && cfg.scroll) { o->schor = 1; o->scdir = col > last_col ? 1 : -1; if (o->visible) poke(o); }
        if (getenv("DC_DEBUG")) printf("sideways scroll %ld -> %ld\n", last_col, col);
    } else if (ws != last_ws) col_time = -9;
    last_ws = ws; last_col = col;
}
static struct spa_source *niri_src;
static void on_niri(void *d, int fd, uint32_t mask) {
    static GString *acc; char b[16384]; ssize_t n = read(fd, b, sizeof b); if (!acc) acc = g_string_new(NULL);
    if (n < 0 && errno == EAGAIN) return;
    if (n <= 0) { pw_loop_destroy_source(pw_main_loop_get_loop(loop), niri_src); return; }
    g_string_append_len(acc, b, n); char *nl;
    while ((nl = memchr(acc->str, '\n', acc->len))) { *nl = 0; niri_event(acc->str); g_string_erase(acc, 0, nl - acc->str + 1); }
}
static void niri_connect(void) {
    const char *p = getenv("NIRI_SOCKET"); struct sockaddr_un a = { .sun_family = AF_UNIX }; if (!p || strlen(p) >= sizeof a.sun_path) return;
    strcpy(a.sun_path, p); int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (fd < 0) return;
    if (connect(fd, (void *)&a, sizeof a) < 0 || write(fd, "\"EventStream\"\n", 14) != 14) { close(fd); return; }
    fcntl(fd, F_SETFL, O_NONBLOCK); niri_src = pw_loop_add_io(pw_main_loop_get_loop(loop), fd, SPA_IO_IN | SPA_IO_HUP | SPA_IO_ERR, true, on_niri, NULL);
}
/* ---- stacking: ask niri for its layer list (in stacking order) and stay last ---- */
static int layers_fd = -1; static double layers_asked;
static void on_layers(void *d, int fd, uint32_t mask) {
    static GString *acc; char b[16384], *nl; ssize_t n = read(fd, b, sizeof b); if (!acc) acc = g_string_new(NULL);
    if (n < 0 && errno == EAGAIN) return;
    if (n <= 0) { pw_loop_destroy_source(pw_main_loop_get_loop(loop), *(struct spa_source **)d); layers_fd = -1; g_string_truncate(acc, 0); return; }
    g_string_append_len(acc, b, n);
    while ((nl = memchr(acc->str, '\n', acc->len))) {
        *nl = 0; char **e = g_strsplit(acc->str, "{\"namespace\":\"", -1);
        for (struct output *o = outputs; o; o = o->next) {
            char want[96]; snprintf(want, sizeof want, "\"output\":\"%s\"", o->name); int ours = 0, above = 0;
            for (int i = 1; e[0] && e[i]; i++) if (strstr(e[i], want) && strstr(e[i], "\"layer\":\"Overlay\"")) { if (g_str_has_prefix(e[i], "twirl\"")) { ours = 1; above = 0; } else above = 1; }
            if (ours && above && now() - o->raised > (now() - press_time < .5 ? .15 : .5)) { if (getenv("DC_DEBUG")) printf("raising on %s\n", o->name); overlay_raise(o); }
        }
        g_strfreev(e); g_string_erase(acc, 0, nl - acc->str + 1);
    }
}
static void check_layers(double every) {
    static struct spa_source *src; double t = now(); if (t - layers_asked < every) return; layers_asked = t;
    if (layers_fd < 0) {
        const char *p = getenv("NIRI_SOCKET"); struct sockaddr_un a = { .sun_family = AF_UNIX }; if (!p || strlen(p) >= sizeof a.sun_path) return;
        strcpy(a.sun_path, p); int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (fd < 0) return;
        if (connect(fd, (void *)&a, sizeof a) < 0) { close(fd); return; }
        fcntl(fd, F_SETFL, O_NONBLOCK); layers_fd = fd; src = pw_loop_add_io(pw_main_loop_get_loop(loop), fd, SPA_IO_IN | SPA_IO_HUP | SPA_IO_ERR, true, on_layers, &src);
    }
    if (send(layers_fd, "\"Layers\"\n", 9, MSG_NOSIGNAL) != 9) layers_asked = t + 2;
}
/* ---- settings: ~/.config/twirl/config, key=value, reloaded on change ---- */
static char confdir[400];
static char packid[200]; static int packdirty;
static char *data_path(const char *sub, const char *name) { return g_build_filename(g_get_user_data_dir(), "twirl", sub, name, NULL); }
static int set_look(const char *v) {
    if (g_str_has_prefix(v, "custom:") && v[7] && v[7] != '.' && !strchr(v + 7, '/')) {
        if (opt.look != L_CUSTOM || strcmp(packid, v + 7) || packdirty) { char err[200] = "?", *dir = data_path("cursors", v + 7); int ok = pack_load(dir, err, sizeof err); g_free(dir); snprintf(packid, sizeof packid, "%s", ok ? v + 7 : ""); packdirty = 0; if (!ok) { fprintf(stderr, "cursor %s: %s\n", v + 7, err); opt.look = L_DROP; opt.mode = FLOW; return 0; } }
        opt.look = L_CUSTOM; opt.mode = FLOW; return 1;
    }
    for (int i = 0; i < L_CUSTOM; i++) if (!strcmp(looks[i], v)) { opt.look = i; opt.mode = FLOW; return 1; }
    return 0;
}
static void set_effect(int b, const char *v) {
    if (g_str_has_prefix(v, "img:") && v[4] && !strchr(v + 4, '/')) {
        if (fxs[b].type == FX_IMAGE && !strcmp(fxs[b].file, v + 4)) return;
        char *p = data_path("effects", v + 4); cairo_surface_t *i = cairo_image_surface_create_from_png(p); g_free(p); if (cairo_surface_status(i) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(i); return; }
        if (fxs[b].img) cairo_surface_destroy(fxs[b].img);
        fxs[b].img = i; fxs[b].type = FX_IMAGE; snprintf(fxs[b].file, sizeof fxs[b].file, "%s", v + 4); return;
    }
    for (int i = 0; i < FX_IMAGE; i++) if (!strcmp(fxnames[i], v)) fxs[b].type = i;
}
static void load_config(void) {
    char p[512], l[200]; snprintf(p, sizeof p, "%s/config", confdir); FILE *f = fopen(p, "r"); if (!f) return;
    while (fgets(l, sizeof l, f)) {
        char *v = strchr(l, '='); if (!v) continue; *v++ = 0; v[strcspn(v, "\r\n")] = 0; unsigned r, g, b;
        static const struct { const char *k; double *v, lo, hi; } num[] = {
            { "scale", &cfg.scale, .5, 2.5 }, { "bounce", &cfg.bounce, 0, 1 }, { "turnspeed", &cfg.turnspeed, .2, 3 }, { "length", &cfg.length, .6, 1.7 }, { "squash", &cfg.squash, 0, 2 }, { "pull", &cfg.pull, 0, 2 },
            { "rimwidth", &cfg.rimw, 0, 2 }, { "shadow", &cfg.shadow, 0, 2.5 }, { "opacity", &cfg.alpha, .3, 1 }, { "shine", &cfg.shine, 0, 2 }, { "shakesize", &cfg.shakesize, 1.5, 5 },
            { "shakesens", &cfg.shakesens, .4, 2.5 }, { "nap", &cfg.nap, 0, 60 }, { "fxsize", &cfg.fxsize, .4, 2 }, { "fxcount", &cfg.fxcount, .4, 2.5 }, { "fxtime", &cfg.fxtime, .2, 1.2 },
            { "scrollkick", &cfg.scrollkick, 0, 2 }, { "linkgrow", &cfg.linkgrow, 0, 2 } };
        int known = 0; for (size_t i = 0; i < sizeof num / sizeof *num; i++) if (!strcmp(num[i].k, l)) { *num[i].v = clamp(g_ascii_strtod(v, NULL), num[i].lo, num[i].hi); known = 1; }
        if (known) continue;
        if (!strcmp(l, "arrows")) cfg.arrows = atoi(v); else if (!strcmp(l, "dot")) cfg.dot = atoi(v); else if (!strcmp(l, "idle")) cfg.idle = atoi(v);
        else if (!strcmp(l, "rim")) cfg.rimmode = !strcmp(v, "light") ? 1 : !strcmp(v, "dark") ? 2 : 0;
        else if (!strcmp(l, "style")) set_look(v);
        else if (!strcmp(l, "click")) cfg.click = atoi(v);
        else if (!strcmp(l, "scroll")) cfg.scroll = atoi(v);
        else if (!strcmp(l, "turn")) cfg.turn = atoi(v);
        else if (!strcmp(l, "hold")) cfg.hold = atoi(v);
        else if (!strcmp(l, "effect")) { for (int b = 0; b < 3; b++) set_effect(b, v); }
        else if (!strcmp(l, "effect2")) set_effect(1, v);
        else if (!strcmp(l, "effect3")) set_effect(2, v);
        else if (!strcmp(l, "revision")) { static int rev; int n = atoi(v); if (n != rev) { rev = n; packdirty = 1; } }
        else if (!strcmp(l, "shake")) cfg.shake = atoi(v);
        else if (!strcmp(l, "color") && sscanf(v, "#%2x%2x%2x", &r, &g, &b) == 3) {
            cfg.c[0] = r / 255.; cfg.c[1] = g / 255.; cfg.c[2] = b / 255.;
        }
    }
    fclose(f); int light = .3 * cfg.c[0] + .59 * cfg.c[1] + .11 * cfg.c[2] > .65; // automatic edge always contrasts
    for (int i = 0; i < 3; i++) cfg.rim[i] = cfg.rimmode == 2 || (!cfg.rimmode && light) ? .1 : 1;
}
static void on_inotify(void *d, int fd, uint32_t mask) {
    char b[4096] __attribute__((aligned(8))); if (read(fd, b, sizeof b) <= 0) return;
    if (d) { scan_mice(); return; }
    load_config(); for (struct output *o = outputs; o; o = o->next) if (o->visible) poke(o);
}
static void watch(const char *path, uint32_t mask, void *d) {
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC); if (fd < 0) return;
    if (inotify_add_watch(fd, path, mask) < 0) { close(fd); return; }
    pw_loop_add_io(pw_main_loop_get_loop(loop), fd, SPA_IO_IN, true, on_inotify, d);
}

/* ---- pictures for the settings window ---- */
static int preview(const char *dir, const char *name, int big) {
    int i = opt.look; struct output o = { 0 }; char p[900]; snprintf(p, sizeof p, "%s/%s.png", dir, name); int follow = PET;
    for (int f = 0; f < 3; f++) { step(&o, 1 + f / 60.); o.visible = 1; }
    o.mix = 1; double size = i == L_CUSTOM ? pack.size : 30, z = i == L_BEADS ? 2.1 : follow ? fmin(2.3, 92 / size * (i == L_CUSTOM ? .82 : 1)) : i == L_CUSTOM ? 84 / size : 2.6;
    if (follow && i == L_CUSTOM) z = 74 / size;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 112 * big, 112 * big); cairo_t *cr = cairo_create(s); cairo_scale(cr, big, big);
    if (follow) cairo_translate(cr, 56 - (o.cx - o.x) * z * .75, 93 - (o.cy - o.y) * z); else cairo_translate(cr, i == L_BEADS ? 32 : 36 - 8 * (i == L_CUSTOM), i == L_BEADS ? 24 : 26 - 8 * (i == L_CUSTOM));
    cairo_scale(cr, z, z); paint(cr, &o, 0, 0); cairo_destroy(cr); int ok = cairo_surface_write_to_png(s, p) == CAIRO_STATUS_SUCCESS; cairo_surface_destroy(s); return ok;
}
static int previews(const char *dir) {
    kind = K_ARROW; cfg.scale = 1; int big = getenv("DC_PREVIEW_SCALE") ? atoi(getenv("DC_PREVIEW_SCALE")) : 1, ok = 1; big = (int)clamp(big, 1, 4);
    for (int i = 0; i < L_CUSTOM; i++) { set_look(looks[i]); ok &= preview(dir, looks[i], big); }
    char *base = data_path("cursors", NULL); GDir *d = g_dir_open(base, 0, NULL); const char *n; g_free(base);
    while (d && (n = g_dir_read_name(d))) { char id[300], out[300]; snprintf(id, sizeof id, "custom:%s", n); snprintf(out, sizeof out, "custom-%s", n); if (set_look(id)) ok &= preview(dir, out, big); }
    if (d) g_dir_close(d);
    return !ok;
}
static int demo(const char *dir) { // the moving picture in the README: every pointer flies an eight, stops and clicks; frames as DIR/000.png
    static const double hue[10][3] = { { .93, .37, .65 }, { .18, .48, .96 }, { .55, .36, .96 }, { .96, .62, .12 }, { .10, .70, .55 }, { .22, .68, .95 }, { .94, .30, .30 }, { .95, .40, .60 }, { .30, .45, .95 }, { .96, .96, .98 } };
    enum { CW = 176, CH = 176, FR = 120 }; struct output o[10] = { 0 }; cfg.scale = 1.5; kind = K_ARROW; opt.mode = FLOW;
    for (int f = -FR; f < FR; f++) { // the first round only warms up, so that the loop closes
        cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 5 * CW, 2 * CH); cairo_t *cr = cairo_create(s); cairo_set_source_rgb(cr, .075, .08, .10); cairo_paint(cr);
        for (int i = 0; i < 10; i++) { double m = fmin((f + FR) % FR / 80., 1), e = m * m * (3 - 2 * m) * 2 * M_PI, t = 100 + f / 30.;
            opt.look = i; memcpy(cfg.c, hue[i], sizeof cfg.c); fxs[0].type = 1 + i % 9; o[i].x = 46 * sin(e); o[i].y = 30 * sin(2 * e); int q = (f + FR) % FR; held[0] = q > 25 && q < 78; if (q == 88 || q == 94) button(&o[i], 0, q == 88, t);
            for (int k = 1; k <= 2; k++) step(&o[i], t + k / 60.);
            o[i].visible = 1; if (f < 0) continue;
            cairo_save(cr); cairo_rectangle(cr, i % 5 * CW, i / 5 * CH, CW, CH); cairo_clip(cr); paint(cr, &o[i], (i % 5 + .5) * CW - 12 + o[i].x, (i / 5 + .5) * CH - 14 + o[i].y); cairo_restore(cr); }
        cairo_destroy(cr); char p[600]; snprintf(p, sizeof p, "%s/%03d.png", dir, f); if (f >= 0 && cairo_surface_write_to_png(s, p)) return 1; cairo_surface_destroy(s); }
    return 0;
}
static int film(const char *file) { // contact sheet of the configured cursor: run, stop, link, left/right/middle click, sleep
    enum { N = 24, C = 170 }; cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8 * C, 3 * C); cairo_t *cr = cairo_create(s); struct output o = { 0 }; cfg.scale = 1; kind = K_ARROW; double x = 0, y = 0, ms = 0;
    for (int f = 0; f < 480; f++) { double t = f / 60., a = f / 120. * M_PI * 2; if (f < 120) { x += 9 * cos(a); y += 9 * sin(a); }
        o.x = x; o.y = y; kind = f > 200 && f < 240 ? K_LINK : K_ARROW; for (int b = 0; b < 3; b++) { if (f == 250 + b * 40) button(&o, b, 1, 100 + t); if (f == 266 + b * 40) button(&o, b, 0, 100 + t); } if (f == 380) o.asleep = 1;
        step(&o, 100 + t); o.visible = 1; if (f % 20 != 19 && f % 20 != 10) continue;
        int i = f / 20; if (f % 20 != (f >= 240 && f < 380 ? 19 : 10)) continue;
        cairo_save(cr); cairo_rectangle(cr, i % 8 * C, i / 8 * C, C - 1, C - 1); cairo_clip(cr); double g = i & 1 ? .16 : .92; cairo_set_source_rgb(cr, g, g, g); cairo_paint(cr);
        cairo_translate(cr, (i % 8 + .5) * C - (PET ? (o.cx - o.x) : 10) * 1.6, (i / 8 + .5) * C - (PET ? (o.cy - o.y) - 24 : 10) * 1.6); cairo_scale(cr, 1.6, 1.6); double n = now(); paint(cr, &o, 0, 0); ms += now() - n; cairo_restore(cr); }
    cairo_destroy(cr); printf("%.2f ms per frame\n", ms / N * 1000); return cairo_surface_write_to_png(s, file) != CAIRO_STATUS_SUCCESS;
}
static int cliptest(void) { // nothing may be cut off, neither by the raster window nor by the overlay surface
    enum { W = 1400 }; static const struct { const char *name; double scale, len, rim, zoom, fx; } set[] = { { "normal", 1.15, 1, 1, 3.5, 1 }, { "long", 1, 1.7, 2, 3.5, 1 }, { "huge", 2.2, 1.7, 2, 5, 2 } };
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, W); int bad = 0, first = opt.look == L_CUSTOM ? L_CUSTOM : 0, last = opt.look == L_CUSTOM ? L_CUSTOM : L_GHOST;
    for (int l = first; l <= last; l++) for (int c = 0; c < 3; c++) {
        if (getenv("DC_LOOK") && strcmp(getenv("DC_LOOK"), looks[l])) continue;
        opt.look = l; opt.mode = FLOW; cfg.scale = set[c].scale; cfg.length = set[c].len; cfg.rimw = set[c].rim; cfg.shakesize = set[c].zoom; cfg.fxsize = set[c].fx; edgehits = 0; struct output o = { 0 }; double x = 0, y = 0, far1 = 0; memset(held, 0, sizeof held); cfg.pull = c ? 2 : 1;
        for (int f = 0; f < 240; f++) { held[0] = f > 20 && f < 170; double t = 100 + f / 60., a = f / 40. * M_PI * 2; kind = f > 150 && f < 180 ? K_LINK : K_ARROW; if (f < 80) { x += 24 * cos(a); y += 24 * sin(a); } else if (f < 140) x += f / 6 & 1 ? 90 : -90; // circles, then shaking
            o.x = x; o.y = y; if (f == 190 || f == 210) button(&o, f == 190 ? 0 : 2, 1, t); if (f == 200 || f == 220) button(&o, f == 200 ? 0 : 2, 0, t); step(&o, t); o.visible = 1; if (f % 3) continue;
            cairo_t *cr = cairo_create(s); cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR); cairo_paint(cr); cairo_set_operator(cr, CAIRO_OPERATOR_OVER); paint(cr, &o, W / 2, W / 2); cairo_destroy(cr); cairo_surface_flush(s);
            const uint8_t *d = cairo_image_surface_get_data(s); int st = cairo_image_surface_get_stride(s);
            for (int j = 0; j < W; j += 2) for (int i = 0; i < W; i += 2) if (((const uint32_t *)(d + j * st))[i] >> 24 > 40) far1 = fmax(far1, fmax(abs(i - W / 2), abs(j - W / 2))); }
        int fail = edgehits || far1 > SIZE / 2; bad += fail; printf("%-8s %-7s reach %3.0f of %d  raster edge %d%s\n", looks[l], set[c].name, far1, SIZE / 2, edgehits, fail ? "  CUT" : ""); fflush(stdout); }
    return bad != 0;
}
static int clicktest(void) { // every effect, button and situation must put something on the screen; dragged pictures must not become the pointer
    static const char *state[] = { "still", "asleep", "hidden", "own image", "fast move", "scaled" }; enum { W = SIZE, STATES = 6 + K_HIDDEN - K_LINK }; int bad = 0, all = 0; double scale = cfg.scale; opt.mode = FLOW; opt.look = L_DROP; cfg.click = 1;
    cairo_surface_t *s[2]; for (int i = 0; i < 2; i++) s[i] = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, W);
    cairo_surface_t *pic = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 24, 24);
    for (int fx = 1; fx < FX_IMAGE; fx++) for (int b = 0; b < 3; b++) for (int st = 0; st < STATES; st++) { // from 6 on: every other pointer shape
        for (int v = 0; v < 2; v++) { struct output o = { 0 }; double x = 500, t = 100; memset(held, 0, sizeof held); fxs[b].type = fx; cfg.scale = st == 5 ? 2.2 : scale; kind = st == 2 ? K_HIDDEN : st == 3 ? K_IMAGE : st > 5 ? (enum kind)(K_LINK + st - 6) : K_ARROW; image = st == 3 ? pic : NULL; o.x = x; o.y = 500;
            for (int f = 0; f < 60; f++) { step(&o, t += 1 / 60.); o.visible = 1; } o.asleep = st == 1; fxs[b].type = v ? fx : FX_NONE; button(&o, b, 1, t); button(&o, b, 0, t);
            for (int f = 0; f < 14; f++) { if (st == 4) o.x += 60; step(&o, t += 1 / 60.); }
            cairo_t *cr = cairo_create(s[v]); cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR); cairo_paint(cr); cairo_set_operator(cr, CAIRO_OPERATOR_OVER); paint(cr, &o, W / 2, W / 2); cairo_destroy(cr); cairo_surface_flush(s[v]); }
        int n = 0; for (int i = 0; i < W * W; i++) { uint32_t p = ((uint32_t *)cairo_image_surface_get_data(s[0]))[i], q = ((uint32_t *)cairo_image_surface_get_data(s[1]))[i]; n += abs((int)(p >> 24) - (int)(q >> 24)) > 40; }
        all++; if (n < 40) { bad++; printf("%-9s button %d %-9s only %d pixels\n", fxnames[fx], b, st < 6 ? state[st] : "shape", n); } }
    printf("clicks: %d of %d visible\n", all - bad, all); image = NULL; load_names();
    static struct { struct spa_meta_cursor c; struct spa_meta_bitmap m; uint8_t px[400 * 200 * 4]; } d; int ok = 0, tests = 0; // shape, icon left/top relative to the hotspot, size
    static const struct { int id, x, y, w, h, held; } drag[] = { { 0, 12, 12, 260, 28, 1 }, { 0, -8, 4, 260, 28, 1 }, { 1, -8, 4, 90, 90, 1 }, { 0, -20, -20, 260, 40, 1 }, { 0, -20, -20, 90, 90, 1 }, { 0, -20, -20, 260, 40, 0 } };
    for (size_t k = 0; k < sizeof drag / sizeof *drag; k++) { memset(&d, 0, sizeof d); int hx = 40, hy = 40, w = 340, h = 160; if (drag[k].w < 100) w = 140; d.c.id = 1; d.c.hotspot.x = hx; d.c.hotspot.y = hy; d.c.bitmap_offset = offsetof(__typeof__(d), m); d.m.format = SPA_VIDEO_FORMAT_BGRA; d.m.size.width = w; d.m.size.height = h; d.m.stride = w * 4; d.m.offset = offsetof(__typeof__(d), px) - offsetof(__typeof__(d), m);
        for (int i = 0; i < 16; i++) if ((0xA500 | drag[k].id) >> (15 - i) & 1) d.px[((hy - 12) * w + hx - 12 + i) * 4 + 3] = 1;
        for (int y = 0; y < drag[k].h; y++) for (int x = 0; x < drag[k].w; x++) { int X = hx + drag[k].x + x, Y = hy + drag[k].y + y; if (X < w && Y < h) memset(d.px + (Y * w + X) * 4, 255, 4); }
        shape_id = -1; held[0] = drag[k].held; kind = K_ARROW; set_shape(&d.c, sizeof d); tests++; ok += kind != K_IMAGE; }
    double most = 0, rest = 0, text = 0, wob = 0; cfg.pull = 1; image = NULL; // dragging: stretches a little, springs back, leaves text alone
    for (int v = 0; v < 2; v++) { struct output o = { 0 }; memset(held, 0, sizeof held); kind = v ? K_TEXT : K_ARROW; o.x = o.y = 400; double t = 100;
        for (int f = 0; f < 200; f++) { held[0] = f > 10 && f < 80; if (f > 20 && f < 70) o.x += 14; int busy = step(&o, t += 1 / 60.); o.visible = 1; if (v) text = fmax(text, fabs(o.pl)); else { most = fmax(most, o.pl); if (f > 80) wob = fmin(wob, o.pl); rest = fabs(o.pl) + busy; } } }
    int elastic = most > .2 && most < .5 && wob < -.005 && wob > -.2 && rest < .01 && text < .001; memset(held, 0, sizeof held);
    printf("drag stretch: %.0f %%, swings back to %.0f %%, text %.0f %%%s\n", most * 100, wob * 100, text * 100, elastic ? "" : "  WRONG");
    int edge = here(3, 0, 1050, 1680, 0) == 1 && here(1049, 1679, 1050, 1680, 0) == 1 && !here(0, 0, 1050, 1680, 0) && here(0, 0, 1050, 1680, 1) == 2 && !here(1050, 5, 1050, 1680, 1) && !here(5, -1, 1050, 1680, 1);
    printf("drags: %d of %d clean, monitors %s\n", ok, tests, edge ? "fine" : "WRONG"); return bad || ok != tests || !edge || !elastic;
}
static int inspect(const char *file) { // lists animations and bones for the settings window
    char err[200] = ""; struct model *m = model_load(file, err, sizeof err); if (!m) { fprintf(stderr, "%s\n", err); return 1; }
    for (int i = 0; i < model_clips(m); i++) printf("clip\t%s\t%.2f\n", model_clip_name(m, i), model_clip_len(m, i));
    for (int i = 0; i < model_nodes(m); i++) if (*model_node_name(m, i)) printf("%s\t%s\n", model_is_joint(m, i) ? "bone" : "node", model_node_name(m, i));
    model_free(m); return 0;
}
static int bench(void) { // milliseconds per frame at the configured size, while moving
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, SIZE, SIZE); kind = K_ARROW; opt.mode = FLOW;
    for (int i = opt.look == L_CUSTOM ? L_CUSTOM : 0; i < L_CUSTOM + (opt.look == L_CUSTOM); i++) {
        struct output o = { 0 }; opt.look = i; double a = now();
        for (int f = 0; f < 90; f++) { cairo_t *cr = cairo_create(s); o.x = 200 * sin(f * .1); o.y = 120 * cos(f * .1); step(&o, 100 + f / 60.); o.visible = 1; paint(cr, &o, SIZE / 2, SIZE / 2); cairo_destroy(cr); }
        printf("%-8s %.2f ms\n", looks[i], (now() - a) / 90 * 1000);
    }
    return 0;
}
/* ---- self-test: synthetic input, rendered to a contact sheet (look x motion) ---- */
static int selftest(void) {
    static const enum kind ks[8] = { K_TEXT, K_EW, K_NWSE, K_MOVE, K_NO, K_CROSS, K_BUSY, K_HIDDEN }, ks2[8] = { K_ZOOMIN, K_ZOOMOUT, K_HELP, K_COPY, K_MENU, K_ALIAS, K_PEN, K_ARROW };
    enum { ROWS = 10 * 2 + 5 }; cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 10 * 136, ROWS * 120); cairo_t *cr = cairo_create(s); int bad = 0; cfg.scale = 1; opt.mode = FLOW;
    for (int row = 0; row < ROWS; row++) {
        struct output o = { 0 }; int busy = 1, extra = row - 20; opt.look = extra < 0 ? row / 2 : L_DROP; memset(held, 0, sizeof held); wheel_time = col_time = -9;
        for (int f = 0; f < 600; f++) { double t = f / 60., m = fmin(t, 1); o.x = o.y = 500; kind = K_ARROW;
            if (extra < 0 && !(row & 1)) { o.x += 170 * sin(m * 7); o.y += 170 * cos(m * 7) - 170; } // circle, then stop
            else if (extra < 0) { if (t > .1 && t < .7) kind = K_LINK; if (f == 55 || f == 62) button(&o, 0, f == 55, 100 + t); } // link, click
            else if (extra == 0) { if (f == 8 || f == 16) button(&o, 0, f == 8, 100 + t); if (f == 40 || f == 48) button(&o, 1, f == 40, 100 + t); if (f == 70 || f == 78) button(&o, 2, f == 70, 100 + t); }
            else if (extra == 1) { if (f == 8 || f == 12 || f == 58 || f == 62) wheel(&o, f < 30 ? -1 : 1, 0); if (f > 57) o.schor = 1; }
            else kind = f < 80 ? (extra == 2 ? ks : ks2)[f / 10] : K_ARROW;
            if (extra == 4) { kind = K_ARROW; if (f % 10 == 6 && f < 100) { fxs[0].type = 1 + (f / 10) % 9; button(&o, 0, 1, 100 + t - .1); held[0] = 0; } }
            if (extra == 1 && o.scg == 1) o.sct = 100 + t - .06;
            if (f == 480) o.asleep = 1;
            busy = step(&o, 100 + t); o.visible = 1; if (extra >= 2) o.mix = 1;
            if (f % 10 == 0 && f < 100) {
                cairo_save(cr); cairo_rectangle(cr, f / 10 * 136, row * 120, 135, 119); cairo_clip(cr);
                double v = row & 1 ? .16 : .93; cairo_set_source_rgb(cr, v, v, v); cairo_paint(cr);
                cairo_translate(cr, f / 10 * 136 + 66, row * 120 + 58); cairo_scale(cr, 2, 2); paint(cr, &o, 0, 0); cairo_restore(cr);
            }
        }
        printf("row %2d %-8s settled=%d\n", row, looks[opt.look], !busy); bad |= busy;
    }
    cairo_destroy(cr); return bad || cairo_surface_write_to_png(s, opt.dump) != CAIRO_STATUS_SUCCESS;
}

static void on_wl(void *d, int fd, uint32_t mask) {
    if (mask & (SPA_IO_ERR | SPA_IO_HUP) || wl_display_dispatch(dpy) < 0) { quit(75, "wayland connection lost"); }
    else wl_display_flush(dpy);
}
static void on_sig(void *d, int s) { pw_main_loop_quit(loop); }
static void on_stress(void *d, uint64_t n) { // DC_STRESS: go through the replacement of the overlay all the time
    static int k; for (struct output *o = outputs; o; o = o->next) {
        if (o->configured && !o->oldsurf && k % 5 == 0) { zwlr_layer_surface_v1_set_size(o->layer, SIZE, SIZE - 1 - k / 5 % 2); wl_surface_commit(o->surf); } // makes the compositor answer to the old surface while the new one is waiting
        o->raised = 0; overlay_raise(o); if (k++ % 3) poke(o); }
}
static void on_nap(void *d, uint64_t n) { for (struct output *o = outputs; o; o = o->next) if (o->visible) { o->asleep = 1; render(o); } }
static void on_idle(void *d, uint64_t n) { for (struct output *o = outputs; o; o = o->next) if (o->visible) render(o); }
static void on_alive(void *d, uint64_t n) { notify("WATCHDOG=1"); check_layers(.9); }
static void on_timer(void *d, uint64_t n) { pw_main_loop_quit(loop); }

int main(int argc, char **argv) {
    snprintf(confdir, sizeof confdir, "%s/twirl", g_get_user_config_dir()); g_mkdir_with_parents(confdir, 0755); load_config();
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--mode")) { if (!set_look(v)) opt.mode = !strcmp(v, "stretch") ? STRETCH : !strcmp(v, "none") ? NONE : TILT; i++; }
        else if (!strcmp(a, "--version")) { puts("twirl " VERSION); return 0; }
        else if (!strcmp(a, "--film")) return film(v);
        else if (!strcmp(a, "--demo")) return demo(v);
        else if (!strcmp(a, "--matchtest")) return matchtest(v);
        else if (!strcmp(a, "--clicktest")) return clicktest();
        else if (!strcmp(a, "--cliptest")) return cliptest();
        else if (!strcmp(a, "--inspect")) return inspect(v);
        else if (!strcmp(a, "--bench")) return bench();
        else if (!strcmp(a, "--previews")) return previews(v);
        else if (!strcmp(a, "--offset")) { sscanf(v, "%lf,%lf", &opt.ox, &opt.oy); i++; }
        else if (!strcmp(a, "--seconds")) { opt.seconds = atoi(v); i++; }
        else if (!strcmp(a, "--hide")) opt.hide = 1;
        else if (!strcmp(a, "--theme")) { opt.theme = v; i++; }
        else if (!strcmp(a, "--size")) { opt.size = clamp(atoi(v), 8, 128); i++; }
        else if (!strcmp(a, "--selftest")) { opt.dump = v; i++; }
        else { printf("usage: twirl [--mode drop|glass|jelly|beads|outline|3d|arrow|crystal|rocket|ghost|custom:NAME|tilt|stretch|none] [--offset X,Y] [--hide] [--theme NAME] [--size N] [--seconds N] [--selftest FILE.png]\n"); return strcmp(a, "--help") != 0; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (opt.dump) return selftest();
    if (opt.hide) load_names();
    // Block before PipeWire starts its threads, otherwise one of them takes the signal and we die without cleanup.
    sigset_t set; sigemptyset(&set); sigaddset(&set, SIGINT); sigaddset(&set, SIGTERM); sigprocmask(SIG_BLOCK, &set, NULL);
    if (!(dpy = wl_display_connect(NULL))) { fprintf(stderr, "no Wayland display\n"); return 1; }
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_l, NULL); wl_display_roundtrip(dpy);
    if (!comp || !shm || !shell || !xdgm) { fprintf(stderr, "compositor lacks layer-shell or xdg-output\n"); return 1; }
    for (struct output *o = outputs; o; o = o->next) { o->xdg = zxdg_output_manager_v1_get_xdg_output(xdgm, o->wl); zxdg_output_v1_add_listener(o->xdg, &xo_l, o); }
    wl_display_roundtrip(dpy);
    pw_init(NULL, NULL); loop = pw_main_loop_new(NULL); struct pw_loop *l = pw_main_loop_get_loop(loop);
    for (struct output *o = outputs; o; o = o->next) { overlay_create(o); printf("%s %dx%d\n", o->name, o->lw, o->lh); }
    naptimer = pw_loop_add_timer(l, on_nap, NULL); clicktimer = pw_loop_add_timer(l, on_click_timer, NULL); idletimer = pw_loop_add_timer(l, on_idle, NULL);
    wl_display_roundtrip(dpy); screencast_start();
    pw_loop_add_io(l, wl_display_get_fd(dpy), SPA_IO_IN | SPA_IO_ERR | SPA_IO_HUP, false, on_wl, NULL);
    pw_loop_add_signal(l, SIGINT, on_sig, NULL); pw_loop_add_signal(l, SIGTERM, on_sig, NULL);
    if (opt.seconds) { struct timespec ts = { opt.seconds, 0 }; pw_loop_update_timer(l, pw_loop_add_timer(l, on_timer, NULL), &ts, NULL, false); }
    struct timespec sec = { 1, 0 }; pw_loop_update_timer(l, pw_loop_add_timer(l, on_alive, NULL), &sec, &sec, false);
    watch(confdir, IN_CLOSE_WRITE | IN_MOVED_TO, NULL); watch("/dev/input", IN_CREATE | IN_ATTRIB, (void *)1); scan_mice(); niri_connect();
    if (getenv("DC_STRESS")) { struct timespec ms = { 0, atoi(getenv("DC_STRESS")) * 1000000 }; pw_loop_update_timer(l, pw_loop_add_timer(l, on_stress, NULL), &ms, &ms, false); }
    started = 1; notify("READY=1");
    wl_display_flush(dpy); if (!status) pw_main_loop_run(loop); hide_pointer(0);
    g_dbus_connection_call_sync(bus, SC, session, SC ".Session", "Stop", NULL, NULL, 0, 2000, NULL, NULL);
    printf("%ld frames drawn\n", frames); return status;
}
