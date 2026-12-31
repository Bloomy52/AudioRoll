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
    auto synth = synthesizeMidi(midi, 44100);
    ok &= check(synth.stems.size() == 3 && !synth.stems[0].mono, "synthesizeMidi lists one stem per track, unrendered");
    {
        LoadedSound plain;
        plain.kind = MediaKind::Midi;
        plain.rate = synth.rate;
        plain.pcm = synth.pcm;
        plain.midi = std::make_shared<const MidiFile>(midi);
        plain.midiScale = synth.scale;
        plain.midiStems = synth.stems;
        auto sources = buildSpatialSources(plain, SpatialPreset::StageArc);
        ok &= check(sources.size() == 3 && needsStems(sources), "unrendered instruments are still listed and placed");
        sources[1].position.azimuthDeg = 77;
        renderMissingStems(plain, sources);
        ok &= check(!needsStems(sources) && sources[0].frames == synth.pcm.size() / 2 &&
                        near(sources[1].position.azimuthDeg, 77.0),
                    "rendering the instruments later keeps where they were moved to");
    }
    const std::atomic<bool> cancelled{true};
    ok &= check(synthesizeMidi(midi, 44100, &cancelled).pcm.empty() &&
                    synthesizeMidiStems(midi, 44100, 1.0, &cancelled).empty(),
                "a cancelled synthesis returns nothing");
    synth.stems = synthesizeMidiStems(midi, synth.rate, synth.scale);
    ok &= check(synth.stems.size() == 3, "synthesizeMidiStems produces one stem per active track");
    if (synth.stems.size() == 3) {
        ok &= check(synth.stems[0].name == "Lead" && !synth.stems[0].percussion, "track 0 stem metadata");
        ok &= check(synth.stems[1].name == "Bass" && !synth.stems[1].percussion, "track 1 stem metadata");
        ok &= check(synth.stems[2].name == "Drums" && synth.stems[2].percussion, "track 2 drum stem flagged");
        ok &= check(synth.stems[0].mono->size() == synth.pcm.size() / 2, "stem frame count matches stereo PCM");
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

    // 3b. Speaker placement follows the channel layout the stream declares.
    {
        const auto layoutFor = [&](std::uint32_t mask, unsigned channels) {
            auto snd = std::make_shared<LoadedSound>();
            snd->kind = MediaKind::Audio;
            snd->rate = 48000;
            auto pcm = std::make_shared<DecodedAudio>();
            pcm->rate = 48000;
            pcm->channels = channels;
            pcm->frames = 4;
            pcm->channelMask = mask;
            pcm->pcm.assign(std::size_t(4) * channels, 0);
            snd->decoded = pcm;
            return std::make_pair(snd, buildSpatialSources(*snd, SpatialPreset::StageArc, true));
        };
        const auto [snd71, s71] = layoutFor(0x63F, 8); // 7.1: FL FR FC LFE BL BR SL SR
        ok &= check(s71.size() == 8 && near(s71[4].position.azimuthDeg, -150.0) &&
                        near(s71[6].position.azimuthDeg, -90.0) && s71[6].name == "Side Left",
                    "7.1 places backs at 150 and sides at 90 degrees");
        const auto [snd51b, s51b] = layoutFor(0x3F, 6); // 5.1(back): FL FR FC LFE BL BR
        ok &= check(s51b.size() == 6 && near(s51b[4].position.azimuthDeg, -110.0) && s51b[4].name == "Surround Left" &&
                        s51b[3].lfe,
                    "5.1(back) surrounds sit at the 110 degree surround angle");
        const auto [snd50, s50] = layoutFor(0x607, 5); // 5.0(side): no LFE, so channel 3 is a surround
        ok &= check(s50.size() == 5 && !s50[3].lfe && near(s50[3].position.azimuthDeg, -110.0),
                    "LFE detection comes from the layout, not the channel index");
        const auto [sndTop, sTop] = layoutFor(0x60F | 0x1000 | 0x4000, 8); // 5.1.2 with top front pair
        ok &= check(sTop.size() == 8 && sTop[6].position.elevationDeg > 20.0, "height channels are elevated");
        const auto [sndBad, sBad] = layoutFor(0x3, 6); // Mask disagrees with channel count: default 5.1 layout.
        ok &= check(sBad.size() == 6 && sBad[3].lfe, "mismatched mask falls back to the default layout");

        const auto [sndSt, stOriginal] = layoutFor(0x3, 2);
        ok &= check(near(stOriginal[0].position.azimuthDeg, -30.0) && stOriginal[0].name == "Left",
                    "original-mix stereo uses the 30 degree reference pair");
        auto stPreset = buildSpatialSources(*sndSt, SpatialPreset::Wide360, false);
        ok &= check(near(stPreset[0].position.azimuthDeg, -60.0), "creative presets still widen stereo");
        applyOriginalLayout(stPreset);
        ok &= check(near(stPreset[0].position.azimuthDeg, -30.0), "applyOriginalLayout restores the stream layout");

        const auto orig = originalMixSettings({SpatialPreset::Wide360, SpatialRoom::Cathedral, 1.8, true});
        ok &= check(orig.room == SpatialRoom::Dry && near(orig.spread, 1.0) && orig.headTracking,
                    "original mix adds no room or widening");
    }

#ifdef __APPLE__
    // 4. macOS AVFoundation offline & live engine verification.
    ok &= check(SpatialAudioEngine::isSupported(), "AVFoundation spatial audio is supported on macOS");

    // Use broadband mono audio so the directional level check does not depend on one HRTF frequency.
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
    std::uint32_t noiseSeed = 12345;
    for (auto& sample : toneDecoded->pcm) {
        noiseSeed = noiseSeed * 1664525u + 1013904223u;
        sample = static_cast<std::int16_t>(28000.0 * (double(noiseSeed >> 8) / double(1u << 24) - 0.5));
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
        if (!check(rmsL > rmsR * 1.5 && rmsL > 0.05, "hard-left HRTF renders stronger left channel")) {
            std::cerr << "  left RMS: " << rmsL << ", right RMS: " << rmsR << '\n';
            ok = false;
        }
    }

    std::vector<std::int16_t> rightOut;
    toneSources[0].position = {90.0, 0.0, 1.4};
    ok &= check(SpatialAudioEngine::renderOffline(*toneSound, toneSources, drySettings, 1.0, rightOut, err),
                "offline render hard-right succeeds");
    if (!rightOut.empty()) {
        const auto [rmsL, rmsR] = stereoRms(rightOut);
        if (!check(rmsR > rmsL * 1.5 && rmsR > 0.05, "hard-right HRTF renders stronger right channel")) {
            std::cerr << "  left RMS: " << rmsL << ", right RMS: " << rmsR << '\n';
            ok = false;
        }
    }

    // Spatial MIDI WAV export round-trip with room reverb enabled.
    SpatialSettings hallSettings;
    hallSettings.room = SpatialRoom::Hall;
    hallSettings.spread = 1.2;
    const auto wavExport = exportSpatialWav(*midiSound, midiSources, hallSettings);
    const auto decodedWav = decodePcmWav(wavExport.bytes);
    ok &= check(decodedWav.channels == 2 && decodedWav.rate == 44100 && decodedWav.pcm.size() == midiSound->pcm.size(),
                "exportSpatialWav produces valid stereo WAV matching frame count");

    // 5.1 beds must reach the speaker feed with their original panning: each input channel lands in its own output
    // channel (identity routing), LFE goes only to the LFE slot, and room reverb never drowns the direct sound.
    {
        auto bed = std::make_shared<LoadedSound>();
        bed->kind = MediaKind::Audio;
        bed->rate = 48000;
        bed->sourceChannels = 6;
        auto bedPcm = std::make_shared<DecodedAudio>();
        bedPcm->rate = 48000;
        bedPcm->channels = 6;
        bedPcm->frames = 24000;
        bedPcm->pcm.assign(std::size_t(bedPcm->frames) * 6, 0);
        bed->decoded = bedPcm;
        auto bedSources = buildSpatialSources(*bed, SpatialPreset::StageArc);
        ok &= check(bedSources.size() == 6 && bedSources[3].lfe && !bedSources[2].lfe, "5.1 bed flags LFE channel");
        ok &= check(std::all_of(bedSources.begin(), bedSources.end(),
                                [&](const SpatialSource& s) { return near(s.position.distance, bedSources[0].position.distance); }),
                    "5.1 bed speakers are equidistant");

        const char* names[] = {"L", "R", "C", "LFE", "Ls", "Rs"};
        for (const auto room : {SpatialRoom::Dry, SpatialRoom::Room}) {
            SpatialSettings bedSettings;
            bedSettings.room = room;
            for (unsigned in = 0; in < 6; ++in) {
                std::fill(bedPcm->pcm.begin(), bedPcm->pcm.end(), std::int16_t(0));
                std::uint32_t seed = 12345;
                for (std::uint32_t f = 0; f < bedPcm->frames; ++f) {
                    seed = seed * 1664525u + 1013904223u;
                    // LFE content is band-limited in real mixes; a 60 Hz tone keeps the check meaningful.
                    const double v = in == 3 ? std::sin(2.0 * 3.14159265 * 60.0 * f / 48000.0)
                                             : (double(seed >> 8) / double(1u << 24) - 0.5);
                    bedPcm->pcm[std::size_t(f) * 6 + in] = std::int16_t(8000.0 * v);
                }
                std::vector<float> out;
                if (!check(SpatialAudioEngine::renderOfflineSurround(*bed, bedSources, bedSettings, 1.0, out, err),
                           "5.1 offline surround render succeeds")) {
                    ok = false;
                    break;
                }
                double energy[6] = {};
                for (std::size_t i = 0; i + 5 < out.size(); i += 6) {
                    for (unsigned c = 0; c < 6; ++c) energy[c] += double(out[i + c]) * out[i + c];
                }
                if (room == SpatialRoom::Dry) {
                    // Original-mix levels: every channel, LFE included, leaves at the level it entered.
                    double inEnergy = 0.0;
                    for (std::uint32_t f = 0; f < bedPcm->frames; ++f) {
                        const double v = bedPcm->pcm[std::size_t(f) * 6 + in] / 32768.0;
                        inEnergy += v * v;
                    }
                    const double gainDb = 10.0 * std::log10((energy[in] + 1e-20) / (inEnergy + 1e-20));
                    if (std::abs(gainDb) > 0.5) std::cerr << "  " << names[in] << " gain " << gainDb << " dB\n";
                    ok &= check(std::abs(gainDb) <= 0.5, "5.1 channel keeps its mixed level");
                }
                double worstLeak = 0.0;
                for (unsigned c = 0; c < 6; ++c) {
                    if (c != in) worstLeak = std::max(worstLeak, energy[c]);
                }
                const double isolationDb = 10.0 * std::log10((energy[in] + 1e-20) / (worstLeak + 1e-20));
                const double minIsolation = room == SpatialRoom::Dry ? 40.0 : 9.0;
                if (isolationDb < minIsolation) {
                    std::cerr << "  " << names[in] << " isolation " << isolationDb << " dB (room "
                              << int(room) << ")\n";
                }
                ok &= check(isolationDb >= minIsolation, "5.1 channel stays in its own speaker");
            }
        }
    }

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
        // Bluetooth output can take over half a second to start.
        for (int i = 0; i < 30 && liveEngine.audibleFrame() <= 4410.0; ++i) {
            QEventLoop waitLoop;
            QTimer::singleShot(100, &waitLoop, &QEventLoop::quit);
            waitLoop.exec();
        }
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
