// mf_coop_features_test.cpp - tests for co-op Healthlink, Deathlink,
// Instant pickups, Pickup alerts, independent-machines parity/speedup,
// and netplay zero-desync custom music shadow mixing.

#include "mf_coop.h"
#include "mf_music.h"
#include "mf_options.h"
#include "gba_audio.h"
#include "gba_bios.h"
#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "multiplayer_launch.h"
#include "multiplayer_session.h"
#include "runtime_arm.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__,     \
                         (msg));                                               \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

void w16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xffu);
    p[1] = static_cast<std::uint8_t>(v >> 8);
}

void w32(std::uint8_t* p, std::uint32_t v) {
    w16(p, static_cast<std::uint16_t>(v & 0xffffu));
    w16(p + 2, static_cast<std::uint16_t>(v >> 16));
}

std::uint16_t r16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (unsigned(p[1]) << 8));
}

// Build a tiny valid GBA ROM where ARM entry loops doing ALU work (simulating
// heavy unhalted CPU load on both consoles, e.g. two simultaneous boss fights).
std::vector<std::uint8_t> make_busy_rom() {
    std::vector<std::uint8_t> rom(0x4000, 0);
    // 0x08000000: b 0x080000C0 (skip GBA header)
    w32(rom.data() + 0x000, 0xEA00002Eu);
    // 0x080000C0:
    //   mov r0, #0x03000000
    //   mov r1, #1
    // loop (0x080000C8):
    //   add r1, r1, #3
    //   eor r1, r1, r1, lsr #1
    //   str r1, [r0, #0x100]
    //   b loop
    w32(rom.data() + 0x0C0, 0xE3A00403u);  // mov r0, #0x03000000
    w32(rom.data() + 0x0C4, 0xE3A01001u);  // mov r1, #1
    w32(rom.data() + 0x0C8, 0xE2811003u);  // add r1, r1, #3
    w32(rom.data() + 0x0CC, 0xE02110A1u);  // eor r1, r1, r1, lsr #1
    w32(rom.data() + 0x0D0, 0xE5801100u);  // str r1, [r0, #0x100]
    w32(rom.data() + 0x0D4, 0xEAFFFFFBu);  // b 0x080000C8
    return rom;
}

// Build a tiny GBA ROM that immediately loops without touching RAM at 0x0000..0x2000.
std::vector<std::uint8_t> make_idle_rom() {
    std::vector<std::uint8_t> rom(0x4000, 0);
    w32(rom.data() + 0x000, 0xEA00002Eu);  // b 0x080000C0
    w32(rom.data() + 0x0C0, 0xEAFFFFFEu);  // b . (infinite tight loop)
    return rom;
}

gbarecomp::GbaSessionConfig make_two_seat_config() {
    gbarecomp::GbaSessionConfig cfg;
    cfg.links.push_back({gbarecomp::GbaLinkMedium::Cable, {0, 1}});
    cfg.machines.push_back({0, "mf-test", "0000000000000000000000000000000000000000"});
    cfg.machines.push_back({1, "mf-test", "0000000000000000000000000000000000000000"});
    cfg.input_machines = {0, 1};
    return cfg;
}

void setup_test_session(gbarecomp::GbaMultiplayerSession& sim,
                        const std::vector<std::uint8_t>& rom,
                        const gba::GbaBios& bios,
                        bool independent) {
    sim.set_native_slices(true);
    sim.set_independent_machines(independent);
    sim.set_presentation_seat(0);
    for (unsigned id = 0; id < 2; ++id) {
        auto& m = sim.machine(id);
        m.bus.set_bios(&bios);
        m.bus.set_rom(rom.data(), rom.size());
        m.execution.cpu.R[15] = 0x08000000u;
        m.execution.cpu.cpsr = 0x1Fu;  // SYS, ARM, IRQs enabled
        m.execution.interpret_missing_rom = true;
        m.execution.force_interp = [](std::uint32_t, int) { return 1; };
        m.execution.interpret_all = true;
    }
}

void init_playing_ram(gba::GbaBus& bus, std::uint16_t cur_hp, std::uint16_t max_hp,
                      std::uint8_t area = 0, std::uint8_t room = 0) {
    auto* ram = bus.iwram_ptr();
    w16(ram + 0x0bde, 1);       // mode = GAME_MODE_IN_GAME
    w16(ram + 0x0be0, 2);       // submode = SUB_GAME_MODE_PLAYING
    ram[0x002c] = area;
    ram[0x002d] = room;
    ram[0x1244 + 1] = 0;        // Samus pose = standing
    w16(ram + 0x1310 + 0, cur_hp);
    w16(ram + 0x1310 + 2, max_hp);
    std::memset(bus.ewram_ptr() + 0x37200, 0xFF, 0x800);
    std::memset(bus.ewram_ptr() + 0x36000, 0xFF, 0x1000);
}

void test_launcher_options() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "mf_coop_opt_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const std::string fake_exe = (dir / "MetroidFusionRecomp").string();
    mf_options_init(fake_exe.c_str());

    int count = 0;
    const RecompLauncherCGameOption* opts = mf_game_options(&count);
    CHECK(opts != nullptr && count >= 6, "mf_game_options exposes co-op pickup alerts");

    const RecompLauncherCGameOption* alerts = nullptr;
    for (int i = 0; i < count; ++i) {
        if (std::string(opts[i].key) == "fusion.coop_pickup_notifications")
            alerts = &opts[i];
    }
    CHECK(alerts != nullptr, "fusion.coop_pickup_notifications option exists");
    if (alerts) {
        CHECK(alerts->get() == 1, "co-op pickup alerts ON by default with no config.ini");
        CHECK(mf_coop_pickup_alerts_enabled(), "mf_coop_pickup_alerts_enabled() defaults true");
        alerts->set(0);
        CHECK(alerts->get() == 0, "co-op pickup alerts can be turned OFF");
        CHECK(!mf_coop_pickup_alerts_enabled(), "mf_coop_pickup_alerts_enabled() reads false");
        alerts->set(1);
        CHECK(alerts->get() == 1, "co-op pickup alerts can be turned back ON");
        CHECK(mf_coop_pickup_alerts_enabled(), "mf_coop_pickup_alerts_enabled() reads true");
    }
    fs::remove_all(dir, ec);
}

void test_independent_machines_parity_and_speed() {
    gba::GbaBios bios;
    const auto rom = make_busy_rom();
    constexpr int kFrames = 20;
    const std::array<std::uint16_t, 2> buttons{0, 0};

    gbarecomp::GbaMultiplayerSession interleaved(make_two_seat_config());
    setup_test_session(interleaved, rom, bios, false);
    const auto t0 = std::chrono::steady_clock::now();
    for (int f = 0; f < kFrames; ++f) interleaved.run_frame(buttons);
    const auto dt_interleaved = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();

    gbarecomp::GbaMultiplayerSession independent(make_two_seat_config());
    setup_test_session(independent, rom, bios, true);
    const auto t1 = std::chrono::steady_clock::now();
    for (int f = 0; f < kFrames; ++f) independent.run_frame(buttons);
    const auto dt_independent = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t1).count();

    CHECK(interleaved.state_hash() == independent.state_hash(),
          "independent_machines produces bit-for-bit identical state_hash");
    CHECK(interleaved.save_state() == independent.save_state(),
          "independent_machines produces bit-for-bit identical save_state");
    std::printf("independent_machines benchmark (%d busy frames): interleaved=%.2f ms independent=%.2f ms (%.2fx faster)\n",
                kFrames, dt_interleaved, dt_independent,
                dt_independent > 0.0 ? dt_interleaved / dt_independent : 0.0);
}

void test_healthlink_and_deathlink() {
    gba::GbaBios bios;
    const auto rom = make_idle_rom();
    auto launch = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0000000000000000000000000000000000000000000000000000000000000000");
    mf_configure_coop(*launch);
    CHECK(launch->game_rules.independent_machines, "Metroid Fusion co-op enables independent_machines");
    CHECK(launch->game_options == 0, "multiplayer game_options default to 0 (all off)");

    const std::array<std::uint16_t, 2> buttons{0, 0};

    // 1. Default (Healthlink OFF, Deathlink OFF): independent health & death.
    {
        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, rom, bios, true);
        init_playing_ram(sim.machine(0).bus, 150, 299);
        init_playing_ram(sim.machine(1).bus, 150, 299);
        launch->game_rules.session_init(0, 0);
        // Simulate seat 0 dropping to 0 HP (not via run_frame, just check coop_frame leaves seat 1 alone).
        w16(sim.machine(0).bus.iwram_ptr() + 0x1310, 0);
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 150,
              "with options off, seat 0 death does not affect seat 1");
        launch->game_rules.session_shutdown();
    }

    // 2. Healthlink ON: use a tiny ROM that subtracts 25 HP on seat 0 (button A)
    //    and adds 10 HP on seat 1 (button B) on each frame!
    // Build a ROM where reading KEYINPUT (0x04000130):
    //   if bit 0 == 0 (A pressed): [0x03001310] -= 25 (clamped >= 0)
    //   if bit 1 == 0 (B pressed): [0x03001310] += 10
    //   then halt/loop until VBlank.
    // Even simpler: run 1 frame where machine 0's ROM decrements [0x03001310] by 25 once
    // when [0x03005000] == 1, then sets [0x03005000] = 0!
    std::vector<std::uint8_t> hp_rom(0x4000, 0);
    w32(hp_rom.data() + 0x000, 0xEA00002Eu);  // b 0x080000C0
    // 0x080000C0:
    //   r0 = 0x03001310 (gEquipment)
    //   r2 = 0x03005000 (test command: 0=nop, 1=damage25, 2=heal10, 3=kill_hp0, 4=sr388_die, 5=pickup_charge)
    //   ldrb r3, [r2]
    //   cmp r3, #0 ; beq spin
    //   mov r4, #0 ; strb r4, [r2]
    //   ldrh r1, [r0]
    //   cmp r3, #1 ; subeq r1, r1, #25 ; strheq r1, [r0]
    //   cmp r3, #2 ; addeq r1, r1, #10 ; strheq r1, [r0]
    //   cmp r3, #3 ; moveq r1, #0 ; strheq r1, [r0]
    //   cmp r3, #4 ; moveq r4, #10 ; ldreq r5, =0x03000bde ; strheq r4, [r5]
    //   cmp r3, #5 ; moveq r4, #1 ; strbeq r4, [r0, #10] ; moveq r4, #1
    // spin: b spin
    std::uint32_t pc = 0x0C0;
    auto emit = [&](std::uint32_t w) { w32(hp_rom.data() + pc, w); pc += 4; };
    emit(0xE59F0060u);  // 0xC0: ldr r0, [pc, #0x60] -> 0x128 (= 0x03001310)
    emit(0xE59F2060u);  // 0xC4: ldr r2, [pc, #0x60] -> 0x12C (= 0x03005000)
    emit(0xE59F5060u);  // 0xC8: ldr r5, [pc, #0x60] -> 0x130 (= 0x03000BDE)
    // loop (0xCC):
    emit(0xE5D23000u);  // 0xCC: ldrb r3, [r2]
    emit(0xE3530000u);  // 0xD0: cmp r3, #0
    emit(0x0AFFFFFCu);  // 0xD4: beq 0xCC
    emit(0xE3A04000u);  // 0xD8: mov r4, #0
    emit(0xE5C24000u);  // 0xDC: strb r4, [r2]
    emit(0xE1D010B0u);  // 0xE0: ldrh r1, [r0]
    emit(0xE3530001u);  // 0xE4: cmp r3, #1
    emit(0x02411019u);  // 0xE8: subeq r1, r1, #25
    emit(0x01C010B0u);  // 0xEC: strheq r1, [r0]
    emit(0xE3530002u);  // 0xF0: cmp r3, #2
    emit(0x0281100Au);  // 0xF4: addeq r1, r1, #10
    emit(0x01C010B0u);  // 0xF8: strheq r1, [r0]
    emit(0xE3530003u);  // 0xFC: cmp r3, #3
    emit(0x03A01000u);  // 0x100: moveq r1, #0
    emit(0x01C010B0u);  // 0x104: strheq r1, [r0]
    emit(0xE3530004u);  // 0x108: cmp r3, #4
    emit(0x03A0400Au);  // 0x10C: moveq r4, #10
    emit(0x01C540B0u);  // 0x110: strheq r4, [r5]
    emit(0xE3530005u);  // 0x114: cmp r3, #5
    emit(0x03A04001u);  // 0x118: moveq r4, #1
    emit(0x05C0400Au);  // 0x11C: strbeq r4, [r0, #10] (BF_CHARGE_BEAM)
    emit(0xEAFFFFE9u);  // 0x120: b 0xCC
    emit(0xE1A00000u);  // 0x124: nop
    emit(0x03001310u);  // 0x128
    emit(0x03005000u);  // 0x12C
    emit(0x03000BDEu);  // 0x130

    // Healthlink test
    {
        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, hp_rom, bios, true);
        init_playing_ram(sim.machine(0).bus, 150, 299);
        init_playing_ram(sim.machine(1).bus, 150, 299);
        launch->game_rules.session_init(MF_COOP_OPT_HEALTHLINK, 0);

        // Seat 0 takes 25 damage -> both become 125
        sim.machine(0).bus.iwram_ptr()[0x5000] = 1;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 125, "healthlink: seat 0 drops to 125");
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 125, "healthlink: seat 1 drops to 125");

        // Simultaneous: seat 0 takes 25 damage AND seat 1 heals 10 -> net -15 -> both 110
        sim.machine(0).bus.iwram_ptr()[0x5000] = 1;
        sim.machine(1).bus.iwram_ptr()[0x5000] = 2;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 110, "healthlink: combined delta seat 0 = 110");
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 110, "healthlink: combined delta seat 1 = 110");

        // Seat 0 dies (HP -> 0) while seat 1 is paused -> seat 1 also drops to 0
        w16(sim.machine(1).bus.iwram_ptr() + 0x0bde, 3);  // pause map
        sim.machine(0).bus.iwram_ptr()[0x5000] = 3;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 0, "healthlink: lethal seat 0 = 0");
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 0, "healthlink: lethal propagates to paused seat 1");
        launch->game_rules.session_shutdown();
    }

    // Deathlink test (Healthlink OFF, Deathlink ON)
    {
        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, hp_rom, bios, true);
        init_playing_ram(sim.machine(0).bus, 150, 299);
        init_playing_ram(sim.machine(1).bus, 200, 299);
        launch->game_rules.session_init(MF_COOP_OPT_DEATHLINK, 0);

        // Non-lethal damage on seat 0 does NOT affect seat 1's health
        sim.machine(0).bus.iwram_ptr()[0x5000] = 1;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 125, "deathlink only: seat 0 drops to 125");
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 200, "deathlink only: seat 1 stays at 200");

        // Seat 0 dies -> seat 1 immediately drops to 0 HP
        sim.machine(0).bus.iwram_ptr()[0x5000] = 3;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 0, "deathlink: seat 0 death kills seat 1");

        // Bounce-back test: seat 0 respawns at 299 HP; seat 1 already had 0 HP and
        // enters SPOSE_DYING -> must NOT kill seat 0!
        w16(sim.machine(0).bus.iwram_ptr() + 0x1310, 299);
        sim.machine(1).bus.iwram_ptr()[0x1244 + 1] = 62;  // SPOSE_DYING
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(0).bus.iwram_ptr() + 0x1310) == 299,
              "deathlink: no bounce-back kill when seat 1 already had 0 HP");

        // SR388 instant death on seat 0 kills seat 1 too
        init_playing_ram(sim.machine(0).bus, 299, 299);
        init_playing_ram(sim.machine(1).bus, 250, 299);
        sim.machine(0).bus.iwram_ptr()[0x5000] = 4;
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(sim.machine(1).bus.iwram_ptr() + 0x1310) == 0,
              "deathlink: SR388 death on seat 0 kills seat 1");
        launch->game_rules.session_shutdown();
    }

    // Co-op pickup alerts test (local = seat 0, teammate = seat 1 picks up Charge Beam)
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "mf_coop_alert_test";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        mf_options_init((dir / "MetroidFusionRecomp").string().c_str());

        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, hp_rom, bios, true);
        init_playing_ram(sim.machine(0).bus, 150, 299, 0, 1);
        init_playing_ram(sim.machine(1).bus, 150, 299, 1, 2);  // different sector so no remote sprite drawn
        launch->game_rules.session_init(0, 0);

        sim.machine(1).bus.iwram_ptr()[0x5000] = 5;  // seat 1 gets Charge Beam
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK((sim.machine(0).bus.iwram_ptr()[0x1310 + 10] & 1u) != 0,
              "share_progress shares Charge Beam to seat 0");

        std::vector<std::uint8_t> fb(240 * 160 * 3, 0);
        gbarecomp::GbaNetplayPresentationState pstate{};
        launch->game_rules.compose(sim, 0, fb.data(), fb.size(), pstate);
        const bool drew_banner = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(drew_banner, "compose_coop renders pickup alert banner for teammate's Charge Beam");
        launch->game_rules.session_shutdown();

        // Disable pickup alerts in config.ini and verify no banner is drawn
        int count = 0;
        const RecompLauncherCGameOption* opts = mf_game_options(&count);
        for (int i = 0; i < count; ++i)
            if (std::string(opts[i].key) == "fusion.coop_pickup_notifications") opts[i].set(0);

        gbarecomp::GbaMultiplayerSession sim2(make_two_seat_config());
        setup_test_session(sim2, hp_rom, bios, true);
        init_playing_ram(sim2.machine(0).bus, 150, 299, 0, 1);
        init_playing_ram(sim2.machine(1).bus, 150, 299, 1, 2);
        launch->game_rules.session_init(0, 0);
        sim2.machine(1).bus.iwram_ptr()[0x5000] = 5;
        launch->game_rules.run_frame(sim2, buttons.data(), 2);
        std::fill(fb.begin(), fb.end(), 0);
        launch->game_rules.compose(sim2, 0, fb.data(), fb.size(), pstate);
        const bool drew_when_off = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(!drew_when_off, "compose_coop suppresses pickup alerts when option is disabled");
        launch->game_rules.session_shutdown();

        // Online lobby launches follow the host's Pickup alerts option (bit 3
        // of the lobby game options) instead of each player's local Q.O.L
        // switch: the lobby bit turns banners on even with the local option
        // off, and its absence hides them even when the local option is on.
        gbarecomp::GbaMultiplayerSession sim3(make_two_seat_config());
        setup_test_session(sim3, hp_rom, bios, true);
        init_playing_ram(sim3.machine(0).bus, 150, 299, 0, 1);
        init_playing_ram(sim3.machine(1).bus, 150, 299, 1, 2);
        launch->game_rules.session_init(MF_COOP_OPT_LOBBY_LAUNCH | MF_COOP_OPT_PICKUP_ALERTS, 0);
        sim3.machine(1).bus.iwram_ptr()[0x5000] = 5;
        launch->game_rules.run_frame(sim3, buttons.data(), 2);
        std::fill(fb.begin(), fb.end(), 0);
        launch->game_rules.compose(sim3, 0, fb.data(), fb.size(), pstate);
        const bool drew_lobby_on = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(drew_lobby_on, "lobby Pickup alerts On draws banners even with the local Q.O.L option off");
        launch->game_rules.session_shutdown();

        for (int i = 0; i < count; ++i)
            if (std::string(opts[i].key) == "fusion.coop_pickup_notifications") opts[i].set(1);
        gbarecomp::GbaMultiplayerSession sim4(make_two_seat_config());
        setup_test_session(sim4, hp_rom, bios, true);
        init_playing_ram(sim4.machine(0).bus, 150, 299, 0, 1);
        init_playing_ram(sim4.machine(1).bus, 150, 299, 1, 2);
        launch->game_rules.session_init(MF_COOP_OPT_LOBBY_LAUNCH, 0);
        sim4.machine(1).bus.iwram_ptr()[0x5000] = 5;
        launch->game_rules.run_frame(sim4, buttons.data(), 2);
        std::fill(fb.begin(), fb.end(), 0);
        launch->game_rules.compose(sim4, 0, fb.data(), fb.size(), pstate);
        const bool drew_lobby_off = std::any_of(fb.begin(), fb.end(), [](std::uint8_t b) { return b != 0; });
        CHECK(!drew_lobby_off, "lobby Pickup alerts Off hides banners even with the local Q.O.L option on");
        launch->game_rules.session_shutdown();
        fs::remove_all(dir, ec);
    }
}

void test_instant_pickups_patch_on_rom() {
    std::ifstream in("Metroid Fusion (USA).gba", std::ios::binary);
    if (!in) {
        std::printf("skipping ROM instant-pickups check (ROM not in CWD)\n");
        return;
    }
    std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), {});
    if (rom.size() < 8u * 1024u * 1024u) return;

    auto launch = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0000000000000000000000000000000000000000000000000000000000000000");
    mf_configure_coop(*launch);

    std::vector<std::uint8_t> off_rom = rom;
    launch->game_rules.session_init(0, 0);
    launch->game_rules.patch_rom(off_rom.data(), off_rom.size());
    launch->game_rules.session_shutdown();
    CHECK(off_rom[0x02AB22] == rom[0x02AB22],
          "instant pickups OFF leaves MessageBanner_Displaying untouched");

    std::vector<std::uint8_t> on_rom = rom;
    launch->game_rules.session_init(MF_COOP_OPT_INSTANT_PICKUPS, 0);
    launch->game_rules.patch_rom(on_rom.data(), on_rom.size());
    launch->game_rules.session_shutdown();
    CHECK(on_rom[0x02AB22] != rom[0x02AB22],
          "instant pickups ON patches MessageBanner_Displaying in memory");
}

void test_netplay_custom_music_shadow() {
    // Verify zero guest RAM mutation and exact shadow FIFO separation (muted
    // music player 0 excluded, unmuted SFX player 2 preserved), plus relocated
    // sSoundDataEntries discovery via SoundPlay literal pool (0x08002734).
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "mf_netplay_music_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // Create a tiny valid WAV? Wait: mf_audio_decode decodes OGG/MP3 (not WAV).
    // Even without a real OGG file, we can test with a synthetic 1-frame valid MP3
    // (MPEG1 Layer 3 44.1kHz 128kbps silent frame = 417 bytes: FF FB 90 00 ...).
    const fs::path mp3_path = tmp / "silence.mp3";
    {
        std::vector<std::uint8_t> mp3(417 * 4, 0);
        for (int f = 0; f < 4; ++f) {
            mp3[f * 417 + 0] = 0xFF;
            mp3[f * 417 + 1] = 0xFB;
            mp3[f * 417 + 2] = 0x90;
            mp3[f * 417 + 3] = 0x64;
        }
        std::ofstream out(mp3_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(mp3.data()),
                  static_cast<std::streamsize>(mp3.size()));
    }

    // Build a synthetic ROM with relocated sSoundDataEntries at 0x08100000
    std::vector<std::uint8_t> rom(0x200000, 0);
    // SoundPlay literal pool at 0x08002734 points to relocated table 0x08100000
    w32(rom.data() + 0x002734, 0x08100000u);
    // Clamp table at 0x080A548A: identity mapping for small positive values
    for (unsigned i = 0; i < 512; ++i)
        rom[0x0A548A + i] = static_cast<std::uint8_t>(i < 128 ? i : (i >= 384 ? i - 256 : 127));
    // sMusicTrackDataRom[8] at 0x080A8CDC
    constexpr std::uint32_t kTrackAddr[8] = {
        0x03005530, 0x03005470, 0x030055B0, 0x03005430,
        0x030054F0, 0x030055F0, 0x030054B0, 0x03005570
    };
    constexpr std::uint32_t kVarsAddr[8] = {
        0x03003E10, 0x03004130, 0x03004450, 0x030044F0,
        0x03004590, 0x03004630, 0x030046D0, 0x030047C0
    };
    for (unsigned p = 0; p < 8; ++p) {
        w32(rom.data() + 0x0A8CDC + p * 12 + 0, kTrackAddr[p]);
        w32(rom.data() + 0x0A8CDC + p * 12 + 4, kVarsAddr[p]);
        w16(rom.data() + 0x0A8CDC + p * 12 + 8, p < 2 ? 10 : 2);
    }
    // Relocated sSoundDataEntries at 0x08100000: song 4 -> header 0x08120000
    constexpr std::uint32_t kHdr4 = 0x08120000u;
    constexpr std::uint32_t kHdr200 = 0x08120100u;
    for (unsigned i = 0; i < 745; ++i) {
        w32(rom.data() + 0x100000 + i * 8, 0x08130000u + i * 16u);
        w16(rom.data() + 0x100000 + i * 8 + 4, i < 100 ? 0 : 2);
    }
    w32(rom.data() + 0x100000 + 4 * 8, kHdr4);
    w16(rom.data() + 0x100000 + 4 * 8 + 4, 0);
    w32(rom.data() + 0x100000 + 200 * 8, kHdr200);
    w16(rom.data() + 0x100000 + 200 * 8 + 4, 2);
    // Track headers (1 track looping for song 4, one-shot for sfx 200)
    rom[kHdr4 - 0x08000000u] = 1;
    w32(rom.data() + (kHdr4 - 0x08000000u) + 8, kHdr4 + 0x20);
    rom[(kHdr4 + 0x20) - 0x08000000u] = 0xB2;  // GOTO (loop)
    rom[kHdr200 - 0x08000000u] = 1;
    w32(rom.data() + (kHdr200 - 0x08000000u) + 8, kHdr200 + 0x20);
    rom[(kHdr200 + 0x20) - 0x08000000u] = 0xB1;  // FINE

    gba::GbaBios bios;
    gba::GbaBus bus(false);
    bus.set_bios(&bios);
    bus.set_rom(rom.data(), rom.size());
    auto* prev_bus = gbarecomp::active_bus();
    gbarecomp::set_active_bus(&bus);

    const fs::path exe_music_ini = fs::path("build/host-rom/music.ini");
    const bool had_exe_ini = fs::exists(exe_music_ini, ec);
    // Configure replacement for song 4 only (player 0); sfx 200 (player 2) unreplaced.
    mf_music_set_track_path(4, mp3_path.string().c_str());

    // Set up guest IWRAM: player 0 playing song 4 with TrackVariables.scale = 0x40;
    // player 2 playing sfx 200.
    auto* iw = bus.iwram_ptr();
    w16(iw + 0x19D0 + 0x1C, 4);
    iw[kTrackAddr[0] - 0x03000000u + 0x00] = 0x02;
    iw[kTrackAddr[0] - 0x03000000u + 0x01] = 1;
    w32(iw + (kTrackAddr[0] - 0x03000000u) + 0x10, kHdr4);
    w32(iw + (kTrackAddr[0] - 0x03000000u) + 0x18, kVarsAddr[0]);
    iw[kVarsAddr[0] - 0x03000000u + 0x00] = 0x80;
    iw[kVarsAddr[0] - 0x03000000u + 0x05] = 0x40;  // original scale must NEVER be mutated!

    iw[kTrackAddr[2] - 0x03000000u + 0x00] = 0x02;
    iw[kTrackAddr[2] - 0x03000000u + 0x01] = 1;
    w32(iw + (kTrackAddr[2] - 0x03000000u) + 0x10, kHdr200);
    w32(iw + (kTrackAddr[2] - 0x03000000u) + 0x18, kVarsAddr[2]);
    iw[kVarsAddr[2] - 0x03000000u + 0x00] = 0x80;
    iw[kVarsAddr[2] - 0x03000000u + 0x05] = 0x40;

    // PSG channel 0 owned by player 0 (muted), PSG channel 1 owned by player 2 (audible)
    iw[0x3464 + 0 * 0x28] = 1;
    w32(iw + 0x3464 + 0 * 0x28 + 0x24, kVarsAddr[0]);
    iw[0x3464 + 1 * 0x28] = 1;
    w32(iw + 0x3464 + 1 * 0x28 + 0x24, kVarsAddr[2]);

    mf_music_netplay_begin([]() -> int { return 1; });

    // Drive UpdateAudio hook (and wait briefly for background MP3 decode if needed)
    ArmCpuState cpu{};
    for (int i = 0; i < 40; ++i) {
        gba_mod_function_entry(0x080047A8u, 1, &cpu);
        if (mf_music_netplay_filter_active()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    CHECK(iw[kVarsAddr[0] - 0x03000000u + 0x05] == 0x40,
          "netplay custom music NEVER mutates guest TrackVariables.scale");
    CHECK(mf_music_netplay_filter_active(),
          "netplay shadow filter activates on relocated sSoundDataEntries song");
    CHECK(mf_music_netplay_psg_mute_mask() == 0x01u,
          "netplay PSG mute mask silences player 0 channel and keeps player 2 SFX channel");

    // Simulate one UpdateMusic cycle: SoundCodeB -> SoundCodeA (muted music ch0: +50<<7)
    // -> SoundCodeA (unmuted SFX ch1: +12<<7) -> SoundCodeC
    std::memset(iw + 0x19F4, 0, 32 * 4);
    cpu = ArmCpuState{};
    cpu.R[2] = 0x030019F4u;
    gba_mod_function_entry(0x03003CB4u, 1, &cpu);  // CallSoundCodeB

    // Channel 0 (music, muted): pVariables = kVarsAddr[0]
    constexpr std::uint32_t kCh0 = 0x030031F4u;
    constexpr std::uint32_t kCh1 = 0x030031F4u + 0x34u;
    w32(iw + (kCh0 - 0x03000000u) + 0x28, kVarsAddr[0]);
    w32(iw + (kCh1 - 0x03000000u) + 0x28, kVarsAddr[2]);

    cpu = ArmCpuState{};
    cpu.R[0] = kCh0; cpu.R[1] = 0x030019F4u; cpu.R[2] = 1;
    gba_mod_function_entry(0x03003658u, 1, &cpu);  // CallSoundCodeA(ch0)
    // Guest SoundCodeA adds 50<<7 to 8 words (4 stereo samples)
    for (unsigned k = 0; k < 8; ++k) w32(iw + 0x19F4 + k * 4, 50u << 7);

    cpu = ArmCpuState{};
    cpu.R[0] = kCh1; cpu.R[1] = 0x030019F4u; cpu.R[2] = 1;
    gba_mod_function_entry(0x03003658u, 1, &cpu);  // CallSoundCodeA(ch1)
    // Guest SoundCodeA adds 12<<7 on top -> total 62<<7 in guest musicRawData
    for (unsigned k = 0; k < 8; ++k) w32(iw + 0x19F4 + k * 4, 62u << 7);

    cpu = ArmCpuState{};
    cpu.R[0] = 0x030025F4u; cpu.R[1] = 0x030019F4u; cpu.R[2] = 1;
    gba_mod_function_entry(0x03003D5Cu, 1, &cpu);  // CallSoundCodeC

    std::uint32_t shadow_word_l = 0, shadow_word_r = 0;
    CHECK(mf_music_netplay_read_fifo_word(0x030025F4u, &shadow_word_l),
          "shadow FIFO word readable for L channel");
    CHECK(mf_music_netplay_read_fifo_word(0x030025F4u + 0x600u, &shadow_word_r),
          "shadow FIFO word readable for R channel");
    // Expected: ONLY the unmuted SFX (+12) survives, music (+50) was stripped cleanly!
    CHECK(shadow_word_l == 0x0C0C0C0Cu && shadow_word_r == 0x0C0C0C0Cu,
          "shadow mixer strips muted music (+50) and keeps unmuted SFX (+12)");

    // Clear test music path so we don't leave a stray music.ini entry
    mf_music_netplay_end();
    mf_music_set_track_path(4, "");
    if (!had_exe_ini) fs::remove(exe_music_ini, ec);
    gbarecomp::set_active_bus(prev_bus);
    fs::remove_all(tmp, ec);
}

void test_omega_hangar_and_ending() {
    gba::GbaBios bios;
    auto rom = make_idle_rom();
    auto launch = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0000000000000000000000000000000000000000000000000000000000000000");
    mf_configure_coop(*launch);
    const std::array<std::uint16_t, 2> buttons{0x03ffu, 0x03ffu};

    auto setup_hangar_omega = [](gba::GbaBus& bus, std::uint8_t pose, std::uint8_t work4,
                                 std::uint16_t hp, std::uint8_t props, std::uint8_t husk_pose,
                                 std::uint16_t samus_x) {
        init_playing_ram(bus, 299, 299, 0, 63);
        auto* iw = bus.iwram_ptr();
        iw[0x0052] = 90;  // spriteset 90 (Main Deck Room 63)
        iw[0x0b87] = 0x69; // EVENT_ENTERED_SHIP_ROOM
        w16(iw + 0x1244 + 22, samus_x);
        // Slot 0: PSPRITE_OMEGA_METROID (0xc3)
        auto* om = iw + 0x0140 + 0 * 56;
        std::memset(om, 0, 56);
        w16(om + 0x00, 0x0001); // exists
        w16(om + 0x02, 0x02c0); // y
        w16(om + 0x04, 0x0780); // x
        w16(om + 0x14, hp);
        om[0x1d] = 0xc3;        // PSPRITE_OMEGA_METROID
        om[0x23] = 0;           // primarySpriteRamSlot
        om[0x24] = pose;
        om[0x2e] = 30;          // work1 timer
        om[0x2f] = 8;           // work2 husk slot
        om[0x31] = work4;       // work4 OMEGA_METROID_FIRST_JUMP_FLAG
        om[0x34] = props;       // properties
        om[0x37] = 5;           // right claw slot
        // gSubSpriteData1 (0x0784)
        w32(iw + 0x0784 + 0, 0x08397000u);
        w16(iw + 0x0784 + 8, 0x02c0);
        w16(iw + 0x0784 + 10, 0x0780);
        w16(iw + 0x0784 + 12, hp);
        // Slot 8: PSPRITE_OMEGA_METROID_HUSK (0x4c)
        auto* hk = iw + 0x0140 + 8 * 56;
        std::memset(hk, 0, 56);
        w16(hk + 0x00, 0x0001);
        w16(hk + 0x02, 0x02c0);
        w16(hk + 0x04, 0x0780); // x = 30*64
        hk[0x1d] = 0x4c;        // PSPRITE_OMEGA_METROID_HUSK
        hk[0x23] = 0;
        hk[0x24] = husk_pose;
    };

    // 1. Non-host (Seat 1) triggers Omega Metroid spawn -> Host (Seat 0) receives it
    {
        gbarecomp::GbaMultiplayerSession sim(make_two_seat_config());
        setup_test_session(sim, rom, bios, true);
        setup_hangar_omega(sim.machine(0).bus, 0x37, 1, 1200, 0x40, 2, 0x0500);
        setup_hangar_omega(sim.machine(1).bus, 0x37, 0, 1200, 0x40, 8, 0x0480);
        launch->game_rules.session_init(0, 0);
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        const auto* iw0 = sim.machine(0).bus.iwram_ptr();
        const auto* iw1 = sim.machine(1).bus.iwram_ptr();
        CHECK(iw0[0x0140 + 0x31] == 0, "hangar: client spawn trigger propagates work4=0 to host");
        CHECK(iw1[0x0140 + 0x31] == 0, "hangar: host does not overwrite client spawn trigger");
        CHECK(iw0[0x0140 + 8 * 56 + 0x24] == 8, "hangar: host husk advances to pose 8 when in arena");

        // 2. Non-host (Seat 1) triggers SA-X cutscene -> Host enters WAITING_FOR_SA_X_INIT (0x07)
        setup_hangar_omega(sim.machine(0).bus, 0x20, 0, 1200, 0x40, 0, 0x0500);
        setup_hangar_omega(sim.machine(1).bus, 0x07, 0, 1200, 0x40, 0, 0x0480);
        w16(sim.machine(1).bus.iwram_ptr() + 0x0784 + 10, 0x0640); // moved x
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(iw0[0x0140 + 0x24] == 0x07, "hangar: client SA-X trigger brings host to WAITING_FOR_SA_X_INIT");
        CHECK(r16(iw0 + 0x0784 + 10) == 0x0640, "hangar: gSubSpriteData1 xPosition synced to host");

        // 3. Stage 5 vulnerable combat: Seat 1 deals damage and kills Omega cleanly without SP_DESTROYED
        setup_hangar_omega(sim.machine(0).bus, 0x20, 0, 200, 0x00, 0, 0x0500);
        setup_hangar_omega(sim.machine(1).bus, 0x20, 0, 200, 0x00, 0, 0x0480);
        sim.machine(0).bus.iwram_ptr()[0x0b87] = 0x6b;
        sim.machine(1).bus.iwram_ptr()[0x0b87] = 0x6b;
        // Seat 1 drops Omega HP to 0 (killing blow) while gSubSpriteData1.health is still 200
        w16(sim.machine(1).bus.iwram_ptr() + 0x0140 + 0x14, 0);
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(iw0 + 0x0140 + 0x14) == 0, "hangar: client killing blow drops host Omega HP to 0");
        CHECK((iw0[0x0140 + 0x34] & 0x10u) == 0, "hangar: Omega does not get SP_DESTROYED set");
        CHECK(r16(iw0 + 0x0784 + 12) == 200, "hangar: gSubSpriteData1.health preserved > 0 for native death trigger");

        // 4. Boarding PSPRITE_GUNSHIP_END on Seat 1 pulls Seat 0 into ship on the same frame
        for (unsigned s = 0; s < 2; ++s) {
            auto* iw = sim.machine(s).bus.iwram_ptr();
            std::memset(iw + 0x0140, 0, 24 * 56);
            auto* ship = iw + 0x0140 + 0 * 56;
            w16(ship + 0x00, 0x0001);
            w16(ship + 0x02, 0x019f);
            w16(ship + 0x04, 0x0640);
            ship[0x1d] = 0xc4; // PSPRITE_GUNSHIP_END
            ship[0x24] = (s == 1) ? 0x37 : 0x1a; // Seat 1 boarded, Seat 0 still waiting
            iw[0x0b87] = (s == 1) ? 0x6d : 0x6c;
        }
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(iw0[0x0140 + 0x24] == 0x37, "hangar: Seat 1 boarding GunshipEnd boards Seat 0 too");
        CHECK(iw0[0x1244 + 1] == 0x20, "hangar: Seat 0 Samus locked in SPOSE_ON_SAVE_PAD");
        CHECK(iw0[0x0b87] == 0x6d, "hangar: EVENT_ESCAPED_ON_SHIP synced to Seat 0");

        // 5. Global ending/credits sync: Seat 0 in GAME_MODE_ENDING pulls Seat 1 (in-game or paused)
        init_playing_ram(sim.machine(0).bus, 299, 299, 0, 63);
        init_playing_ram(sim.machine(1).bus, 299, 299, 0, 4); // Seat 1 in another room!
        w16(sim.machine(0).bus.iwram_ptr() + 0x0bde, 9); // GAME_MODE_ENDING
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(iw1 + 0x0be0) == 3 && iw1[0x4e58] == 18,
              "ending sync: in-game Seat 1 triggers COLOR_FADING_FINAL_ESCAPE when Seat 0 enters ending");

        // Paused Seat 1 jumps directly to GAME_MODE_ENDING
        w16(sim.machine(1).bus.iwram_ptr() + 0x0bde, 3); // GAME_MODE_MAP_SCREEN (paused)
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(iw1 + 0x0bde) == 9 && iw1[0x0bdc] == 0x80,
              "ending sync: paused Seat 1 jumps straight to GAME_MODE_ENDING");

        // Seat 1 back on Title Screen (mode 0) must NOT be yanked back into ending!
        w16(sim.machine(0).bus.iwram_ptr() + 0x0bde, 11); // GAME_MODE_CREDITS
        w16(sim.machine(1).bus.iwram_ptr() + 0x0bde, 0);  // GAME_MODE_TITLE
        launch->game_rules.run_frame(sim, buttons.data(), 2);
        CHECK(r16(iw1 + 0x0bde) == 0,
              "ending sync: Seat 1 on Title Screen is not yanked back to ending");

        launch->game_rules.session_shutdown();
    }
}

}  // namespace

int main() {
    test_launcher_options();
    test_independent_machines_parity_and_speed();
    test_healthlink_and_deathlink();
    test_instant_pickups_patch_on_rom();
    test_netplay_custom_music_shadow();
    test_omega_hangar_and_ending();
    if (g_failures != 0) {
        std::fprintf(stderr, "mf_coop_features_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("mf_coop_features_test: ALL PASS\n");
    return 0;
}
