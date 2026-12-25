#include "ecu_win.hpp"
#include "ecu_win_http.hpp"
#include "ecu_http.hpp"
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>
#include <stdexcept>

namespace ecu::win {
namespace {
constexpr size_t max_body = 16 * 1024 * 1024;
using Flag = const std::atomic_bool*;
struct Error : std::runtime_error { using std::runtime_error::runtime_error; };
void require(bool ok) {
    if (!ok) throw Error("Windows 网络请求失败。请检查网络、证书和服务地址。");
}
bool cancelled(Flag flag) { return flag && flag->load(); }
ULONGLONG deadline(double seconds) {
    require(std::isfinite(seconds) && seconds > 0 && seconds <= 86400);
    return GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000);
}
void check(ULONGLONG until, Flag flag) {
    if (cancelled(flag)) throw Error("请求已取消。");
    if (GetTickCount64() >= until) throw Error("网络请求超时。");
}

struct Url {
    std::wstring host, path;
    INTERNET_PORT port;
    bool secure, local;
    explicit Url(const std::string& url, bool audio = false) {
        if (url.size() > 32768 || url.find_first_of("\0\r\n\\#@", 0, 6) != url.npos ||
            std::any_of(url.begin(), url.end(), [](unsigned char c) { return c <= 32 || c == 127; }) ||
            (audio && url.find_first_of("%?") != url.npos)) throw Error("服务地址无效。");
        auto full = wide(url);
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        require(WinHttpCrackUrl(full.c_str(), static_cast<DWORD>(full.size()), 0, &parts) != FALSE);
        require(parts.dwHostNameLength > 0);
        host.assign(parts.lpszHostName, parts.dwHostNameLength);
        if (parts.dwUrlPathLength) path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (path.empty()) path = L"/";
        if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        port = parts.nPort;
        secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
        const auto prefix = secure ? std::string("https://") : std::string("http://");
        require(url.starts_with(prefix) && port != 0 &&
                (secure || parts.nScheme == INTERNET_SCHEME_HTTP));
        auto authority = url.substr(prefix.size(), url.find_first_of("/?", prefix.size()) - prefix.size());
        auto match_literal = [&](std::string_view literal) {
            if (!authority.starts_with(literal)) return false;
            auto suffix = std::string_view(authority).substr(literal.size());
            return suffix.empty() || suffix == ":" + std::to_string(port);
        };
        local = (host == L"127.0.0.1" && match_literal("127.0.0.1")) ||
                ((host == L"::1" || host == L"[::1]") && match_literal("[::1]"));
        if (host.find(L'%') != host.npos || (!secure && !local) || (audio && !local))
            throw Error("仅允许 HTTPS 或明确的本机回环地址。录音仅限本机。");
    }
};

struct Internet {
    HINTERNET value = nullptr;
    Internet() = default;
    Internet(const Internet&) = delete;
    Internet& operator=(const Internet&) = delete;
    ~Internet() { reset(); }
    void reset() {
        if (value) WinHttpCloseHandle(value);
        value = nullptr;
    }
};

// 每个请求有独立的回调上下文。取消只在调用线程发起，直到 HANDLE_CLOSING 才释放缓冲区。
struct Pending {
    Handle read{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Handle written{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Handle closed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic_bool failed = false;
    std::atomic<DWORD> size = 0;
    std::atomic<int> type = 0;
    std::array<char, 32768> data{};
    std::string payload;
    Internet handle;
    bool attached = false, websocket = false;

    static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD length) {
        if (!context) return;
        auto& op = *reinterpret_cast<Pending*>(context);
        switch (status) {
            case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
                SetEvent(op.closed.h);
                return;
            case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
                op.failed = true;
                SetEvent(op.written.h);
                SetEvent(op.read.h);
                return;
            case WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE:
                SetEvent(op.written.h);
                return;
            case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
                if (op.websocket) {
                    if (!info || length < sizeof(WINHTTP_WEB_SOCKET_STATUS)) {
                        op.failed = true;
                    } else {
                        auto s = static_cast<WINHTTP_WEB_SOCKET_STATUS*>(info);
                        op.type = s->eBufferType;
                        op.size = s->dwBytesTransferred;
                    }
                } else op.size = length;
                SetEvent(op.read.h);
                return;
            case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
            case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
                SetEvent(op.read.h);
                return;
        }
    }
    void attach(HINTERNET value, bool socket = false) {
        handle.value = value;
        require(value && read && written && closed);
        websocket = socket;
        auto context = reinterpret_cast<DWORD_PTR>(this);
        require(WinHttpSetOption(value, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) != FALSE);
        require(WinHttpSetStatusCallback(value, callback, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS |
            WINHTTP_CALLBACK_FLAG_HANDLES, 0) != WINHTTP_INVALID_STATUS_CALLBACK);
        attached = true;
    }
    void wait(ULONGLONG until, Flag flag, bool writing = false) {
        for (;;) {
            check(until, flag);
            require(!failed.load());
            const auto result = WaitForSingleObject(writing ? written.h : read.h, 25);
            if (result == WAIT_OBJECT_0) break;
            require(result == WAIT_TIMEOUT);
        }
        require(!failed.load());
        check(until, flag);
    }
    void close() {
        if (!handle.value) return;
        handle.reset();
        if (attached) WaitForSingleObject(closed.h, INFINITE);
    }
    ~Pending() { close(); }
};

struct Request {
    Internet owned_session, owned_connection;
    Pending op;
    DWORD status = 0;
    ULONGLONG until;
    Flag flag;

    Request(const Url& url, const Headers& headers, const std::string* body, ULONGLONG limit,
            Flag cancel, bool upgrade = false, HINTERNET shared_conn = nullptr) : until(limit), flag(cancel) {
        check(until, flag);
        HINTERNET conn = shared_conn;
        if (!conn) {
            owned_session.value = WinHttpOpen(L"Wingpin/1.3.23", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
            require(owned_session.value != nullptr);
            require(WinHttpSetTimeouts(owned_session.value, 10000, 10000, 30000, 90000) != FALSE);
            owned_connection.value = WinHttpConnect(owned_session.value, url.host.c_str(), url.port, 0);
            require(owned_connection.value != nullptr);
            conn = owned_connection.value;
        }
        HINTERNET request = WinHttpOpenRequest(conn, body ? L"POST" : L"GET", url.path.c_str(),
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, url.secure ? WINHTTP_FLAG_SECURE : 0);
        op.attach(request);
        DWORD disable = WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS;
        require(WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) != FALSE);
        if (upgrade) require(WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) != FALSE);
        for (const auto& [key, value] : headers) {
            require(!key.empty() && key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == key.npos &&
                    value.find_first_of("\0\r\n", 0, 3) == value.npos);
            const auto line = wide(key + ": " + value);
            require(WinHttpAddRequestHeaders(request, line.c_str(), static_cast<DWORD>(line.size()),
                                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE) != FALSE);
        }
        if (body) {
            require(body->size() < 64 * 1024 * 1024);
            op.payload = *body;
        }
        auto size = static_cast<DWORD>(op.payload.size());
        require(WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            size ? op.payload.data() : WINHTTP_NO_REQUEST_DATA, size, size, reinterpret_cast<DWORD_PTR>(&op)) != FALSE);
        op.wait(until, flag);
        require(WinHttpReceiveResponse(request, nullptr) != FALSE);
        op.wait(until, flag);
        DWORD n = sizeof(status);
        require(WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &n, WINHTTP_NO_HEADER_INDEX) != FALSE);
    }

    std::string header(DWORD id) const {
        std::wstring result(16384, L'\0');
        DWORD n = static_cast<DWORD>(result.size() * sizeof(wchar_t));
        if (!WinHttpQueryHeaders(op.handle.value, id, WINHTTP_HEADER_NAME_BY_INDEX, result.data(),
                                 &n, WINHTTP_NO_HEADER_INDEX)) return {};
        result.resize(n / sizeof(wchar_t));
        return utf8(result);
    }
    std::string_view read() {
        check(until, flag);
        require(WinHttpReadData(op.handle.value, op.data.data(), static_cast<DWORD>(op.data.size()), nullptr) != FALSE);
        op.wait(until, flag);
        require(op.size.load() <= op.data.size());
        return {op.data.data(), op.size.load()};
    }

    std::optional<std::string> bounded_body(size_t max) {
        std::string out;
        for (;;) {
            const auto bytes = read();
            if (bytes.empty()) break;
            if (bytes.size() > max - out.size()) return std::nullopt;
            out.append(bytes);
        }
        return out;
    }

    std::string all(size_t max = max_body) {
        auto body = bounded_body(max);
        if (!body) throw Error("服务响应过大。");
        return std::move(*body);
    }
};

http::Response rest(const std::string& url, const Headers& headers, const std::string* body,
                    double timeout, Flag flag = nullptr, bool local_audio = false) try {
    Request req(Url(url, local_audio), headers, body, deadline(timeout), flag);
    if (req.status < 200 || req.status >= 300)
        return {static_cast<long>(req.status), {}, "服务请求失败。"};
    return {static_cast<long>(req.status), req.all(local_audio ? 65536 : max_body), {}};
} catch (const Error& e) { return {0, {}, e.what()}; }
catch (...) { return {0, {}, "服务请求无效。"}; }

}  // namespace

bool allowed_url(const std::string& url, bool audio_only) {
    try { (void)Url(url, audio_only); return true; }
    catch (...) { return false; }
}

BoundedGet get_bounded(const std::string& url, const Headers& headers, double timeout,
                       size_t max_bytes, const std::atomic_bool* cancelled) try {
    Request req(Url(url), headers, nullptr, deadline(timeout), cancelled);
    const auto status = static_cast<long>(req.status);
    if (status < 200 || status >= 300) return {status, {}, false};
    auto body = req.bounded_body(std::min(max_bytes, max_body));
    if (!body) return {status, {}, true};
    return {status, std::move(*body), false};
} catch (...) { return {}; }

void live_loop(const std::string& url, const Headers& headers, const std::string& setup,
               const std::atomic_bool& cancelled, const std::function<void()>& ready,
               const std::function<std::string()>& next, const std::function<void(const std::string&)>& received) {
    Request req(Url(url), headers, nullptr, deadline(20), &cancelled, true);
    require(req.status == 101);
    Pending ws;
    ws.attach(WinHttpWebSocketCompleteUpgrade(req.op.handle.value, reinterpret_cast<DWORD_PTR>(&ws)), true);
    req.op.close();
    auto send = [&](std::string text) {
        require(!cancelled && text.size() <= 32 * 1024 * 1024);
        ws.payload = std::move(text);
        require(WinHttpWebSocketSend(ws.handle.value, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                    ws.payload.data(), static_cast<DWORD>(ws.payload.size())) == NO_ERROR);
        ws.wait(deadline(10), &cancelled, true);
    };
    send(setup);
    ready();
    std::string message;
    bool pending = false;
    while (!cancelled) {
        if (!pending) {
            require(WinHttpWebSocketReceive(ws.handle.value, ws.data.data(), static_cast<DWORD>(ws.data.size()),
                                            nullptr, nullptr) == NO_ERROR);
            pending = true;
        }
        const auto result = WaitForSingleObject(ws.read.h, 15);
        require(!ws.failed && result != WAIT_FAILED);
        if (result == WAIT_OBJECT_0) {
            pending = false;
            if (ws.type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) return;
            require(ws.size <= ws.data.size() && message.size() + ws.size <= max_body);
            message.append(ws.data.data(), ws.size);
            if (ws.type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
                ws.type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
                if (!cancelled) received(message);
                message.clear();
            }
        }
        if (auto data = next(); !data.empty()) send(std::move(data));
    }
}
}  // namespace ecu::win

namespace ecu::http {
using win::Headers;

struct SSESession::Impl {
    win::Internet session;
    win::Internet connection;
    std::wstring host;
    INTERNET_PORT port = 0;
    bool secure = false;

    HINTERNET connect(const win::Url& url) {
        if (!session.value) {
            session.value = WinHttpOpen(L"Wingpin/1.3.23", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
            win::require(session.value != nullptr);
            win::require(WinHttpSetTimeouts(session.value, 10000, 10000, 30000, 90000) != FALSE);
        }
        if (!connection.value || host != url.host || port != url.port || secure != url.secure) {
            connection.reset();
            connection.value = WinHttpConnect(session.value, url.host.c_str(), url.port, 0);
            win::require(connection.value != nullptr);
            host = url.host;
            port = url.port;
            secure = url.secure;
        }
        return connection.value;
    }
};

SSESession::SSESession() : impl_(std::make_unique<Impl>()) {}
SSESession::~SSESession() = default;

static long run_sse(HINTERNET shared_conn, const win::Url& parsed_url, const Headers& headers,
                    const std::string& body, double timeout,
                    const std::function<bool(const std::string&)>& on_line,
                    const std::atomic_bool* flag, std::string* error) {
    win::Request req(parsed_url, headers, &body, win::deadline(timeout), flag, false, shared_conn);
    if (req.status < 200 || req.status >= 300) {
        if (req.status == 400 && error) {
            const auto content = req.all(65536);
            for (auto key : {"max_completion_tokens", "temperature", "max_tokens", "detail", "reasoning_effort"})
                if (content.find(key) != content.npos) {
                    if (!error->empty()) error->push_back(',');
                    error->append(key);
                }
        }
        return static_cast<long>(req.status);
    }
    std::string carry;
    for (;;) {
        auto bytes = req.read();
        if (bytes.empty()) break;
        carry.append(bytes);
        if (carry.size() > 2 * 1024 * 1024) throw win::Error("流式消息超出大小限制。");
        size_t offset = 0;
        for (;;) {
            auto nl = carry.find('\n', offset);
            if (nl == carry.npos) break;
            auto line = carry.substr(offset, nl - offset);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            win::check(req.until, flag);
            if (on_line && !on_line(line)) return static_cast<long>(req.status);
            offset = nl + 1;
        }
        carry.erase(0, offset);
    }
    if (!carry.empty() && carry.back() == '\r') carry.pop_back();
    if (!carry.empty() && on_line) on_line(carry);
    return static_cast<long>(req.status);
}

long SSESession::post(const std::string& url, const Headers& headers, const std::string& body,
                      double timeout, const std::function<bool(const std::string&)>& on_line,
                      const std::atomic<bool>* flag, std::string* error) try {
    if (error) error->clear();
    win::Url parsed(url);
    return run_sse(impl_->connect(parsed), parsed, headers, body, timeout, on_line, flag, error);
} catch (const win::Error& e) {
    if (error) *error = e.what();
    return 0;
} catch (...) {
    if (error) *error = "模型流式请求失败。";
    return 0;
}

Response get_url(const std::string& url, const Headers& h, double timeout) {
    return win::rest(url, h, nullptr, timeout);
}
Response post_url(const std::string& url, const Headers& h, const std::string& body, double timeout) {
    return win::rest(url, h, &body, timeout);
}
Response post_local_audio(const std::string& url, const std::string& type, const std::string& body,
                          const std::atomic_bool* flag) {
    if (!win::allowed_url(url, true)) return {0, {}, "本机 Whisper 地址无效。"};
    return win::rest(url, {{"Content-Type", type}}, &body, 30, flag, true);
}

long post_sse_stream(const std::string& url, const Headers& headers, const std::string& body, double timeout,
                     const std::function<bool(const std::string&)>& on_line, const std::atomic_bool* flag,
                     std::string* error) try {
    if (error) error->clear();
    return run_sse(nullptr, win::Url(url), headers, body, timeout, on_line, flag, error);
} catch (const win::Error& e) {
    if (error) *error = e.what();
    return 0;
} catch (...) {
    if (error) *error = "模型流式请求失败。";
    return 0;
}

long download_file(const std::string& url, const Headers& headers, const std::string& dest,
                   double timeout, const std::function<void(uint64_t, uint64_t)>& progress,
                   const std::atomic_bool* flag, std::string* error) try {
    if (error) error->clear();
    const auto limit = win::deadline(timeout);
    std::string current = url;
    for (int i = 0; i < 5; ++i) {
        win::Url remote(current);
        win::require(remote.secure);
        win::Request req(remote, headers, nullptr, limit, flag);
        if (req.status >= 300 && req.status < 400) {
            // 仅接受公共模型仓库的无凭据 HTTPS 下载跳转。
            win::require(headers.empty() && (remote.host == L"huggingface.co" || remote.host.ends_with(L".huggingface.co") ||
                                            remote.host.ends_with(L".hf.co")));
            current = req.header(WINHTTP_QUERY_LOCATION);
            if (current.starts_with("/") && !current.starts_with("//")) current = "https://" + win::utf8(remote.host) + current;
            win::Url redirect(current);
            win::require(redirect.secure && (redirect.host == L"huggingface.co" ||
                         redirect.host.ends_with(L".huggingface.co") || redirect.host.ends_with(L".hf.co")));
            continue;
        }
        if (req.status != 200) return static_cast<long>(req.status);
        auto length = req.header(WINHTTP_QUERY_CONTENT_LENGTH);
        uint64_t expected = 0, total = 0;
        if (!length.empty()) {
            auto parsed = std::from_chars(length.data(), length.data() + length.size(), expected);
            win::require(parsed.ec == std::errc{} && parsed.ptr == length.data() + length.size());
        }
        constexpr uint64_t cap = 2ULL << 30;
        win::require(expected <= cap);
        win::PrivateSecurity security;
        win::Handle file(CreateFileW(win::wide(dest).c_str(), GENERIC_WRITE | DELETE, 0, &security.sa, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        win::require(static_cast<bool>(file));
        try {
            for (;;) {
                auto bytes = req.read();
                if (bytes.empty()) break;
                total += bytes.size();
                DWORD n = 0;
                win::require(total <= cap && (!expected || total <= expected) &&
                    WriteFile(file.h, bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr) && n == bytes.size());
                if (progress) progress(total, expected);
            }
            win::check(limit, flag);
            win::require(total && (!expected || total == expected) && FlushFileBuffers(file.h));
        } catch (...) {
            FILE_DISPOSITION_INFO del{TRUE};
            SetFileInformationByHandle(file.h, FileDispositionInfo, &del, sizeof(del));
            throw;
        }
        return 200;
    }
    throw win::Error("下载重定向次数过多。");
} catch (const win::Error& e) {
    if (error) *error = e.what();
    return 0;
} catch (...) {
    if (error) *error = "模型下载失败。";
    return 0;
}
}  // namespace ecu::http
