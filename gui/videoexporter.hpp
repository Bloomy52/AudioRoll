#pragma once

#include <QObject>
#include <QSize>
#include <QString>
#include <QStringList>

#include <atomic>
#include <memory>
#include <thread>

class QQmlEngine;
class QTemporaryFile;

namespace audioroll::gui {

class OffscreenScene;
class Studio;
struct LoadedSound;

enum class VideoContainer { Mp4, Mkv, Mov };
enum class VideoCodec { H264, H265, Av1, ProRes };
enum class AudioCodec { Aac, Flac, Alac, Pcm, Mp3 };
enum class HardwareAccel { Auto, Hardware, Software };

struct VideoSettings {
    QSize size{1920, 1080};
    int fps = 60;
    VideoContainer container = VideoContainer::Mp4;
    VideoCodec videoCodec = VideoCodec::H264;
    AudioCodec audioCodec = AudioCodec::Aac;
    HardwareAccel hardwareAccel = HardwareAccel::Auto;
};

// Films the roll of the studio's current sound into video by feeding GPU-rendered frames to external ffmpeg.
//
// Frame N shows second N / fps of the sound, whatever time it took to draw, so the video is exact even when it is
// rendered much slower or faster than it plays. Frames go to ffmpeg's standard input as raw NV12 converted on the
// GPU (or RGBA where required, such as ProRes or backends without R8), and the sound goes in as a raw PCM file;
// ffmpeg encodes and muxes. Frames are drawn on the GUI thread in short slices, so the window stays responsive and a
// cancel takes effect at once. A writer thread first readies what takes a while (finding an encoder that works,
// rendering spatial audio), then owns ffmpeg and feeds it from a short queue, pacing the drawing.
class VideoExporter : public QObject {
    Q_OBJECT

public:
    explicit VideoExporter(QQmlEngine& engine, QObject* parent = nullptr);
    ~VideoExporter() override;

    static QString findFfmpeg();

    static QString containerId(VideoContainer c);
    static QString containerExtension(VideoContainer c);
    static QString containerMuxer(VideoContainer c);
    static QString videoCodecId(VideoCodec c);
    static QString audioCodecId(AudioCodec c);
    static QString hardwareAccelId(HardwareAccel h);

    static bool parseContainer(const QString& id, VideoContainer& out);
    static bool parseVideoCodec(const QString& id, VideoCodec& out);
    static bool parseAudioCodec(const QString& id, AudioCodec& out);
    static bool parseHardwareAccel(const QString& id, HardwareAccel& out);

    static bool isVideoCodecSupportedInContainer(VideoCodec video, VideoContainer container);
    static bool isAudioCodecSupportedInContainer(AudioCodec audio, VideoContainer container);
    static bool validateSettings(const VideoSettings& settings, QString& error);

    // Both run ffmpeg to find out. Setting `cancel` stops that at once, and nothing is picked.
    static QString pickVideoEncoder(const QString& ffmpeg, VideoCodec codec, HardwareAccel accel,
                                    bool& isHardware, QString& error, const std::atomic<bool>* cancel = nullptr);
    static QString pickAudioEncoder(const QString& ffmpeg, AudioCodec codec, QString& error,
                                    const std::atomic<bool>* cancel = nullptr);
    static bool hasHardwareEncoder(const QString& ffmpeg, VideoCodec codec);
    static QStringList buildFfmpegArgs(const VideoSettings& settings, const QString& videoEncoder,
                                       const QString& audioEncoder, bool nv12Input, unsigned audioRate,
                                       const QString& audioPath, const QString& outputPath);

    bool running() const { return running_; }
    QString path() const { return path_; }

    // False when it is plain at once that this cannot be filmed; later failures come through finished().
    bool start(Studio& studio, const QString& path, const VideoSettings& settings, QString& error);
    void cancel() { abort({}); }
    void abort(const QString& reason);

signals:
    void progressed(double fraction);
    void finished(bool ok, const QString& message);

private:
    struct Queue;
    struct Outcome;
    struct Job;

    // Both on the writer thread. prepare() returns whether filming can begin.
    static bool prepare(Job& job, Queue& queue, Outcome& outcome);
    static Outcome runFfmpeg(Queue& queue, const QString& program, const QStringList& arguments);
    void pump();
    bool renderNext();
    void settle(const Outcome& outcome);
    void finish(bool ok, const QString& message);

    QQmlEngine& engine_;
    std::unique_ptr<OffscreenScene> scene_;
    std::shared_ptr<Queue> queue_;
    std::thread writer_;
    std::unique_ptr<QTemporaryFile> audio_;
    std::shared_ptr<const LoadedSound> sound_;
    VideoSettings settings_;
    QString path_, partPath_;
    QString failure_;
    bool running_ = false, stopping_ = false, failed_ = false;
    long long frame_ = 0, totalFrames_ = 0;
};

}
