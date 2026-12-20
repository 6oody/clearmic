#pragma once
#include <string>
#include <cmath>
#include <cstdint>

namespace callui {
enum class Cable {Missing, Muted, Zero, Unknown, Available};
inline std::wstring advice(Cable state) {
    switch (state) {
    case Cable::Missing: return L"Install or enable VB-Cable (Input and Output).";
    case Cable::Muted: return L"Unmute VB-Cable in Windows Sound settings.";
    case Cable::Zero: return L"Raise the VB-Cable volume in Windows Sound settings.";
    case Cable::Unknown: return L"In Discord, verify CABLE Output under Voice & Video.";
    default: return L"Discord: select CABLE Output, then run Mic Test.";
    }
}

inline std::wstring route(bool on, bool warmed, int strength) {
    if (!on) return L"Off - ClearMic is not sending audio to the cable.";
    if (!warmed) return L"Starting - raw microphone audio may pass through.";
    if (!strength) return L"Raw microphone - raise strength to reduce noise.";
    return L"Noise cancellation: " + std::to_wstring(strength) + L"%";
}

struct Levels {
    int db = -60;
    std::uint64_t lastSignal = 0, hotUntil = 0;

    void sample(float peak, std::uint64_t now) {
        db = peak >= 1.f ? 0 : peak > 0.001f ? (int)std::round(20 * std::log10(peak)) : -60;
        if (!lastSignal || peak > 0.001f) lastSignal = now;
        if (peak >= 0.99f) hotUntil = now + 2000;
    }
    std::wstring hint(std::uint64_t now) const {
        if (now < hotUntil) return L"Near clipping - lower mic gain";
        if (now >= lastSignal + 5000) return L"Speaking? Check mute and mic selection";
        return {};
    }
};
} // namespace callui
