# Wingpin

**Wingpin（WPin）** 是面向 Apple Silicon Mac 的桌面助手。输入任务、按住快捷键说话，或从 MCP 客户端发出指令。你选择共享的应用，Wingpin 观察当前画面、执行动作，再用新画面核对结果。

**[下载 Wingpin 1.3.21 · 构建 25（DMG，22.4 MB）](https://raw.githubusercontent.com/HaoyeShen/Wingpin/72289d665ce111118829286ba39818a8ed87a85d/v1.3.21/Wingpin-1.3.21-macOS-arm64.dmg)**　[SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Wingpin/72289d665ce111118829286ba39818a8ed87a85d/v1.3.21/Wingpin-1.3.21-macOS-arm64.dmg.sha256)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.21)

适用于 **Apple Silicon · macOS 14 及以上**。采用自研 C++20 后端、Swift 原生客户端和 WebRTC 实时视觉通道，运行时无需 Python。

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: light)" srcset="docs/images/glass-light.png">
    <img src="docs/images/glass-dark.png" width="540" alt="Wingpin 任务浮窗，按回车发送，按 Shift 加回车换行">
  </picture>
</p>

## 这一版有什么变化

- **操作和核对**　规划器可以直接定位、聚焦和填写原生控件。对明确要求在 Chrome 打开的单个网址，支持在核对焦点和地址后按一次回车，随后再检查页面。明确要求只填写时会拦截提交按键。
- **减少步骤间的等待**　实时视觉优先选取已配对的新帧。原生控件查询超时时可以回到视觉判断，隐私暂停时仍然扣留画面。
- **模型和语言**　界面支持跟随系统、简体中文和 English。为支持的服务保存密钥后可以加载和搜索可用模型，仍可手动填写。
- **控制台和指针**　回车发送任务，Shift 加回车换行。指针下方的水滴显示状态，任务结束时收起，未执行的移动会取消。
- **设置和导航**　彩色磨砂首页跟随系统切换深浅外观。按钮提供悬停和按压反馈，进入详情和返回列表的动画方向相反。开启「减弱动态效果」后只做短暂淡入淡出。

[安装](#安装) · [使用指南](docs/guide.md) · [单变量 A/B 实测](benchmarks/单变量AB优化实测.md) · [延迟实测与样本](benchmarks/实时反馈延迟.md) · [从源码构建](#从源码构建) · [测试与验证](docs/testing.md) · [通信协议](protocol/ex_c_use-protocol.v1.json)

<details>
<summary>查看展开的浮窗和接入设置</summary>

<p align="center">
  <img src="docs/images/glass-expanded.png" width="47%" alt="展开后的任务进度与操作模式，使用示例数据">
  <img src="docs/images/automatic.png" width="43%" alt="自动模式下的任务步骤与停止按钮">
</p>
<p align="center">
  <img src="docs/images/settings.png" width="760" alt="Wingpin 设置列表的浅色和深色外观">
</p>

</details>

## 安装

1. 升级前先停止任务并退出旧版。打开[安装镜像](https://raw.githubusercontent.com/HaoyeShen/Wingpin/72289d665ce111118829286ba39818a8ed87a85d/v1.3.21/Wingpin-1.3.21-macOS-arm64.dmg)，将 **Wingpin** 拖入 **Applications（应用程序）**，从「应用程序」启动。
2. 应用更名后沿用原有偏好、钥匙串服务标识和 MCP 工具名。请在「接入中心」检查已有客户端的启动路径，重新接入仍指向旧名称的客户端，然后重启对应的 MCP 会话。
3. 本版使用本机临时签名，未经 Apple 公证。请先核对来源和校验值。首次启动或升级时 macOS 可能要求重新授权屏幕录制和辅助功能。

<details>
<summary>在终端核对下载文件</summary>

将同一版本的 DMG 和 `.sha256` 文件放在同一目录，再在终端进入该目录。结果应为 `OK`。

```sh
shasum -a 256 -c Wingpin-1.3.21-macOS-arm64.dmg.sha256
```

镜像的 SHA-256 为 `21b0659058e71ea4575a15c8e85f5d7beb652df5e56e45dbb8e1795a1ae214c4`。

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
open "dist/Wingpin.app"
```

以上命令构建基础版。要启用正式包中的实时视觉通道，请在首次运行打包脚本前按照[启用 WebRTC](docs/testing.md#启用-webrtc)准备依赖并设置构建选项。

首次编译 ONNX Runtime 需要一些时间和磁盘空间。构建脚本会核对下载源码的 SHA-256 和本仓库的接口头文件。静态库可复用，日常开发不用重复构建。可以用 `JOBS=4` 降低并行编译数。

`build-native.sh` 会运行六组 C++ 测试、接入演练和 Swift 测试，编译 Swift Release 客户端，生成本机临时签名并演练安装。默认输出 `dist/Wingpin.app`，保留已有应用。再次构建时可以指定新目录，例如 `./app/scripts/build-native.sh "$PWD/dist/next"`。重新签名可能需要重新授权。

`ecu-hub` 负责模型规划、本机语音和控制，`ecu-mcp` 连接客户端，`ecu-connect` 管理接入。应用中没有 Python 解释器、脚本或旧服务回退路径。仓库中的 Python 文件仅供打包、测试和性能测量使用。离线听写模型可在「设置 → 语音」中按需下载。

## 开发与测试

```sh
python -m pip install --require-hashes --only-binary=:all: -r app/scripts/requirements-tests.txt
./app/scripts/test.sh -j 6
python -I -B app/scripts/test-native-session.py
python -I -B app/scripts/test-archive-mcp.py
python -I -B app/scripts/test-archive-native.py
python -I -B app/scripts/test-planner-integration.py
python -I -B app/scripts/test-planner-frames.py
python -I -B benchmarks/check.py
```

更多测试命令、临时安装演练和 DMG 打包方法见[测试与验证](docs/testing.md)。

| 目录 | 用途 |
| --- | --- |
| [app/Sources](app/Sources) | Swift 客户端、权限、窗口采集、指针、输入执行和原生接口 |
| [cpp](cpp) | C++20 本地服务、规划器、语音、MCP 网关与接入工具 |
| [app/scripts](app/scripts) | 原生构建、DMG 打包及隔离测试 |
| [protocol](protocol) | 客户端与本地服务之间的消息格式 |
| [benchmarks](benchmarks) | 合成测试的历史数据、测量方法及复算脚本 |

应用标识为 `local.ex-c-use`，当前构建号为 `25`。MCP 服务名为 `ex_c_use`，服务端版本为 `1.3.21-cpp20`，提供 14 个工具。工具注册后，应用仍需建立共享会话才能访问选定窗口。

## 许可

本项目按 [MIT 许可证](LICENSE) 开源。版权声明见许可文件。第三方组件沿用各自的许可证。

- Microsoft ONNX Runtime 1.23.2 的[许可](cpp/vendor/onnxruntime/LICENSE)与[第三方声明](cpp/vendor/onnxruntime/ThirdPartyNotices.txt)
- [toml++ 许可](cpp/vendor/tomlplusplus/LICENSE)
- [onnx-asr 0.13.0 声学预处理器许可](app/Resources/Speech/onnx-asr-LICENSE.txt)
- [WebRTC M159 版权声明与许可](docs/licenses/WebRTC-LICENSE.txt)
