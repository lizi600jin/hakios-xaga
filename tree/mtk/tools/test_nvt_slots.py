"""Exercise the touch report reader with the loader's HLOG block layout."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


class TouchReports(unittest.TestCase):
    line = b"nvt: slots 1:2/956,923 all" + b" 0a" * 108 + b"\n"

    def read_log(self, body, trim=0):
        header = struct.pack("<II8Q", 0x474f4c48, 1, len(body), 0, 0, 0, 0, 0, 4096, sum(body))
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "logbook.bin"
            log.write_bytes(header.ljust(4096, b"\0") + body[:len(body) - trim])
            return subprocess.run(
                [sys.executable, "-I", str(Path(__file__).with_name("nvt-slots.py")), str(log)],
                capture_output=True, text=True,
            )

    def test_short_record(self):
        result = self.read_log(self.line)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("1 reports", result.stdout)
        self.assertIn("1:2/956,923", result.stdout)
        self.assertIn("[107]", result.stdout)

    def test_final_report_of_long_record(self):
        result = self.read_log(self.line + b"other messages\n" * 350 + self.line)
        self.assertIn("2 reports", result.stdout)

    def test_truncated_body(self):
        result = self.read_log(self.line, trim=1)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("truncated HLOG body", result.stderr)
        self.assertNotIn("Traceback", result.stderr)


if __name__ == "__main__":
    unittest.main()
