// mf_quit.cpp - stock pause-menu "Sleep" becomes "Quit".
//
// Sleep ends in SWI 3 (Stop) waiting for a keypad IRQ the runtime never
// raises, so the console halts forever. Everything here is a data patch that
// the game reads at run time (jump table, message
// strings, message pointers, the compressed OBJ sheet). No code bytes change.

#include "mf_quit.h"

#include "../gbarecomp/src/gba/sha1.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>
#include <string>

namespace {

struct Range { std::uint32_t offset, size; const char* sha1; };

// Every byte range the replacement depends on or overwrites, hashed from the
// stock USA cartridge (SHA-1 ca33f4348c2c05dd330d37b97e2c5a69531dfe87).
constexpr Range kStockSleep[] = {
    {0x0770B4, 0x1BC,  "714f0d8186ab719d385837ae082282261b255771"}, // PauseScreenCallCurrentHandler
    {0x07B9F0, 0x200,  "a8085f4836564a331909be4efa43f2d09e1931aa"}, // ProcessEasySleepText
    {0x07ED20, 0x184,  "c7cf5ce0bb68b3653bf4f78e9d252f15b8b679d8"}, // EasySleepMenuHandler + pools
    {0x076B10, 0x4,    "06e56d60b9aca8e674df836066c80ad7bc3c3ab4"}, // literal -> OBJ sheet
    {0x56F71C, 0x3530, "14a8093d39fe15172fd1a0aa011862a8d265d14a"}, // pause_screen/obj.gfx.lz
    {0x566492, 0x38,   "e5eee73a2fec7df9927b83b51cfe2bbd9455e95b"}, // SleepButton OAM frames
    {0x5665A2, 0x1C,   "92aede03f6d5195e59a60d345b1dfc86a19b746a"}, // SleepButtonSelected OAM
    {0x567048, 0x38,   "3555909ebb7f1f07fe50df90b62c65c6514ee4de"}, // SleepButton FrameData
    {0x5670B8, 0x28,   "1d33b8819b1297c7330d8acc21c48fc6dbb4e102"}, // Selected FrameData
    {0x79BF68, 0x8,    "18e63a5a1c61390cd30a96140c7777061624a705"}, // OAM table entries
    {0x79CDF4, 0x1C,   "68c321f30e078edbf89e7a12ab0cbb38defdc7b5"}, // message table array
    {0x79C674, 0x8,    "7fd605d68b5211de453bfcc27336476ba9cc6f0f"}, // msg45/46 ptrs, Japanese
    {0x79C79C, 0x8,    "2edf0b2b5fbed240b2826177b62f10e3f72f1bf9"}, //   Hiragana
    {0x79C8C4, 0x8,    "f7543d892b4c0b0bc890902260c4ea4628c44f5a"}, //   English
    {0x79C9EC, 0x8,    "d6fd644a414e8baec388b080fa885f7f2615bd6e"}, //   German
    {0x79CB14, 0x8,    "aab791c004616bf9eb19106c18811af9a7ce6ccb"}, //   French
    {0x79CC3C, 0x8,    "ad2814fa93a7f1d34da8aa747c06a953a29cc08a"}, //   Italian
    {0x79CD64, 0x8,    "91cc3b9ae0d15703c0b2940f72db08da6fe7eb39"}, //   Spanish
    {0x6B5A18, 0x60,   "dcb847176baa96c8b7701f0b4e7db6b019bc9d4b"}, // English msg45
    {0x6B5A78, 0x72,   "55c4a34848c9f1b1524c222e8dddb3c08fe437a6"}, // English msg46
    {0x576234, 0x4A0,  "6f9fd44a1f420a940789828470e4e486eef81b37"}, // glyph widths (read for centring)
    // The code that makes the prompt reachable: the map's L press and the
    // prompt's init/quit. A hack that repurposes L must not get a QUIT label.
    {0x07552C, 0x214,  "52d513cf0375c494186fc4c2d1b62bc8fc604289"}, // PauseScreenMapHandler
    {0x077500, 0x220,  "690b06e8503602201754b4d736235b1d2cd8037a"}, // PauseScreenEasySleepMenuInit
    {0x077720, 0x120,  "b4bfca638083e56301d01f79ad306912e981eba3"}, // PauseScreenEasySleepMenuQuit
};
// The glyph bitmaps (0x682FAC) are read by the game but deliberately not
// gated: a restyled font that keeps the stock widths renders the new text too.

constexpr std::uint32_t kCharWidths = 0x576234;   // sCharacterWidths[1184]
constexpr std::uint32_t kCase3Entry = 0x07ED54;   // jump table slot, case 3
constexpr std::uint32_t kCase3Stock = 0x0807EDFE; // toggles forced blank, -> case 4 = Stop
constexpr std::uint32_t kReturnTrue = 0x0807ED72; // movs r7,#1 -> close the prompt
constexpr std::uint32_t kMsg45 = 0x6B5A18, kMsg45Cap = 0x60;
constexpr std::uint32_t kMsg46 = 0x6B5A78, kMsg46Cap = 0x72;
constexpr std::uint32_t kMessagePointers[] = {
    0x79C674, 0x79C79C, 0x79C8C4, 0x79C9EC, 0x79CB14, 0x79CC3C, 0x79CD64};
constexpr std::uint32_t kObjSheet = 0x56F71C, kObjSheetCap = 0x3530;
constexpr std::uint32_t kObjSheetSize = 0x8000;
constexpr unsigned kButtonTile = 0x37B;
constexpr unsigned kLinePixels = 224;

bool g_active = false;

void put32(std::span<std::uint8_t> rom, std::uint32_t at, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) rom[at + i] = std::uint8_t(v >> (8 * i));
}

std::uint16_t glyph(char c) {
    if (c == ' ') return 0x0040;
    if (c >= 'A' && c <= 'Z') return std::uint16_t(c + 0x40);
    if (c >= 'a' && c <= 'z') return std::uint16_t(c + 0x60);
    if (c == '?') return 0x041F;
    return std::uint16_t(c + 0x20); // . , - '
}

// One centred line: optional 0x80xx spacing, then the characters.
bool append_line(std::span<const std::uint8_t> rom, const char* text,
                 std::vector<std::uint16_t>& out) {
    unsigned width = 0;
    for (const char* c = text; *c; ++c) width += rom[kCharWidths + glyph(*c)];
    if (width > kLinePixels) return false;
    if (const unsigned indent = (kLinePixels - width) / 2)
        out.push_back(std::uint16_t(0x8000u | indent));
    for (const char* c = text; *c; ++c) out.push_back(glyph(*c));
    return true;
}

bool encode_message(std::span<const std::uint8_t> rom, const char* first,
                    const char* second, std::uint32_t capacity,
                    std::vector<std::uint8_t>& bytes) {
    std::vector<std::uint16_t> words;
    if (!append_line(rom, first, words)) return false;
    words.push_back(0xFE00); // new line
    if (!append_line(rom, second, words)) return false;
    words.push_back(0xFF00); // terminator
    if (words.size() * 2 > capacity) return false;
    bytes.assign(capacity, 0);
    for (std::size_t i = 0; i < words.size(); ++i) {
        bytes[2 * i] = std::uint8_t(words[i]);
        bytes[2 * i + 1] = std::uint8_t(words[i] >> 8);
    }
    return true;
}

bool lz77_decompress(const std::uint8_t* in, std::size_t size,
                     std::vector<std::uint8_t>& out) {
    if (size < 4 || in[0] != 0x10) return false;
    const std::size_t want = in[1] | (in[2] << 8) | (in[3] << 16);
    std::size_t at = 4;
    out.clear();
    out.reserve(want);
    while (out.size() < want) {
        if (at >= size) return false;
        const unsigned flags = in[at++];
        for (unsigned bit = 0x80; bit && out.size() < want; bit >>= 1) {
            if (!(flags & bit)) {
                if (at >= size) return false;
                out.push_back(in[at++]);
                continue;
            }
            if (at + 2 > size) return false;
            const unsigned pair = (in[at] << 8) | in[at + 1];
            at += 2;
            const std::size_t distance = (pair & 0xFFF) + 1;
            if (distance > out.size()) return false;
            for (unsigned n = (pair >> 12) + 3; n && out.size() < want; --n)
                out.push_back(out[out.size() - distance]);
        }
    }
    return true;
}

// Optimal-parse LZ77 (BIOS type 0x10). Distance >= 2 keeps it VRAM-safe.
std::vector<std::uint8_t> lz77_compress(const std::vector<std::uint8_t>& in) {
    const int size = int(in.size());
    std::vector<int> length(size, 0), distance(size, 0), prev(size, -1);
    std::vector<int> head(1 << 15, -1);
    for (int i = 0; i + 2 < size; ++i) {
        const unsigned hash =
            ((in[i] << 10) ^ (in[i + 1] << 5) ^ in[i + 2]) & 0x7FFF;
        const int limit = std::min(18, size - i);
        for (int j = head[hash]; j >= 0 && i - j <= 4096; j = prev[j]) {
            if (i - j < 2) continue;
            int n = 0;
            while (n < limit && in[j + n] == in[i + n]) ++n;
            if (n > length[i]) {
                length[i] = n;
                distance[i] = i - j;
                if (n == limit) break;
            }
        }
        prev[i] = head[hash];
        head[hash] = i;
    }
    std::vector<unsigned> cost(size + 1, 0);
    std::vector<int> take(size, 1);
    for (int i = size - 1; i >= 0; --i) {
        cost[i] = cost[i + 1] + 9;
        for (int n = 3; n <= length[i]; ++n)
            if (cost[i + n] + 17 < cost[i]) {
                cost[i] = cost[i + n] + 17;
                take[i] = n;
            }
    }
    std::vector<std::uint8_t> out{0x10, std::uint8_t(size),
                                  std::uint8_t(size >> 8), std::uint8_t(size >> 16)};
    for (int i = 0; i < size;) {
        const std::size_t flags = out.size();
        out.push_back(0);
        for (unsigned bit = 0x80; bit && i < size; bit >>= 1) {
            if (take[i] == 1) {
                out.push_back(in[i++]);
                continue;
            }
            out[flags] |= std::uint8_t(bit);
            const unsigned d = unsigned(distance[i] - 1);
            out.push_back(std::uint8_t(((take[i] - 3) << 4) | (d >> 8)));
            out.push_back(std::uint8_t(d));
            i += take[i];
        }
    }
    return out;
}

// "SLEEP" occupies x 12..31, rows 2..6 of the 40x8 button. Repaint that box
// with the background index and draw "QUIT" in the same 3x5 face (palette
// indices only, so the stock blink/selected palettes keep working).
void paint_button(std::vector<std::uint8_t>& sheet) {
    const auto set = [&](unsigned x, unsigned y, unsigned colour) {
        auto& byte = sheet[(kButtonTile + x / 8) * 32 + y * 4 + (x % 8) / 2];
        byte = (x & 1) ? std::uint8_t((byte & 0x0F) | (colour << 4))
                       : std::uint8_t((byte & 0xF0) | colour);
    };
    for (unsigned y = 2; y <= 6; ++y)
        for (unsigned x = 12; x < 32; ++x) set(x, y, 4);
    static constexpr const char* kGlyphs[4][5] = {
        {"3223", "2442", "2442", "2423", "3222"}, // Q
        {"242", "242", "242", "242", "222"},      // U (STATUS)
        {"222", "424", "424", "424", "222"},      // I
        {"222", "424", "424", "424", "424"},      // T (STATUS)
    };
    unsigned x = 14;
    for (const auto& letter : kGlyphs) {
        const unsigned width = unsigned(std::strlen(letter[0]));
        for (unsigned row = 0; row < 5; ++row)
            for (unsigned column = 0; column < width; ++column)
                set(x + column, 2 + row, unsigned(letter[row][column] - '0'));
        x += width + 1;
    }
}

} // namespace

bool mf_quit_patch_active() { return g_active; }

bool mf_apply_quit_patch(std::uint8_t* image, std::size_t size, bool coop) {
    const std::span<std::uint8_t> rom(image, image ? size : 0);
    g_active = false;
    for (const auto& range : kStockSleep) {
        if (std::size_t(range.offset) + range.size > rom.size() ||
            gba::sha1(rom.data() + range.offset, range.size).hex() != range.sha1) {
            std::fprintf(stderr, "mf_quit: stock Sleep option not present "
                         "(range 0x%06X differs); pause menu left unchanged\n",
                         unsigned(range.offset));
            return false;
        }
    }
    // Build every replacement first so a failure leaves the image untouched.
    std::vector<std::uint8_t> msg45, msg46, sheet;
    const bool text_ok = coop
        ? encode_message(rom, "Quit Game?", "The shared game is saved",
                         kMsg45Cap, msg45) &&
          encode_message(rom, "and the session ends", "for all players.",
                         kMsg46Cap, msg46)
        : encode_message(rom, "Quit Game?", "The game will close.",
                         kMsg45Cap, msg45) &&
          encode_message(rom, "Progress since your last", "save will be lost.",
                         kMsg46Cap, msg46);
    if (!text_ok || !lz77_decompress(rom.data() + kObjSheet, kObjSheetCap, sheet) ||
        sheet.size() != kObjSheetSize) {
        std::fprintf(stderr, "mf_quit: could not build replacement assets\n");
        return false;
    }
    paint_button(sheet);
    const auto packed = lz77_compress(sheet);
    std::vector<std::uint8_t> check;
    if (packed.size() > kObjSheetCap ||
        !lz77_decompress(packed.data(), packed.size(), check) || check != sheet) {
        std::fprintf(stderr, "mf_quit: button sheet does not fit (%zu bytes)\n",
                     packed.size());
        return false;
    }
    if (rom[kCase3Entry] != std::uint8_t(kCase3Stock)) return false;

    put32(rom, kCase3Entry, kReturnTrue);
    std::copy(msg45.begin(), msg45.end(), rom.begin() + kMsg45);
    std::copy(msg46.begin(), msg46.end(), rom.begin() + kMsg46);
    for (const auto pointer : kMessagePointers) {
        put32(rom, pointer, 0x08000000 + kMsg45);
        put32(rom, pointer + 4, 0x08000000 + kMsg46);
    }
    std::fill_n(rom.begin() + kObjSheet, kObjSheetCap, std::uint8_t{0});
    std::copy(packed.begin(), packed.end(), rom.begin() + kObjSheet);
    std::fprintf(stderr, "mf_quit: Sleep replaced with Quit%s (sheet %zu/%u bytes)\n",
                 coop ? " (co-op)" : "", packed.size(), unsigned(kObjSheetCap));
    g_active = true;
    return true;
}

int mf_quit_prompt_stage(const std::uint8_t* iwram) {
    constexpr unsigned kMainMode = 0x0BDE;           // gMainGameMode, 3 = pause
    constexpr unsigned kPauseData = 0x1484;          // PAUSE_SCREEN_DATA
    constexpr unsigned kStage = kPauseData + 0x07;   // subMenuStage
    constexpr unsigned kHandler = kPauseData + 0x28; // 5 = Sleep prompt handler
    if (!g_active || iwram[kMainMode] != 3 || iwram[kMainMode + 1] != 0 ||
        iwram[kHandler] != 5)
        return -1;
    return iwram[kStage];
}

bool mf_quit_requested(const std::uint8_t* iwram, std::uint64_t state_epoch) {
    static int previous = -1;
    static bool confirmed = false;
    static std::uint64_t epoch = 0;
    if (state_epoch != epoch) {
        epoch = state_epoch;
        previous = -1;
        confirmed = false;
    }
    const int stage = mf_quit_prompt_stage(iwram);
    if (mf_quit_edge(previous, stage)) confirmed = true;
    previous = stage;
    // Leave once the prompt has finished its confirm stage, so the "Yes"
    // sound plays instead of being cut off on the press frame.
    return confirmed && stage != 2;
}
