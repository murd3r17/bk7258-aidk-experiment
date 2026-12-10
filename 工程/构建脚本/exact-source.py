#!/usr/bin/env python3
"""Fetch and verify only the commits in the exported AIDK manifest."""

import argparse
import concurrent.futures
import re
import subprocess
import xml.etree.ElementTree as ET
from pathlib import Path
from urllib.parse import urljoin


def git(directory, *args, timeout=300):
    return subprocess.run(
        ["git", "-C", str(directory), *args],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
    )


def fetch_exact(workspace, entry):
    path, revision, origin = entry
    git_dir = workspace / ".repo" / "projects" / f"{path}.git"
    try:
        if not git_dir.is_dir():
            return False, f"{path}: missing repo-managed Git directory"
        if git(git_dir, "cat-file", "-e", f"{revision}^{{commit}}").returncode == 0:
            return True, f"{path}: already has {revision}"
        response = git(git_dir, "fetch", "--no-tags", "--depth=1", origin, revision)
        if response.returncode:
            return False, f"{path}: {origin} {revision}\n{response.stdout.rstrip()}"
        actual = git(git_dir, "rev-parse", "FETCH_HEAD")
        if actual.returncode or actual.stdout.strip() != revision:
            return False, f"{path}: fetched a different commit: {actual.stdout.rstrip()}"
        return True, f"{path}: fetched {revision} from {origin}"
    except subprocess.TimeoutExpired:
        return False, f"{path}: fixed commit fetch timed out from {origin}"


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("project", type=Path, help="directory containing workspace and logs")
parser.add_argument("phase", choices=("fetch", "verify", "status"))
args = parser.parse_args()
workspace = args.project / "workspace"
logs = args.project / "logs"
selected = (logs / "selected-projects.txt").read_text().splitlines()
manifest = ET.parse(logs / "declared-manifest.xml").getroot()
default_remote = manifest.find("default").attrib["remote"]
remotes = {row.attrib["name"]: row.attrib["fetch"] for row in manifest.findall("remote")}
projects = {row.get("path", row.attrib["name"]): row for row in manifest.findall("project")}
manifest_origin = "https://github.com/open-vela/contest2026_135_yongwangzhiqian.git"

entries = []
for path in selected:
    row = projects[path]
    revision = row.get("revision", "")
    if re.fullmatch(r"[0-9a-f]{40}", revision) is None:
        raise SystemExit(f"{path}: selection contains an unfixed revision {revision!r}")
    base = urljoin(manifest_origin, remotes[row.get("remote", default_remote)])
    origin = f"{base.rstrip('/')}/{row.attrib['name']}.git"
    entries.append((path, revision, origin))

if args.phase == "fetch":
    failures = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        answers = (pool.submit(fetch_exact, workspace, entry) for entry in entries)
        for future in concurrent.futures.as_completed(list(answers)):
            passed, detail = future.result()
            print(detail, flush=True)
            failures += int(not passed)
    if failures:
        raise SystemExit(f"{failures} manifest projects still require fixed source objects")
elif args.phase == "status":
    for path, revision, _ in entries:
        git_dir = workspace / ".repo" / "projects" / f"{path}.git"
        exists = git_dir.is_dir() and git(git_dir, "cat-file", "-e", f"{revision}^{{commit}}").returncode == 0
        if not exists:
            print(f"{path}\t{revision}")
else:
    rows = ["commit\tpath\torigin"]
    for path, revision, origin in entries:
        result = git(workspace / path, "rev-parse", "HEAD")
        if result.returncode or result.stdout.strip() != revision:
            raise SystemExit(f"{path}: checkout was {result.stdout.strip()}, expected {revision}")
        rows.append(f"{revision}\t{path}\t{origin}")
    (logs / "source-checkouts.tsv").write_text("\n".join(rows) + "\n")
    print(f"Verified {len(entries)} local checkout revisions against the manifest.")