// mf_quit.h - replaces the stock pause-menu Sleep option with Quit.
#pragma once

#include <cstddef>
#include <cstdint>

// Patches the guest-visible ROM image. All-or-nothing: nothing is written
// unless the prompt's code still matches the stock USA cartridge (so MARS
// "Warp" and hacks that change the pause menu are left alone). The messages
// and the button sheet are found through the game's pointers, so hacks that
// move or restyle them are patched too; a restyled button keeps its picture.
// Call only after every identity hash of the image has been computed.
// Patches in place; the image is never resized or moved.
bool mf_apply_quit_patch(std::uint8_t* rom, std::size_t size, bool coop);

// True only when the image now running was patched. The prompt detector must
// be gated on this: MARS drives the same RAM bytes for "Warp to start".
bool mf_quit_patch_active();

// -1 unless this console shows the patched Quit prompt; otherwise the prompt
// stage: 0 cursor on No, 1 cursor on Yes, 2 or more "Yes" confirmed.
int mf_quit_prompt_stage(const std::uint8_t* iwram);

// The only trigger: the live Yes -> confirmed edge across one emulated frame.
// A restored state that is already past the choice therefore never quits.
constexpr bool mf_quit_edge(int before, int after) {
    return before == 1 && after == 2;
}

// Solo runner policy (RunOptions::quit_requested): polled with the live IWRAM;
// true once a confirmed Yes has finished its confirm stage. Resets itself when
// a state is restored.
bool mf_quit_requested(const std::uint8_t* iwram, std::uint64_t state_epoch);
