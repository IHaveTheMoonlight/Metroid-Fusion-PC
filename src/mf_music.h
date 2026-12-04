// mf_music.h - Metroid Fusion custom music and sound effect replacements.
//
// The launcher owns a per-sound list backed by music.ini next to the EXE. The
// runtime playback overlay reads the same list, decodes the selected OGG Vorbis
// or MP3 files, and mixes them over the emulated GBA stream while muting the original
// sound on its music player. Ids follow sSoundDataEntries: 0-99 are songs,
// 100-744 sound effects (see mf_sound_catalog.h for names and categories).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "mf_sound_catalog.h"

#ifdef __cplusplus
extern "C" {
#endif

// Number of replaceable sounds (every sSoundDataEntries slot).
#define MF_MUSIC_TRACK_COUNT MF_SOUND_COUNT

// Launcher provider (opaque RecompLauncherCMusic*). Returns NULL only if the
// table could not be initialised.
const void* mf_music_launcher_provider(void);

// Read/refresh music.ini. Safe to call repeatedly.
void mf_music_reload(void);

int mf_music_track_count(void);
const char* mf_music_track_name(int index);
const char* mf_music_track_path(int index);

// Set (or clear, with NULL/"") a replacement and persist music.ini.
void mf_music_set_track_path(int index, const char* path);

// Runtime overlay: add the active replacements to the 65536 Hz mono S16
// producer stream and keep the replaced cartridge sounds muted. Safe to call
// from the emulation thread only.
void mf_music_audio_mix(int16_t* samples, size_t frames);

// Drops all overlay playback state (tests, ROM reloads).
void mf_music_reset_overlay(void);

#ifdef __cplusplus
}
#endif
