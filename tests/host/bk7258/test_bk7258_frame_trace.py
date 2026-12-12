# SPDX-License-Identifier: Apache-2.0
"""Cross-check BKVF bytes from the D trace driver with the maintained decoder."""

import argparse
import importlib.util
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


FS = """
#include <stddef.h>
#include <sys/types.h>
#define FAR
struct file { int f_oflags; off_t f_pos; void *f_priv; };
struct file_operations
{
  int (*open)(struct file *);
  int (*close)(struct file *);
  ssize_t (*read)(struct file *, char *, size_t);
};
int register_driver(const char *, const struct file_operations *, mode_t, void *);
"""

KMALLOC = """
#include <stddef.h>
#define FAR
void *kmm_malloc(size_t);
void *kmm_zalloc(size_t);
void kmm_free(void *);
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--decoder", required=True, type=Path,
                        help="project decode_bkvf.py")
    parser.add_argument("--serial-extractor", type=Path, help="project extract_bkvf_serial.py")
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location("bkvf_decoder", args.decoder)
    decoder = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(decoder)

    tests = Path(__file__).resolve().parent
    app = tests.parents[2] / "app" / "bk7258"
    with tempfile.TemporaryDirectory(prefix="bk7258-frame-trace-") as temp:
        out = Path(temp)
        (out / "nuttx" / "fs").mkdir(parents=True)
        (out / "nuttx" / "fs" / "fs.h").write_text(FS, encoding="ascii")
        (out / "nuttx" / "kmalloc.h").write_text(KMALLOC, encoding="ascii")
        exe = out / "test"
        flags = [
            *shlex.split(os.environ.get("CC", "cc")),
            "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-pthread",
            "-no-pie", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-DCONFIG_BK7258_VISION_FRAME_TRACE_EXPORT=1",
            "-I", str(out), "-I", str(tests / "mocks"), "-I", str(app),
        ]
        cli = out / "cli.o"
        subprocess.run(
            [*flags, "-Dmain=bkvision_main", "-c",
             str(app / "bk7258_vision_main.c"), "-o", str(cli)], check=True,
        )
        subprocess.run(
            [*flags, str(tests / "test_bk7258_frame_trace.c"),
             str(app / "bk7258_vision_frame_trace.c"),
             str(app / "bk7258_vision_core.c"), str(cli), "-o", str(exe)],
            check=True,
        )
        first, second = out / "first.bkvf", out / "second.bkvf"
        receipt = out / "serial.log"
        with receipt.open("w", encoding="ascii") as stream:
            subprocess.run([str(exe), str(first), str(second)],
                           stdout=stream, check=True)
        if args.serial_extractor is not None:
            reconstructed = out / "serial.bkvf"
            subprocess.run(
                [sys.executable, "-B", str(args.serial_extractor), str(receipt),
                 str(reconstructed), "--session", "00000033", "--sequence", "00000044"],
                check=True,
            )
            assert reconstructed.read_bytes() == second.read_bytes()
            print("AP published trace and CP serial reconstruction are byte-identical")
        before = decoder.decode(first.read_bytes())
        after = decoder.decode(second.read_bytes())

    assert (before["session"], before["request"], before["frames"],
            before["elapsed_ms"], before["omitted"]) == (0x11, 0x22, 3, 501, 1)
    assert before["records"] == [
        {"frame": 0, "sequence": 7, "ap_worker_us": 1000200},
        {"frame": 1, "sequence": 9, "ap_worker_us": None},
    ]
    assert (after["session"], after["request"], after["frames"],
            after["elapsed_ms"], after["omitted"]) == (0x33, 0x44, 513, 2000, 1)
    assert len(after["records"]) == 512
    assert after["records"][-1] == {"frame": 511, "sequence": 511,
                                    "ap_worker_us": 1511000}
    print("BKVF v1 producer-to-decoder, invalid timestamp and 512-mark ceiling: PASS")


if __name__ == "__main__":
    main()
