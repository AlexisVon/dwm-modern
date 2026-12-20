# dwm-modern 架构设计（闭合审查终版）

## 1. 设计目标与原则

`dwm-modern` 是基于 `dwm` 与 `dwm-st` 深度重构的现代 X11 桌面套件，全套使用 **纯 C11**（`-std=c11 -D_POSIX_C_SOURCE=200809L`）与**单一非递归 `Makefile` + `config.mk`** 构建（零 CMake 依赖），核心遵循四条原则：

1. **微内核 WM + 可破坏上层服务**：`dwm` 退化为全封闭、极稳的窗口管理微内核；所有视觉渲染、壁纸、状态监控、托盘、通知、输入法 UI、菜单、剪贴板全部放入相互隔离的上层进程。
2. **响亮失败、零死锁**：上层进程崩溃由其父级监督器自动拉起；若 `dwm-core` 崩溃或假活（心跳超时）导致熔断触发，`dwm` 将错误打印到 `stderr` 后直接干净自杀退回 TTY——绝不静默卡死、绝不锁死桌面。
3. **数据隔离，渲染聚合**：高内聚的常驻 UI 聚合成单一视觉壳 `dwm-shell`（消除无谓 IPC），同时把有状态的内存数据（`dwm-clip` 剪贴板）与无头逻辑（`dwm-core` 快捷键/配置）彻底隔离。
4. **0-Alpha 实色设计 + 最大自由度可配置**：无合成器依赖（无需 `picom`），主工作区死守 `dwm` 纯平铺零标题栏；小面积交互层采用纯不透明（0-Alpha）四阶实色海拔 + 1px 细描边 + `Xlib/Cairo/Pango` + `XShape` 圆角。全部配色方案集中收口，所有可自定义 UI 元素与壁纸统一抽为运行期配置项并支持热重载（详参 [ui-spec.md](ui-spec.md)）。

---

## 2. 进程拓扑与监督树

整套桌面**常驻核心仅 4 个进程**（`dwm` + `dwm-core` + `dwm-shell` + `dwm-clip`），外加 2 个按需拉起、用完即退的短命工具：

```text
Layer 0: dwm  （常驻 — 纯窗口管理微内核 + Subreaper）
  │  • 零内建键盘快捷键（无 XGrabKey）、零内建状态栏
  │  • 设为 PR_SET_CHILD_SUBREAPER，兜底整棵会话树的僵尸回收与退出清理
  │  • 先完成 dwm.sock bind()+listen()，再 fork 拉起唯一直接子进程 dwm-core
  │  • 2s 心跳看门狗（连续 3 次超时判定假活 → 强杀并计入熔断）
  │  • 熔断触发（10s 内连续失败 3 次）→ 打印报错至 stderr 并干净自杀回 TTY
  ▼
Layer 1: dwm-core  （常驻 — 单线程无头会话核心中枢，零 GUI 依赖，极稳）
  │  • 每 2s 向 dwm.sock 发送心跳；统一 XGrabKey 路由（锁屏期自动暂停）
  │  • 统一配置与主题中枢（~/.config/dwm-modern/，支持热重载与广播）
  │  • 监督 dwm-shell；逻辑接入并下发配置给 dwm-clip；按需拉起短命前端
  │
  ├── [常驻，仅 2 个]
  │   ├──► dwm-shell     统一 0-Alpha 常驻视觉壳（bar / tray / notify / ime / menu / wallpaper）
  │   └──► dwm-clip      纯内存剪贴板守护（文本 + PNG）；按需拉起 shot / pin
  │
  └── [按需短命，平时 0 占用，仅 2 个]
      ├──► dwm-settings  独立 7 分组设置面板（打开拉起、改完推 dwm-core、关闭即退归零）
      └──► dwm-lock      原生 PAM 锁屏（全屏独占 + 预检 + 浮层压制，解锁即退）
```

### 进程生命周期与防死锁契约
- **冷启动就绪顺序**：`dwm` 必须在完成 `dwm.sock` 的 `bind()` 与 `listen()` 之后才 `fork()` 拉起 `dwm-core`，彻底消除 `ENOENT`/`ECONNREFUSED` 冷启动竞态。
- **精准 `PR_SET_PDEATHSIG`**：`dwm-core` 保持单线程，在 `fork()` 后、`execve()` 前于子进程内立刻调用 `prctl(PR_SET_PDEATHSIG, SIGTERM)` 并校验 `getppid() == parent_pid`（不等进入 `main()`），消除父进程在动态链接窗口崩溃导致的孤儿竞态。
- **`dwm-clip` 跨代监督闭环**：`dwm` 启动时调用 `prctl(PR_SET_CHILD_SUBREAPER, 1)`。当 `dwm-core` 重启时，仍在运行的 `dwm-clip` 由 `dwm` 收养并持续监控存活与回收僵尸，新 `dwm-core` 仅作为逻辑客户端/配置下发方接入 `clip.sock`；`dwm` 正常退出或熔断自杀时，统一兜底清理所有残余进程（`SIGTERM` 等待 500ms 后 `SIGKILL` 并 `unlink` sockets）。
- **假活看门狗**：`dwm-core` 每 2 秒向 `dwm.sock` 发送 `ping` 心跳；`dwm` 连续 3 次（6s）未收到心跳即判定 `dwm-core` 假活僵死，主动 `SIGKILL` 并计入熔断重连，彻底消除零 `XGrabKey` 下的永久锁死可能。

---

## 3. 组件职责边界

### Layer 0 — `dwm`（基于上游深度改造）
- **移除**：内建顶栏绘制、内建 `keys[]`/`grabkeys`/`keypress`、硬编码 `tags[]` 名称数组。
- **保留原生黑盒交互**：浮动窗口拖拽与缩放（`movemouse`、`resizemouse`、`snap`）留在 `dwm` 内部原生执行（不向外广播拖拽高频几何）；默认 `Mod4 + 左键` 拖动、`Mod4 + 右键` 缩放，支持 `dwm-core` 通过 `begin_batch` / `bind_btn` / `commit` 原子事务热重绑（零空窗期，并刷新全部已管理客户窗口的被动按钮抓取）。
- **新增**：
  - `PR_SET_CHILD_SUBREAPER` + `dwm-core` 单子进程监督 + 2s 心跳看门狗 + 熔断自杀回 TTY。
  - 动态桌面数 `tagcount`（`1..31`，默认 `1`）；缩减时超出范围窗口归并到最后有效桌面，并同步更新 EWMH `_NET_NUMBER_OF_DESKTOPS`、`_NET_CURRENT_DESKTOP`、`_NET_WORKAREA` 与迁移窗口的 `_NET_WM_DESKTOP`。
  - 原生 Per-Tag 状态：每个桌面独立维护布局模式（`T` 平铺、`M` 单窗、`F` 浮动）、`mfact`、`nmaster`。
  - **四级分层堆叠（重构 `restack()`）**：严格自顶向下维护 4 层：
    1. **Layer 3 — 全屏层**（`_NET_WM_STATE_FULLSCREEN`，覆盖顶栏并临时豁免 strut 扣减）
    2. **Layer 2 — 置顶粘滞层**（`dwm-clip-pin` 与 `_NET_WM_STATE_ABOVE`；提供 `pin_above_fullscreen` 配置开关可覆盖全屏）
    3. **Layer 1 — Dock 层**（`dwm-shell/bar` 受管 `_NET_WM_WINDOW_TYPE_DOCK` 窗口）
    4. **Layer 0 — 常规层**（`Floating` > `Tiled`）
  - **多屏 Strut 避让**：外缘显示器支持标准 `_NET_WM_STRUT_PARTIAL`；拼接屏内侧顶栏由 `dwm` 结合物理 Monitor 几何直接扣减工作区，避免跨屏误挤压。
  - 下行原子状态广播（`_DWM_MODERN_STATE`）与上行控制通道（`dwm.sock`）。

### Layer 1 — `dwm-core`（原创纯 C11，单线程无头）
- 纯无头 `poll` 事件主循环（X11 fd、`core.sock`、`dwm.sock` 心跳、`SIGCHLD` self-pipe、配置重载信号），不链接任何图形库。
- 通过 `XGrabKey` 接管全部全局快捷键，支持运行期改键热重载；收到 `dwm-lock` 的 `lock_enter` 时暂停普通热键路由并拒绝拉起 `menu`/`dwm-settings`，收到 `lock_exit` 后恢复。
- 管理 `~/.config/dwm-modern/`（集中配色方案、UI 自由度参数、壁纸策略、快捷键、鼠标绑定、桌面数与名称、顶栏模块、输入法、锁屏、默认应用），启动及重载时同步至 `dwm`、`dwm-shell`、`dwm-clip` 与底层 `fcitx5`。
- 附带轻量命令行工具 `dwm-ctl`（含 `dwm-ctl menu` 管道模式、`dwm-ctl cfg`、`dwm-ctl svc`、`dwm-ctl wm`）。

### Layer 2 — 常驻进程（仅 2 个）

#### `dwm-shell`（统一 0-Alpha 常驻视觉壳：`Xlib + XShape + Cairo + Pango + D-Bus`）
单进程内按模块解耦，共享同一 X11 Display、Cairo/Pango 上下文与 D-Bus 连接：
- **严格事件循环范式**：每轮循环必须先 `while (XPending(dpy))` 排空 X11 用户态队列 → 再 `while (dbus_connection_get_dispatch_status() == DBUS_DISPATCH_DATA_REMAINS)` 排空 D-Bus 队列 → 计算最近定时器后 `poll()`（X11 fd、DBusWatch fds、`core.sock`、异步 `exec` 管道、`eventfd`、`signalfd`）→ 合并 Dirty Flag 在单帧末尾统一 Cairo 渲染。
- **`wallpaper.c`（原生壁纸管理，替代 `.xinitrc` + `feh`）**：
  - 直接将壁纸绘制到 Root Window Pixmap（`_XROOTPMAP_ID`），由 `dwm-settings` 与 `dwm-core` 统一配置并实时切换；
  - **默认壁纸为纯黑（`#000000`）**；支持纯色、单张 PNG/SVG、目录随机轮换，后续可内置社区通用风格的极简几何 SVG 默认壁纸（经 Cairo 直接光栅化，零外部依赖）。
- **`bar.c`（顶栏与自适应 Tab）**：
  - 左侧：定稿 3c1 极简菱形系统图标（弹出锁屏/重载/设置/退出菜单）、动态桌面胶囊、当前桌面 `T/M/F` 模式标；
  - 中部：`T` 模式极简应用标 + 标题；`M`/`F` 模式自动展开可点击窗口 Tab 条（左键聚焦、中键关闭、滚轮切换；策略可配）；
  - 右侧：全量可配置状态模块流（内置 Caps/Num、网速、多路径磁盘、CPU/RAM/时间 + 外部 `exec` 块：非阻塞管道 + 独立进程组 + 3s 超时 `SIGKILL` + 空输出自动隐藏 + 脚本槽位 `bar.script.<n>.cmd` 与 `bar.script.<n>.click` / `click_interval_ms` Protocol A 弹窗信道）、输入法指示、剪贴板/截图/锁屏快捷按钮、托盘区、时钟与下拉控制面板。
- **`page.c`（统一 0-Alpha 单宿主顶栏抽屉）**：
  - 统一承载 `sysmon`、`notify` 通知中心（含 Reminders 入口）、`calendar`、`reminder`、`script_popup` 5 个顶栏抽屉，共享单一 X11 窗口、无关闭按钮 `bg_bar` 标题栏、`1px border_strong` 描边、`0px` 紧贴顶栏锚定与统一退出契约（点击界外、`Esc`、右键、`FocusOut`、切换桌面或打开其他浮层）。
- **`tray.c`（安全隔离托盘）**：
  - XEmbed 侧获取 `_NET_SYSTEM_TRAY_S0` 时显式将 `_NET_SYSTEM_TRAY_VISUAL` 设为 24-bit TrueColor Visual ID，禁用 `ParentRelative`，嵌入期间安装局部 `XSetErrorHandler` 捕获 `BadMatch`/`BadWindow` 丢弃坏图标（绝不拖崩 `dwm-shell`）；
  - SNI 侧先初始化 `StatusNotifierHost` 再对外注册 `org.kde.StatusNotifierWatcher`，保证 `IsStatusNotifierHostRegistered` 恒真，消除 Qt 客户端丢图标竞态。
- **`notify.c`（桌面通知）**：实现 `org.freedesktop.Notifications` D-Bus，右上角堆叠圆角卡片；收到 `dwm-core` 的锁屏挂起通知时自动静默排队，解锁后再按策略释放，杜绝锁屏明文泄露。
- **`ime.c`（输入法渲染层，可选）**：底层复用 `fcitx5` 无头引擎（关闭 `classicui` 与自带托盘，无需 `fcitx5-configtool`），通过 `kimpanel` D-Bus 协议接管候选框并用统一 0-Alpha Cairo 层渲染，顶栏 `中 / EN` 直接进程内联动。
- **`menu.c`（常驻瞬弹搜索浮层，完全取代 `dmenu`）**：
  - 平时 `XUnmapWindow` 待命，0ms 瞬弹；支持白名单 `[label]command` 与全量 `$PATH` 双模式、全局窗口跳转、剪贴板历史（含 `Enter` 复制 / `Ctrl+S` 保存 / `Ctrl+O` 打开 URL 或路径 / `Ctrl+P` 贴图）；
  - **命令 + 路径参数 Tab 补全**：遇高延迟挂载点或大目录时交由单工作线程异步扫描并通过 `eventfd` 唤醒主循环，绝不冻结顶栏与输入法；
  - **`dwm-ctl menu` 通用管道模式**：设单行最大长度与总条目内存上限，忽略 `SIGPIPE` 安全收尾断开的客户端。

#### `dwm-clip`（纯内存剪贴板与类 Snipaste 套件：`Xlib + XFixes + XShm + XRandR + libpng`）
- **`dwm-clip daemon`**（常驻）：纯内存环形缓冲（最大条数 + 最大总字节双上限，零落盘）。收到非自身 `XFixesSetSelectionOwnerNotify` 时立即异步查 `TARGETS` 并预抓取 `UTF8_STRING`/`image/png`（内容哈希去重），解决源程序关闭丢失问题；`INCR` 分片状态机设 5 秒超时阈值并监听源窗口 `DestroyNotify`，异常中断即刻释放缓冲。
- **`dwm-clip put` / `get` / `list` / `select` / `save`**：管道读写、历史交互及任意文本/图片保存为文件。
- **`dwm-clip shot`**（短命）：使用 `XRRGetScreenResourcesCurrent` 遍历所有 active CRTC 矩形逐块 `XShmGetImage` 拼合（规避异构多屏死区 `BadMatch`），完成后再映射 `override_redirect` 冻结窗并 Grab；选区外在内存做 0-Alpha 定点数 RGB 预暗化（如系数 `0.42`），支持像素放大镜与 `#RRGGBB` 取色、轻量像素标注（矩形/箭头/马赛克/画笔 + 撤销）、直接写入 `dwm-clip daemon` / 落盘 / 一键转贴图。
- **`dwm-clip pin`**（短命）：Layer 2 置顶粘滞无边框 2px 细描边悬浮窗（左键拖动、滚轮缩放、`Esc`/右键关闭）。

### Layer 2 — 按需短命前端（仅 2 个，平时 0 占用）
- **`dwm-settings`**（`Xlib + XShape + Cairo + Pango`）：平时不启动，打开时拉起、关闭即退；左侧 8 分组覆盖整套套件全部配置：
  1. **外观与壁纸**：集中配色方案切换与自定义 Token、字体字号、圆角/描边/间距、壁纸模式（默认纯黑 `#000000` / 纯色 / PNG / 目录随机 / 内置几何 SVG）；
  2. **窗口与桌面**：桌面数与名称/图标、默认 `T/M/F` 模式、焦点边框与平铺间隙、浮动鼠标绑定（`bind_btn`）；
  3. **顶栏与通知**：顶栏高度、左/中/右模块排布与开关、M/F 窗口 Tab 策略、自定义 `exec` 模块、通知角落/堆叠数/超时/免打扰、脚本点击刷新周期（`click_interval_ms`）；
  4. **快捷键**：全局热键绑定编辑；
  5. **剪贴板与截图**：内存条数/字节上限、默认保存目录、截屏预暗系数与 `pin_above_fullscreen`；
  6. **输入法**：输入法顺序、切换热键、候选框横竖排与每页条数（自动同步 `fcitx5`）；
  7. **锁屏与默认应用**：锁屏壁纸/纯色/空闲超时；高频默认应用（浏览器、文件管理器、终端、图片查看器、文本编辑器），直接读写 `~/.config/mimeapps.list`；
  8. **托管服务**：`svc.attached.*` 常驻服务配置、实时运行状态与 Start/Stop/Restart 控制。
- **`dwm-lock`**（`Xlib + XRandR + Cairo + Pango + libpng + libpam`）：原生锁屏，严格防穿透与防锁死：
  - **认证预检**：映射前先执行 `pam_start()` 探测服务名、验证 `unix_chkpwd` 权限并检查 `NoNewPrivs`，不满足拒绝黑屏并在桌面弹窗告警；
  - **协议协同与压制**：启动即发 `lock_enter` 给 `dwm-core` 暂停热键与挂起通知；`XGrabKeyboard`/`XGrabPointer` 最多 1s（10ms 步进）重试，失败则告警退出；订阅 `VisibilityNotify` 及根窗口 `SubstructureNotifyMask`，拦截任何后映射 `override_redirect` 浮层并立即 `XRaiseWindow` 压制（`xsecurelock` 模式）；监听 `RRScreenChangeNotify` 适配热插拔，对接 `systemd-logind` `PrepareForSleep`。

### 配套工具与移除项
- **`dwm-st`**（基于上游改造）：统一有序回退数组 `fonts[]` + `MODE_ALTSCREEN` 感知原生回滚。
- **`dmenu` / `slstatus`**：均已由 `dwm-shell`（`menu.c` + `dwm-ctl menu` / `bar.c`）全面取代，阶段 1 重组工程时移除。

---

## 4. IPC 与状态契约

所有运行时 Socket 位于 `$XDG_RUNTIME_DIR/dwm-modern/`（权限 `0700`），共享协议定义在 `src/common/`（利用 C11 `_Static_assert` 保证编译期对齐）。

### 4.1 `dwm` → 外部：原子 Root Property（`_DWM_MODERN_STATE`）
通过单次 `PropModeReplace` 原子写入全屏汇总帧，彻底避免多屏分次写入互相覆盖。包含全部 Monitor 的物理拓扑与状态：
- 每屏：`{monitor_id, x, y, w, h, primary, focused, tagcount, active_tag_mask}`
- 各桌面（`0..tagcount-1`）：`{index, mode (T|M|F), occupied, urgent}`
- 窗口列表：`{win_id, mon_id, tag_mask, class, title, pid, is_focused, is_floating, is_urgent, is_fullscreen}`

### 4.2 外部 → `dwm`：控制 Socket（`dwm.sock`）
行文本协议（每行一条命令，返回 `ok\n` 或 `err <msg>\n`）：
- 心跳与事务：`ping`、`begin_batch`、`commit`
- 桌面与布局：`set_tags <n>`、`view <idx|mask>`、`toggleview <idx>`、`setlayout <T|M|F>`、`setmfact <delta>`、`incnmaster <delta>`
- 窗口操作：`focus <win_id>`、`focusstack <+1|-1>`、`tag <idx>`、`kill [win_id]`、`togglefloating`、`zoom`、`move <dx> <dy>`、`resize <dw> <dh>`
- 配置与退出：`bind_btn <clear|mod btn move|resize|togglefloat>`、`set_opt <border_px|gap_px|pin_above_fullscreen> <val>`、`focusmon <+1|-1>`、`tagmon <+1|-1>`、`quit`

### 4.3 `dwm-core` 总线（`core.sock`）
- `cfg get <key>` / `cfg set <key> <val>` / `cfg reload`
- `svc status` / `svc restart <dwm-shell|dwm-clip>`
- `lock_enter` / `lock_exit`
- `action <target> <args...>`

### 4.4 `dwm-clip` 总线（`clip.sock`）
长度前缀帧协议，原生承载二进制 `image/png`：
- `PUT <mime> <len>\n<bytes>`
- `LIST` / `SELECT <id>` / `GET <id>` / `SAVE <id> <path>` / `CLEAR`

---

## 5. 配置、主题与壁纸体系

- **视觉规范与全量 Token**：详见 [ui-spec.md](ui-spec.md) 与可交互原型 [ui-prototype.html](ui-prototype.html)。
- **配色方案集中管理**：所有颜色 Token 集中定义在主题段/主题文件中（内置深色/浅色 0-Alpha 预设 + 自由覆写），`dwm-core` 统一解析并向全套组件热广播。
- **壁纸脱离 `.xinitrc`**：默认纯黑（`#000000`），由 `dwm-shell/wallpaper.c` 统一接管并在 `dwm-settings` 中配置（纯色 / PNG / 目录随机 / 内置社区风格极简几何 SVG）。
- **编译期（`dwm`、`dwm-st`）**：仅保留干净通用默认 `config.def.h`，仓库中不包含任何个人路径。

---

## 6. 统一构建与目录结构

采用**单一非递归 `Makefile` + `config.mk`**（`-std=c11 -D_POSIX_C_SOURCE=200809L -MMD -MP`，一次 `make -j7` 并行编出全部内部静态库与二进制到 `build/bin/`）；上游原始授权文件完整归档至 `licenses/`。

```text
dwm-modern/
├── LICENSE                 # 原创部分 MIT 授权
├── licenses/               # 完整保留的上游原始授权文件
│   ├── LICENSE.dwm
│   └── LICENSE.st
├── README.md               # 上游基线 commit、致谢与构建说明
├── Makefile                # 顶层唯一非递归构建与安装入口（C11）
├── config.mk               # 统一编译器、C11 标志、pkg-config 依赖与安装前缀
├── tools/
│   └── gen_logo.py         # 品牌 Logo 与顶栏标生成脚本
├── doc/
│   ├── arch.md             # 本文档（架构设计规范）
│   ├── ui-spec.md          # 0-Alpha 视觉规范与全量可配置 Token 表
│   ├── ui-prototype.html   # 单文件可交互 1920×1080 UI 原型
│   └── images/             # logo.{svg,png} / bar-icon.{svg,png}
├── config/                 # 默认运行期配置模板与内置几何 SVG 壁纸
│   ├── dwm-modern.conf
│   ├── themes/             # 集中配色方案预设（dark.theme / light.theme）
│   ├── wallpapers/         # （可选）社区风格极简默认 SVG 壁纸
│   ├── apps.list
│   └── fcitx5/
└── src/                    # 全部 C11 源码统一收口
    ├── common/             # libdwmcommon.a（IPC 协议、配置/主题解析、通用工具）
    ├── ui/                 # libdwmui.a（0-Alpha Cairo/Pango、XShape 几何缓存基座）
    ├── dwm/                # → build/bin/dwm-modern（四级堆叠微内核 + Subreaper + 看门狗）
    ├── dwm-core/              # → build/bin/dwm-core + build/bin/dwm-ctl
    ├── dwm-shell/             # → build/bin/dwm-shell（bar/tray/notify/ime/menu/wallpaper）
    ├── dwm-clip/              # → build/bin/dwm-clip（daemon/shot/pin/cli）
    ├── dwm-settings/          # → build/bin/dwm-settings（7 分组按需设置面板）
    ├── dwm-lock/              # → build/bin/dwm-lock（按需原生 PAM 锁屏）
    └── st/                 # → build/bin/dwm-st（改造后的 st 终端与 st.info）
```

---

## 7. 分阶段实施路线

1. **阶段 1 — 统一构建骨架与微内核底座（`Makefile` + `src/common/` + `src/dwm/`）**
   - 落地非递归 `Makefile`/`config.mk`、归档 `licenses/`、移除 `dmenu/` 与 `slstatus/`、将 `dwm/`/`st/` 迁入 `src/`；
   - 建立 `src/common/` 协议与配置解析库；改造 `src/dwm/`：剥离内建顶栏与键盘快捷键，实现 `PR_SET_CHILD_SUBREAPER`、先 `listen` 后 `fork dwm-core`、2s 心跳看门狗与熔断自杀、动态 `tagcount` + EWMH 同步、Per-Tag `T/F/M`、四级分层 `restack()`、多屏 Strut、`begin_batch/commit` 事务 `bind_btn` 与原子 `_DWM_MODERN_STATE` 广播。
2. **阶段 2 — 会话中枢（`src/core/` + `dwm-ctl`）**
   - 实现单线程无头 `poll` 循环、`dwm.sock` 心跳与事务客户端、集中主题与配置热重载、全局 `XGrabKey` 路由（含 `lock_enter`/`lock_exit` 协同）、`fork` 后 `execve` 前精准 `PR_SET_PDEATHSIG` 监督与按需前端拉起。
3. **阶段 3 — 剪贴板与类 Snipaste 套件（`src/clip/`）**
   - 实现 `dwm-clip daemon`（非自身变更异步预抓取 + 哈希去重 + `INCR` 5s 超时与 `DestroyNotify` 清理）与 `put/get/list/select/save`；再补齐 `dwm-clip shot`（CRTC 分块 `XShmGetImage` + 0-Alpha 内存预暗化 + 放大镜取色 + 轻量标注）与 `dwm-clip pin`。
4. **阶段 4 — 统一常驻视觉壳（`src/ui/` + `src/shell/`）**
   - 实现 `libdwmui.a`（严格 0-Alpha 实色 + `XShape` 几何缓存，严禁在 `Expose` 重建掩码）；落地 `dwm-shell` 严格 `poll` 范式主循环、`wallpaper.c`（默认纯黑 `#000000` + PNG/SVG）、`bar.c`（3c1 图标 + M/F Tab + 全异步 `exec`）、`tray.c`（24-bit Visual + 局部 `XErrorHandler` + SNI 原子就绪）、`notify.c`、`ime.c`（`fcitx5` `kimpanel`）与 `menu.c`（路径补全工作线程 + `eventfd` + `dwm-ctl menu` 管道）。
5. **阶段 5 — 按需低频工具（`src/settings/` + `src/lock/`）**
   - 落地 7 分组 `dwm-settings`（集中配色方案、UI 自由度参数、壁纸管理、`fcitx5` 同步、核心默认应用 `~/.config/mimeapps.list`）与带 PAM 预检/`xsecurelock` 浮层压制/RandR/`PrepareForSleep` 的 `dwm-lock`。
6. **阶段 6 — 终端改造与收尾（`src/st/` + 默认配置与 SVG 壁纸）**
   - `dwm-st` 升级统一 `fonts[]` 与 `MODE_ALTSCREEN` 感知回滚；完善 `config/` 默认主题、默认几何 SVG 壁纸模板与全套安装验证。
