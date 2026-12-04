// mf_audio_decode.h - decode a custom music/SFX file (OGG Vorbis or MP3).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Decodes `path` to mono 16-bit PCM at the file's own sample rate. The format
// is detected from the file contents (OggS / ID3 / MPEG frame sync), so a
// mislabelled extension still works. Returns false if the file cannot be read
// or is not a supported format.
bool mf_decode_audio_file(const std::string& path, std::vector<int16_t>& mono,
                          int& rate);

