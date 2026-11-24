#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run build commands in a private Linux root filesystem with Bubblewrap."""
import argparse
from contextlib import ExitStack
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--private-network", action="store_true", help="isolate loopback servers and abstract X11 sockets for self-contained tests")
    parser.add_argument("--uid", type=int, default=0, help="run as this UID inside the private root")
    parser.add_argument("--gid", type=int, default=0, help="run as this GID inside the private root")
    parser.add_argument("--home", help="set HOME inside the private root")
    parser.add_argument("--clock-environment", action="store_true", help="use private system-time test configuration")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    root, work = args.root.resolve(), args.work.resolve()
    if root == Path("/") or not (root / "etc/os-release").is_file():
        parser.error("root must be a private, populated Linux root filesystem")
    if root == work or root in work.parents or work in root.parents:
        parser.error("root and work must be separate directories")
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("specify a command after --")
    bwrap = shutil.which("bwrap")
    if not bwrap:
        parser.error("install Bubblewrap to run isolated builds")
    work.mkdir(parents=True, exist_ok=True)
    argv = [bwrap, "--unshare-user", "--uid", str(args.uid), "--gid", str(args.gid), "--unshare-pid",
            "--die-with-parent", "--new-session", "--bind", str(root), "/",
            "--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp",
            "--ro-bind", "/etc/resolv.conf", "/etc/resolv.conf",
            "--ro-bind", str(ROOT), "/src", "--bind", str(work), "/work",
            "--clearenv", "--setenv", "PATH", "/usr/sbin:/usr/bin:/sbin:/bin",
            "--setenv", "HOME", args.home or ("/root" if args.uid == 0 else "/work"), "--setenv", "LANG", "C.UTF-8",
            "--setenv", "DEBIAN_FRONTEND", "noninteractive",
            "--setenv", "FAKEROOTDONTTRYCHOWN", "1", "--chdir", "/work"]
    if args.private_network:
        argv += ["--unshare-net"]
    with ExitStack() as contexts:
        if args.clock_environment:
            spec=importlib.util.spec_from_file_location("cwc_clock_environment",ROOT/"tools/clock-environment.py")
            module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
            etc,token=contexts.enter_context(module.private_etc(root/"etc"))
            argv += ["--tmpfs","/run","--tmpfs","/sys","--ro-bind",str(root/"etc"),"/run/cwc-host-etc",
                     "--bind",str(etc),"/etc","--setenv","CWC_CLOCK_ENV_READY","1",
                     "--setenv","CWC_TEST_ETC","/etc","--setenv","CWC_TEST_ETC_TOKEN",token]
        subprocess.run(argv + command, check=True, env={"PATH": os.environ.get("PATH", "/usr/bin:/bin")})


if __name__ == "__main__":
    main()
