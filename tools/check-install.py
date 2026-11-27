#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify staged installation, documentation assets and removal."""
import argparse
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile

from dev import ROOT, environment


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    args = parser.parse_args()
    build = args.build.resolve()
    env = environment()
    meson = shutil.which("meson", path=env["PATH"])
    if not meson:
        raise SystemExit("Install Meson or prepare the project SDK")
    options = json.loads((build / "meson-info/intro-buildoptions.json").read_text())
    prefix = Path(next(item["value"] for item in options if item["name"] == "prefix"))
    logs = build / "validation"
    logs.mkdir(exist_ok=True)
    install_log = build / "meson-logs/install-log.txt"
    saved_log = install_log.read_bytes() if install_log.exists() else None
    try:
        with tempfile.TemporaryDirectory(prefix="cwc-install-check-") as temporary:
            env["DESTDIR"] = temporary
            with (logs / "install-check.txt").open("w") as log:
                subprocess.run([meson, "install", "-C", str(build), "--no-rebuild"], env=env,
                               stdout=log, stderr=subprocess.STDOUT, check=True)
            staged = Path(temporary) / prefix.relative_to("/")
            executable = staged / "bin/clock-with-caldav"
            assert executable.is_file() and os.access(executable, os.X_OK), executable
            assert len(list(staged.glob("lib*/**/xfce4/panel/plugins/libclock-with-caldav.so"))) == 1
            for path in ("share/applications/org.xfce.ClockWithCalDAV.desktop",
                         "share/applications/org.xfce.ClockWithCalDAV.OAuth2.desktop",
                         "share/dbus-1/services/org.xfce.ClockWithCalDAV.service",
                         "share/xfce4/panel/plugins/clock-with-caldav.desktop"):
                assert (staged / path).is_file(), path
            handler = (staged / "share/applications/org.xfce.ClockWithCalDAV.OAuth2.desktop").read_text()
            assert "\nNoDisplay=true\n" in handler and "x-scheme-handler/eds-oauth2;" in handler
            assert f"TryExec={prefix}/bin/clock-with-caldav\n" in handler
            assert f'Exec="{prefix}/bin/clock-with-caldav" --oauth-response %u\n' in handler
            docs = staged / "share/doc/clock-with-caldav"
            for path in ("LICENSE", "PLAN.md", "README.md", "UPSTREAM_TRANSLATORS", "doc/DEV_GUIDE.md", "docs/OAUTH_REFERENCES.json",
                         "docs/screenshots/calendar-week.png", "docs/screenshots/panel-agenda.png"):
                assert (docs / path).is_file(), path
            files = [path for path in Path(temporary).rglob("*") if path.is_file()]
            assert {path for path in files if path.suffix == ".md"} == {
                docs / name for name in ("PLAN.md", "README.md", "doc/DEV_GUIDE.md")}
            for name in ("PLAN.md", "README.md", "doc/DEV_GUIDE.md"):
                document = docs / name
                for target in re.findall(r"\]\(([^)]+)\)", document.read_text()):
                    if target.startswith(("https://", "http://", "#")):
                        continue
                    assert (document.parent / target.split("#", 1)[0]).is_file(), target
            languages = (ROOT / "po/LINGUAS").read_text().split()
            for language in languages:
                assert (staged / "share/locale" / language / "LC_MESSAGES/clock-with-caldav.mo").is_file(), language
            catalog = staged / "share/locale/zh_CN/LC_MESSAGES/clock-with-caldav.mo"
            messages = catalog.read_bytes()
            for text in ("时钟与日历帮助", "日历", "账号", "新建日程", "当日日程", "打开日历",
                         "修改可用时间前，请先释放已保存的服务器锁"):
                assert text.encode() in messages, text
            installed_paths = [Path(line.strip()) for line in install_log.read_text().splitlines()
                               if line.strip() and not line.startswith("#")]
            # Meson uninstall follows its install log. Check every target before
            # exercising it so the staged check is confined to this private tree.
            for path in installed_paths:
                path.resolve().relative_to(Path(temporary).resolve())
            unrelated = staged / "share/doc/another-application/preserve.txt"
            unrelated.parent.mkdir(parents=True, exist_ok=True)
            unrelated.write_text("unrelated application data\n")
            ninja = shutil.which("ninja", path=env["PATH"])
            if not ninja:
                raise SystemExit("Install Ninja or prepare the project SDK")
            with (logs / "uninstall-check.txt").open("w") as log:
                subprocess.run([ninja, "-C", str(build), "uninstall"], env=env,
                               stdout=log, stderr=subprocess.STDOUT, check=True)
            assert all(not path.exists() and not path.is_symlink() for path in files)
            assert unrelated.read_text() == "unrelated application data\n"
            summary = {"files": len(files),
                       "documentation_files": ["LICENSE", "PLAN.md", "README.md", "doc/DEV_GUIDE.md", "docs/OAUTH_REFERENCES.json"],
                       "catalog_languages": languages, "chinese_catalog": True, "panel_module": True, "uninstall_files": True,
                       "unrelated_file_preserved": True}
    finally:
        # A staged check leaves the real installation's uninstall manifest intact.
        if saved_log is None:
            install_log.unlink(missing_ok=True)
        else:
            with tempfile.NamedTemporaryFile(dir=install_log.parent, delete=False) as backup:
                backup.write(saved_log)
                backup_name = backup.name
            os.replace(backup_name, install_log)
    (logs / "install-check-summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, ensure_ascii=False))


if __name__ == "__main__":
    main()
