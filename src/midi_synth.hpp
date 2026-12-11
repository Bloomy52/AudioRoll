#pragma once

#include "midi.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace audioroll {

struct MidiStem {
    unsigned track = 0;
    std::string name;
    bool percussion = false;
    std::vector<std::int16_t> mono; // Mono PCM16 at SynthesizedMidi::rate.
};

struct SynthesizedMidi {
    unsigned rate = 44100;
    std::vector<std::int16_t> pcm; // Interleaved stereo.
    double clipGain = 1.0;
    std::vector<MidiStem> stems; // Populated when includeStems is true.
};

// Lightweight polyphonic synthesizer for standalone MIDI playback, waveform display, WAV export, and video export.
SynthesizedMidi synthesizeMidi(const MidiFile& midi, unsigned rate = 44100, bool includeStems = false);

}
