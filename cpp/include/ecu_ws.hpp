#pragma once

#include "ecu_transport.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ecu::ws {

constexpr size_t kMaxFrameSize = 16 * 1024 * 1024;  // 16 MiB

enum class Opcode : uint8_t {
    Continuation = 0x0,
    Text = 0x1,
    Binary = 0x2,
    Close = 0x8,
    Ping = 0x9,
    Pong = 0xA,
};

struct Frame {
    Opcode opcode = Opcode::Text;
    std::string payload;
};

struct HandshakeResult {
    bool ok = false;
    std::string path;
    std::string response;  // HTTP 101 Switching Protocols response
};

/// Parses a client HTTP Upgrade request and builds the RFC 6455 101 response.
HandshakeResult build_server_handshake(std::string_view http_request);

/// Encodes a server-to-client WebSocket frame (unmasked per RFC 6455).
std::string encode_frame(Opcode opcode, std::string_view payload);

/// Stateful RFC 6455 frame decoder handling fragmented messages and masked client frames.
class FrameDecoder {
public:
    /// Feeds raw bytes from socket. Returns true if still valid, false on protocol error.
    bool feed(const char* data, size_t len);

    /// Pops next complete message (reassembled across continuation frames).
    /// Control frames (Ping/Pong/Close) are returned immediately.
    std::optional<Frame> next_frame();

private:
    std::string buf_;
    size_t offset_ = 0;
    std::string frag_payload_;
    Opcode frag_opcode_ = Opcode::Text;
    bool in_fragment_ = false;
};

/// Read a single newline-delimited control message. The caller owns any bytes
/// following the first newline, including partial data from the next message.
bool receive_line(Socket fd, std::string& carry, std::string& line, int timeout_ms, size_t limit);

/// Helper: send all bytes to a socket reliably (handles partial writes & EINTR).
bool send_all(Socket fd, std::string_view bytes);

}  // namespace ecu::ws
