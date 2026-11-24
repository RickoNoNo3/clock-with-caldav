#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check source SPDX headers and the corresponding distributed license texts."""
import argparse
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
LICENSES = {"GPL-3.0-or-later": "LICENSE", "GPL-2.0-or-later": "COPYING.GPL-2",
            "LGPL-2.1-or-later": "COPYING.LGPL-2.1",
            "BSD-3-Clause": "tests/sabre/LICENSE.sabre-dav"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    files = {}
    for directory in ("common", "data", "po", "src", "tests", "tools"):
        for path in sorted((ROOT / directory).rglob("*")):
            if path.suffix not in (".c", ".h", ".py", ".sh", ".glade", ".po", ".php", ".sql"):
                continue
            text = path.read_text()
            found = re.search(r"SPDX-License-Identifier:\s*([A-Za-z0-9.+-]+)\s*(?:\*/|-->)?\s*$", text[:400], re.M)
            if not found or found[1] not in LICENSES:
                raise SystemExit("Check SPDX header: " + str(path.relative_to(ROOT)))
            files[path.relative_to(ROOT).as_posix()] = found[1]
    license_texts = {}
    for name, filename in LICENSES.items():
        data = (ROOT / filename).read_bytes()
        if len(data) < (1000 if name == "BSD-3-Clause" else 10000) or (name != "BSD-3-Clause" and b"GNU" not in data[:150]):
            raise SystemExit("Check license text: " + filename)
        license_texts[name] = {"file": filename, "sha256": hashlib.sha256(data).hexdigest()}
    result = {"source_files": len(files), "licenses": license_texts, "files": files}
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n")
    print("SPDX and license texts checked for", len(files), "source files")


if __name__ == "__main__":
    main()
