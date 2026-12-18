#include "basic_pitch.hpp"

#include "analysis_dsp.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace audioroll::basic_pitch {

namespace {

constexpr std::uint8_t drawnLevel = 125; // Matches Detailed/AER minimum opacity floor.
constexpr double magicAlignmentOffset = 0.0018;

// Computes stereo balance (0 hard left .. 255 hard right) only for active note cells using a compact Hann FFT.
void estimateStereoBalance(const std::vector<std::int16_t>& stereo, unsigned rate,
                           std::optional<SampleLoop> loop, const std::atomic<bool>* cancel,
                           Spectrogram& grid) {
    if (grid.rows == 0 || stereo.size() < 2) return;
    Pcm pcm{stereo};
    if (loop && loop->end >= pcm.frames && loop->start < pcm.frames) pcm.loopStart = loop->start;

    std::size_t size = 1024;
    while (size < 4096 && double(size) < 0.064 * rate) size <<= 1;
    const Fft fft(size);
    const std::size_t half = size / 2;
    std::vector<float> taper(size);
    for (std::size_t i = 0; i < size; ++i)
        taper[i] = float(0.5 - 0.5 * std::cos(2.0 * pi * double(i) / double(size)));

    std::array<std::pair<std::size_t, std::size_t>, spectrumKeys> keyBins{};
    for (int k = 0; k < spectrumKeys; ++k) {
        const auto midi = spectrumFirstKey + k;
        const auto lowHz = 440.0 * std::pow(2.0, (midi - 0.5 - 69.0) / 12.0);
        const auto highHz = 440.0 * std::pow(2.0, (midi + 0.5 - 69.0) / 12.0);
        const auto lo = std::clamp<std::size_t>(std::size_t(std::floor(lowHz * size / rate)), 1, half - 1);
        const auto hi = std::clamp<std::size_t>(std::size_t(std::ceil(highHz * size / rate)), lo, half - 1);
        keyBins[std::size_t(k)] = {lo, hi};
    }

    const auto hopFrames = std::max<std::size_t>(1, std::size_t(std::lround(rate * grid.hop)));
    std::vector<Complex> z(size);
    for (std::size_t row = 0; row < grid.rows; ++row) {
        if (cancel && cancel->load()) return;
        bool any = false;
        const auto base = row * spectrumKeys;
        for (int k = 0; k < spectrumKeys; ++k) {
            if (grid.level[base + std::size_t(k)] > 0) {
                any = true;
                break;
            }
        }
        if (!any) continue;

        z.assign(size, Complex(0, 0));
        const auto centre = row * hopFrames;
        for (std::size_t i = 0; i < size; ++i) {
            const auto at = centre + i;
            if (at < half) continue;
            const auto frame = pcm.at(at - half);
            if (frame >= pcm.frames) continue;
            z[i] = Complex(taper[i] * float(pcm.stereo[2 * frame]),
                           taper[i] * float(pcm.stereo[2 * frame + 1]));
        }
        fft.run(z.data());

        for (int k = 0; k < spectrumKeys; ++k) {
            if (grid.level[base + std::size_t(k)] == 0) continue;
            const auto [lo, hi] = keyBins[std::size_t(k)];
            float left = 0, right = 0;
            for (std::size_t bin = lo; bin <= hi; ++bin) {
                const auto a = z[bin], b = z[size - bin];
                const auto sr = a.real() + b.real(), si = a.imag() - b.imag();
                const auto dr = a.real() - b.real(), di = a.imag() + b.imag();
                left += sr * sr + si * si;
                right += dr * dr + di * di;
            }
            const auto l = std::sqrt(left), r = std::sqrt(right);
            grid.balance[base + std::size_t(k)] =
                std::uint8_t(l + r > 0 ? std::lround(255.0f * r / (l + r)) : 128);
        }
    }
}

} // namespace

namespace detail {

std::vector<float> resampleMono(const std::vector<std::int16_t>& stereo, unsigned rate,
                                std::optional<SampleLoop> loop, std::size_t extraTailSamples) {
    if (stereo.size() < 2 || rate == 0) return {};
    Pcm pcm{stereo};
    if (loop && loop->end >= pcm.frames && loop->start < pcm.frames) pcm.loopStart = loop->start;

    const auto outBase = std::size_t(std::llround(double(pcm.frames) * double(sampleRate) / double(rate)));
    const auto outTotal = outBase + (pcm.loopStart < pcm.frames ? extraTailSamples : 0);
    std::vector<float> mono(outTotal, 0.0f);

    const auto readSample = [&](std::ptrdiff_t idx) -> float {
        if (idx < 0) return 0.0f;
        const auto frame = pcm.at(std::size_t(idx));
        if (frame >= pcm.frames) return 0.0f;
        return 0.5f * (float(pcm.stereo[2 * frame]) + float(pcm.stereo[2 * frame + 1])) / 32768.0f;
    };

    if (rate == sampleRate) {
        for (std::size_t i = 0; i < outTotal; ++i) mono[i] = readSample(std::ptrdiff_t(i));
        return mono;
    }

    // Windowed-sinc resampler with anti-aliasing low-pass when downsampling.
    const double ratio = double(rate) / double(sampleRate);
    const double cutoff = std::min(1.0, double(sampleRate) / double(rate)) * 0.92;
    constexpr int halfCrossings = 8;
    const int halfTaps = int(std::ceil(halfCrossings / cutoff));

    for (std::size_t i = 0; i < outTotal; ++i) {
        const double center = double(i) * ratio;
        const auto base = std::ptrdiff_t(std::floor(center));
        double sum = 0.0;
        double weightSum = 0.0;
        for (int tap = -halfTaps; tap <= halfTaps; ++tap) {
            const double x = double(base + tap) - center;
            const double u = x * cutoff;
            if (std::abs(u) >= double(halfCrossings)) continue;
            const double sinc = std::abs(u) < 1e-8 ? 1.0 : std::sin(pi * u) / (pi * u);
            const double win = 0.5 + 0.5 * std::cos(pi * u / double(halfCrossings));
            const double w = sinc * win;
            sum += w * double(readSample(base + tap));
            weightSum += w;
        }
        mono[i] = weightSum > 1e-12 ? float(sum / weightSum) : 0.0f;
    }
    return mono;
}

double frameToSeconds(std::size_t frame) {
    const double original = double(frame) * (double(fftHop) / double(sampleRate));
    const double windowNumber = std::floor(double(frame) / double(windowFrames));
    const double windowOffset = (double(fftHop) / double(sampleRate)) *
                                    (double(windowFrames) - double(windowSamples) / double(fftHop)) +
                                magicAlignmentOffset;
    return std::max(0.0, original - windowOffset * windowNumber);
}

std::vector<NoteEvent> decodeNotes(const float* frames, const float* onsets, std::size_t nFrames,
                                   const DecodeOptions& options) {
    std::vector<NoteEvent> events;
    if (!frames || !onsets || nFrames < 3) return events;

    const std::size_t total = nFrames * freqBins;
    std::vector<float> effectiveOnsets(onsets, onsets + total);

    if (options.inferOnsets) {
        float maxOnset = 0.0f;
        for (float v : effectiveOnsets) maxOnset = std::max(maxOnset, v);

        constexpr int nDiff = 2;
        std::vector<float> frameDiff(total, 0.0f);
        float maxDiff = 0.0f;
        for (std::size_t t = nDiff; t < nFrames; ++t) {
            for (std::size_t f = 0; f < freqBins; ++f) {
                const float cur = frames[t * freqBins + f];
                float minD = std::numeric_limits<float>::max();
                for (int n = 1; n <= nDiff; ++n)
                    minD = std::min(minD, cur - frames[(t - std::size_t(n)) * freqBins + f]);
                if (minD > 0.0f) {
                    frameDiff[t * freqBins + f] = minD;
                    maxDiff = std::max(maxDiff, minD);
                }
            }
        }
        if (maxDiff > 1e-8f && maxOnset > 0.0f) {
            const float scale = maxOnset / maxDiff;
            for (std::size_t i = 0; i < total; ++i)
                effectiveOnsets[i] = std::max(effectiveOnsets[i], frameDiff[i] * scale);
        }
    }

    // Strict local maxima along the time axis (matches scipy.signal.argrelmax(..., axis=0)).
    // Iterated backwards in time to match Basic Pitch's onset pass.
    std::vector<float> remaining(frames, frames + total);
    for (std::size_t t = nFrames - 1; t-- > 1;) {
        for (std::size_t f = 0; f < freqBins; ++f) {
            const float v = effectiveOnsets[t * freqBins + f];
            if (v < options.onsetThreshold) continue;
            if (v <= effectiveOnsets[(t - 1) * freqBins + f] ||
                v <= effectiveOnsets[(t + 1) * freqBins + f])
                continue;

            std::size_t i = t + 1;
            int k = 0;
            while (i + 1 < nFrames && k < options.energyTolerance) {
                if (remaining[i * freqBins + f] < options.frameThreshold) ++k;
                else k = 0;
                ++i;
            }
            const std::size_t end = i > std::size_t(k) ? i - std::size_t(k) : t;
            if (end <= t || int(end - t) <= options.minNoteLength) continue;

            float sum = 0.0f;
            for (std::size_t r = t; r < end; ++r) {
                sum += frames[r * freqBins + f];
                remaining[r * freqBins + f] = 0.0f;
                if (f + 1 < freqBins) remaining[r * freqBins + f + 1] = 0.0f;
                if (f > 0) remaining[r * freqBins + f - 1] = 0.0f;
            }
            events.push_back({t, end, int(f) + midiOffset, sum / float(end - t)});
        }
    }

    if (options.melodiaTrick) {
        for (;;) {
            float bestVal = 0.0f;
            std::size_t bestIdx = 0;
            for (std::size_t i = 0; i < total; ++i) {
                if (remaining[i] > bestVal) {
                    bestVal = remaining[i];
                    bestIdx = i;
                }
            }
            if (bestVal <= options.frameThreshold) break;

            const std::size_t tMid = bestIdx / freqBins;
            const std::size_t f = bestIdx % freqBins;
            remaining[bestIdx] = 0.0f;

            // Forward pass.
            std::size_t i = tMid + 1;
            int k = 0;
            while (i + 1 < nFrames && k < options.energyTolerance) {
                if (remaining[i * freqBins + f] < options.frameThreshold) ++k;
                else k = 0;
                remaining[i * freqBins + f] = 0.0f;
                if (f + 1 < freqBins) remaining[i * freqBins + f + 1] = 0.0f;
                if (f > 0) remaining[i * freqBins + f - 1] = 0.0f;
                ++i;
            }
            const std::size_t iEnd = (i > 0 && i - 1 > std::size_t(k)) ? (i - 1 - std::size_t(k)) : tMid;

            // Backward pass.
            std::ptrdiff_t b = std::ptrdiff_t(tMid) - 1;
            int kb = 0;
            while (b > 0 && kb < options.energyTolerance) {
                const auto bu = std::size_t(b);
                if (remaining[bu * freqBins + f] < options.frameThreshold) ++kb;
                else kb = 0;
                remaining[bu * freqBins + f] = 0.0f;
                if (f + 1 < freqBins) remaining[bu * freqBins + f + 1] = 0.0f;
                if (f > 0) remaining[bu * freqBins + f - 1] = 0.0f;
                --b;
            }
            const std::size_t iStart = std::min(tMid, std::size_t(std::max<std::ptrdiff_t>(0, b + 1 + kb)));

            if (iEnd <= iStart || int(iEnd - iStart) <= options.minNoteLength) continue;

            float sum = 0.0f;
            for (std::size_t r = iStart; r < iEnd; ++r) sum += frames[r * freqBins + f];
            events.push_back({iStart, iEnd, int(f) + midiOffset, sum / float(iEnd - iStart)});
        }
    }

    return events;
}

} // namespace detail

Spectrogram analyze(const std::vector<std::int16_t>& stereo, unsigned rate,
                    const std::atomic<bool>* cancel,
                    std::optional<SampleLoop> loop) {
    Spectrogram grid;
    if (stereo.size() < 2 || rate < 8000 || (cancel && cancel->load()) || !available()) return grid;

    const std::size_t origFrames = stereo.size() / 2;
    const bool wraps = loop && loop->end >= origFrames && loop->start < origFrames;
    const std::size_t extraTail = wraps ? sampleRate : 0; // ~1 s past loop end for clean boundary context.

    const auto mono = detail::resampleMono(stereo, rate, loop, extraTail);
    if (mono.empty() || (cancel && cancel->load())) return {};

    const std::size_t originalLength = mono.size();
    const std::size_t padLeft = overlapSamples / 2; // 3840 samples
    std::vector<float> padded(padLeft + originalLength, 0.0f);
    std::copy(mono.begin(), mono.end(), padded.begin() + std::ptrdiff_t(padLeft));

    constexpr std::size_t nOlap = overlappingFrames / 2; // 15
    constexpr std::size_t keptFrames = windowFrames - overlappingFrames; // 142

    std::vector<float> allNotes;
    std::vector<float> allOnsets;
    std::vector<float> windowInput(windowSamples, 0.0f);
    RawWindow raw;

    for (std::size_t offset = 0; offset < padded.size(); offset += hopSamples) {
        if (cancel && cancel->load()) return {};
        const std::size_t availableSamples = std::min(windowSamples, padded.size() - offset);
        std::copy_n(padded.begin() + std::ptrdiff_t(offset), availableSamples, windowInput.begin());
        if (availableSamples < windowSamples)
            std::fill(windowInput.begin() + std::ptrdiff_t(availableSamples), windowInput.end(), 0.0f);

        if (!detail::runWindow(windowInput.data(), raw)) return {};

        const auto srcBegin = nOlap * freqBins;
        const auto srcEnd = (windowFrames - nOlap) * freqBins;
        allNotes.insert(allNotes.end(), raw.note.begin() + std::ptrdiff_t(srcBegin),
                        raw.note.begin() + std::ptrdiff_t(srcEnd));
        allOnsets.insert(allOnsets.end(), raw.onset.begin() + std::ptrdiff_t(srcBegin),
                         raw.onset.begin() + std::ptrdiff_t(srcEnd));
    }

    const auto totalPossible = allNotes.size() / freqBins;
    const auto expectedFrames = std::min(totalPossible,
                                         std::size_t((double(originalLength) / double(hopSamples)) * double(keptFrames)));
    if (expectedFrames < 3 || (cancel && cancel->load())) return {};

    auto notes = detail::decodeNotes(allNotes.data(), allOnsets.data(), expectedFrames);
    if (cancel && cancel->load()) return {};

    const auto hopFrames = std::max<std::size_t>(1, std::size_t(std::lround(rate * spectrumHop)));
    grid.hop = double(hopFrames) / double(rate);
    grid.rows = origFrames / hopFrames + 1;
    grid.level.assign(grid.rows * spectrumKeys, 0);
    grid.balance.assign(grid.rows * spectrumKeys, 128);

    std::sort(notes.begin(), notes.end(), [](const NoteEvent& a, const NoteEvent& b) {
        if (a.midiPitch != b.midiPitch) return a.midiPitch < b.midiPitch;
        return a.startFrame < b.startFrame;
    });

    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto& ev = notes[i];
        if (ev.midiPitch < spectrumFirstKey || ev.midiPitch > spectrumLastKey) continue;
        const std::size_t key = std::size_t(ev.midiPitch - spectrumFirstKey);

        const double startSec = detail::frameToSeconds(ev.startFrame);
        const double endSec = detail::frameToSeconds(ev.endFrame);
        const std::size_t r0 = std::size_t(std::max(0.0, std::floor(startSec / grid.hop + 0.5)));
        std::size_t r1 = std::min(grid.rows, std::size_t(std::max(0.0, std::floor(endSec / grid.hop + 0.5))));
        if (r0 >= grid.rows || r1 <= r0) continue;

        // Leave a dark row between consecutive notes on the same key so re-articulations stay visually separated.
        if (i + 1 < notes.size() && notes[i + 1].midiPitch == ev.midiPitch) {
            const std::size_t nextR0 = std::size_t(std::max(0.0, std::floor(detail::frameToSeconds(notes[i + 1].startFrame) / grid.hop + 0.5)));
            if (nextR0 > r0 + 1 && r1 >= nextR0) r1 = nextR0 - 1;
        }

        const float norm = std::clamp((ev.amplitude - 0.25f) / 0.65f, 0.0f, 1.0f);
        const std::uint8_t baseLevel = std::uint8_t(std::lround(float(drawnLevel) + norm * float(255 - drawnLevel)));
        for (std::size_t r = r0; r < r1; ++r) {
            auto& cell = grid.level[r * spectrumKeys + key];
            cell = std::max(cell, baseLevel);
        }
    }

    estimateStereoBalance(stereo, rate, loop, cancel, grid);
    if (cancel && cancel->load()) return {};
    audioroll::detail::chooseRange(grid, StreamAnalysis::Detailed, cancel);
    if (cancel && cancel->load()) return {};
    return grid;
}

} // namespace audioroll::basic_pitch
