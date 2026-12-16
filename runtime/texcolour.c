/* Textures in full colour with COLOUR PRECISION HIGH (issue #11: "even if a custom vehicle is compiled
   with a full color 24bit color child object texture, the game will still convert it to 16 bit").

   The texture loader (0x4487b0: flags, name, levels, cache key) asks the renderer for 24-bit colour
   (8-bit alpha when the picture has one) only with flag 2, which the car's own picture gets (0x494240)
   and a name with "sky" in it; everything else, the models' textures among them (0x446e00: a car's
   child objects, wheels, the map's objects), is made 16-bit: 5-6-5, or 4-4-4-4 with alpha [verified:
   decompile of 0x4487b0 and its callers]. With colour_precision high (the Enhanced option COLOUR
   PRECISION, already the 3D world's blending in 16 bits a channel) every texture is asked for in full
   colour: the pictures' own colours, no banding. Loads from then on (the next race or menu scene).
   ORIGINAL keeps the shipped depths. Off in --test runs without INSANE_ENHANCED. */
#include <stdlib.h>
#include <strings.h>
#include "runtime.h"
#include "funcs.h"
#include "options.h"

static int tex_log;                     /* INSANE_TEX_LOG: each texture asked for in full colour */

static int tex_load_hook(CPU *c)
{
    uint32_t flags = R32(c->esp + 4);
    if (!(flags & 2) && !strcasecmp(option_str("colour_precision", "original"), "high")) {
        W32(c->esp + 4, flags | 2);
        if (tex_log && R32(c->esp + 8))
            LOG(LOG_ALWAYS, "texcolour: %s in full colour", (const char *)gptr(R32(c->esp + 8)));
    }
    return 0;                           /* the loader runs, with the flag */
}

void texcolour_init(void)
{
    if (deterministic && !getenv("INSANE_ENHANCED"))
        return;
    tex_log = getenv("INSANE_TEX_LOG") != NULL;
    hook_tex_load = tex_load_hook;
}
