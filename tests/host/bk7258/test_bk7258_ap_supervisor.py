# SPDX-License-Identifier: Apache-2.0
"""Run the CP supervisor against simulated shared memory and deterministic time."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile


def main():
    tests = Path(__file__).resolve().parent
    chip = tests.parents[2] / "chips" / "bk7258"
    config = (
        "BK7258_AP_CONTROL",
        "BK7258_AP_SUPERVISOR",
        "BK7258_USBMODE_RPMSG",
        "BK7258_MMCSD_INFO",
        "BK7258_AP_SUPERVISOR_SUSPECT_MS=1000",
        "BK7258_AP_SUPERVISOR_TIMEOUT_MS=2500",
        "BK7258_AP_SUPERVISOR_POLL_MS=250",
        "BK7258_AP_SUPERVISOR_PRIORITY=200",
        "BK7258_AP_SUPERVISOR_WORKER_STACKSIZE=4096",
        "BK7258_AP_HEALTH_PROBE_INTERVAL_MS=500",
        "BK7258_AP_HEALTH_PROBE_TIMEOUT_MS=750",
    )
    with tempfile.TemporaryDirectory(prefix="bk7258-supervisor-") as temp:
        out = Path(temp)
        headers = out / "arch" / "chip"
        headers.mkdir(parents=True)
        for name in ("bk7258_amp.h", "bk7258_rptun.h", "bk7258_mmcsd_info.h",
                     "bk7258_usbmode_rpmsg.h", "bk7258_usbmode.h"):
            shutil.copyfile(chip / "include" / name, headers / name)

        source = chip / "cp" / "bk7258_ap_supervisor.c"
        # Preserve a compiler memory barrier on the host. The test makes
        # no claims about hardware ordering or physical IRQ delivery.
        arm_dmb = '__asm volatile ("dmb sy" ::: "memory");'
        host_dmb = '__asm volatile ("" ::: "memory");'
        production = source.read_text(encoding="utf-8")
        assert arm_dmb in production
        (out / source.name).write_text(
            production.replace(arm_dmb, host_dmb), encoding="utf-8"
        )

        executable = out / "supervisor"
        subprocess.run(
            [
                *shlex.split(os.environ.get("CC", "cc")),
                "-std=gnu11", "-pthread", "-Wall", "-Wextra", "-Werror",
                "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                *[f"-DCONFIG_{symbol}" for symbol in config],
                "-I", str(out), "-I", str(tests / "mocks"),
                "-I", str(chip / "cp"), "-I", str(chip / "common"),
                str(tests / "test_bk7258_ap_supervisor.c"),
                str(chip / "cp" / "bk7258_ap_recovery_policy.c"),
                "-o", str(executable),
            ],
            check=True,
        )
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
