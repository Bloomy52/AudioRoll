#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace audioroll {

// Hand-written hints for one stream's detailed roll, read from a `.roll` sidecar. They change how notes are tracked
// in the stretches they name; the audio still decides where each note starts and stops. Fast mode ignores them.
//
//   # Heavy Light - Gapless.brstm.roll
//   real    G3 D3   1:13.0-1:15.0   a real note, not an overtone: draw it while its pitch is clearly heard
//   quiet           1:10-1:20       accept clear pitches down to the held floor, where nothing louder explains them
//   sustain E4 B4   0:00-0:06       join a note's bars and run its bar on while its pitch is still heard
//   ghost   E5      0:00-0:06       never draw these keys here
//
// Keys are note names (C4 is middle C, MIDI 60; sharps and flats, e.g. F#3 or Gb3) or MIDI numbers, and spans of
// them as LOW..HIGH. No keys means every key. Times are seconds or m:ss(.ff), as FROM-TO; no time means the whole
// stream. `midi offset SECONDS` (negative for earlier) moves a MIDI sidecar's notes against the audio, for a MIDI
// that starts at a different point than the stream. A `[NAME]` line starts rules for the sound called NAME only (a
// sidecar beside an archive holds many sounds); rules before any section apply to every sound. `#` starts a comment
// at the beginning of a line or after whitespace.
enum class RollHintKind { Quiet, Real, Sustain, Ghost };

struct RollHint {
    RollHintKind kind = RollHintKind::Quiet;
    std::vector<int> keys; // MIDI numbers; empty: every key.
    double from = 0, to = 1e300; // Seconds.
    int line = 0;
};

struct RollHints {
    std::vector<RollHint> rules;
    double midiOffset = 0; // Seconds added to a MIDI sidecar's note times.
    bool empty() const { return rules.empty(); }
};

// The rules in `text` that apply to the sound called `sound`. Each line it cannot read is skipped and described in
// `problems` as "NAME line N: ..." (NAME is `file`).
RollHints parseRollHints(std::string_view text, std::string_view sound, std::string_view file,
                         std::vector<std::string>& problems);

// A key as a note name or MIDI number (0..127), or -1.
int parseRollKey(std::string_view text);

}
