#include "pcmdevice.hpp"

#include "level.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audioroll::gui {

PcmDevice::PcmDevice(std::shared_ptr<const std::vector<std::int16_t>> pcm, std::optional<SampleLoop> loop,
                     QObject* parent)
    : QIODevice(parent), pcm_(std::move(pcm)), loop_(loop) {
    // Unbuffered: QIODevice's own read-ahead would outlive a seek and make the served count run ahead of the sink.
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
}

void PcmDevice::seek(std::uint64_t frame) {
    std::lock_guard lock(wrapMutex_);
    seekFrame_ = std::min(frame, frames());
    position_.store(seekFrame_);
    served_ = 0;
    wraps_.clear();
}

std::uint64_t PcmDevice::served() const {
    std::lock_guard lock(wrapMutex_);
    return served_;
}

double PcmDevice::audibleFrame(std::uint64_t buffered) const {
    std::lock_guard lock(wrapMutex_);
    const auto heard = std::max(0.0, double(served_) - double(buffered));
    auto from = double(seekFrame_);
    auto at = 0.0;
    for (auto it = wraps_.rbegin(); it != wraps_.rend(); ++it) {
        if (double(it->first) <= heard) {
            at = double(it->first);
            from = double(it->second);
            break;
        }
    }
    return std::min(from + (heard - at), double(frames()));
}

void PcmDevice::serve(const std::int16_t* values, char* data, std::uint64_t samples) {
    const double gain = gain_.load();
    double top = 0;
    for (std::uint64_t i = 0; i < samples; ++i) top = std::max(top, std::fabs(double(values[i])));
    if (top * gain * guard_.load() >= fullScale16 && top * gain > 0) {
        guard_.store(float(clipCeiling * fullScale16 / (top * gain)));
    }
    const auto scale = gain * guard_.load();
    for (std::uint64_t i = 0; i < samples; ++i) {
        const auto sample = scale == 1.0 ? values[i] : scaleTo16(values[i], scale);
        std::memcpy(data + i * 2, &sample, 2);
    }
}

qint64 PcmDevice::readData(char* data, qint64 size) {
    constexpr qint64 frameBytes = 4;
    qint64 written = 0;
    std::lock_guard lock(wrapMutex_);
    auto position = position_.load();
    const std::uint64_t loopStart = loop_ ? loop_->start : 0;
    const std::uint64_t loopEnd = std::min<std::uint64_t>(loop_ ? loop_->end : frames(), frames());
    while (written + frameBytes <= size) {
        if (repeat_.load() && loopEnd > loopStart && position >= loopEnd) {
            wraps_.emplace_back(served_ + static_cast<std::uint64_t>(written / frameBytes), loopStart);
            position = loopStart;
        }
        if (position >= frames()) break;
        const auto limit = repeat_.load() && loopEnd > loopStart && position < loopEnd ? loopEnd : frames();
        const auto count =
            std::min<std::uint64_t>(limit - position, static_cast<std::uint64_t>(size - written) / frameBytes);
        serve(pcm_->data() + position * 2, data + written, count * 2);
        written += static_cast<qint64>(count * frameBytes);
        position += count;
    }
    position_.store(position);
    served_ += static_cast<std::uint64_t>(written / frameBytes);
    constexpr std::uint64_t history = 1 << 18;
    while (wraps_.size() > 1 && wraps_[1].first + history < served_) wraps_.pop_front();
    return written;
}

}
