#pragma once

#include "audio.hpp"

#include <QString>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace audioroll {

struct AudioTrackInfo {
    unsigned index = 0; // 0-based index among audio streams (`0:a:<index>`).
    unsigned channels = 0;
    unsigned rate = 0;
    std::string codec;
    std::string language;
    std::string title;
    std::string label;
};

struct DecodedAudio {
    unsigned rate = 0;
    unsigned channels = 0;
    std::uint32_t frames = 0;
    std::vector<std::int16_t> pcm; // Interleaved across `channels` channels.
    // WAVE_FORMAT_EXTENSIBLE dwChannelMask: which speaker each channel feeds, in ascending bit order
    // (bit 0 FL, 1 FR, 2 FC, 3 LFE, 4 BL, 5 BR, 6 FLC, 7 FRC, 8 BC, 9 SL, 10 SR, 11 TC, 12..17 top speakers).
    // ffmpeg carries it over from the source stream's channel layout. 0 when the stream declares none.
    std::uint32_t channelMask = 0;
    std::optional<SampleLoop> loop;
    std::string formatSummary;
    unsigned trackIndex = 0;
    std::vector<AudioTrackInfo> tracks;
};

// Locates external ffmpeg / ffprobe executables without linking FFmpeg libraries.
QString findFfmpegExecutable();
QString findFfprobeExecutable();

// Lists the audio streams in an audio or video container using external ffprobe.
std::vector<AudioTrackInfo> probeAudioTracks(const std::filesystem::path& path,
                                             const std::atomic<bool>* cancel = nullptr);

// Decodes audio stream `audioTrack` (`0:a:<audioTrack>`) from any compatible audio or video file to interleaved PCM16.
// Throws audioroll::Error on missing executable, unsupported input, missing audio track, or decode failure.
// Setting `cancel` stops ffmpeg and throws a "cancelled" error.
DecodedAudio decodeAudioWithFfmpeg(const std::filesystem::path& path, unsigned audioTrack = 0,
                                   const std::atomic<bool>* cancel = nullptr);

// Extracts stereo (or duplicated mono) samples for `channelSelection` (1 or 2 channel indices) from `decoded`.
std::vector<std::int16_t> extractStereoChannels(const DecodedAudio& decoded,
                                                const std::vector<unsigned>& channelSelection);

// Parses a streaming or standard PCM16 WAV byte stream produced by `ffmpeg -f wav -c:a pcm_s16le pipe:1`.
DecodedAudio parseFfmpegWavStream(const std::vector<std::uint8_t>& bytes);

}
