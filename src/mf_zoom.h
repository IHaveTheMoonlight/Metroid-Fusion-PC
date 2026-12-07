#pragma once

#include <cstddef>
#include <cstdint>

// Camera zoom-out (config.ini [MetroidFusion] camera_zoom): 0 = off,
// 1 = 1.25x more world on each axis (240x160 -> 300x200; 16:9 widescreen
// 284x160 -> 355x200). Presentation only: the guest keeps its native 240x160
// camera and Samus stays centred; mf_widescreen's providers author the extra
// rows and columns, and unsupported scenes (menus, map, cutscenes) fall back
// to the native picture scaled over the view.
enum : int { kMfZoomOff = 0, kMfZoom125 = 1, kMfZoomCount = 2 };

// Reads camera_zoom from the config file (call again to re-read it).
void mf_zoom_init(const char* config_path);
int mf_zoom_get();
// Live change (in-game menu). Not written to config.ini.
void mf_zoom_set(int mode);
// RunOptions::view_zoom_percent: 100 or 125.
int mf_zoom_view_percent();
// RunOptions::patch_rom step. Re-reads the config, then (zoom on) widens the
// game's vertical sprite/projectile on-screen checks so objects are drawn in
// the new top/bottom rows. Every site is checked against the stock bytes and
// skipped when it differs (hacks, randomizers). Solo only: co-op has its own
// patch_rom and never applies this.
void mf_zoom_patch_rom(std::uint8_t* rom, std::size_t size);

// In-game menu: Graphics > Camera zoom (RecompRuntimeUiItem array). Setting it
// applies live and saves camera_zoom to config.ini.
const void* mf_zoom_menu_items(std::size_t* count);
int mf_zoom_ui_get(const char* key, int* value_out);
int mf_zoom_ui_set(const char* key, int value);
