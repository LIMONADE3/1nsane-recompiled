/* Damage on textures larger than 256 (issue #16: "the damage texture will only be applied to the first
   256x256 of the main texture instead of just scaling to the main texture size").

   A hit (0x49da40) picks points of the car's model and paints the damage there: their texture
   coordinates, in the game's 256-texel space whatever the picture's size (a fan car with a 512 picture
   keeps the model's coordinates), cut to a byte each, go to the renderer's texture call (table slot
   0x39c). The port's renderer (the DirectDraw one: 0x415920, set at 0x410def) [verified: the slot read
   at a hit] runs op 3 as 0x417700 (a leading dword, then x, y, colour: the colour converted to the
   surface's format and written into the shown layer) and op 4 as 0x417390 (x, y: the damage layer's
   texel copied into the kept and shown layers). Both lock the layers' surfaces (layer +0xc;
   Lock(NULL, desc, 0x801), Unlock(NULL)) and write at y * pitch + x * bytes [verified: disassembly], so
   on a 512 picture every dent landed in its top-left quarter. The texture's layers: +0x60 (colours),
   +0x64 (the damage picture), +0x68 (kept), +0x70 (shown).

   Ours scale each point to the block of texels its 256-space texel covers (width / 256 by
   height / 256):
   - op 4: the block copied from the damage layer into the kept and shown ones, bytes as they are;
   - op 3: the game's own op writes the point at its 256-space texel (its colour conversion for every
     surface format kept), which we read back, put the old texel back, and fill the block with.
   A picture of 256 or less on a side is left to the game's own ops, so the shipped cars are painted
   exactly as before. Off in --test runs without INSANE_ENHANCED (the reference build runs the
   originals). */
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "funcs.h"

#define TEX_DAMAGE      0x64u
#define TEX_KEPT        0x68u
#define TEX_SHOWN       0x70u
#define LAYER_SURFACE   0xcu
#define DESC_SIZE       0x7cu           /* DDSURFACEDESC */
#define DESC_FLAGS      0x4u
#define DESC_HEIGHT     0x8u
#define DESC_WIDTH      0xcu
#define DESC_PITCH      0x10u
#define DESC_BITS       0x24u           /* lpSurface */
#define DESC_RGB_BITS   0x54u           /* ddpfPixelFormat.dwRGBBitCount */
#define DDSD_PITCH      0x8u
#define F_OP3           0x417700u

static int dmg_log, in_op3;
static uint32_t descs, point;           /* guest room: three surface descriptions; one op-3 point */

typedef struct { uint32_t surf, bits, pitch, w, h; int bpp; } Lock;

/* the call done here: return at once (cdecl) */
static int done(CPU *c)
{
    c->ret = R32(c->esp);
    c->esp += 4;
    return 1;
}

static int lock(CPU *c, uint32_t layer, int k, Lock *l)
{
    l->surf = layer ? R32(layer + LAYER_SURFACE) : 0;
    if (!l->surf)
        return 0;
    uint32_t d = descs + DESC_SIZE * (uint32_t)k;
    for (uint32_t i = 0; i < DESC_SIZE; i += 4)
        W32(d + i, 0);
    W32(d, DESC_SIZE);
    if (guest_call(c, R32(R32(l->surf) + 0x64), 5, l->surf, 0, d, 0x801, 0) != 0)
        return 0;
    l->bits = R32(d + DESC_BITS);
    l->pitch = R32(d + DESC_PITCH);
    l->w = R32(d + DESC_WIDTH);
    l->h = R32(d + DESC_HEIGHT);
    uint32_t rgb = R32(d + DESC_RGB_BITS);
    l->bpp = rgb >= 32 ? 4 : rgb >= 24 ? 3 : rgb >= 15 ? 2 : 1;    /* as the ops work it out */
    if (!(R32(d + DESC_FLAGS) & DDSD_PITCH) || !l->bits) {
        guest_call(c, R32(R32(l->surf) + 0x80), 2, l->surf, 0);
        return 0;
    }
    return 1;
}

static void unlock(CPU *c, Lock *l)
{
    guest_call(c, R32(R32(l->surf) + 0x80), 2, l->surf, 0);
}

/* the texels a 256-space coordinate covers on a side of `side` */
static void span(uint32_t v, uint32_t side, uint32_t *a, uint32_t *b)
{
    *a = v * side / 256;
    *b = (v + 1) * side / 256;
    if (*b <= *a) *b = *a + 1;
    if (*b > side) *b = side;
}

/* the shown layer's size, or 0 when it can't be had */
static int shown_size(CPU *c, uint32_t tex, uint32_t *w, uint32_t *h)
{
    Lock l;
    if (!lock(c, R32(tex + TEX_SHOWN), 0, &l))
        return 0;
    *w = l.w; *h = l.h;
    unlock(c, &l);
    return 1;
}

/* op 4 (tex, n, points of 2 bytes) */
static int damage_copy_hook(CPU *c)
{
    uint32_t tex = R32(c->esp + 4), n = R32(c->esp + 8), pts = R32(c->esp + 12), w, h;
    if (!tex || !n || !pts || !shown_size(c, tex, &w, &h) || (w <= 256 && h <= 256))
        return 0;                       /* the game's op */
    Lock s, k, d;
    if (!lock(c, R32(tex + TEX_DAMAGE), 0, &s))
        return done(c);
    if (!lock(c, R32(tex + TEX_KEPT), 1, &k)) {
        unlock(c, &s);
        return done(c);
    }
    if (!lock(c, R32(tex + TEX_SHOWN), 2, &d)) {
        unlock(c, &k); unlock(c, &s);
        return done(c);
    }
    if (s.bpp == k.bpp && s.bpp == d.bpp && s.w == d.w && k.w == d.w && s.h == d.h && k.h == d.h)
        for (uint32_t i = 0; i < n; i++) {
            uint32_t x0, x1, y0, y1;
            span(R8(pts + 2 * i), d.w, &x0, &x1);
            span(R8(pts + 2 * i + 1), d.h, &y0, &y1);
            for (uint32_t y = y0; y < y1; y++)
                for (uint32_t x = x0; x < x1; x++)
                    for (int b = 0; b < d.bpp; b++) {
                        uint32_t o = x * (uint32_t)d.bpp + (uint32_t)b;
                        uint8_t t = (uint8_t)R8(s.bits + y * s.pitch + o);
                        W8(k.bits + y * k.pitch + o, t);
                        W8(d.bits + y * d.pitch + o, t);
                    }
        }
    unlock(c, &d); unlock(c, &k); unlock(c, &s);
    if (dmg_log)
        LOG(LOG_ALWAYS, "damagetex: copied %u points on %u x %u", n, d.w, d.h);
    return done(c);
}

/* op 3 (tex, n, {dword, then points of 3 bytes}) */
static int damage_paint_hook(CPU *c)
{
    if (in_op3)
        return 0;                       /* our own call of the game's op */
    uint32_t tex = R32(c->esp + 4), n = R32(c->esp + 8), pts = R32(c->esp + 12), w, h;
    if (!tex || !n || !pts || !shown_size(c, tex, &w, &h) || (w <= 256 && h <= 256))
        return 0;
    uint32_t reached_x = 0, reached_y = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t px = R8(pts + 4 + 3 * i), py = R8(pts + 4 + 3 * i + 1);
        Lock l;
        uint8_t old[4], now[4];
        if (!lock(c, R32(tex + TEX_SHOWN), 0, &l))
            return done(c);
        uint32_t at = l.bits + py * l.pitch + px * (uint32_t)l.bpp;
        for (int b = 0; b < l.bpp; b++) old[b] = (uint8_t)R8(at + (uint32_t)b);
        unlock(c, &l);
        W32(point, R32(pts));           /* the op's leading dword, then this one point */
        W8(point + 4, px); W8(point + 5, py); W8(point + 6, R8(pts + 4 + 3 * i + 2));
        in_op3 = 1;
        guest_call(c, F_OP3, 3, tex, 1, point);
        in_op3 = 0;
        if (!lock(c, R32(tex + TEX_SHOWN), 0, &l))
            return done(c);
        at = l.bits + py * l.pitch + px * (uint32_t)l.bpp;
        for (int b = 0; b < l.bpp; b++) {
            now[b] = (uint8_t)R8(at + (uint32_t)b);
            W8(at + (uint32_t)b, old[b]);
        }
        uint32_t x0, x1, y0, y1;
        span(px, l.w, &x0, &x1);
        span(py, l.h, &y0, &y1);
        for (uint32_t y = y0; y < y1; y++)
            for (uint32_t x = x0; x < x1; x++)
                for (int b = 0; b < l.bpp; b++)
                    W8(l.bits + y * l.pitch + x * (uint32_t)l.bpp + (uint32_t)b, now[b]);
        if (x1 > reached_x) reached_x = x1;
        if (y1 > reached_y) reached_y = y1;
        unlock(c, &l);
    }
    if (dmg_log)
        LOG(LOG_ALWAYS, "damagetex: painted %u points on %u x %u, reached x %u y %u", n, w, h, reached_x, reached_y);
    return done(c);
}

void damagetex_init(void)
{
    if (deterministic && !getenv("INSANE_ENHANCED"))
        return;
    dmg_log = getenv("INSANE_DMG_LOG") != NULL;
    descs = galloc(3 * DESC_SIZE);
    point = galloc(8);
    hook_damage_copy = damage_copy_hook;
    hook_damage_paint = damage_paint_hook;
}
