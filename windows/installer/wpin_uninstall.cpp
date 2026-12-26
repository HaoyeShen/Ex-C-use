#ifndef _WIN32
int main() { return 0; }
#else
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0603
#endif
#ifndef WINVER
#define WINVER 0x0603
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

bool is_zh() {
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
}

const wchar_t* T(const wchar_t* zh, const wchar_t* en) {
    return is_zh() ? zh : en;
}

std::wstring lower_w(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

void kill_wingpin_in_dir(const fs::path& root) {
    const std::wstring prefix = lower_w(root.lexically_normal().wstring());
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            const std::wstring name = lower_w(pe.szExeFile);
            if (name != L"wingpin.exe" && name != L"ecu-hub.exe" && name != L"ecu-mcp.exe") continue;
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
            if (!proc) continue;
            wchar_t path_buf[MAX_PATH * 2]{};
            DWORD cap = static_cast<DWORD>(std::size(path_buf));
            if (QueryFullProcessImageNameW(proc, 0, path_buf, &cap)) {
                const std::wstring exe = lower_w(path_buf);
                if (prefix.empty() || exe.rfind(prefix, 0) == 0) {
                    TerminateProcess(proc, 0);
                    WaitForSingleObject(proc, 2000);
                }
            }
            CloseHandle(proc);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

std::wstring shortcut_target(const fs::path& lnk) {
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&sl))))
        return {};
    std::wstring out;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pf)))) {
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH * 2]{};
            if (SUCCEEDED(sl->GetPath(buf, static_cast<int>(std::size(buf)), nullptr, 0))) out = buf;
        }
        pf->Release();
    }
    sl->Release();
    return out;
}

void remove_shortcut_if_owned(const fs::path& lnk, const fs::path& root) {
    std::error_code ec;
    if (!fs::exists(lnk, ec)) return;
    const std::wstring tgt = lower_w(shortcut_target(lnk));
    const std::wstring pref = lower_w(root.lexically_normal().wstring());
    if (!tgt.empty() && !pref.empty() && tgt.rfind(pref, 0) == 0) {
        fs::remove(lnk, ec);
    }
}

void remove_known_shortcuts(const fs::path& root) {
    PWSTR desktop = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop))) {
        remove_shortcut_if_owned(fs::path(desktop) / L"Wingpin.lnk", root);
        CoTaskMemFree(desktop);
    }
    PWSTR programs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programs))) {
        remove_shortcut_if_owned(fs::path(programs) / L"Wingpin.lnk", root);
        CoTaskMemFree(programs);
    }
}

bool read_reg_install_loc(std::wstring& out) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Wingpin",
                      0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    wchar_t buf[MAX_PATH * 2]{};
    DWORD bytes = sizeof(buf);
    DWORD type = 0;
    const bool ok = RegQueryValueExW(key, L"InstallLocation", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes) == ERROR_SUCCESS &&
                    type == REG_SZ && buf[0] != L'\0';
    RegCloseKey(key);
    if (ok) out = buf;
    return ok;
}

void remove_uninstall_reg_if_owned(const fs::path& root) {
    std::wstring loc;
    if (read_reg_install_loc(loc)) {
        if (lower_w(fs::path(loc).lexically_normal().wstring()) == lower_w(root.lexically_normal().wstring())) {
            RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Wingpin");
        }
    }
}

bool safe_relative(const std::wstring& rel) {
    if (rel.empty() || rel.front() == L'/' || rel.front() == L'\\') return false;
    if (rel.find(L':') != std::wstring::npos || rel.find(L"..") != std::wstring::npos) return false;
    return true;
}

void remove_user_data() {
    PWSTR appdata = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata))) {
        std::error_code ec;
        fs::remove_all(fs::path(appdata) / L"Ex C-use", ec);
        CoTaskMemFree(appdata);
    }
}

void schedule_self_delete(const fs::path& self_exe, const fs::path& root,
                          const std::vector<fs::path>& extra_dirs) {
    wchar_t tmp[MAX_PATH * 2]{};
    const DWORD tn = GetTempPathW(static_cast<DWORD>(std::size(tmp)), tmp);
    const fs::path tmp_dir = (tn > 0 && tn < std::size(tmp)) ? fs::path(tmp) : fs::path(L"C:\\Windows\\Temp");
    const fs::path bat = tmp_dir / (L"wpin-uninst-" + std::to_wstring(GetCurrentProcessId()) +
                                    L"-" + std::to_wstring(GetTickCount64()) + L".cmd");

    auto to_utf8 = [](const std::wstring& w) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (n <= 0) return std::string{};
        std::string s(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    };

    std::string script = "@echo off\r\nchcp 65001 >nul\r\nfor /L %%i in (1,1,15) do (\r\n";
    script += "  if not exist \"" + to_utf8(root.wstring()) + "\" goto done\r\n";
    script += "  del /f /q \"" + to_utf8(self_exe.wstring()) + "\" >nul 2>&1\r\n";
    for (const auto& d : extra_dirs) {
        script += "  rd \"" + to_utf8(d.wstring()) + "\" >nul 2>&1\r\n";
    }
    script += "  rd \"" + to_utf8(root.wstring()) + "\" >nul 2>&1\r\n";
    script += "  if not exist \"" + to_utf8(root.wstring()) + "\" goto done\r\n";
    script += "  ping 127.0.0.1 -n 2 >nul\r\n";
    script += ")\r\n:done\r\ndel /f /q \"%~f0\" >nul 2>&1\r\n";

    std::ofstream out(bat, std::ios::binary | std::ios::trunc);
    if (!out) return;
    out.write(script.data(), static_cast<std::streamsize>(script.size()));
    out.close();

    wchar_t sys[MAX_PATH * 2]{};
    const DWORD sn = GetSystemDirectoryW(sys, static_cast<DWORD>(std::size(sys)));
    const fs::path cmd_exe = (sn > 0 && sn < std::size(sys)) ? (fs::path(sys) / L"cmd.exe") : fs::path(L"cmd.exe");
    std::wstring cmd = L"\"" + cmd_exe.wstring() + L"\" /d /c \"\"" + bat.wstring() + L"\"\"";
    std::vector<wchar_t> mut(cmd.begin(), cmd.end());
    mut.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(cmd_exe.c_str(), mut.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                       nullptr, tmp_dir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool silent = false;
    bool remove_data = false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--silent") == 0 || _wcsicmp(argv[i], L"/S") == 0) silent = true;
        if (_wcsicmp(argv[i], L"--remove-data") == 0) remove_data = true;
    }
    if (argv) LocalFree(argv);

    wchar_t self_buf[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self_buf, static_cast<DWORD>(std::size(self_buf)));
    const fs::path self_exe = self_buf;
    const fs::path root = self_exe.parent_path();

    if (!silent) {
        const int r = MessageBoxW(nullptr,
            T(L"确定要卸载 Wingpin 吗？\n\n默认会保留你的配置和已保存的 API 密钥。",
              L"Uninstall Wingpin?\n\nYour preferences and saved API keys will be kept."),
            L"Wingpin", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        if (r != IDYES) {
            CoUninitialize();
            return 0;
        }
        const int d = MessageBoxW(nullptr,
            T(L"是否同时删除用户配置和任务记录？（选择“否”将保留配置。）",
              L"Also delete user preferences and task history? (Choose No to keep them.)"),
            L"Wingpin", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        remove_data = (d == IDYES);
    }

    kill_wingpin_in_dir(root);
    remove_known_shortcuts(root);
    remove_uninstall_reg_if_owned(root);

    std::error_code ec;
    const fs::path manifest = root / L"install-files.txt";
    std::vector<fs::path> dirs;
    if (fs::exists(manifest, ec)) {
        std::ifstream in(manifest, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (line.empty()) continue;
            const int n = MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), nullptr, 0);
            if (n <= 0) continue;
            std::wstring rel(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), rel.data(), n);
            if (!safe_relative(rel) || _wcsicmp(rel.c_str(), L"Uninstall.exe") == 0) continue;
            const fs::path target = root / rel;
            fs::remove(target, ec);
            for (fs::path p = target.parent_path(); p != root && p.wstring().size() > root.wstring().size(); p = p.parent_path()) {
                dirs.push_back(p);
            }
        }
        in.close();
        fs::remove(manifest, ec);
    }
    std::sort(dirs.begin(), dirs.end(), [](const fs::path& a, const fs::path& b) {
        return a.wstring().size() > b.wstring().size();
    });
    dirs.erase(std::unique(dirs.begin(), dirs.end()), dirs.end());
    std::vector<fs::path> remaining_dirs;
    for (const auto& d : dirs) {
        if (!fs::remove(d, ec) && fs::exists(d, ec)) remaining_dirs.push_back(d);
    }
    if (remove_data) remove_user_data();

    schedule_self_delete(self_exe, root, remaining_dirs);
    if (!silent) {
        MessageBoxW(nullptr, T(L"Wingpin 已卸载。", L"Wingpin has been uninstalled."), L"Wingpin", MB_OK | MB_ICONINFORMATION);
    }
    CoUninitialize();
    return 0;
}
#endif
