"""The plugin's motion server reads the Switch 2 Pro mode's reports as the
firmware builds them (ns2pro_dump, from core/src/ns2pro.c): raw motion in
report 0x05, and in 0x09 the orientation block it turns into a gyro."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import types
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[1]
ACC = (0.25, -1.0, 0.5)
GYR = (40.0, -75.0, 120.0)


def load_backend():
    decky = types.ModuleType("decky")
    decky.logger = Mock()
    spec = importlib.util.spec_from_file_location("test_decky_ns2pro_backend", ROOT / "decky-plugin" / "main.py")
    backend = importlib.util.module_from_spec(spec)
    with patch.dict(sys.modules, {"decky": decky}):
        spec.loader.exec_module(backend)
    return backend


class Ns2ProMotion(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.backend = load_backend()
        out = subprocess.run([str(ROOT / "test" / "ns2pro_dump")], check=True, capture_output=True, text=True).stdout
        cls.reports = [bytes.fromhex(line) for line in out.split()]

    def close(self, got, want, tol):
        for g, w in zip(got, want):
            self.assertAlmostEqual(g, w, delta=tol)

    def test_report05(self):
        acc, gyr = self.backend.motion_from_report("switch2_pro", self.reports[0])
        self.close(acc, ACC, 0.001)
        self.close(gyr, GYR, 0.1)

    def test_report09(self):
        state = {}
        got = [self.backend.motion_from_report("switch2_pro", r, state) for r in self.reports[1:]]
        self.assertIsNone(got[0])   # the first orientation only starts the count
        self.assertGreater(len(got), 20)
        for acc, gyr in got[1:]:
            self.close(acc, ACC, 0.001)
            self.close(gyr, GYR, 0.1)


if __name__ == "__main__":
    unittest.main()
