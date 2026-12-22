# Ex C-use 1.3.19（构建 23）

适用于 Apple Silicon Mac，最低系统版本为 macOS 14。内含原生 C++20 服务和 WebRTC 实时视觉控制，运行时无需安装 Python。

**[下载 DMG](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/refs/heads/codex/downloads/v1.3.19/Ex-C-use-1.3.19-macOS-arm64.dmg)** · [SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/refs/heads/codex/downloads/v1.3.19/Ex-C-use-1.3.19-macOS-arm64.dmg.sha256) · [对应应用源码](https://github.com/HaoyeShen/Ex-C-use/tree/b05af7526e4d65e3bf216ae2d14535dad3a7c00b) · [使用指南](https://github.com/HaoyeShen/Ex-C-use/blob/main/docs/guide.md)

## 本次更新

- 浮窗在 macOS 26 及以上使用系统液态玻璃。展开后加深阅读背景，启用降低透明度时使用实色。
- 连续操作优先核对上一步返回的新画面。异步跳转可等画面变化再返回，内置任务可按轮次或结束状态唤醒。
- 保留单窗口共享、密码框保护、危险操作确认和双击 Esc 急停。过期动作会被拒绝，不完整的流式指令残片不会投递。

## 安装与校验

将镜像和校验文件下载到同一目录，进入该目录后运行以下命令。

```sh
shasum -a 256 -c Ex-C-use-1.3.19-macOS-arm64.dmg.sha256
```

预期 SHA-256 为 `21e6029444fc1b646430113047ff321c863040a5f561ac69eea94a47357f7369`。

确认校验成功后，退出旧版 Ex C-use，打开镜像，将应用拖入 Applications 文件夹，再从「应用程序」启动。此版使用本机临时签名，未经 Apple 公证。首次启动或更新后，macOS 可能要求重新授予屏幕录制和辅助功能权限。外部 MCP 客户端重新连接后会读取新版工具说明。

本分支存放当前安装包。[主仓库](https://github.com/HaoyeShen/Ex-C-use) 保留源码与版本历史，遵循 [MIT 许可](LICENSE)，保留 [Freefall](https://github.com/walidboulanouar/freefall) 原始版权声明。

实时视觉使用 WebRTC M159，随附 [WebRTC 版权声明与许可](v1.3.19/WebRTC-LICENSE.txt)。
