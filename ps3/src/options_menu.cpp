// The Options menu in the pause window and on the map: the PC port's own (its nsmbw_options_menu.cpp: the window, the
// rows, the sounds, how the game is held still), with a controller in place of mouse and keyboard and the settings a
// PS3 has. Everything it draws comes from the player's disc.
#include "controls.h"
#include "hd_textures.h"
#include "overlay.h"
#include "ps3_runtime.h"
#include "memory.h"
#include "nsmbw_va.h"
#include "nsmbw_course_records.h"
#include "nsmbw_death_counter.h"
#include "nsmbw_level_timer.h"
#include "nsmbw_menu_art.h"
#include "nsmbw_menu_draw.h"
#include "nsmbw_menu_text.h"
#include "nsmbw_title_biome.h"
#include "settings_overlay.h"
#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <vector>
#include <unistd.h>

extern "C" uint64_t mkw_renderer_frames(void);
void settings_start();
int settings_height(); void settings_set_height(int); bool settings_four_three(); void settings_set_four_three(bool); bool settings_soft(); void settings_set_soft(bool);
extern "C" int ps3_four_three(void);

namespace {
namespace art = nsmbw_menu_art;
namespace draw = nsmbw_menu_draw;
namespace settings = settings_overlay::settings;
using draw::Align;
using draw::Rgb;
using nsmbw_menu_text::Fmt;
using nsmbw_menu_text::T;

constexpr std::array<const char*, 5> kTabs = {"Gameplay", "Graphics", "Input", "Audio", "System"};
enum { kGameplay, kGraphics, kInput, kAudio, kSystem };
constexpr int kRowsShown = 5;
float RowY(int k) { return 50.0f - 30.0f * float(k); }
struct Layout { float left = -262, right = 262, bx0 = 60, bx1 = 262, sep = 270, tabs = 512; float bcx() const { return (bx0 + bx1) / 2; } };

enum class Kind { Picker, Toggle, Slider, Action };
struct Row {
    std::string label;
    Kind kind = Kind::Picker;
    std::vector<std::string> options;
    int value = 0;
    std::function<void(int)> set;
    std::string note;
    int button = -1;  // the controller's button to show in front of the label
};
struct State {
    bool open = false, closing = false, fromPause = false, press = false, quitArmed = false, onRight = false;
    float openedAt = 0, closingAt = 0;
    std::function<void()> after; float afterAt = 0;
    int tab = 0, player = 0;
    std::array<int, kTabs.size()> focus{}, scroll{};
} g;
bool s_wanted, s_back;  // from the pause window, and back to it
std::vector<int32_t> s_sounds; int64_t s_soundPause = -1;

std::vector<Row> BuildRows(int tab) {
    std::vector<Row> rows;
    const auto toggle = [&](const char* label, bool on, void (*set)(bool) noexcept, const char* note = "") { rows.push_back({T(label), Kind::Toggle, {}, on, [set](int v) { set(v != 0); }, note[0] ? T(note) : ""}); };
    switch (tab) {
    case kGameplay:
        toggle("Infinite lives", settings::InfiniteLives(), settings::SetInfiniteLives, "On: losing a life doesn't lower your lives");
        toggle("Unlimited time", settings::UnlimitedTime(), settings::SetUnlimitedTime, "On: the course clock doesn't count down");
        toggle("Power-up freeze", settings::PowerUpFreeze(), settings::SetPowerUpFreeze, "Off: the level keeps moving while Mario changes size");
        toggle("Player collision", settings::PlayerCollision(), settings::SetPlayerCollision, "Off: players pass through each other");
        rows.push_back({T("Death counter"), Kind::Picker, {T("Off"), T("This level"), T("All levels")}, !settings::DeathCounter() ? 0 : settings::DeathCounterAllLevels() ? 2 : 1,
                        [](int v) { settings::SetDeathCounter(v != 0); if (v) settings::SetDeathCounterAllLevels(v == 2); }, T("This level: resets on entering another course")});
        toggle("Map: level deaths", settings::MapCourseDeaths(), settings::SetMapCourseDeaths, "Deaths in the level you stand on, on this file");
        toggle("Map: best time", settings::MapBestTime(), settings::SetMapBestTime, "Fastest run from the start to the goal pole");
        toggle("Level timer", settings::LevelTimer(), settings::SetLevelTimer, "Stops at the goal pole");
        toggle("Show coins", settings::HudCoins(), settings::SetHudCoins);
        toggle("Show Star Coins", settings::HudStarCoins(), settings::SetHudStarCoins);
        toggle("Show score", settings::HudScore(), settings::SetHudScore);
        break;
    case kGraphics: {
        static constexpr int heights[] = {480, 720, 1080};
        const int now = settings_height();
        rows.push_back({T("Resolution"), Kind::Picker, {"480p", "720p", "1080p"}, now == 480 ? 0 : now == 720 ? 1 : 2, [](int v) { settings_set_height(heights[v]); }, now == 1080 ? T("1080p asks the most of the console. 720p is the lighter choice") : ""});
        rows.push_back({T("Aspect ratio"), Kind::Picker, {"16:9", "4:3"}, settings_four_three(), [](int v) { settings_set_four_three(v != 0); }, T("Applies after a restart")});
        rows.push_back({T("Copy filter"), Kind::Toggle, {}, settings_soft(), [](int v) { settings_set_soft(v != 0); }, T("On: the softer picture of a Wii")});
        if (hd_have()) toggle("HD textures", settings::TextureReplacements(), settings::SetTextureReplacements);
        break;
    }
    case kInput: {
        const int p = g.player;
        rows.push_back({T("Motion tilt"), Kind::Picker, {T("Off"), T("Low"), T("Medium"), T("High")}, controls::tilt(p), [p](int v) { controls::setTilt(p, v); },
                        T(controls::here(p) && !controls::hasMotion(p) ? "This controller has no motion sensor" : "Roll the controller to tilt platforms")});
        rows.push_back({T("Shake to spin"), Kind::Picker, {T("Off"), T("Low"), T("Medium"), T("High")}, controls::shake(p), [p](int v) { controls::setShake(p, v); },
                        T(controls::here(p) && !controls::hasMotion(p) ? "This controller has no motion sensor" : "Shake the controller to spin and to fly with a Propeller Suit")});
        for (int b = 0; b < controls::BUTTONS; b++) {
            static const char* const name[] = {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2"};
            rows.push_back({T(name[b]), Kind::Picker, {T("Jump"), T("Run / Grab"), T("Spin"), T("Bubble"), T("Nothing"), T("Tilt left"), T("Tilt right")}, controls::action(p, b), [p, b](int v) { controls::setAction(p, b, v); }, T("What the button does in a course"), b});
        }
        rows.push_back({T("Buttons"), Kind::Action, {T("Reset")}, 0, [p](int) { controls::standard(p); }, T("Puts this player's buttons back")});
        break;
    }
    case kAudio: {
        using V = settings::Volume;
        const auto slider = [&](const char* label, V v) { rows.push_back({T(label), Kind::Slider, {}, settings::GetVolume(v), [v](int p) { settings::SetVolume(v, p); }}); };
        slider("Master", V::Master); slider("Music", V::Music); slider("Sound effects", V::SoundEffects); slider("Menu sounds", V::Ui);
        break;
    }
    case kSystem:
        if (settings::LanguageCount() > 1) {
            Row r{T("Language")};
            for (int i = 0; i < settings::LanguageCount(); i++) r.options.push_back(T(settings::LanguageLabel(i)));
            r.value = settings::LanguageIndex(); r.set = [](int v) { settings::SetLanguageIndex(v); }; r.note = T("Applies after a restart");
            rows.push_back(std::move(r));
        }
        if (nsmbw_title_biome::Available()) {
            Row r{T("Title screen")};
            for (int i = 0; i < nsmbw_title_biome::ChoiceCount(); i++) r.options.push_back(T(nsmbw_title_biome::ChoiceLabel(i)));
            r.value = nsmbw_title_biome::ChoiceIndex(); r.set = [](int v) { nsmbw_title_biome::SetChoiceIndex(v); }; r.note = T("Shown the next time the title screen loads");
            rows.push_back(std::move(r));
        }
        toggle("Show FPS", settings::ShowFps(), settings::SetShowFps);
        rows.push_back({T("Quit game"), Kind::Action, {g.quitArmed ? T("Confirm") : T("Quit")}, 0, [](int) {
            if (!g.quitArmed) { g.quitArmed = true; return; }
            controls::save(); ps3_quit("from the menu");
        }, g.quitArmed ? T("Select again to quit") : T("Progress since your last save is lost")});
        break;
    }
    return rows;
}

// Holding the game still, as the PC port does: the game's own stop word (the bits its HOME Menu and its pause in a hint
// movie set), and its framework's stop, under which everything is still drawn but nothing moves, appears or goes.
constexpr uint32_t STOP_WORD = NSMBW_VA(0x8042A228u), STOP_BITS = 0x8u | 0x4u, STOP_PROC = NSMBW_VA(0x8042A690u), PROC_BITS = 0x2u | 0x4u | 0x8u;
uint32_t s_stopAdded, s_procAdded; bool s_quiet;
void SetGameStopped(bool stop) {
    uint32_t w = 0;
    if (Memory::TryRead32(STOP_WORD, w)) {
        uint32_t next;
        if (stop) { s_stopAdded |= STOP_BITS & ~w; next = w | STOP_BITS; } else { next = w & ~s_stopAdded; s_stopAdded = 0; }
        if (next != w) Memory::TryWrite32(STOP_WORD, next);
        if (stop != s_quiet) { s_quiet = stop; s_soundPause = next; }
    }
    if (Memory::TryRead32(STOP_PROC, w)) {
        if (stop) { s_procAdded |= PROC_BITS & ~w; w |= PROC_BITS; } else { w &= ~s_procAdded; s_procAdded = 0; }
        Memory::TryWrite32(STOP_PROC, w);
    }
}

enum Sound : int32_t { kCursor = 120, kDecide = 121, kBack = 122 };
void Play(Sound s) { if (s_sounds.size() < 8) s_sounds.push_back(s); }

void Close() { if (!g.open || g.closing) return; g.closing = true; g.closingAt = draw::Now(); g.after = nullptr; controls::save(); }
void FinishClose() {
    g.open = g.closing = false; SetGameStopped(false);
    if (g.fromPause) s_back = true;
    g.fromPause = false;
}
void Open() { ps3_log("[menu] opened\n"); g.open = true; g.closing = g.quitArmed = g.onRight = false; g.openedAt = draw::Now(); g.fromPause = true; SetGameStopped(true); }

void Change(int dx, bool select) {
    std::vector<Row> rows = BuildRows(g.tab);
    if (rows.empty()) return;
    Row& r = rows[size_t(std::clamp(g.focus[size_t(g.tab)], 0, int(rows.size()) - 1))];
    switch (r.kind) {
    case Kind::Picker: { const int n = int(r.options.size()); if (n < 2) return; r.set(((r.value + dx) % n + n) % n); Play(kCursor); g.press = select; return; }
    case Kind::Toggle: r.set(!r.value); Play(select ? kDecide : kCursor); g.press = select; return;
    case Kind::Action:
        if (!select) return;
        Play(kDecide); g.press = true;
        if (g.quitArmed) { g.after = [set = r.set] { set(0); }; g.afterAt = draw::Now() + 8; } else r.set(0);
        return;
    case Kind::Slider: if (!select) { const int v = std::clamp(r.value + dx * 5, 0, 100); if (v != r.value) { r.set(v); Play(kCursor); } } return;
    }
}
void Move(int dy) {
    const int n = int(BuildRows(g.tab).size()); int& f = g.focus[size_t(g.tab)]; const int next = std::clamp(f + dy, 0, std::max(0, n - 1));
    if (next != f) { f = next; g.quitArmed = false; Play(kCursor); }
}
void Buttons(uint32_t b) {
    using namespace controls;
    if (b & (TAB_LEFT | TAB_RIGHT)) { const int n = int(kTabs.size()); g.tab = (g.tab + (b & TAB_RIGHT ? 1 : n - 1)) % n; g.quitArmed = g.onRight = false; Play(kCursor); return; }
    if (g.tab == kInput && !g.onRight) {  // the list of players
        if (b & (UP | DOWN)) { const int p = std::clamp(g.player + (b & DOWN ? 1 : -1), 0, int(PLAYERS) - 1); if (p != g.player) { g.player = p; Play(kCursor); } return; }
        if (b & (RIGHT | SELECT)) { g.onRight = true; g.focus[kInput] = g.scroll[kInput] = 0; Play(b & SELECT ? kDecide : kCursor); return; }
        if (b & LEFT) return;
    } else if (g.tab == kInput && (b & BACK)) { g.onRight = false; Play(kBack); return; }
    if (b & BACK) { Close(); Play(kBack); }
    else if (b & UP) Move(-1);
    else if (b & DOWN) Move(1);
    else if (b & LEFT) Change(-1, false);
    else if (b & RIGHT) Change(1, false);
    else if (b & SELECT) Change(1, true);
}

// The controller's buttons, drawn: a dark disc with its sign, or a dark plate with its name
void Glyph(const draw::Canvas& c, int button, float x, float y, float size = 20) {
    ImDrawList* l = ImGui::GetForegroundDrawList(); const ImVec2 p = c.Px(x, y); const float k = c.Scale(), r = size * k / 2, s = r * 0.48f, t = r * 0.20f;
    const ImU32 dark = IM_COL32(38, 40, 46, 255), rim = IM_COL32(190, 195, 205, 255);
    if (button >= controls::L1) {
        static const char* const name[] = {"L1", "R1", "L2", "R2"};
        l->AddRectFilled({p.x - r * 1.15f, p.y - r * 0.8f}, {p.x + r * 1.15f, p.y + r * 0.8f}, rim);
        l->AddRectFilled({p.x - r * 1.05f, p.y - r * 0.7f}, {p.x + r * 1.05f, p.y + r * 0.7f}, dark);
        c.Text(name[button - controls::L1], x, y, size * 0.68f);
        return;
    }
    l->AddCircleFilled(p, r, rim); l->AddCircleFilled(p, r * 0.9f, dark);
    switch (button) {
        case controls::CROSS: { const ImU32 q = IM_COL32(125, 165, 245, 255); l->AddLine({p.x - s, p.y - s}, {p.x + s, p.y + s}, q, t); l->AddLine({p.x + s, p.y - s}, {p.x - s, p.y + s}, q, t); break; }
        case controls::CIRCLE: l->AddCircle(p, s * 1.12f, IM_COL32(245, 95, 105, 255), 0, t); break;
        case controls::SQUARE: { const ImU32 q = IM_COL32(240, 140, 205, 255); const float e = s + t / 2;
            l->AddLine({p.x - e, p.y - s}, {p.x + e, p.y - s}, q, t); l->AddLine({p.x - e, p.y + s}, {p.x + e, p.y + s}, q, t); l->AddLine({p.x - s, p.y - s}, {p.x - s, p.y + s}, q, t); l->AddLine({p.x + s, p.y - s}, {p.x + s, p.y + s}, q, t); break; }
        case controls::TRIANGLE: l->AddTriangle({p.x, p.y - s * 1.2f}, {p.x + s * 1.1f, p.y + s * 0.75f}, {p.x - s * 1.1f, p.y + s * 0.75f}, IM_COL32(95, 215, 175, 255), t); break;
    }
}
float Prompt(const draw::Canvas& c, float right, float y, const char* word, int button, int second = -1) {  // from the right to the left
    right -= c.Text(word, right, y, 17, {.align = Align::Right, .outline = true}) + 14;
    if (second >= 0) { Glyph(c, second, right, y); right -= 26; }
    Glyph(c, button, right, y);
    return right - 20;
}

constexpr float kGrow = 1.13f;
void GridButton(const draw::Canvas& c, std::string_view text, float cx, float y, float w, bool on, bool dim = false, float size = 17) { c.Button(text, cx, y, w * kGrow, 21 * kGrow, on, size, dim, true, true); }
void GridPress(const draw::Canvas& c, float cx, float y, float w) { c.Press(cx, y, w * kGrow); }
float FitSize(const draw::Canvas& c, const std::string& text, float maxW, float size) { const float w = c.Measure(text, size); return w > maxW && w > 0 ? size * maxW / w : size; }

void DrawRow(const draw::Canvas& c, const Layout& L, const Row& r, float y, bool focused, float labelX, float labelSize = 22) {
    const float boxW = L.bx1 - L.bx0, bw = boxW - 8, cx = L.bcx();
    if (r.button >= 0) { Glyph(c, r.button, labelX + 11, y); labelX += 28; }
    c.Label(r.label, labelX, y, FitSize(c, r.label, L.bx0 - labelX - 10, labelSize), Align::Left, false, focused ? draw::kWhite : Rgb(225, 235, 225));
    const std::string text = r.options.empty() ? std::string() : r.options[size_t(std::clamp(r.value, 0, int(r.options.size()) - 1))];
    float cursorH = 27;
    switch (r.kind) {
    case Kind::Picker: {
        if (focused && g.press) GridPress(c, cx, y, bw);
        GridButton(c, text, cx, y, bw, focused, false, FitSize(c, text, bw - 56, 17));
        const uint8_t a = focused ? 255 : 150;
        c.Mario("<", L.bx0 + 14, y, 24, Rgb(255, 255, 0, a), Rgb(20, 220, 0, a)); c.Mario(">", L.bx1 - 14, y, 24, Rgb(255, 255, 0, a), Rgb(20, 220, 0, a));
        break;
    }
    case Kind::Toggle: {
        const float half = (boxW - 6) / 2;
        for (int j = 0; j < 2; j++) {
            const bool chosen = (r.value != 0) == (j == 0); const float x = L.bx0 + half / 2 + float(j) * (half + 6);
            if (focused && chosen && g.press) GridPress(c, x, y, half - 8);
            GridButton(c, T(j == 0 ? "On" : "Off"), x, y, half - 8, chosen, !chosen);
        }
        break;
    }
    case Kind::Action: if (focused && g.press) GridPress(c, cx, y, bw); GridButton(c, text, cx, y, bw, focused); break;
    case Kind::Slider: {
        const float x1 = L.bx1 - 52, sx = (L.bx0 + x1) / 2, w = x1 - L.bx0 - 6, h = 14, fw = w * float(r.value) / 100;
        c.Rect(sx, y, w, h, Rgb(0, 0, 0, 150), Rgb(0, 0, 0, 150));
        if (fw > 0) c.Rect(sx - w / 2 + fw / 2, y, fw, h, focused ? Rgb(0, 150, 70) : Rgb(140, 220, 90), focused ? Rgb(240, 255, 50) : Rgb(255, 250, 128));
        c.Window4(sx, y, w + 5, h + 6, 8);
        c.Mario(std::to_string(r.value), L.bx1, y, 26, Rgb(255, 255, 0), Rgb(20, 220, 0), Align::Right);
        cursorH = 24;
        break;
    }
    }
    if (focused) c.Cursor(cx, y, boxW + 4, cursorH, 0.55f);
}
void DrawScrollBar(const draw::Canvas& c, const Layout& L, int n, int scroll) {
    if (n <= kRowsShown) return;
    const float x = L.right + 15, top = 62, bottom = -82, trackTop = top - 10, len = trackTop - (bottom + 10), thumb = len * float(kRowsShown) / float(n);
    c.Arrow(x, top, 10, true, scroll > 0 ? Rgb(255, 255, 0) : Rgb(255, 255, 0, 90), Rgb(17, 45, 17));
    c.Arrow(x, bottom, 10, false, scroll < n - kRowsShown ? Rgb(255, 255, 0) : Rgb(255, 255, 0, 90), Rgb(17, 45, 17));
    c.Rect(x, trackTop - len / 2, 4, len, Rgb(0, 0, 0, 130), Rgb(0, 0, 0, 130));
    c.Rect(x, trackTop - thumb / 2 - (len - thumb) * float(scroll) / float(n - kRowsShown), 4, thumb, Rgb(255, 255, 0), Rgb(20, 220, 0));
}
void DrawOptions(const draw::Canvas& c, const Layout& L) {
    const auto line = [&](float y) { c.Rect(0, y, 2 * L.sep, 1.5f, Rgb(255, 255, 255, 70), Rgb(255, 255, 255, 70)); };
    c.Mario(T("Options"), 0, 132, 40);
    const float step = L.tabs / float(kTabs.size());
    for (size_t i = 0; i < kTabs.size(); i++) c.Button(T(kTabs[i]), -L.tabs / 2 + step * (float(i) + 0.5f), 94, step - 12, 30, int(i) == g.tab, 19);
    line(70);
    const std::vector<Row> rows = BuildRows(g.tab); const int n = int(rows.size());
    int &focus = g.focus[size_t(g.tab)], &scroll = g.scroll[size_t(g.tab)];
    focus = std::clamp(focus, 0, std::max(0, n - 1));
    scroll = std::clamp(scroll, std::max(0, focus - kRowsShown + 1), focus);
    float labelX = L.left; const bool input = g.tab == kInput;
    if (input) {
        const float listW = 128, listX = L.left + listW / 2, divider = L.left + listW + 14; labelX = divider + 12;
        for (int p = 0; p < controls::PLAYERS; p++) {
            const float y = RowY(p); const bool on = p == g.player, cursor = on && !g.onRight;
            GridButton(c, Fmt(T("Player %d"), p + 1), listX, y, listW, on, !controls::here(p));
            if (cursor) c.Cursor(listX, y, listW + 4, 27, 0.55f); else if (on) c.Rect(listX + listW / 2 + 9, y, 3, 18, Rgb(255, 255, 80, 230), Rgb(255, 255, 80, 230));
        }
        c.Rect(divider, -10, 1.5f, 150, Rgb(255, 255, 255, 70), Rgb(255, 255, 255, 70));
    }
    for (int k = 0; k < kRowsShown && scroll + k < n; k++) DrawRow(c, L, rows[size_t(scroll + k)], RowY(k), scroll + k == focus && (!input || g.onRight), labelX, input ? 19 : 22);
    DrawScrollBar(c, L, n, scroll);
    line(-98);
    std::string note = n ? rows[size_t(focus)].note : "";
    if (input && !g.onRight && !controls::here(g.player)) note = T("No controller for this player");
    if (!note.empty()) c.Text(note, L.left, -113, 16, {.white = Rgb(255, 255, 80), .align = Align::Left, .outline = true});
    float x = Prompt(c, L.right, -141, T("Back"), controls::CIRCLE);
    x = Prompt(c, x, -141, T("Select"), controls::CROSS);
    Prompt(c, x, -141, T("Tabs"), controls::L1, controls::R1);
}
void DrawFps() {
    static uint64_t at, was; static int fps; const uint64_t n = mkw_renderer_frames();
    uint64_t t; __asm__ volatile("mftb %0" : "=r"(t));
    if (t - at >= 79800000u / 2) { if (at) fps = int(double(n - was) * 79800000.0 / double(t - at) + 0.5); at = t; was = n; }
    if (!settings::ShowFps() || !fps || !art::Load()) return;
    const draw::Canvas c; c.Label(std::to_string(fps) + " FPS", 294, -160, 15, Align::Right, true);
}
}

bool overlay_menu_open() { return g.open || s_wanted; }

void overlay_draw_all() {
    static bool started; if (!started) { started = true; settings_start(); if (ps3_four_three()) ImGui::GetIO().DisplaySize.x = 960; }
    if (!g.open && s_wanted) { s_wanted = false; Open(); }
    if (g.open && !art::Load()) { ps3_log("[menu] the disc's pictures for it cannot be read\n"); Close(); FinishClose(); }
    if (!g.open) {
        nsmbw_title_biome::Draw(); nsmbw_level_timer::Draw(); nsmbw_death_counter::Draw(); nsmbw_course_records::DrawMap();
        DrawFps(); return;
    }
    SetGameStopped(true);  // again every picture: a change of scene can clear it
    const float now = draw::Now();
    if (g.after && now >= g.afterAt) { const auto f = std::move(g.after); g.after = nullptr; f(); }
    if (!g.closing) if (const uint32_t b = controls::presses()) Buttons(b);
    float zoom = draw::WindowIn(now - g.openedAt);
    if (g.closing) { const float t = now - g.closingAt; if (t >= draw::kWindowFrames) { FinishClose(); return; } zoom = std::min(zoom, draw::WindowOut(t)); }
    const float fade = g.closing ? zoom : std::min(1.0f, (now - g.openedAt) / draw::kWindowFrames);
    const draw::Canvas c(true, zoom);
    c.FillDisplay(Rgb(0, 0, 0, uint8_t(128 * std::clamp(fade, 0.0f, 1.0f))));
    c.PauseWindow(0, -2, 588, 334);
    DrawOptions(c, Layout{});
    g.press = false;
    DrawFps();
}

extern "C" int32_t NsmbwOptionsMenuTakeSound() { if (s_sounds.empty()) return -1; const int32_t s = s_sounds.front(); s_sounds.erase(s_sounds.begin()); return s; }
extern "C" int64_t NsmbwOptionsMenuTakeSoundPauseWord() { const int64_t w = s_soundPause; s_soundPause = -1; return w; }
extern "C" void NsmbwOptionsMenuRequestOpen() { s_wanted = true; }
extern "C" bool NsmbwOptionsMenuTakeReturnToPause() { const bool b = s_back; s_back = false; return b; }
extern "C" bool NsmbwOptionsMenuIsOpen() { return g.open; }
