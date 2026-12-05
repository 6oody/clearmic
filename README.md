# ClearMic — real-time mic noise suppression for live Discord calls

Cleans the microphone in real time so Discord calls come through clear,
with low latency. Built for the owner's PC: Intel i5-3570 (Ivy Bridge, NO AVX2)
— anything that needs AVX2 cannot ship.

## Current state — v2.1.0 (2026-11-18)
- ALL GATES PASS (selftest 15/15, chain v2.0.0→v2.1.0, adversarial SAFE).
- Shipped engine: DeepFilterNet contingency (`CM_LEGACY_DF=1`, the proven v2.0.0 path).
- GTCRN primary NOT shipped: sherpa DLL v1.13.5 needs AVX2, this CPU lacks it.
- Publish BLOCKED on the bridge-upload approval (timed out twice) — needs the
  owner's tap, then: re-run upload → version-2.1.0.json → update Drive manifest
  and full → anonymous-verify. v2.0.0 published 2026-11-17.

## Layout
- `v2.1.0/` — release source: controller, build-201.sh, gate201.sh
- `v210-gates-report.md` — full gates report with artifact hashes
- `antigravity-project-brief.md` — project brief
- `clearmic-from-scratch-prompt.md` — from-scratch rebuild prompt (RNNoise track)

## What is still open
- Live proof: real mic in a live Discord call, measured latency + audio quality.
- Publish v2.1.0 once the bridge-upload approval is given.
- VB-Cable Path B (B1 in-place free vs B2 add A+B donation) still open.
