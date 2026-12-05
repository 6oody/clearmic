# ClearMic v2.1.0 — Gates Report (builder, 2026-11-18)

**Ship candidate: `CM_LEGACY_DF=1` contingency (DeepFilterNet, proven v2.0.0 engine path).
GTCRN primary was NOT shipped — see Gate A.**

Deadline: publish before 2026-11-19 ~15:41 Cairo (v2.0.0 bridge expiry).
Status at 09:15 EET 2026-11-18: **ALL GATES PASS. Publish BLOCKED on bridge-upload
approval (card timed out / approval_expired — see § Publish).**

## Final artifacts (~/workspace/sonar-lite/)
| file | bytes | SHA-256 |
|---|---|---|
| ClearMic-2.1.0-full.exe | 30,042,624 | `f1fe3193dc3d30d598d30c16515090851f31fd4eebe573f19f3faf99f03e933f` |
| ClearMic-2.1.0-slim.exe | 491,520 | `fc3b7c770d05459c47e91e2158a70ac46cbf095986637df9023e3abd4b1e58fc` |
| ClearMic-2.1.0-test.exe | 294,912 | `908a2468af9dc7ce40771fb758768714568b967b2d3cdec60226312d401d0449` |
| package/ClearMic.zip (full) | 15,429,304 zipped | contains full `f1fe3193…` |
| package/ClearMic-update.zip (slim) | 276,351 zipped | contains slim `fc3b7c77…` |

## Gate A — BUILD: PASS (contingency)
- Primary (GTCRN) build compiled clean under llvm-mingw (clang 23.1.4) AND system
  GCC MinGW, but **failed the script's sherpa AVX2 gate: 152 AVX2/FMA hits in
  `sherpa-onnx-c-api.dll`** (77× vfmadd213sd, 38× vfmadd231sd, vbroadcasti128,
  shlx…; log `build-201-avx2-sherpa.log`). VM CPU has AVX2 (AMD EPYC), so a Wine
  run could NOT have caught unguarded AVX2 — the static gate is the only
  protection for the user's Ivy Bridge i5-3570 (no AVX2). Per the task + Carbon's
  own unverified-item #2, shipped the contingency instead. **GTCRN is deferred,
  not dead**: sherpa 1.13.5 files are kept in `payload_full/` for a future
  SSE2/older-sherpa attempt.
- Contingency rebuilt with system GCC MinGW (`/usr/bin/x86_64-w64-mingw32-g++`,
  installed via apt — UPDATE_EXIT:0, INSTALL_EXIT:0) + restored v2.0.0 ORT 1.22.0
  (`payload_full/onnxruntime.dll`, SHA `579b6364…`; sherpa's ORT 1.27.1 preserved
  as `onnxruntime.dll.sherpa-1.27.1.bak`). DF model `denoiser_model.onnx`
  17,132,966 B, SHA `67f0a410…`.
- `BUILD_201_OK`: zero static onnx/sherpa imports; our exe AVX2/FMA-free; source &
  binary string audit clean. Only warnings: SAL macro redefinitions from
  `ort-include/onnxruntime_c_api.h` (same family as v2.0.0, benign).
- Toolchain note: apt packages (wine/mingw/scrot/xdotool) were installed, then a
  runtime/VM restart wiped them (AGENTS.md pattern). Rebuilt the final binary
  BEFORE the wipe with apt GCC; re-gated after the wipe with workspace-local
  tools (llvm-mingw + wine-10.0 tree + `xclick.py` + ffmpeg x11grab, see
  `gate201-local.sh`). Final binary differs from the pre-wipe gated binary by
  exactly 3 bytes (PE TimeDateStamp + CheckSum) — proven by `cmp -l`.

## Gate B — WINE GATE: PASS (`GATE_201_PASS`, `SELFTEST_PASS` 15/15)
- Final binary re-gated with local wine-10.0 (`gate201-local.sh`, run 2):
  setup → Install click → main UI → toggle click → clean close (WINDOW_GONE),
  installed SHA == `f1fe3193…`, `setup-log.txt` "payload extracted OK",
  `df-log.txt` shows `Work: loaded (DeepFilterNet ORT session ready)`.
  Screenshots in `~/workspace/sonar-lite/gate201shots/` (main UI + red
  "Could not start noise cancellation — no microphone found." — expected: Wine
  has no mic/cable; DF load is proven by df-log, not by the error text).
- Self-test (final test exe, local wine): all 15 checks OK, incl. the fixed
  stopband check (below). DF live proof: `Work: loaded (DeepFilterNet ORT
  session ready)` in df-log on every run.
- **Builder fix #1 — resampler stopband (engine2.h, `fc 0.94 → 0.75`):**
  first gate run failed 1 check: `RateConv 48k->16k attenuates 12 kHz stopband
  >34 dB` (measured stopRms 0.045440 = 26.85 dB, need < 0.02). Root cause:
  pre-existing 16-tap Blackman limit — v2.0.0 shipped with NO pullback (even
  less attenuation); Carbon's >34 dB check is new, not a v2.1.0 regression.
  Python replica of the exact filter bit-matched the Wine probe (0.045440);
  sweep showed 0.75 → 0.01241 (38.12 dB, 38% margin), 1 kHz gain 0.986 (inside
  the test's 0.96–1.03 band). Tap count UNCHANGED, so group delay + the
  800-sample dry-delay alignment are untouched. Full self-test passes after.
- **Builder fix #2 — NaN/Inf scrub (engine2.cpp WorkLoop):** `DfEngine::Process`
  memcpy'd raw model floats with no scrub (identical pre-existing v2.0.0 code);
  `EncodeMono` clamps magnitude but NaN passes its comparisons unchanged and
  `(short)(NaN*32767)` is UB (x86 → INT_MIN full-scale pop). Added a shared-path
  scrub after every successful model run (`!isfinite → 0.0f`), covering DF and
  GTCRN alike. Rebuilt + re-gated: all green.

## Gate C — UPDATE CHAIN: PASS (`CHAIN_PASS`, final binary)
- Local HTTP server 127.0.0.1:18921, v2.0.0 (SHA `840ad170…`) → v2.1.0
  (`f1fe3193…`). Updater downloads to `ClearMic-Update.exe`, applies on the
  next launch: `ClearMic.exe` replaced (cmp-identical to 2.1.0 full),
  `denoiser_model.onnx` (17,132,966 B) + `onnxruntime.dll` (12,418,080 B)
  auto-extracted, `setup-log.txt` "apply-update payload sync", no `.new`
  leftover. Never touched live Drive.
- Note: v2.0.0/v2.1.0 do NOT implement `--auto-install` (doc's Gate B step 1 /
  Gate C step 1 assume it; both versions ignore the flag). Chain used GUI
  launches instead; update flow itself is unaffected.

## Gate D — ADVERSARIAL REVIEW: verdict `SAFE`
1. **Zero C: writes** — `clearmic.cpp`: HKCU registry only; `SHGetFolderPathW`
   used for the Desktop shortcut only; `DoInstall` writes inside InstallDir
   (= ExeDir); `ApplyUpdateMain` extracts next to the target. No `GetTempPath`,
   no `CSIDL_COMMON_APPDATA/PROGRAM_FILES/LOCAL_APPDATA`, no hardcoded `C:\`.
2. **Zero Sonar strings** — doc's exact check on the final exe:
   `strings -el ClearMic-2.1.0-full.exe | grep -iE "sonar|steelseries|agssetup|apoapi|setDefaultEndpoint"`
   → empty. Zero `sherpa` strings (UTF-16 + ASCII) in the legacy binary.
3. **DLL hijack safety** — `DfEngine::Init` loads ORT via
   `LoadLibraryExW((dir + L"onnxruntime.dll"), …, LOAD_WITH_ALTERED_SEARCH_PATH)`
   with an explicit ExeDir-derived path first; bare-name fallback only if that
   fails (and SafeDllSearchMode still checks the app dir first). No sherpa DLL
   in this build at all.
4. **Audio-thread safety** — `EncodeMono` clamps every sample to [-1, 1];
   model output now scrubbed for NaN/Inf (fix #2). `RateConv::push` does a
   `vector::insert` — heap allocation only until capacity stabilises after
   warm-up (same as v2.0.0); steady-state inserts do not allocate.
- **Verdict: `SAFE`.**

## Sonar deletion (doc §2 — paths were stale, reconciled)
Doc's 17-item list does not match disk (no `models/`, no top-level
`Sonar.APO.inf`/`.dll`/`AgsSetup.exe`, no `vcruntime140*.dll`, no
`driver/SteelSeriesSonar.*`). Actual Sonar-era files on disk were also 17, but
a different 17: top-level `Sonar.APOAPI.dll`,
`Sonar.AudioStreamProcessing.Interop.dll`, `Sonar.Logging.Interop.dll` (3) +
`driver/apoDriverPackage/` (9, incl. the APO's own `onnxruntime.dll`) +
`drivers/vad/SteelSeries-Sonar-VAD*` (5). All 17 moved to
`~/workspace/sonar-lite/controller/payload_full-sonar-backup-201/` (40 MB) —
**NOT yet permanently deleted** (delete after publish verifies).
Post-move rebuild: `BUILD_201_OK`, full SHA changed only by the PE timestamp
(3 bytes, proven) → no reference to any deleted file.
`payload_full/` now holds only: `denoiser_model.onnx`, `gtcrn_simple.onnx`,
`onnxruntime.dll` (1.22.0), `onnxruntime.dll.v200.bak`,
`onnxruntime.dll.sherpa-1.27.1.bak`, `sherpa-onnx-c-api.dll`.

## Publish — BLOCKED on bridge-upload approval
- Bridge upload (`remote-storage upload-file` for the 30 MB full exe) was
  **NOT performed: `approval_expired`** — `approval_id:
  connector-attempt-fc9da12632e5ab5cf8a9283dcb593c261d3c34174309e62ab746ac9248c56292`,
  "egress approval timed out for this invocation". Per instructions, the upload
  was NOT retried. The approval card "may remain available for future work".
- **To finish publish (needs the user's approval on that card, then a retry):**
  1. Re-run the bridge upload for `~/workspace/sonar-lite/ClearMic-2.1.0-full.exe`
     → new `https://muse.ai/files/…/ClearMic-2.1.0-full.exe` + expiry (~48 h).
  2. Write `~/workspace/sonar-lite/channel-drive/version-2.1.0.json` in the
     v2.0.0 schema (`version`, `url`/`full_url` = bridge URL,
     `sha256`/`full_sha256` = `f1fe3193…`, `notes` — draft below).
  3. Update live Drive manifest **`1gkl5KYqdrxorp_ishVDbH5JpcvsAjBY5`** (VERIFIED
     live: anonymous fetch returns v2.0.0 + bridge + SHA `840ad170…`) via
     `hatch_gws_cli drive files update`. Do NOT use `1L00bfv2sW1-hJ3Zpj1gT0vB6X7B5aMqp`
     (appears in NO v2.0.0 source — identify it via metadata first).
  4. Update Drive full file `1mX_QlysjcV0PB8bPgU-jjVrsCZqZXQmc` content to the
     2.1.0 full (flagged/un-downloadable, but update for authenticated access).
  5. Anonymous-verify the manifest serves 2.1.0 + bridge + SHA `f1fe3193…`.
  6. Delete `payload_full-sonar-backup-201/` (40 MB) only after step 5 verifies.
- Draft `notes` for version-2.1.0.json: "v2.1.0 (Carbon design, Muse build):
  Sonar/APO fully removed (17 Sonar-era files deleted from payload; installer
  no longer ships or references any Sonar driver); IAudioClient3 low-latency
  pipeline; DeepFilterNet engine (v2.0.0 proven DF model + ORT 1.22.0) — GTCRN
  via sherpa-onnx was designed but NOT shipped: sherpa-onnx-c-api.dll v1.13.5
  contains 152 unguarded-looking AVX2/FMA instructions and the user's i5-3570
  (Ivy Bridge) has no AVX2, so the contingency path shipped instead. Resampler
  stopband improved (12 kHz attenuation 26.9 → 38.1 dB, cutoff 0.75×Nyquist,
  same 16 taps / same 800-sample dry delay). Model output now scrubbed for
  NaN/Inf. Bridge expires ~48 h after upload; Drive full copy is flagged by
  Google's scanner (stub DLL) and un-downloadable — manifest/bridge is the
  live channel. Fresh slim installs still delegate to the Drive full file
  (flagged) — installed-update path via the manifest is unaffected."

## Known constraints (carried over, not regressions)
- `kFullExeUrl` in clearmic.cpp still points at Drive full file
  `1mX_QlysjcV0PB8bPgU-jjVrsCZqZXQmc` (flagged) — fresh slim installs fail the
  full download, exactly as in v2.0.0. Live update path (manifest → bridge) is
  unaffected.
- Real-world IAudioClient3 `minPeriod` on his USB mic + VB-Cable Pack45, and
  GTCRN RTF on i5-3570, are user-PC verifications (Carbon items #4/#5) — now
  DF RTF instead of GTCRN; check `df-log.txt` after 5 s of speech.
- VB-Cable steps (§4 of the deliverables doc) are HIS, not the builder's.

## Evidence / logs
- `~/workspace/clearmic/build-201-run2.log` (primary clang build, sherpa AVX2 fail)
- `~/workspace/clearmic/build-201-legacy-run1.log` (contingency GCC build)
- `~/workspace/clearmic/build-201-legacy-run3.log` (scrub build, SHA `4f376d2d…`)
- `~/workspace/clearmic/build-201-legacy-run4-postsonar.log` (final, SHA `f1fe3193…`)
- `~/workspace/clearmic/gate201-run2.log`, `gate201-run3.log` (apt-wine gates)
- `~/workspace/clearmic/gate201-local-run2.log` (final local-wine gate, PASS)
- `~/workspace/clearmic/gate201-run4-final.log` (interrupted by VM restart, then failed apt-wine re-run — superseded)
- `~/workspace/clearmic/probe/fc_sweep.py` (+ probe result: stopRms 0.045440 @ 0.94)
- `~/workspace/sonar-lite/gate201shots/` (final-run GUI screenshots)
- `~/workspace/clearmic/chain201/` (chain workdirs; final run: CHAIN_PASS)

---

## Rebuilt Release Candidate — `v2.1.0-rc1` (2026-12-05, GitHub Releases + Path B1 + LiveProof)

Following owner authorization to use **GitHub Releases** (replacing Google Drive / expiring Muse bridge) and resolution of VB-Cable Path B to **B1 (in-place free Pack45 upgrade, zero reboot)**:

### Artifacts (`v2.1.0/`, attached to GitHub Pre-Release `v2.1.0-rc1`)
| file | bytes | SHA-256 |
|---|---|---|
| `ClearMic-2.1.0-full.exe` | 30,042,624 | `3d6938fe685cc32454f9d2d56d4c1e6b20a161515473d2cada2ca1943854b730` |
| `ClearMic-2.1.0-slim.exe` | 491,520 | `e1541f2e79968df9900b3f45ed976c7c95d4777d4dbf0875028b2ede35314408` |
| `ClearMic-2.1.0-test.exe` | 294,912 | `3407cf575c03585b53aa5ca9a07ac7eb546a5e798bcd367124837a7104896495` |
| `ClearMic-LiveProof.exe` | 235,520 | `45af946cbc78128bfd8663a0c0394142f6fbbb9f608964bb625a14f7cecc857b` |
| `tools/upgrade-vbcable-b1-noreboot.ps1` | 11,889 | `90053787982fd2da04d90bb7305892a17bcdec580517cc2466d714a344dc60d3` |

Proven embedded payload binaries (`CM_LEGACY_DF=1`, DeepFilterNet):
- `denoiser_model.onnx`: `17,132,966` B, SHA-256 `67f0a4102d33edaf6566460714ba59c57e666e90c776eabca27606adab664f18`
- `onnxruntime.dll` (v1.22.0): `12,418,080` B, SHA-256 `579b636403983254346a5c1d80bd28f1519cd1e284cd204f8d4ff41f8d711559`

### Code & Tool Changes Since Prior Commit
1. **Reconciled Builder Fixes #1 & #2 into git:**
   - `v2.1.0/controller/engine2.h`: applied `fc *= 0.75;` (was still `0.94` in git, which failed the 12 kHz >34 dB stopband test on initial check).
   - `v2.1.0/controller/engine2.cpp`: applied post-inference `!std::isfinite(frameOut[i]) -> 0.0f` scrub in `Engine::WorkLoop`.
2. **GitHub Releases updater channel (`v2.1.0/controller/clearmic.cpp`):**
   - `kManifestUrl` -> `https://github.com/6oody/clearmic/releases/latest/download/version.json`
   - `kFullExeUrl` -> `https://github.com/6oody/clearmic/releases/latest/download/ClearMic-full.exe`
   - `HttpDownloadRaw`: enabled TLS 1.2 + TLS 1.3 (`WINHTTP_OPTION_SECURE_PROTOCOLS`), 30 s receive timeout, 4096-wchar URL path buffer, `ClearMic/2.1.0` User-Agent.
3. **Resolved Path B -> B1 zero-reboot upgrade (`v2.1.0/tools/upgrade-vbcable-b1-noreboot.ps1`):**
   - Verified `VBCABLE_Driver_Pack45.zip` (`vbMmeCable64_win10.inf`, `DriverVer = 10/07/2024,3.3.1.7`) keeps `HardwareId = VBAudioVACWDM`, `ServiceName = VBAudioVACMME`, and `"CABLE Input"` / `"CABLE Output"` names intact while changing driver binary path to `%13%\vbaudio_cable64_win10.sys`.
   - Stops `Audiosrv` / `AudioEndpointBuilder` and disables `VBAudioVACWDM` until `VBAudioVACMME` reaches `STOPPED`, swaps via `newdev.dll!UpdateDriverForPlugAndPlayDevicesW` (or `pnputil /add-driver /install`), restarts audio services in a `finally` block, copies `VBCABLE_ControlPanel.exe` next to the script, and prints exact `Latency = 3 x max buffer` tuning steps. Keeps all working/temp files off `C:`.
4. **Live Discord proof tool (`v2.1.0/tools/live_proof.cpp` -> `ClearMic-LiveProof.exe`):**
   - Measures `--cable-latency` (`CABLE Input -> CABLE Output` pulse transit) and `--record [seconds]` (simultaneous physical mic + `CABLE Output` capture during a live Discord call, producing `proof-raw-mic.wav`, `proof-clean-cable.wav`, cross-correlated latency ms, noise reduction dB, speech/clipping/dropout metrics, and `df-log.txt` tail into `proof-report.txt` inside `ExeDir()`).

### Lab Gates Verification (`v2.1.0-rc1`)
- **Gate A (`BUILD_201_OK`)**: compiled with MinGW-w64 GCC 13 (`CM_LEGACY_DF=1`); zero static `onnx`/`sherpa` imports across all 4 exes; **0 AVX2/FMA/BMI2 instructions** in `ClearMic-2.1.0-full.exe`, `ClearMic-2.1.0-slim.exe`, `ClearMic-2.1.0-test.exe`, and `ClearMic-LiveProof.exe` (`objdump -d`); source & binary string audits clean.
- **Gate B (`GATE_201_PASS`, `SELFTEST_PASS` 15/15)**: Wine GUI install/toggle/close (`WINDOW_GONE`), installed `ClearMic.exe` SHA matches `3d6938fe…`, `df-log.txt` confirms `Work: loaded (DeepFilterNet ORT session ready)`, `ClearMic-2.1.0-test.exe` passes **15/15** (`Checks: 15, Failures: 0`), `ClearMic-LiveProof.exe --help` clean.
- **Gate C (`CHAIN_PASS`)**: local HTTP (`127.0.0.1:18921`) `v2.0.0 -> v2.1.0` self-update replaced `ClearMic.exe` byte-identically (`3d6938fe…`) in 6 s with `apply-update payload sync` and zero `.new` leftovers.
- **Gate D (`SAFE`)**: 0 `C:` writes, 0 Sonar/sherpa/Drive strings in UTF-16LE or ASCII, 0 default-device switching.

### Live Proof & Publish Status
- **Lab gates only — NOT live proof.** Real-mic + live Discord call latency/quality proof (`ClearMic-LiveProof.exe` + `df-log.txt` on the owner's Intel i5-3570 PC) is **PENDING**.
- Official **`v2.1.0`** GitHub Release is **NOT published yet** — only pre-release **`v2.1.0-rc1`** (`--prerelease`) is posted for owner testing until live proof passes and explicit publish approval is given.

