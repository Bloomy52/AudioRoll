#include "rollhints.hpp"

#include <iostream>

namespace {

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

using audioroll::parseRollHints;
using audioroll::parseRollKey;
using audioroll::RollHintKind;

bool keys() {
    bool ok = true;
    ok &= check(parseRollKey("C4") == 60 && parseRollKey("A4") == 69, "C4 is middle C and A4 is 69");
    ok &= check(parseRollKey("F#3") == 54 && parseRollKey("Gb3") == 54, "sharps and flats name the same key");
    ok &= check(parseRollKey("Bb2") == 46 && parseRollKey("bb2") == 46 && parseRollKey("b2") == 47,
                "a lower-case b is a flat only after the letter");
    ok &= check(parseRollKey("Cb4") == 59 && parseRollKey("B#3") == 60, "flats and sharps cross octave lines");
    ok &= check(parseRollKey("67") == 67 && parseRollKey("0") == 0 && parseRollKey("127") == 127, "MIDI numbers");
    ok &= check(parseRollKey("128") == -1 && parseRollKey("H4") == -1 && parseRollKey("C") == -1 &&
                    parseRollKey("C#") == -1 && parseRollKey("") == -1,
                "what is not a key is refused");
    return ok;
}

bool rules() {
    bool ok = true;
    std::vector<std::string> problems;
    const auto hints = parseRollHints("# comment\n"
                                      "real    F#3 D3  1:13.0-1:15.0   # the synth chord\n"
                                      "  quiet 1:10-80.5\n"
                                      "ghost C#6..D#6 67\n"
                                      "sustain E4\n",
                                      "ANY", "song.roll", problems);
    ok &= check(problems.empty(), "a well-formed sidecar reads without problems");
    ok &= check(hints.rules.size() == 4, "every rule is read");
    if (hints.rules.size() != 4) return false;
    const auto& real = hints.rules[0];
    ok &= check(real.kind == RollHintKind::Real && real.keys == std::vector<int>{50, 54} && real.from == 73 &&
                    real.to == 75 && real.line == 2,
                "a rule's keys (sorted), times in m:ss.ff and line");
    const auto& quiet = hints.rules[1];
    ok &= check(quiet.kind == RollHintKind::Quiet && quiet.keys.empty() && quiet.from == 70 && quiet.to == 80.5,
                "no keys is every key; times mix m:ss and seconds");
    ok &= check(hints.rules[2].keys == std::vector<int>{67, 85, 86, 87}, "a span of sharp keys and a lone key");
    ok &= check(hints.rules[3].kind == RollHintKind::Sustain && hints.rules[3].from == 0 && hints.rules[3].to > 1e9,
                "no time is the whole stream");
    return ok;
}

bool sections() {
    bool ok = true;
    std::vector<std::string> problems;
    const auto text = "ghost 60\n[STRM_A]\nghost 61\n[STRM_B]\nghost 62\n";
    const auto a = parseRollHints(text, "STRM_A", "x.roll", problems);
    const auto b = parseRollHints(text, "STRM_B", "x.roll", problems);
    const auto other = parseRollHints(text, "STRM_C", "x.roll", problems);
    ok &= check(a.rules.size() == 2 && a.rules[1].keys == std::vector<int>{61}, "a section's rules apply to its sound");
    ok &= check(b.rules.size() == 2 && b.rules[1].keys == std::vector<int>{62}, "and not to the sound before it");
    ok &= check(other.rules.size() == 1 && other.rules[0].keys == std::vector<int>{60},
                "rules before any section apply to every sound");
    ok &= check(problems.empty(), "sections read without problems");
    return ok;
}

bool midiOffset() {
    bool ok = true;
    std::vector<std::string> found;
    ok &= check(parseRollHints("midi offset -0.25\n", "S", "x.roll", found).midiOffset == -0.25, "a negative offset");
    ok &= check(parseRollHints("midi offset +1:02.5\n", "S", "x.roll", found).midiOffset == 62.5, "an offset in m:ss");
    ok &= check(parseRollHints("midi offset 1\n[T]\nmidi offset 2\n", "S", "x.roll", found).midiOffset == 1,
                "another sound's offset does not apply");
    ok &= check(found.empty(), "offsets read without problems");
    const auto bad = parseRollHints("midi offset\nmidi offset soon\nmidi shift 1\n", "S", "x.roll", found);
    ok &= check(bad.midiOffset == 0 && found.size() == 3, "a malformed offset is reported and ignored");
    return ok;
}

bool problems() {
    bool ok = true;
    std::vector<std::string> found;
    const auto hints = parseRollHints("ghost 60\n"
                                      "louder 60\n"
                                      "real X9 1:00-1:02\n"
                                      "real 60 1:02-1:00\n"
                                      "real 60 1:00-1:02 2:00-2:02\n"
                                      "ghost D6..C6\n"
                                      "real 60 0:75-0:80\n"
                                      "[unclosed\n"
                                      "ghost 61\n",
                                      "S", "song.roll", found);
    ok &= check(hints.rules.size() == 1 && hints.rules[0].keys == std::vector<int>{60},
                "unreadable lines are skipped, and an unclosed section's rules apply to no sound");
    ok &= check(found.size() == 7, "each unreadable line is reported once");
    if (!found.empty()) {
        ok &= check(found[0].rfind("song.roll line 2: unknown hint \"louder\"", 0) == 0,
                    "a problem names the file and line");
    }
    return ok;
}

}

int main() {
    bool ok = true;
    ok &= keys();
    ok &= rules();
    ok &= sections();
    ok &= midiOffset();
    ok &= problems();
    std::cout << (ok ? "rollhints ok\n" : "rollhints FAILED\n");
    return ok ? 0 : 1;
}
