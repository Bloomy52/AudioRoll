#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace audioroll {

struct SampleLoop {
    std::uint32_t start = 0;
    std::uint32_t end = 0; // Exclusive frame index.
};

// A loop read from a file, made to fit audio `totalFrames` long. Loop metadata often overshoots the audio by a frame
// or more (an exclusive end written where an inclusive one belongs, or encoder padding trimmed on decode), and such a
// loop still wraps at the end of the audio, so the end is clamped to it. Nullopt when nothing of the loop is left.
inline std::optional<SampleLoop> fitLoop(std::uint64_t start, std::uint64_t end, std::uint32_t totalFrames) {
    end = std::min<std::uint64_t>(end, totalFrames);
    if (start >= end) return std::nullopt;
    return SampleLoop{static_cast<std::uint32_t>(start), static_cast<std::uint32_t>(end)};
}

struct AudioInfo {
    unsigned rate = 0;
    unsigned channels = 0;
    std::uint32_t frames = 0;
    std::optional<SampleLoop> loop;
};

}
