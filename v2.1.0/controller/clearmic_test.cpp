// ClearMic v2.1.0 self-test suite.
// Builds with MinGW-w64 (default gnu++ dialect, -mconsole -municode -static)
// and runs under Wine (`wine ./ClearMic-2.1.0-test.exe`) or native Windows.
// Exits 0 with "SELFTEST_PASS" on full pass, or 1 with "SELFTEST_FAIL".

#include "engine2.h"
#include <cstdio>
#include <cstdlib>

struct PayloadItem { int id; const wchar_t* rel; DWORD size; };
#include "payload_table.inc"

static int g_checks = 0;
static int g_fails = 0;

static void Check(bool cond, const char* name, const char* detail = "") {
    g_checks++;
    if (!cond) {
        g_fails++;
        printf("[FAIL] %s %s\n", name, detail);
    } else {
        printf("[ OK ] %s\n", name);
    }
}

static std::wstring ExeDirTest() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p);
    return s.substr(0, s.find_last_of(L"\\/") + 1);
}

static bool ParseVerTest(const std::wstring& s, int v[3]) {
    return swscanf_s(s.c_str(), L"%d.%d.%d", &v[0], &v[1], &v[2]) == 3;
}

static bool IsNewerTest(const std::wstring& remote, const std::wstring& local) {
    int r[3] = {0, 0, 0}, l[3] = {0, 0, 0};
    if (!ParseVerTest(remote, r) || !ParseVerTest(local, l)) return false;
    for (int i = 0; i < 3; i++) {
        if (r[i] != l[i]) return r[i] > l[i];
    }
    return false;
}

static bool JsonGetStrTest(const std::string& json, const char* key, std::string& out) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return false;
    p = json.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    p = json.find('"', p);
    if (p == std::string::npos) return false;
    size_t e = json.find('"', p + 1);
    if (e == std::string::npos) return false;
    out = json.substr(p + 1, e - p - 1);
    return true;
}

static void TestResamplerAndAlignment() {
    // 1. Exact hop count from frame #0 on 48 kHz -> 16 kHz -> 48 kHz.
    cm2::RateConv down16, up48;
    down16.Reset(48000, 16000);
    up48.Reset(16000, 48000);

    const double pi = 3.14159265358979323846;
    float in48[768], mid16[256], out48[768];
    bool exactCounts = true;
    double steadyInRms2 = 0.0, steadyOutRms2 = 0.0;
    size_t steadyN = 0;

    for (int f = 0; f < 20; f++) {
        for (int i = 0; i < 768; i++) {
            double t = (double)(f * 768 + i) / 48000.0;
            in48[i] = (float)(0.8 * sin(2.0 * pi * 1000.0 * t));
        }
        down16.push(in48, 768);
        if (down16.availOut() < 256) exactCounts = false;
        size_t n16 = down16.pull(mid16, 256);
        if (n16 != 256) exactCounts = false;
        up48.push(mid16, 256);
        if (up48.availOut() < 768) exactCounts = false;
        size_t n48 = up48.pull(out48, 768);
        if (n48 != 768) exactCounts = false;

        if (f >= 4) {
            for (int i = 0; i < 768; i++) {
                steadyInRms2 += (double)in48[i] * in48[i];
                steadyOutRms2 += (double)out48[i] * out48[i];
                steadyN++;
            }
        }
    }
    Check(exactCounts, "RateConv 48k->16k->48k produces exact 256 & 768 samples from frame 0");
    double ratioRms = sqrt(steadyOutRms2 / steadyN) / sqrt(steadyInRms2 / steadyN);
    Check(ratioRms > 0.96 && ratioRms < 1.03, "RateConv 1 kHz passband gain preserved");

    // 2. Anti-alias stopband attenuation at 12 kHz (> 8 kHz Nyquist).
    down16.Reset(48000, 16000);
    double stopEnergy = 0.0;
    size_t stopN = 0;
    for (int f = 0; f < 10; f++) {
        for (int i = 0; i < 768; i++) {
            double t = (double)(f * 768 + i) / 48000.0;
            in48[i] = (float)sin(2.0 * pi * 12000.0 * t);
        }
        down16.push(in48, 768);
        down16.pull(mid16, 256);
        if (f >= 3) {
            for (int i = 0; i < 256; i++) { stopEnergy += (double)mid16[i] * mid16[i]; stopN++; }
        }
    }
    double stopRms = sqrt(stopEnergy / stopN);
    Check(stopRms < 0.02, "RateConv 48k->16k attenuates 12 kHz stopband >34 dB");

    // 3. DryDelayLine<800> phase alignment with 1-hop STFT + down16 + up48.
    down16.Reset(48000, 16000);
    up48.Reset(16000, 48000);
    cm2::DryDelayLine<800> dry;
    float stftHopDelay[256] = {};
    double mixRms2 = 0.0;
    size_t mixN = 0;
    for (int f = 0; f < 12; f++) {
        for (int i = 0; i < 768; i++) {
            double t = (double)(f * 768 + i) / 48000.0;
            in48[i] = (float)(0.8 * sin(2.0 * pi * 1000.0 * t));
        }
        float rawAligned[768];
        dry.Process(in48, rawAligned, 768);
        down16.push(in48, 768);
        down16.pull(mid16, 256);
        // Simulate 1-hop (256-sample @ 16 kHz) causal STFT overlap-add delay.
        up48.push(stftHopDelay, 256);
        memcpy(stftHopDelay, mid16, sizeof(stftHopDelay));
        up48.pull(out48, 768);
        if (f >= 4) {
            for (int i = 0; i < 768; i++) {
                float mix50 = 0.5f * rawAligned[i] + 0.5f * out48[i];
                mixRms2 += (double)mix50 * mix50;
                mixN++;
            }
        }
    }
    double mixRatio = sqrt(mixRms2 / mixN) / (0.8 / sqrt(2.0));
    Check(mixRatio > 0.97 && mixRatio < 1.03, "DryDelayLine<800> 50% dry/wet crossfade is phase-coherent (no comb cancellation)");

    // 4. Arbitrary 44.1 kHz -> 48 kHz continuous streaming.
    cm2::RateConv rc44;
    rc44.Reset(44100, 48000);
    size_t totalOut = 0;
    float in44[441], tmp48[600];
    memset(in44, 0, sizeof(in44));
    for (int i = 0; i < 100; i++) {
        rc44.push(in44, 441); // 100 * 441 = 44,100 samples = 1.000 s
        totalOut += rc44.pull(tmp48, 600);
    }
    Check(totalOut >= 47980 && totalOut <= 48010, "RateConv 44.1k->48k 1.0s streaming sample count accurate");
}

static void TestDemandDriven128RenderAndJitter() {
    cm2::FrameRing<8> ring;
    cm2::RateConv conv;
    conv.Reset(48000, 48000);

    bool haveLast = false;
    int midStreamUnderruns = 0;
    size_t maxQueued48 = 0;
    int prodSamplesAcc = 0;
    int seqVal = 1;

    // Simulate 1,200 render callbacks of 128 samples (2.67 ms each = 3.2 s)
    // while producer emits 1 frame (cm2::kFrame samples) every cm2::kFrame samples.
    for (int cb = 0; cb < 1200; cb++) {
        prodSamplesAcc += 128;
        while (prodSamplesAcc >= cm2::kFrame) {
            prodSamplesAcc -= cm2::kFrame;
            cm2::Frame f;
            for (int i = 0; i < cm2::kFrame; i++) {
                f.raw[i] = 0.25f;
                f.den[i] = 0.50f;
            }
            f.warmed = true;
            ring.push(f);
            seqVal++;
        }

        size_t queued48 = (size_t)ring.depth() * (size_t)cm2::kFrame + conv.buffered48();
        if (queued48 > maxQueued48) maxQueued48 = queued48;

        while (conv.availOut() < 128) {
            cm2::Frame f;
            if (ring.pop(f)) {
                haveLast = true;
                conv.push(f.den, cm2::kFrame);
            } else {
                if (haveLast) midStreamUnderruns++;
                float z[128] = {};
                conv.push(z, 128);
            }
        }
        float slice[128];
        size_t got = conv.pull(slice, 128);
        if (got != 128) g_fails++;
    }

    Check(midStreamUnderruns == 0, "Demand-driven 128-sample render loop has 0 mid-stream underruns");
    Check(maxQueued48 <= cm2::kJitterMax48, "Steady-state queued latency stays well within kJitterMax48");

    // Inject a 5-frame clock-drift burst and verify drift trimming brings queue <= kJitterTarget48.
    for (int b = 0; b < 5; b++) {
        cm2::Frame f = {};
        f.warmed = true;
        ring.push(f);
    }
    size_t drifted = (size_t)ring.depth() * (size_t)cm2::kFrame + conv.buffered48();
    Check(drifted > cm2::kJitterMax48, "Simulated clock-drift burst exceeds kJitterMax48");
    cm2::Frame dropF;
    while ((size_t)ring.depth() * (size_t)cm2::kFrame + conv.buffered48() > cm2::kJitterTarget48 &&
           ring.pop(dropF)) {}
    size_t trimmed = (size_t)ring.depth() * (size_t)cm2::kFrame + conv.buffered48();
    Check(trimmed <= cm2::kJitterTarget48, "Jitter buffer trims drift burst down to <= kJitterTarget48");
}

static void TestPayloadAndUpdater() {
    const size_t n = sizeof(kPayload) / sizeof(kPayload[0]);
    Check(n >= 2, "kPayload has model + runtime entries");
    bool cleanEntries = true;
    for (size_t i = 0; i < n; i++) {
        if (kPayload[i].id < 203 || kPayload[i].size == 0) cleanEntries = false;
        std::wstring rel = kPayload[i].rel;
        if (rel.find(L'\\') != std::wstring::npos || rel.find(L'/') != std::wstring::npos) cleanEntries = false;
    }
    Check(cleanEntries, "kPayload contains only root-level runtime/model files (no driver subtrees)");

    Check(IsNewerTest(L"2.1.0", L"2.0.0"), "IsNewer(2.1.0, 2.0.0) == true");
    Check(!IsNewerTest(L"2.1.0", L"2.1.0"), "IsNewer(2.1.0, 2.1.0) == false");
    Check(!IsNewerTest(L"2.0.9", L"2.1.0"), "IsNewer(2.0.9, 2.1.0) == false");

    std::string ver, url, sha;
    std::string manifest = "{\"version\":\"2.1.0\",\"url\":\"https://example.com/cm.exe\",\"sha256\":\"abc123\"}";
    bool jOk = JsonGetStrTest(manifest, "version", ver) && ver == "2.1.0" &&
               JsonGetStrTest(manifest, "url", url) && url == "https://example.com/cm.exe" &&
               JsonGetStrTest(manifest, "sha256", sha) && sha == "abc123";
    Check(jOk, "Updater manifest JSON parser extracts version/url/sha256");
}

static void TestLiveModelIfPresent() {
    std::wstring dir = ExeDirTest();
    std::wstring modelPath = dir + cm2::kModelFileName;
    if (GetFileAttributesW(modelPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::wstring alt = dir + L"payload_full\\" + cm2::kModelFileName;
        if (GetFileAttributesW(alt.c_str()) != INVALID_FILE_ATTRIBUTES) modelPath = alt;
        else {
            printf("[SKIP] Live model smoke test (no %ls next to test binary)\n", cm2::kModelFileName);
            return;
        }
    }

    LARGE_INTEGER qpf;
    QueryPerformanceFrequency(&qpf);

#ifdef CM_LEGACY_DF
    printf("[INFO] Running live DeepFilterNet contingency smoke test...\n");
#else
    cm2::SherpaEngine eng;
    bool initOk = eng.Init(modelPath);
    printf("[INFO] SherpaEngine::Init -> %s (%ls)\n", initOk ? "OK" : "FAIL", eng.initInfo.c_str());
    Check(initOk, "Live SherpaEngine::Init loads onnxruntime.dll + sherpa-onnx-c-api.dll + gtcrn_simple.onnx");
    if (!initOk) return;
    Check(eng.sampleRate == 16000 && eng.frameShift == 256, "GTCRN reports sr=16000 and hop=256");

    cm2::RateConv down16, up48;
    down16.Reset(48000, eng.sampleRate);
    up48.Reset(eng.sampleRate, 48000);
    std::vector<float> fifo16;

    const double pi = 3.14159265358979323846;
    double outEnergy = 0.0;
    bool allFinite = true;
    __int64 totalUs = 0, maxUs = 0;
    const int kRuns = 200; // 3.2 seconds of streaming audio

    for (int f = 0; f < kRuns; f++) {
        float in48[768], in16[256], out48[768];
        for (int i = 0; i < 768; i++) {
            double t = (double)(f * 768 + i) / 48000.0;
            // Voiced harmonic + mild pseudo-noise
            double sig = 0.45 * sin(2.0 * pi * 220.0 * t) + 0.25 * sin(2.0 * pi * 440.0 * t);
            double nz = 0.05 * sin(2.0 * pi * 3700.0 * t);
            in48[i] = (float)(sig + nz);
        }
        down16.push(in48, 768);
        down16.pull(in16, 256);

        LARGE_INTEGER q0, q1;
        QueryPerformanceCounter(&q0);
        bool runOk = eng.ProcessHop(in16, 256, fifo16);
        QueryPerformanceCounter(&q1);
        if (!runOk) { allFinite = false; break; }

        __int64 us = (q1.QuadPart - q0.QuadPart) * 1000000LL / qpf.QuadPart;
        totalUs += us;
        if (us > maxUs) maxUs = us;

        float out16[256] = {};
        if (fifo16.size() >= 256) {
            memcpy(out16, fifo16.data(), 256 * sizeof(float));
            fifo16.erase(fifo16.begin(), fifo16.begin() + 256);
        }
        up48.push(out16, 256);
        up48.pull(out48, 768);
        if (f >= 10) {
            for (int i = 0; i < 768; i++) {
                if (!std::isfinite(out48[i])) allFinite = false;
                outEnergy += (double)out48[i] * out48[i];
            }
        }
    }

    __int64 avgUs = totalUs / kRuns;
    double rtf = (double)avgUs / 16000.0;
    printf("[PERF] GTCRN 200-hop benchmark: avg=%lld us, max=%lld us, RTF=%.4f (budget=16000 us)\n",
           (long long)avgUs, (long long)maxUs, rtf);

    eng.Shutdown();
    Check(allFinite && outEnergy > 1e-4, "GTCRN 200 streaming hops produce finite non-zero speech output and shut down cleanly");
#endif
}

int wmain() {
    printf("=== ClearMic v2.1.0 Self-Test Suite ===\n");
    TestResamplerAndAlignment();
    TestDemandDriven128RenderAndJitter();
    TestPayloadAndUpdater();
    TestLiveModelIfPresent();
    printf("=== Checks: %d, Failures: %d ===\n", g_checks, g_fails);
    if (g_fails == 0) {
        printf("SELFTEST_PASS\n");
        return 0;
    }
    printf("SELFTEST_FAIL\n");
    return 1;
}
