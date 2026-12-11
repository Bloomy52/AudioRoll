#include "aer_internal.hpp"
#include "aer_net.hpp"

#include <array>
#include <cmath>
#include <stdexcept>

namespace audioroll::aer {

namespace {

#include "aer_first.inc"
#include "aer_second.inc"

// What the second weighing knows beyond the first: how likely the explanations around this one are.
constexpr int contextFeatures = 38;
static_assert(cellFeatures + contextFeatures <= netWidth);

constexpr std::uint8_t drawnLevel = 125; // The quietest a drawn note is, as in detailed mode: above the roll's floor.

// Row * key probabilities from a weighing.
struct Verdict {
    UnitMap note, strike;
};

bool share(unsigned keepOneIn, std::size_t row, int key) {
    auto h = std::uint64_t(row) * 0x9E3779B97F4A7C15ull + std::uint64_t(key) * 0xC2B2AE3D27D4EB4Full;
    h ^= h >> 29;
    return h % std::max(1u, keepOneIn) == 0;
}

struct Context {
    const Reconstruction& found;
    const Verdict& first;
    std::size_t rows;
    std::vector<std::vector<float>> mean, most, strikes; // Per key and event.
    std::vector<float> likely;                           // Per row: keys likelier than not.

    Context(const Reconstruction& f, const Verdict& v, std::size_t r) : found(f), first(v), rows(r), likely(r, 0) {
        mean.resize(spectrumKeys), most.resize(spectrumKeys), strikes.resize(spectrumKeys);
        for (int key = 0; key < spectrumKeys; ++key) {
            for (const auto& event : found.events[std::size_t(key)]) {
                float sum = 0, best = 0, struck = 0;
                for (auto row = event.first; row < event.end; ++row) {
                    const auto p = v.note[row * spectrumKeys + std::size_t(key)];
                    sum += p, best = std::max(best, p);
                    if (row < event.first + 6) struck = std::max(struck, v.strike[row * spectrumKeys + std::size_t(key)]);
                }
                mean[std::size_t(key)].push_back(sum / float(event.end - event.first));
                most[std::size_t(key)].push_back(best);
                strikes[std::size_t(key)].push_back(struck);
            }
        }
        for (std::size_t row = 0; row < rows; ++row)
            for (int key = 0; key < spectrumKeys; ++key) likely[row] += v.note[row * spectrumKeys + std::size_t(key)] > 0.5f;
    }

    void describe(std::size_t row, int key, float* f) const {
        const auto read = [&](const UnitMap& map, std::ptrdiff_t r, int k) {
            if (k < 0 || k >= spectrumKeys || r < 0 || r >= std::ptrdiff_t(rows)) return 0.0f;
            return map[std::size_t(r) * spectrumKeys + std::size_t(k)];
        };
        const auto r = std::ptrdiff_t(row);
        const auto p = [&](int k, std::ptrdiff_t at) { return read(first.note, at, k); };
        const auto q = [&](int k, std::ptrdiff_t at) { return read(first.strike, at, k); };
        int i = 0;
        f[i++] = p(key, r);
        f[i++] = q(key, r);
        for (const int o : {-3, -1, 1, 3}) f[i++] = q(key, r + o);
        for (const int o : {-25, -10, -3, 3, 10, 25}) f[i++] = p(key, r + o);
        float below = 0;
        for (const int d : {12, 19, 24, 28, 31, 36}) {
            f[i++] = p(key - d, r);
            below = std::max(below, p(key - d, r));
        }
        for (const int d : {12, 19, 24}) f[i++] = p(key + d, r);
        for (const int d : {-2, -1, 1, 2}) f[i++] = p(key + d, r);
        const auto event = [&](int k, const std::vector<std::vector<float>>& values) {
            if (k < 0 || k >= spectrumKeys) return 0.0f;
            const auto e = found.eventAt[row * spectrumKeys + std::size_t(k)];
            return e < 0 ? 0.0f : values[std::size_t(k)][std::size_t(e)];
        };
        f[i++] = event(key, mean);
        f[i++] = event(key, most);
        f[i++] = event(key, strikes);
        f[i++] = event(key - 12, mean);
        f[i++] = event(key - 19, mean);
        float lane = 0;
        for (int o = -50; o <= 50; o += 5) lane = std::max(lane, p(key, r + o));
        f[i++] = lane;
        f[i++] = likely[row] / 10;
        f[i++] = q(key - 12, r);
        f[i++] = q(key - 19, r);
        f[i++] = p(key, r) - below;
        while (i < contextFeatures) f[i++] = 0;
    }
};

// Weighs every moment of every event, a key per worker. `context` adds the first weighing's verdict.
bool weigh(const Heard& heard, const Reconstruction& found, const Net& net, const Context* context,
           const std::atomic<bool>* cancel, Trace* trace, Verdict& out) {
    const auto rows = heard.rows;
    out.note.v.assign(rows * spectrumKeys, 0);
    out.strike.v.assign(rows * spectrumKeys, 0);
    const bool tracing = trace && trace->stage == (context ? 2 : 1);
    const auto width = cellFeatures + (context ? contextFeatures : 0);
    if (net.layers && net.inputs() != width) throw std::logic_error("acoustic event model does not match its inputs");
    std::vector<std::vector<Trace::Cell>> cells(tracing ? spectrumKeys : 0);
    std::vector<std::vector<float>> inputs(tracing ? spectrumKeys : 0);
    if (!parallelFor(spectrumKeys, 1, cancel, [&](std::size_t key) {
            std::array<float, netWidth> f{};
            for (const auto& event : found.events[key]) {
                if (cancel && cancel->load()) return;
                for (auto row = event.first; row < event.end; ++row) {
                    const bool keep = tracing && share(trace->keepOneIn, row, int(key));
                    if (!keep && !net.layers) continue;
                    describeCell(heard, found, row, int(key), f.data());
                    if (context) context->describe(row, int(key), f.data() + cellFeatures);
                    if (keep) {
                        cells[key].push_back({std::uint8_t(int(key) + spectrumFirstKey), std::uint32_t(row)});
                        inputs[key].insert(inputs[key].end(), f.begin(), f.begin() + width);
                    }
                    float verdict[2];
                    net.run(f.data(), verdict, 2);
                    out.note.set(row * spectrumKeys + key, verdict[0]);
                    out.strike.set(row * spectrumKeys + key, verdict[1]);
                }
            }
        }))
        return false;
    if (tracing) {
        trace->width = width;
        for (std::size_t key = 0; key < spectrumKeys; ++key) {
            trace->cells.insert(trace->cells.end(), cells[key].begin(), cells[key].end());
            trace->inputs.insert(trace->inputs.end(), inputs[key].begin(), inputs[key].end());
        }
    }
    return true;
}

// Draws each key's bars from the verdict. Which moments belong to a bar is decided for the key as a whole: the on/off
// path with the greatest sum of log odds, where beginning and ending a bar each cost something (a two-state Viterbi
// decode). A dip inside a confident note is then bridged, a confident stretch inside a doubtful one is drawn alone,
// and a faint flicker is not worth a bar. A bar is split where the key is struck again.
bool draw(const Heard& heard, const Verdict& verdict, const Decoding& how, const std::atomic<bool>* cancel, Spectrogram& grid) {
    const auto rows = heard.rows;
    return parallelFor(spectrumKeys, 1, cancel, [&](std::size_t key) {
        const auto note = [&](std::size_t row) { return verdict.note[row * spectrumKeys + key]; };
        const auto strike = [&](std::size_t row) { return verdict.strike[row * spectrumKeys + key]; };
        const auto struck = [&](std::size_t row) {
            const auto s = strike(row);
            if (s < how.split) return false;
            for (auto other = row >= 4 ? row - 4 : 0; other <= std::min(rows - 1, row + 4); ++other)
                if (strike(other) > s || (strike(other) == s && other < row)) return false;
            return true;
        };
        const auto paint = [&](std::size_t first, std::size_t end) {
            // Begin where the note is struck, if it is struck, not on the faint edge before.
            float sharpest = 0;
            auto attacked = first;
            for (auto r = first; r < std::min(end, first + 8); ++r)
                if (strike(r) > sharpest) sharpest = strike(r), attacked = r;
            if (sharpest >= how.anchor && attacked > first) first = attacked - 1;
            if (end - first < std::size_t(how.path ? how.shortest : how.minimum)) return;
            for (auto row = first; row < end; ++row) {
                const auto at = row * spectrumKeys + key;
                const auto here = heard.at(row, int(key));
                // As detailed mode shows loudness: 48 dB below the loud end up to it.
                const auto loudness = std::clamp((std::max(heard.peak[here], heard.energy[here]) * 60 - 12) / 48, 0.0f, 1.0f);
                grid.level[at] = std::uint8_t(std::max<int>(drawnLevel, int(std::lround(loudness * 255))));
                grid.balance[at] = std::uint8_t(std::lround(255 * heard.pan[here]));
            }
        };
        const auto bars = [&](std::size_t first, std::size_t end) {
            for (auto at = first + 6; at + 2 < end; ++at) {
                if (!struck(at)) continue;
                // A dark row before the new strike keeps the two bars apart on the roll.
                paint(first, at - 1);
                first = at;
                at += 5;
            }
            paint(first, end);
        };
        if (!how.path) {
            for (std::size_t row = 0; row < rows;) {
                if (note(row) < how.keep) { ++row; continue; }
                auto first = row, end = row;
                float best = 0, sum = 0;
                for (; end < rows && note(end) >= how.keep; ++end) {
                    best = std::max(best, note(end));
                    sum += note(end);
                }
                row = end;
                if (best < how.start || sum < how.mean * float(end - first)) continue;
                bars(first, end);
            }
            return;
        }
        // Stretches where the key is at all likely, each decoded on its own: off at both ends.
        thread_local std::vector<float> on, off;
        thread_local std::vector<std::uint8_t> cameFromOn, stayedOff;
        const auto floor = 1 / (1 + std::exp(how.limit));
        for (std::size_t row = 0; row < rows;) {
            if (note(row) <= floor) { ++row; continue; }
            auto from = row, to = row;
            int quiet = 0;
            for (; to < rows && quiet < 12; ++to) quiet = note(to) <= floor ? quiet + 1 : 0;
            row = to;
            const auto n = to - from;
            on.assign(n, 0), off.assign(n, 0), cameFromOn.assign(n, 0), stayedOff.assign(n, 0);
            float wasOn = -1e9f, wasOff = 0;
            for (std::size_t i = 0; i < n; ++i) {
                const auto p = std::clamp(note(from + i), 0.002f, 0.998f);
                const auto odds = std::clamp(std::log(p / (1 - p)) + how.bias, -how.limit, how.limit);
                float sharpest = 0;
                for (auto r = from + i >= 2 ? from + i - 2 : 0; r <= std::min(rows - 1, from + i + 3); ++r)
                    sharpest = std::max(sharpest, strike(r));
                const auto begun = wasOff - (how.begin - how.struck * sharpest);
                cameFromOn[i] = wasOn >= begun;
                on[i] = odds + std::max(wasOn, begun);
                const auto ended = wasOn - how.finish;
                stayedOff[i] = wasOff >= ended;
                off[i] = std::max(wasOff, ended);
                wasOn = on[i], wasOff = off[i];
            }
            // Back along the best path, which ends off (or on, paying to end).
            bool isOn = on[n - 1] - how.finish > off[n - 1];
            auto end = n;
            for (auto i = n; i-- > 0;) {
                if (isOn) {
                    if (!cameFromOn[i]) {
                        bars(from + i, from + end);
                        isOn = false;
                    }
                } else if (!stayedOff[i]) {
                    isOn = true;
                    end = i;
                }
            }
            if (isOn) bars(from, from + end);
        }
    });
}

// Drops what a trace holds of rows past the audio's end: there is no truth to label them with.
void keepWithin(Trace& trace, std::size_t rows) {
    const auto compact = [rows](auto& entries, std::vector<float>& inputs, int width, auto rowOf) {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (rowOf(entries[i]) >= rows) continue;
            entries[kept] = entries[i];
            std::copy_n(inputs.begin() + std::ptrdiff_t(i * std::size_t(width)), width,
                        inputs.begin() + std::ptrdiff_t(kept * std::size_t(width)));
            ++kept;
        }
        entries.resize(kept);
        inputs.resize(kept * std::size_t(width));
    };
    compact(trace.cells, trace.inputs, trace.width, [](const Trace::Cell& cell) { return std::size_t(cell.row); });
    compact(trace.drumRows, trace.drumInputs, trace.drumWidth, [](std::uint32_t row) { return std::size_t(row); });
}

}

Spectrogram analyze(const std::vector<std::int16_t>& stereo, unsigned rate, const std::atomic<bool>* cancel,
                    std::optional<SampleLoop> loop, Trace* trace) {
    Spectrogram grid;
    if (stereo.size() < 2 || rate < 8000 || (cancel && cancel->load())) return grid;
    Heard heard;
    std::size_t rows = 0;
    if (!listen(stereo, rate, loop, cancel, heard, rows)) return {};
    Reconstruction found;
    if (!reconstruct(heard, cancel, found)) return {};

    Verdict first;
    if (!weigh(heard, found, firstNet, nullptr, cancel, trace, first)) return {};
    Verdict second;
    {
        const Context context(found, first, heard.rows);
        if (!weigh(heard, found, secondNet, &context, cancel, trace, second)) return {};
    }
    auto& verdict = secondNet.layers ? second : first;
    if (!poolRepeats(heard, cancel, verdict.note, verdict.strike)) return {};

    grid.hop = heard.hop;
    grid.rows = heard.rows;
    grid.level.assign(grid.rows * spectrumKeys, 0);
    grid.balance.assign(grid.rows * spectrumKeys, 128);
    grid.percussion.assign(grid.rows * percussionBands, 0);
    grid.percussionKey.assign(grid.rows * percussionBands, 0);
    for (std::size_t row = 0; row < grid.rows; ++row)
        for (int band = 0; band < percussionBands; ++band)
            grid.percussionKey[row * percussionBands + std::size_t(band)] = std::uint8_t(48 + band * 24);
    if (trace && trace->stage == 3) {
        trace->note.resize(rows * spectrumKeys), trace->strike.resize(rows * spectrumKeys);
        trace->candidate.resize(rows * spectrumKeys);
        for (std::size_t i = 0; i < trace->note.size(); ++i) trace->note[i] = verdict.note[i], trace->strike[i] = verdict.strike[i];
        for (std::size_t i = 0; i < trace->candidate.size(); ++i) trace->candidate[i] = found.eventAt[i] >= 0;
    }
    constexpr Decoding decoding;
    if (!draw(heard, verdict, trace && trace->decoding ? *trace->decoding : decoding, cancel, grid)) return {};
    if (!percussion(heard, found, cancel, grid, trace)) return {};
    // Back to the audio's own length: what was heard past a loop's end has served.
    grid.rows = rows;
    grid.level.resize(rows * spectrumKeys);
    grid.balance.resize(rows * spectrumKeys);
    grid.percussion.resize(rows * percussionBands);
    grid.percussionKey.resize(rows * percussionBands);
    if (trace) keepWithin(*trace, rows);
    detail::chooseRange(grid, StreamAnalysis::Detailed, cancel);
    if (cancel && cancel->load()) return {};
    return grid;
}

}
