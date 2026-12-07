/* START CAMERA: which camera a race starts with (design point 5).

   The game's cameras (0x44ddc0(camera, player) sets one; it prints its name, Text.idf's
   cameraname, at the screen's bottom): F1 1 "driver camera" (the driver's eyes, hands on the
   wheel), F2 13 "onboard 3", F3 11 "onboard 1", F4 12 "onboard 2" (the car's own mounted cameras,
   from its data), F5 21 "helicopter 1" and F6 22 "helicopter 2" (chase cameras: cam_heli_dist /
   height and ..2 in the registry), F7 41 "external view" and F8 42 "3rd person view" (turned with
   the head turn/rise controls). Shift+F1-F4 are the TV cameras 31-34; F9 (and the controller's
   Y) steps through 1, 13, 21, 22, 11, 12, 41, 42.

   As shipped a race starts on 22, the start line's view, and at the countdown's first beep
   (0x4552ea; 0x46b273/0x46b7ea/0x46b806 in network races) switches to DefaultCamera (0x4c7f34,
   registry DefaultCamera, 21 in a new install). F1-F8 set DefaultCamera to what they chose;
   F9 / Y do not. So races already start on the last camera chosen by F-key, but not one reached
   by stepping through them.

   START CAMERA (options.txt start_camera): ORIGINAL leaves all that alone; LAST USED starts on
   the camera the player last switched to in a race, by F-key or by stepping (start_camera_last
   in options.txt, so it carries over to the next session); DRIVER .. 3RD PERSON (f1 .. f8, the
   game's names for F1-F8) always start on that one. Only the switch at the countdown is changed (race mode 1: not replays, which have
   their own cameras, nor the attract-mode demo), and DefaultCamera is never written, so ORIGINAL
   stays as shipped. Free Roam has no countdown, so the game never makes that switch and stays on
   22 (Ant: "the camera doesn't save in free roam"): there the chosen camera replaces 22 where the
   race sets it up (0x45db76). The line is on DISPLAY OPTIONS, in the menus and in the pause menu (prompts.c
   adds it to the scripts). Off in --test runs unless INSANE_ENHANCED, like the Enhanced options. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "runtime.h"
#include "funcs.h"
#include "image.h"
#include "options.h"

#define CURRENT_CAMERA  0x4c7f80u       /* the camera in use */
#define LOCAL_PLAYER    0x1c54d7cu      /* the player the view follows */
#define GAME_MODE       0x4c7f20u       /* MV_GAMEMODE: 0 Free Roam, 1 Off-Road Race, 2 Pathfinder, 3 Jamboree, ... */
#define FREE_ROAM       0
#define SETUP_SITE      0x45db76u       /* the race set up on the start line's camera (22) */
static const uint32_t start_sites[] = {0x4552eau, 0x46b273u, 0x46b7eau, 0x46b806u};  /* to DefaultCamera at the countdown */
static const uint32_t chosen_sites[] = {0x45eeb2u, 0x45ef20u};                      /* F1-F8 / Shift+F1-F4, F9 / Y */

/* (shown: the game's own names for them, Text.idf's cameraname as it prints them at the screen's
   bottom on a switch, "driver camera" .. "external view", "3rd person view", cut to what the value
   column holds, 12 letters; Ant knew F7 by its "external view", not by our first names, ORBIT 1 and
   the like) */
static const struct { const char *value, *shown; int camera; } choices[] = {
    {"original", "ORIGINAL", 0}, {"last", "LAST USED", -1},
    {"f1", "DRIVER", 1}, {"f2", "ONBOARD 3", 13}, {"f3", "ONBOARD 1", 11}, {"f4", "ONBOARD 2", 12},
    {"f5", "HELICOPTER 1", 21}, {"f6", "HELICOPTER 2", 22}, {"f7", "EXTERNAL", 41}, {"f8", "3RD PERSON", 42},
};
#define NCHOICES (int)(sizeof choices / sizeof *choices)

static int choice(void)
{
    const char *v = option_str("start_camera", "original");
    for (int k = 0; k < NCHOICES; k++)
        if (!strcasecmp(v, choices[k].value))
            return k;
    return 0;
}

static int returns_to(CPU *c, const uint32_t *sites, size_t n)
{
    uint32_t ret = R32(c->esp);
    for (size_t k = 0; k < n; k++)
        if (ret == sites[k])
            return 1;
    return 0;
}

/* 0x44ddc0(camera, player) */
static int camera_hook(CPU *c)
{
    static int log = -1;
    if (log < 0)
        log = getenv("INSANE_CAM_LOG") != NULL;
    int cam = (int)R32(c->esp + 4), player = (int)R32(c->esp + 8);
    if (R32(GAME_RACE_MODE) == 1 && player == (int)R32(LOCAL_PLAYER) && returns_to(c, chosen_sites, 2) && cam > 0) {
        if (atoi(option_str("start_camera_last", "0")) != cam) {
            char v[16];
            snprintf(v, sizeof v, "%d", cam);
            option_set("start_camera_last", v);
            options_save();
        }
    }
    int k = choice();
    const uint32_t setup = SETUP_SITE;
    if (R32(GAME_RACE_MODE) == 1 && k && (returns_to(c, start_sites, 4) ||
                                          (R32(GAME_MODE) == FREE_ROAM && returns_to(c, &setup, 1)))) {
        int want = choices[k].camera < 0 ? atoi(option_str("start_camera_last", "0")) : choices[k].camera;
        if (want > 0 && want != cam) {
            if (log)
                LOG(LOG_ALWAYS, "camera: the race starts on %d (%s) instead of %d", want, choices[k].shown, cam);
            /* already on it (F6 is the start line's camera): no call, which for the chase cameras
               would also swap their custom and default distances, as pressing the key again does */
            if (want == (int)R32(CURRENT_CAMERA)) {
                c->ret = R32(c->esp);
                c->esp += 4;
                return 1;
            }
            W32(c->esp + 4, (uint32_t)want);
        }
    }
    if (log)
        LOG(LOG_ALWAYS, "camera %lu: set %d player %d from %08x (current %d, race mode %u state %u)", frame_count,
            (int)R32(c->esp + 4), player, R32(c->esp), (int)R32(CURRENT_CAMERA), R32(GAME_RACE_MODE), R32(GAME_RACE_STATE));
    if (log)
        LOG(LOG_ALWAYS, "camera: game mode %u", R32(GAME_MODE));
    return 0;
}

/* ------------------------------------------------------------------ orbiting chase cameras */
/* CAMERA ORBIT (options.txt camera_orbit = on | off). The chase cameras (F5 helicopter 1, F6
   helicopter 2, and the other one of their kind: the camera object's kinds 0x6f, 0x70, 0x71 in the
   object step 0x485d60) follow the car from behind and look at it (0x480790: yaw and pitch from the
   camera to the car's place, 0x21c6bc4), then add the head turn (0x1c42490) to the yaw and the head
   rise (0x1ba668c) to the pitch: turning the head only turns the view where it stands, and the car
   slides out of the picture. ON: the camera is moved round the car instead (and F7 turns all the way round: external_step), on the line through the
   car's place along the view those angles give, at the distance it was: the car stays in the middle
   and the camera swings round it (up and over it with the head rise, never under the ground). The
   place the chase works from next step is the one the game left (the swing is not remembered), so
   the camera swings back when the head turn is let go, as the view did. OFF: as shipped. */
static int orbit_on = -1;
static double dead = -1;                /* camera_deadzone: the part of the head turn / rise left out */
static uint32_t orbit_cam;
static int32_t base[3], put[3];
static int have_base, cam_log = -1;
static float base_ang[2];
static int last_restored;
static int32_t after_orig[3];

#define HEAD_FULL 1.6                   /* the head turn / rise at full deflection (0x45ed2c) */

/* CAMERA DEADZONE (camera_deadzone, percent of the stick's travel, default 15): the head turn and
   rise these cameras get start past it (a drifting right stick neither turns them nor keeps them
   from swinging back), the rest of the travel stretched over the range. On top of the controller's
   own dead zone (controller_deadzone), which is for both sticks and the steering too. */
static float dz(float v)
{
    if (dead < 0) {
        double d = atof(option_str("camera_deadzone", "15"));
        dead = (d < 0 ? 0 : d > 90 ? 90 : d) / 100 * HEAD_FULL;
    }
    float m = fabsf(v);
    if (m <= dead)
        return 0;
    float out = (float)((m - dead) / (HEAD_FULL - dead) * HEAD_FULL);
    return v < 0 ? -out : out;
}

/* A camera that turns all the way round: the head turn turns it at up to half a turn a second
   (full deflection), it stays where it is left for a second, then swings back behind the car, the
   shorter way, most of it in a quarter second. */
typedef struct { double turn, idle, last; } Spin;

static double spin(Spin *s, float h)
{
    double t = now_ms(), dt = s->last > 0 ? (t - s->last) / 1000.0 : 0;
    s->last = t;
    if (dt > 0.1)
        dt = 0.1;
    if (h != 0) {
        s->turn += h / HEAD_FULL * M_PI * dt;
        s->idle = 0;
    } else if ((s->idle += dt) > 1.0 && s->turn != 0) {
        s->turn *= exp(-dt * 10.0);
        if (fabs(s->turn) < 0.002)
            s->turn = 0;
    }
    while (s->turn > M_PI) s->turn -= 2 * M_PI;
    while (s->turn < -M_PI) s->turn += 2 * M_PI;
    return s->turn;
}

/* F7, the external view (camera 41, kind 0x83): it stands round the car at the car's heading plus
   the head turn plus a turn of its own (0x21c70b4, which two of the game's keys step by 0.04 and
   which stays), so the head turn swung it at most a quarter round and back. ON: the head turn spins
   it (spin(), into 0x21c70b4) instead: all the way round. */
static int external_step(CPU *c)
{
    static Spin s;
    float h = RF32(0x1c42490u), r = RF32(0x1ba668cu);
    s.turn = RF32(0x21c70b4u);          /* (the game's keys still turn it too) */
    WF32(0x21c70b4u, (float)spin(&s, dz(h)));
    WF32(0x1c42490u, 0.0f);             /* (not added to the view as well) */
    WF32(0x1ba668cu, dz(r));
    F_00485d60_orig(c);
    WF32(0x1c42490u, h);
    WF32(0x1ba668cu, r);
    return 1;
}

static int orbit_step(CPU *c)
{
    uint32_t obj = R32(c->esp + 4);
    if (!obj || obj != R32(0x1bf2244u))
        return 0;
    uint8_t kind = R8(obj + 0x61);
    if (orbit_on < 0)
        orbit_on = strcasecmp(option_str("camera_orbit", "on"), "off") != 0;
    if (kind == 0x83 && orbit_on)
        return external_step(c);
    if (kind < 0x6f || kind > 0x71)
        return 0;
    uint32_t tgt = R32(0x21c6bc4u);
    if (!orbit_on || !tgt)
        return 0;
    if (cam_log < 0)
        cam_log = getenv("INSANE_CAM_LOG") != NULL;
    int restored = 0;
    /* where the chase left it last step, if the swing is still where it was put */
    if (have_base && orbit_cam == obj && (int32_t)R32(obj + 0x30) == put[0] && (int32_t)R32(obj + 0x34) == put[1] &&
        (int32_t)R32(obj + 0x38) == put[2]) {
        restored = 1;
        for (int k = 0; k < 3; k++)
            W32(obj + 0x30 + 4 * (uint32_t)k, (uint32_t)base[k]);
        WF32(obj + 0x48, base_ang[0]);  /* (and its view as the chase left it: the chase's swing */
        WF32(obj + 0x4c, base_ang[1]);  /* reads how far its heading is from the car's) */
    }
    last_restored = restored;
    have_base = 0;
    /* the turn and rise the chase adds to its view: F5 (kind 0x6f) spins all the way round like F7;
       the others swing with the head turn as it is (past the dead zone) */
    static Spin heli;
    float h0 = RF32(0x1c42490u), r0 = RF32(0x1ba668cu);
    float h = kind == 0x6f ? (float)spin(&heli, dz(h0)) : dz(h0), r = dz(r0);
    WF32(0x1c42490u, h);
    WF32(0x1ba668cu, r);
    F_00485d60_orig(c);
    for (int k = 0; k < 3; k++)
        after_orig[k] = (int32_t)R32(obj + 0x30 + 4 * (uint32_t)k);
    WF32(0x1c42490u, h0);
    WF32(0x1ba668cu, r0);
    if (!(fabsf(h) > 1e-4f || fabsf(r) > 1e-4f))
        return 1;
    for (int k = 0; k < 3; k++)
        base[k] = (int32_t)R32(obj + 0x30 + 4 * (uint32_t)k);
    base_ang[0] = RF32(obj + 0x48) - h;
    base_ang[1] = RF32(obj + 0x4c) - r;
    /* The map's coordinates end at ±32768 (16.16 in 32 bits): a camera swung past the edge overflowed
       (it flew to the map's middle, high up, for a step). It is kept inside, then turned to look at
       the car from where it is. */
    double car[3];
    for (int k = 0; k < 3; k++)
        car[k] = (int32_t)R32(tgt + 4 * (uint32_t)k) / 65536.0;
    double dist = 0;
    for (int k = 0; k < 3; k++) {
        double d = car[k] - base[k] / 65536.0;
        dist += d * d;
    }
    dist = sqrt(dist);
    if (!(dist > 0.5))
        return 1;
    double a = RF32(obj + 0x48), p = RF32(obj + 0x4c);
    if (p > 1.3) p = 1.3;
    if (p < -1.3) p = -1.3;
    /* the camera looks along (-cos p sin a, sin p, -cos p cos a) (0x480790): it stands that far back
       from the car along it */
    double off[3] = {dist * cos(p) * sin(a), -dist * sin(p), dist * cos(p) * cos(a)};
    /* not under the ground (the game's own floor for a camera: 0x401000(x, z), the ground's height
       there, plus the camera's +0x64, as the chase keeps it): where the swing would put it under a
       slope or a bank, it comes in along the line towards the car instead, as far as it must, and
       only lifted when even close in it would be under. Lifting it where it stood took it high over
       a steep bank. */
    const double EDGE = 32767.0;
    double margin = (int32_t)R32(obj + 0x64) / 65536.0, f = 1.0, pos[3];
    int moved = 0;
    for (;; f -= 0.1) {
        for (int k = 0; k < 3; k += 2) {
            pos[k] = car[k] + off[k] * f;
            if (pos[k] > EDGE) pos[k] = EDGE, moved = 1;
            if (pos[k] < -EDGE) pos[k] = -EDGE, moved = 1;
        }
        pos[1] = car[1] + off[1] * f;
        double fl = (int32_t)guest_call(c, 0x401000u, 2, (uint32_t)(int32_t)lrint(pos[0] * 65536.0),
                                        (uint32_t)(int32_t)lrint(pos[2] * 65536.0)) / 65536.0 + margin;
        if (pos[1] >= fl || f < 0.25) {
            if (pos[1] < fl) {
                pos[1] = fl - car[1] > dist ? car[1] + dist : fl;  /* (never higher over the car than the distance) */
                moved = 1;
            }
            break;
        }
    }
    if (pos[1] > EDGE) pos[1] = EDGE, moved = 1;
    if (pos[1] < -EDGE) pos[1] = -EDGE, moved = 1;
    for (int k = 0; k < 3; k++) {
        put[k] = (int32_t)lrint(pos[k] * 65536.0);
        W32(obj + 0x30 + 4 * (uint32_t)k, (uint32_t)put[k]);
    }
    if (moved) {                        /* off the swing's line: still looking at the car */
        double v[3] = {car[0] - pos[0], car[1] - pos[1], car[2] - pos[2]};
        double hd = sqrt(v[0] * v[0] + v[2] * v[2]);
        if (hd > 0.01)
            WF32(obj + 0x48, (float)atan2(-v[0], -v[2]));
        WF32(obj + 0x4c, (float)atan2(v[1], hd));
    }
    orbit_cam = obj;
    have_base = 1;
    return 1;
}

/* INSANE_CAM_LOG=1: each step of the camera that moves it more than twice its distance from the car
   (at least 100 units) is logged with where it was after the last step, where it was found this
   step, where the game's own step put it and where it ended up */
static int32_t prev_out[3], found[3];
static int have_prev;

static double far_by(const int32_t *a, const int32_t *b)
{
    double m = 0;
    for (int k = 0; k < 3; k++) {
        double d = (int32_t)((uint32_t)a[k] - (uint32_t)b[k]) / 65536.0;
        m += d * d;
    }
    return sqrt(m);
}

static int object_step_hook(CPU *c)
{
    uint32_t obj = R32(c->esp + 4);
    if (cam_log < 0)
        cam_log = getenv("INSANE_CAM_LOG") != NULL;
    if (!cam_log || !obj || obj != R32(0x1bf2244u))
        return orbit_step(c);
    for (int k = 0; k < 3; k++)
        found[k] = after_orig[k] = (int32_t)R32(obj + 0x30 + 4 * (uint32_t)k);
    uint8_t kind = R8(obj + 0x61);
    float h = RF32(0x1c42490u), r = RF32(0x1ba668cu), turn7 = RF32(0x21c70b4u);
    int ran = orbit_step(c);
    if (!ran) {                         /* the game's step (not one of ours): run it here to see it */
        F_00485d60_orig(c);
        ran = 1;
    }
    int32_t out[3], car[3] = {0, 0, 0};
    uint32_t tgt = R32(0x21c6bc4u);
    for (int k = 0; k < 3; k++) {
        out[k] = (int32_t)R32(obj + 0x30 + 4 * (uint32_t)k);
        if (tgt)
            car[k] = (int32_t)R32(tgt + 4 * (uint32_t)k);
    }
    double dist = tgt ? far_by(out, car) : 0, moved = have_prev ? far_by(out, prev_out) : 0;
    double lim = 2 * (dist > 100 ? dist : 100);
    if (have_prev && (moved > lim || far_by(found, prev_out) > lim))
        LOG(LOG_ALWAYS, "camera %lu: kind %x jumped %.0f (from the car now %.0f): last step left it at %.0f,%.0f,%.0f; "
            "found at %.0f,%.0f,%.0f; the game's step %.0f,%.0f,%.0f; now %.0f,%.0f,%.0f; car %.0f,%.0f,%.0f; "
            "head turn %.2f rise %.2f F7 turn %.2f; restored %d", frame_count, kind, moved, dist,
            prev_out[0] / 65536.0, prev_out[1] / 65536.0, prev_out[2] / 65536.0,
            found[0] / 65536.0, found[1] / 65536.0, found[2] / 65536.0,
            after_orig[0] / 65536.0, after_orig[1] / 65536.0, after_orig[2] / 65536.0,
            out[0] / 65536.0, out[1] / 65536.0, out[2] / 65536.0,
            car[0] / 65536.0, car[1] / 65536.0, car[2] / 65536.0, h, r, turn7, last_restored);
    for (int k = 0; k < 3; k++)
        prev_out[k] = out[k];
    have_prev = 1;
    return ran;
}

/* ------------------------------------------------------------------ the menu line */
static uint32_t text_buf;

METHOD(cam_text, 0)
{
    gstrncpy(text_buf, choices[choice()].shown, 32);
    return text_buf;
}

static void cam_step(int dir)
{
    int k = (choice() + dir + NCHOICES) % NCHOICES;
    option_set("start_camera", choices[k].value);
    options_save();
}
METHOD(cam_next, 0) { cam_step(1); return 0; }
METHOD(cam_prev, 0) { cam_step(-1); return 0; }

static uint32_t var_entry;
static int (*prev_vars)(CPU *c);

/* 0x47cff0(menu): MV_CAM_START in front of the variables linked into it */
static int vars_hook(CPU *c)
{
    uint32_t menu = R32(c->esp + 4);
    if (prev_vars)
        prev_vars(c);
    else
        F_0047cff0_orig(c);
    if (!var_entry) {
        uint32_t zero = galloc(4), name = galloc(32);
        W32(zero, 0);
        gstrncpy(name, "MV_CAM_START", 32);
        text_buf = galloc(32);
        W8(text_buf, 0);
        var_entry = galloc(36);
        const uint32_t v[9] = {0, name, thunk_addr(cam_text, "start camera text"), 0x100, zero, zero,
                               thunk_addr(cam_next, "start camera next"), thunk_addr(cam_prev, "start camera prev"), 0};
        for (int k = 0; k < 9; k++)
            W32(var_entry + 4 * k, v[k]);
    }
    W32(var_entry, R32(menu + 0x10));
    W32(menu + 0x10, var_entry);
    return 1;
}

void camera_init(void)
{
    if (deterministic && !getenv("INSANE_ENHANCED"))
        return;                     /* the game as shipped: --test runs compare it */
    hook_camera_set = camera_hook;
    hook_object_step = object_step_hook;
    prev_vars = hook_menu_vars;
    hook_menu_vars = vars_hook;
}
