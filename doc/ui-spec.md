# dwm-modern 0-Alpha UI 视觉规范与可配置 Token 表

> 配套可交互 1920×1080 原型：[ui-prototype.html](ui-prototype.html)  
> 品牌定稿图标：[logo.svg](images/logo.svg) / [bar-icon.svg](images/bar-icon.svg)

---

## 1. 核心视觉约束（0-Alpha 实色工程规则）

1. **严格零透明（0-Alpha）**：不依赖合成器（无 `picom`），全套视觉代码禁止 ARGB 半透明、毛玻璃模糊与软阴影，所有颜色均为不透明 `#RRGGBB`。
2. **四阶实色海拔阶梯（Solid Surface Elevation）**：通过 4 阶实色亮度差清晰剥离空间前后层级：
   - `color.bg.canvas`（最底画布/锁屏底色）
   - `color.bg.bar`（顶栏与侧栏底色）
   - `color.bg.surface`（主面板、胶囊、输入法候选框底色）
   - `color.bg.elevated`（搜索浮层、通知卡片、截屏工具条）
3. **1px 精密实色描边（Crisp Hairline Stroke）**：所有浮层与控件严守纯直角矩形（`radius = 0`，冻结非矩形圆角与 `XShape` 裁剪），统一使用 `color.border.subtle` / `color.border.strong` 实色细边与 2px 语义强调条替代模糊投影，防止色块粘连。
4. **主工作区零标题栏**：`dwm` 平铺区不绘制任何窗口标题栏，仅用 `wm.border_px` 焦点边框与非焦点边框区分归属。
5. **纯内存预暗化遮罩**：`dwm-clip shot` 直接在内存 24-bit 像素缓冲上对选区外像素乘以 `shot.mask.dim_factor`（默认 `0.42`）实现聚光灯效果，无需合成器透明。
6. **开源字体与原创图标**：仅使用开源字体（默认 `Inter` / `Noto Sans CJK SC` / `JetBrains Mono`），所有 UI 图标均为纯 Cairo 矢量绘制（左上角系统标采用定稿 3c1 菱形标）。

---

## 2. 集中配色方案（`config/themes/*.theme`）

所有配色 Token 集中收口在独立主题文件中，用户只需切换 `theme.name` 或覆写任意单色 Token，即经 `dwm-core` 热广播同步至全套组件（`dwm`、`dwm-shell`、`dwm-clip`、`dwm-settings`、`dwm-lock`）。

| 类别 | Token 键名 | 深色默认 (`dark`) | 浅色预设 (`light`) | 用途说明 |
|---|---|---|---|---|
| 实色基底 | `color.bg.canvas` | `#0E1116` | `#EAECEF` | 锁屏底色 / 主题基准画布 |
| 实色基底 | `color.bg.bar` | `#141820` | `#F6F8FA` | `dwm-shell/bar` 顶栏与 `dwm-settings` 侧栏 |
| 实色基底 | `color.bg.surface` | `#1A1F29` | `#FFFFFF` | 面板主内容区、胶囊按钮、IME 候选框 |
| 实色基底 | `color.bg.elevated` | `#212734` | `#F0F3F6` | `menu` 浮层、`notify` 卡片、`dwm-clip` 工具条 |
| 实色基底 | `color.bg.hover` | `#2A3242` | `#E3E8EE` | 列表悬停、次级按钮激活 |
| 文本层级 | `color.fg.primary` | `#E6EDF3` | `#1B2028` | 标题、激活 Tab、主输入文本（对比度 ≥ 10:1） |
| 文本层级 | `color.fg.secondary` | `#9BA7B4` | `#57606A` | 状态监控数值、路径前缀、副标题 |
| 文本层级 | `color.fg.muted` | `#636E7B` | `#8C959F` | 快捷键提示、时间戳、空桌面序号 |
| 强调语义 | `color.accent` | `#4F8FF7` | `#2563EB` | 焦点边框、激活桌面胶囊、选区框、当前候选词 |
| 强调语义 | `color.accent.soft` | `#1C2E4A` | `#DBEAFE` | `menu`/`ime`/`Tab` 激活项 0-Alpha 实色底衬 |
| 强调语义 | `color.brand` | `#70E1F5` | `#0891B2` | 3c1 菱形系统标核心线条点缀色 |
| 强调语义 | `color.success` | `#3FB950` | `#1A7F37` | 认证成功环、同步完成、图片徽标 |
| 强调语义 | `color.warning` | `#D29922` | `#9A6700` | Caps/Num 提示灯、资源高占用警告 |
| 强调语义 | `color.urgent` | `#F85149` | `#CF222E` | `dwm` 紧急窗口、高优通知、`dwm-lock` 错误环 |
| 描边体系 | `color.border.subtle` | `#28303D` | `#D0D7DE` | 浮层、卡片与分割线 1px 描边 |
| 描边体系 | `color.border.strong` | `#374151` | `#AFB8C1` | 弹窗外框、输入框强边界 |
| 描边体系 | `color.border.focus` | `#4F8FF7` | `#2563EB` | `dwm` 焦点平铺窗口边框 |
| 描边体系 | `color.border.unfocused` | `#1E242E` | `#D8DEE4` | `dwm` 非焦点平铺窗口边框 |

---

## 3. 壁纸与全量自由度可配置项（`~/.config/dwm-modern/dwm-modern.conf`）

所有界面尺寸、元素开关、布局排布与壁纸策略均不写死在代码中，全部开放配置并可在 `dwm-settings` 中可视化调整：

### 3.1 壁纸（脱离 `.xinitrc`，由 `dwm-shell/wallpaper.c` 接管）
| 键名 | 默认值 | 说明 |
|---|---|---|
| `wallpaper.mode` | `solid` | `solid`（纯色）/ `image`（单张 PNG/SVG）/ `dir_random`（目录随机）/ `builtin_svg`（内置几何 SVG） |
| `wallpaper.color` | `#000000` | 默认纯黑壁纸色值（`mode = solid` 时生效） |
| `wallpaper.path` | `""` | 单张壁纸路径或目录路径 |
| `wallpaper.fit` | `fill` | `fill` / `fit` / `center` / `tile` |
| `wallpaper.interval_sec` | `0` | 目录随机轮换间隔（`0` 表示仅启动/重载时切换一次） |

### 3.2 字体与几何尺寸
| 键名 | 默认值 | 说明 |
|---|---|---|
| `font.ui` | `Inter, Noto Sans CJK SC` | 通用 UI 字体回退链 |
| `font.mono` | `JetBrains Mono, Noto Sans CJK SC` | 终端、监控数值、路径补全、取色字体 |
| `font.size.xs / sm / md / lg` | `11 / 12.5 / 14 / 18` | 角标 / 顶栏 / 菜单与设置 / 通知标题字号 (px) |
| `font.size.lock_clock` | `76` | `dwm-lock` 居中数字时钟字号 (px，启用等宽数字) |
| `radius.sm / md / lg` | `0 / 0 / 0` | 严守纯直角矩形，已冻结非矩形圆角与 `XShape` 裁剪 |
| `stroke.ui` | `1` | 浮层与控件描边宽度 (px，`0` 可关闭描边) |
| `wm.border_px / wm.gap_px` | `2 / 8` | `dwm` 焦点边框宽度与平铺间隙（`0` 为无隙平铺） |

### 3.3 顶栏与组件自定义开关
| 键名 | 默认值 | 说明 |
|---|---|---|
| `bar.height` | `30` | 顶栏高度（`26–40` px 可调） |
| `bar.position` | `top` | `top` / `bottom` |
| `bar.modules.left` | `logo,tags,layout` | 左侧模块排布顺序与开关（可任意增删重排） |
| `bar.modules.center` | `adaptive_title` | 中部模块 |
| `bar.modules.right` | `kbd,exec,net,disk,sys,ime,quick,tray,clock` | 右侧模块排布顺序与开关 |
| `bar.tab_policy` | `auto_mf` | `auto_mf`（M/F 展开 Tab，T 极简标题）/ `always` / `title_only` |
| `bar.quick_buttons` | `clip,shot,lock` | 快捷按钮组自定义顺序与显隐 |
| `bar.script.<n>.cmd / click / click_interval_ms` | — / — / `0` | 外部状态脚本槽位命令、点击弹窗 Protocol A 命令与打开时独立刷新周期 (ms) |
| `menu.width / menu.max_rows` | `680 / 8` | 瞬弹菜单宽度 (px) 与最大可见行数 |
| `notify.position / max / timeout_ms` | `top_right / 4 / 5000` | 通知停靠四角、最大堆叠数与默认超时 |
| `ime.orientation / ime.page_size` | `horizontal / 5` | 输入法候选框横/竖排与每页候选数 |
| `shot.mask.dim_factor` | `0.42` | 截屏选区外内存预暗化系数（`0.2–0.8`） |
| `wm.pin_above_fullscreen` | `false` | `dwm-clip pin` 贴图窗是否允许压在全屏窗口之上 |
| `lock.idle_sec` | `0` | 空闲自动锁屏秒数（`0` 表示禁用自动锁屏） |
| `lock.wallpaper` | `follow` | `follow`（跟随桌面壁纸）/ `solid` / 指定路径 |

统一顶栏抽屉（`page.c`：`sysmon`、`notify`、`calendar`、`reminder`、`script_popup`）采用统一视觉与交互规范：`bg_elevated` 底色、`1px border_strong` 外框、`bg_bar` 无关闭按钮标题栏、`0px` 紧贴顶栏锚定，点击界外 / `Esc` / 右键 / `FocusOut` / 切换桌面 / 打开其他浮层即关闭。
