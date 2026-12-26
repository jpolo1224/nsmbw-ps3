// The order of the instructions between two jumps. A PS3 begins them strictly one after the other and waits for each result:
// 10 cycles for a float, and long for reading what was only just written. The Wii's compiler counted on shorter waits. Nothing
// changes in what is calculated: only what does not depend on each other changes places. Stores stay in their order.
#include "lift.h"
#include "../ppu.h"
#include <algorithm>
using u32 = uint32_t;
static bool ours(const Ppu& p) { return p.base == 13 && p.index < 0 && p.off >= ctx::BASE && p.off < ctx::BASE + int(ctx::SIZE); }  // the block no pointer of the game's leads to
constexpr int AGAIN = 40;       // until something written can be read again
struct Edge { int to, wait; };
// how long a row takes in this order, and with `least` the row a PS3 gets through soonest
static int run(const std::vector<Ppu>& v, const std::vector<std::vector<Edge>>& after, const std::vector<int>* order, std::vector<int>* made) {
    const int n = int(v.size()); std::vector<int> ready(n, 0), left(n, 0), path(n, 0); std::vector<char> done(n, 0);
    for (int i = 0; i < n; i++) for (auto& e : after[i]) left[e.to]++;
    for (int i = n - 1; i >= 0; i--) { path[i] = (v[i].w >> 32 || v[i].w || v[i].wx ? v[i].lat : 1) + v[i].more; for (auto& e : after[i]) path[i] = std::max(path[i], e.wait + v[i].more + path[e.to]); }
    int now = 0, end = 0; bool second = false; char unit = 0;
    for (int m = 0; m < n; m++) {
        int best = -1, at = 0;
        auto when = [&](int i) { int t = second && v[i].unit != unit ? now : second ? now + 1 : now; return std::max(t, ready[i]); };
        if (order) { best = (*order)[m]; at = when(best); }
        else for (int i = 0; i < n; i++) if (!done[i] && !left[i]) { const int t = when(i); if (best < 0 || t < at || (t == at && path[i] > path[best])) best = i, at = t; }
        if (made) made->push_back(best);
        const bool pair = second && at == now; done[best] = 1; now = at;
        for (auto& e : after[best]) { left[e.to]--; ready[e.to] = std::max(ready[e.to], at + e.wait + v[best].more); }
        end = std::max(end, at + v[best].more + (v[best].w || v[best].wx ? std::min(v[best].lat, 10) : 1));     // what comes behind may want it
        if (pair) { now++; second = false; } else { second = true; unit = v[best].unit; }
        if (v[best].more) { now += v[best].more; second = false; }
    }
    return end;
}
bool reorder(std::vector<Lift::Op*>& row, std::vector<int>& to) {
    const int n = int(row.size()); if (n < 3) return false;
    std::vector<Ppu> v; for (auto* o : row) v.push_back(Ppu::of(o->w));
    std::vector<std::vector<Edge>> after(n); int ver[32] = {}; std::vector<int> vb(n), vi(n); std::vector<int> old(n);
    for (int i = 0; i < n; i++) {
        old[i] = i; vb[i] = v[i].base >= 0 ? ver[v[i].base] : 0; vi[i] = v[i].index >= 0 ? ver[v[i].index] : 0;
        for (int j = i - 1; j >= 0; j--) {
            const Ppu &a = v[j], &b = v[i]; int wait = -1;
            if ((a.w & b.r) || (a.wx & b.rx)) wait = a.lat;
            if ((a.w & b.w) || (a.wx & b.wx) || (a.r & b.w) || (a.rx & b.wx)) wait = std::max(wait, 0);
            const bool ma = a.load || a.store, mb = b.load || b.store;
            if (ma && mb && (a.store || b.store)) {
                const bool same = a.base == b.base && vb[j] == vb[i] && a.index == b.index && (a.index < 0 || vi[j] == vi[i]);
                const bool apart = same ? a.off + a.size <= b.off || b.off + b.size <= a.off : ours(a) != ours(b);
                if (a.store && b.store) { if (!(apart && ours(a) != ours(b))) wait = std::max(wait, 0); }
                else if (!apart) wait = std::max(wait, a.store && same ? AGAIN : 0);
            }
            if (wait >= 0) after[j].push_back({i, wait});
        }
        for (int r = 0; r < 32; r++) if (v[i].w >> r & 1) ver[r]++;
    }
    std::vector<int> made; const int was = run(v, after, &old, nullptr), is = run(v, after, nullptr, &made);
    if (is >= was) return false;
    to = made; return true;
}
