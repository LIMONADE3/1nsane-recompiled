/* Names in replays (issue #8: "include player name above the cars, just as in race ... include car's
   name somewhere at the bottom of the screen").

   A race frame (0x4661c0) draws each driver's name over their car with 0x463290 when the game's
   PlayerNamesOn is set (0x4c5f6c, the options' player names), between 0x41fb20(0) and 0x41fb80, after
   the world and before the dashboard; it leaves out the player the view follows (0x1c54d7c). The
   replay's frame (0x466a90) never calls it [verified: decompile of both frames]. In a replay (race
   mode 2) with player names on, we call it at the same point, from the dashboard (0x462c10, which the
   replay frame calls there: 0x41fb20 ... 0x463290 ... 0x41fb80, then the dashboard, as a race does).
   0x1c54d7c is also the replay's CHANGE PLAYER (MV_RPL_PLAYER), so the names go on the other cars and
   follow the choice. The followed car's driver and car ("NAME - CAR") are written at the bottom
   centre, under END OF REPLAY and the save box, after the dashboard.

   The cockpit view (0x1bc71bc) draws no dashboard, so it shows neither, as before. Off in --test runs
   without INSANE_ENHANCED, like the other changes to what is drawn. */
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "funcs.h"
#include "image.h"

#define NAMES_ON        0x4c5f6cu       /* PlayerNamesOn (registry), the race's name labels */
#define FOLLOWED        0x1c54d7cu      /* the player the view follows (MV_RPL_PLAYER in a replay) */
#define PART_COUNT      0x1c4248cu      /* participants in this race */
#define PART_SIZE       0x4d8u
#define PART_NAME       0x34u           /* the driver's name (0x463290 draws it) */
#define PART_CAR        0x54u           /* the car's number in the car list */
#define CAR_SIZE        0x40u           /* car list entry: its name at +0 */
#define F_2D_BEGIN      0x41fb20u
#define F_2D_END        0x41fb80u
#define F_NAME_LABELS   0x463290u
#define F_TEXT_STYLE    0x481300u       /* (colour, width scale, height scale, font) */
#define F_TEXT          0x481380u       /* (x, y, text) */
#define FONT_TABLE      0x4cdf24u       /* the current font's glyph records, 20 bytes per code (width at +8) */
#define FONT_SX         0x4cdf1cu
#define FONT_H          0x1ca5e18u
#define TEXT_SCALE      0x4cdf0cu

static int (*prev_dashboard)(CPU *c);
static uint32_t text;                   /* guest buffer for the line */

static float fl(uint32_t a) { uint32_t u = R32(a); float f; memcpy(&f, &u, 4); return f; }
static uint32_t fu(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static void bottom_line(CPU *c, uint32_t p)
{
    uint32_t rec = GAME_PARTICIPANTS + PART_SIZE * p, car = R32(rec + PART_CAR);
    char line[96];
    if (car < R32(GAME_CAR_COUNT))
        snprintf(line, sizeof line, "%.24s - %.31s", (const char *)gptr(rec + PART_NAME),
                 (const char *)gptr(reloc_cars + car * CAR_SIZE));
    else
        snprintf(line, sizeof line, "%.24s", (const char *)gptr(rec + PART_NAME));
    guest_call(c, F_2D_BEGIN, 1, 0);
    guest_call(c, F_TEXT_STYLE, 4, 0xffffffffu, fu(1.2f), fu(1.6f), 0);
    float w = 0;                        /* the line's width as the game measures it, to centre it */
    uint32_t tab = R32(FONT_TABLE);
    for (const unsigned char *s = (const unsigned char *)line; *s; s++) {
        int32_t gw = (int32_t)R32(tab + 20u * *s + 8);
        if (gw > 0) w += gw * (fl(FONT_SX) / fl(FONT_H)) / 65536.0f;
    }
    gstrncpy(text, line, 96);
    guest_call(c, F_TEXT, 3, fu(-0.5f * w * fl(TEXT_SCALE)), fu(0.88f), text);
    guest_call(c, F_2D_END, 0);
}

static int dashboard_hook(CPU *c)
{
    uint32_t p = R32(FOLLOWED);
    int show = R32(GAME_RACE_MODE) == 2 && R32(NAMES_ON) && p < R32(PART_COUNT) && p < 16;
    if (show) {
        guest_call(c, F_2D_BEGIN, 1, 0);
        guest_call(c, F_NAME_LABELS, 0);
        guest_call(c, F_2D_END, 0);
    }
    if (prev_dashboard)
        prev_dashboard(c);
    else
        F_00462c10_orig(c);
    if (show)
        bottom_line(c, p);
    return 1;
}

/* after widescreen_init (chains its dashboard hook) */
void replaynames_init(void)
{
    if (deterministic && !getenv("INSANE_ENHANCED"))
        return;
    text = galloc(96);
    prev_dashboard = hook_race_dashboard;
    hook_race_dashboard = dashboard_hook;
}
