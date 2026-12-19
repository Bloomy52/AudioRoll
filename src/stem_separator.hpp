#pragma once

// Vocal stem separation with Meta's HTDemucs (MIT), run natively on Apple Silicon through CoreML.
//
// This is an opt-in build feature (CMake option AUDIOROLL_STEM_SEPARATION, see tools/stems/README.md): the model is
// large, so it is never part of the released builds. Without it `available()` is false and nothing else changes.
//
// The network core is converted to CoreML (tools/stems/convert_htdemucs.py). The STFT, the iSTFT and the overlapping
// chunking around it live here, in portable C++, so they are the same on every platform and can be tested without the
// model.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace audioroll::stems {

constexpr unsigned sampleRate = 44100;
constexpr std::size_t segmentSamples = 343980; // 7.8 s: what the network was trained on and converted for.
constexpr std::size_t fftSize = 4096;
constexpr std::size_t fftHop = 1024;
constexpr std::size_t freqBins = 2048;         // The Nyquist bin is dropped.
constexpr std::size_t segmentFrames = 336;     // ceil(segmentSamples / fftHop).
constexpr std::size_t vocalSource = 3;         // drums, bass, other, vocals.

using Progress = std::function<void(double)>; // 0..1, may be called from the worker thread.

// True when the CoreML runtime and the compiled htdemucs_core.mlmodelc bundle are available in this build.
bool available();

// Interleaved stereo PCM in at any rate. Returns the isolated vocal stem as interleaved stereo with the same rate and
// frame count, or an empty vector on cancellation, when the model is unavailable, or when it fails.
std::vector<std::int16_t> separateVocals(const std::vector<std::int16_t>& stereo, unsigned rate,
                                         const std::atomic<bool>* cancel = nullptr, const Progress& progress = {});

namespace detail {

// Platform runner implemented in stem_separator_coreml.mm (when enabled) or stem_separator_stub.cpp.
bool modelAvailable();

// Runs the converted network core on one segment. `mag` is the complex-as-channels spectrogram [4][freqBins][frames]
// (left re, left im, right re, right im) and `mix` is the waveform [2][segmentSamples]. Writes the vocal source's
// spectrogram [4][freqBins][frames] to `vocalSpec` and its time-branch waveform [2][segmentSamples] to `vocalTime`.
bool runCore(const float* mag, const float* mix, float* vocalSpec, float* vocalTime);

using CoreRunner = std::function<bool(const float* mag, const float* mix, float* vocalSpec, float* vocalTime)>;

// HTDemucs' STFT of a two-channel segment: reflect padding, Hann window, 1/sqrt(n) scaling, centred frames, no Nyquist
// bin. Writes [4][freqBins][frames] with frames = ceil(length / fftHop).
void stft(const float* left, const float* right, std::size_t length, float* cac);

// The inverse of `stft` (the layout the network's spectrogram output uses). Writes `length` samples per channel.
void istft(const float* cac, std::size_t length, float* left, float* right);

// The separation itself at 44.1 kHz on normalised float channels, with the model call injected. Same length out as in.
// Returns false on cancellation or when `run` fails.
bool separate(const std::vector<float>& left, const std::vector<float>& right, const CoreRunner& run,
              const std::atomic<bool>* cancel, const Progress& progress, std::vector<float>& outLeft,
              std::vector<float>& outRight);

// Band-limited resampling by windowed-sinc interpolation, producing exactly `outLength` samples.
std::vector<float> resample(const std::vector<float>& in, double fromRate, double toRate, std::size_t outLength);

// The same as separateVocals, with the model call injected.
std::vector<std::int16_t> separateVocalsWith(const CoreRunner& run, const std::vector<std::int16_t>& stereo,
                                             unsigned rate, const std::atomic<bool>* cancel,
                                             const Progress& progress);

} // namespace detail

} // namespace audioroll::stems
