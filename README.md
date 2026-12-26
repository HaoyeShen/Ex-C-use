# Wingpin

**Wingpin（WPin）** 是面向 **macOS（Apple Silicon，macOS 14 及以上）** 与 **Windows x64** 的原生桌面助手，不再仅面向 Apple Silicon Mac。输入任务、按住快捷键说话，或从 MCP 客户端发出指令。你选择共享的应用或显示器，Wingpin 观察当前画面、执行动作，再用新画面核对结果。

- **Windows x64（安装包 · `1.3.23.26` / R26）**：**[下载 Setup EXE（6.4 MB）](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r26/Wingpin-1.3.23.26-Setup-x64.exe)**　[SHA-256 校验文件](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r26/Wingpin-1.3.23.26-Setup-x64.exe.sha256)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.23-windows-r26)　[Windows 源码分支](https://github.com/HaoyeShen/Wingpin/tree/codex/windows-1.3.23)
- **macOS（Apple Silicon · 构建 27）**：**[下载 DMG（22.6 MB）](https://raw.githubusercontent.com/HaoyeShen/Wingpin/3543db9102a2942e17e60c34beecb3148816e8b1/v1.3.23/Wingpin-1.3.23-macOS-arm64.dmg)**　[SHA-256 校验文件](https://raw.githubusercontent.com/HaoyeShen/Wingpin/3543db9102a2942e17e60c34beecb3148816e8b1/v1.3.23/Wingpin-1.3.23-macOS-arm64.dmg.sha256)　[发行说明](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.23)

macOS 端采用 Swift 原生客户端、自研 C++20 后端与 WebRTC 实时视觉通道；Windows x64 端采用自研 `WPinGfx`、Win32/UIA 原生客户端、WebRTC 与同一套 C++20 后端。两端运行时均无需 Python。

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: light)" srcset="docs/images/glass-light.png">
    <img src="docs/images/glass-dark.png" width="540" alt="Wingpin 任务浮窗，按回车发送，按 Shift 加回车换行">
  </picture>
</p>

## 这一版有什么变化

- **清理任务记录**　可以删除单条记录、清理搜索结果或清空已结束的任务。修复确认框中「删除」按不下去的问题。确认前会显示范围，运行中和排队中的任务会保留。
- **控制台与预览**　从六张卡片查看共享范围、接入状态、系统权限、任务模型、任务记录和操作体验。常用项直接显示，其他选项收进高级设置。共享预览复用通过隐私检查的画面，暂停操控或撤销共享时隐藏。
- **操作与反馈**　改进 Chrome 单网址任务的回车校验、原生按钮点击后的画面核对和多指针显示。任务结束时立即清除指针和状态提示，暂停时保留 10 秒。
- **实时协作**　短暂网络阻塞时优先发送近期语音，降低图片发送频率。连续 8 秒无法完成写入时仍会停止共享。

<p align="center">
  <img src="docs/images/settings.png" width="980" alt="Wingpin 深浅色控制台和共享预览，使用合成画面">
</p>

[安装](#安装) · [使用指南](docs/guide.md) · [延迟对照与复测](benchmarks/latency.md) · [从源码构建](#从源码构建) · [测试与验证](docs/testing.md) · [通信协议](protocol/ex_c_use-protocol.v1.json) · [上一版更新](https://github.com/HaoyeShen/Wingpin/releases/tag/v1.3.22)

<details>
<summary>查看任务浮窗和清理确认框</summary>

<p align="center">
  <img src="docs/images/glass-expanded.png" width="380" alt="展开后的任务进度、模式与停止按钮，使用示例数据">
</p>
<p align="center">
  <img src="docs/images/history.png" width="980" alt="使用合成记录展示任务卡片和当前窗口内的删除确认，两条已结束任务可删除，其余任务保留">
</p>

</details>

## 安装

### macOS（Apple Silicon · macOS 14+）

1. 升级前先停止任务并退出旧版。打开[安装镜像](https://raw.githubusercontent.com/HaoyeShen/Wingpin/3543db9102a2942e17e60c34beecb3148816e8b1/v1.3.23/Wingpin-1.3.23-macOS-arm64.dmg)，将 **Wingpin** 拖入 **Applications（应用程序）**，从「应用程序」启动。
2. 应用更名后沿用原有偏好、钥匙串服务标识和 MCP 工具名。请在「接入中心」检查已有客户端的启动路径，重新接入仍指向旧名称的客户端，然后重启对应的 MCP 会话。
3. 本版使用本机临时签名，未经 Apple 公证。请先核对来源和校验值。首次启动或升级时 macOS 可能要求重新授权屏幕录制和辅助功能。

<details>
<summary>在终端核对下载文件（macOS）</summary>

将同一版本的 DMG 和 `.sha256` 文件放在同一目录，再在终端进入该目录。结果应为 `OK`。

```sh
shasum -a 256 -c Wingpin-1.3.23-macOS-arm64.dmg.sha256
```

镜像的 SHA-256 为 `efb3221e51961259c77e6904bda29e17fa7a3ff1b65bbd074f6fb805e0d780a5`。

</details>

### Windows x64（安装包 · `1.3.23.26` / R26）

1. 下载 [Wingpin-1.3.23.26-Setup-x64.exe](https://github.com/HaoyeShen/Wingpin/releases/download/v1.3.23-windows-r26/Wingpin-1.3.23.26-Setup-x64.exe) 与 `.sha256` 文件并核对校验值（`45515b74d5514999b368d163bd6fa566ef10ddbd1e7612cf506656383b7a07ba`）：

```powershell
Get-FileHash .\Wingpin-1.3.23.26-Setup-x64.exe -Algorithm SHA256
```

2. 双击运行原生安装向导（默认安装至 `%LOCALAPPDATA%\Programs\Wingpin`，无需管理员权限，自动保留原有配置与 API 密钥，支持在「应用与功能」中卸载）。安装包暂未经过代码签名，Windows SmartScreen 可能会提示，请先核对来源与校验值。连按两次 `Esc` 可全局急停。
3. 本版修复操作后新画面丢失暂停、全屏（F11 / 无边框视频 / 最大化）共享中断与首次启动偏慢问题，同时保留 R25 的 macOS 点击特效、屏幕渐变边框与平滑贝塞尔 `AzureTrail` 尾迹。当前原生验收平台为 Windows Server 2012 R2 Datacenter x64（`self-test` 55/55、`ui_live_audit` 37/37、`test_ecu_hub_mcp` 与 `shell_input_test` 全绿、无边框全屏 `12/12` 不断连、非模型延迟 `40/40 < 50 ms`）；Windows 10 / 11 待实机验收。更多说明与构建方式见 [`codex/windows-1.3.23`](https://github.com/HaoyeShen/Wingpin/tree/codex/windows-1.3.23)。

## 第一次使用

1. 从菜单栏打开控制台，先用「模拟」熟悉任务界面和停止按钮。
2. 在「接入中心」连接 MCP 客户端，或在「任务模型」选择模型。选择你愿意共享的窗口，按需授予屏幕录制、辅助功能和麦克风权限。
3. 在浮窗中输入任务。展开后可以选择模拟、自动、后台、前台或引导。**连按两次 Esc 可停止控制。**

自动模式从后台开始。只有用户允许前台输入、接管监听可用且服务确认支持时，模型才可以切换到前台。单窗口共享仍然受共享边界限制。网页焦点或密码框无法核实时，应用会暂停画面传输，详见[隐私暂停与恢复](docs/guide.md#网页隐私暂停与恢复)。

使用云模型时，任务文字、共享画面和启用的语音数据可能会发给所选服务。请核对数据接收方，优先只共享必要的窗口。避免在公开问题或提交里粘贴密钥、完整日志或真实任务截图。

## 从源码构建

Windows x64 源码与交叉编译说明位于 [`codex/windows-1.3.23`](https://github.com/HaoyeShen/Wingpin/tree/codex/windows-1.3.23/windows/README.md) 分支。下面为 macOS 构建步骤；基础构建默认不包含 WebRTC。要构建与下载版相同的实时视觉功能，请在完成 ONNX Runtime 构建后改用 [WebRTC 构建步骤](docs/testing.md#启用-webrtc)。液态玻璃需要 Swift 6.2 和 macOS 26 或更新的 SDK。

准备一台 Apple Silicon Mac，安装含 Swift 6 和 Clang 的 Xcode 或 Command Line Tools，以及 Python 3.13。首次构建需要联网下载依赖。可在 GitHub Desktop 中克隆本仓库，再从仓库根目录执行下面的命令。

```sh
python3.13 -m venv .venv
source .venv/bin/activate
python -m pip install -r app/scripts/requirements-build.txt
./cpp/vendor/onnxruntime/build-static.sh
./app/scripts/build-native.sh
open "dist/Wingpin.app"
```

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
| [benchmarks](benchmarks) | 隔离测试窗口、数值样本、测量方法和复算脚本 |

应用标识为 `local.ex-c-use`，当前构建号为 `27`。MCP 服务名为 `ex_c_use`，服务端版本为 `1.3.23-cpp20`，提供 14 个工具。工具注册后，应用仍需建立共享会话才能访问选定窗口。

## 许可

本项目按 [MIT 许可证](LICENSE) 开源。版权声明见许可文件。第三方组件沿用各自的许可证。

- Microsoft ONNX Runtime 1.23.2 的[许可](cpp/vendor/onnxruntime/LICENSE)与[第三方声明](cpp/vendor/onnxruntime/ThirdPartyNotices.txt)
- [toml++ 许可](cpp/vendor/tomlplusplus/LICENSE)
- [onnx-asr 0.13.0 声学预处理器许可](app/Resources/Speech/onnx-asr-LICENSE.txt)
- [WebRTC M159 版权声明与许可](docs/licenses/WebRTC-LICENSE.txt)
