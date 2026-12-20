"""Measure the shipped DF graph against mono 48 kHz float32 speech."""
import sys
from pathlib import Path
import re
import numpy as np
import onnxruntime as ort

root = Path(__file__).resolve().parents[1] / 'controller'
options = ort.SessionOptions()
options.intra_op_num_threads = 1
session = ort.InferenceSession(str(root / 'payload_full/denoiser_model.onnx'), options,
                               providers=['CPUExecutionProvider'])
voice = np.fromfile(sys.argv[1], dtype='<f4')[:480000]
assert len(voice) >= 96000
noise = np.random.default_rng(42).normal(0, .01, 48000 * 4 + len(voice)).astype('f')
x = noise.copy()
x[192000:] += voice
state = np.zeros(46136, dtype='f')
frames = []
for frame in x[:len(x)//512*512].reshape(-1, 512):
    y, state, _ = session.run(None, dict(input_frame=frame, states=state,
                                        atten_lim_db=np.array(0, dtype='f')))
    frames.append(y)
y = np.concatenate(frames)
assert np.isfinite(y).all()
n = len(y)*2
corr = np.fft.irfft(np.fft.rfft(y, n)*np.fft.rfft(x[:len(y)], n).conj(), n)
lag = int(np.argmax(corr[:6000]))
reduction = 20*np.log10(np.std(x[144000:180000])/max(1e-9, float(np.std(y[144000:180000]))))
print(f'Peak lag {lag} samples; noise-only attenuation {min(100.,reduction):.2f} dB (capped at 100)')
for offset in (960, lag):
    dry = x[192000-offset:len(y)-offset]
    wet = y[192000:]
    print(f'{offset} samples: dry/wet speech-region correlation {np.corrcoef(dry, wet)[0,1]:.3f}')
expected = int(re.search(r'kDryDelay48 = (\d+)', (root/'engine2.h').read_text()).group(1))
assert lag == expected, (lag, expected)
assert reduction > 6
