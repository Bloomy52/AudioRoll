#include "jobs.hpp"

#include "error.hpp"
#include "level.hpp"
#include "loudness.hpp"
#include "midi.hpp"
#include "midi_synth.hpp"
#include "path_util.hpp"
#include "spatialaudio.hpp"
#include "wav.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <fstream>
#include <locale>
#include <sstream>

namespace audioroll::gui {
namespace fs = std::filesystem;

namespace {

fs::path findSidecarWithExtensions(const fs::path& base, std::initializer_list<const char*> exts) {
    std::error_code ec;
    for (const char* ext : exts) {
        auto candidate = base;
        candidate += ext;
        if (fs::is_regular_file(candidate, ec)) return candidate;
    }
    return {};
}

fs::path resolveMidiSidecar(const fs::path& audioPath) {
    // Check `song.ext.mid(i)` first, then `song.mid(i)` in the same folder.
    if (auto exact = findSidecarWithExtensions(audioPath, {".mid", ".midi"}); !exact.empty()) return exact;
    auto stemBase = audioPath.parent_path() / audioPath.stem();
    if (auto sameStem = findSidecarWithExtensions(stemBase, {".mid", ".midi"}); !sameStem.empty()) return sameStem;
    auto fallback = audioPath;
    fallback += ".mid";
    return fallback;
}

fs::path resolveRollSidecar(const fs::path& audioPath) {
    std::error_code ec;
    auto exact = audioPath;
    exact += ".roll";
    if (fs::is_regular_file(exact, ec)) return exact;
    auto stemSidecar = audioPath.parent_path() / audioPath.stem();
    stemSidecar += ".roll";
    if (fs::is_regular_file(stemSidecar, ec)) return stemSidecar;
    return exact;
}

void loadRollSidecars(LoadedSound& sound, const fs::path& audioPath, const std::string& cueName) {
    sound.rollHintsFile = resolveRollSidecar(audioPath);
    sound.rollHintsSound = cueName;
    sound.rollHints = loadRollHints(sound.rollHintsFile, cueName, sound.diagnostics);
    sound.midiFile = resolveMidiSidecar(audioPath);
    sound.midiPlan = loadMidiPlan(sound.midiFile, sound.rate, std::uint32_t(sound.pcm.size() / 2), sound.loop,
                                  sound.rollHints.midiOffset, sound.diagnostics);
}

std::string clipNotice(double gain) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text.setf(std::ios::fixed);
    text.precision(1);
    text << "Played " << -gainDb(gain) << " dB quieter so it does not clip.";
    return text.str();
}

std::string exportClipNote(double gain) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text.setf(std::ios::fixed);
    text.precision(1);
    text << "Exported " << -gainDb(gain) << " dB quieter so it does not clip.";
    return text.str();
}

SequencePlan buildStandaloneMidiPlan(const MidiFile& file, unsigned rate, std::uint32_t frames) {
    constexpr unsigned trackLimit = 32;
    SequencePlan plan;
    plan.frames = frames;
    plan.timebase = std::max(1u, file.division & 0x8000 ? 48u : file.division);
    plan.tempos = file.tempos;
    if (plan.tempos.empty()) plan.tempos.push_back({0, 120});
    for (const auto& note : file.notes) {
        const auto start = std::max(0.0, note.start * rate);
        const auto end = std::min(double(frames), note.end * rate);
        if (start >= frames || end <= 0) continue;
        SequenceNote out;
        out.start = std::uint32_t(std::lround(start));
        out.end = std::max(out.start, std::uint32_t(std::lround(std::max(start, end))));
        out.settings.key = note.key;
        out.settings.velocity = note.velocity;
        out.track = std::min(note.part, trackLimit - 1);
        out.startTick = note.startTick;
        out.endTick = note.endTick;
        plan.ticks = std::max(plan.ticks, note.endTick);
        plan.notes.push_back(out);
    }
    for (const auto beat : file.beats) {
        const auto at = beat * rate;
        if (at >= 0 && at < frames) plan.beatFrames.push_back(std::uint32_t(std::lround(at)));
    }
    return plan;
}

void checkCancelled(const std::atomic<bool>* cancel) {
    if (cancel && cancel->load()) throw Error("cancelled", 0, "loading was cancelled");
}

LoadedSound loadMidiSound(const MediaEntry& entry, const std::atomic<bool>* cancel, bool withStems) {
    errno = 0;
    std::ifstream input(entry.path, std::ios::binary);
    if (!input.is_open()) {
        throw Error("open_failed", 0, "could not open the MIDI file");
    }
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
    const auto file = std::make_shared<const MidiFile>(readMidi(bytes));
    const auto& midi = *file;
    checkCancelled(cancel);
    auto synth = synthesizeMidi(midi, 44100, cancel);
    checkCancelled(cancel);
    if (withStems) synth.stems = synthesizeMidiStems(midi, synth.rate, synth.scale, cancel);
    checkCancelled(cancel);

    LoadedSound result;
    result.id = entry.id;
    result.kind = MediaKind::Midi;
    result.filePath = entry.path;
    result.rate = synth.rate;
    result.sourceChannels = 2;
    result.channelChoices = {{0, 1}};
    result.pcm = std::move(synth.pcm);
    result.midi = file;
    result.midiScale = synth.scale;
    result.midiStems = std::move(synth.stems);
    result.clipGain = synth.clipGain;
    result.source = toUtf8(entry.path);
    result.plan = buildStandaloneMidiPlan(midi, result.rate, static_cast<std::uint32_t>(result.pcm.size() / 2));
    result.peaks = peaksOf(result.pcm);
    result.autoGainDb = measurePlaybackGain(result.pcm, result.rate).gainDb;
    if (midi.partNames.size() > 32) {
        result.diagnostics.push_back(toUtf8(entry.path.filename()) + " has " +
                                     std::to_string(midi.partNames.size()) +
                                     " parts; the roll shows the 32nd and later as one track.");
    }
    return result;
}

LoadedSound loadAudioSound(const MediaEntry& entry, unsigned channelPair,
                           std::shared_ptr<const DecodedAudio> cachedDecoded, unsigned audioTrack,
                           const std::atomic<bool>* cancel) {
    auto decoded = cachedDecoded ? std::move(cachedDecoded)
                                 : std::make_shared<const DecodedAudio>(
                                       decodeAudioWithFfmpeg(entry.path, audioTrack, cancel));
    if (decoded->channels == 0 || decoded->rate == 0) {
        throw Error("invalid_audio", 0, "decoded audio has no channels or sample rate");
    }

    LoadedSound result;
    result.id = entry.id;
    result.kind = MediaKind::Audio;
    result.filePath = entry.path;
    result.decoded = decoded;
    result.rate = decoded->rate;
    result.sourceChannels = decoded->channels;
    for (unsigned channel = 0; channel < decoded->channels; channel += 2) {
        result.channelChoices.push_back({channel});
        if (channel + 1 < decoded->channels) result.channelChoices.back().push_back(channel + 1);
    }
    if (channelPair >= result.channelChoices.size()) {
        throw Error("invalid_channel_pair", 0, "audio channel pair is absent");
    }
    result.channelPair = channelPair;
    result.loop = decoded->loop;
    result.source = toUtf8(entry.path);
    result.pcm = extractStereoChannels(*decoded, result.channelChoices[channelPair]);
    checkCancelled(cancel);
    result.peaks = peaksOf(result.pcm);
    result.clipGain = antiClipGain(peak16(result.pcm));
    if (result.clipGain != 1.0) result.diagnostics.push_back(clipNotice(result.clipGain));
    result.autoGainDb = measurePlaybackGain(result.pcm, result.rate).gainDb;
    checkCancelled(cancel);
    loadRollSidecars(result, entry.path, entry.name);
    return result;
}

}

std::vector<float> peaksOf(const std::vector<std::int16_t>& stereo) {
    std::vector<float> peaks(peakBins, 0.0f);
    const std::size_t frames = stereo.size() / 2;
    if (!frames) return peaks;
    for (std::size_t bin = 0; bin < peakBins; ++bin) {
        const auto from = bin * frames / peakBins;
        const auto to = std::max(from + 1, (bin + 1) * frames / peakBins);
        int top = 0;
        double energy = 0;
        const auto end = std::min(to, frames);
        for (auto frame = from; frame < end; ++frame) {
            const int level = std::max(std::abs(int(stereo[2 * frame])), std::abs(int(stereo[2 * frame + 1])));
            top = std::max(top, level);
            energy += double(level) * level;
        }
        const auto rms = end > from ? std::sqrt(energy / double(end - from)) : 0.0;
        peaks[bin] = static_cast<float>(std::min(1.0, (0.4 * top + 0.9 * rms) / 32768.0));
    }
    return peaks;
}

std::optional<SequencePlan> loadMidiPlan(const fs::path& midi, unsigned rate, std::uint32_t frames,
                                         std::optional<SampleLoop> loop, double offset,
                                         std::vector<std::string>& problems) {
    std::error_code error;
    if (!fs::is_regular_file(midi, error) || rate == 0) return std::nullopt;
    const auto name = toUtf8(midi.filename());
    errno = 0;
    std::ifstream input(midi, std::ios::binary);
    if (!input.is_open()) {
        problems.push_back(errno == EPERM || errno == EACCES
                               ? name + " is there, but the system did not let AudioRoll read it, so the roll is "
                                        "listened for instead."
                               : "Could not open " + name + "; the roll is listened for instead.");
        return std::nullopt;
    }
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
    MidiFile file;
    try {
        file = readMidi(bytes);
    } catch (const Error& failure) {
        problems.push_back(name + " could not be read (" + failure.what() + "); the roll is listened for instead.");
        return std::nullopt;
    }
    constexpr unsigned trackLimit = 32;
    SequencePlan plan;
    plan.frames = frames;
    plan.loop = loop;
    plan.timebase = std::max(1u, file.division & 0x8000 ? 48u : file.division);
    plan.tempos = file.tempos;
    const auto toFrame = [&](double seconds) { return (seconds + offset) * rate; };
    for (const auto& note : file.notes) {
        const auto start = std::max(0.0, toFrame(note.start));
        const auto end = std::min(double(frames), toFrame(note.end));
        if (start >= frames || end <= 0) continue;
        SequenceNote out;
        out.start = std::uint32_t(std::lround(start));
        out.end = std::max(out.start, std::uint32_t(std::lround(std::max(start, end))));
        out.settings.key = note.key;
        out.settings.velocity = note.velocity;
        out.track = std::min(note.part, trackLimit - 1);
        out.startTick = note.startTick;
        out.endTick = note.endTick;
        plan.ticks = std::max(plan.ticks, note.endTick);
        plan.notes.push_back(out);
    }
    for (const auto beat : file.beats) {
        const auto at = toFrame(beat);
        if (at >= 0 && at < frames) plan.beatFrames.push_back(std::uint32_t(std::lround(at)));
    }
    if (file.partNames.size() > trackLimit) {
        problems.push_back(name + " has " + std::to_string(file.partNames.size()) +
                           " parts; the roll shows the 32nd and later as one track.");
    }
    if (file.notes.size() && plan.notes.empty()) {
        problems.push_back("None of " + name + "'s notes fall within the audio; check its timing or the MIDI offset.");
    }
    return plan;
}

RollHints loadRollHints(const fs::path& sidecar, const std::string& sound, std::vector<std::string>& problems) {
    constexpr std::size_t maxBytes = 1 << 20;
    std::error_code error;
    if (!fs::is_regular_file(sidecar, error)) return {};
    const auto name = toUtf8(sidecar.filename());
    errno = 0;
    std::ifstream file(sidecar, std::ios::binary);
    if (!file.is_open()) {
        if (errno == EPERM || errno == EACCES) {
            problems.push_back(name + " is there, but the system did not let AudioRoll read it, so the roll has no hints.");
        } else {
            problems.push_back("Could not open " + name + "; the roll has no hints.");
        }
        return {};
    }
    std::string text(maxBytes + 1, '\0');
    file.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (file.bad() || (!file && !file.eof())) {
        problems.push_back("Could not read " + name + "; the roll has no hints.");
        return {};
    }
    text.resize(static_cast<std::size_t>(file.gcount()));
    if (text.size() > maxBytes) {
        problems.push_back(name + " is over 1 MB; the roll has no hints.");
        return {};
    }
    return parseRollHints(text, sound, name, problems);
}

LoadedSound loadSound(const MediaEntry& entry, unsigned channelPair,
                      std::shared_ptr<const DecodedAudio> cachedDecoded, unsigned audioTrack,
                      const std::atomic<bool>* cancel, bool withStems) {
    checkCancelled(cancel);
    if (entry.kind == MediaKind::Midi) return loadMidiSound(entry, cancel, withStems);
    return loadAudioSound(entry, channelPair, std::move(cachedDecoded), audioTrack, cancel);
}

namespace {

ExportResult finishWavExport(unsigned rate, std::optional<SampleLoop> loop, std::vector<std::int16_t> pcm,
                             const std::string& suffix = {}) {
    const double gain = preventClipping(pcm);
    ExportResult result;
    result.bytes = encodePcmWav(rate, 2, pcm, loop);
    if (gain != 1.0) result.notes.push_back(exportClipNote(gain));
    result.summary = std::to_string(pcm.size() / 2) + " frames at " + std::to_string(rate) + " Hz, 2 ch" + suffix;
    return result;
}

}

ExportResult exportWav(const LoadedSound& sound) {
    if (sound.pcm.empty() || sound.rate == 0) {
        throw Error("invalid_audio", 0, "there is no audio to export");
    }
    return finishWavExport(sound.rate, sound.loop, sound.pcm);
}

void renderMissingStems(const LoadedSound& sound, std::vector<SpatialSource>& sources) {
    if (!sound.midi || !needsStems(sources)) return;
    attachStems(sources, synthesizeMidiStems(*sound.midi, sound.rate, sound.midiScale));
}

ExportResult exportSpatialWav(const LoadedSound& sound,
                              std::vector<SpatialSource> sources,
                              const SpatialSettings& settings) {
    if (sound.rate == 0 || sources.empty()) {
        throw Error("invalid_audio", 0, "there is no spatial audio to export");
    }
    renderMissingStems(sound, sources);
    std::vector<std::int16_t> stereo;
    QString error;
    if (!SpatialAudioEngine::renderOffline(sound, sources, settings, sound.clipGain, stereo, error)) {
        throw Error("spatial_export_failed", 0, error.toUtf8().constData());
    }
    return finishWavExport(sound.rate, sound.loop, std::move(stereo), " (spatial binaural)");
}

}
