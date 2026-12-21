#include "ecu_win.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <thread>

namespace ecu::win {
namespace {

struct Attributes {
    std::vector<BYTE> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    bool pass(std::array<HANDLE, 3>& handles) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        storage.resize(size);
        auto p = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!size || !InitializeProcThreadAttributeList(p, 1, 0, &size)) return false;
        list = p;
        return UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles.data(), sizeof(HANDLE) * handles.size(), nullptr, nullptr) != FALSE;
    }
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};

// 只传必要路径。所有者令牌、其他提供方的凭据和用户控制管道不进入子进程。
std::vector<wchar_t> child_environment() {
    std::vector<wchar_t> out;
    for (const auto name : {"APPDATA", "LOCALAPPDATA", "PATH", "SYSTEMROOT", "TEMP", "TMP", "USERPROFILE", "WINDIR"}) {
        auto value = environment(name);
        if (value.empty()) continue;
        auto entry = wide(std::string(name) + "=" + value);
        out.insert(out.end(), entry.begin(), entry.end());
        out.push_back(0);
    }
    out.push_back(0);
    return out;
}

struct EndJob {
    HANDLE job;
    ~EndJob() { TerminateJobObject(job, 1); }
};

}  // namespace

std::string run_cli(const std::string& vendor, const std::string& prompt,
                    const std::function<bool(const std::string&)>& on_line,
                    const std::atomic_bool& cancelled, std::string* full) try {
    const char* key = nullptr;
    std::wstring args;
    if (vendor == "codex" || vendor == "codex-key" || vendor == "chatgpt") {
        key = vendor == "codex-key" ? "EX_C_USE_CODEX_KEY_EXE" : "EX_C_USE_CODEX_EXE";
        args = L" exec --sandbox read-only --skip-git-repo-check -";
    } else if (vendor == "claude-code") {
        key = "EX_C_USE_CLAUDE_EXE";
        args = L" -p --output-format text --tools \"\"";
    } else if (vendor == "dsh") {
        key = "EX_C_USE_DSH_EXE";
        args = L" exec -";
    }
    if (!key) return "未支持此命令行规划器。";
    const std::filesystem::path executable(wide(environment(key)));
    if (!executable.is_absolute() || executable.native().starts_with(L"\\\\") ||
        _wcsicmp(executable.extension().c_str(), L".exe") ||
        !std::filesystem::is_regular_file(std::filesystem::symlink_status(executable)))
        return std::string("请用 ") + key + " 指定已授权的本机规划器 .exe 绝对路径。";
    if (cancelled) return {};
    if (prompt.size() > 4 * 1024 * 1024) return "规划器输入过长。";

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    Handle input, write, read, output;
    Handle sink(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr));
    if (!sink || !CreatePipe(&input.h, &write.h, &sa, 0) || !CreatePipe(&read.h, &output.h, &sa, 0) ||
        !SetHandleInformation(read.h, HANDLE_FLAG_INHERIT, 0) || !SetHandleInformation(write.h, HANDLE_FLAG_INHERIT, 0))
        return "无法创建规划器数据管道。";
    Attributes attr;
    std::array<HANDLE, 3> inherit{input.h, output.h, sink.h};
    if (!attr.pass(inherit)) return "无法限制规划器句柄继承。";
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = input.h;
    si.StartupInfo.hStdOutput = output.h;
    si.StartupInfo.hStdError = sink.h;
    si.lpAttributeList = attr.list;
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return "无法设置规划器取消机制。";
    auto env = child_environment();
    std::wstring command = L"\"" + executable.native() + L"\"" + args;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
            env.data(), nullptr, &si.StartupInfo, &child)) return "无法创建规划器进程。";
    Handle process(child.hProcess), primary(child.hThread);
    if (!AssignProcessToJobObject(job.h, process.h) || ResumeThread(primary.h) == static_cast<DWORD>(-1)) {
        TerminateProcess(process.h, 1);
        return "无法安全启动规划器。";
    }
    CloseHandle(input.release());
    CloseHandle(output.release());
    std::atomic_bool sent = false;
    std::jthread writer([pipe = std::move(write), &prompt, &sent]() mutable {
        // 在线程函数退出前关闭本端，让 CLI 及时收到 EOF。
        Handle local(std::move(pipe));
        DWORD n = 0;
        sent = WriteFile(local.h, prompt.data(), static_cast<DWORD>(prompt.size()), &n, nullptr) && n == prompt.size();
    });
    EndJob terminate{job.h};  // 先终止子进程树，再等待写线程退出。
    std::string carry;
    size_t total = 0;
    auto deliver = [&](std::string line) {
        const auto start = line.find_first_not_of(" \t\r\n");
        if (start == line.npos || !on_line) return true;
        return on_line(line.substr(start, line.find_last_not_of(" \t\r\n") - start + 1));
    };
    const auto until = GetTickCount64() + 120000;
    while (!cancelled && GetTickCount64() < until) {
        DWORD count = 0;
        if (!PeekNamedPipe(read.h, nullptr, 0, nullptr, &count, nullptr)) {
            if (GetLastError() != ERROR_BROKEN_PIPE) return "无法读取规划器响应。";
            if (WaitForSingleObject(process.h, 25) == WAIT_OBJECT_0) break;
            continue;
        }
        if (!count) {
            if (WaitForSingleObject(process.h, 15) == WAIT_OBJECT_0) {
                if (PeekNamedPipe(read.h, nullptr, 0, nullptr, &count, nullptr) && count) continue;
                break;
            }
            continue;
        }
        char data[8192];
        if (!ReadFile(read.h, data, std::min<DWORD>(count, sizeof(data)), &count, nullptr)) return "读取规划器结果失败。";
        total += count;
        if (total > 2 * 1024 * 1024) return "规划器响应过长。";
        carry.append(data, count);
        if (full) full->append(data, count);
        for (;;) {
            auto nl = carry.find('\n');
            if (nl == carry.npos) break;
            if (cancelled || !deliver(carry.substr(0, nl))) return {};
            carry.erase(0, nl + 1);
        }
    }
    if (cancelled) return {};
    DWORD code = 1;
    if (GetTickCount64() >= until) return "规划器响应超时。";
    if (!GetExitCodeProcess(process.h, &code) || code || !sent) return "规划器未能正常处理请求。";
    if (!carry.empty()) deliver(carry);
    return {};
} catch (...) { return "本机命令行规划器不可用。"; }
}  // namespace ecu::win
