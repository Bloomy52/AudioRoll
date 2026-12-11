#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace audioroll {

// Anti-clipping. A sound whose mix reaches full scale is turned down by one constant gain that puts its peak at
// -1 dBFS, so nothing clips and the balance within it stays as mixed: no limiter, no compression, no pumping. A sound
// that stays below full scale keeps its level exactly. Nothing is ever raised.
constexpr double clipCeiling = 0.891; // -1 dBFS, as a fraction of full scale.
constexpr double fullScale16 = 32767;

// The gain for a sound whose largest absolute sample, before any conversion to 16 bits, is `peak`: 1 below full scale.
inline double antiClipGain(double peak) noexcept {
    return peak >= fullScale16 ? clipCeiling * fullScale16 / peak : 1.0;
}

// `value` times `gain`, rounded and saturated to 16 bits. A gain of 1 leaves an in-range value exactly as it is.
inline std::int16_t scaleTo16(double value, double gain) noexcept {
    return static_cast<std::int16_t>(std::clamp(std::lround(value * gain), -32768L, 32767L));
}

// The largest absolute sample of 16-bit PCM.
inline int peak16(const std::vector<std::int16_t>& pcm) noexcept {
    int peak = 0;
    for (const auto sample : pcm) peak = std::max(peak, std::abs(int(sample)));
    return peak;
}

// Turns 16-bit PCM down in place if it touches full scale; returns the gain applied (1 if it did not).
inline double preventClipping(std::vector<std::int16_t>& pcm) noexcept {
    const auto gain = antiClipGain(peak16(pcm));
    if (gain != 1.0) {
        for (auto& sample : pcm) sample = scaleTo16(sample, gain);
    }
    return gain;
}

// A gain in decibels, for reports.
inline double gainDb(double gain) noexcept { return gain > 0 ? 20 * std::log10(gain) : -200; }

}
