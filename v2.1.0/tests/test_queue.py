"""SPSC ownership and bounded work backlog on slow CPUs."""
from pathlib import Path
import unittest

source = (Path(__file__).resolve().parents[1]/'controller/engine2.cpp').read_text()
cap, rest = source.split('void Engine::CapLoop()')[1].split('void Engine::WorkLoop()')
work = rest.split('void Engine::RenLoop')[0]

class QueueTests(unittest.TestCase):
    def test_only_consumer_pops(self):
        self.assertFalse('ringCap_.pop(' in cap)
        self.assertFalse('ringCable_.pop(' in work or 'ringTap_.pop(' in work)

    def test_stalled_work_discards_expired_frames(self):
        self.assertIn('IsExpired(in, GetTickCount64())', work)
        self.assertIn('IsExpired(out, GetTickCount64())', work)
        self.assertIn('IsExpired(f, GetTickCount64())', source.split('void Engine::RenLoop')[1])

    def test_no_stale_inference(self):
        self.assertTrue('ringCap_.depth()' in work.split('okRun = engine.Process')[0])

if __name__ == '__main__':
    unittest.main()
