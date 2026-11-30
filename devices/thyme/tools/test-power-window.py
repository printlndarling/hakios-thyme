#!/usr/bin/env python3
"""Verify that the power-window report uses paired online CPU counters."""

from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

TOOL = Path(__file__).with_name("power-window.py")
FIRST = """0
power_snapshot 1 10000000000 10000100000
cpu_ticks 0 4294967294 20 30 0
cpu_ticks 1 40 50 60 0
cpu_running 0 2 1
cpu_running 1 5 1
sysctl kern.hakios.thermal_hottest 450
sysctl kern.hakios.battery_temperature_c -273
"""
LAST = """power_snapshot 1 20000000000 20000200000
cpu_ticks 0 2 22 34 0
cpu_ticks 1 41 51 68 0
cpu_running 0 2 1
cpu_running 1 5 1
sysctl kern.hakios.thermal_hottest 447
sysctl kern.hakios.battery_temperature_c 27
"""


class PowerWindowTest(unittest.TestCase):
    def run_pair(self, last, first=FIRST):
        with TemporaryDirectory() as temporary:
            paths = [Path(temporary, f"{name}.txt") for name in ("first", "last")]
            for path, content in zip(paths, (first, last)):
                path.write_text(content)
            return subprocess.run([sys.executable, TOOL, *paths], capture_output=True, text=True, timeout=5)

    def test_reports_wrapped_ticks_and_unknown_battery(self):
        result = self.run_pair(LAST)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("10.000000 s", result.stdout)
        self.assertRegex(result.stdout, r"all\s+25\.0%\s+15\.0%\s+60\.0%\s+0\.0%")
        self.assertIn("-1.80 °C/min", result.stdout)
        self.assertIn("Battery sensor: unavailable", result.stdout)

    def test_refuses_incomplete_or_unstable_cpu_coverage(self):
        for old, new in (
            ("cpu_running 1 5 1", "cpu_running unavailable"),
            ("cpu_running 1 5 1", "cpu_running 1 5 0"),
            ("cpu_running 1 5 1", "cpu_running 1 6 1"),
            ("cpu_ticks 1 41 51 68 0", "cpu_ticks 1 40 50 60 0"),
        ):
            with self.subTest(new=new):
                result = self.run_pair(LAST.replace(old, new))
                self.assertEqual(result.returncode, 1)
                self.assertIn("CPU", result.stderr)
                self.assertEqual(result.stdout, "")

    def test_refuses_overlapping_or_concatenated_snapshots(self):
        for last in (LAST.replace("20000000000", "10000050000"), LAST + LAST):
            with self.subTest(last=last):
                self.assertEqual(self.run_pair(last).returncode, 1)


if __name__ == "__main__":
    unittest.main()
