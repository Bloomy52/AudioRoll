#include "aer_internal.hpp"

#include <array>
#include <cmath>

namespace audioroll::aer {

namespace {

// A partial counts as there when it stands about 6 dB above its surroundings and within 55 dB of the loud end.
constexpr float presentPeak = 0.08f, presentSnr = 0.2f;
constexpr float attackThreshold = 0.07f; // A rise of about 4 dB in a key's partials within 50 ms.

bool there(const Heard& h, std::ptrdiff_t row, int lane) {
    return h.read(h.peak, row, lane) > presentPeak && h.read(h.snr, row, lane) > presentSnr;
}

// The short window can only name keys from about C4 up; there its peaks catch notes too brief for the long one.
bool briefly(const Heard& h, std::ptrdiff_t row, int lane) {
    return lane >= 36 && h.read(h.quickPeak, row, lane) > 2 * presentPeak && h.read(h.quickSnr, row, lane) > 2 * presentSnr;
}

// Peaks linked row to row by nearest pitch (McAulay and Quatieri, 1986), a partial surviving gaps of two rows.
void followPartials(const Heard& heard, Reconstruction& out) {
    struct Live {
        std::int32_t id;
        float pitch;
        std::uint32_t last;
    };
    std::vector<Live> live, next;
    std::vector<std::vector<float>> pitches;
    out.trajectoryAt.assign(heard.rows * lanes, -1);
    std::vector<char> taken;
    for (std::size_t row = 0; row < heard.rows; ++row) {
        taken.assign(live.size(), 0);
        next.clear();
        for (int lane = 0; lane < lanes; ++lane) {
            if (!there(heard, std::ptrdiff_t(row), lane)) continue;
            const float pitch = float(lane) + heard.cents[heard.at(row, lane)];
            // `live` is ordered by pitch, as the peaks are.
            std::ptrdiff_t best = -1;
            float distance = 0.7f;
            auto from = std::lower_bound(live.begin(), live.end(), pitch - 0.7f,
                                         [](const Live& l, float p) { return l.pitch < p; });
            for (auto it = from; it != live.end() && it->pitch <= pitch + 0.7f; ++it) {
                const auto i = it - live.begin();
                const auto d = std::abs(it->pitch - pitch) + 0.1f * float(row - it->last - 1);
                if (!taken[std::size_t(i)] && d < distance) distance = d, best = i;
            }
            std::int32_t id;
            if (best >= 0) {
                taken[std::size_t(best)] = 1;
                id = live[std::size_t(best)].id;
            } else {
                id = std::int32_t(out.trajectories.size());
                out.trajectories.push_back({std::uint32_t(row), std::uint32_t(row), 0, 0});
                pitches.emplace_back();
            }
            auto& trajectory = out.trajectories[std::size_t(id)];
            trajectory.last = std::uint32_t(row);
            pitches[std::size_t(id)].push_back(pitch);
            out.trajectoryAt[heard.at(row, lane)] = id;
            next.push_back({id, pitch, std::uint32_t(row)});
        }
        for (std::size_t i = 0; i < live.size(); ++i)
            if (!taken[i] && row - live[i].last <= 2) next.push_back(live[i]);
        std::sort(next.begin(), next.end(), [](const Live& a, const Live& b) { return a.pitch < b.pitch; });
        live.swap(next);
    }
    for (std::size_t id = 0; id < pitches.size(); ++id) {
        const auto& p = pitches[id];
        auto& trajectory = out.trajectories[id];
        const auto n = std::min<std::size_t>(p.size(), 20);
        if (n >= 4) {
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            for (std::size_t i = 0; i < n; ++i) sx += double(i), sy += p[i], sxx += double(i * i), sxy += double(i) * p[i];
            const auto d = double(n) * sxx - sx * sx;
            trajectory.glide = float((double(n) * sxy - sx * sy) / d / heard.hop);
        }
        if (p.size() >= 20) {
            double sum = 0;
            std::size_t count = 0;
            for (std::size_t i = 8; i + 8 < p.size(); ++i, ++count) {
                float mean = 0;
                for (std::size_t j = i - 8; j <= i + 8; ++j) mean += p[j];
                mean /= 17;
                sum += double(p[i] - mean) * double(p[i] - mean);
            }
            trajectory.wobble = count ? float(std::sqrt(sum / double(count))) : 0;
        }
    }
}

// How alike two series move: Pearson's correlation, 0 when either holds still.
float correlation(const std::vector<float>& a, const std::vector<float>& b) {
    const auto n = a.size();
    if (n < 4) return 0;
    double sa = 0, sb = 0;
    for (std::size_t i = 0; i < n; ++i) sa += a[i], sb += b[i];
    const auto ma = sa / double(n), mb = sb / double(n);
    double ab = 0, aa = 0, bb = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const auto x = a[i] - ma, y = b[i] - mb;
        ab += x * y, aa += x * x, bb += y * y;
    }
    return aa > 1e-8 && bb > 1e-8 ? float(ab / std::sqrt(aa * bb)) : 0;
}

float logRows(std::ptrdiff_t rows) { return float(std::log1p(double(std::max<std::ptrdiff_t>(0, rows))) / 6); }

void describeEvent(const Heard& heard, const Reconstruction& found, int key, const Event& event, float* f) {
    const auto first = std::ptrdiff_t(event.first), end = std::ptrdiff_t(event.end);
    const auto length = end - first;
    // The envelopes of the event and a little either side, where attacks and releases tell notes apart. Long events are
    // judged on their first four seconds.
    const auto from = std::max<std::ptrdiff_t>(0, first - 5), to = std::min(std::ptrdiff_t(heard.rows), std::min(end + 5, first + 400));
    thread_local std::vector<float> own, second, third, below12, below19;
    own.clear(), second.clear(), third.clear(), below12.clear(), below19.clear();
    for (auto row = from; row < to; ++row) {
        own.push_back(heard.read(heard.quick, row, key));
        second.push_back(heard.read(heard.quick, row, key + 12));
        third.push_back(heard.read(heard.quick, row, key + 19));
        below12.push_back(heard.read(heard.quick, row, key - 12));
        below19.push_back(heard.read(heard.quick, row, key - 19));
    }
    float peak[4] = {}, presence[3] = {}, most = 0, snr = 0, cents = 0, centsSquared = 0, harmonicCents = 0, harmonicCount = 0;
    float pan12 = 0, pan19 = 0, pan2 = 0, parent12 = 0, parent19 = 0, standing = 0, startLevel = 0, endLevel = 0;
    float pans12 = 0, pans19 = 0, pans2 = 0, centsCount = 0;
    thread_local std::vector<float> pitchOwn, pitchBelow, pitchOwn2, pitchAbove;
    pitchOwn.clear(), pitchBelow.clear(), pitchOwn2.clear(), pitchAbove.clear();
    const auto judged = std::min(length, std::ptrdiff_t(400));
    for (std::ptrdiff_t i = 0; i < judged; ++i) {
        const auto row = first + i;
        const int offsets[4] = {0, 12, 19, 24};
        for (int h = 0; h < 4; ++h) peak[h] += heard.read(heard.peak, row, key + offsets[h]);
        for (int h = 0; h < 3; ++h) presence[h] += there(heard, row, key + offsets[h]);
        most = std::max(most, heard.read(heard.peak, row, key));
        snr += heard.read(heard.snr, row, key);
        standing += found.rowPeak[std::size_t(row)] - heard.read(heard.peak, row, key);
        parent12 += heard.read(heard.peak, row, key - 12);
        parent19 += heard.read(heard.peak, row, key - 19);
        if (i < (judged + 2) / 3) startLevel += heard.read(heard.quick, row, key);
        if (i >= judged - (judged + 2) / 3) endLevel += heard.read(heard.quick, row, key);
        if (!there(heard, row, key)) continue;
        const auto at = heard.at(std::size_t(row), key);
        const auto c = heard.cents[at];
        cents += c, centsSquared += c * c, centsCount += 1;
        if (there(heard, row, key + 12)) {
            const auto up = heard.at(std::size_t(row), key + 12);
            harmonicCents += std::abs(heard.cents[up] - c), harmonicCount += 1;
            pan2 += std::abs(heard.pan[at] - heard.pan[up]), pans2 += 1;
            pitchOwn2.push_back(c), pitchAbove.push_back(heard.cents[up]);
        }
        if (there(heard, row, key - 12)) {
            const auto down = heard.at(std::size_t(row), key - 12);
            pan12 += std::abs(heard.pan[at] - heard.pan[down]), pans12 += 1;
            pitchOwn.push_back(c), pitchBelow.push_back(heard.cents[down]);
        }
        if (there(heard, row, key - 19)) {
            pan19 += std::abs(heard.pan[at] - heard.pan[heard.at(std::size_t(row), key - 19)]), pans19 += 1;
        }
    }
    const auto n = float(std::max<std::ptrdiff_t>(1, judged));
    const auto third_ = float((judged + 2) / 3);
    const auto attackNear = [&](int other) {
        float best = 0;
        if (other < 0) return best;
        for (auto row = std::max<std::ptrdiff_t>(0, first - 3); row <= std::min(std::ptrdiff_t(heard.rows) - 1, first + 3); ++row)
            best = std::max(best, found.attack[std::size_t(row) * spectrumKeys + std::size_t(other)]);
        return best;
    };
    // When the partial in a lane began, for the event's first rows.
    const auto born = [&](int lane) -> std::ptrdiff_t {
        if (lane < 0 || lane >= lanes) return -1;
        for (auto row = first; row < std::min(end, first + 6); ++row) {
            const auto id = found.trajectoryAt[heard.at(std::size_t(row), lane)];
            if (id >= 0) return std::ptrdiff_t(found.trajectories[std::size_t(id)].first);
        }
        return -1;
    };
    const auto bornOwn = born(key), born2 = born(key + 12), born12 = born(key - 12);
    float glide = 0, wobble = 0;
    for (auto row = first; row < std::min(end, first + 6); ++row) {
        const auto id = found.trajectoryAt[heard.at(std::size_t(row), key)];
        if (id < 0) continue;
        glide = found.trajectories[std::size_t(id)].glide;
        wobble = found.trajectories[std::size_t(id)].wobble;
        break;
    }
    const auto together = [](std::ptrdiff_t a, std::ptrdiff_t b) {
        return a < 0 || b < 0 ? 1.0f : float(std::min<std::ptrdiff_t>(50, std::abs(a - b))) / 50;
    };
    int i = 0;
    f[i++] = logRows(length);
    for (int h = 0; h < 4; ++h) f[i++] = peak[h] / n;
    for (int h = 0; h < 3; ++h) f[i++] = presence[h] / n;
    f[i++] = most;
    f[i++] = snr / n;
    f[i++] = correlation(own, second);
    f[i++] = correlation(own, third);
    f[i++] = key >= 12 ? correlation(own, below12) : 0;
    f[i++] = key >= 19 ? correlation(own, below19) : 0;
    const auto meanCents = centsCount ? cents / centsCount : 0;
    f[i++] = std::abs(meanCents) * 2;
    f[i++] = centsCount ? std::sqrt(std::max(0.0f, centsSquared / centsCount - meanCents * meanCents)) * 5 : 0;
    f[i++] = harmonicCount ? harmonicCents / harmonicCount * 5 : 1;
    f[i++] = attackNear(key) * 3;
    f[i++] = attackNear(key - 12) * 3;
    f[i++] = attackNear(key - 19) * 3;
    f[i++] = bornOwn < 0 ? 0 : logRows(first - bornOwn);
    f[i++] = together(bornOwn, born2);
    f[i++] = together(bornOwn, born12);
    f[i++] = std::clamp(glide / 20, -1.0f, 1.0f);
    f[i++] = std::min(1.0f, wobble * 5);
    f[i++] = correlation(pitchOwn, pitchBelow);
    f[i++] = correlation(pitchOwn2, pitchAbove);
    f[i++] = pans12 ? pan12 / pans12 * 3 : 0;
    f[i++] = pans19 ? pan19 / pans19 * 3 : 0;
    f[i++] = pans2 ? pan2 / pans2 * 3 : 0;
    f[i++] = (endLevel - startLevel) / std::max(1.0f, third_) * 3;
    f[i++] = parent12 / n;
    f[i++] = parent19 / n;
    f[i++] = standing / n;
    static_assert(eventFeatures == 34);
}

}

bool reconstruct(const Heard& heard, const std::atomic<bool>* cancel, Reconstruction& out) {
    followPartials(heard, out);
    if (cancel && cancel->load()) return false;
    const auto rows = heard.rows;
    out.rowPeak.assign(rows, 0);
    out.rowCount.assign(rows, 0);
    for (std::size_t row = 0; row < rows; ++row) {
        for (int lane = 0; lane < spectrumKeys; ++lane) {
            out.rowPeak[row] = std::max(out.rowPeak[row], heard.peak[heard.at(row, lane)]);
            out.rowCount[row] += there(heard, std::ptrdiff_t(row), lane) / 40.0f;
        }
    }
    // A key's attack: how much its first three partials rise within 50 ms, heard through the short window.
    out.attack.v.assign(rows * spectrumKeys, 0);
    if (!parallelFor(spectrumKeys, 1, cancel, [&](std::size_t key) {
            const int k = int(key);
            const auto level = [&](std::ptrdiff_t row) {
                return (heard.read(heard.quick, row, k) + heard.read(heard.quick, row, k + 12) +
                        heard.read(heard.quick, row, k + 19)) / 3;
            };
            for (std::ptrdiff_t row = 0; row < std::ptrdiff_t(rows); ++row)
                out.attack.set(std::size_t(row) * spectrumKeys + key, std::max(0.0f, level(row + 2) - level(row - 3)));
        }))
        return false;

    out.events.assign(spectrumKeys, {});
    out.described.assign(spectrumKeys, {});
    out.eventAt.assign(rows * spectrumKeys, -1);
    return parallelFor(spectrumKeys, 1, cancel, [&](std::size_t key) {
        const int k = int(key);
        // Evidence for the key: its own partial, or, for a weak fundamental, two of its next three.
        std::vector<char> support(rows, 0);
        for (std::size_t row = 0; row < rows; ++row) {
            const auto r = std::ptrdiff_t(row);
            support[row] = there(heard, r, k) || briefly(heard, r, k) ||
                           there(heard, r, k + 12) + there(heard, r, k + 19) + there(heard, r, k + 24) >= 2;
        }
        // Dropouts of up to two rows do not end an event.
        for (std::size_t row = 1; row < rows; ++row) {
            if (support[row] || !support[row - 1]) continue;
            auto next = row;
            while (next < rows && !support[next] && next - row < 3) ++next;
            if (next < rows && support[next] && next - row <= 2) std::fill(support.begin() + std::ptrdiff_t(row), support.begin() + std::ptrdiff_t(next), 1);
        }
        const auto attack = [&](std::size_t row) { return out.attack[row * spectrumKeys + key]; };
        const auto struck = [&](std::size_t row) {
            const auto a = attack(row);
            if (a < attackThreshold) return false;
            for (auto other = row >= 4 ? row - 4 : 0; other <= std::min(rows - 1, row + 4); ++other)
                if (attack(other) > a || (attack(other) == a && other < row)) return false;
            return true;
        };
        auto& events = out.events[key];
        for (std::size_t row = 0; row < rows;) {
            if (!support[row]) { ++row; continue; }
            auto first = row;
            auto end = row;
            while (end < rows && support[end]) ++end;
            for (auto at = first + 4; at < end; ++at) {
                if (!struck(at)) continue;
                events.push_back({std::uint32_t(first), std::uint32_t(at)});
                first = at;
                at += 3;
            }
            events.push_back({std::uint32_t(first), std::uint32_t(end)});
            row = end;
        }
        out.described[key].assign(events.size() * eventFeatures, 0);
        for (std::size_t e = 0; e < events.size(); ++e)
            for (auto row = events[e].first; row < events[e].end; ++row) out.eventAt[row * spectrumKeys + key] = std::int32_t(e);
    }) && parallelFor(spectrumKeys, 1, cancel, [&](std::size_t key) {
        const auto& events = out.events[key];
        for (std::size_t e = 0; e < events.size(); ++e)
            describeEvent(heard, out, int(key), events[e], &out.described[key][e * eventFeatures]);
    });
}

void describeCell(const Heard& heard, const Reconstruction& found, std::size_t row, int key, float* f) {
    const auto r = std::ptrdiff_t(row);
    const auto peak = [&](int lane, std::ptrdiff_t at) { return heard.read(heard.peak, at, lane); };
    const auto energy = [&](int lane, std::ptrdiff_t at) { return heard.read(heard.energy, at, lane); };
    const auto quick = [&](int lane, std::ptrdiff_t at) { return heard.read(heard.quick, at, lane); };
    const auto snr = [&](int lane) { return heard.read(heard.snr, r, lane); };
    const auto cents = [&](int lane) { return heard.read(heard.cents, r, lane); };
    const auto attackOf = [&](int other, std::ptrdiff_t at) {
        return other < 0 || at < 0 || at >= std::ptrdiff_t(heard.rows)
                   ? 0.0f : found.attack[std::size_t(at) * spectrumKeys + std::size_t(other)];
    };
    const auto own = peak(key, r), body = energy(key, r), brief = quick(key, r);
    int i = 0;
    for (const int d : {0, 12, 19, 24, 28, 31, 34, 36}) f[i++] = peak(key + d, r);
    for (const int d : {0, 12, 19}) f[i++] = snr(key + d);
    f[i++] = body;
    f[i++] = brief;
    f[i++] = energy(key + 12, r);
    f[i++] = energy(key + 19, r);
    // The keys this one could be an overtone of.
    for (const int d : {12, 19, 24, 28, 31, 34, 36}) {
        f[i++] = peak(key - d, r);
        f[i++] = std::clamp((own - peak(key - d, r)) * 2, -2.0f, 2.0f);
        f[i++] = energy(key - d, r);
    }
    // Spectral smoothness (Klapuri, 2003): a lower note's partial here would sit near the mean of its neighbouring
    // partials; what stands above that is another note's.
    const auto residual = [&](int fundamental, int before, int after) {
        if (fundamental < 0) return 1.0f;
        const auto expected = 0.5f * (peak(fundamental + before, r) + peak(fundamental + after, r));
        return std::clamp((own - expected) * 2, -2.0f, 2.0f);
    };
    f[i++] = residual(key - 12, 0, 19);
    f[i++] = residual(key - 19, 12, 24);
    f[i++] = residual(key - 24, 19, 28);
    f[i++] = residual(key - 28, 24, 31);
    f[i++] = residual(key - 31, 28, 34);
    // A ghost an octave under a real note has even partials and no odd ones.
    f[i++] = std::clamp((peak(key + 19, r) - peak(key + 12, r)) * 2, -2.0f, 2.0f);
    f[i++] = std::clamp((peak(key + 28, r) - peak(key + 24, r)) * 2, -2.0f, 2.0f);
    f[i++] = std::clamp((energy(key - 1, r) - body) * 5, -2.0f, 2.0f);
    f[i++] = std::clamp((energy(key + 1, r) - body) * 5, -2.0f, 2.0f);
    for (const int d : {-2, -1, 1, 2}) f[i++] = peak(key + d, r);
    f[i++] = cents(key) * 2;
    f[i++] = key >= 12 ? std::abs(heard.read(heard.pan, r, key) - heard.read(heard.pan, r, key - 12)) * 3 : 0;
    // How the key's own sound is moving.
    for (const int o : {-20, -10, -5, -2, 2, 5, 10, 20}) f[i++] = std::clamp((quick(key, r + o) - brief) * 3, -2.0f, 2.0f);
    for (const int o : {-20, -8, 8, 20}) f[i++] = peak(key, r + o);
    f[i++] = std::clamp((quick(key + 12, r - 5) - quick(key + 12, r)) * 3, -2.0f, 2.0f);
    f[i++] = std::clamp((quick(key + 12, r + 5) - quick(key + 12, r)) * 3, -2.0f, 2.0f);
    f[i++] = std::clamp((peak(key - 12, r - 10) - peak(key - 12, r)) * 3, -2.0f, 2.0f);
    f[i++] = std::clamp((peak(key - 12, r + 10) - peak(key - 12, r)) * 3, -2.0f, 2.0f);
    f[i++] = attackOf(key, r) * 3;
    f[i++] = attackOf(key, r - 3) * 3;
    f[i++] = attackOf(key, r + 3) * 3;
    float nearest = 0;
    for (int o = -2; o <= 2; ++o) nearest = std::max(nearest, attackOf(key, r + o));
    f[i++] = nearest * 3;
    const auto index = found.eventAt[row * spectrumKeys + std::size_t(key)];
    const auto& events = found.events[std::size_t(key)];
    const Event event = index >= 0 ? events[std::size_t(index)] : Event{std::uint32_t(row), std::uint32_t(row + 1)};
    const auto since = r - std::ptrdiff_t(event.first), until = std::ptrdiff_t(event.end) - 1 - r;
    f[i++] = logRows(since);
    f[i++] = logRows(until);
    f[i++] = float(since) / float(std::max<std::ptrdiff_t>(1, since + until));
    f[i++] = std::min(1.0f, float(since) / 10);
    f[i++] = heard.loudness[row];
    f[i++] = std::clamp((found.rowPeak[row] - own) * 2, -1.0f, 2.0f);
    f[i++] = found.rowCount[row];
    f[i++] = key < 24;
    f[i++] = key >= 48;
    f[i++] = key >= 72;
    f[i++] = std::clamp((body - energy(key, r - 3)) * 5, -2.0f, 2.0f);
    f[i++] = attackOf(key - 12, r) * 3;
    // Events on the keys below that are sounding now: whether they began with this one.
    for (const int d : {12, 19}) {
        const auto other = key - d;
        const auto at = other >= 0 ? found.eventAt[row * spectrumKeys + std::size_t(other)] : -1;
        if (at >= 0) {
            const auto began = std::ptrdiff_t(found.events[std::size_t(other)][std::size_t(at)].first);
            f[i++] = logRows(std::abs(std::ptrdiff_t(event.first) - began));
            f[i++] = 1;
        } else {
            f[i++] = 1;
            f[i++] = 0;
        }
    }
    f[i++] = key + 12 < spectrumKeys && found.eventAt[row * spectrumKeys + std::size_t(key + 12)] >= 0;
    f[i++] = quick(key + 12, r);
    f[i++] = quick(key + 19, r);
    if (index > 0) {
        const auto& before = events[std::size_t(index - 1)];
        f[i++] = logRows(std::ptrdiff_t(event.first) - std::ptrdiff_t(before.end));
        f[i++] = found.described[std::size_t(key)][std::size_t(index - 1) * eventFeatures + 8];
    } else {
        f[i++] = 1;
        f[i++] = 0;
    }
    f[i++] = std::max({peak(key, r - 1), own, peak(key, r + 1)});
    const auto trajectory = found.trajectoryAt[heard.at(row, key)];
    if (trajectory >= 0) {
        const auto& t = found.trajectories[std::size_t(trajectory)];
        f[i++] = logRows(r - std::ptrdiff_t(t.first));
        f[i++] = std::clamp(t.glide / 20, -1.0f, 1.0f);
        f[i++] = std::min(1.0f, t.wobble * 5);
    } else {
        f[i++] = 0, f[i++] = 0, f[i++] = 0;
    }
    float before = 0, after = 0;
    for (int o = 0; o <= 10; ++o) before = std::max(before, peak(key, r - o)), after = std::max(after, peak(key, r + o));
    f[i++] = std::clamp((before - own) * 3, 0.0f, 2.0f);
    f[i++] = std::clamp((after - own) * 3, 0.0f, 2.0f);
    f[i++] = std::clamp((body - energy(key - 12, r)) * 2, -2.0f, 2.0f);
    f[i++] = std::clamp((body - energy(key - 19, r)) * 2, -2.0f, 2.0f);
    f[i++] = snr(key - 12);
    f[i++] = snr(key - 19);
    f[i++] = std::abs(cents(key) - cents(key - 12)) * 3;
    f[i++] = std::abs(cents(key) - cents(key - 19) - 0.02f) * 3;
    // The short window's own peaks.
    for (const int d : {0, 12, 19}) f[i++] = heard.read(heard.quickPeak, r, key + d);
    f[i++] = heard.read(heard.quickSnr, r, key);
    for (const int d : {-12, -19}) f[i++] = heard.read(heard.quickPeak, r, key + d);
    for (const int o : {-5, 5}) f[i++] = heard.read(heard.quickPeak, r + o, key);
    // Whatever the list above does not fill is zero, and the fit ignores it.
    while (i < cellFeatures - eventFeatures) f[i++] = 0;
    if (index >= 0) {
        const auto* described = &found.described[std::size_t(key)][std::size_t(index) * eventFeatures];
        std::copy(described, described + eventFeatures, f + i);
    } else {
        std::fill(f + i, f + i + eventFeatures, 0.0f);
    }
}

}
