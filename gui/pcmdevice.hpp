#pragma once

#include "audio.hpp"

#include <QIODevice>

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace audioroll::gui {

// Pull-mode source for QAudioSink. Reads interleaved stereo PCM16 from memory and can wrap at a loop.
class PcmDevice : public QIODevice {
    Q_OBJECT
public:
    PcmDevice(std::shared_ptr<const std::vector<std::int16_t>> pcm, std::optional<SampleLoop> loop,
              QObject* parent = nullptr);

    std::uint64_t frames() const noexcept { return pcm_->size() / 2; }
    std::uint64_t position() const noexcept { return position_.load(); }
    // The frame being heard while `buffered` frames wait in the sink, looking back across a loop wrap.
    double audibleFrame(std::uint64_t buffered) const;
    void seek(std::uint64_t frame);
    // Frames handed to the sink since the last seek.
    std::uint64_t served() const;
    void setRepeat(bool repeat) { repeat_.store(repeat); }
    // Linear gain applied to what is served, from the next read on, before its conversion to 16 bits.
    void setGain(double gain) noexcept { gain_.store(float(gain)); }
    // Anti-clipping guard: lowers gain permanently for this device if any block would clip.
    double guard() const noexcept { return guard_.load(); }

    bool atEnd() const override { return position_.load() >= frames() && !repeat_.load(); }
    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return atEnd() ? 0 : 1 << 20; }

protected:
    qint64 readData(char* data, qint64 size) override;
    qint64 writeData(const char*, qint64) override { return -1; }

private:
    void serve(const std::int16_t* values, char* data, std::uint64_t samples);

    std::shared_ptr<const std::vector<std::int16_t>> pcm_;
    std::optional<SampleLoop> loop_;
    std::atomic<std::uint64_t> position_{0};
    std::atomic<bool> repeat_{false};
    std::atomic<float> gain_{1.0f};
    std::atomic<float> guard_{1.0f};
    mutable std::mutex wrapMutex_;
    std::uint64_t served_ = 0, seekFrame_ = 0;
    std::deque<std::pair<std::uint64_t, std::uint64_t>> wraps_;
};

}
