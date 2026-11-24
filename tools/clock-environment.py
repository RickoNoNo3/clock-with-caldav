#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run installed-clock checks with a private /etc and unchanged host clock."""
from pathlib import Path
import argparse
import os
import shutil
import subprocess
import tempfile
import uuid
from contextlib import contextmanager

@contextmanager
def private_etc(source):
    with tempfile.TemporaryDirectory(prefix="cwc-clock-etc-") as directory:
        etc=Path(directory);token=uuid.uuid4().hex
        for item in source.iterdir():
            if item.name not in ("localtime","timezone",".cwc-clock-environment"):(etc/item.name).symlink_to("/run/cwc-host-etc/"+item.name)
        (etc/"localtime").symlink_to("/usr/share/zoneinfo/Etc/UTC");(etc/"timezone").write_text("Etc/UTC\n")
        (etc/".cwc-clock-environment").write_text(token)
        yield etc,token

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build",type=Path,required=True)
    parser.add_argument("command",nargs=argparse.REMAINDER)
    args=parser.parse_args();command=args.command[1:] if args.command[:1]==["--"] else args.command
    if not command:parser.error("supply a test command")
    if os.environ.get("CWC_CLOCK_ENV_READY")=="1":
        assert Path("/etc/.cwc-clock-environment").read_text()==os.environ["CWC_TEST_ETC_TOKEN"]
        subprocess.run(command,check=True);return
    bwrap=shutil.which("bwrap")
    if not bwrap:parser.error("install Bubblewrap for private system-time checks")
    with private_etc(Path("/etc")) as (etc,token):
        build=args.build.resolve()
        argv=[bwrap,"--unshare-user","--unshare-pid","--die-with-parent","--new-session",
              "--ro-bind","/","/","--dev","/dev","--proc","/proc","--tmpfs","/sys","--tmpfs","/run",
              "--ro-bind","/etc","/run/cwc-host-etc","--bind",str(etc),"/etc",
              "--bind","/tmp","/tmp","--bind",str(build),str(build),
              "--setenv","CWC_PANEL_CLOCK_CHANGES","1","--setenv","CWC_TEST_ETC","/etc",
              "--setenv","CWC_TEST_ETC_TOKEN",token]
        subprocess.run(argv+command,check=True)
if __name__=="__main__":main()
