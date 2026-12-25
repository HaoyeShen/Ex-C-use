# Ex C-use 1.3.19 Windows x64 服务端复测包

当前进度为第 0 阶段的 Mac 交叉编译。已生成 `ecu-hub.exe`、`ecu-mcp.exe` 和 7 个测试程序。**Windows 10/11 原生测试仍待执行**，目前没有可操作桌面的 Windows 客户端。请在隔离测试环境中使用。

基线为 [HaoyeShen/Ex-C-use 的 4bfc6fd](https://github.com/HaoyeShen/Ex-C-use/tree/4bfc6fd85a711eab780cff37c4482282116dddcc)，本地分支 `codex/windows-1.3.19`。已有结果、未验证项和下一阶段条件见同目录的 [验证记录](VERIFICATION.md)。

## 到 Windows 后先跑基础包

1. 在普通用户权限的 Windows 10/11 x64 隔离环境中使用 64 位 Python 3.10 或更高版本。测试脚本只用标准库，Hub 和 MCP 本身无需 Python。预编译基础包无需安装编译器、模型、Ollama 或 WebRTC。
2. 核对交付目录的 `SHA256SUMS.txt`，将 `ECU-1.3.19-windows-x64-phase0.zip` 完整解压到本机可写目录。临时目录需要支持 NTFS 访问控制与硬链接。两个版本请分开解压，保留 `bin`、`tests` 和 `SHA256SUMS` 的相对位置。程序未经 Windows 代码签名，若组织策略阻止运行，请保留拦截记录，不要关闭安全防护。
3. 运行解压目录里的 `Run-Phase0.cmd`。也可以打开该目录的 PowerShell，按下方命令逐项核对。最后一条会执行验收，报告文件必须使用新名称。

```powershell
py -3 -I -B -X utf8 phase0.py --inventory
py -3 -I -B -X utf8 phase0.py --inspect-only
py -3 -I -B -X utf8 phase0.py --report phase0.json
```

`Run-Phase0.cmd` 使用 `py.exe -3`，找不到启动器时改用 `python.exe`。运行后查看同目录的 `phase0-report-*.json`。自动调用可加 `--no-pause`。验收按顺序执行五组必测 C++、语音、Windows 边界和一次 Python 跨进程测试，每项上限 90 秒。返回码为 0、`windows_native_passed` 为 `true` 且 `tests` 的 8 项均通过，才算这个版本通过 Windows 第 0 阶段验收。`--inventory` 与 `--inspect-only` 都不会置位。任一失败即停止，记录失败项和退出码，报告不包含密钥、画面、输入内容或子进程原始输出。

可选语音包 `ECU-1.3.19-windows-x64-phase0-onnx.zip` 采用 ONNX Runtime 1.23.2 CPU 版，另需 x64 Visual C++ 运行库。包含 `onnxruntime.dll`、`onnxruntime_providers_shared.dll` 和三个音频预处理器，不含识别模型权重。先独立跑完基础包，再在另一目录运行此包。通过这些测试也不能证明语音模型已完成推理。基础包请求本地 ONNX 会明确报告不可用。

## 测试边界与安全约定

- 测试脚本只启动包内程序。子进程使用临时的 `APPDATA`、`LOCALAPPDATA` 和用户目录，不会接入已安装的 ECU、写入实际 MCP 客户端、抓屏或向桌面发出输入。规划器测试使用回环模拟服务。不要向测试提供真实密钥。
- WebSocket 只监听 `127.0.0.1`，路径 `/v1/session`。保留 `>BdI` 13 字节大端帧头、`media.frame.meta`、`expected_seq`、`confirm.request/reply` 及 14 个 `ex_c_use_*` 工具。MCP 服务名 `ex_c_use`，服务端版本 `1.3.19-cpp20`。协议文件随包放在 `protocol/ex_c_use-protocol.v1.json`。
- Windows Hub 要求由父进程提供至少 32 字节的 `EX_C_USE_OWNER_TOKEN`。测试在内存随机生成，只传给测试 Hub。会话使用双向 HMAC 校验和一次性随机数。只接纳一个有效的单应用会话，要求明确目标，强制安全确认。前台操作需同时具备启动许可和会话授权，撤权后普通状态消息不能重新授权。
- 控制端点为 `\\.\pipe\Ex-C-use-<用户 SID>-<端口>`。使用当前用户专有访问控制列表、拒绝远程连接并校验本机端点记录。默认发现文件位于 `%APPDATA%\Ex C-use\app-endpoint`，包括端口、进程号和创建时间。控制和急停使用独立请求，避免未返回的查询阻塞停止。设计参考 [Microsoft 命名管道访问控制](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipe-security-and-access-rights)。
- 画面被扣留时，Hub 丢弃旧缓存、取消待确认动作并暂停相关媒体。解除扣留需要新帧及对应尺寸信息。`computer.input.nack` 撤销连接。Hub 只能核验客户端报告的授权和状态，后续 Windows 宿主仍需独立核实 HWND、密码框、桌面、焦点和几何位置。
- API 凭据优先使用进程环境。只有用户明确授权并启用 `EX_C_USE_USE_CREDENTIAL_MANAGER=1` 后，才允许访问指定的 `local.ex-c-use/<变量名>` 通用凭据。测试子进程不启用该选项。日志和仓库中不得存放密钥。WinHTTP 的请求和异步清理遵循 [WinHTTP 句柄关闭规则](https://learn.microsoft.com/en-us/windows/win32/api/winhttp/nf-winhttp-winhttpclosehandle)。
- 交付清单可检测缺失、损坏及混入的文件，不能代替受信任的签名。请先从可信来源校验整个压缩包。

## 从源码重建

以下命令从完整源码仓库根目录运行。Windows 构建入口为 `cpp/CMakeLists.txt`，平台代码和测试位于 `windows/`。保持原 `cpp/build.sh`、Swift 应用和 macOS CI 不变。

### macOS 交叉编译

准备 CMake 3.24+、Ninja 和 [LLVM-MinGW UCRT 20261215](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261215) 的 macOS 通用版。把 `LLVM_MINGW_ROOT` 指向解压后直接含有 `bin` 和 `LICENSE.TXT` 的目录。可选版另需 [Windows x64 ONNX Runtime 1.23.2](https://github.com/microsoft/onnxruntime/releases/tag/v1.23.2)。具体校验值见验证记录。

```sh
export LLVM_MINGW_ROOT="/path/to/llvm-mingw"
cmake -S cpp -B windows/build-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/windows/cmake/llvm-mingw.cmake"
cmake --build windows/build-x64 --parallel 6
python3 -I -B windows/phase0.py --bin windows/build-x64/bin --inspect-only
python3 -I -B windows/tests/test_validation.py --bin windows/build-x64/bin
python3 -I -B windows/package.py --bin windows/build-x64/bin --out outputs/windows
```

如需可选版，重新配置到 `windows/build-ort`，在第一条 CMake 命令中追加 `-DECU_ONNXRUNTIME_ROOT="/path/to/onnxruntime-win-x64-1.23.2"`，后续各步同步替换构建目录。请使用新的输出路径，打包器拒绝覆盖已存在的同名包。交叉构建不会向 CTest 注册 Windows 测试，以免把空跑记为通过。

### Windows 本地重编译路线，尚待验证

在已安装 Visual Studio 的 C++ 桌面工具、Windows 10/11 SDK、CMake 及 Python 的 x64 开发者终端中执行。预编译复测包跳过此节。

```powershell
cmake -S cpp -B windows/build-vs -A x64
cmake --build windows/build-vs --config Release --parallel 6
ctest --test-dir windows/build-vs -C Release --output-on-failure --no-tests=error
py -3 -I -B -X utf8 windows/phase0.py --bin windows/build-vs/bin/Release --report windows/phase0-report-vs.json
```

CMake 在原生 Windows 上注册七组 C++，找到 Python 3.10+ 后再注册跨进程测试。`phase0.py` 始终要求全部八项。使用单配置 Ninja 时，取 `bin` 目录，不附加 `Release`。如有失败，保存 JSON 和失败项名称，排查后重新完整运行。未经原生验收，保持第 1、2 阶段暂停。
