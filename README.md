# Wingpin 1.3.23（构建 27）

适用于 Apple Silicon Mac 和 macOS 14 及以上版本。安装包内含 Swift 原生客户端、自研 C++20 后端和 WebRTC 实时视觉组件，无需另装 Python。

**[下载 Wingpin · 22.6 MB](https://raw.githubusercontent.com/HaoyeShen/Wingpin/refs/heads/codex/downloads/v1.3.23/Wingpin-1.3.23-macOS-arm64.dmg)**　[SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Wingpin/refs/heads/codex/downloads/v1.3.23/Wingpin-1.3.23-macOS-arm64.dmg.sha256)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.23)　[对应源码](https://github.com/HaoyeShen/Wingpin/tree/v1.3.23)　[使用指南](https://github.com/HaoyeShen/Wingpin/blob/v1.3.23/docs/guide.md)

本版修复了确认删除任务记录时的点击问题。新增控制台共享预览，改进多指针显示、浏览器操作与实时协作。

## 安装与升级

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
