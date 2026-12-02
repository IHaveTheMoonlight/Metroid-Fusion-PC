// Development-only TCP commands (built only with -DMF_DEV_TOOLS=ON; never
// shipped). The headless `--tcp` debug server can already read memory and
// grab frames; this adds guest-RAM writes (to warp between rooms in tests)
// and a dump of the widescreen scene state.
#include "mf_widescreen.h"

#include "gba_bus.h"
#include "mini_json.h"
#include "runtime_bus_bridge.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

int mf_dev_tcp_command(const char* request,
                       void (*write)(void* ctx, const char* data, std::size_t len),
                       void* write_ctx) {
    gbarecomp::json::Value v;
    std::string error;
    if (!gbarecomp::json::parse(request, v, &error) || !v.is_object()) return 0;
    const std::string cmd = v.str("cmd");
    auto reply = [&](const std::string& s) {
        write(write_ctx, s.data(), s.size());
        return 1;
    };
    if (cmd == "mf_ws") return reply(mf_widescreen_debug_json());
    if (cmd != "mf_write") return 0;

    gba::GbaBus* bus = gbarecomp::active_bus();
    const auto address = static_cast<std::uint32_t>(v.integer("addr", 0));
    const std::string hex = v.str("hex");
    if (!bus || hex.empty() || (hex.size() & 1u)) return reply("{\"ok\":false}");
    const std::size_t count = hex.size() / 2u;
    std::uint8_t* base = nullptr;
    std::size_t offset = 0, limit = 0;
    if (address >= 0x03000000u && address < 0x03008000u) {
        base = bus->iwram_ptr(); offset = address - 0x03000000u; limit = 0x8000u;
    } else if (address >= 0x02000000u && address < 0x02040000u) {
        base = bus->ewram_ptr(); offset = address - 0x02000000u; limit = 0x40000u;
    }
    if (!base || count > limit - offset) return reply("{\"ok\":false}");
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < count; ++i) {
        const int hi = nibble(hex[i * 2]), lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return reply("{\"ok\":false}");
        base[offset + i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return reply("{\"ok\":true}");
}
