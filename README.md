# Wingpin 1.3.23（macOS & Windows x64）

Wingpin（WPin）现已支持 **Apple Silicon Mac（macOS 14 及以上）** 与 **Windows x64（安装版 `1.3.23.26` / R26）**，不再仅面向 Apple Silicon Mac。两端均基于自研 C++20 后端与原生客户端，运行时无需另装 Python。

## macOS（Apple Silicon · 构建 27）

**[下载 Wingpin · 22.6 MB](https://raw.githubusercontent.com/HaoyeShen/Wingpin/refs/heads/codex/downloads/v1.3.23/Wingpin-1.3.23-macOS-arm64.dmg)**　[SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Wingpin/refs/heads/codex/downloads/v1.3.23/Wingpin-1.3.23-macOS-arm64.dmg.sha256)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.23)　[对应源码](https://github.com/HaoyeShen/Wingpin/tree/v1.3.23)　[使用指南](https://github.com/HaoyeShen/Wingpin/blob/v1.3.23/docs/guide.md)

本版修复了确认删除任务记录时的点击问题。新增控制台共享预览，改进多指针显示、浏览器操作与实时协作。

## Windows x64（安装包 · `1.3.23.26` / 修订 R26）

原生 Win32 C++20 自解压安装程序（不再发布便携压缩包），默认安装至 `%LOCALAPPDATA%\Programs\Wingpin`（无需管理员权限），自动创建桌面与开始菜单快捷方式并注册「应用与功能」卸载项，升级时保留原有偏好与已保存的 API 密钥。内含自研 `WPinGfx`、隐私遮罩、Win32/UIA 客户端、WebRTC 实时视觉通道与 C++20 后端，无需另装 Python。

**[下载 Wingpin 1.3.23.26 Windows x64 安装包 · 6.4 MB](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r26/Wingpin-1.3.23.26-Setup-x64.exe)**　[SHA-256 校验文件](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r26/Wingpin-1.3.23.26-Setup-x64.exe.sha256)　[Windows 说明与验收范围](v1.3.23-windows/)　[对应源码分支](https://github.com/HaoyeShen/Wingpin/tree/codex/windows-1.3.23)

SHA-256：`45515b74d5514999b368d163bd6fa566ef10ddbd1e7612cf506656383b7a07ba`。已完成 Windows Server 2012 R2 Datacenter x64 原生验收（`self-test` 55/55、`ui_live_audit` 37/37、`test_ecu_hub_mcp` 与 `shell_input_test` 全绿、无边框全屏 `12/12` 不断连、非模型延迟 `40/40 < 50 ms`）；Windows 10 / 11 待实机验收。

## 安装与升级（macOS）

1. 下载镜像和同名的 `.sha256` 文件，在所在目录执行下面的命令。校验结果应为 `OK`。
2. 停止当前任务并退出旧版，打开镜像，将 Wingpin 拖入「应用程序」后启动。
3. 应用沿用原有偏好、钥匙串服务标识和 MCP 工具名。旧客户端若仍使用旧版路径，请在「接入中心」重新接入并重启会话。

```sh
shasum -a 256 -c Wingpin-1.3.23-macOS-arm64.dmg.sha256
```

镜像的 SHA-256 为 `efb3221e51961259c77e6904bda29e17fa7a3ff1b65bbd074f6fb805e0d780a5`。

本版使用本机临时签名，未经 Apple 公证。首次启动或升级后，macOS 可能要求重新授权屏幕录制和辅助功能。

## 源码和许可

[Wingpin（WPin）](https://github.com/HaoyeShen/Wingpin) 采用 [MIT 许可证](LICENSE)。[WebRTC 许可](v1.3.23/WebRTC-LICENSE.txt) 随包提供。其他第三方组件与版权声明见[源码许可清单](https://github.com/HaoyeShen/Wingpin/blob/v1.3.23/README.md#许可)。

[1.3.22（构建 26）](v1.3.22/) · [1.3.21（构建 25）](v1.3.21/) · [1.3.20（构建 24）](v1.3.20/)
