# ClearMic v2.1.0 — Antigravity project brief for Carbon (Gemini 4 Carbon, HIGH)

Paste this brief into the Antigravity project, together with the attached
source files. Carbon is the planner/designer. Muse (on the build VM) is the
builder: it applies Carbon's patch, builds with MinGW, runs the Wine gate,
the old→new update chain, and an adversarial review, then publishes.
Carbon does NOT build, run, or publish anything itself — it works from the
uploaded files only. There is NO git repo for this project; Carbon's output
is a design + concrete code changes (unified diffs, or full replacement file
contents per file) that Muse applies on the VM.

## 1. What ClearMic is

ClearMic is a small native Windows C++ app (MinGW-w64, Win32/WASAPI, one
self-contained exe, window IS the app: toggle + level slider). It captures a
physical USB microphone live, suppresses noise in real time, and renders the
cleaned audio to a virtual microphone (VB-Cable) so other apps (Discord,
Zoom, OBS) can use it as their mic. It self-installs on first run (extracts
its payload, copies itself to its install folder, creates a Desktop
shortcut). The updater fetches a version manifest from Google Drive and
downloads the new full exe from a bridge link.

- Target machine (the user's PC): Intel i5-3570, 12 GB RAM, Windows 10.
  **The i5-3570 has NO AVX2 and NO FMA.** No AVX2/FMA-dependent code,
  libraries, or runtimes anywhere. ONNX Runtime runs on it via the
  SSE4.1/AVX path only.
- Microphone: Xtrike Me USB microphone. No SteelSeries hardware, no Sonar
  hardware. Sonar is dead on this PC — its settings do nothing.
- Program path on his PC: `G:\ClearMic\ClearMic.exe`. **Never write to C:**
  on his PC (program files, downloads, logs all live on G:; only registry
  settings and Windows' own driver store may touch C:).
- Current live version: **v2.0.0**, published Nov 17, 2026. Its update
  bridge link **expires Nov 19, 2026 ~15:41 Cairo time** — v2.1.0 must be
  published before then or the updater goes dead (the Drive fallback copy
  is flagged by Google's scanner and un-downloadable).

## 2. v2.0.0 spec (what exists now — do not regress)

- **DF-only engine** (`controller/engine2.h`, `controller/engine2.cpp`):
  DeepFilterNet ONNX model (`denoiser_model.onnx`, 17 MB), loaded through
  ONNX Runtime `onnxruntime.dll` via `LoadLibrary` + `GetProcAddress`
  (`OrtGetApiBase`) — see `engine2.cpp` ~line 210. No static ORT link.
- **Three decoupled threads**: capture → ring → DF worker → rings →
  render (CABLE Input) + headphone tap. Audio threads only copy/resample;
  the model runs on its own worker, so a slow inference frame can never
  starve an audio buffer (this was the 1.9.x stutter root cause).
- **Adaptive jitter buffer**: target depth ~2 frames, drop oldest over 4,
  repeat last frame when dry (clock-drift compensation, logged).
- **CABLE Input volume/mute watchdog** every 1 s while running.
- **Warm-up raw passthrough**: the model outputs exactly zero for the
  first ~2.0 s, so during warm-up the RAW mic is passed through — never
  silence.
- **Strength = smoothed one-pole crossfade raw↔denoised** behind the top
  Off/Max slider. (`atten_lim_db` is inert in this graph — proven.)
- **Devices re-acquired by name** on change (`IMMNotificationClient`).
  **No system-default switching at all** — apps capture CABLE Output
  directly. The engine renders to the output endpoint BY NAME, so a future
  cable swap is a config change, not a rebuild.
- **48 kHz native capture** + 16-tap Blackman polyphase FIR resampler
  fallback. MMCSS Pro Audio, event-driven WASAPI, ORT timing logged to
  `df-log.txt`.
- **Self-tests** in `controller/clearmic_test.cpp` (904 lines). **Wine gate**
  script `gate200.sh` (setup screen → Install → main UI → DF toggle with
  no cable → exact red error → clean close; screenshots; installed exe
  hash verified). **Build** script `build-200.sh` (MinGW g++, `-O2 -s
  -mwindows -municode -static`, default gnu++ dialect — **never add a
  `-std=` flag**: MinGW GCC 13 in strict `-std=c++17` cannot parse
  `_stdcall` in the ORT header; all previous build scripts use the default
  dialect. Never pipe compiler output through head/tail — it truncates the
  71 MB resource mid-write via SIGPIPE; redirect to a log file.)
- **Payload**: embedded as `RCDATA` resources (`controller/clearmic.rc`)
  and listed in `controller/payload_table.inc`. Full exe is ~71 MB
  (payload embedded); slim exe is ~482 KB (no payload; a slim build with
  no payload on disk downloads the full build once and hands install over
  to it — see `kFullExeUrl` in `clearmic.cpp`).
- **What v2.0.0 did NOT do**: Sonar removal (the installer still ships the
  Sonar payload and the top toggle still writes Sonar settings). Cable
  latency to apps is still ~156 ms on the 2014 VB-Cable driver. The engine
  is still DeepFilterNet (40 ms real algorithmic latency: 20 ms window +
  10 ms hop + 20 ms look-ahead — the "~10 ms" figure is only the hop).

## 3. Task: finish v2.1.0 (three work items, in priority order)

### Item 1 — Sonar removal (MUST ship in v2.1.0)

Remove the dead SteelSeries Sonar path completely and cleanly:

- `controller/clearmic.cpp`:
  - COM engine block (~lines 60–226): `Sonar.APOAPI.dll` CLSID/DISPIDs,
    `ComLoad` / `ComInvoke` / `ComRead` / `ComWriteBool|Float|String` /
    `ComReadBool|String`, settings 185/186 (noise-cancel state/mix) and
    269/270/273/274 (capture redirection). Delete all of it.
  - Registry engine (~lines 264–394): `kStoreBase`
    (`HKLM\Software\SteelSeries ApS\Sonar.APO\...`), `RegResolveStore`,
    `RegRead` / `RegWriteState|Level|Monitor*`, `RegTouchModified`.
    Delete all of it.
  - Engine dispatch (~lines 395–571): `enum Engine { ENG_NONE, ENG_COM,
    ENG_REG }`, `EngRead` / `EngWriteState|Level|Monitor*`,
    `EngDisableNativeMonitor`, `SelectEngine`, `StoreExists`. Delete;
    replace the startup gate with a payload/DF-engine check.
  - `CreateStoreSkeleton` (~lines 739–755): delete.
  - `DoInstall` driver steps (~lines 800–825): `pnputil` VAD/APO driver
    installs, `/add-device`, `Sonar.AgsSetup.exe`, and the store-key
    check. Delete. After removal, install = extract payload + copy self
    into the install dir + Desktop shortcut. No pnputil, no AgsSetup, no
    `HKLM\SteelSeries ApS` keys.
  - Hear Yourself pump Sonar capture (~lines 994–1460):
    `FindSonarCapture`, the Sonar stream engine
    (`Sonar.AudioStreamProcessing.Interop.dll`), `SonarSinkId`. The pump
    must capture the DF engine's output / the physical mic instead — the
    v2.0.0 engine already renders to CABLE Input and the headphone tap;
    rewire monitoring onto that, never onto a Sonar endpoint.
  - Startup (~line 2146): `SelectEngine()` gates the whole main UI — if
    no Sonar engine, the app falls into install mode. Replace with a
    payload-present / engine-ready check.
  - Top toggle handler (~line 2196): still calls `EngWriteState(target)`
    and `EngWriteLevel(...)` — the toggle STILL writes Sonar settings.
    Rewire it to drive the DF engine only (`g_on` + `g_dfEngine`
    strength). Same for the slider `LBUTTONUP` (~line 2260), which still
    calls `EngWriteLevel` — it must become DF-strength-only.
  - Stale comments mentioning Sonar (meter comment, `ExtractOne` lock
    comment ~line 650 about `Sonar.APOAPI.dll` locking the file): update
    or delete.
- `controller/clearmic.rc`: remove RCDATA 200–202, 204–217 (all Sonar
  DLLs, drivers, AgsSetup, DirectML/DnnProcessor/APO files). Keep 203
  (`denoiser_model.onnx`) and 218 (`onnxruntime.dll`) — unless Item 3
  replaces the model, in which case Carbon specifies the new entries.
- `controller/payload_table.inc`: remove the Sonar entries; keep (or
  replace per Item 3) the model + ORT entries. Sizes in the table must
  match the real files byte-exactly — the installer verifies by size.
- `controller/clearmic_test.cpp`: it mirrors the Sonar COM engine and
  payload table (its own copy) — apply the same removal so self-tests
  keep passing.
- On-disk payload (`controller/payload_full/`, 68 MB): Sonar files are
  deleted from disk by Muse AFTER the new resource object is proven —
  Carbon does not need to do this, only to list exactly which files go.
- Out of scope for v2.1.0: uninstalling the Sonar drivers/APO already
  installed on his PC. The new version must NOT break if they are present
  and must NOT require them. Driver cleanup is a later, separate decision.

### Item 2 — VB-Cable latency fix (MUST ship in v2.1.0)

The ~156 ms is mostly the cable, and it is configurable (full analysis in
the round-2 research report, attached):

- VB-Cable's default Max Latency is 7,168 samples = 149 ms @ 48 kHz.
  Its manual states Max Latency = 3 × Max Buffer Size, changeable on the
  fly in `VBCABLE_ControlPanel`. If ClearMic renders in ≤512-sample
  buffers and the consuming app reads in ≤512-sample buffers, 1,536
  samples (32 ms @ 48 kHz) is legitimate per the manual; if both sides
  use 128-sample buffers, 384 samples (8 ms). That one change removes
  ~120 ms — more than any model swap.
- Code changes Carbon must design:
  - Use `IAudioClient3` small periods on BOTH WASAPI sides (capture from
    the USB mic, render to CABLE Input): shared-mode default engine
    period is 10 ms; `InitializeSharedAudioStream` can request down to
    128 samples (2.67 ms @ 48 kHz) when the driver supports it.
  - Render in small buffers matching the cable setting (≤512 samples;
    128 if stable). Keep the 3-thread architecture and the jitter buffer;
    retune its depths for the smaller frames and say exactly how.
  - Log the actual periods/buffer sizes to `df-log.txt` and show the
    cable latency state in the UI status line, so the user can verify the
    fix on his PC.
- User-side step (Carbon must spell it out exactly — this runs on HIS PC,
  not in code): open `VBCABLE_ControlPanel`, read the b128/b256/b512/b1024
  statistics while the real app (Discord etc.) is running, set Latency =
  3 × the largest buffer actually used, and how to recognise too-small
  (red counter, dropouts/silence) vs correct. Note the honest limit: the
  consuming app's own capture buffer is outside ClearMic's control — if
  it uses 2,048-sample buffers, the cable floor is 6,144 samples (128 ms)
  and no code change helps; say how to detect that case.
- Do NOT change the render target: the engine renders to the output
  endpoint BY NAME. The open Path B decision (in-place upgrade to
  VB-Cable Pack45, free, same endpoint names — vs adding A+B as a second
  cable, donation-unlocked) is still the user's; the rebuild must work
  with either.
- Realistic end-to-end floor after this fix is ~15–35 ms, not zero. Never
  claim zero.

### Item 3 — New denoise engine: GTCRN via sherpa-onnx first (ship if it passes the gates; otherwise ship Items 1+2 as v2.1.0 and report engine status honestly)

- **First candidate: GTCRN via sherpa-onnx** (full analysis in the
  round-1 research report, attached). 48K params, 523 KB ONNX
  (`gtcrn_simple.onnx`, from
  `github.com/k2-fsa/sherpa-onnx/releases/tag/speech-enhancement-models`),
  MIT + Apache-2.0. Streaming C/C++ `OnlineSpeechDenoiser` API
  (`SherpaOnnxCreateOnlineSpeechDenoiser`, `Run`/`Flush`), prebuilt
  Windows x64 DLLs. RTF 0.07 on i5-12400; DNSMOS P.808 3.44 (DNS3 blind),
  PESQ 2.87 — beats DeepFilterNet (2.81) on VCTK-DEMAND. 16 kHz only:
  ClearMic must resample 48 kHz → 16 kHz → 48 kHz (reuse the existing
  windowed-sinc resampler in the engine). 16 ms hop.
- **Integration constraints Carbon must address explicitly:**
  - sherpa-onnx prebuilt libs are MSVC-built; this project builds with
    MinGW-w64. Do NOT assume MSVC static libs link under MinGW. Prefer
    the existing dynamic-load pattern (`LoadLibrary` + `GetProcAddress`,
    as `engine2.cpp` does for `onnxruntime.dll`), or a plain C-API DLL.
    If a static link is truly required, prove the MinGW path or say so.
  - Keep the 3-thread architecture, warm-up raw passthrough, strength
    crossfade, MMCSS, ORT timing logs, device re-acquire by name, and the
    CABLE volume/mute watchdog. The engine swap must not regress any
    v2.0.0 behaviour.
  - The new engine must run real-time on the i5-3570 (no AVX2/FMA).
    Published RTFs are on AVX2 CPUs and will be 2–4× worse here — budget
    for that, and say how Muse should benchmark it in Wine (limited) and
    on the real PC (his live test).
  - The GTCRN model file + sherpa DLLs are downloaded by Muse on the VM;
    Carbon must give exact URLs, versions, file names, sizes/hashes when
    known, and the exact load sequence.
- **Fallback: FastEnhancer-T/B** (round-1 report §2). MIT, ONNX in GitHub
  Releases, best quality-per-CPU (Base: PESQ 3.13, RTF 0.022 Xeon) — but
  no sherpa wrapper: the Python streaming loop (STFT + state) must be
  ported to C++/ONNX Runtime by hand. **Do NOT use `faster-enhancer.c`
  or `faster_enhancer_rs`** — their x86 floor is AVX2+FMA3+F16C, which
  the i5-3570 lacks.
- **If the engine swap cannot pass the gates in this round**, ship Items
  1+2 as v2.1.0 and report the engine status honestly — never fake a
  pass. Do not present Deep FIR as an option: it has no public code or
  weights (research-only). Do not re-present any excluded family
  (DeepFilterNet, Sonar/ClearCast, RNNoise, Krisp, NVIDIA Broadcast,
  WebRTC NS, SpeexDSP) as a discovery.

## 4. What Carbon must deliver

1. A short design note per item: what changes, why, and what could go
   wrong (including the MinGW/sherpa ABI question and the i5-3570 RTF
   risk).
2. **Concrete code changes**: unified diffs, or full replacement file
   contents per file, for `clearmic.cpp`, `engine2.cpp`, `engine2.h`,
   `clearmic.rc`, `payload_table.inc`, `clearmic_test.cpp` — plus new
   files if the GTCRN integration needs any (e.g. a small sherpa loader).
   Code must compile under MinGW-w64 with the default gnu++ dialect (no
   `-std=` flag) and must not use AVX2/FMA intrinsics or link AVX2-only
   runtimes.
3. Updated `build-200.sh` → `build-201.sh` and `gate200.sh` →
   `gate201.sh` content (fresh files with version 2.1.0 baked in — never
   sed version numbers; the house rule in `build-200.sh` explains why).
   State the expected build outputs (full + slim sizes, SHAs are computed
   by Muse at build time).
4. The exact user-side VB-Cable Control Panel steps for his PC (Item 2).
5. A self-test / gate checklist Muse can run: what the Wine gate must
   show, what the old→new update chain must prove, and what the
   adversarial review must check (notably: no remaining Sonar references
   anywhere in code, resources, payload table, or strings; no AVX2-only
   code path; no C: writes; no default-device switching).
6. Anything Carbon could NOT verify from the uploaded files (e.g. real
   RTF on the i5-3570, the consuming app's capture buffer size) — stated
   plainly, with who measures it and how.

## 5. Research reports (attached)

- `reports/round1-new-options-report.md` — new live noise-cancellation
  options (GTCRN first, FastEnhancer second, DPDFNet third; full
  benchmarks, licences, integration notes).
- `reports/round2-zero-delay-report.md` — zero/near-zero latency
  (VB-Cable 7,168-sample finding, IAudioClient3 small periods, Deep FIR
  0.32–1.25 ms with no code/weights, classical fallbacks, honest
  15–35 ms floor).
- `FINDINGS.md` — full project history (reverse-engineering notes,
  1.9.x–2.0.0 change log, gate/publish records).
- `sonnet-198-brief.md` — the brief that produced the v2.0.0 rebuild
  (the pattern this brief mirrors: external model designs, Muse builds).

## 6. Hard constraints (non-negotiable)

- i5-3570: NO AVX2, NO FMA. No AVX2-dependent code, libraries, or
  runtimes. Ever.
- Never write to C: on his PC. Program, payload, logs, downloads: G:.
- Publish ONLY when all gates pass: self-tests, update chain CHAIN_PASS,
  adversarial review SAFE, no leftover Sonar/AVX2 references. Any gate
  fails → HOLD, report exactly which gate failed. Never publish a failing
  build. (Muse runs the gates; Carbon must make the design gateable.)
- Bridge expires Nov 19, 2026 ~15:41 Cairo — v2.1.0 must publish before
  then. Keep the v2.0.0 manifest/bridge untouched until the new version
  is verified and published (the Drive fallback is dead; the updater uses
  the bridge).
- No Sonar hardware, no Sonar APO, no SteelSeries GG on the target PC.
- The user is not a programmer: the UI must stay exactly as simple (one
  toggle + one slider + monitor toggle). No new settings screens, no
  config questions in the app.
- Version: **2.1.0**. `CM_VERSION` is `L"2.1.0"` in the new build; build
  and gate scripts are fresh `build-201.sh` / `gate201.sh`.

## 7. Attached files (the upload set)

- `controller/clearmic.cpp` (2,399 lines) — main app, UI, installer,
  updater, Sonar engines, pumps.
- `controller/engine2.cpp` (854 lines) + `controller/engine2.h`
  (147 lines) — v2.0.0 DF-only engine (3 threads, rings, resampler).
- `controller/clearmic.rc` + `controller/clearmic_slim.rc` — resources
  (icon + embedded payload).
- `controller/payload_table.inc` — payload inventory (id, relative path,
  byte-exact size).
- `controller/clearmic_test.cpp` (904 lines) — self-tests (mirrors Sonar
  code; same removal applies).
- `controller/clearmic.ico` — app icon (build dependency).
- `controller/ort-include/` (12 ONNX Runtime C API headers) — compile
  dependency for `engine2.cpp`.
- `build-200.sh` — v2.0.0 build recipe (template for `build-201.sh`).
- `gate200.sh` — v2.0.0 Wine gate recipe (template for `gate201.sh`).
- `FINDINGS.md`, `sonnet-198-brief.md`, `version-2.0.0.json` (manifest) —
  history and update-channel shape.
- `reports/round1-new-options-report.md`,
  `reports/round2-zero-delay-report.md` — the two research reports.

NOT attached (stay on the build VM; too large / binary): the payload
binaries under `controller/payload_full/` (68 MB: `denoiser_model.onnx`
17.1 MB, `DirectML.dll` 13.6 MB, `onnxruntime.dll` 12.4 MB,
`Sonar.APO.dll` 9.8 MB, apo `onnxruntime.dll` 9.0 MB, etc.), the compiled
`clearmic.o` / `clearmic.res` (71 MB each), and the built exes. The
payload inventory is fully documented in `payload_table.inc` +
`clearmic.rc`; Muse rebuilds the resource object on the VM from the
payload files there.
