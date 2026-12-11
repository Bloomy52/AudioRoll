// Acoustic event reconstruction on generated audio. These check behaviour that must survive any refitting of its
// networks; how accurate it is on music is measured by tools/stream_roll_score.cpp.

#include "aer.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <random>

namespace {

using audioroll::Spectrogram;
using audioroll::pitchedDrawn;
using audioroll::spectrumFirstKey;
using audioroll::spectrumLastKey;
namespace aer = audioroll::aer;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

struct Tone {
    int key;
    double from, to; // Seconds.
    double left = 1, right = 1;
};

// A plucked, harmonically rich instrument.
std::vector<std::int16_t> play(const std::vector<Tone>& tones, unsigned rate, double seconds) {
    std::vector<double> left(std::size_t(seconds * rate), 0), right(left.size(), 0);
    for (const auto& tone : tones) {
        const auto hz = 440 * std::pow(2.0, (tone.key - 69) / 12.0);
        for (auto i = std::size_t(tone.from * rate); i < std::min(left.size(), std::size_t(tone.to * rate)); ++i) {
            const auto t = double(i) / rate - tone.from;
            const auto envelope = std::min({1.0, t / 0.008, (tone.to - tone.from - t) / 0.03}) * (0.55 + 0.45 * std::exp(-t * 3));
            double wave = 0;
            for (int h = 1; h <= 10 && hz * h < rate * 0.45; ++h) wave += std::sin(6.283185307 * hz * h * t) / std::pow(h, 1.3);
            left[i] += wave * envelope * tone.left * 5000;
            right[i] += wave * envelope * tone.right * 5000;
        }
    }
    std::vector<std::int16_t> pcm;
    for (std::size_t i = 0; i < left.size(); ++i) {
        pcm.push_back(std::int16_t(std::clamp(left[i], -32000.0, 32000.0)));
        pcm.push_back(std::int16_t(std::clamp(right[i], -32000.0, 32000.0)));
    }
    return pcm;
}

// The share of rows in a span where the roll draws a key.
double drawn(const Spectrogram& grid, int key, double from, double to) {
    std::size_t lit = 0, all = 0;
    for (auto row = std::size_t(from / grid.hop); row < std::min(grid.rows, std::size_t(to / grid.hop)); ++row, ++all)
        lit += pitchedDrawn(grid, row, key - spectrumFirstKey);
    return all ? double(lit) / double(all) : 0;
}

// When each bar on a key begins.
std::vector<double> bars(const Spectrogram& grid, int key) {
    std::vector<double> starts;
    bool on = false;
    for (std::size_t row = 0; row < grid.rows; ++row) {
        const bool now = pitchedDrawn(grid, row, key - spectrumFirstKey);
        if (now && !on) starts.push_back(double(row) * grid.hop);
        on = now;
    }
    return starts;
}

bool silenceAndNoise() {
    bool ok = true;
    const unsigned rate = 32000;
    const auto silent = aer::analyze(std::vector<std::int16_t>(rate * 4, 0), rate);
    ok &= check(silent.rows > 0 && silent.level.size() == silent.rows * audioroll::spectrumKeys, "the grid is rows x keys");
    ok &= check(std::all_of(silent.level.begin(), silent.level.end(), [](auto v) { return v == 0; }), "silence draws no note");
    ok &= check(std::all_of(silent.percussion.begin(), silent.percussion.end(), [](auto v) { return v == 0; }),
                "silence draws no drum");
    std::mt19937 random(7);
    std::vector<std::int16_t> noise(rate * 4);
    for (auto& sample : noise) sample = std::int16_t(int(random() % 6000) - 3000);
    const auto hiss = aer::analyze(noise, rate);
    const auto lit = std::count_if(hiss.level.begin(), hiss.level.end(), [](auto v) { return v != 0; });
    ok &= check(double(lit) / double(hiss.level.size()) < 0.01, "steady noise is not a keyboard full of notes");
    return ok;
}

bool loneAndChord(unsigned rate) {
    bool ok = true;
    const auto grid = aer::analyze(play({{60, 0.5, 1.5}, {48, 2.5, 3.5}, {52, 2.5, 3.5}, {55, 2.5, 3.5}}, rate, 4), rate);
    ok &= check(drawn(grid, 60, 0.55, 1.4) > 0.9, "a lone note is drawn on its key");
    for (const int ghost : {72, 79, 84, 48}) ok &= check(drawn(grid, ghost, 0.55, 1.4) < 0.1, "its harmonics are not notes");
    const auto starts = bars(grid, 60);
    ok &= check(!starts.empty() && std::abs(starts.front() - 0.5) <= 0.05, "the bar starts when the note does");
    for (const int key : {48, 52, 55}) ok &= check(drawn(grid, key, 2.6, 3.4) > 0.8, "every note of a chord is drawn");
    ok &= check(drawn(grid, 60, 2.0, 2.4) == 0, "nothing is drawn between notes");
    ok &= check(grid.firstKey % 12 == 0 && grid.lastKey % 12 == 11 && grid.lastKey - grid.firstKey >= 35,
                "the range is whole octaves, at least three");
    return ok;
}

bool repeatedAndStereo() {
    bool ok = true;
    const unsigned rate = 32000;
    std::vector<Tone> tones;
    for (int i = 0; i < 6; ++i) tones.push_back({67, 0.4 + i * 0.25, 0.4 + i * 0.25 + 0.2});
    tones.push_back({57, 2.4, 3.2, 1.0, 0.0});
    const auto grid = aer::analyze(play(tones, rate, 3.6), rate);
    ok &= check(bars(grid, 67).size() == 6, "a note struck six times is six bars");
    const auto row = std::size_t(2.8 / grid.hop);
    ok &= check(pitchedDrawn(grid, row, 57 - spectrumFirstKey) && grid.balanceAt(row, 57) < 40, "a left note reads left");
    return ok;
}

bool drums() {
    bool ok = true;
    const unsigned rate = 32000;
    std::vector<double> mix(rate * 4, 0);
    std::mt19937 random(3);
    double low = 0, previous = 0;
    for (int beat = 0; beat < 6; ++beat) {
        const auto start = std::size_t((0.4 + beat * 0.5) * rate);
        double phase = 0;
        for (std::size_t n = 0; n < rate / 4; ++n) {
            const auto t = double(n) / rate;
            const auto noise = double(random() % 2001) / 1000 - 1;
            if (beat % 2 == 0) { // A kick: a thump falling from 150 to 50 Hz.
                phase += 6.283185307 * (50 + 100 * std::exp(-t * 35)) / rate;
                mix[start + n] += std::sin(phase) * std::exp(-t * 14) * 14000;
            } else { // A hat: bright noise.
                low = noise - previous, previous = noise;
                mix[start + n] += low * std::exp(-t * 50) * 6000;
            }
        }
    }
    std::vector<std::int16_t> pcm;
    for (const auto v : mix) pcm.insert(pcm.end(), 2, std::int16_t(std::clamp(v, -32000.0, 32000.0)));
    const auto grid = aer::analyze(pcm, rate);
    const auto struck = [&](int band, double at) {
        for (auto row = std::size_t((at - 0.05) / grid.hop); row <= std::size_t((at + 0.05) / grid.hop); ++row)
            if (grid.percussionAt(row, band) >= 96) return true;
        return false;
    };
    for (int beat = 0; beat < 6; ++beat) {
        const auto at = 0.4 + beat * 0.5;
        ok &= check(struck(beat % 2 == 0 ? 0 : 2, at), beat % 2 == 0 ? "a kick is a low hit" : "a hat is a high hit");
        ok &= check(!struck(beat % 2 == 0 ? 2 : 0, at), "and not the other");
    }
    return ok;
}

// A note struck just before the loop point and held over it is judged by what playback goes on to play.
bool loopSeam() {
    bool ok = true;
    const unsigned rate = 32000;
    for (const double lead : {0.06, 0.1, 0.2}) {
        // The loop runs from 1 s to the end at 4 s; the note ringing at the loop start is the end's, carried over.
        const auto pcm = play({{67, 4.0 - lead, 4.5}, {67, 1.0, 1.6}, {48, 2.0, 2.8}}, rate, 4);
        const auto frames = std::uint32_t(pcm.size() / 2);
        const auto grid = aer::analyze(pcm, rate, nullptr, audioroll::SampleLoop{rate, frames});
        ok &= check(grid.rows == frames / std::uint32_t(rate / 100) + 1, "the analysis is as long as the audio");
        const auto share = drawn(grid, 67, 4.0 - lead + 0.02, 3.995);
        if (share < 0.8) std::cerr << "struck " << lead << " s before the loop point: drawn " << share << '\n';
        ok &= check(share >= 0.8, "a note held over the loop point is drawn up to it");
    }
    return ok;
}

bool sameAndCancelled() {
    bool ok = true;
    const unsigned rate = 32000;
    const auto pcm = play({{64, 0.2, 1.0}, {40, 0.6, 1.4}}, rate, 1.6);
    const auto a = aer::analyze(pcm, rate), b = aer::analyze(pcm, rate);
    ok &= check(a.level == b.level && a.percussion == b.percussion && a.percussionKey == b.percussionKey,
                "the same audio gives the same roll");
    std::atomic<bool> cancel{true};
    ok &= check(aer::analyze(pcm, rate, &cancel).empty(), "a cancelled analysis is empty");
    ok &= check(aer::analyze({}, rate).empty() && aer::analyze(pcm, 4000).empty(), "nothing to analyse is empty");
    ok &= check(aer::analyze(std::vector<std::int16_t>(64, 100), rate).rows > 0, "a very short sound is analysed");
    const auto looped = aer::analyze(pcm, rate, nullptr, audioroll::SampleLoop{rate / 5, std::uint32_t(pcm.size() / 2)});
    ok &= check(looped.rows == a.rows, "a loop does not change the length");
    return ok;
}

}

int main() {
    bool ok = true;
    ok &= silenceAndNoise();
    for (const auto rate : {32000u, 44100u, 48000u}) ok &= loneAndChord(rate);
    ok &= repeatedAndStereo();
    ok &= drums();
    ok &= loopSeam();
    ok &= sameAndCancelled();
    std::cout << (ok ? "aer ok\n" : "aer failed\n");
    return ok ? 0 : 1;
}
