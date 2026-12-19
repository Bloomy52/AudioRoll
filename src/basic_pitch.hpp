#pragma once

// Basic Pitch (Spotify ICASSP 2022) polyphonic note transcription running natively on macOS CoreML.
// Model weights (src/models/basic_pitch/nmp.mlpackage) are licensed under Apache-2.0; see src/models/basic_pitch/LICENSE.

#include "spectrogram.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace audioroll::basic_pitch {

constexpr unsigned sampleRate = 22050;
constexpr std::size_t windowSamples = 43844;     // AUDIO_SAMPLE_RATE * 2 - FFT_HOP
constexpr std::size_t fftHop = 256;
constexpr std::size_t annotationsFps = sampleRate / fftHop; // 86
constexpr std::size_t windowFrames = annotationsFps * 2;    // 172
constexpr std::size_t overlappingFrames = 30;
constexpr std::size_t overlapSamples = overlappingFrames * fftHop; // 7680
constexpr std::size_t hopSamples = windowSamples - overlapSamples; // 36164
constexpr std::size_t freqBins = 88;             // MIDI 21 (A0) .. 108 (C8)
constexpr std::size_t contourBins = freqBins * 3; // 264 (3 bins per semitone)
constexpr int midiOffset = 21;

struct RawWindow {
    std::vector<float> note;    // windowFrames * freqBins
    std::vector<float> onset;   // windowFrames * freqBins
    std::vector<float> contour; // windowFrames * contourBins
};

struct NoteEvent {
    std::size_t startFrame = 0;
    std::size_t endFrame = 0;
    int midiPitch = 60;
    float amplitude = 0;
};

struct DecodeOptions {
    float onsetThreshold = 0.35f;
    float frameThreshold = 0.2f;
    int minNoteLength = 5; // Basic Pitch frames (~58 ms)
    int energyTolerance = 11;
    bool inferOnsets = true;
    bool melodiaTrick = true;
};

// True when the CoreML runtime and compiled nmp.mlmodelc bundle are available on this platform.
bool available();

// Interleaved stereo PCM in. Runs on CoreML with no external runtime dependencies.
// Returns an empty grid on cancellation or when the model is unavailable.
// The grid also carries `vocal`: the same listening traced as one melody line (a singing voice), which merges vibrato
// and consonant dropouts into whole notes and drops harmonic ghosts, as dense polyphonic music would not want.
Spectrogram analyze(const std::vector<std::int16_t>& stereo, unsigned rate,
                    const std::atomic<bool>* cancel = nullptr,
                    std::optional<SampleLoop> loop = std::nullopt);

namespace detail {

// Platform runner implemented in basic_pitch_coreml.mm (macOS) or basic_pitch_stub.cpp (other platforms).
bool runWindow(const float* input43844, RawWindow& out);

// Anti-aliased downmix + resample from interleaved stereo int16 PCM at `rate` to mono float32 at 22050 Hz.
std::vector<float> resampleMono(const std::vector<std::int16_t>& stereo, unsigned rate,
                                std::optional<SampleLoop> loop, std::size_t extraTailSamples = 0);

// Exact Basic Pitch frame-index to timestamp (seconds) conversion.
double frameToSeconds(std::size_t frame);

// Faithful port of Spotify basic_pitch.note_creation.output_to_notes_polyphonic.
std::vector<NoteEvent> decodeNotes(const float* frames, const float* onsets, std::size_t nFrames,
                                   const DecodeOptions& options = {});

// Reduces a [rows x keys] note activation matrix, in place, to the single most plausible melody line: at most one
// key per row, held through vibrato and short dropouts. `onset` is the matching onset matrix (same shape).
// `lowestVoice` is the MIDI note from which the singer's range counts in full; below it the register fades out as
// accompaniment (G3 suits a typical lead; lower it for bass and baritone voices, raise it for high ones).
void trackMelody(float* prob, const float* onset, std::size_t rows, std::size_t keys, float lowestVoice = 55.0f);

// Extract smooth fractional-MIDI pitch contours along active grid runs from a [nFrames x 264] contour matrix.
std::vector<PitchContour> extractContours(const float* contours, std::size_t nFrames,
                                          const Spectrogram& grid);

} // namespace detail

} // namespace audioroll::basic_pitch
