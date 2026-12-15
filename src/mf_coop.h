#pragma once

#include <cstddef>
#include <cstdint>

namespace gbarecomp { struct GbaNetplayLaunch; }

constexpr std::uint32_t MF_COOP_OPT_HEALTHLINK      = 1u << 0;
constexpr std::uint32_t MF_COOP_OPT_DEATHLINK       = 1u << 1;
constexpr std::uint32_t MF_COOP_OPT_INSTANT_PICKUPS = 1u << 2;
constexpr std::uint32_t MF_COOP_OPT_PICKUP_ALERTS   = 1u << 3;  // lobby: show pickup alert banners
constexpr std::uint32_t MF_COOP_OPT_LOBBY_LAUNCH    = 1u << 4;  // game_options came from an online lobby

void mf_configure_coop(gbarecomp::GbaNetplayLaunch&);
bool mf_is_mars_rom(const std::uint8_t* rom, std::size_t size);

// Optional lobby display name for a netplay seat (empty/null when unknown).
const char* mf_coop_seat_name(unsigned seat);
