#pragma once

#include "audio.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace audioroll {

struct NoteSettings {
    unsigned bank = 0, program = 0, key = 60, velocity = 127;
    int pan = 0;
    std::array<unsigned, 3> volumes{{127, 127, 127}};
    float gain = 1.0f;
    float bend = 0;
    unsigned priority = 64;
    std::array<int, 4> envelope{{-1, -1, -1, -1}};
    int hold = -1;
};

struct SequenceNote {
    std::uint32_t start = 0, end = 0;
    NoteSettings settings;
    unsigned track = 0;
    std::uint64_t startTick = 0, endTick = 0;
    bool tied = false;
};

struct TempoChange {
    std::uint64_t tick = 0;
    unsigned bpm = 120;
};

struct TimebaseChange {
    std::uint64_t tick = 0;
    unsigned timebase = 48;
};

struct PitchChange {
    std::uint32_t frame = 0;
    unsigned track = 0;
    float semitones = 0;
    std::uint64_t tick = 0;
};

struct SequencePlan {
    std::vector<SequenceNote> notes;
    std::uint32_t frames = 0;
    std::optional<SampleLoop> loop;
    std::vector<std::string> diagnostics;
    unsigned timebase = 48; // Ticks per quarter note.
    std::vector<std::uint32_t> beatFrames;
    std::vector<TempoChange> tempos; // Explicit tempo commands; 120 BPM applies before the first.
    std::uint64_t ticks = 0, loopStartTick = 0, loopEndTick = 0;
    std::vector<TimebaseChange> timebases;
    std::vector<PitchChange> pitchChanges;
    bool livePitchBends = false;
};

}
