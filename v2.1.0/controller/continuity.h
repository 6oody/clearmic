#pragma once
#include <cstddef>

namespace cm2 {
// Bridge missing hops without repeating a periodic tail (buzz) or adding delay.
// Called on 48 kHz audio before endpoint resampling. One instance per sink.
class Continuity {
    float last_ = 0;
    bool interrupted_ = true;
public:
    void discontinuity() { interrupted_ = true; }
    void audio(float* samples, std::size_t n) {
        if (!n) return;
        if (interrupted_) {
            const auto ramp = n < 128 ? n : 128;
            for (std::size_t i = 0; i < ramp; ++i) {
                const float a = float(i + 1) / float(ramp);
                samples[i] = last_ * (1 - a) + samples[i] * a;
            }
        }
        last_ = samples[n - 1];
        interrupted_ = false;
    }
    bool silence(float* samples, std::size_t n) {
        const bool firstGap = !interrupted_;
        for (std::size_t i = 0; i < n; ++i)
            samples[i] = last_ * (float(n - i - 1) / float(n));
        last_ = 0;
        interrupted_ = true;
        return firstGap;
    }
};
} // namespace cm2
