#pragma once

#include "recomp_launcher.h"

// Launcher GAME-card Options menu entries. Call once before the launcher with
// the running executable so config.ini resolves next to it.
void mf_options_init(const char* executable);
const RecompLauncherCGameOption* mf_game_options(int* count);

// True by default; disabled when coop_pickup_notifications = 0 in config.ini.
bool mf_coop_pickup_alerts_enabled();

// Audio page levels: Music and Sound effects (config.ini music_volume /
// sfx_volume, 0-100, default 100).
const RecompLauncherCGameVolume* mf_game_volumes(int* count);

// Cheats page toggles: Infinite health / missiles / power bombs and Reveal
// map / items / blocks (config.ini infinite_health, infinite_missiles,
// infinite_power_bombs, reveal_map, reveal_items, reveal_blocks).
const RecompLauncherCGameOption* mf_game_cheats(int* count);
