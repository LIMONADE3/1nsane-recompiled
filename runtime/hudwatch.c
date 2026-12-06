/* HUD watch (a diagnostic, INSANE_HUD_WATCH=1): which of the game's globals the HUD and menu
   routines change as they draw. The HUD's animations (the checkpoint panel's flash, fades, menus
   sliding) step once per drawn frame, so they run faster at high refresh rates; to step them at a
   fixed rate their counters must be known. Every 4th call of each routine (up to 120), the game's
   globals (0x4c3000 to 0x221f000) are copied before it and compared after; last-run.log gets, per
   routine, the words it changed in at least half the samples, with one sample's before and after.
   Heap memory and the stack are not looked at. Off: nothing is hooked. */
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "funcs.h"

#define LO 0x4c3000u
#define HI 0x221f000u
#define NW ((HI - LO) / 4)
#define EVERY 4
#define SAMPLES 120
#define NR 4

static const char *const names[NR] = {"race_dashboard (0x462c10)", "race_hud (0x463bd0)",
                                      "menu_draw (0x4759b0)", "menu_anim (0x474cc0)"};
static int (*prev[NR])(CPU *c);
static uint32_t *snap;
static uint8_t *cnt[NR];
static unsigned calls[NR], samples[NR];
static int depth;

struct last { uint32_t a, before, after; };
#define NLAST 20000
static struct last *lastv[NR];
static unsigned nlast[NR];

static void report(int r)
{
    unsigned n = samples[r], half = (n + 1) / 2, lines = 0, rare = 0, often = 0;
    LOG(LOG_ALWAYS, "hudwatch: %s: %u samples (call %u, frame %lu)", names[r], n, calls[r], frame_count);
    for (uint32_t w = 0; w < NW; w++) {
        if (!cnt[r][w])
            continue;
        if (cnt[r][w] < half) {
            rare++;
            continue;
        }
        uint32_t e = w;
        while (e + 1 < NW && cnt[r][e + 1] >= half)
            e++;
        often += e - w + 1;
        if (lines < 400) {
            uint32_t a = LO + 4 * w, b = 0, f = 0;
            int seen = 0;
            for (unsigned i = 0; i < nlast[r]; i++)
                if (lastv[r][i].a == a) {
                    b = lastv[r][i].before;
                    f = lastv[r][i].after;
                    seen = 1;
                    break;
                }
            float fb, ff;
            memcpy(&fb, &b, 4);
            memcpy(&ff, &f, 4);
            if (seen)
                LOG(LOG_ALWAYS, "hudwatch:   %08x..%08x (%u words) %u/%u  %08x -> %08x (%d -> %d, %g -> %g)", a,
                    LO + 4 * e + 3, e - w + 1, cnt[r][w], n, b, f, (int32_t)b, (int32_t)f, fb, ff);
            else
                LOG(LOG_ALWAYS, "hudwatch:   %08x..%08x (%u words) %u/%u", a, LO + 4 * e + 3, e - w + 1, cnt[r][w], n);
            lines++;
        }
        w = e;
    }
    LOG(LOG_ALWAYS, "hudwatch: %s: %u words changed often, %u now and then%s", names[r], often, rare,
        lines >= 400 ? " (the list cut at 400 runs)" : "");
}

static int watch(int r, CPU *c, void (*orig)(CPU *))
{
    calls[r]++;
    int take = depth == 0 && samples[r] < SAMPLES && calls[r] % EVERY == 0;
    if (take)
        memcpy(snap, gptr(LO), (size_t)NW * 4);
    depth++;
    if (!(prev[r] && prev[r](c)))
        orig(c);
    depth--;
    if (take) {
        const uint32_t *now = (const uint32_t *)gptr(LO);
        int rec = samples[r] + 1 == 30 || samples[r] + 1 == SAMPLES;
        if (rec)
            nlast[r] = 0;
        for (uint32_t w = 0; w < NW; w++)
            if (now[w] != snap[w]) {
                if (cnt[r][w] < 255)
                    cnt[r][w]++;
                if (rec && nlast[r] < NLAST)
                    lastv[r][nlast[r]++] = (struct last){LO + 4 * w, snap[w], now[w]};
            }
        samples[r]++;
        if (samples[r] == 30 || samples[r] == SAMPLES)
            report(r);
    }
    return 1;
}

static int h0(CPU *c) { return watch(0, c, F_00462c10_orig); }
static int h1(CPU *c) { return watch(1, c, F_00463bd0_orig); }
static int h2(CPU *c) { return watch(2, c, F_004759b0_orig); }
static int h3(CPU *c) { return watch(3, c, F_00474cc0_orig); }

/* last of the hooks' set-up: the ones already there run inside these */
void hudwatch_init(void)
{
    const char *e = getenv("INSANE_HUD_WATCH");
    if (!e || !atoi(e))
        return;
    snap = malloc((size_t)NW * 4);
    for (int r = 0; r < NR; r++) {
        cnt[r] = calloc(NW, 1);
        lastv[r] = malloc(sizeof(struct last) * NLAST);
        if (!cnt[r] || !lastv[r])
            snap = NULL;
    }
    if (!snap) {
        LOG(LOG_ALWAYS, "hudwatch: no memory for the copies");
        return;
    }
    prev[0] = hook_race_dashboard; hook_race_dashboard = h0;
    prev[1] = hook_race_hud;       hook_race_hud = h1;
    prev[2] = hook_menu_draw;      hook_menu_draw = h2;
    prev[3] = hook_menu_anim;      hook_menu_anim = h3;
    LOG(LOG_ALWAYS, "hudwatch: on (every %dth call of the HUD and menu routines, %d samples each)", EVERY, SAMPLES);
}
