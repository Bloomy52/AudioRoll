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
            for (int i = 0; i < from; ++i, w += to) {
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
