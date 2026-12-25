# ECU 1.3.19 Windows 第 0 阶段验证记录

2026-12-21 · 基线 `4bfc6fd85a711eab780cff37c4482282116dddcc`

**停在 Windows 原生实测之前。** 构建机为 Apple Silicon Mac。交叉构建和静态检查均在 Mac 上完成，未运行 Windows 可执行文件，没有 Windows 性能数据。下一步为 [README 中的基础包隔离验收](README.md#到-windows-后先跑基础包)。

## 已核对的结果

| 项目 | 结果 | 适用范围 |
| --- | --- | --- |
| Release 基础版 | 编译、链接通过，9 个 PE32+ x64 程序 | C++20 Hub、MCP 和 7 个测试程序 |
| Release 可选语音版 | 编译、链接通过，9 个 PE32+ x64 程序 | 另含 ONNX Runtime 1.23.2 两个 DLL 和三个预处理器 |
| 两组静态检查 | 通过 | x64、控制台类型、ASLR、NX、导入表、测试断言标识、MCP 版本与 14 个工具标识，语音资源按固定 SHA-256 检查 |
| 检查器反例 | 两个版本均通过 | 缺失程序、截断、错误架构、断言标识缺失、非 Windows 误运行，以及可选版 DLL 损坏均被拒绝 |
| macOS 隔离回归 | 6 组 C++ 全部通过 | `cpp/build.sh` 在隔离副本运行。复用同版本 macOS 静态库和项目资源，不改动已安装应用 |
| macOS 客户端配置演练 | 7 种通过 | 使用临时目录测试重复运行、迁移、断开、冲突和回滚 |
| macOS 跨进程协议回归 | 最终连续 5 次通过 | 本机原生 Hub + MCP 与合成客户端交互，模拟执行回执和两张 8×8 JPEG |
| Windows 原生测试 | **待运行，0 项已执行** | 7 组 C++、1 组跨进程测试。两种构建均待验证 |

原生 Windows 的验收标志为对应报告中的 `windows_native_passed=true` 和 8 条通过记录。静态报告会写入 `windows_native_passed=false` 和空的 `tests`，这表示尚未执行。测试耗时只反映各项自测运行时间，不能作为模型响应或桌面闭环基准。

## 复测内容

| 程序或脚本 | 主要核验点 |
| --- | --- |
| `test_ecu_fast` | 字节转换、WIC 合成 JPEG、裁剪和区域变化 |
| `test_ecu_json` | JSON 解析与序列化 |
| `test_ecu_commands` | 动作命令解析和参数 |
| `test_ecu_hub_mcp` | 回环 WebSocket、Windows 命名管道、HMAC、14 个工具、安全确认、持帧、控件表、时钟、急停 |
| `test_ecu_planner` | 本地模拟 SSE 服务、GPT-5/6 参数与 HTTP 400 重试、提供方格式、指针服务地址校验 |
| `test_ecu_speech` | 合成 PCM、重采样、静音、上限、停用词与本地音频地址限制 |
| `test_windows_boundary` | 当前用户目录和管道权限、链接拒绝、原子替换、CNG、紧急取消、危险按键确认、内存配置补丁 |
| `tests/phase0_session.py` | 真实子进程与模拟客户端的签名握手、观察、回执、新帧核对、撤权及急停 |

跨进程测试用一张序号较大但采集时刻早于回执指定时点的图，验证它不能被当作动作后结果。随后提供不同像素的新帧，检查返回的序号、字节和 `fresh_frame`。还测试错误身份、重复随机数、取消确认、持帧恢复、窗口移动后的旧帧和失效代次，以及未返回的 `ax.query` 能否被急停打断。Windows 分支额外检查整屏会话拒绝、旧代次重新开启、移动后才批准的动作、停止后旧帧失效和接管撤权。Mac 的 5 次通过仅覆盖共同路径。

## 构建输入

- Apple Silicon，CMake 4.5.1，Ninja 1.13.2，Clang 23.1.8，目标 `x86_64-w64-windows-gnu`。交叉编译采用 C++20、Release、`-Wall -Wextra -Werror`、静态链接 C++ 运行库。测试目标额外取消 `NDEBUG` 并强制包含断言保护头。
- [LLVM-MinGW macOS 通用 UCRT 工具链](https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-macos-universal.tar.xz) 的 SHA-256 为 `b4351e7d29b9b0a706802a29e9006b0c617e06608d8d781d521d463c783bf46c`。
- [ONNX Runtime 1.23.2 Windows x64 SDK](https://github.com/microsoft/onnxruntime/releases/download/v1.23.2/onnxruntime-win-x64-1.23.2.zip) 的 SHA-256 为 `0b38df9af21834e41e73d602d90db5cb06dbd1ca618948b8f1d66d607ac9f3cd`。其导入表包含 `MSVCP140.dll`、`MSVCP140_1.dll`、`VCRUNTIME140.dll` 和 `VCRUNTIME140_1.dll`，请在 Windows 验收前核对。
- 构建机未发现 MSVC、原生 Windows SDK、可用的本机 Windows 虚拟机或适用的 Windows WebRTC 预编译库。已发现 Ollama，未启动。隔离测试未使用模型密钥或真实客户端配置。

## 仍需验证的边界

1. Windows 的进程、文件 ACL、管道并发和取消、Winsock、WIC、WinHTTP、Live、凭据管理器、MSVC 构建均未经原生验证。现有接入只包含配置格式的内存补丁，尚未交付 Windows 自动注册器。没有向外部模型发起请求，也未执行 ONNX 识别推理。
2. 第 1 阶段需在隔离窗口中实现 WGC、Per-Monitor V2、UIA 密码框遮罩和无法检测时扣帧、用户接管、双击 Esc、穿透覆盖层、后台 UIA 与前台输入。必须遵守 [SendInput 的 UIPI 限制](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput)，不支持后台操作的控件需明确拒绝。三步 Fixture 必须由动作后画面核对 `DONE 3/3`。
3. 第 2 阶段仍需 H.264、Media Foundation 硬件编码、30 fps WebRTC、DataChannel、32 位水印、`stale_target` 和真实模型多步基准。现有 `video.control.*` 仅为 Hub 控制消息测试。后续 CSV 需区分动作回执与图像核对，分别输出 `submit_to_first_visible_ms`、`adjacent_action_gap_ms`、`frame_to_model_ms`、`action_to_receipt_ms`、`action_to_post_frame_ms` 和 `task_total_ms` 的 N、P50、P95。
