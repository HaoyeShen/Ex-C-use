# 构建与验证

Wingpin 的本机服务使用 C++20。应用运行、模型规划、MCP 接入、语音识别、应用备注和更新检查都由原生程序完成。Python 只用于构建依赖、制作镜像和运行开发测试。普通用户无需安装 Python。

## 原生构建

先按[源码构建说明](../README.md#从源码构建)准备 ONNX Runtime 静态库。在仓库根目录运行以下命令。

```sh
./app/scripts/build-native.sh
APP="$PWD/dist/Wingpin.app"
BIN="$APP/Contents/MacOS"
codesign --verify --deep --strict "$APP"
"$BIN/ecu-connect" --rehearse
```

构建脚本编译并运行六组 C++ 测试、接入演练和 Swift 测试，然后编译正式版。它会新建应用、复制模型推荐表和声学预处理器、核对包内资源、签名并演练安装。无需旧版 App。输出目录已有同名应用时，使用 `./app/scripts/build-native.sh "$PWD/dist/next"` 指定新位置。

只修改代码时可单独验证，无需重新签名。

```sh
./cpp/build.sh
./app/scripts/test.sh -j 6
swift build --package-path app -c release --product ArchiveApp
```

`BrainProcessTests` 在独立临时目录中启动原生服务。它检查端口冲突、所有者凭据、模型切换、语音参数和父进程退出。它也使用设置页的实际参数验证备注的增删、去重和两种存储格式的兼容性，遇到损坏文件或未知版本时保留原件。控制地址由子进程发布到本次测试的临时 HOME。退出后校验标记和套接字已清理。模拟模式使用灰色画面和本地脚本模型。自动模式测试用事件记录器核对前后台投递，不移动系统指针。

## 设置与客户端自动检测

`ArchiveHubTests` 使用隔离窗口，在深浅外观下比较首页、五个分区、任务详情和滚动后的边缘颜色，检查快速返回、搜索词保留与原生安全输入框。`HarnessDiscoveryTests` 以合成列表模拟应用安装、启动、退出、扫描失败、并发刷新及移除，区分桌面进程与 MCP 加载状态。接入演练还会在独立目录中核对空列表、残留配置、未知应用、命令行可执行位和过期进程标记。

```sh
./app/scripts/test.sh -j 6 --filter 'ArchiveHubTests|HarnessDiscoveryTests|InterfaceLanguageTests'
./cpp/build/ecu-connect --rehearse
```

## 任务记录清理

下列测试使用合成任务和临时历史文件，覆盖确认和取消、搜索范围、运行中的任务、延迟回执、写入失败及重启后的读取。窗口测试在本进程调用设置窗口的事件分发，并检查鼠标命中对象、按压反馈和最终保存结果，不发送全局键鼠事件。

```sh
./app/scripts/test.sh -j 6 --filter 'HistoryRemovalTests|historyDeletionIsClickableInTheActualSettingsWindow'
```

在有图形会话且允许测试程序使用 ScreenCaptureKit 的机器上，还可以复查深浅外观及四条删除路径。测试只截取自身的隔离窗口。若主屏左侧的离屏位置与另一块显示器重叠，测试会停止。以下命令将深浅色截图保存在独立的临时目录中。

```sh
images="$(mktemp -d)"
for lang in zh en; do
  mkdir "$images/$lang"
  ECU_ONLY_HISTORY=1 ECU_GLASS_LANGUAGE="$lang" ECU_GLASS_FIXTURES="$images/$lang" \
    ./app/scripts/test.sh -j 6 --filter renderOwnGlassFixtures
done
```

每种语言应输出 8 张图，并且测试报告显示通过。验证覆盖卡片删除、详情删除、批量清空和按搜索结果清理。清理时按 Esc、点击取消或按住按钮后移出再松手，文件应保持不变。

## 启用 WebRTC

公开下载的 1.3.23 构建 27 含 WebRTC。基础构建默认不带这个可选框架。需要实时视觉时，先完成 [ONNX Runtime 依赖构建](../README.md#从源码构建)，在干净的源码目录执行以下命令。与[传输测试](../benchmarks/realtime-transport/run.sh)共用 WebRTC M159 的固定版本和校验值。

```sh
(
  set -eu
  mkdir -p app/.tools
  archive=app/.tools/WebRTC-M159.xcframework.zip
  curl -fLsS --proto '=https' --proto-redir '=https' --retry 2 -o "$archive" \
    https://github.com/stasel/WebRTC/releases/download/159.0.0/WebRTC-M159.xcframework.zip
  echo "34c3be7fbb40818e1f56215d58998811771692c8324d4583a1237ecc6fbaffa7  $archive" | shasum -a 256 -c -
  ditto -x -k "$archive" app/.tools
  EX_C_USE_WEBRTC=1 ./app/scripts/build-native.sh "$PWD/dist/webrtc"
)
```

输出为 `dist/webrtc/Wingpin.app`。构建脚本分别编译 `ArchiveApp` 和 `ecu-client`，将框架嵌入应用，最后校验签名与启动参数。复用已校验的框架时，可只执行最后一条构建命令并指定新的输出目录。不要将本地依赖与签名材料提交到仓库。

## 隔离的应用自测

先在同一个终端中将 `APP` 和 `BIN` 设为本次输出路径。`--self-test` 必须带输出目录。开发自测使用临时目录和隔离的钥匙串服务名。

```sh
TEST_HOME="$(mktemp -d /tmp/ecu-test.XXXXXXXX)"
"$BIN/Wingpin" --verify-install "$TEST_HOME"
HOME="$TEST_HOME" CFFIXED_USER_HOME="$TEST_HOME" EX_C_USE_KEYCHAIN_SERVICE=local.ex-c-use.selftest "$BIN/Wingpin" --self-test "$TEST_HOME/result"
cat "$TEST_HOME/result/result.json"
```

`--verify-install` 用临时副本核对签名、接入、回滚和同名应用保护。`--self-test` 使用单独的偏好和合成画面。结果中的 `ok`、`brain_native`、`brain_bundled` 和 `disclosure_gate_held` 都应为真。

## 原生服务集成测试

使用 Python 3.13 开发环境安装 WebSocket 客户端。下面的测试不需要模型密钥或桌面访问权限，不调用已安装的 Wingpin。省略 `--hub` 时测试本仓库的 `cpp/build/ecu-hub` 和相邻的原生程序。

```sh
source .venv/bin/activate
python -m pip install --require-hashes --only-binary=:all: -r app/scripts/requirements-tests.txt
for script in test-native-session test-archive-mcp test-archive-native test-planner-integration test-planner-frames; do
  python -I -B "app/scripts/$script.py" --hub "$BIN/ecu-hub" || exit 1
done
python -I -B benchmarks/check.py
```

- `test-native-session.py` 验证 14 项 MCP 工具、自动模式授权和撤权、停止、网页隐私暂停与恢复、任务超时、实时音频隔离及本机语音接口。另可用 `--samples` 指定包含已校验的 `verified/` 模型及 `en.pcm`、`zh.pcm` 合成音频的目录。
- `test-archive-mcp.py` 用常驻 Antigravity MCP 进程验证服务重启后重新发现地址，检查确认、取消、长任务轮数上限、连续操作、画面反馈和引导限制。它仅使用合成数据。
- `test-archive-native.py` 验证原生窗口、控件编号、作用范围、密码控件拦截、隐私代次和在途 AX 查询期间停止。测试端模拟 Swift 事件，网关和后台服务均运行真实的 C++ 程序。
- `test_ecu_planner` 通过回环服务验证多个模型的流式响应，同时测试备注、更新和实时协作。构建脚本会执行它。

- `test-planner-integration.py` 通过本机回放固定的模型回复，核对主控权限、连续拒绝上限热更新、回执不明立即暂停、原生控件绑定、密码框整表拦截、MCP 并发、浏览器网址提交和只填不发。脚本不会请求在线模型，也不代表真实网站成功率。
- `test-planner-frames.py` 使用合成帧核对帧序号、窗口变化、动作后取图、确认超时与停止后撤权。

## 可选的桌面测试与基准

`swift build --package-path app -c release --product ecu-client` 编译测试客户端。当前测试进程具备所需的辅助功能和屏幕录制权限时，可按需运行 `app/scripts/test-archive-buttons.py`、`app/scripts/test-archive-native-live.py` 或 `app/scripts/test-archive-drag.py`。它们会启动临时 AppKit 窗口并真实投递输入，运行前应先结束其他任务。图像基准脚本另需安装 `app/scripts/requirements-benchmarks.txt`。历史数据的版本和采样口径见 [benchmarks](../benchmarks)。

可选的引导测试需要先运行 `app/scripts/build-fixture.sh`，再用 `EX_C_USE_E2E_GUIDE=1 ./app/scripts/test.sh --filter GuideEndToEndTests`。真实钥匙串与云模型测试默认关闭，只有显式选择时才运行。

## 制作安装镜像

```sh
python -m pip install -r app/scripts/requirements-dmg.txt
python -I -B app/scripts/build-dmg.py --app "$APP" --out "$PWD/dist"
```

程序会验证应用和镜像，挂载后检查内容并生成 SHA-256 文件。DMG 中的应用沿用原签名。此构建使用本机临时签名，未使用 Developer ID 或 Apple 公证。重新签名并替换已安装的应用后，macOS 可能要求重新授予屏幕录制与辅助功能权限。
