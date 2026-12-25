#pragma once

#include "ffmpeg_audio.hpp"
#include "library.hpp"
#include "midi_synth.hpp"
#include "rollhints.hpp"
#include "sequence.hpp"

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace audioroll::gui {

// Everything the GUI needs to show and audition one audio or MIDI entry. Built off the UI thread.
struct LoadedSound {
    int id = 0;
    MediaKind kind = MediaKind::Audio;
    std::filesystem::path filePath;
    unsigned rate = 0;
    unsigned sourceChannels = 2;
    unsigned channelPair = 0;
    std::vector<std::vector<unsigned>> channelChoices;
    std::vector<std::int16_t> pcm; // Interleaved stereo.
    std::shared_ptr<const DecodedAudio> decoded;
    std::optional<SampleLoop> loop;
    std::vector<std::string> diagnostics;
    std::optional<SequencePlan> plan; // Standalone MIDI files only.
    std::shared_ptr<const MidiFile> midi; // Standalone MIDI files only.
    double midiScale = 1;                 // SynthesizedMidi::scale.
    std::vector<MidiStem> midiStems;      // The instruments; their audio only once spatial audio needs it.
    std::vector<float> peaks;         // Normalised 0..1 envelope, peakBins entries.
    double autoGainDb = 0;            // Signed playback adjustment in dB; see loudness.hpp.
    double clipGain = 1;              // Anti-clipping gain applied at playback & export.
    std::string source;
    std::filesystem::path rollHintsFile;
    std::string rollHintsSound;
    RollHints rollHints;
    std::filesystem::path midiFile;
    std::optional<SequencePlan> midiPlan;
};

constexpr std::size_t peakBins = 1200;

// Loads and decodes an audio/video file (via FFmpeg) or parses/synthesizes a MIDI file. Throws audioroll::Error, also
// soon after `cancel` is set. `withStems` renders a MIDI file's instruments apart too, as spatial audio plays them.
LoadedSound loadSound(const MediaEntry& entry, unsigned channelPair = 0,
                      std::shared_ptr<const DecodedAudio> cachedDecoded = nullptr,
                      unsigned audioTrack = 0, const std::atomic<bool>* cancel = nullptr, bool withStems = false);

std::vector<float> peaksOf(const std::vector<std::int16_t>& stereo);

RollHints loadRollHints(const std::filesystem::path& sidecar, const std::string& sound,
                        std::vector<std::string>& problems);

std::optional<SequencePlan> loadMidiPlan(const std::filesystem::path& midi, unsigned rate, std::uint32_t frames,
                                         std::optional<SampleLoop> loop, double offset,
                                         std::vector<std::string>& problems);

struct ExportResult {
    std::vector<std::uint8_t> bytes;
    std::vector<std::string> notes;
    std::string summary;
};

struct SpatialSource;
struct SpatialSettings;

// Gives the sources of a MIDI file whose instruments were not rendered yet their audio. Slow: not for the UI thread.
void renderMissingStems(const LoadedSound& sound, std::vector<SpatialSource>& sources);

ExportResult exportWav(const LoadedSound& sound);
ExportResult exportSpatialWav(const LoadedSound& sound,
                              std::vector<SpatialSource> sources,
                              const SpatialSettings& settings);

}
