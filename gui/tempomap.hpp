#pragma once

#include "sequence.hpp"

#include <algorithm>

namespace audioroll::gui {

// Converts between sequence ticks and seconds using the plan's tempo commands (120 BPM before the first).
class TempoMap {
public:
    explicit TempoMap(const SequencePlan& plan) : timebase_(std::max(1u, plan.timebase)) {
        double seconds = 0;
        std::uint64_t tick = 0;
        unsigned bpm = 120;
        for (const auto& change : plan.tempos) {
            if (change.tick < tick || change.bpm == 0) continue;
            seconds += perTick(bpm) * static_cast<double>(change.tick - tick);
            tick = change.tick;
            bpm = change.bpm;
            segments_.push_back({tick, seconds, bpm});
        }
        if (segments_.empty() || segments_.front().tick != 0) segments_.insert(segments_.begin(), {0, 0.0, 120});
    }

    double seconds(std::uint64_t tick) const {
        const auto& segment = *(std::upper_bound(segments_.begin(), segments_.end(), tick,
                                                 [](std::uint64_t at, const Segment& s) { return at < s.tick; }) - 1);
        return segment.seconds + perTick(segment.bpm) * static_cast<double>(tick - segment.tick);
    }

    double ticks(double seconds) const {
        const auto& segment = *(std::upper_bound(segments_.begin(), segments_.end(), seconds,
                                                 [](double at, const Segment& s) { return at < s.seconds; }) - 1);
        return segment.tick + (seconds - segment.seconds) / perTick(segment.bpm);
    }

private:
    struct Segment {
        std::uint64_t tick;
        double seconds;
        unsigned bpm;
    };
    double perTick(unsigned bpm) const { return 60.0 / (bpm * static_cast<double>(timebase_)); }

    unsigned timebase_;
    std::vector<Segment> segments_;
};

}
