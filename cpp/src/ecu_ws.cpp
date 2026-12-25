#include "ecu_ws.hpp"
#include "ecu_crypto.hpp"

#ifdef _WIN32
#include "ecu_win.hpp"
#else
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>

namespace ecu::ws {
namespace {

std::string to_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

}  // namespace

HandshakeResult build_server_handshake(std::string_view http_request) {
    HandshakeResult res;
    size_t line_end = http_request.find("\r\n");
    if (line_end == std::string_view::npos) return res;

    // Parse request line: GET /v1/session HTTP/1.1
    std::string_view req_line = http_request.substr(0, line_end);
    size_t sp1 = req_line.find(' ');
    if (sp1 == std::string_view::npos || req_line.substr(0, sp1) != "GET") return res;
    size_t sp2 = req_line.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos) return res;
    res.path = std::string(req_line.substr(sp1 + 1, sp2 - sp1 - 1));

    std::string ws_key;
    bool has_upgrade = false;
    size_t pos = line_end + 2;
    while (pos < http_request.size()) {
        size_t next = http_request.find("\r\n", pos);
        if (next == std::string_view::npos) break;
        if (next == pos) break;
        std::string_view hdr = http_request.substr(pos, next - pos);
        pos = next + 2;
        size_t colon = hdr.find(':');
        if (colon == std::string_view::npos) continue;
        std::string name = to_lower(trim(hdr.substr(0, colon)));
        std::string_view val = trim(hdr.substr(colon + 1));
        if (name == "sec-websocket-key") {
            ws_key = std::string(val);
        } else if (name == "upgrade" && to_lower(val) == "websocket") {
            has_upgrade = true;
        }
    }
    if (!has_upgrade || ws_key.empty()) return res;

    const std::string accept = ecu::crypto::ws_accept_key(ws_key);
    res.response =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
    res.ok = true;
    return res;
}

std::string encode_frame(Opcode opcode, std::string_view payload) {
    std::string out;
    const size_t len = payload.size();
    out.reserve(len + 10);
    out.push_back(static_cast<char>(0x80 | static_cast<uint8_t>(opcode)));
    if (len < 126) {
        out.push_back(static_cast<char>(len));
    } else if (len <= 0xFFFF) {
        out.push_back(static_cast<char>(126));
        out.push_back(static_cast<char>((len >> 8) & 0xFF));
        out.push_back(static_cast<char>(len & 0xFF));
    } else {
        out.push_back(static_cast<char>(127));
        for (int i = 7; i >= 0; --i) {
            out.push_back(static_cast<char>((static_cast<uint64_t>(len) >> (i * 8)) & 0xFF));
        }
    }
    out.append(payload);
    return out;
}

bool FrameDecoder::feed(const char* data, size_t len) {
    const size_t avail = buf_.size() - offset_;
    if (avail + len > kMaxFrameSize * 2) return false;
    if (offset_ > 0 && (offset_ >= 65536 || offset_ >= buf_.size() / 2)) {
        buf_.erase(0, offset_);
        offset_ = 0;
    }
    buf_.append(data, len);
    return true;
}

std::optional<Frame> FrameDecoder::next_frame() {
    while (true) {
        const size_t avail = buf_.size() - offset_;
        if (avail < 2) return std::nullopt;
        const char* p = buf_.data() + offset_;
        const auto b0 = static_cast<uint8_t>(p[0]);
        const auto b1 = static_cast<uint8_t>(p[1]);
        const bool fin = (b0 & 0x80) != 0;
        const auto opcode = static_cast<Opcode>(b0 & 0x0F);
        const bool masked = (b1 & 0x80) != 0;
        uint64_t payload_len = b1 & 0x7F;
        size_t hdr_len = 2;

        if (payload_len == 126) {
            if (avail < 4) return std::nullopt;
            payload_len = (static_cast<uint64_t>(static_cast<uint8_t>(p[2])) << 8) |
                          static_cast<uint64_t>(static_cast<uint8_t>(p[3]));
            hdr_len = 4;
        } else if (payload_len == 127) {
            if (avail < 10) return std::nullopt;
            payload_len = 0;
            for (int i = 0; i < 8; ++i) {
                payload_len = (payload_len << 8) | static_cast<uint8_t>(p[2 + i]);
            }
            hdr_len = 10;
        }
        if (payload_len > kMaxFrameSize) return std::nullopt;

        const size_t mask_off = hdr_len;
        if (masked) hdr_len += 4;
        if (avail < hdr_len + payload_len) return std::nullopt;

        std::string payload;
        payload.resize(static_cast<size_t>(payload_len));
        if (payload_len > 0) {
            const char* src = p + hdr_len;
            if (masked) {
                const uint8_t mask[4] = {
                    static_cast<uint8_t>(p[mask_off + 0]),
                    static_cast<uint8_t>(p[mask_off + 1]),
                    static_cast<uint8_t>(p[mask_off + 2]),
                    static_cast<uint8_t>(p[mask_off + 3]),
                };
                for (size_t i = 0; i < payload_len; ++i) {
                    payload[i] = static_cast<char>(static_cast<uint8_t>(src[i]) ^ mask[i & 3]);
                }
            } else {
                std::memcpy(payload.data(), src, static_cast<size_t>(payload_len));
            }
        }
        offset_ += hdr_len + static_cast<size_t>(payload_len);
        if (offset_ == buf_.size()) {
            buf_.clear();
            offset_ = 0;
        }

        // Control frames may be interleaved within fragments.
        if (opcode == Opcode::Ping || opcode == Opcode::Pong || opcode == Opcode::Close) {
            return Frame{opcode, std::move(payload)};
        }

        if (opcode == Opcode::Continuation) {
            if (!in_fragment_) continue;
            if (frag_payload_.size() + payload.size() > kMaxFrameSize) return std::nullopt;
            frag_payload_.append(payload);
            if (fin) {
                in_fragment_ = false;
                return Frame{frag_opcode_, std::move(frag_payload_)};
            }
            continue;
        }

        if (fin) {
            return Frame{opcode, std::move(payload)};
        }
        in_fragment_ = true;
        frag_opcode_ = opcode;
        frag_payload_ = std::move(payload);
    }
}

bool receive_line(Socket fd, std::string& carry, std::string& line, int timeout_ms, size_t limit) {
    size_t scanned = 0;
    while (carry.size() <= limit) {
        const size_t nl = carry.find('\n', scanned);
        if (nl != std::string::npos) {
            if (nl + 1 == carry.size()) {
                carry.pop_back();
                line.swap(carry);
                carry.clear();
            } else {
                line.assign(carry.data(), nl);
                carry.erase(0, nl + 1);
            }
            return true;
        }
        // JPEG replies can span hundreds of reads. Do not re-scan the prefix.
        scanned = carry.size();
        if (scanned == limit) return false;
#ifdef _WIN32
        WSAPOLLFD pfd{fd, POLLIN, 0};
        if (WSAPoll(&pfd, 1, timeout_ms) <= 0) return false;
#else
        struct pollfd pfd{fd, POLLIN, 0};
        if (::poll(&pfd, 1, timeout_ms) <= 0) return false;
#endif
        char buf[16384];
        const auto n = ::recv(fd, buf, std::min(limit - scanned, sizeof(buf)), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        carry.append(buf, static_cast<size_t>(n));
    }
    return false;
}

bool send_all(Socket fd, std::string_view bytes) {
    size_t sent = 0;
    while (sent < bytes.size()) {
        const auto n = ::send(fd, bytes.data() + sent,
                               static_cast<int>(std::min<size_t>(bytes.size() - sent, 1 << 20)),
#ifdef MSG_NOSIGNAL
                                 MSG_NOSIGNAL
#else
                                 0
#endif
        );
        if (n > 0) {
            sent += static_cast<size_t>(n);
        }
#ifdef _WIN32
        else if (n < 0 && WSAGetLastError() == WSAEINTR) {
#else
        else if (n < 0 && errno == EINTR) {
#endif
            continue;
        } else {
            return false;
        }
    }
    return true;
}

}  // namespace ecu::ws
