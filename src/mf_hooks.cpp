// mf_hooks.cpp — reviewed native replacements for guest code that cannot be
// statically recompiled at a stable address.
//
// Metroid Fusion's SramCheck() copies SramCheckInternal to an SP-relative
// stack buffer and calls the copy (self-modifying code for SRAM wait-state
// timing). That address moves with the stack, so netplay cannot have a static
// dispatch entry for it. This hook performs the same byte compare directly on
// guest memory and returns the same pointer-or-NULL result.

#include "mf_hooks.h"

#include "mod_function_hooks.h"
#include "runtime_arm_types.h"

#include <cstdint>

extern "C" uint8_t bus_read_u8(uint32_t addr);
extern "C" uint16_t bus_read_u16(uint32_t addr);
extern "C" void bus_write_u16(uint32_t addr, uint16_t value);

namespace {

constexpr uint32_t kWaitCnt = 0x04000204u;
constexpr uint32_t kSramCheck = 0x08004CC4u;

int sram_check_entry(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    uint32_t src = cpu->R[0];
    uint32_t dst = cpu->R[1];
    uint32_t size = cpu->R[2];

    // The original sets SRAM wait states to 8 cycles before the compare.
    const uint16_t wait = bus_read_u16(kWaitCnt);
    bus_write_u16(kWaitCnt, static_cast<uint16_t>((wait & ~3u) | 3u));

    uint32_t result = 0;
    for (uint32_t i = 0; i < size; ++i) {
        if (bus_read_u8(dst + i) != bus_read_u8(src + i)) {
            result = dst + i;
            break;
        }
    }
    cpu->R[0] = result;
    // Return to the caller. The generated entry guard skips the original body.
    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

}  // namespace

void mf_install_hooks() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    gba_mod_register_function_entry_plugin("mf-sram-check", kSramCheck, 1,
                                           &sram_check_entry);
    gba_mod_set_function_hook_enabled("mf-sram-check", 1);
}
