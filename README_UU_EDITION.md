# Moonlight V+ — macOS UU远程风格优化版 (`UU Edition v2`)

基于开源项目 [qiin2333/moonlight-qt](https://github.com/qiin2333/moonlight-qt) (`v6.5.11`) 与上游 [moonlight-stream/moonlight-qt](https://github.com/moonlight-stream/moonlight-qt) 深度定制，专为 **macOS 远程控制 Windows 桌面与游戏串流** 打造的现代化交互版本，全面对标网易 UU远程的窗口化、悬浮控制与键鼠效率体验。

> 直接下载开箱即用的 Apple Silicon (`arm64`) 安装包，请前往本仓库 **[Releases](../../releases)** 页面下载 `Moonlight-VPlus-6.5.11-UU-Edition-arm64.dmg`。

---

## 核心特性一览

### 1. 默认窗口化启动 & 全屏一键退回窗口
- **默认居中窗口化启动**（82% 桌面自适应居中），打开串流不再强制接管整个 macOS 全屏 Space。
- **全屏下 3 种一键退回窗口方式**：
  1. 点击顶部悬浮胶囊右侧常驻高亮按钮 **`↙ 退回窗口`**；
  2. 点击串流控制中心首格 **`退回窗口`** 卡片；
  3. 键盘按下 **`Ctrl + Option + Enter`** 或 **`Cmd + Shift + F`**。
- 退出全屏自动释放游戏鼠标锁定、校准窗口居中比例并恢复桌面自由指针。

### 2. 三态智能悬浮胶囊（实时遥测 + 全屏贴边自动半隐）
- 全天候作为 `NSWindowCollectionBehaviorFullScreenAuxiliary` 顶层辅助子窗口挂载，在 macOS 原生绿灯全屏及任意 4K 分辨率下均稳定置顶、绝不丢失。
- 默认置于顶部正中（不遮挡远端 Windows 最大化窗口右上角 `[— □ ✕]` 按钮），支持自由拖拽与边缘磁吸。
- 内嵌 **动态信号健康灯**（绿 `<25ms` / 黄 `25~60ms` / 红 `>60ms`）与实时 **`ms · 帧率`** 微屏。
- 全屏静置 **3.2 秒自动贴边半隐收折**，鼠标移入瞬间丝滑弹出；支持 **`Ctrl + Option + G`** 临时隐藏/显示悬浮球。

![三态智能悬浮胶囊](docs/uu-edition/uu_capsules_preview.png)

### 3. UU远程风格「串流控制中心」
- **顶部五宫格高频快捷栏**：`退回窗口/全屏` · `小窗置顶` · `只看防触` · `游戏鼠标` · `画面截图`。
- **五档画质一键胶囊**：`省流 720P` / `高清 1080P` / `超清 2K` / `蓝光 4K` / `原画 4K144`，点击后会话内自动无缝热重连生效。
- **内联无级码率滑块**（`500 kbps – 800 Mbps`）、**分辨率与帧率热切**、**HDR / YUV 4:4:4 真彩 / V-Sync / Frame Pacing / HUD**、**本机零延迟静音**、**小窗置顶与 4 档窗口不透明度**（`100% / 85% / 70% / 55%`）。

<p align="center">
  <img src="docs/uu-edition/uu_panel_fullscreen_level0.png" width="320" alt="串流控制中心主面板" />
  <img src="docs/uu-edition/uu_panel_remote_tools.png" width="320" alt="远端指令与多屏切换" />
</p>
<p align="center">
  <img src="docs/uu-edition/uu_panel_window_settings.png" width="320" alt="窗口与小窗设置" />
  <img src="docs/uu-edition/uu_panel_res_fps.png" width="320" alt="分辨率与帧率设置" />
</p>

### 4. macOS 效率神器四件套
- **Mac `Command (⌘)` 智能快捷键映射（默认开启）**：自动将 `⌘ + C/V/X/Z/A/S/F/W/T/R/N/P` 等编辑与浏览器快捷键翻译为远端 Windows `Ctrl` 组合键（支持 `⌘ + Shift + Z/T`），彻底告别窗口模式下 `⌘+C` 误输入字母 `c` 覆盖文字的痛点；同时保留全屏下 `⌘+D/E` 与单按 `⌘` 呼出开始菜单。
- **观看模式（只看不控防误触）**（`Ctrl + Option + V`）：搭配「小窗置顶」监看下载/渲染/排队进度时，锁定所有发往远端的键鼠与手柄输入，防止鼠标划过误触。
- **零权限原生 4K 无损截图**（`Ctrl + Option + S`）：直接从 VideoToolbox / FFmpeg 解码帧提取原生分辨率画面（无需 macOS 录屏权限、不带悬浮球与指针），自动写入剪贴板（直接 `⌘+V` 粘贴）并保存至 `~/Pictures/Moonlight Screenshots`。
- **远端系统指令与多屏切换箱**：一键循环切屏（`Ctrl + Option + D`）或指定显示器 `1/2/3`，一键发送 `任务管理器 (Ctrl+Shift+Esc)`、`Win+D`、`Win+E`、`Alt+Tab`、`Win+Shift+S`、`Ctrl+Alt+Del`、`Win+L`、`Alt+F4`。

---

## 快捷键速查

| 快捷键 | 功能 |
| :--- | :--- |
| **`Ctrl + Option + Enter`** | 全屏下一键退回窗口化；窗口下切换「桌面自由鼠标 / 游戏锁定鼠标」 |
| **`Cmd + Shift + F`** | 快速退回窗口化 / 切换全屏 |
| **`Ctrl + Option + M`** | 呼出 / 收起「串流控制中心」（兼容 `Ctrl + Alt + Shift + O`） |
| **`Ctrl + Option + G`** | 全屏下隐藏 / 恢复悬浮胶囊 |
| **`Ctrl + Option + V`** | 开启 / 解锁「观看模式（只看不控防误触）」 |
| **`Ctrl + Option + S`** | 无损截取当前远端全分辨率画面（写入剪贴板 + 保存 PNG） |
| **`Ctrl + Option + D`** | 循环切换远端下一块显示器（Sunshine 多屏） |
| **`⌘ + C/V/X/Z/A/S/F/W/T/R`** | 映射为远端 Windows `Ctrl + 对应键` |

---

## 开源协议与致谢

本项目遵循上游 [GPL-3.0](LICENSE) 协议开源，致谢：
- [moonlight-stream/moonlight-qt](https://github.com/moonlight-stream/moonlight-qt)
- [qiin2333/moonlight-qt](https://github.com/qiin2333/moonlight-qt) (Moonlight V+ / AlkaidLab)
