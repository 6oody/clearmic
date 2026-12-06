// ClearMic v2.1.0 engine implementation (see engine2.h).
#include "engine2.h"
#include <initguid.h>
#include <propidl.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cwchar>

#ifndef WAVE_FORMAT_EXTENSIBLE
#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
#endif
#ifndef AUDCLNT_STREAMFLAGS_EVENTCALLBACK
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x00040000
#endif
#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif
#ifndef AUDCLNT_E_ENGINE_PERIODICITY_LOCKED
#define AUDCLNT_E_ENGINE_PERIODICITY_LOCKED ((HRESULT)0x88890028L)
#endif

namespace cm2 {

// Local IAudioClient3 COM definition so MinGW builds without touching
// _WIN32_WINNT before <windows.h> (preserving ORT _stdcall compatibility).
static const GUID kIidAudioClient3 = {
    0x7ed4ee07, 0x8e67, 0x4cd4, {0x8c, 0x1a, 0x2b, 0x7a, 0x59, 0x87, 0xad, 0x42}
};

struct ICmAudioClient3 : public IAudioClient {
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

bool ContainsCI(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= hay.size(); i++) {
        bool m = true;
        for (size_t k = 0; k < needle.size(); k++)
            if (towlower(hay[i + k]) != towlower(needle[k])) { m = false; break; }
        if (m) return true;
    }
    return false;
}

bool IsVirtualLoopbackName(const std::wstring& nm) {
    return ContainsCI(nm, L"CABLE") || ContainsCI(nm, L"VB-Audio") || ContainsCI(nm, L"Stereo Mix");
}

// Strips Windows USB re-enumeration prefixes like "Microphone (2- Usb Audio Device)"
// down to "Usb Audio Device" so hot-plug re-numbering still matches by core name.
static std::wstring ExtractCoreMicName(const std::wstring& nm) {
    size_t lp = nm.find(L'(');
    size_t rp = nm.rfind(L')');
    if (lp == std::wstring::npos || rp == std::wstring::npos || rp <= lp + 1) return nm;
    std::wstring inner = nm.substr(lp + 1, rp - lp - 1);
    size_t dash = inner.find(L'-');
    if (dash != std::wstring::npos && dash <= 4) {
        bool digits = dash > 0;
        for (size_t i = 0; i < dash; i++)
            if (inner[i] < L'0' || inner[i] > L'9') { digits = false; break; }
        if (digits) {
            size_t s = dash + 1;
            while (s < inner.size() && inner[s] == L' ') s++;
            if (s < inner.size()) return inner.substr(s);
        }
    }
    return inner;
}

bool DeviceFriendlyName(IMMDevice* d, std::wstring& out) {
    if (!d) return false;
    ComPtr<IPropertyStore> ps;
    if (FAILED(d->OpenPropertyStore(STGM_READ, ps.out())) || !ps.ok()) return false;
    PROPVARIANT v; PropVariantInit(&v);
    PROPERTYKEY k = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
    if (FAILED(ps->GetValue(k, &v))) return false;
    bool ok = false;
    if (v.vt == VT_LPWSTR && v.pwszVal) { out = v.pwszVal; ok = true; }
    PropVariantClear(&v);
    return ok;
}

IMMDevice* FindNamedEndpoint(IMMDeviceEnumerator* en, EDataFlow flow,
                             const std::wstring& needle, std::wstring* idOut) {
    if (!en || needle.empty()) return nullptr;
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, col.out())) || !col.ok()) return nullptr;
    UINT n = 0; col->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        ComPtr<IMMDevice> d;
        if (FAILED(col->Item(i, d.out())) || !d.ok()) continue;
        std::wstring nm;
        if (DeviceFriendlyName(d.get(), nm) && ContainsCI(nm, needle)) {
            if (idOut) {
                LPWSTR ip = nullptr;
                if (SUCCEEDED(d->GetId(&ip)) && ip) { *idOut = ip; CoTaskMemFree(ip); }
            }
            IMMDevice* r = d.get(); r->AddRef();
            return r;
        }
    }
    return nullptr;
}

IMMDevice* FindPhysicalCaptureEndpoint(IMMDeviceEnumerator* en,
                                       const std::wstring& idHint,
                                       const std::wstring& nameHint) {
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
        UINT n = 0; col->GetCount(&n);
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
                        IMMDevice* r = d.get(); r->AddRef();
                        return r;
                    }
                }
            }
        }
    }
    // Try system default capture ONLY if it is a real physical mic (never virtual cable).
    {
        IMMDevice* def = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eCapture, eConsole, &def)) && def) {
            std::wstring nm;
            if (DeviceFriendlyName(def, nm) && !IsVirtualLoopbackName(nm)) return def;
            def->Release();
        }
    }
    // Fallback: first active physical capture endpoint.
    if (col.ok()) {
        UINT n = 0; col->GetCount(&n);
        for (UINT i = 0; i < n; i++) {
            ComPtr<IMMDevice> d;
            if (FAILED(col->Item(i, d.out())) || !d.ok()) continue;
            std::wstring nm;
            if (DeviceFriendlyName(d.get(), nm) && !IsVirtualLoopbackName(nm)) {
                IMMDevice* r = d.get(); r->AddRef();
                return r;
            }
        }
    }
    return nullptr;
}

static std::wstring FmtMs(double ms) {
    wchar_t b[32];
    swprintf(b, 32, L"%.1f", ms);
    return b;
}

static std::wstring FmtHex(HRESULT hr) {
    wchar_t b[24];
    swprintf(b, 24, L"0x%08lx", (unsigned long)hr);
    return b;
}

bool OpenLowLatencyShared(IMMDevice* dev, HANDLE ev, IAudioClient** outClient,
                          WAVEFORMATEX** outWf, SharedStreamInfo& info,
                          std::wstring& diagOut) {
    info = SharedStreamInfo();
    diagOut.clear();
    if (!dev || !outClient || !outWf) return false;
    *outClient = nullptr;
    *outWf = nullptr;

    ComPtr<IAudioClient> ac;
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.out())) || !ac.ok()) {
        diagOut = L"Activate(IAudioClient) failed";
        return false;
    }
    WAVEFORMATEX* wf = nullptr;
    if (FAILED(ac->GetMixFormat(&wf)) || !wf) {
        diagOut = L"GetMixFormat failed";
        return false;
    }
    info.sampleRate = wf->nSamplesPerSec ? wf->nSamplesPerSec : 48000;

    // Floor target: ~2.67 ms (128 frames @ 48 kHz), ceiling 512 frames @ 48 kHz.
    UINT32 minTarget = (UINT32)((128ULL * info.sampleRate + 47999ULL) / 48000ULL);
    if (minTarget < 64) minTarget = 64;

    bool initOk = false;
    HRESULT lastAc3Hr = E_NOINTERFACE;

    if (ev) {
        ComPtr<ICmAudioClient3> ac3;
        if (SUCCEEDED(ac->QueryInterface(kIidAudioClient3, (void**)ac3.out())) && ac3.ok()) {
            UINT32 defF = 0, fundF = 0, minF = 0, maxF = 0;
            if (SUCCEEDED(ac3->GetSharedModeEnginePeriod(wf, &defF, &fundF, &minF, &maxF)) && minF > 0) {
                info.minPeriodFrames = minF;
                info.defPeriodFrames = defF;
                info.maxPeriodFrames = maxF;
                UINT32 step = fundF > 0 ? fundF : 1;
                UINT32 reqF = minF;
                while (reqF < minTarget && reqF + step <= maxF) reqF += step;
                if (reqF > maxF) reqF = maxF;

                HRESULT hr = ac3->InitializeSharedAudioStream(
                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK, reqF, wf, nullptr);
                lastAc3Hr = hr;
                if (SUCCEEDED(hr)) {
                    initOk = true;
                    info.lowLatency = true;
                    info.eventDriven = true;
                    info.periodFrames = reqF;
                    WAVEFORMATEX* curWf = nullptr;
                    UINT32 curF = 0;
                    if (SUCCEEDED(ac3->GetCurrentSharedModeEnginePeriod(&curWf, &curF)) && curF > 0)
                        info.periodFrames = curF;
                    if (curWf) CoTaskMemFree(curWf);
                } else if (hr == AUDCLNT_E_ENGINE_PERIODICITY_LOCKED) {
                    // Another shared client (e.g. Sonobus/Discord) already locked periodicity.
                    WAVEFORMATEX* curWf = nullptr;
                    UINT32 curF = 0;
                    HRESULT hrCur = ac3->GetCurrentSharedModeEnginePeriod(&curWf, &curF);
                    if (curWf) CoTaskMemFree(curWf);
                    ac3.reset();
                    ac.reset();
                    if (SUCCEEDED(hrCur) && curF > 0 &&
                        SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.out())) && ac.ok() &&
                        SUCCEEDED(ac->QueryInterface(kIidAudioClient3, (void**)ac3.out())) && ac3.ok()) {
                        hr = ac3->InitializeSharedAudioStream(
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK, curF, wf, nullptr);
                        lastAc3Hr = hr;
                        if (SUCCEEDED(hr)) {
                            initOk = true;
                            info.lowLatency = (curF < defF);
                            info.periodLocked = true;
                            info.eventDriven = true;
                            info.periodFrames = curF;
                        }
                    }
                }
            }
        }
    }

    // Fallback 1: standard 10 ms event-driven shared stream (fresh IAudioClient).
    if (!initOk && ev) {
        ac.reset();
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.out())) && ac.ok()) {
            HRESULT hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                        100000, 0, wf, nullptr);
            if (SUCCEEDED(hr)) {
                initOk = true;
                info.lowLatency = false;
                info.eventDriven = true;
            }
        }
    }

    // Fallback 2: timer-driven 10 ms shared stream (for partial virtual stubs).
    if (!initOk) {
        ac.reset();
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.out())) && ac.ok()) {
            if (SUCCEEDED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 100000, 0, wf, nullptr))) {
                initOk = true;
                info.lowLatency = false;
                info.eventDriven = false;
            }
        }
    }

    if (!initOk || !ac.ok()) {
        CoTaskMemFree(wf);
        diagOut = L"WASAPI Initialize failed (ac3=" + FmtHex(lastAc3Hr) + L")";
        return false;
    }

    if (info.eventDriven && ev) {
        if (FAILED(ac->SetEventHandle(ev))) {
            CoTaskMemFree(wf);
            diagOut = L"SetEventHandle failed";
            return false;
        }
    }

    if (FAILED(ac->GetBufferSize(&info.bufferFrames)) || info.bufferFrames == 0) {
        CoTaskMemFree(wf);
        diagOut = L"GetBufferSize failed";
        return false;
    }

    if (info.periodFrames == 0) {
        REFERENCE_TIME defPer = 0, minPer = 0;
        if (SUCCEEDED(ac->GetDevicePeriod(&defPer, &minPer)) && defPer > 0) {
            info.periodFrames = (UINT32)(((ULONGLONG)defPer * info.sampleRate + 5000000ULL) / 10000000ULL);
        }
        if (info.periodFrames == 0) info.periodFrames = info.sampleRate / 100; // 10 ms default
    }

    std::wstring mode = info.lowLatency
        ? L"IAudioClient3 low-lat"
        : (info.periodLocked ? L"IAudioClient3 locked" : L"IAudioClient 10ms-fallback");
    diagOut = mode + L" period=" + std::to_wstring(info.periodFrames) + L"f (" +
              FmtMs(info.periodMs()) + L"ms) buf=" + std::to_wstring(info.bufferFrames) +
              L"f (" + FmtMs(info.bufferMs()) + L"ms)";
    if (info.minPeriodFrames > 0) {
        diagOut += L" [min=" + std::to_wstring(info.minPeriodFrames) +
                   L" def=" + std::to_wstring(info.defPeriodFrames) +
                   L" max=" + std::to_wstring(info.maxPeriodFrames) + L"]";
    }
    diagOut += L" @" + std::to_wstring(info.sampleRate) + L"Hz";

    *outWf = wf;
    *outClient = ac.get();
    (*outClient)->AddRef();
    return true;
}

void DecodePacketToMono(const BYTE* data, UINT32 frames, const WAVEFORMATEX* wf,
                        bool silent, std::vector<float>& mono) {
    mono.assign(frames, 0.0f);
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
    int chans = wf->nChannels < 1 ? 1 : wf->nChannels;
    for (UINT32 f = 0; f < frames; f++) {
        double acc = 0.0;
        for (int c = 0; c < chans; c++) {
            size_t i = (size_t)f * chans + c;
            if (isFloat) acc += ((const float*)data)[i];
            else if (bits == 16) acc += ((const short*)data)[i] / 32768.0;
            else if (bits == 32) acc += ((const int*)data)[i] / 2147483648.0;
            else if (bits == 8) acc += ((int)data[i] - 128) / 128.0;
        }
        float v = (float)(acc / chans);
        mono[f] = v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v);
    }
}

void EncodeMono(const float* mono, UINT32 frames, const WAVEFORMATEX* wf, BYTE* out) {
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
    int chans = wf->nChannels < 1 ? 1 : wf->nChannels;
    for (UINT32 f = 0; f < frames; f++) {
        float v = mono[f]; if (v < -1.0f) v = -1.0f; if (v > 1.0f) v = 1.0f;
        for (int c = 0; c < chans; c++) {
            size_t i = (size_t)f * chans + c;
            if (isFloat) ((float*)out)[i] = v;
            else if (bits == 16) ((short*)out)[i] = (short)(v * 32767.0f);
            else if (bits == 32) ((int*)out)[i] = (int)(v * 2147483647.0f);
            else if (bits == 8) out[i] = (BYTE)(v * 127.0f + 128.0f);
        }
    }
}

#ifdef CM_LEGACY_DF
// Contingency path: v2.0.0 DeepFilterNet ONNX model via ORT C API.
struct DfEngine {
    HMODULE dll = nullptr;
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtSession* sess = nullptr;
    OrtAllocator* alloc = nullptr;
    OrtMemoryInfo* mi = nullptr;
    std::vector<float> state;
    std::wstring initInfo;
    ~DfEngine() { Shutdown(); }
    void Shutdown() {
        if (!api) { if (dll) FreeLibrary(dll); dll = nullptr; return; }
        if (sess) api->ReleaseSession(sess);
        if (mi) api->ReleaseMemoryInfo(mi);
        if (alloc) api->ReleaseAllocator(alloc);
        if (env) api->ReleaseEnv(env);
        if (dll) FreeLibrary(dll);
        sess = nullptr; mi = nullptr; alloc = nullptr; env = nullptr; dll = nullptr; api = nullptr;
    }
    bool Init(const std::wstring& modelPath) {
        size_t pos = modelPath.find_last_of(L"\\/");
        std::wstring dir = (pos == std::wstring::npos) ? L"" : modelPath.substr(0, pos + 1);
        dll = LoadLibraryExW((dir + L"onnxruntime.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!dll) dll = LoadLibraryW(L"onnxruntime.dll");
        if (!dll) { initInfo = L"LoadLibrary onnxruntime.dll failed"; return false; }
        typedef const OrtApiBase* (ORT_API_CALL* GetApiBaseFn)();
        GetApiBaseFn getBase = (GetApiBaseFn)GetProcAddress(dll, "OrtGetApiBase");
        if (!getBase) { initInfo = L"OrtGetApiBase missing"; return false; }
        api = getBase()->GetApi(ORT_API_VERSION);
        if (!api) { initInfo = L"ORT API version mismatch"; return false; }
        if (api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "df", &env) != nullptr) return false;
        OrtSessionOptions* so = nullptr;
        if (api->CreateSessionOptions(&so) != nullptr) return false;
        api->SetIntraOpNumThreads(so, 1);
        bool ok = api->CreateSession(env, modelPath.c_str(), so, &sess) == nullptr;
        api->ReleaseSessionOptions(so);
        if (!ok) { initInfo = L"CreateSession failed"; return false; }
        if (api->GetAllocatorWithDefaultOptions(&alloc) != nullptr) return false;
        if (api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mi) != nullptr) return false;
        state.assign(kState, 0.0f);
        initInfo = L"DeepFilterNet ORT session ready";
        return true;
    }
    bool Process(const float* in, float* out) {
        if (!sess) return false;
        const int64_t frameShape[1] = {kFrame};
        const int64_t stateShape[1] = {kState};
        const int64_t scalarShape[1] = {1};
        float attenLim = 0.0f;
        const char* inNames[3] = {"input_frame", "states", "atten_lim_db"};
        const char* outNames[3] = {"enhanced_audio_frame", "new_states", "lsnr"};
        OrtValue* inT[3] = {nullptr, nullptr, nullptr};
        OrtValue* outT[3] = {nullptr, nullptr, nullptr};
        if (api->CreateTensorWithDataAsOrtValue(mi, (void*)in, kFrame * sizeof(float), frameShape, 1, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inT[0]) != nullptr) return false;
        if (api->CreateTensorWithDataAsOrtValue(mi, state.data(), kState * sizeof(float), stateShape, 1, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inT[1]) != nullptr) { api->ReleaseValue(inT[0]); return false; }
        if (api->CreateTensorWithDataAsOrtValue(mi, &attenLim, sizeof(float), scalarShape, 0, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inT[2]) != nullptr) { api->ReleaseValue(inT[0]); api->ReleaseValue(inT[1]); return false; }
        bool ok = api->Run(sess, nullptr, inNames, (const OrtValue* const*)inT, 3, outNames, 3, outT) == nullptr;
        if (ok) {
            float* enh = nullptr; float* ns = nullptr;
            if (api->GetTensorMutableData(outT[0], (void**)&enh) == nullptr && enh) memcpy(out, enh, kFrame * sizeof(float));
            else ok = false;
            if (ok && api->GetTensorMutableData(outT[1], (void**)&ns) == nullptr && ns) memcpy(state.data(), ns, kState * sizeof(float));
            else ok = false;
        }
        for (int i = 0; i < 3; i++) { if (inT[i]) api->ReleaseValue(inT[i]); if (outT[i]) api->ReleaseValue(outT[i]); }
        return ok;
    }
};
#endif

class Notifier : public IMMNotificationClient {
public:
    Notifier(std::atomic<bool>* fCap, std::atomic<bool>* fRen, std::atomic<bool>* fTap,
             HANDLE evCap, HANDLE evRen, HANDLE evTap)
        : fCap_(fCap), fRen_(fRen), fTap_(fTap), evCap_(evCap), evRen_(evRen), evTap_(evTap) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --ref_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this); AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { Signal(); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { Signal(); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { Signal(); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
private:
    void Signal() {
        if (fCap_) fCap_->store(true);
        if (fRen_) fRen_->store(true);
        if (fTap_) fTap_->store(true);
        if (evCap_) SetEvent(evCap_);
        if (evRen_) SetEvent(evRen_);
        if (evTap_) SetEvent(evTap_);
    }
    std::atomic<ULONG> ref_{1};
    std::atomic<bool>* fCap_; std::atomic<bool>* fRen_; std::atomic<bool>* fTap_;
    HANDLE evCap_; HANDLE evRen_; HANDLE evTap_;
};

} // namespace cm2

namespace cm2 {

Engine::Engine() {
    InitializeCriticalSection(&logCs_);
    logCsInit_ = true;
    InitializeCriticalSection(&tapIdCs_);
    tapIdCsInit_ = true;
    InitializeCriticalSection(&capIdCs_);
    capIdCsInit_ = true;
    tapEv_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

Engine::~Engine() {
    Stop();
    if (tapEv_) CloseHandle(tapEv_);
    if (logCsInit_) DeleteCriticalSection(&logCs_);
    if (tapIdCsInit_) DeleteCriticalSection(&tapIdCs_);
    if (capIdCsInit_) DeleteCriticalSection(&capIdCs_);
}

void Engine::Log(const std::wstring& s) {
    if (cfg_.logPath.empty() || !logCsInit_) return;
    EnterCriticalSection(&logCs_);
    HANDLE f = CreateFileW(cfg_.logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        std::wstring line = std::to_wstring(GetTickCount64()) + L" " + s + L"\r\n";
        std::string u8;
        int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
            u8.resize((size_t)(n - 1));
            WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, &u8[0], n, nullptr, nullptr);
        }
        DWORD wr = 0;
        WriteFile(f, u8.c_str(), (DWORD)u8.size(), &wr, nullptr);
        CloseHandle(f);
    }
    LeaveCriticalSection(&logCs_);
}

void Engine::LogThrottled(ULONGLONG& lastTick, const std::wstring& s) {
    ULONGLONG now = GetTickCount64();
    if (now - lastTick < 1000) return;
    lastTick = now;
    Log(s);
}

std::wstring Engine::StatusSummary(bool tapFallback) const {
    std::wstring s = std::wstring(L"Live (") + kEngineName + L")";
    int cUs = capPeriodUs_.load();
    int rUs = renPeriodUs_.load();
    if (rUs > 0) {
        s += L" \u2014 ";
        if (cUs > 0) {
            s += L"mic " + FmtMs(cUs / 1000.0) + L" ms, ";
        }
        s += L"cable " + FmtMs(rUs / 1000.0) + L" ms";
        s += renLowLat_.load() ? L" low-lat" : L" shared";
    }
    if (tapFallback) s += L" [cable monitor]";
    return s;
}

bool Engine::Start(const EngineConfig& cfg, std::wstring& err) {
    if (running_.load()) { err = L"Engine already running."; return false; }
    cfg_ = cfg;
    if (tapIdCsInit_) { EnterCriticalSection(&tapIdCs_); tapId_.clear(); LeaveCriticalSection(&tapIdCs_); }
    if (capIdCsInit_) {
        EnterCriticalSection(&capIdCs_);
        capIdOverride_ = cfg_.captureIdHint;
        capNameOverride_ = cfg_.captureMatch;
        LeaveCriticalSection(&capIdCs_);
    }
    // Drain any residual frames from a prior run.
    {
        Frame d;
        while (ringCap_.pop(d)) {}
        while (ringCable_.pop(d)) {}
        while (ringTap_.pop(d)) {}
    }
    strength_.store(cfg_.strength < 0.0f ? 0.0f : (cfg_.strength > 1.0f ? 1.0f : cfg_.strength));
    tapOn_.store(cfg_.tapEnabled);
    tapFailed_.store(false);
    warmed_.store(false);
    capPeriodUs_.store(0);
    renPeriodUs_.store(0);
    capLowLat_.store(false);
    renLowLat_.store(false);
    stop_.store(false);
    reacqCap_.store(false); reacqRen_.store(false); reacqTap_.store(false);

    ComPtr<IMMDeviceEnumerator> en;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                    __uuidof(IMMDeviceEnumerator), (void**)en.out())) && en.ok()) {
        notif_ = new Notifier(&reacqCap_, &reacqRen_, &reacqTap_,
                              ringCap_.event(), ringCable_.event(), ringTap_.event());
        if (SUCCEEDED(en->RegisterEndpointNotificationCallback(notif_))) {
            notifEn_ = en.get();
            notifEn_->AddRef();
        } else {
            notif_->Release();
            notif_ = nullptr;
        }
    }

    thCap_ = CreateThread(nullptr, 0, CapThread, this, 0, nullptr);
    thWork_ = CreateThread(nullptr, 0, WorkThread, this, 0, nullptr);
    thRen_ = CreateThread(nullptr, 0, RenThread, this, 0, nullptr);
    thTap_ = CreateThread(nullptr, 0, TapThread, this, 0, nullptr);
    if (!thCap_ || !thWork_ || !thRen_ || !thTap_) {
        err = L"Could not start the audio engine threads.";
        Stop();
        return false;
    }
    running_.store(true);
    Log(std::wstring(L"Engine: started (") + kEngineName + L", frame48=" + std::to_wstring(kFrame) + L")");
    return true;
}

void Engine::Stop() {
    if (!running_.load() && !thCap_ && !thWork_ && !thRen_ && !thTap_) return;
    stop_.store(true);
    ringCap_.signal(); ringCable_.signal(); ringTap_.signal();
    if (tapEv_) SetEvent(tapEv_);
    HANDLE ths[4] = {thCap_, thWork_, thRen_, thTap_};
    for (int i = 0; i < 4; i++) {
        if (ths[i]) {
            WaitForSingleObject(ths[i], 5000);
            CloseHandle(ths[i]);
        }
    }
    thCap_ = thWork_ = thRen_ = thTap_ = nullptr;
    if (notifEn_ && notif_) notifEn_->UnregisterEndpointNotificationCallback(notif_);
    if (notif_) { notif_->Release(); notif_ = nullptr; }
    if (notifEn_) { notifEn_->Release(); notifEn_ = nullptr; }
    running_.store(false);
    warmed_.store(false);
    Log(L"Engine: stopped");
}

void Engine::SetStrength(float s) {
    if (s < 0.0f) s = 0.0f;
    if (s > 1.0f) s = 1.0f;
    strength_.store(s);
}

void Engine::SetTapEnabled(bool on) {
    tapOn_.store(on);
    if (tapEv_) SetEvent(tapEv_);
    if (on) tapFailed_.store(false);
}

std::wstring Engine::TapIdNow() {
    std::wstring r;
    if (tapIdCsInit_) {
        EnterCriticalSection(&tapIdCs_);
        r = tapId_.empty() ? cfg_.tapId : tapId_;
        LeaveCriticalSection(&tapIdCs_);
    } else r = cfg_.tapId;
    return r;
}

void Engine::SetTapDevice(const std::wstring& id) {
    if (tapIdCsInit_) {
        EnterCriticalSection(&tapIdCs_);
        tapId_ = id;
        LeaveCriticalSection(&tapIdCs_);
    } else tapId_ = id;
    reacqTap_.store(true);
    ringTap_.signal();
}

void Engine::CaptureHintsNow(std::wstring& idOut, std::wstring& nameOut) {
    if (capIdCsInit_) {
        EnterCriticalSection(&capIdCs_);
        idOut = capIdOverride_;
        nameOut = capNameOverride_;
        LeaveCriticalSection(&capIdCs_);
    } else {
        idOut = cfg_.captureIdHint;
        nameOut = cfg_.captureMatch;
    }
}

void Engine::SetCaptureDevice(const std::wstring& id, const std::wstring& name) {
    if (capIdCsInit_) {
        EnterCriticalSection(&capIdCs_);
        capIdOverride_ = id;
        capNameOverride_ = name;
        LeaveCriticalSection(&capIdCs_);
    }
    reacqCap_.store(true);
}

DWORD WINAPI Engine::CapThread(LPVOID p) { ((Engine*)p)->CapLoop(); return 0; }
DWORD WINAPI Engine::WorkThread(LPVOID p) { ((Engine*)p)->WorkLoop(); return 0; }
DWORD WINAPI Engine::RenThread(LPVOID p) { ((Engine*)p)->RenLoop(false); return 0; }
DWORD WINAPI Engine::TapThread(LPVOID p) { ((Engine*)p)->RenLoop(true); return 0; }

// ---- Capture thread ---------------------------------------------------
void Engine::CapLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD mmTask = 0;
    HANDLE hMm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmTask);
    Log(hMm ? L"Cap: mmcss ok" : L"Cap: mmcss FAILED");
    ULONGLONG lastDropLog = 0;

    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                 __uuidof(IMMDeviceEnumerator), (void**)en.out())) || !en.ok()) {
        Log(L"Cap: enumerator failed");
        if (onFailed) onFailed(L"Could not start noise cancellation \u2014 audio device lookup failed.");
        if (hMm) AvRevertMmThreadCharacteristics(hMm);
        CoUninitialize();
        return;
    }

    ComPtr<IMMDevice> capDev;
    ComPtr<IAudioClient> capClient;
    ComPtr<IAudioCaptureClient> capSvc;
    WAVEFORMATEX* capWf = nullptr;
    HANDLE capEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    RateConv capConv;
    SharedStreamInfo capInfo;
    std::vector<float> frameBuf;

    auto openCap = [&]() -> bool {
        capDev.reset(); capClient.reset(); capSvc.reset();
        if (capWf) { CoTaskMemFree(capWf); capWf = nullptr; }
        frameBuf.clear();

        std::wstring idHint, nameHint;
        CaptureHintsNow(idHint, nameHint);
        IMMDevice* d = FindPhysicalCaptureEndpoint(en.get(), idHint, nameHint);
        if (!d) return false;
        capDev.p = d;

        std::wstring diag;
        if (!OpenLowLatencyShared(d, capEv, capClient.out(), &capWf, capInfo, diag) || !capClient.ok() || !capWf) {
            Log(L"Cap: open failed: " + diag);
            return false;
        }
        if (FAILED(capClient->GetService(__uuidof(IAudioCaptureClient), (void**)capSvc.out())) || !capSvc.ok()) {
            Log(L"Cap: GetService(IAudioCaptureClient) failed");
            return false;
        }
        capConv.Reset((int)capWf->nSamplesPerSec, 48000);
        if (FAILED(capClient->Start())) {
            Log(L"Cap: Start failed");
            return false;
        }
        capPeriodUs_.store((int)(capInfo.periodMs() * 1000.0 + 0.5));
        capLowLat_.store(capInfo.lowLatency);
        std::wstring nm;
        DeviceFriendlyName(d, nm);
        Log(L"Cap: opened \"" + nm + L"\" | " + diag);
        if (warmed_.load() && onStatus) onStatus(StatusSummary(tapFailed_.load()));
        return true;
    };

    if (!openCap()) {
        Log(L"Cap: no physical microphone found");
        if (onFailed) onFailed(L"Could not start noise cancellation \u2014 no microphone found.");
        CloseHandle(capEv);
        if (hMm) AvRevertMmThreadCharacteristics(hMm);
        CoUninitialize();
        return;
    }

    std::vector<float> mono;
    while (!stop_.load()) {
        if (reacqCap_.exchange(false)) {
            Log(L"Cap: device changed, re-opening");
            if (capClient.ok()) capClient->Stop();
            if (!openCap()) {
                Log(L"Cap: re-open failed");
                if (onFailed) onFailed(L"Microphone disconnected \u2014 noise cancellation stopped.");
                break;
            }
            continue;
        }
        DWORD waitMs = capInfo.eventDriven ? 50 : 4;
        DWORD w = WaitForSingleObject(capEv, waitMs);
        if (stop_.load()) break;
        if (capInfo.eventDriven && w != WAIT_OBJECT_0) continue;

        UINT32 packet = 0;
        if (FAILED(capSvc->GetNextPacketSize(&packet))) {
            Log(L"Cap: GetNextPacketSize failed, re-opening");
            if (capClient.ok()) capClient->Stop();
            if (!openCap()) break;
            continue;
        }
        while (packet > 0 && !stop_.load()) {
            BYTE* data = nullptr; UINT32 got = 0; DWORD flags = 0;
            if (FAILED(capSvc->GetBuffer(&data, &got, &flags, nullptr, nullptr))) break;
            DecodePacketToMono(data, got, capWf, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0, mono);
            capSvc->ReleaseBuffer(got);
            capConv.push(mono.data(), mono.size());
            float convBuf[4096];
            size_t nconv = 0;
            while ((nconv = capConv.pull(convBuf, 4096)) > 0) {
                frameBuf.insert(frameBuf.end(), convBuf, convBuf + nconv);
            }
            if (frameBuf.size() > 24000) {
                frameBuf.erase(frameBuf.begin(), frameBuf.begin() + (frameBuf.size() - 4800));
                LogThrottled(lastDropLog, L"Cap: backlog trimmed (worker behind)");
            }
            while (frameBuf.size() >= (size_t)kFrame) {
                Frame f;
                memcpy(f.raw, frameBuf.data(), kFrame * sizeof(float));
                frameBuf.erase(frameBuf.begin(), frameBuf.begin() + kFrame);
                if (!ringCap_.push(f)) {
                    Frame drop;
                    ringCap_.pop(drop);
                    ringCap_.push(f);
                    LogThrottled(lastDropLog, L"Cap: ring full, dropped oldest frame");
                }
            }
            if (FAILED(capSvc->GetNextPacketSize(&packet))) packet = 0;
        }
    }

    if (capClient.ok()) capClient->Stop();
    if (capWf) CoTaskMemFree(capWf);
    CloseHandle(capEv);
    if (hMm) AvRevertMmThreadCharacteristics(hMm);
    CoUninitialize();
}

// ---- Denoise worker thread --------------------------------------------
void Engine::WorkLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD mmTask = 0;
    HANDLE hMm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmTask);
    Log(hMm ? L"Work: mmcss ok" : L"Work: mmcss FAILED");

#ifdef CM_LEGACY_DF
    DfEngine engine;
    if (!engine.Init(cfg_.modelPath)) {
        Log(L"Work: DF model init failed: " + engine.initInfo);
        if (onFailed) onFailed(L"Audio model files missing \u2014 reinstall ClearMic.");
        if (hMm) AvRevertMmThreadCharacteristics(hMm);
        CoUninitialize();
        return;
    }
    Log(L"Work: loaded (" + engine.initInfo + L")");
#else
    SherpaEngine engine;
    if (!engine.Init(cfg_.modelPath)) {
        Log(L"Work: GTCRN init failed: " + engine.initInfo);
        if (onFailed) onFailed(L"AI noise model failed to load \u2014 reinstall ClearMic.");
        if (hMm) AvRevertMmThreadCharacteristics(hMm);
        CoUninitialize();
        return;
    }
    Log(L"Work: GTCRN loaded (" + engine.initInfo + L")");
    RateConv down16, up48;
    down16.Reset(48000, engine.sampleRate);
    up48.Reset(engine.sampleRate, 48000);
    std::vector<float> den16Fifo;
    den16Fifo.reserve(1024);
#endif

    DryDelayLine<kDryDelay48> dryDelay;
    int warmLeft = kWarmFrames;
    ULONGLONG warmStartMs = GetTickCount64();
    bool warmedNotified = false;
    LARGE_INTEGER qpf; QueryPerformanceFrequency(&qpf);
    __int64 procTotalUs = 0, procMaxUs = 0; int procFrames = 0;
    ULONGLONG lastDropLog = 0, lastRtfWarn = 0;
    float frameIn[kFrame], frameOut[kFrame];

    const __int64 hopBudgetUs = (__int64)kFrame * 1000000LL / 48000LL; // 16000 us (GTCRN) / 10667 us (DF)
    const int logEveryFrames = (48000 * 3) / kFrame; // ~every 3 seconds

    while (!stop_.load()) {
        DWORD w = WaitForSingleObject(ringCap_.event(), 100);
        if (stop_.load()) break;
        if (w != WAIT_OBJECT_0) {
            if (warmLeft > 0 && GetTickCount64() - warmStartMs > 5000) {
                warmLeft = 0;
                warmed_.store(true);
                Log(L"Work: warm-up timed out, proceeding");
                if (!warmedNotified && onWarmed) { warmedNotified = true; onWarmed(); }
            }
            continue;
        }
        Frame in;
        while (ringCap_.pop(in) && !stop_.load()) {
            memcpy(frameIn, in.raw, kFrame * sizeof(float));
            LARGE_INTEGER q0, q1;
            QueryPerformanceCounter(&q0);

            bool okRun = false;
            bool hopPrimed = true;
#ifdef CM_LEGACY_DF
            okRun = engine.Process(frameIn, frameOut);
#else
            down16.push(frameIn, kFrame);
            float in16[kModelHop16];
            size_t got16 = down16.pull(in16, kModelHop16);
            if (got16 < (size_t)kModelHop16) {
                memset(in16 + got16, 0, ((size_t)kModelHop16 - got16) * sizeof(float));
            }
            okRun = engine.ProcessHop(in16, kModelHop16, den16Fifo);
            if (okRun) {
                float out16[kModelHop16];
                if (den16Fifo.size() >= (size_t)kModelHop16) {
                    memcpy(out16, den16Fifo.data(), kModelHop16 * sizeof(float));
                    den16Fifo.erase(den16Fifo.begin(), den16Fifo.begin() + kModelHop16);
                } else {
                    // First STFT window priming hop: feed silence into up48 while raw passes through.
                    memset(out16, 0, sizeof(out16));
                    hopPrimed = false;
                }
                up48.push(out16, kModelHop16);
                size_t got48 = up48.pull(frameOut, kFrame);
                if (got48 < (size_t)kFrame) {
                    memset(frameOut + got48, 0, ((size_t)kFrame - got48) * sizeof(float));
                }
            }
#endif
            QueryPerformanceCounter(&q1);

            if (!okRun) {
                Log(L"Work: model Run failed");
                if (onFailed) onFailed(L"Noise cancellation stopped unexpectedly.");
                stop_.store(true);
                break;
            }
            for (int i = 0; i < kFrame; i++) {
                if (!std::isfinite(frameOut[i])) frameOut[i] = 0.0f;
            }

            __int64 us = (q1.QuadPart - q0.QuadPart) * 1000000LL / qpf.QuadPart;
            procTotalUs += us;
            if (us > procMaxUs) procMaxUs = us;
            procFrames++;
            if (procFrames >= logEveryFrames) {
                __int64 avgUs = procTotalUs / procFrames;
                double rtf = (double)avgUs / (double)hopBudgetUs;
                wchar_t rtfBuf[32];
                swprintf(rtfBuf, 32, L"%.3f", rtf);
                Log(L"Work: infer avg=" + std::to_wstring(avgUs) + L"us max=" +
                    std::to_wstring(procMaxUs) + L"us rtf=" + rtfBuf +
                    L" (budget=" + std::to_wstring(hopBudgetUs) + L"us)");
                if (rtf > 0.85) {
                    LogThrottled(lastRtfWarn, L"Work: WARNING high CPU RTF=" + std::wstring(rtfBuf));
                }
                procTotalUs = 0; procMaxUs = 0; procFrames = 0;
            }

            Frame out;
            dryDelay.Process(in.raw, out.raw, kFrame);
            memcpy(out.den, frameOut, kFrame * sizeof(float));

            if (!hopPrimed) {
                out.warmed = false;
            } else if (warmLeft > 0) {
                out.warmed = false;
                warmLeft--;
                if (warmLeft == 0) {
                    warmed_.store(true);
                    Log(L"Work: warm-up done");
                    if (!warmedNotified && onWarmed) { warmedNotified = true; onWarmed(); }
                }
            } else {
                out.warmed = true;
            }

            if (!ringCable_.push(out)) {
                Frame drop;
                ringCable_.pop(drop);
                ringCable_.push(out);
                LogThrottled(lastDropLog, L"Work: cable ring full, replaced oldest frame");
            }
            if (tapOn_.load()) {
                if (!ringTap_.push(out)) {
                    Frame drop;
                    ringTap_.pop(drop);
                    ringTap_.push(out);
                    LogThrottled(lastDropLog, L"Work: tap ring full, replaced oldest frame");
                }
            }
        }
    }

    // Tear down model/DLLs BEFORE CoUninitialize (v1.9.3 heap-corruption invariant).
    engine.Shutdown();
    if (hMm) AvRevertMmThreadCharacteristics(hMm);
    CoUninitialize();
}

// ---- Demand-driven low-latency render thread (cable + headphone tap) --
void Engine::RenLoop(bool tap) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD mmTask = 0;
    HANDLE hMm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmTask);
    Log(hMm ? (tap ? L"Tap: mmcss ok" : L"Ren: mmcss ok")
            : (tap ? L"Tap: mmcss FAILED" : L"Ren: mmcss FAILED"));

    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                 __uuidof(IMMDeviceEnumerator), (void**)en.out())) || !en.ok()) {
        Log(tap ? L"Tap: enumerator failed" : L"Ren: enumerator failed");
        if (!tap && onFailed) onFailed(L"Could not start noise cancellation \u2014 audio device lookup failed.");
        if (hMm) AvRevertMmThreadCharacteristics(hMm);
        CoUninitialize();
        return;
    }

    ComPtr<IMMDevice> dev;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> svc;
    ComPtr<IAudioEndpointVolume> vol;
    WAVEFORMATEX* wf = nullptr;
    SharedStreamInfo renInfo;
    HANDLE renEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    FrameRing<8>& ring = tap ? ringTap_ : ringCable_;
    std::atomic<bool>& reacq = tap ? reacqTap_ : reacqRen_;
    RateConv conv;
    float lastTail[kUnderrunPad48] = {};
    bool haveLast = false;
    int consecUnderruns = 0;
    float gain = 0.0f;
    ULONGLONG lastDropLog = 0, lastWatchLog = 0, lastWatchTick = 0;
    bool opened = false;

    auto openDev = [&]() -> bool {
        dev.reset(); client.reset(); svc.reset(); vol.reset();
        if (wf) { CoTaskMemFree(wf); wf = nullptr; }
        IMMDevice* d = nullptr;
        if (tap) {
            std::wstring tid = TapIdNow();
            if (!tid.empty()) en->GetDevice(tid.c_str(), &d);
            if (!d) en->GetDefaultAudioEndpoint(eRender, eConsole, &d);
        } else {
            d = FindNamedEndpoint(en.get(), eRender, cfg_.renderMatch, nullptr);
        }
        if (!d) return false;
        dev.p = d;

        std::wstring diag;
        if (!OpenLowLatencyShared(d, renEv, client.out(), &wf, renInfo, diag) || !client.ok() || !wf) {
            Log((tap ? L"Tap: open failed: " : L"Ren: open failed: ") + diag);
            return false;
        }
        if (FAILED(client->GetService(__uuidof(IAudioRenderClient), (void**)svc.out())) || !svc.ok()) {
            Log(tap ? L"Tap: GetService(IAudioRenderClient) failed" : L"Ren: GetService(IAudioRenderClient) failed");
            return false;
        }
        if (!tap) {
            d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)vol.out());
        }
        conv.Reset(48000, (int)wf->nSamplesPerSec);
        haveLast = false;
        consecUnderruns = 0;
        memset(lastTail, 0, sizeof(lastTail));

        // Prime one single period of silence before Start() so the very first
        // 2.67 ms callback never triggers a cold-start glitch on WASAPI.
        UINT32 prime = renInfo.periodFrames < renInfo.bufferFrames ? renInfo.periodFrames : renInfo.bufferFrames;
        if (prime > 0) {
            BYTE* pOut = nullptr;
            if (SUCCEEDED(svc->GetBuffer(prime, &pOut)) && pOut) {
                svc->ReleaseBuffer(prime, AUDCLNT_BUFFERFLAGS_SILENT);
            }
        }
        if (FAILED(client->Start())) {
            Log(tap ? L"Tap: Start failed" : L"Ren: Start failed");
            return false;
        }
        if (!tap) {
            renPeriodUs_.store((int)(renInfo.periodMs() * 1000.0 + 0.5));
            renLowLat_.store(renInfo.lowLatency);
        }
        std::wstring nm;
        DeviceFriendlyName(d, nm);
        Log((tap ? L"Tap: opened \"" : L"Ren: opened \"") + nm + L"\" | " + diag);
        if (!tap && warmed_.load() && onStatus) onStatus(StatusSummary(tapFailed_.load()));
        return true;
    };

    auto closeDev = [&]() {
        if (client.ok()) client->Stop();
        dev.reset(); client.reset(); svc.reset(); vol.reset();
        if (wf) { CoTaskMemFree(wf); wf = nullptr; }
        opened = false;
    };

    auto watchdog = [&]() {
        if (tap || !vol.ok()) return;
        ULONGLONG now = GetTickCount64();
        if (now - lastWatchTick < 1000) return;
        lastWatchTick = now;
        BOOL muted = FALSE;
        if (SUCCEEDED(vol->GetMute(&muted)) && muted) {
            vol->SetMute(FALSE, nullptr);
            LogThrottled(lastWatchLog, L"Ren: watchdog unmuted CABLE Input");
        }
        float v = 0.0f;
        if (SUCCEEDED(vol->GetMasterVolumeLevelScalar(&v)) && v < 0.99f) {
            vol->SetMasterVolumeLevelScalar(1.0f, nullptr);
            LogThrottled(lastWatchLog, L"Ren: watchdog restored CABLE Input volume to 1.0");
        }
    };

    const double kSmoothA = 1.0 - exp(-1.0 / (0.01 * 48000.0));
    std::vector<float> outMix;

    while (!stop_.load()) {
        if (tap && !tapOn_.load()) {
            if (opened) closeDev();
            WaitForSingleObject(tapEv_, 100);
            continue;
        }
        if (!opened) {
            opened = openDev();
            if (!opened) {
                if (tap) {
                    if (!tapFailed_.exchange(true) && onTapFailed) onTapFailed();
                    Log(L"Tap: open failed");
                    tapOn_.store(false);
                    continue;
                }
                Log(L"Ren: render target not found");
                if (onFailed) {
                    onFailed(L"VB-Cable is not installed \u2014 install it from vb-audio.com, then turn Noise Cancellation on again.");
                }
                break;
            }
            Frame drain;
            while (ring.pop(drain)) {}
        }
        if (reacq.exchange(false)) {
            Log(tap ? L"Tap: device changed, re-opening" : L"Ren: device changed, re-opening");
            closeDev();
            continue;
        }
        watchdog();

        HANDLE evs[2] = {renEv, ring.event()};
        DWORD waitMs = renInfo.eventDriven ? 25 : 3;
        DWORD w = WaitForMultipleObjects(renInfo.eventDriven ? 1 : 2, evs, FALSE, waitMs);
        if (stop_.load()) break;
        if (tap && !tapOn_.load()) continue;
        if (w == WAIT_FAILED) continue;

        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) {
            Log(tap ? L"Tap: GetCurrentPadding failed, re-opening" : L"Ren: GetCurrentPadding failed, re-opening");
            closeDev();
            continue;
        }

        // Cap WASAPI endpoint buffer fill to <= 2 periods (and each slice <= 512 @ 48 kHz)
        // so VB-Cable sees small slices (b128/b256/b512) and never buffers 20+ ms inside WASAPI.
        UINT32 maxSlice = (renInfo.sampleRate <= 48000)
            ? 512u
            : (UINT32)((512ULL * renInfo.sampleRate + 47999ULL) / 48000ULL);
        UINT32 fillTarget = renInfo.periodFrames * 2;
        if (fillTarget < renInfo.periodFrames + 64) fillTarget = renInfo.periodFrames + 64;
        if (fillTarget > renInfo.bufferFrames) fillTarget = renInfo.bufferFrames;
        if (!renInfo.lowLatency && fillTarget > maxSlice * 2) fillTarget = maxSlice * 2;

        UINT32 space = (fillTarget > padding) ? (fillTarget - padding) : 0;
        if (space > maxSlice) space = maxSlice;
        if (space == 0) continue;

        // Retuned drift control: evaluate total queued latency (ring + resampler).
        size_t queued48 = (size_t)ring.depth() * (size_t)kFrame + conv.buffered48();
        if (queued48 > kJitterMax48) {
            unsigned dropped = 0;
            Frame dropF;
            while ((size_t)ring.depth() * (size_t)kFrame + conv.buffered48() > kJitterTarget48 &&
                   ring.pop(dropF)) {
                dropped++;
            }
            if (conv.buffered48() > kJitterTarget48) {
                conv.Trim((size_t)(kJitterTarget48 * (size_t)conv.inRate / 48000u));
            }
            if (dropped > 0) {
                LogThrottled(lastDropLog, (tap ? L"Tap: " : L"Ren: ") +
                    std::wstring(L"queued48=") + std::to_wstring(queued48) +
                    L", dropped " + std::to_wstring(dropped) + L" frame(s) (clock drift)");
            }
        }

        // Demand-driven pull: pop from ring ONLY while conv lacks enough output for `space`.
        float target = strength_.load();
        while (conv.availOut() < (size_t)space) {
            Frame f;
            if (ring.pop(f)) {
                consecUnderruns = 0;
                float mixed[kFrame];
                for (int i = 0; i < kFrame; i++) {
                    gain += (float)(((double)target - (double)gain) * kSmoothA);
                    float g = f.warmed ? gain : 0.0f;
                    if (!f.warmed) gain = 0.0f;
                    mixed[i] = f.raw[i] * (1.0f - g) + f.den[i] * g;
                }
                memcpy(lastTail, mixed + (kFrame - kUnderrunPad48), kUnderrunPad48 * sizeof(float));
                haveLast = true;
                conv.push(mixed, kFrame);
            } else {
                // Ring currently empty: pad ONLY a small 128-sample slice (2.67 ms)
                // so when the next worker hop arrives there is <2.7 ms ahead of it.
                float pad[kUnderrunPad48];
                if (haveLast && consecUnderruns < 6) {
                    consecUnderruns++;
                    float atten = 1.0f;
                    for (int k = 0; k < consecUnderruns; k++) atten *= 0.75f;
                    for (size_t i = 0; i < kUnderrunPad48; i++) pad[i] = lastTail[i] * atten;
                    LogThrottled(lastDropLog, (tap ? L"Tap: " : L"Ren: ") +
                        std::wstring(L"ring dry, padded 128 samples (clock drift)"));
                } else {
                    memset(pad, 0, sizeof(pad));
                }
                conv.push(pad, kUnderrunPad48);
            }
        }

        outMix.resize(space);
        size_t gotMix = conv.pull(outMix.data(), space);
        if (gotMix == 0) continue;

        BYTE* out = nullptr;
        if (SUCCEEDED(svc->GetBuffer((UINT32)gotMix, &out)) && out) {
            EncodeMono(outMix.data(), (UINT32)gotMix, wf, out);
            svc->ReleaseBuffer((UINT32)gotMix, 0);
        }
    }

    closeDev();
    if (wf) CoTaskMemFree(wf);
    CloseHandle(renEv);
    if (hMm) AvRevertMmThreadCharacteristics(hMm);
    CoUninitialize();
}

} // namespace cm2
