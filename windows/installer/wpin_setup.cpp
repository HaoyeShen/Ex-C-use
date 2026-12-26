#ifndef _WIN32
int main() { return 0; }
#else
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0603
#endif
#ifndef WINVER
#define WINVER 0x0603
#endif
#include "wpin_inflate.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shellscalingapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kVersion[] = L"1.3.23.26";
constexpr int IDR_ICON = 1;
constexpr int IDR_PAYLOAD = 101;

constexpr int IDC_PATH = 201;
constexpr int IDC_BROWSE = 202;
constexpr int IDC_DESKTOP = 203;
constexpr int IDC_STARTMENU = 204;
constexpr int IDC_LAUNCH = 205;
constexpr int IDC_PROGRESS = 206;
constexpr int IDC_STATUS = 207;
constexpr int IDC_INSTALL = 208;
constexpr int IDC_CANCEL = 209;
constexpr UINT WM_INSTALL_PROGRESS = WM_APP + 10;
constexpr UINT WM_INSTALL_DONE = WM_APP + 11;

bool is_zh() {
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
}

const wchar_t* T(const wchar_t* zh, const wchar_t* en) {
    return is_zh() ? zh : en;
}

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(std::wstring_view s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring lower_w(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

fs::path default_install_dir() {
    PWSTR local = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
        fs::path p = fs::path(local) / L"Programs" / L"Wingpin";
        CoTaskMemFree(local);
        return p;
    }
    return L"C:\\Programs\\Wingpin";
}

bool safe_rel_path(const std::string& rel) {
    if (rel.empty() || rel.front() == '/' || rel.front() == '\\') return false;
    if (rel.find(':') != std::string::npos || rel.find('\0') != std::string::npos) return false;
    size_t i = 0;
    while (i <= rel.size()) {
        const size_t next = rel.find('/', i);
        const std::string_view part = std::string_view(rel).substr(i, next == std::string::npos ? rel.size() - i : next - i);
        if (part.empty() || part == "." || part == ".." || part.find('\\') != std::string_view::npos) return false;
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return true;
}

bool sha256_bytes(const uint8_t* data, size_t size, std::array<uint8_t, 32>& out) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        if (BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0))) {
            if (BCRYPT_SUCCESS(BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(size), 0)) &&
                BCRYPT_SUCCESS(BCryptFinishHash(hash, out.data(), static_cast<ULONG>(out.size()), 0))) {
                ok = true;
            }
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return ok;
}

void kill_running_wingpin() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            const std::wstring name = lower_w(pe.szExeFile);
            if (name != L"wingpin.exe" && name != L"ecu-hub.exe" && name != L"ecu-mcp.exe") continue;
            HANDLE proc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
            if (!proc) continue;
            TerminateProcess(proc, 0);
            WaitForSingleObject(proc, 2000);
            CloseHandle(proc);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

bool write_atomic(const fs::path& dst, const uint8_t* data, size_t size) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    const fs::path tmp = dst.wstring() + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t written_total = 0;
    bool ok = true;
    while (written_total < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - written_total, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(h, data + written_total, chunk, &written, nullptr) || written != chunk) {
            ok = false;
            break;
        }
        written_total += written;
    }
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

bool create_shortcut(const fs::path& lnk_path, const fs::path& target, const fs::path& workdir) {
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&sl))))
        return false;
    sl->SetPath(target.c_str());
    sl->SetWorkingDirectory(workdir.c_str());
    sl->SetDescription(L"Wingpin");
    sl->SetIconLocation(target.c_str(), 0);
    IPersistFile* pf = nullptr;
    bool ok = false;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pf)))) {
        std::error_code ec;
        fs::create_directories(lnk_path.parent_path(), ec);
        ok = SUCCEEDED(pf->Save(lnk_path.c_str(), TRUE));
        pf->Release();
    }
    sl->Release();
    return ok;
}

bool register_uninstaller(const fs::path& install_dir, uint64_t total_bytes) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Wingpin",
                        0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    auto set_sz = [&](const wchar_t* name, const std::wstring& value) {
        return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                              static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    };
    auto set_dword = [&](const wchar_t* name, DWORD value) {
        return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(DWORD)) == ERROR_SUCCESS;
    };
    const std::wstring exe = (install_dir / L"bin" / L"Wingpin.exe").wstring();
    const std::wstring uninst = (install_dir / L"Uninstall.exe").wstring();
    const DWORD size_kb = static_cast<DWORD>(std::max<uint64_t>(1, (total_bytes + 1023) / 1024));
    bool ok = set_sz(L"DisplayName", L"Wingpin") &&
              set_sz(L"DisplayVersion", kVersion) &&
              set_sz(L"Publisher", L"Wingpin") &&
              set_sz(L"InstallLocation", install_dir.wstring()) &&
              set_sz(L"DisplayIcon", exe + L",0") &&
              set_sz(L"UninstallString", L"\"" + uninst + L"\"") &&
              set_sz(L"QuietUninstallString", L"\"" + uninst + L"\" --silent") &&
              set_dword(L"EstimatedSize", size_kb) &&
              set_dword(L"NoModify", 1) &&
              set_dword(L"NoRepair", 1);
    RegCloseKey(key);
    return ok;
}

struct InstallOptions {
    fs::path dir;
    bool desktop = true;
    bool start_menu = true;
    bool launch = true;
};

bool run_install(const InstallOptions& opt, HWND notify_hwnd, std::wstring& err_out) {
    auto report = [&](int pct, const wchar_t* status) {
        if (notify_hwnd) {
            auto* msg = new std::wstring(status);
            PostMessageW(notify_hwnd, WM_INSTALL_PROGRESS, static_cast<WPARAM>(pct), reinterpret_cast<LPARAM>(msg));
        }
    };
    report(5, T(L"正在关闭正在运行的 Wingpin…", L"Stopping running Wingpin processes…"));
    kill_running_wingpin();

    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PAYLOAD), RT_RCDATA);
    if (!res) { err_out = T(L"安装包资源缺失。", L"Installer payload missing."); return false; }
    HGLOBAL hg = LoadResource(nullptr, res);
    const uint8_t* ptr = hg ? static_cast<const uint8_t*>(LockResource(hg)) : nullptr;
    const size_t total_len = res ? SizeofResource(nullptr, res) : 0;
    if (!ptr || total_len < 12 || std::memcmp(ptr, "WPINPK01", 8) != 0) {
        err_out = T(L"安装包头部无效。", L"Installer header invalid.");
        return false;
    }

    auto read_u16 = [&](size_t off) -> uint16_t {
        return static_cast<uint16_t>(ptr[off]) | (static_cast<uint16_t>(ptr[off + 1]) << 8);
    };
    auto read_u32 = [&](size_t off) -> uint32_t {
        return static_cast<uint32_t>(ptr[off]) | (static_cast<uint32_t>(ptr[off + 1]) << 8) |
               (static_cast<uint32_t>(ptr[off + 2]) << 16) | (static_cast<uint32_t>(ptr[off + 3]) << 24);
    };

    const uint32_t count = read_u32(8);
    size_t off = 12;
    std::vector<std::string> installed_rel;
    uint64_t total_bytes = 0;

    std::error_code ec;
    fs::create_directories(opt.dir, ec);
    if (ec) { err_out = T(L"无法创建安装目录。", L"Could not create install directory."); return false; }

    for (uint32_t i = 0; i < count; ++i) {
        if (off + 42 > total_len) { err_out = T(L"安装包已损坏。", L"Installer archive truncated."); return false; }
        const uint16_t path_len = read_u16(off);
        const uint32_t raw_size = read_u32(off + 2);
        const uint32_t z_size = read_u32(off + 6);
        std::array<uint8_t, 32> expected_sha{};
        std::memcpy(expected_sha.data(), ptr + off + 10, 32);
        off += 42;
        if (off + path_len + z_size > total_len) {
            err_out = T(L"安装包数据不完整。", L"Installer data incomplete.");
            return false;
        }
        const std::string rel(reinterpret_cast<const char*>(ptr + off), path_len);
        off += path_len;
        const uint8_t* zdata = ptr + off;
        off += z_size;
        if (!safe_rel_path(rel)) { err_out = T(L"检测到不安全的安装路径。", L"Unsafe path in installer."); return false; }

        const int pct = 10 + static_cast<int>((static_cast<uint64_t>(i) * 75) / std::max<uint32_t>(1, count));
        report(pct, T(L"正在解压并校验文件…", L"Extracting and verifying files…"));

        std::vector<uint8_t> raw;
        if (!wpin::inflate::decompress_zlib(zdata, z_size, raw_size, raw)) {
            err_out = T(L"文件解压失败：", L"Decompression failed: ") + utf8_to_wide(rel);
            return false;
        }
        std::array<uint8_t, 32> got_sha{};
        if (!sha256_bytes(raw.data(), raw.size(), got_sha) || got_sha != expected_sha) {
            err_out = T(L"SHA-256 校验失败：", L"SHA-256 mismatch: ") + utf8_to_wide(rel);
            return false;
        }
        const fs::path dst = opt.dir / utf8_to_wide(rel);
        if (!write_atomic(dst, raw.data(), raw.size())) {
            err_out = T(L"写入文件失败（请确认程序已关闭）：", L"Failed to write file: ") + utf8_to_wide(rel);
            return false;
        }
        installed_rel.push_back(rel);
        total_bytes += raw.size();
    }

    report(88, T(L"正在写入卸载清单与快捷方式…", L"Creating shortcuts and uninstall info…"));
    {
        std::string list;
        for (const auto& r : installed_rel) { list += r; list.push_back('\n'); }
        write_atomic(opt.dir / L"install-files.txt", reinterpret_cast<const uint8_t*>(list.data()), list.size());
    }

    const fs::path wingpin_exe = opt.dir / L"bin" / L"Wingpin.exe";
    const fs::path bin_dir = opt.dir / L"bin";
    if (opt.desktop) {
        PWSTR desk = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk))) {
            create_shortcut(fs::path(desk) / L"Wingpin.lnk", wingpin_exe, bin_dir);
            CoTaskMemFree(desk);
        }
    }
    if (opt.start_menu) {
        PWSTR prog = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &prog))) {
            create_shortcut(fs::path(prog) / L"Wingpin.lnk", wingpin_exe, bin_dir);
            CoTaskMemFree(prog);
        }
    }
    register_uninstaller(opt.dir, total_bytes);

    report(100, T(L"安装完成。", L"Installation complete."));
    if (opt.launch) {
        ShellExecuteW(nullptr, L"open", wingpin_exe.c_str(), nullptr, bin_dir.c_str(), SW_SHOWNORMAL);
    }
    return true;
}

struct SetupUi {
    HWND hwnd = nullptr;
    HWND path_edit = nullptr;
    HWND browse_btn = nullptr;
    HWND desk_chk = nullptr;
    HWND menu_chk = nullptr;
    HWND launch_chk = nullptr;
    HWND progress = nullptr;
    HWND status = nullptr;
    HWND install_btn = nullptr;
    HWND cancel_btn = nullptr;
    HFONT font_ui = nullptr;
    HFONT font_title = nullptr;
    HBRUSH bg_brush = nullptr;
    std::atomic_bool installing{false};
    std::thread worker;
};

SetupUi* g_ui = nullptr;

int sc(int v, UINT dpi) { return MulDiv(v, static_cast<int>(dpi), 96); }

LRESULT CALLBACK setup_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (!g_ui) return DefWindowProcW(hwnd, msg, wp, lp);
    auto& ui = *g_ui;
    switch (msg) {
        case WM_CREATE: {
            ui.hwnd = hwnd;
            const HDC hdc = GetDC(hwnd);
            const UINT dpi = hdc ? static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSY)) : 96;
            if (hdc) ReleaseDC(hwnd, hdc);

            ui.bg_brush = CreateSolidBrush(RGB(246, 248, 252));
            ui.font_ui = CreateFontW(-sc(13, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
            ui.font_title = CreateFontW(-sc(20, dpi), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
            HINSTANCE inst = GetModuleHandleW(nullptr);
            HICON ico = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDR_ICON), IMAGE_ICON,
                                                      sc(42, dpi), sc(42, dpi), LR_DEFAULTCOLOR));
            HWND icon_ctl = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ICON,
                                          sc(24, dpi), sc(20, dpi), sc(42, dpi), sc(42, dpi), hwnd, nullptr, inst, nullptr);
            SendMessageW(icon_ctl, STM_SETICON, reinterpret_cast<WPARAM>(ico), 0);

            HWND title = CreateWindowW(L"STATIC", T(L"安装 Wingpin 1.3.23.26", L"Install Wingpin 1.3.23.26"),
                                       WS_CHILD | WS_VISIBLE, sc(78, dpi), sc(20, dpi), sc(360, dpi), sc(28, dpi),
                                       hwnd, nullptr, inst, nullptr);
            SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_title), TRUE);

            HWND sub = CreateWindowW(L"STATIC",
                T(L"原生 AI 桌面助手（Windows x64 · 无需 Python）", L"Native AI desktop assistant (Windows x64 · No Python required)"),
                WS_CHILD | WS_VISIBLE, sc(78, dpi), sc(48, dpi), sc(380, dpi), sc(20, dpi),
                hwnd, nullptr, inst, nullptr);
            SendMessageW(sub, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            HWND lbl_dir = CreateWindowW(L"STATIC", T(L"安装位置", L"Install location"),
                                         WS_CHILD | WS_VISIBLE, sc(24, dpi), sc(84, dpi), sc(200, dpi), sc(18, dpi),
                                         hwnd, nullptr, inst, nullptr);
            SendMessageW(lbl_dir, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            ui.path_edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", default_install_dir().c_str(),
                                           WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                           sc(24, dpi), sc(106, dpi), sc(410, dpi), sc(26, dpi),
                                           hwnd, reinterpret_cast<HMENU>(IDC_PATH), inst, nullptr);
            SendMessageW(ui.path_edit, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            ui.browse_btn = CreateWindowW(L"BUTTON", T(L"浏览…", L"Browse…"),
                                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                          sc(442, dpi), sc(105, dpi), sc(82, dpi), sc(28, dpi),
                                          hwnd, reinterpret_cast<HMENU>(IDC_BROWSE), inst, nullptr);
            SendMessageW(ui.browse_btn, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            ui.desk_chk = CreateWindowW(L"BUTTON", T(L"创建桌面快捷方式", L"Create desktop shortcut"),
                                        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                        sc(24, dpi), sc(146, dpi), sc(260, dpi), sc(22, dpi),
                                        hwnd, reinterpret_cast<HMENU>(IDC_DESKTOP), inst, nullptr);
            SendMessageW(ui.desk_chk, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(ui.desk_chk, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            ui.menu_chk = CreateWindowW(L"BUTTON", T(L"创建开始菜单快捷方式", L"Create Start Menu shortcut"),
                                        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                        sc(24, dpi), sc(172, dpi), sc(260, dpi), sc(22, dpi),
                                        hwnd, reinterpret_cast<HMENU>(IDC_STARTMENU), inst, nullptr);
            SendMessageW(ui.menu_chk, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(ui.menu_chk, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            ui.launch_chk = CreateWindowW(L"BUTTON", T(L"安装完成后启动 Wingpin", L"Launch Wingpin after install"),
                                          WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                          sc(24, dpi), sc(198, dpi), sc(260, dpi), sc(22, dpi),
                                          hwnd, reinterpret_cast<HMENU>(IDC_LAUNCH), inst, nullptr);
            SendMessageW(ui.launch_chk, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(ui.launch_chk, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            ui.progress = CreateWindowW(PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
                                        sc(24, dpi), sc(232, dpi), sc(500, dpi), sc(18, dpi),
                                        hwnd, reinterpret_cast<HMENU>(IDC_PROGRESS), inst, nullptr);
            SendMessageW(ui.progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

            ui.status = CreateWindowW(L"STATIC",
                T(L"将保留原有配置和已保存的 API 密钥。", L"Existing preferences and saved API keys will be preserved."),
                WS_CHILD | WS_VISIBLE, sc(24, dpi), sc(256, dpi), sc(500, dpi), sc(20, dpi),
                hwnd, reinterpret_cast<HMENU>(IDC_STATUS), inst, nullptr);
            SendMessageW(ui.status, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            ui.install_btn = CreateWindowW(L"BUTTON", T(L"立即安装", L"Install"),
                                           WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                           sc(340, dpi), sc(288, dpi), sc(92, dpi), sc(32, dpi),
                                           hwnd, reinterpret_cast<HMENU>(IDC_INSTALL), inst, nullptr);
            SendMessageW(ui.install_btn, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);

            ui.cancel_btn = CreateWindowW(L"BUTTON", T(L"取消", L"Cancel"),
                                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                          sc(440, dpi), sc(288, dpi), sc(84, dpi), sc(32, dpi),
                                          hwnd, reinterpret_cast<HMENU>(IDC_CANCEL), inst, nullptr);
            SendMessageW(ui.cancel_btn, WM_SETFONT, reinterpret_cast<WPARAM>(ui.font_ui), TRUE);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetBkColor(hdc, RGB(246, 248, 252));
            SetTextColor(hdc, RGB(24, 34, 52));
            return reinterpret_cast<LRESULT>(ui.bg_brush);
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            if (id == IDC_BROWSE && !ui.installing.load()) {
                BROWSEINFOW bi{};
                bi.hwndOwner = hwnd;
                bi.lpszTitle = T(L"选择 Wingpin 安装文件夹", L"Select Wingpin install folder");
                bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
                if (PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi)) {
                    wchar_t picked[MAX_PATH * 2]{};
                    if (SHGetPathFromIDListW(pidl, picked)) SetWindowTextW(ui.path_edit, picked);
                    CoTaskMemFree(pidl);
                }
            } else if (id == IDC_INSTALL && !ui.installing.load()) {
                wchar_t buf[MAX_PATH * 2]{};
                GetWindowTextW(ui.path_edit, buf, static_cast<DWORD>(std::size(buf)));
                if (!buf[0]) return 0;
                InstallOptions opt;
                opt.dir = buf;
                opt.desktop = SendMessageW(ui.desk_chk, BM_GETCHECK, 0, 0) == BST_CHECKED;
                opt.start_menu = SendMessageW(ui.menu_chk, BM_GETCHECK, 0, 0) == BST_CHECKED;
                opt.launch = SendMessageW(ui.launch_chk, BM_GETCHECK, 0, 0) == BST_CHECKED;
                ui.installing.store(true);
                for (HWND c : {ui.path_edit, ui.browse_btn, ui.desk_chk, ui.menu_chk, ui.launch_chk, ui.install_btn, ui.cancel_btn})
                    EnableWindow(c, FALSE);
                ui.worker = std::thread([hwnd, opt] {
                    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                    std::wstring err;
                    const bool ok = run_install(opt, hwnd, err);
                    auto* payload = new std::wstring(err);
                    PostMessageW(hwnd, WM_INSTALL_DONE, ok ? 1 : 0, reinterpret_cast<LPARAM>(payload));
                    CoUninitialize();
                });
            } else if (id == IDC_CANCEL && !ui.installing.load()) {
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_INSTALL_PROGRESS: {
            SendMessageW(ui.progress, PBM_SETPOS, wp, 0);
            auto* text = reinterpret_cast<std::wstring*>(lp);
            if (text) {
                SetWindowTextW(ui.status, text->c_str());
                delete text;
            }
            return 0;
        }
        case WM_INSTALL_DONE: {
            if (ui.worker.joinable()) ui.worker.join();
            ui.installing.store(false);
            auto* err = reinterpret_cast<std::wstring*>(lp);
            if (wp) {
                delete err;
                DestroyWindow(hwnd);
            } else {
                MessageBoxW(hwnd, err ? err->c_str() : T(L"安装失败。", L"Installation failed."),
                            L"Wingpin Setup", MB_OK | MB_ICONERROR);
                delete err;
                for (HWND c : {ui.path_edit, ui.browse_btn, ui.desk_chk, ui.menu_chk, ui.launch_chk, ui.install_btn, ui.cancel_btn})
                    EnableWindow(c, TRUE);
            }
            return 0;
        }
        case WM_CLOSE:
            if (ui.installing.load()) return 0;
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (ui.worker.joinable()) ui.worker.join();
            if (ui.font_ui) DeleteObject(ui.font_ui);
            if (ui.font_title) DeleteObject(ui.font_title);
            if (ui.bg_brush) DeleteObject(ui.bg_brush);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    bool silent = false;
    InstallOptions opt;
    opt.dir = default_install_dir();
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--silent") == 0 || _wcsicmp(argv[i], L"/S") == 0) silent = true;
        else if (_wcsicmp(argv[i], L"--no-launch") == 0) opt.launch = false;
        else if (_wcsicmp(argv[i], L"--no-desktop") == 0) opt.desktop = false;
        else if (_wcsicmp(argv[i], L"--no-startmenu") == 0) opt.start_menu = false;
        else if (_wcsicmp(argv[i], L"--dir") == 0 && i + 1 < argc) opt.dir = argv[++i];
    }
    if (argv) LocalFree(argv);

    if (silent) {
        std::wstring err;
        const bool ok = run_install(opt, nullptr, err);
        CoUninitialize();
        return ok ? 0 : 1;
    }

    SetupUi ui;
    g_ui = &ui;
    WNDCLASSW wc{};
    wc.lpfnWndProc = setup_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDR_ICON));
    wc.hbrBackground = CreateSolidBrush(RGB(246, 248, 252));
    wc.lpszClassName = L"WingpinSetupWizard";
    RegisterClassW(&wc);

    const HDC screen = GetDC(nullptr);
    const UINT dpi = screen ? static_cast<UINT>(GetDeviceCaps(screen, LOGPIXELSY)) : 96;
    if (screen) ReleaseDC(nullptr, screen);
    const int cw = sc(548, dpi), ch = sc(338, dpi);
    RECT wr{0, 0, cw, ch};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&wr, style, FALSE);
    const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    const int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    const int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

    HWND hwnd = CreateWindowW(wc.lpszClassName, T(L"Wingpin 安装程序", L"Wingpin Setup"),
                              style, sx, sy, ww, wh, nullptr, nullptr, inst, nullptr);
    if (!hwnd) {
        g_ui = nullptr;
        CoUninitialize();
        return 1;
    }
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    g_ui = nullptr;
    CoUninitialize();
    return 0;
}
#endif
