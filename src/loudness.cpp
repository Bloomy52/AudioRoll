#include "loudness.hpp"

#include <algorithm>
#include <cmath>

namespace audioroll {

namespace {

constexpr double fullScale = 32768.0;
constexpr double silenceDb = -60;  // A window quieter than this is not music.
constexpr double relativeGateDb = -10;
constexpr double windowSeconds = 0.4;

double toDb(double power) { return power > 0 ? 10 * std::log10(power) : -200; }

}

PlaybackGain measurePlaybackGain(const std::vector<std::int16_t>& stereo, unsigned rate) {
    PlaybackGain result;
    const std::size_t frames = stereo.size() / 2;
    if (!frames || !rate) return result;

    int peak = 0;
    for (const auto sample : stereo) peak = std::max(peak, std::abs(int(sample)));
    result.peakDb = peak > 0 ? 20 * std::log10(peak / fullScale) : -200;

    // Mean power of each window, as a fraction of full-scale power.
    const auto window = std::max<std::size_t>(1, std::size_t(windowSeconds * rate));
    std::vector<double> powers;
    for (std::size_t from = 0; from < frames; from += window) {
        const auto to = std::min(frames, from + window);
        double sum = 0;
        for (auto i = 2 * from; i < 2 * to; ++i) sum += double(stereo[i]) * stereo[i];
        powers.push_back(sum / (double(2 * (to - from)) * fullScale * fullScale));
    }

    const auto average = [&](double floor) {
        double sum = 0;
        std::size_t count = 0;
        for (const auto power : powers) {
            if (power > floor) {
                sum += power;
                ++count;
            }
        }
        return count ? sum / double(count) : 0.0;
    };
    const auto audible = average(std::pow(10.0, silenceDb / 10));
    const auto headroom = peakCeilingDb - result.peakDb;
    if (audible <= 0) {
        // Leave inaudible material alone unless an isolated peak exceeds the ceiling.
        result.gainDb = std::min(0.0, headroom);
        return result;
    }
    const auto music = average(std::max(std::pow(10.0, silenceDb / 10), audible * std::pow(10.0, relativeGateDb / 10)));
    result.rmsDb = toDb(music);

    const auto wanted = targetRmsDb - result.rmsDb;
    result.gainDb = std::min({wanted, headroom, maxBoostDb});
    return result;
}

}
