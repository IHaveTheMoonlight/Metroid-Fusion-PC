// mf_quit_test - Sleep -> Quit data patch and prompt detector.
//
// Usage: mf_quit_tests <stock USA ROM> [MARS ROM]
#include "mf_quit.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

namespace {

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    std::exit(1); \
} } while (0)

std::vector<std::uint8_t> load(const char* path) {
    std::ifstream in(path, std::ios::binary);
    CHECK(in.good());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::uint32_t read32(const std::vector<std::uint8_t>& rom, std::uint32_t at) {
    return rom[at] | (rom[at + 1] << 8) | (rom[at + 2] << 16) |
           (std::uint32_t(rom[at + 3]) << 24);
}

// Every byte the patch may write: jump-table slot, two messages, seven pointer
// pairs and the OBJ sheet.
bool in_patch_region(std::size_t at) {
    struct Span { std::size_t from, size; };
    static constexpr Span kSpans[] = {
        {0x07ED54, 4}, {0x6B5A18, 0x60}, {0x6B5A78, 0x72}, {0x56F71C, 0x3530},
        {0x79C674, 8}, {0x79C79C, 8}, {0x79C8C4, 8}, {0x79C9EC, 8},
        {0x79CB14, 8}, {0x79CC3C, 8}, {0x79CD64, 8},
    };
    for (const auto& span : kSpans)
        if (at >= span.from && at < span.from + span.size) return true;
    return false;
}

void stock_patch(const std::vector<std::uint8_t>& stock, bool coop) {
    auto rom = stock;
    const auto* data = rom.data();
    CHECK(mf_apply_quit_patch(rom.data(), rom.size(), coop));
    CHECK(mf_quit_patch_active());
    CHECK(rom.data() == data && rom.size() == stock.size()); // in place
    CHECK(read32(rom, 0x07ED54) == 0x0807ED72);              // case 3 closes
    for (std::uint32_t pointer : {0x79C674u, 0x79C79Cu, 0x79C8C4u, 0x79C9ECu,
                                  0x79CB14u, 0x79CC3Cu, 0x79CD64u}) {
        CHECK(read32(rom, pointer) == 0x086B5A18);
        CHECK(read32(rom, pointer + 4) == 0x086B5A78);
    }
    std::size_t changed = 0;
    for (std::size_t i = 0; i < rom.size(); ++i) {
        if (rom[i] == stock[i]) continue;
        CHECK(in_patch_region(i));
        ++changed;
    }
    CHECK(changed > 0);
    // The patched image no longer matches the stock gate: a second
    // application refuses and leaves it untouched.
    const auto once = rom;
    CHECK(!mf_apply_quit_patch(rom.data(), rom.size(), coop));
    CHECK(!mf_quit_patch_active());
    CHECK(rom == once);
}

void write32(std::vector<std::uint8_t>& rom, std::uint32_t at, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) rom[at + i] = std::uint8_t(v >> (8 * i));
}

// A hack that moved the English messages and the OBJ sheet past 8 MiB: the
// patch follows the pointers and writes there.
void relocated(const std::vector<std::uint8_t>& stock) {
    auto rom = stock;
    rom.resize(0x1000000, 0xFF);
    constexpr std::uint32_t kText = 0x900000, kSheet = 0xA00000;
    std::copy_n(stock.begin() + 0x6B5A18, 0x60, rom.begin() + kText);
    std::copy_n(stock.begin() + 0x6B5A78, 0x72, rom.begin() + kText + 0x60);
    write32(rom, 0x79C8C4, 0x08000000 + kText);
    write32(rom, 0x79C8C8, 0x08000000 + kText + 0x60);
    std::copy_n(stock.begin() + 0x56F71C, 0x3530, rom.begin() + kSheet);
    write32(rom, 0x076B10, 0x08000000 + kSheet);
    const auto before = rom;
    CHECK(mf_apply_quit_patch(rom.data(), rom.size(), false));
    for (std::uint32_t pointer : {0x79C674u, 0x79C79Cu, 0x79C8C4u, 0x79C9ECu,
                                  0x79CB14u, 0x79CC3Cu, 0x79CD64u}) {
        CHECK(read32(rom, pointer) == 0x08000000 + kText);
        CHECK(read32(rom, pointer + 4) == 0x08000000 + kText + 0x60);
    }
    CHECK(!std::equal(rom.begin() + kText, rom.begin() + kText + 0x60, before.begin() + kText));
    CHECK(!std::equal(rom.begin() + kSheet, rom.begin() + kSheet + 0x3530, before.begin() + kSheet));
    // The stock locations the hack no longer uses are not touched.
    CHECK(std::equal(rom.begin() + 0x6B5A18, rom.begin() + 0x6B5AEA, before.begin() + 0x6B5A18));
    CHECK(std::equal(rom.begin() + 0x56F71C, rom.begin() + 0x56F71C + 0x3530, before.begin() + 0x56F71C));
}

// A restyled button keeps its picture; the prompt is still patched.
void restyled_button(const std::vector<std::uint8_t>& stock) {
    auto rom = stock;
    // Another tile sheet entirely: a 0x8000-byte all-zero LZ77 stream.
    std::vector<std::uint8_t> blank{0x10, 0x00, 0x80, 0x00, 0x7F, 0x00};
    for (unsigned i = 0; i < 7; ++i) blank.insert(blank.end(), {0xF0, 0x00});
    while (blank.size() < 0x1000) {
        blank.push_back(0xFF);
        for (unsigned i = 0; i < 8; ++i) blank.insert(blank.end(), {0xF0, 0x00});
    }
    std::copy(blank.begin(), blank.end(), rom.begin() + 0x56F71C);
    const auto before = rom;
    CHECK(mf_apply_quit_patch(rom.data(), rom.size(), false));
    CHECK(mf_quit_patch_active());
    CHECK(std::equal(rom.begin() + 0x56F71C, rom.begin() + 0x56F71C + 0x3530, before.begin() + 0x56F71C));
    CHECK(read32(rom, 0x07ED54) == 0x0807ED72);
}

void untouched(std::vector<std::uint8_t> rom) {
    const auto before = rom;
    CHECK(!mf_apply_quit_patch(rom.data(), rom.size(), false));
    CHECK(!mf_quit_patch_active());
    CHECK(rom == before);
}

void prompt_detector(const std::vector<std::uint8_t>& stock) {
    std::vector<std::uint8_t> iwram(0x8000, 0);
    const auto set = [&](int mode, int handler, int stage) {
        iwram[0x0BDE] = std::uint8_t(mode);
        iwram[0x0BDF] = 0;
        iwram[0x1484 + 0x28] = std::uint8_t(handler);
        iwram[0x1484 + 0x07] = std::uint8_t(stage);
    };
    // Inactive (unpatched image): the detector never reports a prompt, so a
    // MARS "Warp" confirmation driving the same bytes cannot quit.
    auto mars_like = stock;
    mars_like[0x07ED20] ^= 1;
    CHECK(!mf_apply_quit_patch(mars_like.data(), mars_like.size(), false));
    set(3, 5, 1);
    CHECK(mf_quit_prompt_stage(iwram.data()) == -1);
    CHECK(!mf_quit_requested(iwram.data(), 1));
    set(3, 5, 2);
    CHECK(!mf_quit_requested(iwram.data(), 1));

    auto rom = stock;
    CHECK(mf_apply_quit_patch(rom.data(), rom.size(), false));
    set(1, 5, 1);
    CHECK(mf_quit_prompt_stage(iwram.data()) == -1); // not on the pause screen
    set(3, 4, 1);
    CHECK(mf_quit_prompt_stage(iwram.data()) == -1); // another pause handler
    set(3, 5, 1);
    CHECK(mf_quit_prompt_stage(iwram.data()) == 1);

    std::uint64_t epoch = 7;
    // No, then B: nothing.
    set(3, 5, 0); CHECK(!mf_quit_requested(iwram.data(), epoch));
    set(3, 0, 0); CHECK(!mf_quit_requested(iwram.data(), epoch));
    // Yes: stays open through the confirm stage, then quits.
    set(3, 5, 1); CHECK(!mf_quit_requested(iwram.data(), epoch));
    set(3, 5, 2); CHECK(!mf_quit_requested(iwram.data(), epoch));
    CHECK(!mf_quit_requested(iwram.data(), epoch));
    set(3, 0, 0); CHECK(mf_quit_requested(iwram.data(), epoch));

    // A restored state that is already past the choice never quits.
    ++epoch;
    set(3, 5, 2); CHECK(!mf_quit_requested(iwram.data(), epoch));
    set(3, 0, 0); CHECK(!mf_quit_requested(iwram.data(), epoch));
    // A restore between Yes and the confirm stage forgets the Yes.
    ++epoch;
    set(3, 5, 1); CHECK(!mf_quit_requested(iwram.data(), epoch));
    set(3, 5, 2); CHECK(!mf_quit_requested(iwram.data(), epoch));
    ++epoch;
    set(3, 0, 0); CHECK(!mf_quit_requested(iwram.data(), epoch));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: mf_quit_tests <stock USA ROM> [MARS ROM]\n");
        return 2;
    }
    const auto stock = load(argv[1]);
    stock_patch(stock, false);
    stock_patch(stock, true);

    auto debug = stock; // one-byte Debug variant keeps the stock pause menu
    debug[0x76A2E] = 0xA3;
    CHECK(mf_apply_quit_patch(debug.data(), debug.size(), false));

    auto padded = stock; // appended padding does not matter
    padded.push_back(0xFF);
    CHECK(mf_apply_quit_patch(padded.data(), padded.size(), false));

    untouched(std::vector<std::uint8_t>(stock.begin(), stock.begin() + 0x400000));
    auto map_changed = stock; // a change to the prompt's code refuses
    map_changed[0x07560C] ^= 1;
    untouched(map_changed);

    auto reworded = stock; // a hack's own Sleep text is replaced
    reworded[0x6B5A20] ^= 1;
    CHECK(mf_apply_quit_patch(reworded.data(), reworded.size(), false));

    relocated(stock);
    restyled_button(stock);
    if (argc > 2) untouched(load(argv[2])); // MARS: "Warp" stays

    prompt_detector(stock);
    std::puts("mf_quit_tests PASS");
    return 0;
}
