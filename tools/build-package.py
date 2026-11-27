#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build installed binaries, catalogs and optional package checks with Ninja."""
import argparse
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('build', type=Path)
parser.add_argument('--checks', action='store_true')
args = parser.parse_args()
targets = ['clock-with-caldav', 'libclock-with-caldav.so']
targets += ['po/' + language + '/LC_MESSAGES/clock-with-caldav.mo'
            for language in (ROOT / 'po/LINGUAS').read_text().split()]
if args.checks:
    targets += ['test-event', 'test-preferences']
subprocess.run(['ninja', '-C', str(args.build), '-j', os.environ.get('CWC_BUILD_JOBS', '4'), *targets], check=True)
