#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Extract current messages, update catalogs, and validate translations."""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile
import package

ROOT = Path(__file__).resolve().parents[1]

def run(tool, *args):
    executable = shutil.which(tool)
    if not executable:
        raise SystemExit(f"Install gettext to provide {tool}")
    subprocess.run([executable, *map(str, args)], cwd=ROOT, check=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check-only", action="store_true")
    options = parser.parse_args()
    languages = (ROOT / "po/LINGUAS").read_text().split()
    if not options.check_only:
        files = sorted(str(p.relative_to(ROOT)) for directory in ("src", "common") for p in (ROOT / directory).rglob("*.c"))
        files += sorted(str(p.relative_to(ROOT)) for p in (ROOT / "data").glob("*.glade"))
        (ROOT / "po/POTFILES").write_text("\n".join(files) + "\n")
        run("xgettext", "--from-code=UTF-8", "--keyword=_", "--keyword=N_", "--keyword=NC_:1c,2",
            "--keyword=C_:1c,2", "--keyword=ngettext:1,2", "--keyword=g_dngettext:2,3", "--files-from=po/POTFILES",
            "--package-name=clock-with-caldav", "--package-version=" + package.version(), "--output=po/clock-with-caldav.pot")
        for language in languages:
            catalog = ROOT / "po" / f"{language}.po"
            run("msgmerge", "--update", "--backup=none", "--no-fuzzy-matching", catalog, "po/clock-with-caldav.pot")
            with tempfile.TemporaryDirectory() as tmp:
                clean = Path(tmp) / "catalog.po"
                run("msgattrib", "--no-obsolete", catalog, "--output-file", clean)
                catalog.write_text(clean.read_text())
    for language in languages:
        with tempfile.TemporaryDirectory() as tmp:
            run("msgfmt", "--check", "--statistics", ROOT / "po" / f"{language}.po", "--output-file", Path(tmp) / "catalog.mo")

if __name__ == "__main__":
    main()
