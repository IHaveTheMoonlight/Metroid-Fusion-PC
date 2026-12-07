#include "../src/mf_widescreen.cpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

bool mf_is_mars_rom(const std::uint8_t*, std::size_t) { return false; }
bool mf_has_usa_coop_layout(const std::uint8_t*, std::size_t) { return true; }

namespace {

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    std::exit(1); \
} } while (0)

void put16(std::uint8_t* p, std::uint16_t value) {
    p[0] = std::uint8_t(value);
    p[1] = std::uint8_t(value >> 8);
}
void put32(std::uint8_t* p, std::uint32_t value) {
    put16(p, std::uint16_t(value));
    put16(p + 2, std::uint16_t(value >> 16));
}

std::vector<std::uint8_t> literal_lz77(const std::vector<std::uint8_t>& plain) {
    std::vector<std::uint8_t> encoded;
    encoded.push_back(0x10);
    encoded.push_back(std::uint8_t(plain.size()));
    encoded.push_back(std::uint8_t(plain.size() >> 8));
    encoded.push_back(std::uint8_t(plain.size() >> 16));
    for (std::size_t i = 0; i < plain.size(); i += 8) {
        encoded.push_back(0x00);
        const std::size_t count = std::min<std::size_t>(8, plain.size() - i);
        encoded.insert(encoded.end(), plain.begin() + i, plain.begin() + i + count);
    }
    return encoded;
}

void decoder_bounds() {
    std::array<std::uint8_t, 0x1000> out{};
    const std::array<std::uint8_t, 10> overlap{
        0x10, 0x08, 0x00, 0x00, 0x60, 0x11, 0x00, 0x00, 0x10, 0x00,
    };
    CHECK(decode_lz77_map(overlap.data(), overlap.size(), 8, out));
    for (unsigned i = 0; i < 8; ++i) CHECK(out[i] == 0x11);
    CHECK(!decode_lz77_map(overlap.data(), overlap.size(), 9, out));
    auto bad = overlap;
    bad[5] = 0; // literal zero, then a distance-one reference is valid
    CHECK(decode_lz77_map(bad.data(), bad.size(), 8, out));
    bad[6] = 0x10; // length 4, distance 1
    bad[7] = 0x01; // distance 2 before two output bytes exist
    CHECK(!decode_lz77_map(bad.data(), bad.size(), 8, out));
    CHECK(!decode_lz77_map(overlap.data(), 5, 8, out));
}

void wide_obj_x_range() {
    const auto previous_scene = g_scene;
    g_scene.valid = true;
    int out = 0;
    CHECK(wide_obj_x_provider(0x100, &out) == 1 && out == 0x100);
    CHECK(wide_obj_x_provider(0x11F, &out) == 1 && out == 0x11F);
    CHECK(wide_obj_x_provider(0x0FF, &out) == 0);
    CHECK(wide_obj_x_provider(0x120, &out) == 0);
    g_scene = previous_scene;
}

void room_edge_fill() {
    BgState bg;
    bg.enabled = bg.authenticated = true;
    bg.kind = BgKind::kRoomMap;
    bg.width = 2; bg.height = 1;
    std::array<std::uint8_t, 4> map{0, 0, 1, 0};
    std::array<std::uint8_t, 16> tiles{};
    put16(tiles.data(), 0x0100);
    put16(tiles.data() + 2, 0x0101);
    put16(tiles.data() + 8 + 2, 0x0107);
    bg.map = map.data();
    bg.tilemap = tiles.data();
    bg.tilemap_bytes = tiles.size();
    CHECK(expected_entry(bg, -8, 0) == 0x0100);
    CHECK(expected_entry(bg, 40, 0) == 0x0107);
    CHECK(!expected_entry(bg, 0, 16));

    GbaBus bus;
    const auto previous_scene = g_scene;
    g_scene.bus = &bus;
    g_scene.valid = true;
    g_scene.global_epoch = false;
    g_scene.backgrounds[0] = bg;
    auto* io = const_cast<std::uint8_t*>(bus.io().raw());
    unsigned columns = 0;
    std::uint16_t entry = 0;
    CHECK(tilemap_run_provider(0, -1, 0, &entry, &columns) == gba::kWsTilemapReplace);
    CHECK(entry == 0x0100 && columns == 8);
    put16(io + 0x10, 8);
    CHECK(tilemap_run_provider(0, -1, 0, &entry, &columns) == gba::kWsTilemapReplace);
    CHECK(entry == 0x0100 && columns == 1);
    put16(io + 0x10, 9);
    CHECK(tilemap_run_provider(0, -1, 0, &entry, &columns) == gba::kWsTilemapReplace);
    CHECK(entry == 0x0101 && columns == 8);
    CHECK(tilemap_run_provider(0, 40, 0, &entry, &columns) == gba::kWsTilemapReplace);
    CHECK(entry == 0x0107 && columns == 8);
    put16(io + 0x12, 16);
    CHECK(tilemap_run_provider(0, -1, 0, &entry, &columns) == gba::kWsTilemapUnavailable);
    g_scene = previous_scene;
}

struct RawFixture {
    std::vector<std::uint8_t> rom = std::vector<std::uint8_t>(0x80000, 0);
    gba::GbaBus bus;
    std::array<std::uint8_t, 0x800> bg0{};
    std::array<std::uint8_t, 0x800> bg3{};

    RawFixture() {
        constexpr std::uint32_t table = 0x08065000;
        constexpr std::uint32_t entries = 0x08065200;
        constexpr std::uint32_t entry = entries + 4 * kRoomEntryStride;
        constexpr std::uint32_t bg0_descriptor = 0x08066000;
        constexpr std::uint32_t bg3_descriptor = 0x08068000;
        put32(rom.data() + (kRoomTableLiteral - 0x08000000), table);
        put32(rom.data() + (table - 0x08000000) + 4, entries);
        put32(rom.data() + (entry - 0x08000000) + 8, bg0_descriptor);
        put32(rom.data() + (entry - 0x08000000) + 24, bg3_descriptor);
        for (unsigned i = 0; i < bg0.size(); ++i) bg0[i] = std::uint8_t(i * 7 + 1);
        for (unsigned i = 0; i < bg3.size(); ++i) bg3[i] = std::uint8_t(i * 11 + 3);
        const auto bg0_data = literal_lz77(std::vector<std::uint8_t>(bg0.begin(), bg0.end()));
        const auto bg3_data = literal_lz77(std::vector<std::uint8_t>(bg3.begin(), bg3.end()));
        put32(rom.data() + (bg0_descriptor - 0x08000000), 0);
        std::copy(bg0_data.begin(), bg0_data.end(),
                  rom.begin() + (bg0_descriptor - 0x08000000) + 4);
        put32(rom.data() + (bg3_descriptor - 0x08000000), 0);
        std::copy(bg3_data.begin(), bg3_data.end(),
                  rom.begin() + (bg3_descriptor - 0x08000000) + 4);

        bus.set_rom(rom.data(), rom.size());
        auto* iwram = bus.iwram_ptr();
        iwram[kCurrentArea - kIwramBase] = 1;
        iwram[kCurrentArea - kIwramBase + 1] = 4;
        iwram[kCurrentRoomEntry - kIwramBase + 1] = 0x47;
        iwram[kCurrentRoomEntry - kIwramBase + 4] = 0x40;
        put16(iwram + (kMainGameMode - kIwramBase), 1);
        put16(iwram + (kSubGameMode - kIwramBase), 2);
        put32(iwram + (kBackgroundsData - kIwramBase) + 0x18, 0x02026000);
        auto* io = const_cast<std::uint8_t*>(bus.io().raw());
        put16(io + 0x00, 0x0900); // BG0 + BG3
        put16(io + 0x08, 0x0000); // BG0 map base 0, 256x256
        // Stock Fusion BG3CNT: priority 3, 4bpp, char base 2, map base 6.
        put16(io + 0x0E, 0x060B);
        std::copy(bg0.begin(), bg0.end(), bus.vram_ptr());
        std::copy(bg3.begin(), bg3.end(), bus.vram_ptr() + 0x3000);
        std::copy(bg3.begin(), bg3.end(), bus.ewram_ptr() + (kBg3DecompAddress - kEwramBase));
        g_rom = rom.data();
        g_rom_size = rom.size();
        g_common_tilemap_found = true;
    }
};

void water_ring_authentication() {
    RawFixture f;
    std::vector<std::uint8_t> water(0x1000);
    for (unsigned i = 0; i < water.size(); ++i)
        water[i] = std::uint8_t(i * 13 + 9);
    const auto encoded = literal_lz77(water);
    put32(f.rom.data() + (0x08066000 - 0x08000000), 2);
    std::copy(encoded.begin(), encoded.end(),
              f.rom.begin() + (0x08066000 - 0x08000000) + 4);
    std::copy(water.begin(), water.end(), f.bus.vram_ptr());
    auto* io = const_cast<std::uint8_t*>(f.bus.io().raw());
    BgState bg0;
    put16(io + 0x08, 0x0000); // 256x256 ring over a 512x512 water asset
    CHECK(build_wrapped_background(f.bus, 0, bg0));
    f.bus.vram_ptr()[0x7ff] ^= 1;
    CHECK(!build_wrapped_background(f.bus, 0, bg0));
    f.bus.vram_ptr()[0x7ff] ^= 1;
    f.bus.vram_ptr()[0xfff] ^= 1; // outside the live ring: not compared
    CHECK(build_wrapped_background(f.bus, 0, bg0));
    f.bus.vram_ptr()[0xfff] ^= 1;
    put16(io + 0x08, 0x4000); // same byte count, different layout: reject
    CHECK(!build_wrapped_background(f.bus, 0, bg0));
}

void wrapped_layer_authentication() {
    RawFixture f;
    CHECK(current_room_entry(1, 4) != nullptr);
    CHECK(current_room_entry(1, 54) == nullptr);
    BgState bg0, bg3;
    const auto* entry = current_room_entry(1, 4);
    const std::uint32_t descriptor_address = read32(entry + 8);
    const auto* descriptor = rom_at(descriptor_address, 4);
    if (!descriptor || read32(descriptor) != 0) {
        std::fprintf(stderr, "literal=%08x area_ptr=%08x entries=%08x entry=%p offset=%zu "
                     "bytes=%02x %02x %02x %02x %02x %02x %02x %02x "
                     "descriptor_address=%08x descriptor=%p value=%08x\n",
                     read32(f.rom.data() + (kRoomTableLiteral - 0x08000000)),
                     read32(f.rom.data() + 0x65004), read32(f.rom.data() + 0x65100),
                     (const void*)entry, std::size_t(entry - f.rom.data()),
                     entry[0], entry[1], entry[2], entry[3], entry[4], entry[5], entry[6], entry[7],
                     descriptor_address, (const void*)descriptor,
                     descriptor ? read32(descriptor) : 0);
    }
    CHECK(descriptor && read32(descriptor) == 0);
    const auto* payload = rom_at(descriptor_address + 4, 4);
    std::array<std::uint8_t, 0x1000> decoded{};
    CHECK(decode_lz77_map(payload, g_rom_size - (descriptor_address + 4 - 0x08000000),
                          f.bg0.size(), decoded));
    CHECK(std::memcmp(decoded.data(), f.bg0.data(), f.bg0.size()) == 0);
    CHECK(build_wrapped_background(f.bus, 0, bg0));
    CHECK(bg0.authenticated && bg0.kind == BgKind::kHardwareWrapped);
    CHECK(build_wrapped_background(f.bus, 3, bg3));
    CHECK(bg3.authenticated && bg3.kind == BgKind::kHardwareWrapped);
    // Priority is gameplay state, not map identity: every value authenticates.
    auto* priority_io = const_cast<std::uint8_t*>(f.bus.io().raw());
    for (std::uint16_t priority = 0; priority < 4; ++priority) {
        put16(priority_io + 0x0E, std::uint16_t(0x0608 | priority));
        CHECK(build_wrapped_background(f.bus, 3, bg3));
    }
    put16(priority_io + 0x0E, 0x060B);
    CHECK(!expected_entry(bg0, -1, 0));
    bg0.enabled = bg3.enabled = true;

    g_scene = {};
    g_scene.bus = &f.bus;
    g_scene.valid = true;
    g_scene.global_epoch = false;
    g_scene.backgrounds[0] = bg0;
    g_scene.backgrounds[3] = bg3;
    CHECK(tilemap_provider(0, -1, 0, nullptr) == gba::kWsTilemapKeepWrapped);
    CHECK(tilemap_provider(3, 240, 0, nullptr) == gba::kWsTilemapKeepWrapped);
    CHECK(tilemap_provider(1, -1, 0, nullptr) == gba::kWsTilemapUnavailable);

    f.bus.vram_ptr()[0] ^= 1;
    CHECK(!build_wrapped_background(f.bus, 0, bg0));
    CHECK(build_wrapped_background(f.bus, 3, bg3));
    f.bus.vram_ptr()[0] ^= 1;
    f.bus.ewram_ptr()[kBg3DecompAddress - kEwramBase] ^= 1;
    CHECK(!build_wrapped_background(f.bus, 3, bg3));
    f.bus.ewram_ptr()[kBg3DecompAddress - kEwramBase] ^= 1;
    f.bus.vram_ptr()[0x3000] ^= 1;
    CHECK(!build_wrapped_background(f.bus, 3, bg3));
    f.bus.vram_ptr()[0x3000] ^= 1;

    auto* io = const_cast<std::uint8_t*>(f.bus.io().raw());
    put16(io + 0x08, 0x4000); // wrong BG0 size code
    CHECK(!build_wrapped_background(f.bus, 0, bg0));
    put16(io + 0x08, 0x0000);
    put16(io + 0x0E, 0x0900); // wrong BG3 map base
    CHECK(!build_wrapped_background(f.bus, 3, bg3));
}

void write_hud(gba::GbaBus& bus, bool missiles, bool bombs) {
    auto* oam = bus.oam_ptr();
    std::memset(oam, 0, 0x400);
    put16(oam + 0x00, 0x4002); put16(oam + 0x02, 0x8000); put16(oam + 0x04, 0x3050);
    put16(oam + 0x08, 0x4002); put16(oam + 0x0A, 0x8020); put16(oam + 0x0C, 0x3054);
    unsigned slot = 2;
    if (missiles) {
        put16(oam + slot * 8 + 0, 0x0002);
        put16(oam + slot * 8 + 2, 0x4044);
        put16(oam + slot * 8 + 4, 0x3058);
        ++slot;
    }
    if (bombs) {
        put16(oam + slot * 8 + 0, 0x0002);
        put16(oam + slot * 8 + 2, 0x4054);
        put16(oam + slot * 8 + 4, 0x305A);
        ++slot;
    }
    put16(oam + slot * 8 + 0, 0x000A);
    put16(oam + slot * 8 + 2, 0x00DE);
    put16(oam + slot * 8 + 4, 0x60C5);
    ++slot;
    put16(oam + slot * 8 + 0, 0x00FA);
    put16(oam + slot * 8 + 2, 0x80D6);
    put16(oam + slot * 8 + 4, 0x60DC);
}

void hud_placement() {
    RawFixture f;
    g_hud_layout_verified = true;
    g_scene = {};
    g_scene.bus = &f.bus;
    g_scene.valid = true;
    g_scene.global_epoch = false;
    for (unsigned equipment = 0; equipment < 4; ++equipment) {
        write_hud(f.bus, equipment & 1, equipment & 2);
        CHECK(cache_hud(f.bus, 22, 22, true, true));
        CHECK(g_scene.hud_count == 4 + bool(equipment & 1) + bool(equipment & 2));
        CHECK(g_scene.hud[0].x == -18 && g_scene.hud[1].x == 14);
        if (equipment & 1) CHECK(g_scene.hud[2].x == 50);
        if (equipment & 2) CHECK(g_scene.hud[2 + bool(equipment & 1)].x == 66);
        CHECK(g_scene.hud[g_scene.hud_count - 2].x == 234);
        CHECK(g_scene.hud[g_scene.hud_count - 1].x == 226);
        CHECK(g_scene.minimap_x == 226);
        int minimap_x = 0;
        CHECK(mf_widescreen_minimap_x(&f.bus, &minimap_x) && minimap_x == 226);
        CHECK(!mf_widescreen_minimap_x(nullptr, &minimap_x));
        int x = 0;
        CHECK(hud_obj_x_provider(0, g_scene.hud[0].attr0, g_scene.hud[0].attr1,
                                 g_scene.hud[0].attr2, &x) && x == -18);
        CHECK(!hud_obj_x_provider(0, 0xFFFF, g_scene.hud[0].attr1,
                                  g_scene.hud[0].attr2, &x));
        CHECK(!hud_obj_x_provider(int(g_scene.hud_count), 0, 0, 0, &x));
    }
    write_hud(f.bus, true, true);
    CHECK(cache_hud(f.bus, 30, 12, true, true));
    CHECK(g_scene.hud[0].x == -26 && g_scene.minimap_x == 216);
    CHECK(cache_hud(f.bus, 168, 168, true, true));
    CHECK(g_scene.hud[0].x == -164 && g_scene.minimap_x == 372);
    CHECK(cache_hud(f.bus, 22, 22, false, true));
    CHECK(g_scene.hud[0].x == 0 && g_scene.minimap_x == 226);
    CHECK(cache_hud(f.bus, 3, 9, true, true));
    CHECK(g_scene.hud[0].x == 0 && g_scene.minimap_x == 214);
    f.bus.oam_ptr()[0] ^= 1;
    CHECK(!cache_hud(f.bus, 22, 22, true, true) && g_scene.hud_count == 0);
}

void hud_render_integration() {
    RawFixture f;
    write_hud(f.bus, false, false);
    g_hud_layout_verified = true;
    g_scene = {};
    g_scene.bus = &f.bus;
    g_scene.valid = true;
    g_scene.global_epoch = false;
    CHECK(cache_hud(f.bus, 22, 22, true, true));
    auto* io = const_cast<std::uint8_t*>(f.bus.io().raw());
    put16(io + 0x00, 0x5100);
    put16(io + 0x42, 0x00F0);
    put16(io + 0x46, 0x00A0);
    put16(io + 0x48, 0x3F00);
    put16(io + 0x4A, 0x0020);
    const std::size_t health_tile = 0x10000 + 0x50 * 32;
    std::fill_n(f.bus.vram_ptr() + health_tile, 8 * 32, static_cast<uint8_t>(0x11));
    put16(f.bus.pal_ptr() + 0x262, 0x001F); // OBJ palette 3, color 1 = red.
    gba::g_ws_tilemap_provider = nullptr;
    gba::g_ws_authored_margin_layers = 0;
    gba::g_ws_obj_native_clip = 0;
    gba::g_ws_obj_margin_window_passthrough = 1;
    gba::g_ws_pillarbox = 0;
    gba::g_ws_pillarbox_left = 0;
    gba::g_ws_pillarbox_right = 0;
    gba::g_ws_obj_attr_x_provider = &hud_obj_x_provider;
    gba::GbaPpu ppu;
    ppu.set_view_margins(22, 22, 0, 0);
    std::vector<std::uint8_t> wide(gba::GbaPpu::kMaxFramebufferBytes, 0);
    ppu.render(wide.data(), 0x5100, io, f.bus.vram_ptr(), f.bus.oam_ptr(), f.bus.pal_ptr());
    const auto red = [&](unsigned x) {
        const auto* p = wide.data() + (2u * 284 + x) * 3;
        return p[0] == 255 && p[1] == 0 && p[2] == 0;
    };
    CHECK(red(4));  // health left docked four pixels inside the wide edge
    CHECK(red(36)); // health right keeps the group's native spacing
    CHECK(red(63));
    gba::g_ws_obj_attr_x_provider = nullptr;
    gba::g_ws_obj_margin_window_passthrough = 0;
}

void raw_frame_policy() {
    RawFixture f;
    g_registered_buses = {};
    mf_widescreen_register_bus(&f.bus);
    mf_widescreen_init(22, 22);
    gbarecomp::ExtendedViewFrameInfo frame;
    frame.view_width = 284;
    frame.extra_left = frame.extra_right = 22;
    frame.io = f.bus.io().raw();
    frame.io_size = 0x400;
    frame.state_epoch = 1;
    mf_widescreen_frame(&frame);
    CHECK(g_scene.valid && !gba::g_ws_pillarbox);
    CHECK(tilemap_provider(0, -1, 0, nullptr) == gba::kWsTilemapKeepWrapped);
    CHECK(tilemap_provider(3, 240, 0, nullptr) == gba::kWsTilemapKeepWrapped);

    f.bus.vram_ptr()[0] ^= 1;
    mf_widescreen_frame(&frame);
    CHECK(g_scene.valid && !gba::g_ws_pillarbox);
    CHECK(g_scene.backgrounds[0].kind == BgKind::kUnavailable);
    CHECK(tilemap_provider(0, -1, 0, nullptr) == gba::kWsTilemapUnavailable);
    CHECK(tilemap_provider(3, 240, 0, nullptr) == gba::kWsTilemapKeepWrapped);

    f.bus.vram_ptr()[0x3000] ^= 1;
    mf_widescreen_frame(&frame);
    CHECK(!g_scene.valid && gba::g_ws_pillarbox);
}

void transition_scene() {
    RawFixture f;
    g_registered_buses = {};
    mf_widescreen_register_bus(&f.bus);
    mf_widescreen_init(22, 22);
    gbarecomp::ExtendedViewFrameInfo frame;
    frame.view_width = 284;
    frame.extra_left = frame.extra_right = 22;
    frame.io = f.bus.io().raw();
    frame.io_size = 0x400;
    frame.state_epoch = 1;
    auto* iwram = f.bus.iwram_ptr();
    auto* io = const_cast<std::uint8_t*>(f.bus.io().raw());
    const auto sub = [&](std::uint16_t value) {
        put16(iwram + (kSubGameMode - kIwramBase), value);
    };

    // A restore or rollback in the middle of a fade has no previous scene.
    sub(3);
    iwram[kColorFadingStage - kIwramBase] = 1;
    mf_widescreen_frame(&frame);
    CHECK(g_scene.valid && !gba::g_ws_pillarbox);
    CHECK(tilemap_provider(3, 240, 0, nullptr) == gba::kWsTilemapKeepWrapped);
    // BG1 has no proven room map in this fixture: transparent, never borrowed.
    CHECK(g_scene.backgrounds[1].kind == BgKind::kUnavailable);

    // Door tunnel: BG3 moves to char base 1 and still wraps its hardware ring.
    put16(io + 0x0E, 0x4604);
    f.bus.vram_ptr()[0x3000] ^= 1;
    sub(1);
    ++frame.state_epoch;
    mf_widescreen_frame(&frame);
    CHECK(g_scene.valid && !gba::g_ws_pillarbox);
    CHECK(tilemap_provider(3, 240, 0, nullptr) == gba::kWsTilemapKeepWrapped);

    // The pause flag is set while the room fades out, then the menu takes over.
    iwram[kPauseScreenFlag - kIwramBase] = 2;
    sub(3);
    mf_widescreen_frame(&frame);
    CHECK(g_scene.valid && !gba::g_ws_pillarbox);
    sub(0);
    mf_widescreen_frame(&frame);
    CHECK(!g_scene.valid && gba::g_ws_pillarbox);
    iwram[kPauseScreenFlag - kIwramBase] = 0;
    iwram[kIsLoadingFile - kIwramBase] = 1;
    mf_widescreen_frame(&frame);
    CHECK(!g_scene.valid && gba::g_ws_pillarbox);
}

void real_fog_assets(const char* path) {
    std::ifstream input(path, std::ios::binary);
    CHECK(input.good());
    std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(input)),
                                  std::istreambuf_iterator<char>());
    mf_widescreen_set_rom(rom.data(), rom.size());
    CHECK(g_hud_layout_verified);
    constexpr std::array<std::uint8_t, 20> fog_sha1{
        0x8f,0xe9,0xc9,0x55,0x72,0xc2,0x21,0xc5,0xa7,0x25,
        0x71,0xca,0x92,0xda,0x4c,0xed,0xdd,0x78,0x07,0xff,
    };
    for (std::uint8_t room : {4, 9, 13, 15, 32}) {
        const auto* entry = current_room_entry(1, room);
        CHECK(entry);
        const std::uint32_t descriptor_address = read32(entry + 8);
        const auto* payload = rom_at(descriptor_address + 4, 4);
        CHECK(payload);
        std::array<std::uint8_t, 0x1000> decoded{};
        CHECK(decode_lz77_map(payload, g_rom_size - (descriptor_address + 4 - 0x08000000),
                              0x800, decoded));
        CHECK(gba::sha1(decoded.data(), 0x800).bytes == fog_sha1);
    }
    const auto* entry = current_room_entry(1, 4);
    const std::uint32_t bg3_descriptor = read32(entry + 24);
    const auto* bg3_payload = rom_at(bg3_descriptor + 4, 4);
    CHECK(bg3_payload);
    std::array<std::uint8_t, 0x1000> bg3{};
    CHECK(decode_lz77_map(bg3_payload, g_rom_size - (bg3_descriptor + 4 - 0x08000000),
                          0x1000, bg3));
    std::puts("real USA fog assets PASS");
}

// A camera against the room's two-block border at a 304px view: a screen
// shake's 2px nudge must not undock the HUD, but a real overhang still does.
void hud_sides_through_shake() {
    std::array<BgState, 4> bgs{};
    auto& bg = bgs[1];
    bg.kind = BgKind::kRoomMap;
    bg.width = 34;
    bool left = false, right = false;
    for (int shake : {0, -2, 2}) {
        bg.base_x = 32;
        bg.hofs = std::uint16_t(32 + shake);
        room_sides_available(bgs, 32, 32, left, right);
        CHECK(left && right);
        bg.base_x = 34 * 16 - 32 - 240;
        bg.hofs = std::uint16_t((bg.base_x & 511) + shake);
        room_sides_available(bgs, 32, 32, left, right);
        CHECK(left && right);
    }
    bg.base_x = 32;
    bg.hofs = 32;
    room_sides_available(bgs, 40, 40, left, right);
    CHECK(!left && right);
    bg.base_x = 34 * 16 - 32 - 240;
    bg.hofs = std::uint16_t(bg.base_x);
    room_sides_available(bgs, 40, 40, left, right);
    CHECK(left && !right);
}

// Structural BG1 margin fill rules:
// - BG2-framed rooms without a canonical deep-interior solid BG1 shell keep
//   their clean black exterior hull (never cloning BG2 floors/lights/walls).
// - Normal BG1 rooms pick their canonical deep-interior solid metatile (rejecting
//   bright/emissive neon/lamp tiles and black tiles), fill thin-ceiling/wall
//   border voids with the canonical solid block instead of doubling surface trim,
//   and tile full 16x16 solid metatiles past horizontal room edges without 8px
//   half-tile smearing.
void margin_fill_structural_bg1_only() {
    GbaBus bus;
    std::vector<std::uint8_t> rom(0x4000, 0);
    bus.set_rom(rom.data(), rom.size());

    auto* io = const_cast<std::uint8_t*>(bus.io().raw());
    auto* vram = bus.vram_ptr();
    auto* pal = bus.pal_ptr();
    auto* iwram = bus.iwram_ptr();
    auto* ewram = bus.ewram_ptr();

    put16(io + 0x00, 0x0600);  // BG1 + BG2 enabled
    put16(io + 0x0A, 0x0001);  // BG1: char base 0, 4bpp, priority 1
    put16(io + 0x0C, 0x0002);  // BG2: char base 0, 4bpp, priority 2
    put16(io + 0x14, 32);      // BG1HOFS = 32 (block_x = 2 at screen x = 0)
    put16(io + 0x16, 32);      // BG1VOFS = 32 (block_y = 2 at screen y = 0)
    put16(io + 0x18, 32);      // BG2HOFS = 32
    put16(io + 0x1A, 32);      // BG2VOFS = 32

    // Palette 0: index 1 = black (0), index 2 = dark structural steel (8,8,10),
    // index 3 = bright neon cyan (10,31,31).
    put16(pal + 0, 0x0000);
    put16(pal + 2, 0x0000);
    put16(pal + 4, std::uint16_t(8 | (8 << 5) | (10 << 10)));
    put16(pal + 6, std::uint16_t(10 | (31 << 5) | (31 << 10)));

    // Tile 0: clear, Tile 1: black solid, Tile 2 & 3: structural steel L/R halves,
    // Tile 4: bright emissive neon lamp.
    std::memset(vram + 0 * 32, 0x00, 32);
    std::memset(vram + 1 * 32, 0x11, 32);
    std::memset(vram + 2 * 32, 0x22, 32);
    std::memset(vram + 3 * 32, 0x22, 32);
    std::memset(vram + 4 * 32, 0x33, 32);

    // TileLook classification sanity check.
    CHECK(tile_look(bus, 1, 0) == TileLook::kClear);
    CHECK(tile_look(bus, 1, 1) == TileLook::kBlackSolid);
    CHECK(tile_look(bus, 1, 2) == TileLook::kColour);
    CHECK(tile_look(bus, 1, 4) == TileLook::kBright);

    // Room tilemap (metatiles 0..4, 8 bytes each):
    // 0 = clear, 1 = black hull, 2 = structural steel (L=2, R=3), 3 = ceiling trim,
    // 4 = bright neon light.
    std::array<std::uint8_t, 5 * 8> tilemap{};
    auto set_meta = [&](std::size_t m, std::uint16_t tl, std::uint16_t tr,
                        std::uint16_t bl, std::uint16_t br) {
        put16(tilemap.data() + m * 8 + 0, tl);
        put16(tilemap.data() + m * 8 + 2, tr);
        put16(tilemap.data() + m * 8 + 4, bl);
        put16(tilemap.data() + m * 8 + 6, br);
    };
    set_meta(0, 0, 0, 0, 0);
    set_meta(1, 1, 1, 1, 1);
    set_meta(2, 2, 3, 2, 3);
    set_meta(3, 2, 2, 3, 3);
    set_meta(4, 4, 4, 4, 4);

    // 19x14 room in EWRAM: clipdata at 0x02026000, collision table at 0x02028000,
    // behavior table at 0x02028100.
    constexpr int kW = 19, kH = 14;
    constexpr std::uint32_t kClipAddr = 0x02026000u;
    constexpr std::uint32_t kColAddr = 0x02028000u;
    constexpr std::uint32_t kBehAddr = 0x02028100u;
    put32(iwram + (kBackgroundsData - kIwramBase) + 0x18u, kClipAddr);
    put16(iwram + (kBackgroundsData - kIwramBase) + 0x1Cu, kW);
    put16(iwram + (kBackgroundsData - kIwramBase) + 0x1Eu, kH);
    put32(iwram + (kTilemapPointers - kIwramBase) + 4u, kColAddr);
    put32(iwram + (kTilemapPointers - kIwramBase) + 8u, kBehAddr);
    ewram[kColAddr - kEwramBase + 0x00] = 0;  // air
    ewram[kColAddr - kEwramBase + 0x10] = 1;  // CLIPDATA_TYPE_SOLID
    put16(ewram + (kBehAddr - kEwramBase) + 0x10 * 2, 0);

    std::vector<std::uint8_t> bg1_map(kW * kH * 2, 0);
    std::vector<std::uint8_t> bg2_map(kW * kH * 2, 0);
    auto set_cell = [&](std::vector<std::uint8_t>& map, int x, int y, std::uint16_t v) {
        put16(map.data() + (std::size_t(y) * kW + x) * 2, v);
    };
    auto set_clip = [&](int x, int y, std::uint16_t v) {
        put16(ewram + (kClipAddr - kEwramBase) + (std::size_t(y) * kW + x) * 2, v);
    };

    // Border clipdata = solid (y in {0,1,2,11,12,13} or x in {0,1,17,18}); interior = air.
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            const bool border = (y <= 2 || y >= 11 || x <= 1 || x >= 17);
            set_clip(x, y, border ? 0x10 : 0x00);
        }
    }

    // Case A: BG2-framed room (like Docking Bay): BG1 empty, BG2 has bright ceiling/floor
    // surrounded by black hull (metatile 1) at y=0,1,12,13 and x=0,18.
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            const bool outer = (y <= 1 || y >= 12 || x == 0 || x == 18);
            set_cell(bg2_map, x, y, outer ? 1 : 4);
        }
    }

    const auto previous_scene = g_scene;
    g_solid_fill_cache = {};
    g_scene = {};
    g_scene.bus = &bus;
    g_scene.valid = true;
    g_scene.global_epoch = false;
    for (int bg : {1, 2}) {
        auto& st = g_scene.backgrounds[bg];
        st.enabled = st.authenticated = true;
        st.kind = BgKind::kRoomMap;
        st.width = kW; st.height = kH;
        st.base_x = 32; st.base_y = 32;
        st.hofs = 32; st.vofs = 32;
        st.map = (bg == 1) ? bg1_map.data() : bg2_map.data();
        st.tilemap = tilemap.data();
        st.tilemap_bytes = tilemap.size();
    }

    g_fill_frame = (g_fill_frame + 1u) & 0xFFFFFFu;
    g_scene.solid_fill_metatile = resolve_room_solid_fill(bus, 0, 0);
    CHECK(g_scene.solid_fill_metatile == 0);
    // Out-of-bounds top/bottom/right margins stay clean black (never clone BG2).
    CHECK(fill_shift(bus, 80, -8).kind == FillKind::kNone);
    CHECK(fill_shift(bus, 80, 168).kind == FillKind::kNone);
    CHECK(fill_shift(bus, 260, 80).kind == FillKind::kNone);

    // Case B: Normal BG1 room with canonical deep-interior solid steel (metatile 2)
    // along bottom/sides and a black border pocket at top (y=0,1 = metatile 1) above
    // a 1-block-thick ceiling surface (y=2 = metatile 3, air at y=3).
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            if (y <= 1) set_cell(bg1_map, x, y, 1);       // black pocket in top border
            else if (y == 2) set_cell(bg1_map, x, y, 3);  // ceiling surface trim
            else if (y >= 11 || x <= 1 || x >= 17) set_cell(bg1_map, x, y, 2);  // solid steel
            else set_cell(bg1_map, x, y, 0);
        }
    }
    g_solid_fill_cache = {};
    g_fill_frame = (g_fill_frame + 1u) & 0xFFFFFFu;
    g_scene.solid_fill_metatile = resolve_room_solid_fill(bus, 0, 1);
    CHECK(g_scene.solid_fill_metatile == 2);
    // Top black pocket above 1-block ceiling fills with canonical solid steel (not ceiling trim!).
    CHECK(fill_shift(bus, 80, -8).kind == FillKind::kSolidMetatile);

    // Case C: Past room right edge (world_x = 19*16 = 304 -> hardware_x = 272 and 280),
    // BG1 tiles both 8x8 halves of metatile 2 (tiles 2 and 3) in 16px phase instead of
    // smearing tile 3.
    std::uint16_t e0 = 0, e1 = 0;
    unsigned cols = 0;
    CHECK(tilemap_run_provider(1, 272, 168, &e0, &cols) == gba::kWsTilemapReplace);
    CHECK(tilemap_run_provider(1, 280, 168, &e1, &cols) == gba::kWsTilemapReplace);
    CHECK(e0 == 2 && e1 == 3);

    g_solid_fill_cache = {};
    g_scene = previous_scene;
}

} // namespace

int main(int argc, char** argv) {
    decoder_bounds();
    water_ring_authentication();
    wide_obj_x_range();
    room_edge_fill();
    wrapped_layer_authentication();
    hud_placement();
    hud_sides_through_shake();
    hud_render_integration();
    raw_frame_policy();
    transition_scene();
    margin_fill_structural_bg1_only();
    if (argc > 1) real_fog_assets(argv[1]);
    std::puts("Fusion widescreen raw-map authentication PASS");
    return 0;
}
