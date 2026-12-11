#include "midi.hpp"

#include "error.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <string_view>
#include <tuple>

namespace audioroll {
namespace {

struct Event {
    std::uint64_t tick;
    unsigned order;
    std::vector<std::uint8_t> bytes;
};

void vlq(std::vector<std::uint8_t>& out, std::uint64_t value) {
    std::uint8_t groups[10];
    std::size_t n = 0;
    do {
        groups[n++] = value & 127;
        value >>= 7;
    } while (value);
    while (n--) out.push_back(groups[n] | (n ? 0x80 : 0));
}

void u16(std::vector<std::uint8_t>& out, unsigned value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    u16(out, value >> 16);
    u16(out, value & 0xffff);
}

std::vector<std::uint8_t> meta(unsigned type, const std::string& text) {
    std::vector<std::uint8_t> out{0xff, static_cast<std::uint8_t>(type)};
    vlq(out, text.size());
    out.insert(out.end(), text.begin(), text.end());
    return out;
}

void chunk(std::vector<std::uint8_t>& file, std::vector<Event> events, std::uint64_t end) {
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
        return std::tie(a.tick, a.order) < std::tie(b.tick, b.order);
    });
    std::vector<std::uint8_t> body;
    std::uint64_t previous = 0;
    for (const auto& event : events) {
        vlq(body, event.tick - previous);
        previous = event.tick;
        body.insert(body.end(), event.bytes.begin(), event.bytes.end());
    }
    vlq(body, std::max(end, previous) - previous);
    body.insert(body.end(), {0xff, 0x2f, 0});
    file.insert(file.end(), {'M', 'T', 'r', 'k'});
    u32(file, static_cast<std::uint32_t>(body.size()));
    file.insert(file.end(), body.begin(), body.end());
}

struct ChannelState {
    int bank = -1, program = -1, pan = -1, volume = -1, bend = 8192;
    bool started = false;
};

std::uint64_t midiLoopStart(const SequencePlan& plan) {
    const auto start = plan.loopStartTick;
    const auto end = plan.loopEndTick;
    auto candidate = start;
    for (const auto& note : plan.notes) {
        if (note.startTick < start && note.endTick > start) candidate = std::min(candidate, note.startTick);
    }
    if (candidate == start || end <= start || start - candidate >= end - start) return start;
    const auto offset = end - start;
    const auto rotatedEnd = candidate + offset;

    const auto changesTiming = [&](const auto& change) { return candidate < change.tick && change.tick < end; };
    if (std::any_of(plan.tempos.begin(), plan.tempos.end(), changesTiming) ||
        std::any_of(plan.timebases.begin(), plan.timebases.end(), changesTiming)) return start;
    std::uint64_t nativeCut = 0, movedCut = 0;
    for (const auto& note : plan.notes) {
        if (note.startTick < start && note.endTick > start) nativeCut += std::min(note.endTick, end) - start;
        if (note.startTick < candidate && note.endTick > candidate) movedCut += std::min(note.endTick, rotatedEnd) - candidate;
        if (note.startTick < rotatedEnd && note.endTick > rotatedEnd) movedCut += note.endTick - rotatedEnd;
    }
    if (movedCut >= nativeCut) return start;
    const auto atTick = [&](std::uint64_t tick) {
        return std::lower_bound(plan.notes.begin(), plan.notes.end(), tick,
                                [](const SequenceNote& note, auto at) { return note.startTick < at; });
    };
    const auto settings = [](const SequenceNote& note) {
        const auto& s = note.settings;
        return std::tie(note.track, s.bank, s.program, s.key, s.velocity, s.gain, s.pan, s.bend, s.envelope, s.hold, s.priority);
    };
    const auto prefixEnd = atTick(start);
    const auto suffixEnd = atTick(end);
    auto prefix = atTick(candidate);
    auto suffix = atTick(rotatedEnd);
    for (; prefix != prefixEnd && suffix != suffixEnd; ++prefix, ++suffix) {
        if (prefix->startTick + offset != suffix->startTick ||
            std::min(prefix->endTick + offset, end) != suffix->endTick ||
            settings(*prefix) != settings(*suffix)) return start;
    }
    return prefix == prefixEnd && suffix == suffixEnd ? candidate : start;
}

}

MidiExport buildMidi(const SequencePlan& plan, const MidiOptions& options) {
    MidiExport result;
    const auto& timebase = plan.timebase;
    if (timebase == 0 || timebase > 32767) throw Error("invalid_sequence", 0, "invalid MIDI timebase");
    const auto oneShot = options.oneShotTicks ? options.oneShotTicks : timebase;
    const auto loopStart = plan.loop && !(plan.livePitchBends && !plan.pitchChanges.empty())
                               ? midiLoopStart(plan) : plan.loopStartTick;
    const auto loopEnd = plan.loop ? plan.loopEndTick - (plan.loopStartTick - loopStart) : ~std::uint64_t(0);
    if (plan.loop) result.loopTicks = {{loopStart, loopEnd}};

    std::map<unsigned, std::vector<const SequenceNote*>> byTrack;
    std::size_t silent = 0;
    for (const auto& note : plan.notes) {
        if (note.startTick >= loopEnd) continue;
        if (note.settings.gain <= 0) ++silent;
        else byTrack[note.track].push_back(&note);
    }

    double volumeScale = 1;
    if (options.boostVolume && !byTrack.empty()) {
        float loudest = 0;
        for (const auto& [track, notes] : byTrack) {
            for (const auto* note : notes) loudest = std::max(loudest, note->settings.gain);
        }
        const auto target = std::sqrt(5.0);
        volumeScale = std::max(1.0, std::min(target, 1.0 / loudest));
        if (volumeScale < target)
            result.diagnostics.push_back("MIDI volume boost was limited by the loudest channel volume");
    }

    std::vector<unsigned> channels{0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15, 9};
    result.trackChannels.assign(16, 255);
    std::size_t next = 0;
    for (const auto& entry : byTrack) result.trackChannels[entry.first] = channels[next++];
    if (next == channels.size()) {
        result.diagnostics.push_back("sixteen sequence tracks play notes; one uses MIDI channel 10, "
                                     "which General MIDI players treat as percussion");
    }

    std::vector<Event> conductor;
    if (plan.loop && options.loopControllers) {
        conductor.push_back({loopStart, 0, {0xb0, 116, 0}});
        conductor.push_back({loopEnd, 3, {0xb0, 117, 127}});
    }
    std::uint64_t last = plan.loop ? loopEnd : plan.ticks;
    const auto tempoEvent = [&](std::uint64_t tick, std::uint32_t micros) {
        conductor.push_back({tick, 0, {0xff, 0x51, 3, static_cast<std::uint8_t>(micros >> 16),
                                       static_cast<std::uint8_t>(micros >> 8), static_cast<std::uint8_t>(micros)}});
    };
    struct Timing { unsigned bpm = 0, timebase = 0; };
    std::map<std::uint64_t, Timing> timing{{0, {}}};
    for (const auto& tempo : plan.tempos) timing[tempo.tick].bpm = tempo.bpm;
    for (const auto& change : plan.timebases) timing[change.tick].timebase = change.timebase;
    if (plan.loop) timing.try_emplace(loopStart);
    unsigned bpm = 120, activeTimebase = timebase;
    bool tempoClamped = false;
    for (const auto& [tick, change] : timing) {
        if (tick >= loopEnd) break;
        if (change.bpm) bpm = change.bpm;
        if (change.timebase) activeTimebase = change.timebase;
        const auto micros = std::lround(60000000.0 * timebase / (bpm * activeTimebase));
        tempoClamped |= micros < 1 || micros > 0xffffff;
        tempoEvent(tick, static_cast<std::uint32_t>(std::clamp(micros, 1L, 0xffffffL)));
    }
    if (tempoClamped) result.diagnostics.push_back("sequence tempo exceeds the MIDI tempo range and was clamped");
    conductor.push_back({0, 1, {0xff, 0x58, 4, 4, 2, 24, 8}});
    if (!options.title.empty()) conductor.push_back({0, 0, meta(0x03, options.title)});
    if (plan.loop) {
        conductor.push_back({loopStart, 2, meta(0x06, "loopStart")});
        conductor.push_back({loopEnd, 2, meta(0x06, "loopEnd")});
    }

    std::vector<std::pair<unsigned, std::vector<Event>>> tracks;
    std::size_t overlaps = 0, oneShots = 0, overrides = 0, clamped = 0;
    for (const auto& [number, notes] : byTrack) {
        const auto channel = result.trackChannels[number];
        std::vector<Event> events;
        ChannelState state;
        bool restoreLoopState = plan.loop.has_value();
        std::map<unsigned, std::vector<std::uint64_t>> sounding;
        const auto status = [&](unsigned high) { return static_cast<std::uint8_t>(high | channel); };
        const auto controller = [&](std::uint64_t tick, unsigned cc, int value) {
            events.push_back({tick, 1, {status(0xb0), static_cast<std::uint8_t>(cc), static_cast<std::uint8_t>(value)}});
        };
        if (plan.loop && options.loopControllers) {
            controller(loopStart, 116, 0);
            controller(loopEnd, 117, 127);
        }
        const auto setBendRange = [&](std::uint64_t tick, int range) {
            const std::pair<int, int> rpn[]{{101, 0}, {100, 0}, {6, range}, {38, 0}, {101, 127}, {100, 127}};
            for (const auto& [cc, value] : rpn) controller(tick, cc, value);
        };
        const auto wheel = [&](std::uint64_t tick, float semitones, int range, bool force) {
            if (std::fabs(semitones) > range) {
                ++clamped;
                semitones = std::clamp(semitones, -float(range), float(range));
            }
            const auto bend = std::clamp(8192 + static_cast<int>(std::lround(semitones / range * 8192)), 0, 16383);
            if (force || bend != state.bend) {
                events.push_back({tick, 1, {status(0xe0), static_cast<std::uint8_t>(bend & 127),
                                            static_cast<std::uint8_t>(bend >> 7)}});
                state.bend = bend;
            }
        };
        if (plan.livePitchBends) {
            std::map<std::uint64_t, float> bends{{0, 0}};
            for (const auto& change : plan.pitchChanges) {
                if (change.track == number && change.tick < loopEnd) bends[change.tick] = change.semitones;
            }
            if (plan.loop && loopStart > 0) {
                const auto at = bends.upper_bound(loopStart);
                bends.try_emplace(loopStart, std::prev(at)->second);
            }
            int range = 12;
            for (const auto& [tick, semitones] : bends)
                range = std::max(range, std::min(127, static_cast<int>(std::ceil(std::fabs(semitones)))));
            for (const auto& [tick, semitones] : bends) {
                const bool setup = tick == 0 || (plan.loop && tick == loopStart);
                if (setup) setBendRange(tick, range);
                wheel(tick, semitones, range, setup);
            }
        }
        for (const auto* note : notes) {
            const auto& s = note->settings;
            const auto start = note->startTick;
            auto end = note->endTick;
            if (end <= start) {
                end = start + oneShot;
                ++oneShots;
            }
            end = std::min(end, loopEnd);
            if (end <= start) continue;
            last = std::max(last, end);

            if (restoreLoopState && start >= loopStart) {
                state = {};
                state.bend = -1;
                restoreLoopState = false;
            }
            if (!state.started) {
                if (!plan.livePitchBends) setBendRange(start, 12);
                state.started = true;
            }
            if (static_cast<int>(s.bank) != state.bank) {
                controller(start, 0, static_cast<int>(s.bank));
                state.bank = s.bank;
                state.program = -1;
            }
            if (static_cast<int>(s.program) != state.program) {
                events.push_back({start, 1, {status(0xc0), static_cast<std::uint8_t>(s.program & 127)}});
                state.program = s.program;
            }
            const auto pan = std::clamp(s.pan + 64, 0, 127);
            if (pan != state.pan) controller(start, 10, state.pan = pan);
            const auto volume = std::clamp(static_cast<int>(std::lround(s.gain * volumeScale * 127)), 1, 127);
            if (volume != state.volume) controller(start, 7, state.volume = volume);
            if (!plan.livePitchBends) wheel(start, s.bend, 12, false);
            if (std::any_of(s.envelope.begin(), s.envelope.end(), [](int value) { return value >= 0; }) || s.hold >= 0) ++overrides;

            auto& open = sounding[s.key];
            open.erase(std::remove_if(open.begin(), open.end(), [&](std::uint64_t e) { return e <= start; }), open.end());
            if (!open.empty()) ++overlaps;
            open.push_back(end);
            events.push_back({start, 1, {status(0x90), static_cast<std::uint8_t>(s.key),
                                         static_cast<std::uint8_t>(std::clamp(s.velocity, 1u, 127u))}});
            events.push_back({end, 0, {status(0x80), static_cast<std::uint8_t>(s.key), 0}});
            ++result.notes;
        }
        if (!events.empty()) tracks.emplace_back(number, std::move(events));
    }

    const auto tied = std::count_if(plan.notes.begin(), plan.notes.end(), [](const auto& note) { return note.tied; });
    if (tied) {
        result.diagnostics.push_back(std::to_string(tied) +
                                     " tied notes were exported as retriggered notes");
    }
    if (silent) {
        result.diagnostics.push_back(std::to_string(silent) + " notes have zero gain and were omitted");
    }
    if (oneShots) {
        result.diagnostics.push_back(std::to_string(oneShots) + " notes have no gate time and were exported as " +
                                     std::to_string(oneShot) + "-tick notes");
    }
    if (overrides) {
        result.diagnostics.push_back(std::to_string(overrides) +
                                     " notes override envelope stages; MIDI cannot carry per-note envelopes");
    }
    if (clamped) {
        result.diagnostics.push_back(std::to_string(clamped) + " notes exceed the +/-12 semitone pitch-bend range and were clamped");
    }
    if (overlaps) {
        result.diagnostics.push_back(std::to_string(overlaps) +
                                     " notes retrigger a sounding key on one channel; players may shorten the earlier note");
    }
    for (const auto& diagnostic : plan.diagnostics) result.diagnostics.push_back("sequence: " + diagnostic);

    auto& file = result.bytes;
    file.insert(file.end(), {'M', 'T', 'h', 'd'});
    u32(file, 6);
    u16(file, 1);
    u16(file, static_cast<unsigned>(tracks.size() + 1));
    u16(file, timebase);
    chunk(file, std::move(conductor), last);
    for (auto& [number, events] : tracks) {
        events.push_back({0, 0, meta(0x03, "Track " + std::to_string(number))});
        chunk(file, std::move(events), last);
    }
    return result;
}

namespace {

struct MidiCursor {
    const std::vector<std::uint8_t>& bytes;
    std::size_t at, end;

    [[noreturn]] void fail(const char* message) const { throw Error("invalid_midi", at, message); }
    std::uint8_t byte() {
        if (at >= end) fail("a MIDI track ends in the middle of an event");
        return bytes[at++];
    }
    std::uint32_t variable() {
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const auto next = byte();
            value = (value << 7) | (next & 0x7F);
            if (!(next & 0x80)) return value;
        }
        fail("a MIDI length is longer than four bytes");
    }
    void skip(std::size_t count) {
        if (count > end - at) fail("a MIDI event runs past its track");
        at += count;
    }
};

std::uint32_t bigEndian(const std::vector<std::uint8_t>& bytes, std::size_t at, int count) {
    std::uint32_t value = 0;
    for (int i = 0; i < count; ++i) value = (value << 8) | bytes[at + std::size_t(i)];
    return value;
}

struct RawNote {
    std::uint64_t start, end;
    unsigned key, velocity, channel, track;
};

}

MidiFile readMidi(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 14 || std::string_view(reinterpret_cast<const char*>(bytes.data()), 4) != "MThd")
        throw Error("invalid_midi", 0, "not a MIDI file");
    const auto headerLength = bigEndian(bytes, 4, 4);
    if (headerLength < 6 || 8 + std::size_t(headerLength) > bytes.size()) throw Error("invalid_midi", 4, "the MIDI header is cut short");
    const auto format = bigEndian(bytes, 8, 2), tracks = bigEndian(bytes, 10, 2), division = bigEndian(bytes, 12, 2);
    if (format > 1) throw Error("invalid_midi", 8, "format 2 MIDI files (independent patterns) are not supported");
    if (division == 0) throw Error("invalid_midi", 12, "the MIDI file has no time division");
    const bool smpte = division & 0x8000;

    std::vector<std::pair<std::uint64_t, std::uint32_t>> tempos; // Tick, microseconds per quarter note.
    std::vector<RawNote> raw;
    std::map<unsigned, std::string> trackNames;
    std::uint64_t lastTick = 0;
    std::size_t at = 8 + headerLength;
    for (unsigned track = 0; track < tracks;) {
        if (bytes.size() - at < 8) throw Error("invalid_midi", at, "the MIDI file ends before all declared tracks");
        const auto length = bigEndian(bytes, at + 4, 4);
        const auto body = at + 8;
        if (std::size_t(length) > bytes.size() - body) throw Error("invalid_midi", at, "a MIDI track runs past the end of the file");
        if (std::string_view(reinterpret_cast<const char*>(bytes.data() + at), 4) != "MTrk") {
            at = body + length;
            continue;
        }
        MidiCursor cursor{bytes, body, body + length};
        std::uint64_t tick = 0;
        std::uint8_t status = 0;
        std::map<std::pair<unsigned, unsigned>, std::vector<std::pair<std::uint64_t, unsigned>>> open;
        while (cursor.at < cursor.end) {
            tick += cursor.variable();
            auto next = cursor.byte();
            if (next < 0x80) {
                if (!status) cursor.fail("a MIDI event has data but no status");
                --cursor.at;
                next = status;
            } else if (next < 0xF0) {
                status = next;
            }
            if (next == 0xFF) {
                const auto type = cursor.byte();
                const auto size = cursor.variable();
                const auto data = cursor.at;
                cursor.skip(size);
                if (type == 0x51 && size == 3) tempos.push_back({tick, bigEndian(bytes, data, 3)});
                else if (type == 0x03 && !trackNames.count(track))
                    trackNames[track] = std::string(reinterpret_cast<const char*>(bytes.data() + data), size);
                else if (type == 0x2F) break;
                continue;
            }
            if (next == 0xF0 || next == 0xF7) {
                cursor.skip(cursor.variable());
                continue;
            }
            if (next >= 0xF0) cursor.fail("a MIDI track holds a system message");
            const auto kind = next & 0xF0;
            const unsigned channel = next & 0x0F;
            const unsigned first = cursor.byte();
            const unsigned second = kind == 0xC0 || kind == 0xD0 ? 0 : cursor.byte();
            if (kind == 0x90 && second > 0) {
                open[{channel, first}].push_back({tick, second});
            } else if (kind == 0x80 || kind == 0x90) {
                auto& notes = open[{channel, first}];
                if (notes.empty()) continue;
                raw.push_back({notes.front().first, tick, first, notes.front().second, channel, track});
                notes.erase(notes.begin());
            }
        }
        lastTick = std::max(lastTick, tick);
        for (const auto& [where, notes] : open) {
            for (const auto& [start, velocity] : notes) raw.push_back({start, tick, where.second, velocity, where.first, track});
        }
        at = body + length;
        ++track;
    }

    std::stable_sort(tempos.begin(), tempos.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    struct Segment {
        std::uint64_t tick;
        double seconds, perTick;
    };
    std::vector<Segment> segments;
    if (smpte) {
        const auto fps = -static_cast<int>(static_cast<std::int8_t>(division >> 8));
        const auto perFrame = division & 0xFF;
        if (fps <= 0 || perFrame == 0) throw Error("invalid_midi", 12, "the MIDI file's SMPTE timing is malformed");
        segments.push_back({0, 0, 1.0 / ((fps == 29 ? 29.97 : fps) * perFrame)});
    } else {
        segments.push_back({0, 0, 0.5 / division});
        for (const auto& [tick, micros] : tempos) {
            if (micros == 0) continue;
            auto& last = segments.back();
            const auto seconds = last.seconds + double(tick - last.tick) * last.perTick;
            if (tick == last.tick) last.perTick = micros / 1e6 / division;
            else segments.push_back({tick, seconds, micros / 1e6 / division});
        }
    }
    const auto secondsAt = [&](std::uint64_t tick) {
        auto segment = std::upper_bound(segments.begin(), segments.end(), tick,
                                        [](std::uint64_t t, const Segment& s) { return t < s.tick; });
        --segment;
        return segment->seconds + double(tick - segment->tick) * segment->perTick;
    };

    MidiFile file;
    file.division = division;
    file.seconds = secondsAt(lastTick);
    if (!smpte) {
        for (const auto& segment : segments) {
            const auto bpm = static_cast<unsigned>(std::max<long>(1, std::lround(60.0 / (segment.perTick * division))));
            file.tempos.push_back({segment.tick, bpm});
        }
    }
    std::map<unsigned, unsigned> parts;
    for (const auto& note : raw) parts[format == 0 ? note.channel : note.track] = 0;
    for (auto& [source, part] : parts) {
        part = unsigned(file.partNames.size());
        if (format == 0) file.partNames.push_back("Channel " + std::to_string(source + 1));
        else file.partNames.push_back(trackNames.count(source) ? trackNames[source] : std::string());
    }
    for (const auto& note : raw) {
        MidiNote out;
        out.startTick = note.start;
        out.endTick = note.end;
        out.start = secondsAt(note.start);
        out.end = secondsAt(note.end);
        out.key = note.key;
        out.velocity = note.velocity;
        out.channel = note.channel;
        out.part = parts[format == 0 ? note.channel : note.track];
        file.notes.push_back(out);
    }
    std::stable_sort(file.notes.begin(), file.notes.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
    if (!smpte) {
        std::uint64_t end = 0;
        for (const auto& note : raw) end = std::max(end, note.end);
        constexpr std::uint64_t maxBeatMarkers = 100'000;
        const auto lastBeat = end / division;
        if (lastBeat >= maxBeatMarkers) throw Error("invalid_midi", 12, "the MIDI beat grid exceeds 100,000 markers");
        file.beats.reserve(static_cast<std::size_t>(lastBeat + 1));
        for (std::uint64_t beat = 0; beat <= lastBeat; ++beat) file.beats.push_back(secondsAt(beat * division));
    }
    return file;
}

}
