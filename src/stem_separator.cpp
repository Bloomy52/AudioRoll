#include "stem_separator.hpp"

#include "analysis_dsp.hpp"

#include <algorithm>
#include <cmath>
#include <future>

namespace audioroll::stems {

namespace {

const std::vector<float>& hannWindow() {
    static const std::vector<float> window = [] {
        std::vector<float> w(fftSize);
        for (std::size_t i = 0; i < fftSize; ++i) w[i] = float(0.5 - 0.5 * std::cos(2.0 * pi * double(i) / double(fftSize)));
        return w;
    }();
    return window;
}

const Fft& fft() {
    static const Fft transform(fftSize);
    return transform;
}

// torch's "reflect" padding: mirrors about the edge sample without repeating it.
std::ptrdiff_t reflect(std::ptrdiff_t index, std::ptrdiff_t length) {
    if (length <= 1) return 0;
    const auto period = 2 * (length - 1);
    index %= period;
    if (index < 0) index += period;
    return index < length ? index : period - index;
}

std::size_t framesFor(std::size_t length) { return (length + fftHop - 1) / fftHop; }

} // namespace

bool available() { return detail::modelAvailable(); }

namespace detail {

void stft(const float* left, const float* right, std::size_t length, float* cac) {
    const auto frames = framesFor(length);
    const auto& window = hannWindow();
    const float scale = 1.0f / std::sqrt(float(fftSize));
    std::vector<Complex> buffer(fftSize);
    const float* channels[2] = {left, right};
    for (std::size_t c = 0; c < 2; ++c) {
        float* re = cac + (2 * c) * freqBins * frames;
        float* im = cac + (2 * c + 1) * freqBins * frames;
        for (std::size_t t = 0; t < frames; ++t) {
            for (std::size_t j = 0; j < fftSize; ++j) {
                // The signal is padded by 1.5 hops each side, then the centred STFT drops its two outer frames.
                const auto at = std::ptrdiff_t(t * fftHop + j) - std::ptrdiff_t(fftHop / 2 * 3);
                buffer[j] = Complex(channels[c][reflect(at, std::ptrdiff_t(length))] * window[j], 0.0f);
            }
            fft().run(buffer.data());
            for (std::size_t f = 0; f < freqBins; ++f) {
                re[f * frames + t] = buffer[f].real() * scale;
                im[f * frames + t] = buffer[f].imag() * scale;
            }
        }
    }
}

void istft(const float* cac, std::size_t length, float* left, float* right) {
    const auto frames = framesFor(length);
    const auto total = frames + 4; // Two silent frames either side, as the model's own inverse adds.
    const auto span = (total - 1) * fftHop + fftSize;
    const auto& window = hannWindow();
    const float scale = std::sqrt(float(fftSize)) / float(fftSize);

    std::vector<float> envelope(span, 0.0f);
    for (std::size_t k = 0; k < total; ++k)
        for (std::size_t j = 0; j < fftSize; ++j) envelope[k * fftHop + j] += window[j] * window[j];

    std::vector<Complex> buffer(fftSize);
    std::vector<float> signal(span);
    float* outputs[2] = {left, right};
    for (std::size_t c = 0; c < 2; ++c) {
        const float* re = cac + (2 * c) * freqBins * frames;
        const float* im = cac + (2 * c + 1) * freqBins * frames;
        std::fill(signal.begin(), signal.end(), 0.0f);
        for (std::size_t t = 0; t < frames; ++t) {
            // Inverse FFT of a real signal's half spectrum, by the forward FFT of its conjugate.
            for (std::size_t f = 0; f < freqBins; ++f) {
                const Complex bin(re[f * frames + t], -im[f * frames + t]);
                buffer[f] = bin;
                if (f > 0) buffer[fftSize - f] = std::conj(bin);
            }
            buffer[0] = Complex(buffer[0].real(), 0.0f);
            buffer[freqBins] = Complex(0.0f, 0.0f);
            fft().run(buffer.data());
            const auto start = (t + 2) * fftHop;
            for (std::size_t j = 0; j < fftSize; ++j) signal[start + j] += buffer[j].real() * scale * window[j];
        }
        // Signal sample n sits 1.5 hops of padding plus the centred transform's half window into the buffer.
        const auto offset = fftHop / 2 * 3 + fftSize / 2;
        for (std::size_t n = 0; n < length; ++n) {
            const auto e = envelope[n + offset];
            outputs[c][n] = e > 1e-11f ? signal[n + offset] / e : 0.0f;
        }
    }
}

bool separate(const std::vector<float>& left, const std::vector<float>& right, const CoreRunner& run,
              const std::atomic<bool>* cancel, const Progress& progress, std::vector<float>& outLeft,
              std::vector<float>& outRight) {
    const auto total = std::min(left.size(), right.size());
    outLeft.assign(total, 0.0f);
    outRight.assign(total, 0.0f);
    if (total == 0) return true;

    // The model sees a mix with its overall level and offset taken out, as the reference separator prepares it.
    double sum = 0.0, sumSquares = 0.0;
    for (std::size_t i = 0; i < total; ++i) {
        const double mono = 0.5 * (double(left[i]) + double(right[i]));
        sum += mono;
        sumSquares += mono * mono;
    }
    const double mean = sum / double(total);
    const double variance = std::max(0.0, sumSquares / double(total) - mean * mean);
    const double deviation = std::sqrt(variance);
    if (deviation < 1e-9) return true; // Silence has no voice in it.

    const std::size_t stride = segmentSamples * 3 / 4; // 25% overlap between chunks.
    std::vector<float> weight(segmentSamples);
    {
        const std::size_t half = segmentSamples / 2;
        for (std::size_t i = 0; i < segmentSamples; ++i)
            weight[i] = float(i < half ? i + 1 : segmentSamples - i);
        const float peak = *std::max_element(weight.begin(), weight.end());
        for (auto& w : weight) w /= peak;
    }

    std::vector<float> accLeft(total, 0.0f), accRight(total, 0.0f), accWeight(total, 0.0f);
    std::vector<float> mag(4 * freqBins * segmentFrames), vocalSpec(4 * freqBins * segmentFrames);
    std::vector<float> mix(2 * segmentSamples), vocalTime(2 * segmentSamples);
    std::vector<float> spectral(2 * segmentSamples);

    std::size_t chunks = 0;
    for (std::size_t offset = 0; offset < total; offset += stride) ++chunks;

    std::size_t done = 0;
    for (std::size_t offset = 0; offset < total; offset += stride, ++done) {
        if (cancel && cancel->load()) return false;
        if (progress) progress(double(done) / double(chunks));

        const auto length = std::min(segmentSamples, total - offset);
        const auto pad = (segmentSamples - length) / 2; // A short last chunk is centred in the segment.
        std::fill(mix.begin(), mix.end(), 0.0f);
        float* mixLeft = mix.data();
        float* mixRight = mix.data() + segmentSamples;
        for (std::size_t i = 0; i < length; ++i) {
            mixLeft[pad + i] = float((double(left[offset + i]) - mean) / deviation);
            mixRight[pad + i] = float((double(right[offset + i]) - mean) / deviation);
        }

        stft(mixLeft, mixRight, segmentSamples, mag.data());
        if (!run(mag.data(), mix.data(), vocalSpec.data(), vocalTime.data())) return false;
        istft(vocalSpec.data(), segmentSamples, spectral.data(), spectral.data() + segmentSamples);

        for (std::size_t i = 0; i < length; ++i) {
            const auto w = weight[i];
            const auto source = pad + i;
            accLeft[offset + i] += w * (spectral[source] + vocalTime[source]);
            accRight[offset + i] += w * (spectral[segmentSamples + source] + vocalTime[segmentSamples + source]);
            accWeight[offset + i] += w;
        }
    }
    if (progress) progress(1.0);

    for (std::size_t i = 0; i < total; ++i) {
        const double w = accWeight[i] > 0 ? double(accWeight[i]) : 1.0;
        outLeft[i] = float(double(accLeft[i]) / w * deviation + mean);
        outRight[i] = float(double(accRight[i]) / w * deviation + mean);
    }
    return true;
}

std::vector<float> resample(const std::vector<float>& in, double fromRate, double toRate, std::size_t outLength) {
    std::vector<float> out(outLength, 0.0f);
    if (in.empty() || outLength == 0) return out;

    const double step = fromRate / toRate;
    const double cutoff = std::min(1.0, toRate / fromRate) * 0.95;
    constexpr int halfCrossings = 8;
    const int halfTaps = int(std::ceil(halfCrossings / cutoff));
    const int taps = 2 * halfTaps;
    constexpr int phases = 512;

    // Windowed-sinc kernel sampled at `phases` sub-sample offsets and interpolated between them.
    std::vector<float> table(std::size_t(phases + 1) * std::size_t(taps));
    for (int p = 0; p <= phases; ++p) {
        const double frac = double(p) / double(phases);
        for (int t = 0; t < taps; ++t) {
            const double x = double(t - halfTaps + 1) - frac;
            const double u = x * cutoff;
            double w = 0.0;
            if (std::abs(u) < double(halfCrossings)) {
                const double sinc = std::abs(u) < 1e-9 ? 1.0 : std::sin(pi * u) / (pi * u);
                w = cutoff * sinc * (0.5 + 0.5 * std::cos(pi * u / double(halfCrossings)));
            }
            table[std::size_t(p) * std::size_t(taps) + std::size_t(t)] = float(w);
        }
    }

    const auto inLength = std::ptrdiff_t(in.size());
    for (std::size_t i = 0; i < outLength; ++i) {
        const double center = double(i) * step;
        const auto base = std::ptrdiff_t(std::floor(center));
        const double position = (center - double(base)) * phases;
        const auto phase = std::min(int(position), phases - 1);
        const float mixFrac = float(position - double(phase));
        const float* a = &table[std::size_t(phase) * std::size_t(taps)];
        const float* b = a + taps;
        double sum = 0.0;
        for (int t = 0; t < taps; ++t) {
            const auto index = base + t - halfTaps + 1;
            if (index < 0 || index >= inLength) continue;
            sum += double(a[t] + (b[t] - a[t]) * mixFrac) * double(in[std::size_t(index)]);
        }
        out[i] = float(sum);
    }
    return out;
}

std::vector<std::int16_t> separateVocalsWith(const CoreRunner& run, const std::vector<std::int16_t>& stereo,
                                             unsigned rate, const std::atomic<bool>* cancel,
                                             const Progress& progress) {
    const std::size_t frames = stereo.size() / 2;
    if (frames == 0 || rate < 8000) return {};

    std::vector<float> left(frames), right(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        left[i] = float(stereo[2 * i]) / 32768.0f;
        right[i] = float(stereo[2 * i + 1]) / 32768.0f;
    }

    const bool resampled = rate != sampleRate;
    if (resampled) {
        const auto target = std::size_t(std::llround(double(frames) * double(sampleRate) / double(rate)));
        auto l = std::async(std::launch::async, [&] { return resample(left, double(rate), double(sampleRate), target); });
        right = resample(right, double(rate), double(sampleRate), target);
        left = l.get();
    }
    if (cancel && cancel->load()) return {};

    std::vector<float> vocalLeft, vocalRight;
    if (!separate(left, right, run, cancel, progress, vocalLeft, vocalRight)) return {};

    if (resampled) {
        auto l = std::async(std::launch::async, [&] { return resample(vocalLeft, double(sampleRate), double(rate), frames); });
        vocalRight = resample(vocalRight, double(sampleRate), double(rate), frames);
        vocalLeft = l.get();
    }

    std::vector<std::int16_t> pcm(frames * 2);
    const auto toPcm = [](float v) { return std::int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); };
    for (std::size_t i = 0; i < frames; ++i) {
        pcm[2 * i] = toPcm(vocalLeft[i]);
        pcm[2 * i + 1] = toPcm(vocalRight[i]);
    }
    return pcm;
}

} // namespace detail

std::vector<std::int16_t> separateVocals(const std::vector<std::int16_t>& stereo, unsigned rate,
                                         const std::atomic<bool>* cancel, const Progress& progress) {
    if (!available()) return {};
    return detail::separateVocalsWith(detail::runCore, stereo, rate, cancel, progress);
}

} // namespace audioroll::stems
