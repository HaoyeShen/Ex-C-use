# Wingpin 1.3.23.26（Windows x64 安装包，修订 R26）

原生 Win32 C++20 自解压安装程序，内含 `Wingpin.exe`、`ecu-hub.exe`、`ecu-mcp.exe`、`Uninstall.exe`、自研 `WPinGfx` 渲染与隐私遮罩组件、协议文件与第三方许可声明。无需另装 Python，无需管理员权限。

**[下载 Wingpin Windows x64 安装包 · 6.4 MB](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r26/Wingpin-1.3.23.26-Setup-x64.exe)**　[SHA-256 校验文件](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r26/Wingpin-1.3.23.26-Setup-x64.exe.sha256)　[对应源码分支](https://github.com/HaoyeShen/Wingpin/tree/codex/windows-1.3.23)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.23-windows-r26)

## 主要改进（R26）

- **修复「没有收到操作后的新画面，已停止任务以避免重复操作」**：
  - `wpin_session.cpp` 新增 `pending_forced_frame` 持久强制帧标志，仅在帧成功发出后清除（此前 `refresh_now.exchange(false)` 在瞬态窗口竞态下可能丢弃操作后强制回帧）。
  - `cpp/src/ecu_hub.cpp` 的 `observe_snapshot` 在等待 1200 ms 未到新帧及隐私恢复后自动发送 `media.frame.refresh` 并继续等待（总计最长 3500 ms），仍严格要求 `seq > after_seq && captured_after`。
- **修复软件全屏（F11 / 无边框视频 / 最大化）导致 AI 共享中断**：
  - `wpin_display_capture.cpp` 将纯瞬态窗口/遮罩竞态帧内重试从 `3×12 ms` 放宽至 `6×16 ms`（前后隐私与 Z 序核验不变）。
  - `wpin_session.cpp` 将纯瞬态竞态容忍窗口从 2 拍提升至 30 拍（约 1 秒），期间保持 `display_frame_held=true` 阻断未核验输入，但不再提前发送 `frames_held` 或销毁 `live`/`visual`（WebRTC）会话。
  - `wpin_session.cpp` / `wpin_input.cpp` 放行覆盖授权显示器的无边框全屏窗口（`IsZoomed == false` 且存在 DWM/±px 外溢）。
- **加速首次启动与就绪轮询**：
  - `wpin_app_main.cpp` / `wpin_app_events.inc` 先行 `ShowWindow` + 首帧 `render_main` + `UpdateWindow`，将凭据读取、浮层初始化移至 `kStartupDeferred`，将 8 客户端发现与窗口枚举移至后台线程 `kStartupLoaded`。
  - `wpingfx_core.cpp` 改为 `SharedGfxFactories` 弱引用共享 `IDWriteFactory` / `ID2D1Factory` / `IWICImagingFactory`。
  - `wpin_session.cpp` 将 `ecu-hub.exe` 就绪轮询从 `50 ms` 缩短为 `8 ms`。
- **保留 R25 全部功能与视觉特效**：原生 Setup 安装包、macOS 两种点击特效（`光环与碎光` / `轻量` / `关闭`）、8 色循环屏幕渐变边框（`EdgeGlowOverlay`）与平滑贝塞尔 `AzureTrail` 尾迹。

## 安装与校验

1. 下载 `Wingpin-1.3.23.26-Setup-x64.exe` 和 `.sha256` 文件，在所在目录校验 SHA-256：

```powershell
Get-FileHash .\Wingpin-1.3.23.26-Setup-x64.exe -Algorithm SHA256
```

安装包 SHA-256：`45515b74d5514999b368d163bd6fa566ef10ddbd1e7612cf506656383b7a07ba`（`6,759,424` 字节）。

2. 双击运行安装向导，按需选择安装目录与快捷方式，点击「立即安装」。安装包暂未经过代码签名，Windows SmartScreen 可能会提示，请先核对来源与校验值。
3. 卸载可在 Windows「应用与功能」中选择 Wingpin，或运行安装目录下的 `Uninstall.exe`（默认保留配置与 API 密钥）。连按两次 `Esc` 可全局急停。

## 验证范围

- 原生验收平台：Windows Server 2012 R2 Datacenter x64
  - 自检 `self-test`：`55/55` PNG、`D3D11-HW`、`hotkey_conflict_test=passed`、`ok=true`（`render_p50=5.35 ms`、`frame_total_p50=13.50 ms`）
  - 交互 UI 审计 `ui_live_audit`：`37/37` 通过
  - 边界、Hub/MCP 与输入：`test_windows_boundary`（`PASS`）、`test_ecu_hub_mcp`（`PASS`，14 工具，`p50=0.35 ms / p95=0.46 ms`）、`shell_input_test`（`ok=true`）
  - 无边框全屏持续共享（`r26_fs_probe`）：外部 `WS_POPUP`（`[-2,-2,1282,722]`，`is_zoomed=false`）伴随浮条抖动，`12/12` 帧正常输出、`0` 帧挂起、`12/12` `visible_windows` 非空、`click_ok=true`
  - 冷启动对比（`Start-Process` → `MainWindowHandle != 0` / `WaitForInputIdle`，各 3 次）：R25 首窗 `115.2 / 62.8 / 49.2 ms`（`idle 178.7 / 119.0 / 102.0 ms`）→ R26 首窗 `63.6 / 42.4 / 65.9 ms`（`idle 137.7 / 117.2 / 131.4 ms`），首次出窗耗时下降 `44.8%`
  - 延迟回归（`PrintWindow`，各 `N=20`）：后台 P50/P95 **`11.01 / 13.48 ms`**（max `20.37 ms`，`20/20 < 50 ms`），WebRTC P50/P95 **`19.22 / 29.36 ms`**（max `30.27 ms`，`20/20 < 50 ms`），共 `40/40 = 100% < 50 ms`
  - 安装与卸载：默认路径覆盖升级、22 文件 SHA-256 校验、快捷方式、注册表（`1.3.23.26`）与原配置/凭据保留均通过；隔离卸载后注册表已移除且配置保留，`iso_removed` 在 10 秒等待窗内仍为 `false`（待后续排查 `cmd` 自删）。
- Windows 10 / 11 尚未完成实机验收；WGC 与单应用音频隔离在旧版 Server 2012 R2 上不可用。

## 许可

[Wingpin（WPin）](https://github.com/HaoyeShen/Wingpin) 采用 [MIT 许可证](../LICENSE)。
