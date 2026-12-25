#include "spatialaudio.hpp"

#include "palette.hpp"

#include <algorithm>
#include <cmath>

namespace audioroll::gui {
namespace {

constexpr double degToRad = 3.14159265358979323846 / 180.0;

// Channel beds are mixed for an equidistant speaker ring; every speaker sits at the same radius so distance
// attenuation never changes the balance the mix engineer set.
constexpr double bedRadius = spatialBedRadius;
constexpr double heightElevation = 35.0; // ITU-R BS.2051 upper layer (30..55 degrees).

struct SpeakerSlot {
    QString name;
    SpatialPosition position;
    bool lfe = false;
};

// WAVE_FORMAT_EXTENSIBLE speaker bits (also ffmpeg's native channel order).
enum SpeakerBit : std::uint32_t {
    FL = 1u << 0, FR = 1u << 1, FC = 1u << 2, LFE = 1u << 3, BL = 1u << 4, BR = 1u << 5,
    FLC = 1u << 6, FRC = 1u << 7, BC = 1u << 8, SL = 1u << 9, SR = 1u << 10, TC = 1u << 11,
    TFL = 1u << 12, TFC = 1u << 13, TFR = 1u << 14, TBL = 1u << 15, TBC = 1u << 16, TBR = 1u << 17,
    KnownSpeakers = (1u << 18) - 1u,
};

// ffmpeg's default layout for a channel count (av_channel_layout_default), used when a stream declares none.
std::uint32_t defaultMask(unsigned channels) {
    switch (channels) {
    case 1: return FC;
    case 2: return FL | FR;
    case 3: return FL | FR | FC;
    case 4: return FL | FR | BL | BR;                         // quad
    case 5: return FL | FR | FC | BL | BR;                    // 5.0
    case 6: return FL | FR | FC | LFE | SL | SR;              // 5.1(side)
    case 7: return FL | FR | FC | LFE | BC | SL | SR;         // 6.1
    case 8: return FL | FR | FC | LFE | BL | BR | SL | SR;    // 7.1
    default: return 0;
    }
}

int popcount(std::uint32_t v) {
    int n = 0;
    for (; v; v &= v - 1) ++n;
    return n;
}

// Maps each channel to the speaker its stream declares, at ITU-R BS.775 / BS.2051 reference angles. A lone pair of
// surrounds (5.1 "side" or "back") sits at the 5.1 surround angle of +-110; with both pairs present (7.1) the sides
// move to +-90 and the backs to +-150.
std::vector<SpeakerSlot> speakerLayout(unsigned channels, std::uint32_t mask) {
    std::vector<SpeakerSlot> speakers;
    if (channels == 0) return speakers;
    mask &= KnownSpeakers;
    if (popcount(mask) != int(channels)) mask = defaultMask(channels);
    if (mask == 0) {
        for (unsigned c = 0; c < channels; ++c) {
            const double t = static_cast<double>(c) / static_cast<double>(channels);
            speakers.push_back({QStringLiteral("Channel %1").arg(c + 1), {-180.0 + t * 360.0, 0.0, bedRadius}, false});
        }
        return speakers;
    }

    const bool sides = (mask & (SL | SR)) != 0;
    const bool backs = (mask & (BL | BR)) != 0;
    const bool bothPairs = sides && backs;
    const bool stereo = mask == (FL | FR);
    for (unsigned bit = 0; bit < 18; ++bit) {
        if (!(mask & (1u << bit))) continue;
        SpeakerSlot slot;
        slot.position.distance = bedRadius;
        const auto set = [&](const char* name, double az, double el = 0.0) {
            slot.name = QString::fromLatin1(name);
            slot.position.azimuthDeg = az;
            slot.position.elevationDeg = el;
        };
        switch (1u << bit) {
        case FL: set(stereo ? "Left" : "Front Left", -30.0); break;
        case FR: set(stereo ? "Right" : "Front Right", 30.0); break;
        case FC: set(channels == 1 ? "Mono" : "Center", 0.0); break;
        case LFE: set("LFE", 0.0); slot.lfe = true; break;
        case BL: bothPairs ? set("Back Left", -150.0) : set("Surround Left", -110.0); break;
        case BR: bothPairs ? set("Back Right", 150.0) : set("Surround Right", 110.0); break;
        case FLC: set("Front Left Center", -15.0); break;
        case FRC: set("Front Right Center", 15.0); break;
        case BC: set("Back Center", 180.0); break;
        case SL: bothPairs ? set("Side Left", -90.0) : set("Surround Left", -110.0); break;
        case SR: bothPairs ? set("Side Right", 90.0) : set("Surround Right", 110.0); break;
        case TC: set("Top Center", 0.0, 85.0); break;
        case TFL: set("Top Front Left", -30.0, heightElevation); break;
        case TFC: set("Top Front Center", 0.0, heightElevation); break;
        case TFR: set("Top Front Right", 30.0, heightElevation); break;
        case TBL: set("Top Back Left", -135.0, heightElevation); break;
        case TBC: set("Top Back Center", 180.0, heightElevation); break;
        case TBR: set("Top Back Right", 135.0, heightElevation); break;
        }
        speakers.push_back(std::move(slot));
    }
    return speakers;
}

// Stereo placement for the creative Layout presets (the original mix uses the +-30 degree reference pair).
SpatialPosition stereoPresetPosition(unsigned channel, SpatialPreset preset) {
    const double angle = preset == SpatialPreset::Wide360 ? 60.0
                         : preset == SpatialPreset::StudioMonitors ? 30.0
                         : 40.0;
    const double dist = preset == SpatialPreset::StudioMonitors ? 1.5 : 1.7;
    return {channel == 0 ? -angle : angle, 0.0, dist};
}

// Builds one source per channel of an interleaved PCM buffer, placed per `mask` (or a preset for plain stereo).
void addChannelSources(std::vector<SpatialSource>& sources,
                       const std::int16_t* samples,
                       std::uint64_t frames,
                       unsigned channels,
                       std::uint32_t mask,
                       SpatialPreset preset,
                       bool originalMix,
                       bool stemColors) {
    const auto speakers = speakerLayout(channels, mask);
    sources.reserve(sources.size() + speakers.size());
    for (unsigned c = 0; c < speakers.size(); ++c) {
        SpatialSource src;
        src.id = c;
        src.name = speakers[c].name;
        src.color = stemColors ? trackColor(c)
                               : (c == 0 ? QColor(QStringLiteral("#6fe3d4")) : QColor(QStringLiteral("#ffd15c")));
        src.lfe = speakers[c].lfe;
        src.layoutPosition = speakers[c].position;
        src.position = (channels == 2 && !originalMix) ? stereoPresetPosition(c, preset) : src.layoutPosition;
        src.samples = samples;
        src.frames = frames;
        src.stride = channels;
        src.offset = c;
        sources.push_back(std::move(src));
    }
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

std::vector<SpatialSource> buildSpatialSources(const LoadedSound& sound, SpatialPreset preset, bool originalMix) {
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
                sources.push_back(std::move(src));
            }
            attachStems(sources, sound.midiStems);
            positionMidiSources(sources, preset);
            for (auto& src : sources) src.layoutPosition = src.position;
            return sources;
        }
        // Fallback if stems weren't populated: treat stereo PCM as L/R virtual monitors.
        addChannelSources(sources, sound.pcm.data(), sound.pcm.size() / 2, 2, 0, preset, false, false);
        return sources;
    }

    if (sound.decoded && sound.decoded->channels > 0 && !sound.decoded->pcm.empty()) {
        const unsigned ch = sound.decoded->channels;
        addChannelSources(sources, sound.decoded->pcm.data(), sound.decoded->pcm.size() / ch, ch,
                          sound.decoded->channelMask, preset, originalMix, true);
        return sources;
    }

    if (!sound.pcm.empty()) {
        addChannelSources(sources, sound.pcm.data(), sound.pcm.size() / 2, 2, 0, preset, originalMix, true);
    }
    return sources;
}

bool needsStems(const std::vector<SpatialSource>& sources) {
    return std::any_of(sources.begin(), sources.end(), [](const auto& s) { return !s.samples; });
}

void attachStems(std::vector<SpatialSource>& sources, const std::vector<MidiStem>& stems) {
    for (auto& src : sources) {
        const auto stem = std::find_if(stems.begin(), stems.end(), [&](const auto& s) { return s.track == src.id; });
        if (stem == stems.end() || !stem->mono) continue;
        src.stem = stem->mono;
        src.samples = src.stem->data();
        src.frames = src.stem->size();
        src.stride = 1;
        src.offset = 0;
    }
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
    // Plain stereo follows the preset; multichannel beds always keep the speaker layout their stream declares.
    const auto count = static_cast<unsigned>(sources.size());
    for (unsigned i = 0; i < count; ++i) {
        sources[i].position = count == 2 ? stereoPresetPosition(i, preset) : sources[i].layoutPosition;
    }
}

void applyOriginalLayout(std::vector<SpatialSource>& sources) {
    for (auto& src : sources) src.position = src.layoutPosition;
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
                                       const SpatialSettings&, double, std::vector<std::int16_t>&, QString& error,
                                       const std::atomic<bool>*) {
    error = QStringLiteral("Spatial audio rendering requires macOS AVFoundation.");
    return false;
}
bool SpatialAudioEngine::renderOfflineSurround(const LoadedSound&, const std::vector<SpatialSource>&,
                                               const SpatialSettings&, double, std::vector<float>&, QString& error) {
    error = QStringLiteral("Spatial audio rendering requires macOS AVFoundation.");
    return false;
}
#endif

}
