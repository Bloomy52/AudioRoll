#include "aer_internal.hpp"

#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace audioroll::aer {

namespace {
std::atomic<unsigned> workerLimit{0};
}

void setWorkerLimit(unsigned workers) { workerLimit.store(workers); }

bool parallelFor(std::size_t count, std::size_t chunk, const std::atomic<bool>* cancel,
                 const std::function<void(std::size_t)>& work) {
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    const auto run = [&] {
        try {
            for (;;) {
                if (failed.load() || (cancel && cancel->load())) return;
                const auto from = next.fetch_add(chunk);
                if (from >= count) return;
                for (auto i = from; i < std::min(count, from + chunk); ++i) work(i);
            }
        } catch (...) {
            failed.store(true);
        }
    };
    auto workers = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    if (const auto limit = workerLimit.load()) workers = std::min(workers, limit);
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
            for (unsigned i = 1; i < workers; ++i) threads.emplace_back(run);
        } catch (const std::system_error&) {
            // No more threads to be had: the ones running, and this one, share the work.
        }
        run();
    }
    if (failed.load()) throw std::runtime_error("acoustic event analysis failed");
    return !(cancel && cancel->load());
}

namespace {

constexpr float nothingDb = -120;

double laneHz(double lane) { return 440.0 * std::pow(2.0, (lane + spectrumFirstKey - 69) / 12.0); }

// A Hann-windowed transform of both channels at once, and what each lane reads out of it.
struct Window {
    struct Lane {
        std::size_t low = 0, high = 0; // Bins inside the lane; none when low > high.
        std::size_t near = 0;
        float frac = 0;
        std::size_t floorLow = 0, floorHigh = 0, floorStep = 1; // Where the surroundings are sampled.
        bool reachable = false;
    };
    std::size_t size;
    Fft fft;
    std::vector<float> taper;
    float scale = 0; // Turns a bin's size into the amplitude of the sine behind it, as a share of full scale.
    std::array<Lane, lanes> lane{};
    double hzPerBin;

    // The power of two nearest `seconds`, on a log scale.
    static std::size_t sizeFor(double seconds, unsigned rate) {
        std::size_t size = 256;
        while (double(size) * std::sqrt(2.0) < seconds * rate) size <<= 1;
        return size;
    }

    Window(std::size_t length, unsigned rate) : size(length), fft(length), taper(length), hzPerBin(double(rate) / length) {
        double sum = 0;
        for (std::size_t i = 0; i < size; ++i) {
            taper[i] = float(0.5 - 0.5 * std::cos(2 * pi * double(i) / double(size)));
            sum += taper[i];
        }
        scale = float(2.0 / sum / 32768.0);
        for (int l = 0; l < lanes; ++l) {
            auto& out = lane[std::size_t(l)];
            const auto at = laneHz(l) / hzPerBin;
            const auto low = laneHz(l - 0.5) / hzPerBin, high = laneHz(l + 0.5) / hzPerBin;
            out.reachable = high + 2 < double(size / 2);
            if (!out.reachable) continue;
            out.low = std::size_t(std::max(1.0, std::ceil(low)));
            out.high = std::size_t(std::floor(high));
            out.near = std::size_t(std::max(1.0, std::floor(at)));
            out.frac = float(at - std::floor(at));
            // Three semitones either side, and never fewer than ten bins.
            const auto from = std::min(laneHz(l - 3) / hzPerBin, at - 10), to = std::max(laneHz(l + 3) / hzPerBin, at + 10);
            out.floorLow = std::size_t(std::max(1.0, from));
            out.floorHigh = std::min(size / 2 - 1, std::size_t(to));
            out.floorStep = std::max<std::size_t>(1, (out.floorHigh - out.floorLow) / 32);
        }
    }

    // Left and right power at every bin below Nyquist, around `centre` (a frame index).
    void run(const Pcm& pcm, std::size_t centre, std::vector<Complex>& z, std::vector<float>& left,
             std::vector<float>& right) const {
        z.assign(size, Complex(0, 0));
        const auto half = size / 2;
        for (std::size_t i = 0; i < size; ++i) {
            const auto at = centre + i;
            if (at < half) continue;
            const auto frame = pcm.at(at - half);
            if (frame >= pcm.frames) continue;
            z[i] = Complex(taper[i] * float(pcm.stereo[2 * frame]), taper[i] * float(pcm.stereo[2 * frame + 1]));
        }
        fft.run(z.data());
        left.resize(half);
        right.resize(half);
        const auto gain = scale * scale * 0.25f;
        left[0] = right[0] = 0;
        for (std::size_t bin = 1; bin < half; ++bin) {
            const auto a = z[bin], b = z[size - bin];
            const auto sr = a.real() + b.real(), si = a.imag() - b.imag();
            const auto dr = a.real() - b.real(), di = a.imag() + b.imag();
            left[bin] = (sr * sr + si * si) * gain;
            right[bin] = (dr * dr + di * di) * gain;
        }
    }
};

float decibels(float power) { return power > 1e-12f ? 10 * std::log10(power) : nothingDb; }

struct Scratch {
    std::vector<Complex> z;
    std::vector<float> left, right, power, around;
};

// One window's reading of the lanes at one row.
struct Reading {
    std::array<float, lanes> peak, energy, snr, cents, pan;
    void clear() {
        peak.fill(nothingDb), energy.fill(nothingDb), snr.fill(0), cents.fill(0), pan.fill(0.5f);
    }
};

// The peaks of one window's spectrum, into the lanes from `first` to `last`.
void readLanes(const Window& window, int first, int last, Scratch& s, Reading& out) {
    const auto half = s.left.size();
    s.power.resize(half);
    for (std::size_t bin = 0; bin < half; ++bin) s.power[bin] = 0.5f * (s.left[bin] + s.right[bin]);
    const auto panOf = [&](std::size_t bin) {
        const auto l = std::sqrt(s.left[bin]), r = std::sqrt(s.right[bin]);
        return l + r > 0 ? r / (l + r) : 0.5f;
    };
    for (int l = first; l <= last; ++l) {
        const auto& lane = window.lane[std::size_t(l)];
        const auto at = std::size_t(l);
        if (!lane.reachable) continue;
        float most = 0;
        std::size_t loudest = lane.near;
        if (lane.low <= lane.high) {
            for (auto bin = lane.low; bin <= lane.high; ++bin)
                if (s.power[bin] > most) most = s.power[bin], loudest = bin;
        } else {
            most = s.power[lane.near] + (s.power[lane.near + 1] - s.power[lane.near]) * lane.frac;
            loudest = lane.near + (lane.frac > 0.5f);
        }
        out.energy[at] = decibels(most);
        out.pan[at] = panOf(loudest);
        s.around.clear();
        for (auto bin = lane.floorLow; bin <= lane.floorHigh; bin += lane.floorStep) s.around.push_back(s.power[bin]);
        const auto middle = s.around.begin() + std::ptrdiff_t(s.around.size() / 2);
        std::nth_element(s.around.begin(), middle, s.around.end());
        out.snr[at] = std::max(0.0f, out.energy[at] - decibels(*middle));
        out.peak[at] = nothingDb;
        out.cents[at] = 0;
    }
    // Local maxima, placed between bins by the parabola through their logarithms.
    const auto lowBin = std::size_t(std::max(2.0, laneHz(first - 0.5) / window.hzPerBin - 1));
    const auto highBin = std::min(half - 2, std::size_t(laneHz(last + 0.5) / window.hzPerBin + 1));
    for (auto bin = lowBin; bin <= highBin; ++bin) {
        const auto b = s.power[bin];
        if (b <= 1e-11f || b <= s.power[bin - 1] || b < s.power[bin + 1]) continue;
        const auto la = decibels(s.power[bin - 1]), lb = decibels(b), lc = decibels(s.power[bin + 1]);
        const auto bend = la - 2 * lb + lc;
        const auto offset = bend < -1e-6f ? std::clamp(0.5f * (la - lc) / bend, -0.5f, 0.5f) : 0.0f;
        const auto level = lb - 0.25f * (la - lc) * offset;
        const auto pitch = 12 * std::log2((double(bin) + offset) * window.hzPerBin / 440.0) + 69 - spectrumFirstKey;
        const auto l = int(std::lround(pitch));
        if (l < first || l > last) continue;
        const auto at = std::size_t(l);
        if (level <= out.peak[at]) continue;
        out.peak[at] = level;
        out.cents[at] = float(pitch - l);
        out.pan[at] = panOf(bin);
    }
}

}

bool listen(const std::vector<std::int16_t>& stereo, unsigned rate, std::optional<SampleLoop> loop,
            const std::atomic<bool>* cancel, Heard& heard, std::size_t& rows) {
    Pcm pcm{stereo};
    if (loop && loop->end >= pcm.frames && loop->start < pcm.frames) pcm.loopStart = loop->start;
    const auto hopFrames = std::max<std::size_t>(1, std::size_t(std::lround(rate * spectrumHop)));
    heard.hop = double(hopFrames) / rate;
    rows = pcm.frames / hopFrames + 1;
    heard.rows = rows + (pcm.loopStart < pcm.frames ? pastLoopEnd : 0);
    const auto cells = heard.rows * lanes;
    for (auto* map : {&heard.peak, &heard.energy, &heard.quick, &heard.quickPeak, &heard.percussion}) map->v.clear();
    for (auto* map : {&heard.peak, &heard.energy, &heard.quick, &heard.quickPeak}) map->v.assign(cells, 0);
    heard.quickSnr.v.assign(cells, 0);
    heard.snr.v.assign(cells, 0);
    heard.cents.v.assign(cells, 0);
    heard.pan.v.assign(cells, 128);
    heard.loudness.assign(heard.rows, nothingDb);
    heard.percussion.v.assign(heard.rows * percussionBins, 0);

    // Low notes sit a fraction of a hertz apart and need a long look; the short window says when things happen.
    const Window bass(Window::sizeFor(0.40, rate), rate);
    const Window body(Window::sizeFor(0.19, rate), rate);
    const Window brief(Window::sizeFor(0.05, rate), rate);
    constexpr int bassLanes = 24; // C1 to B2.

    // Percussion bands: logarithmic from 40 Hz to 14 kHz, in the short window's bins.
    std::array<std::pair<std::size_t, std::size_t>, percussionBins> bands;
    for (int b = 0; b < percussionBins; ++b) {
        const auto edge = [&](int i) { return 40.0 * std::pow(350.0, double(i) / percussionBins); };
        const auto limit = double(brief.size / 2 - 1);
        const auto low = std::min(limit, std::max(1.0, std::floor(edge(b) / brief.hzPerBin + 0.5)));
        const auto high = std::min(limit + 1, std::max(low + 1, std::floor(edge(b + 1) / brief.hzPerBin + 0.5)));
        bands[std::size_t(b)] = {std::size_t(low), std::size_t(high)};
    }

    const bool ok = parallelFor(heard.rows, 16, cancel, [&](std::size_t row) {
        thread_local Scratch s;
        thread_local Reading fine, coarse;
        const auto centre = row * hopFrames;
        fine.clear(), coarse.clear();
        body.run(pcm, centre, s.z, s.left, s.right);
        readLanes(body, bassLanes, lanes - 1, s, fine);
        bass.run(pcm, centre, s.z, s.left, s.right);
        readLanes(bass, 0, bassLanes - 1, s, fine);
        brief.run(pcm, centre, s.z, s.left, s.right);
        readLanes(brief, 0, lanes - 1, s, coarse);
        for (int l = 0; l < lanes; ++l) {
            const auto at = heard.at(row, l), i = std::size_t(l);
            heard.peak.v[at] = LevelMap::pack(fine.peak[i]);
            heard.energy.v[at] = LevelMap::pack(fine.energy[i]);
            heard.snr.set(at, fine.snr[i] / 30);
            heard.cents.set(at, fine.cents[i]);
            heard.pan.set(at, fine.pan[i]);
            heard.quickPeak.v[at] = LevelMap::pack(coarse.peak[i]);
            heard.quick.v[at] = LevelMap::pack(coarse.energy[i]);
            heard.quickSnr.set(at, coarse.snr[i] / 30);
        }
        float total = 0;
        for (std::size_t bin = 1; bin < s.power.size(); ++bin) total += s.power[bin];
        heard.loudness[row] = decibels(total / 1.5f); // A Hann window spreads a sine's power over 1.5 bins' worth.
        for (int b = 0; b < percussionBins; ++b) {
            float left = 0, right = 0;
            const auto [low, high] = bands[std::size_t(b)];
            for (auto bin = low; bin < high; ++bin) left += s.left[bin], right += s.right[bin];
            heard.percussion.v[row * percussionBins + std::size_t(b)] = LevelMap::pack(decibels(0.5f * (left + right)));
        }
    });
    if (!ok) return false;

    // Scale to this stream: its loud end (not its single loudest blip) is 1, and 60 dB below that is 0.
    std::array<std::size_t, 256> histogram{};
    std::size_t audible = 0;
    for (std::size_t row = 0; row < heard.rows; ++row) {
        for (int l = 0; l < spectrumKeys; ++l) {
            const auto value = heard.peak.v[heard.at(row, l)];
            if (!value) continue;
            ++histogram[value];
            ++audible;
        }
    }
    float top = -120;
    if (audible) {
        const auto wanted = std::size_t(double(audible) * 0.997);
        std::size_t seen = 0, at = 1;
        for (; at + 1 < histogram.size(); ++at) {
            seen += histogram[at];
            if (seen > wanted) break;
        }
        top = LevelMap::db(std::uint8_t(at));
    }
    // A near-silent stream must not have its noise floor magnified into music.
    top = std::max(top, -60.0f);
    for (auto* map : {&heard.peak, &heard.energy, &heard.quick, &heard.quickPeak, &heard.percussion}) map->scaleTo(top);
    for (auto& value : heard.loudness) value = value <= -100 ? absent : std::clamp((value - top + 60) / 60, 0.0f, 1.2f);
    return !(cancel && cancel->load());
}

}
