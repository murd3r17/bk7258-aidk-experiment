# SPDX-License-Identifier: Apache-2.0
"""Run each guarded storage transaction in a fresh temporary directory."""

from pathlib import Path
import subprocess
import sys
import tempfile


SCENARIOS = (
    "pending-request", "pending-direct-commit", "unreachable-request",
    "busy-request", "pending-resume", "unreachable-resume",
    "pending-config", "unreachable-config",
    "pending-response-existing", "pending-response-absent",
    "pending-volume-existing", "pending-volume-absent",
)

if __name__ == "__main__":
    executable = Path(sys.argv[1]).resolve()
    for scenario in SCENARIOS:
        with tempfile.TemporaryDirectory(prefix=f"bk7258-reset-{scenario}-") as root:
            subprocess.run([executable, scenario, root], check=True, timeout=15)
