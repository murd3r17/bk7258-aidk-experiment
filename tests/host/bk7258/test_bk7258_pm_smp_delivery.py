# SPDX-License-Identifier: Apache-2.0
"""Check the production PM and mailbox dispatch against fixed NuttX delivery."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


NUTTX = "892be7ba7dc468f11f32eade4c553cc76b0219c3"


def section(path, start, end):
    text = path.read_text(encoding="utf-8")
    first = text.index(start)
    line_start = text.rfind("\n", 0, first) + 1
    return text[line_start:text.index(end, first)]


def without_arm_barriers(code):
    return re.sub(r'__asm volatile \("[^"]+"(?: ::: "memory")?\);', ";", code)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("nuttx", type=Path, help="fixed NuttX checkout")
    args = parser.parse_args()
    if subprocess.check_output(
        ["git", "-C", str(args.nuttx), "rev-parse", "HEAD"], text=True
    ).strip() != NUTTX:
        parser.error(f"this test requires NuttX {NUTTX}")
    subprocess.run(
        ["git", "-C", str(args.nuttx), "diff", "--quiet", "HEAD", "--",
         "sched/sched/sched.h"],
        check=True,
    )

    tests = Path(__file__).resolve().parent
    chip = tests.parents[2] / "chips" / "bk7258"
    deliver = section(
        args.nuttx / "sched/sched/sched.h",
        "static inline_function bool\nnxsched_deliver_task",
        "static inline_function int nxsched_select_cpu",
    )
    publish = section(chip / "ap/bk7258_pm_coord_ap.c",
                      "static bool bk7258_pm_ap_publish_wfi(",
                      "static void bk7258_pm_ap_deep_wfi(")
    pm = section(
        chip / "ap/bk7258_pm_coord_ap.c",
        "bk7258_pm_ap_ipi_kick(int cpu)",
        "void bk7258_pm_ap_idle",
    )
    rx = section(
        chip / "ap/bk7258_ap_ipi.c", "  if (type == BK7258_AP_IPI_COMMAND_SMP)", "\n#endif"
    )
    # The real weak symbol is linked for this profile. This variable avoids
    # the host compiler treating the generated function address as constant.
    rx = rx.replace("bk7258_pm_ap_ipi_kick != NULL", "g_pm_is_linked")
    send = section(chip / "ap/bk7258_ap_ipi.c",
                   "static int bk7258_ap_ipi_send_smp_internal(",
                   "void bk7258_ap_ipi_mark_scheduler_online(")
    health = section(chip / "ap/bk7258_ap_health.c",
                     "static void bk7258_ap_health_check_ipi(", "\n#endif")
    retry = section(chip / "common/bk7258_rptun_mbox.c",
                    "static void bk7258_rptun_mbox_retry_pm_peer_release(void)",
                    "\n#endif")
    harness = Path(__file__).with_suffix(".c").read_text(encoding="utf-8")
    program = (harness.replace("@DELIVER@", deliver)
               .replace("@PM@", publish + without_arm_barriers(pm))
               .replace("@RETRY@", retry)
               .replace("@SEND@", without_arm_barriers(send))
               .replace("@HEALTH@", health)
               .replace("@RX@", without_arm_barriers(rx)))
    with tempfile.TemporaryDirectory(prefix="bk7258-pm-ipi-") as temp:
        source = Path(temp) / "test.c"
        executable = Path(temp) / "test"
        source.write_text(program, encoding="utf-8")
        subprocess.run(
            [*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11",
             "-Wall", "-Wextra", "-Werror", "-I", str(tests / "mocks"),
             "-I", str(chip / "common"), str(source), "-o", str(executable)],
            check=True,
        )
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
