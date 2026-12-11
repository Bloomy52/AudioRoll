#pragma once

// Acoustic event reconstruction (AER): a stream roll that follows spectral partials through time, groups them into
// acoustic events and only then asks what each event is.
//
//   1. Listen (aer_listen.cpp): peaks of several window lengths, quantized to a lane per semitone with their exact
//      pitch, strength above the local floor and stereo position.
//   2. Reconstruct (aer_events.cpp): peaks linked into partial trajectories; each key's evidence cut into events at its
//      attacks; every event described by how its partials relate (harmonic ratios, shared envelopes, shared attacks,
//      vibrato, stereo position) and by what the keys it could be an overtone of are doing.
//   3. Resolve (aer.cpp): each moment of each event weighed on that description, then weighed again knowing how likely
//      the competing explanations around it are; repeated phrases pool their evidence; bars are drawn per event.
//   4. Percussion (aer_percussion.cpp) is detected on its own.
//
// The result is the same grid the other analyses produce, so the roll, the keyboard and video export need nothing new.

#include "spectrogram.hpp"

#include <cstdint>
#include <vector>

namespace audioroll::aer {

// How bars are read off the likelihoods (aer.cpp, draw). The defaults are what the studio uses; the scorer can pass
// others to choose them.
struct Decoding {
    bool path = false;    // true: the best path through each key's likelihoods, in place of the plain thresholds.
    float bias = 0;       // Added to every moment's log odds: above 0 draws more.
    float begin = 6;      // What starting a bar costs, in log odds...
    float struck = 3;     // ...less this much of it where the key is certainly struck.
    float finish = 3;     // What ending one costs.
    float limit = 4;      // No single moment counts for more than this either way.
    float split = 0.65f;  // A peak of the strike likelihood this high inside a bar begins a new one.
    float keep = 0.2f;    // Threshold decoder: minimum likelihood throughout the bar.
    float start = 0.7f;   // Threshold decoder: minimum peak likelihood in the bar.
    float mean = 0.6f;    // Threshold decoder: minimum mean likelihood in the bar.
    float anchor = 0.3f;  // Minimum strike likelihood for adjusting a bar's start.
    int minimum = 5;      // Threshold decoder: minimum bar length in rows.
    int shortest = 4;     // Rows: bars under this are not drawn.
};

// What the weighing was given and decided, for fitting its weights (tools/aer_train.cpp). Not used by the studio.
struct Trace {
    int stage = 1;           // Which weighing's inputs to keep: 1 or 2 (0: drums only, 3: the verdicts).
    unsigned keepOneIn = 8;  // A reproducible share of the moments, to keep the file small.
    struct Cell {
        std::uint8_t key;    // MIDI numbering.
        std::uint32_t row;
    };
    int width = 0;           // Numbers per cell in `inputs`.
    std::vector<Cell> cells;
    std::vector<float> inputs;
    // Percussion: the same for each candidate drum strike.
    // Stage 3 keeps what was decided instead, for studying misses: rows * spectrumKeys each, past a loop's end cut off.
    std::vector<float> note, strike;
    std::vector<std::uint8_t> candidate; // Whether the cell lay in an event at all.
    const Decoding* decoding = nullptr;  // Not kept: how to decode this once.
    int drumWidth = 0;
    std::vector<std::uint32_t> drumRows;
    std::vector<float> drumInputs;
};

// At most this many threads for analyses started from now on; 0 (the default) for every core, up to sixteen.
void setWorkerLimit(unsigned workers);

// Interleaved stereo PCM in. Returns an empty grid on cancellation; worker failures throw on the caller. A loop that
// runs to the end of the audio is heard to wrap there, as the other analyses do.
Spectrogram analyze(const std::vector<std::int16_t>& stereo, unsigned rate, const std::atomic<bool>* cancel = nullptr,
                    std::optional<SampleLoop> loop = std::nullopt, Trace* trace = nullptr);

}
