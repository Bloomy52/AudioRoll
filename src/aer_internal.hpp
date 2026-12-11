#pragma once

// What the stages of acoustic event reconstruction hand each other.

#include "aer.hpp"
#include "analysis_dsp.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace audioroll::aer {

// One lane per semitone from C1, up past the keyboard: the upper lanes only ever serve as other notes' partials.
constexpr int lanes = 104;
constexpr int percussionBins = 24; // Logarithmic bands the percussion detector listens in.
constexpr float absent = 0.0f;     // A level of nothing at all.

// Runs work(index) for every index below `count`, spread over the cores; false when cancelled. Throws when a worker
// did.
bool parallelFor(std::size_t count, std::size_t chunk, const std::atomic<bool>* cancel,
                 const std::function<void(std::size_t)>& work);

// The maps below hold a byte per cell: a stream's worth of floats was most of the analysis's memory, and no decision
// here turns on less than the steps they keep.

// Levels, in 0.4 dB steps from 102 dB below full scale. Read back scaled to the stream: 1 is its loud end, 0 is 60 dB
// below that or nothing at all.
struct LevelMap {
    std::vector<std::uint8_t> v;
    std::array<float, 256> scaled{}; // What each byte reads as, once the stream's loud end is known (scaleTo).

    float operator[](std::size_t i) const { return scaled[v[i]]; }
    static std::uint8_t pack(float db) {
        return db <= -101.8f ? std::uint8_t(0) : std::uint8_t(std::clamp(std::lround((db + 102) / 0.4f), 1L, 255L));
    }
    static float db(std::uint8_t byte) { return byte ? float(byte) * 0.4f - 102 : -120.0f; }
    void scaleTo(float top) {
        scaled[0] = absent;
        for (int b = 1; b < 256; ++b) scaled[std::size_t(b)] = std::clamp((db(std::uint8_t(b)) - top + 60) / 60, 0.0f, 1.2f);
    }
};

// Values from 0 to `most`, in 255 steps.
struct UnitMap {
    std::vector<std::uint8_t> v;
    float most = 1;

    float operator[](std::size_t i) const { return float(v[i]) * (most / 255); }
    std::uint8_t pack(float value) const { return std::uint8_t(std::lround(std::clamp(value / most, 0.0f, 1.0f) * 255)); }
    void set(std::size_t i, float value) { v[i] = pack(value); }
};

// Values from -0.5 to 0.5: where in its lane a peak is.
struct OffsetMap {
    std::vector<std::int8_t> v;

    float operator[](std::size_t i) const { return float(v[i]) * (0.5f / 127); }
    void set(std::size_t i, float value) { v[i] = std::int8_t(std::lround(std::clamp(value, -0.5f, 0.5f) * 254)); }
};

// Everything heard, row by row.
struct Heard {
    std::size_t rows = 0;
    double hop = spectrumHop;
    LevelMap peak;      // rows * lanes: the strongest spectral peak in the lane.
    LevelMap energy;    // The most the long window holds in the lane, peak or not.
    LevelMap quick;     // The same through a short window, which says when.
    LevelMap quickPeak; // The short window's peaks: coarse in pitch, but a brief note keeps its height.
    UnitMap quickSnr{{}, 2};
    UnitMap snr{{}, 2}; // How far the lane stands above its surroundings, 1 = 30 dB.
    OffsetMap cents;    // Where in the lane the peak is, -0.5..0.5 semitones.
    UnitMap pan;        // 0 hard left .. 1 hard right.
    std::vector<float> loudness; // rows: the whole signal's level.
    LevelMap percussion;         // rows * percussionBins: short-window level per band.

    std::size_t at(std::size_t row, int lane) const { return row * lanes + std::size_t(lane); }
    // A map's value, or nothing outside the lanes and rows there are.
    template <class Map> float read(const Map& map, std::ptrdiff_t row, int lane) const {
        if (lane < 0 || lane >= lanes || row < 0 || row >= std::ptrdiff_t(rows)) return absent;
        return map[std::size_t(row) * lanes + std::size_t(lane)];
    }
};

// A stream that loops to its end is heard this many rows past it, round into the loop, since later stages look ahead:
// a note struck just before the loop point is judged by what playback goes on to play. The grid is cut back afterwards.
constexpr std::size_t pastLoopEnd = 120;

// The rows of the audio itself (heard.rows may be longer, see pastLoopEnd). False when cancelled.
bool listen(const std::vector<std::int16_t>& stereo, unsigned rate, std::optional<SampleLoop> loop,
            const std::atomic<bool>* cancel, Heard& heard, std::size_t& rows);

// A spectral partial followed from row to row.
struct Trajectory {
    std::uint32_t first = 0, last = 0; // Rows, inclusive.
    float glide = 0;                   // Semitones per second over its first 200 ms: a falling drum, a swoop.
    float wobble = 0;                  // Semitones of vibrato about its own slow movement.
};

// A stretch of one key's evidence between two attacks: the candidate for a note.
struct Event {
    std::uint32_t first = 0, end = 0; // Rows; `end` is one past.
};

constexpr int eventFeatures = 34;

struct Reconstruction {
    std::vector<Trajectory> trajectories;
    std::vector<std::int32_t> trajectoryAt; // rows * lanes: which trajectory, or -1.
    UnitMap attack{{}, 1.2f};               // rows * spectrumKeys: how sharply the key's partials rise here.
    std::vector<std::vector<Event>> events; // Per key.
    std::vector<std::vector<float>> described; // Per key, eventFeatures numbers per event.
    std::vector<std::int32_t> eventAt;      // rows * spectrumKeys: which of the key's events, or -1.
    std::vector<float> rowPeak, rowCount;   // rows: the loudest key's peak, and how many keys have one.
};

bool reconstruct(const Heard& heard, const std::atomic<bool>* cancel, Reconstruction& out);

constexpr int cellFeatures = 112 + eventFeatures;
// One moment of one key's event, described for the first weighing. Writes cellFeatures numbers.
void describeCell(const Heard& heard, const Reconstruction& found, std::size_t row, int key, float* out);

// Settles doubtful verdicts (rows * spectrumKeys) from the stream's repeats of the same phrase. False when cancelled.
bool poolRepeats(const Heard& heard, const std::atomic<bool>* cancel, UnitMap& note, UnitMap& strike);

// Drum strikes found on their own, drawn into the grid's percussion lanes. False when cancelled.
bool percussion(const Heard& heard, const Reconstruction& found, const std::atomic<bool>* cancel, Spectrogram& grid,
                Trace* trace);

}
