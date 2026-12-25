#include "ffmpeg_audio.hpp"
#include "jobs.hpp"
#include "library.hpp"
#include "midi.hpp"
#include "path_util.hpp"
#include "wav.hpp"

#include <QCoreApplication>
#include <QProcess>
#include <QTemporaryDir>

#include <cmath>
#include <cstring>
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

    // 1b. WAVE_FORMAT_EXTENSIBLE output keeps the stream's speaker mask (ffmpeg writes it for >2 channels).
    {
        // Header exactly as ffmpeg emits for a DTS-HD MA 5.1(side) stream: mask 0x60F = FL FR FC LFE SL SR.
        const std::uint8_t header[] = {
            'R', 'I', 'F', 'F', 0xFF, 0xFF, 0xFF, 0xFF, 'W', 'A', 'V', 'E',
            'f', 'm', 't', ' ', 40, 0, 0, 0, 0xFE, 0xFF, 6, 0, 0x80, 0xBB, 0, 0, 0x00, 0xCA, 0x08, 0,
            12, 0, 16, 0, 22, 0, 16, 0, 0x0F, 0x06, 0, 0, 1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71,
            'd', 'a', 't', 'a', 0xFF, 0xFF, 0xFF, 0xFF};
        std::vector<std::uint8_t> wav(std::begin(header), std::end(header));
        wav.resize(wav.size() + 12, 0); // One 6-channel frame.
        const auto decoded = audioroll::parseFfmpegWavStream(wav);
        ok &= check(decoded.channels == 6 && decoded.rate == 48000 && decoded.frames == 1 &&
                        decoded.channelMask == 0x60F,
                    "parses WAVE_FORMAT_EXTENSIBLE speaker mask");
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
        {
            const std::atomic<bool> cancelled{true};
            bool stopped = false;
            try {
                audioroll::gui::loadSound(lib.scenes[0].entries[0], 0, nullptr, 0, &cancelled);
            } catch (const audioroll::Error& error) {
                stopped = std::string(error.what()).find("cancelled") != std::string::npos;
            }
            ok &= check(stopped, "a cancelled load stops instead of returning a sound");
        }

        // 3b. Loop metadata that overshoots the audio, AIFF loops, and a LOOPSTART tag with no end.
        {
            // An smpl loop whose inclusive end is the frame count, one past the audio: clamped, not dropped.
            auto wav = audioroll::encodePcmWav(48000, 2, samples, audioroll::SampleLoop{12000, 48000});
            for (std::size_t i = 12; i + 8 <= wav.size(); ++i) {
                if (!std::memcmp(wav.data() + i, "smpl", 4)) {
                    const std::uint32_t endInclusive = 48000;
                    std::memcpy(wav.data() + i + 8 + 36 + 12, &endInclusive, 4);
                    break;
                }
            }
            writeBytes(root / "overshoot.wav", wav);
            const auto decoded = audioroll::decodeAudioWithFfmpeg(root / "overshoot.wav");
            ok &= check(decoded.loop && decoded.loop->start == 12000 && decoded.loop->end == 48000,
                        "clamps an smpl loop end past the audio to its end");
            const auto parsed = audioroll::decodePcmWav(wav);
            ok &= check(parsed.loop && parsed.loop->end == 48000, "decodePcmWav clamps an overshooting loop end");
        }
        {
            // AIFF: big-endian PCM, markers 1 (frame 12000) and 2 (frame 36000), INST sustain loop forward.
            std::vector<std::uint8_t> aiff;
            const auto be16 = [&](unsigned v) { aiff.push_back(std::uint8_t(v >> 8)); aiff.push_back(std::uint8_t(v)); };
            const auto be32 = [&](std::uint32_t v) { be16(v >> 16); be16(v & 0xffff); };
            const auto tag = [&](const char* t) { aiff.insert(aiff.end(), t, t + 4); };
            const std::uint32_t frames = 48000;
            const std::uint32_t ssndSize = 8 + frames * 4;
            tag("FORM"); be32(4 + (8 + 18) + (8 + 2 + 2 * 12) + (8 + 20) + (8 + ssndSize)); tag("AIFF");
            tag("COMM"); be32(18); be16(2); be32(frames); be16(16);
            for (const std::uint8_t b : {0x40, 0x0E, 0xBB, 0x80, 0, 0, 0, 0, 0, 0}) aiff.push_back(b); // 48000.0
            tag("MARK"); be32(2 + 2 * 12); be16(2);
            be16(1); be32(12000); aiff.push_back(4); tag("beg "); aiff.push_back(0);
            be16(2); be32(36000); aiff.push_back(4); tag("end "); aiff.push_back(0);
            tag("INST"); be32(20);
            for (const std::uint8_t b : {60, 0, 0, 127, 1, 127}) aiff.push_back(b);
            be16(0); be16(1); be16(1); be16(2); be16(0); be16(0); be16(0);
            tag("SSND"); be32(ssndSize); be32(0); be32(0);
            for (const auto s : samples) be16(std::uint16_t(s));
            writeBytes(root / "loop.aif", aiff);
            const auto decoded = audioroll::decodeAudioWithFfmpeg(root / "loop.aif");
            ok &= check(decoded.frames == frames && decoded.loop && decoded.loop->start == 12000 &&
                            decoded.loop->end == 36000,
                        "reads an AIFF INST sustain loop from its MARK markers");

            // A truncated MARK chunk: two markers declared, the first one's name claiming more bytes than are left.
            std::vector<std::uint8_t> bad;
            const auto put = [&](std::initializer_list<std::uint8_t> bytes) { bad.insert(bad.end(), bytes); };
            const auto putTag = [&](const char* t) { bad.insert(bad.end(), t, t + 4); };
            putTag("FORM"); put({0, 0, 0, 4 + 8 + 10 + 8 + 20}); putTag("AIFF");
            putTag("MARK"); put({0, 0, 0, 10, 0, 2, 0, 1, 0, 0, 0x2E, 0xE0, 200, 'x'});
            putTag("INST"); put({0, 0, 0, 20, 60, 0, 0, 127, 1, 127, 0, 0, 0, 1, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0});
            writeBytes(root / "badmark.aif", bad);
            ok &= check(!audioroll::readAiffLoop(root / "badmark.aif", frames),
                        "a truncated AIFF MARK chunk yields no loop instead of reading past it");
        }
        {
            const auto flacPath = root / "startonly.flac";
            QProcess mkFlac;
            mkFlac.start(audioroll::findFfmpegExecutable(),
                        {"-hide_banner", "-loglevel", "error", "-y", "-i", QString::fromStdString(audioroll::toUtf8(wavPath)),
                         "-c:a", "flac", "-metadata", "LOOPSTART=12000", QString::fromStdString(audioroll::toUtf8(flacPath))});
            if (mkFlac.waitForFinished(10000) && mkFlac.exitCode() == 0) {
                const auto decoded = audioroll::decodeAudioWithFfmpeg(flacPath);
                ok &= check(decoded.loop && decoded.loop->start == 12000 && decoded.loop->end == decoded.frames,
                            "a LOOPSTART tag with no end loops to the end of the audio");
            }
        }

        // 4. Video extension recognition, multi-track video audio extraction, and silent-video error handling.
        ok &= check(audioroll::gui::isVideoExtension("clip.mp4") && audioroll::gui::isVideoExtension("clip.m4v") &&
                        audioroll::gui::isVideoExtension("clip.avi") && audioroll::gui::isAudioExtension("clip.mov"),
                    "recognizes video containers for import");

        const QString ffmpeg = audioroll::findFfmpegExecutable();
        const auto videoPath = root / "multitrack.mkv";
        QProcess mkVideo;
        mkVideo.start(ffmpeg, {"-hide_banner", "-loglevel", "error", "-y",
                               "-f", "lavfi", "-i", "color=size=64x64:rate=10:duration=0.3",
                               "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=0.3",
                               "-f", "lavfi", "-i", "sine=frequency=880:sample_rate=44100:duration=0.3",
                               "-map", "0:v:0", "-map", "1:a:0", "-map", "2:a:0",
                               "-ac:a:0", "2", "-ac:a:1", "1",
                               "-metadata:s:a:0", "language=eng", "-metadata:s:a:1", "title=Commentary",
                               "-c:v", "mpeg4", "-c:a", "pcm_s16le",
                               QString::fromStdString(audioroll::toUtf8(videoPath))});
        const bool madeVideo = mkVideo.waitForFinished(10000) && mkVideo.exitCode() == 0;
        ok &= check(madeVideo, "synthesizes test multi-track video");
        if (madeVideo) {
            const auto vlib = audioroll::gui::openLibrary(videoPath);
            ok &= check(vlib.scenes.size() == 1 && vlib.scenes[0].entries.size() == 1, "opens video file directly");
            const auto track0 = audioroll::gui::loadSound(vlib.scenes[0].entries[0], 0, nullptr, 0);
            const auto track1 = audioroll::gui::loadSound(vlib.scenes[0].entries[0], 0, nullptr, 1);
            ok &= check(track0.decoded && track0.decoded->tracks.size() == 2,
                        "probes both audio tracks in video");
            ok &= check(track0.sourceChannels == 2 && track1.sourceChannels == 1,
                        "extracts distinct channel layouts per video audio track");
            ok &= check(track1.decoded && track1.decoded->trackIndex == 1 &&
                            track1.decoded->tracks[1].title == "Commentary",
                        "preserves video audio track metadata and index");
            ok &= check(!track0.pcm.empty() && !track1.pcm.empty() && track0.pcm != track1.pcm,
                        "extracted audio tracks contain distinct audio");
        }

        const auto silentVideoPath = root / "silent.mp4";
        QProcess mkSilent;
        mkSilent.start(ffmpeg, {"-hide_banner", "-loglevel", "error", "-y",
                                "-f", "lavfi", "-i", "color=size=64x64:rate=10:duration=0.2",
                                "-c:v", "mpeg4",
                                QString::fromStdString(audioroll::toUtf8(silentVideoPath))});
        if (mkSilent.waitForFinished(10000) && mkSilent.exitCode() == 0) {
            bool caughtNoAudio = false;
            try {
                audioroll::decodeAudioWithFfmpeg(silentVideoPath);
            } catch (const audioroll::Error& err) {
                caughtNoAudio = std::string(err.code) == "no_audio_track";
            }
            ok &= check(caughtNoAudio, "silent video reports no_audio_track error");
        }
    } else {
        std::cout << "ffmpeg not present on PATH; skipping subprocess decode test\n";
    }

    std::cout << (ok ? "ffmpeg-audio ok\n" : "ffmpeg-audio FAILED\n");
    return ok ? 0 : 1;
}
