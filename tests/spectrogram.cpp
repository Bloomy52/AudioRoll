#include "spectrogram.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>

namespace {

using audioroll::Spectrogram;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

struct Tone {
    int key;
    double left, right; // Amplitudes, 0..1.
    double from, to;    // Seconds.
};

double pitch(int key) { return 440.0 * std::pow(2.0, (key - 69) / 12.0); }

std::vector<std::int16_t> render(const std::vector<Tone>& tones, unsigned rate, double seconds) {
    std::vector<std::int16_t> pcm(std::size_t(seconds * rate) * 2, 0);
    for (const auto& tone : tones) {
        for (auto frame = std::size_t(tone.from * rate); frame < std::min(pcm.size() / 2, std::size_t(tone.to * rate)); ++frame) {
            // Faded in and out: a tone that starts with a click would sound at every pitch.
            const auto time = double(frame) / rate;
            const auto fade = std::min({1.0, (time - tone.from) / 0.03, (tone.to - time) / 0.03});
            const auto wave = fade * std::sin(2 * 3.14159265358979 * pitch(tone.key) * time);
            pcm[2 * frame] = std::int16_t(pcm[2 * frame] + std::lround(tone.left * 12000 * wave));
            pcm[2 * frame + 1] = std::int16_t(pcm[2 * frame + 1] + std::lround(tone.right * 12000 * wave));
        }
    }
    return pcm;
}

int loudestKey(const Spectrogram& grid, std::size_t row) {
    int best = audioroll::spectrumFirstKey;
    for (int key = audioroll::spectrumFirstKey; key <= audioroll::spectrumLastKey; ++key) {
        if (grid.levelAt(row, key) > grid.levelAt(row, best)) best = key;
    }
    return best;
}

std::size_t rowAt(const Spectrogram& grid, double seconds) { return std::size_t(seconds / grid.hop + 0.5); }

// Every key's tone, one after another, must light that key and nothing a semitone away as brightly.
bool singleNotes(unsigned rate) {
    bool ok = true;
    std::vector<Tone> tones;
    const int keys[] = {28, 36, 45, 57, 60, 69, 72, 84, 96, 105};
    double at = 0.2;
    for (const auto key : keys) {
        tones.push_back({key, 1, 1, at, at + 0.5});
        at += 0.6;
    }
    const auto grid = audioroll::analyzeSpectrogram(render(tones, rate, at + 0.2), rate);
    ok &= check(grid.rows > 0 && grid.level.size() == grid.rows * audioroll::spectrumKeys, "grid is rows x keys");
    ok &= check(std::abs(grid.hop - 0.01) < 0.001, "rows are 10 ms apart");
    at = 0.2;
    for (const auto key : keys) {
        const auto row = rowAt(grid, at + 0.3);
        const auto found = loudestKey(grid, row);
        if (found != key) std::cerr << "rate " << rate << ": key " << key << " read as " << found << '\n';
        // Below C2 a window is too short to tell semitones apart; a tone there only has to land close.
        ok &= check(std::abs(found - key) <= (key < 36 ? 2 : 0), "a lone tone lights its own key");
        ok &= check(grid.levelAt(row, found) > 150, "a lone tone is bright");
        // Balanced tone sits in the middle.
        ok &= check(std::abs(int(grid.balanceAt(row, key)) - 128) < 12, "a centred tone reads centred");
        // Two octaves away is much dimmer.
        const auto far = key + 24 <= audioroll::spectrumLastKey ? key + 24 : key - 24;
        ok &= check(grid.levelAt(row, far) < 60, "distant keys stay dark");
        at += 0.6;
    }
    return ok;
}

std::vector<std::int16_t> instruments(const std::vector<Tone>& tones, unsigned rate, double seconds) {
    std::vector<std::int16_t> pcm(std::size_t(seconds * rate) * 2, 0);
    for (std::size_t frame = 0; frame < pcm.size() / 2; ++frame) {
        const auto time = double(frame) / rate;
        double left = 0, right = 0;
        for (const auto& tone : tones) {
            if (time < tone.from || time >= tone.to) continue;
            const auto envelope = std::min({1.0, (time - tone.from) / 0.015, (tone.to - time) / 0.04});
            double wave = 0;
            for (int harmonic = 1; harmonic <= 12; ++harmonic) {
                if (pitch(tone.key) * harmonic >= rate * 0.49) break;
                wave += std::sin(2 * 3.14159265358979 * pitch(tone.key) * harmonic * time) / std::pow(harmonic, 1.2);
            }
            left += tone.left * envelope * wave * 4500;
            right += tone.right * envelope * wave * 4500;
        }
        pcm[frame * 2] = std::int16_t(std::clamp(left, -32768.0, 32767.0));
        pcm[frame * 2 + 1] = std::int16_t(std::clamp(right, -32768.0, 32767.0));
    }
    return pcm;
}

bool detailedNotes() {
    using audioroll::analyzeSpectrogram;
    using audioroll::StreamAnalysis;
    bool ok = true;
    for (const auto rate : {32000u, 44100u, 48000u}) {
        const auto pcm = instruments({{60, 1, 1, 0.2, 1.0}}, rate, 1.2);
        const auto fast = analyzeSpectrogram(pcm, rate);
        const auto notes = analyzeSpectrogram(pcm, rate, nullptr, StreamAnalysis::Detailed);
        const auto row = rowAt(notes, 0.6);
        ok &= check(notes.levelAt(row, 60) > 180, "harmonic instrument retains its fundamental");
        std::size_t falseFast = 0, falseDetailed = 0;
        for (int key = 24; key <= 107; ++key) {
            if (key == 60) continue;
            falseFast += fast.levelAt(row, key) >= 140;
            falseDetailed += notes.levelAt(row, key) >= 140;
        }
        if (falseDetailed) std::cerr << "rate " << rate << ": false notes " << falseDetailed << " vs " << falseFast << '\n';
        ok &= check(falseDetailed <= 1 && falseDetailed < falseFast, "partials become one note, not a chord");
        ok &= check(notes.levelAt(rowAt(notes, 0.1), 60) == 0, "detailed notes do not precede an attack in silence");
        ok &= check(notes.levelAt(rowAt(notes, 1.1), 60) == 0, "detailed notes end in silence");
    }
    {
        const auto notes = analyzeSpectrogram(instruments({{48, 1, 0, 0.15, 1.0}, {60, 0, 1, 0.3, 1.0},
                                                          {64, 0.6, 0.6, 0.15, 1.0}}, 32000, 1.2),
                                             32000, nullptr, StreamAnalysis::Detailed);
        const auto row = rowAt(notes, 0.6);
        for (const auto key : {48, 60, 64})
            ok &= check(notes.levelAt(row, key) > 150, "real octave and chord notes survive harmonic fitting");
        ok &= check(notes.balanceAt(row, 48) < 50 && notes.balanceAt(row, 60) > 205, "fitted notes retain stereo separation");
    }
    {
        const auto notes = analyzeSpectrogram(instruments({{48, 1, 1, 0.15, 1.0}, {60, 0.8, 0.8, 0.3, 1.0},
                                                          {64, 0.6, 0.6, 0.15, 1.0}}, 32000, 1.2),
                                             32000, nullptr, StreamAnalysis::Detailed);
        for (const auto key : {48, 60, 64})
            ok &= check(notes.levelAt(rowAt(notes, 0.6), key) > 150, "octave doubling survives in the same stereo position");
    }
    {
        const auto notes = analyzeSpectrogram(render({{48, 1, 1, 0.1, 0.9}, {49, 0.7, 0.7, 0.1, 0.9},
                                                     {72, 0.8, 0.8, 0.2, 0.35}, {72, 0.8, 0.8, 0.5, 0.65}}, 32000, 1.1),
                                             32000, nullptr, StreamAnalysis::Detailed);
        ok &= check(notes.levelAt(rowAt(notes, 0.6), 48) > 150 && notes.levelAt(rowAt(notes, 0.6), 49) > 150,
                    "detailed fitting resolves adjacent bass notes");
        ok &= check(notes.levelAt(rowAt(notes, 0.27), 72) > 150 && notes.levelAt(rowAt(notes, 0.57), 72) > 150,
                    "repeated short notes survive tracking");
        ok &= check(notes.levelAt(rowAt(notes, 0.43), 72) == 0, "repeated notes retain their gap over sustained accompaniment");
    }
    {
        // The sustained G3 shares the third harmonic of C2, even during the gaps in the bass line.
        const auto notes = analyzeSpectrogram(instruments({{36, 0.8, 0.8, 0.25, 0.42}, {38, 0.8, 0.8, 0.54, 0.67},
                                                          {36, 0.8, 0.8, 0.77, 0.94}, {55, 0.7, 0.7, 0.05, 1.1},
                                                          {60, 0.7, 0.7, 0.05, 1.1}}, 32000, 1.2),
                                             32000, nullptr, StreamAnalysis::Detailed);
        const auto level = [&](double time, int key) { return notes.levelAt(rowAt(notes, time), key); };
        ok &= check(level(0.21, 36) == 0 && level(0.49, 36) == 0 && level(1.00, 36) == 0,
                    "shared accompaniment harmonics do not extend bass attacks or releases");
        ok &= check(level(0.31, 36) >= 165 && level(0.60, 38) >= 165 && level(0.83, 36) >= 165,
                    "bass timing retains all three notes over sustained accompaniment");
        ok &= check(level(0.49, 55) >= 165 && level(1.00, 55) >= 165,
                    "bass timing leaves the shared sustained accompaniment audible on the roll");
    }
    {
        // Same shared-harmonic setup with the bass hard-panned left and the accompaniment right: the left
        // channel's own fundamental must still trim the bass, and the right-only accompaniment must remain.
        const auto notes = analyzeSpectrogram(instruments({{36, 0.8, 0, 0.25, 0.42}, {38, 0.8, 0, 0.54, 0.67},
                                                          {36, 0.8, 0, 0.77, 0.94}, {55, 0, 0.7, 0.05, 1.1},
                                                          {60, 0, 0.7, 0.05, 1.1}}, 32000, 1.2),
                                             32000, nullptr, StreamAnalysis::Detailed);
        const auto level = [&](double time, int key) { return notes.levelAt(rowAt(notes, time), key); };
        ok &= check(level(0.21, 36) == 0 && level(0.49, 36) == 0 && level(1.00, 36) == 0,
                    "panned bass is not extended by accompaniment in the other channel");
        ok &= check(level(0.31, 36) >= 165 && level(0.60, 38) >= 165 && level(0.83, 36) >= 165,
                    "panned bass keeps all three notes");
        ok &= check(level(0.49, 55) >= 165 && level(1.00, 55) >= 165, "panned accompaniment stays audible");
    }
    {
        auto pcm = render({{69, 1, 1, 0.15, 1.0}}, 32000, 1.2);
        std::mt19937 random(42);
        std::uniform_int_distribution<int> noise(-6000, 6000);
        for (std::size_t frame = 0; frame < pcm.size() / 2; ++frame) {
            // Sustained broadband noise as well as a short percussive burst.
            const auto burst = frame >= 12800 && frame < 13440 ? 1.0 : 0.25;
            for (int channel = 0; channel < 2; ++channel)
                pcm[frame * 2 + channel] += std::int16_t(noise(random) * burst);
        }
        const auto notes = analyzeSpectrogram(pcm, 32000, nullptr, StreamAnalysis::Detailed);
        const auto row = rowAt(notes, 0.6);
        ok &= check(notes.levelAt(row, 69) > 180, "a real note survives percussion/noise rejection");
        int count = 0;
        for (int key = 24; key <= 107; ++key) count += notes.levelAt(row, key) >= 140;
        ok &= check(count <= 2, "broadband noise does not fill the keyboard");
    }
    const auto silent = analyzeSpectrogram(std::vector<std::int16_t>(32000, 0), 32000, nullptr, StreamAnalysis::Detailed);
    ok &= check(std::all_of(silent.level.begin(), silent.level.end(), [](auto v) { return v == 0; }), "detailed silence stays black");
    std::atomic<bool> cancel{true};
    ok &= check(analyzeSpectrogram(std::vector<std::int16_t>(64000, 0), 32000, &cancel, StreamAnalysis::Detailed).empty(),
                "detailed analysis honours cancellation");
    const auto lowRate = analyzeSpectrogram(render({{106, 1, 1, 0.1, 0.5}}, 8000, 0.7), 8000, nullptr, StreamAnalysis::Detailed);
    ok &= check(lowRate.levelAt(rowAt(lowRate, 0.3), 106) > 180, "detailed analysis handles notes near a low sample rate's Nyquist limit");
    {
        const auto notes = analyzeSpectrogram(render({{24, 1, 1, 0.1, 0.8}, {107, 1, 1, 1.0, 1.5}}, 32000, 1.7),
                                             32000, nullptr, StreamAnalysis::Detailed);
        ok &= check(notes.levelAt(rowAt(notes, 0.4), 24) > 150, "the bottom key is not mistaken for its own noise floor");
        ok &= check(notes.levelAt(rowAt(notes, 1.2), 107) > 150, "the highest displayed key survives detailed fitting");
    }
    {
        // A short high ornament still needs an octave even when accompaniment dominates the entire recording.
        const auto notes = analyzeSpectrogram(instruments({{48, 1, 1, 0.1, 2.5}, {52, 0.8, 0.8, 0.1, 2.5},
                                                          {55, 0.8, 0.8, 0.1, 2.5}, {96, 0.7, 0.7, 1.0, 1.12}}, 32000, 2.7),
                                             32000, nullptr, StreamAnalysis::Detailed);
        ok &= check(notes.levelAt(rowAt(notes, 1.06), 96) >= 150, "rare high ornament is detected");
        ok &= check(notes.lastKey >= 96 && notes.firstKey <= 48, "rare accepted ornaments remain inside the displayed range");
    }
    {
        auto pcm = render({{48, 1, 1, 0.1, 1.5}, {78, 0.15, 0.15, 0.3, 1.2}}, 32000, 1.7);
        // Brief, pitched sparkle over continuing accompaniment, with a small fade to avoid a broadband click.
        for (std::size_t frame = 25600; frame < 26560; ++frame) {
            const auto local = double(frame - 25600) / 32000;
            const auto envelope = std::min({1.0, local / 0.003, (0.03 - local) / 0.003});
            const auto wave = envelope * std::sin(2 * 3.14159265358979 * pitch(96) * double(frame) / 32000);
            for (int channel = 0; channel < 2; ++channel)
                pcm[frame * 2 + channel] += std::int16_t(std::lround(wave * 9000));
        }
        const auto notes = analyzeSpectrogram(pcm, 32000, nullptr, StreamAnalysis::Detailed);
        ok &= check(notes.levelAt(rowAt(notes, 0.6), 78) >= 135, "quiet but spectrally clear accompaniment survives");
        ok &= check(notes.levelAt(rowAt(notes, 0.81), 96) >= 150, "a brief pitched sparkle survives over accompaniment");
        ok &= check(notes.levelAt(rowAt(notes, 0.65), 96) == 0 && notes.levelAt(rowAt(notes, 0.95), 96) == 0,
                    "recovering a brief sparkle does not extend it through the surrounding music");
    }
    {
        std::vector<std::int16_t> noise(32000 * 2);
        std::mt19937 random(91);
        std::uniform_int_distribution<int> distribution(-8000, 8000);
        for (auto& sample : noise) sample = std::int16_t(distribution(random));
        const auto notes = analyzeSpectrogram(noise, 32000, nullptr, StreamAnalysis::Detailed);
        const auto count = std::count_if(notes.level.begin(), notes.level.end(), [](auto v) { return v >= 140; });
        ok &= check(count < notes.rows * 2, "unpitched noise alone does not become a chord");
    }
    return ok;
}

// A voice with a chosen timbre: harmonic h at h^-slope, the fundamental scaled by `fundamental`. One harmonic is a
// sine.
struct Voice {
    int key;
    double amplitude;
    double from, to; // Seconds.
    double slope = 1.2;
    int harmonics = 12;
    double fundamental = 1;
};

std::vector<std::int16_t> voices(const std::vector<Voice>& parts, unsigned rate, double seconds) {
    std::vector<double> mix(std::size_t(seconds * rate), 0);
    for (const auto& voice : parts) {
        for (auto frame = std::size_t(voice.from * rate); frame < std::min(mix.size(), std::size_t(voice.to * rate)); ++frame) {
            const auto time = double(frame) / rate;
            const auto envelope = std::min({1.0, (time - voice.from) / 0.015, (voice.to - time) / 0.04});
            double wave = 0;
            for (int harmonic = 1; harmonic <= voice.harmonics; ++harmonic) {
                if (pitch(voice.key) * harmonic >= rate * 0.49) break;
                wave += (harmonic == 1 ? voice.fundamental : 1.0) *
                        std::sin(2 * 3.14159265358979 * pitch(voice.key) * harmonic * time) / std::pow(harmonic, voice.slope);
            }
            mix[frame] += voice.amplitude * envelope * wave * 4500;
        }
    }
    std::vector<std::int16_t> pcm(mix.size() * 2);
    for (std::size_t frame = 0; frame < mix.size(); ++frame)
        pcm[2 * frame] = pcm[2 * frame + 1] = std::int16_t(std::lround(std::clamp(mix[frame], -32768.0, 32767.0)));
    return pcm;
}

// The safety net for removing overtone ghosts: a bass line doubled at the octave or the twelfth by a second voice that
// starts with it, note for note, is two lines, and both must stay drawn. Below F2 most of all, where a rule that treats
// a bass note's overtones as ghosts would bite; the doubling may be quieter than the bass and a different timbre.
bool bassDoublings() {
    using audioroll::analyzeSpectrogram;
    using audioroll::StreamAnalysis;
    bool ok = true;
    const unsigned rate = 32000;
    const int line[] = {29, 31, 33, 36, 38, 40}; // F1 to E2.
    constexpr double step = 0.45, length = 0.4;
    struct Doubling {
        int interval;
        double amplitude;
        double bassSlope, upperSlope;
        int upperHarmonics;
        const char* what;
    };
    const Doubling doublings[] = {
        {12, 1.0, 1.2, 1.2, 12, "a bass line doubled at the octave keeps both lines"},
        {12, 0.5, 1.2, 1.2, 12, "a bass line doubled 6 dB quieter at the octave keeps both lines"},
        {12, 0.5, 0.7, 0.7, 12, "a bright bass line doubled at the octave keeps both lines"},
        {12, 0.5, 2.0, 2.0, 12, "a mellow bass line doubled at the octave keeps both lines"},
        {12, 0.6, 1.0, 0, 1, "a bass line doubled by a pure tone at the octave keeps both lines"},
        {19, 1.0, 1.2, 1.2, 12, "a bass line doubled at the twelfth keeps both lines"},
        {19, 1.0, 0.7, 0.7, 12, "a bright bass line doubled at the twelfth keeps both lines"},
    };
    for (const auto& doubling : doublings) {
        std::vector<Voice> parts;
        auto at = 0.1;
        for (const auto key : line) {
            parts.push_back({key, 1, at, at + length, doubling.bassSlope});
            parts.push_back({key + doubling.interval, doubling.amplitude, at, at + length, doubling.upperSlope,
                             doubling.upperHarmonics});
            at += step;
        }
        const auto grid = analyzeSpectrogram(voices(parts, rate, at + 0.2), rate, nullptr, StreamAnalysis::Detailed);
        at = 0.1;
        for (const auto key : line) {
            // Every row of both notes is drawn, from just after they start to just before they stop.
            bool drawn = true;
            for (auto row = rowAt(grid, at + 0.04); row <= rowAt(grid, at + length - 0.06); ++row) {
                for (const auto voice : {key, key + doubling.interval})
                    drawn &= audioroll::pitchedDrawn(grid, row, voice - audioroll::spectrumFirstKey);
            }
            const auto middle = rowAt(grid, at + length / 2);
            drawn &= grid.levelAt(middle, key) >= 150 && grid.levelAt(middle, key + doubling.interval) >= 150;
            if (!drawn) std::cerr << "  bass " << key << " + " << key + doubling.interval << '\n';
            ok &= check(drawn, doubling.what);
            at += step;
        }
    }
    // And the other side: a lone bass note with a clear fundamental is one bar, not a chord of its own overtones.
    for (const auto slope : {0.7, 1.2, 2.0}) {
        std::vector<Voice> parts;
        auto at = 0.1;
        for (const auto key : line) {
            parts.push_back({key, 1, at, at + length, slope});
            at += step;
        }
        const auto grid = analyzeSpectrogram(voices(parts, rate, at + 0.2), rate, nullptr, StreamAnalysis::Detailed);
        at = 0.1;
        for (const auto key : line) {
            const auto middle = rowAt(grid, at + length / 2);
            ok &= check(grid.levelAt(middle, key) >= 150, "a lone bass note is drawn");
            for (const auto overtone : {key + 12, key + 19, key + 24})
                ok &= check(!audioroll::pitchedDrawn(grid, middle, overtone - audioroll::spectrumFirstKey),
                            "a lone bass note draws none of its overtones");
            at += step;
        }
    }
    return ok;
}

// Note tracking on exact levels: a fit that flickers for a row or two inside a held note is bridged at the note's own
// level, not at the tracking floor, which the roll draws as a faint notch followed by what looks like a new attack.
bool trackedDips() {
    using audioroll::spectrumKeys;
    bool ok = true;
    constexpr int key = 60;
    const auto track = [&](const std::vector<std::uint8_t>& levels, const std::vector<std::uint8_t>& support = {}) {
        Spectrogram grid;
        grid.rows = levels.size();
        grid.level.assign(grid.rows * spectrumKeys, 0);
        std::vector<std::uint8_t> evidence(grid.level.size());
        constexpr auto cell = std::size_t(key - audioroll::spectrumFirstKey);
        for (std::size_t row = 0; row < grid.rows; ++row) {
            grid.level[row * spectrumKeys + cell] = levels[row];
            if (!support.empty()) evidence[row * spectrumKeys + cell] = support[row];
        }
        audioroll::detail::trackNotes(grid, evidence);
        std::vector<std::uint8_t> out;
        for (std::size_t row = 0; row < grid.rows; ++row) out.push_back(grid.levelAt(row, key));
        return out;
    };
    {
        std::vector<std::uint8_t> levels(20, 200);
        levels[8] = levels[9] = 90;
        ok &= check(track(levels) == std::vector<std::uint8_t>(20, 200), "a two-row dip in a held note is bridged at its level");
    }
    {
        std::vector<std::uint8_t> levels(20, 180);
        for (std::size_t row = 10; row < 20; ++row) levels[row] = 220;
        levels[9] = 0;
        const auto out = track(levels);
        ok &= check(out[9] == 180 && out[8] == 180 && out[10] == 220, "a bridged dip takes the quieter side");
    }
    {
        std::vector<std::uint8_t> levels(20, 200);
        levels[8] = levels[9] = levels[10] = 0;
        const auto out = track(levels);
        ok &= check(out[8] == 0 && out[9] == 0 && out[10] == 0 && out[7] == 200 && out[11] == 200,
                    "a three-row gap still separates two notes");
    }
    {
        const std::vector<std::uint8_t> levels{105, 105, 110, 140, 170, 180, 145, 130, 115, 110, 105, 105};
        auto support = std::vector<std::uint8_t>(levels.size(), 144);
        support.front() = support.back() = 0;
        const auto out = track(levels, support);
        ok &= check(out == std::vector<std::uint8_t>{0, 125, 125, 140, 170, 180, 145, 130, 125, 125, 125, 0},
                    "a verified quiet attack and release remain visible on an accepted note");
    }
    {
        const std::vector<std::uint8_t> levels{110, 115, 120, 120, 115, 115, 110, 105};
        ok &= check(track(levels, std::vector<std::uint8_t>(levels.size(), 192)) ==
                    std::vector<std::uint8_t>(levels.size(), 125), "a consistently verified quiet note lights the roll");
        ok &= check(track(levels, std::vector<std::uint8_t>(levels.size(), 96)) ==
                    std::vector<std::uint8_t>(levels.size(), 0), "a quiet fit with weaker evidence stays hidden");
    }
    {
        // A two-row dip that ends on a quiet verified row: that row is raised like the rest, not left as a notch.
        const std::vector<std::uint8_t> levels{0, 200, 200, 200, 200, 200, 0, 0, 110, 200, 200, 200, 200, 200, 0};
        const auto out = track(levels, std::vector<std::uint8_t>(levels.size(), 255));
        ok &= check(out[6] == 125 && out[7] == 125 && out[8] == 125, "a quiet verified row after a bridged dip is not a notch");
    }
    // A note held through a long dip (tremolo, a quiet passage): clearly pitched throughout, it stays one bar.
    const auto heldNote = [](std::uint8_t dip, std::uint8_t back) {
        std::vector<std::uint8_t> levels(40, 0);
        for (std::size_t row = 1; row < 11; ++row) levels[row] = 150;
        for (std::size_t row = 11; row < 26; ++row) levels[row] = dip;
        for (std::size_t row = 26; row < 39; ++row) levels[row] = back;
        return levels;
    };
    {
        const auto levels = heldNote(95, 150);
        const auto out = track(levels, std::vector<std::uint8_t>(levels.size(), 255));
        ok &= check(std::all_of(out.begin() + 11, out.begin() + 26, [](auto v) { return v == 150; }),
                    "a clearly heard note held through a long dip stays one bar");
        const auto unclear = track(levels, std::vector<std::uint8_t>(levels.size(), 144));
        ok &= check(std::all_of(unclear.begin() + 11, unclear.begin() + 26, [](auto v) { return v == 0; }),
                    "a long dip without clear pitch still separates two bars");
    }
    {
        const auto levels = heldNote(90, 200);
        const auto out = track(levels, std::vector<std::uint8_t>(levels.size(), 255));
        ok &= check(out[11] == 0 && out[25] == 0 && out[26] == 200, "a key struck again after a long dip is two bars");
    }
    {
        // The same dip, but a note an octave below is much louder there: its overtone may be all that is left.
        const auto levels = heldNote(95, 150);
        Spectrogram grid;
        grid.rows = levels.size();
        grid.level.assign(grid.rows * spectrumKeys, 0);
        std::vector<std::uint8_t> evidence(grid.level.size(), 255);
        for (std::size_t row = 0; row < grid.rows; ++row) {
            grid.level[row * spectrumKeys + std::size_t(key - audioroll::spectrumFirstKey)] = levels[row];
            grid.level[row * spectrumKeys + std::size_t(key - 12 - audioroll::spectrumFirstKey)] = 200;
        }
        audioroll::detail::trackNotes(grid, evidence);
        ok &= check(grid.levelAt(18, key) == 0, "a dip under a much louder octave below is not bridged");
    }
    return ok;
}

// Hints from a `.roll` sidecar, on exact levels: each does what it says, only on its keys and in its time span.
bool hintedTracking() {
    using audioroll::RollHint;
    using audioroll::RollHintKind;
    using audioroll::RollHints;
    using audioroll::spectrumKeys;
    bool ok = true;
    constexpr int key = 60;
    constexpr std::size_t rows = 60;
    // `levels` at key 60, `below` at key 48, pitch evidence clear everywhere.
    const auto track = [&](const std::vector<std::uint8_t>& levels, const std::vector<RollHint>& rules,
                           std::uint8_t below = 0) {
        Spectrogram grid;
        grid.rows = rows;
        grid.level.assign(rows * spectrumKeys, 0);
        std::vector<std::uint8_t> evidence(grid.level.size(), 255);
        for (std::size_t row = 0; row < rows; ++row) {
            grid.level[row * spectrumKeys + std::size_t(key - audioroll::spectrumFirstKey)] = levels[row];
            grid.level[row * spectrumKeys + std::size_t(key - 12 - audioroll::spectrumFirstKey)] = below;
        }
        const RollHints hints{rules};
        audioroll::detail::trackNotes(grid, evidence, nullptr, &hints);
        std::vector<std::uint8_t> out;
        for (std::size_t row = 0; row < rows; ++row) out.push_back(grid.levelAt(row, key));
        return out;
    };
    const auto drawn = [](const std::vector<std::uint8_t>& out, std::size_t from, std::size_t to) {
        return std::all_of(out.begin() + std::ptrdiff_t(from), out.begin() + std::ptrdiff_t(to), [](auto v) { return v >= 125; });
    };
    const auto dark = [](const std::vector<std::uint8_t>& out, std::size_t from, std::size_t to) {
        return std::all_of(out.begin() + std::ptrdiff_t(from), out.begin() + std::ptrdiff_t(to), [](auto v) { return v == 0; });
    };
    std::vector<std::uint8_t> quietNote(rows, 0);
    for (std::size_t row = 10; row < 41; ++row) quietNote[row] = 70;
    ok &= check(dark(track(quietNote, {}), 0, rows), "a quiet note under the level floor is hidden without hints");
    ok &= check(drawn(track(quietNote, {{RollHintKind::Real, {key}, 0, 1}}), 10, 41),
                "`real` draws a quiet note that is clearly heard");
    ok &= check(drawn(track(quietNote, {{RollHintKind::Quiet, {}, 0, 1}}), 10, 41),
                "`quiet` draws it too, on every key");
    ok &= check(dark(track(quietNote, {{RollHintKind::Quiet, {}, 0, 1}}, 200), 0, rows),
                "`quiet` still leaves out what a much louder note an octave below explains");
    ok &= check(drawn(track(quietNote, {{RollHintKind::Real, {key}, 0, 1}}, 200), 10, 41),
                "`real` overrides that: the hint says it is the note");
    ok &= check(dark(track(quietNote, {{RollHintKind::Real, {key + 1}, 0, 1}, {RollHintKind::Real, {key}, 0.5, 1}}),
                     0, rows),
                "a hint does nothing outside its keys and time span");
    {
        const auto out = track(quietNote, {{RollHintKind::Real, {key}, 0.2, 1}});
        ok &= check(dark(out, 0, 20) && drawn(out, 20, 41), "a hint's span starts where it says");
    }
    std::vector<std::uint8_t> ringing(rows, 0);
    for (std::size_t row = 10; row < 21; ++row) ringing[row] = 200;
    for (std::size_t row = 21; row < 41; ++row) ringing[row] = 30;
    ok &= check(dark(track(ringing, {}), 21, rows), "a note's quiet ring is not drawn without hints");
    {
        const auto out = track(ringing, {{RollHintKind::Sustain, {key}, 0, 1}});
        ok &= check(drawn(out, 10, 41) && dark(out, 41, rows), "`sustain` runs a bar on while its pitch is heard");
    }
    std::vector<std::uint8_t> loud(rows, 0);
    for (std::size_t row = 10; row < 41; ++row) loud[row] = 200;
    {
        const auto out = track(loud, {{RollHintKind::Ghost, {key}, 0.2, 0.3}});
        ok &= check(drawn(out, 10, 20) && dark(out, 20, 31) && drawn(out, 31, 41), "`ghost` hides a key in its span");
    }
    return ok;
}

// Tracking a detailed analysis again under hints gives what analysing with them would, and with none, the original.
bool retracking() {
    using audioroll::RollHintKind;
    constexpr unsigned rate = 32000;
    const auto pcm = voices({{57, 1, 0.1, 1.0}, {64, 0.6, 0.3, 1.2}}, rate, 1.4);
    const audioroll::RollHints hints{{{RollHintKind::Ghost, {64}, 0.5, 0.8}}};
    const auto plain = audioroll::analyzeSpectrogram(pcm, rate, nullptr, audioroll::StreamAnalysis::Detailed);
    const auto hinted = audioroll::analyzeSpectrogram(pcm, rate, nullptr, audioroll::StreamAnalysis::Detailed,
                                                      std::nullopt, &hints);
    bool ok = check(!plain.fitted.empty() && plain.evidence.size() == plain.fitted.size(),
                    "a detailed analysis keeps its fitted levels");
    ok &= check(hinted.levelAt(rowAt(hinted, 0.65), 64) == 0 && plain.levelAt(rowAt(plain, 0.65), 64) >= 125,
                "a hint shapes the analysis");
    const auto again = audioroll::retrackSpectrogram(plain, hints);
    ok &= check(again.level == hinted.level && again.firstKey == hinted.firstKey && again.lastKey == hinted.lastKey,
                "tracking again under hints matches analysing with them");
    ok &= check(audioroll::retrackSpectrogram(hinted, {}).level == plain.level, "and with none, the plain analysis");
    const auto fast = audioroll::analyzeSpectrogram(pcm, rate, nullptr, audioroll::StreamAnalysis::Fast);
    ok &= check(fast.fitted.empty() && audioroll::retrackSpectrogram(fast, hints).level == fast.level,
                "fast mode keeps nothing to track and ignores hints");
    return ok;
}

// A quiet synth with a deep tremolo, well below the loud end of the stream (set by a loud passage elsewhere), is one
// held note: the roll draws it as one bar from attack to release, without the gaps where each trough fell below the
// tracker's level floor.
bool heldTremolo() {
    constexpr unsigned rate = 48000;
    constexpr int key = 64;
    constexpr double from = 0.5, to = 4.5;
    std::vector<double> mix(std::size_t(6.0 * rate), 0);
    for (std::size_t frame = 0; frame < mix.size(); ++frame) {
        const auto time = double(frame) / rate;
        double sample = 0;
        if (time >= from && time < to) {
            const auto envelope = std::min({1.0, (time - from) / 0.02, (to - time) / 0.04});
            // 5 Hz tremolo from full level down to about -16 dB.
            const auto tremolo = 0.58 + 0.42 * std::cos(2 * 3.14159265358979 * 5 * (time - from));
            for (int harmonic = 1; harmonic <= 6; ++harmonic)
                sample += std::sin(2 * 3.14159265358979 * pitch(key) * harmonic * time) / std::pow(harmonic, 1.2);
            sample *= 800 * envelope * tremolo;
        }
        // The loud end of the stream: a chord, each note 20 dB above the synth's fundamental at its loudest.
        if (time >= 5.0 && time < 5.8) {
            for (const auto chord : {48, 52, 55})
                sample += 8000 * std::min({1.0, (time - 5.0) / 0.02, (5.8 - time) / 0.04}) *
                          std::sin(2 * 3.14159265358979 * pitch(chord) * time);
        }
        mix[frame] = sample;
    }
    std::vector<std::int16_t> pcm(mix.size() * 2);
    for (std::size_t frame = 0; frame < mix.size(); ++frame)
        pcm[2 * frame] = pcm[2 * frame + 1] = std::int16_t(std::lround(std::clamp(mix[frame], -32768.0, 32767.0)));
    const auto grid = audioroll::analyzeSpectrogram(pcm, rate, nullptr, audioroll::StreamAnalysis::Detailed);
    std::size_t missing = 0;
    for (auto row = rowAt(grid, from + 0.15); row <= rowAt(grid, to - 0.15); ++row)
        missing += !audioroll::pitchedDrawn(grid, row, key - audioroll::spectrumFirstKey);
    if (missing) std::cerr << "  tremolo synth: " << missing << " rows missing from its bar\n";
    bool ok = check(missing == 0, "a quiet synth with tremolo is drawn as one unbroken bar");
    ok &= check(!audioroll::pitchedDrawn(grid, rowAt(grid, from - 0.1), key - audioroll::spectrumFirstKey) &&
                    !audioroll::pitchedDrawn(grid, rowAt(grid, to + 0.2), key - audioroll::spectrumFirstKey),
                "the tremolo synth's bar does not extend into the silence around it");
    for (const auto ghost : {key + 12, key + 19})
        ok &= check(!audioroll::pitchedDrawn(grid, rowAt(grid, 2.5), ghost - audioroll::spectrumFirstKey),
                    "the tremolo synth's overtones are not drawn as notes");
    return ok;
}

bool quietSynth() {
    constexpr int key = 88;
    constexpr unsigned rate = 48000;
    const auto pcm = voices({{55, 1, 0.1, 1.2, 1.2, 1}, {key, 0.11, 0.35, 0.9, 1.2, 1}}, rate, 1.3);
    const auto grid = audioroll::analyzeSpectrogram(pcm, rate, nullptr, audioroll::StreamAnalysis::Detailed);
    const auto drawn = [&](double seconds) {
        return audioroll::pitchedDrawn(grid, rowAt(grid, seconds), key - audioroll::spectrumFirstKey);
    };
    bool ok = check(grid.lastKey >= key, "a quiet synth in its own octave is included in the keyboard");
    ok &= check(drawn(0.4) && drawn(0.6) && drawn(0.84), "a quiet synth stays visible under louder accompaniment");
    ok &= check(!drawn(0.25) && !drawn(0.97), "the quiet synth does not extend into surrounding silence at its pitch");
    return ok;
}

// A stream that loops to its end goes on at its loop start, so a note held across the seam must not fade out in the
// last rows, the way it does when the analysis hears silence past the end. Loops in games are seamless, so the tone
// here repeats exactly over the loop.
bool loopSeam() {
    using audioroll::analyzeSpectrogram;
    using audioroll::StreamAnalysis;
    bool ok = true;
    const unsigned rate = 32000;
    const std::uint32_t loopStart = rate / 2, frames = rate * 2;
    for (const auto key : {36, 60}) {
        // A whole number of cycles over the 1.5 s loop, within a few cents of the key.
        const auto hz = std::round(pitch(key) * 1.5) / 1.5;
        std::vector<std::int16_t> pcm(std::size_t(frames) * 2, 0);
        for (std::size_t frame = std::size_t(0.3 * rate); frame < frames; ++frame) {
            const auto time = double(frame) / rate;
            double wave = 0;
            for (int harmonic = 1; harmonic <= 6; ++harmonic) wave += std::sin(2 * 3.14159265358979 * hz * harmonic * time) / harmonic;
            const auto value = std::int16_t(std::lround(8000 * std::min(1.0, (time - 0.3) / 0.03) * wave));
            pcm[2 * frame] = pcm[2 * frame + 1] = value;
        }
        const auto plain = analyzeSpectrogram(pcm, rate, nullptr, StreamAnalysis::Detailed);
        const auto looped = analyzeSpectrogram(pcm, rate, nullptr, StreamAnalysis::Detailed, audioroll::SampleLoop{loopStart, frames});
        const auto last = looped.rows - 1;
        ok &= check(looped.levelAt(last, key) >= 250 && looped.levelAt(last, key) >= looped.levelAt(rowAt(looped, 1.0), key) - 2,
                    "a note held across a loop seam keeps its level to the end");
        ok &= check(plain.levelAt(last, key) < looped.levelAt(last, key), "without the loop, the end hears silence");
        // Levels are scaled to the whole stream, which the new end rows take part in, so allow that a step or two.
        for (const auto time : {0.4, 1.0, 1.5})
            ok &= check(std::abs(int(plain.levelAt(rowAt(plain, time), key)) - int(looped.levelAt(rowAt(looped, time), key))) <= 3,
                        "the loop leaves the note alone away from the seam");
        // A loop that ends before the audio does is not where playback wraps from the end of it.
        const auto early = analyzeSpectrogram(pcm, rate, nullptr, StreamAnalysis::Detailed, audioroll::SampleLoop{loopStart, frames - 100});
        ok &= check(early.level == plain.level && early.percussion == plain.percussion,
                    "a loop that ends before the audio leaves the analysis unchanged");
    }
    return ok;
}

bool percussionActivity() {
    using audioroll::analyzeSpectrogram;
    using audioroll::StreamAnalysis;
    bool ok = true;
    auto pcm = render({{69, 1, 1, 0.1, 1.4}}, 32000, 1.6);
    std::mt19937 random(57);
    std::uniform_int_distribution<int> noise(-6000, 6000);
    for (std::size_t frame = 16000; frame < 17600; ++frame) {
        const auto envelope = 1 - double(frame - 16000) / 1600;
        for (int channel = 0; channel < 2; ++channel)
            pcm[frame * 2 + channel] += std::int16_t(noise(random) * envelope);
    }
    for (const auto mode : {StreamAnalysis::Fast, StreamAnalysis::Detailed}) {
        const auto grid = analyzeSpectrogram(pcm, 32000, nullptr, mode);
        ok &= check(grid.percussion.size() == grid.rows * audioroll::percussionBands, "percussion has three bands per row in both modes");
        int impact = 0, background = 0, after = 0;
        for (std::size_t row = 0; row < grid.rows; ++row) {
            const auto time = row * grid.hop;
            for (int band = 1; band < 3; ++band) {
                const auto value = int(grid.percussionAt(row, band));
                if (time >= 0.46 && time <= 0.58) impact = std::max(impact, value);
                if (time >= 0.2 && time <= 0.35) background = std::max(background, value);
                if (time >= 0.85 && time <= 1.1) after = std::max(after, value);
            }
        }
        ok &= check(impact > 120, "a broadband impact remains visible over a held musical note");
        ok &= check(background < 60 && after < 60, "a held pure tone does not keep triggering percussion lanes");
        const auto silent = analyzeSpectrogram(std::vector<std::int16_t>(16000, 0), 32000, nullptr, mode);
        ok &= check(std::all_of(silent.percussion.begin(), silent.percussion.end(), [](auto v) { return v == 0; }),
                    "percussion is silent for silent audio");
    }
    {
        // Two differently filtered noise impacts in the same mid-frequency band: one dull, one bright.
        // Their display keys should follow timbre, not row number, random choice, or the analysis mode.
        std::vector<std::int16_t> impacts(32000 * 2 * 14 / 10, 0);
        std::mt19937 generator(81);
        std::uniform_real_distribution<double> white(-1, 1);
        for (int hit = 0; hit < 2; ++hit) {
            double state[2]{};
            const auto from = std::size_t(hit == 0 ? 9600 : 28800);
            const auto coefficient = std::exp(-2 * 3.14159265358979 * (hit == 0 ? 600 : 1400) / 32000);
            for (std::size_t i = 0; i < 2880; ++i) {
                const auto envelope = std::min({1.0, double(i) / 96, double(2880 - i) / 96});
                for (int channel = 0; channel < 2; ++channel) {
                    const auto sample = white(generator);
                    state[channel] = coefficient * state[channel] + (1 - coefficient) * sample;
                    const auto value = hit == 0 ? state[channel] * 18000 : (sample - state[channel]) * 6000;
                    impacts[(from + i) * 2 + channel] = std::int16_t(std::lround(value * envelope));
                }
            }
        }
        const auto fast = analyzeSpectrogram(impacts, 32000, nullptr, StreamAnalysis::Fast);
        const auto detailed = analyzeSpectrogram(impacts, 32000, nullptr, StreamAnalysis::Detailed);
        ok &= check(fast.percussionKey == detailed.percussionKey, "percussion movement is deterministic and independent of pitch-analysis mode");
        int hitKeys[2]{};
        for (int hit = 0; hit < 2; ++hit) {
            int peak = -1;
            const auto begin = rowAt(fast, hit == 0 ? 0.25 : 0.85);
            const auto end = rowAt(fast, hit == 0 ? 0.5 : 1.1);
            for (auto row = begin; row <= end; ++row) {
                if (fast.percussionAt(row, 1) > peak) {
                    peak = fast.percussionAt(row, 1);
                    hitKeys[hit] = fast.percussionKeyAt(row, 1);
                }
            }
            ok &= check(peak > 100, "both differently colored impacts are visible");
            for (auto row = rowAt(fast, hit == 0 ? 0.4 : 1.0); row <= end; ++row) {
                if (fast.percussionAt(row, 1) > 40)
                    ok &= check(fast.percussionKeyAt(row, 1) == hitKeys[hit], "an impact retains its key through its release");
            }
        }
        if (hitKeys[1] - hitKeys[0] < 3) std::cerr << "impact keys: " << hitKeys[0] << ',' << hitKeys[1] << '\n';
        ok &= check(hitKeys[1] - hitKeys[0] >= 3, "a brighter impact moves to a higher display key in the same band");
        for (std::size_t row = 0; row < fast.rows; ++row) {
            for (int band = 0; band < 3; ++band) {
                const auto key = fast.percussionKeyAt(row, band);
                ok &= check(key >= 36 + band * 24 && key <= 59 + band * 24, "moving percussion remains inside its display register");
            }
        }
    }
    return ok;
}

}

// The hidden Markov tracker (prototype), reached as the studio reaches it: a detailed analysis re-tracked in place. It
// must keep what the rules tracker's safety tests protect, except a bright bass doubled at its twelfth (see below).
bool hmmTracker() {
    using audioroll::analyzeSpectrogram;
    using audioroll::NoteTracker;
    using audioroll::RollHint;
    using audioroll::RollHintKind;
    using audioroll::RollHints;
    using audioroll::StreamAnalysis;
    bool ok = true;
    const auto hmm = [](const std::vector<std::int16_t>& pcm, unsigned rate, const RollHints& hints = {}) {
        const auto rules = analyzeSpectrogram(pcm, rate, nullptr, StreamAnalysis::Detailed);
        return audioroll::retrackSpectrogram(rules, hints, nullptr, NoteTracker::Hmm);
    };
    {
        // Re-tracking and tracking during the analysis agree.
        const auto pcm = instruments({{48, 1, 1, 0.1, 0.9}, {60, 0.7, 0.7, 0.3, 1.2}}, 32000, 1.4);
        const auto direct = analyzeSpectrogram(pcm, 32000, nullptr, StreamAnalysis::Detailed, std::nullopt, nullptr,
                                               NoteTracker::Hmm);
        ok &= check(direct.level == hmm(pcm, 32000).level, "hmm: re-tracking matches tracking during analysis");
    }
    for (const auto rate : {32000u, 48000u}) {
        const auto notes = hmm(instruments({{60, 1, 1, 0.2, 1.0}}, rate, 1.2), rate);
        const auto row = rowAt(notes, 0.6);
        ok &= check(notes.levelAt(row, 60) > 180, "hmm: a harmonic instrument keeps its fundamental");
        std::size_t others = 0;
        for (int key = 24; key <= 107; ++key) others += key != 60 && notes.levelAt(row, key) > 0;
        ok &= check(others == 0, "hmm: partials become one note, not a chord");
        ok &= check(notes.levelAt(rowAt(notes, 0.1), 60) == 0 && notes.levelAt(rowAt(notes, 1.1), 60) == 0,
                    "hmm: a note neither precedes its attack nor outlasts it into silence");
    }
    {
        const auto silent = hmm(std::vector<std::int16_t>(32000, 0), 32000);
        ok &= check(std::all_of(silent.level.begin(), silent.level.end(), [](auto v) { return v == 0; }),
                    "hmm: silence stays black");
    }
    {
        // As in detailedNotes: the bass hard left, accompaniment sharing its third harmonic hard right.
        const auto notes = hmm(instruments({{36, 0.8, 0, 0.25, 0.42}, {38, 0.8, 0, 0.54, 0.67}, {36, 0.8, 0, 0.77, 0.94},
                                            {55, 0, 0.7, 0.05, 1.1}, {60, 0, 0.7, 0.05, 1.1}}, 32000, 1.2), 32000);
        const auto level = [&](double time, int key) { return notes.levelAt(rowAt(notes, time), key); };
        ok &= check(level(0.21, 36) == 0 && level(0.49, 36) == 0 && level(1.00, 36) == 0,
                    "hmm: panned bass is not extended by accompaniment in the other channel");
        ok &= check(level(0.31, 36) >= 165 && level(0.60, 38) >= 165 && level(0.83, 36) >= 165,
                    "hmm: panned bass keeps all three notes");
        ok &= check(level(0.49, 55) >= 165 && level(1.00, 55) >= 165, "hmm: panned accompaniment stays audible");
    }
    {
        // As in detailedNotes: a 30 ms sparkle at C7 over accompaniment.
        auto pcm = render({{48, 1, 1, 0.1, 1.5}, {78, 0.15, 0.15, 0.3, 1.2}}, 32000, 1.7);
        for (std::size_t frame = 25600; frame < 26560; ++frame) {
            const auto local = double(frame - 25600) / 32000;
            const auto envelope = std::min({1.0, local / 0.003, (0.03 - local) / 0.003});
            const auto wave = envelope * std::sin(2 * 3.14159265358979 * pitch(96) * double(frame) / 32000);
            for (int channel = 0; channel < 2; ++channel) pcm[frame * 2 + channel] += std::int16_t(std::lround(wave * 9000));
        }
        const auto notes = hmm(pcm, 32000);
        ok &= check(notes.levelAt(rowAt(notes, 0.6), 78) >= 135, "hmm: quiet but clear accompaniment survives");
        ok &= check(notes.levelAt(rowAt(notes, 0.81), 96) >= 150, "hmm: a brief pitched sparkle survives");
        ok &= check(notes.levelAt(rowAt(notes, 0.65), 96) == 0 && notes.levelAt(rowAt(notes, 0.95), 96) == 0,
                    "hmm: the sparkle is not extended through the music around it");
    }
    {
        // As in quietSynth: a synth about 19 dB under its accompaniment, in its own octave.
        const auto notes = hmm(voices({{55, 1, 0.1, 1.2, 1.2, 1}, {88, 0.11, 0.35, 0.9, 1.2, 1}}, 48000, 1.3), 48000);
        const auto drawn = [&](double seconds) { return audioroll::pitchedDrawn(notes, rowAt(notes, seconds), 88 - 24); };
        ok &= check(drawn(0.4) && drawn(0.6) && drawn(0.84), "hmm: a quiet synth stays visible under accompaniment");
    }
    {
        // As in bassDoublings, F1 to E2. Left out on purpose: a bright bass doubled at the twelfth. After fitting, its
        // twelfth is as much quieter than the bass as a bright bass's own third harmonic left over by the fit, the
        // most common false note on the scoring corpus; this tracker gives such a twelfth up.
        const int line[] = {29, 31, 33, 36, 38, 40};
        struct Doubling {
            int interval;
            double amplitude, bassSlope, upperSlope;
            int upperHarmonics;
            const char* what;
        };
        const Doubling doublings[] = {
            {12, 1.0, 1.2, 1.2, 12, "hmm: a bass line doubled at the octave keeps both lines"},
            {12, 0.5, 1.2, 1.2, 12, "hmm: a bass line doubled 6 dB quieter at the octave keeps both lines"},
            {12, 0.5, 0.7, 0.7, 12, "hmm: a bright bass line doubled at the octave keeps both lines"},
            {12, 0.5, 2.0, 2.0, 12, "hmm: a mellow bass line doubled at the octave keeps both lines"},
            {12, 0.6, 1.0, 0, 1, "hmm: a bass line doubled by a pure tone at the octave keeps both lines"},
            {19, 1.0, 1.2, 1.2, 12, "hmm: a bass line doubled at the twelfth keeps both lines"},
        };
        for (const auto& doubling : doublings) {
            std::vector<Voice> parts;
            auto at = 0.1;
            for (const auto key : line) {
                parts.push_back({key, 1, at, at + 0.4, doubling.bassSlope});
                parts.push_back({key + doubling.interval, doubling.amplitude, at, at + 0.4, doubling.upperSlope,
                                 doubling.upperHarmonics});
                at += 0.45;
            }
            const auto grid = hmm(voices(parts, 32000, at + 0.2), 32000);
            at = 0.1;
            for (const auto key : line) {
                bool drawn = true;
                for (auto row = rowAt(grid, at + 0.04); row <= rowAt(grid, at + 0.34); ++row)
                    for (const auto voice : {key, key + doubling.interval})
                        drawn &= audioroll::pitchedDrawn(grid, row, voice - audioroll::spectrumFirstKey);
                if (!drawn) std::cerr << "  hmm bass " << key << " + " << key + doubling.interval << '\n';
                ok &= check(drawn, doubling.what);
                at += 0.45;
            }
        }
    }
    {
        // Hints still apply: a ghost hint clears its key, the rest of the roll is unchanged.
        const auto pcm = instruments({{48, 1, 1, 0.1, 0.9}, {60, 0.7, 0.7, 0.1, 0.9}}, 32000, 1.1);
        const auto plain = hmm(pcm, 32000);
        const auto ghosted = hmm(pcm, 32000, RollHints{{RollHint{RollHintKind::Ghost, {60}, 0, 1e300, 1}}});
        ok &= check(plain.levelAt(rowAt(plain, 0.5), 60) > 0 && ghosted.levelAt(rowAt(ghosted, 0.5), 60) == 0,
                    "hmm: a ghost hint clears its key");
        ok &= check(plain.levelAt(rowAt(plain, 0.5), 48) == ghosted.levelAt(rowAt(ghosted, 0.5), 48),
                    "hmm: a ghost hint leaves other keys alone");
    }
    return ok;
}

int main() {
    bool ok = true;
    ok &= hmmTracker();
    ok &= singleNotes(32000);
    ok &= singleNotes(44100);
    ok &= singleNotes(48000);
    ok &= detailedNotes();
    ok &= bassDoublings();
    ok &= trackedDips();
    ok &= heldTremolo();
    ok &= hintedTracking();
    ok &= retracking();
    ok &= quietSynth();
    ok &= loopSeam();
    ok &= percussionActivity();

    // A chord: three keys bright, the keys between them dark. Left tone, right tone and a centred one.
    {
        const unsigned rate = 32000;
        const auto grid = audioroll::analyzeSpectrogram(
            render({{60, 1, 0, 0.1, 1.5}, {64, 0, 1, 0.1, 1.5}, {67, 0.7, 0.7, 0.1, 1.5}}, rate, 1.6), rate);
        const auto row = rowAt(grid, 0.8);
        ok &= check(grid.levelAt(row, 60) > 180 && grid.levelAt(row, 64) > 180 && grid.levelAt(row, 67) > 180,
                    "chord keys are lit");
        ok &= check(grid.levelAt(row, 62) < 80 && grid.levelAt(row, 66) < 80, "keys between the chord are dark");
        ok &= check(grid.balanceAt(row, 60) < 40, "a left tone reads left");
        ok &= check(grid.balanceAt(row, 64) > 215, "a right tone reads right");
        ok &= check(std::abs(int(grid.balanceAt(row, 67)) - 128) < 12, "a centred tone reads centred");
        ok &= check(grid.firstKey == 36 && grid.lastKey == 71, "the range around a lone octave is three octaves");
        ok &= check(grid.levelAt(rowAt(grid, 0.03), 60) < 30, "nothing before the chord starts");
        ok &= check(grid.levelAt(rowAt(grid, 1.58), 60) < 30, "nothing after it stops");
    }

    // Semitone neighbours stay apart, even in the bass where a window barely holds them.
    {
        const unsigned rate = 32000;
        const auto grid = audioroll::analyzeSpectrogram(render({{48, 1, 1, 0.1, 1.5}, {50, 1, 1, 0.1, 1.5}}, rate, 1.6), rate);
        const auto row = rowAt(grid, 0.9);
        ok &= check(grid.levelAt(row, 48) > 180 && grid.levelAt(row, 50) > 180 && grid.levelAt(row, 49) < grid.levelAt(row, 48),
                    "bass tones a tone apart are two keys");
    }

    // A brief thump in the bottom octave under a tune two octaves up does not earn that octave a place on the roll.
    {
        const unsigned rate = 32000;
        const auto grid = audioroll::analyzeSpectrogram(
            render({{60, 1, 1, 0.1, 3.0}, {76, 1, 1, 0.1, 3.0}, {28, 1, 1, 1.0, 1.08}}, rate, 3.1), rate);
        ok &= check(grid.firstKey >= 36, "an octave that barely sounds is trimmed");
        ok &= check(grid.firstKey <= 60 && grid.lastKey >= 76, "the octaves holding the tune are kept");
    }

    // Notes land on time: a window looks either side of its row, but a tone must not light up before it starts or
    // linger after it stops, in the bass any more than the treble.
    {
        const unsigned rate = 32000;
        const auto grid = audioroll::analyzeSpectrogram(
            render({{48, 1, 1, 0.5, 1.5}, {72, 1, 1, 0.5, 1.5}, {96, 1, 1, 0.5, 1.5}}, rate, 2.0), rate);
        for (const auto key : {48, 72, 96}) {
            ok &= check(grid.levelAt(rowAt(grid, 0.48), key) < 30, "nothing 20 ms before a note starts");
            ok &= check(grid.levelAt(rowAt(grid, 1.52), key) < 30, "nothing 20 ms after a note stops");
            ok &= check(grid.levelAt(rowAt(grid, 0.56), key) > 150, "a note is bright right after it starts");
        }
    }

    // Silence and degenerate input.
    {
        const auto silent = audioroll::analyzeSpectrogram(std::vector<std::int16_t>(32000 * 2, 0), 32000);
        ok &= check(silent.rows > 0 && std::all_of(silent.level.begin(), silent.level.end(), [](auto v) { return v == 0; }),
                    "silence is black");
        ok &= check(audioroll::analyzeSpectrogram({}, 32000).empty(), "no audio, no rows");
        std::atomic<bool> cancel{true};
        ok &= check(audioroll::analyzeSpectrogram(std::vector<std::int16_t>(32000 * 4, 1000), 32000, &cancel).empty(),
                    "a cancelled analysis hands back nothing");
        // A frame count that is not a multiple of anything, and a stream shorter than one window.
        const auto shorty = audioroll::analyzeSpectrogram(render({{69, 1, 1, 0, 0.05}}, 32000, 0.05), 32000);
        ok &= check(shorty.rows == 1600 / 320 + 1, "a very short stream still gets rows");
    }

    std::cout << (ok ? "spectrogram ok\n" : "spectrogram FAILED\n");
    return ok ? 0 : 1;
}
