// ClearMic v2.1.0 — Dynamic loader for sherpa-onnx C API (GTCRN streaming denoiser).
//
// Why dynamic loading (LoadLibraryExW + GetProcAddress):
//   1. Prebuilt sherpa-onnx Windows archives are compiled with MSVC (/MT).
//      Static MSVC .lib archives cannot link cleanly into MinGW-w64 (C++ ABI,
//      CRT, and SEH mismatch), and import .libs create load-time PE imports.
//   2. Windows 10/11 ships an older C:\Windows\System32\onnxruntime.dll
//      (k2-fsa/sherpa-onnx issue #3059). Loading ExeDir()\onnxruntime.dll
//      FIRST via LoadLibraryExW(..., LOAD_WITH_ALTERED_SEARCH_PATH) pins the
//      bundled ORT in the process module list before sherpa-onnx-c-api.dll
//      resolves its imports.
//   3. All returned audio buffers (SherpaOnnxDenoisedAudio*) are freed inside
//      sherpa-onnx-c-api.dll's own /MT heap via SherpaOnnxDestroyDenoisedAudio.
#pragma once

#ifndef CM_LEGACY_DF

#include <windows.h>
#include <string>
#include <vector>
#include <cstring>

// Ensure SHERPA_ONNX_API expands to empty (no __declspec(dllimport)) — we
// resolve every symbol dynamically via GetProcAddress.
#ifdef SHERPA_ONNX_DLL
#undef SHERPA_ONNX_DLL
#endif
#include "sherpa-onnx/c-api/c-api.h"

namespace cm2 {

inline std::string SherpaUtf8FromWide(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &out[0], n, nullptr, nullptr);
    return out;
}

inline std::string SherpaAcpFromWide(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), &out[0], n, nullptr, nullptr);
    return out;
}

inline std::wstring SherpaWideFromUtf8(const char* s) {
    if (!s || !*s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1) return L"";
    std::wstring w((size_t)(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

inline std::wstring SherpaDirOf(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"" : path.substr(0, pos + 1);
}

struct SherpaEngine {
    HMODULE ortDll = nullptr;
    HMODULE sherpaDll = nullptr;

    typedef decltype(&SherpaOnnxGetVersionStr) FnGetVer;
    typedef decltype(&SherpaOnnxGetOnnxruntimeVersionStr) FnGetOrtVer;
    typedef decltype(&SherpaOnnxCreateOnlineSpeechDenoiser) FnCreate;
    typedef decltype(&SherpaOnnxDestroyOnlineSpeechDenoiser) FnDestroy;
    typedef decltype(&SherpaOnnxOnlineSpeechDenoiserGetSampleRate) FnGetSr;
    typedef decltype(&SherpaOnnxOnlineSpeechDenoiserGetFrameShiftInSamples) FnGetHop;
    typedef decltype(&SherpaOnnxOnlineSpeechDenoiserRun) FnRun;
    typedef decltype(&SherpaOnnxOnlineSpeechDenoiserFlush) FnFlush;
    typedef decltype(&SherpaOnnxDestroyDenoisedAudio) FnDestroyAudio;

    FnGetVer fnGetVer = nullptr;
    FnGetOrtVer fnGetOrtVer = nullptr;
    FnCreate fnCreate = nullptr;
    FnDestroy fnDestroy = nullptr;
    FnGetSr fnGetSr = nullptr;
    FnGetHop fnGetHop = nullptr;
    FnRun fnRun = nullptr;
    FnFlush fnFlush = nullptr;
    FnDestroyAudio fnDestroyAudio = nullptr;

    const SherpaOnnxOnlineSpeechDenoiser* sd = nullptr;
    int sampleRate = 16000;
    int frameShift = 256;
    std::wstring initInfo;

    ~SherpaEngine() { Shutdown(); }

    void Shutdown() {
        if (sd && fnDestroy) {
            fnDestroy(sd);
        }
        sd = nullptr;
        fnGetVer = nullptr;
        fnGetOrtVer = nullptr;
        fnCreate = nullptr;
        fnDestroy = nullptr;
        fnGetSr = nullptr;
        fnGetHop = nullptr;
        fnRun = nullptr;
        fnFlush = nullptr;
        fnDestroyAudio = nullptr;
        if (sherpaDll) {
            FreeLibrary(sherpaDll);
            sherpaDll = nullptr;
        }
        if (ortDll) {
            FreeLibrary(ortDll);
            ortDll = nullptr;
        }
    }

    bool Init(const std::wstring& modelPath) {
        Shutdown();
        initInfo.clear();

        if (GetFileAttributesW(modelPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            initInfo = L"model file missing: " + modelPath;
            return false;
        }

        std::wstring dir = SherpaDirOf(modelPath);
        if (!dir.empty()) {
            SetDllDirectoryW(dir.c_str());
        }

        // Step 1: Pin bundled onnxruntime.dll BEFORE loading sherpa-onnx-c-api.dll
        // so Windows never binds to C:\Windows\System32\onnxruntime.dll.
        std::wstring ortPath = dir + L"onnxruntime.dll";
        ortDll = LoadLibraryExW(ortPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!ortDll) ortDll = LoadLibraryW(L"onnxruntime.dll");
        if (!ortDll) {
            initInfo = L"LoadLibrary onnxruntime.dll failed err=" + std::to_wstring(GetLastError());
            return false;
        }

        // Step 2: Load sherpa-onnx-c-api.dll from the same directory.
        std::wstring sherpaPath = dir + L"sherpa-onnx-c-api.dll";
        sherpaDll = LoadLibraryExW(sherpaPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!sherpaDll) sherpaDll = LoadLibraryW(L"sherpa-onnx-c-api.dll");
        if (!sherpaDll) {
            initInfo = L"LoadLibrary sherpa-onnx-c-api.dll failed err=" + std::to_wstring(GetLastError());
            Shutdown();
            return false;
        }

        // Step 3: Resolve C API entry points.
        fnGetVer       = (FnGetVer)GetProcAddress(sherpaDll, "SherpaOnnxGetVersionStr");
        fnGetOrtVer    = (FnGetOrtVer)GetProcAddress(sherpaDll, "SherpaOnnxGetOnnxruntimeVersionStr");
        fnCreate       = (FnCreate)GetProcAddress(sherpaDll, "SherpaOnnxCreateOnlineSpeechDenoiser");
        fnDestroy      = (FnDestroy)GetProcAddress(sherpaDll, "SherpaOnnxDestroyOnlineSpeechDenoiser");
        fnGetSr        = (FnGetSr)GetProcAddress(sherpaDll, "SherpaOnnxOnlineSpeechDenoiserGetSampleRate");
        fnGetHop       = (FnGetHop)GetProcAddress(sherpaDll, "SherpaOnnxOnlineSpeechDenoiserGetFrameShiftInSamples");
        fnRun          = (FnRun)GetProcAddress(sherpaDll, "SherpaOnnxOnlineSpeechDenoiserRun");
        fnFlush        = (FnFlush)GetProcAddress(sherpaDll, "SherpaOnnxOnlineSpeechDenoiserFlush");
        fnDestroyAudio = (FnDestroyAudio)GetProcAddress(sherpaDll, "SherpaOnnxDestroyDenoisedAudio");

        if (!fnCreate || !fnDestroy || !fnGetSr || !fnGetHop || !fnRun || !fnDestroyAudio) {
            initInfo = L"sherpa-onnx-c-api.dll missing OnlineSpeechDenoiser symbols (requires v1.12.28+)";
            Shutdown();
            return false;
        }

        // Step 4: Create streaming GTCRN denoiser (CPU, 1 intra-op thread).
        auto tryCreate = [&](const std::string& pathBytes) -> const SherpaOnnxOnlineSpeechDenoiser* {
            SherpaOnnxOnlineSpeechDenoiserConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.model.gtcrn.model = pathBytes.c_str();
            cfg.model.num_threads = 1;
            cfg.model.debug = 0;
            cfg.model.provider = "cpu";
            return fnCreate(&cfg);
        };

        sd = tryCreate(SherpaUtf8FromWide(modelPath));
        if (!sd) {
            wchar_t shortBuf[MAX_PATH];
            DWORD sn = GetShortPathNameW(modelPath.c_str(), shortBuf, MAX_PATH);
            if (sn > 0 && sn < MAX_PATH) {
                sd = tryCreate(SherpaAcpFromWide(shortBuf));
            }
        }
        if (!sd) {
            initInfo = L"SherpaOnnxCreateOnlineSpeechDenoiser returned null for " + modelPath;
            Shutdown();
            return false;
        }

        sampleRate = fnGetSr(sd);
        frameShift = fnGetHop(sd);
        if (sampleRate <= 0 || frameShift <= 0) {
            initInfo = L"invalid denoiser sr/hop: sr=" + std::to_wstring(sampleRate) +
                       L" hop=" + std::to_wstring(frameShift);
            Shutdown();
            return false;
        }

        std::wstring ver = fnGetVer ? SherpaWideFromUtf8(fnGetVer()) : L"?";
        std::wstring over = fnGetOrtVer ? SherpaWideFromUtf8(fnGetOrtVer()) : L"?";
        initInfo = L"sherpa=" + ver + L" ort=" + over +
                   L" sr=" + std::to_wstring(sampleRate) +
                   L" hop=" + std::to_wstring(frameShift);
        return true;
    }

    // Feeds one 16 kHz hop (256 samples) and appends any finalized output
    // samples to outFifo, freeing the C-API result struct on the DLL heap.
    bool ProcessHop(const float* in16, int nSamples, std::vector<float>& outFifo) {
        if (!sd || !fnRun || !fnDestroyAudio) return false;
        const SherpaOnnxDenoisedAudio* audio = fnRun(sd, in16, nSamples, sampleRate);
        if (!audio) return false;
        if (audio->n > 0 && audio->samples) {
            outFifo.insert(outFifo.end(), audio->samples, audio->samples + audio->n);
        }
        fnDestroyAudio(audio);
        return true;
    }
};

} // namespace cm2

#endif // !CM_LEGACY_DF
