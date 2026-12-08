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
     brakes before them rather than in them. The route is looked at in even steps, not point by
     point: the game's points are far apart and the first one is often past the whole stretch;
   - it slows down when the point it aims at is near and well off its heading, so that it can
     get round to it instead of circling it (a gate, say);
   - it watches its progress along the route: with none for 7 s ("stall") it drives for 3.5 s
     slowly and aims close (INSANE_AI_NOSTALL=1 turns that off);
   - the map wraps round (256 cells of 256 units each way: x and z run from -32768 round to 32768):
     the route, the goal and the other cars are all taken the short way round, so a route over the
     seam is a short one (it was a 60000-unit walk, the wrong way, and the cars circled);
   - it keeps the game's turn round objects;
   - it looks at the other cars ahead on its line: goes round one it is catching (the side with
     more room), and holds back behind one it can't get past;
   - the difficulty's skill (AI data +0x14, 0 to 1) sets how hard it corners and how late it
     brakes; INSANE keeps its own help from the game (participant +0x4d4).
   It leaves the controls as the game set them whenever the game is doing something else: in
   reverse, at a standstill trying to back out, in the air, or with the handbrake on.

   Tuning (options.txt, 1 = as written here): ai_look (how far ahead it aims), ai_corner (how fast it
   dares to take turns), ai_brake (how early it brakes).
   INSANE_AI_LOG=1 logs each AI car once a second ("aidriver: car ..."), with the driver that is
   driving it (new / classic / game: the game's own manoeuvre), where it is, the point it aims at, the
   goal, the game's target, what the new driver's planner makes of the road ahead (turn, crest, want,
   target speed; with classic these are what it would do, not what happens), and "STALL" lines when
   a car has made no progress for 7 s. The log works with ai_driver = classic too. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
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

#define STALL_MS        7000.0      /* no progress along the route for this long: a stall */
#define STALL_UNITS     150.0       /* ... progress being this much less route left to go */
#define CALM_MS         3500.0      /* how long it drives slowly and aims close after a stall */

typedef struct { double x, y, z; } V3;

#define WORLD           65536.0     /* the map wraps round: this far each way (x and z) */

static int on = -1, ailog, nostall;
static double k_look = 1, k_corner = 1, k_brake = 1;   /* ai_look, ai_corner, ai_brake: tuning */
static struct {
    float vtop;                         /* the fastest it has been seen going (logged, and the speed it can aim for is 1.35 times it, or 32) */
    double last_log;
    float steer_prev;
    float off_f;                        /* how much of its offset from the way it keeps (0..1, eased) */
    double t_prev;                      /* (the last tick it drove: for the easing) */
    double idle_since;                  /* since when the game, driving it, has left it standing with no input */
    uint32_t obj;                       /* (a new car in the slot: start again) */
    double t_chk;                       /* the progress check: when it last ran, */
    double t_best;                      /* when the route left to go was last this short, */
    double best;                        /* the shortest it has been (since the goal last moved), */
    V3 goal;                            /* and whose goal that was */
    double calm_until;                  /* a stall: slow and close until this time */
    int stall_row;                      /* stalls in a row with no progress between them */
    double escape_until;                /* stuck for good: its way planned keeping off steep climbs till then */
    double px, pz;                      /* where it was at the last progress check (a rescue moves it far) */
    double py, pspeed;                  /* (its height and speed then: what it climbs) */
    float climb;                        /* how steep it gets up (learned: 0 not yet; 0.5 to start with) */
    int thr_prev, brk_prev;             /* (what it drove with last tick) */
    int stalls, have_pos;
    V3 path[64];                        /* its planned way (from where it was when planned on to the goal), */
    int path_n;                         /* how many points (0: none), */
    V3 path_goal;                       /* to which goal, */
    double path_t;                      /* and when it was planned */
    V3 ext[32];                         /* the way on from that goal to the next one (to look past the gate) */
    V3 ext_goal, gate_pt;               /* (that next goal; the point it went through this gate at) */
    int ext_n;
    uint32_t ext_from, last_tgt;        /* (for the gate it was planned from; the game's target last time, */
    V3 last_goal;                       /* and its goal) */
    V3 last_me;                         /* where it was last tick, */
    double last_me_t;                   /* and when */
} car[MAX_CARS];

static uint32_t part(int s) { return PART_TABLE + PART_SIZE * (uint32_t)s; }
static double fx(uint32_t a) { return (int32_t)R32(a) / 65536.0; }

/* a distance along x or z, the short way round the map */
static double wrapd(double d)
{
    d = fmod(d, WORLD);
    if (d > WORLD / 2)
        d -= WORLD;
    else if (d < -WORLD / 2)
        d += WORLD;
    return d;
}
static double hypw(double dx, double dz) { return hypot(wrapd(dx), wrapd(dz)); }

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
        double d1 = hypw(p1.x - goal.x, p1.z - goal.z), dn = hypw(pn.x - goal.x, pn.z - goal.z);
        int step = d1 <= dn ? -1 : 1, from = 1, best = -1;
        double bd = 1e30;
        for (int i = 1; i <= count; i++) {
            uint32_t p = ai + 0x8e4 + 12u * (uint32_t)i;
            double d = hypw(fx(p) - aim.x, fx(p + 8) - aim.z);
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
    if (n < max && hypw(goal.x - out[n - 1].x, goal.z - out[n - 1].z) > 1)
        out[n++] = goal;
    return n;
}

/* the route's points as the car sees them: each the short way round from the one before (the first
   from the car), so that over the seam they go on (x 31000, then -32000, becomes 31000, 33536) */
static void unwrap(V3 *r, int n, V3 from)
{
    V3 a = from;
    for (int i = 0; i < n; i++) {
        r[i].x = a.x + wrapd(r[i].x - a.x);
        r[i].z = a.z + wrapd(r[i].z - a.z);
        a = r[i];
    }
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

/* how long the route is from the car on to the goal */
static double route_len(const V3 *r, int n, V3 from)
{
    double len = 0;
    V3 a = from;
    for (int i = 0; i < n; i++) {
        len += hypot(r[i].x - a.x, r[i].z - a.z);
        a = r[i];
    }
    return len;
}

/* how much the route turns (radians, all added) and how sharp a crest it has over d from the car.
   It is looked at in even steps (the game's points can be further apart than the whole stretch,
   and the old walk from point to point then saw one stretch and no turn at all). */
static void ahead(const V3 *r, int n, V3 from, double d, double *turn, double *crest)
{
    const double step = 120;
    V3 q = from;
    double h_prev = 0, s_prev = 0;
    int have = 0;
    *turn = 0;
    *crest = 0;
    for (double at = step; at <= d + step; at += step) {
        V3 p = along(r, n, from, at);
        double l = hypot(p.x - q.x, p.z - q.z);
        if (l < step * 0.4)
            break;                          /* (the route has ended) */
        double h = yaw_of(p.x - q.x, p.z - q.z), s = (p.y - q.y) / l;
        if (have) {
            *turn += fabs(wrap(h - h_prev));
            if (s_prev - s > *crest)
                *crest = s_prev - s;        /* going up, then down: over the top */
        }
        h_prev = h;
        s_prev = s;
        have = 1;
        q = p;
    }
}

/* the progress check, every half second: has it got along the route since a while ago?
   1 on a stall (no progress for STALL_MS; it then starts counting again) */
/* ---- what comes after a gate: learned from the cars (the game's target, participant +0x144, going from one gate
   to the next as a car gets through). Trusted once seen the same twice; any other change (a capture the flag
   flag that is carried somewhere, say) and it starts again. ---- */
#define NSEQ 48
static struct { uint32_t from, to; V3 at_from, at_to; int seen; } seq[NSEQ];

static void seq_note(uint32_t from, V3 at_from, uint32_t to, V3 at_to)
{
    int fr = -1;
    for (int i = 0; i < NSEQ; i++)
        if (seq[i].from == from) {
            fr = i;
            break;
        }
    if (fr < 0)
        for (int i = 0; i < NSEQ; i++)
            if (!seq[i].from) {
                fr = i;
                break;
            }
    if (fr < 0)
        return;
    if (seq[fr].from == from && seq[fr].to == to && hypw(seq[fr].at_to.x - at_to.x, seq[fr].at_to.z - at_to.z) < 150 &&
        hypw(seq[fr].at_from.x - at_from.x, seq[fr].at_from.z - at_from.z) < 150) {
        if (seq[fr].seen < 1000)
            seq[fr].seen++;
        return;
    }
    seq[fr].from = from, seq[fr].to = to, seq[fr].at_from = at_from, seq[fr].at_to = at_to, seq[fr].seen = 1;
}

/* the next goal after target tgt at goal g (1), or 0 if not known well enough */
/* the gates: the game's table of them (0x1c4a5c8, 0x4c bytes each: middle at +0, posts at +0xc and +0x18, all
   16.16) and how many there are (0x1c0db34). A race goes through them in order, the last back round to the first. */
#define GATES       0x1c4a5c8u
#define GATE_SIZE   0x4cu
#define GATE_COUNT  0x1c0db34u

/* the game's mode (0x4c7f20). 1 and 2: a race through the gates in order (its own AI then takes a car's next gate,
   participant +0x164); the others (jamboree, capture the flag, ...) choose their gate as they go (the nearest free
   one, 0x443370), and which comes next is not known until it is there to see, so no looking past it then. */
#define GAME_MODE   0x4c7f20u

/* the modes that go through the gates in order: 1 (Hawaii's checkpoint race logged mode 1) and 2 */
static int gates_in_order(void) { uint32_t m = R32(GAME_MODE); return m == 1 || m == 2; }

static int seq_next(uint32_t tgt, V3 g, V3 *next)
{
    if (!gates_in_order())
        return 0;
    /* what the cars have been seen to do comes first (a mode that goes round some other way, say) */
    for (int i = 0; i < NSEQ; i++)
        if (seq[i].from == tgt && seq[i].seen >= 2 && hypw(seq[i].at_from.x - g.x, seq[i].at_from.z - g.z) < 150) {
            *next = seq[i].at_to;
            return 1;
        }
    /* otherwise the next in the game's table, known from the start (the first cars round no longer find each gate
       out by going through it, at the post) */
    uint32_t cnt = R32(GATE_COUNT);
    if (cnt >= 2 && cnt < 64 && tgt >= GATES && tgt < GATES + cnt * GATE_SIZE && (tgt - GATES) % GATE_SIZE == 0 &&
        hypw(fx(tgt) - g.x, fx(tgt + 8) - g.z) < 150) {
        uint32_t nt = GATES + ((tgt - GATES) / GATE_SIZE + 1) % cnt * GATE_SIZE;
        *next = (V3){fx(nt), fx(nt + 4), fx(nt + 8)};
        return 1;
    }
    return 0;
}

/* ---- how far from its middle a gate can be gone through: the game counts a gate when a car goes past it, not
   when it gets near the middle (cars 14 units from the middle had not yet got it), so its width is learned from
   the cars: for each gate, the furthest from the middle (sideways to the way it went) a car has been seen to go
   through it. A car takes the inside of a turn at a gate by as much as 3/4 of that. ---- */
#define NGATE 48
static struct { uint32_t tgt; V3 at; float wide; int n; } gates[NGATE];

static float *gate_wide(uint32_t tgt, V3 at)
{
    int fr = -1;
    for (int i = 0; i < NGATE; i++) {
        if (gates[i].tgt == tgt && hypw(gates[i].at.x - at.x, gates[i].at.z - at.z) < 150)
            return &gates[i].wide;
        if (fr < 0 && !gates[i].tgt)
            fr = i;
    }
    if (fr < 0)
        return NULL;
    gates[fr].tgt = tgt, gates[fr].at = at, gates[fr].wide = 0;
    return &gates[fr].wide;
}

/* the posts of gate tgt (its +0xc and +0x18, 16.16), unwrapped round its middle; 0 when they do not look like posts */
static int gate_posts(uint32_t tgt, double post[2][2])
{
    if (!tgt)
        return 0;
    double cx = fx(tgt), cz = fx(tgt + 8);
    for (int k = 0; k < 2; k++)
        post[k][0] = cx + wrapd(fx(tgt + 0xc + 12 * k) - cx), post[k][1] = cz + wrapd(fx(tgt + 0x14 + 12 * k) - cz);
    double span = hypot(post[1][0] - post[0][0], post[1][1] - post[0][1]);
    double mx = (post[0][0] + post[1][0]) / 2 - cx, mz = (post[0][1] + post[1][1]) / 2 - cz;
    return span > 300 && span < 6000 && hypot(mx, mz) < 0.25 * span;
}

/* how fast it can go now and still get each bend ahead slowed for: at each point s along the route the bend's
   radius R (the heading's change over 360 units) gives the speed it can be taken at, vc = sqrt(lat * R), and
   braking (b: speed^2 a unit) from v to vc takes (v^2 - vc^2) / 2b, so now v <= sqrt(vc^2 + 2 b s). It looks as
   far on as it takes to brake from this speed (the old look at the stopping distance as 120 + 0.6 v^2 saw a
   bend 0.3 s before it got there: too late at speed, and the cars braked in the bends or ran wide). */
static double bend_limit(const V3 *r, int n, V3 from, double speed, double lat, double b)
{
    const double step = 120;
    double reach = speed * speed / (2 * b) + 600;
    if (reach > 7000)
        reach = 7000;
    double hs[64], lim = 1e9;
    int k = 0;
    V3 q = from;
    for (double at = step; at <= reach && k < 64; at += step) {
        V3 p = along(r, n, from, at);
        if (hypot(p.x - q.x, p.z - q.z) < step * 0.4)
            break;                          /* (the route's end) */
        hs[k] = yaw_of(p.x - q.x, p.z - q.z);
        if (k >= 3) {
            double dh = fabs(wrap(hs[k] - hs[k - 3]));
            if (dh > 0.02) {
                double R = 3 * step / dh, vc = sqrt(lat * R), v = sqrt(vc * vc + 2 * b * (at - 2 * step));
                if (v < lim)
                    lim = v;
            }
        }
        k++;
        q = p;
    }
    return lim;
}

static int track(int s, double t, V3 goal, double remain)
{
    if (car[s].t_best == 0 || hypw(goal.x - car[s].goal.x, goal.z - car[s].goal.z) > 150) {
        car[s].goal = goal;                 /* (a new goal: start again) */
        car[s].stall_row = 0;
        car[s].best = remain;
        car[s].t_best = t;
        return 0;
    }
    if (remain < car[s].best - STALL_UNITS) {
        car[s].best = remain;
        car[s].t_best = t;
        car[s].stall_row = 0;
        return 0;
    }
    if (t - car[s].t_best > STALL_MS) {
        car[s].t_best = t;
        car[s].stalls++;
        return 1;
    }
    return 0;
}

/* ---- the map the game plans its routes over: 256 x 256 cells of 256 units (cell = floor(unit / 256) & 255, the
   world wraps), a byte of ground height (16 units each: 0x1bb70b0) and of surface type (0x1b9668c) per cell,
   indexed z * 256 + x ---- */
#define TH_MAP          0x1bb70b0u
#define TS_MAP          0x1b9668cu
#define TX_MAP          0x1be1050u

static uint8_t th[65536], ts[65536];
static uint8_t tdepth[65536];           /* the water's depth over a cell, in 16s (0: dry) */
/* learning each surface's speed from the cars is off: what it learned was mostly noise (the same surface 1042 one
   race and 1614 the next: corners, starts and slopes swamp it), and the physics' own values per ground type
   (data\maps\<map>\<map>.tty: see dump_terrain) say nothing plain about speed. All ground the same; slopes, bumps and
   deep water are what slow a car. */
static const int surf_learning = 0;
static uint32_t tmap_hash;
static int tvalid;

static uint32_t map_hash(void)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < 65536; i += 7)
        h = (h ^ R8(TH_MAP + i)) * 16777619u;
    for (uint32_t i = 0; i < 65536; i += 11)
        h = (h ^ R8(TS_MAP + i)) * 16777619u;
    return h;
}

/* INSANE_AI_LOG=1 also writes the map's data to <user dir>/ai-terrain-<id>.bin (once a track: for working
   out why cars crawl somewhere): the three 256x256 byte maps (ground height in 16 units, surface type, and
   a third the cost function reads: 0x1bb70b0, 0x1b9668c, 0x1be1050), the game's cost tables (0x4c4900,
   1024 bytes), the first AI car's data (0x900 bytes: its per-surface costs at +0x64 and +0x464) and (version 2)
   the fine ground map the surface map is made from (0xedab28, 1024 x 1024 bytes).
   The file: "AITR", 4 bytes of version, then those in that order. */
static void dump_terrain(void)
{
    uint32_t h = map_hash();
    static uint32_t done[8];
    static int ndone;
    for (int i = 0; i < ndone; i++)
        if (done[i] == h)
            return;
    if (ndone < 8)
        done[ndone++] = h;
    char path[1300];
    snprintf(path, sizeof path, "%s/ai-terrain-%08x.bin", user_dir, h);
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fwrite("AITR\2\0\0\0", 1, 8, f);
    static const struct { uint32_t at, n; } part[] = {
        {TH_MAP, 65536}, {TS_MAP, 65536}, {TX_MAP, 65536}, {0x4c4900u, 1024}, {AI_DATA, 0x900},
        {0xedab28u, 1024 * 1024}};   /* (v2: the fine ground map, 1024 x 1024: its low 4 bits the ground type) */
    for (unsigned k = 0; k < sizeof part / sizeof part[0]; k++) {
        uint8_t *b = malloc(part[k].n);
        if (!b)
            break;
        for (uint32_t i = 0; i < part[k].n; i++)
            b[i] = (uint8_t)R8(part[k].at + i);
        fwrite(b, 1, part[k].n, f);
        free(b);
    }
    fclose(f);
    LOG(LOG_ALWAYS, "aidriver: wrote the map's data to %s (game mode %d: %s)", path, (int)R32(GAME_MODE),
        gates_in_order() ? "gates in order, looks past the gate" : "no looking past the gate");
    /* the map's ground types as the physics has them (read from data\maps\<map>\<map>.tty when it loads, by
       0x45c500; the physics, 0x4a1460, indexes them by the ground under a wheel, the same number as the surface
       map): drag (0x21c6bc8: a wheel's speed loses 1/2^it each contact; 0 none), the grip cap (0x21b4370) and grip
       (0x21c58fc, 0x21c5d3c, 0x21c613c, 0x21c653c; 16.16), its flags (0x21c69fc) */
    for (int k = 0; k < 16; k++)
        LOG(LOG_ALWAYS, "aidriver: ground type %d: drag %d cap %.3f grip %.3f %.3f %.3f %.3f flags 0x%02x", k,
            (int)R32(0x21c6bc8u + 4 * k), (int32_t)R32(0x21b4370u + 4 * k) / 65536.0,
            (int32_t)R32(0x21c58fcu + 4 * k) / 65536.0, (int32_t)R32(0x21c5d3cu + 4 * k) / 65536.0,
            (int32_t)R32(0x21c613cu + 4 * k) / 65536.0, (int32_t)R32(0x21c653cu + 4 * k) / 65536.0,
            (unsigned)R8(0x21c69fcu + k));
}

/* ---- the route planner (ai_route = new, the default with the new driver; INSANE_AI_ROUTE=game keeps the
   game's route). The game's own A* (0x43bd60 and on; costs in 0x43ba10) takes the surface cost from a table
   that does not match how the cars really drive (in Italy off-road it charges the surface cars do 1100 units a
   second on three times what it charges the one they crawl at 400 on), goes by 512-unit cells, and lets
   steep ground in at a small price: the AI cars went up a ravine to a gate that the road loops round to
   (gate 2: 5 s a pass for the cars that took the road, 20 to 175 s for the ones that did not).
   This plans over the 256-unit cells with the time a car takes: distance / (surface speed / (1 + steepness
   penalty)), the numbers fitted to how the cars drove in the logs (speed on each surface, and by how much a
   climb of grade g slows them: 3 g^1.6). One Dijkstra from each goal over the whole map gives every car
   at every place its way there (kept for the goals seen so far), so a car just goes down the field. */
/* how fast cars go on each surface type (relative: the fastest 1). Maps differ (Italy's surface 0 is mud the cars
   crawl through at 400 units a second, Hawaii's is ground they do 880 on), so it is learned per map from the cars
   (surf_learn) and kept in <user dir>/ai-surface-<map>.txt for the next race there. Not known yet: 0.75. */
static float vsurf[256];
static double sv_sum[256], sv_n[256];       /* (speed / the car's top speed, flat out on the flat, per surface) */
static float sv_used[256];                  /* (what the fields were made with) */
static double sv_saved_t, sv_rebuilt_t;

static void vsurf_update(void)
{
    double best = 0, mean = 0;
    int nk = 0;
    for (int i = 0; i < 256; i++)
        if (sv_n[i] >= 15) {
            double v = sv_sum[i] / sv_n[i];
            best = fmax(best, v), mean += v, nk++;
        }
    for (int i = 0; i < 256; i++)
        vsurf[i] = nk && sv_n[i] >= 15 ? (float)(sv_sum[i] / sv_n[i] / best) : nk ? (float)(mean / nk / best) : 0.75f;
}

static void surf_file(char *path, size_t n) { snprintf(path, n, "%s/ai-surface-%08x.txt", user_dir, tmap_hash); }

static void surf_load(void)
{
    memset(sv_sum, 0, sizeof sv_sum);
    memset(sv_n, 0, sizeof sv_n);
    char path[1300];
    surf_file(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (f) {
        int k;
        double a, b;
        while (fscanf(f, "%d %lf %lf", &k, &a, &b) == 3)
            if (k >= 0 && k < 256 && b > 0)
                sv_sum[k] = a / b * fmin(b, 200), sv_n[k] = fmin(b, 200);   /* (kept so new races still move it) */
        fclose(f);
    }
    vsurf_update();
    memcpy(sv_used, vsurf, sizeof sv_used);
}

static void surf_save(void)
{
    char path[1300];
    surf_file(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    for (int i = 0; i < 256; i++)
        if (sv_n[i] > 0)
            fprintf(f, "%d %.4f %.0f\n", i, sv_sum[i], sv_n[i]);
    fclose(f);
}

static void plan_forget(void);

/* a car flat out on the flat on surface k at this fraction of its top speed */
static void surf_learn(int k, double frac, double t)
{
    if (k < 0 || k > 255 || !(frac > 0.05 && frac < 1.5))
        return;
    sv_sum[k] += frac, sv_n[k] += 1;
    if (sv_n[k] > 400)
        sv_sum[k] *= 0.5, sv_n[k] *= 0.5;   /* (newer counts more) */
    vsurf_update();
    if (t - sv_saved_t > 20000) {
        sv_saved_t = t;
        surf_save();
    }
    /* the fields planned again when a surface's speed has moved by more than 10% (not more than once in 15 s) */
    if (t - sv_rebuilt_t > 15000) {
        int moved = 0;
        for (int i = 0; i < 256; i++)
            moved |= fabsf(vsurf[i] - sv_used[i]) > 0.1f * sv_used[i];
        if (moved) {
            sv_rebuilt_t = t;
            memcpy(sv_used, vsurf, sizeof sv_used);
            plan_forget();
            if (ailog) {
                char b[400];
                int o = 0;
                for (int i = 0; i < 16; i++)
                    if (sv_n[i] >= 15)
                        o += snprintf(b + o, sizeof b - o, " %d:%.2f", i, vsurf[i]);
                LOG(LOG_ALWAYS, "aidriver: surface speeds now%s (routes planned again)", b);
            }
        }
    }
}
static int route_new = 1;
#define NCLIMB 11
static float pen_tabs[NCLIMB][2][511];  /* [how steep it can climb][diagonal][rise in 16s + 255] */
static float (*pen_tab)[511] = pen_tabs[3];
/* how much slower water this deep (in 16s) makes a car of climb class k (power goes with climbing): up to
   100 + 30 k deep none (Hawaii: cars went through 130 as fast as on land), then less and less to near stopped
   170 deeper (a quick car gets through the deep hole between Hawaii's checkpoints 1 and 2, a slow one stalls) */
static float wtabs[NCLIMB][64];
static float *wtab = wtabs[3];

static void set_class(int k)
{
    pen_tab = pen_tabs[k];
    wtab = wtabs[k];
}
static int pen_ready;

/* how steep a car of climb class k gets up: a grade of 0.2 + 0.1 k (k 0..10: 0.2 to 1.2). Cars differ (power,
   grip), so each car learns its own as it drives (see climb_learn) and plans with the field of its class. */
static inline double climb_of(int k) { return 0.2 + 0.1 * k; }
static inline int climb_class(double g)
{
    int k = (int)floor((g - 0.2) / 0.1 + 0.5);
    return k < 0 ? 0 : k >= NCLIMB ? NCLIMB - 1 : k;
}

/* the steepness penalty (the time a cell takes is (1 + it) times that of the flat). Up: 3 g^1.6 to as steep as the
   car climbs, and much more past it (a wall it would sit at the foot of: the planner goes round); down: less, but a
   big drop is a cliff. */
static void plan_tables(void)
{
    for (int k = 0; k < NCLIMB; k++)
        for (int dg = 0; dg < 2; dg++)
            for (int dh = -255; dh <= 255; dh++) {
                double L = dg ? 362.04 : 256.0, g = dh * 16.0 / L, pen, lim = climb_of(k);
                if (g >= 0) {
                    pen = 8.0 * pow(g, 1.5);    /* (fitted again on Hawaii: 0.1 slows 20%, 0.2 45%, 0.45 70%) */
                    if (g > lim)
                        pen += 60 * (g - lim);
                } else {
                    g = -g;
                    pen = 0.5 * pow(g, 1.6);    /* (downhill hardly slows them) */
                    if (g > 0.8)
                        pen += 20 * (g - 0.8);
                }
                pen_tabs[k][dg][dh + 255] = (float)(pen > 40 ? 40 : pen);
            }
    for (int k = 0; k < NCLIMB; k++)
        for (int d = 0; d < 64; d++) {
            double depth = d * 16.0, d0 = 100 + 30 * k;
            wtabs[k][d] = depth <= d0 ? 1.0f : depth >= d0 + 170 ? 0.15f : (float)(1.0 - 0.85 * (depth - d0) / 170.0);
        }
    pen_ready = 1;
}

static void plan_forget(void);

static void terrain_sync(void)
{
    uint32_t h = map_hash();
    if (tvalid && h == tmap_hash)
        return;
    int any = 0;
    for (uint32_t i = 0; i < 65536; i++) {
        th[i] = (uint8_t)R8(TH_MAP + i);
        ts[i] = (uint8_t)R8(TS_MAP + i);
        any |= th[i];
    }
    tmap_hash = h;
    tvalid = any != 0;
    if (!pen_ready)
        plan_tables();
    surf_load();
    /* the water (0x1be1050: the water's surface in 16s where there is water, 0 elsewhere; th is the ground under
       it). Cars on Hawaii went through water 130 deep about as fast as on land: only deeper slows them, and they
       stop in deep water. */
    for (uint32_t i = 0; i < 65536; i++) {
        int w = (int)R8(TX_MAP + i), depth = w ? w - (int)th[i] : 0;
        tdepth[i] = (uint8_t)(depth < 0 ? 0 : depth > 63 ? 63 : depth);
    }
    if (!surf_learning)
        for (int i = 0; i < 256; i++)
            sv_used[i] = 1.0f;
    plan_forget();
}

/* time (seconds, near enough) to drive from cell a to the next cell b (diag: the diagonal one) */
static inline float etime(uint32_t a, uint32_t b, int diag)
{
    float va = sv_used[ts[a]] * wtab[tdepth[a]], vb = sv_used[ts[b]] * wtab[tdepth[b]];
    float v = va < vb ? va : vb;
    return (diag ? 362.04f : 256.0f) / (v * 1000.0f) * (1.0f + pen_tab[diag][(int)th[b] - (int)th[a] + 255]);
}

typedef struct { float k; uint32_t id; } HeapEnt;
static HeapEnt heap[540000];
static int heap_n;

static void hpush(float k, uint32_t id)
{
    int i = heap_n++;
    while (i > 0) {
        int p = (i - 1) / 2;
        if (heap[p].k <= k)
            break;
        heap[i] = heap[p];
        i = p;
    }
    heap[i].k = k;
    heap[i].id = id;
}

static HeapEnt hpop(void)
{
    HeapEnt top = heap[0], last = heap[--heap_n];
    int i = 0;
    for (;;) {
        int c = 2 * i + 1;
        if (c >= heap_n)
            break;
        if (c + 1 < heap_n && heap[c + 1].k < heap[c].k)
            c++;
        if (heap[c].k >= last.k)
            break;
        heap[i] = heap[c];
        i = c;
    }
    heap[i] = last;
    return top;
}

static const int8_t NB[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};

static float *flow_compute(uint32_t goal)
{
    float *t = malloc(65536 * sizeof *t);
    if (!t)
        return NULL;
    for (int i = 0; i < 65536; i++)
        t[i] = 1e30f;
    t[goal] = 0;
    heap_n = 0;
    hpush(0, goal);
    while (heap_n) {
        HeapEnt e = hpop();
        if (e.k > t[e.id])
            continue;
        int x = (int)(e.id & 255), z = (int)(e.id >> 8);
        for (int k = 0; k < 8; k++) {
            uint32_t nid = (uint32_t)(((z + NB[k][1]) & 255) << 8 | ((x + NB[k][0]) & 255));
            float nk = e.k + etime(nid, e.id, k >= 4);
            if (nk < t[nid]) {
                t[nid] = nk;
                hpush(nk, nid);
            }
        }
    }
    return t;
}

#define NFLOW 48
static struct { uint32_t goal; float *t; unsigned used; } flows[NFLOW];
static unsigned flow_clock;

static void plan_forget(void)
{
    for (int i = 0; i < NFLOW; i++) {
        free(flows[i].t);
        flows[i].t = NULL;
    }
}

/* the field to a goal cell; a new one costs ten or so ms, so not more than one in 40 ms (NULL: not now) */
static float *flow_for(uint32_t goal)
{
    int free_i = -1, lru = 0;
    for (int i = 0; i < NFLOW; i++) {
        if (flows[i].t && flows[i].goal == goal) {      /* (goal: the cell, and its climb class + 1 << 16) */
            flows[i].used = ++flow_clock;
            return flows[i].t;
        }
        if (!flows[i].t)
            free_i = i;
        else if (flows[i].used < flows[lru].used || !flows[lru].t)
            lru = i;
    }
    static double last;
    double t = now_ms();
    if (t - last < 40)
        return NULL;
    last = t;
    int i = free_i >= 0 ? free_i : lru;
    set_class(((goal >> 16) - 1) % NCLIMB);
    float *f = flow_compute(goal & 0xffff);
    if (!f)
        return NULL;
    free(flows[i].t);
    flows[i].t = f;
    flows[i].goal = goal;
    flows[i].used = ++flow_clock;
    return f;
}

static inline int cell_of(double u) { return (int)floor(u / 256.0) & 255; }
static inline double cell_mid(int c) { return (c < 128 ? c : c - 256) * 256.0 + 128.0; }

/* is the straight line between two cells as cheap as the field's way between them (its cells walked 8-connected)? */
static int line_ok(const float *f, uint32_t a, uint32_t b)
{
    int ax = (int)(a & 255), az = (int)(a >> 8), dx = (((int)(b & 255) - ax + 128) & 255) - 128,
        dz = (((int)(b >> 8) - az + 128) & 255) - 128;
    int n = abs(dx) > abs(dz) ? abs(dx) : abs(dz);
    float cost = 0, want = f[a] - f[b];
    uint32_t prev = a;
    for (int i = 1; i <= n; i++) {
        int x = (ax + (dx * i + (dx < 0 ? -n / 2 : n / 2)) / n) & 255, z = (az + (dz * i + (dz < 0 ? -n / 2 : n / 2)) / n) & 255;
        uint32_t cur = (uint32_t)(z << 8 | x);
        if (cur == prev)
            continue;
        int px = (int)(prev & 255), pz = (int)(prev >> 8);
        int ddx = ((x - px + 128) & 255) - 128, ddz = ((z - pz + 128) & 255) - 128;
        if (abs(ddx) > 1 || abs(ddz) > 1)
            return 0;
        cost += etime(prev, cur, ddx && ddz);
        if (cost > want * 1.04f + 0.02f)
            return 0;
        prev = cur;
    }
    return 1;
}

/* the cost of driving straight from a to b over the map (time a unit, as the planner counts it), and the worst
   single step on it (*worst: its steepness penalty; a cliff's edge is a big one) */
static double line_cost(V3 a, V3 b, double *worst)
{
    double dx = b.x - a.x, dz = b.z - a.z, L = hypot(dx, dz), tsum = 0, dsum = 0;
    *worst = 0;
    if (L < 1 || !tvalid)
        return 0;
    int k = (int)(L / 96) + 1;
    uint32_t prev = (uint32_t)(cell_of(a.z) << 8 | cell_of(a.x));
    for (int i = 1; i <= k; i++) {
        double x = a.x + dx * i / k, z = a.z + dz * i / k;
        uint32_t cur = (uint32_t)(cell_of(z) << 8 | cell_of(x));
        if (cur == prev)
            continue;
        int ddx = (((int)(cur & 255) - (int)(prev & 255) + 128) & 255) - 128,
            ddz = (((int)(cur >> 8) - (int)(prev >> 8) + 128) & 255) - 128;
        if (abs(ddx) <= 1 && abs(ddz) <= 1) {
            int diag = ddx && ddz;
            double pen = pen_tab[diag][(int)th[cur] - (int)th[prev] + 255];
            if (pen > *worst)
                *worst = pen;
            tsum += etime(prev, cur, diag);
            dsum += diag ? 362.04 : 256.0;
        }
        prev = cur;
    }
    return dsum > 0 ? tsum / dsum : 0;
}

/* the way from the car to the goal in out (how many; its whole length in *len). The field's way (cell by
   cell, a staircase) is pulled taut: the furthest cell on it that a straight line reaches as cheaply as the way
   itself, and on from there, so that a car steers along straight stretches and not a zigzag of cells.
   0: no plan (no map, or a field not ready yet) */
static int plan_s(V3 me, V3 goal, V3 *out, int max, double *len, int k);
static int plan_in(V3 me, V3 goal, V3 *out, int max, double *len, int k);


/* k: the car's climb class (the field that keeps it off climbs steeper than it gets up) */
static int plan_s(V3 me, V3 goal, V3 *out, int max, double *len, int k)
{
    k = k < 0 ? 0 : k >= NCLIMB ? NCLIMB - 1 : k;
    int n = plan_in(me, goal, out, max, len, k);
    set_class(3);
    return n;
}

static int plan_in(V3 me, V3 goal, V3 *out, int max, double *len, int k)
{
    if (!tvalid || max < 4)
        return 0;
    int gx = cell_of(goal.x), gz = cell_of(goal.z), cx = cell_of(me.x), cz = cell_of(me.z);
    float *f = flow_for((uint32_t)(gz << 8 | gx) | (uint32_t)(k + 1) << 16);
    set_class(k);
    if (!f || f[cz << 8 | cx] >= 1e29f)
        return 0;
    static uint32_t cells[720];
    int m = 0;
    cells[m++] = (uint32_t)(cz << 8 | cx);
    for (int step = 0; step < 700 && !(cx == gx && cz == gz); step++) {
        uint32_t id = (uint32_t)(cz << 8 | cx);
        float best = 1e30f;
        int bx = cx, bz = cz;
        for (int k = 0; k < 8; k++) {
            int nx = (cx + NB[k][0]) & 255, nz = (cz + NB[k][1]) & 255;
            uint32_t nid = (uint32_t)(nz << 8 | nx);
            float v = f[nid] + etime(id, nid, k >= 4);
            if (v < best)
                best = v, bx = nx, bz = nz;
        }
        if (bx == cx && bz == cz)
            break;
        cx = bx, cz = bz;
        cells[m++] = (uint32_t)(cz << 8 | cx);
    }
    V3 prev = me;
    double total = 0;
    int n = 0, i = 0;
    while (i < m - 1 && n < max) {
        int j = i + 24 < m - 1 ? i + 24 : m - 1;
        while (j > i + 1 && !line_ok(f, cells[i], cells[j]))
            j--;
        i = j;
        uint32_t c = cells[i];
        V3 p;
        if (i == m - 1) {                   /* (the goal itself, not the middle of its cell) */
            p.x = prev.x + wrapd(goal.x - prev.x);
            p.z = prev.z + wrapd(goal.z - prev.z);
            p.y = goal.y;
        } else {
            p.x = prev.x + wrapd(cell_mid((int)(c & 255)) - prev.x);
            p.z = prev.z + wrapd(cell_mid((int)(c >> 8)) - prev.z);
            p.y = th[c] * 16.0;
        }
        total += hypot(p.x - prev.x, p.z - prev.z);
        prev = p;
        out[n++] = p;
    }
    if (n == 0) {                           /* (in the goal's cell already) */
        out[0] = (V3){me.x + wrapd(goal.x - me.x), goal.y, me.z + wrapd(goal.z - me.z)};
        n = 1;
        total = hypot(out[0].x - me.x, out[0].z - me.z);
    } else if (i < m - 1) {
        total += (m - 1 - i) * 300.0;       /* (a long way: the rest only roughly) */
    }
    *len = total;
    return n;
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
        nostall = getenv("INSANE_AI_NOSTALL") != NULL;
        {
            const char *e2 = getenv("INSANE_AI_ROUTE");
            route_new = strcasecmp(e2 ? e2 : option_str("ai_route", "new"), "game") != 0;
        }
        k_look = atof(option_str("ai_look", "1"));
        k_corner = atof(option_str("ai_corner", "1"));
        k_brake = atof(option_str("ai_brake", "1"));
        if (!(k_look > 0.1 && k_look < 10)) k_look = 1;
        if (!(k_corner > 0.1 && k_corner < 10)) k_corner = 1;
        if (!(k_brake > 0.1 && k_brake < 10)) k_brake = 1;
        if (on)
            LOG(LOG_ALWAYS, "aidriver: the new AI driver drives the AI cars (ai_driver = new; look %.2f corner %.2f brake %.2f; stall help %s; route %s; log %s)",
                k_look, k_corner, k_brake, nostall ? "off" : "on", route_new ? "planned" : "the game's", ailog ? "on" : "off");
        else if (ailog)
            LOG(LOG_ALWAYS, "aidriver: the game's own AI drives the AI cars (ai_driver = classic); logging only");
    }
checked_now:
    F_004447d0_orig(c);
    if ((on && route_new) || ailog) {
        static double synced = -1e9;
        if (now_ms() - synced > 1000) {
            synced = now_ms();
            if (on && route_new)
                terrain_sync();
            if (ailog)
                dump_terrain();
        }
    }
    if ((!on && !ailog) || s < 0 || s >= MAX_CARS || deterministic)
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
    if (speed > car[s].vtop)
        car[s].vtop = (float)speed;
    /* the game's own manoeuvres: left as they are */
    int game_drives = gear < 1 || gear == 7 || !R32(ph + 0x1a70) || g_hand > 0 || (int32_t)R32(ph + 0x1994) < 0 ||
                      (g_brk > 0 && speed < 1.5) || !(maxsteer > 0.01f);
    /* the game sometimes leaves a car standing for good (in neutral, no throttle, no brake: it gave up on it, and
       nothing rescues it): after 2 s of that this drives it */
    if (game_drives && speed < 0.5 && g_thr == 0 && g_brk == 0 && g_hand <= 0) {
        if (!car[s].idle_since)
            car[s].idle_since = now_ms();
        else if (now_ms() - car[s].idle_since > 2000 && R32(ph + 0x1a70) && (int32_t)R32(ph + 0x1994) >= 0 &&
                 maxsteer > 0.01f)
            game_drives = 0;
    } else if (!game_drives || speed > 1.5) {
        car[s].idle_since = 0;
    }
    int mine = on && !game_drives;
    double t = now_ms();
    int chk = t - car[s].t_chk >= 500, due = ailog && t - car[s].last_log >= 1000;
    if (!mine && !chk && !due)
        return 1;
    if (!(maxsteer > 0.01f))
        maxsteer = 0.5;                     /* (only to log with) */

    V3 me = {fx(obj + 0x30), fx(obj + 0x34), fx(obj + 0x38)};
    V3 goal = {fx(ai + 0x8a4), fx(ai + 0x8a8), fx(ai + 0x8ac)};
    double yaw = RF32(obj + 0x48), skill = RF32(ai + 0x14);
    if (!(skill >= 0 && skill <= 1.5))
        skill = 0.25;
    V3 r[64];
    int n = route(ai, r, 64);
    unwrap(r, n, me);
    V3 gaim = r[0];                         /* (the game's own aim point: its turn round objects is measured from it) */
    double left = -1;
    char rt = 'G';
    V3 from = me;                           /* where on the route it is (the route goes on from there) */
    uint32_t tgt = R32(p + 0x144);
    int nA = -1;                            /* (how many of r's points go to this goal; the rest: on past it) */
    double gbend = 9;                       /* (how much the way turns where it goes through the gate) */
    if (car[s].last_tgt && tgt && tgt != car[s].last_tgt && hypw(goal.x - car[s].last_goal.x, goal.z - car[s].last_goal.z) > 150) {
        seq_note(car[s].last_tgt, car[s].last_goal, tgt, goal);
        /* through the gate: how far from its middle, sideways to the way it was going */
        if (t - car[s].last_me_t < 60) {
            double mx = me.x - car[s].last_me.x, mz = me.z - car[s].last_me.z, ml = hypot(mx, mz);
            if (ml > 5 && ml < 600) {
                double gx = wrapd(car[s].last_goal.x - me.x), gz = wrapd(car[s].last_goal.z - me.z);
                double side = fabs((gx * mz - gz * mx) / ml);
                float *w = gate_wide(car[s].last_tgt, car[s].last_goal);
                if (w && side < 1500 && side > *w) {
                    *w = (float)side;
                    if (ailog)
                        LOG(LOG_ALWAYS, "aidriver: gate 0x%x gone through %.0f from its middle (the most yet)",
                            (unsigned)car[s].last_tgt, side);
                }
            }
        }
    }
    car[s].last_tgt = tgt;
    car[s].last_goal = goal;
    car[s].last_me = me;
    car[s].last_me_t = t;
    /* its climb class (one less while it is stuck: the long way round) */
    int kcl = climb_class(car[s].climb ? car[s].climb : 0.5) - (now_ms() < car[s].escape_until ? 1 : 0);
    if (kcl < 0)
        kcl = 0;
    if (on && route_new) {
        /* a car keeps the way it planned and follows it, back onto it if it drifts off (a way planned again from
           wherever it is each time is a straight line from there on: it never came back, and went off the road's
           edge). Planned again for a new goal, after a rescue, or once it is well off the way. */
        V3 pth[64];
        int pn = car[s].path_n;
        double off = 1e9;
        int seg = 0;
        if (pn >= 2 && hypw(goal.x - car[s].path_goal.x, goal.z - car[s].path_goal.z) >= 150 && car[s].ext_n > 0 &&
            hypw(goal.x - car[s].ext_goal.x, goal.z - car[s].ext_goal.z) < 150 && car[s].ext_n < 63) {
            /* through the gate: the way on it had already planned past it (and steered by on the way in) is its way
               now, from the point it went through the gate (planning again from where it is made a new way, a
               new line, and it changed its mind right at the gate) */
            car[s].path[0] = car[s].gate_pt;
            memcpy(car[s].path + 1, car[s].ext, (size_t)car[s].ext_n * sizeof car[s].ext[0]);
            car[s].path_n = pn = car[s].ext_n + 1;
            car[s].path_goal = goal;
            car[s].path_t = t;
            car[s].ext_n = 0;
            car[s].ext_from = 0;
        }
        if (pn >= 2 && hypw(goal.x - car[s].path_goal.x, goal.z - car[s].path_goal.z) < 150) {
            memcpy(pth, car[s].path, (size_t)pn * sizeof pth[0]);
            unwrap(pth, pn, me);
            for (int i = 0; i + 1 < pn; i++) {
                double ax = pth[i].x, az = pth[i].z, bx = pth[i + 1].x - ax, bz = pth[i + 1].z - az;
                double l2 = bx * bx + bz * bz, u = l2 > 0 ? ((me.x - ax) * bx + (me.z - az) * bz) / l2 : 0;
                u = u < 0 ? 0 : u > 1 ? 1 : u;
                double qx = ax + u * bx, qz = az + u * bz, d = hypot(me.x - qx, me.z - qz);
                if (d < off) {
                    off = d, seg = i;
                    from = (V3){qx, pth[i].y + u * (pth[i + 1].y - pth[i].y), qz};
                }
            }
        }
        if (off > 1000 || (off > 650 && t - car[s].path_t > 2500)) {
            V3 pr[63];
            double pl = 0;
            int m = plan_s(me, goal, pr, 63, &pl, kcl);
            if (m > 0) {
                car[s].path[0] = me;
                memcpy(car[s].path + 1, pr, (size_t)m * sizeof pr[0]);
                car[s].path_n = m + 1;
                car[s].path_goal = goal;
                car[s].path_t = t;
                memcpy(pth, car[s].path, (size_t)(m + 1) * sizeof pth[0]);
                pn = m + 1, seg = 0, off = 0, from = me;
            } else {
                pn = 0;
            }
        }
        if (pn >= 2) {
            n = 0;
            for (int i = seg + 1; i < pn && n < 64; i++)
                r[n++] = pth[i];
            left = hypot(me.x - from.x, me.z - from.z) + route_len(r, n, from);
            rt = off > 300 ? 'p' : 'P';     /* (p: more than 300 off the way) */
            if (now_ms() < car[s].escape_until)
                rt = 'E';                   /* (E: stuck, on a way out it can climb) */
            /* and on past the gate to the next one, when that is known: the speed it can carry through the gate and
               the line it takes into it are worked out for the turn after it too */
            nA = n;
            V3 nxt;
            if (seq_next(tgt, goal, &nxt)) {
                /* the inside line: the gate's point moved towards the inside of the turn from the way in to the way
                   on, by up to 3/4 of how far off its middle cars have got through it (the sharper the turn, the
                   more) */
                /* the inside line, between the gate's posts: the game's gate (participant +0x144) holds its middle
                   (+0) and, it looks, its two posts (+0xc, +0x18; 16.16 like a position). Used only when they look
                   like posts (either side of the middle, a sensible way apart); the point it goes through is moved
                   towards the inside of the turn, keeping 250 units off the post. Not otherwise (the width learned
                   from where cars got through said nothing of where the posts are: they hit them). */
                double post[2][2];
                int ok = gate_posts(tgt, post);
                if (tgt) {
                    double cx = fx(tgt), cz = fx(tgt + 8);
                    static uint32_t logged[NGATE];
                    int seen = 0;
                    for (int i = 0; i < NGATE && logged[i]; i++)
                        seen |= logged[i] == tgt;
                    if (ailog && !seen) {
                        for (int i = 0; i < NGATE; i++)
                            if (!logged[i]) {
                                logged[i] = tgt;
                                break;
                            }
                        LOG(LOG_ALWAYS, "aidriver: gate 0x%x middle %.0f %.0f %.0f posts? %.0f %.0f %.0f / %.0f %.0f %.0f "
                            "(+0x30: %d %d %d): %s", (unsigned)tgt, cx, fx(tgt + 4), cz, fx(tgt + 0xc), fx(tgt + 0x10),
                            fx(tgt + 0x14), fx(tgt + 0x18), fx(tgt + 0x1c), fx(tgt + 0x20), (int)R32(tgt + 0x30),
                            (int)R32(tgt + 0x34), (int)R32(tgt + 0x38), ok ? "posts" : "not posts");
                    }
                }
                if (car[s].ext_from != tgt || car[s].ext_n == 0) {
                    V3 ep[32];
                    double el = 0;
                    int m = plan_s(goal, nxt, ep, 32, &el, kcl);
                    car[s].ext_n = m > 0 ? m : 0;
                    car[s].ext_from = m > 0 ? tgt : 0;
                    car[s].ext_goal = nxt;
                    if (m > 0)
                        memcpy(car[s].ext, ep, (size_t)m * sizeof ep[0]);
                }
                if (car[s].ext_n > 0 && car[s].ext_from == tgt && n < 64) {
                    V3 e[32];
                    memcpy(e, car[s].ext, (size_t)car[s].ext_n * sizeof e[0]);
                    unwrap(e, car[s].ext_n, r[n - 1]);
                    for (int i = 0; i < car[s].ext_n && n < 64; i++)
                        r[n++] = e[i];
                }
                /* where it goes through the gate: anywhere between the posts (250 off each), the point that makes
                   the way from 1500 before the gate to 1500 after it shortest. A straight run through: wherever the
                   straight line crosses, no swerve to the middle and nothing to brake for; a turn: the inside, as
                   far as the posts let it. (Before: a point 600 in front lining it up, and the middle or near it:
                   it swung over to the middle and braked to make the line, for nothing.) */
                if (ok && nA >= 1) {
                    V3 g = r[nA - 1];
                    double cx = fx(tgt), cz = fx(tgt + 8);
                    double p0x = g.x + post[0][0] - cx, p0z = g.z + post[0][1] - cz;
                    double p1x = g.x + post[1][0] - cx, p1z = g.z + post[1][1] - cz;
                    double ux = p1x - p0x, uz = p1z - p0z, ul = hypot(ux, uz);
                    if (ul > 600) {
                        ux /= ul, uz /= ul;
                        double lg = route_len(r, nA, from);
                        V3 A = along(r, nA, from, fmax(0, lg - 1500)), B = along(r, n, from, lg + 1500);
                        double best = 1e18;
                        V3 P = g;
                        for (int k = 0; k <= 24; k++) {
                            double q = 250 + (ul - 500) * k / 24.0;
                            V3 c = {p0x + ux * q, g.y, p0z + uz * q};
                            double d = hypot(c.x - A.x, c.z - A.z) + hypot(B.x - c.x, B.z - c.z);
                            if (d < best)
                                best = d, P = c;
                        }
                        r[nA - 1] = P;
                        gbend = fabs(wrap(yaw_of(B.x - P.x, B.z - P.z) - yaw_of(P.x - A.x, P.z - A.z)));
                    }
                }
                car[s].gate_pt = r[nA - 1];
            }
        } else {
            from = me;
        }
    }
    if (left < 0)
        left = route_len(r, n, me);

    /* progress along the route (with classic it is only written in the log) */
    int stall = 0;
    if (chk) {
        car[s].t_chk = t;
        if (car[s].have_pos && hypw(me.x - car[s].px, me.z - car[s].pz) > 2500) {
            /* moved that far in half a second: the rescue (back to the last checkpoint): its progress starts again,
               not a stall for as long as it takes to get back to where it was */
            car[s].t_best = 0;
            car[s].calm_until = 0;
            car[s].path_n = 0;
            if (ailog)
                LOG(LOG_ALWAYS, "aidriver: car %d was moved %.0f units (a rescue): progress starts again", s,
                    hypw(me.x - car[s].px, me.z - car[s].pz));
        }
        if (!car[s].climb)
            car[s].climb = 0.5f;
        if (mine && car[s].have_pos) {
            /* what it got up in that half second without losing speed (not a run at a short ramp, that bleeds its
               speed away): it climbs at least that */
            double d = hypw(me.x - car[s].px, me.z - car[s].pz), g = d > 250 ? (me.y - car[s].py) / d : 0;
            if (g > car[s].climb && g < 1.6 && speed >= 0.9 * car[s].pspeed) {
                car[s].climb += (float)(0.3 * (g - car[s].climb));
                if (ailog)
                    LOG(LOG_ALWAYS, "aidriver: car %d got up a grade of %.2f: it climbs %.2f", s, g, car[s].climb);
            }
        }
        if (mine && tvalid && car[s].thr_prev == 127 && car[s].brk_prev == 0 && car[s].vtop > 10 && speed > 3) {
            /* flat out on the flat (the ground a cell on the way it faces about level): what this surface lets it do */
            int cx = cell_of(me.x), cz = cell_of(me.z), ax = cell_of(me.x - sin(yaw) * 256), az = cell_of(me.z - cos(yaw) * 256);
            if (abs((int)th[az << 8 | ax] - (int)th[cz << 8 | cx]) * 16.0 / 256 < 0.08)
                if (surf_learning)
                    surf_learn(ts[cz << 8 | cx], speed / car[s].vtop, t);
        }
        car[s].px = me.x, car[s].pz = me.z, car[s].py = me.y, car[s].pspeed = speed, car[s].have_pos = 1;
        stall = track(s, t, goal, left);
        if (stall && !nostall && tvalid) {
            /* stuck: the steepest climb on its way just ahead is more than it gets up (if there is one) */
            double gmax = 0;
            V3 q = from;
            for (double at = 128; at <= 700; at += 128) {
                V3 p2 = along(r, n, from, at);
                double dd = hypot(p2.x - q.x, p2.z - q.z);
                if (dd < 50)
                    break;
                double g = (th[cell_of(p2.z) << 8 | cell_of(p2.x)] - th[cell_of(q.z) << 8 | cell_of(q.x)]) * 16.0 / dd;
                if (g > gmax)
                    gmax = g;
                q = p2;
            }
            if (gmax > 0.2 && gmax < car[s].climb + 0.1) {
                car[s].climb = (float)fmax(0.2, gmax * 0.85);
                if (ailog)
                    LOG(LOG_ALWAYS, "aidriver: car %d could not get up a grade of %.2f: it climbs %.2f", s, gmax,
                        car[s].climb);
            }
        }
        if (stall && !nostall) {
            car[s].calm_until = t + CALM_MS;
            car[s].path_n = 0;              /* (and its way planned again from where it is) */
            if (++car[s].stall_row >= 2) {
                /* twice now with no progress at all (in a pit, at the foot of a slope it can't get up): for 25 s
                   its way keeps off anything steeper than it can climb, the long way round if need be (handing it
                   to the game's AI instead did nothing: that sat in the same pit and never rescued it) */
                car[s].escape_until = t + 25000;
                car[s].stall_row = 0;
                if (ailog)
                    LOG(LOG_ALWAYS, "aidriver: car %d stuck: looking for a way out it can climb (25 s)", s);
            }
        }
    }
    int calm = on && !nostall && t < car[s].calm_until;

    /* where to aim: further on the faster it goes (speed is in units a step, 60 steps a second) */
    /* (on its own planned way further: it steers back onto the way gently, not at a point just ahead of it) */
    double look = (calm ? 150 + 10 * speed : rt != 'G' ? 500 + 50 * speed : 350 + 22 * speed) * k_look;
    /* (on past the gate too when the way goes through it about straight: no aiming at the gate itself) */
    V3 aim = along(r, nA > 0 && gbend > 0.25 ? nA : n, from, look);
    if (nA > 0 && nA < n && left < 0.4 * look) {
        /* the gate is nearer than it looks ahead: it aims between the gate and the way on past it, so it lines up for
           what comes next without cutting the gate */
        V3 g = r[nA - 1], past = along(r, n, from, look);
        aim.x = g.x + 0.15 * (past.x - g.x);       /* (little: more and it cuts across the inside post) */
        aim.z = g.z + 0.15 * (past.z - g.z);
    }
    if (rt != 'G' && !calm) {
        /* the planned way is a line through the cells, not the only way: it keeps its own line beside it (as far off
           as it is, up to 500 units) where the ground to there is about as good as along the way itself, and comes
           back towards the way only as far as it has to (a slope, a drop, slower ground: not over a cliff's edge) */
        double ox = me.x - from.x, oz = me.z - from.z, ol = hypot(ox, oz);
        if (ol > 500)
            ox *= 500 / ol, oz *= 500 / ol;
        /* none of it at the gate: it goes back onto the way over the last 1800 units (kept to the gate, it went
           through 400 to 550 off the middle, and the posts are 640 off it) */
        double fade = nA > 0 ? fmin(1, fmax(0, (left - 300) / 1500)) : 1;
        ox *= fade, oz *= fade;
        if (ol > 30) {
            set_class(kcl);
            double w0, wc, base = line_cost(from, aim, &w0);
            static const double fr[4] = {1.0, 0.65, 0.35, 0.0};
            double f = 0;
            for (int k = 0; k < 3; k++) {
                V3 cand = {aim.x + ox * fr[k], aim.y, aim.z + oz * fr[k]};
                double cc = line_cost(me, cand, &wc);
                if (cc <= base * 1.25 + 1e-4 && wc <= fmax(2.0, w0 * 1.2)) {
                    f = fr[k];
                    break;
                }
            }
            /* eased (over half a second or so), so that its aim does not jump sideways as the ground's check
               changes its mind: a jump of 500 units sideways at 600 ahead was a turn of the wheel to full lock */
            double dt = t - car[s].t_prev;
            double a = dt > 0 && dt < 200 ? dt / 500.0 : 1;
            if (f < car[s].off_f)
                a *= 2;                     /* (back towards the way quicker than away from it) */
            car[s].off_f += (float)((f - car[s].off_f) * fmin(1, a));
            aim.x += ox * car[s].off_f;
            aim.z += oz * car[s].off_f;
        }
    }
    car[s].t_prev = t;

    /* the others ahead on its line */
    double fwdx = -sin(yaw), fwdz = -cos(yaw), slow_to = 1e9;
    int cars = (int)R32(PART_COUNT);
    for (int o = 0; o < cars && o < MAX_CARS; o++) {
        uint32_t oo = o == s ? 0 : R32(part(o) + 0xb8);
        if (!oo)
            continue;
        double dx = wrapd(fx(oo + 0x30) - me.x), dz = wrapd(fx(oo + 0x38) - me.z);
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

    /* the gate's posts: if the line to the aim point passes within 200 units of one (gates differ in width:
       Hawaii's are 768 or 1280 wide), the aim moves away from it, more the nearer the post is */
    if (on && rt != 'G') {
        double post[2][2];
        if (gate_posts(tgt, post)) {
            for (int k = 0; k < 2; k++) {
                double px = me.x + wrapd(post[k][0] - me.x), pz = me.z + wrapd(post[k][1] - me.z);
                double ax = aim.x - me.x, az = aim.z - me.z, a2 = ax * ax + az * az;
                if (a2 < 1)
                    continue;
                double u = ((px - me.x) * ax + (pz - me.z) * az) / a2;
                if (u <= 0 || u > 1.2)
                    continue;
                double qx = me.x + u * ax, qz = me.z + u * az, d = hypot(qx - px, qz - pz);
                if (d >= 200)
                    continue;
                double nx, nz;
                if (d > 1)
                    nx = (qx - px) / d, nz = (qz - pz) / d;
                else {                          /* (dead on it: towards the gate's middle) */
                    double gx = me.x + wrapd(fx(tgt) - me.x) - px, gz = me.z + wrapd(fx(tgt + 8) - me.z) - pz, gl = hypot(gx, gz);
                    nx = gl > 1 ? gx / gl : 1, nz = gl > 1 ? gz / gl : 0;
                }
                double push = fmin((200 - d) / fmax(u, 0.25), 400);
                aim.x += nx * push;
                aim.z += nz * push;
            }
        }
    }
    double want = wrap(yaw_of(aim.x - me.x, aim.z - me.z) - yaw);
    /* the game's turn round objects: what it steered beyond aiming at its point */
    double g_aim = wrap(yaw_of(gaim.x - me.x, gaim.z - me.z) - yaw);
    double g_ang = g_steer / 126.0 * maxsteer;
    if (rt == 'G' && abs(g_steer) < 126 && fabs(wrap(g_aim - want)) < 0.35) {
        /* (only while the game aims about where this does: otherwise what it steers is its way to its own point) */
        double avoid = g_ang - g_aim;
        if (fabs(avoid) < 0.7)
            want += avoid;
    }
    double st = want / maxsteer * 126;
    if (rt != 'G') {
        /* on its own planned way: pure pursuit, the arc to the aim point (curvature 2 sin(want) / its distance)
           and the wheels' angle for it (wheelbase about 240 units): a small error a gentle turn, not the wheels
           turned by as much as it is off (that, with the aim point brought nearer by the way, made it weave) */
        double D = hypot(aim.x - me.x, aim.z - me.z);
        if (D < 200)
            D = 200;
        double d = atan(240.0 * 2 * sin(want) / D);
        if (fabs(want) > 0.9)
            d = want > 0 ? maxsteer : -maxsteer;     /* (well off its heading: round, full lock) */
        st = d / maxsteer * 126;
    }
    if (mine) {
        st = 0.6 * st + 0.4 * car[s].steer_prev;    /* (steadier) */
        car[s].steer_prev = (float)st;
    }
    if (st > 126) st = 126;
    if (st < -126) st = -126;

    /* how fast the stretch ahead can be taken */
    /* (not "the fastest it has been seen": that held a car to what it first reached, creeping up 8% a time; it
       takes the road as fast as the turns and the crests ahead let it) */
    double vtop = fmax(car[s].vtop * 1.35, 32.0);
    double stop = (120 + speed * speed * (0.9 - 0.3 * skill)) * k_brake;      /* about what it takes to slow */
    double turn, crest;
    ahead(r, n, from, stop + 300, &turn, &crest);
    double grip = (0.9 + 0.8 * skill) * k_corner;                    /* how hard it dares to corner */
    /* (braking assumed harder and bends taken faster than at first: it braked too early and too gently) */
    double target = fmin(vtop, bend_limit(r, n, from, speed, 0.14 * grip, 0.075 * (1 + 0.3 * skill) / k_brake));
    target /= 1 + 3 * crest * (1.1 - 0.5 * skill);
    if (fabs(want) > 0.9)
        target = fmin(target, vtop * 0.45);             /* facing well off: round first */
    /* the point it aims at near and off its heading (a gate to one side): too fast and it can't
       turn in to it and goes round it. Slower, the nearer it is. */
    double dpt = hypot(aim.x - me.x, aim.z - me.z);
    if (fabs(want) > 0.7 && dpt < 600)
        target = fmin(target, 3.5 + 0.015 * dpt);
    if (calm)
        target = fmin(target, 5.5);
    target = fmin(target, slow_to);
    if (target < 3)
        target = 3;

    int thr, brk;
    if (speed < target) {
        thr = 127;
        brk = 0;
    } else if (speed > target * 1.05 + 0.5) {
        /* late and hard: the braking it plans on is near full */
        thr = 0;
        brk = (int)fmin(127, (speed - target) / fmax(target, 1) * 400 + 70);
    } else {
        thr = 90;
        brk = 0;
    }
    if (mine) {
        W8(ctl, (uint8_t)(int8_t)lrint(st));
        W8(ctl + 1, (uint8_t)thr);
        car[s].thr_prev = thr, car[s].brk_prev = brk;
        W8(ctl + 2, (uint8_t)brk);
    }

    if (ailog && (due || stall)) {
        car[s].last_log = t;
        if (stall)
            LOG(LOG_ALWAYS, "aidriver: car %d STALL #%d: no progress along the route for %.0f s (%s)",
                s, car[s].stalls, STALL_MS / 1000, calm ? "driving slowly and close for a while" : mine ? "stall help off" : "not the new driver's car");
        LOG(LOG_ALWAYS, "aidriver: car %d %s gear %d speed %.1f (top %.1f) skill %.2f pos %.0f %.0f %.0f yaw %.2f "
                        "aim %.0f %.0f (%.0f away) goal %.0f %.0f (%.0f away) tgt 0x%x | plan: target %.1f turn %.2f crest %.2f want %.2f "
                        "| steer %.0f (game %d) thr %d brk %d (game %d/%d) route %d left %.0f calm %d rt %c past %d",
            s, !on ? "classic" : game_drives ? "game" : "new", gear, speed, car[s].vtop, skill, me.x, me.y, me.z, yaw,
            wrapd(aim.x), wrapd(aim.z), dpt, goal.x, goal.z, hypw(goal.x - me.x, goal.z - me.z), (unsigned)tgt,
            target, turn, crest, want, st, g_steer, thr, brk, g_thr, g_brk, n, left, calm, rt, nA > 0 ? n - nA : 0);
    }
    return 1;
}

void aidriver_init(void)
{
    hook_ai_car = ai_hook;
    memset(car, 0, sizeof car);
}
