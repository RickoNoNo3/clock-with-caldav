# Clock with CalDAV：开发计划与验收清单

## 1. 目标与交付范围

项目目录：`~/Programs/clock-with-caldav`。

构建面向 Xfce 的 GTK 3 日历应用与原生 panel 插件。时钟覆盖 Xfce 默认 Clock 的功能；点击时钟打开附属浮动窗口，上方为带日程圆点的月日历，下方为所选日期的日程列表，并提供醒目的“打开日历”按钮。完整主窗口提供账号管理、日／三日／七日／月视图及日程增删改查。后台负责 CalDAV 同步与系统通知。

本文件规定开发范围、实现要求与验收条件。下列任务以复选框记录；完成状态以实际源码及验收证据为准。项目仅保留本文件作为 Markdown；安装清单与源码归档仅包含本文件。

产品要求：

- GTK 3 原生界面，遵循 Xfce 的主题、面板与设置习惯。
- 默认 Clock 的完整功能对齐以固定上游版本的源码、设置项及实际操作为依据，截图作为外观与交互参考。
- CalDAV 核心协议及相关扩展建立完整能力矩阵，各项均有实现路径、界面入口与验收用例。
- 中文、英文可用；面向不同 Linux 发行版维护明确的依赖下限与测试范围。
- 提供可公开发布的源码、许可证、第三方声明、构建说明和测试记录。

## 2. 技术路线与组件职责

### 2.1 技术基线

- 实现语言：C，配合 GLib／GObject／GIO。
- 界面：GTK 3.24，GtkBuilder 与 CSS；日期时间使用 GLib 与 libical 的相关能力。
- 面板：libxfce4panel、libxfce4ui、Xfconf，作为独立插件安装并与系统 Clock 共存。
- 构建：Meson、Ninja、pkg-config、gettext。
- 日历后端使用 Evolution Data Server（EDS）的 libecal、libedataserver、GTK 3 版 libedataserverui 与 libical-glib。
- 凭据通过 Secret Service 管理；通知通过 freedesktop.org Notifications，优先使用 libnotify。
- 构建声明的依赖下限为 GTK 3.24、GLib 2.66、Xfce 4.16、EDS 3.40、libical-glib 3.0.8 和 Meson 0.59。对应旧环境的编译和运行结果按兼容性清单验收；发行版提供的传递依赖一并记录。

依赖声明以 `meson.build` 为准。P0 核对后端对账号管理、离线写入、扩展协议、提醒及旧版本 API 的覆盖程度；补充协议实现、应用操作记录和兼容性验收按能力矩阵与对应清单执行。

### 2.2 进程与数据组织

| 组件 | 职责 |
| --- | --- |
| Panel 插件 | 时钟绘制、Clock 设置、附属浮动窗口、打开主窗口 |
| 单实例日历应用 | 多视图、账号管理、日历管理、搜索和编辑器 |
| 用户会话后台服务 | 连接后端、同步、提醒调度、向界面发布变化 |
| 日历领域层 | 查询时间区间、展开重复规则、统一事件与实例的标识和编辑语义 |
| 后端适配层 | 封装 EDS；补足经能力验证确认需要自行实现的协议操作 |

- 插件与应用通过会话 D-Bus／GApplication 互通；接口传递日期、日历标识、UID 与 RECURRENCE-ID。
- 数据由统一后端管理。多个面板实例和主窗口共享同步状态与提醒状态。
- 网络和大规模重复展开采用异步任务；界面线程处理绘制和用户操作。
- 保留完整 iCalendar 数据及未知属性，编辑时仅改动目标字段；使用版本化配置及可迁移的数据结构。
- 明确 EDS 已承担的缓存和同步职责，自建存储负责应用配置、必要的待办操作与提醒确认状态。

## 3. 功能清单

### 3.1 默认 Clock 功能对齐

- [x] 固定 Xfce Clock 参考 tag／commit，逐项登记源码属性、默认值、可见和隐藏配置及验收结果。
- [x] 支持 Analog、Binary、Digital、Fuzzy、LCD 五种模式及全部模式专属设置。
- [x] 数字模式支持仅日期、仅时间、日期与时间的组合布局，预设和自定义格式、独立字体及适用的 Pango markup。
- [x] 对齐秒显示、模拟时钟 24 小时模式、二进制模式、网格、未激活圆点／数码段和模糊精度等选项，以所选上游版本为准。
- [x] 支持自定义提示格式、时区和跟随系统时区；校验错误格式和无效时区并提供反馈。
- [x] 对齐周数、日历命令、系统时间设置工具、垂直旋转及其他上游隐藏选项。
- [x] 时钟更新频率随格式精度调整；休眠恢复、系统时间调整和时区切换后及时刷新。
- [x] 覆盖水平／垂直／deskbar 面板、多行、高 DPI、多个插件实例与面板尺寸变化。
- [x] 支持 panel 的属性、关于、移除、帮助等标准操作，正确保存和恢复设置。
- [x] 默认点击打开集成浮窗；配置外部日历命令时执行该命令，主日历仍可从插件菜单打开。
- [x] 系统时间设置入口调用可用的系统工具，并沿用其权限交互。

### 3.2 附属浮动窗口

- [x] 月日历支持前后月、跳回今天、选择日期、周数和本地化星期起始日。
- [x] 有日程的日期显示小圆点；圆点与列表使用同一账号筛选、可见日历和时区规则。
- [x] 默认选中今天；下方列表随日期选择更新，区分全天、定时、跨日与重复事件。
- [x] 浮窗逐个日历日期计算标记与列表；全天日程使用 DATE 范围，重复实例及例外以 DATE 字段区分身份；月查询分别解析起止午夜，覆盖午夜跳时、被跳过的整日及显示时区切换。
- [x] 条目显示时间、标题和日历颜色；点击打开对应事件，提供快速新建入口。
- [x] 常驻且醒目的“打开日历”按钮打开主窗口并定位到所选日期。
- [x] 展示空列表、加载中、离线、同步失败和重新认证状态。
- [x] 支持再次点击关闭、Esc、点击外部关闭，以及 X11 单屏下的面板自动隐藏和屏幕边缘定位。
- [x] 本机 X11 双逻辑显示器验证左右及上下错位布局，覆盖跨屏移动、四边定位、自动隐藏、底部入口及主窗口焦点。
- [x] 旧 GTK 的双活动输出验证两种布局、运行中几何变化与输出断开／重连；显示器变化关闭浮窗并释放抓取，重开后重新定位。
- [x] 验证 Wayland 的多屏输出变化与 1×／2× 混合缩放。
- [x] 关闭浮窗后恢复键盘输入，打开主日历时将焦点交给主窗口。
- [x] 支持完整键盘导航、屏幕阅读器和大字体。

### 3.3 主窗口与视图

- [x] 单行主工具栏提供日期导航、日／三日／七日／月四个并排的视图按钮、日历筛选、搜索及醒目的新建日程入口；搜索框按需展开，关闭后清除筛选。
- [x] 账号管理位于菜单首项；会议收件箱、任务与日志、待处理变更、ICS 导入导出、跨日期搜索及偏好设置由菜单进入。
- [x] 主窗口快捷键支持新建、今天、前后翻页、四视图切换、搜索及菜单；图标按钮提供辅助名称。

- [x] 日视图：全天区域与 24 小时时间轴，支持重叠事件布局。
- [x] 三日视图：连续三天，按天并列展示时间轴。
- [x] 七日视图：连续七天，按地区星期起始日对齐；双环境验证周日／周一／周六起始、跨年导航及指定日期新建。
- [x] 月视图：完整月份网格，支持跨周事件、溢出数量和展开列表。
- [x] 月视图按标题及条目的实际控件尺寸分配行高；运行中切换 18／28／32 号字体时保持内容边界、恢复行高和单行工具栏，滚动后可查看、编辑及拖动日程。
- [x] 统一提供今天、前后翻页、日期选择、视图切换、日历筛选和搜索。
- [x] 所有视图均支持在日期或时段创建、打开详情、编辑和删除。
- [x] 时间轴支持拖动改期、拖动边缘改时长；月视图支持拖到其他日期；所有操作同步更新编辑器与后端。
- [x] 时间轴支持拖动时在上／下边缘自动滚动，并保持保存后的视口位置。
- [x] 以可操作的菜单／编辑器支持键盘用户完成同样的管理操作。
- [x] 编辑器分别显示和编辑起止时区，按实际时刻校验先后关系；保留扩展参数，冲突审查显示各自时区，全天日期停用时区输入。
- [x] 从实际时刻新建日程时分别处理起止时区，保留到秒；精确表达回拨钟点的第二次出现和固定偏移，全天日程保留当地日期。
- [x] 日期导航和日期列按日历日期推进，分别保存日期与实际时刻；验证午夜跳时和被跳过的整日。
- [x] 定时日程在日／三日／七日视图中按日期和 UTC 偏移分段；显示偏移及延续标识，打开完整日程，内部边缘移动整条日程，起止边缘调整时长，跨日片段拖至日期标题时按抓取日期平移。
- [x] 完成全天与多日的日期处理，并验证日期导航、月视图、浮窗与主窗口在各显示时区中的一致性。
- [x] 搜索覆盖标题、地点和描述，可筛选日历及时间范围，并定位到事件。

### 3.4 编辑器与 iCalendar 数据

- [x] 支持标题、开始／结束、全天、时区、地点、描述、URL、日历选择和多条提醒。
- [x] 支持分类、状态、优先级、透明度、隐私等级、组织者和参与者等字段。
- [x] 支持 RRULE、RDATE、EXDATE、RECURRENCE-ID；提供常用重复规则及高级规则编辑。
- [x] 重复事件支持修改／删除本次、整个系列、本次及以后，并处理规则分拆、例外和关联邀请。

  验收证据：`build/validation/meeting-scoped-results.json` 与 `build/validation/meeting-scoped-ubuntu22-results.json`。本机及 Ubuntu 22.04 各八组相关检查、真实 Radicale 资源读写与恢复、中英文 GTK 保存通过；覆盖普通重复事件三种修改／删除范围，重复会议本次／整系列操作、后续邀请的规则分拆与关联 UID、后续取消／回复的 RANGE、独立例外及参与者参数保留、丢失响应后的独立进程恢复。全天、纽约夏令时和浮动时间验证 RANGE 起点的单次修改／删除及后续状态，EDS 缓存确认保证分拆提交顺序。范围说明见 `tests/test-meeting.c` 与 `tests/test-scheduling.c`；真实调度提供方互操作在 3.6 的对应项验收。

- [x] 支持附件、未知属性和服务端扩展字段的保留、查看及相应管理入口。
- [x] 支持普通日程复制和跨日历移动；跨日历移动处理部分失败与 UID 冲突。
- [x] 已保存日程可导出完整 ICS 系列，保留重复例外、时区和扩展字段，并提供文件替换确认。
- [x] ICS 日程文件按 UID 预览、选择和持久导入，提供完整系列恢复、冲突检查及副本，验证离线重连和部分写入恢复。
- [x] 完整日历可批量导出，处理资源读取失败及重名时区定义，并提供明确结果。
- [x] 保存前检查时间范围与字段合法性；危险操作提供明确确认；失败时保留未保存内容。

### 3.5 账号与日历管理

- [x] 添加、编辑、停用和移除多个账号；支持服务器地址、账号、密码／应用专用密码。
- [x] 支持自动发现与手动 collection URL，显示可访问日历和同步状态。
- [x] 支持需要 OAuth 的服务，依据提供方能力实现登录、刷新、撤销和重新授权；对照开源实现与 OAuth 规范审查行为及安全约束，并通过受控端点验证生命周期。

  验收进度：EDS 3.44.4／3.56.2 与 GOA 3.54.5 对照已登记；系统浏览器授权、精确回调、state／S256 PKCE、十分钟有效期、单次使用、提供方与凭据归属绑定、身份及代理冻结、交换和刷新、共享密钥服务、取消及恢复已实现。本机与 Ubuntu 22.04 各九组中英文回归通过，原定十一项请求检查、五项 URI 处理器检查、九项授权界面检查及十七项令牌检查均通过；当前本机十八项令牌专项通过；本机请求核心 ASan／UBSan 通过。OAuth URI handler 注册通过独立进程的默认 scheme 解析、用户既有处理器保留、URI 参数原样转交、非法输入拒绝及执行文件移除五项回归（`build/meson-logs/testlog.txt`）；写入用户级 Desktop Entry 后刷新 MIME 缓存。运行依赖 `desktop-file-utils` 已列入 Debian／RPM 元数据及打包说明。令牌端点二十种重定向组合的目标请求数为零，HTTP 错误及畸形响应在调试模式下保持授权材料私密。证据见 `build/validation/oauth-bound-*-results.json`、`build/meson-logs/testlog.txt` 与 `src/backends/oauth-source.c`、`src/backends/oauth-request.c`。源码审查确认 EDS 3.44.4／3.56.2 将 OAuth Bearer 绑定到完整 scheme／host／port URI，DAV 的跨来源和 HTTPS 降级重定向不会继承该凭据；令牌端点重定向已通过受控目标零请求检查；新增 CalDAV 受控端点覆盖跨 TLS 端口及 HTTPS 降级到 HTTP，两类跳转目标均未收到 Bearer 头且资源请求成功。后台令牌请求在连接来源仍注册时复核账号名；受控刷新期间改名后，旧令牌不会返回，恢复原账号后可继续读取。`oauth-tokens` 的十八项本机专项通过，覆盖小写 Bearer 类型、额外数组和嵌套提供方字段，以及刷新响应省略新 refresh token 时保留旧值。EDS 3.44.4／3.56.2 与 GOA 3.54.5 的实现和 Google、Outlook、Yahoo 提供方配置均已对照固定源码；差异与测试边界实现对照见 `docs/OAUTH_REFERENCES.json`。

- [x] 实现凭据解锁、认证失败、证书异常、代理及连接超时的可理解反馈。

  验收证据：`tests/test-authentication.c` 以真实 GTK／EDS 密码与证书交互和 Radicale 请求验证错误密码、正确密码恢复、证书拒绝／接受／持久信任、代理 TLS、取消、父窗口销毁及恢复后的日程读写；`tests/test-oauth-tokens.c` 覆盖 OAuth HTTP 400／429／503、畸形响应、未信任证书、代理路由和取消，并校验用户可读错误及敏感材料隐藏。回归日志见 `build/validation/oauth-bound-{native,ubuntu22}-results.json`、`build/validation/oauth-bound-ubuntu22-en.txt` 和 `build/validation/oauth-bound-ubuntu22-zh-accounts-retry.txt`。
- [x] 日历支持创建、删除、重命名、颜色、描述、可见性、默认写入目标和刷新设置。
- [x] 本机及 Ubuntu 22.04 的真实 Nextcloud 验证集合发现、创建、属性及权限回读、事件／任务的独立 HTTP 操作、缓存同步及集合删除；Radicale 的 GTK 创建与重命名保留多行中文描述。
- [x] 明确区分本地移除账号与服务端删除数据，提供本地日历以支持离线使用。
- [x] 识别日历只读权限和服务端组件类型；编辑入口随权限更新。

  验收证据：当前用户的 DAV 权限控制集合元数据编辑和删除；服务端组件集合控制日历类型；ECalClient 只读状态控制日程编辑入口。`python3 tools/dev.py caldav-test` 与 `caldav-ui-test` 覆盖只读权限、集合控件及账号流程。

### 3.6 CalDAV 全功能覆盖与互操作

以 RFC 4791 为核心，结合 WebDAV、iCalendar 及扩展建立逐条可追溯的能力矩阵。每项记录规范章节、服务端能力发现、后端 API、界面入口和测试证据。服务端可选能力按发现结果提供相应操作。

| 能力组 | 必须覆盖的计划内容 |
| --- | --- |
| 发现与连接 | well-known、principal、calendar-home-set、collection 枚举、重定向、认证、TLS |
| 资源操作 | PROPFIND、PROPPATCH、MKCALENDAR、GET、PUT、DELETE 与属性／权限处理 |
| 查询 | calendar-query、calendar-multiget、时间范围、过滤器、分段查询、结果限制及提供方分页扩展 |
| 增量同步 | sync-collection／sync-token、ETag／条件请求、失效令牌后的全量恢复、删除检测 |
| 并发一致性 | If-Match、If-None-Match、冲突检测、比较差异、用户选择及可重试操作 |
| 时区与重复 | VTIMEZONE、UTC、浮动时间、全天日期、重复展开与例外，保留服务端返回的语义 |
| 会议邀请 | RFC 6638、iTIP：发起、更新、取消、接收邀请、参与状态与回复；处理 scheduling inbox／outbox |
| 忙闲 | free-busy-query、可用时间查询及与参与者选择的联动 |
| 附件 | iCalendar ATTACH 与可发现的 managed attachments，上传、下载、删除及权限检查 |
| 其他组件 | VTODO、VJOURNAL 及服务端声明支持的日历组件；提供列表、详情与增删改查入口 |
| 可用性扩展 | 服务端支持的 VAVAILABILITY 等相关扩展的读写、显示与数据往返验证 |

- [x] 对每个能力组完成规范映射和 EDS API 验证，落实补充实现方案。
- [x] RFC 6578 协议读取层：分页、失效 token 的完整恢复、删除记录及错误处理，验证真实 Radicale 和两套 EDS／libsoup 环境。
- [x] token 与完整资源清单的独占锁和原子持久化、损坏及写入中断恢复、账号移除清理，验证独立进程和并发写入。
- [x] 事件来源的 RFC 6578 后台同步：核对注册身份及组件能力，补读变更资源的 UID／类型／重复实例，确认 EDS 缓存后提交 token，按来源间隔运行，并验证报告能力回退、身份／禁用保护及在途取消；两套环境的真实 Radicale 一分钟周期通过。
- [x] 在本机及 Ubuntu 22.04 的真实 Radicale 验证 VEVENT／VTODO／VJOURNAL 混合集合、四来源后台刷新、夏令时与跨时区重复例外、无日期任务、删除重建和独立进程离线读取；受控代理验证连接改变后相同 UID／ETag 的缓存隔离。
- [x] 两套环境的真实 Radicale 验证同步报告、资源补读和缓存确认期间的 SIGKILL：确认子进程持锁、终止后释放锁、保留已提交 token／清单并恢复变更读取。
- [x] 本机真实 Radicale 验证 20 来源队列：挂起报告时 4 个持锁、16 个排队，释放后全部完成；第二轮外部修改更新全部来源的缓存与清单。另以 128 项集合验证首次完整同步、缓存枚举唯一性及二次同步零重复下载；Ubuntu 22.04 的队列验收为 12 来源。连接身份碰撞代理用例确认旧缓存不串入新地址；Radicale 与 Nextcloud 私有实例互操作均有专项通过记录。
- [x] 离线读取、新建、编辑、删除及重连后的有序同步、进程退出恢复、重复重试和部分失败均有持久队列与恢复实现；Radicale `/editor/offline-durable-recovery` 专项通过，后台恢复、重试退避及部分提交由 `tests/test-replay.c`、`tests/test-future.c` 覆盖（`build/validation/offline.txt`）。
- [x] 独立 HTTP 客户端更新／删除／新增后，强制刷新更新缓存及 ETag；双环境验证三次断网重连、独立进程离线读取及私有 EDS 服务重启。
- [x] 在真实 Radicale 与 Nextcloud／MariaDB 测量独立 HTTP 修改至自动缓存确认的时延，验证一分钟配置周期、缓存内容及持久 token 一致；两提供方完整停服重连流程通过（`build/validation/refresh-latency-summary.json`）。
- [x] 删除账号时说明未同步修改保留在本机；本机中英文及 Ubuntu 22.04 的实际 GTK／Radicale 流程验证持久草稿内容不变、可从“待处理变更”打开并复制完整 iCalendar，原日历缺失时禁止保存至其他账号（`build/validation/retained-drafts-results.json`、`retained-drafts-regression.txt`、`retained-drafts-ubuntu22-results.json`）。
- [x] 记录持久写入退避、请求取消、任务／日志 `Retry-After`、读取重试、无效响应及单条损坏资源的处理策略、实现入口和验证范围（`src/backends/replay.c`、`src/service/synchronization.c`）。
- [x] 对缺少可选扩展的服务端按能力显示明确说明，并保留标准日程读写等核心操作；扩展入口依据 OPTIONS／PROPFIND 声明启用，错误提示与同步能力回退由本地化界面及 Radicale 代理测试覆盖（`tests/test-sync.c`、相关扩展专项）。
- [x] 在固定 Nextcloud 32.0.15 的私有实例上，通过本机及 Ubuntu 22.04 客户端验证增量清单、条件请求、三次停服重连、独立进程离线读取、EDS 服务重启及一分钟后台刷新。
- [x] 本机及 Ubuntu 22.04 的 Nextcloud 应用事件／任务接口和 GTK 编辑器用例通过，覆盖保存、读取、旧版本拒绝、重复例外及范围操作。
- [x] 捕获 Nextcloud 任务 PUT HTTP 500 的完整应用堆栈，定位为 SQLite 并发写入锁冲突；提供仅开放私有 Unix 套接字的 MariaDB 验收配置。
- [x] 本机及 Ubuntu 22.04 的 Nextcloud／MariaDB 四视图编辑保存通过，逐次独立 HTTP 回读核对标题；旧版环境同实例的事件、六轮任务、四视图及重复系列编辑器九个流程通过。
- [x] 本机及 Ubuntu 22.04 在 Radicale 与 Nextcloud／MariaDB 通过 VTODO／VJOURNAL 三阶段 HTTP 500 恢复：创建前失败、提交更新后响应失败和删除前失败；核对 GTK 持久草稿、跨进程回读、窗口重开、后台恢复及成功写入次数。
- [x] 本机及 Ubuntu 22.04 在 Radicale 与 Nextcloud／MariaDB 验证 VTODO／VJOURNAL 连续三次 HTTP 500，核对第二次、第三次失败后的 10 秒、20 秒退避、到期前等待、持久操作身份及恢复后的资源唯一性。
- [x] 任务与日志的持久写入解析 HTTP 429／503 的 `Retry-After` 秒数及 HTTP 日期，保存服务器指定的等待时间，并与本地指数退避取较晚值。本机及 Ubuntu 22.04 在 Radicale 与 Nextcloud／MariaDB 验证任务和日志的两种等待格式、独立进程回读、窗口重开、到期前无 PUT 和恢复后的资源唯一性。
- [x] 任务与日志的自动刷新保留空白新草稿及其 UID；在途自动查询期间可以继续输入，查询完成后恢复提交与来源切换；受控长查询验证 GTK 响应、取消、对象释放及重新打开。
- [x] 本机及 Ubuntu 22.04 在 Radicale 与 Nextcloud／MariaDB 验证四视图普通日程的鼠标创建、编辑、删除及拖动保存；逐次独立 HTTP 回读核对标题、起止时间和删除结果，提交确认兼容 UTC 的等价表示。
- [x] 后台远程同步对连接错误、HTTP 408／429／5xx 按来源及账号执行 5–300 秒指数退避；Radicale 验证单来源 429 恢复、同账号两个日历共享等待、挂起 REPORT 的 5 秒读取期限，以及连续 503 后 5／10 秒重试间隔（`build/validation/sync-account-throttle.txt`、`sync-deadline.txt`）。EDS 来源超时设置范围为 5–600 秒。
- [x] 其他组件与复杂重复资源的故障恢复：VTODO／VJOURNAL 连续 500、Retry-After 与恢复通过；重复系列分拆在两资源间中断、冲突及后台恢复通过（`build/validation/record-backoff-summary.json`、`journal-server-error-summary.json`、`future.txt`）。
- [x] 任务与日志管理界面、来源和账号本机回归 4/4 通过（`build/validation/records-manager-regression-current.txt`）。
- [x] 定位 EDS 3.44 `ecb_caldav_multiget_response_cb` 断言的触发条件：请求资源链表耗尽后仍进入成功／404 响应回调；保留日志未记录具体多状态响应，诊断见 `build/validation/ubuntu22-alarm-actions-caldav-fatal-criticals.txt`。
- [x] 核对 Ubuntu 22.04 远程日志刷新延迟：管理窗口刷新曾超过 15 秒，分阶段诊断记录见 `build/validation/ubuntu22-retry-after-nextcloud-ready-diagnostic.txt` 。
- [x] 按服务端公开能力完成 Nextcloud 与 DAViCal 互操作和扩展回退：Nextcloud 32.0.15.1／PHP 8.1.2 的日程 CRUD、集合属性、混合 VEVENT／VTODO／VJOURNAL、重复与 DST 例外、128 条资源同步、账号身份与重连、任务 CRUD、标准 ATTACH 和忙闲检查通过（`build/validation/nextcloud-32.0.15-summary.txt`）。未公布托管附件或 scheduling address 的能力显示为不支持。DAViCal 1.1.10 在私有 Ubuntu 22.04／PostgreSQL 14 的 20 组服务检查通过（`build/validation/davical-1.1.10-summary.txt`、`build/validation/nextcloud-provider-extensions.txt`）。客户端扩展入口以 OPTIONS／PROPFIND 能力为依据，不对服务端未实现的扩展作成功承诺。

### 3.7 系统通知与后台生命周期

- [x] 主窗口关闭后，后台服务按用户设置继续同步与提醒；提供用户会话自启动及按需启动。
- [x] 使用 VALARM 解析相对／绝对触发时间、重复规则、例外事件和多条提醒。
- [x] 桌面提醒采用系统 Notification 通道；支持“确定”动作的通知服务提供该动作，其余服务使用普通通知及关闭操作。
- [x] 使用稳定提醒标识和持久投递记录实现去重；覆盖管理器重建、通知服务重启、外部 EDS 提醒提供方接管与释放（`tests/test-reminders.c`、`tests/test-reminder-active.c`、本地及 Radicale 专项）。
- [x] 任务 1：系统提醒恢复测试通过私有 login1 总线触发生产 `PrepareForSleep` 回调链，并覆盖唤醒、隔离时区文件切换、实时时钟漂移、24 小时补发、通知服务和提醒管理器重启、提供者接管、持久完成记录与去重。提醒恢复 4/4、panel 时钟与系统生命周期 6/6、主窗口与后台生命周期 2/2 通过；验收入口为 `src/service/reminders.c` 与 `tests/test-reminder-recovery.c`。
- [x] 事件修改、取消或删除后更新提醒；通知服务重启后恢复可用状态。
- [x] 应用提供的通知交互为确认或关闭；提醒设置管理事件自身的提醒时间。
- [x] 应用创建 DISPLAY 提醒并通过系统 Notification 投递；其他 VALARM 动作及其字段作为 CalDAV 兼容数据完整保留。

## 4. 国际化、兼容性与开源发布

### 4.1 国际化与可访问性

- [x] 事件编辑器与冲突审查按所在显示器工作区限制初始尺寸；双环境中英文在 1920×1080、2 倍缩放下验证底部操作和实际保存。

- [x] 全部用户可见字符串通过 gettext，交付简体中文与英文；支持复数和上下文。
- [x] 日期、月份、星期、12／24 小时制和星期起始日遵循 locale；Clock 对照表及四地区安装 Panel 的日期导航流程通过（`tests/test-clock.c`、`calendar-nav-summary.json`）。
- [x] 事件时区、应用显示时区、panel 时区与系统时区使用独立配置及明确默认值；UTC、系统时区、多个 IANA 时区和跨午夜浮窗筛选通过（`tests/test-agenda-filters.c`、`tests/test-clock.c`）。
- [x] 任务 2：Adwaita 浅色、Adwaita 深色和 HighContrast 的统一界面矩阵 57/57 通过；每种主题覆盖 LTR、中文强制 RTL、18pt 大字号、键盘操作、焦点顺序、AT-SPI，以及提醒、会议、忙闲、参与者、导入、导出和搜索窗口。相关控件已补齐辅助名称；可复现入口为 `tools/dev.py ui-matrix-test`。
- [x] 时区使用 IANA 标识及本地化名称；Fuzzy 模式覆盖中文、英文、AM／PM 上下文和单数形式（`tests/test-clock.c`）。

### 4.2 Linux 兼容性与打包

- [x] 探测开发机环境并建立依赖表，记录最低版本、使用的 API 和可选依赖。
- [x] 本机和 Ubuntu 22.04、Debian 12、Fedora 42、Arch 及 openSUSE Leap 15.6 完成实际构建和运行；四类代表发行版各覆盖 67 组默认测试，并验证 libical 3.0／4.0 与 EDS 3.44—3.62 的兼容分支和相关回归（`build/validation/representative-distributions-summary.json`、`dependency-feature-probes.json`、`compat-core-current-results.json`）。
- [x] X11 为完整验收环境；Wayland 按对应 Xfce 版本测试浮窗定位、焦点、多屏和通知。
- [x] 使用会话 D-Bus 单实例服务和 XDG autostart 实现可移植后台生命周期；用户级启动及启停、服务恢复与单实例窗口流程通过（`src/app/main.c`、`src/service`、偏好和应用专项）。
- [x] 正确处理 panel 插件安装目录、multiarch、XDG 配置／缓存／数据目录及卸载。
- [x] 提供源码构建、用户级和系统级安装说明，以及 deb／rpm 打包基础文件。
- [x] 控制项目代码量在 GNOME Calendar 的 1.5 倍以内：当前产品 C/H 源码 26,534 行；包含测试及脚本的所选源代码文件共 46,993 行（含注释和空行）。GNOME Calendar 的公开代码行统计为 37,898，1.5 倍为 56,847；本项目总文本行数仍低于该上限。计数范围为 `src/`、`tests/`、`tools/`、`common/`、`data/`、`packaging/` 当前源码树及 [GNOME Calendar 行数统计](https://openhub.net/p/gnome-calendar/analyses/latest/languages_summary)。
- [x] 建立本地 EDS 的 1／100／1000 条日程基准，测量读写、预热后首窗、四视图、界面进程内存及空闲 CPU，并制定双环境的本地预算。

### 4.3 许可证与项目治理

- [x] 固定 Xfce Panel 与 GNOME Calendar 参考源码版本，逐文件核对许可证、版权头和资源授权。
- [x] 原创代码采用 GPL-3.0-or-later；纳入上游代码或资源时检查所选文件及依赖的兼容性，并记录各文件的 SPDX 标识。
- [x] 对代码复用保留版权与许可证，对图标、翻译和其他资源分别记录来源；使用可再分发的资源。
- [x] 通过 LICENSE／COPYING、AUTHORS 与各文件 SPDX 标识记录许可证和版权；固定的 OAuth 上游源码版本与摘要保存在 `docs/OAUTH_REFERENCES.json`。
- [x] 项目构建、功能范围与验收流程集中记录在本计划；源码目录、Meson 配置和测试入口按此执行。

## 5. 分阶段实施与完成条件

| 阶段 | 任务 | 完成条件 |
| --- | --- | --- |
| P0 调研与定案 | 依赖探测、上游 Clock 清单、许可证核对、CalDAV 能力矩阵、EDS 原型 | 真实测试服务完成发现和读写；扩展能力与离线策略有明确实现路径；依赖下限可构建 |
| P1 工程与时钟 | 项目骨架、安装、插件注册、Clock 模式及设置 | 对照清单逐项通过，可与系统 Clock 同时使用，重启后配置恢复 |
| P2 数据与账号 | 统一领域层、账号、日历管理、查询、缓存和同步 | 多账号读写及外部修改可见；离线／重连、权限及冲突用例通过 |
| P3 浮窗与主窗口 | 月历圆点、当日日程、打开按钮、四种视图、基础编辑器 | panel 到主窗口再到编辑器的完整操作可用；四视图均完成增删改查 |
| P4 完整协议与编辑 | 重复规则、会议邀请、附件、任务／日志与扩展 | 能力矩阵有对应实现、界面和互操作证据；复杂往返数据保持一致 |
| P5 提醒与稳定性 | 通知、会话后台、恢复、重试、性能与可访问性 | 主窗口关闭和休眠恢复后正确提醒；重复投递、进程异常与大日历用例通过 |
| P6 发布准备 | i18n、跨发行版构建、打包、文档、许可证与发布检查 | 新环境按文档完成安装和端到端验证，发布物与源码一致 |

实施依赖：P0 → P1／P2 → P3 → P4 → P5 → P6。各阶段产出可运行成果；完整发布要求全部功能清单完成。

## 6. 测试与最终验收

- [x] 单元测试：时间区间、全天结束日期、夏令时、闰年、重复实例、系列分拆、提醒去重及冲突比较。
- [x] 集成测试：Radicale、Nextcloud／MariaDB、SabreDAV 覆盖服务发现、同步、条件写入、离线重放、邀请、只读权限、附件及 VEVENT／VTODO／VJOURNAL；未覆盖的真实提供方范围单列于协议 TODO。
- [x] 数据往返测试：ICS 导入／导出覆盖未知属性、中文与 emoji、长描述、多个提醒、VTIMEZONE 和重复例外，并由 CalDAV 回读专项核验（`tests/test-import.c`、`tests/test-export.c`）。
- [x] 界面测试：四种视图、浮窗定位、日期选择、圆点／列表一致性、编辑失败恢复、鼠标与键盘日程操作已在本机及 Ubuntu 22.04 验证（`tests/test-interaction.c`、`tests/test-calendar-live.c`）。
- [x] 安装测试：发行版构建、插件发现、用户会话启动、用户级安装与卸载、升级文件清单和其他文件保留检查通过（`tools/package.py`、`tools/check-install.py`）。
- [x] 任务 6：单条端到端长流程已串联账号发现、日程增删改查、浮窗圆点与列表、四视图、系统通知、独立客户端修改和删除，以及 EDS／CalDAV 后端一致性。正式入口为 Meson `calendar-live` 与 `tools/dev.py calendar-live-test`；本地 EDS、临时 Radicale 四项流程和 Meson `calendar-live` 均通过。协议中立入口通过 `CWC_TEST_DAV_URL`、`CWC_TEST_DAV_USER`、`CWC_TEST_DAV_PASSWORD` 复用于现有 Nextcloud／MariaDB 环境。
- [x] 任务 7：直接 Debian 打包后端使用项目 SDK 完成 release 构建、分阶段安装、动态依赖解析、符号剥离、control／md5sums、版权与压缩 changelog、统一时间戳和校验和生成。打包单元测试 9/9、安装与卸载检查通过；两次独立源码归档及 Debian 包分别逐字节一致。正式本地交付物由 `tools/package.py` 生成到 `dist/`，源码归档和安装包均只包含 `PLAN.md` 一个 Markdown 文件。
- [x] 任务 8：任务 1、2、6、7 已合并。合并态干净构建完成，Meson 完整回归 69/69、Adwaita 浅色／深色／HighContrast 界面矩阵 57/57、许可证与源码包检查、简体中文消息目录解析和 gettext 源文件清单检查均通过。项目只保留 `PLAN.md` 一个 Markdown 文件；源码、Meson／gettext 清单、许可证、翻译、代码量和本地交付流程彼此一致。

## 7. 建议目录结构

```text
clock-with-caldav/
├── PLAN.md
├── meson.build
├── src/
│   ├── panel/          # Clock 绘制、设置、浮窗
│   ├── app/            # 主窗口、视图、编辑器、账号管理
│   ├── service/        # 会话后台、同步协调、提醒
│   ├── calendar/       # 领域模型、查询、重复与时间语义
│   └── backends/       # EDS 与协议适配
├── data/               # GtkBuilder、CSS、图标、desktop、D-Bus 定义
├── po/                 # gettext 翻译
├── tests/              # 单元、集成、ICS fixtures 与服务配置
└── packaging/          # 发行版打包文件
```

## 8. 一手参考资料

- [Xfce Clock 官方说明](https://docs.xfce.org/xfce/xfce4-panel/clock)：显示模式、格式、设置与交互的对照入口。
- [Xfce Panel 官方源码仓库](https://gitlab.xfce.org/xfce/xfce4-panel)：Clock 源码、插件 API 与许可证核对入口。
- [Xfce 4.20 官方功能介绍](https://xfce.org/about/tour)：包括模拟时钟 24 小时模式和 LCD 设置的功能核对依据。
- [GNOME Calendar 官方仓库](https://gitlab.gnome.org/GNOME/gnome-calendar)：日历布局、数据交互及逐文件授权核对入口。
- [EDS libecal API](https://gnome.pages.gitlab.gnome.org/evolution-data-server/libecal/)：日历客户端及提醒相关接口；使用 API 时核对最低版本。
- [RFC 4791：CalDAV](https://www.rfc-editor.org/rfc/rfc4791)、[RFC 5545：iCalendar](https://www.rfc-editor.org/rfc/rfc5545)、[RFC 5546：iTIP](https://www.rfc-editor.org/rfc/rfc5546)。
- [RFC 6638：CalDAV Scheduling](https://www.rfc-editor.org/rfc/rfc6638)、[RFC 6578：WebDAV 同步](https://www.rfc-editor.org/rfc/rfc6578)。
- [RFC 6764：服务发现](https://www.rfc-editor.org/rfc/rfc6764)、[RFC 8607：Managed Attachments](https://www.rfc-editor.org/rfc/rfc8607)、[RFC 7953：Calendar Availability](https://www.rfc-editor.org/rfc/rfc7953)。
- [freedesktop.org Desktop Notifications](https://specifications.freedesktop.org/notification/latest/)：系统通知、动作和能力协商。
