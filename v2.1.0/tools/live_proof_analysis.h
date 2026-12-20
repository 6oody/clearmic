#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
#include <string>
#include <cstdio>

namespace proof {
// GetBuffer's QPC is the FIRST frame in 100 ns units, not raw QPC ticks.
struct Clock {
    double firstMs = 0;
    unsigned errors = 0, gaps = 0;
    double driftMs = 0;
    bool seen = false;
    void packet(size_t frame, unsigned rate, uint64_t stamp, bool bad, bool gap) {
        if (bad || !stamp) ++errors;
        if (gap && frame) ++gaps; // initial packet can be flagged at startup
        if (!frame) firstMs = stamp / 10000.0;
        seen = true;
        // A single alignment cannot represent a jump or excessive clock drift.
        driftMs = std::max(driftMs, std::abs(stamp / 10000.0 - firstMs - frame * 1000.0 / rate));
    }
    bool valid() const { return seen && driftMs <= 5.0 && !errors && !gaps; }
};
struct Estimate {
    bool valid = false;
    double ms = 0;
    int shift = 0;
    double score = 0;
};

// Centered absolute correlation tolerates gain, polarity and DC changes.
inline double correlation(const float* a, const float* b, int n) {
    double x = 0, y = 0, xx = 0, yy = 0, xy = 0;
    for (int i = 0; i < n; ++i) {
        double u = a[i], v = b[i];
        x += u; y += v; xx += u*u; yy += v*v; xy += u*v;
    }
    xx -= x*x/n; yy -= y*y/n;
    if (xx < n*1e-8 || yy < n*1e-8) return 0;
    return std::abs(xy - x*y/n) / std::sqrt(xx*yy);
}

// Require the taper as well as a matching carrier. A steady carrier has
// at least as much energy at the two edges as in the middle.
inline double pulseScore(const float* expected, const float* captured, int n) {
    const int edge = n / 4;
    if (!edge) return 0;
    double outer = 0, inner = 0;
    for (int i = 0; i < n; ++i) {
        double x = captured[i];
        if (i < edge || i >= n - edge) outer += x*x;
        else inner += x*x;
    }
    if (inner < 1e-5 || outer > .22 * inner) return 0;
    return correlation(expected, captured, n);
}

inline std::vector<float> quarter(const float* data, int n) {
    std::vector<float> out(n / 4);
    for (int i = 0; i < n / 4; ++i, data += 4)
        out[i] = (data[0] + data[1] + data[2] + data[3]) * .25f;
    return out;
}

inline Estimate match(const float* raw, const float* clean, int offset) {
    constexpr int n = 12000, limit = 19200; // 250 ms, search 0..400 ms
    auto a = quarter(raw, n), b = quarter(clean, n + limit);
    std::vector<double> scores;
    int coarse = 0;
    double peak = 0;
    for (int d = 0; d <= limit; d += 4) {
        double r = correlation(a.data(), b.data() + d/4, n/4);
        scores.push_back(r);
        if (r > peak) { peak = r; coarse = d; }
    }
    for (int d = 0; d <= limit; d += 4)
        if (std::abs(d-coarse) > 96 && scores[d/4] >= peak - .04) return {};
    Estimate result;
    // Never compare a decimated score with a full-rate score.
    for (int d = std::max(0, coarse-8); d <= std::min(limit, coarse+8); ++d) {
        double r = correlation(raw, clean + d, n);
        if (r > result.score) result = {r >= .25 && d > 0 && d < limit, d/48., d-offset, r};
    }
    return result;
}

inline Estimate estimate(const std::vector<float>& raw, const std::vector<float>& clean, int offset) {
    if (offset < -48000 || offset > 48000) return {};
    int end = std::min(int(raw.size()), int(clean.size()) + offset - 19200);
    constexpr int first = 5 * 48000, window = 12000;
    int count = (end - first) / window;
    if (count < 2) return {};
    int groups = std::min(count, 5);
    std::vector<Estimate> candidates;
    for (int group = 0; group < groups; ++group) {
        int start = -1;
        double best = 0;
        for (int block = count * group / groups; block < count * (group + 1) / groups; ++block) {
            int i = first + block * window;
            double energy = 0;
            for (int j = i; j < i + window; ++j) energy += raw[j] * raw[j];
            if (energy > best) { best = energy; start = i; }
        }
        if (start >= 0) {
            auto e = match(raw.data() + start, clean.data() + start - offset, offset);
            if (e.valid) candidates.push_back(e);
        }
    }
    if (candidates.size() < 2 || candidates.size() * 2 <= static_cast<size_t>(groups)) return {};
    std::sort(candidates.begin(), candidates.end(), [](const Estimate& a, const Estimate& b) {
        return a.shift < b.shift;
    });
    if (candidates.back().ms - candidates.front().ms > 8.) return {};
    return candidates[candidates.size() / 2];
}
} // namespace proof