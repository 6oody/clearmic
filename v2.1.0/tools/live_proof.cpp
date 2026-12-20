// ClearMic-LiveProof.exe — real-mic + live Discord call measurement & WAV proof tool.
// Compiles under MinGW-w64 (default gnu++ dialect, no -std=, no AVX2/FMA).
// Writes ONLY to ExeDir() (G:\ClearMic\): proof-report.txt, proof-raw-mic.wav,
// proof-clean-cable.wav. Never writes to C: and never changes default audio devices.

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <avrt.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#ifndef WAVE_FORMAT_EXTENSIBLE
#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "live_proof_analysis.h"

static const IID kIidAudioClient3 =
    {0x7ED4EE07, 0x8E67, 0x4CD4, {0x8C, 0x1A, 0x2B, 0x7A, 0x59, 0x87, 0xAD, 0x42}};

class ICmAudioClient3 : public IAudioClient {
public:
    // IAudioClient2 slots (15..17)
    virtual HRESULT STDMETHODCALLTYPE IsOffloadCapable(int Category, BOOL* pbOffloadCapable) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetClientProperties(const void* pProperties) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBufferSizeLimits(
        const WAVEFORMATEX* pFormat, BOOL bEventDriven,
        REFERENCE_TIME* phnsMinBufferDuration, REFERENCE_TIME* phnsMaxBufferDuration) = 0;
    // IAudioClient3 slots (18..20)
    virtual HRESULT STDMETHODCALLTYPE GetSharedModeEnginePeriod(
        const WAVEFORMATEX* pFormat, UINT32* pDefaultPeriodInFrames,
        UINT32* pFundamentalPeriodInFrames, UINT32* pMinPeriodInFrames,
        UINT32* pMaxPeriodInFrames) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSharedModeEnginePeriod(
        WAVEFORMATEX** ppFormat, UINT32* pCurrentPeriodInFrames) = 0;
    virtual HRESULT STDMETHODCALLTYPE InitializeSharedAudioStream(
        DWORD StreamFlags, UINT32 PeriodInFrames,
        const WAVEFORMATEX* pFormat, LPCGUID AudioSessionGuid) = 0;
};

template<class T> struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { if (p) p->Release(); }
    T** out() { return &p; }
    T* get() const { return p; }
    T* operator->() const { return p; }
    void reset() { if (p) { p->Release(); p = nullptr; } }
    bool ok() const { return p != nullptr; }
};

static std::wstring ExeDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p);
    size_t pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"" : s.substr(0, pos + 1);
}

static std::string Utf8FromWide(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string u8((size_t)(n - 1), 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &u8[0], n, nullptr, nullptr);
    return u8;
}

static bool ContainsCI(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= hay.size(); i++) {
        bool m = true;
        for (size_t k = 0; k < needle.size(); k++) {
            if (towlower(hay[i + k]) != towlower(needle[k])) { m = false; break; }
        }
        if (m) return true;
    }
    return false;
}

static bool IsVirtualLoopbackName(const std::wstring& nm) {
    return ContainsCI(nm, L"CABLE") || ContainsCI(nm, L"VB-Audio") || ContainsCI(nm, L"Stereo Mix");
}

static bool PrefReadString(const wchar_t* name, std::wstring& out) {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ClearMic", 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    wchar_t buf[512];
    DWORD cb = sizeof(buf), t = 0;
    bool ok = RegQueryValueExW(h, name, nullptr, &t, (BYTE*)buf, &cb) == ERROR_SUCCESS && t == REG_SZ;
    if (ok) out = buf;
    RegCloseKey(h);
    return ok;
}

static bool DeviceFriendlyName(IMMDevice* d, std::wstring& out) {
    if (!d) return false;
    ComPtr<IPropertyStore> ps;
    if (FAILED(d->OpenPropertyStore(STGM_READ, ps.out())) || !ps.ok()) return false;
    PROPVARIANT v;
    PropVariantInit(&v);
    PROPERTYKEY k = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
    if (FAILED(ps->GetValue(k, &v))) return false;
    bool ok = false;
    if (v.vt == VT_LPWSTR && v.pwszVal) { out = v.pwszVal; ok = true; }
    PropVariantClear(&v);
    return ok;
}

static IMMDevice* FindNamedEndpoint(IMMDeviceEnumerator* en, EDataFlow flow, const std::wstring& needle) {
    if (!en || needle.empty()) return nullptr;
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, col.out())) || !col.ok()) return nullptr;
    UINT n = 0;
    col->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        ComPtr<IMMDevice> d;
        if (FAILED(col->Item(i, d.out())) || !d.ok()) continue;
        std::wstring nm;
        if (DeviceFriendlyName(d.get(), nm) && ContainsCI(nm, needle)) {
            IMMDevice* r = d.get();
            r->AddRef();
            return r;
        }
    }
    return nullptr;
}

static std::wstring ExtractCoreMicName(const std::wstring& nm) {
    size_t lp = nm.find(L'(');
    size_t rp = nm.rfind(L')');
    if (lp == std::wstring::npos || rp == std::wstring::npos || rp <= lp + 1) return nm;
    std::wstring inner = nm.substr(lp + 1, rp - lp - 1);
    size_t dash = inner.find(L'-');
    if (dash != std::wstring::npos && dash <= 4) {
        bool digits = dash > 0;
        for (size_t i = 0; i < dash; i++) {
            if (inner[i] < L'0' || inner[i] > L'9') { digits = false; break; }
        }
        if (digits) {
            size_t s = dash + 1;
            while (s < inner.size() && inner[s] == L' ') s++;
            if (s < inner.size()) return inner.substr(s);
        }
    }
    return inner;
}

static IMMDevice* FindPhysicalMic(IMMDeviceEnumerator* en, const std::wstring& idHint, const std::wstring& nameHint) {
    if (!en) return nullptr;
    if (!idHint.empty()) {
        IMMDevice* d = nullptr;
        if (SUCCEEDED(en->GetDevice(idHint.c_str(), &d)) && d) {
            DWORD st = 0;
            std::wstring nm;
            if (SUCCEEDED(d->GetState(&st)) && st == DEVICE_STATE_ACTIVE &&
                DeviceFriendlyName(d, nm) && !IsVirtualLoopbackName(nm)) {
                return d;
            }
            d->Release();
        }
    }
    ComPtr<IMMDeviceCollection> col;
    if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, col.out())) && col.ok()) {
        UINT n = 0;
        col->GetCount(&n);
        if (!nameHint.empty()) {
            std::wstring core = ExtractCoreMicName(nameHint);
            for (int pass = 0; pass < 2; pass++) {
                const std::wstring& pat = (pass == 0) ? nameHint : core;
                if (pat.empty()) continue;
                for (UINT i = 0; i < n; i++) {
                    ComPtr<IMMDevice> d;
                    if (FAILED(col->Item(i, d.out())) || !d.ok()) continue;
                    std::wstring nm;
                    if (DeviceFriendlyName(d.get(), nm) && !IsVirtualLoopbackName(nm) && ContainsCI(nm, pat)) {
                        IMMDevice* r = d.get();
                        r->AddRef();
                        return r;
                    }
                }
            }
        }
    }
    {
        IMMDevice* def = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eCapture, eConsole, &def)) && def) {
            std::wstring nm;
            if (DeviceFriendlyName(def, nm) && !IsVirtualLoopbackName(nm)) return def;
            def->Release();
        }
    }
    if (col.ok()) {
        UINT n = 0;
        col->GetCount(&n);
        for (UINT i = 0; i < n; i++) {
            ComPtr<IMMDevice> d;
            if (FAILED(col->Item(i, d.out())) || !d.ok()) continue;
            std::wstring nm;
            if (DeviceFriendlyName(d.get(), nm) && !IsVirtualLoopbackName(nm)) {
                IMMDevice* r = d.get();
                r->AddRef();
                return r;
            }
        }
    }
    return nullptr;
}

struct StreamMeta {
    UINT32 sampleRate = 48000;
    UINT32 periodFrames = 480;
    UINT32 bufferFrames = 480;
    bool lowLatency = false;
    bool eventDriven = false;
};

static bool OpenSharedStream(IMMDevice* dev, HANDLE ev, IAudioClient** outClient, WAVEFORMATEX** outWf, StreamMeta& meta) {
    meta = StreamMeta();
    *outClient = nullptr;
    *outWf = nullptr;
    ComPtr<IAudioClient> ac;
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.out())) || !ac.ok()) return false;
    WAVEFORMATEX* wf = nullptr;
    if (FAILED(ac->GetMixFormat(&wf)) || !wf) return false;
    meta.sampleRate = wf->nSamplesPerSec ? wf->nSamplesPerSec : 48000;
    UINT32 minTarget = (UINT32)((128ULL * meta.sampleRate + 47999ULL) / 48000ULL);
    if (minTarget < 64) minTarget = 64;

    bool initOk = false;
    if (ev) {
        ComPtr<ICmAudioClient3> ac3;
        if (SUCCEEDED(ac->QueryInterface(kIidAudioClient3, (void**)ac3.out())) && ac3.ok()) {
            UINT32 defF = 0, fundF = 0, minF = 0, maxF = 0;
            if (SUCCEEDED(ac3->GetSharedModeEnginePeriod(wf, &defF, &fundF, &minF, &maxF)) && minF > 0) {
                UINT32 step = fundF > 0 ? fundF : 1;
                UINT32 reqF = minF;
                while (reqF < minTarget && reqF + step <= maxF) reqF += step;
                if (reqF > maxF) reqF = maxF;
                if (SUCCEEDED(ac3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, reqF, wf, nullptr))) {
                    initOk = true;
                    meta.periodFrames = reqF;
                    meta.lowLatency = (reqF <= minTarget * 2);
                    meta.eventDriven = true;
                }
            }
        }
        if (!initOk) {
            ac.reset();
            if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.out())) && ac.ok()) {
                if (SUCCEEDED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 100000, 0, wf, nullptr))) {
                    initOk = true;
                    meta.eventDriven = true;
                }
            }
        }
    }
    if (!initOk) {
        ac.reset();
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.out())) && ac.ok()) {
            if (SUCCEEDED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 100000, 0, wf, nullptr))) {
                initOk = true;
            }
        }
    }
    if (!initOk || !ac.ok()) {
        CoTaskMemFree(wf);
        return false;
    }
    if (meta.eventDriven && ev && FAILED(ac->SetEventHandle(ev))) {
        CoTaskMemFree(wf);
        return false;
    }
    ac->GetBufferSize(&meta.bufferFrames);
    if (meta.periodFrames == 0) {
        REFERENCE_TIME defP = 0, minP = 0;
        if (SUCCEEDED(ac->GetDevicePeriod(&defP, &minP)) && defP > 0) {
            meta.periodFrames = (UINT32)(((ULONGLONG)defP * meta.sampleRate + 5000000ULL) / 10000000ULL);
        }
        if (meta.periodFrames == 0) meta.periodFrames = meta.sampleRate / 100;
    }
    *outWf = wf;
    *outClient = ac.get();
    (*outClient)->AddRef();
    return true;
}

static void DecodeMono(const BYTE* data, UINT32 frames, const WAVEFORMATEX* wf, bool silent, std::vector<float>& out) {
    out.assign(frames, 0.0f);
    if (silent || !data || !wf) return;
    bool isFloat = false; int bits = 16;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) isFloat = true;
    else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE* wfx = (const WAVEFORMATEXTENSIBLE*)wf;
        if (wfx->SubFormat.Data1 == 3) isFloat = true;
        else if (wfx->SubFormat.Data1 == 1) bits = wf->wBitsPerSample;
        else return;
    } else if (wf->wFormatTag == WAVE_FORMAT_PCM) bits = wf->wBitsPerSample;
    else return;
    int ch = wf->nChannels < 1 ? 1 : wf->nChannels;
    for (UINT32 f = 0; f < frames; f++) {
        double acc = 0.0;
        for (int c = 0; c < ch; c++) {
            size_t i = (size_t)f * ch + c;
            if (isFloat) acc += ((const float*)data)[i];
            else if (bits == 16) acc += ((const short*)data)[i] / 32768.0;
            else if (bits == 32) acc += ((const int*)data)[i] / 2147483648.0;
            else if (bits == 8) acc += ((int)data[i] - 128) / 128.0;
        }
        float v = (float)(acc / ch);
        if (v < -1.0f) v = -1.0f;
        if (v > 1.0f) v = 1.0f;
        out[f] = v;
    }
}

static void EncodeMono(const float* mono, UINT32 frames, const WAVEFORMATEX* wf, BYTE* out) {
    if (!mono || !wf || !out) return;
    bool isFloat = false; int bits = 16;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) isFloat = true;
    else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE* wfx = (const WAVEFORMATEXTENSIBLE*)wf;
        if (wfx->SubFormat.Data1 == 3) isFloat = true;
        else if (wfx->SubFormat.Data1 == 1) bits = wf->wBitsPerSample;
        else return;
    } else if (wf->wFormatTag == WAVE_FORMAT_PCM) bits = wf->wBitsPerSample;
    else return;
    int ch = wf->nChannels < 1 ? 1 : wf->nChannels;
    for (UINT32 f = 0; f < frames; f++) {
        float v = mono[f];
        if (!std::isfinite(v)) v = 0.0f;
        if (v < -1.0f) v = -1.0f;
        if (v > 1.0f) v = 1.0f;
        for (int c = 0; c < ch; c++) {
            size_t i = (size_t)f * ch + c;
            if (isFloat) ((float*)out)[i] = v;
            else if (bits == 16) ((short*)out)[i] = (short)(v * 32767.0f);
            else if (bits == 32) ((int*)out)[i] = (int)(v * 2147483647.0f);
            else if (bits == 8) out[i] = (BYTE)(v * 127.0f + 128.0f);
        }
    }
}

static std::vector<float> ResampleLinearTo48k(const std::vector<float>& in, UINT32 inRate) {
    if (inRate == 48000 || in.empty()) return in;
    size_t outN = (size_t)((double)in.size() * 48000.0 / (double)inRate);
    std::vector<float> out(outN, 0.0f);
    double step = (double)inRate / 48000.0;
    for (size_t i = 0; i < outN; i++) {
        double p = i * step;
        size_t i0 = (size_t)p;
        double f = p - (double)i0;
        float a = in[i0 < in.size() ? i0 : in.size() - 1];
        float b = in[(i0 + 1) < in.size() ? (i0 + 1) : (in.size() - 1)];
        out[i] = (float)(a * (1.0 - f) + b * f);
    }
    return out;
}

static bool WriteWav48kMono16(const std::wstring& path, const std::vector<float>& samples) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    uint32_t dataBytes = (uint32_t)(samples.size() * sizeof(int16_t));
    uint32_t riffSize = 36 + dataBytes;
    struct WavHdr {
        char riff[4]; uint32_t rSize; char wave[4];
        char fmt[4]; uint32_t fmtSize; uint16_t fmtTag; uint16_t ch;
        uint32_t sr; uint32_t byteRate; uint16_t align; uint16_t bits;
        char data[4]; uint32_t dSize;
    } hdr = {
        {'R','I','F','F'}, riffSize, {'W','A','V','E'},
        {'f','m','t',' '}, 16, 1, 1, 48000, 96000, 2, 16,
        {'d','a','t','a'}, dataBytes
    };
    DWORD wr = 0;
    bool ok = WriteFile(f, &hdr, sizeof(hdr), &wr, nullptr) && wr == sizeof(hdr);
    std::vector<int16_t> pcm(samples.size());
    for (size_t i = 0; i < samples.size(); i++) {
        float v = samples[i];
        if (!std::isfinite(v)) v = 0.0f;
        if (v < -1.0f) v = -1.0f;
        if (v > 1.0f) v = 1.0f;
        pcm[i] = (int16_t)(v * 32767.0f);
    }
    if (ok && !pcm.empty()) ok = WriteFile(f, pcm.data(), dataBytes, &wr, nullptr) && wr == dataBytes;
    CloseHandle(f);
    return ok;
}

static bool AppendReport(const std::string& text) {
    std::wstring path = ExeDir() + L"proof-report.txt";
    HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = WriteFile(f, text.data(), (DWORD)text.size(), &wr, nullptr) && wr == text.size();
    CloseHandle(f);
    return ok;
}

static void DescribeVolume(IMMDevice* dev, std::string& outLine) {
    ComPtr<IAudioEndpointVolume> vol;
    if (FAILED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)vol.out())) || !vol.ok()) {
        outLine = "vol=N/A mute=N/A";
        return;
    }
    BOOL mute = FALSE;
    float scalar = -1.0f;
    vol->GetMute(&mute);
    vol->GetMasterVolumeLevelScalar(&scalar);
    char b[64];
    snprintf(b, sizeof(b), "vol=%.2f mute=%d", scalar, mute ? 1 : 0);
    outLine = b;
}

// ---- Mode 1: Direct VB-Cable loopback latency test (ClearMic OFF) ----
static int RunCableLatencyTest() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IMMDeviceEnumerator), (void**)en.out())) || !en.ok()) {
        printf("ERROR: MMDeviceEnumerator failed.\n");
        CoUninitialize();
        return 1;
    }

    ComPtr<IMMDevice> renDev;
    ComPtr<IMMDevice> capDev;
    renDev.p = FindNamedEndpoint(en.get(), eRender, L"CABLE Input");
    capDev.p = FindNamedEndpoint(en.get(), eCapture, L"CABLE Output");
    if (!renDev.ok() || !capDev.ok()) {
        printf("ERROR: VB-Cable endpoints (CABLE Input / CABLE Output) not found.\n");
        CoUninitialize();
        return 1;
    }

    std::wstring renName, capName;
    DeviceFriendlyName(renDev.get(), renName);
    DeviceFriendlyName(capDev.get(), capName);
    std::string renVol, capVol;
    DescribeVolume(renDev.get(), renVol);
    DescribeVolume(capDev.get(), capVol);

    HANDLE renEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE capEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ComPtr<IAudioClient> renCli, capCli;
    WAVEFORMATEX* renWf = nullptr;
    WAVEFORMATEX* capWf = nullptr;
    StreamMeta renMeta, capMeta;

    if (!OpenSharedStream(capDev.get(), capEv, capCli.out(), &capWf, capMeta) ||
        !OpenSharedStream(renDev.get(), renEv, renCli.out(), &renWf, renMeta)) {
        printf("ERROR: Failed to open VB-Cable WASAPI streams.\n");
        if (renWf) CoTaskMemFree(renWf);
        if (capWf) CoTaskMemFree(capWf);
        CloseHandle(renEv); CloseHandle(capEv);
        CoUninitialize();
        return 1;
    }

    ComPtr<IAudioRenderClient> renSvc;
    ComPtr<IAudioCaptureClient> capSvc;
    auto cleanup = [&] {
        renCli->Stop(); capCli->Stop();
        CoTaskMemFree(renWf); CoTaskMemFree(capWf);
        CloseHandle(renEv); CloseHandle(capEv);
    };
    if (FAILED(renCli->GetService(__uuidof(IAudioRenderClient), (void**)renSvc.out())) ||
        FAILED(capCli->GetService(__uuidof(IAudioCaptureClient), (void**)capSvc.out())) ||
        !renSvc.ok() || !capSvc.ok()) {
        printf("ERROR: Cannot access both VB-Cable endpoints.\n");
        cleanup();
        CoUninitialize();
        return 1;
    }

    printf("\n=== ClearMic-LiveProof: Direct VB-Cable Transit Latency ===\n");
    printf("Render  : %s (%u Hz, period=%u f / %.2f ms, buf=%u f, %s, %s)\n",
           Utf8FromWide(renName).c_str(), renMeta.sampleRate, renMeta.periodFrames,
           1000.0 * renMeta.periodFrames / renMeta.sampleRate, renMeta.bufferFrames,
           renMeta.lowLatency ? "low-lat" : "shared", renVol.c_str());
    printf("Capture : %s (%u Hz, period=%u f / %.2f ms, buf=%u f, %s, %s)\n",
           Utf8FromWide(capName).c_str(), capMeta.sampleRate, capMeta.periodFrames,
           1000.0 * capMeta.periodFrames / capMeta.sampleRate, capMeta.bufferFrames,
           capMeta.lowLatency ? "low-lat" : "shared", capVol.c_str());

    LARGE_INTEGER qpf;
    QueryPerformanceFrequency(&qpf);

    // Build 5 pulses at 48 kHz spaced 500 ms apart (first at 250 ms)
    const int kNumPulses = 5;
    const size_t kPulseLen = 96; // 2 ms @ 48 kHz
    std::vector<float> pulseShape(kPulseLen);
    const double pi = 3.14159265358979323846;
    for (size_t i = 0; i < kPulseLen; i++) {
        double win = 0.5 * (1.0 - cos(2.0 * pi * i / (kPulseLen - 1)));
        pulseShape[i] = (float)(0.6 * win * sin(2.0 * pi * 2000.0 * i / 48000.0));
    }

    std::atomic<bool> stopCap(false);
    std::vector<float> capRaw;
    proof::Clock clock;

    struct CapArg {
        IAudioCaptureClient* svc;
        WAVEFORMATEX* wf;
        HANDLE ev;
        bool eventDriven;
        std::atomic<bool>* stop;
        std::vector<float>* samples;
        proof::Clock* clock;
    } capArg = { capSvc.get(), capWf, capEv, capMeta.eventDriven, &stopCap, &capRaw, &clock };

    HANDLE hCapTh = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        CapArg* a = (CapArg*)p;
        DWORD mm = 0; HANDLE hMm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mm);
        std::vector<float> tmp;
        while (!a->stop->load()) {
            WaitForSingleObject(a->ev, a->eventDriven ? 25 : 2);
            UINT32 pkt = 0;
            while (!a->stop->load()) {
                if (FAILED(a->svc->GetNextPacketSize(&pkt))) { ++a->clock->errors; break; }
                if (!pkt) break;
                BYTE* data = nullptr; UINT32 got = 0; DWORD flags = 0;
                UINT64 stamp = 0;
                if (FAILED(a->svc->GetBuffer(&data, &got, &flags, nullptr, &stamp))) {
                    ++a->clock->errors;
                    break;
                }
                if (got) a->clock->packet(a->samples->size(), a->wf->nSamplesPerSec, stamp,
                                          (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) != 0,
                                          (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0);
                DecodeMono(data, got, a->wf, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0, tmp);
                if (FAILED(a->svc->ReleaseBuffer(got))) { ++a->clock->errors; break; }
                a->samples->insert(a->samples->end(), tmp.begin(), tmp.end());
            }
        }
        if (hMm) AvRevertMmThreadCharacteristics(hMm);
        return 0;
    }, &capArg, 0, nullptr);

    // Prime 1 period silence on render, then start both
    {
        BYTE* pOut = nullptr;
        UINT32 pr = renMeta.periodFrames;
        if (pr > renMeta.bufferFrames) pr = renMeta.bufferFrames;
        if (SUCCEEDED(renSvc->GetBuffer(pr, &pOut)) && pOut) renSvc->ReleaseBuffer(pr, AUDCLNT_BUFFERFLAGS_SILENT);
    }
    if (!hCapTh || FAILED(capCli->Start()) || FAILED(renCli->Start())) {
        stopCap.store(true);
        if (hCapTh) { WaitForSingleObject(hCapTh, INFINITE); CloseHandle(hCapTh); }
        printf("ERROR: Cannot start VB-Cable streams. Close ClearMic and verify both endpoints.\n");
        cleanup();
        CoUninitialize();
        return 1;
    }

    LONGLONG pulseWriteQpc[kNumPulses] = {};
    const size_t pulseOffsetsRen[kNumPulses] = {
        renMeta.sampleRate / 4,
        renMeta.sampleRate * 3 / 4,
        renMeta.sampleRate * 5 / 4,
        renMeta.sampleRate * 7 / 4,
        renMeta.sampleRate * 9 / 4
    };
    const size_t totalRenSamples = renMeta.sampleRate * 3;
    size_t renWritten = 0;
    int nextPulse = 0;
    size_t renPulseSamples = (size_t)(kPulseLen * renMeta.sampleRate / 48000);
    std::vector<float> sliceBuf;

    const auto deadline = GetTickCount64() + 7000;
    while (renWritten < totalRenSamples && GetTickCount64() < deadline) {
        WaitForSingleObject(renEv, renMeta.eventDriven ? 25 : 2);
        UINT32 padding = 0;
        if (FAILED(renCli->GetCurrentPadding(&padding))) break;
        UINT32 maxFill = renMeta.periodFrames * 2;
        if (maxFill > renMeta.bufferFrames) maxFill = renMeta.bufferFrames;
        UINT32 space = (maxFill > padding) ? (maxFill - padding) : 0;
        if (space == 0) continue;
        if (renWritten + space > totalRenSamples) space = (UINT32)(totalRenSamples - renWritten);
        sliceBuf.assign(space, 0.0f);
        bool triggered = false;
        int trigIdx = -1;
        UINT32 trigOffset = 0;
        for (UINT32 i = 0; i < space; i++) {
            size_t g = renWritten + i;
            if (nextPulse < kNumPulses && g >= pulseOffsetsRen[nextPulse] && g < pulseOffsetsRen[nextPulse] + renPulseSamples) {
                size_t k = (g - pulseOffsetsRen[nextPulse]) * kPulseLen / renPulseSamples;
                sliceBuf[i] = pulseShape[k < kPulseLen ? k : (kPulseLen - 1)];
                if (g == pulseOffsetsRen[nextPulse]) { triggered = true; trigIdx = nextPulse; trigOffset = i; }
            }
            if (nextPulse < kNumPulses && g >= pulseOffsetsRen[nextPulse] + renPulseSamples) nextPulse++;
        }
        BYTE* out = nullptr;
        if (SUCCEEDED(renSvc->GetBuffer(space, &out)) && out) {
            EncodeMono(sliceBuf.data(), space, renWf, out);
            LARGE_INTEGER q; QueryPerformanceCounter(&q);
            if (FAILED(renSvc->ReleaseBuffer(space, 0))) break;
            if (triggered && trigIdx >= 0)
                pulseWriteQpc[trigIdx] = q.QuadPart +
                    static_cast<LONGLONG>(padding + trigOffset) * qpf.QuadPart / renMeta.sampleRate;
            renWritten += space;
        } else break;
    }
    Sleep(350);
    stopCap.store(true);
    WaitForSingleObject(hCapTh, INFINITE);
    CloseHandle(hCapTh);
    renCli->Stop();
    capCli->Stop();

    std::vector<float> cap48 = ResampleLinearTo48k(capRaw, capMeta.sampleRate);

    // Find the 5 bursts by envelope peak around expected windows
    double maxCapAbs = 0.0;
    for (float x : cap48) maxCapAbs = std::max(maxCapAbs, (double)fabsf(x));

    std::vector<double> lats;
    char reportBuf[4096];
    std::string report;
    snprintf(reportBuf, sizeof(reportBuf),
             "\r\n=== Direct VB-Cable Transit Test ===\r\n"
             "Render: %s | %uHz period=%.2fms buf=%uf (%s) | %s\r\n"
             "Capture: %s | %uHz period=%.2fms buf=%uf (%s) | %s\r\n"
             "Captured peak amplitude: %.4f\r\n",
             Utf8FromWide(renName).c_str(), renMeta.sampleRate, 1000.0 * renMeta.periodFrames / renMeta.sampleRate,
             renMeta.bufferFrames, renMeta.lowLatency ? "low-lat" : "shared", renVol.c_str(),
             Utf8FromWide(capName).c_str(), capMeta.sampleRate, 1000.0 * capMeta.periodFrames / capMeta.sampleRate,
             capMeta.bufferFrames, capMeta.lowLatency ? "low-lat" : "shared", capVol.c_str(),
             maxCapAbs);
    report += reportBuf;

    // Cross-correlate pulseShape inside expected [tWrite, tWrite + 400ms] window for each pulse
    for (int k = 0; k < kNumPulses && clock.valid(); k++) {
        if (pulseWriteQpc[k] == 0) continue;
        const double renderMs = pulseWriteQpc[k] * 1000.0 / qpf.QuadPart;
        const size_t startIdx = static_cast<size_t>(std::max(0., (renderMs - clock.firstMs) * 48.));
        size_t endIdx = std::min(cap48.size(), startIdx + (size_t)(48000 * 0.40));
        if (endIdx <= startIdx + kPulseLen) continue;
        double bestCorr = 0.0;
        size_t bestOff = startIdx;
        for (size_t s = startIdx; s + kPulseLen < endIdx; s++) {
            double score = proof::pulseScore(pulseShape.data(), cap48.data() + s, kPulseLen);
            if (score > bestCorr) { bestCorr = score; bestOff = s; }
        }
        if (bestCorr > 0.8) {
            const double ms = clock.firstMs + bestOff / 48.0 - renderMs;
            if (ms >= 0.0 && ms < 400.0) {
                lats.push_back(ms);
                printf("  Pulse #%d: %.1f ms (corr=%.2f)\n", k + 1, ms, bestCorr);
                snprintf(reportBuf, sizeof(reportBuf), "  Pulse #%d: %.1f ms (corr=%.2f)\r\n", k + 1, ms, bestCorr);
                report += reportBuf;
            }
        }
    }

    const bool enough = renWritten == totalRenSamples && lats.size() >= 3;
    if (!enough) {
        snprintf(reportBuf, sizeof(reportBuf),
                 "INCONCLUSIVE: %zu/%d valid pulses, capture clock %s. Disable ClearMic, check cable mute and retry.\r\n",
                 lats.size(), kNumPulses, clock.valid() ? "OK" : "invalid");
        printf("%s", reportBuf);
        report += reportBuf;
    } else {
        std::sort(lats.begin(), lats.end());
        double med = lats[lats.size() / 2];
        printf("CABLE_LATENCY_MS=%.1f (min=%.1f, median=%.1f, max=%.1f)\n",
               med, lats.front(), med, lats.back());
        snprintf(reportBuf, sizeof(reportBuf),
                 "CABLE_LATENCY_MS=%.1f (min=%.1f, median=%.1f, max=%.1f)\r\n",
                 med, lats.front(), med, lats.back());
        report += reportBuf;
    }
    const bool saved = AppendReport(report);
    if (!saved) printf("ERROR: Could not write proof-report.txt. Check folder permissions.\n");
    cleanup();
    CoUninitialize();
    return enough && saved ? 0 : 1;
}

// ---- Mode 2: Live Discord Call Proof (simultaneous mic + CABLE Output recording) ----
struct DualCapState {
    IAudioCaptureClient* svc = nullptr;
    WAVEFORMATEX* wf = nullptr;
    HANDLE ev = nullptr;
    bool eventDriven = false;
    HANDLE startEv = nullptr;
    std::atomic<bool>* stop = nullptr;
    UINT32 sr = 48000;
    std::vector<float> samples;
    proof::Clock clock;
};

static DWORD WINAPI DualCapThread(LPVOID p) {
    DualCapState* s = (DualCapState*)p;
    DWORD mm = 0;
    HANDLE hMm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mm);
    WaitForSingleObject(s->startEv, INFINITE);
    std::vector<float> tmp;
    while (!s->stop->load()) {
        WaitForSingleObject(s->ev, s->eventDriven ? 25 : 2);
        while (!s->stop->load()) {
            UINT32 pkt = 0;
            if (FAILED(s->svc->GetNextPacketSize(&pkt))) { ++s->clock.errors; break; }
            if (!pkt) break;
            BYTE* data = nullptr; UINT32 got = 0; DWORD flags = 0;
            UINT64 frameQpc = 0;
            if (FAILED(s->svc->GetBuffer(&data, &got, &flags, nullptr, &frameQpc))) {
                ++s->clock.errors;
                break;
            }
            if (got) s->clock.packet(s->samples.size(), s->sr, frameQpc,
                                    (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) != 0,
                                    (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0);
            DecodeMono(data, got, s->wf, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0, tmp);
            if (FAILED(s->svc->ReleaseBuffer(got))) { ++s->clock.errors; break; }
            s->samples.insert(s->samples.end(), tmp.begin(), tmp.end());
        }
    }
    if (hMm) AvRevertMmThreadCharacteristics(hMm);
    return 0;
}

static double ComputeDbfs(const std::vector<float>& v, size_t start, size_t len) {
    if (start >= v.size() || len == 0) return -120.0;
    size_t end = std::min(v.size(), start + len);
    double sum2 = 0.0;
    for (size_t i = start; i < end; i++) sum2 += (double)v[i] * (double)v[i];
    double rms = sqrt(sum2 / (double)(end - start));
    if (rms < 1e-6) return -120.0;
    return 20.0 * log10(rms);
}

static int RunLiveRecordProof(int seconds) {
    if (seconds < 8) seconds = 8;
    if (seconds > 60) seconds = 60;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IMMDeviceEnumerator), (void**)en.out())) || !en.ok()) {
        printf("ERROR: MMDeviceEnumerator failed.\n");
        CoUninitialize();
        return 1;
    }

    std::wstring idHint, nameHint;
    PrefReadString(L"MicId", idHint);
    PrefReadString(L"MicName", nameHint);

    ComPtr<IMMDevice> micDev, cabOutDev, cabInDev;
    micDev.p = FindPhysicalMic(en.get(), idHint, nameHint);
    cabOutDev.p = FindNamedEndpoint(en.get(), eCapture, L"CABLE Output");
    cabInDev.p = FindNamedEndpoint(en.get(), eRender, L"CABLE Input");

    if (!micDev.ok() || !cabOutDev.ok()) {
        printf("ERROR: Physical mic (%s) or CABLE Output (%s) not found.\n",
               micDev.ok() ? "OK" : "MISSING", cabOutDev.ok() ? "OK" : "MISSING");
        CoUninitialize();
        return 1;
    }

    std::wstring micName, cabOutName, cabInName;
    DeviceFriendlyName(micDev.get(), micName);
    DeviceFriendlyName(cabOutDev.get(), cabOutName);
    if (cabInDev.ok()) DeviceFriendlyName(cabInDev.get(), cabInName);

    std::string micVol, cabOutVol, cabInVol = "N/A";
    DescribeVolume(micDev.get(), micVol);
    DescribeVolume(cabOutDev.get(), cabOutVol);
    if (cabInDev.ok()) DescribeVolume(cabInDev.get(), cabInVol);

    HANDLE evMic = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE evCab = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ComPtr<IAudioClient> cliMic, cliCab;
    WAVEFORMATEX* wfMic = nullptr;
    WAVEFORMATEX* wfCab = nullptr;
    StreamMeta metaMic, metaCab;

    if (!OpenSharedStream(micDev.get(), evMic, cliMic.out(), &wfMic, metaMic) ||
        !OpenSharedStream(cabOutDev.get(), evCab, cliCab.out(), &wfCab, metaCab)) {
        printf("ERROR: Failed to open capture stream(s) for live proof.\n");
        if (wfMic) CoTaskMemFree(wfMic);
        if (wfCab) CoTaskMemFree(wfCab);
        CloseHandle(evMic); CloseHandle(evCab);
        CoUninitialize();
        return 1;
    }

    ComPtr<IAudioCaptureClient> svcMic, svcCab;
    if (FAILED(cliMic->GetService(__uuidof(IAudioCaptureClient), (void**)svcMic.out())) ||
        FAILED(cliCab->GetService(__uuidof(IAudioCaptureClient), (void**)svcCab.out())) ||
        !svcMic.ok() || !svcCab.ok()) {
        printf("ERROR: Cannot access both capture streams. Check mic access and CABLE Output.\n");
        CoTaskMemFree(wfMic); CoTaskMemFree(wfCab);
        CloseHandle(evMic); CloseHandle(evCab);
        CoUninitialize();
        return 1;
    }

    printf("\n=== ClearMic-LiveProof: Live Discord Call Recording (%d s) ===\n", seconds);
    printf("Physical Mic : %s (%u Hz, %s)\n", Utf8FromWide(micName).c_str(), metaMic.sampleRate, micVol.c_str());
    printf("CABLE Output : %s (%u Hz, %s)\n", Utf8FromWide(cabOutName).c_str(), metaCab.sampleRate, cabOutVol.c_str());
    if (cabInDev.ok()) printf("CABLE Input  : %s (%s)\n", Utf8FromWide(cabInName).c_str(), cabInVol.c_str());
    printf("\nMake sure ClearMic v2.1.0 is ON and your Discord call is active with Input = CABLE Output.\n");
    printf("Starting capture now...\n\n");

    HANDLE startEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<bool> stopRec(false);
    DualCapState stMic = { svcMic.get(), wfMic, evMic, metaMic.eventDriven, startEv, &stopRec, metaMic.sampleRate };
    DualCapState stCab = { svcCab.get(), wfCab, evCab, metaCab.eventDriven, startEv, &stopRec, metaCab.sampleRate };
    stMic.samples.reserve((size_t)metaMic.sampleRate * (size_t)(seconds + 1));
    stCab.samples.reserve((size_t)metaCab.sampleRate * (size_t)(seconds + 1));

    HANDLE thMic = CreateThread(nullptr, 0, DualCapThread, &stMic, 0, nullptr);
    HANDLE thCab = CreateThread(nullptr, 0, DualCapThread, &stCab, 0, nullptr);

    if (!startEv || !thMic || !thCab || FAILED(cliMic->Start()) || FAILED(cliCab->Start())) {
        printf("ERROR: Capture could not start. Check both endpoints and retry.\n");
        stopRec.store(true);
        if (startEv) SetEvent(startEv);
        if (thMic) { WaitForSingleObject(thMic, INFINITE); CloseHandle(thMic); }
        if (thCab) { WaitForSingleObject(thCab, INFINITE); CloseHandle(thCab); }
        if (startEv) CloseHandle(startEv);
        cliMic->Stop(); cliCab->Stop();
        CoTaskMemFree(wfMic); CoTaskMemFree(wfCab);
        CloseHandle(evMic); CloseHandle(evCab);
        CoUninitialize();
        return 1;
    }
    SetEvent(startEv);

    for (int s = 0; s < seconds; s++) {
        if (s == 0) printf("[%2d/%2ds] Stay QUIET for 3s (measuring room/fan noise floor)...\n", s, seconds);
        else if (s == 3) printf("[%2d/%2ds] Get ready to speak; skip loud claps or taps...\n", s, seconds);
        else if (s == 5) printf("[%2d/%2ds] SPEAK NORMALLY in your Discord call until finish...\n", s, seconds);
        else if (s % 5 == 0) printf("[%2d/%2ds] Keep speaking in your call...\n", s, seconds);
        fflush(stdout);
        Sleep(1000);
    }

    stopRec.store(true);
    WaitForSingleObject(thMic, INFINITE);
    WaitForSingleObject(thCab, INFINITE);
    CloseHandle(thMic); CloseHandle(thCab); CloseHandle(startEv);
    cliMic->Stop();
    cliCab->Stop();

    std::vector<float> raw48 = ResampleLinearTo48k(stMic.samples, metaMic.sampleRate);
    std::vector<float> cln48 = ResampleLinearTo48k(stCab.samples, metaCab.sampleRate);

    const bool wroteRaw = WriteWav48kMono16(ExeDir() + L"proof-raw-mic.wav", raw48);
    const bool wroteClean = WriteWav48kMono16(ExeDir() + L"proof-clean-cable.wav", cln48);
    if (!wroteRaw || !wroteClean) printf("ERROR: Could not write both WAVs. Check disk space and folder permissions.\n");

    const bool clocksOk = stMic.clock.valid() && stCab.clock.valid();
    const double startOffsetMs = stCab.clock.firstMs - stMic.clock.firstMs;
    auto estimate = clocksOk && std::abs(startOffsetMs) <= 1000.0
        ? proof::estimate(raw48, cln48, (int)llround(startOffsetMs * 48.0))
        : proof::Estimate{};
    const int idxShift = estimate.shift;
    char latency[384];
    if (estimate.valid)
        snprintf(latency, sizeof(latency), "%.1f ms (local mic to CABLE Output, r=%.3f; excludes Discord network)",
                 estimate.ms, estimate.score);
    else
        snprintf(latency, sizeof(latency), "INCONCLUSIVE: %s",
                 !clocksOk ? "capture clock error, drop or drift; close competing audio apps and retry"
                           : "no stable speech match; check CABLE Output, warm up ClearMic and speak continuously");

    // 1-second RMS windows to measure quietest (noise floor) and loudest (speech)
    size_t minLen = std::min(raw48.size(), cln48.size());
    size_t quietIdx = 0, speechIdx = 0;
    double quietRawDb = 999.0, speechRawDb = -999.0;
    for (size_t pos = 24000; pos + 48000 <= minLen; pos += 24000) {
        const long long aligned = static_cast<long long>(pos) + idxShift;
        if (aligned < 0 || static_cast<size_t>(aligned) + 48000 > cln48.size()) continue;
        double db = ComputeDbfs(raw48, pos, 48000);
        if (db < quietRawDb) { quietRawDb = db; quietIdx = pos; }
        if (db > speechRawDb) { speechRawDb = db; speechIdx = pos; }
    }
    long long quietCleanStart = std::max(0LL, (long long)quietIdx + idxShift);
    long long speechCleanStart = std::max(0LL, (long long)speechIdx + idxShift);
    double quietCleanDb = ComputeDbfs(cln48, (size_t)quietCleanStart, 48000);
    double speechCleanDb = ComputeDbfs(cln48, (size_t)speechCleanStart, 48000);
    double noiseReductionDb = quietRawDb - quietCleanDb;

    // Peak, clipping, and max zero-run inside speech window
    float peakClean = 0.0f;
    size_t clipped = 0;
    size_t maxZeroRun = 0, curZeroRun = 0;
    for (size_t i = 0; i < cln48.size(); i++) {
        float a = fabsf(cln48[i]);
        if (a > peakClean) peakClean = a;
        if (a >= 0.999f) clipped++;
    }
    size_t spEnd = std::min(cln48.size(), (size_t)speechCleanStart + 48000);
    for (size_t i = (size_t)speechCleanStart; i < spEnd; i++) {
        if (fabsf(cln48[i]) < 1e-4f) {
            curZeroRun++;
            if (curZeroRun > maxZeroRun) maxZeroRun = curZeroRun;
        } else {
            curZeroRun = 0;
        }
    }
    double peakCleanDb = (peakClean > 1e-6f) ? (20.0 * log10((double)peakClean)) : -120.0;

    // Read tail of df-log.txt if present
    std::string dfTail;
    {
        HANDLE lf = CreateFileW((ExeDir() + L"df-log.txt").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
        if (lf != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER fsz; GetFileSizeEx(lf, &fsz);
            DWORD toRead = (fsz.QuadPart > 8192) ? 8192 : (DWORD)fsz.QuadPart;
            if (fsz.QuadPart > toRead) {
                LARGE_INTEGER off; off.QuadPart = fsz.QuadPart - toRead;
                SetFilePointerEx(lf, off, nullptr, FILE_BEGIN);
            }
            std::string buf(toRead, 0);
            DWORD rd = 0;
            if (ReadFile(lf, &buf[0], toRead, &rd, nullptr)) {
                buf.resize(rd);
                // Keep last 30 lines
                std::vector<size_t> nls;
                for (size_t i = 0; i < buf.size(); i++) if (buf[i] == '\n') nls.push_back(i);
                size_t startPos = (nls.size() > 30) ? (nls[nls.size() - 31] + 1) : 0;
                dfTail = buf.substr(startPos);
            }
            CloseHandle(lf);
        }
    }

    char levels[512];
    if (estimate.valid)
        snprintf(levels, sizeof(levels),
                 "Noise Floor  : raw=%.1f dBFS -> clean=%.1f dBFS (reduction=%.1f dB)\r\n"
                 "Speech Window: raw=%.1f dBFS -> clean=%.1f dBFS | peak=%.1f dBFS | clipped=%zu\r\n"
                 "Max Zero-Run : %zu samples (%.1f ms) during speech window\r\n",
                 quietRawDb, quietCleanDb, noiseReductionDb, speechRawDb, speechCleanDb,
                 peakCleanDb, clipped, maxZeroRun, maxZeroRun / 48.0);
    else
        snprintf(levels, sizeof(levels), "Aligned levels unavailable. CABLE Output peak=%.1f dBFS | clipped=%zu\r\n",
                 peakCleanDb, clipped);
    char summary[4096];
    snprintf(summary, sizeof(summary),
             "\r\n=== ClearMic Live Discord Call Proof (%ds) ===\r\n"
             "Physical Mic : %s (%u Hz, %s)\r\n"
             "CABLE Output : %s (%u Hz, %s)\r\n"
             "CABLE Input  : %s (%s)\r\n"
             "Samples cap  : raw=%zu clean=%zu (startOffset=%.1f ms)\r\n"
             "Live Latency : %s\r\n"
             "Capture clock: raw errors=%u gaps=%u drift=%.2f ms; cable errors=%u gaps=%u drift=%.2f ms\r\n"
             "%s"
             "WAV Proofs   : %s\r\n",
             seconds,
             Utf8FromWide(micName).c_str(), metaMic.sampleRate, micVol.c_str(),
             Utf8FromWide(cabOutName).c_str(), metaCab.sampleRate, cabOutVol.c_str(),
             cabInDev.ok() ? Utf8FromWide(cabInName).c_str() : "N/A", cabInVol.c_str(),
             raw48.size(), cln48.size(), startOffsetMs,
             latency, stMic.clock.errors, stMic.clock.gaps, stMic.clock.driftMs,
             stCab.clock.errors, stCab.clock.gaps, stCab.clock.driftMs,
             levels, wroteRaw && wroteClean ? "proof-raw-mic.wav & proof-clean-cable.wav" : "write failed");

    printf("\n%s", summary);
    if (!dfTail.empty()) {
        printf("\n--- df-log.txt (tail) ---\n%s\n", dfTail.c_str());
    }

    std::string fullReport = summary;
    if (!dfTail.empty()) {
        fullReport += "--- df-log.txt (tail) ---\r\n" + dfTail + "\r\n";
    }
    bool saved = AppendReport(fullReport);
    if (saved) printf("Saved report -> %sproof-report.txt\n", Utf8FromWide(ExeDir()).c_str());
    else printf("ERROR: Could not write proof-report.txt. Check folder permissions.\n");

    if (wfMic) CoTaskMemFree(wfMic);
    if (wfCab) CoTaskMemFree(wfCab);
    CloseHandle(evMic); CloseHandle(evCab);
    CoUninitialize();
    return estimate.valid && saved && wroteRaw && wroteClean ? 0 : 1;
}

static void PrintUsage() {
    printf("ClearMic-LiveProof.exe (v2.1.0)\n"
           "Usage:\n"
           "  ClearMic-LiveProof.exe --record [seconds]   Record real mic + CABLE Output during a live Discord call (default 15s)\n"
           "  ClearMic-LiveProof.exe --cable-latency      Measure VB-Cable transit latency directly (run with ClearMic OFF)\n"
           "  ClearMic-LiveProof.exe --help               Show this help\n");
}

int wmain(int argc, wchar_t** argv) {
    if (argc >= 2) {
        if (wcscmp(argv[1], L"--help") == 0 || wcscmp(argv[1], L"-h") == 0) {
            PrintUsage();
            return 0;
        }
        if (wcscmp(argv[1], L"--cable-latency") == 0) {
            return RunCableLatencyTest();
        }
        if (wcscmp(argv[1], L"--record") == 0) {
            int sec = (argc >= 3) ? _wtoi(argv[2]) : 15;
            return RunLiveRecordProof(sec);
        }
        PrintUsage();
        return 1;
    }

    printf("=== ClearMic v2.1.0 Live Discord Proof Tool ===\n\n");
    printf("[1] Live Discord Call Proof (15s dual record: raw mic vs cleaned CABLE Output + latency + WAVs)\n");
    printf("[2] Direct VB-Cable Transit Latency Test (run with ClearMic OFF before/after Pack45 upgrade)\n");
    printf("\nEnter 1 or 2 and press Enter: ");
    fflush(stdout);
    int ch = getchar();
    int rc = 0;
    if (ch == '2') rc = RunCableLatencyTest();
    else rc = RunLiveRecordProof(15);

    printf("\nDone. Press Enter to exit...");
    fflush(stdout);
    int c;
    while ((c = getchar()) != '\n' && c != EOF) {}
    getchar();
    return rc;
}