#include "ffmpeg_audio.hpp"

#include "error.hpp"
#include "path_util.hpp"
#include "wav.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <string_view>

namespace audioroll {
namespace {

QString exeSuffix() {
#ifdef Q_OS_WIN
    return QStringLiteral(".exe");
#else
    return {};
#endif
}

void quietProcess(QProcess& process) {
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#else
    Q_UNUSED(process)
#endif
}

constexpr int cancelPollMs = 50;

bool isCancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(); }

// Whether the process ended well in time. One that did not, or whose caller lost interest, is killed.
bool finishes(QProcess& process, int timeoutMs, const std::atomic<bool>* cancel) {
    QElapsedTimer waited;
    waited.start();
    while (!process.waitForFinished(cancelPollMs)) {
        if (process.state() == QProcess::NotRunning) break;
        if (!isCancelled(cancel) && waited.elapsed() < timeoutMs) continue;
        process.kill();
        process.waitForFinished(500);
        return false;
    }
    return process.error() != QProcess::FailedToStart && process.exitStatus() == QProcess::NormalExit &&
           process.exitCode() == 0;
}

QString findTool(const char* envVar, const QString& baseName, const QString& siblingOf = {}) {
    const auto fromEnv = qEnvironmentVariable(envVar);
    if (!fromEnv.isEmpty() && QFileInfo(fromEnv).isExecutable()) return fromEnv;
    const auto name = baseName + exeSuffix();
    if (!siblingOf.isEmpty()) {
        const auto besideTool = QDir(QFileInfo(siblingOf).absolutePath()).filePath(name);
        if (QFileInfo(besideTool).isExecutable()) return besideTool;
    }
    const auto besideApp = QDir(QCoreApplication::applicationDirPath()).filePath(name);
    if (QFileInfo(besideApp).isExecutable()) return besideApp;
    const auto onPath = QStandardPaths::findExecutable(name);
    if (!onPath.isEmpty()) return onPath;
    return QStandardPaths::findExecutable(name, {"/opt/homebrew/bin", "/usr/local/bin", "/usr/bin"});
}

unsigned readLe16(const std::uint8_t* p) {
    return unsigned(p[0]) | (unsigned(p[1]) << 8);
}

std::uint32_t readLe32(const std::uint8_t* p) {
    return std::uint32_t(readLe16(p)) | (std::uint32_t(readLe16(p + 2)) << 16);
}

std::optional<std::uint64_t> parseUnsignedTag(const QJsonObject& tags, std::initializer_list<const char*> keys) {
    for (auto it = tags.begin(); it != tags.end(); ++it) {
        const auto lower = it.key().toLower();
        for (const char* candidate : keys) {
            if (lower == QLatin1String(candidate)) {
                bool ok = false;
                const auto value = it.value().toString().trimmed().toULongLong(&ok);
                if (ok) return value;
            }
        }
    }
    return std::nullopt;
}

std::optional<SampleLoop> probeLoopTags(const QString& ffprobe, const QString& filePath, std::uint32_t totalFrames,
                                      unsigned audioTrack, const std::atomic<bool>* cancel) {
    if (ffprobe.isEmpty() || totalFrames == 0) return std::nullopt;
    QProcess process;
    quietProcess(process);
    const QString streamSpec = QStringLiteral("a:%1").arg(audioTrack);
    process.start(ffprobe, {"-v", "quiet", "-print_format", "json", "-show_streams", "-show_format",
                            "-select_streams", streamSpec, filePath});
    if (!finishes(process, 5000, cancel)) return std::nullopt;
    const auto doc = QJsonDocument::fromJson(process.readAllStandardOutput());
    if (!doc.isObject()) return std::nullopt;
    const auto root = doc.object();

    QJsonObject mergedTags;
    const auto collectTags = [&](const QJsonObject& obj) {
        const auto tags = obj.value(QStringLiteral("tags")).toObject();
        for (auto it = tags.begin(); it != tags.end(); ++it) mergedTags.insert(it.key(), it.value());
    };
    collectTags(root.value(QStringLiteral("format")).toObject());
    const auto streams = root.value(QStringLiteral("streams")).toArray();
    if (!streams.isEmpty()) collectTags(streams.first().toObject());

    const auto loopStart = parseUnsignedTag(mergedTags, {"loopstart", "loop_start"});
    if (!loopStart) return std::nullopt;
    std::optional<std::uint64_t> loopEnd = parseUnsignedTag(mergedTags, {"loopend", "loop_end"});
    if (!loopEnd) {
        if (const auto loopLen = parseUnsignedTag(mergedTags, {"looplength", "loop_length"})) {
            loopEnd = *loopStart + *loopLen;
        }
    }
    // A start with no end or length loops to the end of the audio, as RPG Maker and most game engines read it.
    return fitLoop(*loopStart, loopEnd.value_or(totalFrames), totalFrames);
}

QString buildTrackLabel(unsigned index, const QString& title, const QString& language,
                        const QString& codec, unsigned channels) {
    QStringList parts;
    parts << QStringLiteral("Track %1").arg(index + 1);
    if (!title.isEmpty()) parts << title;
    else if (!language.isEmpty() && language.compare(QLatin1String("und"), Qt::CaseInsensitive) != 0) {
        parts << language.toUpper();
    }
    if (channels == 1) parts << QStringLiteral("Mono");
    else if (channels == 2) parts << QStringLiteral("Stereo");
    else if (channels > 0) parts << QStringLiteral("%1 ch").arg(channels);
    if (!codec.isEmpty()) parts << codec.toUpper();
    return parts.join(QStringLiteral(" · "));
}

}

QString findFfmpegExecutable() {
    return findTool("AUDIOROLL_FFMPEG", QStringLiteral("ffmpeg"));
}

QString findFfprobeExecutable() {
    return findTool("AUDIOROLL_FFPROBE", QStringLiteral("ffprobe"), findFfmpegExecutable());
}

std::vector<AudioTrackInfo> probeAudioTracks(const std::filesystem::path& path, const std::atomic<bool>* cancel) {
    std::vector<AudioTrackInfo> result;
    const QString ffprobe = findFfprobeExecutable();
    if (ffprobe.isEmpty()) return result;
    const QString filePath = QString::fromStdString(toUtf8(path));
    if (!QFileInfo::exists(filePath)) return result;

    QProcess process;
    quietProcess(process);
    process.start(ffprobe, {"-v", "quiet", "-print_format", "json", "-show_streams", "-select_streams", "a", filePath});
    if (!finishes(process, 5000, cancel)) return result;

    const auto doc = QJsonDocument::fromJson(process.readAllStandardOutput());
    if (!doc.isObject()) return result;
    const auto streams = doc.object().value(QStringLiteral("streams")).toArray();
    result.reserve(static_cast<std::size_t>(streams.size()));
    for (int i = 0; i < streams.size(); ++i) {
        const auto obj = streams.at(i).toObject();
        const auto tags = obj.value(QStringLiteral("tags")).toObject();
        const auto findTag = [&](std::initializer_list<const char*> keys) -> QString {
            for (auto it = tags.begin(); it != tags.end(); ++it) {
                const auto lower = it.key().toLower();
                for (const char* k : keys) {
                    if (lower == QLatin1String(k)) {
                        const auto val = it.value().toString().trimmed();
                        if (!val.isEmpty()) return val;
                    }
                }
            }
            return {};
        };

        AudioTrackInfo info;
        info.index = static_cast<unsigned>(i);
        info.channels = static_cast<unsigned>(std::max(0, obj.value(QStringLiteral("channels")).toInt()));
        bool rateOk = false;
        const auto rateVal = obj.value(QStringLiteral("sample_rate")).toString().toUInt(&rateOk);
        info.rate = rateOk ? rateVal : 0;
        const auto codec = obj.value(QStringLiteral("codec_name")).toString().trimmed();
        const auto language = findTag({"language"});
        const auto title = findTag({"title", "handler_name"});
        // Ignore generic MP4/MOV handler names like "SoundHandler" when no real title is set.
        const auto cleanTitle = (title.compare(QLatin1String("SoundHandler"), Qt::CaseInsensitive) == 0 ||
                                 title.compare(QLatin1String("Core Media Audio"), Qt::CaseInsensitive) == 0)
                                    ? QString()
                                    : title;
        info.codec = codec.toStdString();
        info.language = language.toStdString();
        info.title = cleanTitle.toStdString();
        info.label = buildTrackLabel(info.index, cleanTitle, language, codec, info.channels).toStdString();
        result.push_back(std::move(info));
    }
    return result;
}

DecodedAudio parseFfmpegWavStream(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        throw Error("invalid_audio", 0, "FFmpeg did not output a valid WAV stream");
    }

    DecodedAudio result;
    bool hasFmt = false;
    bool hasData = false;
    std::size_t at = 12;
    while (bytes.size() - at >= 8) {
        const std::uint8_t* chunk = bytes.data() + at;
        const std::uint32_t chunkSize = readLe32(chunk + 4);
        const std::size_t body = at + 8;

        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            if (chunkSize < 16 || chunkSize > bytes.size() - body) {
                throw Error("invalid_audio", at, "WAV format header is truncated");
            }
            const std::uint8_t* fmt = bytes.data() + body;
            const unsigned formatTag = readLe16(fmt);
            const unsigned bitsPerSample = readLe16(fmt + 14);
            if ((formatTag != 1 && formatTag != 0xFFFE) || bitsPerSample != 16) {
                throw Error("invalid_audio", body, "expected 16-bit PCM output from FFmpeg");
            }
            result.channels = readLe16(fmt + 2);
            result.rate = readLe32(fmt + 4);
            result.channelMask = (formatTag == 0xFFFE && chunkSize >= 24) ? readLe32(fmt + 20) : 0;
            hasFmt = true;
            at = body + chunkSize + (chunkSize & 1u);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            if (!hasFmt || result.channels == 0 || result.rate == 0) {
                throw Error("invalid_audio", at, "WAV data arrived before format header");
            }
            // Streaming `pipe:1` writes 0xFFFFFFFF (or 0) as placeholder size when unknown.
            const std::size_t available = bytes.size() - body;
            const std::size_t dataBytes = (chunkSize == 0xFFFFFFFFu || std::size_t(chunkSize) > available)
                                              ? available
                                              : std::size_t(chunkSize);
            const std::size_t frameBytes = std::size_t(result.channels) * 2;
            const std::size_t frames = dataBytes / frameBytes;
            if (frames > std::numeric_limits<std::uint32_t>::max()) {
                throw Error("audio_too_long", at, "audio exceeds maximum supported frame count");
            }
            result.frames = static_cast<std::uint32_t>(frames);
            const std::size_t samples = frames * result.channels;
            result.pcm.resize(samples);
            for (std::size_t i = 0; i < samples; ++i) {
                result.pcm[i] = static_cast<std::int16_t>(readLe16(bytes.data() + body + i * 2));
            }
            hasData = true;
            break;
        } else {
            if (chunkSize > bytes.size() - body) break;
            at = body + chunkSize + (chunkSize & 1u);
        }
    }

    if (!hasData) throw Error("invalid_audio", 0, "FFmpeg output contained no audio data");
    return result;
}

DecodedAudio decodeAudioWithFfmpeg(const std::filesystem::path& path, unsigned audioTrack,
                                   const std::atomic<bool>* cancel) {
    const auto checkCancelled = [&] {
        if (isCancelled(cancel)) throw Error("cancelled", 0, "loading was cancelled");
    };
    checkCancelled();
    const QString ffmpeg = findFfmpegExecutable();
    if (ffmpeg.isEmpty()) {
        throw Error("ffmpeg_missing", 0,
                    "ffmpeg was not found. Install it (for example `brew install ffmpeg` or `winget install ffmpeg`) "
                    "or set AUDIOROLL_FFMPEG to its path");
    }

    const QString filePath = QString::fromStdString(toUtf8(path));
    if (!QFileInfo::exists(filePath)) {
        throw Error("open_failed", 0, "audio file does not exist");
    }

    auto tracks = probeAudioTracks(path, cancel);
    checkCancelled();
    if (!tracks.empty() && audioTrack >= tracks.size()) {
        throw Error("missing_audio_track", 0, "the selected audio track does not exist in this file");
    }

    const QString mapArg = QStringLiteral("0:a:%1").arg(audioTrack);
    QProcess process;
    quietProcess(process);
    process.start(ffmpeg, {"-hide_banner", "-loglevel", "error", "-i", filePath,
                           "-map", mapArg, "-vn", "-sn", "-dn", "-c:a", "pcm_s16le", "-f", "wav", "pipe:1"});
    if (!process.waitForStarted(5000)) {
        throw Error("decode_failed", 0, "could not start ffmpeg to decode audio");
    }

    std::vector<std::uint8_t> wavBytes;
    QByteArray stderrBytes;
    while (process.state() != QProcess::NotRunning) {
        process.waitForReadyRead(cancelPollMs);
        if (isCancelled(cancel)) {
            process.kill();
            process.waitForFinished(500);
            checkCancelled();
        }
        const QByteArray out = process.readAllStandardOutput();
        if (!out.isEmpty()) {
            const auto* ptr = reinterpret_cast<const std::uint8_t*>(out.constData());
            wavBytes.insert(wavBytes.end(), ptr, ptr + out.size());
        }
        stderrBytes.append(process.readAllStandardError());
    }
    const QByteArray tailOut = process.readAllStandardOutput();
    if (!tailOut.isEmpty()) {
        const auto* ptr = reinterpret_cast<const std::uint8_t*>(tailOut.constData());
        wavBytes.insert(wavBytes.end(), ptr, ptr + tailOut.size());
    }
    stderrBytes.append(process.readAllStandardError());

    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        const auto detail = QString::fromUtf8(stderrBytes).trimmed();
        if (detail.contains(QLatin1String("matches no streams"), Qt::CaseInsensitive) ||
            detail.contains(QLatin1String("does not contain any stream"), Qt::CaseInsensitive)) {
            throw Error("no_audio_track", 0, "this file contains no audio track to extract");
        }
        const auto msg = detail.isEmpty() ? std::string("ffmpeg could not decode this audio file")
                                          : detail.section('\n', -1).toStdString();
        throw Error("decode_failed", 0, msg.c_str());
    }

    auto decoded = parseFfmpegWavStream(wavBytes);
    decoded.trackIndex = audioTrack;
    decoded.tracks = std::move(tracks);
    decoded.loop = readWavLoop(path, decoded.frames);
    if (!decoded.loop) decoded.loop = readAiffLoop(path, decoded.frames);
    if (!decoded.loop) {
        decoded.loop = probeLoopTags(findFfprobeExecutable(), filePath, decoded.frames, audioTrack, cancel);
    }
    checkCancelled();
    return decoded;
}

std::vector<std::int16_t> extractStereoChannels(const DecodedAudio& decoded,
                                                const std::vector<unsigned>& channelSelection) {
    if (decoded.channels == 0 || channelSelection.empty()) return {};
    const unsigned left = channelSelection.front();
    const unsigned right = channelSelection.back();
    if (left >= decoded.channels || right >= decoded.channels) return {};

    std::vector<std::int16_t> stereo;
    stereo.reserve(static_cast<std::size_t>(decoded.frames) * 2);
    for (std::size_t frame = 0; frame < decoded.frames; ++frame) {
        const std::size_t base = frame * decoded.channels;
        stereo.push_back(decoded.pcm[base + left]);
        stereo.push_back(decoded.pcm[base + right]);
    }
    return stereo;
}

}
