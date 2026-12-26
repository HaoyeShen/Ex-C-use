# Wingpin 1.3.23.25（Windows x64 安装包，修订 R25）

原生 Win32 C++20 自解压安装程序，内含 `Wingpin.exe`、`ecu-hub.exe`、`ecu-mcp.exe`、`Uninstall.exe`、自研 `WPinGfx` 渲染与隐私遮罩组件、协议文件与第三方许可声明。无需另装 Python，无需管理员权限。

**[下载 Wingpin Windows x64 安装包 · 6.4 MB](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r25/Wingpin-1.3.23.25-Setup-x64.exe)**　[SHA-256 校验文件](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r25/Wingpin-1.3.23.25-Setup-x64.exe.sha256)　[对应源码分支](https://github.com/HaoyeShen/Wingpin/tree/codex/windows-1.3.23)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.23-windows-r25)

## 主要改进（R25）

- **原生 Windows 安装程序（替代便携压缩包）**：采用零依赖 C++20 Win32 安装向导（`Wingpin-1.3.23.25-Setup-x64.exe`），内嵌 `zlib` 压缩包与逐文件 `BCrypt` SHA-256 校验，默认安装至 `%LOCALAPPDATA%\Programs\Wingpin`，自动创建桌面与开始菜单快捷方式、写入卸载清单与「应用与功能」项，支持静默参数（`--silent` / `--dir` / `--no-launch` / `--no-desktop` / `--no-startmenu`）。覆盖升级自动保留原有偏好与已保存的 API 密钥。
- **复刻 macOS 两种点击特效 + 关闭**：新增 `SparkLevel` 三段切换（`光环与碎光` / `轻量` / `关闭`），还原 macOS `AzureArt.swift` 扩张光盘、白闪、撕裂月牙波纹、6 枚实心填充直立三角星屑与外层扫掠月牙（`Full`），以及双层圆环加青色绕行月牙（`Subtle`），支持最多 6 个并发重叠播放，在「操作体验 → 高级设置」切换时实时预览。
- **新增 macOS 屏幕渐变边框（`EdgeGlowOverlay`）**：还原 `ControlEdge.swift` 8 色 10.4 秒循环圆锥渐变与 10 层羽化圆角描边，由 4 条无焦点穿透分层边窗渲染，在共享窗口/显示器期间自动显示，已排除出截屏/录像与 `Display-GDI` 隐私遮罩（无黑框）。
- **修复鼠标尾迹缺失**：引入二次贝塞尔平滑飞行插值（不阻塞真实输入）、动态包围盒透明浮层（不再受 `320×220` 裁剪）以及 9 层叠光渐变 `AzureTrail` 尾迹丝带。
- **保留 R21–R24 全部改进**：`PrintWindow` 优先抓取、桌面/任务栏与最大化窗口输入支持、`unknown key` 安全重试、Windows `ctrl+l` 提示修复、瞬态竞态重试与持续共享会话、UI 焕新与 ComCtl32 v6 占位提示字。

## 安装与校验

1. 下载 `Wingpin-1.3.23.25-Setup-x64.exe` 和 `.sha256` 文件，在所在目录校验 SHA-256：

```powershell
Get-FileHash .\Wingpin-1.3.23.25-Setup-x64.exe -Algorithm SHA256
```

安装包 SHA-256：`d7b83047d61b9ca3bf3d8fd8d32abc8257ece4bfd2ea9a34c5dfbb68da113c74`（`6,756,864` 字节）。

2. 双击运行安装向导，按需选择安装目录与快捷方式，点击「立即安装」。安装包暂未经过代码签名，Windows SmartScreen 可能会提示，请先核对来源与校验值。
3. 卸载可在 Windows「应用与功能」中选择 Wingpin，或运行安装目录下的 `Uninstall.exe`（默认保留配置与 API 密钥）。连按两次 `Esc` 可全局急停。

## 验证范围

- 原生验收平台：Windows Server 2012 R2 Datacenter x64
  - 自检 `self-test`：`55/55` PNG、`D3D11-HW`、`hotkey_conflict_test=passed`、`ok=true`
  - 交互 UI 审计 `ui_live_audit`：`37/37` 通过（覆盖 `光环与碎光`/`轻量`/`关闭` 与 `渐变屏幕边缘` 持久化）
  - 边界与输入：`test_windows_boundary`（`PASS`）、`shell_input_test`（`ok=true`，含桌面/任务栏/最大化窗口/按键校验及装饰性浮层排除 `Display-GDI` 核对）
  - 延迟回归（`PrintWindow`，各 `N=20`）：后台 P50/P95 `12.33 / 38.32 ms`（`19/20 < 50 ms`，1 个 `94.78 ms` 尾点），WebRTC P50/P95 `22.09 / 34.86 ms`（`20/20 < 50 ms`，max `45.42 ms`）
  - 安装与卸载：默认路径覆盖安装、22 文件 SHA-256 校验、桌面与开始菜单快捷方式、注册表项与原配置/凭据保留均通过；隔离测试中卸载后注册表项已移除、`cfg_preserved=true`，5 秒等待窗口内空目录自删标志为 `false`（待下版增加重试进一步加固）。
- Windows 10 / 11 尚未完成实机验收；WGC 与单应用音频隔离在旧版 Server 2012 R2 上不可用。

## 许可

[Wingpin（WPin）](https://github.com/HaoyeShen/Wingpin) 采用 [MIT 许可证](../LICENSE)。
