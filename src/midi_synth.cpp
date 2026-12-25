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

void renderDrum(const MidiNote& note, unsigned rate, std::vector<float>& mix, std::vector<float>* stem,
                std::uint32_t& rng) {
    const auto start = static_cast<std::size_t>(std::max(0.0, note.start) * rate);
    const auto totalFrames = mix.size() / 2;
    if (start >= totalFrames) return;
    const float amp = std::pow(std::clamp(note.velocity, 1u, 127u) / 127.0f, 1.4f) * 0.28f;
    const auto key = note.key;

    // Kick (35, 36): exponential pitch-drop sine thump.
    if (key == 35 || key == 36 || key == 41 || key == 43 || key == 45) {
        const double baseHz = (key == 35 || key == 36) ? 48.0 : 70.0 + (key - 41) * 14.0;
        const double sweepHz = (key == 35 || key == 36) ? 115.0 : 80.0;
        const auto len = std::min(totalFrames - start, static_cast<std::size_t>(0.32 * rate));
        double phase = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const double t = static_cast<double>(i) / rate;
            const double hz = baseHz + sweepHz * std::exp(-t * 36.0);
            phase += twoPi * hz / rate;
            const float env = static_cast<float>(std::min(1.0, t / 0.002) * std::exp(-t * 14.0));
            const float sample = amp * 1.4f * env * static_cast<float>(std::sin(phase));
            mix[(start + i) * 2] += sample;
            mix[(start + i) * 2 + 1] += sample;
            if (stem) (*stem)[start + i] += sample;
        }
        return;
    }

    // Hi-hats / cymbals (42, 44, 46, 49, 51, 52, 55, 57, 59): high-passed noise burst.
    if (key == 42 || key == 44 || key == 46 || key >= 49) {
        const bool open = (key == 46 || key == 49 || key == 51 || key == 52 || key == 55 || key == 57 || key == 59);
        const double decay = open ? 5.5 : 32.0;
        const auto len = std::min(totalFrames - start, static_cast<std::size_t>((open ? 0.65 : 0.14) * rate));
        float prev = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const double t = static_cast<double>(i) / rate;
            const float n = uniformNoise(rng);
            const float hp = n - 0.85f * prev;
            prev = n;
            const float env = static_cast<float>(std::exp(-t * decay));
            const float sample = amp * 0.65f * env * hp;
            mix[(start + i) * 2] += sample;
            mix[(start + i) * 2 + 1] += sample;
            if (stem) (*stem)[start + i] += sample;
        }
        return;
    }

    // Snare / clap / rim / other GM percussion: tone + bandpassed noise.
    const auto len = std::min(totalFrames - start, static_cast<std::size_t>(0.24 * rate));
    double phase = 0;
    for (std::size_t i = 0; i < len; ++i) {
        const double t = static_cast<double>(i) / rate;
        phase += twoPi * 185.0 / rate;
        const float body = static_cast<float>(std::sin(phase) * std::exp(-t * 24.0)) * 0.55f;
        const float snap = uniformNoise(rng) * static_cast<float>(std::exp(-t * 18.0)) * 0.75f;
        const float sample = amp * (body + snap);
        mix[(start + i) * 2] += sample;
        mix[(start + i) * 2 + 1] += sample;
        if (stem) (*stem)[start + i] += sample;
    }
}

// A melodic note, worked out once and then rendered a stretch at a time.
struct Voice {
    static constexpr std::size_t block = 64; // Frames computed together.
    static constexpr int maxHarmonics = 6;

    std::size_t start = 0, end = 0; // Frames.
    std::size_t stem = 0;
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

// Adds the voice's frames in [from, to). sin and exp are only called at the start of each block: within one, the angle
// and the envelope are turned and scaled from there by tables, in plain loops the compiler can vectorise.
void renderVoice(const Voice& voice, unsigned rate, std::size_t from, std::size_t to, std::vector<float>& mix,
                 std::vector<float>* stem) {
    constexpr auto block = Voice::block;
    from = std::max(from, voice.start);
    to = std::min(to, voice.end);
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
        auto* out = &mix[at * 2];
        for (std::size_t i = 0; i < count; ++i) {
            out[2 * i] += wave[i] * voice.leftGain;
            out[2 * i + 1] += wave[i] * voice.rightGain;
        }
        if (stem) {
            auto* mono = &(*stem)[at];
            for (std::size_t i = 0; i < count; ++i) mono[i] += wave[i] * voice.stemGain;
        }
    }
}

}

SynthesizedMidi synthesizeMidi(const MidiFile& midi, unsigned rate, bool includeStems) {
    SynthesizedMidi result;
    result.rate = std::max(8000u, rate);
    double lastEnd = midi.seconds;
    for (const auto& note : midi.notes) lastEnd = std::max(lastEnd, note.end);
    const double totalSeconds = std::max(0.1, lastEnd + 0.5);
    const auto frames = static_cast<std::size_t>(std::ceil(totalSeconds * result.rate));

    std::vector<float> mix(frames * 2, 0.0f);
    struct StemAccum {
        std::vector<float> mono;
        std::size_t totalNotes = 0;
        std::size_t drumNotes = 0;
    };
    std::map<unsigned, StemAccum> stemMap;
    constexpr unsigned trackLimit = 32;

    // Drums share one run of noise, so they are rendered here in order; the other notes are only gathered.
    std::uint32_t rng = 0x51a7b3c9u;
    std::vector<Voice> voices;
    std::vector<std::vector<float>*> stems;
    for (const auto& note : midi.notes) {
        std::vector<float>* stem = nullptr;
        unsigned track = 0;
        if (includeStems) {
            track = std::min(note.part, trackLimit - 1);
            auto& entry = stemMap[track];
            if (entry.mono.empty()) entry.mono.assign(frames, 0.0f);
            ++entry.totalNotes;
            if (note.channel == 9) ++entry.drumNotes;
            stem = &entry.mono;
        }
        if (note.channel == 9) renderDrum(note, result.rate, mix, stem, rng);
        else if (Voice voice; makeVoice(note, result.rate, frames, voice)) {
            voice.stem = track;
            voices.push_back(voice);
        }
    }
    if (includeStems) {
        stems.assign(trackLimit, nullptr);
        for (auto& [track, entry] : stemMap) stems[track] = &entry.mono;
    }
    // Each worker renders every voice over its own stretch of time, so no two write to the same frames, and the sums
    // do not depend on how many workers there are.
    constexpr std::size_t stretch = 1 << 16;
    aer::parallelFor((frames + stretch - 1) / stretch, 1, nullptr, [&](std::size_t index) {
        const auto from = index * stretch, to = std::min(frames, from + stretch);
        for (const auto& voice : voices)
            renderVoice(voice, result.rate, from, to, mix, includeStems ? stems[voice.stem] : nullptr);
    });

    float peak = 0.0f;
    for (const float sample : mix) peak = std::max(peak, std::abs(sample));
    for (const auto& [track, entry] : stemMap) {
        for (const float sample : entry.mono) peak = std::max(peak, std::abs(sample));
    }
    const double scale = peak > 0.891f ? 0.891 / peak : 1.0;

    result.pcm.resize(mix.size());
    for (std::size_t i = 0; i < mix.size(); ++i) {
        result.pcm[i] = scaleTo16(static_cast<double>(mix[i]) * 32767.0, scale);
    }
    if (includeStems) {
        result.stems.reserve(stemMap.size());
        for (const auto& [track, entry] : stemMap) {
            MidiStem stem;
            stem.track = track;
            if (track < midi.partNames.size() && !midi.partNames[track].empty()) {
                stem.name = midi.partNames[track];
            } else {
                stem.name = "Track " + std::to_string(track + 1);
            }
            stem.percussion = entry.drumNotes > 0 && entry.drumNotes * 2 >= entry.totalNotes;
            stem.mono.resize(entry.mono.size());
            for (std::size_t i = 0; i < entry.mono.size(); ++i) {
                stem.mono[i] = scaleTo16(static_cast<double>(entry.mono[i]) * 32767.0, scale);
            }
            result.stems.push_back(std::move(stem));
        }
    }
    result.clipGain = 1.0;
    return result;
}

}
