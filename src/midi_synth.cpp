#include "midi_synth.hpp"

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

void renderMelodic(const MidiNote& note, unsigned rate, std::vector<float>& mix, std::vector<float>* stem) {
    const auto totalFrames = mix.size() / 2;
    const auto start = static_cast<std::size_t>(std::max(0.0, note.start) * rate);
    const double heldEnd = std::max(note.end, note.start + 0.05);
    const double releaseSeconds = 0.22;
    const auto end = std::min(totalFrames, static_cast<std::size_t>((heldEnd + releaseSeconds) * rate));
    if (start >= end) return;

    const double hz = keyToHz(note.key);
    if (hz >= rate * 0.48) return;

    const float vel = std::clamp(note.velocity, 1u, 127u) / 127.0f;
    const float amp = std::pow(vel, 1.3f) * 0.16f;
    // Gentle stereo image across keyboard pitch so chords feel spacious.
    const float pan = std::clamp(0.5f + (static_cast<int>(note.key) - 60) / 84.0f, 0.2f, 0.8f);
    const float leftGain = amp * std::sqrt(1.0f - pan) * 1.4142f;
    const float rightGain = amp * std::sqrt(pan) * 1.4142f;

    const double attackSeconds = 0.008;
    const double noteDuration = heldEnd - note.start;
    const double decayRate = hz < 150.0 ? 1.1 : hz < 450.0 ? 1.8 : 2.8;

    // Precompute harmonic amplitudes up to Nyquist.
    constexpr int maxHarmonics = 6;
    float harmonicAmp[maxHarmonics]{};
    double dPhase[maxHarmonics]{};
    int harmonics = 0;
    for (int h = 1; h <= maxHarmonics; ++h) {
        if (hz * h >= rate * 0.46) break;
        const float brightness = 0.75f + 0.5f * vel;
        harmonicAmp[harmonics] = static_cast<float>(1.0 / std::pow(double(h), 1.35 / brightness));
        dPhase[harmonics] = twoPi * (hz * h) / rate;
        ++harmonics;
    }
    if (harmonics == 0) return;

    double phases[maxHarmonics]{};
    for (std::size_t frame = start; frame < end; ++frame) {
        const double t = static_cast<double>(frame - start) / rate;
        const double attack = std::min(1.0, t / attackSeconds);
        const double sustain = 0.35 + 0.65 * std::exp(-t * decayRate);
        const double release = t > noteDuration ? std::exp(-(t - noteDuration) * 18.0) : 1.0;
        const float env = static_cast<float>(attack * sustain * release);
        if (env < 1e-4f && t > noteDuration) break;

        float wave = 0;
        for (int h = 0; h < harmonics; ++h) {
            phases[h] += dPhase[h];
            wave += harmonicAmp[h] * static_cast<float>(std::sin(phases[h]));
        }
        const float sample = wave * env;
        mix[frame * 2] += sample * leftGain;
        mix[frame * 2 + 1] += sample * rightGain;
        if (stem) (*stem)[frame] += sample * amp;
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

    std::uint32_t rng = 0x51a7b3c9u;
    for (const auto& note : midi.notes) {
        std::vector<float>* stem = nullptr;
        if (includeStems) {
            const unsigned track = std::min(note.part, trackLimit - 1);
            auto& entry = stemMap[track];
            if (entry.mono.empty()) entry.mono.assign(frames, 0.0f);
            ++entry.totalNotes;
            if (note.channel == 9) ++entry.drumNotes;
            stem = &entry.mono;
        }
        if (note.channel == 9) renderDrum(note, result.rate, mix, stem, rng);
        else renderMelodic(note, result.rate, mix, stem);
    }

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
