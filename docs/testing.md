# 构建与验证

先完成[原生版构建](../README.md#从源码构建)。除非另有说明，所有命令均在仓库根目录、已激活的 Python 3.13 虚拟环境中执行。测试数据使用临时目录，构建时请留出足够空间。

## 准备测试环境

在仓库根目录的 `.venv` 中安装测试依赖。Swift 测试脚本会把当前仓库的 `src` 加入 Python 子进程的模块搜索路径，直接测试本次检出的代码。无需另行安装 Ex C-use，也不会写入系统 Python。

```sh
source .venv/bin/activate
python -m pip install --require-hashes --only-binary=:all: -r app/scripts/requirements-tests.txt
```

## 原生组件与安装演练

```sh
# build-native.sh 已执行 C++ 测试。修改 C++ 后可单独重新编译和测试。
./cpp/build.sh
./app/scripts/test.sh -j 6

APP="$PWD/dist/Ex C-use.app"
EXE="$APP/Contents/MacOS/Ex C-use"
TEST_HOME="$(mktemp -d /tmp/ecu-test.XXXXXXXX)"
codesign --verify --deep --strict "$APP"
"$APP/Contents/MacOS/ecu-connect" --rehearse
"$EXE" --verify-install "$TEST_HOME"
HOME="$TEST_HOME" "$EXE" --self-test "$TEST_HOME/result"
```

`--verify-install` 在给定目录创建临时副本，验证签名、接入与回滚，并确认拒绝覆盖同名应用。`--self-test` 使用独立偏好和灰色画面，结果会写入测试目录。

## 集成测试

```sh
python -I -B app/scripts/test-native-session.py --hub "$PWD/cpp/build/ecu-hub"
python -I -B app/scripts/test-archive-mcp.py
python -I -B app/scripts/test-archive-native.py
python -I -B app/scripts/test-archive-planner.py
python -I -B app/scripts/test-archive-live.py
python benchmarks/check.py
```

测试依赖的版本和 SHA-256 取自 [Freefall v0.3.0 的依赖锁文件](https://github.com/walidboulanouar/freefall/blob/8fc22dd0255aebf05d1aa777dd2920ebdcdd472a/scripts/brain-lock.txt)。这些依赖不打入原生版应用。

Swift 的 `automaticNativeSessionPostsToBothRoutesInOneTask` 会启动本地原生服务，使用合成灰色画面、隔离的脚本模型和事件记录器，验证同一任务中的两种投递路径。使用 `ECU_TEST_AUTO_HUB` 可指定待验证的原生服务可执行文件。该测试不连接云模型，不截取桌面，也不投递实际鼠标或键盘事件。`test-native-session.py` 还会启动本机 SSE 模型替身和真实的 MCP 进程，验证逐步选路、权限、反馈画面、交还控制和中断。

- `test-native-session.py` 使用临时用户目录、合成音频和本机回环服务，覆盖原生 WebSocket 与 MCP 初始化、静音与取消、停止指令、实时音频隔离、客户端连接标记与指针控制结束。还会检查网页隐私暂停后的完整状态、旧画面拒绝、新画面恢复、任务超时和延迟指令丢弃。可额外传入 `--samples`，该目录需含已校验的模型目录 `verified/` 和配套的 24 kHz 单声道 PCM16 合成语音 `en.pcm`、`zh.pcm`。
- `test-archive-mcp.py` 与 `test-archive-native.py` 通过 `app/scripts/ecu_test_bridge.py` 直接启动 C++20 `ecu-mcp` 与模拟 Python `Hub` 联调。

- 标准测试不会主动开启需要系统钥匙串或真实应用窗口的可选套件。运行时集成测试可通过 `ECU_TEST_PYTHON` 指向隔离的 Python 启动脚本，要求能导入 `ex_c_use`。启动脚本可调用已安装测试依赖的 Python，使用 `-I -B` 及独立的测试 HOME。
- `test-archive-mcp.py` 使用临时目录和模拟画面，覆盖 MCP 工具的发现、操作后反馈、重复图片、停止恢复、遮挡保护、失效坐标、拖动采样、会话归属和断线清理。规划器测试使用本地模拟响应，不调用云端推理。本机没有 DeepSeek Harness 命令行时，该项自动跳过。
- 运行 `python3 app/scripts/test-archive-buttons.py` 会临时打开一个不抢焦点的 AppKit 测试窗口，向唯一的测试应用标识发送后台点击。执行端需要辅助功能权限。该脚本检查五类可用控件与一个禁用控件，结束时关闭自己的窗口。
- 用 `(cd app && swift build -c release --product ecu-client)` 构建后，可执行 `python -I -B app/scripts/test-archive-drag.py`。它只向临时创建的测试画布投递拖动，需要该测试进程有辅助功能和录屏权限。输出分别统计拖动终点与两个按压位置的定时采样。即时拖动可能在一次采样内结束，这种情况下应用能收到事件，但轮询器读不到按住状态。
- 要额外检查弹出菜单、引导位置和遮挡处理，可先运行 `app/scripts/build-fixture.sh`，然后在隔离测试环境中设定 `EX_C_USE_LIVE_AX=1`、`EX_C_USE_E2E_TRANSIENT=1`、`EX_C_USE_E2E_GUIDE=1` 并运行 `app/scripts/test.sh --no-parallel`。引导测试也需要 `ECU_TEST_PYTHON`。

## 制作 DMG

可从一个已经签名的应用打包。默认使用 `dist/Ex C-use.app`。脚本创建带中文拖放指引和「应用程序」快捷方式的只读镜像，保留输入应用的签名，为镜像本身添加本机临时签名，然后重新挂载并比对内容。请给每次构建指定一个新目录。

```sh
python -m pip install -r app/scripts/requirements-dmg.txt
python -I -B app/scripts/build-dmg.py --app "$PWD/dist/Ex C-use.app" --out "$PWD/dist/images"
(cd dist/images && shasum -a 256 -c ./*.dmg.sha256)
```

本机临时签名不含 Developer ID，也没有 Apple 公证。macOS 可能会阻止首次启动。请先核实来源与校验值，按系统提示操作。勿关闭系统安全保护。

## 兼容版与旧版升级

如需保留内置 Python 兼容环境，先从 [Freefall v0.3.0](https://github.com/walidboulanouar/freefall/releases/tag/v0.3.0) 获取对应的 macOS 应用。`build-archive.sh` 需要原始应用的绝对路径，执行前会检查主程序、内置运行时清单和签名。它会重建原生组件、组装兼容环境并执行本机签名与安装演练。它不使用已安装的 ECU 作为构建环境。

```sh
mkdir -p dist/compat
ECU_RUNTIME_APP="/path/to/Freefall.app" ./app/scripts/build-archive.sh "$PWD/dist/compat"
```

`stage-update.sh` 仅适用于手头已有指定签名 1.3.17 包的维护者。它会验证签名和 CDHash，生成新的待签名副本。全新构建从 `build-native.sh` 开始即可。
