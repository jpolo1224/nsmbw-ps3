/* tex_chain.h: a texture and its smaller levels, in the order the RSX samples
 * quickest. Checked against the plain way by tools/check/chain.sh.
 *
 * A level begins in rows. In the RSX's own order sixteen texels in a row are a
 * square of 4x4, so a square is written at a time, from the first to the last:
 * graphics memory takes writes that follow each other far better than others. */
#ifndef TEX_CHAIN_H
#define TEX_CHAIN_H

static u32 chain_index(u32 x, u32 y, u32 w, u32 h)
{
    u32 idx = 0, shift = 0;
    while (w > 1 || h > 1) {
        if (w > 1) { idx |= (x & 1u) << shift; x >>= 1; w >>= 1; shift++; }
        if (h > 1) { idx |= (y & 1u) << shift; y >>= 1; h >>= 1; shift++; }
    }
    return idx;
}
/* Which square of a level w/4 x h/4 squares large comes n-th. */
static void chain_place(u32 n, u32 w, u32 h, u32 *x, u32 *y)
{
    u32 px = 0, py = 0, k = 0;
    while (w > 1 || h > 1) {
        if (w > 1) { px |= (n & 1u) << k; n >>= 1; w >>= 1; }
        if (h > 1) { py |= (n & 1u) << k; n >>= 1; h >>= 1; }
        k++;
    }
    *x = px; *y = py;
}
static unsigned chain_levels(u32 w, u32 h)
{
    unsigned n = 1;
    while (w > 1 || h > 1) { w >>= 1; h >>= 1; n++; }
    return n;
}
static u32 chain_texels(u32 w, u32 h, unsigned levels)
{
    u32 total = 0;
    while (levels--) { total += w * h; w = w > 1 ? w >> 1 : 1; h = h > 1 ? h >> 1 : 1; }
    return total;
}

static void chain_put32(const u32 *in, u32 w, u32 h, u32 *out)
{
    u32 n, x, y;
    if (w < 4 || h < 4) {
        for (y = 0; y < h; y++) for (x = 0; x < w; x++) out[chain_index(x, y, w, h)] = in[y * w + x];
        return;
    }
    for (n = 0; n < (w * h) >> 4; n++, out += 16) {
        const u32 *a, *b, *c, *d;
        chain_place(n, w >> 2, h >> 2, &x, &y);
        a = in + (y * w + x) * 4u; b = a + w; c = b + w; d = c + w;
        out[0] = a[0]; out[1] = a[1]; out[2] = b[0]; out[3] = b[1]; out[4] = a[2]; out[5] = a[3]; out[6] = b[2]; out[7] = b[3];
        out[8] = c[0]; out[9] = c[1]; out[10] = d[0]; out[11] = d[1]; out[12] = c[2]; out[13] = c[3]; out[14] = d[2]; out[15] = d[3];
    }
}
/* One byte a texel. The caller's memory is a multiple of four large; sizes
 * below 4x4 go together byte by byte. */
static void chain_put8(const u8 *in, u32 w, u32 h, u8 *out)
{
    u32 n, x, y;
    if (w < 4 || h < 4) {
        for (y = 0; y < h; y++) for (x = 0; x < w; x++) out[chain_index(x, y, w, h)] = in[y * w + x];
        return;
    }
    for (n = 0; n < (w * h) >> 4; n++, out += 16) {
        const u8 *a, *b, *c, *d; u32 v[4];
        chain_place(n, w >> 2, h >> 2, &x, &y);
        a = in + (y * w + x) * 4u; b = a + w; c = b + w; d = c + w;
        { const u8 t[16] = {a[0], a[1], b[0], b[1], a[2], a[3], b[2], b[3], c[0], c[1], d[0], d[1], c[2], c[3], d[2], d[3]}; memcpy(v, t, 16); }
        ((u32 *)out)[0] = v[0]; ((u32 *)out)[1] = v[1]; ((u32 *)out)[2] = v[2]; ((u32 *)out)[3] = v[3];
    }
}

/* Brightness only, 4 or 8 bits (GX formats 0 and 1), to one byte a texel in
 * rows. Sizes are multiples of the format's 8x8 or 8x4. */
static void chain_bright(const u8 *in, int four, u32 w, u32 h, u8 *out)
{
    u32 x, y, k, i;
    if (four) {
        for (y = 0; y < h; y += 8) for (x = 0; x < w; x += 8)
            for (k = 0; k < 8; k++) { u8 *o = out + (y + k) * w + x; for (i = 0; i < 4; i++, in++) { const u32 v = *in; o[2 * i] = (u8)((v >> 4) * 17u); o[2 * i + 1] = (u8)((v & 15u) * 17u); } }
    } else {
        for (y = 0; y < h; y += 4) for (x = 0; x < w; x += 8)
            for (k = 0; k < 4; k++, in += 8) memcpy(out + (y + k) * w + x, in, 8);
    }
}

/* The same for a level of any size; `tmp` has room for 1024x8. */
static void chain_bright_level(const u8 *in, int four, u32 w, u32 h, u8 *out, u8 *tmp)
{
    const u32 W = (w + 7) & ~7u, H = four ? (h + 7) & ~7u : (h + 3) & ~3u; u32 y;
    if (W == w && H == h) { chain_bright(in, four, w, h, out); return; }
    if (W * H > 8192u) return;                      /* cannot be: one side is below 8 */
    chain_bright(in, four, W, H, tmp);
    for (y = 0; y < h; y++) memcpy(out + y * w, tmp + y * W, w);
}

/* Artists paint smaller levels of their own: lava that glows further away. How
 * far a level 1 has moved from level 0 is asked here, in 256ths a channel; the
 * four channels of a texel, or one. Both lie in rows. */
static void chain_sum(const u8 *t, unsigned channels, u32 w, u32 h, int whole, u32 *sum)
{
    /* sixteen places each way: squares of 2x2 of level 0 and one texel of level 1 */
    const u32 lw = whole ? w >> 1 : w, lh = whole ? h >> 1 : h, nx = lw < 16 ? lw : 16, ny = lh < 16 ? lh : 16; u32 x, y; unsigned c;
    for (y = 0; y < ny; y++) for (x = 0; x < nx; x++) {
        const u32 X = x * lw / nx, Y = y * lh / ny;
        for (c = 0; c < channels; c++) {
            if (whole) { const u8 *p = t + (2 * Y * w + 2 * X) * channels + c; sum[c] += p[0] + p[channels] + p[w * channels] + p[(w + 1) * channels]; }
            else sum[c] += 4u * t[(Y * w + X) * channels + c];
        }
    }
}
static int chain_moved(const u32 *a, const u32 *b, unsigned channels, u32 places)
{
    unsigned c;
    for (c = 0; c < channels; c++) if ((a[c] > b[c] ? a[c] - b[c] : b[c] - a[c]) > 4u * 6u * places) return 1;
    return 0;
}

/* The game's compressed textures (CMPR) are the RSX's DXT1 with the bytes and
 * the two-bit numbers the other way round, and in squares of 8x8. Two things
 * differ in what is shown: the two colours between a block's own are at 1/3 and
 * 2/3 instead of 3/8 and 5/8, and a clear texel is black instead of the colour
 * between, which would give cut-out edges a dark rim. So one with clear texels
 * is not taken (0). `in` holds the game's own smaller levels too, each in whole
 * squares of 8x8, one after the other. */
static u32 chain_dxt_bytes(u32 w, u32 h, unsigned levels, int game)
{
    u32 n = 0;
    while (levels--) {
        n += game ? ((w + 7) >> 3) * ((h + 7) >> 3) * 32u : ((w + 3) >> 2) * ((h + 3) >> 2) * 8u;
        w = w > 1 ? w >> 1 : 1; h = h > 1 ? h >> 1 : 1;
    }
    return n;
}
/* Every level is asked: some have a clear rim round the smaller ones only,
 * which drew black lines where the picture repeats further away. */
static int chain_dxt_clear(const u8 *in, u32 w, u32 h, unsigned levels)
{
    const u32 *p = (const u32 *)in, *end = p + chain_dxt_bytes(w, h, levels, 1) / 4u;
    for (; p < end; p += 2) if (p[0] >> 16 <= (p[0] & 0xFFFFu) && (p[1] & p[1] >> 1 & 0x55555555u)) return 1;
    return 0;
}
static void chain_dxt(const u8 *in, u32 w, u32 h, unsigned levels, u32 *out)
{
    while (levels--) {
        const u32 bw = (w + 3) >> 2, bh = (h + 3) >> 2, sw = (w + 7) >> 3; u32 x, y;
        const u32 *p = (const u32 *)in;
        for (y = 0; y < bh; y++) for (x = 0; x < bw; x++, out += 2) {
            const u32 *s = p + ((y >> 1) * sw + (x >> 1)) * 8u + ((y & 1u) * 2u + (x & 1u)) * 2u;
            const u32 c = s[0], v = (s[1] & 0x33333333u) << 2 | (s[1] >> 2 & 0x33333333u);
            out[0] = (c & 0x00FF00FFu) << 8 | (c >> 8 & 0x00FF00FFu);
            out[1] = (v & 0x0F0F0F0Fu) << 4 | (v >> 4 & 0x0F0F0F0Fu);
        }
        in += sw * ((h + 7) >> 3) * 32u;
        w = w > 1 ? w >> 1 : 1; h = h > 1 ? h >> 1 : 1;
    }
}
/* The same compressed textures, to full colours in rows, clear texels and all.
 * Sizes are multiples of 8x8. (texture_decode.c: decode_cmpr) */
static void chain_cmpr(const u8 *in, u32 w, u32 h, u32 *out)
{
    const u32 *s = (const u32 *)in; u32 x, y, k, i;
    for (y = 0; y < h; y += 8) for (x = 0; x < w; x += 8) for (k = 0; k < 4; k++, s += 2) {
        u32 *o = out + (y + (k >> 1) * 4u) * w + x + (k & 1u) * 4u, c[4], v = s[1];
        const u32 a = s[0] >> 16, b = s[0] & 0xFFFFu;
        const u32 r0 = (a >> 11) << 3 | a >> 13, g0 = (a >> 5 & 63u) << 2 | (a >> 9 & 3u), b0 = (a & 31u) << 3 | (a >> 2 & 7u);
        const u32 r1 = (b >> 11) << 3 | b >> 13, g1 = (b >> 5 & 63u) << 2 | (b >> 9 & 3u), b1 = (b & 31u) << 3 | (b >> 2 & 7u);
        c[0] = r0 << 24 | g0 << 16 | b0 << 8 | 255u; c[1] = r1 << 24 | g1 << 16 | b1 << 8 | 255u;
        if (a > b) {
            c[2] = (r1 * 3u + r0 * 5u) >> 3 << 24 | (g1 * 3u + g0 * 5u) >> 3 << 16 | (b1 * 3u + b0 * 5u) >> 3 << 8 | 255u;
            c[3] = (r0 * 3u + r1 * 5u) >> 3 << 24 | (g0 * 3u + g1 * 5u) >> 3 << 16 | (b0 * 3u + b1 * 5u) >> 3 << 8 | 255u;
        } else {
            c[3] = (r0 + r1) >> 1 << 24 | (g0 + g1) >> 1 << 16 | (b0 + b1) >> 1 << 8; c[2] = c[3] | 255u;
        }
        for (i = 0; i < 4; i++, o += w, v <<= 8) { o[0] = c[v >> 30]; o[1] = c[v >> 28 & 3u]; o[2] = c[v >> 26 & 3u]; o[3] = c[v >> 24 & 3u]; }
    }
}
/* Whether level 1 of a compressed one was painted (chain_sum): a square of 8x8
 * of it, against the four it stands for, at sixteen places at most. */
static int chain_cmpr_painted(const u8 *in, u32 w, u32 h)
{
    const u32 sw = w >> 3, lw = w >> 4, lh = h >> 4, nx = lw < 4 ? lw : 4, ny = lh < 4 ? lh : 4; u32 x, y, k, i, c, a[4] = {0}, b[4] = {0}, px[64];
    const u8 *one = in + w * h / 2u;
    if (!lw || !lh) return 0;
    for (y = 0; y < ny; y++) for (x = 0; x < nx; x++) {
        const u32 X = x * lw / nx, Y = y * lh / ny;
        for (k = 0; k < 5; k++) {
            chain_cmpr(k == 4 ? one + (Y * lw + X) * 32u : in + ((2 * Y + (k >> 1)) * sw + 2 * X + (k & 1u)) * 32u, 8, 8, px);
            for (i = 0; i < 64; i++) for (c = 0; c < 4; c++) { const u32 v = px[i] >> 8 * c & 255u; if (k == 4) b[c] += 4u * v; else a[c] += v; }
        }
    }
    return chain_moved(a, b, 4, nx * ny * 64u);
}
#endif
