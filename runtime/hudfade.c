/* The race HUD's checkpoint panel (the box the arrow sits on) flashes white three times when the
   target changes and fades back by a fixed step each drawn frame: at 144 fps the flashes went by
   2.4 times faster than at 60, a flicker. 0x44d340(colour, target, step) is that fade; its step
   is scaled here to the time since the last one (the step is for 1/60 s). */
#include <stdint.h>
#include <stdlib.h>
#include "runtime.h"
#include "funcs.h"
#include "options.h"

#define PANEL_COLOUR 0x1b84ce4u

static int fade_hook(CPU *c)
{
    static double last;
    if (R32(c->esp + 4) != PANEL_COLOUR)
        return 0;
    double t = now_ms(), dt = last > 0 ? t - last : 1000.0 / 60;
    last = t;
    if (dt > 50)
        dt = 50;
    uint32_t step = R32(c->esp + 12), scaled = (uint32_t)(step * dt * 60 / 1000.0 + 0.5);
    W32(c->esp + 12, scaled ? scaled : 1);
    static unsigned calls;
    if (calls++ % 300 == 0)
        LOG(LOG_ALWAYS, "hudfade: panel fade call %u, %.1f ms since the last, step %u -> %u", calls, dt, step,
            scaled ? scaled : 1);
    return 0;
}

void hudfade_init(void)
{
    hook_hud_fade = fade_hook;
}

/* The menus run one step a drawn frame too (their animations and the highlight's pace), so at 144 fps
   they go 2.4 times quicker. Outside a race the frame rate is held to options.txt's menu_fps (60;
   0 leaves it to frame_limit). In a race: 0x1c54d04 is the game's race mode, 0x1554548 the network
   race's own flag. */
double port_frame_limit_ms(double ms)
{
    static int fps = -1;
    if (fps < 0)
        fps = atoi(option_str("menu_fps", "60"));
    if (fps < 10 || R32(0x1c54d04u) || R32(0x1554548u))
        return ms;
    double menu = 1000.0 / fps;
    return ms > menu ? ms : menu;       /* (ms 0: no limit; the slower of the two otherwise) */
}
