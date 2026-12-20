// g++ -std=c++14 -O2 -mno-avx live_proof_test.cpp -o live-proof-test
#include <cassert>
#include <cstdio>
#include "live_proof_analysis.h"
using namespace proof;


int main() {
    Clock mic, cab;
    mic.packet(0, 44100, 100000000, false, true); // normal first discontinuity
    mic.packet(441, 44100, 100100000, false, false);
    cab.packet(0, 48000, 100050000, false, false);
    assert(mic.valid() && cab.valid());
    assert(cab.firstMs - mic.firstMs == 5);
    mic.packet(882, 44100, 100200000, true, false);
    assert(!mic.valid());
    cab.packet(480, 48000, 100150000, false, true);
    assert(!cab.valid());
    Clock broken;
    broken.packet(0, 48000, 100000000, false, false);
    broken.packet(480, 48000, 100200000, false, false);
    assert(!broken.valid()); // unflagged 10ms hole
    std::vector<float> raw(48000 * 9), clean(raw.size());
    assert(!estimate(raw, clean, 0).valid); // no -50 ms for silence
    // Broadband speech surrogate with DC, inverted gain, non-grid delay and late cable start.
    uint32_t seed = 1;
    for (size_t i = 5 * 48000; i + 2000 < raw.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        raw[i] = 0.05f + (int(seed >> 16) - 32768) / 150000.f;
        clean[i + 1203] = -0.4f * raw[i];
    }
    auto e = estimate(raw, clean, 240);
    assert(e.valid && e.shift == 1203 && std::abs(e.ms - 1443 / 48.) < .01);
    for (size_t i = 0; i < raw.size(); ++i)
        clean[i] = raw[i] = .2f * std::sin(i * 6.283185307 / 240.);
    assert(!estimate(raw, clean, 0).valid); // periodic signal has many equivalent delays
    // One loud match is not representative of speech with variable delay.
    std::fill(clean.begin(), clean.end(), 0);
    for (size_t i = 0; i < raw.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        raw[i] = (int(seed >> 16) - 32768) / 150000.f;
        if (i + 11000 < clean.size()) clean[i + 1200 + (i / 24000) % 5 * 2200] = raw[i];
    }
    assert(!estimate(raw, clean, 0).valid);
    std::vector<float> p(96), actual(96), steady(96);
    for (int i = 0; i < 96; ++i) {
        steady[i] = .4f * std::sin(i * 6.283185307 / 24.);
        p[i] = steady[i] * (.5f - .5f * std::cos(i * 6.283185307 / 95.));
        actual[i] = p[i] * -.5f;
    }
    assert(proof::pulseScore(p.data(), actual.data(), 96) > .9);
    assert(proof::pulseScore(p.data(), steady.data(), 96) == 0.);
    puts("LiveProof portable checks passed");
}