// Music repeats itself. Where a stretch of the stream sounds like another, a note judged one way here and another way
// there is judged on both, cell by cell, and only where the sound at that very key agrees: a repeat may settle a doubt,
// never add a note the audio here does not hold.

#include "aer_internal.hpp"

#include <array>
#include <cmath>

namespace audioroll::aer {

namespace {

constexpr std::size_t step = 4;      // Rows per summary frame.
constexpr std::size_t phrase = 40;   // Frames per phrase compared: 1.6 s.
constexpr float alike = 0.86f;       // How alike two phrases' summaries must be.
constexpr std::size_t most = 4;      // Repeats listened to per phrase.
constexpr std::size_t reach = 4500;  // Frames either side searched (3 minutes), so long streams cost in proportion.
constexpr float sameLevel = 0.12f;   // About 7 dB: a cell agrees when its peak here and there are this close.

struct Repeat {
    std::ptrdiff_t lag; // Rows from the phrase to its repeat.
    float likeness;
};

// Sums in lanes, which the compiler can vectorise; it may not reorder a plain running sum of floats.
float dot(const float* a, const float* b, std::size_t count) {
    constexpr std::size_t width = 16;
    static_assert(phrase * spectrumKeys % width == 0);
    std::array<float, width> sums{};
    for (std::size_t i = 0; i < count; i += width)
        for (std::size_t w = 0; w < width; ++w) sums[w] += a[i + w] * b[i + w];
    float sum = 0;
    for (const auto part : sums) sum += part;
    return sum;
}

}

bool poolRepeats(const Heard& heard, const std::atomic<bool>* cancel, UnitMap& note, UnitMap& strike) {
    const auto rows = heard.rows;
    const auto frames = rows / step;
    if (frames < 3 * phrase) return !(cancel && cancel->load());
    // Each frame: the loudest peak per key, about its own mean, at unit length.
    std::vector<float> summary(frames * spectrumKeys, 0);
    for (std::size_t f = 0; f < frames; ++f) {
        auto* out = &summary[f * spectrumKeys];
        for (std::size_t row = f * step; row < (f + 1) * step; ++row)
            for (int k = 0; k < spectrumKeys; ++k) out[k] = std::max(out[k], heard.peak[heard.at(row, k)]);
        float mean = 0, length = 0;
        for (int k = 0; k < spectrumKeys; ++k) mean += out[k];
        mean /= spectrumKeys;
        for (int k = 0; k < spectrumKeys; ++k) out[k] -= mean, length += out[k] * out[k];
        length = std::sqrt(length);
        for (int k = 0; k < spectrumKeys; ++k) out[k] = length > 0.3f ? out[k] / length : 0;
    }

    const auto phrases = (frames + phrase - 1) / phrase;
    std::vector<std::vector<Repeat>> repeats(phrases);
    if (!parallelFor(phrases, 1, cancel, [&](std::size_t p) {
            const auto from = std::min(p * phrase, frames - phrase);
            std::vector<float> likeness(frames - phrase + 1, 0);
            const auto end = std::min(likeness.size(), from + reach);
            for (auto other = from > reach ? from - reach : 0; other < end; ++other) {
                if (other + phrase / 2 > from && from + phrase / 2 > other) continue;
                likeness[other] = dot(&summary[from * spectrumKeys], &summary[other * spectrumKeys],
                                      phrase * spectrumKeys) / float(phrase);
            }
            for (std::size_t found = 0; found < most; ++found) {
                const auto best = std::size_t(std::max_element(likeness.begin(), likeness.end()) - likeness.begin());
                if (likeness[best] < alike) break;
                // Settle the lag to a row.
                const auto coarse = (std::ptrdiff_t(best) - std::ptrdiff_t(from)) * std::ptrdiff_t(step);
                std::ptrdiff_t lag = coarse;
                float closest = 1e30f;
                for (auto candidate = coarse - 3; candidate <= coarse + 3; ++candidate) {
                    float difference = 0;
                    for (std::size_t row = from * step; row < (from + phrase) * step; row += 2) {
                        const auto there = std::ptrdiff_t(row) + candidate;
                        if (there < 0 || there >= std::ptrdiff_t(rows)) continue;
                        for (int k = 0; k < spectrumKeys; ++k) {
                            const auto d = heard.quick[heard.at(row, k)] - heard.quick[heard.at(std::size_t(there), k)];
                            difference += d * d;
                        }
                    }
                    if (difference < closest) closest = difference, lag = candidate;
                }
                repeats[p].push_back({lag, likeness[best]});
                const auto low = best >= phrase / 2 ? best - phrase / 2 : 0;
                std::fill(likeness.begin() + std::ptrdiff_t(low),
                          likeness.begin() + std::ptrdiff_t(std::min(likeness.size(), best + phrase / 2)), 0.0f);
            }
        }))
        return false;

    const auto before = note;
    const auto struck = strike;
    return parallelFor(rows, 64, cancel, [&](std::size_t row) {
        const auto& found = repeats[std::min(phrases - 1, row / (phrase * step))];
        if (found.empty()) return;
        for (int k = 0; k < spectrumKeys; ++k) {
            const auto at = row * spectrumKeys + std::size_t(k);
            const auto here = heard.peak[heard.at(row, k)];
            // Nothing at the key here, nothing for a repeat to confirm.
            if (here <= 0.08f || (before[at] < 0.03f)) continue;
            float weight = 0, sum = 0, strikes = 0;
            for (const auto& repeat : found) {
                const auto there = std::ptrdiff_t(row) + repeat.lag;
                if (there < 0 || there >= std::ptrdiff_t(rows)) continue;
                if (std::abs(heard.peak[heard.at(std::size_t(there), k)] - here) > sameLevel) continue;
                const auto trust = (repeat.likeness - alike) / (1 - alike) * 0.7f + 0.3f;
                const auto from = std::size_t(there) * spectrumKeys + std::size_t(k);
                weight += trust;
                sum += trust * before[from];
                strikes += trust * struck[from];
            }
            if (weight <= 0) continue;
            // Never more than half the say to the repeats.
            const auto share = weight / (weight + 1) * 0.65f;
            note.set(at, before[at] + share * (sum / weight - before[at]));
            strike.set(at, struck[at] + 0.5f * share * (strikes / weight - struck[at]));
        }
    });
}

}
