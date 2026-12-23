# Ex C-use

Ex C-use（ECU）是一款面向 Apple Silicon Mac 的桌面助手。你可以输入任务、按住快捷键说话，或通过 MCP 客户端控制选定的窗口。在「自动」模式下，模型会逐步选择后台操作或前台输入。

**[下载 Ex C-use 1.3.20 · 构建 24（DMG，20.8 MB）](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/346669e2e7a4a2e2261c1c700e7f9d03b2af7def/v1.3.20/Ex-C-use-1.3.20-macOS-arm64.dmg)**　[SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/346669e2e7a4a2e2261c1c700e7f9d03b2af7def/v1.3.20/Ex-C-use-1.3.20-macOS-arm64.dmg.sha256)

适用于 **Apple Silicon · macOS 14 及以上**。内置 C++20 服务和 WebRTC 实时视觉控制。按 [MIT](LICENSE) 许可开源。

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: light)" srcset="docs/images/glass-light.png">
    <img src="docs/images/glass-dark.png" width="540" alt="Ex C-use 液态玻璃浮窗，含任务输入框、语音和发送按钮">
  </picture>
</p>

构建 24 进一步升级了低延迟视觉与反馈管线（SCK 硬件下采样、WebRTC 60 fps、`420f` + `VTPixelTransferSession` 硬件缩放、同进程 `IOSurface` 零拷贝、极速 JPEG 编码、可选 `roi` 局部裁剪与 `ax_diff` 免图通道、`after_ms` 早停及三层白名单遥测）。在 macOS 26 及以上继续使用系统液态玻璃。单窗口共享、密码框保护、风险确认和人工接管仍然生效。

[安装](#安装) · [使用指南](docs/guide.md) · [单变量 A/B 实测](benchmarks/单变量AB优化实测.md) · [延迟实测与样本](benchmarks/实时反馈延迟.md) · [从源码构建](#从源码构建) · [测试与验证](docs/testing.md) · [通信协议](protocol/ex_c_use-protocol.v1.json)

<details>
<summary>查看展开的浮窗和接入设置</summary>

<p align="center">
  <img src="docs/images/glass-expanded.png" width="49%" alt="展开后的任务进度与操作模式，使用示例数据">
  <img src="docs/images/settings.png" width="38%" alt="接入与设置窗口">
</p>

</details>

## 安装

打开[安装镜像](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/346669e2e7a4a2e2261c1c700e7f9d03b2af7def/v1.3.20/Ex-C-use-1.3.20-macOS-arm64.dmg)，将左侧的 **Ex C-use** 拖到右侧的 **Applications（应用程序）** 文件夹，然后从「应用程序」启动。更新前请先结束任务并退出旧版本。从 1.3.19 起，应用只运行内置 C++20 服务，无需安装 Python。升级后 macOS 可能要求重新授予屏幕录制和辅助功能权限。已连接的外部 Agent 请重新连接 MCP，以载入新版工具说明。

此版本为本机临时签名，未经 Apple 公证。macOS 可能会阻止首次启动。请先核对来源和校验值，再按系统提示操作。

<details>
<summary>在终端核对下载文件</summary>

将同一版本的 DMG 和 `.sha256` 文件放在同一目录，再在终端进入该目录。结果应为 `OK`。

```sh
shasum -a 256 -c Ex-C-use-1.3.20-macOS-arm64.dmg.sha256
```

镜像的 SHA-256 为 `11e95ca0fa91516938f2a1fbf4fc935ace9e2b4e6ad77f91b5d1dce1e934abf2`。

</details>

## 第一次使用

1. 从菜单栏打开控制台，先用「模拟」熟悉任务界面和停止按钮。
2. 在「接入中心」连接 MCP 客户端，或在「任务模型」选择模型。选择你愿意共享的窗口，按需授予屏幕录制、辅助功能和麦克风权限。
3. 在浮窗中输入任务。展开后可以选择模拟、自动、后台、前台或引导。**连按两次 Esc 可停止控制。**

自动模式从后台开始。只有用户允许前台输入、接管监听可用且服务确认支持时，模型才可以切换到前台。单窗口共享仍然受共享边界限制。网页焦点或密码框无法核实时，应用会暂停画面传输，详见[隐私暂停与恢复](docs/guide.md#网页隐私暂停与恢复)。

使用云模型时，任务文字、共享画面和启用的语音数据可能会发给所选服务。请核对数据接收方，优先只共享必要的窗口。避免在公开问题或提交里粘贴密钥、完整日志或真实任务截图。

## 从源码构建

下面的基础构建默认不包含 WebRTC。要构建与下载版相同的实时视觉功能，请在完成 ONNX Runtime 构建后改用 [WebRTC 构建步骤](docs/testing.md#启用-webrtc)。液态玻璃需要 Swift 6.2 和 macOS 26 或更新的 SDK。

准备一台 Apple Silicon Mac，安装含 Swift 6 和 Clang 的 Xcode 或 Command Line Tools，以及 Python 3.13。首次构建需要联网下载依赖。可在 GitHub Desktop 中克隆本仓库，再从仓库根目录执行下面的命令。

```sh
python3.13 -m venv .venv
source .venv/bin/activate
python -m pip install -r app/scripts/requirements-build.txt
./cpp/vendor/onnxruntime/build-static.sh
./app/scripts/build-native.sh
open "dist/Ex C-use.app"
```

首次编译 ONNX Runtime 需要一些时间和磁盘空间。构建脚本会核对下载源码的 SHA-256 和本仓库的接口头文件。静态库可复用，日常开发不用重复构建。可以用 `JOBS=4` 降低并行编译数。

`build-native.sh` 会运行六组 C++ 测试、接入演练和 Swift 测试，编译 Swift Release 客户端，生成本机临时签名并演练安装。默认输出 `dist/Ex C-use.app`，保留已有应用。再次构建时可以指定新目录，例如 `./app/scripts/build-native.sh "$PWD/dist/next"`。重新签名可能需要重新授权。

`ecu-hub` 负责模型规划、本机语音和控制，`ecu-mcp` 连接客户端，`ecu-connect` 管理接入。应用中没有 Python 解释器、脚本或旧服务回退路径。仓库中的 Python 文件仅供打包、测试和性能测量使用。离线听写模型可在「设置 → 语音」中按需下载。

## 开发与测试

```sh
python -m pip install --require-hashes --only-binary=:all: -r app/scripts/requirements-tests.txt
./app/scripts/test.sh -j 6
python -I -B app/scripts/test-native-session.py
python -I -B app/scripts/test-archive-mcp.py
python -I -B app/scripts/test-archive-native.py
```

更多测试命令、临时安装演练和 DMG 打包方法见[测试与验证](docs/testing.md)。

| 目录 | 用途 |
| --- | --- |
| [app/Sources](app/Sources) | Swift 客户端、权限、窗口采集、指针和输入执行，含 ECUNative |
| [cpp](cpp) | C++20 本地服务、规划器、语音、MCP 网关与接入工具 |
| [app/scripts](app/scripts) | 原生构建、DMG 打包及隔离测试 |
| [protocol](protocol) | 客户端与本地服务之间的消息格式 |
| [benchmarks](benchmarks) | 合成测试的历史数据、测量方法及复算脚本 |

应用标识为 `local.ex-c-use`，当前构建号为 `23`。MCP 服务名为 `ex_c_use`，服务端版本为 `1.3.19-cpp20`，提供 14 个工具。工具注册后，应用仍需建立共享会话才能访问选定窗口。

## 项目来源与许可

Ex C-use 基于 [Freefall v0.3.0](https://github.com/walidboulanouar/freefall/tree/8fc22dd0255aebf05d1aa777dd2920ebdcdd472a) 开发，在独立仓库维护。另有一份 [Freefall Fork](https://github.com/HaoyeShen/freefall) 保留上游提交历史。

本项目按 [MIT 许可证](LICENSE) 开源，保留 Freefall contributors 的原始版权声明。第三方组件沿用各自的许可证。

- Microsoft ONNX Runtime 1.23.2 的[许可](cpp/vendor/onnxruntime/LICENSE)与[第三方声明](cpp/vendor/onnxruntime/ThirdPartyNotices.txt)
- [toml++ 许可](cpp/vendor/tomlplusplus/LICENSE)
- [onnx-asr 0.13.0 声学预处理器许可](app/Resources/Speech/onnx-asr-LICENSE.txt)
- [WebRTC M159 版权声明与许可](docs/licenses/WebRTC-LICENSE.txt)
