#!/bin/sh
# Run the Swift test suite.
#
# With full Xcode, plain `swift test` works. With Command Line Tools only,
# SwiftPM cannot locate swift-testing's Testing.framework for the test runner
# it synthesises, so plain `swift test` builds but runs zero tests. Passing the
# framework path to every target fixes that. Newer Command Line Tools (Swift
# 6.3) also keep the framework's lib_TestingInterop.dylib in a separate lib
# folder, which needs its own rpath. Extra arguments go to swift test
# (for example: scripts/test.sh --filter ParserTests).
set -eu
# Never the real local.ex-c-use Keychain items: a suite that forgets to set
# KeychainStore.service still reads and writes a throwaway one.
export EX_C_USE_KEYCHAIN_SERVICE="${EX_C_USE_KEYCHAIN_SERVICE:-local.ex-c-use.tests}"
cd "$(dirname "$0")/.."
# 仓库中的 .venv 只装第三方依赖。让测试子进程加载当前检出的兼容模块。
# 显式指定解释器时，沿用调用者提供的隔离环境。
if [ -x ../.venv/bin/python ] && [ -z "${ECU_TEST_PYTHON:-}" ]; then
  export PYTHONPATH="$(cd ../src && pwd -P)"
  export PYTHONNOUSERSITE=1 PYTHONSAFEPATH=1 PYTHONDONTWRITEBYTECODE=1
fi
CLT_FW=/Library/Developer/CommandLineTools/Library/Developer/Frameworks
CLT_LIB=/Library/Developer/CommandLineTools/Library/Developer/usr/lib
if [ -d "$CLT_FW/Testing.framework" ] && ! xcrun --show-sdk-platform-path >/dev/null 2>&1; then
  exec swift test \
    -Xswiftc -F -Xswiftc "$CLT_FW" \
    -Xlinker -rpath -Xlinker "$CLT_FW" \
    -Xlinker -rpath -Xlinker "$CLT_LIB" \
    "$@"
fi
exec swift test "$@"
