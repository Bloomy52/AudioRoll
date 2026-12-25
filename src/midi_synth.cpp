#include "midi_synth.hpp"

#include "aer_internal.hpp"
#include "level.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <vector>

namespace audioroll {
namespace {

constexpr double twoPi = 6.28318530717958647692;

double keyToHz(unsigned key) {
    return 440.0 * std::pow(2.0, (static_cast<int>(key) - 69) / 12.0);
}

std::uint32_t nextRand(std::uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

float uniformNoise(std::uint32_t& state) {
    return static_cast<float>(static_cast<int>(nextRand(state) >> 16) - 32768) / 32768.0f;
}

bool openCymbal(unsigned key) {
    return key == 46 || key == 49 || key == 51 || key == 52 || key == 55 || key == 57 || key == 59;
}

// Where one stretch of time is rendered to: frames [from, to) of the stereo mix, or of nothing when only the
// instruments' own tracks are wanted.
struct Stretch {
    std::size_t from = 0, to = 0; // Frames.
    float* mix = nullptr;         // Interleaved stereo, starting at `from`.
};

// A drum hit, worked out once and then rendered a stretch at a time.
struct Drum {
    enum class Kind { Thump, Cymbal, Snare };

    std::size_t start = 0, length = 0; // Frames.
    unsigned track = 0, key = 0;
    Kind kind = Kind::Snare;
    float amp = 0;
    std::uint32_t rng = 0; // The noise as this hit finds it.
};

// False when the hit makes no sound. Drums share one run of noise, so this moves `rng` past what the hit uses.
bool makeDrum(const MidiNote& note, unsigned rate, std::size_t totalFrames, std::uint32_t& rng, Drum& drum) {
    drum.start = static_cast<std::size_t>(std::max(0.0, note.start) * rate);
    if (drum.start >= totalFrames) return false;
    const auto key = note.key;
    drum.key = key;
    drum.amp = std::pow(std::clamp(note.velocity, 1u, 127u) / 127.0f, 1.4f) * 0.28f;
    double seconds = 0.24;
    if (key == 35 || key == 36 || key == 41 || key == 43 || key == 45) {
        drum.kind = Drum::Kind::Thump;
        seconds = 0.32;
    } else if (key == 42 || key == 44 || key == 46 || key >= 49) {
        drum.kind = Drum::Kind::Cymbal;
        seconds = openCymbal(key) ? 0.65 : 0.14;
    }
    drum.length = std::min(totalFrames - drum.start, static_cast<std::size_t>(seconds * rate));
    drum.rng = rng;
    if (drum.kind != Drum::Kind::Thump)
        for (std::size_t i = 0; i < drum.length; ++i) nextRand(rng);
    return true;
}

// Adds the hit's frames within the stretch. A hit is short, so one that began earlier is simply run from its start.
void renderDrum(const Drum& drum, unsigned rate, const Stretch& out, float* stem) {
    if (drum.start >= out.to || drum.start + drum.length <= out.from) return;
    const auto len = std::min(drum.length, out.to - drum.start);
    const auto key = drum.key;
    const float amp = drum.amp;
    auto rng = drum.rng;
    const auto add = [&](std::size_t i, float sample) {
        if (drum.start + i < out.from) return;
        const auto at = drum.start + i - out.from;
        if (out.mix) {
            out.mix[at * 2] += sample;
            out.mix[at * 2 + 1] += sample;
        }
        if (stem) stem[at] += sample;
    };

    double phase = 0;
    switch (drum.kind) {
    case Drum::Kind::Thump: { // Kick and toms: exponential pitch-drop sine thump.
        const double baseHz = (key == 35 || key == 36) ? 48.0 : 70.0 + (key - 41) * 14.0;
        const double sweepHz = (key == 35 || key == 36) ? 115.0 : 80.0;
        for (std::size_t i = 0; i < len; ++i) {
            const double t = static_cast<double>(i) / rate;
            const double hz = baseHz + sweepHz * std::exp(-t * 36.0);
            phase += twoPi * hz / rate;
            const float env = static_cast<float>(std::min(1.0, t / 0.002) * std::exp(-t * 14.0));
            add(i, amp * 1.4f * env * static_cast<float>(std::sin(phase)));
        }
        break;
    }
    case Drum::Kind::Cymbal: { // Hi-hats and cymbals: high-passed noise burst.
        const double decay = openCymbal(key) ? 5.5 : 32.0;
        float prev = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const double t = static_cast<double>(i) / rate;
            const float n = uniformNoise(rng);
            const float hp = n - 0.85f * prev;
            prev = n;
            const float env = static_cast<float>(std::exp(-t * decay));
            add(i, amp * 0.65f * env * hp);
        }
        break;
    }
    case Drum::Kind::Snare: // Snare / clap / rim / other GM percussion: tone + bandpassed noise.
        for (std::size_t i = 0; i < len; ++i) {
            const double t = static_cast<double>(i) / rate;
            phase += twoPi * 185.0 / rate;
            const float body = static_cast<float>(std::sin(phase) * std::exp(-t * 24.0)) * 0.55f;
            const float snap = uniformNoise(rng) * static_cast<float>(std::exp(-t * 18.0)) * 0.75f;
            add(i, amp * (body + snap));
        }
        break;
    }
}

// A melodic note, worked out once and then rendered a stretch at a time.
struct Voice {
    static constexpr std::size_t block = 64; // Frames computed together.
    static constexpr int maxHarmonics = 6;

    std::size_t start = 0, end = 0; // Frames.
    unsigned track = 0;
    float leftGain = 0, rightGain = 0, stemGain = 0;
    double noteDuration = 0, decayRate = 0, step = 0; // step: the fundamental's phase per frame.
    int harmonics = 0;
    std::array<float, maxHarmonics> harmonicAmp{};
};

constexpr double attackSeconds = 0.008;
constexpr double releaseRate = 18.0;

// False when the note makes no sound.
bool makeVoice(const MidiNote& note, unsigned rate, std::size_t totalFrames, Voice& voice) {
    voice.start = static_cast<std::size_t>(std::max(0.0, note.start) * rate);
    const double heldEnd = std::max(note.end, note.start + 0.05);
    const double releaseSeconds = 0.22;
    voice.end = std::min(totalFrames, static_cast<std::size_t>((heldEnd + releaseSeconds) * rate));
    if (voice.start >= voice.end) return false;

    const double hz = keyToHz(note.key);
    if (hz >= rate * 0.48) return false;

    const float vel = std::clamp(note.velocity, 1u, 127u) / 127.0f;
    const float amp = std::pow(vel, 1.3f) * 0.16f;
    // Gentle stereo image across keyboard pitch so chords feel spacious.
    const float pan = std::clamp(0.5f + (static_cast<int>(note.key) - 60) / 84.0f, 0.2f, 0.8f);
    voice.leftGain = amp * std::sqrt(1.0f - pan) * 1.4142f;
    voice.rightGain = amp * std::sqrt(pan) * 1.4142f;
    voice.stemGain = amp;
    voice.noteDuration = heldEnd - note.start;
    voice.decayRate = hz < 150.0 ? 1.1 : hz < 450.0 ? 1.8 : 2.8;
    voice.step = twoPi * hz / rate;

    // Harmonic amplitudes up to Nyquist.
    for (int h = 1; h <= Voice::maxHarmonics; ++h) {
        if (hz * h >= rate * 0.46) break;
        const float brightness = 0.75f + 0.5f * vel;
        const auto strength = static_cast<float>(1.0 / std::pow(double(h), 1.35 / brightness));
        voice.harmonicAmp[std::size_t(voice.harmonics++)] = strength;
    }
    return voice.harmonics > 0;
}

// Adds the voice's frames within the stretch. sin and exp are only called at the start of each block: within one, the angle
// and the envelope are turned and scaled from there by tables, in plain loops the compiler can vectorise.
void renderVoice(const Voice& voice, unsigned rate, const Stretch& stretch, float* stem) {
    constexpr auto block = Voice::block;
    const auto from = std::max(stretch.from, voice.start);
    const auto to = std::min(stretch.to, voice.end);
    if (from >= to) return;

    std::array<float, block> turnSin, turnCos, decay, release;
    for (std::size_t i = 0; i < block; ++i) {
        const double t = static_cast<double>(i) / rate;
        turnSin[i] = static_cast<float>(std::sin(voice.step * double(i)));
        turnCos[i] = static_cast<float>(std::cos(voice.step * double(i)));
        decay[i] = static_cast<float>(std::exp(-t * voice.decayRate));
        release[i] = static_cast<float>(std::exp(-t * releaseRate));
    }
    for (std::size_t at = from; at < to; at += block) {
        const auto count = std::min(block, to - at);
        const auto frame = at - voice.start;
        const double t = static_cast<double>(frame) / rate;

        std::array<float, block> env;
        const auto decayed = static_cast<float>(0.65 * std::exp(-t * voice.decayRate));
        for (std::size_t i = 0; i < block; ++i) env[i] = 0.35f + decayed * decay[i];
        if (t < attackSeconds)
            for (std::size_t i = 0; i < block; ++i)
                env[i] *= static_cast<float>(std::min(1.0, (t + static_cast<double>(i) / rate) / attackSeconds));
        if (t + static_cast<double>(block) / rate > voice.noteDuration) {
            // Above 1, and so held at it, until the key is let go.
            const auto released = static_cast<float>(std::exp(-(t - voice.noteDuration) * releaseRate));
            for (std::size_t i = 0; i < block; ++i) env[i] *= std::min(1.0f, released * release[i]);
        }

        const double angle = voice.step * static_cast<double>(frame + 1);
        const auto sine = static_cast<float>(std::sin(angle)), cosine = static_cast<float>(std::cos(angle));
        // sin(h x) = 2 cos(x) sin((h - 1) x) - sin((h - 2) x): every harmonic follows from the fundamental.
        std::array<float, block> twice, previous{}, current, wave;
        for (std::size_t i = 0; i < block; ++i) {
            current[i] = sine * turnCos[i] + cosine * turnSin[i];
            twice[i] = 2 * (cosine * turnCos[i] - sine * turnSin[i]);
            wave[i] = voice.harmonicAmp[0] * current[i];
        }
        for (int h = 1; h < voice.harmonics; ++h) {
            const auto gain = voice.harmonicAmp[std::size_t(h)];
            for (std::size_t i = 0; i < block; ++i) {
                const auto next = twice[i] * current[i] - previous[i];
                previous[i] = current[i];
                current[i] = next;
                wave[i] += gain * next;
            }
        }
        for (std::size_t i = 0; i < block; ++i) wave[i] *= env[i];
        if (stretch.mix) {
            auto* out = stretch.mix + (at - stretch.from) * 2;
            for (std::size_t i = 0; i < count; ++i) {
                out[2 * i] += wave[i] * voice.leftGain;
                out[2 * i + 1] += wave[i] * voice.rightGain;
            }
        }
        if (stem) {
            auto* mono = stem + (at - stretch.from);
            for (std::size_t i = 0; i < count; ++i) mono[i] += wave[i] * voice.stemGain;
        }
    }
}

constexpr unsigned trackLimit = 32;

// Everything a file plays, ready to be rendered one stretch of time after another.
struct Score {
    unsigned rate = 44100;
    std::size_t frames = 0;
    std::vector<Drum> drums;
    std::vector<Voice> voices;
    struct Track {
        std::size_t notes = 0, drumNotes = 0;
    };
    std::map<unsigned, Track> tracks;
};

Score readScore(const MidiFile& midi, unsigned rate) {
    Score score;
    score.rate = std::max(8000u, rate);
    double lastEnd = midi.seconds;
    for (const auto& note : midi.notes) lastEnd = std::max(lastEnd, note.end);
    score.frames = static_cast<std::size_t>(std::ceil(std::max(0.1, lastEnd + 0.5) * score.rate));

    std::uint32_t rng = 0x51a7b3c9u;
    for (const auto& note : midi.notes) {
        const auto track = std::min(note.part, trackLimit - 1);
        auto& entry = score.tracks[track];
        ++entry.notes;
        if (note.channel == 9) {
            ++entry.drumNotes;
            if (Drum drum; makeDrum(note, score.rate, score.frames, rng, drum)) {
                drum.track = track;
                score.drums.push_back(drum);
            }
        } else if (Voice voice; makeVoice(note, score.rate, score.frames, voice)) {
            voice.track = track;
            score.voices.push_back(voice);
        }
    }
    return score;
}

// The instruments' own tracks over one stretch, holding only those heard in it.
struct TrackBuffers {
    std::array<std::vector<float>, trackLimit> mono;

    float* at(unsigned track, std::size_t frames) {
        auto& samples = mono[track];
        if (samples.empty()) samples.assign(frames, 0.0f);
        return samples.data();
    }
};

// Each worker renders everything over its own stretch of time, so no two write to the same frames, and the sums do not
// depend on how many workers there are.
constexpr std::size_t stretchFrames = 1 << 16;

std::size_t stretchCount(const Score& score) { return (score.frames + stretchFrames - 1) / stretchFrames; }

void renderStretch(const Score& score, const Stretch& stretch, TrackBuffers& tracks) {
    const auto frames = stretch.to - stretch.from;
    for (const auto& drum : score.drums)
        if (drum.start < stretch.to && drum.start + drum.length > stretch.from)
            renderDrum(drum, score.rate, stretch, tracks.at(drum.track, frames));
    for (const auto& voice : score.voices)
        if (voice.start < stretch.to && voice.end > stretch.from)
            renderVoice(voice, score.rate, stretch, tracks.at(voice.track, frames));
}

std::vector<MidiStem> describeStems(const MidiFile& midi, const Score& score) {
    std::vector<MidiStem> stems;
    stems.reserve(score.tracks.size());
    for (const auto& [track, entry] : score.tracks) {
        MidiStem stem;
        stem.track = track;
        stem.name = track < midi.partNames.size() && !midi.partNames[track].empty()
                        ? midi.partNames[track]
                        : "Track " + std::to_string(track + 1);
        stem.percussion = entry.drumNotes > 0 && entry.drumNotes * 2 >= entry.notes;
        stems.push_back(std::move(stem));
    }
    return stems;
}

}

SynthesizedMidi synthesizeMidi(const MidiFile& midi, unsigned rate, const std::atomic<bool>* cancel) {
    const auto score = readScore(midi, rate);
    SynthesizedMidi result;
    result.rate = score.rate;
    std::vector<float> mix(score.frames * 2, 0.0f);

    // The instruments' tracks share the mix's level, so their peaks count towards it even though they are not kept.
    std::vector<float> peaks(stretchCount(score), 0.0f);
    if (!aer::parallelFor(peaks.size(), 1, cancel, [&](std::size_t index) {
            const auto from = index * stretchFrames, to = std::min(score.frames, from + stretchFrames);
            TrackBuffers tracks;
            renderStretch(score, {from, to, &mix[from * 2]}, tracks);
            float peak = 0.0f;
            for (auto i = from * 2; i < to * 2; ++i) peak = std::max(peak, std::abs(mix[i]));
            for (const auto& mono : tracks.mono)
                for (const float sample : mono) peak = std::max(peak, std::abs(sample));
            peaks[index] = peak;
        }))
        return {};
    float peak = 0.0f;
    for (const float each : peaks) peak = std::max(peak, each);
    result.scale = peak > 0.891f ? 0.891 / peak : 1.0;

    result.pcm.resize(mix.size());
    for (std::size_t i = 0; i < mix.size(); ++i) {
        result.pcm[i] = scaleTo16(static_cast<double>(mix[i]) * 32767.0, result.scale);
    }
    result.stems = describeStems(midi, score);
    return result;
}

std::vector<MidiStem> synthesizeMidiStems(const MidiFile& midi, unsigned rate, double scale,
                                          const std::atomic<bool>* cancel) {
    const auto score = readScore(midi, rate);
    auto stems = describeStems(midi, score);
    std::array<std::int16_t*, trackLimit> out{};
    for (auto& stem : stems) {
        auto mono = std::make_shared<std::vector<std::int16_t>>(score.frames);
        out[stem.track] = mono->data();
        stem.mono = std::move(mono);
    }
    if (!aer::parallelFor(stretchCount(score), 1, cancel, [&](std::size_t index) {
            const auto from = index * stretchFrames, to = std::min(score.frames, from + stretchFrames);
            TrackBuffers tracks;
            renderStretch(score, {from, to, nullptr}, tracks);
            for (std::size_t track = 0; track < trackLimit; ++track) {
                const auto& mono = tracks.mono[track];
                for (std::size_t i = 0; i < mono.size(); ++i)
                    out[track][from + i] = scaleTo16(static_cast<double>(mono[i]) * 32767.0, scale);
            }
        }))
        return {};
    return stems;
}

}
