# SPDX-License-Identifier: Apache-2.0
"""Compile both candidate RPMsg roles and execute the read-only diagnostic.

Requires Python, a host C compiler, CMake, GNU Make, and Kconfiglib. Supply the exact
Team and NuttX trees with the two candidate patches already applied.
"""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

import kconfiglib


def read(root, name):
    return (root / name).read_text(encoding="utf-8")


def write(root, name, text):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")
    return path


def run(*argv):
    print("+", shlex.join(map(str, argv)), flush=True)
    subprocess.run(argv, check=True)


def config_block(text, symbol):
    pattern = rf"^config {symbol}\n(?:(?:\t[^\n]*|\n)*\n)"
    return re.search(pattern, text, re.MULTILINE).group()


def cmake_block(text, first_line):
    return first_line + text.split(first_line, 1)[1].split("endif()", 1)[0] + "endif()\n"



def check_make(tmp, team, kconfig, make_tool, expect_app, expect_ap):
    # Real Team files are included in full. Only the outer NuttX build
    # envelope is stubbed, so no SDK or target objects are required here.
    tmp.mkdir()
    inputs = {
        "app/bk7258/Makefile": "team-app.mk",
        "app/bk7258/Make.defs": "team-app.defs",
        "chips/bk7258/Make.defs": "team-chip.defs",
    }
    for relative, local in inputs.items():
        payload = (team / relative).read_bytes()
        (tmp / local).write_bytes(payload)
        print(f"GNU Make input {relative} SHA256={hashlib.sha256(payload).hexdigest()}",
              flush=True)

    write(tmp, "fixture-apps/Make.defs", "include team-app.defs\n")
    write(tmp, "fixture-apps/Application.mk", "# End of application envelope.\n")
    write(tmp, "armv8-m/Make.defs", "# End of architecture envelope.\n")
    (tmp / "fixture-sdk/include").mkdir(parents=True)
    # This is a Kconfig-resolved registration fixture. AP application
    # compilation with APP_AGENT belongs to the official CMake backend.
    config = tmp / "selected-config.mk"
    kconfig.write_config(str(config), save_old=False)
    print(config.read_text(encoding="utf-8").rstrip(), flush=True)

    probe = write(
        tmp, "probe.mk",
        "APPDIR := fixture-apps\n"
        "TOPDIR := .\n"
        "DELIM := /\n"
        "BK7258_SDK_DIR := fixture-sdk\n"
        "include selected-config.mk\n"
        "include team-app.mk\n"
        "include team-chip.defs\n"
        ".PHONY: check\n"
        "check:\n"
        "\t@echo MAKE_CHECK_EXECUTED=yes\n"
        "\t$(info PROGNAME=$(strip $(PROGNAME)))\n"
        "\t$(info MAINSRC=$(strip $(MAINSRC)))\n"
        "\t$(info BK7258_AP_BASE_CSRCS=$(strip $(BK7258_AP_BASE_CSRCS)))\n"
        "\t$(info BK7258_CP_CSRCS=$(strip $(BK7258_CP_CSRCS)))\n"
        "\t$(info CONFIGURED_APPS=$(strip $(CONFIGURED_APPS)))\n",
    )
    command = [make_tool, "--no-print-directory", "-f", probe.name, "check"]
    print(f"+ cwd={tmp} {shlex.join(command)}", flush=True)
    result = subprocess.run(command, cwd=tmp, capture_output=True, text=True,
                            encoding="utf-8", errors="replace", check=False)
    print(result.stdout, end="", flush=True)
    print(result.stderr, end="", flush=True)
    result.check_returncode()
    values = dict(line.split("=", 1) for line in result.stdout.splitlines() if "=" in line)
    assert values["MAKE_CHECK_EXECUTED"] == "yes"
    programs = values["PROGNAME"].split()
    sources = values["MAINSRC"].split()
    ap_sources = values["BK7258_AP_BASE_CSRCS"].split()
    cp_sources = values["BK7258_CP_CSRCS"].split()
    assert programs.count("bkmmcsd") == int(expect_app), programs
    assert sources.count("bk7258_mmcsd_main.c") == int(expect_app), sources
    assert ap_sources.count("bk7258_mmcsd_info.c") == int(expect_ap), ap_sources
    assert "bk7258_mmcsd_info.c" not in cp_sources, cp_sources
    if expect_app:
        assert programs.index("bkmmcsd") == sources.index("bk7258_mmcsd_main.c")
        assert "fixture-apps/system/bk7258" in values["CONFIGURED_APPS"].split()


def check_configs(tmp, team):
    app = read(team, "app/bk7258/Kconfig")
    chip = read(team, "chips/bk7258/Kconfig")
    board = read(team, "boards/bk7258/aidk_ai_toy/Kconfig")
    seeds = "boards/bk7258/aidk_ai_toy/configs/"
    cp = read(team, seeds + "app/defconfig")
    ap = read(team, seeds + "openvela_ap/defconfig")

    for seed in (cp, ap):
        assert "CONFIG_BK7258_BOARD_AIDK_AI_TOY=y" in seed
        assert "CONFIG_BK7258_USBMODE_RPMSG=y" in seed
    assert "CONFIG_SYSTEM_NSH=y" in cp and "CONFIG_NSH_BUILTIN_APPS=y" in cp
    assert "CONFIG_BK7258_AP_CORE=y" in ap and "CONFIG_BK7258_USBMODE=y" in ap
    assert "CONFIG_BK7258_AIDK_SD_NAND=y" in ap
    assert "select MMCSD_SDIO" in config_block(board, "BK7258_AIDK_SD_NAND")

    inputs = (
        "BK7258_BOARD_AIDK_AI_TOY", "BK7258_AP_CORE", "BK7258_RPTUN",
        "BK7258_USBMODE", "MMCSD_SDIO", "DISABLE_MOUNTPOINT", "SYSTEM_NSH",
        "NSH_BUILTIN_APPS",
    )
    kconfig_path = write(
        tmp, "Kconfig",
        "\n".join(f'config {name}\n\tbool "{name}"\n' for name in inputs)
        + config_block(chip, "BK7258_USBMODE_RPMSG")
        + config_block(chip, "BK7258_MMCSD_INFO")
        + config_block(app, "BK7258_APP_MMCSD_INFO"),
    )
    kconfig = kconfiglib.Kconfig(str(kconfig_path))
    chip_cmake = read(team, "chips/bk7258/CMakeLists.txt")
    app_cmake = read(team, "app/bk7258/CMakeLists.txt")
    make_tool = shutil.which("mingw32-make") or shutil.which("make")
    if make_tool is None:
        raise RuntimeError("GNU Make is required for the registration check")
    for index, (label, is_ap, route, sd, nsh, aidk, no_mount, expected) in enumerate([
        ("AIDK CP app", False, True, False, True, True, False, (2, 2)),
        ("AIDK AP openvela_ap", True, True, True, False, True, False, (2, 0)),
        ("AIDK AP with mountpoints disabled", True, True, True, False, True, True, (0, 0)),
        ("AIDK AP without MMCSD", True, True, False, False, True, False, (0, 0)),
        ("AIDK CP without RPMsg", False, False, False, True, True, False, (0, 0)),
        ("AIDK CP without NSH", False, True, False, False, True, False, (2, 0)),
        ("Other board", False, True, False, True, False, False, (0, 0)),
    ]):
        vals = (aidk, is_ap, route, is_ap, sd, no_mount, nsh, nsh)
        for key, value in zip(inputs, vals):
            kconfig.syms[key].set_value(2 if value else 0)
        kconfig.syms["BK7258_USBMODE_RPMSG"].set_value(2)
        resolved = tuple(
            kconfig.syms[name].tri_value
            for name in ("BK7258_MMCSD_INFO", "BK7258_APP_MMCSD_INFO")
        )
        assert resolved == expected, (label, resolved, expected)
        app_expected = "bkmmcsd;bk7258_mmcsd_main.c" if resolved[1] else ""
        ap_expected = "ap/bk7258_mmcsd_info.c" if is_ap and resolved[0] else ""
        script = write(
            tmp, "role.cmake",
            f"set(CONFIG_BK7258_MMCSD_INFO {resolved[0]})\n"
            f"set(CONFIG_BK7258_APP_MMCSD_INFO {resolved[1]})\n"
            f"set(CONFIG_BK7258_AP_CORE {int(is_ap)})\n"
            "function(nuttx_add_application)\n"
            "  cmake_parse_arguments(a \"\" \"NAME;SRCS;STACKSIZE;PRIORITY\" \"\" ${ARGN})\n"
            "  set(builtin \"${a_NAME};${a_SRCS}\" PARENT_SCOPE)\nendfunction()\n"
            + cmake_block(app_cmake, "if(CONFIG_BK7258_APP_MMCSD_INFO)\n")
            + cmake_block(chip_cmake, "if(CONFIG_BK7258_MMCSD_INFO AND CONFIG_BK7258_AP_CORE)\n")
            + f'if(NOT "${{builtin}}" STREQUAL "{app_expected}" OR\n'
              f'   NOT "${{BK7258_AP_BASE_SRCS}}" STREQUAL "{ap_expected}")\n'
              '  message(FATAL_ERROR "incorrect role registration")\nendif()\n',
        )
        run("cmake", "-P", script)
        check_make(tmp / f"make-role-{index}", team, kconfig, make_tool,
                   bool(app_expected), bool(ap_expected))
        print(f"PASS GNU Make {label}", flush=True)
        if index < 2:
            kconfig.syms["BK7258_MMCSD_INFO"].set_value(0)
            assert not kconfig.syms["BK7258_APP_MMCSD_INFO"].tri_value
            check_make(tmp / f"make-role-{index}-off", team, kconfig, make_tool,
                       False, False)
            kconfig.syms["BK7258_MMCSD_INFO"].unset_value()
            print(f"PASS GNU Make {label} with diagnostic disabled", flush=True)
        print(f"PASS Kconfig/CMake {label}: transport={resolved[0] != 0}, "
              f"builtin={resolved[1] != 0}, ap_worker_handler={bool(ap_expected)}", flush=True)


def compile_and_run(tmp, team, nuttx, cc):
    test_dir = Path(__file__).resolve().parent
    include = tmp / "include"
    for stub in [
        "nuttx/config.h", "nuttx/clock.h", "nuttx/irq.h", "nuttx/kthread.h",
        "nuttx/mutex.h", "nuttx/rpmsg/rpmsg.h", "nuttx/semaphore.h",
        "nuttx/signal.h", "nuttx/spinlock.h", "nuttx/fs/ioctl.h", "sys/statfs.h",
    ]:
        write(include, stub, '#include "bkmmcsd_mock.h"\n')
    write(include, "syslog.h", "#define LOG_INFO 6\n#define syslog(...) ((void)0)\n")
    for name in ("bk7258_usbmode.h", "bk7258_usbmode_rpmsg.h", "bk7258_mmcsd_info.h"):
        write(include, "arch/chip/" + name, read(team, "chips/bk7258/include/" + name))
    write(include, "arch/chip/bk7258_rptun.h",
          read(test_dir, "mocks/arch/chip/bk7258_rptun.h"))
    write(include, "nuttx/mmcsd.h", read(nuttx, "include/nuttx/mmcsd.h"))

    kernel = read(nuttx, "drivers/mmcsd/mmcsd_sdio.c")
    sd_probe = kernel.split("static int mmcsd_sdinitialize(FAR struct", 1)[-1]
    assert "SDIO_RECVR2(priv->dev, MMCSD_CMD2, priv->cid)" in sd_probe
    assert "priv->cache_valid = ret == OK;" in kernel
    assert re.search(r"priv->cache_valid\s*=\s*false;", kernel)
    impl = kernel.split("\nint mmcsd_get_cached_info(", 1)[1].split("\n#endif", 1)[0]
    cache_file = write(
        tmp, "cache.c",
        '#include "bkmmcsd_mock.h"\n#include <errno.h>\n#include <string.h>\n'
        "#include <nuttx/mmcsd.h>\nint mmcsd_get_cached_info(" + impl,
    )
    print("PASS fixed NuttX candidate retains SD CID and invalidates probe cache",
          flush=True)

    transport = team / "chips/bk7258/common/bk7258_usbmode_rpmsg.c"
    compile_flags = [
        cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror",
        "-DCONFIG_BK7258_USBMODE_RPMSG", "-DCONFIG_BK7258_USBMODE",
        "-DTEST_BK7258_RPTUN_CORE",
        "-DCONFIG_BK7258_USBMODE_RPMSG_PRIORITY=90",
        "-DCONFIG_BK7258_USBMODE_RPMSG_STACKSIZE=3072",
        "-I", str(include), "-I", str(test_dir),
    ]
    ap = "-DCONFIG_BK7258_AP_CORE"
    enabled = "-DCONFIG_BK7258_MMCSD_INFO"
    for role, flags in (("cp", []), ("ap", [ap])):
        run(*compile_flags, *flags, "-c", transport, "-o", tmp / f"disabled_{role}.o")
    print("PASS feature-off CP/AP strict compile", flush=True)
    objects = []
    for name, source, flags in [
        ("cp", transport, []),
        ("ap", transport, [ap, "-Dbk7258_usbmode_rpmsg_initialize=bk7258_usbmode_ap_initialize"]),
        ("stat", team / "chips/bk7258/ap/bk7258_mmcsd_info.c", [ap]),
        ("cli", team / "app/bk7258/bk7258_mmcsd_main.c", ["-Dmain=bkmmcsd_main"]),
        ("cache", cache_file, [ap]),
        ("mock", test_dir / "bkmmcsd_mock.c", []),
    ]:
        target = tmp / f"{name}.o"
        run(*compile_flags, enabled, *flags, "-c", source, "-o", target)
        objects.append(target)
    binary = tmp / ("bkmmcsd_host.exe" if os.name == "nt" else "bkmmcsd_host")
    run(cc, *objects, "-o", binary)
    run(binary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--team-source", type=Path, required=True)
    parser.add_argument("--nuttx-source", type=Path, required=True)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or "cc")
    args = parser.parse_args()
    team = args.team_source.resolve(strict=True)
    nuttx = args.nuttx_source.resolve(strict=True)
    for root, file in [
        (team, "chips/bk7258/common/bk7258_usbmode_rpmsg.c"),
        (nuttx, "drivers/mmcsd/mmcsd_sdio.c"),
    ]:
        print(root / file, hashlib.sha256((root / file).read_bytes()).hexdigest(),
              flush=True)
    with tempfile.TemporaryDirectory(prefix="bkmmcsd-host-") as temp:
        check_configs(Path(temp), team)
        compile_and_run(Path(temp), team, nuttx, args.cc)


if __name__ == "__main__":
    main()
