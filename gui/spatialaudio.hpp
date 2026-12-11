#pragma once

#include "jobs.hpp"

#include <QColor>
#include <QString>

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

SpatialCartesian toCartesian(const SpatialPosition& pos, double spread = 1.0);

struct SpatialSource {
    unsigned id = 0; // MIDI track index or audio channel index.
    QString name;
    QColor color;
    bool percussion = false;
    bool muted = false;
    SpatialPosition position;

    // Non-owning slice view into PCM16 samples owned by LoadedSound.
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

// Builds spatial sources and default 3D positions for `sound` under `preset`.
std::vector<SpatialSource> buildSpatialSources(const LoadedSound& sound, SpatialPreset preset);
// Updates the positions of `sources` in place according to `preset`.
void applySpatialPreset(std::vector<SpatialSource>& sources, MediaKind kind, SpatialPreset preset);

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
                              QString& error);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
