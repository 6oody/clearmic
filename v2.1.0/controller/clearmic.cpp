// ClearMic v2.1.0 — Live AI noise cancellation for your microphone.
// Self-contained portable Win32/WASAPI application:
//   - Physical mic -> AI denoiser (GTCRN via sherpa-onnx, or DF contingency) -> CABLE Input
//   - Direct low-latency headphone tap for "Hear Yourself" (no cable echo)
//   - IAudioClient3 low-latency shared streams (down to 128 samples / 2.67 ms @ 48 kHz)
//   - Zero third-party drivers/APOs, zero system-default switching, zero C: writes.

#include <windows.h>
#include <oleauto.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <avrt.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#ifndef WAVE_FORMAT_EXTENSIBLE
#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
#endif
#include <string>
#include <vector>
#include <utility>
#include <cmath>
#include <onnxruntime_c_api.h>
#include "engine2.h"
#include "call_ui.h"

// ---------------- Version & update channel ----------------
#ifndef CM_VERSION
#define CM_VERSION L"2.1.0"
#endif
static const wchar_t* kVersion = CM_VERSION;
static const wchar_t* kManifestUrl =
    L"https://github.com/6oody/clearmic/releases/latest/download/version.json";
static const wchar_t* kFullExeUrl =
    L"https://github.com/6oody/clearmic/releases/latest/download/ClearMic-full.exe";

#define WM_INSTALL_DONE    (WM_APP + 1)
#define WM_UPDATE_STATUS   (WM_APP + 2)
#define WM_UPDATE_APPLY    (WM_APP + 3)
#define WM_MIC_NAME        (WM_APP + 4)
#define WM_UPDATE_DONE     (WM_APP + 5)
#define WM_PUMP_FAIL       (WM_APP + 6)
#define WM_ENG_FAIL        (WM_APP + 7)
#define WM_ENG_TAP_FAIL    (WM_APP + 8)
#define WM_ENG_WARMED      (WM_APP + 9)

// ---------------- ClearMic preferences (HKCU\Software\ClearMic) ----------------
static bool PrefReadBool(const wchar_t* name, bool& out) {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ClearMic", 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD v = 0, cb = sizeof(v), t = 0;
    bool ok = RegQueryValueExW(h, name, nullptr, &t, (BYTE*)&v, &cb) == ERROR_SUCCESS && t == REG_DWORD;
    if (ok) out = (v != 0);
    RegCloseKey(h);
    return ok;
}

static void PrefWriteBool(const wchar_t* name, bool v) {
    HKEY h;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\ClearMic", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr) != ERROR_SUCCESS) return;
    DWORD d = v ? 1 : 0;
    RegSetValueExW(h, name, 0, REG_DWORD, (BYTE*)&d, sizeof(d));
    RegCloseKey(h);
}

static bool PrefReadInt(const wchar_t* name, int& out) {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ClearMic", 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD v = 0, cb = sizeof(v), t = 0;
    bool ok = RegQueryValueExW(h, name, nullptr, &t, (BYTE*)&v, &cb) == ERROR_SUCCESS && t == REG_DWORD;
    if (ok) out = (int)v;
    RegCloseKey(h);
    return ok;
}

static void PrefWriteInt(const wchar_t* name, int v) {
    HKEY h;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\ClearMic", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr) != ERROR_SUCCESS) return;
    DWORD d = (DWORD)v;
    RegSetValueExW(h, name, 0, REG_DWORD, (BYTE*)&d, sizeof(d));
    RegCloseKey(h);
}

static bool PrefReadString(const wchar_t* name, std::wstring& out) {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ClearMic", 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    wchar_t buf[512]; DWORD cb = sizeof(buf), t = 0;
    bool ok = RegQueryValueExW(h, name, nullptr, &t, (BYTE*)buf, &cb) == ERROR_SUCCESS && t == REG_SZ;
    if (ok) out = buf;
    RegCloseKey(h);
    return ok;
}

static void PrefWriteString(const wchar_t* name, const std::wstring& v) {
    HKEY h;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\ClearMic", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr) != ERROR_SUCCESS) return;
    RegSetValueExW(h, name, 0, REG_SZ, (BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
}

// ---------------- Portable self-install ----------------
struct PayloadItem { int id; const wchar_t* rel; DWORD size; };
#include "payload_table.inc"

static std::wstring ExeDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p);
    return s.substr(0, s.find_last_of(L"\\/") + 1);
}

static std::wstring InstallDir() {
    std::wstring s = ExeDir();
    if (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}

static std::wstring g_logPath;
static void LogLine(const std::wstring& s) {
    if (g_logPath.empty()) return;
    HANDLE f = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    std::string u8;
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) { u8.resize((size_t)(n - 1)); WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, &u8[0], n, nullptr, nullptr); }
    u8 += "\r\n";
    DWORD wr = 0;
    WriteFile(f, u8.c_str(), (DWORD)u8.size(), &wr, nullptr);
    CloseHandle(f);
}

static bool HttpDownload(const std::wstring& url, const std::wstring& dest, bool toFile, std::string& body);

static bool PayloadEmbedded() {
    if (sizeof(kPayload) / sizeof(kPayload[0]) == 0) return false;
    return FindResourceW(nullptr, MAKEINTRESOURCEW(kPayload[0].id), RT_RCDATA) != nullptr;
}

static bool PayloadOnDisk(const std::wstring& dir) {
    std::wstring base = dir;
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') base += L'\\';
    for (auto& p : kPayload) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (!GetFileAttributesExW((base + p.rel).c_str(), GetFileExInfoStandard, &fad)) return false;
        ULONGLONG sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        if (sz != (ULONGLONG)p.size) return false;
    }
    return true;
}

static bool g_installDelegated = false;

static bool ExtractOne(const PayloadItem& p, const std::wstring& dest) {
    {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(dest.c_str(), GetFileExInfoStandard, &fad)) {
            ULONGLONG sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            if (sz == (ULONGLONG)p.size) { LogLine(L"extract: already present, skipped " + dest); return true; }
        }
    }
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(p.id), RT_RCDATA);
    if (!res) {
        LogLine(L"extract: resource " + std::to_wstring(p.id) + L" missing and no matching file at " + dest);
        return false;
    }
    HGLOBAL hg = LoadResource(nullptr, res);
    if (!hg) { LogLine(L"extract: LoadResource failed for " + dest); return false; }
    DWORD size = SizeofResource(nullptr, res);
    void* data = LockResource(hg);
    if (!data || !size) { LogLine(L"extract: LockResource failed for " + dest); return false; }
    for (int attempt = 0; attempt < 3; attempt++) {
        HANDLE f = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            bool ok = WriteFile(f, data, size, &written, nullptr) && written == size;
            CloseHandle(f);
            if (ok) return true;
            LogLine(L"extract: WriteFile failed on " + dest + L" error=" + std::to_wstring(GetLastError()));
            return false;
        }
        DWORD e = GetLastError();
        LogLine(L"extract: cannot open " + dest + L" error=" + std::to_wstring(e) +
                L" (attempt " + std::to_wstring(attempt + 1) + L")");
        if (attempt == 0) {
            // A loaded runtime DLL from an older running instance can be renamed aside on Windows.
            std::wstring aside = dest + L".old";
            DeleteFileW(aside.c_str());
            MoveFileW(dest.c_str(), aside.c_str());
        }
        Sleep(400);
    }
    return false;
}

static bool CreateShortcut(const std::wstring& target) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&link)))
        return false;
    link->SetPath(target.c_str());
    std::wstring dir = target.substr(0, target.find_last_of(L"\\/"));
    link->SetWorkingDirectory(dir.c_str());
    link->SetDescription(L"ClearMic \u2014 AI noise cancellation");
    link->SetIconLocation(target.c_str(), 0);
    IPersistFile* pf = nullptr;
    bool ok = false;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&pf))) {
        wchar_t desk[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desk))) {
            std::wstring lnk = std::wstring(desk) + L"\\ClearMic.lnk";
            ok = SUCCEEDED(pf->Save(lnk.c_str(), TRUE));
        }
        pf->Release();
    }
    link->Release();
    return ok;
}

static bool CanWriteInstallDir(const std::wstring& dir) {
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    std::wstring probe = dir + L"\\.cm_write_test";
    HANDLE f = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    CloseHandle(f);
    return true;
}

static bool DoInstall(std::wstring& err) {
    std::wstring dir = InstallDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    if (GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = L"Could not create the install folder.";
        return false;
    }
    g_logPath = dir + L"\\setup-log.txt";
    DeleteFileW(g_logPath.c_str());
    LogLine(L"ClearMic v" + std::wstring(kVersion) + L" setup log \u2014 install dir: " + dir);

    if (!PayloadEmbedded() && !PayloadOnDisk(dir)) {
        LogLine(L"slim build: payload neither embedded nor on disk \u2014 delegating to full build");
        std::wstring full = ExeDir() + L"ClearMic-Full.exe";
        std::string dummy;
        if (!HttpDownload(kFullExeUrl, full, true, dummy)) {
            err = L"Setup needs to download the audio engine files once, but the download failed. Check your connection and try again.";
            LogLine(L"full-build download FAILED");
            return false;
        }
        if ((INT_PTR)ShellExecuteW(nullptr, L"open", full.c_str(), L"--install", nullptr, SW_SHOWNORMAL) <= 32) {
            err = L"Could not start the full setup.";
            LogLine(L"full-build launch FAILED");
            return false;
        }
        LogLine(L"full build launched; this instance hands over");
        g_installDelegated = true;
        return true;
    }

    for (auto& p : kPayload) {
        std::wstring dest = dir + L"\\" + p.rel;
        std::wstring parent = dest.substr(0, dest.find_last_of(L"\\/"));
        SHCreateDirectoryExW(nullptr, parent.c_str(), nullptr);
        if (!ExtractOne(p, dest)) {
            err = L"Could not extract " + std::wstring(p.rel) + L". See setup-log.txt in the ClearMic folder.";
            LogLine(L"extract FAILED: " + dest);
            return false;
        }
    }
    LogLine(L"payload extracted OK");

    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring target = dir + L"\\ClearMic.exe";
    if (_wcsicmp(self, target.c_str()) != 0) {
        CopyFileW(self, target.c_str(), FALSE);
    }
    CreateShortcut(target);
    LogLine(L"setup complete");
    return true;
}

// ---------------- UI state & geometry ----------------
static const COLORREF C_PAGE     = RGB(13, 13, 16);
static const COLORREF C_CARD     = RGB(23, 24, 29);
static const COLORREF C_BORDER   = RGB(40, 41, 48);
static const COLORREF C_TITLE    = RGB(216, 217, 222);
static const COLORREF C_LABEL    = RGB(139, 140, 149);
static const COLORREF C_ORANGE   = RGB(255, 82, 0);
static const COLORREF C_PILL_OFF = RGB(53, 54, 62);
static const COLORREF C_KNOB_OFF = RGB(150, 151, 160);
static const COLORREF C_TRACK    = RGB(47, 48, 55);
static const COLORREF C_FILL     = RGB(233, 233, 236);
static const COLORREF C_KNOB     = RGB(245, 245, 247);
static const COLORREF C_DIM      = RGB(88, 89, 97);
static const COLORREF C_ERR      = RGB(214, 96, 84);
static const COLORREF C_WHITE    = RGB(255, 255, 255);

static HWND g_hwnd = nullptr;
static bool g_on = false;
static int  g_pct = 100;
static bool g_monitor = false;
static bool g_dragging = false;
static bool g_installMode = false;
static bool g_installing = false;
static bool g_autoInstall = false;
static HFONT g_fontTitle = nullptr, g_fontLabel = nullptr, g_fontBtn = nullptr, g_fontSub = nullptr, g_fontErr = nullptr;

static std::wstring g_err;
static std::wstring g_status;
static std::wstring g_monDevId;
static std::wstring g_monName;
static std::wstring g_micId;
static std::wstring g_micName;

// Clean 3-section reference dark-card layout (client 680 x 484):
//   1. CLEARMIC AI NOISE CANCELLATION (toggle + Off/Max strength slider)
//   2. HEAR YOURSELF (monitor toggle + Output picker)
//   3. MICROPHONE (physical mic picker + live peak meter + status/updates)
static const RECT kCard       = {16, 16, 664, 468};
static const RECT kToggle     = {576, 37, 624, 64};
static const int  kTrackX0    = 56, kTrackX1 = 624, kTrackY = 148;
static const RECT kMonToggle  = {576, 237, 624, 264};
static const RECT kMonRow     = {56, 304, 624, 328};
static const RECT kMicRow     = {56, 388, 624, 412};
static const RECT kMeter      = {56, 424, 624, 432};
static const RECT kUpdBtn     = {466, 440, 624, 462};
static const RECT kInstallBtn = {265, 118, 415, 158};

// ---------------- Device enumeration helpers (zero default switching) ----------------
static std::wstring DefaultRenderEndpointId() {
    std::wstring id;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IMMDeviceEnumerator), (void**)&en)) || !en) return id;
    IMMDevice* dev = nullptr;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) && dev) {
        LPWSTR p = nullptr;
        if (SUCCEEDED(dev->GetId(&p)) && p) { id = p; CoTaskMemFree(p); }
        dev->Release();
    }
    en->Release();
    return id;
}

static std::vector<std::pair<std::wstring, std::wstring>> ListRenderDevices() {
    std::vector<std::pair<std::wstring, std::wstring>> devs;
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                   __uuidof(IMMDeviceEnumerator), (void**)&en)) && en) {
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0; col->GetCount(&count);
            for (UINT i = 0; i < count; i++) {
                IMMDevice* d = nullptr;
                if (FAILED(col->Item(i, &d)) || !d) continue;
                LPWSTR p = nullptr; std::wstring id, nm;
                if (SUCCEEDED(d->GetId(&p)) && p) { id = p; CoTaskMemFree(p); }
                cm2::DeviceFriendlyName(d, nm);
                if (!id.empty() && !cm2::ContainsCI(nm, L"CABLE Input")) {
                    devs.push_back({id, nm.empty() ? id : nm});
                }
                d->Release();
            }
            col->Release();
        }
        en->Release();
    }
    return devs;
}

static std::vector<std::pair<std::wstring, std::wstring>> ListPhysicalMicDevices() {
    std::vector<std::pair<std::wstring, std::wstring>> devs;
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                   __uuidof(IMMDeviceEnumerator), (void**)&en)) && en) {
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0; col->GetCount(&count);
            for (UINT i = 0; i < count; i++) {
                IMMDevice* d = nullptr;
                if (FAILED(col->Item(i, &d)) || !d) continue;
                LPWSTR p = nullptr; std::wstring id, nm;
                if (SUCCEEDED(d->GetId(&p)) && p) { id = p; CoTaskMemFree(p); }
                cm2::DeviceFriendlyName(d, nm);
                if (!id.empty() && !cm2::IsVirtualLoopbackName(nm)) {
                    devs.push_back({id, nm.empty() ? id : nm});
                }
                d->Release();
            }
            col->Release();
        }
        en->Release();
    }
    return devs;
}

static void ResolveMonTarget() {
    auto devs = ListRenderDevices();
    std::wstring stored;
    bool haveStored = PrefReadString(L"MonitorOut", stored) && !stored.empty();
    const std::pair<std::wstring, std::wstring>* pick = nullptr;
    if (haveStored)
        for (auto& d : devs) if (d.first == stored) { pick = &d; break; }
    if (!pick) {
        std::wstring defId = DefaultRenderEndpointId();
        for (auto& d : devs) if (d.first == defId) { pick = &d; break; }
        if (!pick && !devs.empty()) pick = &devs[0];
    }
    if (pick) { g_monDevId = pick->first; g_monName = pick->second; }
    else { g_monDevId.clear(); g_monName.clear(); }
}

static void ResolveMicTarget() {
    PrefReadString(L"MicId", g_micId);
    PrefReadString(L"MicName", g_micName);
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                   __uuidof(IMMDeviceEnumerator), (void**)&en)) && en) {
        IMMDevice* d = cm2::FindPhysicalCaptureEndpoint(en, g_micId, g_micName);
        if (d) {
            LPWSTR ip = nullptr;
            if (SUCCEEDED(d->GetId(&ip)) && ip) { g_micId = ip; CoTaskMemFree(ip); }
            cm2::DeviceFriendlyName(d, g_micName);
            d->Release();
        }
        en->Release();
    }
}

// ---------------- Live physical mic meter ----------------
static std::atomic<float> g_meterPeak{0.f};
static std::atomic<bool> g_meterStop{false}, g_meterRebind{false}, g_meterReady{false};
static callui::Levels g_levels;
static float g_meterDisp = 0.f;
static std::wstring g_levelHint;
static HANDLE         g_meterThread = nullptr;

static callui::Cable g_cable = callui::Cable::Unknown;

// Read both endpoints without touching system defaults, gain or mute.
static callui::Cable CheckCable() {
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                 __uuidof(IMMDeviceEnumerator), (void**)&en)) || !en)
        return callui::Cable::Unknown;
    auto state = callui::Cable::Available;
    for (auto flow : {eRender, eCapture}) {
        IMMDevice* dev = cm2::FindNamedEndpoint(en, flow,
                            flow == eRender ? L"CABLE Input" : L"CABLE Output", nullptr);
        if (!dev) { state = callui::Cable::Missing; break; }
        IAudioEndpointVolume* vol = nullptr;
        BOOL muted = FALSE;
        float level = 0;
        const HRESULT result = dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                                             nullptr, (void**)&vol);
        dev->Release();
        if (FAILED(result) || !vol) {
            if (state == callui::Cable::Available) state = callui::Cable::Unknown;
            continue;
        }
        const auto muteResult = vol->GetMute(&muted);
        const auto levelResult = vol->GetMasterVolumeLevelScalar(&level);
        vol->Release();
        if (SUCCEEDED(muteResult) && muted) state = callui::Cable::Muted;
        else if (SUCCEEDED(levelResult) && level <= 0.f && state != callui::Cable::Muted)
            state = callui::Cable::Zero;
        else if ((FAILED(muteResult) || FAILED(levelResult)) && state == callui::Cable::Available)
            state = callui::Cable::Unknown;
    }
    en->Release();
    return state;
}

static void PostMicName(const std::wstring& n) {
    if (g_hwnd) PostMessageW(g_hwnd, WM_MIC_NAME, 0, (LPARAM)new std::wstring(n));
}

static float PacketPeak(const WAVEFORMATEX* wf, const BYTE* data, UINT32 frames) {
    bool isFloat = false; int bits = 16;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) isFloat = true;
    else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE* wfx = (const WAVEFORMATEXTENSIBLE*)wf;
        if (wfx->SubFormat.Data1 == 3) isFloat = true;
        else if (wfx->SubFormat.Data1 == 1) bits = wf->wBitsPerSample;
        else return 0.0f;
    } else if (wf->wFormatTag == WAVE_FORMAT_PCM) bits = wf->wBitsPerSample;
    else return 0.0f;
    int chans = wf->nChannels; if (chans < 1) chans = 1;
    size_t n = (size_t)frames * (size_t)chans;
    float peak = 0.0f;
    if (isFloat) {
        const float* s = (const float*)data;
        for (size_t i = 0; i < n; i++) { float a = s[i] < 0 ? -s[i] : s[i]; if (a > peak) peak = a; }
    } else if (bits == 16) {
        const short* s = (const short*)data;
        for (size_t i = 0; i < n; i++) { float a = (float)(s[i] < 0 ? -s[i] : s[i]) / 32768.0f; if (a > peak) peak = a; }
    } else if (bits == 32) {
        const int* s = (const int*)data;
        for (size_t i = 0; i < n; i++) { double a = s[i] < 0 ? -(double)s[i] : (double)s[i]; float f = (float)(a / 2147483648.0); if (f > peak) peak = f; }
    } else if (bits == 8) {
        for (size_t i = 0; i < n; i++) { float a = (float)((int)data[i] - 128) / 128.0f; if (a < 0) a = -a; if (a > peak) peak = a; }
    }
    return peak;
}

static DWORD WINAPI MeterThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::wstring lastName;
    while (!g_meterStop) {
        g_meterRebind = false;
        IMMDeviceEnumerator* en = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                    __uuidof(IMMDeviceEnumerator), (void**)&en)) || !en) { Sleep(1000); continue; }
        std::wstring hintId, hintName;
        PrefReadString(L"MicId", hintId);
        PrefReadString(L"MicName", hintName);
        IMMDevice* dev = cm2::FindPhysicalCaptureEndpoint(en, hintId, hintName);
        if (!dev) {
            en->Release();
            if (lastName != L"No microphone detected") { lastName = L"No microphone detected"; PostMicName(lastName); }
            Sleep(1000);
            continue;
        }
        std::wstring nm;
        if (cm2::DeviceFriendlyName(dev, nm) && nm != lastName) { lastName = nm; PostMicName(nm); }
        IAudioClient* ac = nullptr;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac)) && ac) {
            WAVEFORMATEX* wf = nullptr;
            if (SUCCEEDED(ac->GetMixFormat(&wf)) && wf) {
                if (SUCCEEDED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, wf, nullptr))) {
                    IAudioCaptureClient* cap = nullptr;
                    if (SUCCEEDED(ac->GetService(__uuidof(IAudioCaptureClient), (void**)&cap)) && cap) {
                        g_meterReady = SUCCEEDED(ac->Start());
                        while (g_meterReady && !g_meterStop && !g_meterRebind) {
                            UINT32 packet = 0;
                            if (FAILED(cap->GetNextPacketSize(&packet))) break;
                            if (packet == 0) { Sleep(15); continue; }
                            bool err = false;
                            while (packet > 0 && !err) {
                                BYTE* data = nullptr; UINT32 got = 0; DWORD flags = 0;
                                if (FAILED(cap->GetBuffer(&data, &got, &flags, nullptr, nullptr))) { err = true; break; }
                                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data && got) {
                                    float p = PacketPeak(wf, data, got);
                                    float prior = g_meterPeak.load();
                                    while (prior < p && !g_meterPeak.compare_exchange_weak(prior, p)) {}
                                }
                                cap->ReleaseBuffer(got);
                                if (FAILED(cap->GetNextPacketSize(&packet))) packet = 0;
                            }
                            if (err) break;
                        }
                        g_meterReady = false;
                        ac->Stop();
                        cap->Release();
                    }
                }
                CoTaskMemFree(wf);
            }
            ac->Release();
        }
        dev->Release();
        en->Release();
        if (!g_meterStop && !g_meterRebind) Sleep(300);
    }
    CoUninitialize();
    return 0;
}

// ---------------- Hear Yourself fallback / raw-mic pump ----------------
// When Noise Cancellation is ON, cm2::Engine's TapThread streams denoised
// audio directly to headphones with zero cable delay. MonitorPumpThread runs
// ONLY when (a) Noise Cancellation is OFF (raw physical mic sidetone) or
// (b) TapThread failed (captures "CABLE Output" by name as fallback).
static void PostStatus(const std::wstring& s);

static volatile bool g_pumpStop = true;
static HANDLE g_pumpThread = nullptr;
static HANDLE g_pumpStopEv = nullptr;
static std::wstring g_pumpOutId;
static bool g_pumpFromCable = false;

static DWORD WINAPI MonitorPumpThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD mmTask = 0;
    HANDLE hMm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmTask);
    bool failed = false;
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* capDev = nullptr;
    IMMDevice* renDev = nullptr;
    IAudioClient* capClient = nullptr;
    IAudioClient* renClient = nullptr;
    IAudioCaptureClient* capSvc = nullptr;
    IAudioRenderClient* renSvc = nullptr;
    WAVEFORMATEX* capWf = nullptr;
    WAVEFORMATEX* renWf = nullptr;
    HANDLE capEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE renEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    cm2::SharedStreamInfo capInfo, renInfo;
    std::wstring diag;

    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IMMDeviceEnumerator), (void**)&en)) || !en) failed = true;

    if (!failed) {
        if (g_pumpFromCable) {
            capDev = cm2::FindNamedEndpoint(en, eCapture, L"CABLE Output", nullptr);
        }
        if (!capDev) {
            std::wstring hintId, hintName;
            PrefReadString(L"MicId", hintId);
            PrefReadString(L"MicName", hintName);
            capDev = cm2::FindPhysicalCaptureEndpoint(en, hintId, hintName);
        }
        if (!capDev) failed = true;
    }
    if (!failed) {
        if (!g_pumpOutId.empty()) en->GetDevice(g_pumpOutId.c_str(), &renDev);
        if (!renDev) en->GetDefaultAudioEndpoint(eRender, eConsole, &renDev);
        if (!renDev) failed = true;
    }
    if (!failed && !cm2::OpenLowLatencyShared(capDev, capEv, &capClient, &capWf, capInfo, diag)) failed = true;
    if (!failed && !cm2::OpenLowLatencyShared(renDev, renEv, &renClient, &renWf, renInfo, diag)) failed = true;
    if (!failed && FAILED(capClient->GetService(__uuidof(IAudioCaptureClient), (void**)&capSvc))) failed = true;
    if (!failed && FAILED(renClient->GetService(__uuidof(IAudioRenderClient), (void**)&renSvc))) failed = true;

    if (!failed) {
        cm2::RateConv conv;
        conv.Reset((int)capWf->nSamplesPerSec, (int)renWf->nSamplesPerSec);
        std::vector<float> mono, outBuf;
        capClient->Start();
        renClient->Start();
        while (!g_pumpStop) {
            HANDLE evs[3] = {capEv, renEv, g_pumpStopEv};
            WaitForMultipleObjects(g_pumpStopEv ? 3 : 2, evs, FALSE, 10);
            if (g_pumpStop) break;

            UINT32 packet = 0;
            if (FAILED(capSvc->GetNextPacketSize(&packet))) { failed = true; break; }
            bool err = false;
            while (packet > 0 && !g_pumpStop) {
                BYTE* data = nullptr; UINT32 got = 0; DWORD flags = 0;
                if (FAILED(capSvc->GetBuffer(&data, &got, &flags, nullptr, nullptr))) { failed = true; err = true; break; }
                cm2::DecodePacketToMono(data, got, capWf, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0, mono);
                capSvc->ReleaseBuffer(got);
                conv.push(mono.data(), mono.size());
                if (conv.buffered48() > 4800) conv.Trim(1024);
                if (FAILED(capSvc->GetNextPacketSize(&packet))) packet = 0;
            }
            if (err) break;

            UINT32 padding = 0;
            if (FAILED(renClient->GetCurrentPadding(&padding))) { failed = true; break; }
            UINT32 space = renInfo.bufferFrames > padding ? (renInfo.bufferFrames - padding) : 0;
            if (space > 512) space = 512;
            size_t avail = conv.availOut();
            UINT32 want = (avail < (size_t)space) ? (UINT32)avail : space;
            if (want > 0) {
                outBuf.resize(want);
                size_t pulled = conv.pull(outBuf.data(), want);
                BYTE* out = nullptr;
                if (pulled > 0 && SUCCEEDED(renSvc->GetBuffer((UINT32)pulled, &out)) && out) {
                    cm2::EncodeMono(outBuf.data(), (UINT32)pulled, renWf, out);
                    renSvc->ReleaseBuffer((UINT32)pulled, 0);
                }
            }
        }
        capClient->Stop();
        renClient->Stop();
    }

    if (capSvc) capSvc->Release();
    if (renSvc) renSvc->Release();
    if (capWf) CoTaskMemFree(capWf);
    if (renWf) CoTaskMemFree(renWf);
    if (capClient) capClient->Release();
    if (renClient) renClient->Release();
    if (capDev) capDev->Release();
    if (renDev) renDev->Release();
    if (en) en->Release();
    CloseHandle(capEv);
    CloseHandle(renEv);
    if (hMm) AvRevertMmThreadCharacteristics(hMm);
    CoUninitialize();
    if (failed && !g_pumpStop && g_hwnd) PostMessageW(g_hwnd, WM_PUMP_FAIL, 0, 0);
    return 0;
}

static void StartPump(bool fromCable) {
    if (g_pumpThread) return;
    if (!g_pumpStopEv) g_pumpStopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    else ResetEvent(g_pumpStopEv);
    g_pumpOutId = g_monDevId;
    g_pumpFromCable = fromCable;
    g_pumpStop = false;
    g_pumpThread = CreateThread(nullptr, 0, MonitorPumpThread, nullptr, 0, nullptr);
}

static void StopPump() {
    if (!g_pumpThread) return;
    g_pumpStop = true;
    if (g_pumpStopEv) SetEvent(g_pumpStopEv);
    WaitForSingleObject(g_pumpThread, 3000);
    CloseHandle(g_pumpThread);
    g_pumpThread = nullptr;
}

// ---------------- ClearMic AI denoise engine control ----------------
static bool g_tapFailed = false;
static cm2::Engine g_engine;

static void EngineLog(const std::wstring& s) {
    HANDLE f = CreateFileW((ExeDir() + L"df-log.txt").c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    std::wstring line = std::to_wstring(GetTickCount64()) + L" " + s + L"\r\n";
    std::string u8;
    int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) { u8.resize((size_t)(n - 1)); WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, &u8[0], n, nullptr, nullptr); }
    DWORD wr = 0;
    WriteFile(f, u8.c_str(), (DWORD)u8.size(), &wr, nullptr);
    CloseHandle(f);
}

static void NoiseEnable() {
    g_tapFailed = false;
    g_on = true;
    PrefWriteBool(L"NoiseOn", true);
    PrefWriteBool(L"DfOn", true);
#ifdef CM_LEGACY_DF
    PostStatus(L"Warming up AI noise cancellation \u2014 2 seconds\u2026");
#else
    PostStatus(L"Starting AI noise cancellation\u2026");
#endif
    if (g_monitor) StopPump();

    std::wstring micId, micName;
    PrefReadString(L"MicId", micId);
    PrefReadString(L"MicName", micName);

    cm2::EngineConfig cfg;
    cfg.captureIdHint = micId;
    cfg.captureMatch = micName;
    cfg.renderMatch = L"CABLE Input";
    cfg.tapId = g_monDevId;
    cfg.modelPath = ExeDir() + cm2::kModelFileName;
    cfg.logPath = ExeDir() + L"df-log.txt";
    cfg.strength = g_pct / 100.0f;
    cfg.tapEnabled = g_monitor;

    g_engine.onStatus = [](const std::wstring& s) { PostStatus(s); };
    g_engine.onFailed = [](const std::wstring& m) {
        if (g_hwnd) PostMessageW(g_hwnd, WM_ENG_FAIL, 0, (LPARAM)new std::wstring(m));
    };
    g_engine.onTapFailed = []() {
        if (g_hwnd) PostMessageW(g_hwnd, WM_ENG_TAP_FAIL, 0, 0);
    };
    g_engine.onWarmed = []() {
        if (g_hwnd) PostMessageW(g_hwnd, WM_ENG_WARMED, 0, 0);
    };

    std::wstring err;
    if (!g_engine.Start(cfg, err)) {
        g_on = false;
        PrefWriteBool(L"NoiseOn", false);
        PrefWriteBool(L"DfOn", false);
        g_err = err;
        PostStatus(L"Noise cancellation off.");
        EngineLog(L"UI: engine Start failed");
        if (g_monitor) StartPump(false);
        return;
    }
    EngineLog(L"UI: engine started");
}

static void NoiseDisable(bool restartRawMon = true) {
    EngineLog(L"UI: engine stop begin");
    g_engine.Stop();
    g_on = false;
    PrefWriteBool(L"NoiseOn", false);
    PrefWriteBool(L"DfOn", false);
    g_tapFailed = false;
    if (restartRawMon && g_monitor) {
        StopPump();
        StartPump(false);
    }
    PostStatus(L"Noise cancellation off.");
    EngineLog(L"UI: engine stop done");
}

// ---------------- Menus (zero system-default switching) ----------------
static void EnableDarkMenus() {
    static bool done = false;
    if (done) return;
    done = true;
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (!ux) return;
    typedef int (WINAPI *PFN_SetPreferredAppMode)(int);
    typedef void (WINAPI *PFN_FlushMenuThemes)();
    auto spm = (PFN_SetPreferredAppMode)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    if (spm) spm(1);
    auto fmt = (PFN_FlushMenuThemes)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (fmt) fmt();
}

static void ShowMicMenu(HWND hwnd) {
    auto devs = ListPhysicalMicDevices();
    EnableDarkMenus();
    HMENU menu = CreatePopupMenu();
    if (devs.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"No microphones found");
    } else {
        for (size_t i = 0; i < devs.size(); i++) {
            bool checked = (!g_micId.empty() && devs[i].first == g_micId) ||
                           (g_micId.empty() && !g_micName.empty() && devs[i].second == g_micName);
            AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0),
                        (UINT_PTR)(i + 1), devs[i].second.c_str());
        }
    }
    POINT pt = {kMicRow.left, kMicRow.bottom};
    ClientToScreen(hwnd, &pt);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                  pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
    if (cmd >= 1 && cmd <= (int)devs.size()) {
        g_micId = devs[cmd - 1].first;
        g_micName = devs[cmd - 1].second;
        PrefWriteString(L"MicId", g_micId);
        PrefWriteString(L"MicName", g_micName);
        g_meterRebind = true;
        if (g_on) {
            g_engine.SetCaptureDevice(g_micId, g_micName);
        } else if (g_monitor) {
            StopPump();
            StartPump(false);
        }
        g_err.clear();
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static void ShowOutputMenu(HWND hwnd) {
    auto devs = ListRenderDevices();
    EnableDarkMenus();
    HMENU menu = CreatePopupMenu();
    if (devs.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"No output devices found");
    } else {
        for (size_t i = 0; i < devs.size(); i++)
            AppendMenuW(menu, MF_STRING | (devs[i].first == g_monDevId ? MF_CHECKED : 0),
                        (UINT_PTR)(i + 1), devs[i].second.c_str());
    }
    POINT pt = {kMonRow.left, kMonRow.bottom};
    ClientToScreen(hwnd, &pt);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                  pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
    if (cmd >= 1 && cmd <= (int)devs.size()) {
        g_monDevId = devs[cmd - 1].first;
        g_monName = devs[cmd - 1].second;
        PrefWriteString(L"MonitorOut", g_monDevId);
        g_err.clear();
        if (g_monitor) {
            if (!g_on || g_tapFailed) {
                StopPump();
                StartPump(g_on && g_tapFailed);
            } else {
                g_engine.SetTapDevice(g_monDevId);
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

// ---------------- Auto-update (portable, ExeDir downloads only) ----------------
static void PostStatus(const std::wstring& s) {
    if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_STATUS, 0, (LPARAM)new std::wstring(s));
}

static bool HttpDownloadRaw(const std::wstring& url, const std::wstring& dest, bool toFile, std::string& body, std::wstring* contentType) {
    URL_COMPONENTSW uc = { sizeof(uc) };
    wchar_t host[256], path[4096];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 4096;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    HINTERNET hSes = WinHttpOpen(L"ClearMic/2.1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSes) return false;
    WinHttpSetTimeouts(hSes, 5000, 10000, 10000, 30000);
    DWORD protos = 0x00000800 | 0x00002000; // TLS 1.2 | TLS 1.3
    if (!WinHttpSetOption(hSes, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos))) {
        protos = 0x00000800; // TLS 1.2
        WinHttpSetOption(hSes, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
    }
    bool ok = false;
    HINTERNET hCon = WinHttpConnect(hSes, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    if (hCon) {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hReq = WinHttpOpenRequest(hCon, L"GET",
            std::wstring(path, uc.dwUrlPathLength).c_str(),
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (hReq) {
            if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hReq, nullptr)) {
                DWORD status = 0, sl = sizeof(status);
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &sl, WINHTTP_NO_HEADER_INDEX);
                if (status == 200 && contentType) {
                    wchar_t ctb[128]; DWORD ctl = sizeof(ctb);
                    if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
                                            ctb, &ctl, WINHTTP_NO_HEADER_INDEX))
                        *contentType = ctb;
                }
                if (status == 200) {
                    HANDLE f = INVALID_HANDLE_VALUE;
                    if (toFile) {
                        f = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                        if (f == INVALID_HANDLE_VALUE) { WinHttpCloseHandle(hReq); WinHttpCloseHandle(hCon); WinHttpCloseHandle(hSes); return false; }
                    }
                    ok = true;
                    BYTE buf[65536];
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                        DWORD read = 0;
                        DWORD chunk = avail < sizeof(buf) ? avail : sizeof(buf);
                        if (!WinHttpReadData(hReq, buf, chunk, &read) || read == 0) { ok = false; break; }
                        if (toFile) {
                            DWORD wr = 0;
                            if (!WriteFile(f, buf, read, &wr, nullptr) || wr != read) { ok = false; break; }
                        } else {
                            body.append((char*)buf, read);
                            if (body.size() > 65536) { ok = false; break; }
                        }
                    }
                    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
                    if (!ok && toFile) DeleteFileW(dest.c_str());
                }
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hCon);
    }
    WinHttpCloseHandle(hSes);
    return ok;
}

static bool JsonGetStr(const std::string& json, const char* key, std::string& out) {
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

static bool ParseVer(const std::wstring& s, int v[3]) {
    return swscanf_s(s.c_str(), L"%d.%d.%d", &v[0], &v[1], &v[2]) == 3;
}

static bool IsNewer(const std::wstring& remote, const std::wstring& local) {
    int r[3] = {0, 0, 0}, l[3] = {0, 0, 0};
    if (!ParseVer(remote, r) || !ParseVer(local, l)) return false;
    for (int i = 0; i < 3; i++) {
        if (r[i] != l[i]) return r[i] > l[i];
    }
    return false;
}

static std::string Sha256FileHex(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return "";
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string hex;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        BYTE buf[65536];
        DWORD read = 0;
        bool ok = true;
        while (ReadFile(f, buf, sizeof(buf), &read, nullptr) && read > 0) {
            if (BCryptHashData(hash, buf, read, 0) != 0) { ok = false; break; }
        }
        if (ok) {
            BYTE digest[32];
            if (BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
                const char* hd = "0123456789abcdef";
                for (int i = 0; i < 32; i++) { hex += hd[digest[i] >> 4]; hex += hd[digest[i] & 15]; }
            }
        }
    }
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    return hex;
}

static std::wstring WideFromUtf8(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::string ReadSmallFile(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return "";
    char buf[65536];
    DWORD read = 0;
    std::string s;
    if (ReadFile(f, buf, sizeof(buf), &read, nullptr)) s.assign(buf, read);
    CloseHandle(f);
    return s;
}

static std::string ExtractDriveUuid(const std::string& html) {
    size_t p = html.find("name=\"uuid\"");
    if (p == std::string::npos) return "";
    p = html.find("value=\"", p);
    if (p == std::string::npos) return "";
    p += 7;
    size_t e = html.find('"', p);
    if (e == std::string::npos) return "";
    return html.substr(p, e - p);
}

static bool HttpDownload(const std::wstring& url, const std::wstring& dest, bool toFile, std::string& body) {
    std::wstring ct;
    if (!HttpDownloadRaw(url, dest, toFile, body, &ct)) return false;
    if (!toFile || ct.find(L"text/html") == std::wstring::npos) return true;
    std::string uuid = ExtractDriveUuid(ReadSmallFile(dest));
    if (uuid.empty()) return false;
    std::wstring url2 = url + (url.find(L'?') == std::wstring::npos ? L"?" : L"&") +
                        L"confirm=t&uuid=" + WideFromUtf8(uuid);
    return HttpDownloadRaw(url2, dest, toFile, body, nullptr);
}

static volatile bool g_updateBusy = false;

static DWORD WINAPI UpdateThread(LPVOID param) {
    bool manual = (param != nullptr);
    auto finish = []() {
        if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_DONE, 0, 0);
    };
    std::wstring url = kManifestUrl;
    wchar_t envUrl[1024];
    if (GetEnvironmentVariableW(L"CLEARMIC_UPDATE_URL", envUrl, 1024) > 0) url = envUrl;
    std::string body;
    std::wstring unused;
    if (!HttpDownload(url, unused, false, body)) {
        if (manual) PostStatus(L"Couldn't check for updates \u2014 check your connection.");
        finish();
        return 0;
    }
    std::string ver, dl, sha;
    if (!JsonGetStr(body, "version", ver) || !JsonGetStr(body, "url", dl) || !JsonGetStr(body, "sha256", sha)) {
        if (manual) PostStatus(L"Couldn't check for updates \u2014 check your connection.");
        finish();
        return 0;
    }
    std::wstring wver = WideFromUtf8(ver);
    if (!IsNewer(wver, kVersion)) {
        if (manual) PostStatus(L"You're up to date \u2014 ClearMic v" + std::wstring(kVersion) + L".");
        finish();
        return 0;
    }
    PostStatus(L"Updating to v" + wver + L" \u2014 downloading...");
    std::wstring dest = ExeDir() + L"ClearMic-Update.exe";
    std::string dummy;
    if (!HttpDownload(WideFromUtf8(dl), dest, true, dummy)) {
        PostStatus(manual ? L"The update couldn't be downloaded \u2014 try again." : L"");
        finish();
        return 0;
    }
    if (Sha256FileHex(dest) != sha) {
        DeleteFileW(dest.c_str());
        PostStatus(manual ? L"The update couldn't be verified \u2014 try again." : L"");
        finish();
        return 0;
    }
    for (int i = 0; i < 180 && g_installing; i++) Sleep(500);
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring params = L"--apply-update \"" + std::wstring(self) + L"\" " +
                          std::to_wstring(GetCurrentProcessId());
    if ((int)(INT_PTR)ShellExecuteW(nullptr, L"open", dest.c_str(), params.c_str(), nullptr, SW_HIDE) > 32) {
        PostMessageW(g_hwnd, WM_UPDATE_APPLY, 0, 0);
    } else {
        DeleteFileW(dest.c_str());
        PostStatus(manual ? L"The update couldn't be started." : L"");
        finish();
    }
    return 0;
}

static bool StartUpdateCheck(bool manual = false) {
    if (g_updateBusy) return false;
    g_updateBusy = true;
    DeleteFileW((ExeDir() + L"ClearMic-Update.exe").c_str());
    CreateThread(nullptr, 0, UpdateThread, (LPVOID)(manual ? (INT_PTR)1 : (INT_PTR)0), 0, nullptr);
    return true;
}

// Executed inside the freshly downloaded full exe (--apply-update <target> <pid>):
// waits for the old process to exit, overwrites target, extracts any new v2.1.0
// payload files alongside target, and relaunches target.
static bool ApplyUpdateMain(int argc, wchar_t** argv) {
    if (argc < 4) return true;
    std::wstring target = argv[2];
    DWORD pid = (DWORD)_wtoi(argv[3]);
    bool elevated = (argc >= 5 && wcscmp(argv[4], L"--elevated") == 0);
    if (pid) {
        HANDLE hp = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (hp) { WaitForSingleObject(hp, 20000); CloseHandle(hp); }
    }
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    bool copied = false;
    if (_wcsicmp(self, target.c_str()) != 0) {
        for (int i = 0; i < 30 && !copied; i++) {
            copied = CopyFileW(self, target.c_str(), FALSE) != 0;
            if (!copied) Sleep(500);
        }
    } else copied = true;
    if (!copied && !elevated && !IsUserAnAdmin()) {
        std::wstring params = L"--apply-update \"" + target + L"\" " +
                              std::to_wstring(pid) + L" --elevated";
        SHELLEXECUTEINFOW sei = { sizeof(sei) };
        sei.lpVerb = L"runas";
        sei.lpFile = self;
        sei.lpParameters = params.c_str();
        sei.nShow = SW_HIDE;
        if (ShellExecuteExW(&sei)) return true;
    }
    // Extract embedded payload next to target right now so when an older v2.0.0
    // install updates to v2.1.0, the relaunched app opens straight into the main UI
    // with gtcrn_simple.onnx + sherpa-onnx-c-api.dll + onnxruntime.dll ready!
    if (copied && PayloadEmbedded()) {
        size_t sl = target.find_last_of(L"\\/");
        if (sl != std::wstring::npos) {
            std::wstring dir = target.substr(0, sl);
            g_logPath = dir + L"\\setup-log.txt";
            LogLine(L"ClearMic v" + std::wstring(kVersion) + L" apply-update payload sync in " + dir);
            for (auto& p : kPayload) {
                std::wstring dest = dir + L"\\" + p.rel;
                std::wstring parent = dest.substr(0, dest.find_last_of(L"\\/"));
                SHCreateDirectoryExW(nullptr, parent.c_str(), nullptr);
                ExtractOne(p, dest);
            }
        }
    }
    ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return true;
}

// ---------------- Custom GDI rendering ----------------
static void FillRound(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

static void DrawTextIn(HDC dc, const std::wstring& s, RECT r, HFONT font, COLORREF color, UINT fmt) {
    HGDIOBJ of = SelectObject(dc, font);
    SetTextColor(dc, color);
    DrawTextW(dc, s.c_str(), -1, &r, fmt);
    SelectObject(dc, of);
}

static int KnobX() { return kTrackX0 + (kTrackX1 - kTrackX0) * g_pct / 100; }

static void DrawAll(HDC dc, const RECT& client) {
    HBRUSH bg = CreateSolidBrush(C_PAGE);
    FillRect(dc, &client, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    FillRound(dc, kCard, 16, C_CARD, C_BORDER);

    SetTextCharacterExtra(dc, 1);
    RECT tr = {56, 34, 560, 68};
    DrawTextIn(dc, L"CLEARMIC AI NOISE CANCELLATION", tr, g_fontTitle, C_TITLE, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    SetTextCharacterExtra(dc, 0);

    if (g_installMode) {
        FillRound(dc, kInstallBtn, 12, g_installing ? C_DIM : C_ORANGE, g_installing ? C_DIM : C_ORANGE);
        RECT br = kInstallBtn;
        DrawTextIn(dc, g_installing ? L"Installing..." : L"Install", br, g_fontBtn, C_WHITE,
                   DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        RECT sr = {56, 178, 624, 202};
        DrawTextIn(dc, L"One-time setup \u2014 ClearMic extracts its AI audio engine into this folder.", sr, g_fontSub, C_LABEL,
                   DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    } else {
        // Top noise-cancellation toggle
        FillRound(dc, kToggle, 14, g_on ? C_ORANGE : C_PILL_OFF, g_on ? C_ORANGE : C_PILL_OFF);
        int kd = 21, ky = kToggle.top + 3;
        int kx = g_on ? (kToggle.right - 3 - kd) : (kToggle.left + 3);
        HBRUSH kb = CreateSolidBrush(g_on ? C_WHITE : C_KNOB_OFF);
        HPEN kp = CreatePen(PS_SOLID, 1, g_on ? C_WHITE : C_KNOB_OFF);
        HGDIOBJ ob = SelectObject(dc, kb);
        HGDIOBJ op = SelectObject(dc, kp);
        Ellipse(dc, kx, ky, kx + kd, ky + kd);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(kb);
        DeleteObject(kp);

        RECT subTop = {56, 76, 624, 98};
        DrawTextIn(dc, callui::route(g_on, g_engine.IsWarmed(), g_pct),
                   subTop, g_fontSub, C_LABEL, DT_SINGLELINE | DT_VCENTER | DT_LEFT);

        // Strength slider track + fill + knob
        RECT track = {kTrackX0, kTrackY - 3, kTrackX1, kTrackY + 4};
        FillRound(dc, track, 3, g_on ? C_TRACK : RGB(34, 35, 41), g_on ? C_TRACK : RGB(34, 35, 41));
        if (g_on && g_pct > 0) {
            int save = SaveDC(dc);
            IntersectClipRect(dc, kTrackX0, kTrackY - 4, KnobX() + 1, kTrackY + 5);
            FillRound(dc, track, 3, C_FILL, C_FILL);
            RestoreDC(dc, save);
        }
        int kx2 = KnobX();
        HBRUSH nb = CreateSolidBrush(g_on ? C_KNOB : C_DIM);
        HPEN np = CreatePen(PS_SOLID, 1, g_on ? RGB(198, 198, 204) : C_DIM);
        ob = SelectObject(dc, nb);
        op = SelectObject(dc, np);
        Ellipse(dc, kx2 - 11, kTrackY - 11, kx2 + 12, kTrackY + 12);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(nb);
        DeleteObject(np);

        RECT lo = {kTrackX0, 166, 200, 188};
        DrawTextIn(dc, L"Raw", lo, g_fontLabel, C_LABEL, DT_SINGLELINE | DT_LEFT);
        RECT hi = {480, 166, kTrackX1, 188};
        DrawTextIn(dc, L"Max", hi, g_fontLabel, C_LABEL, DT_SINGLELINE | DT_RIGHT);

        RECT cableHint = {56, 191, 624, 216};
        DrawTextIn(dc, callui::advice(g_cable), cableHint, g_fontSub, C_LABEL,
                   DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);

        // Divider 1
        RECT dv = {56, 222, 624, 223};
        HBRUSH dvb = CreateSolidBrush(C_BORDER);
        FillRect(dc, &dv, dvb);
        DeleteObject(dvb);

        // Hear Yourself
        SetTextCharacterExtra(dc, 1);
        RECT mt = {56, 234, 560, 266};
        DrawTextIn(dc, L"HEAR YOURSELF", mt, g_fontTitle, C_TITLE, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        SetTextCharacterExtra(dc, 0);
        FillRound(dc, kMonToggle, 14, g_monitor ? C_ORANGE : C_PILL_OFF, g_monitor ? C_ORANGE : C_PILL_OFF);
        int mkd = 21, mky = kMonToggle.top + 3;
        int mkx = g_monitor ? (kMonToggle.right - 3 - mkd) : (kMonToggle.left + 3);
        HBRUSH mkb = CreateSolidBrush(g_monitor ? C_WHITE : C_KNOB_OFF);
        HPEN mkp = CreatePen(PS_SOLID, 1, g_monitor ? C_WHITE : C_KNOB_OFF);
        HGDIOBJ mob = SelectObject(dc, mkb);
        HGDIOBJ mop = SelectObject(dc, mkp);
        Ellipse(dc, mkx, mky, mkx + mkd, mky + mkd);
        SelectObject(dc, mob);
        SelectObject(dc, mop);
        DeleteObject(mkb);
        DeleteObject(mkp);
        RECT mh = {56, 276, 624, 298};
        DrawTextIn(dc, L"Hear your own voice in your headphones, as others hear it.", mh, g_fontSub, C_LABEL,
                   DT_SINGLELINE | DT_VCENTER | DT_LEFT);

        RECT orow = {56, 304, 592, 328};
        std::wstring outTxt = L"Output: " + (g_monName.empty() ? std::wstring(L"System default") : g_monName);
        DrawTextIn(dc, outTxt, orow, g_fontSub, C_TITLE,
                   DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
        POINT otri[3] = { {605, 311}, {619, 311}, {612, 320} };
        HBRUSH otb = CreateSolidBrush(C_LABEL);
        HPEN otp = CreatePen(PS_SOLID, 1, C_LABEL);
        HGDIOBJ otob = SelectObject(dc, otb);
        HGDIOBJ otop = SelectObject(dc, otp);
        Polygon(dc, otri, 3);
        SelectObject(dc, otob);
        SelectObject(dc, otop);
        DeleteObject(otb);
        DeleteObject(otp);

        // Divider 2
        RECT dv2 = {56, 344, 624, 345};
        HBRUSH dvb2 = CreateSolidBrush(C_BORDER);
        FillRect(dc, &dv2, dvb2);
        DeleteObject(dvb2);

        // Microphone
        SetTextCharacterExtra(dc, 1);
        RECT pt3 = {56, 356, 560, 386};
        DrawTextIn(dc, L"MICROPHONE", pt3, g_fontTitle, C_TITLE, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        SetTextCharacterExtra(dc, 0);
        RECT level = {204, 356, 624, 386};
        DrawTextIn(dc, g_levelHint, level, g_fontSub, C_TITLE, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
        RECT nmr = {56, 388, 592, 412};
        DrawTextIn(dc, g_micName.empty() ? L"Detecting microphone..." : g_micName, nmr, g_fontSub, C_TITLE,
                   DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
        POINT tri[3] = { {605, 395}, {619, 395}, {612, 404} };
        HBRUSH tb = CreateSolidBrush(C_LABEL);
        HPEN tp = CreatePen(PS_SOLID, 1, C_LABEL);
        HGDIOBJ tob = SelectObject(dc, tb);
        HGDIOBJ top = SelectObject(dc, tp);
        Polygon(dc, tri, 3);
        SelectObject(dc, tob);
        SelectObject(dc, top);
        DeleteObject(tb);
        DeleteObject(tp);

        FillRound(dc, kMeter, 4, RGB(34, 35, 41), RGB(34, 35, 41));
        float lv = (g_levels.db + 60) / 60.f;
        if (lv > 0.01f) {
            int w = (int)((kMeter.right - kMeter.left) * lv);
            if (w < 6) w = 6;
            RECT fr = {kMeter.left, kMeter.top, kMeter.left + w, kMeter.bottom};
            COLORREF fc = g_levels.db >= -1 ? RGB(239, 68, 68) : C_ORANGE;
            FillRound(dc, fr, 4, fc, fc);
        }
    }

    if (!g_err.empty()) {
        RECT er = {56, 440, 460, 462};
        DrawTextIn(dc, g_err, er, g_fontErr, C_ERR, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    } else if (!g_status.empty()) {
        RECT er = {56, 440, 460, 462};
        DrawTextIn(dc, g_status, er, g_fontErr, C_LABEL, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    }
    DrawTextIn(dc, L"Check for updates", kUpdBtn, g_fontSub, C_TITLE, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
}

static void Refresh(HWND hwnd) { InvalidateRect(hwnd, nullptr, FALSE); }

static DWORD WINAPI InstallThread(LPVOID param) {
    HWND hwnd = (HWND)param;
    std::wstring err;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = DoInstall(err);
    CoUninitialize();
    if (ok && g_installDelegated) {
        PostMessageW(hwnd, WM_UPDATE_APPLY, 0, 0);
        return 0;
    }
    if (!ok) g_err = err;
    PostMessageW(hwnd, WM_INSTALL_DONE, ok ? 1 : 0, 0);
    return 0;
}

static void StartInstall(HWND hwnd) {
    if (g_installing) return;
    // Portable install into InstallDir() (G:\ClearMic) does not touch HKLM or
    // Windows drivers, so only elevate via UAC if the folder itself requires it.
    if (!CanWriteInstallDir(InstallDir()) && !IsUserAnAdmin()) {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        SHELLEXECUTEINFOW sei = { sizeof(sei) };
        sei.lpVerb = L"runas";
        sei.lpFile = self;
        sei.lpParameters = L"--install";
        sei.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&sei)) {
            PostQuitMessage(0);
        } else {
            g_err = L"Setup needs permission to write to the ClearMic folder.";
            Refresh(hwnd);
        }
        return;
    }
    g_installing = true;
    g_err.clear();
    Refresh(hwnd);
    CreateThread(nullptr, 0, InstallThread, hwnd, 0, nullptr);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_fontTitle = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        g_fontLabel = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        g_fontSub   = g_fontLabel;
        g_fontBtn   = CreateFontW(-15, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        g_fontErr   = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

        if (g_autoInstall) {
            g_installMode = true;
            StartUpdateCheck();
            StartInstall(hwnd);
        } else if (PayloadOnDisk(ExeDir())) {
            g_installMode = false;
            int pct = 100;
            if (PrefReadInt(L"NoisePct", pct)) {
                g_pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
            }
            bool mon = false;
            if (PrefReadBool(L"MonitorOn", mon)) g_monitor = mon;
            ResolveMonTarget();
            ResolveMicTarget();
            g_meterThread = CreateThread(nullptr, 0, MeterThread, nullptr, 0, nullptr);

            bool wantOn = false;
            if (!PrefReadBool(L"NoiseOn", wantOn)) {
                // Seamless upgrade from v2.0.0: migrate prior DfOn preference.
                PrefReadBool(L"DfOn", wantOn);
            }
            if (wantOn) {
                NoiseEnable();
            } else if (g_monitor) {
                StartPump(false);
            }
            SetTimer(hwnd, 1, 50, nullptr);
            StartUpdateCheck();
        } else {
            g_installMode = true;
            StartUpdateCheck();
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        DrawAll(mem, rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (PtInRect(&kUpdBtn, pt)) {
            if (StartUpdateCheck(true)) {
                g_err.clear();
                g_status = L"Checking for updates...";
                Refresh(hwnd);
            }
            return 0;
        }
        if (g_installMode) {
            if (PtInRect(&kInstallBtn, pt)) StartInstall(hwnd);
            return 0;
        }
        if (PtInRect(&kToggle, pt)) {
            g_err.clear();
            if (!g_on) NoiseEnable();
            else NoiseDisable(true);
            Refresh(hwnd);
            return 0;
        }
        if (PtInRect(&kMonToggle, pt)) {
            bool target = !g_monitor;
            g_monitor = target;
            PrefWriteBool(L"MonitorOn", target);
            g_err.clear();
            if (target) {
                if (g_on && !g_tapFailed) g_engine.SetTapEnabled(true);
                else StartPump(g_on && g_tapFailed);
            } else {
                if (g_on) g_engine.SetTapEnabled(false);
                StopPump();
            }
            Refresh(hwnd);
            return 0;
        }
        if (PtInRect(&kMonRow, pt)) {
            ShowOutputMenu(hwnd);
            return 0;
        }
        if (PtInRect(&kMicRow, pt)) {
            ShowMicMenu(hwnd);
            return 0;
        }
        if (g_on && pt.y >= kTrackY - 24 && pt.y <= kTrackY + 24 &&
            pt.x >= kTrackX0 - 12 && pt.x <= kTrackX1 + 12) {
            g_dragging = true;
            SetCapture(hwnd);
            int pct = (pt.x - kTrackX0) * 100 / (kTrackX1 - kTrackX0);
            g_pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
            g_engine.SetStrength(g_pct / 100.0f);
            Refresh(hwnd);
        }
        return 0;
    }

    case WM_MOUSEMOVE:
        if (g_dragging) {
            int x = (short)LOWORD(lp);
            int pct = (x - kTrackX0) * 100 / (kTrackX1 - kTrackX0);
            g_pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
            if (g_on) g_engine.SetStrength(g_pct / 100.0f);
            Refresh(hwnd);
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_dragging) {
            g_dragging = false;
            ReleaseCapture();
            PrefWriteInt(L"NoisePct", g_pct);
            g_err.clear();
            if (g_on) g_engine.SetStrength(g_pct / 100.0f);
            Refresh(hwnd);
        }
        return 0;

    case WM_UPDATE_STATUS: {
        std::wstring* p = (std::wstring*)lp;
        if (p) { g_status = *p; delete p; }
        Refresh(hwnd);
        return 0;
    }

    case WM_UPDATE_DONE:
        g_updateBusy = false;
        Refresh(hwnd);
        return 0;

    case WM_PUMP_FAIL:
        if (g_pumpThread) { CloseHandle(g_pumpThread); g_pumpThread = nullptr; }
        g_monitor = false;
        PrefWriteBool(L"MonitorOn", false);
        g_err = L"Could not start monitoring on that output device.";
        Refresh(hwnd);
        return 0;

    case WM_ENG_FAIL: {
        std::wstring* m = (std::wstring*)lp;
        std::wstring msg = m ? *m : L"Noise cancellation stopped unexpectedly.";
        delete m;
        if (g_on) NoiseDisable(false);
        g_on = false;
        PrefWriteBool(L"NoiseOn", false);
        PrefWriteBool(L"DfOn", false);
        if (g_monitor) { StopPump(); StartPump(false); }
        g_err = msg;
        Refresh(hwnd);
        return 0;
    }

    case WM_ENG_TAP_FAIL:
        g_tapFailed = true;
        if (g_monitor) { StopPump(); StartPump(true); }
        if (g_on) PostStatus(g_engine.StatusSummary(true));
        EngineLog(L"UI: direct headphone tap failed, using CABLE Output monitor fallback");
        Refresh(hwnd);
        return 0;

    case WM_ENG_WARMED:
        if (g_on) PostStatus(g_engine.StatusSummary(g_tapFailed));
        Refresh(hwnd);
        return 0;

    case WM_UPDATE_APPLY:
        DestroyWindow(hwnd);
        return 0;

    case WM_INSTALL_DONE:
        g_installing = false;
        if (wp == 1) {
            std::wstring target = InstallDir() + L"\\ClearMic.exe";
            ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            PostQuitMessage(0);
        } else {
            if (g_err.empty()) g_err = L"Setup did not finish. Try again.";
            Refresh(hwnd);
        }
        return 0;

    case WM_MIC_NAME: {
        std::wstring* n = (std::wstring*)lp;
        if (n) { g_micName = *n; delete n; }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_TIMER: {
        const auto now = GetTickCount64();
        static ULONGLONG nextCheck = 0;
        if (!g_installMode && now >= nextCheck) {
            g_cable = CheckCable();
            nextCheck = now + 3000;
            RECT setup = {56, 76, 624, 216};
            InvalidateRect(hwnd, &setup, FALSE);
        }
        float t = g_meterPeak.exchange(0.f);
        float d = g_meterDisp * 0.72f;
        g_meterDisp = t > d ? t : d;
        if (g_meterReady && !g_meterRebind) {
            g_levels.sample(g_meterDisp, now);
            g_levelHint = g_levels.hint(now);
            if (g_levelHint.empty()) g_levelHint = g_levels.db <= -60 ? L"Below -60 dBFS" :
                std::to_wstring(g_levels.db) + L" dBFS";
        } else {
            g_meterDisp = 0.f;
            g_levels = {};
            g_levelHint = L"Meter unavailable - check mic access";
        }
        RECT meterArea = {56, 356, 624, 432};
        InvalidateRect(hwnd, &meterArea, FALSE);
        return 0;
    }

    case WM_DESTROY:
        g_meterStop = true;
        if (g_on) NoiseDisable(false);
        StopPump();
        if (g_pumpStopEv) { CloseHandle(g_pumpStopEv); g_pumpStopEv = nullptr; }
        if (g_meterThread) {
            WaitForSingleObject(g_meterThread, 3000);
            CloseHandle(g_meterThread);
            g_meterThread = nullptr;
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR cmdLine, int nShow) {
    if (cmdLine && wcsstr(cmdLine, L"--apply-update")) {
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        bool handled = argv && ApplyUpdateMain(argc, argv);
        if (argv) LocalFree(argv);
        if (handled) return 0;
    }
    if (cmdLine && wcsstr(cmdLine, L"--install")) g_autoInstall = true;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"ClearMicWnd";
    wc.hbrBackground = CreateSolidBrush(C_PAGE);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    RegisterClassW(&wc);

    RECT wr = {0, 0, 680, 484};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&wr, style, FALSE);
    g_hwnd = CreateWindowExW(0, L"ClearMicWnd", L"ClearMic", style,
        CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top,
        nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;
    ShowWindow(g_hwnd, nShow);
    UpdateWindow(g_hwnd);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    CoUninitialize();
    return 0;
}
