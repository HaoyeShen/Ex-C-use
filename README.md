# Ex C-use 1.3.20（构建 24）

适用于 Apple Silicon Mac，最低系统版本为 macOS 14。内含原生 C++20 服务和 WebRTC 实时视觉控制，运行时无需安装 Python。

**[下载 DMG](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/refs/heads/codex/downloads/v1.3.20/Ex-C-use-1.3.20-macOS-arm64.dmg)** · [SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/refs/heads/codex/downloads/v1.3.20/Ex-C-use-1.3.20-macOS-arm64.dmg.sha256) · [对应应用源码](https://github.com/HaoyeShen/Ex-C-use/tree/04b29923760eaf4fb54d02a47d7cd7596664cba1) · [使用指南](https://github.com/HaoyeShen/Ex-C-use/blob/main/docs/guide.md)

## 本次更新

- **低延迟视觉管线**：ScreenCaptureKit 源头硬件下采样、WebRTC 60 fps、`420f` + `VTPixelTransferSession` 硬件缩放与单窗口隐私遮罩、同进程 `IOSurface` 零拷贝通道、`CIContext.jpegRepresentation` 极速 JPEG 编码。
- **Agent 反馈优化**：新增可选 `roi` 局部裁剪回图、`feedback="ax_diff"` 免图通道（强制脱敏密码框并设数组上限）、`after_ms` 早停及三层白名单 WebRTC 硬件统计。
- **稳定性与安全加固**：统一反馈帧节拍、避免预测未落盘帧号、修复退化 ROI 与 `wait_for_change` 早退边界；保留单窗口共享、密码框保护、危险操作确认和双击 Esc 急停。

## 安装与校验

将镜像和校验文件下载到同一目录，进入该目录后运行以下命令。

```sh
shasum -a 256 -c Ex-C-use-1.3.20-macOS-arm64.dmg.sha256
```

预期 SHA-256 为 `11e95ca0fa91516938f2a1fbf4fc935ace9e2b4e6ad77f91b5d1dce1e934abf2`。

确认校验成功后，退出旧版 Ex C-use，打开镜像，将应用拖入 Applications 文件夹，再从「应用程序」启动。此版使用本机临时签名，未经 Apple 公证。首次启动或更新后，macOS 可能要求重新授予屏幕录制和辅助功能权限。外部 MCP 客户端重新连接后会读取新版工具说明。

本分支存放当前安装包。[主仓库](https://github.com/HaoyeShen/Ex-C-use) 保留源码与版本历史，遵循 [MIT 许可](LICENSE)，保留 [Freefall](https://github.com/walidboulanouar/freefall) 原始版权声明。

实时视觉使用 WebRTC M159，随附 [WebRTC 版权声明与许可](v1.3.20/WebRTC-LICENSE.txt)。
