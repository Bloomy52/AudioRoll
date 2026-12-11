#pragma once

#include "sequence.hpp"

#include <string>
#include <vector>

namespace audioroll {

struct MidiOptions {
    // Emit EMIDI loop controllers (CC 116 value 0 repeats forever, CC 117 value 127 ends the loop).
    bool loopControllers = false;
    // Length of notes that have no gate time. Zero selects one quarter note.
    unsigned oneShotTicks = 0;
    std::string title;
    // Raise channel volume uniformly, bounded by the loudest exported note.
    bool boostVolume = false;
};

struct MidiExport {
    std::vector<std::uint8_t> bytes;
    std::vector<std::string> diagnostics;
    std::vector<unsigned> trackChannels;
    std::size_t notes = 0;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> loopTicks;
};

// Convert a planned sequence to a format-1 file that keeps the sequence's tick timing and tempo.
MidiExport buildMidi(const SequencePlan& plan, const MidiOptions& options = {});

// A Standard MIDI File read back as timed notes: formats 0 and 1, quarter-note or SMPTE timing, with every track's
// tempo changes applying to the whole file.
struct MidiNote {
    double start = 0, end = 0; // Seconds from the file's start.
    unsigned key = 60, velocity = 100, channel = 0;
    unsigned part = 0; // Which part it belongs to: its track in a format-1 file, its channel in a format-0 one.
    std::uint64_t startTick = 0, endTick = 0;
};

struct MidiFile {
    std::vector<MidiNote> notes;        // By start time.
    std::vector<double> beats;          // Each quarter note's time, through the last note (none for SMPTE).
    std::vector<TempoChange> tempos;    // Effective tempo segments (120 BPM before any tempo meta event).
    std::vector<std::string> partNames; // By part: a track's name, or "Channel N"; empty when unnamed.
    unsigned division = 480;            // Ticks per quarter note (or per SMPTE frame).
    double seconds = 0;                 // When the last event happens.
};

// Throws audioroll::Error("invalid_midi") on what is not a MIDI file. Notes left on at the end of a track end there.
MidiFile readMidi(const std::vector<std::uint8_t>& bytes);

}
