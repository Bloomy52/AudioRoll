#include "spatialaudio.hpp"

#include "palette.hpp"

#include <algorithm>
#include <cmath>

namespace audioroll::gui {
namespace {

constexpr double degToRad = 3.14159265358979323846 / 180.0;

QString channelRoleName(unsigned channel, unsigned totalChannels) {
    if (totalChannels == 1) return QStringLiteral("Mono");
    if (totalChannels == 2) return channel == 0 ? QStringLiteral("Left") : QStringLiteral("Right");
    if (totalChannels == 3) {
        constexpr const char* names[] = {"Left", "Right", "Center"};
        return QString::fromLatin1(names[channel]);
    }
    if (totalChannels == 4) {
        constexpr const char* names[] = {"Front Left", "Front Right", "Rear Left", "Rear Right"};
        return QString::fromLatin1(names[channel]);
    }
    if (totalChannels == 6) {
        constexpr const char* names[] = {"Front Left", "Front Right", "Center", "LFE", "Surround Left", "Surround Right"};
        return QString::fromLatin1(names[channel]);
    }
    if (totalChannels == 8) {
        constexpr const char* names[] = {"Front Left", "Front Right", "Center", "LFE",
                                         "Back Left",  "Back Right",  "Side Left", "Side Right"};
        return QString::fromLatin1(names[channel]);
    }
    return QStringLiteral("Channel %1").arg(channel + 1);
}

SpatialPosition surroundPosition(unsigned channel, unsigned totalChannels, SpatialPreset preset) {
    if (totalChannels == 1) return {0.0, 0.0, 1.6};
    if (totalChannels == 2) {
        const double angle = preset == SpatialPreset::Wide360 ? 60.0
                             : preset == SpatialPreset::StudioMonitors ? 30.0
                             : 40.0;
        const double dist = preset == SpatialPreset::StudioMonitors ? 1.5 : 1.7;
        return {channel == 0 ? -angle : angle, 0.0, dist};
    }
    if (totalChannels == 3) {
        constexpr double az[] = {-35.0, 35.0, 0.0};
        return {az[channel], 0.0, 1.8};
    }
    if (totalChannels == 4) {
        constexpr double az[] = {-45.0, 45.0, -135.0, 135.0};
        return {az[channel], 0.0, 1.8};
    }
    if (totalChannels == 6) {
        constexpr double az[] = {-30.0, 30.0, 0.0, 0.0, -110.0, 110.0};
        constexpr double el[] = {0.0, 0.0, 0.0, -15.0, 0.0, 0.0};
        constexpr double d[] = {1.8, 1.8, 1.7, 1.6, 1.9, 1.9};
        return {az[channel], el[channel], d[channel]};
    }
    if (totalChannels == 8) {
        constexpr double az[] = {-30.0, 30.0, 0.0, 0.0, -150.0, 150.0, -90.0, 90.0};
        constexpr double el[] = {0.0, 0.0, 0.0, -15.0, 0.0, 0.0, 0.0, 0.0};
        constexpr double d[] = {1.8, 1.8, 1.7, 1.6, 2.0, 2.0, 1.85, 1.85};
        return {az[channel], el[channel], d[channel]};
    }
    const double t = static_cast<double>(channel) / static_cast<double>(totalChannels);
    return {-180.0 + t * 360.0, 0.0, 1.9};
}

void positionMidiSources(std::vector<SpatialSource>& sources, SpatialPreset preset) {
    if (sources.empty()) return;
    if (preset == SpatialPreset::StudioMonitors) {
        const std::size_t n = sources.size();
        for (std::size_t i = 0; i < n; ++i) {
            const double t = n == 1 ? 0.5 : static_cast<double>(i) / static_cast<double>(n - 1);
            const double az = -35.0 + t * 70.0;
            sources[i].position = {az, 0.0, 1.6};
        }
        return;
    }

    std::vector<std::size_t> melodic;
    std::vector<std::size_t> drums;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (sources[i].percussion) drums.push_back(i);
        else melodic.push_back(i);
    }

    for (std::size_t j = 0; j < drums.size(); ++j) {
        const double t = drums.size() <= 1 ? 0.0
                                           : (static_cast<double>(j) / static_cast<double>(drums.size() - 1) - 0.5) * 2.0;
        const double az = preset == SpatialPreset::Wide360 ? t * 35.0 : t * 20.0;
        sources[drums[j]].position = {az, -6.0, 2.2};
    }

    const std::size_t m = melodic.size();
    if (m == 1) {
        sources[melodic[0]].position = {0.0, 0.0, 1.6};
        return;
    }

    for (std::size_t j = 0; j < m; ++j) {
        const double u = static_cast<double>(j) / static_cast<double>(m - 1); // 0..1
        if (preset == SpatialPreset::Wide360) {
            // Distribute around the listener (-150..+150) with alternating L/R symmetry.
            const std::size_t slot = (j % 2 == 0) ? (j / 2) : (m - 1 - j / 2);
            const double s = static_cast<double>(slot) / static_cast<double>(m - 1);
            const double az = -145.0 + s * 290.0;
            const double el = ((j % 3) == 1) ? 10.0 : ((j % 3) == 2 ? -5.0 : 0.0);
            sources[melodic[j]].position = {az, el, 1.85};
        } else {
            // StageArc: sweep across the front stage (-70..+70) with gentle depth curvature.
            const std::size_t slot = (j % 2 == 0) ? (j / 2) : (m - 1 - j / 2);
            const double s = static_cast<double>(slot) / static_cast<double>(m - 1);
            const double az = -70.0 + s * 140.0;
            const double dist = 1.6 + 0.45 * std::abs(u - 0.5) * 2.0;
            const double el = (j % 2 == 0) ? 4.0 : -2.0;
            sources[melodic[j]].position = {az, el, dist};
        }
    }
}

} // namespace

SpatialCartesian toCartesian(const SpatialPosition& pos, double spread) {
    const double clampedSpread = std::clamp(spread, 0.1, 2.5);
    const double az = std::clamp(pos.azimuthDeg * clampedSpread, -180.0, 180.0) * degToRad;
    const double el = std::clamp(pos.elevationDeg, -85.0, 85.0) * degToRad;
    const double d = std::clamp(pos.distance, 0.3, 8.0);
    const double horiz = d * std::cos(el);
    return {
        static_cast<float>(horiz * std::sin(az)),
        static_cast<float>(d * std::sin(el)),
        static_cast<float>(-horiz * std::cos(az)),
    };
}

std::vector<SpatialSource> buildSpatialSources(const LoadedSound& sound, SpatialPreset preset) {
    std::vector<SpatialSource> sources;
    if (sound.kind == MediaKind::Midi) {
        if (!sound.midiStems.empty()) {
            sources.reserve(sound.midiStems.size());
            for (const auto& stem : sound.midiStems) {
                SpatialSource src;
                src.id = stem.track;
                src.name = QString::fromStdString(stem.name);
                src.color = trackColor(stem.track);
                src.percussion = stem.percussion;
                src.samples = stem.mono.data();
                src.frames = stem.mono.size();
                src.stride = 1;
                src.offset = 0;
                sources.push_back(std::move(src));
            }
            positionMidiSources(sources, preset);
            return sources;
        }
        // Fallback if stems weren't populated: treat stereo PCM as L/R virtual monitors.
        const std::uint64_t frames = sound.pcm.size() / 2;
        for (unsigned c = 0; c < 2; ++c) {
            SpatialSource src;
            src.id = c;
            src.name = channelRoleName(c, 2);
            src.color = c == 0 ? QColor(QStringLiteral("#6fe3d4")) : QColor(QStringLiteral("#ffd15c"));
            src.position = surroundPosition(c, 2, preset);
            src.samples = sound.pcm.data();
            src.frames = frames;
            src.stride = 2;
            src.offset = c;
            sources.push_back(std::move(src));
        }
        return sources;
    }

    if (sound.decoded && sound.decoded->channels > 0 && !sound.decoded->pcm.empty()) {
        const unsigned ch = sound.decoded->channels;
        const std::uint64_t frames = sound.decoded->pcm.size() / ch;
        sources.reserve(ch);
        for (unsigned c = 0; c < ch; ++c) {
            SpatialSource src;
            src.id = c;
            src.name = channelRoleName(c, ch);
            src.color = trackColor(c);
            src.position = surroundPosition(c, ch, preset);
            src.samples = sound.decoded->pcm.data();
            src.frames = frames;
            src.stride = ch;
            src.offset = c;
            sources.push_back(std::move(src));
        }
        return sources;
    }

    if (!sound.pcm.empty()) {
        const std::uint64_t frames = sound.pcm.size() / 2;
        for (unsigned c = 0; c < 2; ++c) {
            SpatialSource src;
            src.id = c;
            src.name = channelRoleName(c, 2);
            src.color = trackColor(c);
            src.position = surroundPosition(c, 2, preset);
            src.samples = sound.pcm.data();
            src.frames = frames;
            src.stride = 2;
            src.offset = c;
            sources.push_back(std::move(src));
        }
    }
    return sources;
}

void applySpatialPreset(std::vector<SpatialSource>& sources, MediaKind kind, SpatialPreset preset) {
    if (kind == MediaKind::Midi && sources.size() > 1) {
        const bool anyPercussion = std::any_of(sources.begin(), sources.end(), [](const auto& s) { return s.percussion; });
        const bool looksLikeTrackStems = anyPercussion || sources.size() > 2 ||
                                         (sources.front().name != QStringLiteral("Left"));
        if (looksLikeTrackStems) {
            positionMidiSources(sources, preset);
            return;
        }
    }
    const auto count = static_cast<unsigned>(sources.size());
    for (unsigned i = 0; i < count; ++i) {
        sources[i].position = surroundPosition(i, count, preset);
    }
}

#ifndef Q_OS_MACOS
struct SpatialAudioEngine::Impl {};

bool SpatialAudioEngine::isSupported() noexcept { return false; }
bool SpatialAudioEngine::isHeadTrackingSupported() noexcept { return false; }
SpatialAudioEngine::SpatialAudioEngine() = default;
SpatialAudioEngine::~SpatialAudioEngine() = default;
bool SpatialAudioEngine::prepare(const std::shared_ptr<const LoadedSound>&, std::vector<SpatialSource>,
                                 const SpatialSettings&, QString& error) {
    error = QStringLiteral("Spatial audio rendering requires macOS AVFoundation.");
    return false;
}
bool SpatialAudioEngine::start() { return false; }
void SpatialAudioEngine::pause() {}
void SpatialAudioEngine::stop() {}
void SpatialAudioEngine::seek(std::uint64_t) {}
void SpatialAudioEngine::setRepeat(bool) {}
void SpatialAudioEngine::setGain(double) {}
void SpatialAudioEngine::setVolume(double) {}
void SpatialAudioEngine::updateSettings(const SpatialSettings&) {}
void SpatialAudioEngine::updateSourcePosition(int, const SpatialPosition&) {}
void SpatialAudioEngine::updateSourceMuted(int, bool) {}
bool SpatialAudioEngine::isRunning() const noexcept { return false; }
bool SpatialAudioEngine::atEnd() const noexcept { return true; }
std::uint64_t SpatialAudioEngine::frames() const noexcept { return 0; }
std::uint64_t SpatialAudioEngine::position() const noexcept { return 0; }
double SpatialAudioEngine::audibleFrame() const noexcept { return 0.0; }
double SpatialAudioEngine::guard() const noexcept { return 1.0; }
bool SpatialAudioEngine::renderOffline(const LoadedSound&, const std::vector<SpatialSource>&,
                                       const SpatialSettings&, double, std::vector<std::int16_t>&, QString& error) {
    error = QStringLiteral("Spatial audio rendering requires macOS AVFoundation.");
    return false;
}
#endif

}
