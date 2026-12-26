// The words of own.inc, run one by one, against the game's own functions
static u32 o32(u32 a) { return __builtin_bswap32(*(u32*)ram(a)); } static float of(u32 a) { u32 v = o32(a); float f; memcpy(&f, &v, 4); return f; }
static int own_test(Lift& L, int runs) {
    static const std::map<u32, vector<u32>> OWN = {
#include "own.inc"
    };
    static vector<u32> none; int bad = 0; double worst = 0;
    // the two for texts: whole numbers and jumps
    for (u32 at : {0x802E1C88u}) { const auto& words = OWN.at(at); long steps = 0, theirs = 0; for (int n = 0; n < runs * 4; n++) {
        u64 q = mix(n * 7919 + at); auto rnd = [&](u32 m) { q = mix(q); return u32(q >> 8) % m; }; const u32 B = 0x80C00000u, a = B + 0x100 + rnd(16), b = B + 0x200 + rnd(16); const int kinds = 1 + rnd(4);
        for (u32 i = 0; i < 0x400; i++) M[i] = rnd(256); auto letter = [&] { const u32 k = rnd(kinds); return uint8_t(rnd(200) ? (k == 3 ? 128 + rnd(128) : (rnd(3) ? 'a' : 'A') + k) : 1 + rnd(255)); };
        const int la = rnd(90), lb = rnd(rnd(3) ? 5 : 40); for (int i = 0; i < la; i++) *ram(a + i) = letter(); *ram(a + la) = 0; for (int i = 0; i < lb; i++) *ram(b + i) = rnd(3) && lb <= la ? *ram(a + la - lb + i) : letter(); *ram(b + lb) = 0;
        if (at == 0x8063E0E4u && rnd(2)) { for (int i = 0; i <= la; i++) { uint8_t x = *ram(a + i); *ram(b + i) = x >= 'A' && x < 'E' && rnd(2) ? x + 32 : x; } if (la && rnd(2)) *ram(b + rnd(la)) = letter(); }
        Run R(L, none, 1); for (u32 i = 0; i < 0x400; i++) R.gm.w[B + i] = M[i]; for (u32 i : {0x80727C18u}) { for (int k = 0; k < 4; k++) R.gm.w[i + k] = L.mem[i + k - game::MEM1]; }
        for (int i = 0; i < 32; i++) R.g.r[i] = i; R.g.cr = 0; R.g.ca = 0; R.g.r[1] = 0x80CF0000u; R.g.r[2] = game::SDA2; R.g.r[13] = game::SDA; R.g.lr = 0x80000100u; R.g.r[3] = a; R.g.r[4] = n % 50 ? b : at == 0x802E1C88u ? 0 : b;
        const u32 table = game::be32(&L.mem[0x80727C18u - game::MEM1]); if (at == 0x8063E0E4u) { const u32 small = game::be32(&L.mem[table + 16 - game::MEM1]); for (u32 i = 0; i < 4; i++) R.gm.w[table + 16 + i] = L.mem[table + 16 + i - game::MEM1]; for (u32 i = 0; i < 256; i++) R.gm.w[small + i] = L.mem[small + i - game::MEM1]; }
        u64 r[32] = {}; for (int i = 0; i < 32; i++) r[i] = 0x1111111100000000ull + i; r[3] = R.g.r[3] | 7ull << 32; r[4] = R.g.r[4] | 9ull << 32;
        for (u32 pc = at; pc != 0x80000100u; theirs++) { pc = R.guest(pc); R.gw.clear(); if (theirs > 400000000) return 1; }
        auto byte = [&](u64 e) -> uint8_t { if (e >> 32) { printf("%08X: %016llx is no place\n", at, (unsigned long long)e); exit(1); } const u32 x = u32(e); return x >= B - 64 && x < B + 0x40000 ? *ram(x) : L.mem[x - game::MEM1]; };
        int cr = 0; size_t k = 0; for (;; steps++) { if (k >= words.size() || steps > 400000000) { printf("%08X runs away\n", at); return 1; }
            const u32 w = words[k]; const int op = w >> 26, D = w >> 21 & 31, A = w >> 16 & 31, C = w >> 11 & 31, x = w >> 1 & 1023, im = int16_t(w); size_t next = k + 1; const u64 base = A ? r[A] : 0;
            auto set = [&](s64 p, s64 z) { cr = p < z ? 8 : p > z ? 4 : 2; }; auto take = [&] { return (D & 20) == 20 || (cr >> (3 - (A & 3)) & 1) == (D >> 3 & 1); };
            if (op == 14) r[D] = base + im; else if (op == 15) r[D] = base + (s64(im) << 16); else if (op == 24) r[A] = r[D] | (w & 0xFFFF); else if (op == 11) set(int(r[A]), im); else if (op == 10) cr = u32(r[A]) < (w & 0xFFFF) ? 8 : u32(r[A]) > (w & 0xFFFF) ? 4 : 2;
            else if (op == 34) r[D] = byte(base + im); else if (op == 35) { r[A] = base + im; r[D] = byte(r[A]); } else if (op == 32) { u32 y = 0; for (int i = 0; i < 4; i++) y = y << 8 | byte(base + im + i); r[D] = y; }
            else if (op == 58) { const u64 e = base + (im & ~3); if (e & 7) { printf("not at a multiple of 8\n"); return 1; } u64 y = 0; for (int i = 0; i < 8; i++) y = y << 8 | byte(e + i); r[D] = y; if (w & 1) r[A] = e; }
            else if (op == 30) { const int sh = C | (w & 2 ? 32 : 0), m = (w >> 6 & 31) | (w & 32), xo = w >> 2 & 7; const u64 v = sh ? r[D] << sh | r[D] >> (64 - sh) : r[D]; if (xo == 0) r[A] = v & ~0ull >> m; else if (xo == 1) r[A] = v & ~0ull << (63 - m); else { const u64 mk = (~0ull >> m) & (~0ull << sh); r[A] = xo == 2 ? v & mk : (v & mk) | (r[A] & ~mk); } }
            else if (op == 16) { if (take()) next = k + im / 4; } else if (op == 18) next = k + (int(w << 6) >> 6) / 4;
            else if (op == 19 && x == 16) { if (take()) break; }
            else if (op == 31) { if (x == 0) set(int(r[A]), int(r[C])); else if (x == 28) r[A] = r[D] & r[C]; else if (x == 444) r[A] = r[D] | r[C]; else if (x == 316) r[A] = r[D] ^ r[C]; else if (x == 124) r[A] = ~(r[D] | r[C]); else if (x == 266) r[D] = r[A] + r[C]; else if (x == 58) r[A] = r[D] ? __builtin_clzll(r[D]) : 64; else if (x == 539) r[A] = r[C] & 64 ? 0 : r[D] >> (r[C] & 63); else if (x == 954) r[A] = s64(int8_t(r[D])); else if (x == 87) r[D] = byte(base + r[C]); else { printf("unknown %08X\n", w); return 1; } if (w & 1) set(s64(r[x == 266 ? D : A]), 0); }
            else { printf("unknown %08X\n", w); return 1; } k = next; }
        if (u32(r[3]) != u32(R.g.r[3]) && bad++ < 9) printf("%08X run %d: %08X, the game's %08X\n", at, n, u32(r[3]), u32(R.g.r[3]));
        for (int i = 13; i < 32; i++) if (r[i] != 0x1111111100000000ull + i) { printf("r%d is lost\n", i); return 1; }
    } printf("%08X: %ld steps for the game's %ld\n", at, steps, theirs); }
    for (auto& [at, words] : OWN) for (int n = 0; n < runs; n++) { if (at == 0x802E1C88u || at == 0x8063E0E4u) continue;
        u64 q = mix(n * 7919 + at); auto rnd = [&](u32 m) { q = mix(q); return u32(q >> 8) % m; }; const u32 B = 0x80C00000u, a = B + 0x100 + 4 * rnd(9), b = rnd(3) ? B + 0x200 + 4 * rnd(9) : a;
        for (u32 i = 0; i < 0x400; i++) M[i] = rnd(256); const float size = ldexpf(1, int(rnd(40)) - 20); const bool none3 = !rnd(30);
        for (u32 p : {a, b}) for (int i = 0; i < 3; i++) { float x = none3 ? 0 : float(int(rnd(2000001)) - 1000000) * 1e-6f * size; u32 v; memcpy(&v, &x, 4); *(u32*)ram(p + 4 * i) = __builtin_bswap32(v); }
        if (at == 0x801C1470u && none3) continue;   // no direction: not a number in both
        Run R(L, none, 1); for (u32 i = 0; i < 0x400; i++) R.gm.w[B + i] = M[i]; for (int i = 0; i < 32; i++) { R.g.r[i] = i; R.g.f[i] = R.g.p[i] = i; } R.g.cr = 0; R.g.ca = 0; R.g.gk = 0; for (u32& x : R.g.gq) x = 0;
        const float in = rnd(10) ? of(a) * of(a) : of(a); R.g.r[1] = 0x80CF0000u; R.g.r[2] = game::SDA2; R.g.r[13] = game::SDA; R.g.lr = 0x80000100u; R.g.r[3] = a; R.g.r[4] = b; R.g.f[1] = R.g.p[1] = in;
        for (u32 pc = at, k = 0; pc != 0x80000100u && k < 999; k++) { pc = R.guest(pc); R.gw.clear(); }
        // ours
        u64 r[32] = {}; double f[32] = {}; uint8_t v[32][16]; memset(v, 0xAB, sizeof v); int cr = 0; r[3] = a | 7ull << 32; r[4] = b | 7ull << 32; f[1] = in; bool ended = false;
        auto vf = [&](int k, int i) { u32 x; memcpy(&x, v[k] + 4 * i, 4); x = __builtin_bswap32(x); float y; memcpy(&y, &x, 4); return y; }; auto sf = [&](int k, int i, float y) { u32 x; memcpy(&x, &y, 4); x = __builtin_bswap32(x); memcpy(v[k] + 4 * i, &x, 4); };
        for (u32 w : words) {
            const int op = w >> 26, D = w >> 21 & 31, A = w >> 16 & 31, C = w >> 11 & 31, E = w >> 6 & 31, x = w >> 1 & 1023; const int im = int16_t(w);
            if (w == 0x4E800020u) { ended = true; break; } if (w == 0x4C810020u) { if (cr != 4) { ended = true; break; } continue; }
            if (op == 30) { r[A] = r[D] & 0xFFFFFFFFu; continue; } if (op == 14) { r[D] = (A ? r[A] : 0) + im; continue; }
            if (op == 48) { f[D] = A == 13 && im == 29752 ? 1.0 : of(u32(r[A] + im)); if (r[A] >> 32) goto wrong; continue; }
            if (op == 63 && x == 0) { cr = f[A] < f[C] ? 8 : f[A] > f[C] ? 4 : 2; continue; }
            if (op == 59) { const int y = x & 31; float z; if (y == 18) z = float(f[A]) / float(f[C]); else if (y == 20) z = float(f[A]) - float(f[C]); else if (y == 21) z = float(f[A]) + float(f[C]); else if (y == 22) z = sqrtf(float(f[C])); else if (y == 25) z = float(f[A]) * float(f[E]); else if (y == 29) z = fmaf(f[A], f[E], f[C]); else goto wrong; f[D] = z; continue; }
            if (op == 31) { const u64 ea = (A ? r[A] : 0) + r[C]; const u32 e = u32(ea), n3 = e & 15; if (ea >> 32) goto wrong;
                if (x == 519) { memset(v[D], 0, 16); memcpy(v[D], ram(e), 16 - n3); } else if (x == 551) { memset(v[D], 0, 16); if (n3) memcpy(v[D] + 16 - n3, ram(e - n3), n3); }
                else if (x == 38) { for (int i = 0; i < 16; i++) v[D][i] = 16 - n3 + i; } else if (x == 199) memcpy(ram(e & ~3u), v[D] + (n3 & 12), 4); else goto wrong; continue; }
            if (op == 4) { uint8_t t[16]; float z[4]; const int six = w & 63, eleven = w & 2047;
                if (six == 46) { for (int i = 0; i < 4; i++) z[i] = fmaf(vf(A, i), vf(E, i), vf(C, i)); for (int i = 0; i < 4; i++) sf(D, i, z[i]); }
                else if (six == 47) { for (int i = 0; i < 4; i++) z[i] = -fmaf(vf(A, i), vf(E, i), -vf(C, i)); for (int i = 0; i < 4; i++) sf(D, i, z[i]); }
                else if (six == 44) { for (int i = 0; i < 16; i++) t[i] = i + E < 16 ? v[A][i + E] : v[C][i + E - 16]; memcpy(v[D], t, 16); }
                else if (six == 43) { for (int i = 0; i < 16; i++) { const int k = v[E][i] & 31; t[i] = k < 16 ? v[A][k] : v[C][k - 16]; } memcpy(v[D], t, 16); }
                else if (eleven == 908) { u32 y = __builtin_bswap32(u32(int(A << 27) >> 27)); for (int i = 0; i < 4; i++) memcpy(v[D] + 4 * i, &y, 4); }
                else if (eleven == 1156) { for (int i = 0; i < 16; i++) v[D][i] = v[A][i] | v[C][i]; }
                else if (eleven == 388) { for (int i = 0; i < 4; i++) { u32 y, s; memcpy(&y, v[A] + 4 * i, 4); memcpy(&s, v[C] + 4 * i, 4); y = __builtin_bswap32(__builtin_bswap32(y) << (__builtin_bswap32(s) & 31)); memcpy(t + 4 * i, &y, 4); } memcpy(v[D], t, 16); }
                else if (eleven == 842) { for (int i = 0; i < 4; i++) { u32 y; memcpy(&y, v[C] + 4 * i, 4); z[i] = ldexpf(float(int(__builtin_bswap32(y))), -A); } for (int i = 0; i < 4; i++) sf(D, i, z[i]); }
                else if (eleven == 10) { for (int i = 0; i < 4; i++) z[i] = vf(A, i) + vf(C, i); for (int i = 0; i < 4; i++) sf(D, i, z[i]); }
                else if (eleven == 330) { for (int i = 0; i < 4; i++) z[i] = 1 / sqrtf(vf(C, i)) * (1 + (int(rnd(3)) - 1) / 4096.0f); for (int i = 0; i < 4; i++) sf(D, i, z[i]); }   // a guess, as good as it is promised to be
                else if (eleven == 652) { memcpy(t, v[C] + 4 * (A & 3), 4); for (int i = 0; i < 4; i++) memcpy(v[D] + 4 * i, t, 4); }
                else goto wrong; continue; }
            wrong: printf("%08X: the word %08X is not one of those known, or a place is not one\n", at, w); return 1;
        }
        if (!ended) { printf("%08X runs on\n", at); return 1; }
        auto far = [&](double x, double y) { const double e = x == y ? 0 : fabs(x - y) / fabs(y); if (e > worst) worst = e; return !(e < 3e-7); };
        if (at == 0x801C1470u) { for (u32 i = 0; i < 0x400; i++) { const u32 p = B + i; if (p >= b && p < b + 12) { if (p % 4) continue; u32 x = 0; for (int k = 0; k < 4; k++) x = x << 8 | R.gm.w[p + k]; float y; memcpy(&y, &x, 4); if (far(of(p), y) && bad++ < 9) printf("direction %d: %.9g, the game's %.9g\n", n, of(p), y); } else if (R.gm.w[p] != M[i] && bad++ < 9) printf("direction %d writes at %u\n", n, i); } }
        else if (far(f[1], R.g.f[1]) && bad++ < 9) printf("%08X run %d: %.9g, the game's %.9g\n", at, n, f[1], R.g.f[1]);
    }
    printf("ours in the place of small functions: %d wrong in %zu x %d runs, at most %.1e off\n", bad, OWN.size(), runs, worst); return bad != 0;
}
