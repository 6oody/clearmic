"""Portable source contracts for Windows-only glue; not a hardware test."""
from pathlib import Path
import re
import unittest

src = Path(__file__).with_name('live_proof.cpp').read_text(encoding='utf-8')


class Contracts(unittest.TestCase):
    def test_client3_inherits_all_client2_slots(self):
        interface = src.split('class ICmAudioClient3 : public IAudioClient {')[1].split('};')[0]
        self.assertEqual(re.findall(r'STDMETHODCALLTYPE (\w+)\(', interface), [
            'IsOffloadCapable', 'SetClientProperties', 'GetBufferSizeLimits',
            'GetSharedModeEnginePeriod', 'GetCurrentSharedModeEnginePeriod',
            'InitializeSharedAudioStream'])

    def test_cable_has_bounded_run_and_quorum(self):
        direct = src.split('static int RunCableLatencyTest()')[1].split('struct DualCapState')[0]
        self.assertIn('GetTickCount64() < deadline', direct)
        self.assertIn('lats.size() >= 3', direct)
        self.assertIn('&stamp', direct)

    def test_both_modes_request_device_enumerator_interface(self):
        self.assertEqual(len(re.findall(r'__uuidof\(IMMDeviceEnumerator\), \(void\*\*\)en.out', src)), 2)

    def test_probe_does_not_adjust_levels(self):
        engine = (Path(__file__).resolve().parents[1] / 'controller/engine2.cpp').read_text()
        self.assertEqual(re.findall(r'->Set(?:Mute|MasterVolume\w*)', engine), [])
        self.assertEqual(re.findall(r'->Set(?:Mute|MasterVolume\w*)', src), [])


if __name__ == '__main__':
    unittest.main()
