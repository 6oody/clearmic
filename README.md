# ClearMic — real-time mic noise suppression for live Discord calls

Cleans the microphone in real time so Discord calls come through clear,
with low latency. Built for the owner's PC: Intel i5-3570 (Ivy Bridge, NO AVX2)
— anything that needs AVX2 cannot ship.

## Current state — `v2.1.0-rc1` Pre-Release (2026-12-05)
- **Lab gates PASS**: build & static non-AVX2 (`BUILD_201_OK`, 0 AVX2/FMA/BMI2 across all 4 exes), Wine GUI + self-test (`GATE_201_PASS`, `SELFTEST_PASS` 15/15), update chain v2.0.0→v2.1.0 (`CHAIN_PASS`), adversarial audit (`SAFE`).
- **Shipped engine**: DeepFilterNet (`CM_LEGACY_DF=1`, proven v2.0.0 path, `denoiser_model.onnx` + ORT `1.22.0`).
- **GTCRN primary NOT shipped**: sherpa DLL v1.13.5 needs AVX2, this CPU lacks it (`sherpa_loader.h` kept for a future non-AVX2 attempt).
- **Distribution channel**: updated from Google Drive / Muse bridge to **GitHub Releases** (`releases/latest/download/version.json` and `ClearMic-full.exe`, TLS 1.2/1.3).
- **VB-Cable Path B resolved → B1 (free Pack45 v3.3.1.7, zero reboot)**: automated by `v2.1.0/tools/upgrade-vbcable-b1-noreboot.ps1`.
- **Official `v2.1.0` release is HELD** until real live Discord call proof passes on the owner's i5-3570 PC (pre-release `v2.1.0-rc1` is published for testing only).

## Layout
- `v2.1.0/` — release source (`controller/`), `build-201.sh`, `gate201.sh`, `SHA256SUMS.txt`
- `v2.1.0/tools/` — `upgrade-vbcable-b1-noreboot.ps1` (Path B1 zero-reboot upgrade) & `live_proof.cpp` (`ClearMic-LiveProof.exe` live Discord call + cable latency proof)
- `v210-gates-report.md` — full gates report with artifact sizes and SHA-256 hashes
- `antigravity-project-brief.md` — project brief
- `clearmic-from-scratch-prompt.md` — from-scratch rebuild prompt (RNNoise track)

## What is still open
- **Live Discord call proof on the owner's i5-3570 PC**: run `upgrade-vbcable-b1-noreboot.ps1`, tune `VBCABLE_ControlPanel.exe`, verify `ClearMic-LiveProof.exe --cable-latency`, and capture a real Discord call with `ClearMic-LiveProof.exe --record 15` (`proof-report.txt` + `df-log.txt`).
- **Publish official `v2.1.0` GitHub Release**: promote from `v2.1.0-rc1` (with `version.json` + `ClearMic-full.exe`) once live proof passes and the owner approves publishing.
