#pragma once

#include "jobs.hpp"

#include <QColor>
#include <QString>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace audioroll::gui {

enum class SpatialPreset {
    StageArc = 0,
    Wide360 = 1,
    StudioMonitors = 2,
};

enum class SpatialRoom {
    Dry = 0,
    Room = 1,
    Hall = 2,
    Cathedral = 3,
};

struct SpatialPosition {
    double azimuthDeg = 0.0;   // -180..180 (0 = front -Z, -90 = left -X, +90 = right +X)
    double elevationDeg = 0.0; // -45..60 (0 = ear level)
    double distance = 1.8;     // 0.5..5.0 meters
};

struct SpatialCartesian {
    float x = 0.0f;
    float y = 0.0f;
    float z = -1.8f;
};

// Radius of the speaker ring channel beds are placed on. It is also the distance attenuation reference, so a bed
// on its ring plays at unity gain, level-matched with the LFE channel (which bypasses the environment).
constexpr double spatialBedRadius = 1.8;

SpatialCartesian toCartesian(const SpatialPosition& pos, double spread = 1.0);

struct SpatialSource {
    unsigned id = 0; // MIDI track index or audio channel index.
    QString name;
    QColor color;
    bool percussion = false;
    bool muted = false;
    // Low-frequency effects channel of a 5.1/7.1 bed: routed straight to the LFE output (live) or
    // mixed equally into both ears (binaural). It is never positioned, since LFE carries no direction.
    bool lfe = false;
    SpatialPosition position;
    // Speaker position the stream's channel layout declares for this channel (the original mix placement).
    SpatialPosition layoutPosition;

    // Slice view into PCM16 samples: a MIDI instrument's, kept alive by `stem` and null until rendered, or ones owned
    // by LoadedSound.
    std::shared_ptr<const std::vector<std::int16_t>> stem;
    const std::int16_t* samples = nullptr;
    std::uint64_t frames = 0;
    unsigned stride = 1;
    unsigned offset = 0;
};

struct SpatialSettings {
    SpatialPreset preset = SpatialPreset::StageArc;
    SpatialRoom room = SpatialRoom::Room;
    double spread = 1.0;
    bool headTracking = false;
};

// Builds spatial sources and default 3D positions for `sound`. Audio channels are placed at the speakers their
// stream's channel layout declares; with `originalMix` false, plain stereo follows `preset` instead.
std::vector<SpatialSource> buildSpatialSources(const LoadedSound& sound, SpatialPreset preset, bool originalMix = false);
// Updates the positions of `sources` in place according to `preset`.
// Whether these are MIDI instruments whose audio is still to be rendered, and handing it to them once it is.
bool needsStems(const std::vector<SpatialSource>& sources);
void attachStems(std::vector<SpatialSource>& sources, const std::vector<MidiStem>& stems);

void applySpatialPreset(std::vector<SpatialSource>& sources, MediaKind kind, SpatialPreset preset);
// Returns every source to the speaker position its stream declares.
void applyOriginalLayout(std::vector<SpatialSource>& sources);

// Settings that reproduce a channel bed as mixed: no added room, no widening.
inline SpatialSettings originalMixSettings(SpatialSettings settings) {
    settings.room = SpatialRoom::Dry;
    settings.spread = 1.0;
    return settings;
}

// Live AVFoundation (AVAudioEngine + AVAudioEnvironmentNode) spatial playback engine on macOS.
class SpatialAudioEngine {
public:
    static bool isSupported() noexcept;
    static bool isHeadTrackingSupported() noexcept;

    SpatialAudioEngine();
    ~SpatialAudioEngine();

    SpatialAudioEngine(const SpatialAudioEngine&) = delete;
    SpatialAudioEngine& operator=(const SpatialAudioEngine&) = delete;

    bool prepare(const std::shared_ptr<const LoadedSound>& sound,
                 std::vector<SpatialSource> sources,
                 const SpatialSettings& settings,
                 QString& error);

    bool start();
    void pause();
    void stop();
    void seek(std::uint64_t frame);

    void setRepeat(bool repeat);
    void setGain(double gain);     // Linear playback gain (autoVolume * clipGain).
    void setVolume(double volume); // Master volume 0..1.
    void updateSettings(const SpatialSettings& settings);
    void updateSourcePosition(int index, const SpatialPosition& position);
    void updateSourceMuted(int index, bool muted);

    bool isRunning() const noexcept;
    bool atEnd() const noexcept;
    std::uint64_t frames() const noexcept;
    std::uint64_t position() const noexcept;
    double audibleFrame() const noexcept;
    double guard() const noexcept;

    // Renders `sound` through AVAudioEnvironmentNode in offline manual-rendering mode to interleaved stereo PCM16.
    static bool renderOffline(const LoadedSound& sound,
                              const std::vector<SpatialSource>& sources,
                              const SpatialSettings& settings,
                              double gain,
                              std::vector<std::int16_t>& outStereo,
                              QString& error,
                              const std::atomic<bool>* cancel = nullptr);

    // Renders `sound` offline through the live playback graph into interleaved float 5.1
    // (L, R, C, LFE, Ls, Rs) — exactly the speaker feed macOS Spatial Audio receives during playback.
    static bool renderOfflineSurround(const LoadedSound& sound,
                                      const std::vector<SpatialSource>& sources,
                                      const SpatialSettings& settings,
                                      double gain,
                                      std::vector<float>& out51,
                                      QString& error);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
