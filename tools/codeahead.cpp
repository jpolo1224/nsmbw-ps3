// codeahead <rounds> <x.ev>... [-- <x.ev>...]: which pieces of the game's code could ask for code that is needed soon after and comes
// from far, or for the place where a jump through a register looks up its target (tools/lookups.py), or for data that always lies at the same place. The files come from tools/events.py. What comes out: the piece that asks, the piece asked for, which of its
// lines, and cycles saved in each recording (of those after -- as well, which were not looked at).
// Same model as tools/ahead.cpp; asking costs 6, and 45 for the room it takes in each recording it runs in (the address in two halves, then dcbt, which fills the cache for data and the big one).
// clang++ -O3 -std=c++17 -o out/codeahead tools/codeahead.cpp
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
using namespace std; using u32 = uint32_t; using u64 = uint64_t;
struct Ev { u32 kind, pc, a, w; };
struct Run { const char* name; vector<Ev> e; vector<float> wait, at; };
template <int WAYS> struct Cache { u32 sets; vector<u32> t; explicit Cache(u32 size) : sets(size / 128 / WAYS), t(sets * WAYS, ~0u) {}
    bool touch(u32 line, bool make = true) { u32* s = &t[line % sets * WAYS]; for (int i = 0; i < WAYS; i++) if (s[i] == line) { for (; i; i--) s[i] = s[i - 1]; s[0] = line; return true; } if (make) { for (int i = WAYS - 1; i; i--) s[i] = s[i - 1]; s[0] = line; } return false; } };
using Asks = unordered_map<u32, vector<u32>>;       // piece -> lines
static constexpr u32 FIXED = 0x80B90000;      // what lies behind this may lie elsewhere every time
static unordered_map<u32, vector<int>> DIST;     // USE=<list from tools/ahead.cpp>: what is asked for by distance as well
static const double ROOM = getenv("ROOM") ? atof(getenv("ROOM")) : 1500;     // cycles all recordings together have to gain by one
static const size_t LIMIT = getenv("LIMIT") ? atoi(getenv("LIMIT")) : 0;       // so many on their way at once, the next one waits; 0: any number
static bool NEXT = false;       // does the processor fetch the next line by itself? Not known for certain: NEXT=1 supposes so
static double run(Run& l, const Asks& asks, bool keep, double* code = nullptr) {
    Cache<4> d1(32 << 10); Cache<8> l2(256 << 10); Cache<2> i1(32 << 10); double clock = 0, far = 0; unordered_map<u32, double> ready; ready.reserve(1 << 14); u32 piece = 0;
    deque<double> way; const auto from_far = [&] { if (LIMIT) { while (!way.empty() && way.front() <= clock) way.pop_front(); if (way.size() >= LIMIT) { clock = way.front(); way.pop_front(); } way.push_back(clock + 450); } return clock + 450; };
    if (keep) { l.wait.assign(l.e.size(), 0); l.at.assign(l.e.size(), 0); }
    for (size_t i = 0; i < l.e.size(); i++) {
        const Ev& e = l.e[i]; clock += e.w / 10.0;
        if (e.kind == 3) {
            const double was = clock;
            if (!i1.touch(e.a)) { auto r = ready.find(e.a); const bool had = l2.touch(e.a); double t = had ? 40 : 450; if (had && r != ready.end()) t = max(40.0, r->second - clock); clock += t; far += t; if (NEXT && !l2.touch(e.a + 1)) ready[e.a + 1] = clock + 450; }
            if (keep) { l.wait[i] = float(clock - was); l.at[i] = float(was); }
            if (e.pc != piece || (i && l.e[i - 1].kind != 3)) { piece = e.pc; if (auto w = asks.find(e.pc); w != asks.end()) for (u32 x : w->second) { clock += 6; d1.touch(x); if (!l2.touch(x)) ready[x] = from_far(); } }
            continue; }
        const u32 line = e.a >> 7;
        if (e.kind == 4) { const double was = clock; if (d1.touch(line)) { auto r = ready.find(line); if (r != ready.end()) { clock = max(clock, r->second); ready.erase(r); } } else clock += l2.touch(line) ? 40 : 450; far += clock - was; if (keep) { l.wait[i] = float(clock - was); l.at[i] = float(was); } continue; }
        if (e.kind == 2) { if (!d1.touch(line)) ready[line] = l2.touch(line) ? clock + 40 : from_far(); continue; }
        if (e.kind == 0) if (auto w = DIST.find(e.pc); w != DIST.end()) for (int d : w->second) { clock += 4; const u32 x = (e.a + d) >> 7; if (!d1.touch(x)) ready[x] = l2.touch(x) ? clock + 40 : from_far(); }
        if (e.kind == 1) { d1.touch(line, false); l2.touch(line); continue; }
        const double was = clock; if (d1.touch(line)) { auto r = ready.find(line); if (r != ready.end()) { clock = max(clock, r->second); ready.erase(r); } } else clock += l2.touch(line) ? 40 : 450;
        if (keep) { l.wait[i] = float(clock - was); l.at[i] = float(was); }
    }
    if (code) *code = far; return clock;
}
int main(int c, char** v) {
    NEXT = getenv("NEXT") != nullptr; const int rounds = atoi(v[1]); vector<Run> L; size_t learn = 0; bool seen = false;
    for (int i = 2; i < c; i++) { if (!strcmp(v[i], "--")) { learn = L.size(); seen = true; continue; } Run l{v[i], {}, {}, {}}; FILE* f = fopen(v[i], "rb"); if (!f) return 1; fseek(f, 0, SEEK_END); l.e.resize(ftell(f) / 16); rewind(f); if (fread(l.e.data(), 16, l.e.size(), f) != l.e.size()) return 1; fclose(f); L.push_back(std::move(l)); }
    if (!seen) learn = L.size();
    if (const char* u = getenv("USE")) if (FILE* f = fopen(u, "r")) { char s[200]; unsigned p; int d; while (fgets(s, sizeof s, f)) if (sscanf(s, "%x %d", &p, &d) == 2) DIST[p].push_back(d); fclose(f); }
    unordered_map<u32, u32> first; for (auto& l : L) for (size_t i = 0; i < l.e.size(); i++) if (l.e[i].kind == 3) { auto e = first.emplace(l.e[i].pc, l.e[i].a).first; e->second = min(e->second, l.e[i].a); }
    auto all = [&](const Asks& a, bool keep, vector<double>* code = nullptr) { vector<double> r(L.size()); if (code) code->resize(L.size()); vector<thread> t; for (size_t i = 0; i < L.size(); i++) t.emplace_back([&, i] { r[i] = run(L[i], a, keep, code ? &(*code)[i] : nullptr); }); for (auto& x : t) x.join(); return r; };
    Asks asks; if (const char* u = getenv("HAVE")) if (FILE* f = fopen(u, "r")) {      // begin with a list this made
        char s[200]; unsigned p, a, n; while (fgets(s, sizeof s, f)) if (sscanf(s, "%x look-up %x", &p, &a) == 2) asks[p].push_back(a >> 7); else if (sscanf(s, "%x %x %u", &p, &a, &n) == 3 && first.count(a)) asks[p].push_back(first[a] + n); fclose(f); }
    vector<double> code0, code1; auto begin = all(asks, true, &code0), now = begin; unordered_set<u64> dead; int taken = 0;
    for (int n = 0; n < rounds; n++) {
        unordered_map<u64, double> sum; unordered_map<u32, u32> ran, in; unordered_map<u32, size_t> seenin;
        for (size_t i = 0; i < learn; i++) { auto& l = L[i]; deque<size_t> back; u32 last = 0;
            for (size_t k = 0; k < l.e.size(); k++) { const Ev& e = l.e[k]; const bool look = e.kind == 4 || e.kind == 0; if (e.kind != 3 && !look) continue; if (look && (e.a >= FIXED || l.wait[k] <= 60)) continue; const u32 want = look ? e.a >> 7 : e.a; const bool fresh = !look && (e.pc != last || !k || l.e[k - 1].kind != 3); if (!look) last = e.pc;
                if (l.wait[k] > 60) { vector<u32> had; for (size_t q = back.size(); q--;) { const Ev& b = l.e[back[q]]; const float lead = l.at[k] - l.at[back[q]]; if (lead > 4000) break; if (!look && b.pc == e.pc && b.a == e.a) continue; if (find(had.begin(), had.end(), b.pc) != had.end()) continue; had.push_back(b.pc); sum[u64(b.pc) << 32 | want] += min(l.wait[k] - 40.f, lead); } }
                if (fresh) { ran[e.pc]++; if (seenin[e.pc] != i + 1) { seenin[e.pc] = i + 1; in[e.pc]++; } back.push_back(k); if (back.size() > 60) back.pop_front(); } } }
        vector<pair<double, u64>> o; for (auto& e : sum) { const double net = e.second - 6.0 * ran[u32(e.first >> 32)] - 45.0 * in[u32(e.first >> 32)]; if (net > ROOM) o.push_back({net, e.first}); } sort(o.rbegin(), o.rend());
        // the best one for each line, many at a time: they hardly touch each other
        vector<u32> lines; Asks add = asks; vector<pair<u64, double>> put; for (auto& x : o) { const u32 p = u32(x.second >> 32), a = u32(x.second); if (find(lines.begin(), lines.end(), a) != lines.end() || dead.count(x.second)) continue; auto& w = add[p]; if (w.size() >= 4 || find(w.begin(), w.end(), a) != w.end()) continue; lines.push_back(a); w.push_back(a); put.push_back({x.second, x.first}); if (put.size() == size_t(getenv("MANY") ? atoi(getenv("MANY")) : 60)) break; }
        if (put.empty()) break;
        auto sift = [&](auto& self, size_t a, size_t b) -> void { Asks more = asks; for (size_t q = a; q < b; q++) more[u32(put[q].first >> 32)].push_back(u32(put[q].first)); auto with = all(more, false); double s = 0; for (size_t i = 0; i < learn; i++) s += now[i] - with[i];
            double least = 0; for (size_t q = a; q < b; q++) least += ROOM * .4 + 45.0 * in[u32(put[q].first >> 32)];
            if (s > least) { asks = more; now = with; taken += b - a; return; } if (b - a <= 8) { for (size_t q = a; q < b; q++) dead.insert(put[q].first); return; } self(self, a, (a + b) / 2); self(self, (a + b) / 2, b); };
        sift(sift, 0, put.size()); now = all(asks, true); fprintf(stderr, "round %d: %zu more,", n, put.size()); for (size_t i = 0; i < L.size(); i++) fprintf(stderr, "%s %.3f", i == learn ? " |" : "", now[i] / 3.2e6); fputs("\n", stderr);
    }
    all(asks, false, &code1); unordered_map<u32, u32> own; for (auto& l : L) for (auto& e : l.e) if (e.kind == 3) { auto it = own.find(e.a); if (it == own.end() || first[e.pc] == e.a) own[e.a] = e.pc; }
    for (auto& w : asks) for (u32 a : w.second) if (a >= 0x80000000u >> 7) printf("%08X look-up %08X\n", w.first, a << 7); else printf("%08X %08X %u\n", w.first, own[a], a - first[own[a]]);
    for (size_t i = 0; i < L.size(); i++) fprintf(stderr, "%s%s: %.3f -> %.3f ms, waiting for code %.3f -> %.3f\n", i >= learn ? "(not looked at) " : "", L[i].name, begin[i] / 3.2e6, now[i] / 3.2e6, code0[i] / 3.2e6, code1[i] / 3.2e6);
}
