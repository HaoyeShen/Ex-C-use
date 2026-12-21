set(CPP "${CMAKE_CURRENT_SOURCE_DIR}/../cpp")
get_filename_component(ECU_ROOT "${CPP}/.." ABSOLUTE)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(ECU_ONNXRUNTIME_ROOT "" CACHE PATH "可选的 Windows ONNX Runtime 1.23.2 SDK 根目录")
option(ECU_WARNINGS_AS_ERRORS "将编译警告视为错误" ON)

add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
    WINVER=0x0A00 _WIN32_WINNT=0x0A00 _CRT_SECURE_NO_WARNINGS)
include_directories("${CPP}/include" include)
include_directories(SYSTEM "${CPP}/vendor")
if(MSVC)
    add_compile_options(/utf-8 /permissive- /Zc:__cplusplus /EHsc /W4 /bigobj)
    if(ECU_WARNINGS_AS_ERRORS)
        add_compile_options(/WX)
    endif()
else()
    add_compile_options(-Wall -Wextra "-ffile-prefix-map=${ECU_ROOT}=ECU")
    add_link_options(-static -Wl,--no-insert-timestamp)
    if(ECU_WARNINGS_AS_ERRORS)
        add_compile_options(-Werror)
    endif()
endif()

set(shared json commands safety point planner hub mcp ws fast crypto notes speech cli connect_formats)
list(TRANSFORM shared PREPEND "${CPP}/src/ecu_")
list(TRANSFORM shared APPEND ".cpp")
add_library(ecu_core STATIC ${shared}
    src/win_system.cpp src/win_ipc.cpp src/win_hub.cpp src/win_image.cpp
    src/win_crypto.cpp src/win_http.cpp src/win_live.cpp src/win_process.cpp)
target_link_libraries(ecu_core PUBLIC ws2_32 bcrypt windowscodecs ole32 oleaut32
    winhttp advapi32 normaliz uuid)
if(ECU_ONNXRUNTIME_ROOT)
    set(ort "${ECU_ONNXRUNTIME_ROOT}/lib")
    foreach(f onnxruntime.lib onnxruntime.dll onnxruntime_providers_shared.dll)
        if(NOT EXISTS "${ort}/${f}")
            message(FATAL_ERROR "未找到 Windows ONNX Runtime 文件 ${f}")
        endif()
    endforeach()
    target_sources(ecu_core PRIVATE "${CPP}/src/ecu_onnx.cpp")
    target_link_libraries(ecu_core PUBLIC "${ort}/onnxruntime.lib")
    # 对齐上游固定的 1.23.2 头文件，防止错链 macOS 库或 ABI 不匹配。
    function(check_ort file hash)
        file(SHA256 "${ort}/${file}" actual)
        if(NOT actual STREQUAL hash)
            message(FATAL_ERROR "Windows x64 ONNX Runtime 1.23.2 校验失败 ${file}")
        endif()
    endfunction()
    check_ort(onnxruntime.lib 977263ca76e6a9d0f230a198d3b05b2a2bddfed66bc5c4d4fd25293b03cc78b5)
    check_ort(onnxruntime.dll dec964ab1ee36cc9b0ae247d13b376627992fc57dec0454354017ab8fd84f1ea)
    check_ort(onnxruntime_providers_shared.dll a2b3a50956aa75a9879c8472bc7df4f7a8072bcd2db19a1b7d988e7688f293ef)
else()
    target_sources(ecu_core PRIVATE src/without_onnx.cpp)
endif()

function(ecu_program name source)
    add_executable(${name} "${source}")
    target_link_libraries(${name} PRIVATE ecu_core)
endfunction()
ecu_program(ecu-hub "${CPP}/src/main_hub.cpp")
ecu_program(ecu-mcp "${CPP}/src/main_mcp.cpp")
if(MINGW)
    target_link_options(ecu-hub PRIVATE -municode)
endif()

if(BUILD_TESTING)
    function(ecu_test name source)
        ecu_program(${name} "${source}")
        # 原测试通过 assert 调用被测函数，Release 也必须执行所有断言。
        if(MSVC)
            target_compile_options(${name} PRIVATE /UNDEBUG /FIecu_test_guard.hpp)
        else()
            target_compile_options(${name} PRIVATE -UNDEBUG -include ecu_test_guard.hpp)
        endif()
        if(NOT CMAKE_CROSSCOMPILING)
            add_test(NAME ${name} COMMAND ${name})
            set_tests_properties(${name} PROPERTIES TIMEOUT 90)
        endif()
    endfunction()
    foreach(suite fast json commands hub_mcp planner speech)
        ecu_test(test_ecu_${suite} "${CPP}/tests/test_ecu_${suite}.cpp")
    endforeach()
    ecu_test(test_windows_boundary tests/test_windows_boundary.cpp)
    if(CMAKE_CROSSCOMPILING)
        message(STATUS "只交叉编译测试程序。需要在原生 Windows 环境执行验收。")
    else()
        find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME phase0_session COMMAND "${Python3_EXECUTABLE}" -I -B -X utf8
                     "${CMAKE_CURRENT_SOURCE_DIR}/tests/phase0_session.py" --bin "$<TARGET_FILE_DIR:ecu-hub>")
            set_tests_properties(phase0_session PROPERTIES TIMEOUT 90)
        else()
            message(STATUS "跨进程协议验收需要 Python 3.10+。仍可执行七组 C++ 测试。")
        endif()
    endif()
endif()

# 只复制一次，避免并发链接时多个目标同时写入相同的 DLL。
if(ECU_ONNXRUNTIME_ROOT)
    add_custom_target(stage_ort ALL
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:ecu-hub>/Resources/Speech"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${ort}/onnxruntime.dll"
            "${ort}/onnxruntime_providers_shared.dll" "$<TARGET_FILE_DIR:ecu-hub>"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory "${ECU_ROOT}/app/Resources/Speech"
            "$<TARGET_FILE_DIR:ecu-hub>/Resources/Speech"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${ECU_ONNXRUNTIME_ROOT}/LICENSE"
            "$<TARGET_FILE_DIR:ecu-hub>/Resources/onnxruntime-LICENSE.txt"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${ECU_ONNXRUNTIME_ROOT}/ThirdPartyNotices.txt"
            "$<TARGET_FILE_DIR:ecu-hub>/Resources/onnxruntime-ThirdPartyNotices.txt" VERBATIM)
    add_dependencies(ecu_core stage_ort)
endif()
