// mf_audio_decode.cpp - shared OGG Vorbis / MP3 decoding for custom music.
//
// Used by both the launcher preview (mf_music.cpp) and the in-game overlay
// (mf_music_playback.cpp). The whole file is read into memory first through
// std::filesystem, so paths with non-ASCII characters open on Windows too.

#include "mf_audio_decode.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <iterator>

#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"

namespace {

constexpr std::size_t kMaxFileBytes = 512u * 1024u * 1024u;

bool read_stream(std::FILE* f, std::vector<unsigned char>& bytes) {
    bytes.clear();
    unsigned char chunk[64 * 1024];
    std::size_t n;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
        if (bytes.size() + n > kMaxFileBytes) return false;
        bytes.insert(bytes.end(), chunk, chunk + n);
    }
    return !std::ferror(f) && !bytes.empty();
}

// Paths from the launcher and music.ini are UTF-8; try that first so
// non-ASCII folders open on Windows. Anything else (an ANSI command-line
// argument, for example) falls back to plain fopen, as before.
bool read_file(const std::string& path, std::vector<unsigned char>& bytes) {
    try {
#if defined(__cpp_char8_t)
        const std::filesystem::path p(std::u8string(path.begin(), path.end()));
#else
        const std::filesystem::path p = std::filesystem::u8path(path);
#endif
        std::ifstream in(p, std::ios::binary);
        if (in) {
            bytes.assign(std::istreambuf_iterator<char>(in),
                         std::istreambuf_iterator<char>());
            if (!in.bad() && !bytes.empty() && bytes.size() <= kMaxFileBytes)
                return true;
        }
    } catch (...) {
        // Not valid UTF-8: fall through.
    }
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    const bool ok = read_stream(f, bytes);
    std::fclose(f);
    return ok;
}

enum class Format { Unknown, Ogg, Mp3 };

Format sniff(const std::vector<unsigned char>& b, const std::string& path) {
    if (b.size() >= 4 && b[0] == 'O' && b[1] == 'g' && b[2] == 'g' && b[3] == 'S')
        return Format::Ogg;
    if (b.size() >= 3 && b[0] == 'I' && b[1] == 'D' && b[2] == '3')
        return Format::Mp3;
    if (b.size() >= 2 && b[0] == 0xFF && (b[1] & 0xE0) == 0xE0)
        return Format::Mp3;
    // Unrecognised header: trust the extension and let the decoder decide.
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    if (ext == ".mp3") return Format::Mp3;
    if (ext == ".ogg") return Format::Ogg;
    return Format::Unknown;
}

void downmix(const int16_t* pcm, std::size_t frames, int channels,
             std::vector<int16_t>& mono) {
    mono.resize(frames);
    if (channels == 1) {
        std::copy(pcm, pcm + frames, mono.begin());
        return;
    }
    for (std::size_t i = 0; i < frames; ++i) {
        int sum = 0;
        for (int c = 0; c < channels; ++c)
            sum += pcm[i * static_cast<std::size_t>(channels) + c];
        mono[i] = static_cast<int16_t>(sum / channels);
    }
}

bool decode_ogg(const std::vector<unsigned char>& b, std::vector<int16_t>& mono,
                int& rate) {
    int channels = 0;
    short* out = nullptr;
    const int frames = stb_vorbis_decode_memory(
        b.data(), static_cast<int>(b.size()), &channels, &rate, &out);
    const bool ok = frames > 0 && out && channels > 0 && rate > 0;
    if (ok) downmix(out, static_cast<std::size_t>(frames), channels, mono);
    if (out) std::free(out);
    return ok && !mono.empty();
}

bool decode_mp3(const std::vector<unsigned char>& b, std::vector<int16_t>& mono,
                int& rate) {
    drmp3_config config{};
    drmp3_uint64 frames = 0;
    drmp3_int16* out = drmp3_open_memory_and_read_pcm_frames_s16(
        b.data(), b.size(), &config, &frames, nullptr);
    const bool ok = out && frames > 0 && config.channels > 0 &&
                    config.sampleRate > 0;
    if (ok) {
        rate = static_cast<int>(config.sampleRate);
        downmix(out, static_cast<std::size_t>(frames),
                static_cast<int>(config.channels), mono);
    }
    if (out) drmp3_free(out, nullptr);
    return ok && !mono.empty();
}

}  // namespace

bool mf_decode_audio_file(const std::string& path, std::vector<int16_t>& mono,
                          int& rate) {
    mono.clear();
    rate = 0;
    std::vector<unsigned char> bytes;
    if (!read_file(path, bytes)) return false;
    switch (sniff(bytes, path)) {
        case Format::Ogg: return decode_ogg(bytes, mono, rate);
        case Format::Mp3: return decode_mp3(bytes, mono, rate);
        default: return false;
    }
}
