#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run calendar windows across themes, text directions and the AT-SPI bus."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

THEMES = (("light", "Adwaita"), ("dark", "Adwaita:dark"), ("high-contrast", "HighContrast"))
VARIANTS = (("en-ltr", False, False), ("zh-rtl-large", True, True))
TARGETS = (
    ("reminders", "test-editor", ("-p", "/editor/reminder-form-raw-and-preservation"), False),
    ("meeting", "test-meeting-ui", (), True),
    ("free-busy", "test-free-busy-ui", (), True),
    ("participants", "test-people-ui", (), False),
    ("import", "test-import-ui", (), False),
    ("export", "test-export", (), False),
    ("search", "test-search", (), False),
    ("keyboard", "test-interaction", ("-p", "/interaction/keyboard-main"), False),
    ("focus-order", "test-interaction", ("-p", "/interaction/calendar-selection-keyboard"), False),
)

def run(command, env, log):
    log.parent.mkdir(parents=True, exist_ok=True)
    with log.open("w") as output:
        return subprocess.run(command, env=env, stdout=output, stderr=subprocess.STDOUT).returncode

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    build, output = args.build.resolve(), args.output.resolve()
    isolated, keyring = root / "tests/run-isolated.sh", root / "tests/run-with-keyring.sh"
    xvfb, localedef = shutil.which("xvfb-run"), shutil.which("localedef")
    if not xvfb or not localedef:
        raise SystemExit("Install xvfb and localedef before running the UI matrix")
    for _, binary, _, use_keyring in TARGETS:
        if not (build / binary).is_file(): raise SystemExit("Missing built test target: " + binary)
        if use_keyring and not keyring.is_file(): raise SystemExit("Missing keyring test wrapper")

    locale_root = output / "locales"
    locale_root.mkdir(parents=True, exist_ok=True)
    subprocess.run([localedef, "--no-archive", "-i", "zh_CN", "-f", "UTF-8",
                    str(locale_root / "zh_CN.UTF-8")], check=True)
    results = []
    base = dict(os.environ)
    base.pop("SESSION_MANAGER", None)
    base.update(CWC_TEST_A11Y="1", CWC_TEST_UI_MATRIX="1", G_DEBUG="fatal-criticals")
    for theme_name, theme in THEMES:
        for variant, localized, rtl in VARIANTS:
            for target, binary, arguments, use_keyring in TARGETS:
                artifacts = output / theme_name / variant / target
                artifacts.mkdir(parents=True, exist_ok=True)
                env = dict(base, GTK_THEME=theme, CWC_TEST_THEME_NAME=theme,
                           CWC_TEST_ARTIFACTS=str(artifacts))
                if localized:
                    env.update(LOCPATH=str(locale_root), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN",
                               CWC_TEST_LOCALEDIR=str(build / "po"), CWC_TEST_FONT_NAME="Sans 18",
                               CWC_TEST_RTL="1")
                else:
                    env.update(LC_ALL="C.UTF-8", LANGUAGE="en", CWC_TEST_FONT_NAME="Sans 10")
                    env.pop("CWC_TEST_LOCALEDIR", None);env.pop("CWC_TEST_RTL", None)
                command = [xvfb, "-a", "-s", "-screen 0 1440x1000x24", str(isolated)]
                if use_keyring: command.append(str(keyring))
                command.extend([str(build / binary), *arguments])
                code = run(command, env, artifacts / "test.log")
                results.append({"theme": theme_name, "variant": variant, "target": target, "exit_code": code})
                print(("ok" if code == 0 else "not ok"), theme_name, variant, target, flush=True)

        accessibility = output / theme_name / "atspi"
        accessibility.mkdir(parents=True, exist_ok=True)
        env = dict(base, GTK_THEME=theme, CWC_TEST_THEME_NAME=theme, LC_ALL="C.UTF-8",
                   LANGUAGE="en", CWC_TEST_FONT_NAME="Sans 10")
        code = run([xvfb, "-a", "-s", "-screen 0 1440x1000x24", str(isolated),
                    "/usr/bin/python3", str(root / "tools/test-accessibility.py"),
                    "--build", str(build), "--output", str(accessibility)],
                   env, accessibility / "test.log")
        results.append({"theme": theme_name, "variant": "atspi", "target": "panel-agenda", "exit_code": code})
        print(("ok" if code == 0 else "not ok"), theme_name, "atspi panel-agenda", flush=True)

    (output / "results.json").write_text(json.dumps(results, indent=2) + "\n")
    failures = [row for row in results if row["exit_code"]]
    print(f"UI matrix: {len(results) - len(failures)}/{len(results)} passed", flush=True)
    if failures:
        for row in failures: print("failed:", row["theme"], row["variant"], row["target"], file=sys.stderr)
        raise SystemExit(1)

if __name__ == "__main__":
    main()
