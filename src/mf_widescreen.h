#pragma once

#include <cstddef>
#include <cstdint>

namespace gbarecomp {
struct ExtendedViewFrameInfo;
}
namespace gba { class GbaBus; }

// Presentation-only widescreen support. The guest keeps its native 240x160
// state; the provider reads the live decompressed room maps to author the
// horizontal margins. Unknown layouts/scenes fail closed to pillarboxing.
void mf_widescreen_set_rom(const std::uint8_t* rom, std::size_t size);
void mf_widescreen_register_bus(gba::GbaBus* bus);
void mf_widescreen_init(std::uint32_t extra_left, std::uint32_t extra_right);
void mf_widescreen_frame(const gbarecomp::ExtendedViewFrameInfo* frame);
// Present-time HUD placement for the host-only co-op compositor. Returns false
// unless this exact bus has a currently authorized wide HUD frame.
bool mf_widescreen_minimap_x(const gba::GbaBus* bus, int* out_x);
#if defined(MF_DEV_TOOLS)
#include <string>
// Test builds only: JSON snapshot of the current widescreen scene decision.
std::string mf_widescreen_debug_json();
#endif
