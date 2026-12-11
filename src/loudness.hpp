#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace audioroll {

// How loud a stream or sequence is, and how far playback should raise or lower it. This is for what the player plays:
// exports keep their own levels, turned down only where they would clip (see level.hpp).
struct PlaybackGain {
    double rmsDb = -200;  // Gated loudness, dB below full scale.
    double peakDb = -200; // Highest sample, dB below full scale.
    double gainDb = 0;    // Signed adjustment to playback level.
};

// Playback aims for this loudness, never raises by more than maxBoostDb and keeps the loudest sample under
// peakCeilingDb in the measured PCM.
constexpr double targetRmsDb = -20;
constexpr double maxBoostDb = 18;
constexpr double peakCeilingDb = -1;

// Loudness is the mean power of 400 ms windows (both channels), ignoring windows that are silent or more than 10 dB
// below the rest, so a long quiet intro or tail does not make the music in between look quieter than it is.
PlaybackGain measurePlaybackGain(const std::vector<std::int16_t>& stereo, unsigned rate);

// The gain to play at, from auto volume's (1 when off) and anti-clipping's. A cut by auto volume counts towards
// anti-clipping's, so a loud sound is not turned down twice.
inline double playbackLevel(double autoGain, double clipGain) noexcept {
    return autoGain < 1 ? std::min(autoGain, clipGain) : autoGain * clipGain;
}

}
