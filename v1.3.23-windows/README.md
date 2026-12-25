# Wingpin 1.3.23.24（Windows x64 便携版，修订 R24）

适用于 Windows x64 的独立原生便携版，内含 `Wingpin.exe`、`ecu-hub.exe`、`ecu-mcp.exe`、自研 `WPinGfx` 渲染与隐私遮罩组件、协议文件、验证报告及第三方许可。无需另装 Python。

**[下载 Wingpin Windows x64 · 15.5 MB](https://raw.githubusercontent.com/HaoyeShen/Wingpin/refs/heads/codex/downloads/v1.3.23-windows/Wingpin-1.3.23.24-windows-x64.zip)**　[SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Wingpin/refs/heads/codex/downloads/v1.3.23-windows/Wingpin-1.3.23.24-windows-x64.zip.sha256)　[对应源码分支](https://github.com/HaoyeShen/Wingpin/tree/codex/windows-1.3.23)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.23-windows-r24)

## 主要改进（R24）

- 修复 `unknown key` 误中断任务：补齐标点符号与功能键映射，优化空格/加号组合键解析，并将未发送的按键拒绝纳入安全重试。
- 修复 Windows 下规划器在特定路径误提示 `press cmd+l` 的问题，统一使用 `press ctrl+l`。
- 修复应用启动/加载期间瞬态窗口变化误报 `cancelled`：增加同帧校验重试与短暂本地扣留保护（不绕过隐私与 Z 序校验）。
- 修复最大化窗口（如 Chrome/Edge/资源管理器）因 DWM 边框外溢误报 `stale_target` 的问题。
- 修复任务结束或拒绝暂停后强制重共享桌面：仅真正急停/接管进入 `Paused`；切换至「模型」页也不再断开当前共享（密钥修改在整屏共享期间仍保持禁止）。
- 修复整屏共享模式下虚拟指针不显示问题，并在 `Display-GDI` 抓帧中严格跳过纯装饰性指针浮层（显示提问气泡时仍严格遮挡/排除）。
- 保留 R21–R23 全部改进：`PrintWindow` 优先抓取（低延迟无黄框）、桌面/任务栏输入支持、焕新 UI 与 ComCtl32 v6 占位提示字。

## 安装与校验

1. 下载压缩包和 `.sha256` 文件，在所在目录校验 SHA-256：

```powershell
Get-FileHash .\Wingpin-1.3.23.24-windows-x64.zip -Algorithm SHA256
```

压缩包的 SHA-256 为 `cd22840d6827ee8bfe86c0453c063a45c6f072ed94fbfa6eb1313ed59a86d7e9`。

2. 解压整个压缩包，双击 `bin\Wingpin.exe`（请将 `ecu-hub.exe` 与 `ecu-mcp.exe` 保留在同一目录）。
3. 连按两次 `Esc` 可全局急停。

## 验证范围

- 原生验收平台：Windows Server 2012 R2 Datacenter x64（`12/12` 项测试通过，`80/80` 样本非模型端到端动作到新画面 `< 50 ms`；普通 `PrintWindow` 后台 P50/P95 `11.56 / 14.31 ms`、WebRTC `21.37 / 28.19 ms`；低延迟 `PrintWindow-Legacy` 后台 `11.20 / 18.41 ms`、WebRTC `21.48 / 26.91 ms`）。
- Windows 10 / 11 尚未完成实机验收；WGC 与单应用音频隔离在旧版 Server 2012 R2 上不可用。
- 随包提供未含敏感信息的验证报告（`verification-r24/`）与第三方许可声明（`licenses/`、`dependencies/webrtc/licenses/`）。

## 许可

[Wingpin（WPin）](https://github.com/HaoyeShen/Wingpin) 采用 [MIT 许可证](../LICENSE)。
