// The game's reverb (AXFX's better one), 96 samples of three sides at a time. The Wii's code goes sample by sample and
// reads back some twenty numbers it has just written, which costs a PS3 about fifty cycles each time. Here a whole run of
// samples goes through one step after the other. Same steps, same roundings, bit for bit the same sound.
// AT(address) is the memory of the Wii as 32-bit words, FL(address) the same as floats.
namespace {
struct Run { float x[96], y[96], z[96]; };

// line[p + k] = in + line[p + k] * g. A run never goes past the end of a line, so no element depends on another
inline void comb(float* __restrict__ line, const float* __restrict__ in, float* __restrict__ sum, float g, int n, bool first) {
    int k = 0;
    if (first) {
        for (; k + 4 <= n; k += 4) {
            const float a = line[k], b = line[k + 1], c = line[k + 2], d = line[k + 3];
            const float e = in[k] + a * g, f = in[k + 1] + b * g, h = in[k + 2] + c * g, i = in[k + 3] + d * g;
            sum[k] = 0.0f + a; sum[k + 1] = 0.0f + b; sum[k + 2] = 0.0f + c; sum[k + 3] = 0.0f + d;
            line[k] = e; line[k + 1] = f; line[k + 2] = h; line[k + 3] = i;
        }
        for (; k < n; k++) { const float a = line[k]; line[k] = in[k] + a * g; sum[k] = 0.0f + a; }
        return;
    }
    for (; k + 4 <= n; k += 4) {
        const float a = line[k], b = line[k + 1], c = line[k + 2], d = line[k + 3];
        const float e = in[k] + a * g, f = in[k + 1] + b * g, h = in[k + 2] + c * g, i = in[k + 3] + d * g;
        const float s = sum[k] + a, t = sum[k + 1] + b, u = sum[k + 2] + c, v = sum[k + 3] + d;
        line[k] = e; line[k + 1] = f; line[k + 2] = h; line[k + 3] = i;
        sum[k] = s; sum[k + 1] = t; sum[k + 2] = u; sum[k + 3] = v;
    }
    for (; k < n; k++) { const float a = line[k]; line[k] = in[k] + a * g; sum[k] = sum[k] + a; }
}
inline void allpass(float* __restrict__ line, const float* __restrict__ in, float* __restrict__ out, float g, int n) {
    int k = 0;
    for (; k + 4 <= n; k += 4) {
        const float a = line[k], b = line[k + 1], c = line[k + 2], d = line[k + 3];
        const float e = in[k] + a * g, f = in[k + 1] + b * g, h = in[k + 2] + c * g, i = in[k + 3] + d * g;
        const float s = a - e * g, t = b - f * g, u = c - h * g, v = d - i * g;
        line[k] = e; line[k + 1] = f; line[k + 2] = h; line[k + 3] = i;
        out[k] = s; out[k + 1] = t; out[k + 2] = u; out[k + 3] = v;
    }
    for (; k < n; k++) { const float a = line[k], e = in[k] + a * g; line[k] = e; out[k] = a - e * g; }
}
// Takes a ring's place on by n and gives how far a run may go
inline uint32_t room(uint32_t at, uint32_t size) { return at < size ? size - at : 1; }
inline uint32_t on(uint32_t at, uint32_t n, uint32_t size) { at += n; return at >= size ? 0 : at; }

// c: the lists of the three sides' samples, r: the reverb's own numbers, k: the four constants of the game
// (0, 1, how much, how much of the others)
void reverb(uint32_t c, uint32_t r, float zero, float one, float much, float others) {
    if (AT(r + 268)) { AT(r + 268) &= ~2u; return; }
    const uint32_t more = AT(r + 312), send = AT(r + 316);
    const float g1 = FL(r + 264), g4 = one - g1, wet = much * FL(r + 308), cross = others * FL(r + 300), g = FL(r + 248);
    const float e0 = FL(r + 32), e1 = FL(r + 36), e2 = FL(r + 40);
    alignas(16) static float in[3][96]; alignas(16) static float out[3][96];
    (void)zero;
    for (int s = 0; s < 3; s++) {
        const uint32_t* a = &AT(AT(c + 4 * s)); const uint32_t* b = more ? &AT(AT(more + 4 * s)) : nullptr;
        to_floats(in[s], a, b);
    }
    uint32_t i0 = AT(r + 12), i1 = AT(r + 16), i2 = AT(r + 20), ip = AT(r + 56), ic[3], ia[2], it[3];
    const uint32_t ne = AT(r + 24), np = AT(r + 60);
    uint32_t nc[3], na[2], nt[3];
    for (int j = 0; j < 3; j++) { ic[j] = AT(r + 104 + 4 * j); nc[j] = AT(r + 116 + 4 * j); it[j] = AT(r + 212 + 4 * j); nt[j] = AT(r + 224 + 4 * j); }
    for (int j = 0; j < 2; j++) { ia[j] = AT(r + 176 + 4 * j); na[j] = AT(r + 184 + 4 * j); }
    for (uint32_t at = 0; at < 96;) {
        uint32_t n = 96 - at;
        auto most = [&n](uint32_t m) { if (m < n) n = m; };
        most(room(i0, ne)); most(room(i1, ne)); most(room(i2, ne)); if (np) most(room(ip, np));
        for (int j = 0; j < 3; j++) { most(room(ic[j], nc[j])); most(room(it[j], nt[j])); }
        for (int j = 0; j < 2; j++) most(room(ia[j], na[j]));
        for (int s = 0; s < 3; s++) {
            const float* const x = in[s] + at; float* const y = out[s] + at; float early[96], late[96], sum[96];
            // the first echoes: three places of one line, the newest sample goes to the last. Two of them can meet
            float* const e = &FL(AT(r + 4 * s));
            const bool meet = (i0 > i2 ? i0 - i2 : i2 - i0) < n || (i1 > i2 ? i1 - i2 : i2 - i1) < n;
            if (meet) for (uint32_t k = 0; k < n; k++) { const float a = e[i0 + k], b = e[i1 + k], d = e[i2 + k]; e[i2 + k] = x[k]; early[k] = (e0 * a + e1 * b) + e2 * d; }
            else {
                const float *__restrict__ pa = e + i0, *__restrict__ pb = e + i1; float* __restrict__ pd = e + i2; uint32_t k = 0;
                for (; k + 4 <= n; k += 4) {
                    const float a = e0 * pa[k], b = e0 * pa[k + 1], c1 = e0 * pa[k + 2], d = e0 * pa[k + 3];
                    const float a2 = e1 * pb[k], b2 = e1 * pb[k + 1], c2 = e1 * pb[k + 2], d2 = e1 * pb[k + 3];
                    const float a3 = e2 * pd[k], b3 = e2 * pd[k + 1], c3 = e2 * pd[k + 2], d3 = e2 * pd[k + 3];
                    pd[k] = x[k]; pd[k + 1] = x[k + 1]; pd[k + 2] = x[k + 2]; pd[k + 3] = x[k + 3];
                    early[k] = (a + a2) + a3; early[k + 1] = (b + b2) + b3; early[k + 2] = (c1 + c2) + c3; early[k + 3] = (d + d2) + d3;
                }
                for (; k < n; k++) { const float a = pa[k], b = pb[k], d = pd[k]; pd[k] = x[k]; early[k] = (e0 * a + e1 * b) + e2 * d; }
            }
            const float* from = x;
            if (np) { float* const p = &FL(AT(r + 44 + 4 * s)) + ip; for (uint32_t k = 0; k < n; k++) { const float v = p[k]; p[k] = x[k]; late[k] = v; } from = late; }
            for (int j = 0; j < 3; j++) comb(&FL(AT(r + 68 + 12 * s + 4 * j)) + ic[j], from, sum, FL(r + 140 + 4 * j), n, j == 0);
            allpass(&FL(AT(r + 152 + 8 * s)) + ia[0], sum, late, g, n);
            allpass(&FL(AT(r + 156 + 8 * s)) + ia[1], late, sum, g, n);
            float low = FL(r + 252 + 4 * s);
            for (uint32_t k = 0; k < n; k++) { low = g4 * sum[k] + g1 * low; late[k] = low; }
            FL(r + 252 + 4 * s) = low;
            allpass(&FL(AT(r + 200 + 4 * s)) + it[s], late, sum, g, n);
            for (uint32_t k = 0; k < n; k++) y[k] = sum[k] * wet + early[k];
        }
        i0 = on(i0, n, ne); i1 = on(i1, n, ne); i2 = on(i2, n, ne); if (np) ip = on(ip, n, np);
        for (int j = 0; j < 3; j++) { ic[j] = on(ic[j], n, nc[j]); it[j] = on(it[j], n, nt[j]); }
        for (int j = 0; j < 2; j++) ia[j] = on(ia[j], n, na[j]);
        at += n;
    }
    AT(r + 12) = i0; AT(r + 16) = i1; AT(r + 20) = i2; if (np) AT(r + 56) = ip;
    for (int j = 0; j < 3; j++) { AT(r + 104 + 4 * j) = ic[j]; AT(r + 212 + 4 * j) = it[j]; }
    for (int j = 0; j < 2; j++) AT(r + 176 + 4 * j) = ia[j];
    const float dry = FL(r + 320);
    for (int k = 0; k < 96; k++) {
        const float a = out[0][k], b = out[1][k], d = out[2][k];
        out[0][k] = a + (b + d) * cross; out[1][k] = b + (a + d) * cross; out[2][k] = d + (a + b) * cross;
    }
    const float sent = send ? FL(r + 324) : 0.0f;
    for (int s = 0; s < 3; s++) {
        to_whole(&AT(AT(c + 4 * s)), out[s], dry);
        if (send) to_whole(&AT(AT(send + 4 * s)), out[s], sent);
    }
}
}
