#pragma once

#include "recomp_launcher.h"

// Launcher GAME-card Options menu entries. Call once before the launcher with
// the running executable so config.ini resolves next to it.
void mf_options_init(const char* executable);
const RecompLauncherCGameOption* mf_game_options(int* count);

// True by default; disabled when coop_pickup_notifications = 0 in config.ini.
bool mf_coop_pickup_alerts_enabled();
