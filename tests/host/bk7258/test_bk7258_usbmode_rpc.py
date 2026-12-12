# SPDX-License-Identifier: Apache-2.0
"""Compile the production USBMODE RPMsg callbacks against the host shims."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    tests = Path(__file__).resolve().parent
    chip = tests.parents[2] / "chips" / "bk7258"
    with tempfile.TemporaryDirectory(prefix="bk7258-usbmode-rpc-") as tmp:
        out = Path(tmp)
        arch = out / "arch" / "chip"
        arch.mkdir(parents=True)
        for name in ("bk7258_usbmode_rpmsg.h", "bk7258_mmcsd_info.h"):
            shutil.copyfile(chip / "include" / name, arch / name)
        for role in ("cp", "ap"):
            exe = out / ("usbmode-" + role)
            defines = ["-DCONFIG_BK7258_USBMODE_RPMSG", "-DCONFIG_BK7258_MMCSD_INFO"]
            if role == "ap":
                defines.extend((
                    "-DCONFIG_BK7258_AP_CORE",
                    "-DCONFIG_BK7258_USBMODE",
                    "-DCONFIG_BK7258_USBMODE_RPMSG_PRIORITY=90",
                    "-DCONFIG_BK7258_USBMODE_RPMSG_STACKSIZE=3072",
                ))
            subprocess.run(
                [
                    os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
                    "-Werror", "-ffunction-sections", "-fdata-sections",
                    "-Wl,--gc-sections", "-pthread", *defines,
                    "-I", str(out), "-I", str(tests / "mocks"),
                    "-I", str(chip / "include"), "-I", str(chip / "common"), str(tests / "test_bk7258_usbmode_rpc.c"),
                    "-o", str(exe),
                ],
                check=True,
            )
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
