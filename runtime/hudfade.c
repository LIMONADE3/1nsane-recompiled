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

void hudfade_init(void)
{
    hook_hud_fade = fade_hook;
}

double port_frame_limit_ms(double ms)
{
    if (menu_fps < 0)
        read_options();
    if (menu_fps < 10 || R32(0x1c54d04u) || R32(0x1554548u))
        return ms;
    double menu = 1000.0 / menu_fps;
    return ms > menu ? ms : menu;       /* (ms 0: no limit; the slower of the two otherwise) */
}
