# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class CounterTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="bksec-host-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.runner = Path(cls.temp.name) / "bksec"
        here = Path(__file__).resolve().parent
        team = here.parents[2]
        command = [
            os.environ.get("CC", "cc"),
            "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", str(team / "app/bk7258"),
            "-I", str(team / "chips/bk7258/bk_idk"),
            str(here / "bksec_counter_mock.c"),
            "-o", str(cls.runner),
        ]
        print("HOST BUILD", " ".join(command), flush=True)
        subprocess.run(command, check=True)

    def scenario(self, case):
        result = subprocess.run(
            [self.runner, case], capture_output=True, text=True, check=True
        )
        print(result.stdout, end="", flush=True)
        self.assertIn(f"TEST {case} passed", result.stdout)
        return result.stdout

    def test_zero(self):
        output = self.scenario("zero")
        self.assertIn("counter=0 raw=" + "00" * 4, output)
        self.assertIn("popcount=0 raw=" + "00" * 64, output)

    def test_ones(self):
        output = self.scenario("ones")
        self.assertIn("counter=32 raw=" + "ff" * 4, output)
        self.assertIn("popcount=512 raw=" + "ff" * 64, output)

    def test_little_endian(self):
        output = self.scenario("endian")
        self.assertIn("counter=10 raw=ff030001", output)
        self.assertIn("popcount=3 raw=81000000" + "00" * 59 + "80", output)

    def test_gap_ends_bl1_prefix(self):
        self.assertIn("counter=3 raw=17000080", self.scenario("broken"))

    def test_mask_in_last_word(self):
        output = self.scenario("mask")
        bl2 = next(line for line in output.splitlines() if line.startswith("BKSEC BL2"))
        self.assertIn("status=masked permission=0 mask=3", bl2)
        self.assertNotIn("raw=", bl2)
        self.assertNotIn("popcount=", bl2)

    def test_permission_in_last_word(self):
        self.scenario("denied")

    def test_hardware_access_denied(self):
        self.scenario("permission-fault")

    def test_read_only_permission_is_valid(self):
        self.assertIn("status=ok permission=3 mask=0", self.scenario("readonly"))

    def test_length(self):
        self.scenario("length")

    def test_controller_fault_does_not_return_partial_data(self):
        self.scenario("controller")

    def test_controller_initialization_failure(self):
        self.scenario("init")

    def test_controller_busy(self):
        self.scenario("busy")

    def test_unrelated_item_forbidden(self):
        self.scenario("other-field")

    def test_cli_rejects_other_arguments(self):
        self.assertIn("usage: bksec counter", self.scenario("usage"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
