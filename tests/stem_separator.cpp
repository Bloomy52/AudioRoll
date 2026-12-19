#include "stem_separator.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iostream>
#include <random>
#include <vector>

namespace {

namespace stems = audioroll::stems;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

std::vector<float> noise(std::size_t n, unsigned seed, float gain = 0.3f) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dist(-gain, gain);
    std::vector<float> v(n);
    for (auto& s : v) s = dist(rng);
    return v;
}

// The largest difference away from the ends: the model's own transform pair, which this reproduces, is only exact
// inside a segment (its outer frames are dropped), and the chunked pipeline weights the ends down for that reason.
float maxDiff(const std::vector<float>& a, const std::vector<float>& b, std::size_t edge = 2048) {
    float worst = 0;
    for (std::size_t i = edge; i + edge < std::min(a.size(), b.size()); ++i) worst = std::max(worst, std::abs(a[i] - b[i]));
    return worst;
}

std::vector<std::int16_t> noisePcm(std::size_t frames) {
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> dist(-8000, 8000);
    std::vector<std::int16_t> pcm(frames * 2);
    for (auto& s : pcm) s = std::int16_t(dist(rng));
    return pcm;
}

// A model that "separates" nothing: its vocal spectrogram is the mix's own, and its time branch is silent. Whatever the
// chunking, normalising and transforms do around it, what comes out must be what went in.
bool identityCore(const float* mag, const float*, float* vocalSpec, float* vocalTime) {
    std::memcpy(vocalSpec, mag, 4 * stems::freqBins * stems::segmentFrames * sizeof(float));
    std::fill(vocalTime, vocalTime + 2 * stems::segmentSamples, 0.0f);
    return true;
}

bool testTransformRoundTrip() {
    const auto n = stems::segmentSamples;
    // The model's transform drops the Nyquist bin, so a signal must have none to come back whole; real audio doesn't.
    const auto smooth = [](std::vector<float> v) {
        for (std::size_t i = v.size(); i-- > 1;) v[i] = 0.5f * (v[i] + v[i - 1]);
        return v;
    };
    const auto left = smooth(noise(n, 1)), right = smooth(noise(n, 2));
    std::vector<float> cac(4 * stems::freqBins * stems::segmentFrames);
    stems::detail::stft(left.data(), right.data(), n, cac.data());
    std::vector<float> backLeft(n), backRight(n);
    stems::detail::istft(cac.data(), n, backLeft.data(), backRight.data());
    std::cerr << "round trip max error " << maxDiff(left, backLeft) << ", " << maxDiff(right, backRight) << '\n';
    return check(maxDiff(left, backLeft) < 2e-4f && maxDiff(right, backRight) < 2e-4f, "STFT then iSTFT restores the signal");
}

bool testStftMatchesTone() {
    // A sine at an exact bin: its energy lands in that bin and the transform is scaled by 1/sqrt(n).
    const auto n = stems::segmentSamples;
    const std::size_t bin = 100;
    std::vector<float> tone(n);
    for (std::size_t i = 0; i < n; ++i)
        tone[i] = float(std::sin(2.0 * 3.14159265358979323846 * double(bin) * double(i) / double(stems::fftSize)));
    std::vector<float> cac(4 * stems::freqBins * stems::segmentFrames);
    stems::detail::stft(tone.data(), tone.data(), n, cac.data());
    const auto at = [&](std::size_t f, std::size_t t) {
        const float re = cac[f * stems::segmentFrames + t], im = cac[(stems::freqBins + f) * stems::segmentFrames + t];
        return std::hypot(re, im);
    };
    const float peak = at(bin, 100);
    // |X[bin]| = sum(window) / 2 / sqrt(n) = n / 4 / sqrt(n) for a unit sine and a Hann window.
    const float expected = float(stems::fftSize) / 4.0f / std::sqrt(float(stems::fftSize));
    return check(std::abs(peak - expected) < 0.01f * expected, "tone energy sits in its bin at the expected scale") &&
           check(at(bin + 10, 100) < 0.01f * peak, "and nowhere far from it");
}

bool testIdentityPipeline(unsigned rate, double seconds, const char* name) {
    const std::size_t frames = std::size_t(seconds * rate);
    std::vector<std::int16_t> pcm(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = double(i) / rate;
        pcm[2 * i] = std::int16_t(9000 * std::sin(2 * 3.14159265358979323846 * 440.0 * t) + 3000 * std::sin(2 * 3.14159265358979323846 * 1250.0 * t));
        pcm[2 * i + 1] = std::int16_t(7000 * std::sin(2 * 3.14159265358979323846 * 330.0 * t + 0.4) + 2000 * std::sin(2 * 3.14159265358979323846 * 3100.0 * t));
    }
    std::vector<double> progress;
    const auto out = stems::detail::separateVocalsWith(identityCore, pcm, rate, nullptr,
                                                        [&](double p) { progress.push_back(p); });
    if (!check(out.size() == pcm.size(), name)) return false;
    double error = 0, energy = 0;
    // Skip the resampler's edge, where the kernel runs off the signal.
    const std::size_t edge = rate / 50;
    for (std::size_t i = edge; i + edge < frames; ++i)
        for (int c = 0; c < 2; ++c) {
            const double d = double(out[2 * i + std::size_t(c)]) - double(pcm[2 * i + std::size_t(c)]);
            error += d * d;
            energy += double(pcm[2 * i + std::size_t(c)]) * double(pcm[2 * i + std::size_t(c)]);
        }
    const double snr = 10 * std::log10(energy / std::max(error, 1e-9));
    std::cerr << name << ": identity SNR " << snr << " dB, " << progress.size() << " progress calls\n";
    return check(snr > (rate == stems::sampleRate ? 60.0 : 35.0), name) &&
           check(!progress.empty() && progress.back() == 1.0 && std::is_sorted(progress.begin(), progress.end()),
                 "progress runs up to 1");
}

bool testCancel() {
    const auto pcm = noisePcm(stems::sampleRate * 20);
    std::atomic<bool> cancel{false};
    int calls = 0;
    const auto out = stems::detail::separateVocalsWith(
        [&](const float* mag, const float* mix, float* spec, float* time) {
            if (++calls == 2) cancel = true;
            return identityCore(mag, mix, spec, time);
        },
        pcm, stems::sampleRate, &cancel, {});
    return check(out.empty() && calls == 2, "cancelling stops the separation between chunks");
}

bool testFailureAndSilence() {
    const auto pcm = noisePcm(stems::sampleRate * 3);
    const auto failed = stems::detail::separateVocalsWith(
        [](const float*, const float*, float*, float*) { return false; }, pcm, stems::sampleRate, nullptr, {});
    const std::vector<std::int16_t> silence(stems::sampleRate * 2, 0);
    const auto quiet = stems::detail::separateVocalsWith(identityCore, silence, stems::sampleRate, nullptr, {});
    return check(failed.empty(), "a failing model gives no stem") &&
           check(quiet.size() == silence.size() && std::all_of(quiet.begin(), quiet.end(), [](auto s) { return s == 0; }),
                 "silence stays silent");
}

bool testResampleLength() {
    const auto in = noise(48000, 3);
    const auto out = stems::detail::resample(in, 48000, 44100, 44100);
    const auto back = stems::detail::resample(out, 44100, 48000, 48000);
    return check(out.size() == 44100 && back.size() == 48000, "resampling gives the length asked for");
}

bool testAvailability() {
    // Whatever the build, asking must be safe; and a build with the model must run it end to end.
    if (!stems::available()) {
        std::cerr << "stem separation model not built in; skipping the model run\n";
        return check(stems::separateVocals(std::vector<std::int16_t>(88200, 100), 44100).empty(),
                     "without a model there is no stem");
    }
    const std::size_t frames = stems::sampleRate * 9; // More than one chunk.
    std::vector<std::int16_t> pcm(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = double(i) / stems::sampleRate;
        const auto v = std::int16_t(8000 * std::sin(2 * 3.14159265358979323846 * 220.0 * t));
        pcm[2 * i] = pcm[2 * i + 1] = v;
    }
    const auto stem = stems::separateVocals(pcm, stems::sampleRate);
    return check(stem.size() == pcm.size(), "the model's stem is as long as the audio");
}

} // namespace

int main() {
    bool ok = true;
    ok &= testTransformRoundTrip();
    ok &= testStftMatchesTone();
    ok &= testIdentityPipeline(44100, 20.0, "44.1 kHz audio comes through the chunked pipeline unchanged");
    ok &= testIdentityPipeline(48000, 9.0, "48 kHz audio comes back at its own rate");
    ok &= testCancel();
    ok &= testFailureAndSilence();
    ok &= testResampleLength();
    ok &= testAvailability();
    if (ok) std::cout << "stem separator tests passed\n";
    return ok ? 0 : 1;
}
