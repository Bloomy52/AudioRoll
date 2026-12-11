#pragma once

// What the stream analyses share: the transform they listen with and the way they read the audio.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace audioroll {

using Complex = std::complex<float>;

constexpr double pi = 3.14159265358979323846;

// Radix-2 FFT. Not the fastest there is, but spread over every core it is quick enough for a whole stream.
class Fft {
public:
    explicit Fft(std::size_t size) : size_(size), twiddle_(size / 2), reverse_(size) {
        for (std::size_t i = 0; i < twiddle_.size(); ++i) {
            const auto angle = -2 * pi * double(i) / double(size);
            twiddle_[i] = Complex(float(std::cos(angle)), float(std::sin(angle)));
        }
        std::size_t bits = 0;
        while ((std::size_t(1) << bits) < size) ++bits;
        for (std::size_t i = 0; i < size; ++i) {
            std::size_t flipped = 0;
            for (std::size_t bit = 0; bit < bits; ++bit) flipped |= ((i >> bit) & 1) << (bits - 1 - bit);
            reverse_[i] = flipped;
        }
    }

    void run(Complex* data) const {
        for (std::size_t i = 0; i < size_; ++i) {
            if (i < reverse_[i]) std::swap(data[i], data[reverse_[i]]);
        }
        for (std::size_t length = 2; length <= size_; length <<= 1) {
            const auto half = length / 2, stride = size_ / length;
            for (std::size_t start = 0; start < size_; start += length) {
                for (std::size_t i = 0; i < half; ++i) {
                    const auto w = twiddle_[i * stride];
                    const auto b = data[start + i + half];
                    // By hand: std::complex's operator* checks for infinities and is several times slower.
                    const Complex t(b.real() * w.real() - b.imag() * w.imag(), b.real() * w.imag() + b.imag() * w.real());
                    const auto a = data[start + i];
                    data[start + i] = a + t;
                    data[start + i + half] = a - t;
                }
            }
        }
    }

private:
    std::size_t size_;
    std::vector<Complex> twiddle_;
    std::vector<std::size_t> reverse_;
};

// The audio being analysed, as windows read it. Before the start is silence. Past the end, a stream that loops to its
// end carries on at its loop start, as playback does when it repeats, so the rows before the seam hear what follows
// them; any other stream is silent there.
struct Pcm {
    const std::vector<std::int16_t>& stereo;
    std::size_t frames = stereo.size() / 2;
    std::size_t loopStart = frames; // frames: no loop.

    // The frame to read for `frame`, or `frames` when there is nothing there.
    std::size_t at(std::size_t frame) const {
        if (frame < frames) return frame;
        if (loopStart >= frames) return frames;
        return loopStart + (frame - frames) % (frames - loopStart);
    }
};

}
