#pragma once

#include <cstddef>
#include <cstdint>

namespace gbarecomp { struct GbaNetplayLaunch; }

void mf_configure_coop(gbarecomp::GbaNetplayLaunch&);
bool mf_is_mars_rom(const std::uint8_t* rom, std::size_t size);
