// mf_lighting.h - present-time lighting (Off / Subtle / Moody).
//
// Drawn by the host overlay after the game image, so nothing in the guest
// changes: savestates, frame hashes and co-op sync are unaffected. Each
// present reads where Samus, her shots, explosions and X parasites are and
// hands the host a light list (HostOverlay::lighting).
//
//   Subtle: soft coloured glows around shots, explosions and X, plus bloom
//           on bright pixels. Rooms keep their brightness.
//   Moody:  the room is darkened; Samus carries a light, and shots,
//           explosions, X and bright scenery light up what is around them.
#pragma once

#include <cstddef>

namespace gbarecomp { class HostOverlay; }

enum MfLightingMode {
    kMfLightingOff,
    kMfLightingSubtle,
    kMfLightingMoody,
    kMfLightingRetro,
    kMfLightingCount,
};
extern const char* const kMfLightingNames[kMfLightingCount];

// config.ini `lighting` (0-3, default 0). Called from main before the run.
void mf_lighting_init(const char* config_path);

// RuntimeOptions::host_overlay.
void mf_lighting_overlay(gbarecomp::HostOverlay* overlay);

// In-game menu: Graphics > Lighting (applies at once, saved to config.ini).
const void* mf_lighting_menu_items(std::size_t* count);
int mf_lighting_ui_get(const char* key, int* value_out);
int mf_lighting_ui_set(const char* key, int value);
int mf_lighting_ui_enabled(const char* key);
