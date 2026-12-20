# ClearMic Windows acceptance

A cross-build and the portable tests do not verify WASAPI, VB-Cable, the installer/updater, or Discord. Do not promote the release until the i5-3570 test and owner approval.

## Run on the target PC (Windows 10, i5-3570)

1. Close the installed ClearMic. Put the candidate full executable and `ClearMic-LiveProof.exe` in a new folder such as `G:\ClearMic-test`. Install the candidate into that folder; do not overwrite your working install. ClearMic may reuse your existing registry preferences and desktop shortcut. Use the original executable directly to return to the working install.
2. With ClearMic **off**, open a terminal in the test folder and run `.\ClearMic-LiveProof.exe --cable-latency`. Avoid other audio routed into CABLE Input. Save the median and spread; an inconclusive result is not a pass. The probe does not change gain or mute.
3. Turn ClearMic **on**, select the physical mic, and wait for warm-up. In Discord → Voice & Video, choose **CABLE Output** as Input Device and run **Mic Test**. Disable Discord's additional noise suppression for the comparison; keep Discord input gain fixed. Use headphones to avoid feedback.
4. In a call with a consenting listener, run `.\ClearMic-LiveProof.exe --record 15` from the test folder. Follow the prompts: room noise first, then speak normally into the mic. Try the same room and mic setup at 0%, 50%, and 100% strength; rename the outputs between runs because the WAVs are overwritten. Ask the listener which setting preserves consonants and whether they hear clipping, gaps, or audible noise. The reported latency stops at CABLE Output, not at the remote listener.
5. Report the output of the cable probe and `proof-report.txt`, plus the relevant `df-log.txt` section. Check logs for repeated backlog, gaps, or inference slower than a hop. WAVs contain your microphone audio: keep them local unless you explicitly want to share them.

Before release promotion: confirm that the candidate installer and existing update chain still run on Windows, the actual call does not cut out, and latency and noise suppression meet expectations. Never treat a silence-only sample, a local software probe, or a compiled executable as proof of the call.

## Portable checks

From the repository root, run `bash v2.1.0/tests/verify-portable.sh`. To include the DeepFilterNet graph test, install `numpy` and `onnxruntime`, place the verified model at `v2.1.0/controller/payload_full/denoiser_model.onnx` (as in the release build), and pass the absolute path to a mono 48 kHz float32 little-endian raw file with at least two seconds of speech. For example:

```sh
ffmpeg -i speech.wav -ar 48000 -ac 1 -f f32le /path/voice.f32
bash v2.1.0/tests/verify-portable.sh /path/voice.f32
```
