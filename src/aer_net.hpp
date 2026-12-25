#pragma once

// The small fitted networks that weigh acoustic evidence. Weights are fitted by tools/aer_train.cpp on the
// development songs only and compiled in (aer_model.inc): a few thousand numbers, no files, no libraries.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace audioroll::aer {

constexpr int netWidth = 192; // The widest layer, inputs included.

struct Net {
    int layers;        // Layers of weights; 0 for a net not fitted yet.
    const int* shape;  // layers + 1 widths, inputs first.
    const float* data; // Input means, input scales, then each layer's weights (by input) and biases.

    int inputs() const { return layers ? shape[0] : 0; }
    int outputs() const { return layers ? shape[layers] : 0; }

    // Each output is a probability. A net not fitted yet says 0.
    void run(const float* in, float* out, int count) const {
        if (!layers) {
            std::fill(out, out + count, 0.0f);
            return;
        }
        std::array<float, netWidth> a{}, b{};
        const auto n = shape[0];
        const float* mean = data;
        const float* scale = data + n;
        for (int i = 0; i < n; ++i) a[std::size_t(i)] = std::clamp((in[i] - mean[i]) * scale[i], -6.0f, 6.0f);
        const float* w = data + 2 * n;
        for (int layer = 0; layer < layers; ++layer) {
            const auto from = shape[layer], to = shape[layer + 1];
            const float* bias = w + from * to;
            for (int o = 0; o < to; ++o) b[std::size_t(o)] = bias[o];
            int i = 0;
            // Eight inputs per sweep over the outputs, so each output is loaded and stored an eighth as often. The
            // additions happen in the same order as one input at a time, so the sums are the same.
            for (; i + 8 <= from; i += 8, w += 8 * to) {
                const float* x = &a[std::size_t(i)];
                const float x0 = x[0], x1 = x[1], x2 = x[2], x3 = x[3], x4 = x[4], x5 = x[5], x6 = x[6], x7 = x[7];
                const float *w0 = w, *w1 = w + to, *w2 = w + 2 * to, *w3 = w + 3 * to;
                const float *w4 = w + 4 * to, *w5 = w + 5 * to, *w6 = w + 6 * to, *w7 = w + 7 * to;
                for (int o = 0; o < to; ++o)
                    b[std::size_t(o)] = b[std::size_t(o)] + x0 * w0[o] + x1 * w1[o] + x2 * w2[o] + x3 * w3[o] +
                                        x4 * w4[o] + x5 * w5[o] + x6 * w6[o] + x7 * w7[o];
            }
            for (; i < from; ++i, w += to) {
                const auto x = a[std::size_t(i)];
                if (x == 0) continue;
                for (int o = 0; o < to; ++o) b[std::size_t(o)] += x * w[o];
            }
            w += to;
            if (layer + 1 < layers)
                for (int o = 0; o < to; ++o) b[std::size_t(o)] = std::max(b[std::size_t(o)], 0.05f * b[std::size_t(o)]);
            a = b;
        }
        for (int o = 0; o < count; ++o) out[o] = 1 / (1 + std::exp(-a[std::size_t(o)]));
    }
};

}
