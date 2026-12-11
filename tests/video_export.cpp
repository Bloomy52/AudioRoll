#include "videoexporter.hpp"

#include <QCoreApplication>

#include <iostream>

namespace {

using audioroll::gui::AudioCodec;
using audioroll::gui::HardwareAccel;
using audioroll::gui::VideoCodec;
using audioroll::gui::VideoContainer;
using audioroll::gui::VideoExporter;
using audioroll::gui::VideoSettings;

bool check(bool condition, const char* what) {
    if (!condition) std::cerr << "failed: " << what << '\n';
    return condition;
}

}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    bool ok = true;

    // 1. Parsing and ID round-trips.
    {
        VideoContainer c{};
        VideoCodec v{};
        AudioCodec a{};
        HardwareAccel h{};
        ok &= check(VideoExporter::parseContainer("mp4", c) && c == VideoContainer::Mp4, "parses mp4");
        ok &= check(VideoExporter::parseContainer("MKV", c) && c == VideoContainer::Mkv, "parses mkv");
        ok &= check(VideoExporter::parseContainer("mov", c) && c == VideoContainer::Mov, "parses mov");
        ok &= check(VideoExporter::parseContainer("webm", c) && c == VideoContainer::WebM, "parses webm");
        ok &= check(!VideoExporter::parseContainer("avi", c), "rejects unknown container");

        ok &= check(VideoExporter::parseVideoCodec("h264", v) && v == VideoCodec::H264, "parses h264");
        ok &= check(VideoExporter::parseVideoCodec("hevc", v) && v == VideoCodec::H265, "parses hevc");
        ok &= check(VideoExporter::parseVideoCodec("vp9", v) && v == VideoCodec::Vp9, "parses vp9");
        ok &= check(VideoExporter::parseVideoCodec("av1", v) && v == VideoCodec::Av1, "parses av1");
        ok &= check(VideoExporter::parseVideoCodec("prores", v) && v == VideoCodec::ProRes, "parses prores");

        ok &= check(VideoExporter::parseAudioCodec("aac", a) && a == AudioCodec::Aac, "parses aac");
        ok &= check(VideoExporter::parseAudioCodec("opus", a) && a == AudioCodec::Opus, "parses opus");
        ok &= check(VideoExporter::parseAudioCodec("flac", a) && a == AudioCodec::Flac, "parses flac");
        ok &= check(VideoExporter::parseAudioCodec("alac", a) && a == AudioCodec::Alac, "parses alac");
        ok &= check(VideoExporter::parseAudioCodec("pcm", a) && a == AudioCodec::Pcm, "parses pcm");
        ok &= check(VideoExporter::parseAudioCodec("mp3", a) && a == AudioCodec::Mp3, "parses mp3");

        ok &= check(VideoExporter::parseHardwareAccel("auto", h) && h == HardwareAccel::Auto, "parses auto");
        ok &= check(VideoExporter::parseHardwareAccel("hw", h) && h == HardwareAccel::Hardware, "parses hw");
        ok &= check(VideoExporter::parseHardwareAccel("software", h) && h == HardwareAccel::Software, "parses sw");
    }

    // 2. Container compatibility and settings validation.
    {
        QString err;
        VideoSettings s;
        s.size = QSize(3840, 2160);
        s.fps = 120;
        s.container = VideoContainer::Mkv;
        s.videoCodec = VideoCodec::H265;
        s.audioCodec = AudioCodec::Flac;
        ok &= check(VideoExporter::validateSettings(s, err), "4K 120fps H.265+FLAC in MKV is valid");

        s.container = VideoContainer::WebM;
        ok &= check(!VideoExporter::validateSettings(s, err), "H.265+FLAC in WebM is rejected");

        s.videoCodec = VideoCodec::Vp9;
        s.audioCodec = AudioCodec::Opus;
        ok &= check(VideoExporter::validateSettings(s, err), "VP9+Opus in WebM is valid");

        s.size = QSize(1921, 1080);
        ok &= check(!VideoExporter::validateSettings(s, err), "odd width is rejected");
    }

    // 3. FFmpeg argument generation across containers & codecs.
    {
        VideoSettings mp4;
        mp4.size = QSize(1920, 1080);
        mp4.fps = 60;
        mp4.container = VideoContainer::Mp4;
        mp4.videoCodec = VideoCodec::H264;
        mp4.audioCodec = AudioCodec::Aac;
        const auto args = VideoExporter::buildFfmpegArgs(mp4, "libx264", "aac", true, 48000, "/tmp/a.pcm", "/tmp/out.mp4");
        ok &= check(args.contains("nv12") && args.contains("libx264") && args.contains("+faststart") &&
                        args.contains("mp4"),
                    "builds MP4 H.264 args with NV12 input and faststart");

        VideoSettings webm;
        webm.size = QSize(2560, 1440);
        webm.fps = 30;
        webm.container = VideoContainer::WebM;
        webm.videoCodec = VideoCodec::Vp9;
        webm.audioCodec = AudioCodec::Opus;
        const auto wargs =
            VideoExporter::buildFfmpegArgs(webm, "libvpx-vp9", "libopus", true, 48000, "/tmp/a.pcm", "/tmp/out.webm");
        ok &= check(wargs.contains("webm") && wargs.contains("libvpx-vp9") && wargs.contains("libopus") &&
                        !wargs.contains("+faststart"),
                    "builds WebM VP9+Opus args without faststart");

        VideoSettings mov;
        mov.size = QSize(1920, 1080);
        mov.fps = 24;
        mov.container = VideoContainer::Mov;
        mov.videoCodec = VideoCodec::ProRes;
        mov.audioCodec = AudioCodec::Pcm;
        const auto margs =
            VideoExporter::buildFfmpegArgs(mov, "prores_ks", "pcm_s16le", false, 48000, "/tmp/a.pcm", "/tmp/out.mov");
        ok &= check(margs.contains("rgba") && margs.contains("yuv422p10le") && margs.contains("pcm_s16le") &&
                        margs.contains("mov"),
                    "builds MOV ProRes+PCM args with RGBA input");
    }

    // 4. Probe encoders if ffmpeg is installed.
    const auto ffmpeg = VideoExporter::findFfmpeg();
    if (!ffmpeg.isEmpty()) {
        bool isHw = false;
        QString err;
        const auto sw = VideoExporter::pickVideoEncoder(ffmpeg, VideoCodec::H264, HardwareAccel::Software, isHw, err);
        ok &= check(!sw.isEmpty() && !isHw, "software H.264 encoder is found when forced to software");
        const auto aac = VideoExporter::pickAudioEncoder(ffmpeg, AudioCodec::Aac, err);
        ok &= check(!aac.isEmpty(), "AAC audio encoder is found");
        const auto opus = VideoExporter::pickAudioEncoder(ffmpeg, AudioCodec::Opus, err);
        ok &= check(!opus.isEmpty(), "Opus audio encoder is found");
    }

    std::cout << (ok ? "video-export ok\n" : "video-export FAILED\n");
    return ok ? 0 : 1;
}
