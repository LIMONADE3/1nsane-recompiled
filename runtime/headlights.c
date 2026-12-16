/* Headlights (Enhanced option "headlights": off | on; DESIGN.md decision 4, "Headlights").

   The game's own: a car's .vht [lights] section has "light" lines (colour, x y z, range,
   intensity, attenuation), three in the shipped cars, on its centre line 6.5, 12.5 and 22.5 m
   ahead. The loader (0x499a3b) makes each a lamp object, a child of the car, and keeps them in the
   physics record (+0x900 how many, +0x908 the objects, +0x928 their intensities). When the race
   runs on a night map (mapvariation "Night") the lamps are lit (their object's flags 0x100; never
   on the day and morning variations) and the frame's object pass (0x4185d0) puts each lit lamp near
   the camera in the light list as a D3D point light with only an ambient colour (2 x intensity /
   255, white), attenuated 1 / (att0 + att2 d^2) out to its range: the cars and objects ahead get
   brighter; the terrain, drawn unlit (its light baked in), gets nothing, so at night the road
   ahead of the cars is as dark as the rest.

   ON: each car whose lamps the game has lit casts a beam from its headlights (below: its .vht's, or
   its body's front), along its heading tilted a
   little down, wider across than up and cut off sharply above: a low beam. It lights every surface
   in front of it per pixel, the terrain too, falling off with the distance to nothing at 45 m (vk.c's
   race views with ray tracing: shaders/resolve.frag pass 6, after the draws, where a ray from the
   surface to the lamp that meets something takes it away, so cars, trees and posts cast shadows in
   it). Many cars' beams crossing add up softly under a ceiling, never to daylight; the renderer
   takes the nearest 6 in view. The game's own lamps stay as they are. Day races cost nothing: no
   lamp is lit there. OFF changes nothing. Off in --test runs unless INSANE_ENHANCED is set. Needs
   the ray tracing the shadows use (the views it lights are those). INSANE_HL_LOG=1 logs each car's
   lamp once. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "runtime.h"
#include "options.h"
#include "image.h"
#include "vk.h"
#include "headlights.h"
#include "funcs.h"

/* ------------------------------------------------------------------ game addresses (GOG build) */
#define CAM_X           0xa4ca90u       /* the camera, 16.16 game units */
#define PLAYER_BLOCKS   0x1c4d988u      /* 0x4d8 a participant: +0 its car's object (+0x98 the physics record) */
#define OBJ_POS         0x30            /* an object: x, y, z (16.16) */
#define OBJ_FLAGS       0x54
#define OBJ_ROT         0xbc            /* 3 x 3 floats: its right, up and back in the world (rows) */
#define LAMP_LIT        0x100           /* a lamp object's flags: lit */
#define PH_POINTS_N     0xc             /* physics record: its points (0x38 bytes, x y z 16.16 from the
                                           object's place) */
#define PH_POINTS       0x1c
#define PH_LAMPS_N      0x900           /* ... its lamps ("light" lines, at most 8) */
#define PH_LAMPS        0x908
#define UNITS_M         66.67f          /* game units in a metre (the world's look) */
#define FADE_NEAR       (80.0f * UNITS_M)   /* a beam fades out from this far from the camera */
#define FADE_FAR        (150.0f * UNITS_M)

static int allowed, want, logon;        /* want: 0 off, 1 on, 2 volumetric */

/* the beam's look: how far it reaches, its half-widths (tangents) across and above its axis (below
   it it is three times as deep), its tilt down, its colour (halogen white) and strength: the light
   near it on a surface facing it (1: the surface's own colour), and where that has halved */
static float reach = 45.0f * UNITS_M, spread_x = 0.55f, spread_y = 0.05f, tilt = 0.035f;
static float color[3] = {1.0f, 0.93f, 0.82f}, strength = 8.0f, half = 20.0f * UNITS_M;
/* the beams' light summed on a surface (several cars' crossing) rises softly towards this, never past
   it: cap (1 - e^(-sum / cap)), as an eye or a camera takes a lit road in (1: the surface as bright
   as its own colour, daylight's) */
static float cap = 0.7f;
/* VOLUMETRIC: how much of a beam's light the night air scatters towards the eye, per metre (its
   light being as above: 1 a surface's own colour) */
static float haze = 0.012f;

/* Where a car's headlights are (Ant: "an El Camino with floating lights": the old guess, the front of
   its physics points' box, stands out past many bodies). Two sources, checked against its body:
   - its .vht's [lights] lines (front, rear, brake, reverse: a lamp model at x y z in the car's frame),
     as the loader (0x498ec6 on) keeps them in the physics record: +0x874 how many (at most 32), +0x1414
     each line's record (+8 x y z, 16.16), +0x868 a bit for each lit at night (front and rear). Its
     headlights: those lit at night in the front quarter of its body (z, its heading being -z), the
     lowest of them (within 15% of the body's height of the lowest: a roof bar over headlights left
     out), of those the outermost pair (within 15% of the widest). Used if they are on the body: each
     within 12 units of a vertex of it and none in front of its nose. Many fan cars' lines are another
     car's, copied and never moved (the Dakar's under its cab), or have none in front;
   - else its body: two thirds out to each side of its bulk (5th..95th percentiles: stray bits left
     out), on its front there (its vertices in its front 15%), two fifths up those, on the frontmost of
     them at that height.
   The body: the physics record's body object (+0x4a8, the car's object itself), its model (+0x90),
   its body mesh at the highest detail (+0x34; +0x54 is its shadow's, a box), root (+0x88): +0xd4
   vertices (the .fff's POS count), +0xec x y z floats in the body's own frame. tools/lamp_check.py does the same from the files (for the fan cars whose .vht is plain text)
   and draws them. The flares go either side of the result, the beam from just in front of it. */
#define PH_LAMP_N       0x874
#define PH_LAMP_LIT     0x868
#define PH_LAMP_REC     0x1414
#define PH_BODY         0x4a8
#define MODEL_BODY      0x34
#define BODY_MAX        20000

static float body[BODY_MAX][3];
static int nbody;

/* the body's vertices in the car's frame (obj's), into body[]; their box */
static int body_verts(uint32_t obj, uint32_t ph, float *lo, float *hi)
{
    uint32_t b = R32(ph + PH_BODY), model = b ? R32(b + 0x90) : 0, mesh = model ? R32(model + MODEL_BODY) : 0;
    uint32_t root = mesh ? R32(mesh + 0x88) : 0, n = root ? R32(root + 0xd4) : 0, v = root ? R32(root + 0xec) : 0;
    nbody = 0;
    if (!v || n < 8 || n > BODY_MAX)
        return 0;
    float off[3];
    for (int k = 0; k < 3; k++)
        off[k] = (float)(int32_t)(R32(b + OBJ_POS + 4 * (uint32_t)k) - R32(obj + OBJ_POS + 4 * (uint32_t)k)) / 65536.0f;
    for (int k = 0; k < 3; k++) {
        lo[k] = 1e9f;
        hi[k] = -1e9f;
    }
    for (uint32_t i = 0; i < n; i++) {
        float w[3];
        for (int k = 0; k < 3; k++) {
            w[k] = off[k];
            for (int r = 0; r < 3; r++)
                w[k] += RF32(v + 12 * i + 4 * (uint32_t)r) * RF32(b + OBJ_ROT + 4 * (uint32_t)(3 * r + k));
        }
        for (int r = 0; r < 3; r++) {
            float c = 0;
            for (int k = 0; k < 3; k++)
                c += w[k] * RF32(obj + OBJ_ROT + 4 * (uint32_t)(3 * r + k));
            if (!isfinite(c))
                return nbody = 0;
            body[i][r] = c;
            lo[r] = fminf(lo[r], c);
            hi[r] = fmaxf(hi[r], c);
        }
    }
    nbody = (int)n;
    return 1;
}

static int cmp_f(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static float sorted[BODY_MAX];

/* the q-th fraction of the n values sorted[] (sorted here) */
static float pct(int n, float q)
{
    qsort(sorted, (size_t)n, sizeof *sorted, cmp_f);
    int i = (int)(q * (float)(n - 1) + 0.5f);
    return sorted[i < 0 ? 0 : i >= n ? n - 1 : i];
}

static float near_body(const float *p)
{
    float best = 1e18f;
    for (int i = 0; i < nbody; i++) {
        float dx = body[i][0] - p[0], dy = body[i][1] - p[1], dz = body[i][2] - p[2];
        best = fminf(best, dx * dx + dy * dy + dz * dz);
    }
    return sqrtf(best);
}

static int vht_lamps(uint32_t ph, const float *lo, const float *hi, float *at)
{
    uint32_t n = R32(ph + PH_LAMP_N), lit = R32(ph + PH_LAMP_LIT);
    float p[32][3], wide = -1.0f, cx = 0.5f * (lo[0] + hi[0]), y0 = 1e9f;
    int c[32], nc = 0;
    for (uint32_t i = 0; i < n && i < 32; i++) {
        uint32_t s = R32(ph + PH_LAMP_REC + 4 * i);
        if (!(lit >> i & 1) || !s)
            continue;
        for (int k = 0; k < 3; k++)
            p[i][k] = (float)(int32_t)R32(s + 8 + 4 * (uint32_t)k) / 65536.0f;
        if (p[i][2] > lo[2] + 0.25f * (hi[2] - lo[2]))
            continue;
        c[nc++] = (int)i;
        y0 = fminf(y0, p[i][1]);
    }
    int m0 = 0;
    for (int j = 0; j < nc; j++)            /* (the lowest group) */
        if (p[c[j]][1] <= y0 + 0.15f * (hi[1] - lo[1])) {
            c[m0++] = c[j];
            wide = fmaxf(wide, fabsf(p[c[j]][0] - cx));
        }
    nc = m0;
    if (!nc)
        return 0;
    float sum[3] = {0, 0, 0}, dx = 0, zmin = 1e9f;
    int m = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int j = 0; j < nc; j++) {
            const float *q = p[c[j]];
            if (fabsf(q[0] - cx) < 0.85f * wide)
                continue;
            if (pass) {                 /* (either side of their middle: one lamp alone has both flares) */
                dx += fabsf(q[0] - at[0]);
                continue;
            }
            if (nbody && near_body(q) > 12.0f)      /* (not on its body: another car's lines) */
                return 0;
            for (int k = 0; k < 3; k++)
                sum[k] += q[k];
            zmin = fminf(zmin, q[2]);
            m++;
            at[0] = sum[0] / (float)m;
        }
    if (nbody && zmin < lo[2] - 3.0f)       /* (in front of its nose) */
        return 0;
    at[1] = sum[1] / (float)m;
    at[2] = zmin - 2.0f;
    at[3] = dx / (float)m;
    return 1;
}

static int body_lamps(float *at)
{
    int n = nbody;
    if (n < 8)
        return 0;
    for (int i = 0; i < n; i++) sorted[i] = body[i][0];
    float cx = 0.5f * (pct(n, 0.05f) + pct(n, 0.95f));
    for (int i = 0; i < n; i++) sorted[i] = fabsf(body[i][0] - cx);
    float hw = pct(n, 0.95f), lx = 0.65f * hw;
    for (int i = 0; i < n; i++) sorted[i] = body[i][2];
    float zlo = pct(n, 0.02f), zhi = pct(n, 0.98f);
    for (int i = 0; i < n; i++) sorted[i] = body[i][1];
    float band = 0.12f * (pct(n, 0.95f) - pct(n, 0.05f));
    static const float wx[3] = {0.35f, 0.7f, 1e9f};
    int nf = 0, w = 0;
    for (; w < 3; w++) {
        nf = 0;
        for (int i = 0; i < n; i++)
            if (body[i][2] < zlo + 0.15f * (zhi - zlo) && fabsf(fabsf(body[i][0] - cx) - lx) < wx[w] * hw)
                sorted[nf++] = body[i][1];
        if (nf >= 4)
            break;
    }
    if (!nf)
        return 0;
    if (w > 2)
        w = 2;
    float ly = pct(nf, 0.4f), z = 1e9f, zany = 1e9f;
    for (int i = 0; i < n; i++)
        if (body[i][2] < zlo + 0.15f * (zhi - zlo) && fabsf(fabsf(body[i][0] - cx) - lx) < wx[w] * hw) {
            zany = fminf(zany, body[i][2]);
            if (fabsf(body[i][1] - ly) < band)
                z = fminf(z, body[i][2]);
        }
    at[0] = cx;
    at[1] = ly;
    at[2] = (z < 1e8f ? z : zany) - 2.0f;
    at[3] = lx;
    return 1;
}

/* For the car view (enhanced.c, tests: INSANE_CARVIEW_DATA, issue #2): car `obj`'s body, lamp lines and what
   HEADLIGHTS makes of them, in its own frame (game units; x right, y up, -z its heading) as JSON into f:
   "box" its body's, "body" its vertices (every k-th, to about 4000), "lamps" every lamp line (x y z, lit at
   night, front quarter), "pick" the source ("vht", "shape" or "none") and the result (x y z of their middle,
   either side). 0 if it has no body yet. */
int headlights_describe(uint32_t obj, FILE *f)
{
    uint32_t ph = obj ? R32(obj + 0x98) : 0;
    float lo[3], hi[3], at[4];
    if (!ph)
        return 0;
    if (!body_verts(obj, ph, lo, hi)) {         /* (no body: its lamp lines alone) */
        uint32_t n = R32(ph + PH_LAMP_N), lit = R32(ph + PH_LAMP_LIT);
        fprintf(f, "{\"nobody\": true, \"lamps\": [");
        for (uint32_t i = 0; i < n && i < 32; i++) {
            uint32_t s = R32(ph + PH_LAMP_REC + 4 * i);
            if (!s) continue;
            fprintf(f, "%s[%.1f, %.1f, %.1f, %d]", i ? ", " : "", (int32_t)R32(s + 8) / 65536.0f, (int32_t)R32(s + 12) / 65536.0f,
                    (int32_t)R32(s + 16) / 65536.0f, (int)(lit >> i & 1));
        }
        fprintf(f, "]}\n");
        return 1;
    }
    const char *src = vht_lamps(ph, lo, hi, at) ? "vht" : body_lamps(at) ? "shape" : "none";
    fprintf(f, "{\"box\": [[%.1f, %.1f, %.1f], [%.1f, %.1f, %.1f]],\n \"pick\": {\"source\": \"%s\"", lo[0], lo[1], lo[2],
            hi[0], hi[1], hi[2], src);
    if (strcmp(src, "none"))
        fprintf(f, ", \"middle\": [%.1f, %.1f, %.1f], \"either_side\": %.1f", at[0], at[1], at[2], at[3]);
    fprintf(f, "},\n \"lamps\": [");
    uint32_t n = R32(ph + PH_LAMP_N), lit = R32(ph + PH_LAMP_LIT);
    int first = 1;
    for (uint32_t i = 0; i < n && i < 32; i++) {
        uint32_t s = R32(ph + PH_LAMP_REC + 4 * i);
        if (!s) continue;
        float p[3];
        for (int k = 0; k < 3; k++) p[k] = (float)(int32_t)R32(s + 8 + 4 * (uint32_t)k) / 65536.0f;
        uint32_t fr = R32(ph + 0x864) >> i & 1, br = R32(ph + 0x86c) >> i & 1, rv = R32(ph + 0x870) >> i & 1;
        fprintf(f, "%s{\"at\": [%.1f, %.1f, %.1f], \"night\": %d, \"kind\": \"%s\"}", first ? "" : ", ", p[0], p[1], p[2],
                (int)(lit >> i & 1), fr ? "front" : br ? "brake" : rv ? "reverse" : (lit >> i & 1) ? "rear" : "other");
        first = 0;
    }
    fprintf(f, "],\n \"body\": [");
    int step = nbody / 4000 + 1;
    for (int i = 0; i < nbody; i += step)
        fprintf(f, "%s[%.1f, %.1f, %.1f]", i ? ", " : "", body[i][0], body[i][1], body[i][2]);
    fprintf(f, "]}\n");
    return 1;
}

/* a car's nose: where its lamp sits in its own frame, game units (worked out once a physics record) */
static struct { uint32_t ph, npts; char name[20]; float at[4]; } noses[16];   /* at[3]: its lamps either side of it */

/* The lamp table (issue #2): each car's headlights by its file name, checked by hand against the car as the
   game draws it (tools/dev/carview.sh, lamp_sheets.py; reviewed by GPT-6.3 Astra, checked by Claude):
   assets/lamps.txt, then the user folder's lamps.txt (its lines win), "car x y z either_side" (game units in
   the car's own frame: x across, y up, z along, its front -z; x y z the pair's middle at its front surface).
   Used ahead of the .vht's lines and the body's shape. */
#include "lamps_txt.h"
static struct { char name[20]; float at[4]; } table[512];
static int ntable;

static void table_parse(const char *text)
{
    for (const char *p = text; *p; ) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[160], name[20];
        float a[4];
        snprintf(line, sizeof line, "%.*s", (int)(n < sizeof line ? n : sizeof line - 1), p);
        if (line[0] != '#' && sscanf(line, "%19s %f %f %f %f", name, &a[0], &a[1], &a[2], &a[3]) == 5) {
            int i = 0;
            while (i < ntable && strcasecmp(table[i].name, name)) i++;
            if (i < 512) {
                snprintf(table[i].name, sizeof table[i].name, "%s", name);
                memcpy(table[i].at, a, sizeof a);
                if (i == ntable) ntable++;
            }
        }
        p += n + (e != NULL);
    }
}

/* The tail lamps (taillights review): the game's own red glows sit where a car's .vht [lights] put its tail
   and brake lamps, wrong on many fan cars (the Dodge Charger's on its trunk lid). assets/taillights.txt, then the
   user folder's taillights.txt: "car dx dy dz dx dy dz", the shift of its tail and brake lamps on its right
   (+x) side and on its left, game units in the car's frame (tools/dev/tail_table.py: the reviewed taillights'
   place less where its tail lamps were). Applied as the car loads: the loader (0x498ec6 on) puts each [lights]
   line's x y z in its link (+8) and calls 0x4940d0(record, that place, its offset's slot, a, b, c) to tie it to
   three physics points; the place moved first, the game ties and draws it there. Its kind is known by then
   [verified: decompile]: +0x864 front, +0x868 lit at night (front and tail), +0x86c brake, +0x870 reversing,
   a bit each by the line's number, +0x874 (counted after the call). Lamps within 4 units of the middle (a high
   brake light) stay. With HEADLIGHTS on (Enhanced). */
#include "taillights_txt.h"
static struct { char name[20]; float d[6]; int glow; } tails[512];
static int ntails;

static void tails_parse(const char *text)
{
    for (const char *p = text; *p; ) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[200], name[20];
        float d[6];
        snprintf(line, sizeof line, "%.*s", (int)(n < sizeof line ? n : sizeof line - 1), p);
        char flag[16] = "";
        if (line[0] != '#' && sscanf(line, "%19s %f %f %f %f %f %f %15s", name, &d[0], &d[1], &d[2], &d[3], &d[4], &d[5], flag) >= 7) {
            int i = 0;
            while (i < ntails && strcasecmp(tails[i].name, name)) i++;
            if (i < 512) {
                snprintf(tails[i].name, sizeof tails[i].name, "%s", name);
                memcpy(tails[i].d, d, sizeof d);
                tails[i].glow = !strcasecmp(flag, "glow");
                if (i == ntails) ntails++;
            }
        }
        p += n + (e != NULL);
    }
}

/* A tail glow for a car that has none (Ant: "add taillights to those 3 cars"): the glow is the lamp line's own
   model, loaded just before the tie (0x449840(path, size, 0, 1) into its object, +0x880 by the line's number:
   +0x90 the model, +0xec and +0xf0 its radius, +0xe0..+0xe8 its centre [verified: decompile 0x498ec6 on]).
   Some fan cars name a model they don't ship (Spy Hunter's rlight.gem: none, no glow), "null" (the Eclipse),
   or a plain lens with no glow (the Chevelle: "glow" in the table). Their tail and brake lamps get the stock
   Baja's rear glow instead, at size 1. */
static void tail_glow(CPU *c, uint32_t ph, uint32_t i, int force, const char *car)
{
    uint32_t obj = R32(ph + 0x880 + 4 * i);
    if (!obj || (R32(obj + 0x90) && !force))
        return;
    static uint32_t path;
    if (!path) {
        path = galloc(64);
        gstrncpy(path, "data\\vehicles\\baja\\backlen.gem", 64);
    }
    uint32_t one = R32(0x4cf958);                   /* (the loader's size: the line's, 1 here, times this) */
    uint32_t model = guest_call(c, 0x449840, 4, path, one, 0, 1);
    if (!model)
        return;
    W32(obj + 0x90, model);
    float r = (float)(int32_t)R32(model + 4) / 65536.0f;
    uint32_t u;
    memcpy(&u, &r, 4);
    W32(obj + 0xf0, u);
    W32(obj + 0xec, R32(model + 4));
    for (uint32_t k = 0; k < 3; k++)
        W32(obj + 0xe0 + 4 * k, R32(model + 8 + 4 * k));
    if (logon)
        LOG(LOG_ALWAYS, "headlights: %s: tail lamp %u given the Baja's glow", car, i);
}

void headlights_attach(CPU *c, uint32_t ph, uint32_t pos, uint32_t off, const char *car)
{
    if (!allowed || !want || !car)
        return;
    uint32_t i = R32(ph + PH_LAMP_N);
    if (i >= 32 || off != ph + 0x1614 + 12 * i || !R32(ph + PH_LAMP_REC + 4 * i) || R32(ph + PH_LAMP_REC + 4 * i) + 8 != pos)
        return;
    uint32_t front = R32(ph + 0x864) >> i & 1, night = R32(ph + 0x868) >> i & 1, brake = R32(ph + 0x86c) >> i & 1;
    if (front || !(night || brake))
        return;
    const float *d = NULL;
    for (int k = 0; k < ntails && !d; k++)
        if (!strcasecmp(tails[k].name, car))
            d = tails[k].d;
    int glow = 0;
    for (int k = 0; k < ntails; k++)
        if (!strcasecmp(tails[k].name, car))
            glow = tails[k].glow;
    if (d)
        tail_glow(c, ph, i, glow, car);
    if (!d)
        return;
    float x = (float)(int32_t)R32(pos) / 65536.0f;
    if (fabsf(x) < 4.0f)
        return;
    const float *s = x > 0 ? d : d + 3;
    for (uint32_t k = 0; k < 3; k++)
        W32(pos + 4 * k, (uint32_t)((int32_t)R32(pos + 4 * k) + (int32_t)(s[k] * 65536.0f)));
    if (logon)
        LOG(LOG_ALWAYS, "headlights: %s: tail lamp %u moved by %.0f %.0f %.0f", car, i, s[0], s[1], s[2]);
}

static const float *table_find(const char *name)
{
    for (int i = 0; i < ntable; i++)
        if (!strcasecmp(table[i].name, name))
            return table[i].at;
    return NULL;
}

static const float *nose(uint32_t obj, uint32_t ph, int car)
{
    uint32_t n = R32(ph + PH_POINTS_N), pts = R32(ph + PH_POINTS);
    char name[20];              /* (its car's file name: the participant's, +0x60) */
    for (uint32_t i = 0; i < sizeof name; i++)
        name[i] = (char)R8(PLAYER_BLOCKS - 0xb8u + 0x60u + 0x4d8u * (uint32_t)car + i);
    name[sizeof name - 1] = 0;
    int slot = -1;
    for (int i = 0; i < 16; i++)
        if (noses[i].ph == ph && noses[i].npts == n && !strcmp(noses[i].name, name))
            return noses[i].at;
    for (int i = 0; i < 16 && slot < 0; i++)
        if (noses[i].ph == ph || !noses[i].ph)
            slot = i;
    if (slot < 0)
        slot = car & 15;
    memcpy(noses[slot].name, name, sizeof name);
    const float *t = table_find(name);
    if (t) {
        noses[slot].ph = ph;
        noses[slot].npts = n;
        memcpy(noses[slot].at, t, sizeof noses[slot].at);
        if (logon)
            LOG(LOG_ALWAYS, "headlights: car %d (%s): lamps from the lamp table: at %.0f %.0f %.0f, either side %.0f", car, name,
                t[0], t[1], t[2], t[3]);
        return noses[slot].at;
    }
    /* (the points are kept in the world: into the car's frame by its rows) */
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (uint32_t i = 0; pts && i < n && i < 256; i++) {
        float w[3];
        for (int k = 0; k < 3; k++)
            w[k] = (float)(int32_t)(R32(pts + 0x38 * i + 4 * (uint32_t)k) - R32(obj + OBJ_POS + 4 * (uint32_t)k)) / 65536.0f;
        for (int r = 0; r < 3; r++) {
            float v = 0;
            for (int k = 0; k < 3; k++)
                v += w[k] * RF32(obj + OBJ_ROT + 4 * (uint32_t)(3 * r + k));
            lo[r] = fminf(lo[r], v);
            hi[r] = fmaxf(hi[r], v);
        }
    }
    if (!pts || !n)
        for (int k = 0; k < 3; k++)
            lo[k] = hi[k] = 0;
    /* the front (its heading is -z), a little out from it, two fifths up its height */
    float y = lo[1] + 0.4f * (hi[1] - lo[1]);
    noses[slot].ph = ph;
    noses[slot].npts = n;
    noses[slot].at[0] = 0.5f * (lo[0] + hi[0]);
    noses[slot].at[1] = y;
    noses[slot].at[2] = lo[2] - 8.0f;
    noses[slot].at[3] = 0.62f * 0.5f * (hi[0] - lo[0]);   /* (its two lamps, near its front corners) */
    if (logon)
        LOG(LOG_ALWAYS, "headlights: car %d: %u points, x %.0f..%.0f y %.0f..%.0f z %.0f..%.0f: its lamp at %.0f %.0f %.0f",
            car, n, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], noses[slot].at[0], noses[slot].at[1], noses[slot].at[2]);
    /* its own lamps if they are on its body, else on its body as its shape says (above) */
    float lamp[4], blo[3], bhi[3];
    const char *src = "its physics points' box (no body)";
    if (body_verts(obj, ph, blo, bhi)) {
        if (vht_lamps(ph, blo, bhi, lamp))
            src = "its .vht's lamps";
        else if (body_lamps(lamp))
            src = "its body's shape";
        else
            src = NULL;
        if (src)
            memcpy(noses[slot].at, lamp, sizeof lamp);
        else
            src = "its physics points' box (body unsure)";
    } else if (vht_lamps(ph, lo, hi, lamp)) {
        memcpy(noses[slot].at, lamp, sizeof lamp);
        src = "its .vht's lamps (no body to check them on)";
    }
    if (logon)
        LOG(LOG_ALWAYS, "headlights: car %d (%s): lamps from %s: at %.0f %.0f %.0f, either side %.0f (body %d vertices)",
            car, name, src, noses[slot].at[0], noses[slot].at[1], noses[slot].at[2], noses[slot].at[3], nbody);
    return noses[slot].at;
}

/* 0x401580: the terrain's vertex buffers made (a race or the menus start): the cars are new. The
   physics records sit in a fixed table, so the next event's cars have the same records; a car with as
   many points as the last one there got that car's lamps (issue #2: "every time I start a new event the
   lights get this offset") */
static int (*prev_terrain_buffers)(CPU *c);
static int terrain_buffers_hook(CPU *c)
{
    memset(noses, 0, sizeof noses);
    if (logon)
        LOG(LOG_ALWAYS, "headlights: a race or the menus start: each car's lamps worked out again");
    return prev_terrain_buffers ? prev_terrain_buffers(c) : 0;
}

/* car p's lamps are lit (the game's: a night map) */
static int lit(uint32_t ph)
{
    uint32_t n = R32(ph + PH_LAMPS_N);
    for (uint32_t k = 0; k < n && k < 8; k++) {
        uint32_t l = R32(ph + PH_LAMPS + 4 * k);
        if (l && R32(l + OBJ_FLAGS) & LAMP_LIT)
            return 1;
    }
    return 0;
}

static uint32_t car_ph(uint32_t p, uint32_t *obj)
{
    *obj = R32(PLAYER_BLOCKS + 0x4d8u * p);
    return *obj ? R32(*obj + 0x98) : 0;
}

int headlights_on(void)
{
    if (!allowed || !want)
        return 0;
    uint32_t np = R32(GAME_PARTICIPANT_COUNT), obj;
    for (uint32_t p = 0; p < np && p < 16; p++) {
        uint32_t ph = car_ph(p, &obj);
        if (ph && lit(ph))
            return 1;
    }
    return 0;
}

typedef struct {
    VkBeam b;
    float d;
} Cand;

static int cand_cmp(const void *a, const void *b)
{
    float x = ((const Cand *)a)->d, y = ((const Cand *)b)->d;
    return x < y ? -1 : x > y;
}

int headlights_beams(VkBeam *out, int max, float *sum_cap, float *air, float *tint)
{
    *sum_cap = cap;
    *air = want == 2 ? haze : 0.0f;
    for (int k = 0; k < 3; k++)
        tint[k] = color[k] / color[1];
    if (!headlights_on())
        return 0;
    Cand c[16];
    int n = 0;
    uint32_t np = R32(GAME_PARTICIPANT_COUNT), obj;
    int32_t cam[3];
    for (int k = 0; k < 3; k++)
        cam[k] = (int32_t)R32(CAM_X + 4 * (uint32_t)k);
    for (uint32_t p = 0; p < np && p < 16; p++) {
        uint32_t ph = car_ph(p, &obj);
        if (!ph || !lit(ph))
            continue;
        const float *nat = nose(obj, ph, (int)p);
        /* broken lamps (issue #23: beams kept shining off broken headlights): a [lights] line's part,
           damaged past its strength, gets its bit in +0x860 and, if a front one, dims the car's light
           sources by one lamp's share; they go dark only with every lamp broken [verified: decompile 0x4a21a0]
           Here: each side's front lamps lit at night (+0x864 & +0x868) that
           still work; a side with none left loses its flare and the beam moves to the other's lamp; the
           light dimmed by the share broken; none left, no beam. */
        float at[4] = {nat[0], nat[1], nat[2], nat[3]}, share = 1.0f;
        {
            /* (tests: INSANE_HL_BREAK=frame,right|left|all breaks the player's front lamps on that side then,
               as the game's damage does: their +0x860 bits) */
            static const char *tb = (const char *)1;
            if (tb == (const char *)1)
                tb = getenv("INSANE_HL_BREAK");
            if (tb && p == 0 && game_frames >= strtoul(tb, NULL, 10)) {
                const char *w = strchr(tb, ',');
                w = w ? w + 1 : "all";
                for (uint32_t i = 0; i < R32(ph + PH_LAMP_N) && i < 32; i++) {
                    uint32_t rec = R32(ph + PH_LAMP_REC + 4 * i);
                    if (!rec || !(R32(ph + 0x864) >> i & 1))
                        continue;
                    int right = (float)(int32_t)R32(rec + 8) / 65536.0f >= nat[0];
                    if (!strcmp(w, "all") || (!strcmp(w, "right")) == right)
                        W32(ph + 0x860, R32(ph + 0x860) | 1u << i);
                }
            }
            uint32_t fr = R32(ph + 0x864) & R32(ph + 0x868), brk = R32(ph + 0x860), nl = R32(ph + PH_LAMP_N);
            int tot[2] = {0, 0}, ok[2] = {0, 0};
            for (uint32_t i = 0; i < nl && i < 32; i++) {
                uint32_t rec = R32(ph + PH_LAMP_REC + 4 * i);
                if (!(fr >> i & 1) || !rec)
                    continue;
                int side = (float)(int32_t)R32(rec + 8) / 65536.0f >= nat[0] ? 0 : 1;     /* (0: its +x side) */
                tot[side]++;
                ok[side] += !(brk >> i & 1);
            }
            if (tot[0] + tot[1]) {
                if (!ok[0] && !ok[1])
                    continue;
                share = (float)(ok[0] + ok[1]) / (float)(tot[0] + tot[1]);
                if (tot[0] && tot[1] && (!ok[0] || !ok[1])) {
                    at[0] += ok[0] ? nat[3] : -nat[3];
                    at[3] = 0;
                }
            }
        }
        float rot[3][3];
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++)
                rot[r][k] = RF32(obj + OBJ_ROT + 4 * (uint32_t)(3 * r + k));
        Cand *q = &c[n];
        float d2 = 0;
        for (int k = 0; k < 3; k++) {
            float w = 0;
            for (int r = 0; r < 3; r++)
                w += at[r] * rot[r][k];
            q->b.pos[k] = (float)((int32_t)((uint32_t)R32(obj + OBJ_POS + 4 * (uint32_t)k) - (uint32_t)cam[k])) / 65536.0f + w;
            d2 += q->b.pos[k] * q->b.pos[k];
            q->b.up[k] = rot[1][k];
            q->b.dir[k] = -rot[2][k] - tilt * rot[1][k];
        }
        float l = sqrtf(q->b.dir[0] * q->b.dir[0] + q->b.dir[1] * q->b.dir[1] + q->b.dir[2] * q->b.dir[2]);
        if (l <= 0 || !isfinite(l))
            continue;
        for (int k = 0; k < 3; k++)
            q->b.dir[k] /= l;
        /* far from the camera faded out (80 to 150 m; a pool that far is small and fogged), so a car
           leaving the nearest few the renderer takes goes without a jump */
        q->d = sqrtf(d2);
        float fade = 1.0f - fminf(fmaxf((q->d - FADE_NEAR) / (FADE_FAR - FADE_NEAR), 0.0f), 1.0f);
        if (fade <= 0)
            continue;
        q->b.range = reach;
        q->b.spread[0] = spread_x;
        q->b.spread[1] = spread_y;
        for (int k = 0; k < 3; k++)
            q->b.color[k] = color[k] * strength * fade * share;
        q->b.half = half;
        q->b.lamp_dx = at[3];
        q->b.fade = fade;
        n++;
    }
    qsort(c, (size_t)n, sizeof *c, cand_cmp);     /* the nearest the camera first */
    if (n > max)
        n = max;
    for (int i = 0; i < n; i++)
        out[i] = c[i].b;
    return n;
}

/* ------------------------------------------------------------------ options */
static void parse(void)
{
    const char *v = option_str("headlights", "off");
    want = !strcasecmp(v, "on") ? 1 : !strcasecmp(v, "volumetric") ? 2 : 0;
    if (!want && strcasecmp(v, "off"))
        LOG(LOG_ALWAYS, "options: headlights \"%s\" is not off, on or volumetric", v);
}

void headlights_init(void)
{
    logon = getenv("INSANE_HL_LOG") != NULL;
    allowed = !deterministic || getenv("INSANE_ENHANCED");
    if (!allowed)
        return;
    table_parse(lamps_txt);
    tails_parse(taillights_txt);
    {
        char tp[1300];
        snprintf(tp, sizeof tp, "%s/taillights.txt", user_dir);
        FILE *tf = fopen(tp, "rb");
        if (tf) {
            static char text[65536];
            size_t got = fread(text, 1, sizeof text - 1, tf);
            text[got] = 0;
            fclose(tf);
            tails_parse(text);
        }
    }
    char path[1300];
    snprintf(path, sizeof path, "%s/lamps.txt", user_dir);
    FILE *uf = fopen(path, "rb");
    if (uf) {
        static char text[65536];
        size_t got = fread(text, 1, sizeof text - 1, uf);
        text[got] = 0;
        fclose(uf);
        table_parse(text);
    }
    if (logon)
        LOG(LOG_ALWAYS, "headlights: the lamp table: %d cars%s", ntable, uf ? " (with the user folder's lamps.txt)" : "");
    prev_terrain_buffers = hook_terrain_buffers;
    hook_terrain_buffers = terrain_buffers_hook;
    const char *e;
    if ((e = getenv("INSANE_HL_STRENGTH")) && atof(e) > 0)
        strength = (float)atof(e);
    if ((e = getenv("INSANE_HL_REACH")) && atof(e) > 0)
        reach = (float)atof(e) * UNITS_M;
    if ((e = getenv("INSANE_HL_HALF")) && atof(e) > 0)
        half = (float)atof(e) * UNITS_M;
    if ((e = getenv("INSANE_HL_CAP")) && atof(e) > 0)
        cap = (float)atof(e);
    if ((e = getenv("INSANE_HL_HAZE")) && atof(e) >= 0)
        haze = (float)atof(e);
    if ((e = getenv("INSANE_HL_SPREAD")))
        sscanf(e, "%f,%f", &spread_x, &spread_y);
    if ((e = getenv("INSANE_HL_TILT")))
        tilt = (float)atof(e);
    parse();
}

void headlights_options(void)
{
    if (allowed)
        parse();
}
