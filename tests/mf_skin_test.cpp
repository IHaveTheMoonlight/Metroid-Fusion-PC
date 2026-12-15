#include "gba_bus.h"
#include "gba_ppu.h"
#include "mf_coop.h"
#include "mf_sax.h"
#include "mf_skin.h"
#include "mf_skin_pack.h"
#include "mf_widescreen.h"
#include "multiplayer_launch.h"
#include "multiplayer_session.h"
#include "presentation_layout.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); std::exit(1); \
} } while (0)

bool mf_has_usa_coop_layout(const std::uint8_t*, std::size_t) { return true; }
bool mf_is_usa_debug_rom(const std::uint8_t*, std::size_t) { return false; }
void mf_widescreen_init(std::uint32_t, std::uint32_t) {}
void mf_widescreen_frame(const gbarecomp::ExtendedViewFrameInfo*) {}
void mf_widescreen_register_bus(gba::GbaBus*) {}
void mf_widescreen_set_rom(const std::uint8_t*, std::size_t) {}
bool mf_widescreen_minimap_x(const gba::GbaBus*, int*) { return false; }
namespace gbarecomp { class HostOverlay; }
void mf_lighting_overlay(gbarecomp::HostOverlay*) {}
bool mf_sax_elevator_riding() { return false; }
bool mf_sax_boost_view(MfSaxBoostView*) { return false; }

namespace {
constexpr unsigned rom_base = 0x08000000;
constexpr unsigned tile = 0x2b505a;
constexpr unsigned palette = 0x28dd7c;
constexpr unsigned oam = 0x300000;

void write16(std::uint8_t* bytes, unsigned value) {
    bytes[0] = value & 0xff;
    bytes[1] = (value >> 8) & 0xff;
}

void write32(std::uint8_t* bytes, unsigned value) {
    write16(bytes, value);
    write16(bytes + 2, value >> 16);
}

void append_record(std::string& pack, unsigned key, const std::uint8_t* data, std::size_t len) {
    std::array<std::uint8_t, 4> encoded{};
    write32(encoded.data(), key);
    pack.append(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    pack.append(reinterpret_cast<const char*>(data), len);
}

MfSkinPack create_pack_v1(unsigned rgb555) {
    std::string bytes = "MFS1";
    std::array<std::uint8_t, 32> pixels;
    pixels.fill(0x22);
    append_record(bytes, tile, pixels.data(), pixels.size());
    std::array<std::uint8_t, 32> colors{};
    write16(colors.data() + 4, rgb555);
    append_record(bytes, MfSkinPack::palette_key | palette, colors.data(), colors.size());
    MfSkinPack pack;
    CHECK(pack.load(bytes));
    CHECK(pack.scale() == 1);
    CHECK(!pack.load(bytes + "x"));
    return pack;
}

// Create a 2x MFS2 pack where each 16x16 tile has distinct subpixel colors:
// left half of every 2x2 cell = index 2 (green), right half = index 3 (blue).
std::string create_pack_v2_bytes(unsigned scale, unsigned c2, unsigned c3) {
    std::string bytes = "MFS2";
    bytes.push_back(static_cast<char>(scale));
    bytes.push_back(0);
    bytes.push_back(0);
    bytes.push_back(0);

    const std::size_t tile_bytes = 32u * scale * scale;
    std::vector<std::uint8_t> pixels(tile_bytes, 0x32); // even subpixel=2, odd subpixel=3
    append_record(bytes, tile, pixels.data(), pixels.size());

    std::array<std::uint8_t, 32> colors{};
    write16(colors.data() + 4, c2);
    write16(colors.data() + 6, c3);
    append_record(bytes, MfSkinPack::palette_key | palette, colors.data(), colors.size());
    return bytes;
}

void test_mfs2_validation() {
    const auto valid2 = create_pack_v2_bytes(2, 31u << 5, 31u << 10);
    MfSkinPack p2;
    CHECK(p2.load(valid2));
    CHECK(p2.scale() == 2);
    CHECK(p2.tile_byte_size() == 128);
    CHECK(p2.find(tile) != nullptr);
    CHECK(p2.find_1x(tile) != nullptr);
    CHECK(p2.find(MfSkinPack::palette_key | palette) != nullptr);

    // Reject bad scale (0 and 5), non-zero reserved bytes, truncation, trailing bytes.
    auto bad_scale0 = valid2; bad_scale0[4] = 0; CHECK(!p2.load(bad_scale0));
    auto bad_scale5 = valid2; bad_scale5[4] = 5; CHECK(!p2.load(bad_scale5));
    auto bad_res = valid2; bad_res[5] = 1; CHECK(!p2.load(bad_res));
    CHECK(!p2.load(valid2.substr(0, valid2.size() - 1)));
    CHECK(!p2.load(valid2 + "z"));

    // 4x pack also loads cleanly.
    const auto valid4 = create_pack_v2_bytes(4, 31u, 31u << 5);
    MfSkinPack p4;
    CHECK(p4.load(valid4));
    CHECK(p4.scale() == 4);
    CHECK(p4.tile_byte_size() == 512);

    // MFS3 full-body sprite pack validation + PPU full-frame override (beyond stock 8x8 OAM bounds!)
    auto make_mfs3 = [](unsigned scale, std::uint16_t w, std::uint16_t h,
                        std::uint32_t oam_off, std::int16_t ox, std::int16_t oy,
                        std::uint8_t flags, std::uint8_t rep_end) {
        std::string b = "MFS3";
        b.push_back(static_cast<char>(scale));
        b.push_back(0);
        std::array<std::uint8_t, 2> sc{};
        write16(sc.data(), 1);
        b.append(reinterpret_cast<const char*>(sc.data()), 2);
        std::array<std::uint8_t, 4> wh{};
        write16(wh.data(), w);
        write16(wh.data() + 2, h);
        b.append(reinterpret_cast<const char*>(wh.data()), 4);
        const std::size_t row_bytes = (static_cast<std::size_t>(w) + 1u) / 2u;
        std::vector<std::uint8_t> pix(row_bytes * h, 0x32); // even=idx2, odd=idx3
        b.append(reinterpret_cast<const char*>(pix.data()), pix.size());
        std::array<std::uint8_t, 4> bc{};
        write32(bc.data(), 1);
        b.append(reinterpret_cast<const char*>(bc.data()), 4);
        std::array<std::uint8_t, 12> bind{};
        write32(bind.data(), oam_off);
        write16(bind.data() + 4, 0);
        write16(bind.data() + 6, static_cast<std::uint16_t>(ox));
        write16(bind.data() + 8, static_cast<std::uint16_t>(oy));
        bind[10] = flags;
        bind[11] = rep_end;
        b.append(reinterpret_cast<const char*>(bind.data()), 12);
        std::array<std::uint8_t, 32> colors{};
        write16(colors.data() + 4, 31u << 5);  // idx 2 = green
        write16(colors.data() + 6, 31u << 10); // idx 3 = blue
        append_record(b, MfSkinPack::palette_key | palette, colors.data(), colors.size());
        return b;
    };
    const auto v3 = make_mfs3(2, 24, 24, 0x2c0000u, -12, -12, 0, 64);
    MfSkinPack p3;
    CHECK(p3.load(v3));
    CHECK(p3.scale() == 2);
    CHECK(p3.has_frames());
    MfSkinPack::ResolvedFrame rf{};
    CHECK(p3.find_frame(0x2c0000u, rf));
    CHECK(rf.width == 24 && rf.height == 24 && rf.offset_x == -12 && rf.offset_y == -12 && !rf.hflip);
    CHECK(!p3.find_frame(0x2c0002u, rf));
    // Reject out-of-range OAM offset, invalid flags, and rep_end=0.
    CHECK(!p3.load(make_mfs3(2, 24, 24, 0x100000u, 0, 0, 0, 64)));
    CHECK(!p3.load(make_mfs3(2, 24, 24, 0x2c0000u, 0, 0, 4, 64)));
    CHECK(!p3.load(make_mfs3(2, 24, 24, 0x2c0000u, 0, 0, 0, 0)));

    // MFS4: bindings qualified by body/legs graphics, since several frames
    // share one OAM layout. Most specific binding wins; 0 = any.
    {
        struct Bind { std::uint32_t oam, body, legs; std::uint16_t sprite; std::int16_t ox; int flags = -1; };
        auto make_mfs4 = [](const std::vector<Bind>& binds) {
            std::string b = "MFS4";
            b.push_back(1);
            b.push_back(0);
            std::array<std::uint8_t, 2> sc{};
            write16(sc.data(), 3);
            b.append(reinterpret_cast<const char*>(sc.data()), 2);
            for (std::uint16_t w : {2, 4, 6}) {
                std::array<std::uint8_t, 4> wh{};
                write16(wh.data(), w);
                write16(wh.data() + 2, 1);
                b.append(reinterpret_cast<const char*>(wh.data()), 4);
                b.append(static_cast<std::size_t>(w / 2), '\x11');
            }
            std::array<std::uint8_t, 4> bc{};
            write32(bc.data(), static_cast<std::uint32_t>(binds.size()));
            b.append(reinterpret_cast<const char*>(bc.data()), 4);
            for (const auto& x : binds) {
                std::array<std::uint8_t, 20> rec{};
                write32(rec.data(), x.oam);
                write32(rec.data() + 4, x.body);
                write32(rec.data() + 8, x.legs);
                write16(rec.data() + 12, x.sprite);
                write16(rec.data() + 14, static_cast<std::uint16_t>(x.ox));
                write16(rec.data() + 16, 0);
                rec[18] = x.flags >= 0 ? static_cast<std::uint8_t>(x.flags)
                                       : (x.sprite == 2 ? MfSkinPack::flag_hide_arm_cannon : 0);
                rec[19] = 128;
                b.append(reinterpret_cast<const char*>(rec.data()), rec.size());
            }
            return b;
        };
        MfSkinPack p;
        CHECK(p.load(make_mfs4({{0x2c0000u, 0, 0, 0, -1},
                                {0x2c0000u, 0x2b6000u, 0, 1, -2},
                                {0x2c0000u, 0x2b6000u, 0x2b7000u, 2, -3}})));
        MfSkinPack::ResolvedFrame f{};
        CHECK(p.find_frame(0x2c0000u, f, 0x2b6000u, 0x2b7000u) && f.width == 6 && f.offset_x == -3);
        CHECK(f.hide_arm_cannon);
        CHECK(p.find_frame(0x2c0000u, f, 0x2b6000u, 0x2b7100u) && f.width == 4 && f.offset_x == -2);
        CHECK(!f.hide_arm_cannon);
        CHECK(p.find_frame(0x2c0000u, f, 0x2b6200u, 0x2b7000u) && f.width == 2 && f.offset_x == -1);
        CHECK(p.find_frame(0x2c0000u, f) && f.width == 2);
        CHECK(f.replace_tile_end == 128);
        CHECK(!p.find_frame(0x2c0002u, f, 0x2b6000u, 0x2b7000u));
        // Unsorted keys and out-of-range graphics offsets are rejected.
        CHECK(!p.load(make_mfs4({{0x2c0000u, 0x2b6000u, 0, 1, 0}, {0x2c0000u, 0, 0, 0, 0}})));
        CHECK(!p.load(make_mfs4({{0x2c0000u, 0x100000u, 0, 0, 0}})));
        CHECK(!p.load(make_mfs4({{0x2c0000u, 0, 0, 3, 0}})));

        // SA-X enemy (sax.mfs): its frames resolve through the generated pose
        // map to Samus bindings, but only to art that hides the cannon (the
        // SA-X's own cannon OAM is hidden). A binding keyed by the SA-X's own
        // OAM frame and graphics wins over the mapped Samus one.
        {
            const MfSaxFrameMap* m = mf_sax_frame_map(0x29a776u, 0x294fbau);
            CHECK(m != nullptr);
            CHECK(!mf_sax_frame_map(0x29a776u, 0x294fbcu));
            if (m) {
                MfSkinPack sax;
                CHECK(sax.load(make_mfs4({{m->samus_oam, m->samus_body, m->samus_legs, 2, 10}})));
                CHECK(mf_sax_resolve_frame(sax, 0x29a776u, 0x294fbau, false, f));
                CHECK(f.width == 6 && f.offset_x == 10 - m->dx);
                CHECK(sax.load(make_mfs4({{m->samus_oam, m->samus_body, m->samus_legs, 1, 10}})));
                CHECK(!mf_sax_resolve_frame(sax, 0x29a776u, 0x294fbau, false, f));
                CHECK(sax.load(make_mfs4({{0x29a776u, 0x294fbau, 0, 0, 5, 0},
                                          {m->samus_oam, m->samus_body, m->samus_legs, 2, 10}})));
                CHECK(mf_sax_resolve_frame(sax, 0x29a776u, 0x294fbau, false, f));
                CHECK(f.width == 2 && f.offset_x == 5);
                CHECK(!mf_sax_resolve_frame(sax, 0x29a776u, 0x294fbcu, false, f));
            }
        }

        // Missile mode: an armed variant (flag 16) shares its plain binding's
        // key and wins only when `armed`; plain-only keys still resolve.
        constexpr int hide = MfSkinPack::flag_hide_arm_cannon;
        constexpr int variant = MfSkinPack::flag_armed_variant;
        CHECK(p.load(make_mfs4({{0x2c0000u, 0, 0, 0, -1, hide | MfSkinPack::flag_armed_cannon},
                                {0x2c0000u, 0x2b6000u, 0, 1, -2, hide},
                                {0x2c0000u, 0x2b6000u, 0, 2, -5, hide | variant}})));
        CHECK(p.find_frame(0x2c0000u, f, 0x2b6000u, 0x2b7100u) && f.width == 4 && f.offset_x == -2);
        CHECK(p.find_frame(0x2c0000u, f, 0x2b6000u, 0x2b7100u, true) && f.width == 6 && f.offset_x == -5);
        CHECK(f.hide_arm_cannon && !f.armed_cannon);
        CHECK(p.find_frame(0x2c0000u, f, 0x2b6200u, 0, true) && f.width == 2 && f.armed_cannon);
        // A plain frame flagged armed_cannon shows the game's open cannon
        // only while missiles are armed (gSamusData.weaponHighlighted bit 0).
        std::array<unsigned char, 0x2000> iw{};
        CHECK(mf_skin_hides_cannon(true, true, iw.data()));
        iw[mf_samus_weapon_highlight_offset] = 1;
        CHECK(!mf_skin_hides_cannon(true, true, iw.data()));
        CHECK(mf_skin_hides_cannon(true, false, iw.data()));
        CHECK(!mf_skin_hides_cannon(false, false, iw.data()));
        // The variant must sort after its plain binding; two plain bindings
        // with one key, or unknown flag bits, are rejected.
        CHECK(!p.load(make_mfs4({{0x2c0000u, 0x2b6000u, 0, 2, 0, variant}, {0x2c0000u, 0x2b6000u, 0, 1, 0, 0}})));
        CHECK(!p.load(make_mfs4({{0x2c0000u, 0x2b6000u, 0, 1, 0, 0}, {0x2c0000u, 0x2b6000u, 0, 2, 0, 0}})));
        CHECK(!p.load(make_mfs4({{0x2c0000u, 0, 0, 0, 0, 32}})));
    }

    // Render full-body sprite via GbaPpu: even when stock OAM is only 8x8 at (20,20),
    // the 24x24 (12x12 GBA px) full sprite at offset (-12, -12) draws cleanly OUTSIDE the 8x8 box!
    {
        gba::clear_hires_obj_presentation();
        std::array<std::uint8_t, 32> pal_buf{};
        write16(pal_buf.data() + 4, 31u << 5);  // green
        write16(pal_buf.data() + 6, 31u << 10); // blue
        static gba::ObjPresentationView s_v3_view{};
        s_v3_view = {};
        s_v3_view.palettes = pal_buf.data();
        s_v3_view.palette_banks = 1;
        s_v3_view.hires_scale = 2;
        s_v3_view.full_sprite.pixels_4bpp = rf.pixels_4bpp;
        s_v3_view.full_sprite.width = rf.width;
        s_v3_view.full_sprite.height = rf.height;
        s_v3_view.full_sprite.offset_x = rf.offset_x;
        s_v3_view.full_sprite.offset_y = rf.offset_y;
        s_v3_view.full_sprite.anchor_x = 20;
        s_v3_view.full_sprite.anchor_y = 20;
        s_v3_view.full_sprite.replace_tile_end = 64;
        s_v3_view.full_sprite.key = static_cast<std::uint16_t>(1u * 256u + 5u);
        s_v3_view.echo_sprite = s_v3_view.full_sprite;
        s_v3_view.echo_sprite.anchor_x = 40;
        s_v3_view.echo_sprite.key += 10;
        gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) {
            return s_v3_view;
        };
        std::vector<std::uint8_t> vram(0x18000, 0);
        std::vector<std::uint8_t> pal_mem(0x400, 0);
        std::vector<std::uint8_t> oam_mem(0x400, 0);
        for (int i = 0; i < 128; ++i) write16(oam_mem.data() + i * 8, 0x0200u);
        std::array<std::uint8_t, 0x60> io{};
        const std::uint16_t dispcnt = 0x1000u; // OBJ enabled
        write16(io.data(), dispcnt);
        gba::GbaPpu ppu(false);
        for (std::uint32_t y = 0; y < 160; ++y)
            ppu.render_scanline(y, dispcnt, io.data(), vram.data(), oam_mem.data(), pal_mem.data());
        ppu.mark_framebuffer_latched();
        gba::g_obj_presentation_provider = nullptr;

        CHECK(gba::hires_obj_active_scale(240, 160) == 2);
        std::vector<std::uint8_t> hi(480 * 320 * 3, 0);
        gba::composite_hires_obj_frame(hi.data(), 240, 160, 2);
        // Anchor (20,20) * 2 + (-12,-12) = (28,28)..(51,51): pixel (28,28) is green, (29,28) is blue!
        const auto px = [&](unsigned hx, unsigned hy) {
            const auto* p = hi.data() + (hy * 480 + hx) * 3;
            return std::array<std::uint8_t, 3>{p[0], p[1], p[2]};
        };
        const std::array<std::uint8_t, 3> green{0, 255, 0}, blue{0, 0, 255}, black{0, 0, 0};
        CHECK(px(28, 28) == green);
        CHECK(px(29, 28) == blue);
        CHECK(px(51, 51) == blue);
        CHECK(px(27, 28) == black);
        CHECK(px(52, 28) == black);
        CHECK(px(68, 28) == green);
        CHECK(px(69, 28) == blue);
        gba::clear_hires_obj_presentation();
    }
}

void test_hires_ppu_composite_and_occlusion() {
    gba::clear_hires_obj_presentation();
    const auto v2_bytes = create_pack_v2_bytes(2, 31u << 5, 31u << 10); // idx2=green, idx3=blue
    MfSkinPack pack;
    CHECK(pack.load(v2_bytes));

    // Set up a mock GBA bus + PPU with Samus sprite at (16, 16) using tile 0,
    // priority 1, plus a foreground BG0 tile (priority 0) covering (16..23, 16..23)
    // on the left half of a 16x8 sprite or covering x=16..19? Actually a 8x8 BG0 tile
    // at screen (16..23, 16..23) occludes tile 0 completely, so let's place Samus at
    // (12, 16) (spanning x=12..19) while BG0 covers x=16..23! That tests BOTH visible
    // 2x subpixels at x=12..15 AND priority-0 BG occlusion at x=16..19!
    std::vector<std::uint8_t> rom(oam + 16, 0);
    std::fill_n(rom.data() + tile, 32, 0x11);
    write16(rom.data() + palette + 2, 31u);

    gba::GbaBus bus;
    bus.set_rom(rom.data(), rom.size());
    auto* ram = bus.iwram_ptr();
    write16(ram + 0xbde, 1);
    write16(ram + 0x4d88, 32);
    write32(ram + mf_samus_graphics_offset + 4, rom_base + tile);
    write16(ram + mf_samus_graphics_offset + 8, 32);
    std::copy_n(rom.data() + tile, 32, bus.vram_ptr() + 0x10000);
    std::copy_n(rom.data() + palette, 32, bus.pal_ptr() + 0x200);

    // BG0: charblock 0, screenblock 8 (0x4000), priority 0.
    // Put solid red tile 1 at BG tile (2, 2) -> screen x=[16..23], y=[16..23].
    write16(bus.pal_ptr() + 2, 31u); // BG color 1 = red
    std::fill_n(bus.vram_ptr() + 32, 32, 0x11); // BG tile 1 = solid color 1
    write16(bus.vram_ptr() + 0x4000 + (2 * 32 + 2) * 2, 1);

    // OAM entry 0: 8x8 4bpp sprite at (12, 16), tile 0, priority 1, palette 0.
    auto* oam_mem = bus.oam_ptr();
    write16(oam_mem + 0, 16u);                 // y=16, 4bpp, square
    write16(oam_mem + 2, 12u);                 // x=12, 8x8
    write16(oam_mem + 4, (1u << 10) | 0u);     // priority 1, tile 0
    // Disable remaining OAM entries
    for (int i = 1; i < 128; ++i) write16(oam_mem + i * 8, 0x0200u);

    std::array<std::uint8_t, 0x60> io{};
    const std::uint16_t dispcnt = 0x1100u; // BG0 + OBJ enabled
    write16(io.data() + 0x00, dispcnt);
    write16(io.data() + 0x08, (8u << 8) | 0u); // BG0CNT: screenblock 8, priority 0

    // Install custom provider returning 2x hires tiles from our MFS2 pack.
    static std::vector<std::uint8_t> s_hires_tiles;
    static MfSamusTiles s_1x_tiles;
    static std::array<std::uint8_t, 96> s_pal{};
    mf_samus_tiles(bus, s_1x_tiles, pack, bus.vram_ptr() + 0x10000);
    mf_samus_hires_tiles(bus, s_hires_tiles, pack, bus.vram_ptr() + 0x10000);
    mf_samus_palettes(bus, pack, bus.pal_ptr() + 0x200, s_pal.data(), 1);

    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(), s_pal.data(), 1, s_hires_tiles.data(), 2};
    };

    gba::GbaPpu ppu(false);
    for (std::uint32_t y = 0; y < 160; ++y) {
        ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    }
    ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;

    CHECK(gba::hires_obj_active_scale(240, 160) == 2);

    // Upscale latched 1x framebuffer 2x nearest into 480x320 RGB888, then composite hi-res OBJs.
    std::vector<std::uint8_t> hi_fb(480 * 320 * 3, 0);
    const auto* src = ppu.latched_framebuffer();
    for (unsigned y = 0; y < 160; ++y) {
        for (unsigned x = 0; x < 240; ++x) {
            for (unsigned dy = 0; dy < 2; ++dy) {
                for (unsigned dx = 0; dx < 2; ++dx) {
                    std::memcpy(hi_fb.data() + ((y * 2 + dy) * 480 + (x * 2 + dx)) * 3,
                                src + (y * 240 + x) * 3, 3);
                }
            }
        }
    }
    gba::composite_hires_obj_frame(hi_fb.data(), 240, 160, 2);

    // At native (12, 16) -> hi-res (24, 32) is green (idx 2) and (25, 32) is blue (idx 3)!
    // That proves TRUE 2x subpixel resolution (two distinct colors inside one GBA pixel)!
    const auto px_at = [&](unsigned hx, unsigned hy) {
        const auto* p = hi_fb.data() + (hy * 480 + hx) * 3;
        return std::array<std::uint8_t, 3>{p[0], p[1], p[2]};
    };
    const std::array<std::uint8_t, 3> green{0, 255, 0}, blue{0, 0, 255}, red{255, 0, 0};
    // 1. Core 1x latched framebuffer MUST still contain 1x downsampled Wolf Samus (not hollowed out)!
    const auto* fb1x = ppu.latched_framebuffer();
    const std::array<std::uint8_t, 3> fb1x_px{fb1x[(16 * 240 + 12) * 3 + 0],
                                              fb1x[(16 * 240 + 12) * 3 + 1],
                                              fb1x[(16 * 240 + 12) * 3 + 2]};
    CHECK(fb1x_px == green || fb1x_px == blue);
    // 2. Hi-res composite has true 2x subpixels at native (12, 16) -> hi-res (24, 32) green, (25, 32) blue!
    CHECK(px_at(24, 32) == green);
    CHECK(px_at(25, 32) == blue);
    // 3. At native (16, 16) -> hi-res (32, 32) & (33, 32) MUST remain red (occluded behind priority-0 BG0)!
    CHECK(px_at(32, 32) == red);
    CHECK(px_at(33, 32) == red);

    // 4. Test mid-frame HBlank palette change (scanline 0..16 green/blue, scanline 17+ red/green)!
    std::array<std::uint8_t, 96> s_pal_b{};
    write16(s_pal_b.data() + 4, 31u);        // idx 2 = red
    write16(s_pal_b.data() + 6, 31u << 5);   // idx 3 = green
    static bool use_pal_b = false;
    static std::array<std::uint8_t, 96> s_pal_b_copy{};
    s_pal_b_copy = s_pal_b;
    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(),
                use_pal_b ? s_pal_b_copy.data() : s_pal.data(), 1, s_hires_tiles.data(), 2};
    };
    for (std::uint32_t y = 0; y < 160; ++y) {
        use_pal_b = (y >= 17);
        ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    }
    ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;
    std::fill(hi_fb.begin(), hi_fb.end(), 0);
    gba::composite_hires_obj_frame(hi_fb.data(), 240, 160, 2);
    CHECK(px_at(24, 32) == green); // y=16 -> pal A (idx2=green)
    CHECK(px_at(24, 34) == red);   // y=17 -> pal B (idx2=red)
    CHECK(px_at(25, 34) == green); // y=17 -> pal B (idx3=green)

    // 5. Test H-flip and 4x hi-res compositing!
    const auto v4_bytes = create_pack_v2_bytes(4, 31u << 5, 31u << 10);
    MfSkinPack pack4;
    CHECK(pack4.load(v4_bytes));
    static std::vector<std::uint8_t> s_hires4;
    mf_samus_hires_tiles(bus, s_hires4, pack4, bus.vram_ptr() + 0x10000);
    // H-flip OAM 0: even/odd subpixels swap (leftmost becomes idx3=blue, next becomes idx2=green)!
    write16(oam_mem + 2, 12u | 0x1000u); // H-flip
    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(), s_pal.data(), 1, s_hires4.data(), 4};
    };
    for (std::uint32_t y = 0; y < 160; ++y)
        ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;
    CHECK(gba::hires_obj_active_scale(240, 160) == 4);
    std::vector<std::uint8_t> hi4_fb(960 * 640 * 3, 0);
    gba::composite_hires_obj_frame(hi4_fb.data(), 240, 160, 4);
    const auto px4_at = [&](unsigned hx, unsigned hy) {
        const auto* p = hi4_fb.data() + (hy * 960 + hx) * 3;
        return std::array<std::uint8_t, 3>{p[0], p[1], p[2]};
    };
    // H-flipped 4x sprite at x=12 -> hx=48 is rightmost texel (odd=blue), hx=49 is even=green!
    CHECK(px4_at(48, 64) == blue);
    CHECK(px4_at(49, 64) == green);

    // 5b. Test genuine affine rot_scale path (attr0 bit 8 set, PA=-256/PD=256 horizontal mirror
    // via affine matrix group 0, exercising negative floor_div sampling)!
    write16(oam_mem + 0, 16u | 0x0100u);        // rot_scale=1, affine group 0 (attr1 bits 9..13 = 0)
    write16(oam_mem + 2, 12u);                  // x=12, 8x8, affine group 0
    write16(oam_mem + 0x06, static_cast<std::uint16_t>(-256)); // PA = -1.0 (mirror X)
    write16(oam_mem + 0x0E, 0u);                               // PB = 0
    write16(oam_mem + 0x16, 0u);                               // PC = 0
    write16(oam_mem + 0x1E, 256u);                             // PD = +1.0
    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(), s_pal.data(), 1, s_hires_tiles.data(), 2};
    };
    for (std::uint32_t y = 0; y < 160; ++y)
        ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;
    std::fill(hi_fb.begin(), hi_fb.end(), 0);
    gba::composite_hires_obj_frame(hi_fb.data(), 240, 160, 2);
    // At hx=24 the X-mirrored sample falls just past the sprite edge (htx=16 -> transparent),
    // while hx=25 (htx=15, odd=blue) and hx=26 (htx=14, even=green) prove true affine mirror!
    CHECK(px_at(24, 32) == (std::array<std::uint8_t, 3>{0, 0, 0}));
    CHECK(px_at(25, 32) == blue);
    CHECK(px_at(26, 32) == green);

    // 5c. Test brightness fade (effect=2 brighten and effect=3 darken) on obj_mode==1 hi-res OBJ!
    write16(oam_mem + 0, 16u | (1u << 10)); // normal non-affine, obj_mode=1 (semi-transparent/target1)
    write16(oam_mem + 2, 12u);
    write16(io.data() + 0x50, (3u << 6) | (1u << 4)); // effect=3 (darken)
    write16(io.data() + 0x54, 8u);                    // BLDY = 8/16 (half brightness)
    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(), s_pal.data(), 1, s_hires_tiles.data(), 2};
    };
    for (std::uint32_t y = 0; y < 160; ++y)
        ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;
    std::fill(hi_fb.begin(), hi_fb.end(), 0);
    gba::composite_hires_obj_frame(hi_fb.data(), 240, 160, 2);
    const auto dark_even = px_at(24, 32); // darkened green (0, ~128, 0)
    const auto dark_odd  = px_at(25, 32); // darkened blue  (0, 0, ~128)
    CHECK(dark_even[0] == 0 && dark_even[1] >= 100 && dark_even[1] <= 160 && dark_even[2] == 0);
    CHECK(dark_odd[0] == 0 && dark_odd[1] == 0 && dark_odd[2] >= 100 && dark_odd[2] <= 160);
    // Restore OAM 0 & BLDCNT/BLDY
    write16(oam_mem + 0, 16u);
    write16(io.data() + 0x50, 0u);
    write16(io.data() + 0x54, 0u);

    // 6. Test OBJ Mosaic (2x2 GBA mosaic on 2x sprite)!
    write16(oam_mem + 0, 16u | 0x1000u); // mosaic enable
    io[0x4D] = 0x11u;                    // OBJ mosaic H=2, V=2
    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(), s_pal.data(), 1, s_hires_tiles.data(), 2};
    };
    for (std::uint32_t y = 0; y < 160; ++y)
        ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;
    std::fill(hi_fb.begin(), hi_fb.end(), 0);
    gba::composite_hires_obj_frame(hi_fb.data(), 240, 160, 2);
    // Under 2x mosaic, gx=12 and gx=13 both sample gx=12 subpixel 0 (green)!
    CHECK(px_at(24, 32) == green);
    CHECK(px_at(25, 32) == green);
    CHECK(px_at(26, 32) == green);
    // Restore mosaic off
    write16(oam_mem + 0, 16u);
    io[0x4D] = 0u;

    // 7. Test external co-op hi-res occlusion: remote peer (priority 2) behind red priority-0 BG0 at x=16..23!
    const auto ext_atlas = gba::add_hires_obj_external_atlas(240, 160, s_hires_tiles.data(), 128, 2);
    gba::HiresObjExternalDraw ext_draw{};
    ext_draw.sx = 16; ext_draw.sy = 16; ext_draw.sw = 8; ext_draw.sh = 8;
    ext_draw.clip_left = 0; ext_draw.clip_right = 240;
    ext_draw.tile_num = 0; ext_draw.vertical_stride = 32;
    ext_draw.atlas_id = ext_atlas; ext_draw.tile_count = 128; ext_draw.scale = 2;
    ext_draw.key = 2u * 256u + 127u; // priority 2 -> behind priority-0 BG0
    ext_draw.respect_occlusion = true;
    std::copy_n(s_pal.data(), 32, ext_draw.palette_rgb555.data());
    gba::append_hires_obj_external(240, 160, ext_draw);
    // Fill hi_fb with red BG0 at (32, 32) and verify external draw does NOT overwrite it!
    std::fill(hi_fb.begin(), hi_fb.end(), 0);
    hi_fb[(32 * 480 + 32) * 3 + 0] = 255;
    gba::composite_hires_obj_frame(hi_fb.data(), 240, 160, 2);
    CHECK(px_at(32, 32) == red);
    gba::clear_hires_obj_external(240, 160);

    // 8. Test semi-transparent BG0 fog (BLDCNT alpha, BG0=1st target, OBJ=2nd target, 50/50)
    // blending OVER hi-res Samus at x=16..19 while preserving 2x subpixel detail!
    write16(io.data() + 0x50, (1u << 6) | (1u << 0) | (1u << 12)); // effect=1, 1st=BG0, 2nd=OBJ
    write16(io.data() + 0x52, 8u | (8u << 8));                     // EVA=8, EVB=8
    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(), s_pal.data(), 1, s_hires_tiles.data(), 2};
    };
    for (std::uint32_t y = 0; y < 160; ++y) {
        ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    }
    ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;
    std::fill(hi_fb.begin(), hi_fb.end(), 0);
    gba::composite_hires_obj_frame(hi_fb.data(), 240, 160, 2);
    // At (32, 32): red(31,0,0) * 8/16 + green(0,31,0) * 8/16 -> red>100, green>100, blue==0!
    // At (33, 32): red(31,0,0) * 8/16 + blue(0,0,31) * 8/16 -> red>100, green==0, blue>100!
    const auto fog_even = px_at(32, 32);
    const auto fog_odd = px_at(33, 32);
    CHECK(fog_even[0] > 100 && fog_even[1] > 100 && fog_even[2] == 0);
    CHECK(fog_odd[0] > 100 && fog_odd[1] == 0 && fog_odd[2] > 100);

    // Also verify widescreen 284x160 (ox=22) hi-res compositing!
    write16(io.data() + 0x50, 0);
    gba::GbaPpu wide_ppu(true);
    wide_ppu.set_view_margins(22, 22, 0, 0);
    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(), s_pal.data(), 1, s_hires_tiles.data(), 2};
    };
    for (std::uint32_t y = 0; y < 160; ++y) {
        wide_ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    }
    wide_ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;
    CHECK(gba::hires_obj_active_scale(284, 160) == 2);
    std::vector<std::uint8_t> wide_hi(568 * 320 * 3, 0);
    gba::composite_hires_obj_frame(wide_hi.data(), 284, 160, 2);
    // Samus sx=12 + ox=22 = native x=34 -> hi-res hx=68 (green), hx=69 (blue)!
    const auto w_at = [&](unsigned hx, unsigned hy) {
        const auto* p = wide_hi.data() + (hy * 568 + hx) * 3;
        return std::array<std::uint8_t, 3>{p[0], p[1], p[2]};
    };
    CHECK(w_at(68, 32) == green);
    CHECK(w_at(69, 32) == blue);

    // 9. Verify reset() invalidates stale published hi-res capture!
    wide_ppu.reset();
    CHECK(gba::hires_obj_active_scale(284, 160) == 1);

    // 10. Verify mid-frame VBlank DMA desync fix (BOTH sticky slot cache AND cold-start
    // content-hash fallback!) + hard-coded expected 1x bytes + scale=3 + palette-only + tie-break!
    write32(ram + mf_samus_graphics_offset + 4, rom_base + tile + 32);
    MfSamusTiles desync_1x{};
    std::vector<std::uint8_t> desync_hi;
    mf_samus_tiles(bus, desync_1x, pack, bus.vram_ptr() + 0x10000);
    mf_samus_hires_tiles(bus, desync_hi, pack, bus.vram_ptr() + 0x10000);
    // In create_pack_v2_bytes, each 2x2 block is {2, 3, 2, 3}; tie breaks to lowest non-zero index 2 -> 0x22.
    CHECK(desync_1x[0] == 0x22);
    CHECK(desync_hi[0] == 0x32);

    // 10b. Cold-start content-hash path: clear prev_slot_offset via mf_skin_begin_rom,
    // keep gSamusGraphicsInfo at tile+32 while VRAM still holds tile (with full ROM size >= gfx_end)!
    std::vector<std::uint8_t> full_rom(0x2f0000, 0);
    std::fill_n(full_rom.data() + tile, 32, 0x11);
    write16(full_rom.data() + palette + 2, 31u);
    gba::GbaBus bus_full;
    bus_full.set_rom(full_rom.data(), full_rom.size());
    std::copy_n(full_rom.data() + tile, 32, bus_full.vram_ptr() + 0x10000);
    write32(bus_full.iwram_ptr() + mf_samus_graphics_offset + 4, rom_base + tile + 32);
    write16(bus_full.iwram_ptr() + mf_samus_graphics_offset + 8, 32);
    mf_skin_begin_rom(full_rom.data(), full_rom.size());
    MfSamusTiles cold_1x{};
    std::vector<std::uint8_t> cold_hi;
    mf_samus_tiles(bus_full, cold_1x, pack, bus_full.vram_ptr() + 0x10000);
    mf_samus_hires_tiles(bus_full, cold_hi, pack, bus_full.vram_ptr() + 0x10000);
    CHECK(cold_1x[0] == 0x22);
    CHECK(cold_hi[0] == 0x32);

    // 10c. Scale=3 (24x24/tile, 288 bytes/tile) load & composite!
    const auto v3_bytes = create_pack_v2_bytes(3, 31u << 5, 31u << 10);
    MfSkinPack pack3;
    CHECK(pack3.load(v3_bytes));
    CHECK(pack3.scale() == 3 && pack3.tile_byte_size() == 288);
    static std::vector<std::uint8_t> s_hires3;
    mf_samus_hires_tiles(bus_full, s_hires3, pack3, bus_full.vram_ptr() + 0x10000);
    CHECK(s_hires3[0] == 0x32);
    gba::g_obj_presentation_provider = [](const std::uint8_t*, const std::uint8_t*) -> gba::ObjPresentationView {
        return {s_1x_tiles.data(), s_1x_tiles.size(), s_pal.data(), 1, s_hires3.data(), 3};
    };
    for (std::uint32_t y = 0; y < 160; ++y)
        ppu.render_scanline(y, dispcnt, io.data(), bus.vram_ptr(), oam_mem, bus.pal_ptr());
    ppu.mark_framebuffer_latched();
    gba::g_obj_presentation_provider = nullptr;
    CHECK(gba::hires_obj_active_scale(240, 160) == 3);
    std::vector<std::uint8_t> hi3_fb(720 * 480 * 3, 0);
    gba::composite_hires_obj_frame(hi3_fb.data(), 240, 160, 3);
    const auto px3_at = [&](unsigned hx, unsigned hy) {
        const auto* p = hi3_fb.data() + (hy * 720 + hx) * 3;
        return std::array<std::uint8_t, 3>{p[0], p[1], p[2]};
    };
    CHECK(px3_at(36, 48) == green);
    CHECK(px3_at(37, 48) == blue);

    // 10d. Palette-only pack (0 graphics tiles) builds ROM index ONCE and never stalls on rescans!
    std::string pal_only = "MFS1";
    std::array<std::uint8_t, 32> pal_rec{};
    write16(pal_rec.data() + 2, 31u << 5);
    append_record(pal_only, MfSkinPack::palette_key | palette, pal_rec.data(), pal_rec.size());
    MfSkinPack pal_pack;
    CHECK(pal_pack.load(pal_only));
    mf_skin_begin_rom(full_rom.data(), full_rom.size());
    const unsigned builds_before = mf_skin_rom_index_build_count();
    MfSamusTiles pal_only_tiles{};
    mf_samus_tiles(bus_full, pal_only_tiles, pal_pack, bus_full.vram_ptr() + 0x10000);
    CHECK(pal_only_tiles[0] == 0x11);
    CHECK(mf_skin_rom_index_build_count() == builds_before + 1u);
    mf_samus_tiles(bus_full, pal_only_tiles, pal_pack, bus_full.vram_ptr() + 0x10000);
    CHECK(mf_skin_rom_index_build_count() == builds_before + 1u);

    // 10e. Verify hi-res sharp prescale factor rules (exact 3x=0, 1080p=3, downscale=0)!
    using gbarecomp::PresentationLayout;
    using gbarecomp::compute_hires_sharp_prescale_factor;
    CHECK(compute_hires_sharp_prescale_factor(PresentationLayout{0, 0, 720, 480, 0}, 720, 480) == 0);
    CHECK(compute_hires_sharp_prescale_factor(PresentationLayout{0, 0, 1440, 960, 0}, 720, 480) == 0);
    CHECK(compute_hires_sharp_prescale_factor(PresentationLayout{0, 0, 1620, 1080, 0}, 720, 480) == 3);
    CHECK(compute_hires_sharp_prescale_factor(PresentationLayout{0, 0, 480, 320, 0}, 720, 480) == 0);

    // 10f. Duplicate-tile ROM fixture: slot_hint nearest-offset tie-breaker must deterministically
    // pick the closer ROM offset when two ROM offsets share identical tile bytes!
    constexpr unsigned dup_far = 0x2c0000u;
    constexpr unsigned dup_near = 0x2c8000u;
    std::fill_n(full_rom.data() + dup_far, 32, 0x55);
    std::fill_n(full_rom.data() + dup_near, 32, 0x55);
    std::string dup_bytes = "MFS1";
    std::array<std::uint8_t, 32> rep_far{};
    std::array<std::uint8_t, 32> rep_near{};
    rep_far.fill(0xAA);
    rep_near.fill(0xBB);
    append_record(dup_bytes, dup_far, rep_far.data(), rep_far.size());
    append_record(dup_bytes, dup_near, rep_near.data(), rep_near.size());
    MfSkinPack dup_pack;
    CHECK(dup_pack.load(dup_bytes));
    std::copy_n(full_rom.data() + dup_near, 32, bus_full.vram_ptr() + 0x10000);
    write32(bus_full.iwram_ptr() + mf_samus_graphics_offset + 4, rom_base + dup_near + 32);
    write16(bus_full.iwram_ptr() + mf_samus_graphics_offset + 8, 32);
    mf_skin_begin_rom(full_rom.data(), full_rom.size());
    MfSamusTiles tie_tiles{};
    mf_samus_tiles(bus_full, tie_tiles, dup_pack, bus_full.vram_ptr() + 0x10000);
    CHECK(tie_tiles[0] == 0xBB);

    gba::clear_hires_obj_presentation();
}
std::array<std::uint8_t, 32> hex_bank(const char* hex) {
    std::array<std::uint8_t, 32> out{};
    for (unsigned i = 0; i < 32; ++i) {
        unsigned v = 0;
        std::sscanf(hex + i * 2, "%2x", &v);
        out[i] = static_cast<std::uint8_t>(v);
    }
    return out;
}

// Pause, door and navigation-room fades darken PALRAM step by step while
// gSamusPalette keeps the stock suit; the pack colours must follow the fade.
void test_suit_colours_follow_fades() {
    const auto stock = hex_bank("734e734ee953807247556840ff7fff039600bd006e00e03bb502325be831a628");
    // Real PALRAM banks captured from the USA ROM while pausing and unpausing.
    const char* steps[] = {
        "524a524aa94f606a4751683cbd77bd039400bb006d00a0379402f152c82da628",
        "ef3def3d2843005a0645673439673903920097006b00202f31028f4a87298520",
        "ad35ad35a63ac04de538462cb556b5026f0094004a00a02ace012c3e4621841c",
        "6b2d6b2d252e603dc4304524314631026c007000480020228c01ca31051d6418",
        "08210821a4252031a324441cad35ad0149006c004600a01929016825e4146314",
        "c618c6182319c02062182314292529014700490024002011c600061da310420c",
        "630c630ca21080144210220ca514a500240025002300a00c8400831062082108",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "2104210440042008000400044208420002000200010040042100410820040000",
        "84108410c11080184110010cc618c600040026000300c00c8400a31061082108",
        "c618c6184319c024621c22144a294a012700290024004011e700061da210220c",
        "08210821c42520358324231cce39ce012a004d002600c01929016829e3144210",
        "6b2d6b2d452e6041a4302424524a52024d005100280040228c01ca35041d4314",
        "ad35ad35c63ac051e53c452cd65ad6024f0074004a00c02aef012c3e4521641c",
        "104210424743005e054546345a6b5a03720098004b00402f3102af4a86298520",
    };
    for (const char* hex : steps) {
        const auto live = hex_bank(hex);
        std::array<std::uint8_t, 32> out{};
        // Fading the stock colours themselves must give back the game's frame.
        CHECK(mf_fade_palette_like(stock.data(), live.data(), stock.data(), out.data()));
        for (unsigned i = 0; i < 16; ++i) {
            const unsigned a = out[i * 2] | out[i * 2 + 1] << 8;
            const unsigned b = live[i * 2] | live[i * 2 + 1] << 8;
            for (unsigned shift = 0; shift < 15; shift += 5)
                CHECK(std::abs(int((a >> shift) & 31) - int((b >> shift) & 31)) <= 1);
        }
        // Custom colours only ever get darker, never brighter or a new hue.
        const auto custom = hex_bank("734e734ec57e807247556840ff7fff039600bd006e00607c1863325be831a628");
        CHECK(mf_fade_palette_like(stock.data(), live.data(), custom.data(), out.data()));
        for (unsigned i = 0; i < 32; i += 2) {
            const unsigned a = out[i] | out[i + 1] << 8;
            const unsigned c = custom[i] | custom[i + 1] << 8;
            for (unsigned shift = 0; shift < 15; shift += 5)
                CHECK(((a >> shift) & 31) <= ((c >> shift) & 31));
        }
    }
    // The pause screen's own palette is not a fade of the suit.
    const auto pause = hex_bank("ae14734ea9432066453d083cff7fff037400bb000d00e03bb5021157a6290424");
    std::array<std::uint8_t, 32> out{};
    CHECK(!mf_fade_palette_like(stock.data(), pause.data(), stock.data(), out.data()));
    CHECK(!mf_fade_palette_like(stock.data(), stock.data(), stock.data(), out.data()));
}
}  // namespace

int main() {
    test_mfs2_validation();
    test_hires_ppu_composite_and_occlusion();
    test_suit_colours_follow_fades();

    using namespace gbarecomp;
    GbaSessionConfig cfg;
    for (unsigned i = 0; i < 3; ++i) {
        cfg.machines.push_back({i, "fixture", std::string(40, 'a')});
        cfg.input_machines.push_back(i);
    }
    cfg.links.push_back({GbaLinkMedium::Cable, {0, 1, 2}});
    auto session = std::make_unique<GbaMultiplayerSession>(std::move(cfg));

    std::vector<std::uint8_t> rom(oam + 8);
    rom[oam] = 1;
    std::fill_n(rom.data() + tile, 32, 0x11);
    write16(rom.data() + palette + 2, 31); // red cartridge palette
    for (unsigned i = 0; i < 3; ++i) {
        auto& bus = session->input_machine(i).bus;
        bus.set_rom(rom.data(), rom.size());
        auto* ram = bus.iwram_ptr();
        write16(ram + 0xbde, 1);
        write16(ram + 0xbe0, 2);
        write16(ram + 0x1244 + 22, (20 + i * 30) * 4);
        write16(ram + 0x1244 + 24, 30 * 4);
        write32(ram + mf_samus_graphics_offset, rom_base + oam);
        write32(ram + mf_samus_graphics_offset + 4, rom_base + tile);
        write16(ram + mf_samus_graphics_offset + 8, 32);
        write16(ram + 0x4d88, 32);
        std::copy_n(rom.data() + palette, 32, ram + 0x4d28);
    }
    mf_set_peer_skin(1, create_pack_v1(31 << 5));  // seat 2 green (MFS1 1x)
    MfSkinPack peer2_v2;
    CHECK(peer2_v2.load(create_pack_v2_bytes(2, 31 << 5, 31 << 10)));
    mf_set_peer_skin(2, std::move(peer2_v2));      // seat 3 2x MFS2 (green/blue subpixels)

    GbaNetplayLaunch launch;
    mf_configure_coop(launch);
    const auto before = session->save_state();
    std::vector<std::uint8_t> pixels(240 * 160 * 3);
    launch.game_rules.compose(*session, 0, pixels.data(), pixels.size(), {});
    const std::array<std::uint8_t, 3> green{0, 255, 0}, blue{0, 0, 255};
    CHECK(std::equal(green.begin(), green.end(), pixels.begin() + (32 * 240 + 50) * 3));
    CHECK(gba::hires_obj_active_scale(240, 160) == 2);

    std::vector<std::uint8_t> hi_coop(480 * 320 * 3, 0);
    gba::composite_hires_obj_frame(hi_coop.data(), 240, 160, 2);
    // Seat 3 at native (80, 32) -> hi-res (160, 64) green, (161, 64) blue!
    CHECK(std::equal(green.begin(), green.end(), hi_coop.begin() + (64 * 480 + 160) * 3));
    CHECK(std::equal(blue.begin(), blue.end(), hi_coop.begin() + (64 * 480 + 161) * 3));
    CHECK(session->save_state() == before);
    gba::clear_hires_obj_presentation();

    if (const char* pack_path = std::getenv("MF_TEST_SKIN_PACK")) {
        if (pack_path[0]) {
            std::ifstream f(pack_path, std::ios::binary | std::ios::ate);
            CHECK(static_cast<bool>(f));
            const auto size = f.tellg();
            CHECK(size > 0);
            std::string bytes(static_cast<std::size_t>(size), '\0');
            f.seekg(0);
            CHECK(static_cast<bool>(f.read(bytes.data(), size)));
            MfSkinPack pack;
            CHECK(pack.load(bytes));
            CHECK(pack.scale() >= 1 && pack.scale() <= 4);
            CHECK(pack.find(MfSkinPack::palette_key | palette) != nullptr);
            if (pack.find(tile) != nullptr) {
                CHECK(pack.find_1x(tile) != nullptr);
            }
            std::printf("External skin pack loaded: %zu bytes, %ux\n",
                        bytes.size(), pack.scale());
        }
    }

    std::puts("Samus skins: 1x MFS1 & 2x/3x/4x MFS2 hi-res sprites, occlusion, and co-op verified");
}
