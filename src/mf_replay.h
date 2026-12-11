// mf_replay.h - run replay recording: Samus's path through the map.
//
// While playing (solo), the recorder samples Samus's sector, room and
// continuous minimap position a few times a second, and keeps a rolling
// copy of each visited sector's minimap tiles from EWRAM. The trace can
// be exported as a self-contained HTML page (replays/*.html) that animates
// the route sector by sector until the game is beaten (auto-exported when
// the ending mode starts) or on demand from the Audio menu.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct MfReplaySample {
    float t = 0.0f;        // seconds of in-game time
    std::uint8_t area = 0; // sector index 0..6
    std::uint8_t room = 0; // room index within the sector
    float mx = 0.0f;       // minimap tile coordinates (continuous)
    float my = 0.0f;
    bool brk = false;      // discontinuity before this sample (death
                           // respawn, teleport, savestate/file load,
                           // resumed session): no trail segment into it
};

struct MfReplayData {
    std::vector<MfReplaySample> samples;
    std::array<std::vector<std::uint16_t>, 7> minimaps;  // 32x32 tiles per area
    std::array<bool, 7> has_map{};
    bool beaten = false;
};

// Called once at boot with the config.ini path (record_replay toggle).
void mf_replay_init(const char* config_path);

// Per-frame host tick (chained after the item tracker in the game).
void mf_replay_tick();

const MfReplayData& mf_replay_data();
void mf_replay_reset();
bool mf_replay_enabled();

// In-game menu (Audio section): Now-playing-style rows for the recorder.
const void* mf_replay_menu_items(std::size_t* count);
int mf_replay_ui_get(const char* key, int* value_out);
int mf_replay_ui_set(const char* key, int value);
int mf_replay_ui_enabled(const char* key);
int mf_replay_ui_action(const char* key);

// Writes a self-contained animated replay page. False when there is
// nothing to show or the file cannot be written.
bool mf_replay_write_html(const char* path, const MfReplayData& data);

// Checkpoint persistence (replays/current.mfrec): the trace is appended
// periodically while playing and reloaded at boot, so quitting and
// returning resumes the same replay instead of starting over.
bool mf_replay_write_checkpoint(const char* path, const MfReplayData& data);
bool mf_replay_read_checkpoint(const char* path, MfReplayData& out);
