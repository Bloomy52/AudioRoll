#include "ffmpeg_audio.hpp"
#include "jobs.hpp"
#include "library.hpp"
#include "midi.hpp"
#include "path_util.hpp"
#include "wav.hpp"

#include <QCoreApplication>
#include <QTemporaryDir>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

namespace fs = std::filesystem;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

void writeBytes(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    bool ok = true;

    // 1. Streaming WAV parser handles 0xFFFFFFFF placeholder chunk lengths from `ffmpeg -f wav pipe:1`.
    {
        auto wav = audioroll::encodePcmWav(44100, 2, {100, -100, 200, -200, 300, -300}, std::nullopt);
        wav[4] = wav[5] = wav[6] = wav[7] = 0xFF;
        // Find "data" chunk and overwrite its size with 0xFFFFFFFF.
        for (std::size_t i = 12; i + 8 <= wav.size(); ++i) {
            if (wav[i] == 'd' && wav[i + 1] == 'a' && wav[i + 2] == 't' && wav[i + 3] == 'a') {
                wav[i + 4] = wav[i + 5] = wav[i + 6] = wav[i + 7] = 0xFF;
                break;
            }
        }
        const auto decoded = audioroll::parseFfmpegWavStream(wav);
        ok &= check(decoded.rate == 44100 && decoded.channels == 2 && decoded.frames == 3,
                    "parses streaming WAV header with 0xFFFFFFFF chunk sizes");
        ok &= check(decoded.pcm.size() == 6 && decoded.pcm[0] == 100 && decoded.pcm[5] == -300,
                    "preserves PCM16 samples from streaming WAV");
    }

    QTemporaryDir tempDir;
    ok &= check(tempDir.isValid(), "temporary dir");
    const fs::path root = audioroll::fromUtf8(tempDir.path().toStdString());

    // 2. Standalone MIDI loading & synthesis + WAV export.
    {
        audioroll::SequencePlan plan;
        plan.timebase = 480;
        plan.tempos = {{0, 120}};
        plan.ticks = 960;
        audioroll::SequenceNote n1;
        n1.startTick = 0;
        n1.endTick = 480;
        n1.settings.key = 60;
        n1.settings.velocity = 110;
        plan.notes.push_back(n1);
        audioroll::SequenceNote n2 = n1;
        n2.startTick = 480;
        n2.endTick = 960;
        n2.settings.key = 67;
        plan.notes.push_back(n2);

        const auto midiPath = root / "melody.mid";
        writeBytes(midiPath, audioroll::buildMidi(plan).bytes);
        const auto lib = audioroll::gui::openLibrary(midiPath);
        ok &= check(lib.scenes.size() == 1 && lib.scenes[0].entries.size() == 1 &&
                        lib.scenes[0].entries[0].kind == audioroll::gui::MediaKind::Midi,
                    "opens standalone MIDI file");
        const auto loaded = audioroll::gui::loadSound(lib.scenes[0].entries[0]);
        ok &= check(loaded.rate == 44100 && !loaded.pcm.empty() && loaded.plan.has_value() &&
                        loaded.plan->notes.size() == 2,
                    "synthesizes standalone MIDI audio and preserves note plan");
        const auto wav = audioroll::gui::exportWav(loaded);
        ok &= check(!wav.bytes.empty(), "exports synthesized MIDI to WAV");
    }

    // 3. FFmpeg subprocess audio decoding + WAV loop preservation + MIDI/.roll sidecar discovery.
    if (!audioroll::findFfmpegExecutable().isEmpty()) {
        std::vector<std::int16_t> samples(48000 * 2);
        for (std::size_t f = 0; f < 48000; ++f) {
            const auto v = static_cast<std::int16_t>(std::lround(12000.0 * std::sin(2 * 3.14159265 * 440.0 * f / 48000.0)));
            samples[2 * f] = samples[2 * f + 1] = v;
        }
        const auto wavPath = root / "tone.wav";
        writeBytes(wavPath, audioroll::encodePcmWav(48000, 2, samples, audioroll::SampleLoop{12000, 36000}));

        // Pair a .mid sidecar and a .roll sidecar beside it.
        audioroll::SequencePlan sidecarPlan;
        sidecarPlan.timebase = 480;
        sidecarPlan.tempos = {{0, 120}};
        audioroll::SequenceNote note;
        note.startTick = 0;
        note.endTick = 480;
        note.settings.key = 69;
        note.settings.velocity = 100;
        sidecarPlan.notes.push_back(note);
        writeBytes(root / "tone.mid", audioroll::buildMidi(sidecarPlan).bytes);
        {
            std::ofstream rollOut(root / "tone.wav.roll");
            rollOut << "midi offset 0.1\nghost C5 0:00-0:01\n";
        }

        const auto lib = audioroll::gui::openLibrary(wavPath);
        const auto loaded = audioroll::gui::loadSound(lib.scenes[0].entries[0]);
        ok &= check(loaded.rate == 48000 && loaded.sourceChannels == 2 && loaded.pcm.size() == samples.size(),
                    "FFmpeg decodes WAV at exact sample rate and frame count");
        ok &= check(loaded.loop.has_value() && loaded.loop->start == 12000 && loaded.loop->end == 36000,
                    "preserves WAV smpl loop markers");
        ok &= check(loaded.midiPlan.has_value() && loaded.midiPlan->notes.size() == 1 &&
                        std::abs(double(loaded.midiPlan->notes[0].start) / loaded.rate - 0.1) < 0.01,
                    "loads companion MIDI sidecar with .roll midi offset");
        ok &= check(loaded.rollHints.rules.size() == 1, "loads companion .roll sidecar");
    } else {
        std::cout << "ffmpeg not present on PATH; skipping subprocess decode test\n";
    }

    std::cout << (ok ? "ffmpeg-audio ok\n" : "ffmpeg-audio FAILED\n");
    return ok ? 0 : 1;
}
