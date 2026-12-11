#pragma once

#include "audio.hpp"

#include <QString>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace audioroll {

struct DecodedAudio {
    unsigned rate = 0;
    unsigned channels = 0;
    std::uint32_t frames = 0;
    std::vector<std::int16_t> pcm; // Interleaved across `channels` channels.
    std::optional<SampleLoop> loop;
    std::string formatSummary;
};

// Locates external ffmpeg / ffprobe executables without linking FFmpeg libraries.
QString findFfmpegExecutable();
QString findFfprobeExecutable();

// Decodes the primary audio stream of any compatible file to interleaved PCM16 using external ffmpeg.
// Throws audioroll::Error on missing executable, unsupported input, or decode failure.
DecodedAudio decodeAudioWithFfmpeg(const std::filesystem::path& path);

// Extracts stereo (or duplicated mono) samples for `channelSelection` (1 or 2 channel indices) from `decoded`.
std::vector<std::int16_t> extractStereoChannels(const DecodedAudio& decoded,
                                                const std::vector<unsigned>& channelSelection);

// Parses a streaming or standard PCM16 WAV byte stream produced by `ffmpeg -f wav -c:a pcm_s16le pipe:1`.
DecodedAudio parseFfmpegWavStream(const std::vector<std::uint8_t>& bytes);

}
