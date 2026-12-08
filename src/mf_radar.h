// mf_radar.h - the heart-monitor radar next to the minimap (solo only).
//
// A 16x16 ECG circle drawn as one more HUD sprite after HudDrawOam. Its
// colour runs green -> yellow -> red with the level its sources report, and
// the beat gets faster and less regular as the level rises. Sources showing
// a "corrupted" reading (Infection) also add static and jitter near the top.
//
// The Roaming SA-X and Infection modes each register a source; the radar
// shows the highest level among them and is hidden when none is registered.
#pragma once

#include <cstddef>
#include <cstdint>

enum MfRadarSourceId { kMfRadarSaX = 0, kMfRadarInfection = 1, kMfRadarSourceCount = 2 };

// 0 (calm, green) .. 1 (critical, red); negative hides the radar for that
// source (it is drawn only while some source reports 0 or more).
using MfRadarSource = float (*)();

// Resets the radar and drops every source; call before the modes' init.
void mf_radar_init(const std::uint8_t* rom, std::size_t size);
// nullptr removes the source. `corrupt` adds static to its reading.
void mf_radar_set_source(int id, MfRadarSource source, bool corrupt = false);
// The level shown right now (smoothed).
float mf_radar_level();
