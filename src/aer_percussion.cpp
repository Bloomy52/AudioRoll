// Drum strikes, found without reference to the notes' decisions.
//
// A strike candidate is a local peak of broadband novelty: how much the short window's bands rise over what they held
// just before, each band compared with its neighbours' past too so that vibrato sliding between bands is no onset
// (Boeck and Widmer's SuperFlux). A small network then says, from the shape of the strike, which registers were
// struck: low (kick, low tom), middle (snare, clap, tom) or high (hat, cymbal). Each strike is drawn as a bar that
// dies away with its own register's energy, on a key chosen from its colour; a low resonance that falls in pitch after
// the strike is followed down the keys.

#include "aer_internal.hpp"
#include "aer_net.hpp"

#include <array>
#include <cmath>
#include <stdexcept>

namespace audioroll::aer {

namespace {

#include "aer_drums.inc"

constexpr int drumFeatures = percussionBins * 3 + 16;
static_assert(drumFeatures <= netWidth);
// The bands (of percussionBins, 40 Hz to 14 kHz) each register is drawn and measured from.
constexpr std::array<std::pair<int, int>, percussionBands> registers{{{0, 6}, {6, 16}, {16, 24}}};
constexpr std::array<float, percussionBands> thresholds{0.45f, 0.45f, 0.4f};
constexpr std::size_t apart = 6; // Rows between two strikes in one register.
constexpr std::array<std::size_t, percussionBands> longest{35, 40, 90};

struct Levels {
    const Heard& heard;
    float band(std::ptrdiff_t row, int b) const {
        if (row < 0 || row >= std::ptrdiff_t(heard.rows)) return 0;
        return heard.percussion[std::size_t(row) * percussionBins + std::size_t(std::clamp(b, 0, percussionBins - 1))];
    }
    // The mean level of a register.
    float part(std::ptrdiff_t row, int r) const {
        float sum = 0;
        for (int b = registers[std::size_t(r)].first; b < registers[std::size_t(r)].second; ++b) sum += band(row, b);
        return sum / float(registers[std::size_t(r)].second - registers[std::size_t(r)].first);
    }
};

// How much a row stands above the three rows before the strike began, band by band.
float rise(const Levels& levels, std::ptrdiff_t row, int b) {
    float before = 0;
    for (const auto back : {2, 3, 4})
        for (int near = b - 1; near <= b + 1; ++near) before = std::max(before, levels.band(row - back, near));
    return std::max(0.0f, std::max(levels.band(row, b), levels.band(row + 1, b)) - before);
}

void describe(const Heard& heard, const Reconstruction& found, const std::vector<float>& novelty, std::ptrdiff_t row,
              float* f) {
    const Levels levels{heard};
    int i = 0;
    for (int b = 0; b < percussionBins; ++b) {
        const auto after = std::max({levels.band(row, b), levels.band(row + 1, b), levels.band(row + 2, b)});
        f[i++] = rise(levels, row, b) * 3;
        f[i++] = after;
        f[i++] = std::clamp((levels.band(row + 9, b) - after) * 3, -2.0f, 1.0f);
    }
    for (int r = 0; r < percussionBands; ++r) {
        const auto now = std::max(levels.part(row, r), levels.part(row + 1, r));
        f[i++] = std::clamp((levels.part(row + 5, r) - now) * 3, -2.0f, 1.0f);
        f[i++] = std::clamp((levels.part(row + 25, r) - now) * 3, -2.0f, 1.0f);
        f[i++] = std::clamp((levels.part(row - 10, r) - now) * 3, -2.0f, 1.0f);
    }
    f[i++] = novelty[std::size_t(row)] * 3;
    float around = 0;
    for (std::ptrdiff_t o = -50; o <= 50; ++o)
        if (row + o >= 0 && row + o < std::ptrdiff_t(novelty.size())) around = std::max(around, novelty[std::size_t(row + o)]);
    f[i++] = novelty[std::size_t(row)] / std::max(1e-3f, around);
    // How many keys are being struck at the same moment: a chord, rather than a drum.
    int keys = 0;
    for (int k = 0; k < spectrumKeys; ++k) keys += found.attack[std::size_t(row) * spectrumKeys + std::size_t(k)] > 0.1f;
    f[i++] = float(keys) / 20;
    // How peaked the strike's spectrum is: drums are broad, notes are lines.
    float lines = 0, count = 0;
    for (int lane = 12; lane < spectrumKeys; ++lane) {
        const auto at = std::min(heard.rows - 1, std::size_t(row) + 3);
        lines += heard.snr[heard.at(at, lane)], count += 1;
    }
    f[i++] = lines / count;
    f[i++] = heard.loudness[std::size_t(row)];
    f[i++] = std::clamp((heard.loudness[std::size_t(std::min(std::ptrdiff_t(heard.rows) - 1, row + 2))] -
                         heard.loudness[std::size_t(std::max<std::ptrdiff_t>(0, row - 3))]) * 3, -2.0f, 2.0f);
    while (i < drumFeatures) f[i++] = 0;
}

// Whether the loudest low resonance after a strike falls in pitch, as a tom's head does as it relaxes. Fills `path`
// with its key row by row.
bool falling(const Heard& heard, std::size_t row, std::vector<int>& path) {
    constexpr int lowest = 14, highest = 40; // D2 to E4.
    path.clear();
    float strongest = 0;
    int previous = -1;
    for (auto at = row + 1; at < std::min(heard.rows, row + 40); ++at) {
        int best = -1;
        float level = 0;
        const auto from = previous < 0 ? lowest : std::max(lowest, previous - 2);
        const auto to = previous < 0 ? highest : previous; // A relaxing head only ever falls.
        for (int lane = from; lane <= to; ++lane)
            if (heard.quick[heard.at(at, lane)] > level) level = heard.quick[heard.at(at, lane)], best = lane;
        strongest = std::max(strongest, level);
        if (best < 0 || level < strongest - 0.35f) break;
        previous = best;
        path.push_back(spectrumFirstKey + best);
    }
    // It must ring for a while and end clearly below where it began.
    return path.size() >= 12 && strongest > 0.4f && path.front() - path.back() >= 3 && path.front() - path.back() <= 14;
}

}

bool percussion(const Heard& heard, const Reconstruction& found, const std::atomic<bool>* cancel, Spectrogram& grid,
                Trace* trace) {
    const auto rows = heard.rows;
    const Levels levels{heard};
    std::vector<float> novelty(rows, 0);
    if (!parallelFor(rows, 256, cancel, [&](std::size_t row) {
            // The mean rise over all bands, or over the strongest register alone: a hat rises in a few bands only.
            float all = 0, best = 0;
            for (int r = 0; r < percussionBands; ++r) {
                float sum = 0;
                for (int b = registers[std::size_t(r)].first; b < registers[std::size_t(r)].second; ++b)
                    sum += rise(levels, std::ptrdiff_t(row), b);
                all += sum;
                best = std::max(best, sum / float(registers[std::size_t(r)].second - registers[std::size_t(r)].first));
            }
            novelty[row] = 0.5f * (all / percussionBins + best);
        }))
        return false;

    std::vector<std::size_t> candidates;
    for (std::size_t row = 0; row < rows; ++row) {
        if (novelty[row] < 0.025f) continue;
        bool peak = true;
        for (auto other = row >= 3 ? row - 3 : 0; other <= std::min(rows - 1, row + 3) && peak; ++other)
            peak = novelty[other] < novelty[row] || (novelty[other] == novelty[row] && other >= row);
        if (peak) candidates.push_back(row);
    }
    std::vector<float> verdict(candidates.size() * percussionBands, 0);
    if (trace) trace->drumInputs.resize(candidates.size() * drumFeatures);
    if (drumNet.layers && drumNet.inputs() != drumFeatures) throw std::logic_error("drum model does not match its inputs");
    if (!parallelFor(candidates.size(), 16, cancel, [&](std::size_t i) {
            std::array<float, drumFeatures> scratch;
            auto* features = trace ? trace->drumInputs.data() + i * drumFeatures : scratch.data();
            describe(heard, found, novelty, std::ptrdiff_t(candidates[i]), features);
            drumNet.run(features, &verdict[i * percussionBands], percussionBands);
        }))
        return false;
    if (trace) {
        trace->drumWidth = drumFeatures;
        trace->drumRows.assign(candidates.begin(), candidates.end());
    }

    std::vector<int> path;
    for (int r = 0; r < percussionBands; ++r) {
        std::vector<std::pair<std::size_t, float>> strikes;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const auto p = verdict[i * percussionBands + std::size_t(r)];
            if (p < thresholds[std::size_t(r)]) continue;
            if (!strikes.empty() && candidates[i] - strikes.back().first < apart) {
                if (p > strikes.back().second) strikes.back() = {candidates[i], p};
                continue;
            }
            strikes.push_back({candidates[i], p});
        }
        int key = 40 + r * 26;
        for (std::size_t s = 0; s < strikes.size(); ++s) {
            if (cancel && cancel->load()) return false;
            const auto [row, p] = strikes[s];
            const auto stop = s + 1 < strikes.size() ? strikes[s + 1].first - 1 : rows;
            // Colour: where in its register the strike's new energy lies.
            double weight = 0, position = 0;
            const auto [low, high] = registers[std::size_t(r)];
            for (int b = low; b < high; ++b) {
                const auto amount = std::pow(double(rise(levels, std::ptrdiff_t(row), b)), 2);
                weight += amount;
                position += amount * double(b - low) / double(high - low - 1);
            }
            const auto colour = weight > 0 ? position / weight : 0.5;
            const int candidate = (r == 0 ? 36 : r == 1 ? 60 : 88) + int(std::lround(colour * 11));
            if (s == 0 || std::abs(candidate - key) >= 3) key = candidate;
            const bool tom = r < 2 && falling(heard, row, path);

            float top = 0;
            for (auto at = row; at < std::min(rows, row + 4); ++at) top = std::max(top, levels.part(std::ptrdiff_t(at), r));
            const auto bright = std::clamp(0.62f + 0.38f * (top - 0.3f) / 0.5f, 0.62f, 1.0f);
            float shown = 1;
            const auto length = tom ? path.size() : longest[std::size_t(r)];
            for (auto at = row; at < std::min({stop, rows, row + length}); ++at) {
                // Fades to nothing as the register falls 16 dB from the strike's peak.
                const auto fallen = std::clamp(1 - (top - levels.part(std::ptrdiff_t(at), r)) * 60 / 16, 0.0f, 1.0f);
                if (!tom) shown = at < row + 3 ? 1.0f : std::min(shown, fallen);
                else shown = 1 - 0.5f * float(at - row) / float(length);
                if (shown * bright < 0.2f) break;
                const auto cell = at * percussionBands + std::size_t(r);
                grid.percussion[cell] = std::uint8_t(std::lround(255 * shown * bright));
                grid.percussionKey[cell] = std::uint8_t(tom && at > row ? path[std::min(path.size() - 1, at - row - 1)]
                                                        : tom ? path.front() : key);
            }
            // A dark row before the next strike, so it reads as a new one.
            if (stop < rows && stop > 0) grid.percussion[(stop) * percussionBands + std::size_t(r)] /= 4;
        }
    }
    return true;
}

}
