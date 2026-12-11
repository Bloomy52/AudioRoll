#include "error.hpp"
#include "midi.hpp"

#include <cmath>
#include <iostream>
#include <string>

namespace {

using Bytes = std::vector<std::uint8_t>;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

bool near(double a, double b) { return std::abs(a - b) < 1e-6; }

void put32(Bytes& out, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(std::uint8_t(value >> shift));
}

Bytes header(unsigned format, unsigned tracks, unsigned division) {
    Bytes out{'M', 'T', 'h', 'd'};
    put32(out, 6);
    for (const auto value : {format, tracks, division}) {
        out.push_back(std::uint8_t(value >> 8));
        out.push_back(std::uint8_t(value));
    }
    return out;
}

void chunk(Bytes& out, const char* name, const Bytes& body) {
    out.insert(out.end(), name, name + 4);
    put32(out, std::uint32_t(body.size()));
    out.insert(out.end(), body.begin(), body.end());
}

bool fails(const Bytes& bytes) {
    try {
        audioroll::readMidi(bytes);
    } catch (const audioroll::Error& error) {
        return std::string(error.code) == "invalid_midi";
    }
    return false;
}

}

int main() {
    bool ok = true;

    // What buildMidi writes, readMidi reads back: a note one beat long, one beat in, at 60 BPM.
    {
        audioroll::SequencePlan plan;
        plan.timebase = 48;
        plan.tempos = {{0, 60}};
        plan.ticks = 96;
        audioroll::SequenceNote note;
        note.startTick = 48;
        note.endTick = 96;
        note.settings.key = 64;
        note.settings.velocity = 100;
        plan.notes.push_back(note);

        const auto file = audioroll::readMidi(audioroll::buildMidi(plan).bytes);
        ok &= check(file.notes.size() == 1 && file.notes[0].key == 64 && file.notes[0].velocity == 100,
                    "a written note reads back");
        if (!file.notes.empty()) {
            ok &= check(near(file.notes[0].start, 1.0) && near(file.notes[0].end, 2.0),
                        "a written note's times read back at the written tempo");
        }
        ok &= check(!file.tempos.empty() && file.tempos[0].bpm == 60, "tempo segment is recorded");
    }

    // Format 0 at 96 ticks a beat: running status, a note-on at velocity 0 as its off, a tempo change, a sysex, an
    // unknown chunk to skip, a key struck twice before either is released, and a note never released.
    {
        auto bytes = header(0, 1, 96);
        chunk(bytes, "XFIH", {1, 2, 3});
        const Bytes track{
            0x00, 0xF0, 0x02, 0x7E, 0xF7,                   // Sysex.
            0x00, 0x90, 60, 100,                            // C4 on, channel 1.
            0x60, 60, 0,                                    // One beat later, off (running status, velocity 0).
            0x00, 0xFF, 0x51, 0x03, 0x0F, 0x42, 0x40,       // 60 BPM from here.
            0x00, 0x91, 64, 80,                             // E4 on, channel 2.
            0x30, 64, 70,                                   // Half a beat later, E4 again (running status).
            0x30, 0x81, 64, 0,                              // The first E4 off.
            0x60, 64, 0,                                    // The second E4 off.
            0x00, 0x90, 67, 90,                             // G4 on, never released.
            0x60, 0xFF, 0x2F, 0x00};
        chunk(bytes, "MTrk", track);
        const auto file = audioroll::readMidi(bytes);
        ok &= check(file.notes.size() == 4, "every note is read");
        if (file.notes.size() == 4) {
            const auto& c = file.notes[0];
            ok &= check(c.key == 60 && near(c.start, 0) && near(c.end, 0.5) && c.channel == 0,
                        "120 BPM applies before the first tempo change");
            const auto& first = file.notes[1];
            const auto& second = file.notes[2];
            ok &= check(first.key == 64 && near(first.start, 0.5) && near(first.end, 1.5) && first.velocity == 80,
                        "a tempo change applies from its tick, and a repeated key's first off ends its first note");
            ok &= check(second.key == 64 && near(second.start, 1.0) && near(second.end, 2.5) && second.velocity == 70,
                        "and its second off the second");
            ok &= check(file.notes[3].key == 67 && near(file.notes[3].end, 3.5), "an unreleased note ends with its track");
            ok &= check(c.part == 0 && first.part == 1 && file.partNames.size() == 2 && file.partNames[1] == "Channel 2",
                        "a format-0 file's parts are its channels");
        }
        ok &= check(file.beats.size() == 5 && near(file.beats[1], 0.5) && near(file.beats[2], 1.5),
                    "beats follow the tempo through the last note");
        ok &= check(near(file.seconds, 3.5), "the file lasts until its last event");
    }

    // Format 1: a conductor track with no notes and two named tracks; the parts are the tracks with notes.
    {
        auto bytes = header(1, 3, 480);
        chunk(bytes, "MTrk", {0x00, 0xFF, 0x51, 0x03, 0x07, 0xA1, 0x20, 0x00, 0xFF, 0x2F, 0x00}); // 120 BPM.
        chunk(bytes, "MTrk", {0x00, 0xFF, 0x03, 0x04, 'L', 'e', 'a', 'd', 0x00, 0x90, 72, 100, 0x83, 0x60, 0x80, 72, 0,
                              0x00, 0xFF, 0x2F, 0x00});
        chunk(bytes, "MTrk", {0x00, 0x99, 36, 120, 0x78, 0x89, 36, 0, 0x00, 0xFF, 0x2F, 0x00});
        const auto file = audioroll::readMidi(bytes);
        ok &= check(file.partNames == std::vector<std::string>{"Lead", ""}, "a format-1 file's parts are its tracks");
        ok &= check(file.notes.size() == 2 && file.notes[0].part == 0 && file.notes[1].part == 1 &&
                        file.notes[1].channel == 9 && near(file.notes[0].end, 0.5),
                    "notes keep their track, channel and timing");
    }

    // SMPTE timing: 25 frames a second of 40 ticks each is 1000 ticks a second, whatever the tempo says.
    {
        auto bytes = header(0, 1, 0xE728);
        chunk(bytes, "MTrk", {0x00, 0xFF, 0x51, 0x03, 0x0F, 0x42, 0x40, 0x00, 0x90, 60, 100, 0x87, 0x68, 0x80, 60, 0,
                              0x00, 0xFF, 0x2F, 0x00});
        const auto file = audioroll::readMidi(bytes);
        ok &= check(file.notes.size() == 1 && near(file.notes[0].end, 1.0) && file.beats.empty(),
                    "SMPTE ticks are fixed lengths of time");
    }

    ok &= check(fails(Bytes{'R', 'I', 'F', 'F', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), "what is not MIDI is refused");
    ok &= check(fails(header(2, 1, 96)), "format 2 is refused");
    ok &= check(fails(header(0, 1, 96)), "a header without its declared track is refused");
    {
        auto bytes = header(1, 2, 96);
        chunk(bytes, "MTrk", {0x00, 0xFF, 0x2F, 0x00});
        ok &= check(fails(bytes), "a file cut between declared tracks is refused");
    }
    {
        auto bytes = header(0, 1, 96);
        chunk(bytes, "MTrk", {0x00, 0x90, 60});
        ok &= check(fails(bytes), "an event cut short is refused");
        auto lying = header(0, 1, 96);
        lying.insert(lying.end(), {'M', 'T', 'r', 'k', 0, 0, 1, 0, 0x00});
        ok &= check(fails(lying), "a track longer than the file is refused");
        auto orphan = header(0, 1, 96);
        chunk(orphan, "MTrk", {0x00, 60, 100});
        ok &= check(fails(orphan), "data with no status is refused");
    }

    {
        auto bytes = header(0, 1, 1);
        chunk(bytes, "MTrk", {0x00, 0x90, 60, 100, 0x86, 0x8D, 0x20, 0x80, 60, 0, 0x00, 0xFF, 0x2F, 0x00});
        ok &= check(fails(bytes), "an oversized beat grid is refused");
    }

    std::cout << (ok ? "midi-read ok\n" : "midi-read FAILED\n");
    return ok ? 0 : 1;
}
