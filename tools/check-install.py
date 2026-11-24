#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify staged installation, required non-Markdown assets and removal."""
import argparse
import json
import os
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
            for path in ("LICENSE", "PLAN.md", "docs/OAUTH_REFERENCES.json"):
                assert (docs / path).is_file(), path
            files = [path for path in Path(temporary).rglob("*") if path.is_file()]
            assert all(path.suffix != ".md" or path.name == "PLAN.md" for path in files)
            catalog = staged / "share/locale/zh_CN/LC_MESSAGES/clock-with-caldav.mo"
            messages = catalog.read_bytes()
            for text in ("网络代理", "手动代理", "使用账号代理", "请输入有效的代理主机和端口", "加载搜索字段", "添加条件（全部匹配）", "查找主体", "使用选中的主体", "找到 %u 个主体", "请选择 CalDAV 日历、任务列表或日志列表", "日历访问权限", "释放已保存的锁", "启用日程提醒", "任务与日志", "任务列表设置", "日志列表设置", "新建任务的默认列表", "嵌入文件", "托管附件", "服务器未提供此日历所属的日历主集合", "服务器附件", "确认核对结果", "操作将直接作用于已保存的日程", "附件操作记录", "清除本地记录", "没有待处理的变更。附件请求请从", "请先保存任务或日志草稿，再管理服务器附件", "另有 %u 条日程", "保存的附件操作记录与此列表类型不一致", "检查待处理变更", "替换当前显示的版本", "已保存在本地，正在等待同步。", "列表的连接已改变，请重新加载列表后再保存。"):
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
            summary = {"files": len(files), "documentation_links": links,
                       "chinese_catalog": True, "panel_module": True,
                       "records_documentation": True, "packaging_documentation": True, "proxy_documentation": True, "uninstall_files": True,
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
