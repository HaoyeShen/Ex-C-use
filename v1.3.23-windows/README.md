# Wingpin 1.3.23.27（Windows x64 安装包，修订 R27）

原生 Win32 C++20 自解压安装程序，内含 `Wingpin.exe`、`ecu-hub.exe`、`ecu-mcp.exe`、`Uninstall.exe`、自研 `WPinGfx` 渲染与隐私遮罩组件、协议文件与第三方许可声明。无需另装 Python，无需管理员权限。

**[下载 Wingpin Windows x64 安装包 · 6.5 MB](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r27/Wingpin-1.3.23.27-Setup-x64.exe)**　[SHA-256 校验文件](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r27/Wingpin-1.3.23.27-Setup-x64.exe.sha256)　[对应源码分支](https://github.com/HaoyeShen/Wingpin/tree/codex/windows-1.3.23)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.23-windows-r27)

## 主要改进（R27）

- **完成 Windows 10 22H2 下 WGC vs `PrintWindow` 交错对照并修复 WGC 尺寸判定**：
  - 修复 `wpin_wgc.cpp` 将 Win10 外框尺寸（`480×320`）与 `DWMWA_EXTENDED_FRAME_BOUNDS`（`466×313`）直接比较而拒绝可调整窗口的 bug；补充 FTM / `DuplicateHandle` 安全销毁与帧队列只保留最新帧。
  - 在无独显虚拟渲染环境（`Microsoft Basic Render Driver`）交错 `N=20` 实测中，`PrintWindow` 明显快于 WGC（`2.9×–4.9×`），因此继续默认使用 `PrintWindow`，WGC 仅作为受限窗口回退。
- **冷启动进一步提速（零白屏闪烁）**：
  - 延迟托盘图标、4 个隐藏子 `EDIT` 与 4 个全局热键至 `kStartupDeferred`，在 `ShowWindow` 前先行完成首帧 Dashboard 绘制并跳过首轮重复光栅化。
  - Win10 22H2 实测（各 3 次）：`gfx_init_ms` `82.5 / 50.5 / 52.2 ms` → `19.1 / 33.8 / 16.1 ms`，`first_render_ms` `204.0 / 147.7 / 135.7 ms` → `88.4 / 88.6 / 83.3 ms`，`first_update_ms` `212.7 / 156.8 / 145.6 ms` → `138.8 / 138.8 / 115.3 ms`；冷启出窗 `ext_hwnd` `265.9 → 170.7 ms`。
- **新增 60fps 前端动效**：
  - 新增 `wpin_anim.hpp` 与 `CommandList::transform_from`，为页面切换、开关滑块、悬停/按压态、状态呼吸光环（~30 Hz，仅可见时触发，静止零重绘）和顶部提示条淡入淡出提供流畅动效；兼容减弱动态效果与原生 `EDIT` 子控件对齐。
- **修复三处 Win10 实测 bug**：
  - **Win10 / RDP 注入签名 32 位截断误报接管**：将 `InputArbiter::kInjectedSignature` 缩短为 32 位安全值 `0x57504543UL`（`"WPEC"`），彻底修复 Win10 22H2 低级鼠标钩子将 `dwExtraInfo` 截断为低 32 位导致的 `user_mouse_takeover` 误停（无需放宽真实人工接管检测）。
  - **卸载目录残留 `install-files.txt`**：在 `wpin_uninstall.cpp` 删除清单前显式调用 `in.close()`，隔离卸载实测 `iso_removed=true`、`reg_removed=true`、`leftover={}`。
  - **动作回执顺序竞态**：在 `wpin_session.cpp` 中先发送 `computer.command.results` ACK，再触发 `request_frame()`。

## 安装与校验

1. 下载 `Wingpin-1.3.23.27-Setup-x64.exe` 和 `.sha256` 文件，在所在目录校验 SHA-256：

```powershell
Get-FileHash .\Wingpin-1.3.23.27-Setup-x64.exe -Algorithm SHA256
```

安装包 SHA-256：`74c2ac3d9b888f6bc7aed7dc0a91f98de1c85e3f01d1f67547c378c30acce8be`（`6,792,192` 字节）。

2. 双击运行安装向导，按需选择安装目录与快捷方式，点击「立即安装」。安装包暂未经过代码签名，Windows SmartScreen 可能会提示，请先核对来源与校验值。
3. 卸载可在 Windows「应用与功能」中选择 Wingpin，或运行安装目录下的 `Uninstall.exe`（默认保留配置与 API 密钥）。连按两次 `Esc` 可全局急停。

## 验证范围

- **Windows 10 Pro 22H2（Build 19045.2604，`Microsoft Basic Render Driver`）**：
  - **终版安装包（`74c2ac3d...`）实测**：
    - 隔离安装与卸载：`install_rc=0`、`file_count=22`、`uninstall_rc=0`、`iso_removed=true`、`reg_removed=true`、`leftover={}`
    - 默认安装：`install_rc=0`、`FileVersion=1.3.23.27`、SHA-256 一致
    - `test_windows_boundary`：`PASS`
    - `--screen`（`Display-GDI 1280×720`）：`ok=true`、`exit_code=0`（双窗真实点击、第二窗激活、密码框像素全黑、急停暂停与停后阻断全通过）
    - 延迟回归（`N=20` 各链路，**`80/80 = 100% < 50 ms`**，`met_50_ms_all_samples=true`）：
      - 普通 `PrintWindow`：后台 P50/P95 **`17.15 / 24.45 ms`**（max `26.17 ms`，`20/20`），WebRTC P50/P95 **`26.14 / 39.13 ms`**（max `41.23 ms`，`20/20`）
      - 低延迟 `PrintWindow-Legacy`：后台 P50/P95 **`16.78 / 20.33 ms`**（max `21.53 ms`，`20/20`），WebRTC P50/P95 **`25.96 / 36.48 ms`**（max `40.93 ms`，`20/20`）
  - **同轮 R27 基线验收（签名修复前构建，UI/Hub/MCP/全屏采集代码未变）**：
    - `self-test`：`55/55` PNG、`D3D11-HW`、`wgc_available=true`、`per_app_audio_supported=false`、`hotkey_conflict_test=passed`、`ok=true`
    - `ui_live_audit`：`37/37` 通过；`test_ecu_hub_mcp`：`PASS`（14 工具，`p50=0.55 ms / p95=1.39 ms`）；`shell_input_test`：`ok=true`；`r26_fs_probe`：`12/12`（`0` 挂起，`click_ok=true`）
  - **已知限制**：Build 19045 不支持单应用音频隔离（需 Build 20348+ / Windows 11）；Windows 11 及配备独显的 Windows 10 实机尚待验收。

## 许可

[Wingpin（WPin）](https://github.com/HaoyeShen/Wingpin) 采用 [MIT 许可证](../LICENSE)。
