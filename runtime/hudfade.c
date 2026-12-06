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
   position it points at (0x4615d2: against 0x1bf22b8..c0, the last one): pointing at the flag
   carrier's car in capture the flag, it moved every frame and the panel never stopped flashing.
   The arrow calls 0x480710 just before that check, its target's position at esi: when that is the
   flag carrier's car, the last position is made the current one, so the panel stays steady.
   hud_flag_flash = on: the original's flashing. */
#define FLAG_HOLDER 0x4c7f30u
#define LAST_TARGET 0x1bf22b8u
static int arrow_target_hook(CPU *c)
{
    static int on = -1;
    if (on < 0)
        on = strcasecmp(option_str("hud_flag_flash", "off"), "on") == 0;
    int32_t h = (int32_t)R32(FLAG_HOLDER);
    if (on || h < 0 || h >= 16 || !c->esi)
        return 0;
    uint32_t obj = R32(0x1c4d8d0u + 0x4d8u * (uint32_t)h + 0xb8u);
    if (!obj)
        return 0;
    uint32_t t = c->esi, p = obj + 0x30;
    if (t != p && (R32(t) != R32(p) || R32(t + 4) != R32(p + 4) || R32(t + 8) != R32(p + 8)))
        return 0;
    for (int a = 0; a < 3; a++)
        W32(LAST_TARGET + 4u * (uint32_t)a, R32(t + 4u * (uint32_t)a));
    return 0;
}

void hudfade_init(void)
{
    hook_hud_fade = fade_hook;
    hook_arrow_target = arrow_target_hook;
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
