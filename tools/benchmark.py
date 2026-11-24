#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measure an isolated local calendar and four GTK views; write JSON and logs."""
import argparse
import json
import shutil
from pathlib import Path
from dev import ROOT, environment, run

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--events", type=int, default=1000)
parser.add_argument("--build", type=Path, default=ROOT / "build")
args = parser.parse_args()
if not 1 <= args.events <= 100000:
    parser.error("--events must be between 1 and 100000")
build = args.build.resolve()
logs = build / "validation"
logs.mkdir(parents=True, exist_ok=True)
env = environment()
env["LC_ALL"] = "C.UTF-8"
meson = shutil.which("meson", path=env["PATH"])
if not meson:
    raise SystemExit("Install Meson or prepare the project SDK")
run([meson, "setup", "--reconfigure", build], env, log=logs / "performance-configure.txt")
run([meson, "compile", "-C", build, "benchmark-calendar"], env, log=logs / "performance-build.txt")
output = logs / f"performance-{args.events}.json"
run(["xvfb-run", "-a", ROOT / "tests/run-isolated.sh", build / "benchmark-calendar", str(args.events), output], env,
    log=logs / f"performance-{args.events}.txt")
result = json.loads(output.read_text())
assert result["events"] == args.events
assert result["idle_wall_seconds"] >= 10
print(f"Verified benchmark: {output}")
