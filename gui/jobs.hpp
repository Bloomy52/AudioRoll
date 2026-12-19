#pragma once

#include "ffmpeg_audio.hpp"
#include "library.hpp"
#include "midi_synth.hpp"
#include "rollhints.hpp"
#include "sequence.hpp"

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace audioroll::gui {

// The vocal stem of one loaded sound (see stem_separator.hpp), kept once separated so the analysis can run again
// without separating again. Shared by a sound's copies and gone with the sound.
struct StemSlot {
    std::mutex mutex;
    std::shared_ptr<const std::vector<std::int16_t>> vocals;
};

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
    std::shared_ptr<StemSlot> stem = std::make_shared<StemSlot>();
    std::shared_ptr<const DecodedAudio> decoded;
    std::optional<SampleLoop> loop;
    std::vector<std::string> diagnostics;
    std::optional<SequencePlan> plan; // Standalone MIDI files only.
    std::vector<MidiStem> midiStems;  // Per-track mono stems for spatial MIDI rendering.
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

// Loads and decodes an audio/video file (via FFmpeg) or parses/synthesizes a MIDI file. Throws audioroll::Error.
LoadedSound loadSound(const MediaEntry& entry, unsigned channelPair = 0,
                      std::shared_ptr<const DecodedAudio> cachedDecoded = nullptr,
                      unsigned audioTrack = 0);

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

ExportResult exportWav(const LoadedSound& sound);
ExportResult exportSpatialWav(const LoadedSound& sound,
                              const std::vector<SpatialSource>& sources,
                              const SpatialSettings& settings);

}
