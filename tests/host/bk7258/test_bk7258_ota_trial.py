# SPDX-License-Identifier: Apache-2.0
"""Exercise the real CP trial policy and flash adapter with a resolved CP config."""

import argparse
import hashlib
import os
from pathlib import Path
import shlex
import subprocess


CONFIG_FLAGS = (
    "OTA", "AP_CONTROL", "AP_SUPERVISOR", "OTA_AUTO_CONFIRM",
    "OTA_CONFIRM_POLICY_NETWORK",
)
CONFIG_NUMBERS = (
    "AP_SUPERVISOR_PRIORITY", "AP_SUPERVISOR_POLL_MS",
    "AP_HEALTH_PROBE_TIMEOUT_MS", "OTA_TRIAL_PRIORITY",
    "OTA_TRIAL_STACKSIZE", "OTA_TRIAL_POLL_MS", "OTA_TRIAL_STABLE_MS",
    "OTA_TRIAL_TIMEOUT_MS", "OTA_TRIAL_HEALTH_MAX_AGE_MS",
    "OTA_TRIAL_CONFIRM_TIMEOUT_MS",
)
SCENARIOS = ("rejoin", "timeout", "generation", "between", "stalled-policy",
             "before-ap")


def logged_run(command, path):
    with path.open("x", encoding="utf-8") as log:
        log.write("$ " + shlex.join(map(str, command)) + "\n")
        log.flush()
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                timeout=60, check=False)
        log.write(f"exit={result.returncode}\n")
    print(path.read_text(encoding="utf-8"), end="", flush=True)
    return result.returncode == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    config = args.config.read_bytes()
    print(f"{args.config}: SHA256={hashlib.sha256(config).hexdigest()}", flush=True)
    values = dict(line.split("=", 1) for line in config.decode().splitlines()
                  if line.startswith("CONFIG_BK7258_"))
    defines = []
    for symbol in CONFIG_FLAGS:
        key = f"CONFIG_BK7258_{symbol}"
        if values.get(key) != "y":
            parser.error(f"{key}=y required")
        defines.append(f"-D{key}=1")
    for symbol in CONFIG_NUMBERS:
        key = f"CONFIG_BK7258_{symbol}"
        defines.append(f"-D{key}={int(values[key])}")

    tests = Path(__file__).resolve().parent
    repo = tests.parents[2]
    chip = repo / "chips/bk7258"
    board = repo / "boards/bk7258/common"
    args.output.mkdir(mode=0o700)
    (args.output / "cp.config").write_bytes(config)
    headers = args.output / "include/arch/chip"
    headers.mkdir(parents=True)
    (headers / "bk7258_amp.h").symlink_to(chip / "include/bk7258_amp.h")
    binary = (args.output / "run-trial").resolve()
    command = [
        *shlex.split(os.environ.get("CC", "cc")),
        "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2", "-pthread",
        "-fno-pie", "-no-pie", "-fsanitize=address,undefined",
        "-fno-omit-frame-pointer", "-DTICK2MSEC(ticks)=(ticks)",
        "-DINVALID_PROCESS_ID=-1", *defines,
        "-I", args.output / "include", "-I", tests / "mocks",
        "-I", chip / "include", "-I", chip / "cp", "-I", board / "include",
        "-include", "bk7258_ota_trial.h",
        tests / "test_bk7258_ota_confirmation.c",
        chip / "cp/bk7258_ota_boot_control.c", board / "src/bk7258_ota_trial.c",
        "-o", binary,
    ]
    if not logged_run(command, args.output / "compile.log"):
        return 1

    results = [logged_run([binary], args.output / "legacy.log")]
    for scenario in SCENARIOS:
        results.append(logged_run([binary, scenario], args.output / f"{scenario}.log"))
    return 0 if all(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
