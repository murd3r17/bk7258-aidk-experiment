# SPDX-License-Identifier: Apache-2.0
"""Exercise snapshot atomicity on generated data, separate from G7-D1 evidence."""
import argparse
from pathlib import Path
import shutil
import tempfile

import test_g8e_kvdb_snapshot as snapshot


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workspace", type=Path, required=True)
    workspace = parser.parse_args().workspace.resolve()
    snapshot.verify_dependencies(workspace)
    with tempfile.TemporaryDirectory(prefix="bk7258-kvdb-synthetic-") as name:
        root = Path(name)
        exe, model = snapshot.compile_probe(workspace, root)
        seed = root / "generated"
        (seed / "sd").mkdir(parents=True)
        (seed / "cpdata").mkdir()
        (seed / "sd/shaniu.db").touch()
        snapshot.run(exe, seed, "no-lease")
        snapshot.run(exe, seed, "seed")
        if snapshot.run(exe, seed, "read").stdout.strip() != "+++":
            raise ValueError("generated legacy database did not round trip")
        count = snapshot.exercise(exe, root, seed, "initial-import")
        committed = root / "committed"
        shutil.copytree(seed, committed)
        snapshot.run(exe, committed, "prime")
        count += snapshot.exercise(exe, root, committed, "overwrite-inactive")
        old = committed / "cpdata/shaniu/kvdb-v1/state0.db"
        new = root / "overwrite-inactive-completed/cpdata/shaniu/kvdb-v1/state1.db"
        blocks = snapshot.exercise_littlefs(model, root, old, new)
        print(f"SYNTHETIC_PASS vfs={count} littlefs={blocks}")


if __name__ == "__main__":
    main()
