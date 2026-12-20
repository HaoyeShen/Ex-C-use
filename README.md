# Ex C-use 1.3.18

适用于 Apple Silicon Mac，最低系统版本为 macOS 14。构建号 21，内含原生 C++20 服务和 Python 兼容运行时。

**[下载安装包](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/refs/heads/codex/downloads/v1.3.18/Ex-C-use-1.3.18-macOS-arm64.dmg)** · [SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/refs/heads/codex/downloads/v1.3.18/Ex-C-use-1.3.18-macOS-arm64.dmg.sha256) · [对应源码](https://github.com/HaoyeShen/Ex-C-use/tree/5d16488cd7e9df9bcdf2c2fe1fc793a00883adec) · [使用指南](https://github.com/HaoyeShen/Ex-C-use/blob/main/docs/guide.md)

下载 DMG 和校验文件到同一目录，在该目录运行下方命令，校验成功后打开镜像，将 Ex C-use 拖入 Applications 文件夹。更新前请先结束运行中的任务并退出旧版本。

```sh
shasum -a 256 -c Ex-C-use-1.3.18-macOS-arm64.dmg.sha256
```

SHA-256 为 `7a1e72fc2c698e0d6800124b6f72e986a0e33fcb582301e6d5be04b7cd1b9058`。

本版本使用本机临时签名，未经过 Apple 公证。macOS 可能会阻止首次启动。请先核对下载来源和文件校验值，按系统提示操作。启用控制前请选择共享范围，按需授予权限。连按两次 Esc 可停止控制。

本分支仅存放分发文件。项目维护、测试与贡献请参阅 [Ex C-use 主仓库](https://github.com/HaoyeShen/Ex-C-use)。保留 [Freefall](https://github.com/walidboulanouar/freefall) 的原始 [MIT 许可](LICENSE)。
