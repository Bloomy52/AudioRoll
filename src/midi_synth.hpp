#pragma once

#include "midi.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace audioroll {

struct MidiStem {
    unsigned track = 0;
    std::string name;
    bool percussion = false;
    std::shared_ptr<const std::vector<std::int16_t>> mono; // PCM16; null until synthesizeMidiStems renders it.
};

struct SynthesizedMidi {
    unsigned rate = 44100;
    std::vector<std::int16_t> pcm; // Interleaved stereo.
    double clipGain = 1.0;
    double scale = 1.0;          // What the mix was scaled by to fit; the stems need the same.
    std::vector<MidiStem> stems; // What the instruments are, without their audio.
};

// Lightweight polyphonic synthesizer for standalone MIDI playback, waveform display, WAV export, and video export.
// Returns an empty result when cancelled.
SynthesizedMidi synthesizeMidi(const MidiFile& midi, unsigned rate = 44100, const std::atomic<bool>* cancel = nullptr);

// Each instrument by itself, for spatial audio. Apart from synthesizeMidi because a long file's take hundreds of
// megabytes and plain stereo playback never needs them. `rate` and `scale` are the SynthesizedMidi's. Returns nothing
// when cancelled.
std::vector<MidiStem> synthesizeMidiStems(const MidiFile& midi, unsigned rate, double scale,
                                          const std::atomic<bool>* cancel = nullptr);

}
