#pragma once

#include "audio.hpp"
#include "error.hpp"

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <vector>

namespace audioroll {

// Encode interleaved PCM16 as a canonical WAV. The half-open loop is stored as an inclusive `smpl` loop.
std::vector<std::uint8_t> encodePcmWav(unsigned rate, unsigned channels, const std::vector<std::int16_t>& pcm,
                                       const std::optional<SampleLoop>& loop);

struct PcmWav {
    unsigned rate = 0, channels = 0;
    std::vector<std::int16_t> pcm; // Interleaved.
    std::optional<SampleLoop> loop;
};

// Read a PCM16 WAV (including optional `smpl` loop chunk). Throws Error("invalid_wav") for anything else.
PcmWav decodePcmWav(const std::vector<std::uint8_t>& bytes);

// Decode from the start of a seekable stream, checking its file size before allocating PCM.
PcmWav decodePcmWav(std::istream& input, std::size_t maxBytes);

// Inspect a WAV file for a `smpl` loop chunk without reading all sample data; returns nullopt if absent or not WAV.
// A loop end past the audio is clamped to it (see fitLoop).
std::optional<SampleLoop> readWavLoop(const std::filesystem::path& path, std::uint32_t totalFrames);

// Inspect an AIFF or AIFF-C file for an `INST` sustain (else release) loop whose `MARK` markers give its frames;
// returns nullopt if absent or not AIFF.
std::optional<SampleLoop> readAiffLoop(const std::filesystem::path& path, std::uint32_t totalFrames);

}
