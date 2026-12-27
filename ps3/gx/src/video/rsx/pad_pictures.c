/* The Wii buttons in the game's pictures, drawn anew as those of a PS3 controller. Which picture it is shows in a few of its
 * bytes (pad_pictures.inc: only marks and places, nothing of the pictures); each button in it is then painted over, by
 * formula, in the size it has there. */
#include "pad_pictures.h"
#include "texture_decode.h"
#include <math.h>
#include <stddef.h>

typedef struct { u8 wii, over; u16 x, y, w, h; } PadPlace;      /* over: what lies around the button stays, its shadow */
typedef struct { u32 mark; u8 fmt; u16 w, h; u8 first, count; } PadSheet;
#include "pad_pictures.inc"

volatile u32 g_pad_pictures_asked;

u32 pad_picture_mark(const u8 *raw, u32 bytes)
{
    const u32 tiles = bytes / 32u;
    u32 h = 2166136261u, k, i;
    for (k = 0; k < 24u; k++) {
        const u8 *p = raw + (tiles * k / 24u + tiles / 48u) * 32u;
        for (i = 0; i < 32u; i++) h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

/* ---- a button. Lengths are of its half width; y goes down */
static float lim(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static float line(float x, float y, float ax, float ay, float bx, float by)
{
    const float dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy, t = lim(((x - ax) * dx + (y - ay) * dy) / l), a = x - ax - t * dx, b = y - ay - t * dy;
    return sqrtf(a * a + b * b);
}
static float box(float x, float y, float w, float h, float r)      /* below 0 inside */
{
    const float a = fabsf(x) - w + r, b = fabsf(y) - h + r, c = a > 0 ? a : 0, d = b > 0 ? b : 0, in = a > b ? a : b;
    return sqrtf(c * c + d * d) + (in < 0 ? in : 0) - r;
}
static float lines(float x, float y, const signed char *p, int n, float s)
{
    float best = 9.0f; int i;
    for (i = 0; i + 1 < n; i++) { const float d = line(x, y, p[2 * i] * s, p[2 * i + 1] * s, p[2 * i + 2] * s, p[2 * i + 3] * s); if (d < best) best = d; }
    return best;
}
/* letters, 10 wide and 14 high around their middle */
static const signed char k_l[] = {-4, -7, -4, 7, 4, 7}, k_r[] = {-4, 7, -4, -7, 1, -7, 4, -6, 5, -3, 4, 0, 1, 1, -4, 1, 0, 1, 5, 7},
    k_1[] = {-3, -4, 1, -7, 1, 7}, k_2[] = {-4, -4, -3, -6, 0, -7, 3, -6, 4, -4, 3, -1, -4, 7, 5, 7}, k_3[] = {-4, -6, 0, -7, 3, -6, 4, -4, 3, -1, 0, 0, 3, 1, 4, 3, 3, 6, 0, 7, -4, 6};

/* the distance to the sign on the button and half the width of its lines; its color */
static float sign(int pad, float x, float y, float *half, u32 *color)
{
    const float s = 0.47f;
    *half = 0.105f;
    switch (pad) {
    case PAD_CROSS:    *color = 0x3F68C4u; { const float a = line(x, y, -s, -s, s, s), b = line(x, y, -s, s, s, -s); return a < b ? a : b; }
    case PAD_CIRCLE:   *color = 0xD23B30u; return fabsf(sqrtf(x * x + y * y) - 0.52f);
    case PAD_SQUARE:   *color = 0xC2559Cu; return fabsf(box(x, y, 0.46f, 0.46f, 0.0f));
    case PAD_TRIANGLE: *color = 0x1F9B7Cu; { const float a = line(x, y, 0, -0.60f, 0.56f, 0.36f), b = line(x, y, 0.56f, 0.36f, -0.56f, 0.36f), c = line(x, y, -0.56f, 0.36f, 0, -0.60f), m = a < b ? a : b; return m < c ? m : c; }
    case PAD_START:    *color = 0x50545Cu; *half = 0.16f; { const float a = line(x, y, -0.26f, -0.38f, 0.40f, 0), b = line(x, y, -0.26f, 0.38f, 0.40f, 0), c = line(x, y, -0.26f, -0.38f, -0.26f, 0.38f), m = a < b ? a : b, n = m < c ? m : c; return x > -0.26f && x < 0.40f && fabsf(y) < 0.38f * (0.40f - x) / 0.66f ? 0 : n; }
    case PAD_SELECT:   *color = 0x50545Cu; *half = 0.03f; { const float d = box(x, y, 0.48f, 0.27f, 0.06f); return d < 0 ? 0 : d; }
    default: break;
    }
    *color = 0x50545Cu;
    if (pad >= PAD_L1 && pad <= PAD_R3) {
        static const signed char *const d[3] = {k_1, k_2, k_3}; static const int n[3] = {sizeof k_1 / 2, sizeof k_2 / 2, sizeof k_3 / 2};
        const int left = (pad - PAD_L1) % 2 == 0, which = (pad - PAD_L1) / 2; const float k = 0.062f;
        const float a = left ? lines(x + 0.36f, y, k_l, sizeof k_l / 2, k) : lines(x + 0.36f, y, k_r, sizeof k_r / 2, k), b = lines(x - 0.38f, y, d[which], n[which], k);
        return a < b ? a : b;
    }
    return 9.0f;
}
void pad_picture_draw(int pad, int over, u32 w, u32 h, u32 *to, u32 pitch)
{
    const float bw = (float)w, bh = (float)h;
    const int wide = pad >= PAD_L1 && pad <= PAD_R3, cross = pad == PAD_CROSSPAD;
    const float r = (bw < bh || wide ? bw : bh) / 2.0f, dot = 1.0f / r, tall = wide ? (bh / bw < 0.72f ? bh / bw : 0.72f) : 1.0f;
    u32 x, y;
    for (y = 0; y < h; y++, to = (u32 *)((u8 *)to + pitch))
        for (x = 0; x < w; x++) {
            const float px = (float)x + 0.5f, py = (float)y + 0.5f;
            const float u = (px - bw / 2.0f) * dot, v = (py - bh / 2.0f) * dot;
            const float a = cross ? box(u, v, 0.98f, 0.36f, 0.10f) : wide ? box(u, v, 1.0f, tall, 0.30f) : sqrtf(u * u + v * v) - 1.0f, b = cross ? box(u, v, 0.36f, 0.98f, 0.10f) : a, d = a < b ? a : b;
            const float edge = 0.085f > 1.2f * dot ? 0.085f : 1.2f * dot;      /* the dark rim */
            const float all = lim(0.5f - d / dot), in = lim(0.5f - (d + edge) / dot);
            if (over && all < 0.5f) continue;
            float shine = 0.96f - 0.13f * (v / tall), half, mark, c[3]; u32 color; int i;
            if (d + edge > -0.17f) shine += v < 0 ? 0.05f : -0.12f;                              /* it stands out a little */
            if (cross) shine -= 0.10f * lim(0.5f + (0.13f - sqrtf(u * u + v * v)) / dot);
            mark = sign(pad, u, v, &half, &color);
            if (half < 0.8f * dot && pad != PAD_SELECT) half = 0.8f * dot;
            mark = lim(0.5f + (half - mark) / dot);
            for (i = 0; i < 3; i++) {
                const float ink = (float)(color >> (16 - 8 * i) & 255u) / 255.0f, face = lim(shine) * (1 - mark) + ink * mark;
                c[i] = 0.09f * (1 - in) + face * in;
            }
            to[x] = (u32)(c[0] * 255.0f + 0.5f) << 24 | (u32)(c[1] * 255.0f + 0.5f) << 16 | (u32)(c[2] * 255.0f + 0.5f) << 8 | (u32)(all * 255.0f + 0.5f);
        }
}

int pad_pictures(const u8 *raw, u32 fmt, u32 w, u32 h, u32 *pixels, u32 pitch)
{
    u32 i, k, mark = 0, any = 0;
    for (i = 0; i < sizeof k_sheets / sizeof *k_sheets; i++) {
        const PadSheet *s = &k_sheets[i];
        if (s->w != w || s->h != h || s->fmt != fmt) continue;
        if (!any) { any = 1; mark = pad_picture_mark(raw, tex_image_bytes((GXTextureFormat)fmt, w, h)); }
        if (s->mark != mark) continue;
        for (k = s->first; k < (u32)s->first + s->count; k++) {
            const PadPlace *p = &k_places[k]; const int pad = pad_picture_for(p->wii);
            const int over = p->over && !(pad >= PAD_L1 && pad <= PAD_R2);      /* those are not round: the old one would show */
            u32 x, y;
            if (pad == PAD_NONE) continue;
            /* the old one's soft edge reaches a dot further, its shadow four; every place has that much room */
            if (!over) {
                const u32 room = p->over ? 4u : 1u;
                for (y = p->y - room; y < p->y + p->h + room; y++) for (x = p->x - room; x < p->x + p->w + room; x++) ((u32 *)((u8 *)pixels + y * pitch))[x] = 0;
            }
            pad_picture_draw(pad, over, p->w, p->h, (u32 *)((u8 *)pixels + p->y * pitch) + p->x, pitch);
        }
        return 1;
    }
    return 0;
}
