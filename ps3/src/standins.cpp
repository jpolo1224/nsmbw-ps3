// Real answers for the parts of the PC port that have no PS3 version yet (or never will). Everything else that
// is missing gets a generated stand-in that returns 0 (tools/link.sh); these are the ones where 0 is wrong.
#include "audio_backend.h"
#include "hle/storage/riivolution.h"
#include <aurora/aurora.h>
#include <aurora/event.h>
#include <dolphin/gx.h>
#include <dolphin/pad.h>
#include <cstdint>
#include <optional>
#include <vector>

// Mods from outside the disc: none
namespace RuntimeRiivolution {
const std::vector<Overlay>& Overlays() { static const std::vector<Overlay> none; return none; }
const std::optional<SaveRedirect>& GetSaveRedirect() { static const std::optional<SaveRedirect> none; return none; }
void NoteSkippedCodePart() {}
}

// Sound: taken and thrown away until there is a PS3 version
AudioBackend& AudioBackend::Instance() { static AudioBackend one; return one; }
bool AudioBackend::Init(uint32_t, uint32_t) { return true; }
bool AudioBackend::PushWiiAiSamplesBE16(const uint8_t*, size_t) { return true; }
bool AudioBackend::PushSamplesLE16(const int16_t*, size_t) { return true; }

extern "C" {
float g_nsmbwAspectWidthFactor = 1.0f;  // 16:9

// The port's own menus: nothing pending, and buttons go through untouched
int32_t NsmbwMenuMouseTakeJump(uint32_t) { return -1; }
int32_t NsmbwOptionsMenuTakeSound() { return -1; }
int64_t NsmbwOptionsMenuTakeSoundPauseWord() { return -1; }
uint32_t NsmbwMovieSkipFilterInput(uint32_t, uint32_t hold) { return hold; }
uint32_t NsmbwTitleQuitFilterInput(uint32_t, uint32_t hold) { return hold; }

// Controllers: one player, nothing held
uint32_t NsmbwControlsPlayerCount() { return 1; }
uint32_t NsmbwControlsReadWpad(uint32_t) { return 0; }
float NsmbwControlsReadTilt(uint32_t) { return 0.0f; }
const bool* SDL_GetKeyboardState(int* count) { static const bool none[1] = {}; if (count) *count = 0; return none; }
BOOL PADInit() { return TRUE; }
BOOL PADReset(u32) { return TRUE; }
BOOL PADRecalibrate(u32) { return TRUE; }
u32 PADRead(PADStatus* s) { for (int i = 0; i < 4; i++) { s[i] = PADStatus{}; s[i].err = -1; } return 0; }

// The screen
bool aurora_begin_frame() { return true; }
const AuroraEvent* aurora_update() { static const AuroraEvent none{}; return &none; }
double aurora_get_display_refresh_hz() { return 60.0; }
AuroraDisplayMode aurora_get_display_mode() { return AURORA_DISPLAY_MODE_BORDERLESS; }
void AuroraGetSurfaceSize(u32* w, u32* h) { *w = 1280; *h = 720; }

// Graphics questions the game asks
static GXFifoObj theFifo;
GXFifoObj* GXInit(void*, u32) { return &theFifo; }
GXFifoObj* GXGetCPUFifo(void) { return &theFifo; }
void GXGetVtxDesc(GXAttr, GXAttrType* type) { *type = GX_NONE; }
u32 GXGetTexBufferSize(u16 width, u16 height, u32 format, GXBool mipmap, u8 maxLod) {
    u32 bw = 4, bh = 4, bytes = 32;
    switch (format & 0x3F) {
    case 0x00: case 0x08: case 0x0E: case 0x20: case 0x30: bw = 8; bh = 8; break;              // 4 bits per pixel
    case 0x01: case 0x02: case 0x09: case 0x11: case 0x22: case 0x27: case 0x28: case 0x29:
    case 0x2A: case 0x39: case 0x3A: bw = 8; break;                                            // 8 bits
    case 0x06: case 0x16: bytes = 64; break;                                                   // 32 bits
    }
    u32 total = 0, w = width, h = height;
    for (u32 level = mipmap ? maxLod : 1; level; level--) {
        total += (w + bw - 1) / bw * ((h + bh - 1) / bh) * bytes;
        if (w == 1 && h == 1) break;
        w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
    }
    return total;
}
}
