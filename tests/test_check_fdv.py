# SPDX-License-Identifier: MPL-2.0
"""Exercise the public receipt-grading CLI against the bundled encode."""
from pathlib import Path
import importlib.util
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
CHECKER = ROOT / "tools" / "check_fdv.py"
CLIP = ROOT / "example" / "assets" / "elyan.fdv"
# Known decoded-frame checksums for the repository's bundled 121-frame clip.
FIRST = "FDVCRC frame=0 fnv=58ec8842\n"
MIDDLE = "FDVCRC frame=60 fnv=b5b648ef\n"
SYNC = "FDVSYNC frames=121 fps=12 samples=222337 hz=22050\n"


class ReceiptChecks(unittest.TestCase):
    def run_checker(self, receipt=None, *options):
        with tempfile.TemporaryDirectory() as tmp:
            args = [sys.executable, str(CHECKER), str(CLIP)]
            if receipt is not None:
                log = Path(tmp) / "run.txt"
                log.write_text(receipt)
                args += ["--receipts", str(log)]
            return subprocess.run(args + list(options), capture_output=True, text=True)

    def test_host_only_decode_still_succeeds(self):
        result = self.run_checker()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("HOST frame=120 fnv=3ed49460", result.stdout)

    def test_requested_receipt_file_must_contain_a_frame_checksum(self):
        for receipt in ("", "0.01 boot complete\nFDV_SELFTEST_DONE\n", SYNC):
            with self.subTest(receipt=receipt):
                result = self.run_checker(receipt)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn("FDVCRC", result.stderr)

    def test_matching_frame_receipts_succeed_without_optional_sync(self):
        result = self.run_checker("0.01 " + FIRST + "5.0 " + MIDDLE)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("2/2 match", result.stdout)

    def test_mismatching_receipt_fails(self):
        result = self.run_checker(FIRST + "FDVCRC frame=60 fnv=00000000\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("MISMATCH", result.stdout)

    def test_frame_selection_does_not_skip_other_logged_checksums(self):
        result = self.run_checker(FIRST + "FDVCRC frame=60 fnv=00000000\n", "--frames", "0")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("MISMATCH", result.stdout)

    def test_matching_receipts_are_all_graded_with_a_frame_selection(self):
        result = self.run_checker(FIRST + MIDDLE, "--frames", "0")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("2/2 match", result.stdout)
        self.assertNotIn("HOST frame=60", result.stdout)

    def test_out_of_range_logged_frame_is_reported_without_a_traceback(self):
        result = self.run_checker(FIRST + "FDVCRC frame=121 fnv=00000000\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("out of range", result.stderr)
        self.assertNotIn("Traceback", result.stderr)

    def test_png_selection_stays_separate_from_receipt_comparisons(self):
        spec = importlib.util.spec_from_file_location("check_fdv", CHECKER)
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        with patch.object(checker, "write_png") as write_png:
            hashes = checker.decode_all(checker.load(CLIP), {0, 60}, "out_%d.png", {0})
        self.assertEqual(hashes, {0: 0x58EC8842, 60: 0xB5B648EF})
        self.assertEqual([call.args[0] for call in write_png.call_args_list], ["out_0.png"])


if __name__ == "__main__":
    unittest.main()
