# SPDX-License-Identifier: Apache-2.0
"""Cut the real BK7258 snapshot and fixed UnQLite at I/O boundaries."""

import argparse
from collections import Counter
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

REVISIONS = {
    "frameworks/system/utils": "5e582301ffa1401d1e48d49cea46edeba97b822e",
    "external/unqlite/unqlite": "25731ab0e2a4aa119df1329f799cd571a794720c",
    "nuttx": "892be7ba7dc468f11f32eade4c553cc76b0219c3",
    "nuttx/fs/littlefs/littlefs": "b97ad1f437c3fa3128ca2d70b8317c1207c90ac9",
}
ARCHIVE_SHA256 = "fa08feb1481592e5a373b52afe34a9dbedd670a0a7e43fb5298f3165a0a317e1"
PERSIST_WRAPPERS = ("init", "uninit", "get", "set", "delete", "list", "commit")
PROBE_WRAPPERS = ("write", "close", "lseek", "fsync", "fdatasync", "rename", "unqlite_commit")


def verify_dependencies(workspace):
    for name, revision in REVISIONS.items():
        found = subprocess.check_output(
            ["git", "-C", workspace / name, "rev-parse", "HEAD"], text=True
        ).strip()
        if found != revision:
            raise ValueError(f"{name} expected {revision}, got {found}")
        paths = ["fs/fatfs", "fs/littlefs", "fs/rpmsgfs",
                 "libs/libc/misc/lib_crc32.c"] if name == "nuttx" else ["."]
        subprocess.run(
            ["git", "-C", workspace / name, "diff", "--quiet", "HEAD", "--", *paths],
            check=True,
        )


def compile_probe(workspace, output):
    tests = Path(__file__).resolve().parent
    app = tests.parents[2] / "app" / "bk7258"
    utils = workspace / "frameworks/system/utils"
    unqlite = workspace / "external/unqlite/unqlite"
    nuttx = workspace / "nuttx"
    include = output / "include/nuttx"
    include.mkdir(parents=True)
    shutil.copyfile(nuttx / "include/nuttx/crc32.h", include / "crc32.h")
    (include / "compiler.h").write_text("#define FAR\n", encoding="ascii")
    flags = [
        os.environ.get("CC", "cc"), "-std=gnu11", "-O2", "-g", "-pthread",
        "-ffunction-sections", "-fdata-sections", "-D_GNU_SOURCE", "-DFAR=",
        "-DCONFIG_BK7258_KVDB_ATOMIC_SNAPSHOT=1", "-DCONFIG_KVDB=1", "-DCONFIG_KVDB_DIRECT=1",
        '-DBK7258_KVDB_CP_ROOT="cpdata"', '-DCONFIG_KVDB_PERSIST_PATH="sd/shaniu.db"',
        "-I", output / "include", "-I", utils / "include", "-I", tests / "mocks",
        "-I", utils / "kvdb", "-I", unqlite, "-I", app,
    ]
    chip = tests.parents[2] / "chips" / "bk7258"
    arch = output / "include/arch/chip"
    arch.mkdir(parents=True)
    shutil.copyfile(chip / "include/bk7258_kvdb_backend.h",
                    arch / "bk7258_kvdb_backend.h")
    strict = [
        chip / "ap/bk7258_kvdb_link.c",
        tests / "test_g8e_kvdb_snapshot.c",
        app / "bk7258_kvdb_snapshot.c",
        app / "bk7258_kvdb_backend.c",
    ]
    objects = []
    for source in strict:
        obj = output / (source.stem + ".o")
        subprocess.run([*flags, "-Wall", "-Wextra", "-Werror",
                        "-c", source, "-o", obj], check=True)
        objects.append(obj)

    crypto = workspace / "apps/crypto/mbedtls/mbedtls"
    exe = output / "probe"
    subprocess.run([
        *flags, "-include", "stdbool.h", "-I", crypto / "include", *objects,
        utils / "kvdb/backend.c", utils / "kvdb/direct.c", utils / "kvdb/common.c",
        unqlite / "unqlite.c", nuttx / "libs/libc/misc/lib_crc32.c",
        app / "bk7258_provision_store.c", crypto / "library/sha256.c",
        crypto / "library/platform_util.c", "-Wl,--gc-sections",
        *(f"-Wl,--wrap=kvdb_persist_{name}" for name in PERSIST_WRAPPERS),
        *(f"-Wl,--wrap={name}" for name in PROBE_WRAPPERS),
        "-o", exe,
    ], check=True)
    fs = nuttx / "fs/littlefs/littlefs"
    model_obj = output / "snapshot-littlefs.o"
    redirects = ("open", "close", "fstat", "read", "write", "fsync", "unlink", "rename")
    subprocess.run(
        [*flags, "-Wall", "-Wextra", "-Werror",
         # glibc fortified inline calls bypass these host-only redirects.
         "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=0",
         *(f"-D{name}=g8e_lfs_{name}" for name in redirects),
         "-c", app / "bk7258_kvdb_snapshot.c", "-o", model_obj],
        check=True,
    )
    model = output / "littlefs"
    subprocess.run(
        [*flags, "-I", fs, model_obj, tests / "test_g8e_kvdb_littlefs.c",
         fs / "lfs.c", fs / "lfs_util.c", nuttx / "libs/libc/misc/lib_crc32.c",
         "-o", model],
        check=True,
    )
    return exe, model


def run(exe, directory, *args, status=0):
    result = subprocess.run([exe, *args], cwd=directory, capture_output=True,
                            text=True, timeout=10)
    if result.returncode != status:
        raise ValueError(f"{args}: expected {status}, got {result}")
    return result


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def exercise(exe, root, seed, label):
    original = digest(seed / "sd/shaniu.db")
    completed = root / f"{label}-completed"
    shutil.copytree(seed, completed)
    observed = run(exe, completed, "reset", "0", "none")
    assert run(exe, completed, "read").stdout.strip() == "--+"
    assert digest(completed / "sd/shaniu.db") == original
    events = [line.split()[1] for line in observed.stderr.splitlines()]
    assert all(kind in events for kind in PROBE_WRAPPERS), events
    print(f"{label}: actions={dict(Counter(events))}")
    for index, name in enumerate(events, start=1):
        for mode in ("before", "after", "torn") if name == "write" else ("before", "after"):
            case = root / f"{label}-{index}-{mode}"
            shutil.copytree(seed, case)
            run(exe, case, "reset", str(index), mode, status=77)
            state = run(exe, case, "read").stdout.strip()
            if state not in {"+++", "--+"}:
                raise ValueError(f"{label} {index} {name} {mode}: partial state {state}")
            if digest(case / "sd/shaniu.db") != original:
                raise ValueError("legacy database changed")
            print(f"{label} {index} {name} {mode} recovered={state}")
    return len(events) * 2 + events.count("write")


def exercise_littlefs(model, root, old, new):
    golden = root / "littlefs-prime.img"
    completed = root / "littlefs-completed.img"
    run(model, root, "prime", str(golden), str(old), str(new))
    shutil.copyfile(golden, completed)
    baseline = run(model, root, "update", str(completed), str(old), str(new), "0", "none")
    assert run(model, root, "read", str(completed), str(old), str(new)).stdout.strip() == "new"
    events = [line.split()[1] for line in baseline.stderr.splitlines()]
    assert {"prog", "erase", "sync"}.issubset(events), events
    print(f"littlefs: actions={dict(Counter(events))}")
    cases = 0
    for index, name in enumerate(events, start=1):
        for mode in ("before", "after", "torn") if name in {"prog", "erase"} else ("before", "after"):
            image = root / "littlefs-current.img"
            shutil.copyfile(golden, image)
            run(model, root, "update", str(image), str(old), str(new), str(index), mode, status=77)
            recovered = run(model, root, "read", str(image), str(old), str(new)).stdout.strip()
            if recovered not in {"old", "new"}:
                raise ValueError(f"littlefs {index} {name} {mode}: {recovered}")
            print(f"littlefs {index} {name} {mode} recovered={recovered}")
            cases += 1
    return cases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workspace", type=Path, required=True)
    parser.add_argument("--archive", type=Path, required=True)
    args = parser.parse_args()
    if digest(args.archive) != ARCHIVE_SHA256:
        parser.error("G7-D1 archive hash differs from the frozen archive")
    verify_dependencies(args.workspace)
    try:
        with tempfile.TemporaryDirectory(prefix="bk7258-g8e-kvdb-") as name:
            root = Path(name)
            exe, model = compile_probe(args.workspace, root)
            seed = root / "legacy"
            (seed / "sd").mkdir(parents=True)
            (seed / "cpdata").mkdir()
            shutil.copyfile(args.archive, seed / "sd/shaniu.db")
            run(exe, seed, "no-lease")
            run(exe, seed, "seed")
            assert run(exe, seed, "read").stdout.strip() == "+++"
            count = exercise(exe, root, seed, "initial-import")
            committed = root / "committed"
            shutil.copytree(seed, committed)
            run(exe, committed, "prime")
            count += exercise(exe, root, committed, "overwrite-inactive")
            prior = committed / "cpdata/shaniu/kvdb-v1/state0.db"
            updated = root / "overwrite-inactive-completed/cpdata/shaniu/kvdb-v1/state1.db"
            block_count = exercise_littlefs(model, root, prior, updated)
            print(f"{count} VFS/pager and {block_count} LittleFS interruptions: complete old or new state")
    finally:
        if digest(args.archive) != ARCHIVE_SHA256:
            raise RuntimeError("G7-D1 archive changed")
    print(f"archive_unchanged_sha256={ARCHIVE_SHA256}")


if __name__ == "__main__":
    main()
