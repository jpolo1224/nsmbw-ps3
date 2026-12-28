// ahead <rounds> <level.ev>... [-- <level.ev>...]: which of the game's loads could ask for something else that is needed soon after.
// The files come from tools/events.py. For every load that waits for memory, the loads before it at a fixed distance
// from it are counted; the best one is taken, everything is gone through again, and so on. What comes out: place, distance,
// cycles saved in each level (of those after -- as well, which were not looked at). USE=<file>: begin with those of a list.
// The model: 32 KB with 4 ways, 256 KB with 8 (half of what a PS3 has: ours needs some too), 40 and 450 cycles; asking costs 4.
// MANY=<n>: n at a time, for the many small ones. clang++ -O3 -std=c++17 -o out/ahead tools/ahead.cpp
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <unordered_map>
#include <vector>
using namespace std; using u32 = uint32_t; using u64 = uint64_t;
struct Ev { u32 kind, pc, a, w; };
struct Level { const char* name; vector<Ev> e; vector<float> wait, at; vector<vector<u32>> lines; };   // per load that waited: how long, and when
template <int WAYS> struct Cache { u32 sets; vector<u32> t; explicit Cache(u32 size) : sets(size / 128 / WAYS), t(sets * WAYS, ~0u) {}
    bool touch(u32 line, bool make = true) { u32* s = &t[line % sets * WAYS]; for (int i = 0; i < WAYS; i++) if (s[i] == line) { for (; i; i--) s[i] = s[i - 1]; s[0] = line; return true; } if (make) { for (int i = WAYS - 1; i; i--) s[i] = s[i - 1]; s[0] = line; } return false; } };
using Asks = unordered_map<u32, vector<int>>;
static double run(Level& l, const Asks& asks, bool keep) {
    Cache<4> d1(32 << 10); Cache<8> l2(256 << 10); Cache<2> i1(32 << 10); double clock = 0; unordered_map<u32, double> ready; ready.reserve(1 << 14);
    if (keep) { l.wait.assign(l.e.size(), 0); l.at.assign(l.e.size(), 0); }
    auto ask = [&](u32 a) { const u32 line = a >> 7; if (d1.touch(line)) return; ready[line] = clock + (l2.touch(line) ? 40 : 450); };
    for (size_t i = 0; i < l.e.size(); i++) {
        const Ev& e = l.e[i]; clock += e.w / 10.0; const u32 line = e.a >> 7; const double was = clock;
        if (e.kind == 2) { ask(e.a); continue; }
        if (e.kind == 3) { if (!i1.touch(e.a)) clock += l2.touch(e.a) ? 40 : 450; continue; }
        if (auto w = asks.find(e.pc); w != asks.end()) for (int d : w->second) { clock += 4; ask(e.a + d); }
        if (e.kind == 1) { d1.touch(line, false); l2.touch(line); continue; }
        if (d1.touch(line)) { auto r = ready.find(line); if (r != ready.end()) { clock = max(clock, r->second); ready.erase(r); } } else clock += l2.touch(line) ? 40 : 450;
        if (keep) { l.wait[i] = float(clock - was); l.at[i] = float(was); }
    }
    return clock;
}
int main(int c, char** v) {
    const int rounds = atoi(v[1]); vector<Level> L; size_t learn = 0; bool seen = false;
    for (int i = 2; i < c; i++) { if (!strcmp(v[i], "--")) { learn = L.size(); seen = true; continue; } Level l{v[i], {}, {}, {}, {}}; FILE* f = fopen(v[i], "rb"); fseek(f, 0, SEEK_END); l.e.resize(ftell(f) / 16); rewind(f); if (fread(l.e.data(), 16, l.e.size(), f) != l.e.size()) return 1; fclose(f); L.push_back(move(l)); }
    if (!seen) learn = L.size();
    auto all = [&](const Asks& a, bool keep) { vector<double> r(L.size()); vector<thread> t; for (size_t i = 0; i < L.size(); i++) t.emplace_back([&, i] { r[i] = run(L[i], a, keep); }); for (auto& x : t) x.join(); return r; };
    Asks asks; auto first = all(asks, false); 
    if (const char* u = getenv("USE")) if (FILE* f = fopen(u, "r")) { char s[200]; unsigned p; int d; while (fgets(s, sizeof s, f)) if (sscanf(s, "%x %d", &p, &d) == 2) asks[p].push_back(d); fclose(f); }
    auto now = all(asks, true); const auto begin = first; vector<u64> dead;
    for (int n = 0; n < rounds; n++) {
        struct Of { double gain = 0; }; vector<unordered_map<u64, double>> g(learn); unordered_map<u32, double> times; vector<thread> t;
        for (size_t i = 0; i < learn; i++) t.emplace_back([&, i] { Level& l = L[i]; auto& G = g[i]; vector<u32> ld; vector<u64> had; ld.reserve(l.e.size());
            for (u32 k = 0; k < l.e.size(); k++) { if (l.e[k].kind > 1) continue;
                if (!l.e[k].kind && l.wait[k] >= 100) { had.clear(); int back = 0;
                    for (size_t q = ld.size(); q-- && back < 260; back++) { const Ev& e = l.e[ld[q]]; const float lead = l.at[k] - l.at[ld[q]]; if (l.at[ld[q]] == 0) continue; if (lead > 20000) break; const int d = int(l.e[k].a - e.a); if (d > 30000 || d < -30000 || lead < 60) continue;
                        const u64 key = u64(e.pc) << 32 | u32(d); if (find(had.begin(), had.end(), key) != had.end()) continue; had.push_back(key); G[key] += min(double(l.wait[k]), double(lead)); } }
                if (!l.e[k].kind && l.e[k].pc) ld.push_back(k); } });
        for (auto& x : t) x.join();
        unordered_map<u64, double> sum; for (auto& G : g) for (auto& e : G) if (e.second > (getenv("MANY") ? 300 : 700)) sum[e.first] += e.second;
        unordered_map<u32, u32> ran; for (size_t i = 0; i < learn; i++) for (auto& e : L[i].e) if (!e.kind) ran[e.pc]++;
        vector<pair<double, u64>> o; for (auto& e : sum) { const double net = e.second - 4.0 * ran[u32(e.first >> 32)] - (getenv("MANY") ? 30.0 * double(learn) : 0); if (net > (getenv("MANY") ? 1500 : 2500) && find(dead.begin(), dead.end(), e.first) == dead.end()) o.push_back({net, e.first}); } sort(o.rbegin(), o.rend()); if (o.empty()) break;
        // MANY=<n>: that many at a time, all or none (halves of it when they do not help); for the many small ones
        if (const char* many = getenv("MANY")) { vector<pair<double, u64>> top; vector<u32> had;
            for (auto& x : o) { const u32 p = u32(x.second >> 32); if (find(had.begin(), had.end(), p) != had.end()) continue; auto w = asks.find(p); if (w != asks.end() && w->second.size() >= 3) continue; had.push_back(p); top.push_back(x); if (top.size() == size_t(atoi(many))) break; }
            if (top.empty()) break;
            auto sift = [&](auto& self, size_t a, size_t b) -> void { Asks add = asks; for (size_t q = a; q < b; q++) add[u32(top[q].second >> 32)].push_back(int(u32(top[q].second))); auto with = all(add, false); double s = 0; for (size_t i = 0; i < learn; i++) s += now[i] - with[i];
                if (s > (600.0 + 30.0 * double(learn)) * double(b - a)) { asks = add; now = with; return; } if (b - a <= 2) { for (size_t q = a; q < b; q++) dead.push_back(top[q].second); return; } self(self, a, (a + b) / 2); self(self, (a + b) / 2, b); };
            sift(sift, 0, top.size()); now = all(asks, true); fprintf(stderr, "round %d:", n); for (size_t i = 0; i < L.size(); i++) fprintf(stderr, "%s %.3f", i == learn ? " |" : "", now[i] / 3.2e6); fputs("\n", stderr); continue; }
        // the best few, gone through in full
        vector<pair<double, u64>> top, good; for (auto& x : o) { bool near = false; for (auto& y : top) if (y.second >> 32 == x.second >> 32 && abs(int(u32(y.second)) - int(u32(x.second))) < 64) near = true; if (!near) top.push_back(x); if (top.size() == 8) break; }
        auto worth = [&](u64 which, vector<double>& r) { Asks a = asks; a[u32(which >> 32)].push_back(int(u32(which))); r = all(a, false); double s = 0, worst = 0; for (size_t i = 0; i < learn; i++) { s += now[i] - r[i]; worst = min(worst, now[i] - r[i]); } return worst > -1500 ? s : -1; };
        vector<double> with; for (auto& x : top) { const double s = worth(x.second, with); if (s > 1500 * double(learn) / 2) good.push_back({s, x.second}); else dead.push_back(x.second); } sort(good.rbegin(), good.rend());
        // those that still help when the ones before are there
        size_t took = 0; for (auto& x : good) { if (took == 3) break; const double s = worth(x.second, with); if (s < x.first * .8) continue; took++;
            asks[u32(x.second >> 32)].push_back(int(u32(x.second))); printf("%08X %6d  ", u32(x.second >> 32), int(u32(x.second))); for (size_t i = 0; i < L.size(); i++) printf("%s%7.0f", i == learn ? "  | " : " ", now[i] - with[i]); puts(""); fflush(stdout); now = with; }
        now = all(asks, true);
    }
    if (getenv("MANY")) for (auto& w : asks) for (int d : w.second) printf("%08X %6d\n", w.first, d);
    for (size_t i = 0; i < L.size(); i++) fprintf(stderr, "%s%s: %.3f ms -> %.3f ms\n", i >= learn ? "(not looked at) " : "", L[i].name, begin[i] / 3.2e6, now[i] / 3.2e6);
}
