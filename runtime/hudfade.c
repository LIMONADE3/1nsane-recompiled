/* HUD and menu pace on fast screens.

   The race HUD's checkpoint panel (the box the arrow sits on) flashes white and fades back by a
   fixed step each drawn frame (0x44d340(colour, target, step), step 0x20); when the arrow points at
   a car its target moves every frame and the flashing never stops, so at 144 fps it flickered 2.4
   times faster than at 60. With hud_fps = N (30 by default) the fade steps N times a second, each
   step what 60 fps frames would have done in that time: the panel flashes at the 60 fps pace,
   updated N times a second. hud_fps = 0: one step a drawn frame, as the original.

   The menus run one step a drawn frame too (their animations and the highlight's pace), their
   state in memory the game allocates; outside a race the frame rate is held to menu_fps (60;
   0 leaves it to frame_limit). In a race: 0x1c54d04 is the game's race mode, 0x1554548 the network
   race's own flag. */
#include <stdint.h>
#include <stdlib.h>
#include <strings.h>
#include "runtime.h"
#include "funcs.h"
#include "options.h"

#define PANEL_COLOUR 0x1b84ce4u

static int hud_fps = -1, menu_fps = -1;

static void read_options(void)
{
    hud_fps = atoi(option_str("hud_fps", "30"));
    if (hud_fps > 0 && hud_fps < 10)
        hud_fps = 10;
    menu_fps = atoi(option_str("menu_fps", "60"));
}

/* INSANE_HUD_FADE_LOG=1: once a second, the panel fade's calls, the steps let through and their
   size, the colour and the flash count */
static void fade_log(int stepped, uint32_t step)
{
    static int on = -1;
    static unsigned calls, steps, last_step;
    static double since;
    if (on < 0)
        on = getenv("INSANE_HUD_FADE_LOG") && atoi(getenv("INSANE_HUD_FADE_LOG"));
    if (!on)
        return;
    calls++;
    if (stepped) {
        steps++;
        last_step = step;
    }
    double t = now_ms();
    if (since <= 0)
        since = t;
    if (t - since >= 1000) {
        LOG(LOG_ALWAYS, "hudfade: %u calls, %u steps (last 0x%x) in %.0f ms; hud_fps %d, colour %08x, flashes left %u",
            calls, steps, last_step, t - since, hud_fps, R32(PANEL_COLOUR), R32(0x1b84d6cu));
        calls = steps = 0;
        since = t;
    }
}

static int fade_hook(CPU *c)
{
    static double tick;                 /* the time of the last step */
    if (R32(c->esp + 4) != PANEL_COLOUR)
        return 0;
    if (hud_fps < 0)
        read_options();
    if (hud_fps <= 0) {
        fade_log(1, R32(c->esp + 12));
        return 0;
    }
    if (hud_fps <= 0)
        return 0;
    double t = now_ms(), period = 1000.0 / hud_fps;
    if (tick <= 0 || t - tick > 250) {  /* the first, or after a pause: one step now */
        tick = t;
        W32(c->esp + 12, (uint32_t)(R32(c->esp + 12) * 60.0 / hud_fps + 0.5));
        fade_log(1, R32(c->esp + 12));
        return 0;
    }
    int n = (int)((t - tick) / period);
    if (n <= 0) {                       /* not yet: the colour stays as it is this frame */
        fade_log(0, 0);
        c->ret = R32(c->esp);           /* return at once (cdecl: the caller takes its arguments) */
        c->esp += 4;
        return 1;
    }
    tick += n * period;
    W32(c->esp + 12, (uint32_t)(R32(c->esp + 12) * 60.0 * n / hud_fps + 0.5));
    fade_log(1, R32(c->esp + 12));
    return 0;
}

/* The panel flashes three times when the arrow's target changes, "changed" being any move of the
   position it points at (0x4615d2: against 0x1bf22b8..c0, the last one): pointing at something that
   moves (the flag on its carrier's car in capture the flag) it changed every frame and the panel
   never stopped flashing. The arrow calls 0x480710 just before that check, the pointer to its
   target's position at esi (the player's participant record, +0x144): when that is the same
   target as the frame before (the same pointer, moved less than 64 units), the last position is
   made the current one, so the panel stays steady; a new target still flashes it.
   hud_flag_flash = on: the original's flashing. */
#define LAST_TARGET 0x1bf22b8u
#define NEAR (64 << 16)
static int arrow_target_hook(CPU *c)
{
    static int on = -1, logon = -1;
    static uint32_t last_ptr;
    static unsigned frames, held, jumps;
    static int32_t most;
    static double since;
    if (on < 0) {
        on = strcasecmp(option_str("hud_flag_flash", "off"), "on") == 0;
        logon = getenv("INSANE_HUD_FADE_LOG") && atoi(getenv("INSANE_HUD_FADE_LOG"));
    }
    uint32_t t = c->esi;
    if (on || !t)
        return 0;
    int32_t moved = 0;
    for (int a = 0; a < 3; a++) {
        int32_t d = (int32_t)(R32(t + 4u * (uint32_t)a) - R32(LAST_TARGET + 4u * (uint32_t)a));
        d = d < 0 ? -d : d;
        moved = d > moved ? d : moved;
    }
    int same = t == last_ptr && moved < NEAR;
    last_ptr = t;
    if (same)
        for (int a = 0; a < 3; a++)
            W32(LAST_TARGET + 4u * (uint32_t)a, R32(t + 4u * (uint32_t)a));
    if (logon) {
        frames++;
        held += same && moved;
        jumps += !same;
        most = moved > most ? moved : most;
        double now = now_ms();
        if (since <= 0)
            since = now;
        if (now - since >= 1000) {
            LOG(LOG_ALWAYS, "hudfade: arrow target %08x: %u frames, held steady %u, new target %u, most moved %.2f units",
                t, frames, held, jumps, most / 65536.0);
            frames = held = jumps = 0;
            most = 0;
            since = now;
        }
    }
    return 0;
}

void hudfade_init(void)
{
    if (deterministic && !getenv("INSANE_ENHANCED"))
        return;                     /* the game as shipped: --test runs compare it */
    hook_hud_fade = fade_hook;
    hook_arrow_target = arrow_target_hook;
}

double port_frame_limit_ms(double ms)
{
    if (deterministic && !getenv("INSANE_ENHANCED"))
        return ms;
    if (menu_fps < 0)
        read_options();
    if (menu_fps < 10 || R32(0x1c54d04u) || R32(0x1554548u))
        return ms;
    double menu = 1000.0 / menu_fps;
    return ms > menu ? ms : menu;       /* (ms 0: no limit; the slower of the two otherwise) */
}
