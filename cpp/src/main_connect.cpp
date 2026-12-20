#include "ecu_connect.hpp"
#include <mach-o/dyld.h>
#include <iostream>
#include <limits.h>

int main(int argc, char** argv) {
    try {
        char path[PATH_MAX];
        uint32_t size = sizeof(path);
        if (_NSGetExecutablePath(path, &size) != 0) return 2;
        return ecu::connect::run(std::filesystem::canonical(path), argc - 1, argv + 1);
    } catch (const std::exception&) {
        std::cerr << "接入失败，请检查配置冲突、文件权限或本地技能修改。\n";
        return 3;
    }
}
