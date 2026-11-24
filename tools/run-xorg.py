#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run one isolated GUI check on a private Xorg dummy server with RandR outputs."""
import argparse
import os
from pathlib import Path
import secrets
import selectors
import shutil
import struct
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("command", nargs=argparse.REMAINDER)
args = parser.parse_args()
command = args.command[1:] if args.command[:1] == ["--"] else args.command
if not command:
    parser.error("specify the command after --")
server = os.environ.get("CWC_TEST_XORG_BIN") or ("/usr/lib/xorg/Xorg" if Path("/usr/lib/xorg/Xorg").exists() else shutil.which("Xorg"))
if not server:
    raise SystemExit("Install Xorg and a RandR-capable dummy video driver")
args.output.mkdir(parents=True, exist_ok=True)
config = '''Section "ServerFlags"
 Option "AutoAddDevices" "false"
 Option "AutoEnableDevices" "false"
 Option "AutoAddGPU" "false"
 Option "DontVTSwitch" "true"
EndSection
Section "Device"
 Identifier "DummyDevice"
 Driver "dummy"
 VideoRam 128000
EndSection
Section "Monitor"
 Identifier "DummyMonitor"
 HorizSync 1-1000
 VertRefresh 1-200
'''
for width, height in ((2880,1080),(1280,800),(1600,1080),(1600,600),(1280,480)):
    config += f' Modeline "{width}x{height}" {(width+160)*(height+45)*60/1e6:.6f} {width} {width+48} {width+80} {width+160} {height} {height+3} {height+9} {height+45}\n'
config += '''EndSection
Section "Screen"
 Identifier "DummyScreen"
 Device "DummyDevice"
 Monitor "DummyMonitor"
 DefaultDepth 24
 SubSection "Display"
  Depth 24
  Virtual 2880 1080
  Modes "2880x1080" "1280x800" "1600x1080" "1600x600" "1280x480"
 EndSubSection
EndSection
'''
(args.output / "xorg.conf").write_text(config)
with tempfile.TemporaryDirectory(prefix="cwc-xorg-") as temporary:
    temporary = Path(temporary)
    auth = temporary / "authority"
    cookie = secrets.token_bytes(16)
    def field(value):
        return struct.pack(">H", len(value)) + value
    auth.write_bytes(struct.pack(">H", 65535) + field(b"") + field(b"") + field(b"MIT-MAGIC-COOKIE-1") + field(cookie))
    auth.chmod(0o600)
    configuration = temporary / "xorg.conf"
    configuration.write_text(config)
    read_fd, write_fd = os.pipe()
    argv = [server, "-displayfd", str(write_fd), "-config", str(configuration), "-logfile", str(args.output.resolve() / "xorg.log"), "-auth", str(auth), "-nolisten", "tcp", "-noreset", "-novtswitch", "-sharevts"]
    if os.environ.get("CWC_TEST_XORG_MODULE_PATH"):
        argv += ["-modulepath", os.environ["CWC_TEST_XORG_MODULE_PATH"]]
    with (args.output / "xorg-start.txt").open("w") as log:
        process = subprocess.Popen(argv, stdout=log, stderr=subprocess.STDOUT, pass_fds=(write_fd,))
        os.close(write_fd)
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(read_fd, selectors.EVENT_READ)
                if not selector.select(30):
                    raise RuntimeError("Private Xorg did not return a display number")
                display = os.read(read_fd, 64).decode().strip()
            if not display.isdecimal():
                raise RuntimeError("Private Xorg failed; inspect xorg.log")
            subprocess.run(["xauth", "-f", str(auth), "add", ":"+display, "MIT-MAGIC-COOKIE-1", cookie.hex()], check=True, stdout=subprocess.DEVNULL)
            env = dict(os.environ, DISPLAY=":"+display, XAUTHORITY=str(auth), CWC_PANEL_ACTIVE_OUTPUTS="1")
            query = subprocess.check_output(["xrandr", "--query"], env=env, text=True)
            (args.output / "xrandr-initial.txt").write_text(query)
            if "DUMMY0" not in query or "DUMMY1" not in query:
                raise RuntimeError("Use a RandR-capable dummy driver exposing DUMMY0 and DUMMY1")
            result = subprocess.run(command, env=env)
        finally:
            os.close(read_fd)
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    raise SystemExit(result.returncode)
