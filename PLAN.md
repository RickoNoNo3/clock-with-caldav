# Clock with CalDAV

## 产品范围

项目目录：`~/Programs/clock-with-caldav`。使用 C、GTK 3、Xfce Panel API 和 Evolution Data Server，提供面板时钟、附属月历、普通日程管理、CalDAV 同步和系统通知。

- Clock 覆盖 Analog、Binary、Digital、Fuzzy、LCD、格式、字体、时区、提示、周数、外部命令、面板方向、缩放及设置持久化。
- 点击时钟显示带日程圆点的月历和当日列表，提供新建日程与醒目的“打开日历”入口。
- 主窗口采用单行工具栏，提供日、三日、七日、月视图、日期导航、筛选和搜索。
- 普通日程支持增删改查、拖动改期、全天和跨日、独立起止时区、重复规则与例外、本次／整系列／本次及以后操作、提醒、附件、ICS 导入导出、复制和跨日历移动。
- 账号添加提供 Google、iCloud、CalDAV 和 iCal 地址四种入口，支持自动发现、应用密码、OAuth、Secret Service、TLS 信任与代理设置；iCal 订阅只读。
- 浏览日期范围使用本地缓存，立即更新日期网格并显示加载提示；后台同步负责远端刷新。账户与下属日历分层排列，设置分为常用操作与高级设置。
- 使用 EDS 与 CalDAV 条件写入，维护离线草稿、冲突审查、重试和原始 iCalendar 字段；参与者和组织者作为服务器日程数据保留。
- 产品管理 VEVENT 普通日程。后台仅执行当前支持的事件操作，旧的非事件操作保存在本地。
- 提醒通过 freedesktop.org Notifications 投递，支持确定或关闭，持久记录去重状态并在唤醒后重新核对。
- 使用 gettext 维护英文与简体中文，遵循系统主题、locale、键盘导航与 AT-SPI 规范。

项目仅保留本文件作为 Markdown；源码归档和安装包遵守相同要求。原创代码使用 GPL-3.0-or-later；第三方版权、授权和固定 OAuth 参考来源分别保存在源码头、LICENSE、COPYING、AUTHORS 和 `docs/OAUTH_REFERENCES.json`。

源码规模控制在 GNOME Calendar 的 1.5 倍以内。使用参考基线 37,898 行，上限 56,847 行；项目 `src/`、`tests/`、`tools/`、`common/`、`data/`、`packaging/` 的 C、头文件、Python、Shell、Glade、XML、模板、SQL 与 PHP 源码按文本行数计数，包含注释和空行。

## 本机调试与交付

- [x] 使用实际桌面会话、现有 Google 和 Nextcloud 账号复现同步错误。
- [x] 日历集合地址兼容等价的百分号编码，保留来源和路径分隔符检查。
- [x] 同步令牌按不透明值往返保存，支持 base64 令牌并校验长度、控制字符与 XML 结构。
- [x] 空 DESCRIPTION、LOCATION 等可省略文本字段保持空值语义；其他 iCalendar 解析错误继续由原有校验报告。
- [x] 增量报告省略订阅资源时，通过完整事件查询、multiget、UID／重复实例和 ETag 确认 EDS 缓存，保留原同步令牌。
- [x] 成功使用同 ETag 的本地副本时显示正常同步状态。
- [x] 移除会议、收件箱、参与者编辑、忙闲查询、任务和日志管理的产品入口及相关界面构建；停止旧邀请及任务操作的后台自动执行。
- [x] 安装到本机用户目录并重启实际时钟插件和后台；主窗口读取真实日程，AT-SPI 检查确认同步错误横幅为空，账号入口可用，会议与任务菜单不存在。
- [x] 事件、编辑器、浮窗、日历长流程与源码包回归 5/5 通过；不透明令牌、非法令牌及空文本字段专项通过，并确认非法日期仍被拒绝。
- [x] 日期范围查询直接读取 EDS 缓存，跳过远端修复与连接重试；隐藏日历仅为默认保存位置读取可写状态。
- [x] 日期网格立即切换，加载状态在内容区显示，错误详情可展开并提供账号入口。
- [x] 账户与下属日历分层显示，选中后展示详情；添加提供四种明确入口，自动配置认证并发现日历。
- [x] 账号停用与日历隐藏使用独立措辞；同步错误与上次成功时间在日历详情中展示，技术详情可展开；加载、空范围与全部隐藏提供明确提示。
- [x] 账户、四视图、编辑器、浮窗状态、持久同步状态和后台设置的针对性回归通过；实际桌面检查四种添加入口、日期导航及同步状态，安装到用户目录。
- [x] 提供源码归档、Debian 包和 SHA-256 校验文件的本地生成流程，交付内容包括当前 PLAN.md。

## 源码与构建

`src/panel/` 实现 Clock 与浮窗；`src/app/` 实现主窗口、日程编辑器和账号管理；`src/calendar/` 实现时间、重复、布局、查询与字段保留；`src/backends/` 封装 EDS、CalDAV、凭据、缓存及持久操作；`src/service/` 提供后台同步、认证和系统提醒。测试和开发工具位于 `tests/` 与 `tools/`。

依赖以 `meson.build` 为准。基线为 GTK 3.24、GLib 2.66、Xfce 4.16、EDS 3.40、libical-glib 3.0.8 和 Meson 0.59，并使用 Ninja、gettext、libnotify、libsecret 与 libxml2。

```sh
meson setup build --prefix="$HOME/.local"
meson compile -C build
meson install -C build
~/.local/bin/clock-with-caldav
```

使用项目已有 SDK：

```sh
python3 tools/dev.py setup --build-dir build-current --prefix="$HOME/.local"
python3 tools/dev.py build --build-dir build-current
python3 tools/dev.py install --build-dir build-current
```

`build-current/debug-calendar` 在当前用户的 EDS 会话中只读检查日历；`--sync` 同时验证远端资源并更新本地同步状态，第二个参数可指定来源 UID。输出包含日历名称、协议结构和结果。

```sh
python3 tools/package.py source --output dist
python3 tools/package.py deb --output dist --sdk .deps --deb-backend direct
```

直接 Debian 后端通过 Meson release 构建、分阶段安装、动态依赖解析、符号剥离、标准 control／md5sums 与统一时间戳生成安装包和 SHA-256 校验文件。所需工具为 `dpkg-deb`、`dpkg-shlibdeps`、`dpkg-architecture` 和 `strip`；传统 debhelper 后端可通过 `--deb-backend debhelper` 使用。
