#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build and validate with system dependencies or a Debian user-local SDK."""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / ".deps"
PACKAGES = ["meson", "ninja-build", "libxfce4panel-2.0-dev", "libxfce4ui-2-dev",
    "libxfce4util-dev", "libxfconf-0-dev", "libecal2.0-dev", "libedataserver1.2-dev",
    "libcamel1.2-dev", "libedataserverui1.2-dev", "libical-dev", "libnotify-dev", "libsecret-1-dev", "libjson-glib-dev",
    "libxml2-dev", "libgcrypt20-dev", "libgpg-error-dev", "libgtk-layer-shell-dev",
    "libnss3-dev", "libnspr4-dev", "xvfb", "xserver-common", "xauth", "x11-xserver-utils"]

def sdk_prefix():
    # pkgconf versions that escape individual UTF-8 bytes need an ASCII SDK path.
    key = hashlib.sha256(str(SDK).encode()).hexdigest()[:16]
    alias = Path.home() / ".cache/clock-with-caldav" / key
    alias.parent.mkdir(parents=True, exist_ok=True)
    if not alias.is_symlink():
        alias.symlink_to(SDK, target_is_directory=True)
    return alias

def run(argv, env=None, cwd=ROOT, log=None):
    argv = list(argv)
    build_jobs = (os.environ if env is None else env).get("CWC_BUILD_JOBS")
    if len(argv) > 1 and argv[1] == "compile" and build_jobs:
        try:
            jobs = int(build_jobs)
        except ValueError:
            raise SystemExit("CWC_BUILD_JOBS must be a positive integer")
        if jobs < 1:
            raise SystemExit("CWC_BUILD_JOBS must be a positive integer")
        argv.extend(["-j", str(jobs)])
    print("+", " ".join(map(str, argv)), flush=True)
    if log:
        log.parent.mkdir(parents=True, exist_ok=True)
        with log.open("w") as output:
            result = subprocess.run(list(map(str, argv)), env=env, cwd=cwd, stdout=output, stderr=subprocess.STDOUT)
        print(log.read_text(), end="")
        result.check_returncode()
    else:
        subprocess.run(list(map(str, argv)), env=env, cwd=cwd, check=True)

def caldav_cases(binary, runner_flags, test_python, env, build, log):
    """Give each GTK test case its own EDS profile, server and collection."""
    listing = subprocess.check_output(["xvfb-run", "-a", ROOT / "tests/run-isolated.sh", binary, "-l"],
                                      cwd=ROOT, env=env, text=True)
    # GLib exposes test paths as plain lines or TAP comments.
    cases = [line.lstrip("# \t").strip() for line in listing.splitlines() if line.lstrip("# \t").startswith("/")]
    if not cases:
        raise RuntimeError("No test cases listed by " + str(binary))
    results = []
    log.parent.mkdir(parents=True, exist_ok=True)
    with log.open("w") as output:
        for case in cases:
            child_env = dict(env)
            artifacts = build / "test-artifacts" / binary.name / case.lstrip("/").replace("/", "-")
            artifacts.mkdir(parents=True, exist_ok=True)
            child_env["CWC_TEST_ARTIFACTS"] = str(artifacts)
            command = ["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python,
                       ROOT / "tests/run-radicale.py", *runner_flags, "--test-path", case, binary]
            print("+", case, flush=True)
            output.write("\n# Test case: " + case + "\n"); output.flush()
            process = subprocess.run(list(map(str, command)), cwd=ROOT, env=child_env,
                                     stdout=output, stderr=subprocess.STDOUT)
            results.append({"case": case, "exit_code": process.returncode})
    import json
    log.with_suffix(".json").write_text(json.dumps(results, indent=2) + "\n")
    failures = [row["case"] for row in results if row["exit_code"]]
    print(str(log) + ": " + str(len(cases)) + " cases, " + str(len(failures)) + " failures", flush=True)
    if failures:
        raise SystemExit("Failed test cases: " + ", ".join(failures))

def panel_session(prefix, panel_build, build, env, logs, probe, installed=False, edges=False, scale=1, screen=None, monitors=False, monitor_layout=None):
    if monitors and monitor_layout is None:
        for layout in (("hotplug",) if env.get("CWC_PANEL_HOTPLUG")=="1" else ("side","stack")):
            panel_session(prefix,panel_build,build,env,logs,probe,installed,edges,scale,screen,monitors,layout)
        return
    env = dict(env)
    if monitor_layout:env["CWC_PANEL_MONITOR_LAYOUT"]=monitor_layout
    env["GTK_MODULES"] = str(panel_build / "libcwc-panel-probe.so")
    env["CWC_PANEL_PROBE_DIR"] = str(probe)
    if env.get("CWC_PANEL_CLOCK_CHANGES")=="1":env["CWC_PANEL_TIME_SHIM"]=str(panel_build / "libcwc-test-realtime.so")
    env["CWC_TEST_SERVICE_DIR"] = str(prefix / "share/dbus-1/services")
    env["XDG_DATA_DIRS"] = str(prefix / "share") + ":/usr/local/share:/usr/share"
    env["LC_ALL"] = "C.UTF-8"
    if env.get("CWC_PANEL_LAUNCH_DATE")=="1":env["GTK_OVERLAY_SCROLLING"]="0"
    if env.get("CWC_PANEL_CALENDAR_NAV")=="1":
        env["LC_ALL"]=env["CWC_PANEL_LOCALE"];env["LANGUAGE"]=env["CWC_PANEL_LOCALE"].split(".")[0]
    width,height=screen or ((2880*scale,1080*scale) if monitors else (1440*scale,1000*scale))
    env.update(GDK_SCALE=str(scale),GDK_DPI_SCALE="1",CWC_PANEL_SCALE=str(scale),CWC_PANEL_WIDTH=str(width//scale),CWC_PANEL_HEIGHT=str(height//scale))
    env.pop("SESSION_MANAGER", None)
    env.pop("SM_CLIENT_ID", None)
    env["G_DEBUG"] = "fatal-criticals"
    env["G_MESSAGES_DEBUG"] = "clock-with-caldav"
    output = build / "test-artifacts"
    name=("installed-panel" if installed else "panel")+("-monitors-"+monitor_layout if monitors else "-edges" if edges else "")+("-"+str(scale)+"x" if scale!=1 else "")+("-"+str(width)+"x"+str(height) if screen else "")
    if env.get("CWC_PANEL_XORG"):name+="-xorg"
    if env.get("CWC_PANEL_CLOCK_CHANGES")=="1":name+="-clock-changes"
    if env.get("CWC_PANEL_GEOMETRY")=="1":name+="-geometry"
    if env.get("CWC_PANEL_ACTIONS")=="1":name+="-actions"
    if env.get("CWC_PANEL_SYSTEM_TIME")=="1":name+="-system-time"
    if env.get("CWC_PANEL_LAUNCH_DATE")=="1":name+="-launch-date"
    if env.get("CWC_PANEL_CALENDAR_NAV")=="1":name+="-calendar-nav-"+env["CWC_PANEL_LOCALE"].split(".")[0]
    if installed or edges or monitors:
        output /= name
    server_command=(["/usr/bin/python3",ROOT/"tools/run-xorg.py","--output",output,"--"] if env.get("CWC_PANEL_XORG") else ["xvfb-run","-a","-s",f"-noreset -screen 0 {width}x{height}x24"])
    if env.get("CWC_PANEL_CLOCK_CHANGES")=="1":server_command=["/usr/bin/python3",ROOT/"tools/clock-environment.py","--build",build,"--"]+server_command
    run(server_command+[ROOT / "tests/run-isolated.sh",
         "/usr/bin/python3", ROOT / "tests/test-panel.py", "--prefix", prefix,
         "--probe", probe, "--fixture", panel_build / "panel-fixture", "--output", output] + (["--monitors"] if monitors else ["--edges"] if edges else []),
        env, log=logs / (name+".txt"))

def prepare():
    packages = SDK / "packages"
    packages.mkdir(parents=True, exist_ok=True)
    run(["apt-get", "download", *PACKAGES], cwd=packages)
    for package in packages.glob("*.deb"):
        run(["dpkg-deb", "-x", package, SDK])
    prefix = sdk_prefix()
    for pc in SDK.rglob("*.pc"):
        text = pc.read_text()
        text = text.replace("prefix=/usr\n", f"prefix={prefix}/usr\n")
        text = text.replace("=/usr/include", f"={prefix}/usr/include")
        text = text.replace("=/usr/lib", f"={prefix}/usr/lib")
        pc.write_text(text)
    arch = subprocess.check_output(["gcc", "-print-multiarch"], text=True).strip()
    for link in SDK.rglob("*.so"):
        if link.is_symlink() and not link.exists():
            target = Path("/usr/lib") / arch / link.readlink().name
            if target.exists():
                link.unlink()
                link.symlink_to(target)
    (SDK / "packages.txt").write_text(subprocess.check_output(["dpkg-deb", "-W", *map(str, packages.glob("*.deb"))], text=True))

def environment():
    env = dict(os.environ)
    if (SDK / "usr/bin/meson").exists():
        pcs = [str(p) for p in (SDK / "usr/lib").glob("*/pkgconfig")]
        pcs += [str(SDK / "usr/lib/pkgconfig"), str(SDK / "usr/share/pkgconfig")]
        env["PKG_CONFIG_PATH"] = os.pathsep.join(pcs + [env.get("PKG_CONFIG_PATH", "")])
        env["PYTHONPATH"] = str(SDK / "usr/lib/python3/dist-packages")
        env["PATH"] = os.pathsep.join([str(SDK / "usr/bin"), "/usr/bin", "/bin", env.get("PATH", "")])
    return env

def panel_library_directory(env):
    """Use the panel's pkg-config layout for native user-level installations."""
    prefix = subprocess.check_output(["pkg-config", "--variable=prefix", "libxfce4panel-2.0"], env=env, text=True).strip()
    library = subprocess.check_output(["pkg-config", "--variable=libdir", "libxfce4panel-2.0"], env=env, text=True).strip()
    if not prefix or not library or not Path(prefix).is_absolute() or not Path(library).is_absolute():
        raise ValueError("Xfce Panel pkg-config metadata must define absolute prefix and libdir paths")
    relative = Path(os.path.normpath(library)).relative_to(Path(os.path.normpath(prefix)))
    if not relative.parts:
        raise ValueError("Xfce Panel library directory must be below its prefix")
    return relative.as_posix()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["prepare", "setup", "build", "test", "ui-matrix-test", "availability-sabre-test", "availability-manager-sabre-test", "availability-preview-test", "availability-preview-i18n-test", "availability-i18n-test", "ui-test", "proxy-test", "proxy-i18n-test", "proxy-tls-test", "proxy-pac-test", "panel-test", "installed-panel-test", "interaction-test", "caldav-interaction-test", "calendar-live-test", "clock-test", "clock-i18n-test", "clock-zoneinfo-test", "clock-render-test", "clock-render-i18n-test", "caldav-test", "caldav-ui-test", "auth-test", "conflict-test", "offline-test", "replay-test", "sync-test", "sync-account-throttle-test", "sync-deadline-test", "sync-components-test", "future-test", "resource-test", "search-test", "export-test", "import-test", "import-ui-test", "search-i18n-test", "export-i18n-test", "import-i18n-test", "transfer-test", "transfer-i18n-test", "people-test", "people-i18n-test", "free-busy-test", "free-busy-i18n-test", "meeting-test", "meeting-i18n-test", "inbox-test", "inbox-i18n-test", "inbox-background-test", "preferences-test", "preferences-i18n-test", "reminder-test", "reminder-caldav-test", "records-test", "records-pending-test", "records-caldav-test", "records-offline-test", "records-offline-i18n-test", "records-i18n-test", "managed-attachment-test", "managed-attachment-ui-test", "managed-attachment-i18n-test", "attachment-test", "attachment-caldav-test", "attachment-i18n-test", "install", "uninstall"])
    parser.add_argument("--libdir", help="override the panel library directory for setup")
    parser.add_argument("--build-dir", default="build")
    parser.add_argument("--prefix", default=str(Path.home() / ".local"))
    parser.add_argument("--hotplug",action="store_true",help="test live RandR output changes with --xorg-dummy")
    parser.add_argument("--xorg-dummy",action="store_true",help="use private Xorg dummy outputs for monitor tests")
    parser.add_argument("--monitors",action="store_true",help="test unequal RandR monitors and panel relocation")
    parser.add_argument("--edges",action="store_true",help="test panel edges, autohide and focus")
    parser.add_argument("--scale",type=int,choices=(1,2),default=1,help="GTK scale for panel tests")
    parser.add_argument("--screen",help="physical Xvfb panel-test size, WIDTHxHEIGHT")
    args = parser.parse_args()
    if (args.monitors or args.edges or args.scale!=1 or args.screen) and args.action not in ("panel-test","installed-panel-test"):
        parser.error("--monitors, --edges, --scale and --screen require panel-test or installed-panel-test")
    if args.monitors and (args.edges or args.scale!=1 or args.screen):parser.error("--monitors uses its own 2880x1080 layout at scale 1")
    if args.xorg_dummy and not args.monitors:parser.error("--xorg-dummy requires --monitors")
    if args.hotplug and not args.xorg_dummy:parser.error("--hotplug requires --xorg-dummy and --monitors")
    if args.hotplug:os.environ["CWC_PANEL_HOTPLUG"]="1"
    if args.xorg_dummy:os.environ["CWC_PANEL_XORG"]="1"
    screen=None
    if args.screen:
        import re
        if not re.fullmatch(r"[1-9][0-9]*x[1-9][0-9]*",args.screen):parser.error("--screen must be WIDTHxHEIGHT")
        screen=tuple(map(int,args.screen.split("x")))
        if any(value%args.scale for value in screen):parser.error("--screen dimensions must be divisible by --scale")
    if args.action == "prepare":
        prepare()
        return
    env = environment()
    meson = shutil.which("meson", path=env["PATH"])
    if not meson:
        parser.error("Install Meson and the documented development dependencies, or run prepare on Debian/Ubuntu")
    build = (ROOT / args.build_dir).resolve()
    logs = build / "validation"
    if args.action == "setup":
        try:
            libdir = args.libdir or panel_library_directory(env)
        except (OSError, ValueError, subprocess.CalledProcessError) as error:
            parser.error("Check Xfce Panel development metadata or pass --libdir: " + str(error))
        run([meson, "setup", build, ROOT, "--prefix=" + args.prefix, "--libdir=" + libdir], env)
    elif args.action == "build":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
    elif args.action in ("availability-preview-test", "availability-preview-i18n-test"):
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        (build / "test-artifacts").mkdir(exist_ok=True)
        env.update(G_DEBUG="fatal-criticals", CWC_TEST_ARTIFACT_DIR=str(build / "test-artifacts"))
        if args.action.endswith("i18n-test"):
            locales=build / "test-locales";locales.mkdir(exist_ok=True)
            run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"],env)
            env.update(LOCPATH=str(locales),LC_ALL="zh_CN.UTF-8",LANGUAGE="zh_CN",CWC_TEST_LOCALEDIR=str(build / "po"))
        python=os.environ.get("CWC_TEST_PYTHON",str(ROOT / ".test-venv/bin/python"))
        run(["xvfb-run","-a",python,ROOT / "tests/run-radicale.py","--control","--test-path","/availability-ui/multi-preview","--timeout","120",build / "test-availability-ui"],env,log=logs / ("availability-preview-caldav-zh.txt" if args.action.endswith("i18n-test") else "availability-preview-caldav.txt"))
    elif args.action == "availability-i18n-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        locales=build / "test-locales";locales.mkdir(exist_ok=True)
        run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"], env)
        env.update(LOCPATH=str(locales), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN", CWC_TEST_LOCALEDIR=str(build / "po"), G_DEBUG="fatal-criticals")
        run([meson, "test", "-C", build, "--no-rebuild", "availability", "availability-remote", "availability-ui", "--print-errorlogs"], env, log=logs / "availability-write-zh.txt")
    elif args.action in ("availability-sabre-test", "availability-manager-sabre-test"):
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        manager = args.action == "availability-manager-sabre-test"
        command = ["python3", "-S", ROOT / "tests/run-sabre.py", "--test-path",
                   "/availability-ui/sabre-property" if manager else "/availability-remote/sabre-discovery-and-read",
                   build / ("test-availability-ui" if manager else "test-availability-remote")]
        if manager:
            command = ["xvfb-run", "-a", *command]
        run(command, env, log=logs / ("availability-manager-sabre.txt" if manager else "availability-sabre-read.txt"))
        if not manager:
            run(["python3", "-S", ROOT / "tests/run-sabre.py", "--test-path",
                 "/availability-remote/sabre-collections", build / "test-availability-remote"],
                env, log=logs / "availability-sabre-collections.txt")
    elif args.action == "test":
        run([meson, "test", "-C", build, "--print-errorlogs"], env, log=logs / "tests.txt")
    elif args.action == "ui-matrix-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        env.pop("PYTHONPATH", None)
        run(["/usr/bin/python3", ROOT / "tools/test-ui-matrix.py", "--build", build,
             "--output", logs / "ui-matrix"], env, log=logs / "ui-matrix.txt")
    elif args.action in ("proxy-test", "proxy-i18n-test", "proxy-tls-test", "proxy-pac-test"):
        run([meson,"compile","-C",build],env,log=logs / "build.txt")
        local_python=ROOT / ".test-venv/bin/python"
        test_python=os.environ.get("CWC_TEST_PYTHON",str(local_python) if local_python.exists() else "python3")
        env.pop("PYTHONPATH",None)
        env.update(G_DEBUG="fatal-criticals",CWC_TEST_ARTIFACTS=str(build / "test-artifacts"))
        if args.action=="proxy-i18n-test":
            locales=build / "test-locales";locales.mkdir(exist_ok=True)
            run(["localedef","--no-archive","-i","zh_CN","-f","UTF-8",locales / "zh_CN.UTF-8"],env)
            env.update(LOCPATH=str(locales),LC_ALL="zh_CN.UTF-8",LANGUAGE="zh_CN",CWC_TEST_LOCALEDIR=str(build / "po"))
        run(["xvfb-run","-a","-s","-screen 0 1440x1000x24",test_python,ROOT / "tests/run-radicale.py","--proxy-tls" if args.action=="proxy-tls-test" else "--proxy-pac" if args.action=="proxy-pac-test" else "--proxy",build / "test-proxy"],env,log=logs / ("proxy-tls.txt" if args.action=="proxy-tls-test" else "proxy-pac.txt" if args.action=="proxy-pac-test" else "proxy-zh.txt" if args.action=="proxy-i18n-test" else "proxy.txt"))
        if args.action=="proxy-tls-test":
            run(["xvfb-run","-a","-s","-screen 0 1440x1000x24",test_python,ROOT / "tests/run-radicale.py","--proxy-tls",build / "test-authentication"],env,log=logs / "proxy-tls-auth.txt")
    elif args.action == "managed-attachment-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        run([meson, "test", "-C", build, "managed-store", "pending-watch", "--print-errorlogs"], env, log=logs / "managed-store.txt")
        local_python = ROOT / ".test-venv/bin/python"
        test_python = os.environ.get("CWC_TEST_PYTHON", str(local_python) if local_python.exists() else "python3")
        env.pop("PYTHONPATH", None)
        env["G_DEBUG"] = "fatal-criticals"
        run([test_python, ROOT / "tests/run-radicale.py", "--managed", "--timeout", "120", build / "test-managed-apply"], env, log=logs / "managed-apply.txt")
    elif args.action in ("managed-attachment-ui-test", "managed-attachment-i18n-test"):
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        local_python = ROOT / ".test-venv/bin/python"
        test_python = os.environ.get("CWC_TEST_PYTHON", str(local_python) if local_python.exists() else "python3")
        env.pop("PYTHONPATH", None)
        env.update(G_DEBUG="fatal-criticals", CWC_TEST_ARTIFACT_DIR=str(build / "test-artifacts"))
        localized = args.action == "managed-attachment-i18n-test"
        if localized:
            locales = build / "test-locales"
            locales.mkdir(exist_ok=True)
            run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"], env)
            env.update(LOCPATH=str(locales), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN", CWC_TEST_LOCALEDIR=str(build / "po"))
        caldav_cases(build / "test-managed-ui", ["--managed", "--timeout", "180"], test_python, env, build, logs / ("managed-ui-zh.txt" if localized else "managed-ui.txt"))
    elif args.action == "attachment-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        run([meson, "test", "-C", build, "attachment", "attachment-http", "attachment-ui", "records-ui", "--print-errorlogs"], env, log=logs / "attachment.txt")
    elif args.action == "attachment-caldav-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        local_python = ROOT / ".test-venv/bin/python"
        test_python = os.environ.get("CWC_TEST_PYTHON", str(local_python) if local_python.exists() else "python3")
        env.pop("PYTHONPATH", None)
        env.update(G_DEBUG="fatal-criticals", CWC_TEST_ARTIFACT_DIR=str(build / "test-artifacts"))
        run(["xvfb-run", "-a", test_python, ROOT / "tests/run-radicale.py", "--control", "--timeout", "120", build / "test-attachment-ui"], env, log=logs / "attachment-ui-caldav.txt")
    elif args.action == "attachment-i18n-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        locales = build / "test-locales"
        locales.mkdir(exist_ok=True)
        run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"], env)
        env.update(LOCPATH=str(locales), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN", CWC_TEST_LOCALEDIR=str(build / "po"), CWC_TEST_ARTIFACT_DIR=str(build / "test-artifacts"), G_DEBUG="fatal-criticals")
        run(["xvfb-run", "-a", ROOT / "tests/run-isolated.sh", build / "test-attachment-ui"], env, log=logs / "attachment-ui-zh.txt")
    elif args.action == "records-pending-test":
        run([meson,"compile","-C",build],env,log=logs / "build.txt")
        run([meson,"test","-C",build,"records-pending","outbox","replay","--print-errorlogs"],env,log=logs / "records-pending.txt")
        local_python=ROOT / ".test-venv/bin/python"
        test_python=os.environ.get("CWC_TEST_PYTHON",str(local_python) if local_python.exists() else "python3")
        env.pop("PYTHONPATH",None)
        env.update(G_DEBUG="fatal-criticals",CWC_TEST_ARTIFACT_DIR=str(build / "test-artifacts"))
        run([test_python,ROOT / "tests/run-radicale.py",build / "test-records-pending"],env,log=logs / "records-pending-caldav.txt")
        run(["xvfb-run","-a",test_python,ROOT / "tests/run-radicale.py","--test-path","/records-ui/pending-review",build / "test-records-ui"],env,log=logs / "records-review-caldav.txt")
    elif args.action == "records-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        run([meson, "test", "-C", build, "records", "records-ui", "record-sources", "accounts", "--print-errorlogs"], env, log=logs / "records.txt")
    elif args.action == "records-i18n-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        locales = build / "test-locales"
        locales.mkdir(exist_ok=True)
        run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"], env)
        env.update(LOCPATH=str(locales), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN", CWC_TEST_LOCALEDIR=str(build / "po"), CWC_TEST_ARTIFACT_DIR=str(build / "test-artifacts"), G_DEBUG="fatal-criticals")
        run(["xvfb-run", "-a", ROOT / "tests/run-isolated.sh", build / "test-records-ui"], env, log=logs / "records-ui-zh.txt")
        run(["xvfb-run", "-a", ROOT / "tests/run-isolated.sh", build / "test-record-sources"], env, log=logs / "record-sources-zh.txt")
    elif args.action in ("records-offline-test","records-offline-i18n-test"):
        run([meson,"compile","-C",build],env,log=logs / "build.txt")
        local_python=ROOT / ".test-venv/bin/python"
        test_python=os.environ.get("CWC_TEST_PYTHON",str(local_python) if local_python.exists() else "python3")
        env.pop("PYTHONPATH",None)
        env.update(G_DEBUG="fatal-criticals",CWC_TEST_ARTIFACT_DIR=str(build / "test-artifacts"))
        localized=args.action=="records-offline-i18n-test"
        if localized:
            locales=build / "test-locales";locales.mkdir(exist_ok=True)
            run(["localedef","--no-archive","-i","zh_CN","-f","UTF-8",locales / "zh_CN.UTF-8"],env)
            env.update(LOCPATH=str(locales),LC_ALL="zh_CN.UTF-8",LANGUAGE="zh_CN",CWC_TEST_LOCALEDIR=str(build / "po"))
        run([test_python,ROOT / "tests/run-radicale.py","--control","--test-path","/records/offline",build / "test-records"],env,log=logs / ("records-offline-zh.txt" if localized else "records-offline.txt"))
        run(["xvfb-run","-a","-s","-screen 0 1440x1000x24",test_python,ROOT / "tests/run-radicale.py","--control","--test-path","/records-ui/offline",build / "test-records-ui"],env,log=logs / ("records-offline-ui-zh.txt" if localized else "records-offline-ui.txt"))
    elif args.action == "records-caldav-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        local_python = ROOT / ".test-venv/bin/python"
        test_python = os.environ.get("CWC_TEST_PYTHON", str(local_python) if local_python.exists() else "python3")
        env.pop("PYTHONPATH", None)
        env.update(G_DEBUG="fatal-criticals", CWC_TEST_ARTIFACT_DIR=str(build / "test-artifacts"))
        for name in ("records", "records-ui", "record-sources"):
            command = [test_python, ROOT / "tests/run-radicale.py", "--timeout", "120", build / ("test-" + name)]
            if name.endswith("-ui") or name == "record-sources":
                command = ["xvfb-run", "-a", *command]
            run(command, env, log=logs / (name + "-caldav.txt"))
    elif args.action == "reminder-caldav-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        local_python = ROOT / ".test-venv/bin/python"
        test_python = os.environ.get("CWC_TEST_PYTHON", str(local_python) if local_python.exists() else "python3")
        env.pop("PYTHONPATH", None)
        env.update(G_DEBUG="fatal-criticals", CWC_TEST_NOTIFICATION_SERVER=str(ROOT / "tests/notification-server.py"))
        for name in ("reminder-current", "reminder-recovery", "reminder-active"):
            run([test_python, ROOT / "tests/run-radicale.py", "--timeout", "150", build / ("test-" + name)], env, log=logs / (name + "-caldav.txt"))
    elif args.action == "reminder-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        run([meson, "test", "-C", build, "reminder-current", "reminder-recovery", "reminder-active", "reminders", "--print-errorlogs"], env, log=logs / "reminder-recovery.txt")
    elif args.action in ("preferences-test", "preferences-i18n-test"):
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        env["CWC_TEST_ARTIFACT_DIR"] = str(build / "test-artifacts")
        if args.action == "preferences-i18n-test":
            locales = build / "test-locales"
            locales.mkdir(exist_ok=True)
            run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"], env)
            env.update(LOCPATH=str(locales), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN", CWC_TEST_LOCALEDIR=str(build / "po"))
            run(["xvfb-run", "-a", ROOT / "tests/run-isolated.sh", build / "test-preferences"], env, log=logs / "preferences-zh.txt")
        else:
            run([meson, "test", "-C", build, "preferences", "application-preferences", "application", "reminders", "--print-errorlogs"], env, log=logs / "preferences.txt")
    elif args.action == "panel-test":
        with tempfile.TemporaryDirectory(prefix="cwc-panel-") as temporary:
            temporary = Path(temporary)
            prefix = temporary / "prefix"
            panel_build = ROOT / "build-panel-test"
            libdir = args.libdir or panel_library_directory(env)
            setup = [meson, "setup", panel_build, ROOT, "--prefix=" + str(prefix), "--libdir=" + libdir]
            if (panel_build / "meson-private/coredata.dat").exists():
                setup.append("--reconfigure")
            run(setup, env, log=logs / "panel-setup.txt")
            run([meson, "compile", "-C", panel_build], env, log=logs / "panel-build.txt")
            run([meson, "install", "-C", panel_build, "--no-rebuild"], env, log=logs / "panel-install.txt")
            panel_session(prefix, panel_build, build, env, logs, temporary / "probe", edges=args.edges, scale=args.scale, screen=screen, monitors=args.monitors)
    elif args.action == "installed-panel-test":
        prefix = Path(args.prefix).expanduser().resolve()
        for relative in ("bin/clock-with-caldav", "share/xfce4/panel/plugins/clock-with-caldav.desktop",
                         "share/dbus-1/services/org.xfce.ClockWithCalDAV.service"):
            if not (prefix / relative).is_file():
                parser.error("Install the application before checking: " + str(prefix / relative))
        with tempfile.TemporaryDirectory(prefix="cwc-installed-panel-") as temporary:
            panel_session(prefix, build, build, env, logs, Path(temporary) / "probe", installed=True, edges=args.edges, scale=args.scale, screen=screen, monitors=args.monitors)
    elif args.action == "interaction-test":
        env["G_DEBUG"] = "fatal-criticals"
        env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
        (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
        run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", ROOT / "tests/run-isolated.sh", build / "test-interaction"], env, log=logs / "interaction.txt")
    elif args.action == "ui-test":
        run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", ROOT / "tests/run-isolated.sh",
             build / "test-ui", build / "test-artifacts"], env, log=logs / "ui.txt")
    elif args.action == "inbox-background-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        env.pop("PYTHONPATH", None)
        env.update(CWC_TEST_INBOX_MODE="1", CWC_TEST_MEETING_BIN=str(build / "test-inbox-monitor"), CWC_TEST_MEETING_TIMEOUT="180", CWC_TEST_APP_BIN=str(build / "clock-with-caldav"), CWC_TEST_CLOSE_HELPER=str(ROOT / "tests/close-calendar-window.py"), CWC_TEST_ARTIFACTS=str(build / "test-artifacts"), LC_ALL="C.UTF-8", LANGUAGE="en", G_DEBUG="fatal-criticals")
        (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
        local_python = ROOT / ".test-venv/bin/python"
        test_python = os.environ.get("CWC_TEST_PYTHON", str(local_python) if local_python.exists() else "python3")
        run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", "--timeout", "200", "--control", ROOT / "tests/run-meeting-client.py"], env, log=logs / "inbox-monitor.txt")
    elif args.action == "inbox-i18n-test":
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        locales = build / "test-locales"
        locales.mkdir(parents=True, exist_ok=True)
        run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"], env)
        env.update(LOCPATH=str(locales), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN", CWC_TEST_LOCALEDIR=str(build / "po"), CWC_TEST_ARTIFACTS=str(build / "test-artifacts"), G_DEBUG="fatal-criticals", CWC_TEST_INBOX_MODE="1", CWC_TEST_MEETING_BIN=str(build / "test-inbox-ui"))
        env.pop("PYTHONPATH", None)
        run(["xvfb-run", "-a", str(ROOT / ".test-venv/bin/python"), ROOT / "tests/run-radicale.py", "--control", ROOT / "tests/run-meeting-client.py"], env, log=logs / "inbox-ui-zh.txt")
    elif args.action in ("search-i18n-test", "export-i18n-test", "import-i18n-test", "transfer-i18n-test", "people-i18n-test", "free-busy-i18n-test", "meeting-i18n-test"):
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        locales = build / "test-locales"
        locales.mkdir(parents=True, exist_ok=True)
        run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"], env)
        env.update(LOCPATH=str(locales), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN", CWC_TEST_LOCALEDIR=str(build / "po"), CWC_TEST_ARTIFACTS=str(build / "test-artifacts"), G_DEBUG="fatal-criticals")
        (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
        target = {"meeting-i18n-test": "meeting-ui", "free-busy-i18n-test": "free-busy-ui", "people-i18n-test": "people-ui", "transfer-i18n-test": "transfer-ui", "export-i18n-test": "export", "search-i18n-test": "search", "import-i18n-test": "import-ui"}[args.action]
        run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", ROOT / "tests/run-isolated.sh", *([ROOT / "tests/run-with-keyring.sh"] if target in ("free-busy-ui", "meeting-ui") else []), build / ("test-" + target)], env, log=logs / (target + "-zh.txt"))
    elif args.action in ("caldav-test", "caldav-ui-test", "caldav-interaction-test", "calendar-live-test", "auth-test", "conflict-test", "offline-test", "replay-test", "sync-test", "sync-account-throttle-test", "sync-deadline-test", "sync-components-test", "future-test", "resource-test", "search-test", "export-test", "import-test", "import-ui-test", "transfer-test", "people-test", "free-busy-test", "meeting-test", "inbox-test"):
        local_python = ROOT / '.test-venv/bin/python'
        test_python = os.environ.get("CWC_TEST_PYTHON", str(local_python) if local_python.exists() else "python3")
        if args.action not in ("sync-account-throttle-test", "sync-deadline-test"):
            env.pop("PYTHONPATH", None)
        if args.action in ("meeting-test", "inbox-test"):
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            if args.action == "inbox-test": env["CWC_TEST_INBOX_MODE"] = "1"
            targets = (("inbox", False), ("inbox-ui", True)) if args.action == "inbox-test" else (("meeting-backend", False), ("meeting-ui", True))
            for target, graphical in targets:
                env["CWC_TEST_MEETING_BIN"] = str(build / ("test-" + target))
                command = [test_python, ROOT / "tests/run-radicale.py", "--control", ROOT / "tests/run-meeting-client.py"]
                run((["xvfb-run", "-a"] if graphical else []) + command, env, log=logs / (target + ".txt"))
        elif args.action == "free-busy-test":
            env["G_DEBUG"] = "fatal-criticals"
            run([ROOT / "tests/run-isolated.sh", build / "test-scheduling"], env, log=logs / "scheduling.txt")
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run([test_python, ROOT / "tests/run-radicale.py", build / "test-free-busy"], env, log=logs / "free-busy-caldav.txt")
            run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", build / "test-free-busy-ui"], env, log=logs / "free-busy-ui-caldav.txt")
        elif args.action == "people-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run([test_python, ROOT / "tests/run-radicale.py", "--control", build / "test-people-transport"], env, log=logs / "people-transport-caldav.txt")
            run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", build / "test-people-ui"], env, log=logs / "people-ui-caldav.txt")
        elif args.action == "transfer-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run([test_python, ROOT / "tests/run-radicale.py", "--timeout", "120", build / "test-transfer"], env, log=logs / "transfer-caldav.txt")
            run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", build / "test-transfer-ui"], env, log=logs / "transfer-ui-caldav.txt")
        elif args.action == "calendar-live-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_WRITER_BIN"] = str(build / "calendar-writer")
            env["CWC_TEST_NOTIFICATION_SERVER"] = str(ROOT / "tests/notification-server.py")
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", build / "test-calendar-live"], env, log=logs / "calendar-live-caldav.txt")
        elif args.action == "caldav-interaction-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", "--timeout", "300", build / "test-interaction"], env, log=logs / "caldav-interaction.txt")
        elif args.action == "import-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_APP_BIN"] = str(build / "clock-with-caldav")
            run(["xvfb-run", "-a", test_python, ROOT / "tests/run-radicale.py", "--control", build / "test-import"], env, log=logs / "import-caldav.txt")
        elif args.action == "import-ui-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", build / "test-import-ui"], env, log=logs / "import-ui-caldav.txt")
        elif args.action in ("search-test", "export-test"):
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", build / ("test-export" if args.action == "export-test" else "test-search")], env, log=logs / ("export-caldav.txt" if args.action == "export-test" else "search-caldav.txt"))
        elif args.action == "resource-test":
            env["G_DEBUG"] = "fatal-criticals"
            run([test_python, ROOT / "tests/run-radicale.py", "--control", build / "test-resource-live"], env, log=logs / "resource.txt")
        elif args.action == "future-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_APP_BIN"] = str(build / "clock-with-caldav")
            run(["xvfb-run", "-a", test_python, ROOT / "tests/run-radicale.py", "--control", build / "test-future"], env, log=logs / "future.txt")
        elif args.action == "sync-components-test":
            run([test_python, ROOT / "tests/run-radicale.py", "--control", "--timeout", "180", build / "test-sync-components"], env, log=logs / "sync-components.txt")
            env["CWC_TEST_SYNC_SCALE_BIN"] = str(build / "test-sync-components")
            run([test_python, ROOT / "tests/run-radicale.py", "--timeout", "120", ROOT / "tests/run-sync-proxy.py"], env, log=logs / "sync-scale.txt")
            env.pop("CWC_TEST_SYNC_SCALE_BIN", None)
            env["CWC_TEST_SYNC_CRASH_BIN"] = str(build / "test-sync-components")
            run([test_python, ROOT / "tests/run-radicale.py", "--timeout", "120", ROOT / "tests/run-sync-proxy.py"], env, log=logs / "sync-crash.txt")
            env.pop("CWC_TEST_SYNC_CRASH_BIN", None)
            env["CWC_TEST_SYNC_BINDING_BIN"] = str(build / "test-sync-components")
            run([test_python, ROOT / "tests/run-radicale.py", "--timeout", "120", ROOT / "tests/run-sync-proxy.py"], env, log=logs / "sync-binding.txt")
        elif args.action == "sync-account-throttle-test":
            run([meson, "compile", "-C", build], env, log=logs / "build.txt")
            env.pop("PYTHONPATH", None)
            env["CWC_TEST_SYNC_ACCOUNT_BIN"] = str(build / "test-sync")
            run([test_python, ROOT / "tests/run-radicale.py", "--timeout", "120", ROOT / "tests/run-sync-proxy.py"], env, log=logs / "sync-account-throttle.txt")
        elif args.action == "sync-deadline-test":
            run([meson, "compile", "-C", build], env, log=logs / "build.txt")
            env.pop("PYTHONPATH", None)
            env["CWC_TEST_SYNC_DEADLINE_BIN"] = str(build / "test-sync")
            run([test_python, ROOT / "tests/run-radicale.py", "--timeout", "120", ROOT / "tests/run-sync-proxy.py"], env, log=logs / "sync-deadline.txt")
        elif args.action == "sync-test":
            run([test_python, ROOT / "tests/run-radicale.py", "--control", "--timeout", "180", build / "test-sync"], env, log=logs / "sync.txt")
            env.pop("CWC_TEST_SYNC_BINDING_BIN", None)
            env["CWC_TEST_SYNC_BIN"] = str(build / "test-sync")
            run([test_python, ROOT / "tests/run-radicale.py", "--timeout", "120", ROOT / "tests/run-sync-proxy.py"], env, log=logs / "sync-fallback.txt")
        elif args.action == "replay-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_APP_BIN"] = str(build / "clock-with-caldav")
            run(["xvfb-run", "-a", test_python, ROOT / "tests/run-radicale.py", "--control", build / "test-replay"], env, log=logs / "replay.txt")
        elif args.action == "offline-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run(["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", test_python, ROOT / "tests/run-radicale.py", "--control", "--test-path", "/editor/offline-durable-recovery", build / "test-editor"], env, log=logs / "offline.txt")
        elif args.action == "conflict-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            caldav_cases(build / "test-editor", ["--control", "--timeout", "180"], test_python, env, build, logs / "conflict.txt")
        elif args.action == "auth-test":
            env["G_DEBUG"] = "fatal-criticals"
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            run(["xvfb-run", "-a", test_python, ROOT / "tests/run-radicale.py", build / "test-authentication"], env, log=logs / "auth.txt")
            run(["xvfb-run", "-a", test_python, ROOT / "tests/run-radicale.py", "--tls", build / "test-authentication"], env, log=logs / "auth-tls.txt")
        elif args.action == "caldav-ui-test":
            env["CWC_TEST_ARTIFACTS"] = str(build / "test-artifacts")
            (build / "test-artifacts").mkdir(parents=True, exist_ok=True)
            env["G_DEBUG"] = "fatal-criticals"
            run(["xvfb-run", "-a", test_python, ROOT / "tests/run-radicale.py", build / "test-collections"], env, log=logs / "caldav-ui.txt")
            run(["xvfb-run", "-a", test_python, ROOT / "tests/run-radicale.py", "--test-path", "/accounts/remote-account-lifecycle", build / "test-accounts"], env, log=logs / "accounts-caldav.txt")
        else:
            run([test_python, ROOT / "tests/run-radicale.py", build / "test-eds"], env, log=logs / "caldav.txt")
    elif args.action in ("clock-test", "clock-i18n-test", "clock-zoneinfo-test", "clock-render-test", "clock-render-i18n-test"):
        env["G_DEBUG"] = "fatal-criticals"
        run([meson, "compile", "-C", build], env, log=logs / "build.txt")
        if args.action in ("clock-i18n-test", "clock-render-i18n-test"):
            locales = build / "test-locales"
            locales.mkdir(parents=True, exist_ok=True)
            run(["localedef", "--no-archive", "-i", "zh_CN", "-f", "UTF-8", locales / "zh_CN.UTF-8"], env)
            env.update(LOCPATH=str(locales), LC_ALL="zh_CN.UTF-8", LANGUAGE="zh_CN", CWC_TEST_LOCALEDIR=str(build / "po"))
        command = ["xvfb-run", "-a", ROOT / "tests/run-isolated.sh", build / "test-clock", build / "libclock-with-caldav.so", build / "test-artifacts"]
        if args.action.startswith("clock-render-"):
            output=build / "test-artifacts";output.mkdir(exist_ok=True)
            env["CWC_TEST_ARTIFACT_DIR"]=str(output)
            command=["xvfb-run","-a",ROOT / "tests/run-isolated.sh",build / "test-clock-render"]
            run(command,env,log=logs / ("clock-render-zh.txt" if args.action.endswith("i18n-test") else "clock-render.txt"))
        elif args.action == "clock-zoneinfo-test":
            with tempfile.TemporaryDirectory(prefix="cwc-zoneinfo-") as temporary:
                database = Path(temporary) / "zoneinfo"
                for name, source in {"UTC": "UTC", "Etc/UTC": "UTC", "Asia/Singapore": "Asia/Singapore", "Cwc/Test": "UTC"}.items():
                    target = database / name
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(Path("/usr/share/zoneinfo") / source, target)
                for name in ("zone.tab", "zone1970.tab", "tzdata.zi", "Broken"):
                    (database / name).write_text("zoneinfo metadata\n")
                env.update(TZDIR=str(database), CWC_TEST_ZONEINFO="1")
                run(command, env, log=logs / "clock-zoneinfo.txt")
        else:
            run(command, env, log=logs / ("clock-zh.txt" if args.action == "clock-i18n-test" else "clock.txt"))
    elif args.action == "install":
        run([meson, "install", "-C", build], env)
    elif args.action == "uninstall":
        ninja = shutil.which("ninja", path=env["PATH"])
        if not ninja:
            parser.error("Install Ninja or prepare the project SDK")
        run([ninja, "-C", build, "uninstall"], env)

if __name__ == "__main__":
    main()
