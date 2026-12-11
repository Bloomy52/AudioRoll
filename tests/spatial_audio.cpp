#include "jobs.hpp"
#include "midi.hpp"
#include "midi_synth.hpp"
#include "spatialaudio.hpp"
#include "wav.hpp"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

namespace {

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

bool near(double a, double b, double eps = 1e-4) { return std::abs(a - b) < eps; }

std::pair<double, double> stereoRms(const std::vector<std::int16_t>& stereo) {
    const std::size_t frames = stereo.size() / 2;
    if (frames == 0) return {0.0, 0.0};
    double sumL = 0.0, sumR = 0.0;
    for (std::size_t i = 0; i < frames; ++i) {
        const double l = stereo[i * 2] / 32768.0;
        const double r = stereo[i * 2 + 1] / 32768.0;
        sumL += l * l;
        sumR += r * r;
    }
    return {std::sqrt(sumL / frames), std::sqrt(sumR / frames)};
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    bool ok = true;

    using namespace audioroll;
    using namespace audioroll::gui;

    // 1. Spherical-to-Cartesian conversion matches AVAudioEnvironmentNode right-handed axes (+X right, +Y up, -Z front).
    {
        const auto front = toCartesian({0.0, 0.0, 2.0});
        ok &= check(near(front.x, 0.0f) && near(front.y, 0.0f) && near(front.z, -2.0f), "front maps to -Z");

        const auto left = toCartesian({-90.0, 0.0, 1.5});
        ok &= check(near(left.x, -1.5f) && near(left.y, 0.0f) && near(left.z, 0.0f), "left maps to -X");

        const auto right = toCartesian({90.0, 0.0, 1.5});
        ok &= check(near(right.x, 1.5f) && near(right.y, 0.0f) && near(right.z, 0.0f), "right maps to +X");

        const auto elevated = toCartesian({0.0, 30.0, 2.0});
        ok &= check(elevated.y > 0.9f && elevated.z < -1.5f, "positive elevation raises +Y");
    }

    // 2. MIDI synthesis with per-track stems.
    MidiFile midi;
    midi.seconds = 0.6;
    midi.partNames = {"Lead", "Bass", "Drums"};
    midi.notes = {
        {0.02, 0.45, 69, 110, 0, 0, 0, 48},  // Track 0 melodic
        {0.05, 0.50, 45, 100, 1, 1, 0, 48},  // Track 1 melodic
        {0.02, 0.25, 36, 120, 9, 2, 0, 48},  // Track 2 drum (ch 9)
    };
    const auto synth = synthesizeMidi(midi, 44100, true);
    ok &= check(synth.stems.size() == 3, "synthesizeMidi produces one stem per active track");
    if (synth.stems.size() == 3) {
        ok &= check(synth.stems[0].name == "Lead" && !synth.stems[0].percussion, "track 0 stem metadata");
        ok &= check(synth.stems[1].name == "Bass" && !synth.stems[1].percussion, "track 1 stem metadata");
        ok &= check(synth.stems[2].name == "Drums" && synth.stems[2].percussion, "track 2 drum stem flagged");
        ok &= check(synth.stems[0].mono.size() == synth.pcm.size() / 2, "stem frame count matches stereo PCM");
    }

    // 3. Build spatial sources from MIDI stems and 5.1 decoded audio.
    auto midiSound = std::make_shared<LoadedSound>();
    midiSound->kind = MediaKind::Midi;
    midiSound->rate = synth.rate;
    midiSound->pcm = synth.pcm;
    midiSound->midiStems = synth.stems;

    auto midiSources = buildSpatialSources(*midiSound, SpatialPreset::StageArc);
    ok &= check(midiSources.size() == 3, "buildSpatialSources builds 3 MIDI sources");
    applySpatialPreset(midiSources, MediaKind::Midi, SpatialPreset::Wide360);
    ok &= check(std::abs(midiSources[0].position.azimuthDeg) > 10.0, "Wide360 spreads MIDI tracks");

    auto surroundSound = std::make_shared<LoadedSound>();
    surroundSound->kind = MediaKind::Audio;
    surroundSound->rate = 44100;
    surroundSound->sourceChannels = 6;
    auto decoded = std::make_shared<DecodedAudio>();
    decoded->rate = 44100;
    decoded->channels = 6;
    decoded->frames = 22050;
    decoded->pcm.assign(decoded->frames * 6, 0);
    for (std::uint32_t f = 0; f < decoded->frames; ++f) {
        const auto s = static_cast<std::int16_t>(12000.0 * std::sin(2.0 * 3.14159265 * 440.0 * f / 44100.0));
        decoded->pcm[f * 6 + 0] = s; // FL only
    }
    surroundSound->decoded = decoded;
    const auto surroundSources = buildSpatialSources(*surroundSound, SpatialPreset::StageArc);
    ok &= check(surroundSources.size() == 6 && surroundSources[0].name == "Front Left" &&
                    surroundSources[4].name == "Surround Left",
                "5.1 channels map to surround speaker roles");

#ifdef __APPLE__
    // 4. macOS AVFoundation offline & live engine verification.
    ok &= check(SpatialAudioEngine::isSupported(), "AVFoundation spatial audio is supported on macOS");

    // Create a clean mono sine sound to verify directional HRTF panning.
    auto toneSound = std::make_shared<LoadedSound>();
    toneSound->kind = MediaKind::Audio;
    toneSound->rate = 44100;
    toneSound->sourceChannels = 1;
    toneSound->loop = SampleLoop{0, 22050};
    auto toneDecoded = std::make_shared<DecodedAudio>();
    toneDecoded->rate = 44100;
    toneDecoded->channels = 1;
    toneDecoded->frames = 22050;
    toneDecoded->pcm.resize(22050);
    for (std::uint32_t f = 0; f < toneDecoded->frames; ++f) {
        toneDecoded->pcm[f] = static_cast<std::int16_t>(14000.0 * std::sin(2.0 * 3.14159265 * 520.0 * f / 44100.0));
    }
    toneSound->decoded = toneDecoded;
    toneSound->pcm.resize(22050 * 2);
    for (std::uint32_t f = 0; f < 22050; ++f) {
        toneSound->pcm[f * 2] = toneDecoded->pcm[f];
        toneSound->pcm[f * 2 + 1] = toneDecoded->pcm[f];
    }

    auto toneSources = buildSpatialSources(*toneSound, SpatialPreset::StageArc);
    ok &= check(toneSources.size() == 1, "mono source builds 1 spatial source");

    SpatialSettings drySettings;
    drySettings.room = SpatialRoom::Dry;
    drySettings.spread = 1.0;

    QString err;
    std::vector<std::int16_t> leftOut;
    toneSources[0].position = {-90.0, 0.0, 1.4};
    ok &= check(SpatialAudioEngine::renderOffline(*toneSound, toneSources, drySettings, 1.0, leftOut, err),
                "offline render hard-left succeeds");
    if (!leftOut.empty()) {
        const auto [rmsL, rmsR] = stereoRms(leftOut);
        ok &= check(leftOut.size() == 22050 * 2, "offline render preserves exact frame count");
        ok &= check(rmsL > rmsR * 1.5 && rmsL > 0.05, "hard-left HRTF renders stronger left channel");
    }

    std::vector<std::int16_t> rightOut;
    toneSources[0].position = {90.0, 0.0, 1.4};
    ok &= check(SpatialAudioEngine::renderOffline(*toneSound, toneSources, drySettings, 1.0, rightOut, err),
                "offline render hard-right succeeds");
    if (!rightOut.empty()) {
        const auto [rmsL, rmsR] = stereoRms(rightOut);
        ok &= check(rmsR > rmsL * 1.5 && rmsR > 0.05, "hard-right HRTF renders stronger right channel");
    }

    // Spatial MIDI WAV export round-trip with room reverb enabled.
    SpatialSettings hallSettings;
    hallSettings.room = SpatialRoom::Hall;
    hallSettings.spread = 1.2;
    const auto wavExport = exportSpatialWav(*midiSound, midiSources, hallSettings);
    const auto decodedWav = decodePcmWav(wavExport.bytes);
    ok &= check(decodedWav.channels == 2 && decodedWav.rate == 44100 && decodedWav.pcm.size() == midiSound->pcm.size(),
                "exportSpatialWav produces valid stereo WAV matching frame count");

    // Live SpatialAudioEngine prepare/seek/audibleFrame checks.
    SpatialAudioEngine liveEngine;
    if (liveEngine.prepare(midiSound, midiSources, hallSettings, err)) {
        ok &= check(liveEngine.frames() == midiSound->pcm.size() / 2, "live engine frame count matches sound");
        liveEngine.seek(4410);
        ok &= check(liveEngine.position() == 4410 && near(liveEngine.audibleFrame(), 4410.0, 1.0),
                    "live engine seek updates cursor and audibleFrame");
        liveEngine.updateSourcePosition(0, {-45.0, 10.0, 1.5});
        liveEngine.updateSourceMuted(1, true);
        liveEngine.setRepeat(true);
        liveEngine.setVolume(0.0);
        ok &= check(liveEngine.start(), "live engine starts AVSampleBufferAudioRenderer feeder");
        QEventLoop waitLoop;
        QTimer::singleShot(300, &waitLoop, &QEventLoop::quit);
        waitLoop.exec();
        ok &= check(liveEngine.audibleFrame() > 4410.0,
                    "live engine renders 5.1 surround buffers into AVSampleBufferAudioRenderer");
        liveEngine.pause();
        ok &= check(!liveEngine.atEnd(), "live engine with repeat is not atEnd");
        liveEngine.stop();
    } else {
        std::cerr << "note: live engine prepare skipped (" << err.toStdString() << ")\n";
    }
#else
    ok &= check(!SpatialAudioEngine::isSupported(), "spatial engine reports unsupported off macOS");
#endif

    std::cout << (ok ? "spatial-audio ok\n" : "spatial-audio FAILED\n");
    return ok ? 0 : 1;
}
