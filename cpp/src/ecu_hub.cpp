#include "ecu_hub.hpp"
#include "ecu_cli.hpp"
#include "ecu_commands.hpp"
#include "ecu_crypto.hpp"
#include "ecu_fast.hpp"
#include "ecu_safety.hpp"
#include "ecu_ws.hpp"

#ifdef _WIN32
#include "ecu_win.hpp"
#else
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

namespace ecu::hub {
namespace {

constexpr std::string_view kOwnerAppRole = "ex_c_use owner app\n";
constexpr std::string_view kOwnerBrainRole = "ex_c_use owner brain\n";
constexpr size_t kMaxRingFrames = 64;

bool crop_jpeg_roi(const std::string& raw_jpeg,
                   const std::vector<int>& rect,
                   int full_w,
                   int full_h,
                   std::string& out_raw,
                   int out_rect[4]) {
#ifdef _WIN32
    (void)raw_jpeg; (void)rect; (void)full_w; (void)full_h; (void)out_raw; (void)out_rect;
    return false;
#else
    if (raw_jpeg.empty() || rect.size() != 4 || rect[2] <= 0 || rect[3] <= 0 || full_w <= 0 || full_h <= 0) return false;
    const int margin = 16;
    const int x0 = std::clamp(rect[0] - margin, 0, full_w);
    const int y0 = std::clamp(rect[1] - margin, 0, full_h);
    const int x1 = std::clamp(rect[0] + rect[2] + margin, 0, full_w);
    const int y1 = std::clamp(rect[1] + rect[3] + margin, 0, full_h);
    const int cw = x1 - x0;
    const int ch = y1 - y0;
    if (cw <= 0 || ch <= 0) return false;
    const double area_ratio = (static_cast<double>(cw) * static_cast<double>(ch)) /
                              (static_cast<double>(full_w) * static_cast<double>(full_h));
    if (area_ratio >= 0.50) return false;

    CFDataRef in_data = CFDataCreateWithBytesNoCopy(
        kCFAllocatorDefault,
        reinterpret_cast<const UInt8*>(raw_jpeg.data()),
        static_cast<CFIndex>(raw_jpeg.size()),
        kCFAllocatorNull);
    if (!in_data) return false;
    CGImageSourceRef src = CGImageSourceCreateWithData(in_data, nullptr);
    CFRelease(in_data);
    if (!src) return false;
    CGImageRef full_img = CGImageSourceCreateImageAtIndex(src, 0, nullptr);
    CFRelease(src);
    if (!full_img) return false;

    const size_t img_w = CGImageGetWidth(full_img);
    const size_t img_h = CGImageGetHeight(full_img);
    if (img_w == 0 || img_h == 0) {
        CGImageRelease(full_img);
        return false;
    }
    const double sx = static_cast<double>(img_w) / static_cast<double>(full_w);
    const double sy = static_cast<double>(img_h) / static_cast<double>(full_h);
    const CGRect crop_rect = CGRectMake(
        std::floor(x0 * sx),
        std::floor(y0 * sy),
        std::max(1.0, std::ceil(cw * sx)),
        std::max(1.0, std::ceil(ch * sy)));
    CGImageRef cropped = CGImageCreateWithImageInRect(full_img, crop_rect);
    CGImageRelease(full_img);
    if (!cropped) return false;

    CFMutableDataRef out_data = CFDataCreateMutable(kCFAllocatorDefault, 0);
    if (!out_data) {
        CGImageRelease(cropped);
        return false;
    }
    CFStringRef jpeg_uti = CFSTR("public.jpeg");
    CGImageDestinationRef dest = CGImageDestinationCreateWithData(out_data, jpeg_uti, 1, nullptr);
    if (!dest) {
        CFRelease(out_data);
        CGImageRelease(cropped);
        return false;
    }
    double q = 0.70;
    CFNumberRef q_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &q);
    CFDictionaryRef opts = nullptr;
    if (q_num) {
        const void* keys[] = {kCGImageDestinationLossyCompressionQuality};
        const void* vals[] = {q_num};
        opts = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 1,
                                  &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFRelease(q_num);
    }
    CGImageDestinationAddImage(dest, cropped, opts);
    if (opts) CFRelease(opts);
    const bool ok = CGImageDestinationFinalize(dest);
    CFRelease(dest);
    CGImageRelease(cropped);
    if (!ok) {
        CFRelease(out_data);
        return false;
    }
    out_raw.assign(reinterpret_cast<const char*>(CFDataGetBytePtr(out_data)),
                   static_cast<size_t>(CFDataGetLength(out_data)));
    CFRelease(out_data);
    out_rect[0] = x0;
    out_rect[1] = y0;
    out_rect[2] = cw;
    out_rect[3] = ch;
    return !out_raw.empty();
#endif
}

std::string ax_element_key(const json::Value& el) {
    if (const auto* id = el.get("id"); id && id->is_string() && !id->as_string().empty()) {
        return id->as_string();
    }
    const std::string role = (el.get("role") && el.get("role")->is_string()) ? el.get("role")->as_string() : "AX";
    const int64_t n = (el.get("n") && el.get("n")->is_int()) ? el.get("n")->as_int() : 0;
    return role + ":" + std::to_string(n);
}

std::vector<json::Value> sanitize_ax_elements(const json::Value& raw_elements) {
    std::vector<json::Value> out;
    if (!raw_elements.is_array()) return out;
    for (const auto& item : raw_elements.as_array()) {
        if (!item.is_object()) continue;
        const std::string role = (item.get("role") && item.get("role")->is_string()) ? item.get("role")->as_string() : "";
        const std::string subrole = (item.get("subrole") && item.get("subrole")->is_string()) ? item.get("subrole")->as_string() : "";
        if (role == "AXSecureTextField" || subrole == "AXSecureTextField") {
            json::Value safe = json::Value::object();
            if (const auto* id = item.get("id"); id && id->is_string()) safe["id"] = id->as_string();
            if (const auto* n = item.get("n"); n && n->is_int()) safe["n"] = n->as_int();
            safe["role"] = "AXSecureTextField";
            safe["redacted"] = true;
            out.push_back(std::move(safe));
            continue;
        }
        json::Value safe = json::Value::object();
        for (const char* k : {"id", "role", "subrole", "title", "value", "label", "n", "x", "y", "w", "h", "enabled"}) {
            if (const auto* v = item.get(k)) safe[k] = *v;
        }
        out.push_back(std::move(safe));
    }
    return out;
}

json::Value compute_ax_diff(const std::vector<json::Value>& prev, const std::vector<json::Value>& next) {
    std::map<std::string, const json::Value*> pmap;
    std::map<std::string, const json::Value*> nmap;
    for (const auto& e : prev) pmap[ax_element_key(e)] = &e;
    for (const auto& e : next) nmap[ax_element_key(e)] = &e;

    json::Value added = json::Value::array();
    json::Value removed = json::Value::array();
    json::Value changed = json::Value::array();

    for (const auto& [k, nv] : nmap) {
        auto it = pmap.find(k);
        if (it == pmap.end()) {
            added.as_array().push_back(*nv);
            continue;
        }
        const auto* pv = it->second;
        if (nv->get("redacted") && nv->get("redacted")->as_bool()) continue;
        for (const char* f : {"title", "value", "label", "enabled", "x", "y", "w", "h"}) {
            const auto* a = pv->get(f);
            const auto* b = nv->get(f);
            const std::string sa = a ? ecu::json::dump(*a) : "";
            const std::string sb = b ? ecu::json::dump(*b) : "";
            if (sa != sb) {
                json::Value ch = json::Value::object();
                ch["id"] = k;
                if (const auto* r = nv->get("role"); r && r->is_string()) ch["role"] = r->as_string();
                ch["field"] = f;
                if (a) ch["from"] = *a;
                if (b) ch["to"] = *b;
                changed.as_array().push_back(std::move(ch));
            }
        }
    }
    for (const auto& [k, pv] : pmap) {
        if (!nmap.contains(k)) {
            json::Value rm = json::Value::object();
            rm["id"] = k;
            if (const auto* r = pv->get("role"); r && r->is_string()) rm["role"] = r->as_string();
            removed.as_array().push_back(std::move(rm));
        }
    }
    if (added.as_array().empty() && removed.as_array().empty() && changed.as_array().empty()) {
        return json::Value();
    }
    json::Value diff = json::Value::object();
    diff["added"] = std::move(added);
    diff["removed"] = std::move(removed);
    diff["changed"] = std::move(changed);
    return diff;
}

bool is_valid_nonce(std::string_view n) {
    if (n.size() < 32 || n.size() > 128) return false;
    for (unsigned char c : n) {
        if (!std::isalnum(c)) return false;
    }
    return true;
}

#ifndef _WIN32
std::string default_socket_path(int port) {
    const char* home = std::getenv("HOME");
    std::string dir = std::string(home ? home : "/tmp") + "/.ex-c-use";
    ::mkdir(dir.c_str(), 0700);
    return dir + "/control-" + std::to_string(port) + ".sock";
}
#endif

#ifdef _WIN32
int wait_readable(WSAPOLLFD* pfd, int timeout) {
    return WSAPoll(pfd, 1, timeout);
}
#else
int wait_readable(struct pollfd* pfd, int timeout) {
    return ::poll(pfd, 1, timeout);
}
#endif

double steady_now_s() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

uint64_t read_be64(const char* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | static_cast<uint8_t>(p[i]);
    return v;
}

uint32_t read_be32(const char* p) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(p[0])) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(p[1])) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(p[2])) << 8) |
           static_cast<uint32_t>(static_cast<uint8_t>(p[3]));
}

ecu::json::Value make_err(std::string_view msg) {
    ecu::json::Value v = ecu::json::Value::object();
    v["error"] = std::string(msg);
    return v;
}

ecu::json::Value make_val(ecu::json::Value inner) {
    ecu::json::Value v = ecu::json::Value::object();
    v["value"] = std::move(inner);
    return v;
}

}  // namespace

bool Hub::Session::send_envelope(std::string_view type, ecu::json::Value data,
                                 const std::function<bool()>& before_write) {
    ecu::json::Value env = ecu::json::Value::object();
    env["type"] = std::string(type);
    env["id"] = "evt_" + ecu::crypto::random_hex(10);
    if (!session_id.empty()) env["session"] = session_id;
    env["ts"] = steady_now_s();
    env["data"] = std::move(data);
    return send_ws_json(env, before_write);
}

bool Hub::Session::send_ws_json(const ecu::json::Value& msg, const std::function<bool()>& before_write) {
    if (!alive.load() || ws_fd == invalid_socket) return false;
    const std::string text = ecu::json::dump(msg);
    const std::string frame = ecu::ws::encode_frame(ecu::ws::Opcode::Text, text);
    std::lock_guard<std::mutex> lock(write_mu);
    // The socket may have been busy while a confirmation or target expired.
    // Do not take state_mu from this hook (write_mu is already held).
    return alive.load() && (!before_write || before_write()) && ecu::ws::send_all(ws_fd, frame);
}

std::optional<ecu::json::Value> Hub::Session::wait_reply(const std::string& id, int timeout_ms,
                                                        double* received_at, uint64_t* received_seq) {
    std::shared_ptr<PendingReply> slot;
    {
        std::lock_guard<std::mutex> lock(state_mu);
        auto it = pending.find(id);
        if (it == pending.end()) return std::nullopt;
        slot = it->second;
    }
    std::unique_lock<std::mutex> lock(state_mu);
    const bool ok = state_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
        return slot->ready || slot->cancelled || !alive.load();
    });
    pending.erase(id);
    if (!ok || !slot->ready || slot->cancelled) return std::nullopt;
    if (received_at) *received_at = slot->received_at;
    if (received_seq) *received_seq = slot->received_seq;
    return std::move(slot->value);
}

void Hub::Session::cancel_waits_locked() {
    reply.reset();
    for (auto& [_, slot] : pending) slot->cancelled = true;
    pending.clear();
    state_cv.notify_all();
}

void Hub::Session::cancel_audio_locked() {
    pcm.clear();
    audio_overflow = false;
    if (transcription) transcription->store(true);
    transcription.reset();
}

void Hub::Session::cancel_video_locked() {
    if (video_control) video_control->cancelled.store(true);
    video_control.reset();
}

bool Hub::Session::allows_input_locked(const std::string& route) const {
    if (route == "dry-run") return true;
    if (route == "drive" && !drive_consent) return false;
    if (automatic_input) return route == "background" || route == "drive";
    return route == mode && mode == configured_mode;
}

std::string Hub::Session::default_input_locked(const std::string& channel) const {
    if (automatic_input && drive_consent && !channel.empty() && drive_channel == channel) return "drive";
    return mode;
}

void Hub::Session::describe_input_locked(ecu::json::Value& out) const {
    if (!automatic_input) return;
    out["automatic_input"] = true;
    out["can_drive"] = drive_consent;
    out["capture"] = capture_mode;
    out["last_input"] = last_input;
}

void Hub::Session::reset_input_locked() {
    drive_channel.clear();
    if (automatic_input && reported_held.empty()) last_input = "background";
}

std::string Hub::Session::privacy_reason_locked() const {
    if (awaiting_fresh_frame) return "检查已通过，正在等待新的共享画面。";
    if (frames_held == "frame held: the focused field in a web page could not be checked")
        return "无法确认网页焦点是否在密码框内。请点击普通文本框或移出登录区域。";
    if (frames_held == "frame held: the web page is too large to check for password fields")
        return "页面内容过多，未能完成密码框检查。请点击普通文本框。";
    if (frames_held == "frame held: the web page shows no content to Accessibility")
        return "网页未向辅助功能提供内容，无法检查密码框。请切换页面。";
    if (frames_held == "frame held: focused password field has no bounds")
        return "无法遮盖当前密码框。请手动完成输入并移开焦点。";
    if (frames_held == "frame held: Accessibility is off, so password fields cannot be hidden")
        return "请在系统设置中为 Wingpin 开启辅助功能权限。";
    return "无法确认当前输入框是否安全。请将焦点移到普通文本框。";
}

void Hub::Session::update_privacy_locked(const ecu::json::Value& state) {
    // Swift omits nil optionals from a complete ClientState. Never treat
    // partial key/consent updates as evidence that capture has resumed.
    const auto* field = state.get("frames_held");
    std::string next;
    if (field && !field->is_null()) {
        next = field->is_string() && !field->as_string().empty() && field->as_string().size() <= 800
            ? field->as_string() : "unknown";
    } else {
        if (frames_held.empty() || state.contains("frames_held_since")) return;
        if (!field) {  // Also accept the legacy explicit null.
            const auto* keys = state.get("held");
            const auto* pointer = state.get("pointer");
            if (!keys || !keys->is_array() || !pointer || !pointer->is_object()) return;
            for (const auto& k : keys->as_array()) if (!k.is_string()) return;
            for (const char* axis : {"x", "y"}) {
                const auto* n = pointer->get(axis);
                if (!n || !n->is_number() || !std::isfinite(n->as_double())) return;
            }
        }
    }
    if (next == frames_held) return;
    frames_held = std::move(next);
    awaiting_fresh_frame = frames_held.empty();
    ++hold_generation;
    cancel_video_locked();
    drive_channel.clear();
    guide_table.clear();
    invalidate_tables_locked();
    last_ax_table.clear();
    last_ax_elements.clear();
    last_ax_diff = json::Value();
    last_ax_hold_gen = -1;
    if (!frames_held.empty()) cancel_waits_locked();
    ring.clear();
    ++geometry_generation;
    geometry_pending = true;
    meta_dims.clear();
    meta_changed_rect.clear();
    meta_display.clear();
    meta_captured.clear();
    state_cv.notify_all();
}

void Hub::Session::note_geometry_locked(const FrameEntry& frame) {
    const bool complete = frame.width > 0 && frame.height > 0;
    const bool newest = !ring.empty() && ring.back().seq == frame.seq;
    // Both binary-first and metadata-first are supported. A late older
    // metadata record can invalidate a plan but cannot replace current geometry.
    if (complete && (geometry_width != frame.width || geometry_height != frame.height ||
                     geometry_display != frame.display)) {
        ++geometry_generation;
        if (newest) {
            geometry_width = frame.width;
            geometry_height = frame.height;
            geometry_display = frame.display;
        }
    }
    if (newest) geometry_pending = !complete;
}

void Hub::Session::resume_if_ready_locked() {
    if (!awaiting_fresh_frame || ring.empty()) return;
    const auto& frame = ring.back();
    if (frame.hold_generation == hold_generation && frame.width > 0 && frame.height > 0 &&
        !frame.raw_jpeg.empty()) {
        awaiting_fresh_frame = false;
    }
}

bool Hub::Session::video_frame_compatible_locked(uint64_t expected) const {
    if (ring.empty() || privacy_blocked_locked()) return false;
#ifdef _WIN32
    if (ring.back().width <= 0 || ring.back().height <= 0) return false;
#endif
    if (ring.back().seq == expected) return ring.back().hold_generation == hold_generation;
    auto target = ring.end();
    for (auto it = ring.rbegin(); it != ring.rend(); ++it) {
        if (it->seq == expected) {
            target = std::prev(it.base());
            break;
        }
    }
    if (target == ring.end() || target->hold_generation != hold_generation ||
        target->width <= 0 || target->height <= 0) {
        return false;
    }
    for (auto it = target; it != ring.end(); ++it) {
        if (it->hold_generation != hold_generation) return false;
#ifdef _WIN32
        if (it->width <= 0 || it->height <= 0 || it->display != target->display) return false;
#endif
        if (it->width > 0 && it->height > 0) {
            if (it->width != target->width || it->height != target->height) return false;
            if (!target->display.empty() && !it->display.empty() && it->display != target->display) {
                return false;
            }
        }
    }
    return true;
}

// Own all jobs that reference Hub. Shutdown interrupts even a bound, idle Unix
// connection and waits for in-flight decoding before destroying the runtime.
#ifndef _WIN32
void Hub::launch(std::function<void()> job, int fd) {
    std::lock_guard lock(workers_mu_);
    if (!running_.load()) {
        if (fd >= 0) ::close(fd);
        return;
    }
    std::erase_if(workers_, [](auto& worker) {
        return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
    if (fd >= 0) client_fds_.insert(fd);
    workers_.push_back(std::async(std::launch::async, [this, fd, work = std::move(job)] {
        try { work(); } catch (...) { std::cerr << "本地会话工作已中止。\n"; }
        if (fd >= 0) {
            std::lock_guard lock(workers_mu_);
            client_fds_.erase(fd);
            ::close(fd);
        }
    }));
}
#endif
Hub::Hub(HubConfig cfg) : cfg_(std::move(cfg)) {}

Hub::~Hub() {
    stop();
}

std::string Hub::next_cmd_id(Session& s) {
    std::lock_guard<std::mutex> lock(s.state_mu);
    ++s.cmd_counter;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "c_%012lld", static_cast<long long>(s.cmd_counter));
    return std::string(buf);
}

std::string Hub::verify_owner_proof(ecu::json::Value& data) {
    std::string nonce;
    std::string presented;
    if (auto* n = data.get("owner_nonce"); n && n->is_string()) nonce = n->as_string();
    if (auto* p = data.get("owner_proof"); p && p->is_string()) presented = p->as_string();
    data.as_object().erase("owner_nonce");
    data.as_object().erase("owner_proof");
    data.as_object().erase("owner_token");
    if (cfg_.owner_token.empty() || !is_valid_nonce(nonce) || presented.empty()) return {};
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (used_nonces_.contains(nonce)) return {};
    }
    const std::string expected = ecu::crypto::hmac_sha256_hex(
        cfg_.owner_token, std::string(kOwnerAppRole) + nonce);
    if (!ecu::crypto::constant_time_equal(presented, expected)) return {};
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!used_nonces_.insert(nonce).second) return {};
    }
    return ecu::crypto::hmac_sha256_hex(
        cfg_.owner_token, std::string(kOwnerBrainRole) + nonce);
}

#ifndef _WIN32
void Hub::write_endpoint_marker() {
    if (cfg_.owner_token.empty()) return;
    struct stat st{};
    if (::stat(socket_path_.c_str(), &st) != 0) return;
    const size_t slash = socket_path_.rfind('/');
    if (slash == std::string::npos) return;
    marker_path_ = socket_path_.substr(0, slash) + "/app-endpoint";
    marker_value_ = std::to_string(bound_port_.load()) + " " + std::to_string(static_cast<unsigned long long>(st.st_ino));
    const std::string tmp = marker_path_ + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::out | std::ios::trunc);
        f << marker_value_;
    }
    ::chmod(tmp.c_str(), 0600);
    ::rename(tmp.c_str(), marker_path_.c_str());
}

void Hub::remove_endpoint_marker() {
    if (marker_path_.empty()) return;
    std::ifstream f(marker_path_);
    std::string cur;
    std::getline(f, cur);
    if (cur == marker_value_) ::unlink(marker_path_.c_str());
}

bool Hub::start(std::string* error_out) {
    if (running_.load()) return true;

    // 1. TCP WebSocket listener
    ws_listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (ws_listen_fd_ < 0) {
        if (error_out) *error_out = "failed to create TCP socket";
        return false;
    }
    int opt = 1;
    ::setsockopt(ws_listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(cfg_.port));
    if (::inet_pton(AF_INET, cfg_.host.c_str(), &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
    if (::bind(ws_listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(ws_listen_fd_, 16) != 0) {
        if (error_out) *error_out = "failed to bind TCP WebSocket port";
        ::close(ws_listen_fd_);
        ws_listen_fd_ = -1;
        return false;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(ws_listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        bound_port_.store(ntohs(addr.sin_port));
    }

    // 端口 0 由系统分配。控制地址与发布的端口必须始终一致。
    socket_path_ = cfg_.socket_path.empty() ? default_socket_path(bound_port_.load()) : cfg_.socket_path;
    // 2. Unix Domain Socket listener
    ::unlink(socket_path_.c_str());
    unix_listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (unix_listen_fd_ < 0) {
        if (error_out) *error_out = "failed to create Unix socket";
        ::close(ws_listen_fd_);
        ws_listen_fd_ = -1;
        return false;
    }
    sockaddr_un uaddr{};
    uaddr.sun_family = AF_UNIX;
    if (socket_path_.size() >= sizeof(uaddr.sun_path)) {
        if (error_out) *error_out = "Unix socket path too long";
        ::close(unix_listen_fd_);
        ::close(ws_listen_fd_);
        unix_listen_fd_ = ws_listen_fd_ = -1;
        return false;
    }
    std::strncpy(uaddr.sun_path, socket_path_.c_str(), sizeof(uaddr.sun_path) - 1);
    if (::bind(unix_listen_fd_, reinterpret_cast<sockaddr*>(&uaddr), sizeof(uaddr)) != 0 ||
        ::listen(unix_listen_fd_, 32) != 0) {
        if (error_out) *error_out = "failed to bind Unix socket";
        ::close(unix_listen_fd_);
        ::close(ws_listen_fd_);
        unix_listen_fd_ = ws_listen_fd_ = -1;
        return false;
    }
    ::chmod(socket_path_.c_str(), 0600);

    write_endpoint_marker();
    if (!cfg_.ready_file.empty() && !cfg_.owner_token.empty()) {
        int rfd = ::open(cfg_.ready_file.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (rfd >= 0) ::close(rfd);
    }

    running_.store(true);
    std::cerr << "ecu-hub listening on ws://" << cfg_.host << ":" << bound_port_.load()
              << "/v1/session sock=" << socket_path_ << "\n" << std::flush;
    ws_thread_ = std::thread([this] { ws_accept_loop(); });
    unix_thread_ = std::thread([this] { unix_accept_loop(); });
    return true;
}

void Hub::stop() {
    if (!running_.exchange(false)) return;
    if (ws_listen_fd_ >= 0) {
        ::shutdown(ws_listen_fd_, SHUT_RDWR);
        ::close(ws_listen_fd_);
        ws_listen_fd_ = -1;
    }
    if (unix_listen_fd_ >= 0) {
        ::shutdown(unix_listen_fd_, SHUT_RDWR);
        ::close(unix_listen_fd_);
        unix_listen_fd_ = -1;
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (active_session_) {
            active_session_->alive.store(false);
            if (active_session_->ws_fd >= 0) ::shutdown(active_session_->ws_fd, SHUT_RDWR);
            active_session_->state_cv.notify_all();
        }
    }
    if (ws_thread_.joinable()) ws_thread_.join();
    if (unix_thread_.joinable()) unix_thread_.join();
    std::vector<std::future<void>> workers;
    {
        std::lock_guard lock(workers_mu_);
        for (int fd : client_fds_) ::shutdown(fd, SHUT_RDWR);
        workers.swap(workers_);
    }
    for (auto& worker : workers) worker.wait();
    remove_endpoint_marker();
    ::unlink(socket_path_.c_str());
}

void Hub::ws_accept_loop() {
    while (running_.load()) {
        int fd = ::accept(ws_listen_fd_, nullptr, nullptr);
        if (fd < 0) {
            if (!running_.load()) break;
            continue;
        }
        launch([this, fd] { handle_ws_client(fd); }, fd);
    }
}

void Hub::unix_accept_loop() {
    while (running_.load()) {
        int fd = ::accept(unix_listen_fd_, nullptr, nullptr);
        if (fd < 0) {
            if (!running_.load()) break;
            continue;
        }
        launch([this, fd] { handle_unix_client(fd); }, fd);
    }
}
#endif
void Hub::handle_ws_client(Socket fd) {
    // Ignore SIGPIPE on accepted sockets (macOS)
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    // Read HTTP Upgrade request
    std::string req_buf;
    char buf[4096];
    while (req_buf.find("\r\n\r\n") == std::string::npos) {
        struct pollfd pfd{fd, POLLIN, 0};
        if (wait_readable(&pfd, 5000) <= 0) {
            return;
        }
        auto n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            return;
        }
        req_buf.append(buf, static_cast<size_t>(n));
        if (req_buf.size() > 16384) {
            return;
        }
    }

    auto hs = ecu::ws::build_server_handshake(req_buf);
    if (!hs.ok) {
        std::cerr << "ecu-hub ws handshake failed\n" << std::flush;
        const std::string close_resp = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
        ecu::ws::send_all(fd, close_resp);
        return;
    }
    if (!ecu::ws::send_all(fd, hs.response)) {
        return;
    }
    if (hs.path != "/v1/session") {
        // Match BrainProcess.probe: upgrade then close with 1008 "expected /v1/session".
        std::string close_payload;
        close_payload.push_back(static_cast<char>((1008 >> 8) & 0xFF));
        close_payload.push_back(static_cast<char>(1008 & 0xFF));
        close_payload.append("expected /v1/session");
        ecu::ws::send_all(fd, ecu::ws::encode_frame(ecu::ws::Opcode::Close, close_payload));
#ifdef _WIN32
        ::shutdown(fd, SD_BOTH);
#else
        ::shutdown(fd, SHUT_RDWR);
#endif
        return;
    }

    ecu::ws::FrameDecoder decoder;
    const size_t hdr_end = req_buf.find("\r\n\r\n") + 4;
    if (hdr_end < req_buf.size()) {
        decoder.feed(req_buf.data() + hdr_end, req_buf.size() - hdr_end);
    }

    auto session = std::make_shared<Session>();
    session->ws_fd = fd;
#ifdef _WIN32
    session->awaiting_fresh_frame = true;
    const auto authenticate_by = std::chrono::steady_clock::now() + std::chrono::seconds(5);
#endif
    session->session_id = "s_" + ecu::crypto::random_hex(16);

    bool created = false;
    char recv_buf[65536];

    auto process_frames = [&]() -> bool {
        while (auto frame = decoder.next_frame()) {
#ifdef _WIN32
            if (!session->alive.load()) return false;
#endif
            if (frame->opcode == ecu::ws::Opcode::Close) {
                std::cerr << "ecu-hub ws received close frame\n" << std::flush;
                return false;
            }
            if (frame->opcode == ecu::ws::Opcode::Ping) {
                const std::string pong = ecu::ws::encode_frame(ecu::ws::Opcode::Pong, frame->payload);
                std::lock_guard<std::mutex> lock(session->write_mu);
                ecu::ws::send_all(fd, pong);
                continue;
            }
            if (frame->opcode == ecu::ws::Opcode::Pong) continue;

            if (!created) {
                if (frame->opcode != ecu::ws::Opcode::Text) {
                    std::cerr << "ecu-hub closed before session.create: non-text frame\n" << std::flush;
                    return false;
                }
                auto parsed = ecu::json::parse(frame->payload);
                if (!parsed || !parsed->is_object()) {
                    std::cerr << "ecu-hub closed: invalid session.create JSON\n" << std::flush;
                    return false;
                }
                auto* type = parsed->get("type");
                auto* data = parsed->get_mut("data");
                if (!type || type->as_string_or("") != "session.create" || !data || !data->is_object()) {
                    std::cerr << "ecu-hub closed: expected session.create envelope\n" << std::flush;
                    return false;
                }

                std::string proof = verify_owner_proof(*data);
                if (!cfg_.owner_token.empty() && proof.empty()) {
                    std::cerr << "ecu-hub closed: owner proof rejected\n" << std::flush;
                    return false;
                }
                session->owner = !proof.empty();
                session->owner_proof = std::move(proof);
                session->mode = data->get("mode") ? data->get("mode")->as_string_or("background") : "background";
                session->configured_mode = session->mode;
                session->last_input = session->mode;
                session->drive_consent = data->get("drive_consent") && data->get("drive_consent")->as_bool();
                if (const auto* conf = data->get("confirmations"); conf && conf->is_bool()) {
                    if (conf->as_bool()) {
                        session->confirmations = true;
                    } else if (session->owner) {
                        // Only the owning app that started the hub may disable confirmations.
                        session->confirmations = false;
                    }
                }
                if (session->owner) {
                    if (const auto* mr = data->get("max_consecutive_refusals"); mr && mr->is_int()) {
                        session->max_consecutive_refusals =
                            ecu::planner::clamp_max_consecutive_refusals(mr->as_int());
                    }
                }
                if (const auto* cap = data->get("capture"); cap && cap->is_string()) {
                    session->capture_mode = cap->as_string();
                } else if (data->get("target_app") && data->get("target_app")->is_string() &&
                           !data->get("target_app")->as_string().empty()) {
                    session->capture_mode = "app";
                }
                if (const auto* plat = data->get("platform"); plat && plat->is_string()) {
                    session->platform = plat->as_string();
                }
                if (const auto* caps = data->get("capabilities"); caps && caps->is_array()) {
                    for (const auto& item : caps->as_array()) {
                        if (item.is_string()) session->capabilities.insert(item.as_string());
                    }
                }
                if (auto* t = data->get("target_app"); t && t->is_string()) session->target_app = t->as_string();

#ifdef _WIN32
                const auto* modes = data->get("modes");
                if (!data->get("mode") || !data->get("mode")->is_string() || !modes || !modes->is_array() ||
                    !std::any_of(modes->as_array().begin(), modes->as_array().end(), [&](const auto& m) {
                        return m.is_string() && m.as_string() == session->mode;
                    })) return false;
                std::unique_lock admission(mu_);
                if (active_session_ && active_session_->alive.load()) return false;
                const bool window_scope = session->capture_mode == "app" &&
                    session->target_app.find_first_not_of(" \r\n\t") != std::string::npos;
                const bool display_scope = cfg_.display_allowed && session->owner &&
                    session->capture_mode == "screen" && session->target_app.empty() &&
                    (session->mode == "drive" || session->mode == "dry-run" || session->mode == "guide");
                if ((data->contains("capture") && !data->get("capture")->is_string()) ||
                    (!window_scope && !display_scope) ||
                    session->platform != "windows" ||
                    (session->mode != "background" && session->mode != "dry-run" &&
                     session->mode != "guide" && session->mode != "drive")) return false;
                session->confirmations = true;
                if (!cfg_.drive_allowed) session->drive_consent = false;
                if (session->mode == "drive" && !session->drive_consent) return false;
#endif
                if (session->mode == "background" && session->drive_consent &&
                    session->capabilities.contains("input.auto")) {
                    if (const auto* modes = data->get("modes"); modes && modes->is_array()) {
                        bool background = false, drive = false;
                        for (const auto& m : modes->as_array()) {
                            if (!m.is_string()) continue;
                            if (m.as_string() == "background") background = true;
                            if (m.as_string() == "drive") drive = true;
                        }
                        session->automatic_input = background && drive;
                    }
                }

                ecu::json::Value rdata = ecu::json::Value::object();
                rdata["session"] = session->session_id;
                rdata["brain"] = "ex_c_use_cpp/1.3.23";
                rdata["provider"] = cfg_.provider;
                if (session->automatic_input) rdata["automatic_input"] = true;
                rdata["decider"] = "local:";
                // Built-in speech stays local unless cloud streaming is started via live.start.
                rdata["voice_local"] = true;
                rdata["live_allowed"] = cfg_.allows_live();
                if (!cfg_.stt.empty()) rdata["stt"] = cfg_.stt;
                if (!session->owner_proof.empty()) rdata["owner_proof"] = session->owner_proof;
                if (!session->send_envelope("session.created", std::move(rdata))) {
                    std::cerr << "ecu-hub closed: failed sending session.created\n" << std::flush;
                    return false;
                }

                ecu::live::LiveCallbacks lcb;
                std::weak_ptr<Session> wsess = session;
                lcb.emit = [wsess](const std::string& ev_type, const ecu::json::Value& ev_data) {
                    if (auto sp = wsess.lock(); sp && sp->alive.load()) {
                        sp->send_envelope(ev_type, ev_data);
                    }
                };
                lcb.voice = [wsess, seq = uint32_t{0}](const uint8_t* pcm, size_t bytes) mutable {
                    auto sp = wsess.lock();
                    if (!sp || !sp->alive.load() || !bytes || bytes % 2) return;
                    std::string payload(13, '\0');
                    payload[0] = 0x03;
                    const auto ts = std::bit_cast<uint64_t>(steady_now_s());
                    for (int i = 0; i < 8; ++i) payload[1 + i] = static_cast<char>(ts >> (56 - 8 * i));
                    for (int i = 0; i < 4; ++i) payload[9 + i] = static_cast<char>(seq >> (24 - 8 * i));
                    ++seq;
                    payload.append(reinterpret_cast<const char*>(pcm), bytes);
                    const auto frame = ecu::ws::encode_frame(ecu::ws::Opcode::Binary, payload);
                    std::lock_guard lock(sp->write_mu);
                    if (sp->alive.load()) ecu::ws::send_all(sp->ws_fd, frame);
                };
                lcb.privacy_held = [wsess]() {
                    if (auto sp = wsess.lock()) {
                        std::lock_guard<std::mutex> lock(sp->state_mu);
                        return !sp->alive.load() || sp->privacy_blocked_locked();
                    }
                    return true;
                };
                lcb.latest_jpeg_b64 = [wsess]() -> std::string {
                    if (auto sp = wsess.lock()) {
                        std::lock_guard<std::mutex> lock(sp->state_mu);
                        if (!sp->privacy_blocked_locked() && !sp->ring.empty()) return sp->ring.back().jpeg_b64;
                    }
                    return {};
                };
                session->live = std::make_unique<ecu::live::LiveController>(std::move(lcb));

#ifdef _WIN32
                active_session_ = session;
                admission.unlock();
#else
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    active_session_ = session;
                }
#endif
                created = true;
                std::cerr << "ecu-hub session created mode=" << session->configured_mode
                          << " owner=" << (session->owner ? "true" : "false") << "\n" << std::flush;
                continue;
            }

            if (frame->opcode == ecu::ws::Opcode::Text) {
                handle_ws_text(session, frame->payload);
            } else if (frame->opcode == ecu::ws::Opcode::Binary) {
                handle_ws_binary(session, frame->payload);
            }
        }
        return true;
    };

    if (process_frames()) {
        while (running_.load() && session->alive.load()) {
#ifdef _WIN32
            if (!created && std::chrono::steady_clock::now() >= authenticate_by) break;
#endif
            struct pollfd pfd{fd, POLLIN, 0};
            int rc = wait_readable(&pfd, 500);
            if (rc == 0) continue;
            if (rc < 0) break;
            auto n = ::recv(fd, recv_buf, sizeof(recv_buf), 0);
#ifdef _WIN32
            if (n < 0 && WSAGetLastError() == WSAEINTR) continue;
#else
            if (n < 0 && errno == EINTR) continue;
#endif
            if (n <= 0) {
                std::cerr << "ecu-hub ws recv closed n=" << n << " errno=" << errno << "\n" << std::flush;
                break;
            }
            if (!decoder.feed(recv_buf, static_cast<size_t>(n))) {
                std::cerr << "ecu-hub ws decoder feed overflow\n" << std::flush;
                break;
            }
            if (!process_frames()) break;
        }
    }

    session->alive.store(false);
    {
        std::lock_guard lock(session->state_mu);
        session->cancel_audio_locked();
        session->cancel_video_locked();
        session->cancel_waits_locked();
    }
    { std::lock_guard lock(session->write_mu); }  // no writes after fd recycling
    if (session->live) session->live->stop(false);
    stop_active_tasks(session, "stopped");
    session->state_cv.notify_all();
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (active_session_.get() == session.get()) active_session_.reset();
    }
}

void Hub::handle_ws_text(const std::shared_ptr<Session>& s, std::string_view text) {
    auto msg = ecu::json::parse(text);
    if (!msg || !msg->is_object()) return;
    const auto* type_v = msg->get("type");
    if (!type_v || !type_v->is_string()) return;
    const std::string& type = type_v->as_string();
    const auto* data = msg->get("data");

    if (type == "computer.command.results" && data && data->is_object()) {
        const double received_at = steady_now_s();
        const auto* results = data->get("results");
        if (!results || !results->is_array()) return;
        std::lock_guard<std::mutex> lock(s->state_mu);
        for (const auto& item : results->as_array()) {
            if (!item.is_object()) continue;
            auto* id = item.get("cmd_id");
            if (!id || !id->is_string()) continue;
            auto it = s->pending.find(id->as_string());
            if (it != s->pending.end() && !it->second->input_mode.empty() && !it->second->ready &&
                item.get("ok") && item.get("ok")->is_bool()) {
                if (s->automatic_input) {
                    if (const auto* observed = item.get("observed"); observed && observed->is_object()) {
                        if (const auto* keys = observed->get("held"); keys && keys->is_array()) {
                            std::set<std::string> held;
                            for (const auto& k : keys->as_array()) {
                                if (k.is_string()) held.insert(ecu::safety::normalize_reported_key(k.as_string()));
                            }
                            s->reported_held = std::move(held);
                        }
                    }
                }
                if (s->automatic_input && item.get("ok")->as_bool()) {
                    s->last_input = it->second->input_mode;
                }
                it->second->value = item;
                it->second->received_at = received_at;
                if (!s->ring.empty()) it->second->received_seq = s->ring.back().seq;
                it->second->ready = true;
            }
        }
        s->state_cv.notify_all();
    } else if (type == "media.frame.meta" && data && data->is_object()) {
        const auto* seq_v = data->get("seq");
        if (!seq_v) return;
#ifdef _WIN32
        auto valid_dimension = [](const json::Value* n) {
            return n && n->is_int() && n->as_int() > 0 && n->as_int() <= 16384;
        };
        if (!seq_v->is_int() || seq_v->as_int() < 1 || seq_v->as_int() > UINT32_MAX ||
            !valid_dimension(data->get("width")) || !valid_dimension(data->get("height"))) return;
#endif
        const uint64_t seq = static_cast<uint64_t>(seq_v->as_int());
        const int w = data->get("width") ? static_cast<int>(data->get("width")->as_int()) : 0;
        const int h = data->get("height") ? static_cast<int>(data->get("height")->as_int()) : 0;
        // A same-size crop can move on the same display. Compare the complete
        // coordinate mapping, excluding changing contents and capture timestamps.
        ecu::json::Value geometry = ecu::json::Value::object();
        for (const auto* key : {"display", "scale", "region"}) {
            if (const auto* field = data->get(key)) geometry[key] = *field;
        }
        const std::string disp = geometry.as_object().empty() ? "" : ecu::json::dump(geometry);
        std::lock_guard<std::mutex> lock(s->state_mu);
        if (!s->frames_held.empty()) return;
        if (w > 0 && h > 0) s->meta_dims[seq] = {w, h};
        if (!disp.empty()) s->meta_display[seq] = disp;
        std::vector<int> crect;
        if (const auto* cr = data->get("changed_rect"); cr && cr->is_array() && cr->as_array().size() == 4) {
            bool valid = true;
            for (const auto& v : cr->as_array()) {
                if (!v.is_int()) { valid = false; break; }
                crect.push_back(static_cast<int>(v.as_int()));
            }
            if (valid && crect[0] >= 0 && crect[1] >= 0 && crect[2] > 0 && crect[3] > 0) {
                s->meta_changed_rect[seq] = crect;
            } else {
                crect.clear();
            }
        }
        const auto* captured = data->get("captured");
        if (captured && captured->is_number() && captured->as_double() >= 0)
            s->meta_captured[seq] = captured->as_double();
        while (s->meta_captured.size() > 96) s->meta_captured.erase(s->meta_captured.begin());
        while (s->meta_dims.size() > 96) s->meta_dims.erase(s->meta_dims.begin());
        while (s->meta_display.size() > 96) s->meta_display.erase(s->meta_display.begin());
        while (s->meta_changed_rect.size() > 96) s->meta_changed_rect.erase(s->meta_changed_rect.begin());
        for (auto& f : s->ring) {
            if (f.seq == seq) {
                if (w > 0 && h > 0) { f.width = w; f.height = h; }
                if (!disp.empty()) f.display = disp;
                if (!crect.empty()) f.changed_rect = crect;
                if (const auto it = s->meta_captured.find(seq); it != s->meta_captured.end())
                    f.captured = std::min(f.captured, it->second);
                s->note_geometry_locked(f);
                break;
            }
        }
        s->resume_if_ready_locked();
        s->state_cv.notify_all();
    } else if (type == "client.state" && data && data->is_object()) {
#ifdef _WIN32
        std::lock_guard transition(s->transition_mu);
        std::unique_lock lock(s->state_mu);
        const auto prior_hold = s->hold_generation;
#else
        std::unique_lock lock(s->state_mu);
        const auto prior_hold = s->hold_generation;
#endif
        if (auto* st = data->get("label"); st && st->is_string()) s->status = st->as_string();
        if (auto* dc = data->get("drive_consent"); dc && dc->is_bool()) {
#ifdef _WIN32
            // 初次握手未授权或已撤销时，普通状态包不能恢复前台输入。
            if (s->capture_mode == "screen" && s->drive_consent && !dc->as_bool())
                s->display_drive_revocation = "display_control_revoked";
            s->drive_consent = s->drive_consent && cfg_.drive_allowed && dc->as_bool();
#else
            s->drive_consent = dc->as_bool();
#endif
            if (!s->drive_consent) {
                s->drive_channel.clear();
                s->automatic_input = false; // Re-enabling requires a new handshake.
            }
        }
        if (const auto* held = data->get("held"); held && held->is_array()) {
            std::set<std::string> next_held_keys;
            for (const auto& item : held->as_array()) {
                if (item.is_string()) {
                    next_held_keys.insert(ecu::safety::normalize_reported_key(item.as_string()));
                }
            }
            s->reported_held = std::move(next_held_keys);
        }
        if (data->contains("ax_focus")) {
            const auto* af = data->get("ax_focus");
            if (af && af->is_object()) {
                if (const auto* ft = af->get("title"); ft && ft->is_string()) {
                    s->ax_focus_title = ft->as_string();
                } else if (const auto* fl = af->get("label"); fl && fl->is_string()) {
                    s->ax_focus_title = fl->as_string();
                } else {
                    s->ax_focus_title.clear();
                }
            } else {
                s->ax_focus_title.clear();
            }
        }
        s->update_privacy_locked(*data);
        const bool changed = prior_hold != s->hold_generation;
#ifdef _WIN32
        const bool held_now = changed && !s->frames_held.empty();
        if (held_now) {
            s->cancel_audio_locked();
            s->safety.reset();
            // Failure to obtain a frame does not change the authorized display.
            // The transition above invalidates previous frames and pending actions.
            constexpr std::string_view frame_only[] = {"display_window_enumeration_failed",
                "display_window_privacy_check_failed", "display_windows_changed_before_capture",
                "display_window_or_mask_changed", "display_capture_failed", "display_jpeg_failed",
                "display_pre_capture_window_enumeration_failed", "display_post_capture_window_enumeration_failed",
                "display_post_mask_window_enumeration_failed", "display_post_capture_window_privacy_check_failed",
                "display_pre_capture_window_members_changed", "display_post_capture_window_members_changed",
                "display_post_mask_window_members_changed", "display_pre_capture_window_identity_changed",
                "display_post_capture_window_identity_changed", "display_post_mask_window_identity_changed",
                "display_pre_capture_window_geometry_changed", "display_post_capture_window_geometry_changed",
                "display_post_mask_window_geometry_changed", "display_window_validation_failed",
                "display_window_masks_changed"};
            const bool display_frame_hold = cfg_.display_allowed && s->owner && s->capture_mode == "screen" &&
                std::ranges::find(frame_only, s->frames_held) != std::end(frame_only);
            if (!display_frame_hold) {
                if (s->capture_mode == "screen" && s->drive_consent) {
                    const auto& reason = s->frames_held;
                    s->display_drive_revocation = reason.size() <= 80 && reason.starts_with("display_") &&
                        reason.find_first_not_of("abcdefghijklmnopqrstuvwxyz_") == std::string::npos
                        ? reason : "display_privacy_hold";
                }
                s->drive_consent = false;
            }
            s->automatic_input = false;
        }
#endif
        // Live completion callbacks check the privacy gate under state_mu.
        // Release it before entering the controller to avoid a lock inversion.
        lock.unlock();
        if (changed && s->live) {
#ifdef _WIN32
            if (held_now) s->live->stop(true, "隐私保护已暂停实时协作。");
            else s->live->discard_pending_media();
#else
            s->live->discard_pending_media();
#endif
        }
    } else if (type == "ax.elements" && data && data->is_object()) {
        std::lock_guard lock(s->state_mu);
        if (s->mode != "guide" || s->privacy_blocked_locked() || s->ring.empty()) return;
        const auto* table = data->get("table");
        const auto* seq = data->get("frame_seq");
        if (!seq || !seq->is_int() || seq->as_int() != static_cast<int64_t>(s->ring.back().seq)) return;
        s->guide_table.clear();
        if (table && table->is_string() && table->as_string().size() <= 128) {
            s->guide_table = table->as_string();
            s->guide_frame_seq = s->ring.back().seq;
        }
    } else if (type == "ax.result" && data && data->is_object()) {
        const auto* id = data->get("query_id");
        if (!id || !id->is_string() || !id->as_string().starts_with("q_")) return;
        std::lock_guard lock(s->state_mu);
        auto pending = s->pending.find(id->as_string());
        if (pending == s->pending.end() || pending->second->ready) return;
        // 只在请求方复核窗口、隐私代次和停止状态后发布控件表。
        pending->second->value = *data;
        pending->second->ready = true;
        s->state_cv.notify_all();
    } else if (type == "ax.snapshot" && data && data->is_object()) {
        const auto* elems = data->get("elements");
        if (!elems || !elems->is_array()) return;
        std::lock_guard<std::mutex> lock(s->state_mu);
        if (s->privacy_blocked_locked()) return;
        if (elems->as_array().size() > 512) {
            // Fail closed on oversized AX snapshots so step falls back safely to image feedback.
            s->last_ax_elements.clear();
            s->last_ax_table.clear();
            s->last_ax_diff = json::Value();
            s->last_ax_hold_gen = -1;
            return;
        }
        auto safe = sanitize_ax_elements(*elems);
        auto diff = compute_ax_diff(s->last_ax_elements, safe);
        const std::string tbl = (data->get("table") && data->get("table")->is_string()) ? data->get("table")->as_string() : "";
        s->last_ax_elements = std::move(safe);
        s->last_ax_table = tbl;
        s->last_ax_hold_gen = s->hold_generation;
        if (!diff.is_null()) {
            s->last_ax_diff = std::move(diff);
            ++s->ax_version;
        }
        s->state_cv.notify_all();
    } else if (type == "confirm.reply" && data && data->is_object()) {
        auto* id = data->get("confirm_id");
        if (!id || !id->is_string()) return;
        std::lock_guard<std::mutex> lock(s->state_mu);
        auto it = s->pending.find(id->as_string());
        if (it != s->pending.end()) {
            it->second->value = *data;
            it->second->ready = true;
            s->state_cv.notify_all();
        }
    } else if (type.starts_with("video.control.") && data && data->is_object()) {
        handle_video_control(s, type, *data);
    } else if (type == "computer.input.nack") {
        stop_session(s);
#ifdef _WIN32
        // 接管撤权要求全新握手，后续状态包不能重新授权当前连接。
        s->alive = false;
        ::shutdown(s->ws_fd, SD_BOTH);
#endif
    } else if (type == "input.audio.end") {
        end_audio(s);
    } else if (type == "live.start" && data && data->is_object()) {
        const auto* id = data->get("live_id");
        const auto live_id = id && id->is_string() && id->as_string().size() <= 64 ? id->as_string() : "";
        if (!cfg_.allows_live()) {
            auto state = json::Value::object();
            state["on"] = false;
            if (!live_id.empty()) state["live_id"] = live_id;
            state["error"] = "已启用本地语音转写，无法同时开启实时协作。";
            s->send_envelope("live.state", std::move(state));
        } else if (s->live) {
            std::string prov = (data->get("provider") && data->get("provider")->is_string())
                                   ? data->get("provider")->as_string()
                                   : "";
            bool speak = data->get("speak") && data->get("speak")->as_bool();
            // Ordered with live.stop on the same socket. Network setup itself
            // is asynchronous and cannot block the input/stop message pump.
            if (s->alive.load()) s->live->start(prov, speak, live_id);
        }
    } else if (type == "live.stop") {
        if (s->live) s->live->stop(true);
    } else if (type == "session.settings" && data && data->is_object()) {
        if (s->owner) {
            if (const auto* mr = data->get("max_consecutive_refusals"); mr && mr->is_int()) {
                std::lock_guard<std::mutex> lock(s->state_mu);
                s->max_consecutive_refusals =
                    ecu::planner::clamp_max_consecutive_refusals(mr->as_int());
            }
        }
    } else if (type == "input.text.append" && data && data->is_object()) {
        const auto* tv = data->get("text");
        if (const auto* ref = data->get("reply_to")) {
            // A stale reply is never a new task, a voice command or an approval.
            if (s->owner && ref->is_string() && !ref->as_string().empty() &&
                tv && tv->is_string() && tv->as_string().find_first_not_of(" \t\r\n") != std::string::npos &&
                !data->get("provider") && !data->get("replay") && !data->get("spoken") && !data->get("routine_only") &&
                start_task_on_session(s, tv->as_string(), "", "", "model", 0, 0, 0, true, ref->as_string())) return;
            auto error = json::Value::object();
            error["code"] = "stale_reply";
            error["message"] = "这条消息已失效，回复未执行。请核对当前任务。";
            s->send_envelope("error", std::move(error));
            return;
        }
        if (tv && tv->is_string() && !tv->as_string().empty()) {
            const bool is_replay = data->get("replay") && data->get("replay")->as_bool();
            const std::string prov_ov = (data->get("provider") && data->get("provider")->is_string())
                                            ? data->get("provider")->as_string()
                                            : "";
            if (!is_replay && data->get("spoken") && data->get("spoken")->as_bool()) {
                auto words = speech::clean(tv->as_string());
                accept_speech(s, {words, {}, speech::is_stop(words)});
            } else {
                start_task_on_session(s, tv->as_string(), prov_ov, "", is_replay ? "model" : "user", 0, 0, 0, true);
            }
        }
    } else if (type == "task.activate" && data && data->is_object()) {
        std::string tid;
        if (const auto* sv = data->get("task_id")) {
            tid = sv->is_string() ? sv->as_string() : (sv->is_int() ? std::to_string(sv->as_int()) : "");
        } else if (const auto* iv = data->get("id")) {
            tid = iv->is_string() ? iv->as_string() : (iv->is_int() ? std::to_string(iv->as_int()) : "");
        }
        std::string task_title;
        {
            std::lock_guard<std::mutex> lock(s->state_mu);
            for (auto& t : s->tasks) {
                std::string cur = t.get("task_id") ? t.get("task_id")->as_string_or("") : "";
                if (cur == tid && !cur.empty()) {
                    task_title = t.get("title") ? t.get("title")->as_string_or("") : "";
                    break;
                }
            }
        }
        if (!task_title.empty()) {
            start_task_on_session(s, task_title, "", "", "user", 0, 0, 0, true);
        }
    } else if ((type == "task.dismiss" || type == "task.finish") && data && data->is_object()) {
        std::string tid;
        if (const auto* sv = data->get("task_id")) {
            tid = sv->is_string() ? sv->as_string() : (sv->is_int() ? std::to_string(sv->as_int()) : "");
        } else if (const auto* iv = data->get("id")) {
            tid = iv->is_string() ? iv->as_string() : (iv->is_int() ? std::to_string(iv->as_int()) : "");
        }
        std::lock_guard transition(s->transition_mu);
        const std::string target_state = (type == "task.finish") ? "done" : "dismissed";
        std::optional<ecu::json::Value> updated;
        {
            std::lock_guard<std::mutex> lock(s->state_mu);
            for (auto& t : s->tasks) {
                std::string cur = t.get("task_id") ? t.get("task_id")->as_string_or("") : "";
                if (cur == tid && !cur.empty()) {
                    if (s->reply && s->reply->task == tid) s->reply.reset();
                    bool was_active = (t.get("state") && t.get("state")->as_string_or("") == "active");
                    t["state"] = target_state;
                    if (was_active) {
                        s->task_cancel->store(true);
                        s->cancel_waits_locked();
                    }
                    updated = t;
                    break;
                }
            }
        }
        if (updated) emit_task_updated(s, *updated);
    } else if (type == "memory.set" && data && data->is_object()) {
        if (const auto* mv = data->get("text"); mv && mv->is_string()) {
            std::lock_guard<std::mutex> lock(s->state_mu);
            s->memory_context = mv->as_string();
        }
    } else if (type == "answer.insert" && data && data->is_object()) {
        if (const auto* tv = data->get("text"); tv && tv->is_string() && !tv->as_string().empty()) {
            std::vector<std::string> one = {"type " + ecu::json::dump(ecu::json::Value(tv->as_string()))};
            // Leave the WebSocket reader free to receive the confirmation and command result.
            launch([this, s, one = std::move(one)] {
                bool dummy_open = false;
                std::string err_out;
                dispatch_lines(s, one, std::nullopt, "", nullptr, 60, 0, 0, "插入回答内容", "client", "", false, dummy_open, false, err_out);
            });
        }
    }
}

void Hub::accept_speech(const std::shared_ptr<Session>& s, const speech::Transcript& result) {
    if (!s->alive.load()) return;
    if (!result.error.empty() || result.text.empty()) {
        auto error = json::Value::object();
        error["code"] = "audio";
        error["message"] = result.error.empty() ? "没有听到语音，请重试。" : result.error;
        if (!result.error.empty()) error["speech_fallback"] = true;
        s->send_envelope("error", std::move(error));
        return;
    }
    if (result.stop) stop_session(s);
    else start_task_on_session(s, result.text, "", "", "user", 0, 0, 0, true);
}

void Hub::end_audio(const std::shared_ptr<Session>& s) {
    std::lock_guard transition(s->transition_mu);
    auto token = std::make_shared<std::atomic_bool>(false);
    std::string pcm;
    bool overflow, busy;
    {
        std::lock_guard lock(s->state_mu);
        overflow = s->audio_overflow;
        s->audio_overflow = false;
        busy = bool(s->transcription);
        pcm.swap(s->pcm);
        if (!busy && !overflow && !pcm.empty()) s->transcription = token;
    }
    if (busy || overflow || pcm.empty()) {
        auto error = json::Value::object();
        error["code"] = busy ? "audio_busy" : "audio";
        error["message"] = busy ? "上一段语音仍在转写，请稍后再试。" :
                           overflow ? "录音超过两分钟，请分段说。" : "没有收到录音，请按住说话后再松开。";
        s->send_envelope("error", std::move(error));
        return;
    }
    launch([this, s, token, pcm = std::move(pcm)] {
        auto result = speech::transcribe(cfg_.stt, pcm, speech::microphone_rate, cfg_.stt_language, token.get());
        if (!result.error.empty() && !cfg_.stt.empty() && !token->load()) {
            const auto fallback = cli::alternate_local_model(cfg_.stt);
            if (!fallback.empty() && !token->load()) {
                auto retry = speech::transcribe(fallback, pcm, speech::microphone_rate,
                                                cfg_.stt_language, token.get());
                if (retry.error.empty()) result = std::move(retry);
            }
        }
        std::lock_guard transition(s->transition_mu);
        {
            std::lock_guard lock(s->state_mu);
            if (token->load() || s->transcription != token || !s->alive.load()) return;
            s->transcription.reset();
        }
        accept_speech(s, result);
    });
}

void Hub::handle_video_control(const std::shared_ptr<Session>& s, std::string_view type,
                               const ecu::json::Value& data) {
    if (!s->owner || s->capture_mode != "app" || s->target_app.empty()) return;
    const auto* epoch = data.get("session_epoch");
    if (!epoch || !epoch->is_string() || epoch->as_string().empty() || epoch->as_string().size() > 64) return;
    const auto* action = data.get("id");
    const int64_t id = action && action->is_int() ? action->as_int() : 0;
    auto result = [s, name = epoch->as_string(), id](bool ok, const std::string& detail) {
        auto message = ecu::json::Value::object();
        message["session_epoch"] = name;
        message["id"] = id;
        message["ok"] = ok;
        if (!detail.empty()) message["status"] = detail;
        s->send_envelope("video.control.result", std::move(message));
    };
    if (type == "video.control.end") {
        std::lock_guard transition(s->transition_mu);
        {
            std::lock_guard lock(s->state_mu);
            if (!s->video_control || s->video_control->epoch != epoch->as_string()) return;
        }
        stop_session(s);
        return;
    }
    if (type == "video.control.begin") {
        bool enabled = false;
        {
            std::lock_guard transition(s->transition_mu);
            std::lock_guard lock(s->state_mu);
            if (!s->privacy_blocked_locked() && !s->video_control && !s->action_busy &&
                s->configured_mode == "background" && s->allows_input_locked("background") &&
                s->reported_held.empty()
#ifdef _WIN32
                && !s->automatic_input && s->video_epochs.size() < 4096 &&
                s->video_epochs.insert(epoch->as_string()).second
#endif
            ) {
                auto stream = std::make_shared<Session::VideoControl>();
                stream->epoch = epoch->as_string();
                s->reply.reset();
                s->video_control = std::move(stream);
                enabled = true;
            }
        }
        result(enabled, enabled ? "ready" : "unavailable");
        return;
    }
    if (type != "video.control.action" || id <= 0) return;

    const auto* seq = data.get("expected_seq");
    const auto* wire_lines = data.get("lines");
    if (!seq || !seq->is_int() || seq->as_int() <= 0 || !wire_lines || !wire_lines->is_array() ||
        wire_lines->as_array().empty() || wire_lines->as_array().size() > 8) {
        result(false, "invalid_action");
        return;
    }
    std::vector<std::string> lines;
    for (const auto& wire : wire_lines->as_array()) {
        if (!wire.is_string() || wire.as_string().size() > 128) { result(false, "invalid_action"); return; }
        const auto parsed = ecu::commands::parse_line(wire.as_string());
        const auto* command = parsed ? std::get_if<ecu::commands::ParsedCommand>(&*parsed) : nullptr;
        if (!command || (command->verb != "move" && command->verb != "click" && command->verb != "double" &&
                         command->verb != "scroll" && command->verb != "drag" && command->verb != "press")) {
            result(false, "invalid_action");
            return;
        }
        lines.push_back(wire.as_string());
    }
    auto timeline = data.get("timeline") ? *data.get("timeline") : ecu::json::Value();
    if (!timeline.is_null() && (!timeline.is_array() || timeline.as_array().size() != lines.size() ||
        std::any_of(timeline.as_array().begin(), timeline.as_array().end(), [](const auto& offset) {
            return !offset.is_int() || offset.as_int() < 0 || offset.as_int() > 60;
        }))) {
        result(false, "invalid_schedule");
        return;
    }
    const auto expected = static_cast<uint64_t>(seq->as_int());
    std::shared_ptr<Session::VideoControl> stream;
    int64_t hold = 0;
    std::string rejection;
    {
        std::lock_guard lock(s->state_mu);
        stream = s->video_control;
        if (!stream || stream->epoch != epoch->as_string() || s->privacy_blocked_locked())
            rejection = "stale_session";
        else if (stream->last_action >= id)
            rejection = "duplicate";
        else {
            // Commit the ID even if busy or stale, so it cannot be replayed.
            stream->last_action = id;
            if (stream->busy) rejection = "busy";
            else if (!s->video_frame_compatible_locked(expected)) rejection = "stale_frame";
            else { stream->busy = true; hold = s->hold_generation; }
        }
    }
    if (!rejection.empty()) { result(false, rejection); return; }
    launch([this, s, stream, result, expected, hold, lines = std::move(lines), timeline = std::move(timeline)] {
        bool keep = false;
        std::string error;
        const auto order = timeline.is_null() ? nullptr : &timeline;
        const auto response = dispatch_lines(s, lines, expected, "", order, 60, 0, 60,
                                             "执行已授权的实时操作", "video", "", false, keep, false, error,
                                             &stream->cancelled, hold, "background", true, stream->epoch);
        bool all_ok = false;
        if (const auto* replies = response.get("value"); replies && replies->is_array() && replies->as_array().size() == lines.size()) {
            all_ok = std::all_of(replies->as_array().begin(), replies->as_array().end(), [](const auto& reply) {
                return reply.is_string() && reply.as_string().ends_with(" (ok)");
            });
        }
        std::lock_guard transition(s->transition_mu);
        {
            std::lock_guard lock(s->state_mu);
            if (s->video_control != stream || stream->cancelled.load()) return;
            stream->busy = false;
        }
        result(all_ok, all_ok ? "executed" : "not_verified");
    });
}

void Hub::stop_session(const std::shared_ptr<Session>& s) {
    std::lock_guard transition(s->transition_mu);
    if (s->live) s->live->stop(true);
    {
        std::lock_guard lock(s->state_mu);
        s->active_channel.clear();
        s->reset_input_locked();
        s->guide_table.clear();
        s->invalidate_tables_locked();
        s->last_ax_table.clear();
        s->last_ax_elements.clear();
        s->last_ax_diff = json::Value();
        s->last_ax_hold_gen = -1;
        ++s->stop_generation;
        s->cancel_video_locked();
        s->safety.reset();
#ifdef _WIN32
        if (s->capture_mode == "screen") s->display_drive_revocation = "display_stopped";
        s->drive_consent = false;
        s->automatic_input = false;
        s->awaiting_fresh_frame = true;
        ++s->hold_generation;
        s->ring.clear();
        s->meta_dims.clear();
        s->meta_display.clear();
        s->meta_captured.clear();
#endif
        s->cancel_audio_locked();
        s->cancel_waits_locked();
    }
#ifdef _WIN32
    if (s->live) s->live->stop(true);
#endif
    stop_active_tasks(s, "stopped");
    auto label = json::Value::object();
    label["label"] = "Paused";
    label["control_active"] = false;
    s->send_envelope("computer.label.updated", std::move(label));
}

bool Hub::finish_control(const std::string& channel_id) {
    std::shared_ptr<Session> s;
    {
        std::lock_guard lock(mu_);
        s = active_session_;
    }
    if (!s) return false;
    std::lock_guard transition(s->transition_mu);
    {
        std::lock_guard lock(s->state_mu);
        if (s->drive_channel == channel_id) s->drive_channel.clear();
        if (s->active_channel != channel_id) return false;
        s->active_channel.clear();
        if (s->automatic_input && s->reported_held.empty()) s->last_input = "background";
    }
    auto label = json::Value::object();
    label["label"] = "Listening";
    label["control_active"] = false;
    s->send_envelope("computer.label.updated", std::move(label));
    return true;
}

void Hub::handle_ws_binary(const std::shared_ptr<Session>& s, std::string_view data) {
    // Wire format (MediaFrame.swift): [1B kind][8B BE float64 ts][4B BE uint32 seq][raw payload]
    if (data.size() < 13) return;
    const uint8_t kind = static_cast<uint8_t>(data[0]);
    const uint8_t* raw_ptr = reinterpret_cast<const uint8_t*>(data.data() + 13);
    const size_t raw_len = data.size() - 13;
    if (kind == 0x02) {
        std::lock_guard lock(s->state_mu);
#ifdef _WIN32
        if (s->privacy_blocked_locked()) return;
#endif
        if (s->audio_overflow) return;
        if (raw_len % 2 != 0 || raw_len > speech::max_pcm_bytes - s->pcm.size()) {
            s->pcm.clear();
            s->audio_overflow = true;
        } else if (!s->transcription) {
            s->pcm.append(data.substr(13));
        }
        return;
    }
    // Live microphone packets have their own kind. Never reuse a late packet as push-to-talk.
    if (kind != 0x01 && kind != 0x04) return;
    if (!raw_len) return;
    const double encoded_at = std::bit_cast<double>(read_be64(data.data() + 1));
    const uint32_t seq = read_be32(data.data() + 9);
#ifdef _WIN32
    if (kind == 0x01 && (seq == 0 || !std::isfinite(encoded_at) || encoded_at < 0)) return;
#endif
    bool allow_live = false;
    {
        std::lock_guard lock(s->state_mu);
        if (kind == 0x01) {
            if (s->last_frame_seq && seq <= *s->last_frame_seq) return;
            s->last_frame_seq = seq;
        }
        // Discard media during a hold. While waiting for recovery, only
        // process a new screen frame locally, with matching dimensions.
        if (!s->frames_held.empty()) return;
        allow_live = !s->awaiting_fresh_frame;
    }
    if (allow_live && cfg_.allows_live() && s->live && s->live->is_active()) s->live->push_media(kind, raw_ptr, raw_len);
    if (kind != 0x01) return;

    const char* jpeg_ptr = data.data() + 13;
    const size_t jpeg_len = data.size() - 13;
    FrameEntry entry;
    entry.seq = seq;
    entry.captured = std::isfinite(encoded_at) ? encoded_at : -1;
    entry.raw_jpeg.assign(jpeg_ptr, jpeg_len);
    entry.jpeg_b64 = ecu::fast::base64_encode(reinterpret_cast<const uint8_t*>(jpeg_ptr), jpeg_len);

    std::lock_guard<std::mutex> lock(s->state_mu);
    entry.hold_generation = s->hold_generation;
    if (auto it = s->meta_dims.find(seq); it != s->meta_dims.end()) {
        entry.width = it->second.first;
        entry.height = it->second.second;
    }
    if (auto it = s->meta_display.find(seq); it != s->meta_display.end()) {
        entry.display = it->second;
    }
    if (auto it = s->meta_changed_rect.find(seq); it != s->meta_changed_rect.end()) {
        entry.changed_rect = it->second;
    }
    if (auto it = s->meta_captured.find(seq); it != s->meta_captured.end()) {
        entry.captured = std::min(entry.captured, it->second);
    }
    s->ring.push_back(std::move(entry));
    s->note_geometry_locked(s->ring.back());
    while (s->ring.size() > kMaxRingFrames) s->ring.pop_front();
    s->resume_if_ready_locked();
    s->state_cv.notify_all();
}

void Hub::handle_unix_client(Control fd) {
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    const std::string channel_id = "ch_" + std::to_string(channel_seq_.fetch_add(1));
    std::string carry;
    std::string line;
    bool bound = false;

    while (running_.load()) {
#ifdef _WIN32
        if (!win::read_line(fd, carry, line, bound ? -1 : 5000, pipe_stop_)) break;
#else
        if (!ecu::ws::receive_line(fd, carry, line, bound ? -1 : 5000, 16 * 1024 * 1024)) break;
#endif
        if (line.empty()) continue;

        auto req = ecu::json::parse(line);
        ecu::json::Value resp;
        bool keep = false;
        if (!req || !req->is_object()) {
            resp = make_err("invalid control request");
        } else {
            const bool continuous = req->get("continuous") && req->get("continuous")->as_bool();
            resp = dispatch_control(*req, channel_id, continuous, keep);
            if (keep) {
                bound = true;
                resp["continuous"] = true;
            }
        }
        std::string wire = ecu::json::dump(resp);
        wire.push_back('\n');
#ifdef _WIN32
        if (!win::write_pipe(fd, wire, pipe_stop_)) break;
        if (!keep) win::wait_pipe_reader(fd, pipe_stop_);
#else
        if (!ecu::ws::send_all(fd, wire)) break;
#endif
        if (!keep) break;
    }
    if (bound) finish_control(channel_id);
}

namespace {

std::string sanitize_ax_text(std::string_view input, size_t max_chars = 48) {
    std::string out;
    out.reserve(std::min(input.size(), max_chars * 3));
    size_t chars = 0;
    for (size_t i = 0; i < input.size() && chars < max_chars; ) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        size_t len = 1;
        if (c >= 0xF0) len = 4;
        else if (c >= 0xE0) len = 3;
        else if (c >= 0xC0) len = 2;
        if (i + len > input.size()) break;
        if (len == 1) {
            if (c < 0x20 || c == 0x7F) {
                if (!out.empty() && out.back() != ' ') out.push_back(' ');
            } else if (c == '"') {
                out.push_back('\'');
            } else {
                out.push_back(static_cast<char>(c));
            }
        } else {
            out.append(input.data() + i, len);
        }
        i += len;
        ++chars;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (chars >= max_chars && !out.empty()) out += "…";
    return out;
}

bool is_priority_ax_role(std::string_view role) {
    return role == "AXButton" || role == "AXTextField" || role == "AXTextArea" ||
           role == "AXSearchField" || role == "AXComboBox" || role == "AXCheckBox" ||
           role == "AXRadioButton" || role == "AXPopUpButton" || role == "AXMenuItem" ||
           role == "AXLink" || role == "AXTab" || role == "AXSlider" ||
           role == "AXDisclosureTriangle" || role == "AXMenuButton" ||
           role == "AXIncrementor" || role == "AXSwitch";
}

std::string short_ax_role(std::string_view role) {
    if (role.starts_with("AX") && role.size() > 2) return std::string(role.substr(2));
    return std::string(role);
}

std::string lower_ascii_copy(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

std::optional<std::pair<int64_t, std::string>> pick_planner_window(const json::Value& win_reply,
                                                                   const std::string& target_app) {
    const auto* arr = win_reply.get("native_windows");
    if (!arr || !arr->is_array() || arr->as_array().empty()) return std::nullopt;
    const std::string want = lower_ascii_copy(target_app);
    for (const auto& w : arr->as_array()) {
        if (!w.is_object()) continue;
        const auto* idv = w.get("id");
        if (!idv || !idv->is_int() || idv->as_int() < 1 || idv->as_int() > UINT32_MAX) continue;
        const auto app = w.get("app") ? w.get("app")->as_string_or("") : "";
        const auto bundle = w.get("app_id") ? w.get("app_id")->as_string_or("") : "";
        // NativeWindows is ordered front to back. Never infer an app from a
        // substring (e.g. "Chrome" in "Chrome Helper") or an empty name.
        if (app.empty() && bundle.empty()) continue;
        if (!want.empty()) {
            if (lower_ascii_copy(app) != want && lower_ascii_copy(bundle) != want) continue;
        } else if (app == "Wingpin" || app == "Ex C-use" || app == "C-use Archive" || bundle == "local.ex-c-use") {
            continue;
        }
        return std::make_pair(idv->as_int(), sanitize_ax_text(app.empty() ? bundle : app, 32));
    }
    return std::nullopt;
}

// Some systems list a title-bar accessory ahead of its owning window. Only
// consider one unambiguous enclosing window in the same bound app, and only
// after AX has explicitly reported that the accessory has no window.
std::optional<int64_t> enclosing_native_window(const json::Value& windows, int64_t accessory_id) {
    const auto* items = windows.get("native_windows");
    if (!items || !items->is_array()) return std::nullopt;
    struct Bounds { int64_t x, y, w, h; };
    auto bounds = [](const json::Value& item) -> std::optional<Bounds> {
        const auto* b = item.get("bounds");
        if (!b || !b->is_array() || b->as_array().size() != 4) return std::nullopt;
        const auto& a = b->as_array();
        for (const auto& n : a)
            if (!n.is_int() || n.as_int() < 0 || n.as_int() > INT32_MAX) return std::nullopt;
        if (!a[2].as_int() || !a[3].as_int()) return std::nullopt;
        return Bounds{a[0].as_int(), a[1].as_int(), a[2].as_int(), a[3].as_int()};
    };
    const auto& list = items->as_array();
    auto it = std::find_if(list.begin(), list.end(), [accessory_id](const auto& w) {
        const auto* id = w.get("id");
        return id && id->is_int() && id->as_int() == accessory_id;
    });
    if (it == list.end()) return std::nullopt;
    auto small = bounds(*it);
    const auto bundle = it->get("app_id") ? it->get("app_id")->as_string_or("") : "";
    if (!small || small->h > 96 || small->w > 360 || bundle.empty()) return std::nullopt;
    std::optional<int64_t> candidate;
    for (const auto& w : list) {
        const auto* id = w.get("id");
        if (!id || !id->is_int() || id->as_int() <= 0 || id->as_int() > UINT32_MAX ||
            id->as_int() == accessory_id || !w.get("app_id") || w.get("app_id")->as_string_or("") != bundle)
            continue;
        auto r = bounds(w);
        if (!r || r->x > small->x || r->y > small->y || r->h < small->h * 3 ||
            r->x + r->w < small->x + small->w || r->y + r->h < small->y + small->h) continue;
        if (candidate) return std::nullopt;
        candidate = id->as_int();
    }
    return candidate;
}

std::string format_native_controls_for_planner(const json::Value& nt, size_t max_items = 60) {
    const auto* elems = nt.get("elements");
    if (!elems || !elems->is_array() || elems->as_array().empty()) return {};
    std::vector<const json::Value*> primary;
    std::vector<const json::Value*> secondary;
    for (const auto& item : elems->as_array()) {
        if (!item.is_object()) continue;
        const auto* nv = item.get("n");
        if (!nv || !nv->is_int() || nv->as_int() < 1) continue;
        const std::string role = item.get("role") ? item.get("role")->as_string_or("") : "";
        if (role == "AXSecureTextField") return {};
        if (is_priority_ax_role(role)) primary.push_back(&item);
        else secondary.push_back(&item);
    }
    auto emit_item = [](std::ostringstream& oss, const json::Value& item) {
        const int64_t n = item.get("n")->as_int();
        const std::string role = item.get("role") ? item.get("role")->as_string_or("") : "";
        std::string label;
        for (const char* k : {"title", "label", "placeholder"}) {
            if (const auto* v = item.get(k); v && v->is_string() && !v->as_string().empty()) {
                label = sanitize_ax_text(v->as_string(), 48);
                if (!label.empty()) break;
            }
        }
        oss << "#" << n << " " << short_ax_role(role);
        if (!label.empty()) oss << " \"" << label << "\"";
        const auto* xv = item.get("x");
        const auto* yv = item.get("y");
        const auto* wv = item.get("w");
        const auto* hv = item.get("h");
        if (xv && xv->is_number() && yv && yv->is_number() && wv && wv->is_number() && hv && hv->is_number()) {
            oss << " (" << xv->as_int() << "," << yv->as_int() << "," << wv->as_int() << "x" << hv->as_int() << ")";
        }
        if (const auto* ev = item.get("enabled"); ev && ev->is_bool() && !ev->as_bool()) {
            oss << " [禁用]";
        }
        oss << "\n";
    };
    std::ostringstream oss;
    size_t count = 0;
    for (const auto* item : primary) {
        if (count >= max_items) break;
        emit_item(oss, *item);
        ++count;
    }
    for (const auto* item : secondary) {
        if (count >= max_items) break;
        emit_item(oss, *item);
        ++count;
    }
    std::string out = oss.str();
    if (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

}  // namespace

bool Hub::Session::native_busy_locked() const {
    // controls can precede a channel's very first step. Prioritize that handoff,
    // but never strand the planner if the querying MCP client goes away.
    return !active_channel.empty() || external_table.pending ||
           (!external_table.id.empty() &&
            std::chrono::steady_clock::now() - external_table.published < std::chrono::seconds(5));
}

ecu::json::Value Hub::run_native_query(const std::shared_ptr<Session>& s,
                                       const std::string& op,
                                       std::optional<int64_t> wid,
                                       int timeout_ms,
                                       const std::atomic_bool* planner_cancel) {
    if (op == "native_controls" && (!wid || *wid < 1 || *wid > UINT32_MAX)) {
        return make_err("请选择有效的窗口编号。");
    }
    uint64_t frame_seq = 0;
    int64_t hold_gen = 0;
    int64_t stop_gen = 0;
    std::string qid;
    uint64_t ticket = 0;
    const bool controls = op == "native_controls";
    auto& binding = planner_cancel ? s->planner_table : s->external_table;
    auto inactive = [&] {
        return planner_cancel && (planner_cancel->load() || s->task_cancel.get() != planner_cancel ||
                                  s->native_busy_locked());
    };
    {
        std::lock_guard<std::mutex> lock(s->state_mu);
        if (inactive()) {
            return make_err("channel_busy");
        }
        if (s->privacy_blocked_locked()) {
            return make_err("capture_held: " + s->privacy_reason_locked());
        }
        if (!s->capabilities.contains("native.accessibility"))
            return make_err("当前客户端不支持原生控件查询。");
        if (!s->ring.empty()) frame_seq = s->ring.back().seq;
        hold_gen = s->hold_generation;
        stop_gen = s->stop_generation;
        ticket = ++s->query_counter;
        if (controls) {
            if (!planner_cancel) s->planner_table = {};
            binding = {};
            binding.query = ticket;
            binding.pending = true;
        }
        qid = "q_" + std::to_string(ticket);
        s->pending[qid] = std::make_shared<PendingReply>();
        s->pending[qid]->hold_generation = hold_gen;
    }
    ecu::json::Value q = ecu::json::Value::object();
    q["query_id"] = qid;
    q["kind"] = op;
    if (frame_seq > 0) q["frame_seq"] = static_cast<int64_t>(frame_seq);
    if (op == "native_controls") q["window_id"] = *wid;
    if (!s->send_envelope("ax.query", std::move(q))) {
        std::lock_guard lock(s->state_mu);
        s->pending.erase(qid);
        if (controls && binding.query == ticket) binding.pending = false;
        return make_err("客户端已断开");
    }
    auto reply = s->wait_reply(qid, timeout_ms);
    {
        std::lock_guard<std::mutex> lock(s->state_mu);
        if (controls && binding.query == ticket) binding.pending = false;
        if (s->privacy_blocked_locked() || s->hold_generation != hold_gen) {
            return make_err("capture_held: 隐私保护状态变化，请重新查看");
        }
        if (s->stop_generation != stop_gen)
            return make_err("已停止操作，原生窗口查询已作废");
        if (inactive() || (controls && binding.query != ticket))
            return make_err("stale_table: 控件查询已被更新的请求取代。");
        if (!reply) return make_err("原生窗口查询超时");
        if (const auto* ne = reply->get("native_error"); ne && ne->is_string()) {
            return make_err(ne->as_string());
        }
        auto protected_field = [](const json::Value* elements) {
            if (!elements || !elements->is_array()) return false;
            for (const auto& item : elements->as_array()) {
                for (const auto field : {"role", "subrole"}) {
                    const auto* role = item.get(field);
                    if (role && role->as_string_or("") == "AXSecureTextField") return true;
                }
            }
            return false;
        };
        const auto* nt = reply->get("native_table");
        if (protected_field(reply->get("elements")) || (nt && protected_field(nt->get("elements"))))
            return make_err("控件列表含受保护的输入框，已停止返回。");
        if (op == "native_controls") {
            const auto* selected = reply->get("selected_window");
            const auto* id = selected ? selected->get("id") : nullptr;
            const auto* table = nt ? nt->get("table") : nullptr;
            const auto* seq = nt ? nt->get("frame_seq") : nullptr;
            if (!id || !id->is_int() || id->as_int() != *wid ||
                !table || !table->is_string() || table->as_string().empty() ||
                !seq || !seq->is_int() || seq->as_int() < 0 ||
                !nt->get("elements") || !nt->get("elements")->is_array()) {
                return make_err("stale_table: 所选窗口或控件列表已变更，请重新查看。");
            }
            const auto match = std::find_if(s->ring.rbegin(), s->ring.rend(), [&](const auto& frame) {
                return frame.seq == static_cast<uint64_t>(seq->as_int()) && frame.hold_generation == hold_gen;
            });
            if (match == s->ring.rend() || s->ring.empty() || match->display != s->ring.back().display)
                return make_err("stale_table: 控件列表已过期，请重新查看。");
            binding.id = table->as_string();
            binding.hold_generation = hold_gen;
            binding.display = match->display;
            binding.published = std::chrono::steady_clock::now();
        }
        s->describe_input_locked(*reply);
    }
    return make_val(*reply);
}

ecu::json::Value Hub::dispatch_control(const ecu::json::Value& req,
                                       const std::string& channel_id,
                                       bool continuous,
                                       bool& keep_open) {
    keep_open = false;
    const auto* op_v = req.get("op");
    if (!op_v || !op_v->is_string()) return make_err("missing op");
    const std::string& op = op_v->as_string();

    if (op == "tasks") {
        std::shared_ptr<Session> s;
        {
            std::lock_guard<std::mutex> lock(mu_);
            s = active_session_;
        }
        ecu::json::Value arr = ecu::json::Value::array();
        if (s) {
            std::lock_guard<std::mutex> lock(s->state_mu);
            for (const auto& t : s->tasks) arr.as_array().push_back(t);
        }
        return make_val(std::move(arr));
    }
    if (op == "task_status") {
        const auto* id_v = req.get("id");
        if (!id_v || !id_v->is_int()) return make_err("task id 必须是整数");
        const auto* wait = req.get("wait_ms");
        const auto* turn = req.get("after_turn");
        if (wait && (!wait->is_int() || wait->as_int() < 0 || wait->as_int() > 10000))
            return make_err("wait_ms 须在 0 到 10000 毫秒之间");
        if (turn && (!turn->is_int() || turn->as_int() < 0))
            return make_err("after_turn 须为非负整数");
        std::shared_ptr<Session> s;
        {
            std::lock_guard<std::mutex> lock(mu_);
            s = active_session_;
        }
        if (s) {
            std::unique_lock lock(s->state_mu);
            // Never retain a vector reference across a wait. A replacement
            // task can grow the vector while this request is asleep.
            auto lookup = [&]() -> const ecu::json::Value* {
                for (const auto& t : s->tasks) {
                    const auto* id = t.get("id");
                    if (id && id->is_int() && id->as_int() == id_v->as_int()) return &t;
                }
                return nullptr;
            };
            if (wait && wait->as_int() > 0) {
                const auto stop = s->stop_generation;
                const auto hold = s->hold_generation;
                s->state_cv.wait_for(lock, std::chrono::milliseconds(wait->as_int()), [&] {
                    if (!s->alive.load() || s->stop_generation != stop || s->hold_generation != hold ||
                        s->privacy_blocked_locked()) return true;
                    const auto* t = lookup();
                    if (!t || !t->get("state") || t->get("state")->as_string_or("") != "active") return true;
                    const auto* count = t->get("turns");
                    return turn && count && count->is_int() && count->as_int() > turn->as_int();
                });
            }
            if (!s->alive.load()) return make_err("共享连接已断开");
            if (const auto* t = lookup()) return make_val(*t);
        }
        return make_err("未知任务：当前会话未启动该任务 ID");
    }
    if (op == "decide") {
        const auto* qs = req.get("questions");
        if (!qs || !qs->is_array()) return make_err("questions 必须是数组");
        return make_val(ecu::safety::decide_local(*qs));
    }
    if (op == "finish_control") {
        bool completed = finish_control(channel_id);
        ecu::json::Value v = ecu::json::Value::object();
        v["completed"] = completed;
        return make_val(std::move(v));
    }

    std::shared_ptr<Session> s;
    {
        std::lock_guard<std::mutex> lock(mu_);
        s = active_session_;
    }
    if (!s || !s->alive.load()) {
        ecu::json::Value v = ecu::json::Value::object();
        v["offline"] = true;
        return v;
    }

    if (op == "stop") {
        stop_session(s);
        ecu::json::Value v = ecu::json::Value::object();
        v["stopped"] = true;
        return make_val(std::move(v));
    }

    if (op == "native_windows" || op == "native_controls") {
        const auto* wid = req.get("window_id");
        std::optional<int64_t> wid_opt;
        if (op == "native_controls") {
            if (!wid || !wid->is_int() || wid->as_int() < 1 || wid->as_int() > UINT32_MAX) {
                return make_err("请选择有效的窗口编号。");
            }
            wid_opt = wid->as_int();
        }
        return run_native_query(s, op, wid_opt, 5000);
    }

    if (op == "observe") {
        const auto* since = req.get("if_seq");
        const auto* wait = req.get("wait_ms");
        if (wait && (!wait->is_int() || wait->as_int() < 0 || wait->as_int() > 1500))
            return make_err("wait_ms 须在 0 到 1500 毫秒之间");
        const int64_t wait_ms = wait ? wait->as_int() : 0;
        if (wait_ms > 0 && (!since || !since->is_int() || since->as_int() < 0))
            return make_err("等待画面变化时须提供有效的 if_seq");
        std::unique_lock<std::mutex> lock(s->state_mu);
        const auto hold_gen = s->hold_generation;
        const auto stop_gen = s->stop_generation;
        auto invalidated = [&] {
            return s->privacy_blocked_locked() || s->hold_generation != hold_gen ||
                   s->stop_generation != stop_gen || !s->alive.load();
        };
        auto complete = [&] {
            return !s->ring.empty() && s->ring.back().width > 0 && s->ring.back().height > 0;
        };
        // Hold the requested reference for the duration of a conditional
        // wait. An unchanged feed can rotate every entry out of the ring.
        auto find_reference = [&]() -> const FrameEntry* {
            const auto prior = std::find_if(s->ring.begin(), s->ring.end(), [&](const FrameEntry& f) {
                return since && since->is_int() && since->as_int() >= 0 &&
                       f.seq == static_cast<uint64_t>(since->as_int()) && f.hold_generation == hold_gen;
            });
            return prior == s->ring.end() ? nullptr : &*prior;
        };
        FrameEntry saved;
        const FrameEntry* reference = nullptr;
        if (wait_ms > 0) {
            if (const auto* prior = find_reference()) {
                saved.width = prior->width;
                saved.height = prior->height;
                saved.display = prior->display;
                saved.raw_jpeg = prior->raw_jpeg;
                reference = &saved;
            }
        }
        auto unchanged = [&](const FrameEntry* prior) {
            if (!prior || s->ring.empty()) return false;
            const auto& newest = s->ring.back();
            return prior->width == newest.width && prior->height == newest.height &&
                   newest.hold_generation == hold_gen && prior->display == newest.display &&
                   prior->raw_jpeg == newest.raw_jpeg;
        };
        if (s->privacy_blocked_locked()) return make_err("隐私保护已暂停共享。" + s->privacy_reason_locked());
        if (wait_ms > 0) {
            s->state_cv.wait_for(lock, std::chrono::milliseconds(wait_ms), [&] {
                return invalidated() || (complete() && !unchanged(reference));
            });
        } else {
            if (s->ring.empty()) {
                s->state_cv.wait_for(lock, std::chrono::milliseconds(1500), [&] {
                    return invalidated() || !s->ring.empty();
                });
            }
            if (!invalidated() && !s->ring.empty() && !complete()) {
                s->state_cv.wait_for(lock, std::chrono::milliseconds(150), [&] {
                    return invalidated() || s->ring.empty() || complete();
                });
            }
        }
        if (s->privacy_blocked_locked()) return make_err("隐私保护已暂停共享。" + s->privacy_reason_locked());
        if (invalidated()) return make_err("观察已停止或共享状态已变化。");
        if (s->ring.empty() || (wait_ms > 0 && !complete())) return make_err("暂无共享画面");
        const FrameEntry& newest = s->ring.back();
        int out_w = newest.width;
        int out_h = newest.height;
        if (out_w == 0 || out_h == 0) {
            for (auto it = s->ring.rbegin(); it != s->ring.rend(); ++it) {
                if (it->width > 0 && it->height > 0) {
                    out_w = it->width;
                    out_h = it->height;
                    break;
                }
            }
        }
        const bool same = unchanged(wait_ms > 0 ? reference : find_reference());
        ecu::json::Value v = ecu::json::Value::object();
        if (!same) v["jpeg"] = newest.jpeg_b64;
        v["unchanged"] = same;
        v["seq"] = static_cast<int64_t>(newest.seq);
        v["width"] = out_w;
        v["height"] = out_h;
        v["label"] = s->status;
        v["capture"] = s->capture_mode;
        v["mode"] = s->automatic_input ? s->last_input : s->mode;
        s->describe_input_locked(v);
        v["planner"] = ecu::planner::resolve_provider(cfg_.provider).is_external() ? "client" : "builtin";
        ecu::json::Value t_arr = ecu::json::Value::array();
        for (const auto& t : s->tasks) t_arr.as_array().push_back(t);
        v["tasks"] = std::move(t_arr);
        return make_val(std::move(v));
    }

    if (op == "set_mode") {
        auto* m = req.get("mode");
        if (!m || !m->is_string()) return make_err("请提供目标输入模式");
        const std::string& mode = m->as_string();
        if (mode != "dry-run" && mode != "background" && mode != "drive" && mode != "guide") {
            return make_err("不支持的输入模式");
        }
        bool cleared_active = false;
        {
            std::lock_guard<std::mutex> lock(s->state_mu);
            if (s->action_busy) return make_err("忙：上一条操作尚未完成");
            if (mode == "drive" && !s->drive_consent) {
                return make_err("前台控制模式需先在 Wingpin 内授权");
            }
            if (s->automatic_input) {
                if (!continuous) return make_err("请在操作中指定 mode，或使用持续控制连接。");
                if (mode != "background" && mode != "drive") return make_err("自动模式只支持前台和后台。");
                if (s->privacy_blocked_locked()) return make_err("隐私保护已暂停共享，请恢复后再切换。");
                if (!s->reported_held.empty() && s->last_input != mode)
                    return make_err("请先在原模式松开按键或鼠标。");
                if (mode == "drive") s->drive_channel = channel_id;
                else if (s->drive_channel == channel_id) s->drive_channel.clear();
                s->reply.reset();
                keep_open = true;
                auto v = ecu::json::Value::object();
                v["mode"] = mode;
                s->describe_input_locked(v);
                return make_val(std::move(v));
            }
            if (mode != s->configured_mode && mode != "dry-run")
                return make_err("当前为固定模式，请先在 Wingpin 中选择「自动」。");
            if (s->mode != mode) {
                if (!s->reported_held.empty()) return make_err("请先在原模式松开按键或鼠标。");
                s->invalidate_tables_locked();
                if (!s->active_channel.empty()) {
                    s->active_channel.clear();
                    cleared_active = true;
                }
                s->mode = mode;
                s->reply.reset();
            }
        }
        if (cleared_active && s->alive.load()) {
            ecu::json::Value ldata = ecu::json::Value::object();
            ldata["label"] = "Listening";
            ldata["control_active"] = false;
            s->send_envelope("computer.label.updated", std::move(ldata));
        }
        ecu::json::Value v = ecu::json::Value::object();
        v["mode"] = mode;
        return make_val(std::move(v));
    }

    std::string requested_mode;
    if (op == "act" || op == "step" || op == "point") {
        if (const auto* m = req.get("mode")) {
            if (!m->is_string() || (m->as_string() != "drive" && m->as_string() != "background"))
                return make_err("单次操作的 mode 只支持 background 或 drive。");
            requested_mode = m->as_string();
        }
        std::lock_guard lock(s->state_mu);
        if (requested_mode.empty()) requested_mode = s->default_input_locked(channel_id);
        if (!s->allows_input_locked(requested_mode)) {
#ifdef _WIN32
            if (s->capture_mode == "screen" && !s->display_drive_revocation.empty())
                return make_err("整屏控制授权已撤销，请在 Wingpin 重新确认。(" + s->display_drive_revocation + ")");
#endif
            return make_err("当前模式不允许此操作。请在 Wingpin 中检查「自动」和前台控制授权。");
        }
    }
    if (op == "act" || op == "step") {
        const auto* lines = req.get("lines");
        if (!lines || !lines->is_array() || lines->as_array().empty()) return make_err("invalid lines");
        std::vector<std::string> line_vec;
        line_vec.reserve(lines->as_array().size());
        for (const auto& lv : lines->as_array()) {
            if (!lv.is_string()) return make_err("指令必须是字符串");
            line_vec.push_back(lv.as_string());
        }

        int after_ms = 240;
        if (op == "step" && req.contains("after_ms")) {
            const auto* am = req.get("after_ms");
            if (!am || !am->is_int()) return make_err("invalid after_ms");
            if (am->as_int() < 0 || am->as_int() > 1500) return make_err("after_ms 须在 0 到 1500 毫秒之间");
            after_ms = static_cast<int>(am->as_int());
        }
        bool wait_for_change = false;
        if (const auto* flag = req.get("wait_for_change")) {
            if (op != "step" || !flag->is_bool()) return make_err("wait_for_change 仅适用于 step，须为布尔值");
            wait_for_change = flag->as_bool();
            if (wait_for_change && after_ms == 0) return make_err("等待画面变化时 after_ms 须大于 0");
        }
        bool roi = false;
        if (const auto* rflag = req.get("roi")) {
            if (op != "step" || !rflag->is_bool()) return make_err("roi 仅适用于 step，须为布尔值");
            roi = rflag->as_bool();
        }
        std::string feedback_mode;
        if (const auto* fm = req.get("feedback")) {
            if (op != "step" || !fm->is_string()) return make_err("feedback 仅适用于 step，须为字符串");
            feedback_mode = fm->as_string();
            if (feedback_mode != "image" && feedback_mode != "ax_diff" && feedback_mode != "auto") {
                return make_err("feedback 仅支持 image、ax_diff 或 auto");
            }
        }

        std::string expected_table;
        if (const auto* et = req.get("expected_table"); et && !et->is_null()) {
            if (!et->is_string() || et->as_string().empty() || et->as_string().size() > 64) {
                return make_err("invalid expected_table");
            }
            expected_table = et->as_string();
        }
        const ecu::json::Value* timeline_ptr = req.get("timeline");
        int fps = (req.get("fps") && req.get("fps")->is_int()) ? static_cast<int>(req.get("fps")->as_int()) : 60;
        int drag_hz = 0;
        if (req.contains("drag_hz")) {
            const auto* dh = req.get("drag_hz");
            if (!dh || !dh->is_int()) return make_err("invalid drag_hz");
            drag_hz = static_cast<int>(dh->as_int());
            if (drag_hz != 0 && (drag_hz < 24 || drag_hz > 240)) {
                return make_err("drag_hz 须为 0 或 24–240");
            }
        }
        std::optional<uint64_t> expected_seq;
#ifdef _WIN32
        if (auto* exp = req.get("expected_seq"); exp &&
            (!exp->is_int() || exp->as_int() <= 0 || exp->as_int() > UINT32_MAX))
            return make_err("stale_frame：无效的画面序号。");
#endif
        if (auto* exp = req.get("expected_seq"); exp && exp->is_int()) {
            expected_seq = static_cast<uint64_t>(exp->as_int());
        }
        const std::string intent =
            (req.get("intent") && req.get("intent")->is_string()) ? req.get("intent")->as_string() : "";
        const std::string client_label =
            (req.get("client") && req.get("client")->is_string()) ? req.get("client")->as_string() : "";

        // Intercept standalone `point "..."` passed via `ex_c_use_point` / `act`.
        if (line_vec.size() == 1 && !timeline_ptr) {
            auto parsed0 = ecu::commands::parse_line(line_vec[0]);
            if (parsed0 && std::holds_alternative<ecu::commands::ParsedCommand>(*parsed0)) {
                const auto& pc0 = std::get<ecu::commands::ParsedCommand>(*parsed0);
                if (pc0.verb == "point") {
                    const auto* tv = pc0.args.get("instruction");
                    const std::string inst = (tv && tv->is_string()) ? tv->as_string() : "";
                    if (!inst.empty()) {
                        std::string oerr;
                        PlannedFrame plan;
                        auto snap = observe_snapshot(s, false, oerr, nullptr, std::chrono::steady_clock::time_point::max(),
                                                     -1, std::nullopt, &plan);
                        if (!snap) return make_err(oerr.empty() ? "暂无共享画面" : oerr);
                        if (expected_seq && *expected_seq != snap->seq)
                            return make_err("stale_frame：画面已更新，请重新观察后再操作");
                        ecu::point::PointRequest preq;
                        preq.instruction = inst;
                        preq.mode = requested_mode;
                        preq.provider_spec = (req.get("provider") && req.get("provider")->is_string())
                                                 ? req.get("provider")->as_string()
                                                 : cfg_.provider;
                        if (const char* du = std::getenv("EX_C_USE_DEXTER_URL")) preq.dexter_url = du;
                        std::atomic<bool> dummy_cancel{false};
                        auto pres = ecu::point::execute_point(
                            preq,
                            *snap,
                            [&](const std::string& p_line, std::string& p_reply) -> bool {
                                std::string e_out;
                                std::vector<std::string> one = {p_line};
                                auto v = dispatch_lines(s, one, std::nullopt, "", nullptr, 60, 0, 0, inst, client_label,
                                                        channel_id, continuous, keep_open, false, e_out, nullptr,
                                                        snap->hold_generation, requested_mode, false, {}, false, false, {}, &plan);
                                if (!e_out.empty()) { p_reply = e_out; return false; }
                                if (const auto* res_arr = v.get("value"); res_arr && res_arr->is_array() && !res_arr->as_array().empty()) {
                                    p_reply = res_arr->as_array()[0].as_string_or("");
                                    return p_reply.find("(ok)") != std::string::npos;
                                }
                                return false;
                            },
                            dummy_cancel);
                        if (pres.status != "done") return make_err(pres.detail);
                        ecu::json::Value out_arr = ecu::json::Value::array();
                        for (const auto& l : pres.lines) out_arr.as_array().push_back(l + " (ok)");
                        return make_val(std::move(out_arr));
                    }
                }
            }
        }

        std::string derr;
        auto res = dispatch_lines(s, line_vec, expected_seq, expected_table, timeline_ptr, fps, after_ms, drag_hz,
                                  intent, client_label, channel_id, continuous, keep_open, (op == "step"), derr,
                                  nullptr, std::nullopt, requested_mode, false, {}, wait_for_change, roi, feedback_mode);
        if (!derr.empty()) return make_err(derr);
        return res;
    }

    if (op == "point") {
        const auto* iv = req.get("instruction");
        const std::string inst = (iv && iv->is_string()) ? iv->as_string() : "";
        if (inst.empty()) return make_err("point 缺少 instruction 参数");
        std::string oerr;
        PlannedFrame plan;
        auto snap = observe_snapshot(s, false, oerr, nullptr, std::chrono::steady_clock::time_point::max(),
                                     -1, std::nullopt, &plan);
        if (!snap) return make_err(oerr.empty() ? "暂无共享画面" : oerr);
        ecu::point::PointRequest preq;
        preq.instruction = inst;
        preq.mode = requested_mode;
        preq.provider_spec = (req.get("provider") && req.get("provider")->is_string())
                                 ? req.get("provider")->as_string()
                                 : cfg_.provider;
        if (const char* du = std::getenv("EX_C_USE_DEXTER_URL")) preq.dexter_url = du;
        std::atomic<bool> dummy_cancel{false};
        auto pres = ecu::point::execute_point(
            preq,
            *snap,
            [&](const std::string& p_line, std::string& p_reply) -> bool {
                std::string e_out;
                std::vector<std::string> one = {p_line};
                auto v = dispatch_lines(s, one, std::nullopt, "", nullptr, 60, 0, 0, inst, "mcp",
                                        channel_id, continuous, keep_open, false, e_out, nullptr,
                                        snap->hold_generation, requested_mode, false, {}, false, false, {}, &plan);
                if (!e_out.empty()) { p_reply = e_out; return false; }
                if (const auto* res_arr = v.get("value"); res_arr && res_arr->is_array() && !res_arr->as_array().empty()) {
                    p_reply = res_arr->as_array()[0].as_string_or("");
                    return p_reply.find("(ok)") != std::string::npos;
                }
                return false;
            },
            dummy_cancel);
        if (pres.status != "done") return make_err(pres.detail);
        ecu::json::Value vo = ecu::json::Value::object();
        vo["status"] = pres.status;
        vo["detail"] = pres.detail;
        ecu::json::Value la = ecu::json::Value::array();
        for (const auto& l : pres.lines) la.as_array().push_back(l);
        vo["lines"] = std::move(la);
        return make_val(std::move(vo));
    }

    if (op == "run_task") {
        const auto* tv = req.get("text");
        const std::string text = (tv && tv->is_string()) ? tv->as_string() : "";
        if (text.empty()) return make_err("run_task 缺少 text 任务描述");
        const std::string prov = (req.get("provider") && req.get("provider")->is_string())
                                     ? req.get("provider")->as_string()
                                     : "";
        const std::string mode_ov = (req.get("mode") && req.get("mode")->is_string())
                                        ? req.get("mode")->as_string()
                                        : "";
        if (req.contains("mode")) {
            std::lock_guard lock(s->state_mu);
            if (mode_ov.empty() || (mode_ov == "auto" ? !s->automatic_input : !s->allows_input_locked(mode_ov)))
                return make_err("本次任务的输入模式未获允许，请检查 Wingpin 的模式和授权。");
        }
        const int max_turns = (req.get("max_turns") && req.get("max_turns")->is_int())
                                  ? static_cast<int>(req.get("max_turns")->as_int())
                                  : 0;
        const int max_seconds = (req.get("max_seconds") && req.get("max_seconds")->is_int())
                                    ? static_cast<int>(req.get("max_seconds")->as_int())
                                    : 0;
        const int max_refusals = (req.get("max_consecutive_refusals") && req.get("max_consecutive_refusals")->is_int())
                                     ? static_cast<int>(std::clamp<int64_t>(req.get("max_consecutive_refusals")->as_int(),
                                                                            0, ecu::planner::kMaxAllowedConsecutiveRefusals))
                                     : 0;
        auto spec = ecu::planner::resolve_provider(prov.empty() ? cfg_.provider : prov);
        if (spec.is_external()) {
            return make_err("当前为外部 MCP 模式，未选中内置规划模型；请在 Wingpin 设置中选择内置模型或通过 MCP 参数传入 provider。");
        }
        int64_t tid = start_task_on_session(s, text, prov, mode_ov, "user", max_turns, max_seconds, max_refusals);
        ecu::json::Value out = ecu::json::Value::object();
        out["id"] = tid;
        out["task_id"] = std::to_string(tid);
        out["state"] = "active";
        out["title"] = text;
        return make_val(std::move(out));
    }

    return make_err("不支持的 Hub 操作: " + op);
}

void Hub::emit_task_updated(const std::shared_ptr<Session>& s, const ecu::json::Value& task,
                            const std::string& reply_kind) {
    if (!s || !s->alive.load()) return;
    s->state_cv.notify_all();
    ecu::json::Value tu = ecu::json::Value::object();
    if (const auto* tid = task.get("task_id")) tu["task_id"] = *tid;
    else if (const auto* idv = task.get("id"); idv && idv->is_int()) tu["task_id"] = std::to_string(idv->as_int());
    if (const auto* st = task.get("state")) tu["state"] = *st;
    if (const auto* ti = task.get("title")) tu["title"] = *ti;
    if (const auto* no = task.get("notes")) tu["notes"] = *no;
    if (const auto* orig = task.get("origin")) tu["origin"] = *orig;
    if (s->owner && !reply_kind.empty()) tu["reply_kind"] = reply_kind;
    s->send_envelope("task.updated", std::move(tu));
}

void Hub::stop_active_tasks(const std::shared_ptr<Session>& s, const std::string& state) {
    if (!s) return;
    std::lock_guard transition(s->transition_mu);
    std::vector<ecu::json::Value> changed;
    {
        std::lock_guard<std::mutex> lock(s->state_mu);
        s->task_cancel->store(true);
        s->reply.reset();
        for (auto& t : s->tasks) {
            if (t.get("state") && t.get("state")->as_string_or("") == "active") {
                s->cancel_waits_locked();
                t["state"] = state;
                changed.push_back(t);
            }
        }
    }
    for (const auto& t : changed) {
        emit_task_updated(s, t);
    }
}

std::optional<ecu::planner::FrameSnapshot> Hub::observe_snapshot(
    const std::shared_ptr<Session>& s, bool wait_for_frame, std::string& err_out,
    const std::atomic_bool* cancelled, std::chrono::steady_clock::time_point deadline,
    double captured_after, std::optional<uint64_t> after_seq, PlannedFrame* plan) {
    using namespace std::chrono;
    if (!s || !s->alive.load()) {
        err_out = "会话未连接";
        return std::nullopt;
    }
    std::unique_lock lock(s->state_mu);
    const auto observed_stop = s->stop_generation;
    auto stopped = [&] {
        return !s->alive.load() || s->stop_generation != observed_stop || (cancelled && cancelled->load());
    };
    auto fail = [&](const std::string& text) -> std::optional<ecu::planner::FrameSnapshot> {
        err_out = text;
        return std::nullopt;
    };
    // A brief web focus check must not end a built-in task. Never block an
    // external pointer request on an old target. Stop and task deadlines win.
    const auto privacy_deadline = std::min(deadline, steady_clock::now() + seconds(30));
    auto ready = [&] {
        if (s->ring.empty()) return false;
        const auto& f = s->ring.back();
        return f.width > 0 && f.height > 0 && !f.raw_jpeg.empty() &&
               (!after_seq || f.seq > *after_seq) && f.captured_after(captured_after);
    };
    if (wait_for_frame && !ready() && !s->privacy_blocked_locked()) {
        s->state_cv.wait_until(lock, std::min(deadline, steady_clock::now() + milliseconds(1200)), [&] {
            return ready() || s->privacy_blocked_locked() || stopped();
        });
        if (!ready() && !s->privacy_blocked_locked() && !stopped() && steady_clock::now() < deadline) {
            lock.unlock();
            s->send_envelope("media.frame.refresh", json::Value::object());
            lock.lock();
            if (!ready() && !s->privacy_blocked_locked() && !stopped() && steady_clock::now() < deadline) {
                s->state_cv.wait_until(lock, std::min(deadline, steady_clock::now() + milliseconds(2300)), [&] {
                    return ready() || s->privacy_blocked_locked() || stopped();
                });
            }
        }
    }
    if (!wait_for_frame && !s->privacy_blocked_locked() && !s->ring.empty() &&
        (s->ring.back().width == 0 || s->ring.back().height == 0)) {
        s->state_cv.wait_until(lock, std::min(deadline, steady_clock::now() + milliseconds(150)), [&] {
            return s->ring.empty() || (s->ring.back().width > 0 && s->ring.back().height > 0) ||
                   s->privacy_blocked_locked() || stopped();
        });
    }
    if (s->privacy_blocked_locked() && wait_for_frame) {
        s->state_cv.wait_until(lock, privacy_deadline, [&] {
            return !s->privacy_blocked_locked() || stopped();
        });
        if (!s->privacy_blocked_locked() && !ready() && !stopped() && steady_clock::now() < deadline) {
            lock.unlock();
            s->send_envelope("media.frame.refresh", json::Value::object());
            lock.lock();
            if (!s->privacy_blocked_locked() && !ready() && !stopped() && steady_clock::now() < deadline) {
                s->state_cv.wait_until(lock, std::min(deadline, steady_clock::now() + milliseconds(1500)), [&] {
                    return ready() || s->privacy_blocked_locked() || stopped();
                });
            }
        }
    }
    if (stopped()) return fail("操作已停止。");
    if (steady_clock::now() >= deadline) return fail("任务已达到超时上限。");
    if (s->privacy_blocked_locked()) return fail("隐私保护已暂停共享。" + s->privacy_reason_locked());
    if (s->ring.empty()) return fail("暂无共享画面");
    const FrameEntry& newest = s->ring.back();
    if (newest.width <= 0 || newest.height <= 0 || newest.raw_jpeg.empty())
        return fail("当前画面或该帧尺寸不完整，已停止以避免使用错误坐标。");
    if (!ready()) return fail("没有收到操作后的新画面，已停止任务以避免重复操作。");
    if (plan) {
        plan->seq = newest.seq;
        plan->geometry_generation = s->geometry_generation.load();
        plan->stop_generation = observed_stop;
        plan->jpeg = newest.raw_jpeg;
        plan->deadline = deadline;
    }
    ecu::planner::FrameSnapshot snap;
    snap.seq = newest.seq;
    snap.hold_generation = newest.hold_generation;
    snap.width = newest.width;
    snap.height = newest.height;
    snap.jpeg_b64 = newest.jpeg_b64;
    snap.target_app = s->target_app;
    snap.last_input = s->last_input;
    snap.app_only = s->capture_mode == "app" || !s->target_app.empty();
    snap.changed = true;
    return snap;
}

int64_t Hub::start_task_on_session(const std::shared_ptr<Session>& s,
                                   const std::string& text,
                                   const std::string& provider_override,
                                   const std::string& mode_override,
                                   const std::string& origin,
                                   int max_turns,
                                   int max_seconds,
                                   int max_consecutive_refusals,
                                   bool local_input,
                                   const std::string& reply_to) {
    std::string eff_provider = provider_override.empty() ? cfg_.provider : provider_override;
    std::lock_guard transition(s->transition_mu);
    if (!s->alive.load()) return 0;
    Session::Dialogue dialogue;
    std::optional<uint64_t> reply_frame;
    if (!reply_to.empty()) {
        std::lock_guard lock(s->state_mu);
        if (!local_input || !s->owner || !s->reply || s->reply->task != reply_to ||
            s->reply->mode != (s->automatic_input ? "auto" : s->mode) ||
            s->task_cancel->load() || s->planner_task_id || !s->active_channel.empty() ||
            s->action_busy || !s->pending.empty() || s->privacy_blocked_locked() ||
            s->video_control || s->ring.empty()) return 0;
        reply_frame = s->ring.back().seq;
        dialogue = std::move(*s->reply);
        s->reply.reset();
        eff_provider = dialogue.provider;
    }
    stop_active_tasks(s, "stopped");
    auto token = std::make_shared<std::atomic_bool>(false);

    int64_t tid = 0;
    std::string mode_snap;
    ecu::json::Value task_rec = ecu::json::Value::object();
    const bool reject_external = ecu::planner::resolve_provider(eff_provider).is_external();
    {
        std::lock_guard<std::mutex> lock(s->state_mu);
        s->cancel_audio_locked();
        s->task_cancel = token;
        tid = s->next_task_id++;
        s->planner_task_id = tid;
        s->planner_table = {};
        // Preserve active external MCP input/drive channel when running a parallel user API task.
        if (s->active_channel.empty()) s->reset_input_locked();
        mode_snap = mode_override.empty() ? (s->automatic_input ? "auto" : s->mode) : mode_override;
        task_rec["id"] = tid;
        task_rec["task_id"] = std::to_string(tid);
        task_rec["state"] = reject_external ? "failed" : "active";
        // Do not expose the user's follow-up text in history, memory or MCP titles.
        task_rec["title"] = dialogue.turns.empty() ? text : dialogue.turns.front().first;
        task_rec["origin"] = origin;
        task_rec["mode"] = mode_snap;
        ecu::json::Value notes = ecu::json::Value::array();
        if (reject_external) {
            notes.as_array().push_back("当前为外部 MCP 模式，未配置并行自备 API；请先选择内置或自备模型。");
        }
        task_rec["notes"] = std::move(notes);
        s->tasks.push_back(task_rec);
    }
    emit_task_updated(s, task_rec);
    if (reject_external) return tid;

    launch([this, s, tid, text, eff_provider, mode_snap, max_turns, max_seconds, max_consecutive_refusals,
            token, local_input, reply_frame, dialogue = std::move(dialogue)]() mutable {
        ecu::planner::TaskRequest treq;
        treq.task_id = tid;
        treq.text = text;
        treq.dialogue = std::move(dialogue.turns);
        treq.inherited_form_only = dialogue.form_only;
        treq.provider_spec = eff_provider;
        treq.mode = mode_snap;
        treq.max_turns = max_turns;
        treq.max_seconds = max_seconds;
        ecu::planner::PlannerHost host;
        host.owner_conversation = local_input && s->owner;
        host.refusal_limit = [s, max_consecutive_refusals] {
            std::lock_guard lock(s->state_mu);
            // A task may request a stricter limit, never raise the owner's live limit.
            return max_consecutive_refusals > 0
                ? std::min(s->max_consecutive_refusals, max_consecutive_refusals)
                : s->max_consecutive_refusals;
        };
        const auto deadline = max_seconds > 0
            ? std::chrono::steady_clock::now() + std::chrono::seconds(max_seconds)
            : std::chrono::steady_clock::time_point::max();
        int64_t planned_generation = -1;
        PlannedFrame plan;
        std::optional<uint64_t> after_seq = reply_frame;
        double captured_after = -1;
        auto ax_retry_after = std::chrono::steady_clock::time_point::min();
        host.observe = [this, s, token, deadline, &planned_generation, &plan, &after_seq, &captured_after](std::string& err_out) {
            auto frame = observe_snapshot(s, true, err_out, token.get(), deadline, captured_after, after_seq, &plan);
            if (!frame) return frame;
            planned_generation = frame->hold_generation;
            std::lock_guard lock(s->state_mu);
            frame->browser_address_guard = s->capture_mode == "app" &&
                s->capabilities.contains("browser.address-guard") && !s->native_busy_locked();
            return frame;
        };
        host.require_new_frame = [s, token, &after_seq](uint64_t seq) {
            after_seq = std::max(after_seq.value_or(0), seq);
            if (s->alive.load() && !token->load())
                s->send_envelope("media.frame.refresh", ecu::json::Value::object());
        };
        host.attach_controls = [this, s, token, deadline, &planned_generation, &ax_retry_after]
                               (planner::FrameSnapshot& frame) {
            bool can_query_ax = false;
            {
                std::lock_guard lock(s->state_mu);
                can_query_ax = !token->load() && s->capabilities.contains("native.accessibility") &&
                               !s->native_busy_locked() && !s->privacy_blocked_locked() &&
                               s->hold_generation == planned_generation &&
                               std::chrono::steady_clock::now() >= ax_retry_after;
            }
            if (can_query_ax) {
                const auto ax_deadline = std::min(deadline, std::chrono::steady_clock::now() +
                                                            std::chrono::milliseconds(96));
                // This budget is for optional planner context only. Privacy
                // inspection, confirmations, and post-action fences are separate.
                // Never reuse a previous control table, including after a timeout.
                auto query = [&](const char* op, std::optional<int64_t> window, int budget_ms) {
                    using namespace std::chrono;
                    const auto remaining = duration_cast<milliseconds>(ax_deadline - steady_clock::now()).count();
                    if (remaining <= 0) return make_err("任务已超时");
                    auto response = run_native_query(s, op, window,
                        static_cast<int>(std::min<int64_t>(budget_ms, remaining)), token.get());
                    if (const auto* e = response.get("error"); e && e->as_string_or("") == "原生窗口查询超时")
                        ax_retry_after = steady_clock::now() + seconds(4);
                    return response;
                };
                auto win_res = query("native_windows", std::nullopt, 40);
                if (const auto* wval = win_res.get("value"); wval && wval->is_object() && !token->load()) {
                    if (auto picked = pick_planner_window(*wval, frame.target_app)) {
                        auto ctl_res = query("native_controls", picked->first, 80);
                        if (const auto* err = ctl_res.get("error");
                            err && err->as_string_or("") == "window_accessibility_unavailable" &&
                            frame.app_only && !frame.target_app.empty() && !token->load()) {
                            if (auto parent = enclosing_native_window(*wval, picked->first))
                                ctl_res = query("native_controls", *parent, 80);
                        }
                        if (const auto* cval = ctl_res.get("value"); cval && cval->is_object() && !token->load()) {
                            if (const auto* nt = cval->get("native_table"); nt && nt->is_object()) {
                                const std::string tid = nt->get("table") ? nt->get("table")->as_string_or("") : "";
                                const std::string formatted = format_native_controls_for_planner(*nt, 60);
                                if (!tid.empty() && !formatted.empty()) {
                                    frame.native_table_id = tid;
                                    frame.native_window_label = picked->second;
                                    frame.native_controls_text = formatted;
                                }
                            }
                        }
                    }
                }
                std::lock_guard<std::mutex> lock(s->state_mu);
                if (s->native_busy_locked() || s->planner_table.id != frame.native_table_id) {
                    frame.native_table_id.clear();
                    frame.native_window_label.clear();
                    frame.native_controls_text.clear();
                }
            }
        };
        host.frame_current = [s, &planned_generation] {
            std::lock_guard lock(s->state_mu);
            return !s->privacy_blocked_locked() && s->hold_generation == planned_generation;
        };
        host.execute_line = [this, s, token, &planned_generation, &plan, &after_seq, &captured_after, automatic = mode_snap == "auto", guide = mode_snap == "guide"]
            (const std::string& line, const std::string& route, const std::string& expected_table,
             const planner::BrowserGuard* browser_guard) -> planner::ActionReply {
            using State = planner::ActionReply::State;
            auto parsed = ecu::commands::parse_line(line);
            const bool needs_table = parsed && std::holds_alternative<ecu::commands::ParsedCommand>(*parsed) &&
                                     std::get<ecu::commands::ParsedCommand>(*parsed).is_element_ref();
            // Guide points use the separate, same-frame ax.elements table in dispatch_lines.
            const bool guide_point = guide && needs_table &&
                std::get<ecu::commands::ParsedCommand>(*parsed).verb == "el_point";
            if (needs_table && expected_table.empty() && !guide_point) {
                return {State::refused, "确认没有发送，当前画面未提供可用原生控件表，请改用像素坐标操作。"};
            }
            bool k_open = false;
            std::string e_out;
            std::vector<std::string> one = {line};
            // Both automatic and fixed input need a post-action capture.
            // A timed hold/release sequence must not stall in the middle.
            const bool feedback = !line.starts_with("hold ") && !line.starts_with("release ") &&
                                  !line.starts_with("wait ") && route != "dry-run" && route != "guide";
            std::optional<planner::BrowserGuard> fenced_guard;
            if (browser_guard) {
                if (!after_seq) return {State::refused, "地址栏操作缺少上一条回执，已拦截。"};
                fenced_guard = *browser_guard;
                fenced_guard->after_seq = *after_seq;
                fenced_guard->captured_after = captured_after;
                browser_guard = &*fenced_guard;
            }
            auto res = dispatch_lines(s, one, std::nullopt, needs_table ? expected_table : "", nullptr, 60,
                                      feedback ? 140 : 0, 0, browser_guard
                                          ? (browser_guard->kind == planner::BrowserGuard::Kind::fill ? "填写网址" : "按下回车")
                                          : line, "builtin",
                                      "", false, k_open, true, e_out, token.get(), planned_generation, route,
                                      false, {}, false, false, {}, &plan, browser_guard);
            if (!e_out.empty()) {
                if (e_out.starts_with("stale_frame:")) {
                    return {State::refused, "确认没有发送，画面映射已变化，请核对最新画面后继续。"};
                }
                if (e_out.starts_with("stale_table")) {
                    return {State::refused, "确认没有发送，原生控件列表已失效：" + e_out + "。查看最新画面，仅使用新表中可确认的编号。没有新表时改用可见目标的像素坐标。"};
                }
                return {State::interrupted, e_out};
            }
            const auto* value = res.get("value");
            const auto* arr = value ? value->get("results") : nullptr;
            if (!arr || !arr->is_array() || arr->as_array().empty())
                return {State::interrupted, "未收到操作结果"};
            auto reply = arr->as_array().front().as_string_or("");
            const auto app_only = [&] {
                std::lock_guard<std::mutex> lock(s->state_mu);
                return s->capture_mode == "app" || !s->target_app.empty();
            };
            if (automatic && value->get("route_refused") && value->get("route_refused")->as_bool()) {
                std::cerr << "ecu-hub builtin action route_refused\n" << std::flush;
                if (app_only())
                    return {State::refused, "确认没有发送。仅共享一个应用，请使用窗口内的控件或应用内快捷键。"};
                return {State::refused, "后台不支持此系统快捷键，确认没有发送。优先用窗口内的控件，确需前台时才用 drive。"};
            }
            if (value->get("safe_refusal") && value->get("safe_refusal")->as_bool()) {
                const std::string reason = value->get("refusal_reason")
                    ? value->get("refusal_reason")->as_string_or(reply)
                    : reply;
                std::cerr << "ecu-hub builtin action refused safely\n" << std::flush;
                if (reason == "replacement_unsupported") {
                    return {State::refused, "当前控件不支持直接替换，确认没有写入。先核对焦点和选区，再选择可用的编辑方式。不要追加或提交。"};
                }
                if (browser_guard && reason.starts_with("stale_target")) {
                    return {State::refused, "未能确认地址栏、网址或窗口，已拦截当前操作。"};
                }
                if (reason.starts_with("stale_target")) {
                    if (reason.find("no visible target window at this point") != std::string::npos) {
                        if (automatic && !app_only()) {
                            return {State::refused, "确认没有发送，该坐标不在目标应用的可见窗口内：" + reason + "。已附最新画面，请瞄准目标窗口内部重试，或目标在窗口外时改用 drive 前台。"};
                        }
                        return {State::refused, "确认没有发送，该坐标不在目标应用的可见窗口内：" + reason + "。已附最新画面，请核对目标窗口位置并瞄准窗口内坐标重试。"};
                    }
                    return {State::refused, "确认没有发送，页面或窗口在思考期间已变化：" + reason + "。已附最新画面，请核对当前位置后继续。"};
                }
                if (reason.starts_with("no_target_app") || reason.starts_with("off_target_") ||
                    reason.starts_with("window coordinates unavailable")) {
                    const std::string prefix = "确认没有发送，未能命中目标应用或可见窗口：" + reason + "。";
                    if (app_only())
                        return {State::refused, prefix + "只在共享应用内重新定位。窗口不可用时用 note 请用户恢复窗口或调整共享范围。"};
                    if (automatic)
                        return {State::refused, prefix + "核对目标窗口，只有任务确需前台且已获授权才用 drive。"};
                    return {State::refused, prefix + "请在当前模式下重新定位目标窗口，不能自行切换模式。"};
                }
                return {State::refused, "确认没有发送：" + reason + "。请根据最新画面调整操作。"};
            }
            if (!value->get("executed") || !value->get("executed")->as_bool()) {
                std::cerr << "ecu-hub builtin action interrupted\n" << std::flush;
                // The command echo can contain user input. Return an
                // actionable diagnosis without copying typed text into notes.
                if (reply.ends_with(" (replacement_unverified)"))
                    return {State::interrupted, "已尝试替换文本，但无法核对完整内容。请检查输入框，避免重复填写"};
                if (reply.ends_with(" (selection_unverified)"))
                    return {State::interrupted, "未能核对文本选区。请检查输入焦点和选中范围"};
                if (reply.ends_with(" (cancelled)"))
                    return {State::interrupted, "本次操作未获确认"};
                if (reply.starts_with(line + " (") && reply.ends_with(')'))
                    reply = reply.substr(line.size() + 2, reply.size() - line.size() - 3);
                return {State::interrupted, reply};
            }
            if (const auto* seq = value->get("feedback_after_seq"); seq && seq->is_int())
                after_seq = static_cast<uint64_t>(seq->as_int());
            if (const auto* after = value->get("feedback_after"); after && after->is_number())
                captured_after = std::max(captured_after, after->as_double());
            std::optional<bool> changed;
            if (value->get("fresh_frame") && value->get("fresh_frame")->as_bool() && value->get("changed"))
                changed = value->get("changed")->as_bool();
            return {State::executed, reply, changed};
        };
        host.on_say = [s, token](const std::string& txt) {
            if (!s->alive.load() || token->load()) return;
            ecu::json::Value sv = ecu::json::Value::object();
            sv["text"] = txt;
            s->send_envelope("say", std::move(sv));
        };
        host.on_progress = [this, s, tid, token](const std::string& st, const std::string& summary, int turns) {
            std::lock_guard transition(s->transition_mu);
            if (token->load()) return;
            std::optional<ecu::json::Value> upd;
            {
                std::lock_guard<std::mutex> lock(s->state_mu);
                for (auto& t : s->tasks) {
                    if (t.get("id") && t.get("id")->is_int() && t.get("id")->as_int() == tid) {
                        if (t.get("state") && t.get("state")->as_string_or("") != "active") return;
                        if (!summary.empty()) {
                            ecu::json::Value notes = ecu::json::Value::array();
                            notes.as_array().push_back(summary);
                            t["notes"] = std::move(notes);
                        }
                        t["turns"] = static_cast<int64_t>(turns);
                        if (st != "active") t["state"] = st;
                        upd = t;
                        break;
                    }
                }
            }
            if (upd) emit_task_updated(s, *upd);
        };

        auto result = ecu::planner::run_task_loop(treq, host, *token);
        std::lock_guard transition(s->transition_mu);
        if (token->load()) return;
        std::string final_state = "done";
        if (result.status == "stopped") final_state = "stopped";
        else if (result.status == "error" || result.status == "timeout" || result.status == "max_turns") final_state = "failed";

        bool reset_label = false;
        std::string reply_kind;
        std::optional<ecu::json::Value> final_task;
        {
            std::lock_guard<std::mutex> lock(s->state_mu);
            if (s->task_cancel == token) {
                s->planner_table = {};
                s->planner_task_id = 0;
                reset_label = s->active_channel.empty();
                if (reset_label) s->reset_input_locked();
                if (local_input && s->owner && reset_label && !s->video_control &&
                    !s->privacy_blocked_locked() && s->hold_generation == planned_generation &&
                    !result.reply_kind.empty() && !result.summary.empty()) {
                    dialogue.task = std::to_string(tid);
                    dialogue.provider = eff_provider;
                    dialogue.mode = mode_snap;
                    dialogue.form_only = result.form_only;
                    dialogue.turns = std::move(treq.dialogue);
                    dialogue.turns.emplace_back(text, result.summary);
                    // Retain the original task and the latest five exchanges.
                    if (dialogue.turns.size() > 6) dialogue.turns.erase(dialogue.turns.begin() + 1);
                    s->reply = std::move(dialogue);
                    reply_kind = result.reply_kind;
                }
            }
            for (auto& t : s->tasks) {
                if (t.get("id") && t.get("id")->is_int() && t.get("id")->as_int() == tid) {
                    if (t.get("state") && t.get("state")->as_string_or("") == "active") {
                        t["state"] = final_state;
                    }
                    t["turns"] = static_cast<int64_t>(result.turns);
                    std::string msg = !result.summary.empty() ? result.summary : result.error;
                    if (!msg.empty()) {
                        ecu::json::Value notes = ecu::json::Value::array();
                        notes.as_array().push_back(msg);
                        t["notes"] = std::move(notes);
                    }
                    final_task = t;
                    break;
                }
            }
        }
        if (final_task) emit_task_updated(s, *final_task, reply_kind);

        if (reset_label && s->alive.load()) {
            // Planner-level task completion/refusal pause leaves the shared scope
            // live. Genuine emergency stops and takeovers go through stop_session().
            ecu::json::Value lbl = ecu::json::Value::object();
            lbl["label"] = "Listening";
            lbl["control_active"] = false;
            s->send_envelope("computer.label.updated", std::move(lbl));
        }
    });

    return tid;
}

ecu::json::Value Hub::dispatch_lines(const std::shared_ptr<Session>& s,
                                     const std::vector<std::string>& line_arr,
                                     std::optional<uint64_t> expected_seq,
                                     const std::string& expected_table,
                                     const ecu::json::Value* timeline_ptr,
                                     int fps,
                                     int after_ms,
                                     int drag_hz,
                                     const std::string& intent,
                                     const std::string& client_label,
                                     const std::string& channel_id,
                                     bool continuous,
                                     bool& keep_open,
                                     bool is_step,
                                     std::string& error_out,
                                     const std::atomic_bool* cancelled,
                                     std::optional<int64_t> planned_generation,
                                     const std::string& requested_mode,
                                     bool require_confirmations,
                                     const std::string& video_epoch,
                                     bool wait_for_change,
                                     bool roi,
                                     const std::string& feedback_mode,
                                     const PlannedFrame* plan,
                                     const planner::BrowserGuard* browser_guard) {
    error_out.clear();
    auto fail = [&](const std::string& msg) -> ecu::json::Value {
        error_out = msg;
        return make_err(msg);
    };
    const bool has_timeline = (timeline_ptr != nullptr);
    const size_t max_lines = has_timeline ? 64 : 32;
    if (line_arr.empty() || line_arr.size() > max_lines) return fail("invalid lines");
    if (!expected_table.empty() && has_timeline) {
        return fail("一次使用一个控件编号，请重新查看后执行下一步。");
    }

    using Clock = std::chrono::steady_clock;
    using Millis = std::chrono::milliseconds;
    const auto task_deadline = plan ? plan->deadline : Clock::time_point::max();
    auto capped_ms = [&](int limit) {
        const auto now = Clock::now();
        const auto end = std::min(task_deadline, now + Millis(limit));
        return std::max(0, static_cast<int>(std::chrono::ceil<Millis>(end - now).count()));
    };
    // Releasing held inputs must remain possible even after a geometry change.
    const bool bind_plan = plan && !line_arr.front().starts_with("release ") &&
                           !line_arr.front().starts_with("wait ");
    auto before_write = [&] {
        // This final check also runs inside the WebSocket write lock. Return
        // stale_frame ONLY when no command bytes could have been sent.
        if (Clock::now() >= task_deadline) {
            error_out = "任务已达到超时上限。";
        } else if (bind_plan && (s->geometry_pending.load() ||
                                s->geometry_generation.load() != plan->geometry_generation)) {
            error_out = "stale_frame: 共享画面的尺寸、位置或缩放已变化，请重新观察。";
        } else {
            return true;
        }
        return false;
    };
    const std::string lane_owner = (client_label == "builtin")
        ? "builtin"
        : (channel_id.empty() ? "mcp" : channel_id);
    uint64_t frame_seq = 0;
    uint64_t wire_seq = 0;
    std::string before_display;
    std::string task_turn;
    uint64_t before_ax_version = 0;
    int64_t hold_gen = 0, stop_gen = 0;
    std::string before_jpeg;
    std::string mode_snapshot;
    bool automatic_snapshot = false;
    {
        std::unique_lock<std::mutex> lock(s->state_mu);
        if (s->privacy_blocked_locked()) return fail("隐私保护已暂停共享。" + s->privacy_reason_locked());
        if (planned_generation && *planned_generation != s->hold_generation)
            return fail("stale_frame：隐私保护状态已变化，请重新查看画面。");
        // Snapshot cancellation before waiting for either the frame mapping or
        // input lane. A queued operation may never inherit a newer grant.
        hold_gen = s->hold_generation;
        stop_gen = s->stop_generation;
        if (plan && plan->stop_generation != stop_gen) return fail("指令已停止，旧规划已失效。");
        auto revoked = [&] {
            return !s->alive.load() || (cancelled && cancelled->load()) || s->stop_generation != stop_gen ||
                   s->privacy_blocked_locked() || s->hold_generation != hold_gen;
        };
        // Binary may precede its metadata. Wait before claiming the input lane
        // and recheck lane ownership after the lock is reacquired.
        if (bind_plan && s->geometry_pending.load()) {
            s->state_cv.wait_until(lock, std::min(task_deadline, Clock::now() + Millis(100)), [&] {
                return !s->geometry_pending.load() || revoked();
            });
        }
        if (s->action_busy && !revoked()) {
            // Different tracks arbitrate on the input lane. Reject same-track
            // overlap immediately, as before.
            if (s->input_owner == lane_owner) return fail("busy: another input is running");
            const auto lane_wait = Millis(lane_owner == "builtin" ? 8000 : 1500);
            s->state_cv.wait_until(lock, std::min(task_deadline, Clock::now() + lane_wait), [&] {
                return !s->action_busy || revoked();
            });
        }
        if (revoked()) return fail("操作已停止或隐私状态已变化。");
        if (!before_write()) return make_err(error_out);
        if (s->action_busy) return fail("busy: another input is running");
        mode_snapshot = requested_mode.empty() ? s->default_input_locked(channel_id) : requested_mode;
        automatic_snapshot = s->automatic_input;
        if (!s->allows_input_locked(mode_snapshot)) return fail("当前模式或授权不允许此操作。");
        if (s->automatic_input && !s->reported_held.empty() && mode_snapshot != s->last_input)
            return fail("请先在原模式松开按键或鼠标。");
        if (!s->ring.empty()) {
            frame_seq = s->ring.back().seq;
            before_jpeg = s->ring.back().raw_jpeg;
            before_display = s->ring.back().display;
        }
        wire_seq = frame_seq;
        if (bind_plan) {
            if (s->ring.empty() || plan->seq > frame_seq)
                return fail("stale_frame: 规划画面已失效，请重新观察。");
            // Keep the observed seq so the client can reject moved targets.
            // An evicted frame can only be substituted by a byte-identical
            // heartbeat after an uninterrupted run of the same mapping.
            if (browser_guard) {
                // A verified browser continuation has its own post-action
                // observation and a live AX guard. Never relabel coordinates.
                if (frame_seq <= browser_guard->after_seq ||
                    !s->ring.back().captured_after(browser_guard->captured_after) || s->capture_mode != "app" ||
                    !s->capabilities.contains("browser.address-guard") || s->native_busy_locked())
                    return fail("stale_frame: 地址栏操作需要重新观察。");
            } else if (plan->seq >= s->ring.front().seq || plan->jpeg != before_jpeg) {
                wire_seq = plan->seq;
            }
        }
        // Video has its own cancellation token and epoch. Do not treat it
        // as a built-in planner task or let an MCP client forge task ownership.
        if (cancelled && video_epoch.empty()) {
            if (cancelled != s->task_cancel.get() || s->planner_task_id <= 0) return fail("任务已失效。");
            task_turn = "task:" + std::to_string(s->planner_task_id);
        }
        before_ax_version = s->ax_version;
#ifdef _WIN32
        if (s->ring.empty() || s->ring.back().width <= 0 || s->ring.back().height <= 0)
            return fail("stale_frame：需要一张带完整映射的新画面。");
#endif
        if (expected_seq) {
            const bool valid = video_epoch.empty()
                ? (*expected_seq == frame_seq)
                : s->video_frame_compatible_locked(*expected_seq);
            if (!valid) {
                return fail("stale_frame：画面已更新，请重新观察后再操作");
            }
        }
        if (!expected_table.empty()) {
            const auto& binding = task_turn.empty() ? s->external_table : s->planner_table;
            if (binding.id != expected_table || binding.hold_generation != hold_gen ||
                binding.display != before_display || (!task_turn.empty() && s->native_busy_locked())) {
                return fail("stale_table: 控件列表已失效，请重新查看。");
            }
        }
        s->reply.reset();
        s->action_busy = true;
        s->input_owner = lane_owner;
    }
    struct BusyGuard {
        std::shared_ptr<Session> sess;
        ~BusyGuard() {
            std::lock_guard<std::mutex> lock(sess->state_mu);
            sess->action_busy = false;
            sess->input_owner.clear();
            sess->state_cv.notify_all();
        }
    } busy_guard{s};
    auto can_send = [&] {
        std::lock_guard lock(s->state_mu);
        const auto& binding = task_turn.empty() ? s->external_table : s->planner_table;
        const bool valid_table = expected_table.empty() ||
            (binding.id == expected_table && binding.hold_generation == hold_gen &&
             binding.display == before_display && !s->ring.empty() && s->ring.back().display == before_display &&
             (task_turn.empty() || !s->native_busy_locked()));
        return (!browser_guard || !s->native_busy_locked()) && valid_table && s->alive.load() && !(cancelled && cancelled->load()) && s->allows_input_locked(mode_snapshot) &&
               (!s->automatic_input || s->reported_held.empty() || s->last_input == mode_snapshot) &&
               s->stop_generation == stop_gen && s->hold_generation == hold_gen && !s->privacy_blocked_locked();
    };

        // Validate the complete timeline before scheduling any ControlCue.
        struct CueSpec {
            std::string id;
            int64_t offset_us = 0;
        };
        std::vector<CueSpec> cues;
        std::vector<std::string> expanded_lines;
        std::vector<ecu::commands::ParsedCommand> parsed_cmds;
        std::string cue_tag;
        if (has_timeline) {
            if (!timeline_ptr->is_array()) return fail("timeline 必须是数组");
            const auto& tl = timeline_ptr->as_array();
            if (fps < 1 || fps > 120) return fail("fps 须在 1 到 120 之间");
            if (tl.size() != line_arr.size() || tl.empty() || tl.size() > 64) {
                return fail("时间轴长度须与指令数一致（1–64）");
            }
            cue_tag = ecu::crypto::random_hex(16);
            int64_t prev_frame = -1;
            std::set<std::string> tl_held;
            for (size_t i = 0; i < line_arr.size(); ++i) {
                if (!tl[i].is_int()) return fail("时间轴帧号必须是整数");
                const int64_t f = tl[i].as_int();
                if (i == 0 && f != 0) return fail("时间轴必须从第 0 帧开始");
                if (f < prev_frame || f > 5 * fps) {
                    return fail("时间轴须单调不减且总时长不超过 5 秒");
                }
                const std::string& line = line_arr[i];
                auto parsed = ecu::commands::parse_line(line);
                if (!parsed) return fail("存在空指令或无法识别的指令");
                if (std::holds_alternative<ecu::commands::ParseError>(*parsed)) {
                    return fail(std::get<ecu::commands::ParseError>(*parsed).message);
                }
                const auto& pcmd = std::get<ecu::commands::ParsedCommand>(*parsed);
                if (pcmd.verb != "press" && pcmd.verb != "hold" && pcmd.verb != "release" &&
                    pcmd.verb != "move" && pcmd.verb != "click" && pcmd.verb != "double" &&
                    pcmd.verb != "scroll" && pcmd.verb != "drag") {
                    return fail("时间轴仅支持按键或指针指令");
                }
                if (pcmd.verb == "hold" || pcmd.verb == "release") {
                    const auto* kv = pcmd.args.get("key");
                    const std::string key = (kv && kv->is_string()) ? kv->as_string() : "";
                    if (key.empty() || key == "mouse" || key == "all") {
                        return fail("时间轴按住/松开需指定具体按键");
                    }
                    const bool is_hold = (pcmd.verb == "hold");
                    if (is_hold == tl_held.contains(key)) {
                        return fail("时间轴中的 hold 与 release 必须成对匹配");
                    }
                    if (is_hold) tl_held.insert(key);
                    else tl_held.erase(key);
                }
                prev_frame = f;
                expanded_lines.push_back(line);
                parsed_cmds.push_back(pcmd);
                cues.push_back(CueSpec{cue_tag, static_cast<int64_t>(std::llround(f * 1000000.0 / fps))});
            }
            if (!tl_held.empty()) {
                return fail("时间轴结束前必须松开所有按住的按键");
            }
        } else {
            for (const auto& line : line_arr) {
                auto parsed = ecu::commands::parse_line(line);
                if (!parsed) return fail("存在空指令或无法识别的指令");
                if (std::holds_alternative<ecu::commands::ParseError>(*parsed)) {
                    return fail(std::get<ecu::commands::ParseError>(*parsed).message);
                }
                expanded_lines.push_back(line);
                parsed_cmds.push_back(std::get<ecu::commands::ParsedCommand>(*parsed));
            }
        }

        if (!expected_table.empty() && parsed_cmds.size() > 1) {
            if (parsed_cmds.size() > 16) {
                return fail("一次最多并发点击 16 个控件，请分批查看后执行。");
            }
            std::set<int64_t> seen_el_ids;
            for (const auto& cmd : parsed_cmds) {
                const auto* nv = cmd.args.get("n");
                if (cmd.verb != "el_press" || !nv || !nv->is_int() || !seen_el_ids.insert(nv->as_int()).second) {
                    return fail("一次只能并发点击多个独立控件（多条 press #N）或执行单条控件操作，请重新查看后执行下一步。");
                }
            }
        }

        if (mode_snapshot == "guide" && std::any_of(parsed_cmds.begin(), parsed_cmds.end(),
            [](const auto& cmd) { return !cmd.is_guide_safe(); })) {
            return fail("引导模式只允许讲解和标注。");
        }
        const bool want_feedback = (is_step && after_ms > 0);

        bool confirmations_on = true;
        std::set<std::string> reported_held;
        std::string focus_title;
        std::string platform_name;
        {
            std::lock_guard<std::mutex> lock(s->state_mu);
            confirmations_on = require_confirmations || s->confirmations;
            reported_held = s->reported_held;
            focus_title = s->ax_focus_title;
            platform_name = s->platform;
        }

        // Run SafetyGate on every command before emitting computer.commands.
        struct PreparedCmd {
            std::string cid;
            std::string line;
            ecu::commands::ParsedCommand parsed;
            ecu::safety::Verdict verdict;
            ecu::json::Value wire;
        };
        std::vector<PreparedCmd> prepared;
        prepared.reserve(expanded_lines.size());
        for (size_t i = 0; i < expanded_lines.size(); ++i) {
            const auto& pcmd = parsed_cmds[i];
            const std::string& line = expanded_lines[i];
            std::string cid = next_cmd_id(*s);
            ecu::json::Value cobj = ecu::json::Value::object();
            cobj["cmd_id"] = cid;
            cobj["line"] = line;
            cobj["mode"] = mode_snapshot;
            cobj["seq"] = static_cast<int64_t>(wire_seq);
            cobj["frame_seq"] = static_cast<int64_t>(wire_seq);
            if (browser_guard) {
                // Only a verified planner turn can add a precondition. Neither
                // an MCP line nor a spoofed client_label creates these fields.
                if (task_turn.empty() || !video_epoch.empty() || mode_snapshot != "background" ||
                    expanded_lines.size() != 1) return fail("浏览器操作条件已变化，已暂停。");
                cobj["browser_guard"] = browser_guard->kind == planner::BrowserGuard::Kind::fill ? "fill" : "submit";
                cobj["browser_url"] = browser_guard->url;
            }
            if (pcmd.is_element_ref()) {
                auto table = expected_table;
                if (table.empty() && mode_snapshot == "guide" && pcmd.verb == "el_point" && !task_turn.empty()) {
                    std::lock_guard lock(s->state_mu);
                    if (s->guide_frame_seq == wire_seq && s->hold_generation == hold_gen &&
                        s->stop_generation == stop_gen) table = s->guide_table;
                }
                if (table.empty()) return fail("stale_table: 控件列表已失效，请重新查看。");
                const auto* nv = pcmd.args.get("n");
                if (!nv || !nv->is_int()) return fail("invalid element id");
                ecu::json::Value el = ecu::json::Value::object();
                el["table"] = table;
                el["n"] = nv->as_int();
                cobj["element"] = std::move(el);
            }
            if (drag_hz > 0) cobj["drag_hz"] = drag_hz;
            if (!video_epoch.empty()) cobj["video_epoch"] = video_epoch;
            if (!cues.empty()) {
                ecu::json::Value cue_obj = ecu::json::Value::object();
                cue_obj["id"] = cues[i].id;
                cue_obj["offset_us"] = cues[i].offset_us;
                cobj["cue"] = std::move(cue_obj);
            }
            if (!intent.empty() || !client_label.empty()) {
                ecu::json::Value act_info = ecu::json::Value::object();
                if (!intent.empty()) act_info["intent"] = intent;
                if (!client_label.empty()) act_info["client"] = client_label;
                act_info["action"] = browser_guard ? intent : line;
                act_info["index"] = static_cast<int64_t>(i + 1);
                act_info["total"] = static_cast<int64_t>(expanded_lines.size());
                cobj["activity"] = std::move(act_info);
            }
            if (want_feedback && i + 1 == expanded_lines.size()) {
                cobj["feedback_frame"] = true;
            }
            ecu::safety::Verdict verdict;
            {
                std::lock_guard<std::mutex> lock(s->state_mu);
                verdict = s->safety.evaluate(pcmd, confirmations_on, reported_held, focus_title, platform_name);
            }
            prepared.push_back(PreparedCmd{std::move(cid), line, pcmd, std::move(verdict), std::move(cobj)});
        }

        // Fast path: if every command is already allowed, send them in one batch to keep latency minimal.
        bool needs_confirm_or_deny = false;
        for (const auto& p : prepared) {
            if (p.verdict.action != "allow") {
                needs_confirm_or_deny = true;
                break;
            }
        }

        ecu::json::Value results = ecu::json::Value::array();
        bool any_ok = false;
        double feedback_after = -1;
        uint64_t receipt_seq = 0;
        auto record_success = [&](const PreparedCmd& p, const json::Value& result) {
            any_ok = true;
            if (want_feedback) {
                if (const auto* after = result.get("feedback_after"); after && after->is_number())
                    feedback_after = std::max(feedback_after, after->as_double());
            }
            results.as_array().push_back(p.line + " (ok)");
            std::lock_guard lock(s->state_mu);
            s->safety.record_executed(p.parsed, s->reported_held);
        };
        bool route_refused = false;
        bool saw_failure = false;
        bool all_safe_refusal = true;
        std::string first_refusal_reason;
        auto is_safe_refusal = [](std::string_view err, std::string_view via) {
            if (via != "none") return false;
            return err.starts_with("stale_target") ||
                   err.starts_with("stale_table") ||
                   err.starts_with("no_target_app") ||
                   err == "replacement_unsupported" ||
                   err.starts_with("element_disabled") ||
                   err.starts_with("off_target_window") ||
                   err.starts_with("off_target_element") ||
                   err.starts_with("off_target_app") ||
                   err.starts_with("window coordinates unavailable") ||
                   err.starts_with("no_frame_mapping") ||
                   err.starts_with("ax_focus_failed") ||
                   err.starts_with("bad_command:") ||
                   err.starts_with("mouse_held:") ||
                   err.starts_with("open_not_found") ||
                   err.starts_with("open_invalid_url") ||
                   err == "unknown key" ||
                   err == "invalid_key_operation" ||
                   err == "shortcut escapes the shared display";
        };
        auto record_failure = [&](const PreparedCmd& p, const json::Value& r) {
            saw_failure = true;
            const auto* obs = r.get("observed");
            if (mode_snapshot == "background" && prepared.size() == 1 && obs && obs->is_object() &&
                obs->get("route_refused") && obs->get("route_refused")->as_bool()) {
                route_refused = true;
                results.as_array().push_back(p.line + " (后台不支持此系统快捷键，未发送)");
            } else {
                const std::string via = (obs && obs->is_object() && obs->get("via"))
                    ? obs->get("via")->as_string_or("")
                    : "";
                auto err = r.get("error") ? r.get("error")->as_string_or("failed") : "failed";
                if (!is_safe_refusal(err, via)) {
                    all_safe_refusal = false;
                } else if (first_refusal_reason.empty()) {
                    first_refusal_reason = err;
                }
                results.as_array().push_back(p.line + " (" + err + ")");
            }
        };

        // Use the receipt timestamp, not the dispatch worker's wake-up time.
        // A shared batch origin is meaningful but must never enter per-step totals.
        auto report_receipt = [&](const PreparedCmd& p, double sent, double received, bool batch) {
            std::lock_guard transition(s->transition_mu);
            if (!can_send()) return;
            ecu::json::Value report = ecu::json::Value::object();
            report["cmd_id"] = p.cid;
            report[batch ? "batch_ms" : "disp"] = std::max(0.0, (received - sent) * 1000.0);
            s->send_envelope("clock.report", std::move(report));
        };

        if (!needs_confirm_or_deny) {
            std::unique_lock transition(s->transition_mu);
            if (!can_send()) return fail("操作已停止或隐私状态已变化。");
            ecu::json::Value cmds = ecu::json::Value::array();
            {
                std::lock_guard<std::mutex> lock(s->state_mu);
                for (const auto& p : prepared) {
                    s->pending[p.cid] = std::make_shared<PendingReply>();
                    s->pending[p.cid]->input_mode = mode_snapshot;
                    cmds.as_array().push_back(p.wire);
                }
                if (continuous) {
                    s->active_channel = channel_id;
                    keep_open = true;
                }
            }
            const double t_send = steady_now_s();
            ecu::json::Value wdata = ecu::json::Value::object();
            wdata["control_active"] = continuous;
            if (!task_turn.empty()) wdata["turn"] = task_turn;
            wdata["cmds"] = std::move(cmds);
            wdata["frame_seq"] = static_cast<int64_t>(wire_seq);
            if (!s->send_envelope("computer.commands", std::move(wdata), before_write)) {
                std::lock_guard<std::mutex> lock(s->state_mu);
                for (const auto& p : prepared) s->pending.erase(p.cid);
                if (continuous && s->active_channel == channel_id) {
                    s->active_channel.clear();
                    keep_open = false;
                }
                if (!error_out.empty()) return make_err(error_out);
                return fail("客户端已断开");
            }
            transition.unlock();
            for (size_t i = 0; i < prepared.size(); ++i) {
                const auto& p = prepared[i];
                double received_at = 0;
                auto r = s->wait_reply(p.cid, capped_ms(10000), &received_at, &receipt_seq);
                if (!r) {
                    saw_failure = true;
                    all_safe_refusal = false;
                    results.as_array().push_back(p.line + (can_send() ? " (timeout)" :
                        " (cancelled: 操作已中断，可能已执行，请先核对结果)"));
                } else if (r->get("ok") && r->get("ok")->as_bool()) {
                    record_success(p, *r);
                } else {
                    record_failure(p, *r);
                }
                if (r) report_receipt(p, t_send, received_at, prepared.size() > 1);
            }
        } else {
            {
                std::lock_guard transition(s->transition_mu);
                if (!can_send()) return fail("操作已停止或隐私状态已变化。");
                std::lock_guard<std::mutex> lock(s->state_mu);
                if (continuous) {
                    s->active_channel = channel_id;
                    keep_open = true;
                }
            }
            for (size_t i = 0; i < prepared.size(); ++i) {
                const auto& p = prepared[i];
                std::unique_lock transition(s->transition_mu);
                if (!can_send()) return fail("操作已停止或隐私状态已变化。");
                ecu::json::Value sstart = ecu::json::Value::object();
                sstart["control_active"] = continuous;
                sstart["cmd_id"] = p.cid;
                if (automatic_snapshot) sstart["mode"] = mode_snapshot;
                sstart["frame_seq"] = static_cast<int64_t>(wire_seq);
                if (const auto* act = p.wire.get("activity")) sstart["activity"] = *act;
                s->send_envelope("computer.safety.started", std::move(sstart));

                if (p.verdict.action == "deny") {
                    ecu::json::Value sfin = ecu::json::Value::object();
                    sfin["cmd_id"] = p.cid;
                    sfin["outcome"] = "block";
                    sfin["risk"] = p.verdict.risk;
                    sfin["reason"] = p.verdict.reason;
                    s->send_envelope("computer.safety.finished", std::move(sfin));
                    saw_failure = true;
                    if (first_refusal_reason.empty()) first_refusal_reason = p.verdict.reason;
                    results.as_array().push_back(p.line + " (blocked: " + p.verdict.reason + ")");
                    continue;
                }
                if (p.verdict.action == "confirm" && mode_snapshot != "dry-run") {
                    const std::string conf_id = "cnf_" + ecu::crypto::random_hex(12);
                    {
                        std::lock_guard<std::mutex> lock(s->state_mu);
                        s->pending[conf_id] = std::make_shared<PendingReply>();
                    }
                    ecu::json::Value wlbl = ecu::json::Value::object();
                    wlbl["label"] = "Waiting for you";
                    wlbl["control_active"] = continuous;
                    s->send_envelope("computer.label.updated", std::move(wlbl));

                    ecu::json::Value creq = ecu::json::Value::object();
                    creq["confirm_id"] = conf_id;
                    creq["cmd_id"] = p.cid;
                    creq["summary"] = p.line + "（" + p.verdict.reason + "）";
                    if (automatic_snapshot) {
                        const std::string route = mode_snapshot == "drive" ? "前台" :
                            mode_snapshot == "dry-run" ? "模拟" : "后台";
                        creq["summary"] = route + " · " + p.line + "（" + p.verdict.reason + "）";
                    }
                    creq["countdown_s"] = capped_ms(60000) / 1000.0;
                    if (!s->send_envelope("confirm.request", std::move(creq))) {
                        std::lock_guard<std::mutex> lock(s->state_mu);
                        s->pending.erase(conf_id);
                        saw_failure = true;
                        all_safe_refusal = false;
                        results.as_array().push_back(p.line + " (客户端已断开)");
                        continue;
                    }
                    transition.unlock();
                    auto creply = s->wait_reply(conf_id, capped_ms(60000));
                    transition.lock();
                    if (!can_send()) return fail("操作已停止或隐私状态已变化。");
                    ecu::json::Value rlbl = ecu::json::Value::object();
                    rlbl["label"] = "Working";
                    rlbl["control_active"] = continuous;
                    s->send_envelope("computer.label.updated", std::move(rlbl));

                    const bool approved = creply && creply->get("approved") && creply->get("approved")->as_bool();
#ifdef _WIN32
                    if (approved) {
                        std::lock_guard guard(s->state_mu);
                        if (s->ring.empty() || (video_epoch.empty() ? s->ring.back().seq != frame_seq
                                                                   : !s->video_frame_compatible_locked(frame_seq)))
                            return fail("stale_frame：确认期间画面已变化，请重新观察。");
                    }
#endif
                    if (!approved) {
                        ecu::json::Value sfin = ecu::json::Value::object();
                        sfin["cmd_id"] = p.cid;
                        sfin["outcome"] = "block";
                        sfin["risk"] = p.verdict.risk;
                        sfin["reason"] = creply ? "用户已取消" : "确认超时";
                        s->send_envelope("computer.safety.finished", std::move(sfin));
                        saw_failure = true;
                        all_safe_refusal = false;
                        results.as_array().push_back(p.line + " (cancelled)");
                        continue;
                    }
                }
                // A user can approve after the planned mapping or deadline expired.
                if (!before_write()) {
                    ecu::json::Value blocked = ecu::json::Value::object();
                    blocked["cmd_id"] = p.cid;
                    blocked["outcome"] = "block";
                    blocked["risk"] = p.verdict.risk;
                    blocked["reason"] = error_out;
                    s->send_envelope("computer.safety.finished", std::move(blocked));
                    return make_err(error_out);
                }
                ecu::json::Value sfin = ecu::json::Value::object();
                sfin["cmd_id"] = p.cid;
                sfin["outcome"] = "allow";
                sfin["risk"] = p.verdict.risk;
                sfin["reason"] = p.verdict.reason;
                s->send_envelope("computer.safety.finished", std::move(sfin));

                {
                    std::lock_guard<std::mutex> lock(s->state_mu);
                    s->pending[p.cid] = std::make_shared<PendingReply>();
                    s->pending[p.cid]->input_mode = mode_snapshot;
                }
                const double t_send = steady_now_s();
                ecu::json::Value cmds = ecu::json::Value::array();
                cmds.as_array().push_back(p.wire);
                ecu::json::Value wdata = ecu::json::Value::object();
                wdata["control_active"] = continuous;
                if (!task_turn.empty()) wdata["turn"] = task_turn;
                wdata["cmds"] = std::move(cmds);
                wdata["frame_seq"] = static_cast<int64_t>(wire_seq);
                if (!s->send_envelope("computer.commands", std::move(wdata), before_write)) {
                    {
                        std::lock_guard lock(s->state_mu);
                        s->pending.erase(p.cid);
                    }
                    if (!error_out.empty()) {
                        // Allow was already displayed, but the final socket gate
                        // rejected this command before any bytes were written.
                        // Withdraw this preview without stopping adjacent work.
                        auto withdrawn = ecu::json::Value::object();
                        withdrawn["cmd_id"] = p.cid;
                        withdrawn["withdrawn"] = true;
                        withdrawn["reason"] = error_out;
                        s->send_envelope("computer.safety.finished", std::move(withdrawn));
                        return make_err(error_out);
                    }
                    saw_failure = true;
                    all_safe_refusal = false;
                    results.as_array().push_back(p.line + " (客户端已断开)");
                    continue;
                }
                transition.unlock();
                double received_at = 0;
                auto r = s->wait_reply(p.cid, capped_ms(10000), &received_at, &receipt_seq);
                if (!r) {
                    saw_failure = true;
                    all_safe_refusal = false;
                    results.as_array().push_back(p.line + (can_send() ? " (timeout)" :
                        " (cancelled: 操作已中断，可能已执行，请先核对结果)"));
                } else if (r->get("ok") && r->get("ok")->as_bool()) {
                    record_success(p, *r);
                } else {
                    record_failure(p, *r);
                }
                if (r) report_receipt(p, t_send, received_at, false);
            }
        }

        if (!is_step) return make_val(std::move(results));

        ecu::json::Value out = ecu::json::Value::object();
        out["results"] = std::move(results);
        out["mode"] = mode_snapshot;
        if (prepared.size() == 1) out["executed"] = any_ok;
        if (route_refused) out["route_refused"] = true;
        if (!any_ok && saw_failure && all_safe_refusal && client_label == "builtin") {
            out["safe_refusal"] = true;
            if (!first_refusal_reason.empty()) out["refusal_reason"] = first_refusal_reason;
        }
        {
            std::lock_guard lock(s->state_mu);
            s->describe_input_locked(out);
        }
        bool fresh = false;
        if (after_ms > 0 && any_ok) {
            // A missing client-clock fence must not allow the next model turn
            // to reuse the old picture or a transient frame sent before the ACK.
            const auto after_seq = plan && feedback_after < 0 ? std::max(frame_seq, receipt_seq) : frame_seq;
            if (plan) out["feedback_after_seq"] = static_cast<int64_t>(after_seq);
            if (feedback_after >= 0 && client_label == "builtin") out["feedback_after"] = feedback_after;
            // A later sequence alone may show a transient mouse-down, or a
            // picture already being encoded when the action was dispatched.
            auto eligible = [&](const FrameEntry& f) {
                return f.seq > after_seq && f.hold_generation == hold_gen && f.captured_after(feedback_after);
            };
            const auto deadline = std::min(task_deadline, Clock::now() + Millis(after_ms));
            auto invalidated = [&] {
                return s->privacy_blocked_locked() || s->hold_generation != hold_gen ||
                       s->stop_generation != stop_gen || !s->alive.load() || (cancelled && cancelled->load());
            };
            auto ready = [&] {
                return !s->ring.empty() && eligible(s->ring.back()) &&
                       s->ring.back().width > 0 && s->ring.back().height > 0;
            };
            std::unique_lock lock(s->state_mu);
            // Give the stream one fast 120Hz tick to win, then request a fallback.
            // Both paths can satisfy the same deadline; neither replays input.
            s->state_cv.wait_until(lock, std::min(deadline, std::chrono::steady_clock::now() +
                                                 std::chrono::milliseconds(8)), [&] {
                return invalidated() || ready();
            });
            if (!invalidated() && !ready() && std::chrono::steady_clock::now() < deadline) {
                lock.unlock();
                {
                    std::lock_guard transition(s->transition_mu);
                    if (can_send()) s->send_envelope("media.frame.refresh", ecu::json::Value::object());
                }
                lock.lock();
                s->state_cv.wait_until(lock, deadline, [&] { return invalidated() || ready(); });
            }
            const bool want_ax = (feedback_mode == "ax_diff" || feedback_mode == "auto");
            auto content_updated = [&] {
                if (!ready()) return false;
                const auto& f = s->ring.back();
                const bool ax_updated = (s->ax_version > before_ax_version && s->last_ax_hold_gen == hold_gen);
                return f.raw_jpeg != before_jpeg ||
                       (!wait_for_change && !f.changed_rect.empty()) ||
                       (ax_updated && (!wait_for_change || want_ax));
            };
            // A post-input frame can still show an unchanged UI. Give a change
            // a short chance to arrive, without withholding identical fresh feedback.
            if (!invalidated() && ready() && !content_updated()) {
                // Navigation can outlast the usual compositor grace period.
                // Use the existing deadline, never a second wait after it.
                const auto slack_end = wait_for_change ? deadline :
                    std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(10));
                s->state_cv.wait_until(lock, slack_end, [&] {
                    return invalidated() || content_updated();
                });
            }
            if (!invalidated() && ready()) {
                const auto& f = s->ring.back();
                const bool has_ax_diff = want_ax && s->ax_version > before_ax_version &&
                                         s->last_ax_hold_gen == hold_gen && !s->last_ax_diff.is_null();
                if (has_ax_diff) {
                    out["feedback_mode"] = "ax_diff";
                    out["ax_diff"] = s->last_ax_diff;
                    if (!s->last_ax_table.empty()) out["table"] = s->last_ax_table;
                    out["expected_seq"] = static_cast<int64_t>(f.seq);
                    out["seq"] = static_cast<int64_t>(f.seq);
                    out["width"] = f.width;
                    out["height"] = f.height;
                    out["changed"] = true;
                    fresh = true;
                } else {
                    // Internal planning only needs the fence and change flag here.
                    // observe_snapshot reads the current picture once at the next turn.
                    if (!cancelled || client_label != "builtin") {
                        std::string roi_raw;
                        int roi_rect[4] = {0, 0, 0, 0};
                        if (roi && !f.changed_rect.empty() &&
                            crop_jpeg_roi(f.raw_jpeg, f.changed_rect, f.width, f.height, roi_raw, roi_rect)) {
                            out["jpeg"] = ecu::fast::base64_encode(
                                reinterpret_cast<const uint8_t*>(roi_raw.data()), roi_raw.size());
                            ecu::json::Value rv = ecu::json::Value::array();
                            for (int i = 0; i < 4; ++i) rv.as_array().push_back(static_cast<int64_t>(roi_rect[i]));
                            out["roi"] = std::move(rv);
                            ecu::json::Value ro = ecu::json::Value::array();
                            ro.as_array().push_back(static_cast<int64_t>(roi_rect[0]));
                            ro.as_array().push_back(static_cast<int64_t>(roi_rect[1]));
                            out["roi_origin"] = std::move(ro);
                            ecu::json::Value fs = ecu::json::Value::array();
                            fs.as_array().push_back(static_cast<int64_t>(f.width));
                            fs.as_array().push_back(static_cast<int64_t>(f.height));
                            out["full_size"] = std::move(fs);
                            out["expected_seq"] = static_cast<int64_t>(f.seq);
                            out["estimated_token_ratio"] =
                                (static_cast<double>(roi_rect[2]) * static_cast<double>(roi_rect[3])) /
                                (static_cast<double>(f.width) * static_cast<double>(f.height));
                        } else {
                            out["jpeg"] = f.jpeg_b64;
                        }
                    }
                    out["seq"] = static_cast<int64_t>(f.seq);
                    out["width"] = f.width;
                    out["height"] = f.height;
                    out["changed"] = (f.raw_jpeg != before_jpeg);
                    fresh = true;
                }
            }
        }
        out["fresh_frame"] = fresh;
        return make_val(std::move(out));
}

}  // namespace ecu::hub
