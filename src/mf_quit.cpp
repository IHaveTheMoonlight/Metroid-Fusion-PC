// mf_quit.cpp - stock pause-menu "Sleep" becomes "Quit".
//
// Sleep ends in SWI 3 (Stop) waiting for a keypad IRQ the runtime never
// raises, so the console halts forever. Everything here is a data patch that
// the game reads at run time (jump table, message
// strings, message pointers, the compressed OBJ sheet). No code bytes change.
// Hacks of the USA game that keep the stock pause menu get it too: the
// messages and the sheet are found through the game's own pointers.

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

// The code and tables the prompt runs through, hashed from the stock USA
// cartridge (SHA-1 ca33f4348c2c05dd330d37b97e2c5a69531dfe87). Hacks of the USA
// game that keep the stock pause menu leave these alone even when they move
// or restyle its data; MARS "Warp" changes them and is left alone.
constexpr Range kStockSleep[] = {
    {0x0770B4, 0x1BC,  "714f0d8186ab719d385837ae082282261b255771"}, // PauseScreenCallCurrentHandler
    {0x07B9F0, 0x200,  "a8085f4836564a331909be4efa43f2d09e1931aa"}, // ProcessEasySleepText
    {0x07ED20, 0x184,  "c7cf5ce0bb68b3653bf4f78e9d252f15b8b679d8"}, // EasySleepMenuHandler + pools
    {0x566492, 0x38,   "e5eee73a2fec7df9927b83b51cfe2bbd9455e95b"}, // SleepButton OAM frames
    {0x5665A2, 0x1C,   "92aede03f6d5195e59a60d345b1dfc86a19b746a"}, // SleepButtonSelected OAM
    {0x567048, 0x38,   "3555909ebb7f1f07fe50df90b62c65c6514ee4de"}, // SleepButton FrameData
    {0x5670B8, 0x28,   "1d33b8819b1297c7330d8acc21c48fc6dbb4e102"}, // Selected FrameData
    {0x79BF68, 0x8,    "18e63a5a1c61390cd30a96140c7777061624a705"}, // OAM table entries
    {0x79CDF4, 0x1C,   "68c321f30e078edbf89e7a12ab0cbb38defdc7b5"}, // message table array
    // The code that makes the prompt reachable: the map's L press and the
    // prompt's init/quit. A hack that repurposes L must not get a QUIT label.
    {0x07552C, 0x214,  "52d513cf0375c494186fc4c2d1b62bc8fc604289"}, // PauseScreenMapHandler
    {0x077500, 0x220,  "690b06e8503602201754b4d736235b1d2cd8037a"}, // PauseScreenEasySleepMenuInit
    {0x077720, 0x120,  "b4bfca638083e56301d01f79ad306912e981eba3"}, // PauseScreenEasySleepMenuQuit
};
// The data is followed rather than hashed: the message pointers, the OBJ
// sheet literal and the glyph widths. The glyph bitmaps (0x682FAC) are read
// by the game but not checked: a restyled font renders the new text too.

constexpr std::uint32_t kRomBase = 0x08000000;
constexpr std::uint32_t kCharWidths = 0x576234;   // sCharacterWidths[1184]
constexpr std::uint32_t kCase3Entry = 0x07ED54;   // jump table slot, case 3
constexpr std::uint32_t kCase3Stock = 0x0807EDFE; // toggles forced blank, -> case 4 = Stop
constexpr std::uint32_t kReturnTrue = 0x0807ED72; // movs r7,#1 -> close the prompt
constexpr std::uint32_t kMessageTables = 0x79CDF4; // one table per language
constexpr unsigned kLanguages = 7;                 // Japanese, Hiragana, English, ...
constexpr unsigned kEnglish = 2;
constexpr unsigned kSleepMessage = 45;             // 45 and 46 are the prompt
constexpr std::uint32_t kObjSheetLiteral = 0x076B10; // -> pause_screen/obj.gfx.lz
constexpr std::uint32_t kObjSheetSize = 0x8000;
constexpr unsigned kButtonTile = 0x37B;            // the 40x8 SLEEP button
constexpr unsigned kButtonTiles = 5;
constexpr const char* kStockButtonSha1 = "66b7b306bd00382045bada3db3ae77661a5d12d2";
constexpr unsigned kLinePixels = 224;

bool g_active = false;

std::uint32_t get32(std::span<const std::uint8_t> rom, std::size_t at) {
    return rom[at] | (rom[at + 1] << 8) | (rom[at + 2] << 16) |
           (std::uint32_t(rom[at + 3]) << 24);
}

void put32(std::span<std::uint8_t> rom, std::uint32_t at, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) rom[at + i] = std::uint8_t(v >> (8 * i));
}

// The image offset a ROM pointer names, if `need` bytes fit there.
bool rom_offset(std::span<const std::uint8_t> rom, std::uint32_t pointer,
                std::size_t need, std::size_t* offset) {
    if (pointer < kRomBase || pointer - kRomBase + need > rom.size()) return false;
    *offset = pointer - kRomBase;
    return true;
}

// Bytes from a message's start through its 0xFF00 terminator; 0 if none.
std::size_t message_bytes(std::span<const std::uint8_t> rom, std::size_t at) {
    if (at & 1) return 0;
    for (std::size_t n = 0; n < 0x400 && at + n + 2 <= rom.size(); n += 2)
        if (rom[at + n] == 0x00 && rom[at + n + 1] == 0xFF) return n + 2;
    return 0;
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
    for (const char* c = text; *c; ++c) {
        const unsigned w = rom[kCharWidths + glyph(*c)];
        if (w == 0 || w > 16) return false; // not a width table
        width += w;
    }
    if (width > kLinePixels) return false;
    if (const unsigned indent = (kLinePixels - width) / 2)
        out.push_back(std::uint16_t(0x8000u | indent));
    for (const char* c = text; *c; ++c) out.push_back(glyph(*c));
    return true;
}

bool encode_message(std::span<const std::uint8_t> rom, const char* first,
                    const char* second, std::size_t capacity,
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

// `used` (optional) receives the length of the compressed stream.
bool lz77_decompress(const std::uint8_t* in, std::size_t size,
                     std::vector<std::uint8_t>& out, std::size_t* used = nullptr) {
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
    if (used) *used = at;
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
    const auto refuse = [](const char* why, std::size_t at) {
        std::fprintf(stderr, "mf_quit: %s (0x%06X); pause menu left unchanged\n",
                     why, unsigned(at));
        return false;
    };
    for (const auto& range : kStockSleep) {
        if (std::size_t(range.offset) + range.size > rom.size() ||
            gba::sha1(rom.data() + range.offset, range.size).hex() != range.sha1)
            return refuse("stock Sleep option not present: range differs", range.offset);
    }
    if (rom.size() < kCharWidths + 0x4A0) return refuse("no glyph widths", kCharWidths);

    // Each language's pointers to the two prompt messages.
    std::size_t slots[kLanguages] = {};
    for (unsigned language = 0; language < kLanguages; ++language) {
        std::size_t table = 0, text = 0;
        const std::size_t entry = kMessageTables + 4 * language;
        if (!rom_offset(rom, get32(rom, entry), 4 * (kSleepMessage + 2), &table))
            return refuse("message table outside the ROM", entry);
        slots[language] = table + 4 * kSleepMessage;
        for (unsigned i = 0; i < 2; ++i)
            if (!rom_offset(rom, get32(rom, slots[language] + 4 * i), 2, &text) ||
                !message_bytes(rom, text))
                return refuse("Sleep message not found", slots[language] + 4 * i);
    }
    // The new text goes where the English messages are; every language then
    // points at it.
    std::size_t text_at[2] = {}, text_cap[2] = {};
    for (unsigned i = 0; i < 2; ++i) {
        rom_offset(rom, get32(rom, slots[kEnglish] + 4 * i), 2, &text_at[i]);
        text_cap[i] = message_bytes(rom, text_at[i]);
    }

    // Build every replacement first so a failure leaves the image untouched.
    std::vector<std::uint8_t> msg45, msg46, sheet;
    const bool text_ok = coop
        ? encode_message(rom, "Quit Game?", "The shared game is saved",
                         text_cap[0], msg45) &&
          encode_message(rom, "and the session ends", "for all players.",
                         text_cap[1], msg46)
        : encode_message(rom, "Quit Game?", "The game will close.",
                         text_cap[0], msg45) &&
          encode_message(rom, "Progress since your last", "save will be lost.",
                         text_cap[1], msg46);
    if (!text_ok) return refuse("Quit text does not fit the Sleep messages", text_at[0]);

    // The SLEEP button is relabelled only while it is the stock picture and
    // the recompressed sheet fits where the old one was. Otherwise the button
    // keeps its picture and the prompt still quits.
    std::size_t sheet_at = 0, sheet_used = 0;
    std::vector<std::uint8_t> packed;
    const char* button = "relabelled";
    if (!rom_offset(rom, get32(rom, kObjSheetLiteral), 4, &sheet_at) ||
        !lz77_decompress(rom.data() + sheet_at, rom.size() - sheet_at, sheet, &sheet_used) ||
        sheet.size() != kObjSheetSize) {
        button = "kept (pause sheet not found)";
    } else if (gba::sha1(sheet.data() + kButtonTile * 32, kButtonTiles * 32).hex() !=
               kStockButtonSha1) {
        button = "kept (restyled by this ROM)";
    } else {
        paint_button(sheet);
        packed = lz77_compress(sheet);
        std::vector<std::uint8_t> check;
        if (packed.size() > sheet_used ||
            !lz77_decompress(packed.data(), packed.size(), check) || check != sheet) {
            button = "kept (sheet does not fit)";
            packed.clear();
        }
    }
    if (rom[kCase3Entry] != std::uint8_t(kCase3Stock)) return false;

    put32(rom, kCase3Entry, kReturnTrue);
    std::copy(msg45.begin(), msg45.end(), rom.begin() + text_at[0]);
    std::copy(msg46.begin(), msg46.end(), rom.begin() + text_at[1]);
    for (const std::size_t slot : slots) {
        put32(rom, std::uint32_t(slot), kRomBase + std::uint32_t(text_at[0]));
        put32(rom, std::uint32_t(slot + 4), kRomBase + std::uint32_t(text_at[1]));
    }
    if (!packed.empty()) {
        std::fill_n(rom.begin() + sheet_at, sheet_used, std::uint8_t{0});
        std::copy(packed.begin(), packed.end(), rom.begin() + sheet_at);
    }
    std::fprintf(stderr, "mf_quit: Sleep replaced with Quit%s; button %s\n",
                 coop ? " (co-op)" : "", button);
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
