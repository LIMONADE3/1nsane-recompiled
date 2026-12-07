/* NEW AI DRIVER (ENHANCED OPTIONS and the host's lobby: AI DRIVER; options.txt ai_driver = new |
   classic, or INSANE_AI_DRIVER; classic, the game's own, by default). For every difficulty, in single-player and network races alike.

   The game's AI (0x4447d0, each AI car each step) keeps its route (an A* search over the map's
   256-unit grid: points at its AI data +0x8e4 + 12 i, i = 1..count (+0x20f0)), picks the point to
   aim at now (0x443d00: +0x20f4, gates and flags taken care of; its goal +0x8a4) and drives at it:
   steering straight at it plus a turn round objects in the way (0x443790), throttle from how far
   off its heading is, nothing looked at further on. Its controls (0x155d308: 8 bytes a car:
   steering, throttle, brake, handbrake, ..., flags) then go through its gearbox (0x43d8e0).

   The new driver runs after it (the route, the targets, the gates, getting unstuck and the
   gearbox stay the game's) and drives the car itself:
   - it aims at a point further along the route the faster it goes (pure pursuit), so it takes
     smoother lines and cuts the grid's corners;
   - it works out how fast the next stretch can be taken, from how much the route turns over the
     distance it needs to stop and from crests (the ground rising then falling: a jump), and
     brakes before them rather than in them;
   - it keeps the game's turn round objects;
   - it looks at the other cars ahead on its line: goes round one it is catching (the side with
     more room), and holds back behind one it can't get past;
   - the difficulty's skill (AI data +0x14, 0 to 1) sets how hard it corners and how late it
     brakes; INSANE keeps its own help from the game (participant +0x4d4).
   It leaves the controls as the game set them whenever the game is doing something else: in
   reverse, at a standstill trying to back out, in the air, or with the handbrake on.

   Tuning (options.txt, 1 = as written here): ai_look (how far ahead it aims), ai_corner (how fast it
   dares to take turns), ai_brake (how early it brakes).
   INSANE_AI_LOG=1 logs each AI car's driving once a second ("aidriver: ..."). */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "runtime.h"
#include "options.h"
#include "funcs.h"

#define PART_TABLE      0x1c4d8d0u
#define PART_SIZE       0x4d8u
#define PART_COUNT      0x1c4248cu
#define AI_DATA         0x155d490u
#define AI_DATA_SIZE    0x2100u
#define CONTROLS        0x155d308u
#define MAX_CARS        16

static int on = -1, ailog;
static double k_look = 1, k_corner = 1, k_brake = 1;   /* ai_look, ai_corner, ai_brake: tuning */
static struct {
    float vtop;                         /* the fastest it has been seen going, flat out */
    double last_log;
    float steer_prev;
    uint32_t obj;                       /* (a new car in the slot: start again) */
} car[MAX_CARS];

static uint32_t part(int s) { return PART_TABLE + PART_SIZE * (uint32_t)s; }
static double fx(uint32_t a) { return (int32_t)R32(a) / 65536.0; }

static double wrap(double a)
{
    while (a > M_PI)
        a -= 2 * M_PI;
    while (a < -M_PI)
        a += 2 * M_PI;
    return a;
}

/* the game's heading of a direction (0x480790): yaw = atan2(-x, -z) */
static double yaw_of(double x, double z) { return atan2(-x, -z); }

typedef struct { double x, y, z; } V3;

/* the route from the point the game aims at on to its goal, nearest first */
static int route(uint32_t ai, V3 *out, int max)
{
    int n = 0, count = (int)R32(ai + 0x20f0);
    V3 aim = {fx(ai + 0x20f4), fx(ai + 0x20f8), fx(ai + 0x20fc)};
    V3 goal = {fx(ai + 0x8a4), fx(ai + 0x8a8), fx(ai + 0x8ac)};
    out[n++] = aim;
    if (count > 0 && count < 680) {
        /* which end of the list is the goal's, and which point is the aim's */
        V3 p1 = {fx(ai + 0x8f0), fx(ai + 0x8f4), fx(ai + 0x8f8)};
        uint32_t pc = ai + 0x8e4 + 12u * (uint32_t)count;
        V3 pn = {fx(pc), fx(pc + 4), fx(pc + 8)};
        double d1 = hypot(p1.x - goal.x, p1.z - goal.z), dn = hypot(pn.x - goal.x, pn.z - goal.z);
        int step = d1 <= dn ? -1 : 1, from = 1, best = -1;
        double bd = 1e30;
        for (int i = 1; i <= count; i++) {
            uint32_t p = ai + 0x8e4 + 12u * (uint32_t)i;
            double d = hypot(fx(p) - aim.x, fx(p + 8) - aim.z);
            if (d < bd)
                bd = d, best = i;
        }
        if (best > 0 && bd < 600)
            from = best + step;
        else
            from = 0;                       /* (the aim is off the route: just it and the goal) */
        for (int i = from; i >= 1 && i <= count && n < max - 1; i += step) {
            uint32_t p = ai + 0x8e4 + 12u * (uint32_t)i;
            out[n++] = (V3){fx(p), fx(p + 4), fx(p + 8)};
        }
    }
    if (n < max && hypot(goal.x - out[n - 1].x, goal.z - out[n - 1].z) > 1)
        out[n++] = goal;
    return n;
}

/* the point d along the polyline from the car (it starts at its first point) */
static V3 along(const V3 *r, int n, V3 from, double d)
{
    V3 a = from;
    for (int i = 0; i < n; i++) {
        double l = hypot(r[i].x - a.x, r[i].z - a.z);
        if (l >= d) {
            double t = l > 0 ? d / l : 0;
            return (V3){a.x + (r[i].x - a.x) * t, a.y + (r[i].y - a.y) * t, a.z + (r[i].z - a.z) * t};
        }
        d -= l;
        a = r[i];
    }
    return a;
}

/* how much the route turns (radians, all added) and how sharp a crest it has over d from the car */
static void ahead(const V3 *r, int n, V3 from, double d, double *turn, double *crest)
{
    *turn = 0;
    *crest = 0;
    V3 a = from;
    double h_prev = 0, s_prev = 0, gone = 0;
    int have = 0;
    for (int i = 0; i < n && gone < d; i++) {
        double l = hypot(r[i].x - a.x, r[i].z - a.z);
        if (l < 30)
            continue;
        double h = yaw_of(r[i].x - a.x, r[i].z - a.z), s = (r[i].y - a.y) / l;
        if (have) {
            *turn += fabs(wrap(h - h_prev));
            if (s_prev - s > *crest)
                *crest = s_prev - s;        /* going up, then down: over the top */
        }
        h_prev = h;
        s_prev = s;
        have = 1;
        gone += l;
        a = r[i];
    }
}

static int ai_hook(CPU *c)
{
    int s = (int)R32(c->esp + 4);
    static double checked;
    if (on < 0 || now_ms() - checked > 1000) {      /* (the menus' AI DRIVER line can change it) */
        int was = on;
        checked = now_ms();
        const char *e = getenv("INSANE_AI_DRIVER");
        on = !strcasecmp(e ? e : option_str("ai_driver", "classic"), "new");
        if (was >= 0) {
            if (on != was)
                LOG(LOG_ALWAYS, "aidriver: ai_driver = %s", on ? "new" : "classic");
            goto checked_now;
        }
        ailog = getenv("INSANE_AI_LOG") != NULL;
        k_look = atof(option_str("ai_look", "1"));
        k_corner = atof(option_str("ai_corner", "1"));
        k_brake = atof(option_str("ai_brake", "1"));
        if (!(k_look > 0.1 && k_look < 10)) k_look = 1;
        if (!(k_corner > 0.1 && k_corner < 10)) k_corner = 1;
        if (!(k_brake > 0.1 && k_brake < 10)) k_brake = 1;
        if (on)
            LOG(LOG_ALWAYS, "aidriver: the new AI driver drives the AI cars (ai_driver = new; look %.2f corner %.2f brake %.2f)",
                k_look, k_corner, k_brake);
    }
checked_now:
    F_004447d0_orig(c);
    if (!on || s < 0 || s >= MAX_CARS || deterministic)
        return 1;
    uint32_t p = part(s), obj = R32(p + 0xb8), ctl = CONTROLS + 8u * (uint32_t)s;
    if (!obj || R8(obj + 0x61) != 1)
        return 1;
    uint32_t ph = R32(obj + 0x98), ai = AI_DATA + AI_DATA_SIZE * R32(p + 0x2c);
    if (!ph)
        return 1;
    if (car[s].obj != obj) {
        memset(&car[s], 0, sizeof car[s]);
        car[s].obj = obj;
    }
    int gear = (int)R32(ph + 0x19a0);
    double speed = fx(ph + 0x1990), maxsteer = RF32(ph + 0x25c);
    int8_t g_steer = (int8_t)R8(ctl), g_thr = (int8_t)R8(ctl + 1), g_brk = (int8_t)R8(ctl + 2), g_hand = (int8_t)R8(ctl + 3);
    /* the game's own manoeuvres: left as they are */
    if (gear < 1 || gear == 7 || !R32(ph + 0x1a70) || g_hand > 0 || (int32_t)R32(ph + 0x1994) < 0 ||
        (g_brk > 0 && speed < 1.5) || !(maxsteer > 0.01f))
        return 1;

    V3 me = {fx(obj + 0x30), fx(obj + 0x34), fx(obj + 0x38)};
    double yaw = RF32(obj + 0x48), skill = RF32(ai + 0x14);
    if (!(skill >= 0 && skill <= 1.5))
        skill = 0.25;
    V3 r[64];
    int n = route(ai, r, 64);

    /* where to aim: further on the faster it goes (speed is in units a step, 60 steps a second) */
    double look = (350 + 22 * speed) * k_look;
    V3 aim = along(r, n, me, look);

    /* the others ahead on its line */
    double fwdx = -sin(yaw), fwdz = -cos(yaw), slow_to = 1e9;
    int cars = (int)R32(PART_COUNT);
    for (int o = 0; o < cars && o < MAX_CARS; o++) {
        uint32_t oo = o == s ? 0 : R32(part(o) + 0xb8);
        if (!oo)
            continue;
        double dx = fx(oo + 0x30) - me.x, dz = fx(oo + 0x38) - me.z;
        double fwd = dx * fwdx + dz * fwdz, side = dx * -fwdz + dz * fwdx;
        if (fwd < 0 || fwd > look * 1.3 || fabs(side) > 260)
            continue;
        uint32_t oph = R32(oo + 0x98);
        double ospeed = oph ? fx(oph + 0x1990) : 0;
        double oyaw = RF32(oo + 0x48), along_v = ospeed * cos(wrap(oyaw - yaw));
        if (along_v >= speed * 0.95)
            continue;                       /* not being caught */
        /* round it: away from it, the more the closer */
        double push = (260 - fabs(side)) * (1.2 - fwd / (look * 1.3));
        double dir = side >= 0 ? -1 : 1;
        aim.x += -fwdz * dir * push;
        aim.z += fwdx * dir * push;
        if (fwd < 220 && fabs(side) < 140)
            slow_to = fmin(slow_to, fmax(along_v, 0) + 0.5);   /* right behind: wait for a gap */
    }

    double want = wrap(yaw_of(aim.x - me.x, aim.z - me.z) - yaw);
    /* the game's turn round objects: what it steered beyond aiming at its point */
    double g_aim = wrap(yaw_of(r[0].x - me.x, r[0].z - me.z) - yaw);
    double g_ang = g_steer / 126.0 * maxsteer;
    if (abs(g_steer) < 126) {
        double avoid = g_ang - g_aim;
        if (fabs(avoid) < 0.7)
            want += avoid;
    }
    double st = want / maxsteer * 126;
    st = 0.6 * st + 0.4 * car[s].steer_prev;    /* (steadier) */
    car[s].steer_prev = (float)st;
    if (st > 126) st = 126;
    if (st < -126) st = -126;

    /* how fast the stretch ahead can be taken */
    if (speed > car[s].vtop)
        car[s].vtop = (float)speed;
    double vtop = car[s].vtop > 10 ? car[s].vtop : 10;
    double stop = (120 + speed * speed * (0.9 - 0.3 * skill)) * k_brake;      /* about what it takes to slow */
    double turn, crest;
    ahead(r, n, me, stop + 300, &turn, &crest);
    double grip = (0.9 + 0.8 * skill) * k_corner;                    /* how hard it dares to corner */
    double target = vtop * fmin(1.0, grip / (grip + 1.6 * turn));
    target /= 1 + 4 * crest * (1.2 - 0.5 * skill);
    if (fabs(want) > 0.9)
        target = fmin(target, vtop * 0.45);             /* facing well off: round first */
    target = fmin(target, slow_to);
    if (target < 3)
        target = 3;

    int thr, brk;
    if (speed < target) {
        thr = 127;
        brk = 0;
    } else if (speed > target * 1.08 + 0.5) {
        thr = 0;
        brk = (int)fmin(127, (speed - target) / fmax(target, 1) * 220 + 30);
    } else {
        thr = 40;
        brk = 0;
    }
    W8(ctl, (uint8_t)(int8_t)lrint(st));
    W8(ctl + 1, (uint8_t)thr);
    W8(ctl + 2, (uint8_t)brk);

    if (ailog) {
        double t = now_ms();
        if (t - car[s].last_log >= 1000) {
            car[s].last_log = t;
            LOG(LOG_ALWAYS, "aidriver: car %d gear %d speed %.1f (top %.1f) target %.1f turn %.2f crest %.2f steer %.0f (game %d) thr %d brk %d (game %d/%d) route %d",
                s, gear, speed, car[s].vtop, target, turn, crest, st, g_steer, thr, brk, g_thr, g_brk, n);
        }
    }
    return 1;
}

void aidriver_init(void)
{
    hook_ai_car = ai_hook;
    memset(car, 0, sizeof car);
}
