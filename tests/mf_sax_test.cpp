// Unit tests for Roaming SA-X smart AI (sector BFS/interception, 2D raycast
// vision, in-room platforming navigation, reachability spawn selection, and
// strict Roaming-mode-only isolation).
#include "../src/mf_sax.cpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

void mf_radar_set_source(int, MfRadarSource, bool) {}

// The difficulty module: the file's difficulty and its SA-X kill count.
int g_test_difficulty = kMfNormal;
int g_test_file_kills = -1;  // -1: no save file (the module is not active)
int mf_difficulty_current() { return g_test_difficulty; }
int mf_file_sax_kills() { return g_test_file_kills; }
void mf_file_set_sax_kills(int kills) { g_test_file_kills = kills; }

namespace {

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: CHECK FAILED: %s\n", __FILE__, __LINE__, #expr); \
    std::exit(1); \
} } while (0)

struct TestGrid {
    int w = 0, h = 0;
    std::vector<uint8_t> cells;

    TestGrid(int width, int height, uint8_t fill = mf_sax_ai::kClipAir)
        : w(width), h(height), cells(static_cast<size_t>(width * height), fill) {}

    void set(int x, int y, uint8_t v) {
        if (x >= 0 && x < w && y >= 0 && y < h) cells[static_cast<size_t>(y * w + x)] = v;
    }
    void fill_rect(int x0, int y0, int x1, int y1, uint8_t v) {
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                set(x, y, v);
    }
    uint8_t at(int x, int y) const {
        if (x < 0 || x >= w || y < 0) return mf_sax_ai::kClipSolid;
        if (y >= h) return mf_sax_ai::kClipAir;
        return cells[static_cast<size_t>(y * w + x)];
    }
    bool air(int x, int y) const { return at(x, y) == mf_sax_ai::kClipAir; }
    bool solid(int x, int y) const { return at(x, y) == mf_sax_ai::kClipSolid; }
    bool floor(int x, int y) const {
        const uint8_t t = at(x, y);
        return (t >= mf_sax_ai::kClipSolid && t <= mf_sax_ai::kClipLastSlope) ||
               t == mf_sax_ai::kClipPlatform;
    }
};

void test_sector_bfs_detour_and_intercept() {
    // Build a U-shaped sector map where a vertical void wall separates (5,5)
    // from Samus at (8,5), forcing a detour down to y=8 and back up.
    bool map[32][32] = {};
    for (int x = 5; x <= 9; ++x) map[8][x] = true;     // bottom bridge
    for (int y = 4; y <= 8; ++y) map[y][5] = true;     // left shaft
    for (int y = 4; y <= 8; ++y) map[y][9] = true;     // right shaft
    map[5][8] = true;                                  // Samus room
    map[5][7] = true;                                  // room to the left of Samus (disconnected from x=5)
    map[5][9] = true;                                  // room to the right of Samus

    auto is_room = [&](int x, int y) {
        return x >= 0 && x < 32 && y >= 0 && y < 32 && map[y][x];
    };
    const mf_sax_ai::MapRect samus_room{8, 5, 1, 1};

    // Hunter at (5,5): greedy Manhattan would fail (can't go right to (6,5)),
    // BFS routes DOWN to (5,6) around the U-bend!
    int nx = 0, ny = 0;
    CHECK(mf_sax_ai::choose_sector_step(5, 5, 5, 4, 8, 5, 0, 0, samus_room,
                                        100, 0, is_room, &nx, &ny));
    CHECK(nx == 5 && ny == 6);

    // Predictive interception: T-junction where Samus at (10,10) is heading RIGHT
    // (+1,0) into (11,10). Hunter at (10,11) should route toward (11,10)/(11,11)
    // to cut off her exit instead of stepping left toward (9,11).
    bool tmap[32][32] = {};
    for (int x = 8; x <= 13; ++x) tmap[10][x] = true;
    for (int x = 8; x <= 13; ++x) tmap[11][x] = true;
    auto is_t = [&](int x, int y) {
        return x >= 0 && x < 32 && y >= 0 && y < 32 && tmap[y][x];
    };
    const mf_sax_ai::MapRect t_room{10, 10, 1, 1};
    CHECK(mf_sax_ai::choose_sector_step(10, 11, 10, 12, 10, 10, 1, 0, t_room,
                                        100, 0, is_t, &nx, &ny));
    CHECK(nx == 11 && ny == 11);
}

void test_2d_vision_and_aiming() {
    TestGrid g(24, 16);
    g.fill_rect(0, 14, 23, 15, mf_sax_ai::kClipSolid);  // floor
    auto solid = [&](int x, int y) { return g.solid(x, y); };

    // 1) Non-45-degree sightline (2 blocks higher, 4 blocks right): vanilla
    //    3-ray vision missed this completely; 2D raycast spots Samus cleanly!
    const int sax_x = 6 * 64 + 32, sax_y = 14 * 64;
    auto v = mf_sax_ai::evaluate_vision(sax_x, sax_y, true, false,
                                        10 * 64 + 32, 12 * 64, false, solid);
    CHECK(v.visible && v.samus_on_right && !v.samus_below);

    // 2) Solid pillar blocks line of sight completely.
    g.fill_rect(8, 9, 8, 13, mf_sax_ai::kClipSolid);
    v = mf_sax_ai::evaluate_vision(sax_x, sax_y, true, false,
                                   10 * 64 + 32, 12 * 64, false, solid);
    CHECK(!v.visible && !v.can_shoot);

    // 3) Stealth behind unalerted SA-X at 5 blocks still works; close proximity
    //    at 1.5 blocks behind triggers detection!
    v = mf_sax_ai::evaluate_vision(14 * 64, sax_y, true, false,
                                   9 * 64, sax_y, false, solid);
    CHECK(!v.visible);
    v = mf_sax_ai::evaluate_vision(14 * 64, sax_y, true, false,
                                   12 * 64 + 32, sax_y, false, solid);
    CHECK(v.visible && !v.samus_on_right);

    // 4) Clear horizontal shot sets DIAG_AIM_NONE and can_shoot = true.
    v = mf_sax_ai::evaluate_vision(12 * 64, sax_y, true, true,
                                   17 * 64, sax_y, false, solid);
    CHECK(v.visible && v.can_shoot && v.aim == mf_sax_ai::kDiagNone);
}

void test_room_platforming_brain() {
    // 1) Turnaround when Samus jumps over SA-X's head (3 blocks behind).
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 12 * 64 + 32, 12 * 64, true, 9 * 64 + 32, 12 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kTurnAround);
    }

    // 2) Drop down into a pit when Samus is below instead of jumping across!
    {
        TestGrid g(24, 16);
        g.fill_rect(0, 8, 9, 8, mf_sax_ai::kClipSolid);     // upper left ledge
        g.fill_rect(12, 8, 23, 8, mf_sax_ai::kClipSolid);   // upper right ledge
        g.fill_rect(0, 14, 23, 15, mf_sax_ai::kClipSolid);  // lower floor
        // SA-X approaching ledge edge x=9 facing right, Samus below at (11, 14).
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 9 * 64 + 40, 8 * 64, true, 11 * 64 + 32, 14 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kDropDown);

        // Same ledge, but Samus is ACROSS on the upper right ledge (15, 8) -> JUMP!
        nav = mf_sax_ai::plan_room_navigation(
            g, 9 * 64 + 40, 8 * 64, true, 15 * 64 + 32, 8 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kJump);
    }

    // 3) Proactive upward ledge jump on open floor (no wall directly in front!).
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);  // main floor
        g.fill_rect(12, 9, 18, 9, mf_sax_ai::kClipSolid);   // elevated platform 3 blocks up
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 10 * 64 + 32, 12 * 64, true, 15 * 64 + 32, 9 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kJump && nav.jump_arc == 2);
    }

    // 4) Morph Ball into a 1-block-tall floor tunnel leading to Samus!
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);  // floor
        g.fill_rect(10, 6, 14, 10, mf_sax_ai::kClipSolid);  // low overhang leaving y=11 open
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 9 * 64 + 40, 12 * 64, true, 17 * 64 + 32, 12 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kMorph);
    }

    // 5) Wall climb selects exact jump arc (5-block wall -> arc 3 high jump!).
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);
        g.fill_rect(11, 7, 16, 11, mf_sax_ai::kClipSolid);  // 5-block wall
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 10 * 64 + 32, 12 * 64, true, 14 * 64 + 32, 7 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kJump && nav.jump_arc == 3);
    }

    // 6) NO SPINNING under a solid overhanging platform (exact scenario from screenshot):
    //    3-tile solid platform at x=10..12, y=9; Samus stands on top at (11, 8).
    //    SA-X underneath at (11, 11) facing right MUST keep running out to (13, 11)
    //    without turning back, then turn ONCE at (13, 11), then jump onto (12, 8)!
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);  // lower floor
        g.fill_rect(10, 9, 12, 9, mf_sax_ai::kClipSolid);   // 3-tile solid platform
        // Directly under Samus at x=11 facing right: continue running right!
        auto n1 = mf_sax_ai::plan_room_navigation(
            g, 11 * 64 + 32, 12 * 64, true, 11 * 64 + 32, 9 * 64);
        CHECK(n1.reachable && n1.action == mf_sax_ai::NavAction::kContinue);
        // Still under right edge at x=12 facing right: continue running out!
        auto n2 = mf_sax_ai::plan_room_navigation(
            g, 12 * 64 + 32, 12 * 64, true, 11 * 64 + 32, 9 * 64);
        CHECK(n2.reachable && n2.action == mf_sax_ai::NavAction::kContinue);
        // Clear of overhang at x=13 facing right: turn around ONCE to face platform!
        auto n3 = mf_sax_ai::plan_room_navigation(
            g, 13 * 64 + 32, 12 * 64, true, 11 * 64 + 32, 9 * 64);
        CHECK(n3.reachable && n3.action == mf_sax_ai::NavAction::kTurnAround);
        // Now at x=13 facing LEFT: jump straight up onto the platform (arc 2)!
        auto n4 = mf_sax_ai::plan_room_navigation(
            g, 13 * 64 + 32, 12 * 64, false, 11 * 64 + 32, 9 * 64);
        CHECK(n4.reachable && n4.action == mf_sax_ai::NavAction::kJump &&
              n4.jump_arc == 2 && n4.land_by == 8);
    }

    // 7) Pass-through platform (CLIPDATA_TYPE_PASS_THROUGH_BOTTOM = 12):
    //    SA-X directly underneath Samus jumps straight up through it immediately!
    {
        TestGrid g(24, 14);
        g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);
        g.fill_rect(10, 10, 12, 10, mf_sax_ai::kClipPlatform);  // 2-block pass-through platform
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 11 * 64 + 32, 12 * 64, true, 11 * 64 + 32, 10 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kJump &&
              nav.jump_arc == 2 && nav.land_bx == 11 && nav.land_by == 9);
    }

    // 8) Tall vertical shaft climb (> 6 blocks, Space-Jump climb):
    //    Ledge 8 blocks above SA-X -> returns NavAction::kClimb with arc 3!
    {
        TestGrid g(24, 20);
        g.fill_rect(0, 18, 23, 19, mf_sax_ai::kClipSolid);   // floor y=18 (stand y=17)
        g.fill_rect(12, 10, 20, 10, mf_sax_ai::kClipSolid);  // high ledge 8 blocks up (stand y=9)
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 11 * 64 + 32, 18 * 64, true, 15 * 64 + 32, 10 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kClimb &&
              nav.jump_arc == 3 && nav.land_by == 9);
    }
}

void test_reachable_spawn_selection() {
    // Room split by an impassable solid wall at x=12: Samus is on the left
    // (x=3), right side (x=15..20) is sealed off. Reachable spawn picker MUST
    // pick a spot on the reachable left side (x <= 10), never the sealed pocket!
    TestGrid g(24, 14);
    g.fill_rect(0, 12, 23, 13, mf_sax_ai::kClipSolid);
    g.fill_rect(12, 0, 12, 12, mf_sax_ai::kClipSolid);
    int bx = 0, by = 0;
    CHECK(mf_sax_ai::choose_reachable_spawn(g, 3, 11, 6, 12345u, &bx, &by));
    CHECK(bx >= 9 && bx <= 10 && by == 11);
}

void test_roaming_isolation_and_super_missile_combo() {
    // Build a minimal fake ROM with Thumb push prologues at the verified SA-X
    // hook addresses and enough space for the SA-X GFX/PAL range.
    std::vector<uint8_t> fake_rom(0x300000u, 0);
    auto mark_thumb_push = [&](uint32_t addr) {
        const size_t off = addr - 0x08000000u;
        fake_rom[off] = 0x10;
        fake_rom[off + 1] = 0xB5;  // push {r4, lr}
    };
    for (uint32_t addr : {kSpriteLoadRoomSprites, kSpriteUpdate,
                          kSaXSeeAndLocateSamus, kSaXChaseCheck,
                          kSaXArcCheckCollisionRunning, kSaXArc,
                          kSaXArcDelayBeforeShootingBeamInit,
                          kSaXArcShootingBeamInit,
                          kEventPowerBombsDownloaded, kEventEngagedSaXArc,
                          kFadeToTrack}) {
        mark_thumb_push(addr);
    }

    // 1) When roaming=false, mf_sax_init leaves g_enabled=false and enables
    //    ZERO hooks — normal gameplay is 100% untouched.
    gba_mod_disable_all_function_hooks();
    mf_sax_init(fake_rom.data(), fake_rom.size(), false, 1, false);
    CHECK(!g_enabled);
    CHECK(!gba_mod_function_hook_enabled("mf-sax-vision"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-chase-check"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-run-col"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-ai"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-frozen-aim"));
    CHECK(!gba_mod_function_hook_enabled("mf-sax-frozen-shoot"));

    // 2) Enable Roaming SA-X mode and bind an active guest bus.
    gba::GbaBus bus;
    bus.set_rom(fake_rom.data(), fake_rom.size());
    gbarecomp::set_active_bus(&bus);
    mf_sax_init(fake_rom.data(), fake_rom.size(), true, 1, false);
    CHECK(g_enabled);
    CHECK(gba_mod_function_hook_enabled("mf-sax-vision"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-chase-check"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-run-col"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-frozen-aim"));
    CHECK(gba_mod_function_hook_enabled("mf-sax-frozen-shoot"));

    ArmCpuState cpu{};
    cpu.R[14] = 0x08019A01u;
    cpu.R[15] = kSaXSeeAndLocateSamus;

    // 3) Scripted story SA-X (roomSlot != kMarker) MUST be completely ignored
    //    by every hook even when Roaming SA-X mode is enabled!
    w8(gCurrentSprite + kRoomSlot, 0x03);
    w8(gSaXVision + 0x02, 0xAA);
    CHECK(on_sax_vision(kSaXSeeAndLocateSamus, 1, &cpu) == 0);
    CHECK(r8(gSaXVision + 0x02) == 0xAA);
    CHECK(on_sax_chase_check(kSaXChaseCheck, 1, &cpu) == 0);
    CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 0);
    CHECK(on_sax_frozen_aim(kSaXArcDelayBeforeShootingBeamInit, 1, &cpu) == 0);
    CHECK(on_sax_frozen_shoot(kSaXArcShootingBeamInit, 1, &cpu) == 0);
    CHECK(on_sax_ai(kSaXArc, 1, &cpu) == 0);

    // 3b) Chase check hook (unk_15dd4) for roaming SA-X does NOT force a 0x39
    //     turnaround when Samus is behind (BFS handles turns without spinning!).
    w8(gCurrentSprite + kRoomSlot, kMarker);
    w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | kStatusFacingRight | kStatusDetected);
    w8(gCurrentSprite + kPose, kPoseRunning);
    w16(gCurrentSprite + kX, 12 * 64);
    w16(gCurrentSprite + kY, 12 * 64);
    w16(kSamusX, 10 * 64);
    w16(kSamusY, 9 * 64);
    w8(gSaXVision + 0x02, 1);  // inYRange
    w8(gSaXVision + 0x04, 0);  // samus behind (left)
    CHECK(on_sax_chase_check(kSaXChaseCheck, 1, &cpu) == 1);
    CHECK(cpu.R[0] == 0u);
    CHECK(r8(gCurrentSprite + kPose) == kPoseRunning);  // did NOT hijack into 0x39!

    // 4) Roaming SA-X (roomSlot == kMarker) freezing Samus on the RIGHT faces
    //    RIGHT (fixing stock SaXArc's left-only bug) and spawns a right-facing
    //    Super Missile (SSPRITE_SA_X_SUPER_MISSILE = 0x01, X_FLIP set).
    w8(gCurrentSprite + kRoomSlot, kMarker);
    w8(gCurrentSprite + kRamSlot, 0);
    w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | kStatusDetected);  // facing left initially
    w16(gCurrentSprite + kX, 6 * 64);
    w16(gCurrentSprite + kY, 12 * 64);
    w8(gCurrentSprite + kWork2, mf_sax_ai::kDiagNone);
    w16(kSamusX, 10 * 64);  // Samus is to the RIGHT!
    w16(kSamusY, 12 * 64);

    CHECK(on_sax_frozen_aim(kSaXArcDelayBeforeShootingBeamInit, 1, &cpu) == 1);
    CHECK((r16(gCurrentSprite + kStatus) & kStatusFacingRight) != 0);
    CHECK(r16(gSaXData + 0x08) == kKeyRight);
    CHECK(r8(gSaXData + 0x04) == 1);  // missilesArmed
    CHECK(r8(gCurrentSprite + kPose) == kPoseMissileDelay);

    // Clear sprite slots, then fire the Super Missile!
    std::memset(bus.iwram_ptr() + (gSpriteData - 0x03000000u), 0, kMaxSprites * kSpriteSize);
    CHECK(on_sax_frozen_shoot(kSaXArcShootingBeamInit, 1, &cpu) == 1);
    CHECK(r8(gCurrentSprite + kPose) == kPoseMissileShoot);
    CHECK((r16(gSpriteData + kStatus) & (kStatusExists | kStatusXFlip)) ==
          (kStatusExists | kStatusXFlip));
    CHECK(r8(gSpriteData + kSpriteId) == kSSpriteSaXSuperMissile);
    CHECK(r8(gSpriteData + kProperties) == kSecondarySprite);
    CHECK(r16(gSpriteData + kX) > r16(gCurrentSprite + kX));

    gba_mod_disable_all_function_hooks();
    gbarecomp::set_active_bus(nullptr);
}

void test_long_corridor_and_tall_shaft_bfs() {
    // 1) Long 70-block corridor where SA-X (x=4) and Samus (x=64) are >48 blocks
    //    apart with an overhanging wall at x=12 requiring a jump. BFS must keep
    //    SA-X inside the window and project the goal to the window edge instead
    //    of dropping out with reachable=false.
    TestGrid g(70, 14);
    for (int x = 0; x < 70; ++x) g.set(x, 12, mf_sax_ai::kClipSolid);
    // 2-block-high step wall at x=12 (y=11, y=10)
    g.set(12, 11, mf_sax_ai::kClipSolid);
    g.set(12, 10, mf_sax_ai::kClipSolid);
    auto nav = mf_sax_ai::plan_room_navigation(
        g, 11 * 64 + 32, 12 * 64, true, 64 * 64 + 32, 12 * 64);
    CHECK(nav.reachable);
    CHECK(nav.action == mf_sax_ai::NavAction::kJump);
    CHECK(nav.land_bx == 12);
    CHECK(nav.land_by == 9);

    // 2) Reverse direction: SA-X at x=64 facing right while Samus is at x=4
    //    must still use BFS and turn around toward the left edge.
    auto nav_rev = mf_sax_ai::plan_room_navigation(
        g, 64 * 64 + 32, 12 * 64, true, 4 * 64 + 32, 12 * 64);
    CHECK(nav_rev.reachable);
    CHECK(nav_rev.action == mf_sax_ai::NavAction::kTurnAround);

    // 3) Tall 44-block shaft with staggered pass-through platforms where SA-X is
    //    at bottom (y=41) and Samus is at top (y=4): >32 blocks apart vertically.
    TestGrid shaft(16, 44);
    for (int x = 0; x < 16; ++x) shaft.set(x, 42, mf_sax_ai::kClipSolid);
    for (int y = 4; y <= 40; y += 3) {
        for (int x = 4; x <= 11; ++x) shaft.set(x, y, mf_sax_ai::kClipPlatform);
    }
    auto nav_up = mf_sax_ai::plan_room_navigation(
        shaft, 7 * 64 + 32, 42 * 64, true, 7 * 64 + 32, 4 * 64);
    CHECK(nav_up.reachable);
    CHECK(nav_up.action == mf_sax_ai::NavAction::kJump ||
          nav_up.action == mf_sax_ai::NavAction::kClimb);
    CHECK(nav_up.land_by < 41);
}

}  // namespace

void test_fight_health_and_kills() {
    g_boss_health = 350;
    g_test_difficulty = kMfNormal;
    CHECK(full_health() == 350);
    g_test_difficulty = kMfEasy;
    CHECK(full_health() == 175);
    g_test_difficulty = kMfNormal;

    // Without a save file the state's own count is used.
    State s{};
    g_test_file_kills = -1;
    s.kills = 3;
    CHECK(kills(s) == 3);
    CHECK(!retired(s));

    // The save file's count wins, and kills are written back to it.
    g_test_file_kills = 7;
    CHECK(kills(s) == 7);
    add_kill(s);
    CHECK(g_test_file_kills == 8 && s.kills == 8);
    CHECK(!retired(s));
    add_kill(s);
    CHECK(g_test_file_kills == kKillsToRetire);
    CHECK(retired(s));
    // The count saturates at what the save byte can hold.
    g_test_file_kills = 15;
    add_kill(s);
    CHECK(g_test_file_kills == 15);

    // The retail game keeps it dormant until the SA-X elevator cutscene.
    gba::GbaBus bus;
    gbarecomp::set_active_bus(&bus);
    g_test_file_kills = 0;
    g_story_gate = true;
    w8(gEventCounter, kEventSaXElevatorCutsceneEnds - 1);
    CHECK(!story_ready() && dormant(s));
    w8(gEventCounter, kEventSaXElevatorCutsceneEnds);
    CHECK(story_ready() && !dormant(s));
    g_story_gate = false;  // randomizers and hacks: no story gate
    w8(gEventCounter, 0);
    CHECK(story_ready() && !dormant(s));
    g_test_file_kills = kKillsToRetire;
    CHECK(dormant(s));
    gbarecomp::set_active_bus(nullptr);

    // Losing it heals it.
    s.hp = 100;
    s.fight = kFightKnockback;
    lose(s);
    CHECK(s.hp == 0 && s.fight == kFightNone);
    g_test_file_kills = -1;
}

void test_anti_shimmy_and_run_collision_hook() {
    // 1) Anti-shimmy direction commitment: wide solid ceiling/overhang above SA-X
    //    with left ramp slightly shorter by 1 step than right ramp. Moving RIGHT
    //    still makes strict progress, so SA-X MUST stay committed right instead
    //    of oscillating left/right as Samus shifts 1 block on top!
    {
        TestGrid g(26, 14);
        g.fill_rect(0, 12, 25, 13, mf_sax_ai::kClipSolid);  // lower floor
        g.fill_rect(8, 9, 17, 9, mf_sax_ai::kClipSolid);    // 10-block solid bridge
        // SA-X at x=12 facing right; Samus slightly left-of-center at x=12 on top:
        // left escape is 5 blocks (to x=7), right escape is 6 blocks (to x=18) -> diff 1.
        auto nav = mf_sax_ai::plan_room_navigation(
            g, 12 * 64 + 32, 12 * 64, true, 12 * 64 + 32, 9 * 64);
        CHECK(nav.reachable && nav.action == mf_sax_ai::NavAction::kContinue);
    }

    // 2) Expanded aggressive vision: sees Samus at 12 blocks (wandering) and
    //    14 blocks (alert), plus 3-block close-proximity behind detection.
    {
        TestGrid g(30, 14);
        g.fill_rect(0, 12, 29, 13, mf_sax_ai::kClipSolid);
        auto solid = [&](int x, int y) { return g.solid(x, y); };
        auto v_wander = mf_sax_ai::evaluate_vision(4 * 64, 12 * 64, true, false,
                                                   16 * 64, 12 * 64, false, solid);
        CHECK(v_wander.visible);
        auto v_alert = mf_sax_ai::evaluate_vision(4 * 64, 12 * 64, true, true,
                                                  18 * 64, 12 * 64, false, solid);
        CHECK(v_alert.visible);
        auto v_close = mf_sax_ai::evaluate_vision(10 * 64, 12 * 64, true, false,
                                                  7 * 64, 12 * 64, false, solid);
        CHECK(v_close.visible);
    }

    // 3) on_sax_run_collision hook: does NOT force stock's 1.875-block turnaround
    //    in front of a tall wall (so BFS can approach and Space-Jump-climb it!),
    //    and DOES drop cleanly into kPoseFallingInit when stepping off a ledge.
    {
        std::vector<uint8_t> fake_rom(0x300000u, 0);
        // Collision lookup table in ROM at 0x08200000: index 0=air, 1=solid.
        fake_rom[0x200000u] = 0;
        fake_rom[0x200001u] = 1;
        gba::GbaBus bus;
        bus.set_rom(fake_rom.data(), fake_rom.size());
        gbarecomp::set_active_bus(&bus);
        g_enabled = true;

        // 20x14 clipmap in EWRAM at 0x02026000: solid floor y=12 (with pit at x=14..19),
        // tall wall at x=12, y=0..11.
        constexpr uint32_t kClipAddr = 0x02026000u;
        w32(gClipDecomp, kClipAddr);
        w32(gClipCollisions, 0x08200000u);
        w32(gClipBehaviors, 0x08200000u);
        w16(gClipWidth, 20);
        w16(gClipHeight, 14);
        std::memset(bus.ewram_ptr() + 0x26000u, 0, 20 * 14 * 2);
        auto set_tile = [&](int x, int y, uint16_t v) {
            w16(kClipAddr + static_cast<uint32_t>(y * 20 + x) * 2u, v);
        };
        for (int x = 0; x <= 13; ++x) set_tile(x, 12, 1);
        for (int y = 0; y <= 11; ++y) set_tile(12, y, 1);

        ArmCpuState cpu{};
        cpu.R[14] = 0x0801977Du;

        // 1.5 blocks before tall wall (x = 10.5 blocks): stock would force 0x39
        // turnaround here; our hook keeps kPoseRunning!
        w8(gCurrentSprite + kRoomSlot, kMarker);
        w16(gCurrentSprite + kStatus, kStatusExists | kStatusOnScreen | kStatusFacingRight | kStatusDetected);
        w8(gCurrentSprite + kPose, kPoseRunning);
        w16(gCurrentSprite + kX, 10 * 64 + 32);
        w16(gCurrentSprite + kY, 12 * 64);
        CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 1);
        CHECK(r8(gCurrentSprite + kPose) == kPoseRunning);

        // Directly touching wall edge (x = 11*64 + 40 -> probe at 12*64 + 12): turns!
        w16(gCurrentSprite + kX, 11 * 64 + 40);
        CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 1);
        CHECK(r8(gCurrentSprite + kPose) == kPoseTurnChaseInit);

        // Stepped off ledge over pit (x = 14*64 + 32): drops cleanly to kPoseFallingInit!
        w8(gCurrentSprite + kPose, kPoseRunning);
        w16(gCurrentSprite + kX, 14 * 64 + 32);
        CHECK(on_sax_run_collision(kSaXArcCheckCollisionRunning, 1, &cpu) == 1);
        CHECK(r8(gCurrentSprite + kPose) == kPoseFallingInit);

        g_enabled = false;
        gbarecomp::set_active_bus(nullptr);
    }
}

int main() {
    test_sector_bfs_detour_and_intercept();
    test_2d_vision_and_aiming();
    test_room_platforming_brain();
    test_reachable_spawn_selection();
    test_roaming_isolation_and_super_missile_combo();
    test_long_corridor_and_tall_shaft_bfs();
    test_fight_health_and_kills();
    test_anti_shimmy_and_run_collision_hook();
    std::puts("mf_sax_tests PASS");
    return 0;
}
