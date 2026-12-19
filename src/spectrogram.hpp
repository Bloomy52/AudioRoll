#pragma once

#include "audio.hpp"
#include "rollhints.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace audioroll {

// What a stream sounds like, one row per instant and one column per piano key (MIDI numbering: 60 is middle C).
// Fast mode measures frequency energy; detailed mode estimates played notes from harmonic spectra and timing.
constexpr int spectrumFirstKey = 24; // C1.
constexpr int spectrumLastKey = 107; // B7.
constexpr int spectrumKeys = spectrumLastKey - spectrumFirstKey + 1;
constexpr double spectrumHop = 0.01; // Seconds between rows.
// A drum hit this strong may widen the roll beyond the notes' octaves; weaker ones only show inside that range.
constexpr std::uint8_t percussionRangeLevel = 96;
constexpr int percussionBands = 3; // Low, middle and high transient/noise activity; not drum instrument labels.

// Aer (acoustic event reconstruction, aer.hpp) follows spectral partials through time and rebuilds the events behind
// them before naming their pitches. BasicPitch runs Spotify's lightweight Basic Pitch model natively via CoreML (macOS).
enum class StreamAnalysis { Fast, Detailed, Aer, BasicPitch };
// How detailed mode turns fitted levels into notes: hand-tuned rules, or (prototype) a two-state hidden Markov model per
// key, decoded over the whole stream, whose per-cell evidence weighs level, pitch evidence and the notes below.
enum class NoteTracker { Rules, Hmm };

// A continuous pitch curve (e.g., vocal vibrato, scoop, slide, or pitch bend) sampled at the roll's row rate.
struct PitchContour {
    std::uint32_t startRow = 0;  // First row index in Spectrogram.
    std::vector<float> pitch;    // Fractional MIDI pitch per row (e.g., 69.35 = A4 + 35 cents).
    std::vector<float> strength; // Confidence/salience per row in [0, 1].
};

struct Spectrogram {
    double hop = spectrumHop;
    std::size_t rows = 0;
    // rows * spectrumKeys, row-major. Level is 0 (silent or buried) to 255 (the loudest the stream gets), spread
    // evenly in decibels; balance is where the sound sits, 0 hard left to 255 hard right.
    std::vector<std::uint8_t> level, balance;
    std::vector<std::uint8_t> percussion; // rows * percussionBands, independent of piano pitch and analysis mode.
    std::vector<std::uint8_t> percussionKey; // Display key per band and row, latched for each impact/tail.
    // Optional continuous pitch ribbons (populated by Basic Pitch from its 1/3-semitone contour head).
    std::vector<PitchContour> contours;
    // Detailed mode only: each cell's level as fitted, before note tracking, and its pitch evidence, kept so the notes
    // can be tracked again under new hints without listening to the stream again.
    std::vector<std::uint8_t> fitted, evidence;
    // Basic Pitch only: the same listening traced as a single sung melody line, made alongside this grid so the
    // two can be switched between at once. Shares this grid's key window.
    // `vocal` suits a typical lead voice; the other two are the same line for lower and higher voices (what counts as
    // accompaniment below the singer differs), see VocalVoice.
    std::shared_ptr<const Spectrogram> vocal, vocalLow, vocalHigh;
    const std::shared_ptr<const Spectrogram>& vocalFor(int voice) const {
        return voice == 0 ? vocalLow : voice == 2 ? vocalHigh : vocal;
    }
    bool sameListening(const Spectrogram& other) const {
        const auto is = [&](const Spectrogram* g) { return g == &other; };
        return is(vocal.get()) || is(vocalLow.get()) || is(vocalHigh.get()) || other.sameListeningAs(*this);
    }
    bool sameListeningAs(const Spectrogram& base) const {
        return base.vocal.get() == this || base.vocalLow.get() == this || base.vocalHigh.get() == this;
    }
    // A window onto the keys that hold the music, padded to whole octaves (C to B) of at least three.
    int firstKey = 36, lastKey = 95;

    bool empty() const { return rows == 0; }
    std::uint8_t levelAt(std::size_t row, int key) const {
        return level[row * spectrumKeys + std::size_t(key - spectrumFirstKey)];
    }
    std::uint8_t balanceAt(std::size_t row, int key) const {
        return balance[row * spectrumKeys + std::size_t(key - spectrumFirstKey)];
    }
    std::uint8_t percussionAt(std::size_t row, int band) const {
        return percussion.empty() ? 0 : percussion[row * percussionBands + std::size_t(band)];
    }
    int percussionKeyAt(std::size_t row, int band) const {
        return percussionKey.empty() ? 48 + band * 24 : percussionKey[row * percussionBands + std::size_t(band)];
    }
};

// Interleaved stereo PCM in; runs on up to 16 workers. Detailed mode fits harmonic templates and tracks notes.
// Returns empty on cancellation; worker failures throw on the caller. With a loop that runs to the end of the audio,
// the rows before the end hear the loop start after it, as playback does when it repeats; without one (or with a loop
// that ends earlier) the analysis is exactly as before. `hints` shape detailed mode's notes (see rollhints.hpp).
Spectrogram analyzeSpectrogram(const std::vector<std::int16_t>& stereo, unsigned rate,
                               const std::atomic<bool>* cancel = nullptr,
                               StreamAnalysis mode = StreamAnalysis::Fast,
                               std::optional<SampleLoop> loop = std::nullopt,
                               const RollHints* hints = nullptr,
                               NoteTracker tracker = NoteTracker::Rules);

// A detailed analysis's notes tracked again under `hints` (which replace any it was made with), from the fitted
// levels it kept: quick, since nothing is listened to again. A fast analysis comes back unchanged. Empty on
// cancellation.
Spectrogram retrackSpectrogram(const Spectrogram& analysed, const RollHints& hints,
                               const std::atomic<bool>* cancel = nullptr,
                               NoteTracker tracker = NoteTracker::Rules);

// How the stream roll paints a pitched cell, here so the roll and the tools that measure it agree on what is drawn.
// A cell fades in over shownFloor +- shownEdge (0..1 of the level range) and is solid above; below, nothing is drawn.
constexpr float shownFloor = 0.5f, shownEdge = 0.04f;
// How far back a pitch is compared with to tell it has just started: 40 ms.
constexpr std::size_t onsetRows = 4;
// The level a pitched cell is painted at: where a pitch has just come in, a little brighter, so a struck note or a drum
// hit pops out of the sustain. `cell` counts from spectrumFirstKey.
inline std::uint8_t shownLevel(const Spectrogram& grid, std::size_t row, int cell) {
    const auto before = row >= onsetRows ? row - onsetRows : 0;
    const int level = grid.level[row * spectrumKeys + std::size_t(cell)];
    const int earlier = grid.level[before * spectrumKeys + std::size_t(cell)];
    const auto rise = level > earlier ? level - earlier : 0;
    return std::uint8_t(level + rise / 2 < 255 ? level + rise / 2 : 255);
}
// Whether the roll draws the cell at all: any opacity counts.
inline bool pitchedDrawn(const Spectrogram& grid, std::size_t row, int cell) {
    return shownLevel(grid, row, cell) / 255.0f > shownFloor - shownEdge;
}

namespace detail {
// The keys the roll should show for a finished grid (firstKey, lastKey). Detailed and acoustic event analyses both
// use detailed's rule: their notes have already passed their own checks.
void chooseRange(Spectrogram& grid, StreamAnalysis mode, const std::atomic<bool>* cancel);
// Detailed mode's note tracking, run on a grid's scaled levels with one pitch-evidence byte per cell; exposed so
// the tests can give it exact levels, which real audio smooths too much to produce on demand.
void trackNotes(Spectrogram& grid, const std::vector<std::uint8_t>& evidence, const std::atomic<bool>* cancel = nullptr,
                const RollHints* hints = nullptr);
// The hidden Markov tracker, on the same inputs (grid.fitted must hold the fitted levels).
void trackNotesHmm(Spectrogram& grid, const std::vector<std::uint8_t>& evidence,
                   const std::atomic<bool>* cancel = nullptr, const RollHints* hints = nullptr);
}

}
