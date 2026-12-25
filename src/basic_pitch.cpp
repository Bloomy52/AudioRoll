#include "basic_pitch.hpp"

#include "aer_internal.hpp"
#include "analysis_dsp.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <span>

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

    const double cutoff = std::min(1.0, double(sampleRate) / double(rate)) * 0.92;
    constexpr int halfCrossings = 8;
    const int halfTaps = int(std::ceil(halfCrossings / cutoff));

    // Where an output sample falls between two input samples repeats every `phases` outputs (at 44.1 kHz it never
    // varies), so the windowed-sinc weights are worked out once per phase. Taps are padded to whole lanes.
    constexpr std::size_t width = 8;
    const std::size_t phases = sampleRate / std::gcd(std::size_t(rate), std::size_t(sampleRate));
    const std::size_t taps = (std::size_t(2 * halfTaps + 1) + width - 1) / width * width;
    std::vector<float> weights(phases * taps, 0.0f);
    for (std::size_t phase = 0; phase < phases; ++phase) {
        const double fraction = double(phase * rate % sampleRate) / double(sampleRate);
        std::vector<double> row(taps, 0.0);
        double weightSum = 0.0;
        for (int tap = -halfTaps; tap <= halfTaps; ++tap) {
            const double u = (double(tap) - fraction) * cutoff;
            if (std::abs(u) >= double(halfCrossings)) continue;
            const double sinc = std::abs(u) < 1e-8 ? 1.0 : std::sin(pi * u) / (pi * u);
            const double win = 0.5 + 0.5 * std::cos(pi * u / double(halfCrossings));
            row[std::size_t(tap + halfTaps)] = sinc * win;
            weightSum += sinc * win;
        }
        for (std::size_t i = 0; i < taps; ++i) weights[phase * taps + i] = float(row[i] / weightSum);
    }

    // The channel with room either side, so the sums below need no bounds checks.
    const std::size_t inputs = (outTotal ? (outTotal - 1) * std::size_t(rate) / sampleRate : 0) + taps + 1;
    std::vector<float> input(inputs);
    for (std::size_t i = 0; i < inputs; ++i) input[i] = readSample(std::ptrdiff_t(i) - halfTaps);

    for (std::size_t i = 0; i < outTotal; ++i) {
        const float* in = &input[i * std::size_t(rate) / sampleRate];
        const float* weight = &weights[i % phases * taps];
        std::array<float, width> sums{};
        for (std::size_t tap = 0; tap < taps; tap += width)
            for (std::size_t w = 0; w < width; ++w) sums[w] += weight[tap + w] * in[tap + w];
        float sum = 0.0f;
        for (const float part : sums) sum += part;
        mono[i] = sum;
    }
    return mono;
}

// Computes stereo balance (0 hard left .. 255 hard right) from the real PCM L/R energy at active cells.
// Needed because Basic Pitch normalizes each channel internally, so a panned clean tone gets similar model
// activations on both sides. The grids are different readings of the same audio, with the same rows and hop, so each
// row's spectrum serves all of them.
void estimateStereoBalance(const std::vector<std::int16_t>& stereo, unsigned rate,
                           std::optional<SampleLoop> loop, const std::atomic<bool>* cancel,
                           std::span<std::optional<Spectrogram>> grids) {
    const auto rows = grids.front()->rows;
    if (rows == 0 || stereo.size() < 2) return;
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

    const auto hopFrames = std::max<std::size_t>(1, std::size_t(std::lround(rate * grids.front()->hop)));
    aer::parallelFor(rows, 64, cancel, [&](std::size_t row) {
        thread_local std::vector<Complex> z;
        const auto base = row * spectrumKeys;
        std::array<bool, spectrumKeys> lit{};
        bool any = false;
        for (const auto& grid : grids)
            for (std::size_t k = 0; k < spectrumKeys; ++k)
                if (grid->level[base + k] > 0) lit[k] = any = true;
        if (!any) return;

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
            if (!lit[std::size_t(k)]) continue;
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
            const auto balance = std::uint8_t(l + r > 0 ? std::lround(255.0f * r / (l + r)) : 128);
            for (auto& grid : grids)
                if (grid->level[base + std::size_t(k)] > 0) grid->balance[base + std::size_t(k)] = balance;
        }
    });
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

void trackMelody(float* prob, const float* onset, std::size_t rows, std::size_t keys, float lowestVoice) {
    if (!prob || !onset || rows == 0 || keys == 0) return;

    // Viterbi over "silent" or "sounding key k" per row. Staying on a key is free, so vibrato that makes the model
    // flick between neighbouring semitones, or a consonant that dips the activation for a moment, stays one note.
    // Jumping to another key costs more the further it goes (octave ghosts rarely win), and costs less when the
    // model reports a fresh onset there, so genuinely new notes still start where they should.
    constexpr float voicedFloor = 0.22f;   // Activation below this counts against sounding...
    constexpr float dipLimit = -0.03f;     // ...but only a little, so a brief dip does not end the note.
    constexpr float silenceCost = 0.12f;   // Entering or leaving silence.
    constexpr float stepCost = 0.15f;      // Moving one semitone.
    constexpr float extraSemitone = 0.03f; // Each further semitone.
    constexpr float maxJumpCost = 0.60f;
    constexpr std::size_t reach = 12;      // Farther jumps go through silence.

    // Where a voice can be. Basic Pitch hears the bass line and pads as readily as the singer, and in a band mix they
    // are the strongest thing going, so activations are weighed by register before they compete: full weight across
    // the singing range (E3 to C6), fading to nothing toward the bass (below about G2) and softly toward the top
    // (above C6). A bass note therefore only wins when nothing sounds in the voice's range, and then only barely.
    const float shift = lowestVoice - 55.0f; // The whole low fade moves with the voice.
    const float voiceLow = lowestVoice;    // MIDI note (G3 by default): full weight from here...
    const float voiceFloor = 43.0f + shift;    // ...fading (squared, so G2-E3 accompaniment cannot outbid silence)...
    constexpr float bassWeight = 0.10f;    // ...from this weight at G2...
    const float bassGone = 38.0f + shift;  // ...and to nothing here (D2).
    constexpr float voiceHigh = 81.0f;     // Full weight up to A5 (bells and celesta live above)...
    constexpr float highEdge = 91.0f;      // ...fading to highWeight here...
    constexpr float highWeight = 0.55f;
    constexpr float highGone = 100.0f;     // ...and to nothing by here.

    const std::size_t states = keys + 1; // Last state is silence.
    const std::size_t silent = keys;
    std::vector<float> score(states, 0.0f), next(states, 0.0f);
    std::vector<std::uint16_t> from(rows * states, 0);

    std::vector<float> weight(keys);
    for (std::size_t k = 0; k < keys; ++k) {
        const float midi = float(spectrumFirstKey) + float(k);
        const auto ramp = [](float v, float a, float b, float from, float to) {
            return from + (to - from) * std::clamp((v - a) / (b - a), 0.0f, 1.0f);
        };
        if (midi < voiceFloor) weight[k] = ramp(midi, bassGone, voiceFloor, 0.0f, bassWeight);
        else if (midi < voiceLow) {
            const float t = ramp(midi, voiceFloor, voiceLow, 0.0f, 1.0f);
            weight[k] = bassWeight + (1.0f - bassWeight) * t * t;
        }
        else if (midi <= voiceHigh) weight[k] = 1.0f;
        else if (midi < highEdge) weight[k] = ramp(midi, voiceHigh, highEdge, 1.0f, highWeight);
        else weight[k] = ramp(midi, highEdge, highGone, highWeight, 0.0f);
    }

    const auto jumpCost = [&](std::size_t a, std::size_t b, std::size_t row) {
        const std::size_t d = a > b ? a - b : b - a;
        const float base = std::min(maxJumpCost, stepCost + extraSemitone * float(d - 1));
        const float fresh = std::clamp(onset[row * keys + b], 0.0f, 1.0f);
        return base * (1.0f - 0.8f * fresh);
    };

    for (std::size_t r = 0; r < rows; ++r) {
        const float* p = prob + r * keys;
        for (std::size_t k = 0; k < keys; ++k) {
            float best = score[silent] - silenceCost * (1.0f - 0.8f * std::clamp(onset[r * keys + k], 0.0f, 1.0f));
            std::size_t arg = silent;
            const std::size_t lo = k > reach ? k - reach : 0;
            const std::size_t hi = std::min(keys - 1, k + reach);
            for (std::size_t j = lo; j <= hi; ++j) {
                const float s = score[j] - (j == k ? 0.0f : jumpCost(j, k, r));
                if (s > best) {
                    best = s;
                    arg = j;
                }
            }
            next[k] = best + std::max(dipLimit, p[k] * weight[k] - voicedFloor);
            from[r * states + k] = std::uint16_t(arg);
        }
        float best = score[silent];
        std::size_t arg = silent;
        for (std::size_t j = 0; j < keys; ++j) {
            if (score[j] - silenceCost > best) {
                best = score[j] - silenceCost;
                arg = j;
            }
        }
        next[silent] = best;
        from[r * states + silent] = std::uint16_t(arg);
        score.swap(next);
    }

    std::size_t state = silent;
    for (std::size_t j = 0; j < keys; ++j)
        if (score[j] > score[state]) state = j;

    std::vector<std::uint16_t> path(rows);
    for (std::size_t r = rows; r-- > 0;) {
        path[r] = std::uint16_t(state);
        state = from[r * states + state];
    }

    // Voice gate. A singer's long note wobbles, so the model also lights the neighbouring semitones; an orchestral
    // line, chime or pad held for seconds sits dead steady. Long runs with no such spread are not the singer.
    constexpr std::size_t steadyRows = 250;   // 2.5 s at the 10 ms hop.
    constexpr float spreadLevel = 0.15f;
    constexpr float minSpread = 0.08f;
    // Belted climax notes are held steady too, and sit where chimes and strings do not, so up there only a much
    // longer dead-steady run is given up on.
    constexpr std::size_t steadyRowsHigh = 600;
    constexpr std::size_t highKey = std::size_t(72 - spectrumFirstKey); // C5
    constexpr float freshOnset = 0.5f; // A new note starting on the same key ends the previous steady stretch.
    for (std::size_t r = 0; r < rows;) {
        std::size_t end = r + 1;
        const auto k = std::size_t(path[r]);
        while (end < rows && path[end] == path[r] && !(k < keys && onset[end * keys + k] >= freshOnset)) ++end;
        if (k < keys && end - r >= (k >= highKey ? steadyRowsHigh : steadyRows)) {
            std::size_t wobble = 0;
            for (std::size_t i = r; i < end; ++i) {
                const float* q = prob + i * keys;
                if ((k > 0 && q[k - 1] >= spreadLevel) || (k + 1 < keys && q[k + 1] >= spreadLevel)) ++wobble;
            }
            if (float(wobble) < minSpread * float(end - r)) std::fill(path.begin() + r, path.begin() + end, std::uint16_t(silent));
        }
        r = end;
    }

    for (std::size_t r = 0; r < rows; ++r) {
        float* p = prob + r * keys;
        const auto k = std::size_t(path[r]);
        // Held notes keep the activation they have; bridged dips are lifted just enough to stay drawn.
        const float kept = k < keys ? std::max(p[k], noteSolid) : 0.0f;
        std::fill(p, p + keys, 0.0f);
        if (k < keys) p[k] = kept;
    }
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

    std::vector<float> probMat(grid.rows * spectrumKeys, 0.0f);
    std::vector<float> onsetMat(grid.rows * spectrumKeys, 0.0f);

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
            const auto at = r * spectrumKeys + std::size_t(key);
            if (monoInput) {
                probMat[at] = lp;
                onsetMat[at] = lo;
            } else {
                const float rp = sampleAt(rightAct.note, nFrames, pos, bin);
                const float ro = sampleAt(rightAct.onset, nFrames, pos, bin);
                probMat[at] = std::max(lp, rp);
                onsetMat[at] = std::max(lo, ro);
            }
        }
    }

    // The pitch contours are shared by the two grids.
    std::vector<float> combinedContour;
    const float* contourData = leftAct.contour.data();
    if (!monoInput) {
        combinedContour.resize(nFrames * contourBins);
        for (std::size_t i = 0; i < combinedContour.size(); ++i)
            combinedContour[i] = std::max(leftAct.contour[i], rightAct.contour[i]);
        contourData = combinedContour.data();
    }

    // Turns note activations into a drawn grid: bridges tiny dips, drops flecks, sets levels and ribbons.
    const auto build = [&](const std::vector<float>& probs) -> std::optional<Spectrogram> {
        Spectrogram out;
        out.hop = grid.hop;
        out.rows = grid.rows;
        out.level.assign(out.rows * spectrumKeys, 0);
        out.balance.assign(out.rows * spectrumKeys, 128);

        std::vector<float> keyProb(out.rows, 0.0f);
        std::vector<float> keyOnset(out.rows, 0.0f);
        for (int key = 0; key < spectrumKeys; ++key) {
            if (cancel && cancel->load()) return std::nullopt;
            const int midi = spectrumFirstKey + key;
            if (midi < midiOffset || midi >= midiOffset + int(freqBins)) continue;
            for (std::size_t r = 0; r < out.rows; ++r) {
                keyProb[r] = probs[r * spectrumKeys + std::size_t(key)];
                keyOnset[r] = onsetMat[r * spectrumKeys + std::size_t(key)];
            }

            // Bridge 1-2 row dips inside confident notes without carving dark flash holes.
            for (std::size_t r = 1; r + 1 < out.rows; ++r) {
                if (keyProb[r] >= noteFloor || keyProb[r - 1] < noteFloor) continue;
                std::size_t next = r;
                while (next < out.rows && keyProb[next] < noteFloor && next - r <= 2) ++next;
                if (next < out.rows && keyProb[next] >= noteFloor && next - r <= 2) {
                    const float fill = std::min(keyProb[r - 1], keyProb[next]);
                    for (std::size_t k = r; k < next; ++k) keyProb[k] = std::max(keyProb[k], fill);
                }
            }

            // Drop faint flecks shorter than minRunRows (~30 ms) unless strongly confident.
            for (std::size_t r = 0; r < out.rows;) {
                if (keyProb[r] < noteFloor) {
                    ++r;
                    continue;
                }
                std::size_t end = r;
                float peak = 0.0f;
                for (; end < out.rows && keyProb[end] >= noteFloor; ++end) peak = std::max(peak, keyProb[end]);
                const bool keep = (end - r >= minRunRows) || peak >= fleckKeepPeak;
                if (keep) {
                    for (std::size_t k = r; k < end; ++k) {
                        const auto idx = k * spectrumKeys + std::size_t(key);
                        out.level[idx] = probabilityToLevel(keyProb[k], keyOnset[k]);
                    }
                }
                r = end;
            }
        }

        out.contours = detail::extractContours(contourData, nFrames, out);
        if (cancel && cancel->load()) return std::nullopt;
        audioroll::detail::chooseRange(out, StreamAnalysis::Detailed, cancel);
        if (cancel && cancel->load()) return std::nullopt;
        return out;
    };

    // The melody line is traced from the same activations three times, for a typical, a low and a high lead voice.
    // Each trace works on its own copy (a few MB) so none depends on another's result, and all are drawn at once.
    constexpr float voices[3] = {55.0f, 48.0f, 58.0f}; // Standard (G3), low (C3), high (A#3): lowest voiced note.
    std::array<std::optional<Spectrogram>, 4> grids; // The standard one, then one per voice.
    aer::parallelFor(grids.size(), 1, cancel, [&](std::size_t which) {
        if (which == 0) {
            grids[0] = build(probMat);
            return;
        }
        auto line = probMat;
        detail::trackMelody(line.data(), onsetMat.data(), grid.rows, spectrumKeys, voices[which - 1]);
        if (cancel && cancel->load()) return;
        grids[which] = build(line);
    });
    for (const auto& drawn : grids)
        if (!drawn) return {};
    estimateStereoBalance(stereo, rate, loop, cancel, grids);
    if (cancel && cancel->load()) return {};
    auto& standard = grids[0];
    const auto traced = std::span(grids).subspan(1);

    // One keyboard for all of them, so switching between them never moves the keys.
    int first = standard->firstKey, last = standard->lastKey;
    for (const auto& t : traced) {
        first = std::min(first, t->firstKey);
        last = std::max(last, t->lastKey);
    }
    standard->firstKey = first;
    standard->lastKey = last;
    for (auto& t : traced) {
        t->firstKey = first;
        t->lastKey = last;
    }
    standard->vocal = std::make_shared<const Spectrogram>(std::move(*traced[0]));
    standard->vocalLow = std::make_shared<const Spectrogram>(std::move(*traced[1]));
    standard->vocalHigh = std::make_shared<const Spectrogram>(std::move(*traced[2]));
    return std::move(*standard);
}

} // namespace audioroll::basic_pitch
