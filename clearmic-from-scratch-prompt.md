# ClearMic — Build-From-Scratch Prompt (v1.0.0)

> **How to use this prompt:** paste this whole file into your AI tool as the
> project brief. It works in two modes — tell the AI which one at the start:
> **(a) Planner mode** (e.g. Antigravity / Carbon): the AI designs the
> solution and returns concrete code changes (unified diffs or full file
> contents). It does NOT build, run, or publish anything.
> **(b) Builder mode:** the AI implements the code, builds it, and runs the
> tests in section 9. In both modes the AI must follow every hard
> constraint in section 7. This is a fresh build from zero — there is no
> previous code, no repo, no files to reuse. Everything below is the full
> spec.

---

## 1. The idea

**ClearMic is a small, free Windows app that makes any cheap USB
microphone sound clean in Discord, Zoom, OBS, and games — using real-time
AI noise suppression, with zero configuration.**

The user plugs in a normal USB mic, opens ClearMic, flips one switch, and
every app on the PC can use a new virtual microphone that carries only
their voice — no keyboard clatter, no fan noise, no room echo, no
background chatter. No account, no subscription, no cloud: all processing
happens on the user's own PC, in real time.

**Target user:** gamers and streamers on Windows 10/11 who want a clean
mic in voice chat and recordings without buying hardware or paying for
Krisp / NVIDIA Broadcast / SteelSeries Sonar. The user of this app is NOT
a programmer — the app must be usable by someone who will never open a
settings file.

**What it is NOT:** not a DAW, not a voice changer, not a recorder, not a
cloud service, not a driver. One window, one job: clean mic audio, live.

---

## 2. What the app must do (features)

### 2.1 Core — noise suppression pipeline (the heart of the app)

1. Capture the user's physical microphone live (WASAPI, shared mode,
   event-driven).
2. Run a real-time AI denoise model on the audio (see section 5 for the
   engine choice).
3. Render the cleaned audio to a **virtual microphone** (VB-Cable) so
   other apps can select it as their mic input. The engine must find the
   virtual-cable endpoints **by name**, never by hardcoded device ID
   (device IDs change between machines).
4. Latency must be low enough for live voice chat. Honest target:
   **15–35 ms end-to-end** after all fixes. Never claim zero latency.
5. If the virtual cable is not installed, the noise toggle must show a
   clear error message in plain language, stay OFF, and tell the user
   exactly what to install and where. The app must never crash or
   silently do nothing in this case.

### 2.2 The one window (the whole UI)

The main window is the entire app. It contains exactly:

- **One big toggle: Noise Engine ON / OFF.** This is the product. When
  ON, the mic is cleaned and routed to the virtual mic. When OFF, the
  pipeline stops cleanly and everything returns to normal.
- **One slider: strength (Off → Max).** It crossfades smoothly between
  raw mic and denoised audio (see 4.5). No clicks, no pops, no sudden
  silence when moving it.
- **Mic picker:** a dropdown listing the available capture devices,
  defaulting to the system default microphone. Switching mics must work
  without restarting the app.
- **"Hear Yourself" (monitor) toggle + output picker:** lets the user
  hear their own cleaned mic in their headphones, with a choice of which
  output device plays it. Must be a direct tap of the cleaned stream —
  never route monitoring through the virtual cable.
- **Status line:** shows in plain words what is happening right now
  (e.g. "Engine running — mic: X — output: CABLE Input", or the exact
  error if something failed). It must also show the measured audio
  latency so the user can verify it.
- **"Check for updates" button.**

That is all. **No settings screens, no config files the user must edit,
no questions asked in the app.** Every default must be correct out of
the box.

### 2.3 Self-install (first run)

On first run the app must:

1. Extract its embedded payload (model file + runtime DLLs) to its
   install folder.
2. Copy itself into the install folder.
3. Create a Desktop shortcut.
4. After that, it just runs. No installer wizard, no admin prompts
   beyond what Windows itself requires for the virtual-cable driver
   (which the app does NOT install — see 2.4).

### 2.4 Virtual cable (VB-Cable)

- The app uses **VB-Cable** (vb-audio.com) as the virtual microphone.
  The user installs VB-Cable themselves from the official site; the app
  must detect whether it is present and guide the user if it is not.
- Do NOT bundle the VB-Cable driver installer inside the app without
  first checking VB-Audio's redistribution terms. If bundling is not
  allowed, the app must link the user to the official download instead.
- The app must handle the cable's render endpoint correctly: some
  VB-Cable installs name the render endpoint "Speakers" instead of
  "CABLE Input". **Find endpoints by name match with a fallback list,
  and re-resolve them if they change** — never assume one fixed name.
- The app must watch the cable's volume/mute state (check every 1 s
  while running) and unmute / restore volume if something else muted it,
  so the user never ends up with a "dead mic" for a silent reason.

### 2.5 Auto-update

- The app checks a **version manifest** (a small JSON file hosted by
  the owner, e.g. on GitHub or Google Drive) containing at minimum:
  `version`, `download_url`, `sha256`, `release_notes`.
- If a newer version exists, it downloads the new full exe, verifies it
  by SHA-256, and replaces itself on next launch (self-replacement —
  the running exe cannot overwrite itself, so use a small helper or a
  staged swap).
- The update check must never block startup and never interrupt a live
  session. A failed check is silent (log it, try again later).
- **Slim vs full builds:** ship two variants. The **full** exe contains
  the payload embedded (large, ~70 MB). The **slim** exe is tiny
  (~500 KB, no payload); on first run it downloads the full build once
  and hands the install over to it. The payload inventory (file name +
  byte-exact size for every payload file) must be a single source of
  truth the installer verifies against.

### 2.6 Preferences (invisible)

- The noise toggle state, selected mic, strength, and monitor settings
  are remembered across restarts (registry or a small file in the
  install folder — never in a location the user must find).
- If the engine was ON when the app closed, it starts ON again at next
  launch (auto-start of the pipeline, not of Windows).

---

## 3. Target machine (the owner's PC — design for this, then generalize)

- **CPU: Intel i5-3570 — it has NO AVX2 and NO FMA.** This is the
  hardest constraint in the whole project (see section 7).
- RAM: 12 GB. OS: Windows 10.
- Microphone: a normal USB microphone (Xtrike Me). No special hardware.
- **Install location on the owner's PC: `G:\ClearMic\ClearMic.exe`.**
  The app must never write program files, payloads, downloads, or logs
  to `C:` (only registry settings and Windows' own driver store may
  touch `C:`).
- The app must still work on any other Windows 10/11 PC — the
  i5-3570 is the floor, not the only target.

---

## 4. Audio architecture (how it must be built)

### 4.1 Threading — three decoupled threads, no exceptions

- **Capture thread:** reads from the mic (WASAPI), copies audio into a
  ring buffer. It does NOTHING else — no model, no resampling heavier
  than a copy.
- **Worker thread:** pulls frames from the ring, runs the denoise model,
  pushes cleaned frames into output rings.
- **Render thread:** reads cleaned frames and renders them to the
  virtual cable; a second tap feeds the headphone monitor.
- Audio threads only copy/resample. **The model runs on its own worker,
  so one slow inference frame can never starve an audio buffer.**
  (A slow model blocking the audio callback was the classic stutter
  cause in this category of app — the architecture exists to prevent
  exactly that.)

### 4.2 Sample rate and resampling

- Capture natively at **48 kHz** when the device supports it.
- The denoise model may need a different rate (e.g. 16 kHz). If so,
  resample 48 kHz → model rate → 48 kHz with a proper windowed-sinc
  (polyphase FIR) resampler — never a naive linear resampler.
- Log the real rates, buffer sizes, and periods to a log file
  (`df-log.txt` in the install folder) so latency can be diagnosed.

### 4.3 Jitter buffer (clock-drift compensation)

- The mic clock and the virtual-cable clock drift apart. Use an
  **adaptive jitter buffer**: target depth ~2 frames, drop the oldest
  frame when deeper than ~4, repeat the last frame when dry. Log
  drops/repeats — they are the first symptom of a latency problem.

### 4.4 Warm-up passthrough (never output silence)

- AI denoise models output exactly zero for the first ~2 seconds while
  their internal state warms up. **During warm-up, pass the RAW mic
  through** — the user must hear their voice immediately, never
  silence.

### 4.5 Strength control

- Strength is a **smoothed one-pole crossfade between raw and denoised
  audio** behind the Off→Max slider. Moving the slider must be smooth
  and click-free.

### 4.6 Device handling

- Re-acquire capture/render devices **by name** when Windows reports a
  device change (`IMMNotificationClient`). Unplugging and replugging
  the mic must recover without restarting the app.
- **No system-default switching.** The app must NOT change the user's
  Windows default microphone or speaker. Other apps select the virtual
  cable ("CABLE Output") as their mic themselves. (Changing system
  defaults behind the user's back is a bug, not a feature.)

### 4.7 Audio quality details

- MMCSS "Pro Audio" priority for the audio threads.
- Event-driven WASAPI, small buffers (10 ms target; use
  `IAudioClient3` small periods down to 128 samples where the driver
  supports it, on BOTH the capture and render sides).
- The virtual cable's own latency setting matters: its default Max
  Latency is 7,168 samples (≈149 ms @ 48 kHz) and is changeable in
  `VBCABLE_ControlPanel`. The app's documentation (and, if possible,
  its status line) must explain the user-side step: read the cable's
  buffer statistics while the real app (Discord etc.) is running, and
  set Latency = 3 × the largest buffer actually used. Also state the
  honest limit: if the consuming app uses huge capture buffers, the
  cable floor stays high and no code change helps.

---

## 5. The denoise engine (choose, then justify)

Pick ONE primary engine and ONE fallback. Justify the choice with
numbers (quality, CPU cost, licence, model size). The hard filter is
section 7: **whatever you pick must run in real time on an i5-3570
with no AVX2/FMA.**

Candidates (in the order to evaluate):

1. **DeepFilterNet (ONNX)** — proven in this category. ~40 ms real
   algorithmic latency (20 ms window + 10 ms hop + 20 ms look-ahead —
   do not quote "10 ms" as the latency). Runs via ONNX Runtime loaded
   dynamically (`LoadLibrary` + `GetProcAddress`, no static link).
   Model ~17 MB. This is the safe default.
2. **GTCRN via sherpa-onnx** — tiny (48K params, ~523 KB ONNX),
   streaming C API (`OnlineSpeechDenoiser`), good quality scores.
   16 kHz only (needs the resampler in 4.2). **Risk to verify
   explicitly:** sherpa-onnx's prebuilt Windows DLLs may require AVX2
   — prove they run on the i5-3570 or reject this option with evidence.
   Do not ship it on hope.
3. **FastEnhancer-T/B (ONNX)** — best quality-per-CPU in published
   numbers, MIT licence, but no ready streaming wrapper: the Python
   streaming loop (STFT + state) must be ported to C++/ONNX Runtime by
   hand. Only pick this if you can show the port.
4. **RNNoise** — very light, very fast, noticeably lower quality than
   the above. Acceptable only as a last-resort fallback.

**Excluded — do not present these as discoveries:** Krisp, NVIDIA
Broadcast, WebRTC NS, SpeexDSP, SteelSeries Sonar / ClearCast, and any
other closed or hardware-locked solution. The app must be fully
independent: no Sonar hardware, no Sonar APO, no SteelSeries GG, no
account, no cloud processing.

**If the chosen engine cannot pass the gates in section 9, ship with
DeepFilterNet and report the engine status honestly.** Never fake a
pass, never ship a "coming soon" engine as if it worked.

---

## 6. Build system

- **Language:** native C++ (Win32 + WASAPI). No .NET, no Electron, no
  Python runtime in the shipped app.
- **Compiler:** MinGW-w64 `g++`, flags `-O2 -s -mwindows -municode
  -static`, **default gnu++ dialect — never add a `-std=` flag**
  (MinGW GCC 13 in strict `-std=c++17` cannot parse `_stdcall` in the
  ONNX Runtime headers).
- **Never pipe compiler output through `head`/`tail`** — it truncates
  the ~70 MB embedded resource mid-write (SIGPIPE). Redirect to a log
  file.
- **Payload embedding:** payload files are embedded as `RCDATA`
  resources (`.rc` file) and inventoried in a payload table (file name
  + byte-exact size). The installer verifies sizes. The full exe is
  large because the payload is inside it; that is expected.
- **Build scripts:** provide a build script (e.g. `build-100.sh`) and a
  gate script (e.g. `gate100.sh`) that are **fresh files with the
  version baked in — never sed/patch version numbers into old scripts.**
- **Version:** start at **`1.0.0`**. `CM_VERSION` is `L"1.0.0"`.

---

## 7. Hard constraints (non-negotiable — violating any of these fails the build)

1. **i5-3570: NO AVX2, NO FMA.** No AVX2/FMA-dependent code,
   libraries, or runtimes anywhere in the app or its dependencies.
   ONNX Runtime must run on the SSE4.1/AVX path only. Any dependency
   whose prebuilt binary needs AVX2 is rejected.
2. **Never write to `C:`** on the owner's PC. Program, payload, logs,
   downloads: install folder (on the owner's PC: `G:`). Registry
   settings are the only exception.
3. **No Sonar / SteelSeries anything.** No Sonar DLLs, drivers, APO,
   registry keys, or settings. No Sonar hardware required.
4. **No system-default device switching.** The app never changes the
   user's default mic or speakers.
5. **The UI stays as simple as section 2.2.** No new settings screens,
   no config questions, no "advanced" panels.
6. **Publish only when all gates in section 9 pass.** Any gate fails →
   HOLD and report exactly which gate failed.
7. **Never claim zero latency, and never claim a quality number you did
   not measure.** Latency and quality figures in the UI/docs must come
   from a real measurement on a real PC, stated with the measurement
   conditions.

---

## 8. What the AI must deliver

1. **Design note:** architecture, engine choice with justification and
   numbers, threading model, resampling plan, latency budget (per
   stage, adding up to the end-to-end number), and what could go wrong.
2. **Complete source code:** every file, ready to compile — main app +
   UI, audio engine (capture/worker/render threads, rings, resampler,
   jitter buffer), installer/self-update code, self-tests. Full file
   contents (not fragments), with file names and where each file goes.
3. **Build + gate scripts** (`build-100.sh`, `gate100.sh`) with the
   expected outputs (full + slim exe sizes; hashes are computed at
   build time, not guessed).
4. **Payload plan:** exact list of payload files (model, runtime DLLs)
   with download URLs, versions, sizes/hashes when known, and the exact
   load sequence.
5. **User-side steps, spelled out exactly:** installing VB-Cable, the
   Control Panel latency setting, selecting "CABLE Output" as the mic
   in Discord/Zoom/OBS. These run on the user's PC, not in code — write
   them so a non-programmer can follow them.
6. **Self-test / gate checklist** the builder can run (see section 9).
7. **Anything the AI could NOT verify** (e.g. real-time factor on the
   i5-3570, the consuming app's capture buffer size) — stated plainly,
   with who measures it and how.

---

## 9. Quality gates (definition of done — all must pass)

Run these before calling the app finished. A fail in any gate means
STOP and report which gate failed — never work around a gate, never
declare it passed on a guess.

- **G1 — Self-tests:** unit/self-test suite passes (audio pipeline
  math, resampler, rings, jitter buffer, payload inventory vs real
  files, no AVX2-only code paths, no `C:` writes, no default-device
  switching).
- **G2 — Build:** clean build from scratch with the provided script;
  full exe and slim exe produced; sizes sane; no warnings that indicate
  a wrong dialect or a truncated resource.
- **G3 — Wine gate (automated smoke test):** setup screen → Install →
  main UI appears → noise toggle with NO virtual cable installed shows
  the exact red error text → clean close. Screenshots at each step.
  Installed exe hash verified against the build.
- **G4 — Update chain:** install v1.0.0, publish a v1.0.1 manifest,
  verify the app downloads, verifies SHA-256, and replaces itself.
  (CHAIN_PASS or it is not done.)
- **G5 — Latency measurement:** measure the real end-to-end latency on
  a real PC (mic → cleaned virtual mic) and report the number with the
  measurement method. It must be within the 15–35 ms target band, or
  the gap must be explained honestly with the limiting stage named.
- **G6 — Real-PC live test:** on the owner's PC (i5-3570, USB mic,
  VB-Cable, Discord): voice is clean, no stutter, no dropouts, no
  silence at startup (warm-up passthrough works), mic survives
  unplug/replug, monitor ("Hear Yourself") works, closing the app
  leaves the system exactly as it was (no changed defaults, no
  leftover processes).
- **G7 — Adversarial review:** an independent pass over the final
  code and binaries checking: no remaining Sonar/SteelSeries
  references anywhere (code, resources, payload table, strings); no
  AVX2-only code path; no `C:` writes; no credential or key material
  in the binary; no network call except the update check.

---

## 10. Decisions that belong to the owner (do not guess these)

The AI must flag these and use the stated default unless the owner
says otherwise:

1. **Update hosting:** GitHub Releases + a `version.json` manifest, or
   Google Drive. (Default: GitHub — public, versioned, free.)
2. **VB-Cable:** guide the user to install it from vb-audio.com
   (default), or bundle it if redistribution terms allow.
3. **Engine:** DeepFilterNet (default, proven) vs GTCRN (only if the
   AVX2 question is proven safe on the i5-3570).
4. **Name and icon:** "ClearMic" (default) — the owner confirms the
   final name.

---

## 11. What "done" looks like

A user who has never seen the app can: download it, double-click,
click Install, install VB-Cable from the official site when told to,
flip one switch, pick "CABLE Output" as their mic in Discord — and
sound clean, with no stutter, no setup questions, and no subscription.
That is the whole product. Everything in this prompt exists to make
that sentence true.
