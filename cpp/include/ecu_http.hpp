#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace ecu::http {

struct Response {
    long status = 0;
    std::string body;
    std::string error;
};

/// One connection pool for one planner task. No shared cookies, cache or credentials.
class SSESession {
public:
    SSESession();
    ~SSESession();
    SSESession(const SSESession&) = delete;
    SSESession& operator=(const SSESession&) = delete;

    long post(const std::string& url, const std::map<std::string, std::string>& headers,
              const std::string& body, double timeout_seconds,
              const std::function<bool(const std::string&)>& on_line,
              const std::atomic<bool>* cancelled, std::string* error_out);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// Native macOS NSURLSession HTTP/TLS POST with streaming SSE line delivery.
/// `on_line` receives each newline-delimited line (without trailing \r or \n).
/// Returns HTTP status code (> 0) or 0 on transport error / cancellation.
long post_sse_stream(const std::string& url,
                     const std::map<std::string, std::string>& headers,
                     const std::string& body,
                     double timeout_seconds,
                     const std::function<bool(const std::string& line)>& on_line,
                     const std::atomic<bool>* cancelled = nullptr,
                     std::string* error_out = nullptr);

/// Synchronous HTTP/TLS GET returning status, body, and any transport error.
Response get_url(const std::string& url,
                 const std::map<std::string, std::string>& headers,
                 double timeout_seconds = 20.0);

/// Synchronous HTTP/TLS POST returning status, body, and any transport error.
Response post_url(const std::string& url,
                  const std::map<std::string, std::string>& headers,
                  const std::string& body,
                  double timeout_seconds = 30.0);

/// Microphone data may go to a literal loopback address only, with no proxy or redirects.
Response post_local_audio(const std::string& url, const std::string& content_type,
                          const std::string& body, const std::atomic_bool* cancelled);

/// Streaming HTTP/TLS GET directly to disk with byte progress callback.
long download_file(const std::string& url,
                   const std::map<std::string, std::string>& headers,
                   const std::string& dest_path,
                   double timeout_seconds,
                   const std::function<void(uint64_t received, uint64_t expected)>& on_progress,
                   const std::atomic<bool>* cancelled = nullptr,
                   std::string* error_out = nullptr);

}  // namespace ecu::http
