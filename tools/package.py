#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Export deterministic source archives and build local deb/rpm packages."""
import argparse
import contextlib
import gzip
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE_ITEMS = (".github", "AUTHORS", "COPYING.GPL-2", "COPYING.LGPL-2.1",
                "LICENSE", "PLAN.md", "README.md", "meson.build",
                "common", "data", "doc", "docs", "packaging", "po", "src", "tests", "tools")


def sdk_environment(sdk):
    env = dict(os.environ)
    if not sdk:
        return env
    sdk = sdk.resolve()
    meson = sdk / "usr/bin/meson"
    if not meson.is_file():
        raise ValueError("SDK does not provide usr/bin/meson: " + str(sdk))
    pkgconfig = [str(path) for path in (sdk / "usr/lib").glob("*/pkgconfig")]
    pkgconfig += [str(sdk / "usr/lib/pkgconfig"), str(sdk / "usr/share/pkgconfig")]
    env["PATH"] = os.pathsep.join([str(sdk / "usr/bin"), "/usr/bin", "/bin", env.get("PATH", "")])
    env["PYTHONPATH"] = str(sdk / "usr/lib/python3/dist-packages")
    env["PKG_CONFIG_PATH"] = os.pathsep.join(pkgconfig + [env.get("PKG_CONFIG_PATH", "")])
    return env


def version():
    found = re.search(r"version:\s*'([0-9][0-9A-Za-z.+-]*)'", (ROOT / "meson.build").read_text())
    if not found:
        raise ValueError("meson.build must define a literal project version")
    return found[1]


def source_files():
    result = []
    for item in SOURCE_ITEMS:
        top = ROOT / item
        if top.is_symlink():
            raise ValueError("Source exports require regular files: " + item)
        if not top.exists():
            raise ValueError("Required source item is missing: " + item)
        for path in sorted(top.rglob("*")) if top.is_dir() else [top]:
            relative = path.relative_to(ROOT)
            if {"__pycache__", ".git", ".hg", ".svn"}.intersection(relative.parts) or path.suffix in (".pyc", ".mo", ".swp"):
                continue
            if path.is_symlink():
                raise ValueError("Source exports require regular files: " + str(relative))
            if path.is_file():
                if path.suffix == ".md" and relative.as_posix() not in ("PLAN.md", "README.md", "doc/DEV_GUIDE.md"):
                    raise ValueError("Markdown documents must be PLAN.md, README.md or doc/DEV_GUIDE.md: " + str(relative))
                result.append((relative.as_posix(), path))
    return sorted(result)


def archive(output, epoch):
    name = "clock-with-caldav-" + version()
    output = output.resolve()
    if output == ROOT or any((ROOT / item).is_dir() and ((ROOT / item) == output or (ROOT / item) in output.parents) for item in SOURCE_ITEMS):
        raise ValueError("Output must be outside source input directories")
    output.mkdir(parents=True, exist_ok=True)
    target = output / (name + ".tar.xz")
    files = [(relative, path.read_bytes(), 0o755 if path.stat().st_mode & 0o111 else 0o644)
             for relative, path in source_files()]
    manifest = "".join(hashlib.sha256(data).hexdigest() + "  " + relative + "\n"
                       for relative, data, mode in files).encode()
    with tempfile.NamedTemporaryFile(dir=output, delete=False) as temporary:
        temp = Path(temporary.name)
    try:
        with tarfile.open(temp, "w:xz", format=tarfile.PAX_FORMAT) as bundle:
            for relative, data, mode in files:
                entry = tarfile.TarInfo(name + "/" + relative)
                entry.size = len(data)
                entry.mode = mode
                entry.mtime = epoch
                bundle.addfile(entry, io.BytesIO(data))
            entry = tarfile.TarInfo(name + "/SOURCE-MANIFEST.sha256")
            entry.size = len(manifest)
            entry.mode = 0o644
            entry.mtime = epoch
            bundle.addfile(entry, io.BytesIO(manifest))
        os.replace(temp, target)
        target.chmod(0o644)
    finally:
        temp.unlink(missing_ok=True)
    checksum = hashlib.sha256(target.read_bytes()).hexdigest()
    target.with_name(target.name + ".sha256").write_text(checksum + "  " + target.name + "\n")
    return target


def debian_version():
    found = re.search(r"^clock-with-caldav \(([^)]+)\)",
                      (ROOT / "packaging/debian/changelog").read_text(), re.M)
    if not found:
        raise ValueError("Debian changelog does not declare a package version")
    return found[1]


def debian_stanzas(text):
    result = []
    for block in re.split(r"\n\s*\n", text.strip("\n")):
        fields = {}
        current = None
        for line in block.splitlines():
            if line.startswith((" ", "\t")):
                if current is None:
                    raise ValueError("Debian control continuation without a field")
                fields[current] += "\n" + line[1:]
            else:
                current, separator, value = line.partition(":")
                if not separator or not current:
                    raise ValueError("Invalid Debian control line: " + line)
                fields[current] = value.lstrip()
        result.append(fields)
    return result


def debian_field(name, value):
    lines = str(value).splitlines() or [""]
    return name + ": " + lines[0] + "\n" + "".join(" " + line + "\n" for line in lines[1:])


def shlib_dependencies(tree, stage, env):
    binaries = [stage / "usr/bin/clock-with-caldav"]
    binaries += list(stage.glob("usr/lib*/**/xfce4/panel/plugins/libclock-with-caldav.so"))
    if len(binaries) != 2 or any(not path.is_file() for path in binaries):
        raise ValueError("Staged package must contain the application and one panel module")
    command = ["dpkg-shlibdeps", "-O"] + ["-e" + str(path) for path in binaries]
    output = subprocess.check_output(command, cwd=tree, env=env, text=True, stderr=subprocess.DEVNULL)
    prefix = "shlibs:Depends="
    line = next((line for line in output.splitlines() if line.startswith(prefix)), None)
    if not line:
        raise ValueError("dpkg-shlibdeps did not return shlibs:Depends")
    return line[len(prefix):]


def strip_binaries(stage, env):
    strip = shutil.which("strip", path=env.get("PATH"))
    if not strip:
        raise ValueError("Install binutils strip before building a local Debian package")
    binaries = [stage / "usr/bin/clock-with-caldav"]
    binaries += list(stage.glob("usr/lib*/**/xfce4/panel/plugins/libclock-with-caldav.so"))
    subprocess.run([strip, "--strip-unneeded", *binaries], env=env, check=True)


def validate_install_tree(stage):
    required = [stage / "usr/bin/clock-with-caldav",
                stage / "usr/share/man/man1/clock-with-caldav.1.gz",
                stage / "usr/share/applications/org.xfce.ClockWithCalDAV.desktop",
                stage / "usr/share/applications/org.xfce.ClockWithCalDAV.OAuth2.desktop",
                stage / "usr/share/dbus-1/services/org.xfce.ClockWithCalDAV.service",
                stage / "usr/share/xfce4/panel/plugins/clock-with-caldav.desktop",
                stage / "usr/share/doc/clock-with-caldav/PLAN.md",
                stage / "usr/share/doc/clock-with-caldav/README.md",
                stage / "usr/share/doc/clock-with-caldav/doc/DEV_GUIDE.md",
                stage / "usr/share/doc/clock-with-caldav/changelog.Debian.gz",
                stage / "usr/share/doc/clock-with-caldav/copyright",
                stage / "usr/share/doc/clock-with-caldav/UPSTREAM_TRANSLATORS",
                stage / "usr/share/doc/clock-with-caldav/docs/OAUTH_REFERENCES.json",
                stage / "usr/share/locale/zh_CN/LC_MESSAGES/clock-with-caldav.mo"]
    required += [stage / "usr/share/locale" / language / "LC_MESSAGES/clock-with-caldav.mo"
                 for language in (ROOT / "po/LINGUAS").read_text().split()]
    missing = [str(path.relative_to(stage)) for path in required if not path.is_file()]
    if missing:
        raise ValueError("Staged package is missing: " + ", ".join(missing))
    markdown = sorted(path.relative_to(stage).as_posix() for path in stage.rglob("*.md"))
    expected_markdown = ["usr/share/doc/clock-with-caldav/PLAN.md",
                         "usr/share/doc/clock-with-caldav/README.md",
                         "usr/share/doc/clock-with-caldav/doc/DEV_GUIDE.md"]
    if markdown != expected_markdown:
        raise ValueError("Installed Markdown must contain PLAN.md, README.md and doc/DEV_GUIDE.md: " + ", ".join(markdown))
    executable = stage / "usr/bin/clock-with-caldav"
    if not os.access(executable, os.X_OK):
        raise ValueError("Installed application is not executable")


def install_debian_metadata(tree, stage):
    documentation = stage / "usr/share/doc/clock-with-caldav"
    documentation.mkdir(parents=True, exist_ok=True)
    shutil.copy2(tree / "packaging/debian/copyright", documentation / "copyright")
    changelog = (tree / "packaging/debian/changelog").read_bytes()
    (documentation / "changelog.Debian.gz").write_bytes(gzip.compress(changelog, mtime=0))
    man = stage / "usr/share/man/man1"
    man.mkdir(parents=True, exist_ok=True)
    page = (tree / "packaging/debian/clock-with-caldav.1").read_bytes()
    (man / "clock-with-caldav.1.gz").write_bytes(gzip.compress(page, mtime=0))


def write_binary_control(tree, stage, shlibs):
    source, binary = debian_stanzas((tree / "debian/control").read_text())
    depends = binary.get("Depends", "").replace("${shlibs:Depends}", shlibs).replace("${misc:Depends}", "")
    depends = ", ".join(part.strip() for part in depends.split(",") if part.strip())
    architecture = subprocess.check_output(["dpkg", "--print-architecture"], text=True).strip()
    installed_size = (sum(path.stat().st_size for path in stage.rglob("*") if path.is_file()) + 1023) // 1024
    fields = [("Package", binary["Package"]), ("Version", debian_version()),
              ("Architecture", architecture), ("Maintainer", source["Maintainer"]),
              ("Installed-Size", installed_size), ("Depends", depends)]
    for name in ("Recommends", "Suggests", "Section", "Priority", "Description"):
        value = binary.get(name) if name in binary else source.get(name)
        if value:
            fields.append((name, value))
    control = stage / "DEBIAN/control"
    control.parent.mkdir(mode=0o755)
    control.write_text("".join(debian_field(name, value) for name, value in fields))
    control.chmod(0o644)
    md5sums = []
    for path in sorted(stage.rglob("*")):
        if path.is_file() and "DEBIAN" not in path.relative_to(stage).parts:
            md5sums.append(hashlib.md5(path.read_bytes()).hexdigest() + "  " + path.relative_to(stage).as_posix())
    sums = stage / "DEBIAN/md5sums"
    sums.write_text("\n".join(md5sums) + "\n")
    sums.chmod(0o644)
    return binary["Package"], debian_version(), architecture


def normalize_mtimes(root, epoch):
    for path in sorted(root.rglob("*"), reverse=True):
        os.utime(path, (epoch, epoch), follow_symlinks=False)
    os.utime(root, (epoch, epoch), follow_symlinks=False)


def direct_deb(tree, work, output, epoch, sdk):
    env = sdk_environment(sdk)
    env["SOURCE_DATE_EPOCH"] = str(epoch)
    meson = shutil.which("meson", path=env.get("PATH"))
    if not meson:
        raise ValueError("Install Meson or pass --sdk with a prepared project SDK")
    multiarch = subprocess.check_output(["dpkg-architecture", "-qDEB_HOST_MULTIARCH"], text=True).strip()
    build, stage = work / "build", work / "package-root"
    subprocess.run([meson, "setup", build, tree, "--prefix=/usr", "--libdir=lib/" + multiarch,
                    "--buildtype=release", "--wrap-mode=nodownload"], env=env, check=True)
    subprocess.run(["python3", tree / "tools/build-package.py", build], env=env, check=True)
    install_env = dict(env, DESTDIR=str(stage))
    subprocess.run([meson, "install", "-C", build, "--no-rebuild"], env=install_env, check=True)
    install_debian_metadata(tree, stage)
    validate_install_tree(stage)
    strip_binaries(stage, env)
    debian = tree / "debian"
    shutil.copytree(tree / "packaging/debian", debian)
    shlibs = shlib_dependencies(tree, stage, env)
    package, release, architecture = write_binary_control(tree, stage, shlibs)
    normalize_mtimes(stage, epoch)
    target = output / f"{package}_{release}_{architecture}.deb"
    temporary = target.with_name("." + target.name + ".tmp")
    temporary.unlink(missing_ok=True)
    try:
        subprocess.run(["dpkg-deb", "--root-owner-group", "-Zxz", "--build", stage, temporary],
                       env=env, check=True)
        os.replace(temporary, target)
    finally:
        temporary.unlink(missing_ok=True)
    checksum = hashlib.sha256(target.read_bytes()).hexdigest()
    target.with_name(target.name + ".sha256").write_text(checksum + "  " + target.name + "\n")
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("source", "deb", "rpm"))
    parser.add_argument("--output", type=Path, default=ROOT / "dist")
    parser.add_argument("--keep-work", action="store_true", help="retain the package build tree for inspection")
    parser.add_argument("--epoch", type=int, default=int(os.environ.get("SOURCE_DATE_EPOCH", "0")))
    parser.add_argument("--sdk", type=Path, help="prepared dependency SDK used for local binary packages")
    parser.add_argument("--deb-backend", choices=("auto", "debhelper", "direct"), default="auto")
    args = parser.parse_args()
    if args.epoch < 0:
        parser.error("epoch must be nonnegative")
    project_version = version()
    if args.kind == "deb":
        release = debian_version()
        if release.rsplit("-", 1)[0] != project_version:
            parser.error("Debian changelog version must match meson.build")
    if args.kind == "rpm":
        release = re.search(r"^Version:\s+(\S+)", (ROOT / "packaging/rpm/clock-with-caldav.spec").read_text(), re.M)
        if not release or release[1] != project_version:
            parser.error("RPM spec version must match meson.build")
    output = args.output.resolve()
    source = archive(output, args.epoch)
    print(source, flush=True)
    env = dict(os.environ, SOURCE_DATE_EPOCH=str(args.epoch))
    if args.kind == "source":
        return
    if args.keep_work:
        temporary = tempfile.mkdtemp(prefix="cwc-package-", dir=output)
        print("Build work:", temporary, flush=True)
        context = contextlib.nullcontext(temporary)
    else:
        context = tempfile.TemporaryDirectory(prefix="cwc-package-", dir=output)
    with context as temp:
        work = Path(temp)
        if args.kind == "deb":
            with tarfile.open(source) as bundle:
                # This archive contains only regular files created above.
                bundle.extractall(work)
            tree = work / ("clock-with-caldav-" + version())
            backend = args.deb_backend
            if backend == "auto":
                backend = "debhelper" if shutil.which("dh") else "direct"
            if backend == "direct":
                target = direct_deb(tree, work, output, args.epoch, args.sdk)
                print(target, flush=True)
            else:
                shutil.copytree(tree / "packaging/debian", tree / "debian")
                subprocess.run(["dpkg-buildpackage", "-us", "-uc", "-b"], cwd=tree, env=env, check=True)
                for path in work.iterdir():
                    if path.is_file():
                        shutil.copy2(path, output / path.name)
        else:
            for directory in ("SOURCES", "SPECS", "BUILD", "BUILDROOT", "RPMS", "SRPMS"):
                (work / directory).mkdir()
            shutil.copy2(source, work / "SOURCES" / source.name)
            spec = ROOT / "packaging/rpm/clock-with-caldav.spec"
            subprocess.run(["rpmbuild", "-ba", "--define", "_topdir " + str(work), str(spec)], env=env, check=True)
            for path in work.rglob("*.rpm"):
                shutil.copy2(path, output / path.name)


if __name__ == "__main__":
    main()
