// The settings behind the port's menu. The PC port's file (data/Config.toml) keeps them, under the same names.
#include "settings_overlay.h"
#include "audio_backend.h"
#include "music_attenuation.h"
#include "runtime_config.h"
#include <algorithm>
#include <cmath>

namespace settings_overlay::settings {
namespace C = RuntimeConfigFile;
#define SWITCH(Name, standard) \
    static bool& v##Name() { static bool v = C::Name(standard); return v; } \
    bool Name() noexcept { return v##Name(); } \
    void Set##Name(bool on) noexcept { if (v##Name() != on) { v##Name() = on; C::Set##Name(on); } }
SWITCH(PowerUpFreeze, true)
SWITCH(PlayerCollision, true)
SWITCH(InfiniteLives, false)
SWITCH(UnlimitedTime, false)
SWITCH(DeathCounter, false)
SWITCH(DeathCounterAllLevels, false)
SWITCH(MapCourseDeaths, false)
SWITCH(MapBestTime, false)
SWITCH(LevelTimer, false)
SWITCH(HudCoins, true)
SWITCH(HudStarCoins, true)
SWITCH(HudScore, true)
SWITCH(ShowFps, false)
#undef SWITCH

static int* volumes() {
    const auto percent = [](float v) { return std::clamp(int(std::lround(v * 100)), 0, 100); };
    static int v[4] = {percent(C::AudioVolume()), percent(C::MusicVolume()), percent(C::SoundEffectsVolume()), percent(C::UiVolume())};
    return v;
}
static int place(Volume v) { return v == Volume::Master ? 0 : v == Volume::Music ? 1 : v == Volume::SoundEffects ? 2 : 3; }
static void hear(int which) {
    const float v = float(volumes()[which]) / 100;
    switch (which) {
        case 0: AudioBackend::Instance().SetMasterVolume(v); break;
        case 1: MusicAttenuation::SetMusicVolume(v); break;
        case 2: MusicAttenuation::SetSoundEffectsVolume(v); break;
        case 3: MusicAttenuation::SetUiVolume(v); break;
    }
}
int GetVolume(Volume v) noexcept { return volumes()[place(v)]; }
void SetVolume(Volume which, int percent) noexcept {
    const int k = place(which); volumes()[k] = std::clamp(percent, 0, 100); hear(k);
    const float v = float(volumes()[k]) / 100;
    switch (k) {
        case 0: C::SetAudioVolume(v); break;
        case 1: C::SetMusicVolume(v); break;
        case 2: C::SetSoundEffectsVolume(v); break;
        case 3: C::SetUiVolume(v); break;
    }
}

int LanguageCount() noexcept { return int(C::DiscLanguages().size()); }
const char* LanguageLabel(int i) noexcept { const auto& l = C::DiscLanguages(); return i >= 0 && size_t(i) < l.size() ? C::LanguageName(l[size_t(i)]) : "English"; }
int LanguageIndex() noexcept {
    const auto& l = C::DiscLanguages(); const std::string saved = C::SavedLanguageText();
    const uint8_t code = C::IsAutoLanguage(saved) ? C::RunningLanguage() : C::ParseLanguageCode(saved);
    for (size_t i = 0; i < l.size(); i++) if (l[i] == code) return int(i);
    return 0;
}
void SetLanguageIndex(int i) noexcept { const auto& l = C::DiscLanguages(); if (i >= 0 && size_t(i) < l.size()) C::SetLanguage(C::LanguageTag(l[size_t(i)])); }
}
void settings_start() { for (int i = 0; i < 4; i++) settings_overlay::settings::hear(i); }
