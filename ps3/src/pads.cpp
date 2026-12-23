// Controllers as Wii Remotes held sideways. What a button means depends on where the player is, like in the PC port
// (its nsmbw_controls.cpp has the same layout as its defaults); the PC port's KPADRead then hands it to the game.
#include "ps3_runtime.h"
#include "memory.h"
#include "nsmbw_va.h"
#include <cstring>
#include <io/pad.h>

extern "C" int rsx_xmb_menu_open(void);

namespace {
enum : uint32_t { LEFT = 1u << 0, RIGHT = 1u << 1, DOWN = 1u << 2, UP = 1u << 3, PLUS = 1u << 4, TWO = 1u << 8, ONE = 1u << 9, A = 1u << 11, MINUS = 1u << 12, SHAKE = 1u << 31 };
enum : uint32_t { SCREEN_LEFT = UP, SCREEN_RIGHT = DOWN, SCREEN_UP = RIGHT, SCREEN_DOWN = LEFT };  // the remote lies on its side
enum { PADS = 4 };
struct Pad { bool here; padData data; float roll; bool motion; } s_pad[PADS];  // roll: how far it leans to the right, -1 to 1
int s_player[PADS], s_players;  // which controller each player holds
bool s_started;

void update() {
    if (!s_started) { s_started = true; ps3_log("[pad] controllers: %x\n", ioPadInit(7)); }
    static padInfo info; static padData now;
    if (ioPadGetInfo(&info)) return;
    const bool taken = (info.info & 1) || rsx_xmb_menu_open();  // the PS button's menu is open
    int n = 0;
    for (int i = 0; i < PADS; i++) {
        Pad& p = s_pad[i]; const bool here = info.status[i] & 1;
        if (here != p.here) { std::memset(&p, 0, sizeof p); p.here = here; ps3_log("[pad] controller %d is %s\n", i + 1, here ? "here" : "gone"); if (here) ioPadSetPortSetting(i, PAD_SETTINGS_SENSOR_ON); }
        if (!here) continue;
        s_player[n++] = i;
        if (ioPadGetData(i, &now) == 0 && now.len > 0) p.data = now;  // a length of 0: nothing changed
        // SIXAXIS: X reads 512 level and about 113 more or less for one g, so leaning the controller reads as the sine of
        // its angle, which is what the Wii Remote gives the game. Slowed a little, as shaking hands move it too.
        if (p.data.len >= 24 && p.data.SENSOR_X && p.data.SENSOR_X < 1024) {
            if (!p.motion) { p.motion = true; ps3_log("[pad] controller %d has motion: %u %u %u\n", i + 1, unsigned(p.data.SENSOR_X), unsigned(p.data.SENSOR_Y), unsigned(p.data.SENSOR_Z)); }
            float x = (int(p.data.SENSOR_X) - 512) / 113.0f;
            x = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x;
            p.roll += (x - p.roll) * 0.25f;
        }
        if (taken) std::memset(&p.data, 0, sizeof p.data);
    }
    s_players = n;
}
const padData* held(uint32_t player) {
    if (player >= uint32_t(s_players)) return nullptr;
    const Pad& p = s_pad[s_player[player]];
    return p.here && p.data.len > 0 ? &p.data : nullptr;
}
int stick(unsigned v) { return int(v & 255) - 128; }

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
Place place() {
    static int last = -1;
    const Place p = find();
    if (p != last) { static const char* const name[] = {"a menu", "the map", "a course", "the hint movies"}; last = p; ps3_log("[pad] the buttons are those of %s\n", name[p]); }
    return p;
}
}

extern "C" uint32_t NsmbwControlsPlayerCount() { update(); return s_players ? s_players : 1; }  // called once a picture, first
extern "C" uint32_t NsmbwControlsReadWpad(uint32_t player) {
    const padData* d = held(player);
    if (!d) return 0;
    const Place at = place();
    uint32_t w = 0;
    const int x = stick(d->ANA_L_H), y = stick(d->ANA_L_V);
    if (d->BTN_LEFT || x < -50) w |= SCREEN_LEFT;
    if (d->BTN_RIGHT || x > 50) w |= SCREEN_RIGHT;
    if (d->BTN_UP || y < -50) w |= SCREEN_UP;
    if (d->BTN_DOWN || y > 50) w |= SCREEN_DOWN;
    if (d->BTN_START) w |= PLUS;
    if (d->BTN_SELECT) w |= MINUS;
    if (d->BTN_L1 || d->BTN_R1 || d->BTN_L2 || d->BTN_R2) w |= SHAKE;
    if (d->BTN_CROSS) w |= at == HINTS ? A : TWO;
    switch (at) {
        case COURSE: if (d->BTN_SQUARE || d->BTN_TRIANGLE) w |= ONE; if (d->BTN_CIRCLE) w |= A; break;
        case MAP: if (d->BTN_SQUARE) w |= ONE; if (d->BTN_TRIANGLE) w |= A; break;
        default: if (d->BTN_CIRCLE) w |= ONE; if (d->BTN_TRIANGLE) w |= at == HINTS ? TWO : A; break;
    }
    return w;
}
// Tilting the remote: the controller itself or, while it is pushed, the right stick; only in a course
extern "C" float NsmbwControlsReadTilt(uint32_t player) {
    const padData* d = held(player);
    if (!d || place() != COURSE) return 0.0f;
    const int x = stick(d->ANA_R_H), past = x > 32 ? x - 32 : x < -32 ? x + 32 : 0;
    if (past) return past > 95 ? 1.0f : past < -95 ? -1.0f : past / 95.0f;
    const float roll = s_pad[s_player[player]].roll, lean = roll > 0.05f ? roll - 0.05f : roll < -0.05f ? roll + 0.05f : 0.0f;  // nearly level is level
    return lean / 0.95f;
}
