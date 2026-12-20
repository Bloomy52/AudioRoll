#include "basic_pitch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <vector>

namespace {

using audioroll::Spectrogram;
using audioroll::StreamAnalysis;
using audioroll::analyzeSpectrogram;
using audioroll::pitchedDrawn;
using audioroll::spectrumFirstKey;
namespace bp = audioroll::basic_pitch;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

std::vector<std::int16_t> renderTone(int midiKey, unsigned rate, double seconds,
                                     double vibratoHz = 0.0, double vibratoSemitones = 0.0,
                                     double leftGain = 1.0, double rightGain = 1.0) {
    const std::size_t frames = std::size_t(seconds * rate);
    std::vector<std::int16_t> pcm(frames * 2, 0);
    const double baseHz = 440.0 * std::pow(2.0, (midiKey - 69) / 12.0);
    double phase = 0.0;
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = double(i) / double(rate);
        const double shift = vibratoHz > 0 ? vibratoSemitones * std::sin(2.0 * 3.14159265358979323846 * vibratoHz * t) : 0.0;
        const double hz = baseHz * std::pow(2.0, shift / 12.0);
        phase += 2.0 * 3.14159265358979323846 * hz / double(rate);
        const double env = std::min({1.0, t / 0.02, (seconds - t) / 0.04});
        double sample = 0.0;
        for (int h = 1; h <= 6 && hz * h < rate * 0.45; ++h) {
            // Mild formant bump around the 3rd harmonic to resemble a sung vowel.
            const double weight = (h == 3 ? 0.9 : 1.0 / double(h));
            sample += std::sin(phase * double(h)) * weight;
        }
        const double v = sample * env * 6000.0;
        pcm[2 * i] = std::int16_t(std::clamp(v * leftGain, -32000.0, 32000.0));
        pcm[2 * i + 1] = std::int16_t(std::clamp(v * rightGain, -32000.0, 32000.0));
    }
    return pcm;
}

double drawnFraction(const Spectrogram& grid, int midiKey, double from, double to) {
    const auto r0 = std::size_t(from / grid.hop);
    const auto r1 = std::min(grid.rows, std::size_t(to / grid.hop));
    std::size_t lit = 0, total = 0;
    for (auto r = r0; r < r1; ++r, ++total)
        lit += pitchedDrawn(grid, r, midiKey - spectrumFirstKey);
    return total ? double(lit) / double(total) : 0.0;
}

} // namespace

int main() {
    bool ok = true;

    // 1. Frame-to-time mapping (unwrapped 142 frames per window, zero cumulative drift).
    ok &= check(bp::detail::frameToSeconds(0) == 0.0, "frame 0 maps to 0 s");
    ok &= check(bp::detail::frameToSeconds(142) > bp::detail::frameToSeconds(141),
                "frameToSeconds advances monotonically across unwrapped window boundaries");
    {
        constexpr std::size_t windows = 100;
        const double expected = double(windows) * double(bp::hopSamples) / double(bp::sampleRate);
        ok &= check(std::abs(bp::detail::frameToSeconds(windows * 142) - expected) < 1e-6,
                    "frameToSeconds stays drift-free after 100 windows");
    }

    // 2. Resampler length and loop wrap.
    {
        const auto pcm48 = renderTone(69, 48000, 1.0);
        const auto mono = bp::detail::resampleMono(pcm48, 48000, std::nullopt, 0);
        ok &= check(mono.size() == bp::sampleRate, "48kHz 1s resamples to 22050 samples");
        const auto wrapped = bp::detail::resampleMono(pcm48, 48000, audioroll::SampleLoop{0, 48000}, 1000);
        ok &= check(wrapped.size() == bp::sampleRate + 1000, "looping resample appends requested tail");
    }

    // 3. Pure C++ note decoder: onset peak, melodia soft onset, minNoteLength, flat zeros.
    {
        constexpr std::size_t nFrames = 60;
        std::vector<float> frames(nFrames * bp::freqBins, 0.0f);
        std::vector<float> onsets(nFrames * bp::freqBins, 0.0f);

        // Flat zero input must produce no notes and not divide by zero.
        ok &= check(bp::detail::decodeNotes(frames.data(), onsets.data(), nFrames).empty(),
                    "zero activation produces no notes");

        // Onset-driven note on MIDI 60 (bin 39), frames 5..35.
        const std::size_t binC4 = std::size_t(60 - bp::midiOffset);
        onsets[5 * bp::freqBins + binC4] = 0.8f;
        for (std::size_t t = 5; t < 35; ++t) frames[t * bp::freqBins + binC4] = 0.7f;

        // Soft-onset sustained note on MIDI 67 (bin 46), frames 10..40 (found by melodia trick).
        const std::size_t binG4 = std::size_t(67 - bp::midiOffset);
        for (std::size_t t = 10; t < 40; ++t) frames[t * bp::freqBins + binG4] = 0.65f;

        // Too-short blip on MIDI 72 (bin 51), frames 20..24.
        const std::size_t binC5 = std::size_t(72 - bp::midiOffset);
        onsets[20 * bp::freqBins + binC5] = 0.9f;
        for (std::size_t t = 20; t < 24; ++t) frames[t * bp::freqBins + binC5] = 0.8f;

        bp::DecodeOptions opts;
        opts.inferOnsets = false;
        const auto notes = bp::detail::decodeNotes(frames.data(), onsets.data(), nFrames, opts);
        bool sawC4 = false, sawG4 = false, sawC5 = false;
        for (const auto& ev : notes) {
            if (ev.midiPitch == 60) sawC4 = true;
            if (ev.midiPitch == 67) sawG4 = true;
            if (ev.midiPitch == 72) sawC5 = true;
        }
        ok &= check(sawC4, "decoder keeps onset-triggered C4");
        ok &= check(sawG4, "decoder keeps sustained G4 via melodia trick");
        ok &= check(!sawC5, "decoder rejects too-short blip");
    }

    // 3b. Pure C++ contour extraction: sub-bin vibrato tracking + jump splitting.
    {
        Spectrogram g;
        g.hop = audioroll::spectrumHop;
        g.rows = 60;
        g.level.assign(g.rows * audioroll::spectrumKeys, 0);
        g.balance.assign(g.rows * audioroll::spectrumKeys, 128);
        const int keyA4 = 69 - spectrumFirstKey;
        for (std::size_t r = 5; r < 50; ++r) g.level[r * audioroll::spectrumKeys + std::size_t(keyA4)] = 200;

        constexpr std::size_t nFrames = 60;
        std::vector<float> cMat(nFrames * bp::contourBins, 0.0f);
        const float centerBin = float((69 - bp::midiOffset) * 3 + 1);
        for (std::size_t t = 0; t < nFrames; ++t) {
            const float binPos = centerBin + 1.2f * std::sin(float(t) * 0.4f);
            const int b = int(std::lround(binPos));
            if (b > 0 && b + 1 < int(bp::contourBins)) {
                cMat[t * bp::contourBins + std::size_t(b - 1)] = 0.28f;
                cMat[t * bp::contourBins + std::size_t(b)] = 0.85f;
                cMat[t * bp::contourBins + std::size_t(b + 1)] = 0.28f;
            }
        }
        const auto contours = bp::detail::extractContours(cMat.data(), nFrames, g);
        ok &= check(!contours.empty(), "extractContours emits contour for active vibrato note");
        if (!contours.empty()) {
            float lo = 999.0f, hi = -999.0f;
            for (float p : contours.front().pitch) {
                lo = std::min(lo, p);
                hi = std::max(hi, p);
            }
            ok &= check(lo < 68.8f && hi > 69.2f, "extractContours captures sub-semitone vibrato sweep");
        }
    }

    // 3c. Melody tracking for vocal mode (pure C++, no model needed).
    {
        constexpr std::size_t rows = 200, keys = std::size_t(audioroll::spectrumKeys);
        const std::size_t a4 = std::size_t(69 - spectrumFirstKey);
        const std::size_t c5 = std::size_t(72 - spectrumFirstKey);
        const auto litKeys = [&](const std::vector<float>& p, std::size_t row) {
            std::vector<std::size_t> out;
            for (std::size_t k = 0; k < keys; ++k)
                if (p[row * keys + k] > 0.0f) out.push_back(k);
            return out;
        };

        // Vibrato flicker between A4 and its neighbours, with an octave ghost: one steady A4 comes out.
        {
            std::vector<float> prob(rows * keys, 0.0f), onset(rows * keys, 0.0f);
            for (std::size_t r = 20; r < 180; ++r) {
                const std::size_t wobble = a4 + ((r / 3) % 3 == 0 ? 1 : 0); // flips every few rows
                prob[r * keys + wobble] = 0.6f;
                prob[r * keys + (a4 == wobble ? a4 - 1 : a4)] = 0.55f;
                prob[r * keys + a4 + 12] = 0.4f; // octave ghost
            }
            onset[20 * keys + a4] = 0.9f;
            bp::detail::trackMelody(prob.data(), onset.data(), rows, keys);
            bool steady = true;
            for (std::size_t r = 22; r < 178; ++r) {
                const auto lit = litKeys(prob, r);
                steady &= lit.size() == 1 && lit.front() == a4;
            }
            ok &= check(steady, "trackMelody holds vibrato flicker as one note and drops the octave ghost");
            ok &= check(litKeys(prob, 5).empty() && litKeys(prob, 190).empty(), "trackMelody keeps silence silent");
        }

        // A consonant dropout of ~40 ms inside one pitch is bridged; a real pitch change with an onset is not.
        {
            std::vector<float> prob(rows * keys, 0.0f), onset(rows * keys, 0.0f);
            for (std::size_t r = 10; r < 90; ++r) prob[r * keys + a4] = (r >= 48 && r < 52) ? 0.1f : 0.7f;
            for (std::size_t r = 90; r < 170; ++r) prob[r * keys + c5] = 0.7f;
            onset[10 * keys + a4] = 0.9f;
            onset[90 * keys + c5] = 0.9f;
            bp::detail::trackMelody(prob.data(), onset.data(), rows, keys);
            ok &= check(litKeys(prob, 50) == std::vector<std::size_t>{a4}, "trackMelody bridges a short consonant dropout");
            ok &= check(litKeys(prob, 60) == std::vector<std::size_t>{a4} && litKeys(prob, 120) == std::vector<std::size_t>{c5},
                        "trackMelody follows a real pitch change");
        }

        // A band's bass line is stronger than the singer but is not the melody; with nothing in the voice's range the
        // bass is dropped, and a mid-range note held under it wins even when quieter.
        {
            const std::size_t c2 = std::size_t(36 - spectrumFirstKey);
            std::vector<float> prob(rows * keys, 0.0f), onset(rows * keys, 0.0f);
            for (std::size_t r = 10; r < 190; ++r) prob[r * keys + c2] = 0.8f;
            for (std::size_t r = 60; r < 140; ++r) prob[r * keys + a4] = 0.55f;
            onset[60 * keys + a4] = 0.8f;
            bp::detail::trackMelody(prob.data(), onset.data(), rows, keys);
            ok &= check(litKeys(prob, 30).empty() && litKeys(prob, 170).empty(), "trackMelody leaves a lone bass line out");
            ok &= check(litKeys(prob, 100) == std::vector<std::size_t>{a4}, "trackMelody prefers the voice's range over a louder bass");
        }

        // A low lead voice keeps the notes a typical one gives up as accompaniment.
        {
            const std::size_t d3 = std::size_t(43 - spectrumFirstKey);
            std::vector<float> prob(rows * keys, 0.0f), onset(rows * keys, 0.0f);
            for (std::size_t r = 20; r < 180; ++r) prob[r * keys + d3] = 0.9f;
            onset[20 * keys + d3] = 0.9f;
            auto typical = prob;
            bp::detail::trackMelody(typical.data(), onset.data(), rows, keys);
            bp::detail::trackMelody(prob.data(), onset.data(), rows, keys, 48.0f);
            ok &= check(litKeys(typical, 100).empty(), "trackMelody gives up a G2 for a typical voice");
            ok &= check(litKeys(prob, 100) == std::vector<std::size_t>{d3}, "trackMelody keeps a G2 for a low voice");
        }

        // A dead-steady note held for seconds is an instrument, not the singer; the same length with wobble stays.
        {
            const std::size_t longRows = 400;
            std::vector<float> prob(longRows * keys, 0.0f), onset(longRows * keys, 0.0f);
            for (std::size_t r = 0; r < longRows; ++r) prob[r * keys + a4] = 0.7f;
            bp::detail::trackMelody(prob.data(), onset.data(), longRows, keys);
            ok &= check(litKeys(prob, 200).empty(), "trackMelody gates a long perfectly steady note");

            std::fill(prob.begin(), prob.end(), 0.0f);
            for (std::size_t r = 0; r < longRows; ++r) {
                prob[r * keys + a4] = 0.7f;
                prob[r * keys + a4 + ((r / 5) % 2 ? 1 : -1)] = 0.3f;
            }
            bp::detail::trackMelody(prob.data(), onset.data(), longRows, keys);
            ok &= check(litKeys(prob, 200) == std::vector<std::size_t>{a4}, "trackMelody keeps a long wobbling note");
        }

        // Repeated notes on one pitch, each with its own onset, are not one dead-steady sustain.
        {
            const std::size_t longRows = 500;
            std::vector<float> prob(longRows * keys, 0.0f), onset(longRows * keys, 0.0f);
            for (std::size_t n = 0; n < 8; ++n) {
                const std::size_t start = 10 + n * 50;
                for (std::size_t r = start; r < start + 46; ++r) prob[r * keys + a4] = 0.7f;
                onset[start * keys + a4] = 0.9f;
            }
            bp::detail::trackMelody(prob.data(), onset.data(), longRows, keys);
            ok &= check(litKeys(prob, 10 + 3 * 50 + 20) == std::vector<std::size_t>{a4},
                        "trackMelody keeps repeated notes that each start with an onset");
        }

        // A quiet sung note is kept rather than lost to silence.
        {
            std::vector<float> prob(rows * keys, 0.0f), onset(rows * keys, 0.0f);
            for (std::size_t r = 20; r < 120; ++r) prob[r * keys + a4] = 0.32f;
            bp::detail::trackMelody(prob.data(), onset.data(), rows, keys);
            ok &= check(litKeys(prob, 70) == std::vector<std::size_t>{a4}, "trackMelody keeps a quiet sustained note");
        }

        // Weak, noisy activation never turns into a melody.
        {
            std::vector<float> prob(rows * keys, 0.0f), onset(rows * keys, 0.0f);
            for (std::size_t r = 0; r < rows; ++r) prob[r * keys + (r * 7) % keys] = 0.15f;
            bp::detail::trackMelody(prob.data(), onset.data(), rows, keys);
            bool none = true;
            for (std::size_t r = 0; r < rows; ++r) none &= litKeys(prob, r).empty();
            ok &= check(none, "trackMelody ignores weak scattered activation");
        }
    }

    // 4. End-to-end CoreML inference (builds with AUDIOROLL_BASIC_PITCH and the bundled nmp.mlmodelc).
#ifdef AUDIOROLL_WITH_BASIC_PITCH
    ok &= check(bp::available(), "CoreML Basic Pitch model loads");
    if (bp::available()) {
        // Silence yields no drawn notes.
        const auto silent = analyzeSpectrogram(std::vector<std::int16_t>(44100 * 2, 0), 44100, nullptr,
                                               StreamAnalysis::BasicPitch);
        ok &= check(!silent.empty(), "silence produces a valid empty grid");
        bool anySilent = false;
        for (std::size_t r = 0; r < silent.rows && !anySilent; ++r)
            for (int k = 0; k < audioroll::spectrumKeys; ++k)
                anySilent |= pitchedDrawn(silent, r, k);
        ok &= check(!anySilent, "silence draws no notes");

        // Cancellation returns empty grid.
        std::atomic<bool> cancel{true};
        const auto cancelled = analyzeSpectrogram(std::vector<std::int16_t>(44100 * 2, 0), 44100, &cancel,
                                                  StreamAnalysis::BasicPitch);
        ok &= check(cancelled.empty(), "cancellation returns empty grid");

        // Vibrato vocal-like tone on A4 (MIDI 69), 2.5 s at 44.1 kHz, slightly panned right.
        const auto vocal = renderTone(69, 44100, 2.5, 5.5, 0.35, 0.5, 1.0);
        const auto t0 = std::chrono::steady_clock::now();
        const auto grid = analyzeSpectrogram(vocal, 44100, nullptr, StreamAnalysis::BasicPitch);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        std::cout << "Basic Pitch CoreML analyzed 2.5s @ 44.1kHz in " << ms << " ms\n";

        ok &= check(!grid.empty(), "Basic Pitch returns non-empty grid for vibrato tone");
        const double a4 = drawnFraction(grid, 69, 0.25, 2.25);
        std::cout << "A4 drawn fraction: " << a4 << "\n";
        ok &= check(a4 > 0.7, "Basic Pitch detects vibrato vocal-like A4");
        ok &= check(!grid.contours.empty(), "Basic Pitch emits pitch contours for vibrato A4");
        {
            float lo = 999.0f, hi = -999.0f;
            for (const auto& c : grid.contours) {
                const float mid = c.pitch[c.pitch.size() / 2];
                if (std::abs(mid - 69.0f) > 1.0f) continue;
                for (float p : c.pitch) {
                    lo = std::min(lo, p);
                    hi = std::max(hi, p);
                }
            }
            std::cout << "A4 contour pitch span: " << lo << " .. " << hi << " (delta=" << (hi - lo) << " st)\n";
            ok &= check(lo < 68.85f && hi > 69.15f && (hi - lo) > 0.35f,
                        "CoreML contour centers on A4 and tracks vibrato motion");
        }

        {
            const auto lead = analyzeSpectrogram(vocal, 44100, nullptr, StreamAnalysis::BasicPitch);
            ok &= check(lead.vocal && !lead.vocal->empty(), "Basic Pitch carries a vocal grid beside the standard one");
            if (!lead.vocal) return 1;
            const auto& solo = *lead.vocal;
            ok &= check(solo.firstKey == lead.firstKey && solo.lastKey == lead.lastKey && solo.rows == lead.rows,
                        "vocal grid shares the standard grid's keyboard and length");
            const double kept = drawnFraction(solo, 69, 0.25, 2.25);
            std::cout << "vocal mode A4 drawn fraction: " << kept << " (standard " << drawnFraction(lead, 69, 0.25, 2.25) << ")\n";
            ok &= check(kept > 0.85, "vocal mode keeps the sung A4 as one held note");
            std::size_t extra = 0;
            for (std::size_t r = 0; r < solo.rows; ++r)
                for (int k = 0; k < audioroll::spectrumKeys; ++k)
                    if (k + spectrumFirstKey != 69) extra += solo.level[r * audioroll::spectrumKeys + std::size_t(k)] > 0;
            ok &= check(extra * 20 < solo.rows, "vocal mode leaves no ghosts around A4");
        }

        // Check stereo balance leans right (> 128).
        double balanceSum = 0.0;
        std::size_t balanceCount = 0;
        for (std::size_t r = std::size_t(0.5 / grid.hop); r < std::min(grid.rows, std::size_t(2.0 / grid.hop)); ++r) {
            if (grid.levelAt(r, 69) > 0) {
                balanceSum += grid.balanceAt(r, 69);
                ++balanceCount;
            }
        }
        ok &= check(balanceCount > 0 && (balanceSum / double(balanceCount)) > 140.0,
                    "stereo balance tracks right-panned A4");
    }
#endif

    return ok ? 0 : 1;
}
