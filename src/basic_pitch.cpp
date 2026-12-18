#include "basic_pitch.hpp"

#include "analysis_dsp.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace audioroll::basic_pitch {

namespace {

constexpr std::size_t keptFramesPerWindow = windowFrames - overlappingFrames; // 142
constexpr std::size_t halfOverlapFrames = overlappingFrames / 2;              // 15
constexpr float noteFloor = 0.30f;      // Below this probability stays black on the roll.
constexpr float noteSolid = 0.38f;      // Reaches full opacity around AudioRoll's shownFloor.
constexpr float noteCeiling = 0.65f;    // Bright glow ceiling (dense mixes peak ~0.70-0.80).
constexpr float onsetAccentFloor = 0.32f;
constexpr float fleckKeepPeak = 0.50f;  // Very short blips (<5 rows) kept only if clearly confident.
constexpr std::size_t minRunRows = 5;   // ~50 ms minimum bar length unless fleckKeepPeak.

struct ChannelActivations {
    std::size_t frames = 0;
    std::vector<float> note;    // frames * freqBins
    std::vector<float> onset;   // frames * freqBins
    std::vector<float> contour; // frames * contourBins
};

bool isEffectivelyMono(const std::vector<std::int16_t>& stereo) {
    const std::size_t frames = stereo.size() / 2;
    for (std::size_t i = 0; i < frames; ++i) {
        if (std::abs(int(stereo[2 * i]) - int(stereo[2 * i + 1])) > 16) return false;
    }
    return true;
}

std::vector<float> resampleSingleChannel(const std::vector<std::int16_t>& stereo, unsigned rate,
                                         std::optional<SampleLoop> loop, std::size_t extraTailSamples,
                                         int channel) {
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
        if (channel == 0) return float(pcm.stereo[2 * frame]) / 32768.0f;
        if (channel == 1) return float(pcm.stereo[2 * frame + 1]) / 32768.0f;
        return 0.5f * (float(pcm.stereo[2 * frame]) + float(pcm.stereo[2 * frame + 1])) / 32768.0f;
    };

    if (rate == sampleRate) {
        for (std::size_t i = 0; i < outTotal; ++i) mono[i] = readSample(std::ptrdiff_t(i));
        return mono;
    }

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

// Computes stereo balance (0 hard left .. 255 hard right) from the real PCM L/R energy at active cells.
// Needed because Basic Pitch normalizes each channel internally, so a panned clean tone gets similar model
// activations on both sides.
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
        const auto base = row * spectrumKeys;
        bool any = false;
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

bool inferChannel(const std::vector<float>& mono, const std::atomic<bool>* cancel, ChannelActivations& out) {
    out = {};
    if (mono.empty()) return false;

    const std::size_t originalLength = mono.size();
    const std::size_t padLeft = overlapSamples / 2; // 3840 samples
    std::vector<float> padded(padLeft + originalLength, 0.0f);
    std::copy(mono.begin(), mono.end(), padded.begin() + std::ptrdiff_t(padLeft));

    std::vector<float> windowInput(windowSamples, 0.0f);
    RawWindow raw;

    for (std::size_t offset = 0; offset < padded.size(); offset += hopSamples) {
        if (cancel && cancel->load()) return false;
        const std::size_t availableSamples = std::min(windowSamples, padded.size() - offset);
        std::copy_n(padded.begin() + std::ptrdiff_t(offset), availableSamples, windowInput.begin());
        if (availableSamples < windowSamples)
            std::fill(windowInput.begin() + std::ptrdiff_t(availableSamples), windowInput.end(), 0.0f);

        // Skip truly silent windows so Basic Pitch's internal normalization cannot amplify bias into fake notes.
        float peak = 0.0f;
        for (float s : windowInput) peak = std::max(peak, std::abs(s));
        if (peak < 1e-4f) {
            out.note.resize(out.note.size() + keptFramesPerWindow * freqBins, 0.0f);
            out.onset.resize(out.onset.size() + keptFramesPerWindow * freqBins, 0.0f);
            out.contour.resize(out.contour.size() + keptFramesPerWindow * contourBins, 0.0f);
            continue;
        }

        if (!detail::runWindow(windowInput.data(), raw)) return false;

        const auto srcBegin = halfOverlapFrames * freqBins;
        const auto srcEnd = (windowFrames - halfOverlapFrames) * freqBins;
        out.note.insert(out.note.end(), raw.note.begin() + std::ptrdiff_t(srcBegin),
                        raw.note.begin() + std::ptrdiff_t(srcEnd));
        out.onset.insert(out.onset.end(), raw.onset.begin() + std::ptrdiff_t(srcBegin),
                         raw.onset.begin() + std::ptrdiff_t(srcEnd));
        const auto cBegin = halfOverlapFrames * contourBins;
        const auto cEnd = (windowFrames - halfOverlapFrames) * contourBins;
        out.contour.insert(out.contour.end(), raw.contour.begin() + std::ptrdiff_t(cBegin),
                           raw.contour.begin() + std::ptrdiff_t(cEnd));
    }

    const auto totalPossible = out.note.size() / freqBins;
    out.frames = std::min(totalPossible,
                          std::size_t((double(originalLength) / double(hopSamples)) * double(keptFramesPerWindow)));
    return out.frames >= 3;
}

// Finds the fractional unwrapped Basic Pitch frame index corresponding to timestamp `sec`.
double secondsToFrame(double sec) {
    const double winDur = double(hopSamples) / double(sampleRate);
    const double frameDur = double(fftHop) / double(sampleRate);
    if (sec <= 0.0) return 0.0;
    const double winIdx = std::floor(sec / winDur);
    const double rem = sec - winIdx * winDur;
    const double inWin = std::min(double(keptFramesPerWindow - 1), rem / frameDur);
    return winIdx * double(keptFramesPerWindow) + inWin;
}

// Maps continuous Basic Pitch note probabilities [0..1] onto AudioRoll's 0..255 scale so quiet real notes stay visible
// while noise below noteFloor stays black.
std::uint8_t probabilityToLevel(float prob, float onset) {
    if (prob < noteFloor) return 0;
    float norm = 0.0f;
    if (prob < noteSolid) {
        // Soft fade-in zone (118..138 matches shownFloor - shownEdge .. shownFloor + shownEdge).
        const float t = (prob - noteFloor) / (noteSolid - noteFloor);
        norm = 0.465f + t * 0.085f;
    } else {
        const float t = std::clamp((prob - noteSolid) / (noteCeiling - noteSolid), 0.0f, 1.0f);
        norm = 0.55f + t * 0.40f;
    }
    if (onset >= onsetAccentFloor) {
        const float accent = std::clamp((onset - onsetAccentFloor) / 0.45f, 0.0f, 1.0f) * 0.12f;
        norm = std::min(1.0f, norm + accent);
    }
    return std::uint8_t(std::lround(std::clamp(norm, 0.0f, 1.0f) * 255.0f));
}

} // namespace

namespace detail {

std::vector<float> resampleMono(const std::vector<std::int16_t>& stereo, unsigned rate,
                                std::optional<SampleLoop> loop, std::size_t extraTailSamples) {
    return resampleSingleChannel(stereo, rate, loop, extraTailSamples, -1);
}

// Exact timestamp for unwrapped frames (142 kept frames per 36164-sample window hop, zero cumulative drift).
double frameToSeconds(std::size_t frame) {
    const std::size_t windowIdx = frame / keptFramesPerWindow;
    const std::size_t frameInWindow = frame % keptFramesPerWindow;
    return double(windowIdx) * (double(hopSamples) / double(sampleRate)) +
           double(frameInWindow) * (double(fftHop) / double(sampleRate));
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

std::vector<PitchContour> extractContours(const float* contours, std::size_t nFrames,
                                          const Spectrogram& grid) {
    std::vector<PitchContour> result;
    if (!contours || nFrames < 3 || grid.rows < 5) return result;

    constexpr int radius = 5;           // ±5 bins = ±1.67 semitones around note center.
    constexpr float sigma = 2.6f;       // Gaussian anchor width in contour bins.
    constexpr float minSalience = 0.20f;
    constexpr float maxJumpSemitones = 1.25f;
    constexpr std::size_t minContourRows = 5;

    std::array<float, 2 * radius + 1> gauss{};
    for (int d = -radius; d <= radius; ++d)
        gauss[std::size_t(d + radius)] = std::exp(-0.5f * float(d * d) / (sigma * sigma));

    auto sampleBin = [&](double pos, int bin) -> float {
        if (bin < 0 || bin >= int(contourBins)) return 0.0f;
        const double clamped = std::clamp(pos, 0.0, double(nFrames - 1));
        const auto i0 = std::size_t(std::floor(clamped));
        const auto i1 = std::min(nFrames - 1, i0 + 1);
        const float frac = float(clamped - double(i0));
        return contours[i0 * contourBins + std::size_t(bin)] * (1.0f - frac) +
               contours[i1 * contourBins + std::size_t(bin)] * frac;
    };

    std::vector<float> rawPitch;
    std::vector<float> rawStrength;
    std::vector<float> smoothPitch;

    for (int key = 0; key < spectrumKeys; ++key) {
        const int midi = spectrumFirstKey + key;
        if (midi < midiOffset || midi >= midiOffset + int(freqBins)) continue;
        const int centerBin = (midi - midiOffset) * 3 + 1; // Central bin of the 3-bin-per-semitone triplet.

        for (std::size_t r = 0; r < grid.rows;) {
            if (grid.level[r * spectrumKeys + std::size_t(key)] == 0) {
                ++r;
                continue;
            }
            const std::size_t runStart = r;
            while (r < grid.rows && grid.level[r * spectrumKeys + std::size_t(key)] > 0) ++r;
            const std::size_t runEnd = r;

            // Walk the active note run and emit continuous pitch segments split on gaps or large jumps.
            std::size_t segStart = runStart;
            rawPitch.clear();
            rawStrength.clear();

            auto flush = [&] {
                if (rawPitch.size() >= minContourRows) {
                    smoothPitch.resize(rawPitch.size());
                    for (std::size_t i = 0; i < rawPitch.size(); ++i) {
                        const float prev = i > 0 ? rawPitch[i - 1] : rawPitch[i];
                        const float next = i + 1 < rawPitch.size() ? rawPitch[i + 1] : rawPitch[i];
                        smoothPitch[i] = 0.25f * prev + 0.5f * rawPitch[i] + 0.25f * next;
                    }
                    result.push_back({std::uint32_t(segStart), smoothPitch, rawStrength});
                }
                rawPitch.clear();
                rawStrength.clear();
            };

            for (std::size_t row = runStart; row < runEnd; ++row) {
                const double pos = secondsToFrame(double(row) * grid.hop);
                const int lo = std::max(0, centerBin - radius);
                const int hi = std::min(int(contourBins) - 1, centerBin + radius);

                int bestBin = -1;
                float bestWeighted = 0.0f;
                float bestRaw = 0.0f;
                for (int b = lo; b <= hi; ++b) {
                    const float val = sampleBin(pos, b);
                    const float w = val * gauss[std::size_t(b - centerBin + radius)];
                    if (w > bestWeighted) {
                        bestWeighted = w;
                        bestRaw = val;
                        bestBin = b;
                    }
                }

                if (bestBin < 0 || bestRaw < minSalience) {
                    flush();
                    continue;
                }

                // Parabolic sub-bin interpolation across weighted neighbours for smooth cent resolution.
                float offset = 0.0f;
                if (bestBin > lo && bestBin < hi) {
                    const float wl = sampleBin(pos, bestBin - 1) * gauss[std::size_t(bestBin - 1 - centerBin + radius)];
                    const float wr = sampleBin(pos, bestBin + 1) * gauss[std::size_t(bestBin + 1 - centerBin + radius)];
                    const float denom = wl - 2.0f * bestWeighted + wr;
                    if (denom < -1e-6f) offset = std::clamp(0.5f * (wl - wr) / denom, -0.5f, 0.5f);
                }

                const float pitch = float(midiOffset) + (float(bestBin - 1) + offset) / 3.0f;
                const float strength = std::clamp((bestRaw - minSalience) / 0.50f, 0.0f, 1.0f);

                if (!rawPitch.empty() && std::abs(pitch - rawPitch.back()) > maxJumpSemitones) {
                    flush();
                }
                if (rawPitch.empty()) segStart = row;
                rawPitch.push_back(pitch);
                rawStrength.push_back(strength);
            }
            flush();
        }
    }

    return result;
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
    const bool monoInput = isEffectivelyMono(stereo);

    ChannelActivations leftAct, rightAct;
    if (monoInput) {
        const auto mono = resampleSingleChannel(stereo, rate, loop, extraTail, -1);
        if (mono.empty() || !inferChannel(mono, cancel, leftAct)) return {};
    } else {
        const auto left = resampleSingleChannel(stereo, rate, loop, extraTail, 0);
        if (left.empty() || !inferChannel(left, cancel, leftAct)) return {};
        const auto right = resampleSingleChannel(stereo, rate, loop, extraTail, 1);
        if (right.empty() || !inferChannel(right, cancel, rightAct)) return {};
    }
    if (cancel && cancel->load()) return {};

    const std::size_t nFrames = monoInput ? leftAct.frames : std::min(leftAct.frames, rightAct.frames);
    if (nFrames < 3) return {};

    const auto hopFrames = std::max<std::size_t>(1, std::size_t(std::lround(rate * spectrumHop)));
    grid.hop = double(hopFrames) / double(rate);
    grid.rows = origFrames / hopFrames + 1;
    grid.level.assign(grid.rows * spectrumKeys, 0);
    grid.balance.assign(grid.rows * spectrumKeys, 128);

    std::vector<float> keyProb(grid.rows, 0.0f);
    std::vector<float> keyOnset(grid.rows, 0.0f);

    const auto sampleAt = [](const std::vector<float>& buf, std::size_t frames, double pos, std::size_t bin) {
        const double clamped = std::clamp(pos, 0.0, double(frames - 1));
        const auto i0 = std::size_t(std::floor(clamped));
        const auto i1 = std::min(frames - 1, i0 + 1);
        const float frac = float(clamped - double(i0));
        return buf[i0 * freqBins + bin] * (1.0f - frac) + buf[i1 * freqBins + bin] * frac;
    };

    for (int key = 0; key < spectrumKeys; ++key) {
        if (cancel && cancel->load()) return {};
        const int midi = spectrumFirstKey + key;
        if (midi < midiOffset || midi >= midiOffset + int(freqBins)) continue;
        const std::size_t bin = std::size_t(midi - midiOffset);

        for (std::size_t r = 0; r < grid.rows; ++r) {
            const double pos = secondsToFrame(double(r) * grid.hop);
            const float lp = sampleAt(leftAct.note, nFrames, pos, bin);
            const float lo = sampleAt(leftAct.onset, nFrames, pos, bin);
            if (monoInput) {
                keyProb[r] = lp;
                keyOnset[r] = lo;
            } else {
                const float rp = sampleAt(rightAct.note, nFrames, pos, bin);
                const float ro = sampleAt(rightAct.onset, nFrames, pos, bin);
                keyProb[r] = std::max(lp, rp);
                keyOnset[r] = std::max(lo, ro);
            }
        }

        // Bridge 1-2 row dips inside confident notes without carving dark flash holes.
        for (std::size_t r = 1; r + 1 < grid.rows; ++r) {
            if (keyProb[r] >= noteFloor || keyProb[r - 1] < noteFloor) continue;
            std::size_t next = r;
            while (next < grid.rows && keyProb[next] < noteFloor && next - r <= 2) ++next;
            if (next < grid.rows && keyProb[next] >= noteFloor && next - r <= 2) {
                const float fill = std::min(keyProb[r - 1], keyProb[next]);
                for (std::size_t k = r; k < next; ++k) keyProb[k] = std::max(keyProb[k], fill);
            }
        }

        // Drop faint flecks shorter than minRunRows (~30 ms) unless strongly confident.
        for (std::size_t r = 0; r < grid.rows;) {
            if (keyProb[r] < noteFloor) {
                ++r;
                continue;
            }
            std::size_t end = r;
            float peak = 0.0f;
            for (; end < grid.rows && keyProb[end] >= noteFloor; ++end) peak = std::max(peak, keyProb[end]);
            const bool keep = (end - r >= minRunRows) || peak >= fleckKeepPeak;
            if (keep) {
                for (std::size_t k = r; k < end; ++k) {
                    const auto idx = k * spectrumKeys + std::size_t(key);
                    grid.level[idx] = probabilityToLevel(keyProb[k], keyOnset[k]);
                }
            }
            r = end;
        }
    }

    // Build combined stereo contour activation matrix [nFrames x contourBins] and extract smooth pitch ribbons.
    if (monoInput) {
        grid.contours = detail::extractContours(leftAct.contour.data(), nFrames, grid);
    } else {
        std::vector<float> combinedContour(nFrames * contourBins, 0.0f);
        for (std::size_t i = 0; i < combinedContour.size(); ++i)
            combinedContour[i] = std::max(leftAct.contour[i], rightAct.contour[i]);
        grid.contours = detail::extractContours(combinedContour.data(), nFrames, grid);
    }
    if (cancel && cancel->load()) return {};
    estimateStereoBalance(stereo, rate, loop, cancel, grid);
    if (cancel && cancel->load()) return {};
    audioroll::detail::chooseRange(grid, StreamAnalysis::Detailed, cancel);
    if (cancel && cancel->load()) return {};
    return grid;
}

} // namespace audioroll::basic_pitch
