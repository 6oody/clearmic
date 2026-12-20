// ClearMic v2.1.0 audio & denoise engine.
//
// Architecture (preserves all v2.0.0 invariants + adds v2.1.0 upgrades):
//   - Three decoupled real-time threads (+ optional direct headphone tap):
//       CapThread -> ringCap_ -> WorkThread -> ringCable_ (+ ringTap_) -> RenThread (+ TapThread)
//   - Item 1 (legacy cleanup): 100% pure WASAPI + ONNX/sherpa-onnx; zero legacy
//     drivers/APOs, zero system-default endpoint switching, physical mic opened
//     by name/hint while strictly rejecting virtual loopback endpoints ("CABLE").
//   - Item 2 (VB-Cable latency fix): IAudioClient3 low-latency shared streams
//     (InitializeSharedAudioStream down to 128 frames = 2.67 ms @ 48 kHz,
//     automatic periodicity-lock adoption for Sonobus/Discord, clean fallback
//     to 10 ms event-driven IAudioClient::Initialize), demand-driven <=512-sample
//     render slices, and sample-accurate retuned jitter buffer.
//   - Item 3 (GTCRN via sherpa-onnx C API, with -DCM_LEGACY_DF contingency):
//     48 kHz -> 16 kHz -> GTCRN (256-sample / 16 ms hop) -> 16 kHz -> 48 kHz
//     using fixed 16-tap Blackman polyphase FIR RateConv, phase-aligned dry/wet
//     delay line (zero comb filtering on slider crossfade), and warm-up raw
//     passthrough.
#pragma once

// Include order mirrors clearmic.cpp: Windows headers first, ORT/sherpa headers
// last. Do NOT define WIN32_LEAN_AND_MEAN or _WIN32_WINNT before windows.h —
// that breaks _stdcall parsing in onnxruntime_c_api.h under MinGW GCC.
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <avrt.h>
#include <string>
#include <vector>
#include <functional>
#include <atomic>
#include <cmath>
#include <cstring>

#include "onnxruntime_c_api.h"
#ifndef CM_LEGACY_DF
#include "sherpa_loader.h"
#endif

namespace cm2 {

#ifdef CM_LEGACY_DF
static const int kFrame = 512;        // 10.67 ms @ 48 kHz mono (DeepFilterNet contingency)
static const int kState = 46136;      // DF recurrent state floats
static const int kWarmFrames = 192;   // ~2.05 s DF zero-gate warm-up
static const int kDryDelay48 = 1536;  // 32 ms: measured 3-hop lag of shipped graph (tests/df_probe.py)
static const wchar_t* const kEngineName = L"DeepFilterNet";
static const wchar_t* const kModelFileName = L"denoiser_model.onnx";
#else
static const int kFrame = 768;        // 16.00 ms @ 48 kHz mono (= 256 samples @ 16 kHz)
static const int kModelSr = 16000;    // GTCRN native sample rate
static const int kModelHop16 = 256;   // GTCRN streaming hop (16.00 ms @ 16 kHz)
static const int kWarmFrames = 8;     // ~128 ms priming + RNN/resampler settle
static const int kDryDelay48 = 800;   // 768 (1-hop STFT OLA) + 8 (down16) + 24 (up48) @ 48 kHz
static const wchar_t* const kEngineName = L"GTCRN";
static const wchar_t* const kModelFileName = L"gtcrn_simple.onnx";
#endif

// Retuned jitter-buffer thresholds (in 48 kHz samples) for 128..512-sample WASAPI slices:
// Steady-state sawtooth oscillates across [0 .. kFrame + slice] (~8-10 ms avg).
// Drop oldest only if clock drift pushes total queued audio past kJitterMax48.
static const size_t kJitterTarget48 = (size_t)kFrame + 256;     // 21.3 ms (GTCRN) / 16.0 ms (DF)
static const size_t kJitterMax48    = (size_t)kFrame * 2 + 384; // 40.0 ms (GTCRN) / 29.3 ms (DF)
static const size_t kUnderrunPad48  = 128;                      // 2.67 ms minimal underrun pad

// One processed frame travelling from WorkThread to RenThread / TapThread.
// raw[] is already delayed by kDryDelay48 to match den[] phase-coherently.
struct Frame {
    float raw[kFrame];
    float den[kFrame];
    ULONGLONG capturedAtMs = 0;
    bool warmed = false; // false during warm-up: render raw mic, never silence
};

// Fixed-length delay line used to phase-align the dry (raw) path with the
// denoised path's resampler + STFT overlap-add group delay.
template<int DELAY>
class DryDelayLine {
public:
    DryDelayLine() { Reset(); }
    void Reset() {
        memset(buf_, 0, sizeof(buf_));
        idx_ = 0;
    }
    void Process(const float* in, float* out, int n) {
        for (int i = 0; i < n; i++) {
            float delayed = buf_[idx_];
            buf_[idx_] = in[i];
            idx_++;
            if (idx_ >= DELAY) idx_ = 0;
            out[i] = delayed;
        }
    }
private:
    float buf_[DELAY > 0 ? DELAY : 1];
    int idx_ = 0;
};

// 16-tap Blackman-windowed-sinc polyphase FIR resampler.
// v2.1.0 fix: Reset() pre-seeds kHist (7) history + kHalf (8) lookahead zeros
// with pos = kHist (7.0), fixing the v2.0.0 pos=0.0 startup deadlock whenever
// inRate != outRate (such as 48 kHz <-> 16 kHz or 44.1 kHz <-> 48 kHz).
struct RateConv {
    static const int kTaps = 16, kHalf = 8, kHist = 7, kPhases = 512;
    int inRate = 48000, outRate = 48000;
    std::vector<float> buf;
    double pos = 0.0;
    std::vector<float> tab;
    int tabIn = 0, tabOut = 0;

    void Reset(int inR, int outR) {
        inRate = inR > 0 ? inR : 48000;
        outRate = outR > 0 ? outR : 48000;
        if (inRate == outRate) {
            buf.clear();
            pos = 0.0;
        } else {
            buf.assign((size_t)(kHist + kHalf), 0.0f);
            pos = (double)kHist;
            BuildTable();
        }
    }

    void EnsurePrimed() {
        if (inRate != outRate && pos < (double)kHist) {
            buf.insert(buf.begin(), (size_t)(kHist + kHalf), 0.0f);
            pos = (double)kHist;
        }
    }

    void push(const float* s, size_t n) {
        EnsurePrimed();
        buf.insert(buf.end(), s, s + n);
    }

    void BuildTable() {
        if (tabIn == inRate && tabOut == outRate && !tab.empty()) return;
        tab.assign((size_t)kPhases * kTaps, 0.0f);
        double fc = 0.5 * (outRate < inRate ? (double)outRate / (double)inRate : 1.0);
        // Pull back cutoff (0.75 * Nyquist) so 16-tap Blackman stopband attenuation >34 dB (~38.1 dB @ 12 kHz).
        fc *= 0.75;
        const double pi = 3.14159265358979323846;
        for (int p = 0; p < kPhases; p++) {
            double frac = (double)p / (double)kPhases;
            double sum = 0.0;
            for (int k = 0; k < kTaps; k++) {
                double x = (double)(kHalf - 1) + frac - (double)k;
                double sinc = (fabs(x) < 1e-9) ? 1.0 : sin(pi * 2.0 * fc * x) / (pi * 2.0 * fc * x);
                double w = 0.42 - 0.5 * cos(2.0 * pi * (double)k / (double)(kTaps - 1))
                         + 0.08 * cos(4.0 * pi * (double)k / (double)(kTaps - 1));
                float h = (float)(sinc * w);
                tab[(size_t)p * kTaps + k] = h;
                sum += h;
            }
            if (fabs(sum) > 1e-9) {
                for (int k = 0; k < kTaps; k++)
                    tab[(size_t)p * kTaps + k] = (float)(tab[(size_t)p * kTaps + k] / sum);
            }
        }
        tabIn = inRate;
        tabOut = outRate;
    }

    // Exact number of output samples pull() can produce right now without new input.
    size_t availOut() const {
        if (inRate == outRate) return buf.size();
        if (pos < (double)kHist || buf.size() <= (size_t)kHalf) return 0;
        size_t maxIdx = buf.size() - (size_t)kHalf - 1;
        if ((size_t)pos > maxIdx) return 0;
        double ratio = (double)inRate / (double)outRate;
        double span = (double)(maxIdx + 1) - pos;
        if (span <= 0.0) return 0;
        size_t est = (size_t)(span / ratio);
        while ((size_t)(pos + (double)est * ratio) <= maxIdx) est++;
        while (est > 0 && (size_t)(pos + (double)(est - 1) * ratio) > maxIdx) est--;
        return est;
    }

    // Approximate unread samples queued inside buf, normalized to 48 kHz.
    size_t buffered48() const {
        if (inRate <= 0) return 0;
        if (inRate == outRate) {
            return (inRate == 48000) ? buf.size()
                                     : (size_t)((double)buf.size() * 48000.0 / (double)inRate);
        }
        size_t overhead = (size_t)(kHist + kHalf);
        size_t unread = buf.size() > overhead ? (buf.size() - overhead) : 0;
        return (inRate == 48000) ? unread
                                 : (size_t)((double)unread * 48000.0 / (double)inRate);
    }

    size_t pull(float* dst, size_t want) {
        if (want == 0) return 0;
        if (inRate == outRate) {
            size_t take = buf.size() < want ? buf.size() : want;
            if (take) {
                memcpy(dst, buf.data(), take * sizeof(float));
                buf.erase(buf.begin(), buf.begin() + take);
            }
            return take;
        }
        EnsurePrimed();
        BuildTable();
        double ratio = (double)inRate / (double)outRate;
        size_t produced = 0;
        while (produced < want) {
            size_t i = (size_t)pos;
            if (pos < (double)kHist || i + (size_t)kHalf >= buf.size()) break;
            double frac = pos - (double)i;
            int p = (int)(frac * (double)kPhases + 0.5);
            if (p >= kPhases) p = kPhases - 1;
            const float* t = &tab[(size_t)p * kTaps];
            double acc = 0.0;
            size_t base = i - (size_t)kHist;
            for (int k = 0; k < kTaps; k++) acc += (double)buf[base + (size_t)k] * (double)t[k];
            dst[produced++] = (float)acc;
            pos += ratio;
        }
        size_t drop = ((size_t)pos > (size_t)kHist) ? (size_t)pos - (size_t)kHist : 0;
        if (drop) {
            buf.erase(buf.begin(), buf.begin() + drop);
            pos -= (double)drop;
        }
        return produced;
    }

    void Trim(size_t keepInSamples) {
        if (inRate == outRate) {
            if (buf.size() > keepInSamples) {
                buf.erase(buf.begin(), buf.begin() + (buf.size() - keepInSamples));
            }
            return;
        }
        size_t keepTotal = keepInSamples + (size_t)(kHist + kHalf);
        if (buf.size() <= keepTotal) return;
        size_t drop = buf.size() - keepTotal;
        buf.erase(buf.begin(), buf.begin() + drop);
        if (pos >= (double)kHist + (double)drop) pos -= (double)drop;
        else pos = (double)kHist;
    }
};

// Single-producer / single-consumer lock-free ring of Frames, with a Win32
// auto-reset event so the consumer blocks instead of spinning. CAP = power of 2.
template<int CAP>
class FrameRing {
public:
    FrameRing() : ev_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    ~FrameRing() { if (ev_) CloseHandle(ev_); }
    FrameRing(const FrameRing&) = delete;
    FrameRing& operator=(const FrameRing&) = delete;
    HANDLE event() const { return ev_; }
    bool push(const Frame& f) {
        unsigned w = w_.load(std::memory_order_relaxed);
        unsigned r = r_.load(std::memory_order_acquire);
        if (w - r >= (unsigned)CAP) return false;
        buf_[w & (CAP - 1)] = f;
        w_.store(w + 1, std::memory_order_release);
        if (ev_) SetEvent(ev_);
        return true;
    }
    bool pop(Frame& f) {
        unsigned r = r_.load(std::memory_order_relaxed);
        unsigned w = w_.load(std::memory_order_acquire);
        if (w == r) return false;
        f = buf_[r & (CAP - 1)];
        r_.store(r + 1, std::memory_order_release);
        return true;
    }
    unsigned depth() const {
        return w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire);
    }
    void signal() { if (ev_) SetEvent(ev_); }
private:
    Frame buf_[CAP];
    std::atomic<unsigned> w_{0}, r_{0};
    HANDLE ev_ = nullptr;
};

// Shared low-latency WASAPI stream negotiation result (Item 2).
struct SharedStreamInfo {
    UINT32 sampleRate = 0;
    UINT32 periodFrames = 0;
    UINT32 bufferFrames = 0;
    UINT32 minPeriodFrames = 0;
    UINT32 defPeriodFrames = 0;
    UINT32 maxPeriodFrames = 0;
    bool lowLatency = false;     // true = IAudioClient3 InitializeSharedAudioStream active
    bool periodLocked = false;   // true = period was already locked by another shared client
    bool eventDriven = false;    // true = SetEventHandle active
    double periodMs() const { return sampleRate ? (1000.0 * (double)periodFrames / (double)sampleRate) : 0.0; }
    double bufferMs() const { return sampleRate ? (1000.0 * (double)bufferFrames / (double)sampleRate) : 0.0; }
};

// Reusable WASAPI & PCM helpers (also used by MonitorPumpThread in clearmic.cpp).
bool ContainsCI(const std::wstring& hay, const std::wstring& needle);
bool IsVirtualLoopbackName(const std::wstring& nm);
bool DeviceFriendlyName(IMMDevice* d, std::wstring& out);
IMMDevice* FindPhysicalCaptureEndpoint(IMMDeviceEnumerator* en,
                                       const std::wstring& idHint,
                                       const std::wstring& nameHint);
IMMDevice* FindNamedEndpoint(IMMDeviceEnumerator* en, EDataFlow flow,
                             const std::wstring& needle, std::wstring* idOut);
bool OpenLowLatencyShared(IMMDevice* dev, HANDLE ev, IAudioClient** outClient,
                          WAVEFORMATEX** outWf, SharedStreamInfo& info,
                          std::wstring& diagOut);
void DecodePacketToMono(const BYTE* data, UINT32 frames, const WAVEFORMATEX* wf,
                        bool silent, std::vector<float>& mono);
void EncodeMono(const float* mono, UINT32 frames, const WAVEFORMATEX* wf, BYTE* out);

struct EngineConfig {
    std::wstring captureMatch;  // mic name substring, e.g. L"Xtrike"; empty = auto physical mic
    std::wstring captureIdHint; // previously chosen mic device id (tried first if non-virtual)
    std::wstring renderMatch;   // virtual cable render target name, e.g. L"CABLE Input"
    std::wstring tapId;         // headphone output device id; empty = default render
    std::wstring modelPath;     // gtcrn_simple.onnx (or denoiser_model.onnx under CM_LEGACY_DF)
    std::wstring logPath;       // df-log.txt (full path in ExeDir)
    float strength = 1.0f;      // 0 = raw passthrough, 1 = fully denoised
    bool tapEnabled = false;    // Hear Yourself: also render directly to tapId/default render
};

class Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool Start(const EngineConfig& cfg, std::wstring& err);
    void Stop();
    void SetStrength(float s);
    void SetTapEnabled(bool on);
    void SetTapDevice(const std::wstring& id);
    void SetCaptureDevice(const std::wstring& id, const std::wstring& name);
    bool IsRunning() const { return running_.load(); }
    bool IsWarmed() const { return warmed_.load(); }

    // Formats concise UI status text including negotiated mic & cable periods.
    std::wstring StatusSummary(bool tapFallback) const;

    // Callbacks (invoked from engine threads; UI posts messages).
    std::function<void(const std::wstring&)> onStatus;
    std::function<void(const std::wstring&)> onFailed;
    std::function<void()> onTapFailed;
    std::function<void()> onWarmed;

private:
    EngineConfig cfg_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> warmed_{false};
    std::atomic<float> strength_{1.0f};
    std::atomic<bool> tapOn_{false};
    HANDLE thCap_ = nullptr, thWork_ = nullptr, thRen_ = nullptr, thTap_ = nullptr;
    FrameRing<8> ringCap_, ringCable_, ringTap_;
    std::atomic<bool> reacqCap_{false}, reacqRen_{false}, reacqTap_{false};
    std::atomic<bool> tapFailed_{false};
    HANDLE tapEv_ = nullptr;

    // Negotiated WASAPI period telemetry (microseconds, 0 = not yet opened).
    std::atomic<int> capPeriodUs_{0};
    std::atomic<int> renPeriodUs_{0};
    std::atomic<bool> capLowLat_{false};
    std::atomic<bool> renLowLat_{false};

    CRITICAL_SECTION logCs_{};
    bool logCsInit_ = false;
    std::wstring tapId_;
    CRITICAL_SECTION tapIdCs_{};
    bool tapIdCsInit_ = false;
    std::wstring capIdOverride_, capNameOverride_;
    CRITICAL_SECTION capIdCs_{};
    bool capIdCsInit_ = false;

    std::wstring TapIdNow();
    void CaptureHintsNow(std::wstring& idOut, std::wstring& nameOut);

    IMMDeviceEnumerator* notifEn_ = nullptr;
    IMMNotificationClient* notif_ = nullptr;
    void Log(const std::wstring& s);
    void LogThrottled(ULONGLONG& lastTick, const std::wstring& s);

    static DWORD WINAPI CapThread(LPVOID p);
    static DWORD WINAPI WorkThread(LPVOID p);
    static DWORD WINAPI RenThread(LPVOID p);
    static DWORD WINAPI TapThread(LPVOID p);
    void CapLoop();
    void WorkLoop();
    void RenLoop(bool tap);
};

} // namespace cm2
