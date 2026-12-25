#include "videoexporter.hpp"

#include "ffmpeg_audio.hpp"
#include "jobs.hpp"
#include "level.hpp"
#include "offscreenscene.hpp"
#include "studio.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QQuickItem>
#include <QRegularExpression>
#include <QSettings>
#include <QSysInfo>
#include <QTemporaryFile>
#include <QUuid>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>

namespace audioroll::gui {

namespace {

void quiet(QProcess& process) {
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#else
    Q_UNUSED(process)
#endif
}

bool replaceFile(const QString& from, const QString& to) {
    const auto aside = to + QLatin1Char('.') + QUuid::createUuid().toString(QUuid::Id128).left(8) + QStringLiteral(".old");
    const bool existed = QFile::exists(to);
    if (existed && !QFile::rename(to, aside)) return false;
    if (QFile::rename(from, to)) {
        if (existed) QFile::remove(aside);
        return true;
    }
    if (existed) QFile::rename(aside, to);
    return false;
}

bool isCancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(); }

bool runs(QProcess& process, const QString& program, const QStringList& arguments, const std::atomic<bool>* cancel) {
    constexpr int pollMs = 50, timeoutMs = 8000;
    if (isCancelled(cancel)) return false;
    QElapsedTimer waited;
    waited.start();
    process.start(program, arguments);
    while (!isCancelled(cancel) && waited.elapsed() < timeoutMs) {
        if (process.waitForFinished(pollMs)) return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
        if (process.state() == QProcess::NotRunning) return false; // It never started.
    }
    process.kill();
    process.waitForFinished(1000);
    return false;
}

struct EncoderCache {
    std::mutex mutex;
    QString ffmpegPath;
    QString listing;
    std::map<QString, bool> tested;
};

EncoderCache& encoderCache() {
    static EncoderCache cache;
    return cache;
}

bool isHardwareEncoderName(const QString& name) {
    return name.contains(QLatin1String("_videotoolbox")) || name.contains(QLatin1String("_nvenc")) ||
           name.contains(QLatin1String("_qsv")) || name.contains(QLatin1String("_amf")) ||
           name.contains(QLatin1String("_mf")) || name.contains(QLatin1String("_vaapi"));
}

QString probePixFmtFor(const QString& name) {
    if (name.contains(QLatin1String("videotoolbox"))) return QStringLiteral("nv12");
    if (name.startsWith(QLatin1String("prores"))) return QStringLiteral("yuv422p10le");
    return QStringLiteral("yuv420p");
}

bool probeVideoEncoder(const QString& ffmpeg, const QString& listing, const QString& name,
                       const std::atomic<bool>* cancel = nullptr) {
    if (!listing.contains(QRegularExpression(QStringLiteral(R"(\s%1\s)").arg(QRegularExpression::escape(name))))) {
        return false;
    }
    auto& cache = encoderCache();
    {
        std::lock_guard lock(cache.mutex);
        if (cache.ffmpegPath == ffmpeg) {
            const auto it = cache.tested.find(name);
            if (it != cache.tested.end()) return it->second;
        }
    }

    QProcess probe;
    quiet(probe);
    QStringList args{"-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i", "color=size=256x144:duration=0.1"};
    if (name.endsWith(QLatin1String("_vaapi"))) {
        args << "-vf" << "format=nv12,hwupload";
    } else {
        args << "-pix_fmt" << probePixFmtFor(name);
    }
    args << "-c:v" << name << "-f" << "null" << "-";
    const bool ok = runs(probe, ffmpeg, args, cancel);
    if (!ok && isCancelled(cancel)) return false; // Says nothing about the encoder, so it is not remembered.

    std::lock_guard lock(cache.mutex);
    if (cache.ffmpegPath == ffmpeg) cache.tested[name] = ok;
    return ok;
}

QString encoderListing(const QString& ffmpeg, const std::atomic<bool>* cancel = nullptr) {
    if (ffmpeg.isEmpty()) return {};
    auto& cache = encoderCache();
    {
        std::lock_guard lock(cache.mutex);
        if (cache.ffmpegPath == ffmpeg && !cache.listing.isEmpty()) return cache.listing;
    }
    QProcess process;
    quiet(process);
    if (!runs(process, ffmpeg, {"-hide_banner", "-encoders"}, cancel)) return {};
    const auto listing = QString::fromUtf8(process.readAllStandardOutput());
    std::lock_guard lock(cache.mutex);
    cache.ffmpegPath = ffmpeg;
    cache.listing = listing;
    cache.tested.clear();
    return listing;
}

QStringList hardwareCandidates(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::H264:
#ifdef Q_OS_MACOS
        return {"h264_videotoolbox", "h264_nvenc", "h264_qsv", "h264_amf", "h264_mf", "h264_vaapi"};
#else
        return {"h264_nvenc", "h264_qsv", "h264_amf", "h264_mf", "h264_vaapi", "h264_videotoolbox"};
#endif
    case VideoCodec::H265:
#ifdef Q_OS_MACOS
        return {"hevc_videotoolbox", "hevc_nvenc", "hevc_qsv", "hevc_amf", "hevc_mf", "hevc_vaapi"};
#else
        return {"hevc_nvenc", "hevc_qsv", "hevc_amf", "hevc_mf", "hevc_vaapi", "hevc_videotoolbox"};
#endif
    case VideoCodec::Av1:
#ifdef Q_OS_MACOS
        return {"av1_videotoolbox", "av1_nvenc", "av1_qsv", "av1_amf", "av1_vaapi"};
#else
        return {"av1_nvenc", "av1_qsv", "av1_amf", "av1_vaapi", "av1_videotoolbox"};
#endif
    case VideoCodec::ProRes:
        return {"prores_videotoolbox"};
    }
    return {};
}

QStringList softwareCandidates(VideoCodec codec) {
    switch (codec) {
    case VideoCodec::H264:
        return {"libx264", "libopenh264"};
    case VideoCodec::H265:
        return {"libx265"};
    case VideoCodec::Av1:
        return {"libsvtav1", "libaom-av1", "librav1e"};
    case VideoCodec::ProRes:
        return {"prores_ks", "prores_aw", "prores"};
    }
    return {};
}

QStringList audioCandidates(AudioCodec codec) {
    switch (codec) {
    case AudioCodec::Aac:
        return {"aac", "aac_at", "libfdk_aac"};
    case AudioCodec::Flac:
        return {"flac"};
    case AudioCodec::Alac:
        return {"alac", "alac_at"};
    case AudioCodec::Pcm:
        return {"pcm_s16le"};
    case AudioCodec::Mp3:
        return {"libmp3lame", "mp3_mf"};
    }
    return {};
}

int targetBitrateMbps(const QSize& size, int fps) {
    const long long pixels = static_cast<long long>(size.width()) * size.height();
    int base = 6;
    if (pixels >= 3840LL * 2160) base = 42;
    else if (pixels >= 2560LL * 1440) base = 22;
    else if (pixels >= 1920LL * 1080) base = 12;
    if (fps >= 100) base = static_cast<int>(std::lround(base * 1.75));
    else if (fps >= 50) base = static_cast<int>(std::lround(base * 1.4));
    return base;
}

}

struct VideoExporter::Queue {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<QByteArray> frames;
    bool closed = false;
    std::atomic<bool> cancelled{false}; // Set under the mutex, so no waiter misses it.

    bool waitForRoom(std::size_t limit, qint64 ms) {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, std::chrono::milliseconds(ms),
                                [&] { return frames.size() < limit || cancelled; }) && !cancelled;
    }
    void push(QByteArray frame) {
        { const std::lock_guard lock(mutex); frames.push_back(std::move(frame)); }
        changed.notify_all();
    }
    void close() {
        { const std::lock_guard lock(mutex); closed = true; }
        changed.notify_all();
    }
    void cancel() {
        { const std::lock_guard lock(mutex); cancelled = true; }
        changed.notify_all();
    }
    bool isCancelled() const { return cancelled; }
    QByteArray next() {
        QByteArray frame;
        {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] { return !frames.empty() || closed || cancelled; });
            if (cancelled || frames.empty()) return {};
            frame = std::move(frames.front());
            frames.pop_front();
        }
        changed.notify_all();
        return frame;
    }
};

struct VideoExporter::Outcome {
    bool started = false;
    int exitCode = -1;
    QString log;
    QString error; // Why it never got as far as ffmpeg.
    QString videoEncoder, audioEncoder;
};

// Copies of all the writer thread needs, so the window may change meanwhile.
struct VideoExporter::Job {
    VideoSettings settings;
    QString program, audioPath, partPath;
    bool nv12 = false;
    std::shared_ptr<const LoadedSound> sound;
    bool spatial = false;
    std::vector<SpatialSource> sources;
    SpatialSettings spatialSettings;
};

bool VideoExporter::prepare(Job& job, Queue& queue, Outcome& outcome) {
    bool isHardware = false;
    outcome.videoEncoder =
        pickVideoEncoder(job.program, job.settings.videoCodec, job.settings.hardwareAccel, isHardware, outcome.error,
                         &queue.cancelled);
    if (outcome.videoEncoder.isEmpty() || queue.isCancelled()) return false;
    outcome.audioEncoder = pickAudioEncoder(job.program, job.settings.audioCodec, outcome.error, &queue.cancelled);
    if (outcome.audioEncoder.isEmpty() || queue.isCancelled()) return false;

    const auto& sound = *job.sound;
    std::vector<std::int16_t> leveled;
    if (job.spatial) {
        renderMissingStems(sound, job.sources);
        QString error;
        if (!SpatialAudioEngine::renderOffline(sound, job.sources, job.spatialSettings, sound.clipGain, leveled, error,
                                               &queue.cancelled)) {
            outcome.error = tr("spatial audio render failed: %1").arg(error);
            return false;
        }
    } else if (sound.clipGain != 1.0) {
        leveled.reserve(sound.pcm.size());
        for (const auto sample : sound.pcm) leveled.push_back(scaleTo16(sample, sound.clipGain));
    }
    const auto& pcm = leveled.empty() ? sound.pcm : leveled;
    const auto bytes = qint64(pcm.size() * sizeof(std::int16_t));
    QFile audio(job.audioPath);
    if (!audio.open(QIODevice::WriteOnly) || audio.write(reinterpret_cast<const char*>(pcm.data()), bytes) != bytes ||
        !audio.flush()) {
        outcome.error = tr("could not write the audio to a temporary file: %1").arg(audio.errorString());
        return false;
    }
    return !queue.isCancelled();
}

VideoExporter::Outcome VideoExporter::runFfmpeg(Queue& queue, const QString& program, const QStringList& arguments) {
    Outcome outcome;
    QProcess process;
    quiet(process);
    process.setStandardOutputFile(QProcess::nullDevice());
    process.start(program, arguments);
    if (!process.waitForStarted(-1)) return outcome;
    outcome.started = true;
    const auto drain = [&] {
        outcome.log += QString::fromUtf8(process.readAllStandardError());
        if (outcome.log.size() > 4000) outcome.log = outcome.log.right(4000);
    };
    const auto ended = [&] {
        drain();
        outcome.exitCode = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
        return outcome;
    };
    const auto stop = [&] {
        process.kill();
        process.waitForFinished(-1);
        drain();
        outcome.exitCode = -1;
        return outcome;
    };
    constexpr int pollMs = 100;
    for (;;) {
        const auto frame = queue.next();
        if (queue.isCancelled()) return stop();
        if (frame.isNull()) break;
        if (process.write(frame) != frame.size()) return stop();
        while (process.bytesToWrite() > 0) {
            if (queue.isCancelled()) return stop();
            if (!process.waitForBytesWritten(pollMs) && process.state() != QProcess::Running) {
                ended();
                if (outcome.exitCode == 0) outcome.exitCode = -1;
                return outcome;
            }
        }
        drain();
    }
    process.closeWriteChannel();
    while (!process.waitForFinished(pollMs)) {
        if (process.state() == QProcess::NotRunning) break;
        if (queue.isCancelled()) return stop();
    }
    return ended();
}

VideoExporter::VideoExporter(QQmlEngine& engine, QObject* parent) : QObject(parent), engine_(engine) {}

VideoExporter::~VideoExporter() {
    if (!running_) return;
    queue_->cancel();
    writer_.join();
    QFile::remove(partPath_);
}

QString VideoExporter::findFfmpeg() {
    return findFfmpegExecutable();
}

QString VideoExporter::containerId(VideoContainer c) {
    switch (c) {
    case VideoContainer::Mp4: return QStringLiteral("mp4");
    case VideoContainer::Mkv: return QStringLiteral("mkv");
    case VideoContainer::Mov: return QStringLiteral("mov");
    }
    return QStringLiteral("mp4");
}

QString VideoExporter::containerExtension(VideoContainer c) { return containerId(c); }

QString VideoExporter::containerMuxer(VideoContainer c) {
    switch (c) {
    case VideoContainer::Mp4: return QStringLiteral("mp4");
    case VideoContainer::Mkv: return QStringLiteral("matroska");
    case VideoContainer::Mov: return QStringLiteral("mov");
    }
    return QStringLiteral("mp4");
}

QString VideoExporter::videoCodecId(VideoCodec c) {
    switch (c) {
    case VideoCodec::H264: return QStringLiteral("h264");
    case VideoCodec::H265: return QStringLiteral("h265");
    case VideoCodec::Av1: return QStringLiteral("av1");
    case VideoCodec::ProRes: return QStringLiteral("prores");
    }
    return QStringLiteral("h264");
}

QString VideoExporter::audioCodecId(AudioCodec c) {
    switch (c) {
    case AudioCodec::Aac: return QStringLiteral("aac");
    case AudioCodec::Flac: return QStringLiteral("flac");
    case AudioCodec::Alac: return QStringLiteral("alac");
    case AudioCodec::Pcm: return QStringLiteral("pcm");
    case AudioCodec::Mp3: return QStringLiteral("mp3");
    }
    return QStringLiteral("aac");
}

QString VideoExporter::hardwareAccelId(HardwareAccel h) {
    switch (h) {
    case HardwareAccel::Auto: return QStringLiteral("auto");
    case HardwareAccel::Hardware: return QStringLiteral("hardware");
    case HardwareAccel::Software: return QStringLiteral("software");
    }
    return QStringLiteral("auto");
}

bool VideoExporter::parseContainer(const QString& id, VideoContainer& out) {
    const auto lower = id.trimmed().toLower();
    if (lower == QLatin1String("mp4")) { out = VideoContainer::Mp4; return true; }
    if (lower == QLatin1String("mkv") || lower == QLatin1String("matroska")) { out = VideoContainer::Mkv; return true; }
    if (lower == QLatin1String("mov")) { out = VideoContainer::Mov; return true; }
    return false;
}

bool VideoExporter::parseVideoCodec(const QString& id, VideoCodec& out) {
    const auto lower = id.trimmed().toLower();
    if (lower == QLatin1String("h264") || lower == QLatin1String("avc") || lower == QLatin1String("x264")) {
        out = VideoCodec::H264;
        return true;
    }
    if (lower == QLatin1String("h265") || lower == QLatin1String("hevc") || lower == QLatin1String("x265")) {
        out = VideoCodec::H265;
        return true;
    }
    if (lower == QLatin1String("av1")) { out = VideoCodec::Av1; return true; }
    if (lower == QLatin1String("prores")) { out = VideoCodec::ProRes; return true; }
    return false;
}

bool VideoExporter::parseAudioCodec(const QString& id, AudioCodec& out) {
    const auto lower = id.trimmed().toLower();
    if (lower == QLatin1String("aac")) { out = AudioCodec::Aac; return true; }
    if (lower == QLatin1String("flac")) { out = AudioCodec::Flac; return true; }
    if (lower == QLatin1String("alac")) { out = AudioCodec::Alac; return true; }
    if (lower == QLatin1String("pcm") || lower == QLatin1String("pcm_s16le") || lower == QLatin1String("wav")) {
        out = AudioCodec::Pcm;
        return true;
    }
    if (lower == QLatin1String("mp3")) { out = AudioCodec::Mp3; return true; }
    return false;
}

bool VideoExporter::parseHardwareAccel(const QString& id, HardwareAccel& out) {
    const auto lower = id.trimmed().toLower();
    if (lower == QLatin1String("auto")) { out = HardwareAccel::Auto; return true; }
    if (lower == QLatin1String("hardware") || lower == QLatin1String("hw")) { out = HardwareAccel::Hardware; return true; }
    if (lower == QLatin1String("software") || lower == QLatin1String("sw")) { out = HardwareAccel::Software; return true; }
    return false;
}

bool VideoExporter::isVideoCodecSupportedInContainer(VideoCodec video, VideoContainer container) {
    switch (container) {
    case VideoContainer::Mp4:
        return video == VideoCodec::H264 || video == VideoCodec::H265 || video == VideoCodec::Av1;
    case VideoContainer::Mkv:
        return true;
    case VideoContainer::Mov:
        return video == VideoCodec::H264 || video == VideoCodec::H265 || video == VideoCodec::ProRes;
    }
    return false;
}

bool VideoExporter::isAudioCodecSupportedInContainer(AudioCodec audio, VideoContainer container) {
    switch (container) {
    case VideoContainer::Mp4:
        return audio == AudioCodec::Aac || audio == AudioCodec::Flac ||
               audio == AudioCodec::Alac || audio == AudioCodec::Mp3;
    case VideoContainer::Mkv:
        return audio == AudioCodec::Aac || audio == AudioCodec::Flac ||
               audio == AudioCodec::Pcm || audio == AudioCodec::Mp3;
    case VideoContainer::Mov:
        return audio == AudioCodec::Aac || audio == AudioCodec::Alac || audio == AudioCodec::Pcm ||
               audio == AudioCodec::Flac || audio == AudioCodec::Mp3;
    }
    return false;
}

bool VideoExporter::validateSettings(const VideoSettings& settings, QString& error) {
    if (settings.size.width() < 64 || settings.size.height() < 64 ||
        settings.size.width() % 2 != 0 || settings.size.height() % 2 != 0) {
        error = tr("video resolution must use even dimensions of at least 64x64");
        return false;
    }
    if (settings.fps < 1 || settings.fps > 240) {
        error = tr("frame rate must be between 1 and 240 fps");
        return false;
    }
    if (!isVideoCodecSupportedInContainer(settings.videoCodec, settings.container)) {
        error = tr("video codec %1 is not supported inside %2")
                    .arg(videoCodecId(settings.videoCodec).toUpper(), containerId(settings.container).toUpper());
        return false;
    }
    if (!isAudioCodecSupportedInContainer(settings.audioCodec, settings.container)) {
        error = tr("audio codec %1 is not supported inside %2")
                    .arg(audioCodecId(settings.audioCodec).toUpper(), containerId(settings.container).toUpper());
        return false;
    }
    return true;
}

QString VideoExporter::pickVideoEncoder(const QString& ffmpeg, VideoCodec codec, HardwareAccel accel,
                                        bool& isHardware, QString& error, const std::atomic<bool>* cancel) {
    isHardware = false;
    const auto listing = encoderListing(ffmpeg, cancel);
    if (listing.isEmpty()) {
        error = tr("could not query ffmpeg encoders");
        return {};
    }

    QStringList candidates;
    const auto hw = hardwareCandidates(codec);
    const auto sw = softwareCandidates(codec);
    if (accel == HardwareAccel::Hardware) {
        candidates = hw;
    } else if (accel == HardwareAccel::Software) {
        candidates = sw;
    } else {
        // Auto: prefer VideoToolbox on macOS for H.264/H.265/ProRes, and prefer libx264 on non-macOS before HW,
        // matching NWSS's quality/speed tuning while honoring HW when available for HEVC/AV1.
#ifdef Q_OS_MACOS
        candidates = hw + sw;
#else
        if (codec == VideoCodec::H264) candidates = sw + hw;
        else candidates = hw + sw;
#endif
    }

    for (const auto& name : candidates) {
        if (isCancelled(cancel)) break;
        if (probeVideoEncoder(ffmpeg, listing, name, cancel)) {
            isHardware = isHardwareEncoderName(name);
            return name;
        }
    }

    if (accel == HardwareAccel::Hardware) {
        error = tr("no working hardware encoder is available for %1").arg(videoCodecId(codec).toUpper());
    } else {
        error = tr("this ffmpeg has no working %1 encoder").arg(videoCodecId(codec).toUpper());
    }
    return {};
}

QString VideoExporter::pickAudioEncoder(const QString& ffmpeg, AudioCodec codec, QString& error,
                                        const std::atomic<bool>* cancel) {
    const auto listing = encoderListing(ffmpeg, cancel);
    if (listing.isEmpty()) {
        error = tr("could not query ffmpeg encoders");
        return {};
    }
    for (const auto& name : audioCandidates(codec)) {
        if (listing.contains(QRegularExpression(QStringLiteral(R"(\s%1\s)").arg(QRegularExpression::escape(name))))) {
            return name;
        }
    }
    error = tr("this ffmpeg has no %1 audio encoder").arg(audioCodecId(codec).toUpper());
    return {};
}

bool VideoExporter::hasHardwareEncoder(const QString& ffmpeg, VideoCodec codec) {
    if (ffmpeg.isEmpty()) return false;
    const auto listing = encoderListing(ffmpeg);
    if (listing.isEmpty()) return false;
    for (const auto& name : hardwareCandidates(codec)) {
        if (probeVideoEncoder(ffmpeg, listing, name)) return true;
    }
    return false;
}

QStringList VideoExporter::buildFfmpegArgs(const VideoSettings& settings, const QString& videoEncoder,
                                           const QString& audioEncoder, bool nv12Input, unsigned audioRate,
                                           const QString& audioPath, const QString& outputPath) {
    const auto size = QStringLiteral("%1x%2").arg(settings.size.width()).arg(settings.size.height());
    QStringList arguments{"-y", "-hide_banner", "-loglevel", "error",
                          "-f", "rawvideo", "-pixel_format", nv12Input ? "nv12" : "rgba", "-video_size", size,
                          "-framerate", QString::number(settings.fps), "-i", "pipe:0",
                          "-f", "s16le", "-ar", QString::number(audioRate), "-ac", "2", "-i", audioPath,
                          "-c:v", videoEncoder};

    if (nv12Input && settings.videoCodec != VideoCodec::ProRes) {
        arguments << "-vf" << "setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709:range=tv";
    }

    const int mbps = targetBitrateMbps(settings.size, settings.fps);
    const auto bitrate = QStringLiteral("%1M").arg(mbps);

    if (videoEncoder == QLatin1String("libx264")) {
        arguments << "-pix_fmt" << "yuv420p" << "-preset" << "veryfast" << "-crf" << "16";
    } else if (videoEncoder == QLatin1String("libx265")) {
        arguments << "-pix_fmt" << "yuv420p" << "-preset" << "fast" << "-crf" << "20";
        if (settings.container == VideoContainer::Mp4 || settings.container == VideoContainer::Mov) {
            arguments << "-tag:v" << "hvc1";
        }
    } else if (videoEncoder == QLatin1String("h264_videotoolbox") ||
               videoEncoder == QLatin1String("hevc_videotoolbox")) {
        arguments << "-pix_fmt" << "nv12";
        if (QSysInfo::currentCpuArchitecture() == QLatin1String("arm64")) arguments << "-q:v" << "65";
        else arguments << "-b:v" << bitrate;
        if (videoEncoder == QLatin1String("hevc_videotoolbox") &&
            (settings.container == VideoContainer::Mp4 || settings.container == VideoContainer::Mov)) {
            arguments << "-tag:v" << "hvc1";
        }
    } else if (videoEncoder == QLatin1String("libsvtav1")) {
        arguments << "-pix_fmt" << "yuv420p" << "-preset" << "8" << "-crf" << "24";
    } else if (videoEncoder == QLatin1String("libaom-av1")) {
        arguments << "-pix_fmt" << "yuv420p" << "-cpu-used" << "6" << "-crf" << "26" << "-b:v" << "0";
    } else if (videoEncoder.startsWith(QLatin1String("prores"))) {
        arguments << "-pix_fmt" << "yuv422p10le" << "-profile:v" << "2";
    } else {
        arguments << "-pix_fmt" << "yuv420p" << "-b:v" << bitrate;
    }

    arguments << "-c:a" << audioEncoder;
    if (settings.audioCodec == AudioCodec::Aac || settings.audioCodec == AudioCodec::Mp3) {
        arguments << "-b:a" << "192k";
    }

    if (settings.container == VideoContainer::Mp4 || settings.container == VideoContainer::Mov) {
        arguments << "-movflags" << "+faststart";
    }

    arguments << "-f" << containerMuxer(settings.container) << outputPath;
    return arguments;
}

bool VideoExporter::start(Studio& studio, const QString& path, const VideoSettings& settings, QString& error) {
    if (running_) {
        error = tr("a video is already being rendered");
        return false;
    }
    if (!validateSettings(settings, error)) {
        return false;
    }
    const auto sound = studio.sound();
    if (!sound || sound->pcm.empty() || sound->rate == 0) {
        error = tr("there is no sound to film");
        return false;
    }
    const bool sequence = studio.currentKind() == QLatin1String("midi") || studio.usingMidi();
    if (sequence ? studio.plan() == nullptr : !studio.spectrogram() || studio.analysing()) {
        error = sequence ? tr("this MIDI has no notes") : tr("wait for the audio analysis to finish");
        return false;
    }
    const auto program = findFfmpeg();
    if (program.isEmpty()) {
        error = tr("ffmpeg was not found. Install it (for example `brew install ffmpeg` or `winget install ffmpeg`) "
                   "or set AUDIOROLL_FFMPEG to its path");
        return false;
    }

    auto scene = std::make_unique<OffscreenScene>(engine_, settings.size);
    const auto percussion = QSettings().value(QStringLiteral("StreamStage/showPercussion"), true).toBool();
    const auto contours = QSettings().value(QStringLiteral("StreamStage/showContours"), true).toBool();
    if (!scene->load(QStringLiteral("AudioRoll"), QStringLiteral("ExportScene"),
                     {{"studio", QVariant::fromValue(&studio)},
                      {"sequence", sequence},
                      {"title", studio.currentName()},
                      {"percussion", percussion},
                      {"contours", contours}})) {
        error = scene->error();
        return false;
    }
    // ProRes encodes 10-bit 4:2:2; keep full RGBA from GPU so there is no 8-bit 4:2:0 intermediate step.
    const bool nv12 = settings.videoCodec != VideoCodec::ProRes && scene->useNv12();

    path_ = path;
    partPath_ = path + QStringLiteral(".part");
    auto audio = std::make_unique<QTemporaryFile>(QDir::temp().filePath(QStringLiteral("audioroll-audio-XXXXXX.pcm")));
    if (!audio->open()) {
        error = tr("could not write the audio to a temporary file: %1").arg(audio->errorString());
        return false;
    }
    audio->close(); // The writer thread fills it, by name.

    Job job;
    job.settings = settings;
    job.program = program;
    job.audioPath = audio->fileName();
    job.partPath = partPath_;
    job.nv12 = nv12;
    job.sound = sound;
    job.spatial = studio.usingSpatial() && !studio.spatialSourceList().empty();
    if (job.spatial) job.sources = studio.spatialSourceList();
    job.spatialSettings = studio.spatialSettings();

    QFile::remove(partPath_);
    sound_ = sound;
    settings_ = settings;
    scene_ = std::move(scene);
    audio_ = std::move(audio);
    queue_ = std::make_shared<Queue>();
    failure_.clear();
    failed_ = stopping_ = false;
    frame_ = 0;
    const auto seconds = double(sound->pcm.size() / 2) / sound->rate;
    totalFrames_ = std::max<long long>(1, std::llround(std::ceil(seconds * settings.fps)));
    running_ = true;
    writer_ = std::thread([this, queue = queue_, job = std::move(job)]() mutable {
        Outcome outcome;
        bool prepared = false;
        try {
            prepared = prepare(job, *queue, outcome);
        } catch (const std::exception& failure) {
            outcome.error = QString::fromUtf8(failure.what());
        }
        if (prepared) {
            const auto arguments = buildFfmpegArgs(job.settings, outcome.videoEncoder, outcome.audioEncoder, job.nv12,
                                                   job.sound->rate, job.audioPath, job.partPath);
            QMetaObject::invokeMethod(this, &VideoExporter::pump, Qt::QueuedConnection);
            auto ran = runFfmpeg(*queue, job.program, arguments);
            ran.videoEncoder = outcome.videoEncoder;
            ran.audioEncoder = outcome.audioEncoder;
            outcome = std::move(ran);
        }
        QMetaObject::invokeMethod(this, [this, outcome = std::move(outcome)] { settle(outcome); }, Qt::QueuedConnection);
    });
    return true;
}

void VideoExporter::pump() {
    if (!running_ || stopping_) return;
    constexpr qint64 sliceMs = 33;
    constexpr std::size_t queued = 3;
    const auto first = frame_;
    QElapsedTimer slice;
    slice.start();
    while (!stopping_) {
        if (frame_ >= totalFrames_) {
            stopping_ = true;
            queue_->close();
            break;
        }
        const auto left = sliceMs - slice.elapsed();
        if (left <= 0 || !queue_->waitForRoom(queued, left) || !renderNext()) break;
    }
    if (!running_) return;
    if (frame_ != first) emit progressed(double(frame_) / double(totalFrames_));
    if (!stopping_) QMetaObject::invokeMethod(this, &VideoExporter::pump, Qt::QueuedConnection);
}

bool VideoExporter::renderNext() {
    scene_->root()->setProperty("time", double(frame_) / settings_.fps);
    const auto frame = scene_->grab();
    const auto frameBytes = qint64(scene_->frameBytes());
    if (frame.size() != frameBytes) {
        abort(tr("could not draw frame %1").arg(frame_));
        return false;
    }
    ++frame_;
    queue_->push(frame);
    return true;
}

void VideoExporter::abort(const QString& reason) {
    if (!running_ || failed_) return;
    failed_ = stopping_ = true;
    failure_ = reason;
    queue_->cancel();
}

void VideoExporter::settle(const Outcome& outcome) {
    if (!running_) return;
    writer_.join();
    if (failed_) {
        QFile::remove(partPath_);
        finish(false, failure_);
        return;
    }
    if (!outcome.started) {
        QFile::remove(partPath_);
        finish(false, !outcome.error.isEmpty() ? outcome.error : tr("ffmpeg could not be started"));
        return;
    }
    if (outcome.exitCode != 0) {
        QFile::remove(partPath_);
        const auto detail = outcome.log.trimmed();
        finish(false, detail.isEmpty() ? tr("ffmpeg stopped unexpectedly") : tr("ffmpeg: %1").arg(detail.section('\n', -1)));
        return;
    }
    if (!replaceFile(partPath_, path_)) {
        finish(false, tr("could not replace %1; the finished video was kept as %2").arg(path_, partPath_));
        return;
    }
    finish(true, tr("%1 frames at %2 fps, %3×%4 (%5 + %6)")
                     .arg(totalFrames_)
                     .arg(settings_.fps)
                     .arg(settings_.size.width())
                     .arg(settings_.size.height())
                     .arg(outcome.videoEncoder, outcome.audioEncoder));
}

void VideoExporter::finish(bool ok, const QString& message) {
    running_ = false;
    queue_.reset();
    scene_.reset();
    audio_.reset();
    sound_.reset();
    emit finished(ok, message);
}

}
