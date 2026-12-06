/* The race HUD's checkpoint panel (the box the arrow sits on) flashes white three times when the
   target changes and fades back by a fixed step each drawn frame: at 144 fps the flashes went by
   2.4 times faster than at 60, a flicker. 0x44d340(colour, target, step) is that fade; its step
   is scaled here to the time since the last one (the step is for 1/60 s). */
#include <stdint.h>
#include "runtime.h"
#include "funcs.h"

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
