# Ex C-use

Ex C-use（ECU）是一款面向 Apple Silicon Mac 的桌面助手。你可以输入任务、按住快捷键说话，或通过 MCP 客户端控制选定的窗口。在「自动」模式下，模型会逐步选择后台操作或前台输入。

**[下载 1.3.18 安装包（DMG，74.4 MiB）](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/6654b9de547268a8ef2e5bb10301121eb264b8fa/v1.3.18/Ex-C-use-1.3.18-macOS-arm64.dmg)** · [SHA-256](https://raw.githubusercontent.com/HaoyeShen/Ex-C-use/6654b9de547268a8ef2e5bb10301121eb264b8fa/v1.3.18/Ex-C-use-1.3.18-macOS-arm64.dmg.sha256) · [安装包说明](https://github.com/HaoyeShen/Ex-C-use/blob/6654b9de547268a8ef2e5bb10301121eb264b8fa/README.md)

适用于 **Apple Silicon · macOS 14 及以上**。使用 SwiftUI、AppKit 和 C++20 开发，按 [MIT](LICENSE) 许可开源。

[安装](#安装) · [从源码构建](#从源码构建) · [使用指南](docs/guide.md) · [测试与验证](docs/testing.md) · [通信协议](protocol/ex_c_use-protocol.v1.json)

<p align="center">
  <img src="docs/images/automatic.png" width="43%" alt="深色控制台展开后的自动模式与示例任务进度">
  &nbsp;
  <img src="docs/images/settings.png" width="43%" alt="浅色接入与设置窗口">
</p>

## 安装

打开 DMG，将左侧的 **Ex C-use** 拖到右侧的 **Applications（应用程序）** 文件夹，然后从「应用程序」启动。更新前请先结束任务并退出旧版本。下载版包含 C++20 服务和 Python 兼容运行时，无需另装开发工具。

此版本为本机临时签名，未经 Apple 公证。macOS 可能会阻止首次启动。请先核对来源和校验值，再按系统提示操作。

<details>
<summary>在终端核对下载文件</summary>

进入存放 DMG 的目录，运行下面的命令。结果应为 `OK`。

```sh
echo "7a1e72fc2c698e0d6800124b6f72e986a0e33fcb582301e6d5be04b7cd1b9058  Ex-C-use-1.3.18-macOS-arm64.dmg" | shasum -a 256 -c -
```

</details>

## 第一次使用

1. 从菜单栏打开控制台，先用「模拟」熟悉任务界面和停止按钮。
2. 在「接入中心」连接 MCP 客户端，或在「任务模型」选择模型。选择你愿意共享的窗口，按需授予屏幕录制、辅助功能和麦克风权限。
3. 在浮窗中输入任务。展开后可以选择模拟、自动、后台、前台或引导。**连按两次 Esc 可停止控制。**

自动模式从后台开始。只有用户允许前台输入、接管监听可用且服务确认支持时，模型才可以切换到前台。单窗口共享仍然受共享边界限制。网页焦点或密码框无法核实时，应用会暂停画面传输，详见[隐私暂停与恢复](docs/guide.md#网页隐私暂停与恢复)。

使用云模型时，任务文字、共享画面和启用的语音数据可能会发给所选服务。请核对数据接收方，优先只共享必要的窗口。避免在公开问题或提交里粘贴密钥、完整日志或真实任务截图。

## 从源码构建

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

`build-native.sh` 会运行六组 C++ 测试，编译 Swift Release 客户端，生成本机临时签名并演练安装。默认输出 `dist/Ex C-use.app`，保留已有应用。再次构建时可以指定新目录，例如 `./app/scripts/build-native.sh "$PWD/dist/next"`。重新签名可能需要重新授权。

原生版中的 `ecu-hub`、`ecu-mcp` 和 `ecu-connect` 可独立运行。Python 用于构建、可选集成测试和兼容入口。原生版不随包分发 Python、API 密钥或语音识别权重。需要离线听写时，可在「设置 → 语音」选择下载模型。

## 开发与测试

```sh
./app/scripts/test.sh -j 6
python -m pip install --require-hashes --only-binary=:all: -r app/scripts/requirements-tests.txt
python -I -B app/scripts/test-native-session.py --hub "$PWD/cpp/build/ecu-hub"
```

更多测试命令、临时安装演练和兼容版打包方法见[测试与验证](docs/testing.md)。

| 目录 | 用途 |
| --- | --- |
| [app/Sources](app/Sources) | Swift 客户端、权限、窗口采集、指针和输入执行，含 ECUNative |
| [cpp](cpp) | C++20 本地服务、规划器、语音、MCP 网关与接入工具 |
| [src/ex_c_use](src/ex_c_use) | Python 兼容实现及测试辅助模块 |
| [protocol](protocol) | 客户端与本地服务之间的消息格式 |
| [benchmarks](benchmarks) | 合成测试的历史数据、测量方法及复算脚本 |

应用标识为 `local.ex-c-use`，构建号为 `21`。MCP 服务名为 `ex_c_use`，服务端版本为 `1.3.18-cpp20`，提供 14 个工具。工具注册后，应用仍需建立共享会话才能访问选定窗口。

## 项目来源与许可

Ex C-use 基于 [Freefall v0.3.0](https://github.com/walidboulanouar/freefall/tree/8fc22dd0255aebf05d1aa777dd2920ebdcdd472a) 开发，在独立仓库维护。另有一份 [Freefall Fork](https://github.com/HaoyeShen/freefall) 保留上游提交历史。

本项目按 [MIT 许可证](LICENSE) 开源，保留 Freefall contributors 的原始版权声明。第三方组件沿用各自的许可证。

- Microsoft ONNX Runtime 1.23.2 的[许可](cpp/vendor/onnxruntime/LICENSE)与[第三方声明](cpp/vendor/onnxruntime/ThirdPartyNotices.txt)
- [toml++ 许可](cpp/vendor/tomlplusplus/LICENSE)
- [onnx-asr 0.13.0 声学预处理器许可](app/Resources/Speech/onnx-asr-LICENSE.txt)
