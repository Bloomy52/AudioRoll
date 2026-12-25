#include "spectrogram.hpp"

#include "aer.hpp"
#include "analysis_dsp.hpp"
#include "basic_pitch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace audioroll {

namespace {

// Low notes sit a fraction of a hertz apart and need a long look to be told apart; high notes would just smear in
// time under one, so each register gets a window of its own.
struct BandSpec {
    int first, last;
    double seconds;
};
constexpr BandSpec bandSpecs[] = {{24, 47, 0.256}, {48, 71, 0.128}, {72, 107, 0.064}};

// What a key reads out of a window's spectrum: the bins within a quarter-tone of it, or, when the bins are coarser
// than that, the spectrum interpolated at its exact pitch.
struct KeyBins {
    std::size_t low = 0, high = 0; // Bins fully inside the key's span, if any.
    std::size_t near = 0;
    float frac = 0;
    bool reachable = false;
};

struct Window {
    std::size_t size = 0;
    std::unique_ptr<Fft> fft;
    std::vector<float> taper;
    float scale = 0; // Turns a bin's size into the amplitude of the sine behind it, as a share of full scale.
    std::vector<KeyBins> keys;
};

// Each band is heard twice: through its own window, which tells the keys apart, and through one half as long,
// which tells when they sound. A key is only as loud as the quieter of the two, so a note is lit where it is and when
// it is, instead of fading in half a long window early and out half a window late.
struct Band {
    int first = 0, last = 0;
    Window wide, narrow;
};

Window makeWindow(std::size_t size, int first, int last, unsigned rate, int divisions = 1) {
    Window window;
    window.size = size;
    window.fft = std::make_unique<Fft>(size);
    window.taper.resize(size);
    double sum = 0;
    for (std::size_t i = 0; i < size; ++i) {
        window.taper[i] = float(0.5 - 0.5 * std::cos(2 * pi * double(i) / double(size)));
        sum += window.taper[i];
    }
    window.scale = float(2.0 / sum / 32768.0);
    for (int index = 0; index < (last - first + 1) * divisions; ++index) {
        const auto key = first + double(index) / divisions;
        const auto pitch = 440.0 * std::pow(2.0, (key - 69) / 12.0);
        const auto binsPerHz = double(size) / rate;
        KeyBins bins;
        const auto at = pitch * binsPerHz;
        const auto low = pitch * std::pow(2.0, -1 / 24.0) * binsPerHz, high = pitch * std::pow(2.0, 1 / 24.0) * binsPerHz;
        bins.reachable = std::ceil(high) < double(size / 2);
        bins.low = std::size_t(std::max(1.0, std::ceil(low)));
        bins.high = std::size_t(std::max(0.0, std::floor(high)));
        // Detailed analysis samples a fine log-frequency grid. Its dictionary models the same interpolated bins.
        if (divisions != 1) bins.high = 0;
        bins.near = std::size_t(std::max(1.0, std::floor(at)));
        bins.frac = float(at - std::floor(at));
        window.keys.push_back(bins);
    }
    return window;
}

Band makeBand(const BandSpec& spec, unsigned rate) {
    std::size_t size = 256;
    // The power of two nearest the window length, on a log scale.
    while (double(size) * std::sqrt(2.0) < spec.seconds * rate) size <<= 1;
    Band band;
    band.first = spec.first;
    band.last = spec.last;
    band.wide = makeWindow(size, spec.first, spec.last, rate);
    band.narrow = makeWindow(std::max<std::size_t>(128, size / 2), spec.first, spec.last, rate);
    return band;
}

// Tilts the decibels up toward the treble: music piles its energy into the bass, and without this the top octaves
// would read as dark even when they carry the tune.
constexpr double tiltPerOctave = 2.5;
constexpr double silenceDb = -120;
constexpr double dynamicRange = 48; // Decibels below the loud end that still show.
constexpr std::uint8_t trackedNoteLevel = 125; // Quietest retained detailed note, above the roll's opacity floor.
// How hard a key is pushed down for being quieter than a neighbour. A window cannot tell a note from the pitch beside
// it, so a tone lights its neighbours too; this pulls each of those below the tone as far again as it already is.
constexpr double sharpening = 1.5;

struct Scratch {
    std::vector<Complex> buffer;
    std::vector<float> noiseBins;
    std::array<float, spectrumKeys> left{}, right{};
};

// The power at each of a band's keys in one window around `centre` (a frame index), left and right, into `left` and
// `right` (indexed from the band's first key). Amplitudes are scaled alike, so two windows can be compared.
void listen(const Window& window, int keys, const Pcm& pcm, std::size_t centre,
            std::vector<Complex>& z, float* leftOut, float* rightOut) {
    z.assign(window.size, Complex(0, 0));
    const auto half = window.size / 2;
    // Left in the real part and right in the imaginary part: one transform gives both spectra.
    for (std::size_t i = 0; i < window.size; ++i) {
        const auto at = centre + i;
        if (at < half) continue;
        const auto frame = pcm.at(at - half);
        if (frame >= pcm.frames) continue;
        z[i] = Complex(window.taper[i] * float(pcm.stereo[2 * frame]), window.taper[i] * float(pcm.stereo[2 * frame + 1]));
    }
    window.fft->run(z.data());

    const auto power = [&](std::size_t bin, float& left, float& right) {
        const auto a = z[bin], b = std::conj(z[(window.size - bin) % window.size]);
        const auto sum = (a + b) * 0.5f, diff = (a - b) * 0.5f;
        left = sum.real() * sum.real() + sum.imag() * sum.imag();
        right = diff.real() * diff.real() + diff.imag() * diff.imag(); // |(a-b)/2i| = |a-b|/2.
    };
    const auto scale = window.scale * window.scale;
    for (int key = 0; key < keys; ++key) {
        const auto& bins = window.keys[std::size_t(key)];
        float bestLeft = 0, bestRight = 0;
        if (bins.reachable) {
            if (bins.high >= bins.low + 1) {
                // Several bins in the key: their average, not their peak. The peak of more bins is louder for
                // noise alone, which would paint the keys with more bins brighter than their neighbours.
                for (auto bin = bins.low; bin <= bins.high; ++bin) {
                    float left, right;
                    power(bin, left, right);
                    bestLeft += left, bestRight += right;
                }
                const auto count = float(bins.high - bins.low + 1);
                bestLeft /= count, bestRight /= count;
            } else {
                float l0, r0, l1, r1;
                power(bins.near, l0, r0);
                power(bins.near + 1, l1, r1);
                bestLeft = l0 + (l1 - l0) * bins.frac;
                bestRight = r0 + (r1 - r0) * bins.frac;
            }
        }
        leftOut[key] = bestLeft * scale;
        rightOut[key] = bestRight * scale;
    }
}

constexpr int percussionFeatureStride = percussionBands * 2 + 1; // Noise powers, spectral positions, audio power.

// A separate, short-window measurement preserves audible impacts and noise independently of pitched notes.
// Median bin power rejects narrow tonal peaks. This describes transient/noise evidence, not isolated drum stems.
struct PercussionAnalyzer {
    Window window;
    std::array<std::pair<std::size_t, std::size_t>, percussionBands> ranges{};
    std::vector<float> spectralPosition;

    explicit PercussionAnalyzer(unsigned rate) {
        std::size_t size = 256;
        while (double(size) * std::sqrt(2.0) < 0.046 * rate) size <<= 1;
        window = makeWindow(size, spectrumFirstKey, spectrumFirstKey, rate);
        spectralPosition.resize(size / 2);
        const double edges[] = {40, 200, 2500, rate * 0.49};
        for (int band = 0; band < percussionBands; ++band) {
            const auto low = std::max<std::size_t>(1, std::size_t(std::ceil(edges[band] * size / rate)));
            const auto high = std::min(size / 2, std::size_t(std::ceil(edges[band + 1] * size / rate)));
            ranges[std::size_t(band)] = {low, high};
            for (auto bin = low; bin < high; ++bin) {
                const auto hz = double(bin) * rate / size;
                spectralPosition[bin] = float(std::clamp(std::log(hz / edges[band]) /
                                                         std::log(edges[band + 1] / edges[band]), 0.0, 1.0));
            }
        }
    }

    void row(const Pcm& pcm, std::size_t centre, Scratch& scratch, float* out) const {
        listen(window, 0, pcm, centre, scratch.buffer, nullptr, nullptr);
        double total = 0;
        const auto scale = window.scale * window.scale * 0.5f;
        const auto powerAt = [&](std::size_t bin) {
            const auto a = scratch.buffer[bin], b = std::conj(scratch.buffer[window.size - bin]);
            return (std::norm((a + b) * 0.5f) + std::norm((a - b) * 0.5f));
        };
        for (int band = 0; band < percussionBands; ++band) {
            const auto [low, high] = ranges[std::size_t(band)];
            auto& bins = scratch.noiseBins;
            bins.clear();
            for (auto bin = low; bin < high; ++bin) {
                const auto power = powerAt(bin);
                bins.push_back(power);
                total += power * scale;
            }
            if (bins.empty()) { out[band] = 0; out[percussionBands + band] = 0.5f; continue; }
            const auto middle = bins.begin() + bins.size() / 2;
            std::nth_element(bins.begin(), middle, bins.end());
            out[band] = *middle * float(bins.size()) * scale;
            // Cap narrow peaks so a melodic note does not decide the apparent drum's position. Weighted log
            // frequency gives darker/brighter impacts different display notes within each band's register.
            const auto cap = *middle * 4;
            double weight = 0, position = 0;
            for (auto bin = low; bin < high; ++bin) {
                const auto amount = std::min(powerAt(bin), cap);
                weight += amount;
                position += amount * spectralPosition[bin];
            }
            out[percussionBands + band] = weight > 0 ? float(position / weight) : 0.5f;
        }
        out[percussionFeatureStride - 1] = float(total);
    }
};

void finishPercussion(Spectrogram& grid, const std::vector<float>& features, const std::atomic<bool>* cancel) {
    constexpr auto stride = percussionFeatureStride;
    std::vector<float> amplitudes;
    amplitudes.reserve(grid.rows * percussionBands);
    float audioPeak = 0;
    for (std::size_t row = 0; row < grid.rows; ++row) {
        if (cancel && cancel->load()) return;
        for (int band = 0; band < percussionBands; ++band)
            amplitudes.push_back(std::sqrt(features[row * stride + std::size_t(band)]));
        audioPeak = std::max(audioPeak, std::sqrt(features[row * stride + stride - 1]));
        for (int band = 0; band < percussionBands; ++band)
            grid.percussionKey[row * percussionBands + std::size_t(band)] = std::uint8_t(48 + band * 24);
    }
    // Avoid magnifying quantization and Hann sidelobes into a percussion performance in a purely tonal signal.
    const auto floor = std::max(1e-7f, audioPeak * 0.00316f);
    amplitudes.erase(std::remove_if(amplitudes.begin(), amplitudes.end(), [&](float v) { return v <= floor; }), amplitudes.end());
    if (amplitudes.empty()) return;
    const auto top = amplitudes.begin() + std::min(amplitudes.size() - 1, std::size_t(amplitudes.size() * 0.99));
    std::nth_element(amplitudes.begin(), top, amplitudes.end());
    const auto reference = *top;
    const auto lookback = std::max<std::size_t>(1, std::size_t(std::lround(0.04 / grid.hop)));
    const auto release = float(std::exp(-grid.hop / 0.035));
    const auto retrigger = std::max<std::size_t>(1, std::size_t(std::lround(0.06 / grid.hop)));
    for (int band = 0; band < percussionBands; ++band) {
        float held = 0;
        int key = 48 + band * 24;
        std::size_t lastHit = 0;
        for (std::size_t row = 0; row < grid.rows; ++row) {
            if (cancel && cancel->load()) return;
            const auto at = row * stride + std::size_t(band);
            const auto amplitude = std::sqrt(features[at]);
            float shown = 0;
            float attack = 0;
            if (amplitude > floor) {
                const auto previous = row >= lookback ? std::sqrt(features[(row - lookback) * stride + std::size_t(band)]) : 0;
                const auto level = std::clamp((20 * std::log10(amplitude / reference) + 42) / 42, 0.0f, 1.0f);
                const auto riseDb = 20 * std::log10(amplitude / std::max(floor, previous));
                attack = std::clamp((riseDb - 3) / 9, 0.0f, 1.0f);
                shown = level * (0.18f + 0.82f * attack);
            }
            const bool newHit = shown > 0.1f && (held < 0.08f ||
                                 (row - lastHit >= retrigger && attack >= 0.35f && shown > held * 1.25f));
            if (newHit) {
                // A little offline lookahead hears the attack rather than just the first sliver of its FFT
                // window. Keep its note fixed through the release; a continuing sound needs a meaningful
                // timbral change before another detected attack can move it.
                double weight = 0, position = 0;
                const auto end = std::min(grid.rows, row + std::max<std::size_t>(1, lookback * 3 / 4) + 1);
                for (auto sample = row; sample < end; ++sample) {
                    const auto amount = features[sample * stride + std::size_t(band)];
                    weight += amount;
                    position += amount * features[sample * stride + percussionBands + std::size_t(band)];
                }
                const auto centre = weight > 0 ? std::clamp(position / weight, 0.0, 1.0) : 0.5;
                const auto candidate = 36 + band * 24 + int(std::lround(centre * 23));
                if (held < 0.08f || std::abs(candidate - key) >= 2) key = candidate;
                lastHit = row;
            }
            held = std::max(shown, held * release);
            grid.percussion[row * percussionBands + std::size_t(band)] = std::uint8_t(std::lround(255 * held));
            grid.percussionKey[row * percussionBands + std::size_t(band)] = std::uint8_t(key);
        }
    }
}

// One row: the spectrum at every key around `centre` (a frame index), as decibels and as share of the sound on the
// right.
void analyzeRow(const std::vector<Band>& bands, const Pcm& pcm, std::size_t centre,
                Scratch& scratch, float* db, std::uint8_t* balance) {
    for (const auto& band : bands) {
        const auto keys = band.last - band.first + 1;
        std::array<float, spectrumKeys> shortLeft, shortRight;
        listen(band.wide, keys, pcm, centre, scratch.buffer, scratch.left.data(), scratch.right.data());
        listen(band.narrow, keys, pcm, centre, scratch.buffer, shortLeft.data(), shortRight.data());
        for (int key = 0; key < keys; ++key) {
            const auto cell = std::size_t(band.first + key - spectrumFirstKey);
            const auto at = std::size_t(key);
            // Where the sound sits comes from the wide window, which hears this key alone.
            const auto left = scratch.left[at], right = scratch.right[at];
            const auto total = std::min(left + right, shortLeft[at] + shortRight[at]);
            const auto amplitude = std::sqrt(total * 0.5f);
            const auto tilt = tiltPerOctave * (band.first + key - spectrumFirstKey) / 12.0;
            db[cell] = amplitude > 1e-7f ? float(std::max(silenceDb, 20 * std::log10(double(amplitude)) + tilt)) : float(silenceDb);
            const auto l = std::sqrt(left), r = std::sqrt(right);
            balance[cell] = std::uint8_t(l + r > 0 ? std::lround(255 * r / (l + r)) : 128);
        }
    }
}

// Fit overlapping harmonic spectra jointly, rather than interpreting every partial as another note. A small
// dictionary covers bright, mellow, odd-harmonic and nearly sinusoidal sounds. The sparse nonnegative fit can
// assign an independently sounding octave its own energy; it does not simply erase multiples of lower notes.
constexpr int detailedDivisions = 3;
constexpr int detailedLastKey = 119; // Extra octave is evidence for harmonics, not another displayed octave.
constexpr int detailedBins = (detailedLastKey - spectrumFirstKey + 1) * detailedDivisions;
// Bass timing: below this key a channel's own short-window fundamental can trim notes held open by shared
// harmonics. The gate applies only when the fundamental carries at least bassFundamentalShare of the fitted power,
// and ramps from absent to present as the short/long fundamental ratio rises.
constexpr int bassLastKey = 47;
constexpr float bassFundamentalShare = 0.04f, bassAbsent = 0.05f, bassPresent = 0.30f;

double frequency(double key) { return 440.0 * std::pow(2.0, (key - 69) / 12); }

double hannResponse(double x) {
    const auto sinc = [](double v) { return std::abs(v) < 1e-8 ? 1.0 : std::sin(pi * v) / (pi * v); };
    return std::abs(sinc(x) + 0.5 * (sinc(x - 1) + sinc(x + 1)));
}

struct PartialBin {
    int index;
    float weight;
};

struct NoteTemplate {
    int key;
    std::vector<PartialBin> bins;
};

struct DetailedAnalyzer {
    std::vector<Window> windows;
    std::vector<Window> timingWindows;
    std::array<int, detailedBins> windowAt{};
    std::vector<NoteTemplate> notes;
    std::vector<float> overlaps; // notes * notes: how much each template looks like each other one (their dot product).

    explicit DetailedAnalyzer(unsigned rate) {
        const BandSpec specs[] = {{24, 47, 0.512}, {48, 71, 0.256}, {72, 119, 0.128}};
        for (const auto& spec : specs) {
            std::size_t size = 256;
            while (double(size) * std::sqrt(2.0) < spec.seconds * rate) size <<= 1;
            for (int bin = (spec.first - spectrumFirstKey) * detailedDivisions;
                 bin < (spec.last - spectrumFirstKey + 1) * detailedDivisions; ++bin)
                windowAt[std::size_t(bin)] = int(windows.size());
            windows.push_back(makeWindow(size, spec.first, spec.last, rate, detailedDivisions));
            timingWindows.push_back(makeWindow(std::max<std::size_t>(128, size / 4), spec.first, spec.last, rate,
                                               detailedDivisions));
        }
        std::array<double, detailedBins> binHz{};
        for (int bin = 0; bin < detailedBins; ++bin)
            binHz[std::size_t(bin)] = frequency(spectrumFirstKey + double(bin) / detailedDivisions);
        for (int key = 0; key < spectrumKeys; ++key) {
            // Put rich spectra before the pure-tone fallback. All are unit norm, so the L1 penalty favours one
            // harmonic explanation over several unrelated pure tones without imposing a polyphony limit.
            for (int shape = 0; shape < 6; ++shape) {
                NoteTemplate note{key, {}};
                std::array<float, detailedBins> values{};
                const double slopes[] = {0.7, 1.2, 2.0, 0.7, 1.5, 0};
                for (int harmonic = 1; harmonic <= (shape == 5 ? 1 : 16); ++harmonic) {
                    if ((shape == 3 || shape == 4) && harmonic % 2 == 0) continue;
                    const auto hz = frequency(spectrumFirstKey + key) * harmonic;
                    if (hz >= rate * 0.49) break;
                    const auto amplitude = std::pow(double(harmonic), -slopes[shape]);
                    for (int bin = 0; bin < detailedBins; ++bin) {
                        const auto& window = windows[std::size_t(windowAt[std::size_t(bin)])];
                        const auto at = binHz[std::size_t(bin)] * window.size / rate;
                        if (at + 1 >= window.size / 2) continue;
                        const auto partial = hz * window.size / rate;
                        if (std::abs(at - partial) > 3) continue;
                        const auto low = std::floor(at), frac = at - low;
                        const auto a = hannResponse(low - partial), b = hannResponse(low + 1 - partial);
                        values[std::size_t(bin)] += float(amplitude * std::sqrt((1 - frac) * a * a + frac * b * b));
                    }
                }
                double norm = 0;
                for (const auto v : values) norm += v * v;
                norm = std::sqrt(norm);
                if (norm == 0) continue;
                for (int bin = 0; bin < detailedBins; ++bin) {
                    if (values[std::size_t(bin)] > norm * 0.005)
                        note.bins.push_back({bin, float(values[std::size_t(bin)] / norm)});
                }
                // Renormalize after dropping negligible sidelobes.
                double kept = 0;
                for (const auto& bin : note.bins) kept += bin.weight * bin.weight;
                for (auto& bin : note.bins) bin.weight /= float(std::sqrt(kept));
                notes.push_back(std::move(note));
            }
        }
        overlaps.resize(notes.size() * notes.size());
        for (std::size_t a = 0; a < notes.size(); ++a) {
            std::array<float, detailedBins> dense{};
            for (const auto& bin : notes[a].bins) dense[std::size_t(bin.index)] = bin.weight;
            for (std::size_t b = a; b < notes.size(); ++b) {
                float dot = 0;
                for (const auto& bin : notes[b].bins) dot += bin.weight * dense[std::size_t(bin.index)];
                overlaps[a * notes.size() + b] = overlaps[b * notes.size() + a] = dot;
            }
        }
    }

    void fit(const std::array<float, detailedBins>& power, std::array<float, spectrumKeys>& energy,
             std::array<float, spectrumKeys>& evidence, std::vector<float>& coefficients,
             std::vector<float>& matches) const {
        std::array<float, detailedBins> residual{};
        std::array<float, detailedBins> contrast{};
        float peak = 0;
        std::array<float, detailedBins> amplitude;
        for (int bin = 0; bin < detailedBins; ++bin) amplitude[std::size_t(bin)] = std::sqrt(power[std::size_t(bin)]);
        // Broad, unpitched energy (cymbals, snare noise) is not evidence of a keyboard full of notes. `around` holds the
        // amplitudes within nine bins in order, kept so as the bin moves along.
        std::array<float, 20> around;
        int count = 0;
        const auto enter = [&](float value) {
            int at = count++;
            for (; at > 0 && around[std::size_t(at - 1)] > value; --at)
                around[std::size_t(at)] = around[std::size_t(at - 1)];
            around[std::size_t(at)] = value;
        };
        const auto leave = [&](float value) {
            int at = 0;
            while (at + 1 < count && around[std::size_t(at)] < value) ++at;
            for (--count; at < count; ++at) around[std::size_t(at)] = around[std::size_t(at + 1)];
        };
        for (int bin = 0; bin < 9; ++bin) enter(amplitude[std::size_t(bin)]);
        for (int bin = 0; bin < detailedBins; ++bin) {
            if (bin >= 10) leave(amplitude[std::size_t(bin - 10)]);
            if (bin + 9 < detailedBins) enter(amplitude[std::size_t(bin + 9)]);
            const auto own = amplitude[std::size_t(bin)];
            const auto value = std::max(0.0f, own - 0.85f * around[std::size_t(count / 4)]);
            contrast[std::size_t(bin)] = own / std::max(1e-7f, around[std::size_t(count / 2)]);
            residual[std::size_t(bin)] = value;
            peak = std::max(peak, value);
        }
        energy.fill(0);
        evidence.fill(0);
        if (peak < 1e-7f) return;
        coefficients.assign(notes.size(), 0);
        const auto penalty = peak * 0.045f;
        // How well each template matches what is left of the spectrum. Changing one note's coefficient changes the others'
        // matches by their overlap with it, so the spectrum itself is only looked at once. Most notes stay at zero,
        // and those cost a comparison per pass.
        const auto size = notes.size();
        matches.resize(size);
        for (std::size_t n = 0; n < size; ++n) {
            float dot = 0;
            for (const auto& bin : notes[n].bins) dot += bin.weight * residual[std::size_t(bin.index)];
            matches[n] = dot;
        }
        for (int pass = 0; pass < 28; ++pass) {
            float change = 0;
            for (std::size_t n = 0; n < size; ++n) {
                const auto index = pass % 2 ? size - 1 - n : n;
                const auto old = coefficients[index];
                const auto value = std::max(0.0f, old + matches[index] - penalty);
                const auto delta = value - old;
                if (delta == 0) continue;
                coefficients[index] = value;
                change = std::max(change, std::abs(delta));
                const auto* overlap = &overlaps[index * size];
                auto* match = matches.data();
                for (std::size_t other = 0; other < size; ++other) match[other] -= delta * overlap[other];
            }
            if (change < peak * 0.001f) break;
        }
        for (std::size_t n = 0; n < notes.size(); ++n)
            energy[std::size_t(notes[n].key)] += coefficients[n] * coefficients[n];
        // Relative song brightness must never turn an all-noise recording into a bright chord. A note needs a
        // prominent fundamental or at least two prominent overtones, measured against its local spectral floor.
        for (int key = 0; key < spectrumKeys; ++key) {
            int supported = 0;
            bool fundamental = false;
            float fundamentalContrast = 0;
            std::array<float, 3> overtones{};
            for (int harmonic = 1; harmonic <= 4; ++harmonic) {
                const auto bin = int(std::lround((key + 12 * std::log2(double(harmonic))) * detailedDivisions));
                if (bin >= detailedBins) break;
                if (harmonic == 1) fundamentalContrast = contrast[std::size_t(bin)];
                else overtones[std::size_t(harmonic - 2)] = contrast[std::size_t(bin)];
                // At the very bottom the floor is one-sided and the FFT peak spans more of its neighbourhood.
                if (contrast[std::size_t(bin)] >= (bin < 9 ? 2.8f : 3.0f)) {
                    ++supported;
                    if (harmonic == 1) fundamental = true;
                }
            }
            if (!fundamental && supported < 2) energy[std::size_t(key)] = 0;
            else {
                std::sort(overtones.begin(), overtones.end());
                evidence[std::size_t(key)] = std::max(fundamentalContrast, overtones[1]);
            }
        }
    }

    void row(const Pcm& pcm, unsigned rate, std::size_t centre, Scratch& scratch,
             std::vector<float>& coefficients, std::vector<float>& matches, float* db, std::uint8_t* balance,
             std::uint8_t* evidence) const {
        std::array<float, detailedBins> left{}, right{};
        std::array<float, detailedBins> shortLeft{}, shortRight{};
        int offset = 0;
        for (std::size_t i = 0; i < windows.size(); ++i) {
            const auto& window = windows[i];
            listen(window, int(window.keys.size()), pcm, centre, scratch.buffer, left.data() + offset, right.data() + offset);
            listen(timingWindows[i], int(window.keys.size()), pcm, centre, scratch.buffer,
                   shortLeft.data() + offset, shortRight.data() + offset);
            offset += int(window.keys.size());
        }
        std::array<float, spectrumKeys> l{}, r{};
        std::array<float, spectrumKeys> leftEvidence{}, rightEvidence{};
        fit(left, l, leftEvidence, coefficients, matches);
        fit(right, r, rightEvidence, coefficients, matches);
        // The fit uses longer windows to distinguish fundamentals. A short local RMS gate stops it painting
        // notes into silence before an attack or after a release, without undoing a weak-fundamental fit.
        const auto half = std::size_t(rate * 0.015);
        double local = 0;
        std::size_t count = 0;
        const auto begin = centre > half ? centre - half : 0;
        for (auto i = begin; i < centre + half + 1; ++i) {
            const auto frame = pcm.at(i);
            if (frame >= pcm.frames) break; // Nothing past here: the end of a stream that does not loop.
            const auto a = pcm.stereo[2 * frame] / 32768.0, b = pcm.stereo[2 * frame + 1] / 32768.0;
            local += a * a + b * b;
            ++count;
        }
        const auto rms = std::sqrt(local / double(std::max<std::size_t>(1, count)));
        for (int key = 0; key < spectrumKeys; ++key) {
            // Time support from several partials also works for instruments with a weak fundamental. This is
            // separate from fitting pitches: a short window alone cannot resolve neighbouring bass notes.
            double wide = 0, narrow = 0;
            for (int harmonic = 1; harmonic <= 3; ++harmonic) {
                const auto bin = int(std::lround((key + 12 * std::log2(double(harmonic))) * detailedDivisions));
                if (bin >= detailedBins) break;
                wide += (left[std::size_t(bin)] + right[std::size_t(bin)]) / harmonic;
                narrow += (shortLeft[std::size_t(bin)] + shortRight[std::size_t(bin)]) / harmonic;
            }
            const auto gate = float(wide > 0 ? std::min(1.0, narrow / wide) : 0);
            const auto fundamental = std::size_t(key * detailedDivisions);
            // A sustained accompaniment overtone can hold the combined gate open long after the bass
            // stops. When the wide spectrum has a measurable bass fundamental, check it in its own channel.
            // Keep the partial-based gate for notes whose fundamentals are weak relative to the fitted pitch power.
            const auto channelGate = [&](float fitted, const auto& longPower, const auto& localPower) {
                if (key + spectrumFirstKey > bassLastKey || fitted <= 0) return gate;
                const auto fundamentalPower = longPower[fundamental];
                if (fundamentalPower < fitted * bassFundamentalShare) return gate;
                const auto ratio = localPower[fundamental] / fundamentalPower;
                return std::min(gate, std::clamp((ratio - bassAbsent) / (bassPresent - bassAbsent), 0.0f, 1.0f));
            };
            const auto leftGate = channelGate(l[std::size_t(key)], left, shortLeft);
            const auto rightGate = channelGate(r[std::size_t(key)], right, shortRight);
            l[std::size_t(key)] *= leftGate;
            r[std::size_t(key)] *= rightGate;
            const auto a = std::sqrt(l[std::size_t(key)]), b = std::sqrt(r[std::size_t(key)]);
            const auto amplitude = std::min(double(std::sqrt((l[std::size_t(key)] + r[std::size_t(key)]) * 0.5f)), rms * 2);
            db[key] = amplitude > 1e-7 ? float(std::max(silenceDb, 20 * std::log10(amplitude))) : float(silenceDb);
            balance[key] = std::uint8_t(a + b > 0 ? std::lround(255 * b / (a + b)) : 128);
            const auto support = std::max(l[std::size_t(key)] > 0 && leftGate >= 0.2f ? leftEvidence[std::size_t(key)] : 0,
                                          r[std::size_t(key)] > 0 && rightGate >= 0.2f ? rightEvidence[std::size_t(key)] : 0);
            evidence[key] = std::uint8_t(std::min(255.0f, support * 16));
        }
    }
};

}

namespace detail {

// A verified quiet edge can belong to a note that meets the stronger acceptance thresholds elsewhere in its span.
// Short internal dips are bridged; so are longer ones where the note's pitch stays clearly heard throughout (see
// heldThrough). Silence at the start/end of a note is left alone. Hints relax or override this where they say.
void trackNotes(Spectrogram& grid, const std::vector<std::uint8_t>& evidence, const std::atomic<bool>* cancel,
                const RollHints* hints) {
    constexpr std::uint8_t quietEdgeLevel = 100, verifiedEvidence = 96, edgeEvidence = 144, quietNoteEvidence = 192;
    constexpr int harmonicSeparation = 30; // About 5.6 dB on the normalized level scale.
    // A gap between two of a key's bars is the same note held when its pitch stays clearly heard throughout: still
    // fitted at this key no more than about 39 dB below the stream's loud end, standing at least 12 times above its
    // local spectral floor (the evidence byte is 16 per unit of contrast), and not the overtone of a much louder note.
    // Quiet passages and tremolo dip below the tracker's level floor for longer than it bridges on level alone.
    constexpr int heldLevel = 48;
    constexpr std::uint8_t heldEvidence = 192;
    // ...unless the bar after the gap comes in this far (about 11 dB) above the gap's quietest row: that is the key
    // struck again, which stays two bars.
    constexpr int restruck = 60;
    // A `quiet` or `real` hint's note is drawn from this many rows of clearly heard pitch; isolated flecks are not.
    constexpr std::size_t hintedRun = 5;
    // Under a `real` or `sustain` hint the note is vouched for, so any level the fit still gives this key will do
    // (about 46 dB below the loud end; the display range is 48) with the pitch evidence any verified row needs, and
    // a dropout as short as the tracker bridges on level alone is bridged too.
    constexpr int vouchedLevel = 12;
    const auto fittedLevels = grid.level;
    enum : std::uint8_t { hintQuiet = 1, hintReal = 2, hintSustain = 4, hintGhost = 8 };
    std::vector<std::uint8_t> hinted; // This key's hints, per row; empty when none name it.
    for (int key = 0; key < spectrumKeys; ++key) {
        if (cancel && cancel->load()) return;
        hinted.clear();
        for (const auto& rule : hints ? hints->rules : std::vector<RollHint>{}) {
            const auto midi = key + spectrumFirstKey;
            if (!rule.keys.empty() && !std::binary_search(rule.keys.begin(), rule.keys.end(), midi)) continue;
            const auto first = std::size_t(std::max(0.0, std::ceil(rule.from / grid.hop)));
            const auto last = std::min(double(grid.rows) - 1, std::floor(rule.to / grid.hop));
            if (last < double(first)) continue;
            if (hinted.empty()) hinted.assign(grid.rows, 0);
            const std::uint8_t flag = rule.kind == RollHintKind::Quiet ? hintQuiet
                                    : rule.kind == RollHintKind::Real  ? hintReal
                                    : rule.kind == RollHintKind::Sustain ? hintSustain : hintGhost;
            for (auto at = first; at <= std::size_t(last); ++at) hinted[at] |= flag;
        }
        const auto hint = [&](std::size_t at, std::uint8_t flags) { return !hinted.empty() && (hinted[at] & flags); };
        std::size_t row = 0;
        const auto level = [&](std::size_t at) -> std::uint8_t& { return grid.level[at * spectrumKeys + std::size_t(key)]; };
        const auto fitted = [&](std::size_t at, int other) {
            return other >= 0 && other < spectrumKeys ? int(fittedLevels[at * spectrumKeys + std::size_t(other)]) : 0;
        };
        const auto confidence = [&](std::size_t at) { return evidence[at * spectrumKeys + std::size_t(key)]; };
        // A much stronger harmonically related fit can account for weak residual energy at this key.
        const auto overshadowed = [&](std::size_t at, int own) {
            if (hint(at, hintReal | hintSustain)) return false; // The hint says this is the note, not an overtone.
            for (const auto interval : {12, 19, 24}) {
                if (std::max(fitted(at, key - interval), fitted(at, key + interval)) >= own + harmonicSeparation) return true;
            }
            return false;
        };
        const auto quietSupport = [&](std::size_t at) {
            return level(at) >= quietEdgeLevel && confidence(at) >= edgeEvidence && !overshadowed(at, level(at));
        };
        const auto supported = [&](std::size_t at) {
            return level(at) >= trackedNoteLevel || quietSupport(at);
        };
        while (row < grid.rows) {
            if (!supported(row)) { level(row++) = 0; continue; }
            const auto start = row;
            auto last = row;
            auto firstCandidate = grid.rows;
            auto lastCandidate = row;
            std::size_t strong = 0;
            std::size_t verified = 0;
            std::size_t quietRun = 0;
            std::size_t longestQuietRun = 0;
            std::uint8_t peak = 0;
            for (; row < grid.rows; ++row) {
                if (supported(row)) last = row;
                if (level(row) >= trackedNoteLevel) {
                    firstCandidate = std::min(firstCandidate, row);
                    lastCandidate = row;
                    if (confidence(row) >= verifiedEvidence) ++verified;
                }
                if (level(row) >= 165) ++strong;
                quietRun = confidence(row) >= quietNoteEvidence && quietSupport(row) ? quietRun + 1 : 0;
                longestQuietRun = std::max(longestQuietRun, quietRun);
                peak = std::max(peak, level(row));
                if (row - last > 2) break;
            }
            const auto length = firstCandidate <= lastCandidate ? lastCandidate - firstCandidate + 1 : 0;
            const bool keep = (strong >= 2 && length >= 5) ||
                              (verified >= 2 && length >= 2 && peak >= 150) ||
                              (verified >= 3 && length >= 5 && peak >= 135) ||
                              (longestQuietRun >= 8 && peak >= 115);
            for (auto at = start; at <= last; ++at) {
                if (!keep) {
                    level(at) = 0;
                    continue;
                }
                if (supported(at)) {
                    // Keep the accepted edge visible to both the roll and the keyboard.
                    level(at) = std::max(level(at), trackedNoteLevel);
                    continue;
                }
                // A bridged dip takes the quieter of the rows either side, so the bar neither thins to a faint
                // notch nor appears to be struck again when the note comes back up. Both are kept rows (>= 125).
                auto after = at;
                while (!supported(after)) ++after;
                const auto fill = std::min(level(at - 1), std::max(level(after), trackedNoteLevel));
                for (; at < after; ++at) level(at) = fill;
                // The loop's increment would step past `after`, a supported row that may still be below
                // trackedNoteLevel: left there, it is a one-row notch that splits the bar.
                --at;
            }
            // Discard the trailing dip, including the rows already scanned by the lookahead.
            for (auto at = last + 1; at < std::min(grid.rows, row + 1); ++at) level(at) = 0;
        }
        // Join bars of this key across gaps where the note is held throughout. Only gaps between two bars already
        // kept: a quiet held stretch never starts a bar or extends one's tail, where a weak-fundamental note's
        // octave would be drawn as a bar of its own.
        const auto heldThrough = [&](std::size_t at) {
            const auto own = fitted(at, key);
            const auto vouched = hint(at, hintReal | hintSustain);
            return own >= (vouched ? vouchedLevel : heldLevel) &&
                   confidence(at) >= (vouched ? verifiedEvidence : heldEvidence) && !overshadowed(at, own);
        };
        if (!hinted.empty()) {
            // `quiet` and `real`: clearly heard pitch is a note here, however quiet, once it lasts hintedRun rows.
            for (std::size_t at = 0; at < grid.rows;) {
                const auto heard = [&](std::size_t r) {
                    return level(r) == 0 && hint(r, hintQuiet | hintReal) && heldThrough(r);
                };
                if (!heard(at)) { ++at; continue; }
                auto stop = at;
                while (stop < grid.rows && heard(stop)) ++stop;
                if (stop - at >= hintedRun) {
                    for (auto r = at; r < stop; ++r) level(r) = std::uint8_t(std::max<int>(fitted(r, key), trackedNoteLevel));
                }
                at = stop;
            }
        }
        std::size_t end = grid.rows; // The previous bar's last row; none yet.
        for (std::size_t at = 0; at < grid.rows; ++at) {
            if (level(at) == 0) continue;
            if (end != grid.rows && at > end + 1) {
                bool held = true;
                int quietest = 255;
                const bool dropout = at - end <= 3 && hint(end + 1, hintReal | hintSustain) && hint(at - 1, hintReal | hintSustain);
                for (auto gap = end + 1; gap < at && held; ++gap) {
                    held = dropout || heldThrough(gap);
                    quietest = std::min(quietest, fitted(gap, key));
                }
                int back = 0;
                for (auto next = at; next < std::min(grid.rows, at + onsetRows); ++next) back = std::max(back, fitted(next, key));
                if (held && back - quietest < restruck) {
                    const auto fill = std::min(level(end), level(at)); // As for a short dip: both are kept rows.
                    for (auto gap = end + 1; gap < at; ++gap) level(gap) = fill;
                }
            }
            end = at;
        }
        if (hinted.empty()) continue;
        // `sustain`: a bar runs on while its pitch is still heard, stopping short of the next bar (a key struck
        // again, or bridging would have joined them).
        for (std::size_t at = 1; at < grid.rows; ++at) {
            if (level(at) != 0 || level(at - 1) == 0) continue;
            auto stop = at;
            while (stop < grid.rows && level(stop) == 0 && hint(stop, hintSustain) && heldThrough(stop)) ++stop;
            if (stop < grid.rows && level(stop) != 0) --stop; // Leave the row before the next bar dark.
            for (auto r = at; r < stop; ++r) level(r) = trackedNoteLevel;
            at = std::max(at, stop);
        }
        for (std::size_t at = 0; at < grid.rows; ++at) {
            if (hint(at, hintGhost)) level(at) = 0;
        }
    }
}

// A two-state hidden Markov model per key (note off, note on), decoded over the whole stream with Viterbi. Each cell's
// evidence for "on" is a log-likelihood ratio from a small logistic model of what the fit left there:
//  - its level smoothed over 50 and 170 ms, and its pitch evidence over 90 ms;
//  - a table of level against pitch evidence (clean pitch counts for a quiet note; a loud cell with no pitch does not);
//  - how much louder, past a 5.6 dB margin, the keys an octave, a twelfth, two octaves and more below are (this key may
//    be their overtone),
//    and how much louder a neighbouring key is (the window's leakage around a note);
//  - whether the level is rising or falling.
// A note costs `switchCost` to start and again to end, so brief flecks and brief dips are both not worth a change of
// state; the dips are bridged, the flecks dropped, with no separate rules for either. Weights were fitted on the tune half
// of the scoring corpus (docs/stream-analysis.md) with no term for where on the keyboard a key is, so a song's register
// does not decide its notes.
namespace {
constexpr float hmmSwitchCost = 2.0f;
constexpr float hmmConstant = -2.934177f;
constexpr float hmmLevelBox2 = 0.4677f, hmmLevelBox8 = 3.7054f, hmmEvidenceBox4 = 0.4293f;
constexpr float hmmRise4 = 0.7787f, hmmFall4 = -0.0915f;
// Rows: level in sixths of full scale; columns: pitch evidence log(1 + contrast) in quarters of its range.
constexpr float hmmTable[6][4] = {{-2.1448f, -0.6057f, -0.2301f, -0.0092f},
                                  {-1.7305f, -0.2839f, -0.1240f, 0.2895f},
                                  {-1.2275f, -0.1985f, 0.0805f, 0.1632f},
                                  {-0.8680f, 0.1338f, 0.1659f, -0.0788f},
                                  {-0.1629f, 0.1254f, -0.0556f, -0.0329f},
                                  {0.0000f, 0.2810f, -0.0927f, 0.2095f}};
// A key counts as another's possible overtone only past this margin (as the rules tracker's harmonicSeparation, about
// 5.6 dB): an octave doubling a few dB quieter is a real part, and must not be weighed as a ghost.
constexpr float hmmOvertoneMargin = 30 / 255.0f;
constexpr int hmmBelowKeys[] = {12, 19, 24, 28, 31};
constexpr float hmmBelow[] = {-1.0563f, -4.4591f, -3.5884f, -4.6168f, 0.5364f};
constexpr float hmmAbove12 = -0.3536f, hmmSide = -5.5657f, hmmBelow12Box8 = -6.4707f, hmmBelow19Box8 = -3.4886f;
constexpr float hmmNothingFitted = -12.0f; // Where the fit put nothing, the note is certainly off.
constexpr float hmmHintBonus = 3.0f;       // `quiet`, `real` and `sustain`: the hint vouches for the pitch.
// Designed, not fitted: clean pitch (contrast at least 12) at a kept note's level is a note even when it is brief or
// quiet (a sparkle, a quiet synth), unless a key it could be an overtone or a leak of is louder (hmmShadows). The
// corpus cannot teach this: its ghosts have clean pitch too, and differ only in the louder note beside them.
constexpr float hmmClearPitchBonus = 2.0f, hmmQuietClearPitchBonus = 1.0f; // From trackedNoteLevel; from 100.
constexpr std::uint8_t hmmClearPitchEvidence = 192, hmmQuietLevel = 100;
// Below this fitted level (about 36 dB under the loud end) a cell is never evidence for a note: a bar may bridge it,
// but cannot start or end on it, so the smoothed features cannot pull an attack early or a release late.
constexpr std::uint8_t hmmLevelFloor = 64;
// A bar already drawn is held on through a cell still clearly there (a kept note's level, verified pitch evidence): the
// rules tracker's sustain, as a bonus that only continuing earns, so it lengthens bars but never starts one.
constexpr float hmmHoldBonus = 0.25f;
constexpr std::uint8_t hmmHoldEvidence = 96;
// Which keys deny a cell the clear-pitch bonus, by how far below (negative: above) and by how much louder they must
// be. The octave below only past about 7 dB, since a part doubled 6 dB quieter is real; the other partials below,
// the neighbours (the window's leakage) and the octave, twelfth and two octaves above, whenever they are louder.
// Narrowed this way the bonus costs the corpus about half what it did with only the octave to major seventeenth below
// at 7 dB.
struct HmmShadow {
    int below, margin;
};
constexpr HmmShadow hmmShadows[] = {{12, 36}, {19, 1}, {24, 1}, {28, 1}, {31, 1},  {36, 1},  {1, 1},
                                    {2, 1},   {-1, 1}, {-2, 1}, {-12, 1}, {-19, 1}, {-24, 1}};

// Mean of each column of `a` (rows x keys) over rows within `radius` of each row, the window cut at the ends.
std::vector<float> boxRows(const std::vector<float>& a, std::size_t rows, int radius) {
    constexpr auto keys = std::size_t(spectrumKeys);
    std::vector<double> sum((rows + 1) * keys, 0);
    for (std::size_t r = 0; r < rows; ++r)
        for (std::size_t k = 0; k < keys; ++k) sum[(r + 1) * keys + k] = sum[r * keys + k] + a[r * keys + k];
    std::vector<float> out(rows * keys);
    for (std::size_t r = 0; r < rows; ++r) {
        const auto lo = r >= std::size_t(radius) ? r - std::size_t(radius) : 0;
        const auto hi = std::min(rows, r + std::size_t(radius) + 1);
        for (std::size_t k = 0; k < keys; ++k)
            out[r * keys + k] = float((sum[hi * keys + k] - sum[lo * keys + k]) / double(hi - lo));
    }
    return out;
}
}

void trackNotesHmm(Spectrogram& grid, const std::vector<std::uint8_t>& evidence, const std::atomic<bool>* cancel,
                   const RollHints* hints) {
    constexpr auto keys = std::size_t(spectrumKeys);
    const auto rows = grid.rows;
    if (!rows || grid.fitted.size() != rows * keys || evidence.size() != rows * keys) return;
    std::vector<float> level(rows * keys), pitch(rows * keys), below12(rows * keys), below19(rows * keys);
    for (std::size_t i = 0; i < level.size(); ++i) {
        level[i] = grid.fitted[i] / 255.0f;
        pitch[i] = std::log1p(evidence[i] / 16.0f);
    }
    const auto at = [&](const std::vector<float>& a, std::size_t r, int k) {
        return k >= 0 && k < spectrumKeys ? a[r * keys + std::size_t(k)] : 0.0f;
    };
    for (std::size_t r = 0; r < rows; ++r)
        for (int k = 0; k < spectrumKeys; ++k) {
            const auto own = at(level, r, k);
            below12[r * keys + std::size_t(k)] = std::max(0.0f, at(level, r, k - 12) - own - hmmOvertoneMargin);
            below19[r * keys + std::size_t(k)] = std::max(0.0f, at(level, r, k - 19) - own - hmmOvertoneMargin);
        }
    if (cancel && cancel->load()) return;
    const auto level2 = boxRows(level, rows, 2), level8 = boxRows(level, rows, 8), pitch4 = boxRows(pitch, rows, 4);
    const auto below12Box = boxRows(below12, rows, 8), below19Box = boxRows(below19, rows, 8);

    // Hints, per key and row, as for the rules tracker.
    enum : std::uint8_t { vouched = 1, ghost = 2 };
    std::vector<std::uint8_t> hinted;
    if (hints && !hints->rules.empty()) {
        hinted.assign(rows * keys, 0);
        for (const auto& rule : hints->rules) {
            const auto first = std::size_t(std::max(0.0, std::ceil(rule.from / grid.hop)));
            const auto last = std::min(double(rows) - 1, std::floor(rule.to / grid.hop));
            if (last < double(first)) continue;
            const auto flag = rule.kind == RollHintKind::Ghost ? ghost : vouched;
            for (int k = 0; k < spectrumKeys; ++k) {
                if (!rule.keys.empty() && !std::binary_search(rule.keys.begin(), rule.keys.end(), k + spectrumFirstKey))
                    continue;
                for (auto r = first; r <= std::size_t(last); ++r) hinted[r * keys + std::size_t(k)] |= flag;
            }
        }
    }

    std::vector<float> score(rows), hold(rows);
    std::vector<std::uint8_t> fromOn(rows), offFromOn(rows); // Back-pointers: on came from on; off came from on.
    for (int k = 0; k < spectrumKeys; ++k) {
        if (cancel && cancel->load()) return;
        for (std::size_t r = 0; r < rows; ++r) {
            const auto i = r * keys + std::size_t(k);
            if (grid.fitted[i] == 0) {
                score[r] = hmmNothingFitted;
            } else {
                const auto f = level[i], e = pitch[i];
                auto z = hmmConstant + hmmLevelBox2 * level2[i] + hmmLevelBox8 * level8[i] + hmmEvidenceBox4 * pitch4[i];
                z += hmmRise4 * (f - level[(r >= 4 ? r - 4 : 0) * keys + std::size_t(k)]);
                z += hmmFall4 * (f - level[std::min(rows - 1, r + 4) * keys + std::size_t(k)]);
                z += hmmTable[std::min(5, int(f * 6))][std::min(3, int(e / 2.84f * 4))];
                for (std::size_t d = 0; d < std::size(hmmBelowKeys); ++d)
                    z += hmmBelow[d] * std::max(0.0f, at(level, r, k - hmmBelowKeys[d]) - f - hmmOvertoneMargin);
                z += hmmAbove12 * std::max(0.0f, at(level, r, k + 12) - f - hmmOvertoneMargin);
                z += hmmSide * std::max(0.0f, std::max(at(level, r, k - 1), at(level, r, k + 1)) - f);
                z += hmmBelow12Box8 * below12Box[i] + hmmBelow19Box8 * below19Box[i];
                if (evidence[i] >= hmmClearPitchEvidence && grid.fitted[i] >= hmmQuietLevel) {
                    bool shadowed = false;
                    for (const auto [below, margin] : hmmShadows) {
                        const auto other = k - below;
                        shadowed |= other >= 0 && other < spectrumKeys &&
                                    int(grid.fitted[r * keys + std::size_t(other)]) >= int(grid.fitted[i]) + margin;
                    }
                    if (!shadowed) z += grid.fitted[i] >= trackedNoteLevel ? hmmClearPitchBonus : hmmQuietClearPitchBonus;
                }
                if (grid.fitted[i] < hmmLevelFloor) z = std::min(z, -1.0f);
                score[r] = z;
            }
            hold[r] = grid.fitted[i] >= trackedNoteLevel && evidence[i] >= hmmHoldEvidence ? hmmHoldBonus : 0.0f;
            if (!hinted.empty()) {
                if (hinted[i] & ghost) score[r] = -1e9f;
                else if ((hinted[i] & vouched) && grid.fitted[i] > 0) score[r] += hmmHintBonus;
            }
        }
        // Viterbi: the best total of on-cells' scores (and hold bonuses) less switchCost per start and per end.
        float off = 0, on = -1e30f;
        for (std::size_t r = 0; r < rows; ++r) {
            const auto start = off - hmmSwitchCost, stop = on - hmmSwitchCost, keep = on + hold[r];
            fromOn[r] = keep >= start;
            offFromOn[r] = stop > off;
            const auto nextOn = std::max(keep, start) + score[r];
            off = std::max(off, stop);
            on = nextOn;
        }
        // The stream's end closes a note like any other end, so a note still on pays its stop cost too.
        bool state = on - hmmSwitchCost > off;
        for (std::size_t r = rows; r-- > 0;) {
            const auto i = r * keys + std::size_t(k);
            grid.level[i] = state ? std::max(grid.fitted[i], trackedNoteLevel) : std::uint8_t(0);
            state = state ? fromOn[r] != 0 : offFromOn[r] != 0;
        }
    }
}
}

namespace detail {

// The window onto the keys that carry the music, in whole octaves. Loudness summed over the song kept octaves that
// only ever rumble (the bottom one, most of all) and gave them lanes that stay dark; an octave is kept only when it
// holds a fair share of the clearly lit cells of the busiest one.
void chooseRange(Spectrogram& grid, StreamAnalysis mode, const std::atomic<bool>* cancel) {
    constexpr std::uint8_t lit = 180;
    constexpr int firstOctave = spectrumFirstKey / 12, octaves = spectrumLastKey / 12 - firstOctave + 1;
    std::array<std::size_t, octaves> count{};
    for (std::size_t cell = 0; cell < grid.level.size(); ++cell) {
        if (grid.level[cell] >= lit) ++count[std::size_t((spectrumFirstKey + int(cell % spectrumKeys)) / 12 - firstOctave)];
    }
    const auto busiest = *std::max_element(count.begin(), count.end());
    int first = 36, last = 95;
    if (mode == StreamAnalysis::Detailed) {
        int low = spectrumLastKey, high = spectrumFirstKey;
        bool found = false;
        // Detailed notes have already passed pitch confidence and temporal checks. Rare embellishments must
        // not compete with a whole song's accompaniment to earn a visible octave.
        for (int key = spectrumFirstKey; key <= spectrumLastKey; ++key) {
            if (cancel && cancel->load()) return;
            int run = 0;
            for (std::size_t row = 0; row < grid.rows; ++row) {
                run = grid.levelAt(row, key) >= trackedNoteLevel ? run + 1 : 0;
                if (run < 2) continue;
                low = std::min(low, key);
                high = std::max(high, key);
                found = true;
                break;
            }
        }
        if (found) {
            first = low / 12 * 12;
            last = high / 12 * 12 + 11;
        }
    } else if (busiest > 0) {
        int low = 0, high = octaves - 1;
        while (count[std::size_t(low)] * 8 < busiest) ++low;
        while (count[std::size_t(high)] * 8 < busiest) --high;
        first = (firstOctave + low) * 12;
        last = (firstOctave + high) * 12 + 11;
    }
    // At least three octaves, grown downward first: that is where a thin range most likely hides notes.
    while (last - first + 1 < 36) {
        if (first - 12 >= spectrumFirstKey) first -= 12;
        else last = std::min(spectrumLastKey, last + 12);
    }
    grid.firstKey = first;
    grid.lastKey = last;
}

}

Spectrogram analyzeSpectrogram(const std::vector<std::int16_t>& stereo, unsigned rate, const std::atomic<bool>* cancel,
                              StreamAnalysis mode, std::optional<SampleLoop> loop, const RollHints* hints,
                              NoteTracker tracker) {
    Spectrogram grid;
    const auto frames = stereo.size() / 2;
    if (!frames || rate < 8000 || (cancel && cancel->load())) return grid;
    // Different ways of listening altogether; hints and trackers belong to detailed mode.
    if (mode == StreamAnalysis::Aer) return aer::analyze(stereo, rate, cancel, loop);
    if (mode == StreamAnalysis::BasicPitch) return basic_pitch::analyze(stereo, rate, cancel, loop);
    // Only a loop that runs to the end of the audio wraps there; any other stream reads silence past its end.
    Pcm pcm{stereo};
    if (loop && loop->end >= frames && loop->start < frames) pcm.loopStart = loop->start;
    const auto hopFrames = std::max<std::size_t>(1, std::size_t(std::lround(rate * spectrumHop)));
    grid.hop = double(hopFrames) / rate;
    grid.rows = frames / hopFrames + 1;
    grid.level.assign(grid.rows * spectrumKeys, 0);
    grid.balance.assign(grid.rows * spectrumKeys, 128);
    grid.percussion.assign(grid.rows * percussionBands, 0);
    grid.percussionKey.resize(grid.rows * percussionBands);
    const PercussionAnalyzer percussion(rate);
    std::vector<float> transientFeatures(grid.rows * percussionFeatureStride, 0);

    std::vector<Band> bands;
    for (const auto& spec : bandSpecs) bands.push_back(makeBand(spec, rate));

    std::unique_ptr<DetailedAnalyzer> detailed;
    if (mode == StreamAnalysis::Detailed) detailed = std::make_unique<DetailedAnalyzer>(rate);
    std::vector<std::uint8_t> evidence(detailed ? grid.rows * spectrumKeys : 0, 0);

    std::vector<float> db(grid.rows * spectrumKeys, float(silenceDb));
    std::atomic<std::size_t> next{0};
    constexpr std::size_t chunk = 32;
    // An exception must not leave a worker thread (that would terminate the program): it stops the others instead.
    std::atomic<bool> failed{false};
    const auto work = [&] {
        try {
            Scratch scratch;
            std::vector<float> coefficients, matches;
            for (;;) {
                if (failed.load() || (cancel && cancel->load())) return;
                const auto from = next.fetch_add(chunk);
                if (from >= grid.rows) return;
                for (auto row = from; row < std::min(grid.rows, from + chunk); ++row) {
                    if (detailed)
                        detailed->row(pcm, rate, row * hopFrames, scratch, coefficients, matches, &db[row * spectrumKeys],
                                      &grid.balance[row * spectrumKeys], &evidence[row * spectrumKeys]);
                    else
                        analyzeRow(bands, pcm, row * hopFrames, scratch, &db[row * spectrumKeys],
                                   &grid.balance[row * spectrumKeys]);
                    percussion.row(pcm, row * hopFrames, scratch, &transientFeatures[row * percussionFeatureStride]);
                }
            }
        } catch (...) {
            failed.store(true);
        }
    };
    const auto workers = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    std::vector<std::thread> threads;
    threads.reserve(workers);
    {
        // A joinable thread must never be destroyed, so every way out of this block joins the ones started.
        struct Joiner {
            std::vector<std::thread>& threads;
            ~Joiner() {
                for (auto& thread : threads) thread.join();
            }
        } joiner{threads};
        try {
            for (unsigned i = 1; i < workers; ++i) threads.emplace_back(work);
        } catch (const std::system_error&) {
            // No more threads to be had: the ones running, and this one, share the work.
        }
        work();
    }
    if (failed.load()) throw std::runtime_error("spectrogram analysis failed");
    if (cancel && cancel->load()) return Spectrogram{};

    std::vector<float> row(spectrumKeys);
    for (std::size_t at = 0; at < db.size(); at += spectrumKeys) {
        if (cancel && cancel->load()) return Spectrogram{};
        if (detailed) break; // The joint fit already accounts for leakage into neighbouring pitches.
        std::copy(db.begin() + std::ptrdiff_t(at), db.begin() + std::ptrdiff_t(at + spectrumKeys), row.begin());
        for (int key = 0; key < spectrumKeys; ++key) {
            const auto beside = std::max(key > 0 ? row[std::size_t(key - 1)] : float(silenceDb),
                                         key + 1 < spectrumKeys ? row[std::size_t(key + 1)] : float(silenceDb));
            const auto own = row[std::size_t(key)];
            if (beside > own) db[at + std::size_t(key)] = float(std::max(silenceDb, own - sharpening * (beside - own)));
        }
    }

    // Scale to this stream: the loud end (not its single loudest blip) is full brightness, and everything more than
    // the dynamic range below it is black.
    constexpr double binDb = 0.25;
    std::vector<std::size_t> histogram(std::size_t((60 - silenceDb) / binDb) + 1, 0);
    std::size_t audible = 0;
    for (const auto value : db) {
        if (value <= -100) continue;
        ++histogram[std::size_t((std::min(60.0f, value) - silenceDb) / binDb)];
        ++audible;
    }
    if (audible) {
        const auto wanted = std::max<std::size_t>(1, std::size_t(double(audible) * 0.997));
        std::size_t seen = 0, at = 0;
        for (; at < histogram.size(); ++at) {
            seen += histogram[at];
            if (seen >= wanted) break;
        }
        const auto top = silenceDb + double(at) * binDb, bottom = top - dynamicRange;
        for (std::size_t i = 0; i < db.size(); ++i) {
            // Silence stays black, even when the stream is so quiet that the floor lies inside the dynamic range.
            if (db[i] <= silenceDb) continue;
            const auto level = std::min(1.0, std::max(0.0, (double(db[i]) - bottom) / dynamicRange));
            grid.level[i] = std::uint8_t(std::lround(level * 255));
        }
    }
    if (detailed) {
        grid.fitted = grid.level;
        if (tracker == NoteTracker::Hmm) detail::trackNotesHmm(grid, evidence, cancel, hints);
        else detail::trackNotes(grid, evidence, cancel, hints);
        grid.evidence = std::move(evidence);
    }
    finishPercussion(grid, transientFeatures, cancel);
    if (cancel && cancel->load()) return Spectrogram{};
    detail::chooseRange(grid, mode, cancel);
    if (cancel && cancel->load()) return Spectrogram{};
    return grid;
}

Spectrogram retrackSpectrogram(const Spectrogram& analysed, const RollHints& hints, const std::atomic<bool>* cancel,
                               NoteTracker tracker) {
    if (analysed.fitted.empty()) return analysed; // Fast mode: hints do not apply.
    auto grid = analysed;
    grid.level = grid.fitted;
    if (tracker == NoteTracker::Hmm) detail::trackNotesHmm(grid, grid.evidence, cancel, &hints);
    else detail::trackNotes(grid, grid.evidence, cancel, &hints);
    if (cancel && cancel->load()) return Spectrogram{};
    detail::chooseRange(grid, StreamAnalysis::Detailed, cancel);
    if (cancel && cancel->load()) return Spectrogram{};
    return grid;
}

}
