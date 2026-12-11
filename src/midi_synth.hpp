#pragma once

#include "midi.hpp"

#include <cstdint>
#include <vector>

namespace audioroll {

struct SynthesizedMidi {
    unsigned rate = 44100;
    std::vector<std::int16_t> pcm; // Interleaved stereo.
    double clipGain = 1.0;
};

// Lightweight polyphonic synthesizer for standalone MIDI playback, waveform display, WAV export, and video export.
SynthesizedMidi synthesizeMidi(const MidiFile& midi, unsigned rate = 44100);

}
