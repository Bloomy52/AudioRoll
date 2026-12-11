#include "loudness.hpp"
#include "level.hpp"
#include "pcmdevice.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace {

using audioroll::PlaybackGain;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

bool near(double value, double expected, double tolerance) { return std::abs(value - expected) <= tolerance; }

constexpr unsigned rate = 32000;

std::vector<std::int16_t> tone(double db, double from, double to, double total) {
    std::vector<std::int16_t> pcm(std::size_t(total * rate) * 2, 0);
    const auto amplitude = std::pow(10.0, db / 20) * std::sqrt(2.0) * 32768.0;
    for (auto frame = std::size_t(from * rate); frame < std::min(pcm.size() / 2, std::size_t(to * rate)); ++frame) {
        const auto sample = std::int16_t(std::lround(amplitude * std::sin(2 * 3.14159265358979 * 440.0 * frame / rate)));
        pcm[2 * frame] = pcm[2 * frame + 1] = sample;
    }
    return pcm;
}

bool silenceIsLeftAlone() {
    const auto gain = audioroll::measurePlaybackGain(std::vector<std::int16_t>(rate * 4, 0), rate);
    return check(gain.gainDb == 0, "silence is not boosted") &&
           check(audioroll::measurePlaybackGain({}, rate).gainDb == 0, "an empty sound is not boosted");
}

bool quietMusicIsRaisedToTheTarget() {
    const auto gain = audioroll::measurePlaybackGain(tone(-30, 0, 4, 4), rate);
    return check(near(gain.rmsDb, -30, 0.2), "RMS is measured") &&
           check(near(gain.peakDb, -27, 0.2), "peak is measured") &&
           check(near(gain.gainDb, 10, 0.2), "raised to the target");
}

bool loudMusicIsLoweredToTheTarget() {
    const auto gain = audioroll::measurePlaybackGain(tone(-14, 0, 4, 4), rate);
    return check(near(gain.gainDb, -6, 0.2), "loud music is reduced to the target");
}

bool theBoostIsCapped() {
    const auto gain = audioroll::measurePlaybackGain(tone(-50, 0, 4, 4), rate);
    return check(near(gain.gainDb, audioroll::maxBoostDb, 1e-9), "capped at the maximum boost");
}

bool peaksLimitTheBoost() {
    auto pcm = tone(-34, 0, 4, 4);
    pcm[2 * 1000] = pcm[2 * 1000 + 1] = 20000;
    const auto gain = audioroll::measurePlaybackGain(pcm, rate);
    const auto peak = 20 * std::log10(20000 / 32768.0);
    return check(near(gain.peakDb, peak, 0.05), "the spike is the peak") &&
           check(near(gain.gainDb + gain.peakDb, audioroll::peakCeilingDb, 0.05), "boost stops at the ceiling") &&
           check(gain.gainDb < 14, "the average alone would have asked for more");
}

bool quietPassagesDoNotCountAgainstTheMusic() {
    const auto alone = audioroll::measurePlaybackGain(tone(-30, 0, 4, 4), rate);
    auto padded = tone(-30, 8, 12, 24);
    const auto faint = tone(-48, 16, 24, 24);
    for (std::size_t i = 0; i < padded.size(); ++i) padded[i] = std::int16_t(padded[i] + faint[i]);
    const auto gain = audioroll::measurePlaybackGain(padded, rate);
    return check(near(gain.rmsDb, alone.rmsDb, 0.5), "silence and a faint tail are ignored") &&
           check(near(gain.gainDb, alone.gainDb, 0.5), "so the boost matches");
}

bool aLoudSoundIsNotTurnedDownTwice() {
    using audioroll::playbackLevel;
    return check(playbackLevel(0.3, 0.9) == 0.3 && playbackLevel(0.95, 0.9) == 0.9, "the lower cut wins") &&
           check(playbackLevel(1, 0.9) == 0.9 && playbackLevel(2, 1) == 2, "either applies alone");
}

bool playbackGainScalesWhatIsServed() {
    auto pcm = std::make_shared<std::vector<std::int16_t>>(std::vector<std::int16_t>{1000, -1000, 15000, -15000, 0, 7});
    audioroll::gui::PcmDevice device(pcm, std::nullopt);
    std::int16_t out[6] = {};
    bool ok = check(device.read(reinterpret_cast<char*>(out), 12) == 12 && out[0] == 1000 && out[2] == 15000,
                    "served unchanged by default");
    device.seek(0);
    device.setGain(2.0);
    ok &= check(device.read(reinterpret_cast<char*>(out), 12) == 12, "reads with a gain");
    ok &= check(out[0] == 2000 && out[1] == -2000 && out[2] == 30000 && out[4] == 0 && out[5] == 14,
                "samples are scaled");
    ok &= check(device.guard() == 1, "a gain that fits leaves the guard alone");
    ok &= check((*pcm)[2] == 15000, "the PCM itself is untouched");
    device.seek(0);
    device.setGain(0.5);
    ok &= check(device.read(reinterpret_cast<char*>(out), 12) == 12 && out[0] == 500 && out[3] == -7500,
                "a gain below unity attenuates playback");
    return ok;
}

bool theGuardKeepsAGainFromClipping() {
    auto pcm = std::make_shared<std::vector<std::int16_t>>(std::vector<std::int16_t>{1000, -1000, 20000, -20000, 0, 7,
                                                                                     10000, -10000});
    audioroll::gui::PcmDevice device(pcm, std::nullopt);
    device.setGain(2.0);
    std::int16_t out[8] = {};
    bool ok = check(device.read(reinterpret_cast<char*>(out), 12) == 12, "reads with a gain");
    const auto guard = device.guard();
    ok &= check(guard < 1 && std::abs(guard * 40000 - 0.891 * 32767) < 1, "the guard puts the loud block at -1 dBFS");
    ok &= check(std::abs(out[2] - 29195) <= 1 && std::abs(out[3] + 29195) <= 1 && std::abs(out[0] - 1460) <= 1,
                "loud samples are turned down rather than clipped");
    ok &= check(device.read(reinterpret_cast<char*>(out + 6), 4) == 4 && device.guard() == guard &&
                    std::abs(out[6] - 20000 * guard) <= 1,
                "a quieter block after it stays at the guarded level");
    return ok;
}

bool loopWrapsCorrectly() {
    auto pcm = std::make_shared<std::vector<std::int16_t>>(std::vector<std::int16_t>{1, 1, 2, 2, 3, 3, 4, 4});
    audioroll::gui::PcmDevice device(pcm, audioroll::SampleLoop{1, 3});
    device.setRepeat(true);
    std::int16_t out[12] = {};
    const auto read = device.read(reinterpret_cast<char*>(out), sizeof(out));
    return check(read == sizeof(out), "reads across loop wraps") &&
           check(out[0] == 1 && out[2] == 2 && out[4] == 3 && out[6] == 2 && out[8] == 3 && out[10] == 2,
                 "loop plays frames 0,1,2,1,2,1") &&
           check(near(device.audibleFrame(1), 1.0, 1e-6), "audibleFrame tracks wrapped frame");
}

}

int main() {
    bool ok = true;
    ok &= silenceIsLeftAlone();
    ok &= quietMusicIsRaisedToTheTarget();
    ok &= loudMusicIsLoweredToTheTarget();
    ok &= theBoostIsCapped();
    ok &= peaksLimitTheBoost();
    ok &= quietPassagesDoNotCountAgainstTheMusic();
    ok &= aLoudSoundIsNotTurnedDownTwice();
    ok &= playbackGainScalesWhatIsServed();
    ok &= theGuardKeepsAGainFromClipping();
    ok &= loopWrapsCorrectly();
    std::cout << (ok ? "loudness ok\n" : "loudness FAILED\n");
    return ok ? 0 : 1;
}
