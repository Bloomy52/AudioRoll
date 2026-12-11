#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace audioroll {

struct SampleLoop {
    std::uint32_t start = 0;
    std::uint32_t end = 0; // Exclusive frame index.
};

struct AudioInfo {
    unsigned rate = 0;
    unsigned channels = 0;
    std::uint32_t frames = 0;
    std::optional<SampleLoop> loop;
};

}
