// The shaking of pads.cpp against made-up movements: what has to count and what must not
#include <cmath>
#include <cstdio>
#include <functional>
static constexpr float FORCE[] = {0, 1.6f, 1.1f, 0.7f}; static constexpr int PICTURES = 8;
static int spins(float need, float seconds, const std::function<void(float, float*)>& at) {
    bool still = false, was = false; int shaken = 0, n = 0;
    for (int i = 0; i < int(seconds * 60); i++) {
        float a[3]; at(i / 60.0f, a);
        for (float& v : a) { int r = 512 + int(v * 113); r = r < 0 ? 0 : r > 1023 ? 1023 : r; v = (r - 512) / 113.0f; }
        const float force = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) - 1.0f;
        if (shaken) shaken--;
        if (force < need * 0.4f) still = true; else if (force > need && still && !shaken) { still = false; shaken = PICTURES; }
        const bool now = shaken > PICTURES / 2; n += now && !was; was = now;
    }
    return n;
}
int main() {
    int bad = 0;
    auto check = [&](const char* what, int level, float s, int least, int most, const std::function<void(float, float*)>& f) { const int n = spins(FORCE[level], s, f); const bool ok = n >= least && n <= most; bad += !ok; printf("%s %s, level %d: %d\n", ok ? "ok  " : "BAD ", what, level, n); };
    for (int l = 1; l <= 3; l++) {
        check("lying still", l, 10, 0, 0, [](float, float* a) { a[0] = 0; a[1] = -1; a[2] = 0; });
        check("turned over and over, once a second", l, 10, 0, 0, [](float t, float* a) { a[0] = std::sin(6.283f * t); a[1] = -std::cos(6.283f * t); a[2] = 0; });
        check("hands that tremble, 0.25 g", l, 10, 0, 0, [](float t, float* a) { a[0] = 0.25f * std::sin(50 * t); a[1] = -1 - 0.25f * std::cos(43 * t); a[2] = 0; });
        check("one jerk of 3 g", l, 3, 1, 2, [](float t, float* a) { a[0] = t > 1 && t < 1.12f ? 3 * std::sin((t - 1) / 0.12f * 3.1416f) : 0; a[1] = -1; a[2] = 0; });
        check("shaken for two seconds, 4 times a second, 3 g", l, 2, 6, 17, [](float t, float* a) { a[0] = 0; a[1] = -1; a[2] = 3 * std::sin(25.1f * t); });
    }
    check("shaken lightly, 1.6 g", 3, 2, 4, 17, [](float t, float* a) { a[0] = 1.6f * std::sin(25.1f * t); a[1] = -1; a[2] = 0; });
    printf("%d wrong\n", bad); return bad != 0;
}
