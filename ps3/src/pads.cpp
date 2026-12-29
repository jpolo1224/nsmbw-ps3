// Controllers as Wii Remotes held sideways. What a button means depends on where the player is, like in the PC port
// (its nsmbw_controls.cpp has the same layout as its defaults); the PC port's KPADRead then hands it to the game.
#include "ps3_runtime.h"
#include "controls.h"
#include "overlay.h"
#include "memory.h"
#include "nsmbw_va.h"
#include "hle_stubs.h"
#include "../gx/src/video/rsx/pad_pictures.h"
#include <cmath>
#include <cstring>
#include <io/pad.h>
#include <cstdio>

uint32_t g_ps3Scene;  // for the PC port's menus and counters: 3 the map, 5 a course

namespace {
enum : uint32_t { LEFT = 1u << 0, RIGHT = 1u << 1, DOWN = 1u << 2, UP = 1u << 3, PLUS = 1u << 4, TWO = 1u << 8, ONE = 1u << 9, A = 1u << 11, MINUS = 1u << 12, SHAKE = 1u << 31 };
enum : uint32_t { SCREEN_LEFT = UP, SCREEN_RIGHT = DOWN, SCREEN_UP = RIGHT, SCREEN_DOWN = LEFT };  // the remote lies on its side
enum { PADS = 7 };
struct Pad { bool here; padData data; float roll; bool motion; float force; bool still; int shaken; } s_pad[PADS];  // roll: how far it leans to the right, -1 to 1; force: what it feels beyond its own weight, in g; shaken: pictures a shake still counts for
int s_player[PADS], s_players;  // which controller each player holds
bool s_started;
float s_lean[controls::PLAYERS];  // the tilt from buttons set to it, -1 to 1: it grows while one is held, so that a platform can be steered
uint32_t s_held, s_presses; bool s_blocked;  // for the port's menu; blocked: until the button that closed it is let go

struct Player { uint8_t action[controls::BUTTONS]; uint8_t tilt; uint8_t shake = 0; };
constexpr Player STANDARD = {{controls::JUMP, controls::BUBBLE, controls::RUN, controls::RUN, controls::SPIN, controls::SPIN, controls::SPIN, controls::SPIN}, 1};
Player s_set[controls::PLAYERS] = {STANDARD, STANDARD, STANDARD, STANDARD}; bool s_changed;
constexpr const char* SET_FILE = PS3_USRDIR "/data/controls.txt";
void readSet() {
    FILE* f = std::fopen(SET_FILE, "r"); if (!f) return;
    for (Player& p : s_set) {
        unsigned v[controls::BUTTONS + 1]; Player q; bool good = true;
        for (unsigned& x : v) good = good && std::fscanf(f, "%u", &x) == 1;
        for (int i = 0; good && i < controls::BUTTONS; i++) { good = v[i] < controls::ACTIONS; q.action[i] = uint8_t(v[i]); }
        if (!good || v[controls::BUTTONS] >= controls::TILTS) break;
        q.tilt = uint8_t(v[controls::BUTTONS]); p = q;
    }
    // After the four players, one number for each: the shaking. A file from before it has none
    for (Player& p : s_set) { unsigned v; if (std::fscanf(f, "%u", &v) != 1 || v >= controls::SHAKES) break; p.shake = uint8_t(v); }
    std::fclose(f);
}
constexpr float SHAKE_FORCE[controls::SHAKES] = {0, 1.6f, 1.1f, 0.7f};  // in g
constexpr int SHAKE_PICTURES = 8;
uint32_t buttons(const padData& d) {  // a bit for each controls::Button that is down
    if (d.len <= 0) return 0;
    const bool down[controls::BUTTONS] = {d.BTN_CROSS != 0, d.BTN_CIRCLE != 0, d.BTN_SQUARE != 0, d.BTN_TRIANGLE != 0, d.BTN_L1 != 0, d.BTN_R1 != 0, d.BTN_L2 != 0, d.BTN_R2 != 0};
    uint32_t bits = 0;
    for (int i = 0; i < controls::BUTTONS; i++) bits |= uint32_t(down[i]) << i;
    return bits;
}
int stick(unsigned v) { return int(v & 255) - 128; }
void menuButtons() {
    namespace menu = controls;  // by name: this file has directions of its own, those of the remote
    uint32_t now = 0;
    for (const Pad& p : s_pad) {
        if (!p.here || p.data.len <= 0) continue;
        const padData& d = p.data; const int x = stick(d.ANA_L_H), y = stick(d.ANA_L_V);
        if (d.BTN_UP || y < -64) now |= menu::UP;
        if (d.BTN_DOWN || y > 64) now |= menu::DOWN;
        if (d.BTN_LEFT || x < -64) now |= menu::LEFT;
        if (d.BTN_RIGHT || x > 64) now |= menu::RIGHT;
        if (d.BTN_CROSS) now |= menu::SELECT;
        if (d.BTN_CIRCLE || d.BTN_START) now |= menu::BACK;
        if (d.BTN_L1) now |= menu::TAB_LEFT;
        if (d.BTN_R1) now |= menu::TAB_RIGHT;
    }
    static int since;
    s_presses = now & ~s_held;
    since = now == s_held ? since + 1 : 0;
    if (since >= 24 && since % 5 == 4) s_presses |= now & (menu::UP | menu::DOWN | menu::LEFT | menu::RIGHT);
    s_held = now;
    if (overlay_menu_open()) s_blocked = true; else if (!now) s_blocked = false;
}

// The game turns a Wii Remote's motor on and off; it only has the one strength
bool s_rumble[controls::PLAYERS];
void rumble(bool quiet) {
    static uint8_t now[PADS]; static bool said;
    uint8_t want[PADS] = {};
    if (!quiet && !overlay_menu_open()) for (int p = s_players - 1; p >= 0; p--) if (s_rumble[p]) want[s_player[p]] = 1;
    for (int i = 0; i < PADS; i++) {
        if (!s_pad[i].here) { now[i] = 0; continue; }
        if (want[i] == now[i]) continue;
        padActParam a; std::memset(&a, 0, sizeof a); a.small_motor = want[i]; a.large_motor = want[i] ? 160 : 0;
        const uint32_t rc = ioPadSetActDirect(i, &a);
        if (!said) { said = true; ps3_log("[pad] rumble on controller %d: %x\n", i + 1, rc); }
        now[i] = want[i];
    }
}
void update() {
    if (!s_started) { s_started = true; ps3_log("[pad] controllers: %x\n", ioPadInit(7)); readSet(); }
    static padInfo info; static padData now;
    if (ioPadGetInfo(&info)) return;
    const bool taken = info.info & 1;  // the system has the buttons: the PS button's menu is open
    int n = 0;
    for (int i = 0; i < PADS; i++) {
        Pad& p = s_pad[i]; const bool here = info.status[i] & 1;
        if (here != p.here) { std::memset(&p, 0, sizeof p); p.here = here; ps3_log("[pad] controller %d is %s\n", i + 1, here ? "here" : "gone"); if (here) ioPadSetPortSetting(i, PAD_SETTINGS_SENSOR_ON); }
        if (!here) continue;
        if (n < 4) s_player[n++] = i;
        if (ioPadGetData(i, &now) == 0 && now.len > 0) p.data = now;  // a length of 0: nothing changed
        // SIXAXIS: X reads 512 level and about 113 more or less for one g, so leaning the controller reads as the sine of
        // its angle, which is what the Wii Remote gives the game. Slowed a little, as shaking hands move it too.
        if (p.data.len >= 24 && p.data.SENSOR_X && p.data.SENSOR_X < 1024) {
            if (!p.motion) { p.motion = true; ps3_log("[pad] controller %d has motion: %u %u %u\n", i + 1, unsigned(p.data.SENSOR_X), unsigned(p.data.SENSOR_Y), unsigned(p.data.SENSOR_Z)); }
            float x = (int(p.data.SENSOR_X) - 512) / 113.0f;
            x = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x;
            p.roll += (x - p.roll) * 0.25f;
            // Shaking: however it is held, a controller at rest feels one g, and turning it changes nothing about that
            const float ax = (int(p.data.SENSOR_X) - 512) / 113.0f, ay = (int(p.data.SENSOR_Y) - 512) / 113.0f, az = (int(p.data.SENSOR_Z) - 512) / 113.0f;
            p.force = std::sqrt(ax * ax + ay * ay + az * az) - 1.0f;
        }
        if (taken) std::memset(&p.data, 0, sizeof p.data);
    }
    // For testing: with a number in debug/players.txt there are that many players, those without a controller do what the first does
    static int most = -1;
    if (most < 0) { most = 0; if (FILE* f = std::fopen(PS3_USRDIR "/debug/players.txt", "r")) { if (std::fscanf(f, "%d", &most) != 1) most = 0; std::fclose(f); ps3_log("[pad] a test with %d players\n", most); } }
    if (n) while (n < most && n < 4) { s_player[n] = s_player[0]; n++; }
    s_players = n;
    for (int i = 0; i < n && i < controls::PLAYERS; i++) {
        Pad& p = s_pad[s_player[i]]; const float need = SHAKE_FORCE[s_set[i].shake];
        if (p.shaken) p.shaken--;
        if (!p.motion || need <= 0 || taken) { p.shaken = 0; p.still = false; continue; }
        if (p.force < need * 0.4f) p.still = true;          // one shake counts once: it has to calm down in between
        else if (p.force > need && p.still && !p.shaken) { p.still = false; p.shaken = SHAKE_PICTURES; }
    }
    for (int i = 0; i < controls::PLAYERS; i++) {
        const uint32_t down = i < n ? buttons(s_pad[s_player[i]].data) : 0; int to = 0;
        for (int b = 0; b < controls::BUTTONS; b++) if (down >> b & 1) to += s_set[i].action[b] == controls::TILT_RIGHT ? 1 : s_set[i].action[b] == controls::TILT_LEFT ? -1 : 0;
        const float want = to > 0 ? 1.0f : to < 0 ? -1.0f : 0.0f, step = 0.08f, by = want - s_lean[i];
        s_lean[i] = by > step ? s_lean[i] + step : by < -step ? s_lean[i] - step : want;
    }
    menuButtons();
    rumble(taken);
}
const padData* held(uint32_t player) {
    if (player >= uint32_t(s_players)) return nullptr;
    const Pad& p = s_pad[s_player[player]];
    return p.here && p.data.len > 0 ? &p.data : nullptr;
}
uint32_t word(uint32_t a) { uint32_t v = 0; Memory::TryRead32(a, v); return v; }
// The list of hint movies is a menu inside a course, and confirms with A
bool hintList() {
    uint32_t node = word(NSMBW_VA(0x80377D34u));
    for (uint32_t n = 0; node && n < 4096; n++, node = word(node + 4)) {
        const uint32_t owner = word(node + 8);
        if (owner && word(owner + 8) >> 16 == 729) return word(owner + 0x88) != NSMBW_VA(0x809930B8u);
    }
    return false;
}
enum Place { MENU, MAP, COURSE, HINTS };
Place find() {
    const uint32_t scene = word(NSMBW_VA(0x80428A42u) - 2u) & 0xFFFFu;  // dScene_c::m_nowScene: 3 the map, 5 a course
    const bool paused = word(NSMBW_VA(0x8042A228u)) & 5;
    if (scene == 3) return paused ? MENU : MAP;
    if (scene != 5) return MENU;
    const uint32_t mode = word(NSMBW_VA(0x80315E90u) + 8u);
    if (mode == 2 || mode == 3) return MENU;  // the title
    return hintList() ? HINTS : paused ? MENU : COURSE;
}
// The game's pictures show the buttons that work where the player is, for the first player: NsmbwControlsReadWpad below
int s_shown[WII_KINDS];
void showButtons(Place at) {
    int now[WII_KINDS] = {}; now[WII_PLUS] = PAD_START; now[WII_MINUS] = PAD_SELECT;
    if (at == COURSE) {
        static constexpr int kind[] = {WII_TWO, WII_ONE, WII_SHAKE, WII_A}, pad[controls::BUTTONS] = {PAD_CROSS, PAD_CIRCLE, PAD_SQUARE, PAD_TRIANGLE, PAD_L1, PAD_R1, PAD_L2, PAD_R2};
        for (int i = controls::BUTTONS - 1; i >= 0; i--) if (s_set[0].action[i] < controls::NOTHING) now[kind[s_set[0].action[i]]] = pad[i];
    } else {
        now[WII_TWO] = at == HINTS ? PAD_TRIANGLE : PAD_CROSS; now[WII_ONE] = at == MAP ? PAD_SQUARE : PAD_CIRCLE; now[WII_A] = at == HINTS ? PAD_CROSS : PAD_TRIANGLE;
    }
    if (std::memcmp(now, s_shown, sizeof now)) { std::memcpy(s_shown, now, sizeof now); g_pad_pictures_asked++; }
}
Place place() {
    static int last = -1;
    const Place p = find();
    g_ps3Scene = word(NSMBW_VA(0x80428A42u) - 2u) & 0xFFFFu;
    showButtons(p);
    if (p != last) { static const char* const name[] = {"a menu", "the map", "a course", "the hint movies"}; last = p; ps3_log("[pad] the buttons are those of %s\n", name[p]); }
    return p;
}
}

namespace controls {
int action(int p, int b) { return s_set[p].action[b]; }
void setAction(int p, int b, int a) { s_set[p].action[b] = uint8_t(a); s_changed = true; }
int tilt(int p) { return s_set[p].tilt; }
void setTilt(int p, int t) { s_set[p].tilt = uint8_t(t); s_changed = true; }
int shake(int p) { return s_set[p].shake; }
void setShake(int p, int t) { s_set[p].shake = uint8_t(t); s_changed = true; }
void standard(int p) { s_set[p] = STANDARD; s_changed = true; }
bool here(int p) { return p < s_players; }
bool hasMotion(int p) { return p < s_players && s_pad[s_player[p]].motion; }
uint32_t presses() { return s_presses; }
void save() {
    if (!s_changed) return;
    s_changed = false;
    if (FILE* f = std::fopen(SET_FILE, "w")) { for (const Player& p : s_set) { for (uint8_t a : p.action) std::fprintf(f, "%u ", a); std::fprintf(f, "%u\n", p.tilt); } for (const Player& p : s_set) std::fprintf(f, "%u ", p.shake); std::fprintf(f, "\n"); std::fclose(f); }
}
}

extern "C" void WPADControlMotor_PS3(int32_t chan, uint32_t on) { if (uint32_t(chan) < controls::PLAYERS) s_rumble[chan] = on == 1; }
PPC_NATIVE_OVERRIDE_VOID(801E1620, WPADControlMotor_PS3, (int32_t chan, uint32_t on), (chan, on));
extern "C" int pad_picture_for(int wii) { return wii >= 0 && wii < WII_KINDS ? s_shown[wii] : PAD_NONE; }
extern "C" void ps3_test_levels();
extern "C" uint32_t NsmbwControlsPlayerCount() { update(); place(); ps3_test_levels(); overlay_tick(); return s_players ? s_players : 1; }  // called once a picture, first
extern "C" uint32_t NsmbwControlsReadWpad(uint32_t player) {
    const padData* d = held(player);
    if (!d || s_blocked || overlay_menu_open()) return 0;
    const Place at = place();
    uint32_t w = 0;
    const int x = stick(d->ANA_L_H), y = stick(d->ANA_L_V);
    if (d->BTN_LEFT || x < -50) w |= SCREEN_LEFT;
    if (d->BTN_RIGHT || x > 50) w |= SCREEN_RIGHT;
    if (d->BTN_UP || y < -50) w |= SCREEN_UP;
    if (d->BTN_DOWN || y > 50) w |= SCREEN_DOWN;
    if (d->BTN_START) w |= PLUS;
    if (d->BTN_SELECT) w |= MINUS;
    if (at == COURSE) {  // as the player has set them
        const uint32_t down = buttons(*d);
        static constexpr uint32_t does[controls::ACTIONS] = {TWO, ONE, SHAKE, A, 0, 0, 0};
        for (int i = 0; i < controls::BUTTONS; i++) if (down >> i & 1) w |= does[controls::action(int(player), i)];
        if (s_pad[s_player[player]].shaken > SHAKE_PICTURES / 2) w |= SHAKE;  // held for a moment, then let go, like a button
        return w;
    }
    if (d->BTN_L1 || d->BTN_R1 || d->BTN_L2 || d->BTN_R2) w |= SHAKE;
    if (d->BTN_CROSS) w |= at == HINTS ? A : TWO;
    switch (at) {
        case MAP: if (d->BTN_SQUARE) w |= ONE; if (d->BTN_TRIANGLE) w |= A; break;
        default: if (d->BTN_CIRCLE) w |= ONE; if (d->BTN_TRIANGLE) w |= at == HINTS ? TWO : A; break;
    }
    return w;
}
// Tilting the remote: the controller itself or, while it is pushed, the right stick, or buttons that are set to it; only in a course
extern "C" float NsmbwControlsReadTilt(uint32_t player) {
    const padData* d = held(player);
    if (!d || s_blocked || overlay_menu_open() || place() != COURSE) return 0.0f;
    const int x = stick(d->ANA_R_H), past = x > 32 ? x - 32 : x < -32 ? x + 32 : 0;
    if (past) return past > 95 ? 1.0f : past < -95 ? -1.0f : past / 95.0f;
    if (player < uint32_t(controls::PLAYERS) && s_lean[player] != 0.0f) return s_lean[player];
    const float roll = s_pad[s_player[player]].roll, lean = roll > 0.05f ? roll - 0.05f : roll < -0.05f ? roll + 0.05f : 0.0f;  // nearly level is level
    static constexpr float most[controls::TILTS] = {0, 0.95f, 0.70f, 0.50f};  // the lean that tilts all the way
    const float full = most[controls::tilt(int(player))], t = full > 0 ? lean / full : 0.0f;
    return t > 1 ? 1.0f : t < -1 ? -1.0f : t;
}
