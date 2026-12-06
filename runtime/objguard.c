/* Object draw-list guard. Each frame the game lists the objects it will draw by model (0x4185d0
   puts them into MODELS, 12-byte entries: model, first node, count; NODES, 8-byte nodes: next,
   object) and 0x418d40 draws them, with their shadows. In network races with loose objects
   (net_objects = loose) a node came to hold no object (4; once a pointer past 2 GB) and the game
   crashed drawing it or its shadow, on the host and the joiner. Until the cause is found, a node
   whose object cannot be one (below 64 KB, past 2 GB, not 4-aligned) is taken out of its list
   before the draw, and logged with what is known of it (once a second at most). */
#include <stdint.h>
#include "runtime.h"
#include "funcs.h"

#define MODELS  0xa199b0u
#define NMODELS 0xa3b620u
#define NODES   0x9e6d50u
#define NNODES  0xa199acu

static int (*prev_models)(CPU *c);

static int bad(uint32_t obj)
{
    return obj < 0x10000u || obj >= 0x80000000u || (obj & 3);
}

static int guard_hook(CPU *c)
{
    static double last_log;
    static unsigned dropped_since;
    uint32_t nm = R32(NMODELS), nn = R32(NNODES);
    if (nm > 0x200)
        nm = 0x200;
    for (uint32_t u = 0; u < nm; u++) {
        uint32_t e = MODELS + 12 * u, prev = 0, node = R32(e + 4);
        for (int guard = 0; node && guard < 0x1000; guard++) {
            uint32_t next = R32(node), obj = R32(node + 4);
            int node_bad = node < NODES || node >= NODES + 8 * 0x1000 || ((node - NODES) & 7);
            if (node_bad || bad(obj)) {
                dropped_since++;
                double t = now_ms();
                if (t - last_log >= 1000) {
                    LOG(LOG_ALWAYS, "objguard: frame %lu: model %08x (entry %u of %u) node %08x object %08x next %08x "
                        "count %u nodes %u; %u bad taken out since the last line; network %u",
                        frame_count, R32(e), u, nm, node, obj, next, R32(e + 8), nn, dropped_since, R32(0x4ce054u));
                    last_log = t;
                    dropped_since = 0;
                }
                if (node_bad) {             /* the list past it can't be trusted: end it here */
                    if (prev) W32(prev, 0); else W32(e + 4, 0);
                    break;
                }
                if (prev) W32(prev, next); else W32(e + 4, next);
                if (R32(e + 8)) W32(e + 8, R32(e + 8) - 1);
                node = next;
                continue;
            }
            prev = node;
            node = next;
        }
    }
    return prev_models ? prev_models(c) : 0;
}

/* after drawdist_init (chains to its hook on 0x418d40) */
void objguard_init(void)
{
    prev_models = hook_models_draw;
    hook_models_draw = guard_hook;
}
