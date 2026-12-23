#import "ecu_http.hpp"

#import <Foundation/Foundation.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <condition_variable>
#include <cstdio>
#include <mutex>

@interface EcuFileDelegate : NSObject <NSURLSessionDataDelegate>
@property (nonatomic, assign) FILE* file;
@property (nonatomic, assign) uint64_t received;
@property (nonatomic, assign) uint64_t expected;
@property (nonatomic, assign) std::function<void(uint64_t, uint64_t)> onProgress;
@property (nonatomic, assign) const std::atomic<bool>* cancelled;
@property (nonatomic, assign) long statusCode;
@property (nonatomic, assign) BOOL done;
@property (nonatomic, assign) BOOL aborted;
@property (nonatomic, copy) NSString* errorText;
- (void)waitUntilDoneWithTimeout:(double)timeoutSeconds task:(NSURLSessionDataTask*)task;
@end

@implementation EcuFileDelegate {
    std::mutex _mu;
    std::condition_variable _cv;
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
didReceiveResponse:(NSURLResponse*)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
    (void)session;
    (void)dataTask;
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        _statusCode = static_cast<long>([(NSHTTPURLResponse*)response statusCode]);
        if (response.expectedContentLength > 0) {
            _expected = static_cast<uint64_t>(response.expectedContentLength);
        }
    }
    if (_cancelled && _cancelled->load()) {
        _aborted = YES;
        completionHandler(NSURLSessionResponseCancel);
        return;
    }
    completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
    didReceiveData:(NSData*)data {
    (void)session;
    if (_cancelled && _cancelled->load()) {
        _aborted = YES;
        [dataTask cancel];
        return;
    }
    if (_statusCode >= 200 && _statusCode < 300 && _file && data.length > 0) {
        if (std::fwrite(data.bytes, 1, data.length, _file) != data.length) {
            _aborted = YES;
            _errorText = @"写入文件失败";
            [dataTask cancel];
            return;
        }
        _received += static_cast<uint64_t>(data.length);
        if (_onProgress) _onProgress(_received, _expected);
    }
}

- (void)URLSession:(NSURLSession*)session
              task:(NSURLSessionTask*)task
didCompleteWithError:(NSError*)error {
    (void)session;
    (void)task;
    if (error && !_aborted && !_errorText) {
        _errorText = error.localizedDescription;
    }
    {
        std::lock_guard<std::mutex> lock(_mu);
        _done = YES;
    }
    _cv.notify_all();
}

- (void)waitUntilDoneWithTimeout:(double)timeoutSeconds task:(NSURLSessionDataTask*)task {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<int64_t>(timeoutSeconds * 1000.0));
    std::unique_lock<std::mutex> lock(_mu);
    while (!_done) {
        if (_cancelled && _cancelled->load()) {
            _aborted = YES;
            [task cancel];
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            _aborted = YES;
            _errorText = @"请求超时";
            [task cancel];
            break;
        }
        _cv.wait_for(lock, std::chrono::milliseconds(50));
    }
}
@end

@interface EcuSSEDelegate : NSObject <NSURLSessionDataDelegate>
@property (nonatomic, assign) std::function<bool(const std::string&)> onLine;
@property (nonatomic, assign) const std::atomic<bool>* cancelled;
@property (nonatomic, assign) long statusCode;
@property (nonatomic, assign) BOOL done;
@property (nonatomic, copy) NSString* errorText;
@property (nonatomic, copy) NSString* errorBody;
- (instancetype)initWithCallback:(const std::function<bool(const std::string&)>&)cb
                       cancelled:(const std::atomic<bool>*)cancelFlag;
- (void)waitUntilDoneWithTimeout:(double)timeoutSeconds task:(NSURLSessionDataTask*)task;
@end

@implementation EcuSSEDelegate {
    std::mutex _mu;
    std::condition_variable _cv;
    std::string _carry;
    std::string _errBuf;
    BOOL _isStream;
    std::atomic_bool _aborted;
    std::atomic_bool _timedOut;
}

// Streamed requests contain the shared image and a provider credential.
// Never let a redirect forward the body to a different disclosure boundary.
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task
        willPerformHTTPRedirection:(NSHTTPURLResponse*)response
        newRequest:(NSURLRequest*)request
        completionHandler:(void (^)(NSURLRequest* _Nullable))handler {
    handler(nil);
}

- (instancetype)initWithCallback:(const std::function<bool(const std::string&)>&)cb
                       cancelled:(const std::atomic<bool>*)cancelFlag {
    if ((self = [super init])) {
        _onLine = cb;
        _cancelled = cancelFlag;
        _statusCode = 0;
        _done = NO;
        _aborted = NO;
        _timedOut = NO;
        _isStream = YES;
    }
    return self;
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
didReceiveResponse:(NSURLResponse*)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
    (void)session;
    (void)dataTask;
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        _statusCode = static_cast<long>([(NSHTTPURLResponse*)response statusCode]);
        _isStream = (_statusCode >= 200 && _statusCode < 300);
    }
    if (_aborted.load() || (_cancelled && _cancelled->load())) {
        _aborted = YES;
        completionHandler(NSURLSessionResponseCancel);
        return;
    }
    completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
    didReceiveData:(NSData*)data {
    (void)session;
    if (_aborted.load() || (_cancelled && _cancelled->load())) {
        _aborted = YES;
        [dataTask cancel];
        return;
    }
    const char* bytes = static_cast<const char*>(data.bytes);
    const size_t len = static_cast<size_t>(data.length);
    if (!_isStream) {
        if (_errBuf.size() < 8192) {
            _errBuf.append(bytes, std::min(len, size_t(8192) - _errBuf.size()));
        }
        return;
    }
    _carry.append(bytes, len);
    size_t pos = 0;
    while (true) {
        size_t nl = _carry.find('\n', pos);
        if (nl == std::string::npos) break;
        size_t end = nl;
        if (end > pos && _carry[end - 1] == '\r') --end;
        std::string line = _carry.substr(pos, end - pos);
        pos = nl + 1;
        if (_onLine && !_onLine(line)) {
            _aborted = true;
            // A complete protocol stop is enough. Let a fully received
            // response finish normally so its TCP connection stays reusable.
            const int64_t length = dataTask.countOfBytesExpectedToReceive;
            if (length < 0 || dataTask.countOfBytesReceived < length) [dataTask cancel];
            return;
        }
    }
    if (pos > 0) _carry.erase(0, pos);
}

- (void)URLSession:(NSURLSession*)session
              task:(NSURLSessionTask*)task
didCompleteWithError:(NSError*)error {
    (void)session;
    (void)task;
    if (!error && _isStream && !_aborted && !_carry.empty() && _onLine) {
        std::string line = _carry;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        _carry.clear();
        _onLine(line);
    }
    if (!_errBuf.empty()) {
        _errorBody = [NSString stringWithUTF8String:_errBuf.c_str()];
    }
    {
        std::lock_guard<std::mutex> lock(_mu);
        if (_timedOut) _errorText = @"请求超时";
        else if (error && !_aborted) _errorText = error.localizedDescription;
        _onLine = {};
        _done = YES;
    }
    _cv.notify_all();
}

- (void)waitUntilDoneWithTimeout:(double)timeoutSeconds task:(NSURLSessionDataTask*)task {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<int64_t>(timeoutSeconds * 1000.0));
    std::unique_lock<std::mutex> lock(_mu);
    while (!_done) {
        const bool expired = std::chrono::steady_clock::now() >= deadline;
        if ((expired || (_cancelled && _cancelled->load())) && !_aborted.exchange(true)) {
            _timedOut = expired;
            [task cancel];
        }
        // onLine captures the caller's stack. Even on timeout, wait for the
        // serial delegate to drain before the caller releases those objects.
        _cv.wait_for(lock, std::chrono::milliseconds(25));
    }
}

@end

@interface EcuLocalAudioDelegate : NSObject <NSURLSessionTaskDelegate>
@end

@implementation EcuLocalAudioDelegate
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task
        willPerformHTTPRedirection:(NSHTTPURLResponse*)response
        newRequest:(NSURLRequest*)request
        completionHandler:(void (^)(NSURLRequest* _Nullable))handler {
    handler(nil);
}
@end

namespace ecu::http {
namespace {

bool loopback_only(NSURL* url) {
    if (!url || url.user || url.password || url.query || url.fragment ||
        (![url.scheme.lowercaseString isEqualToString:@"http"] &&
         ![url.scheme.lowercaseString isEqualToString:@"https"])) return false;
    if (url.port && (url.port.integerValue < 1 || url.port.integerValue > 65535)) return false;
    const char* host = url.host.UTF8String;
    if (!host) return false;
    struct in_addr ip4{};
    struct in6_addr ip6{};
    return (inet_pton(AF_INET, host, &ip4) == 1 && (ntohl(ip4.s_addr) >> 24) == 127) ||
           (inet_pton(AF_INET6, host, &ip6) == 1 && IN6_IS_ADDR_LOOPBACK(&ip6));
}

NSMutableURLRequest* build_request(const std::string& url,
                                   const std::string& method,
                                   const std::map<std::string, std::string>& headers,
                                   const std::string* body,
                                   double timeout_seconds) {
    NSString* ns_url = [NSString stringWithUTF8String:url.c_str()];
    NSURL* u = ns_url ? [NSURL URLWithString:ns_url] : nil;
    if (!u) return nil;
    NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:u
                                                       cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                   timeoutInterval:timeout_seconds];
    req.HTTPMethod = [NSString stringWithUTF8String:method.c_str()];
    for (const auto& [k, v] : headers) {
        NSString* nk = [NSString stringWithUTF8String:k.c_str()];
        NSString* nv = [NSString stringWithUTF8String:v.c_str()];
        if (nk && nv) [req setValue:nv forHTTPHeaderField:nk];
    }
    if (body) {
        req.HTTPBody = [NSData dataWithBytes:body->data() length:body->size()];
    }
    return req;
}

Response run_sync(const std::string& url,
                  const std::string& method,
                  const std::map<std::string, std::string>& headers,
                  const std::string* body,
                  double timeout_seconds,
                  bool local_audio = false,
                  const std::atomic_bool* cancelled = nullptr) {
    Response resp;
    @autoreleasepool {
        NSMutableURLRequest* req = build_request(url, method, headers, body, timeout_seconds);
        if (!req) {
            resp.error = "无效的 URL";
            return resp;
        }
        NSURLSessionConfiguration* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = timeout_seconds;
        cfg.timeoutIntervalForResource = timeout_seconds;
        NSURLSession* session;
        if (local_audio) {
            if (!loopback_only(req.URL)) {
                resp.error = "本机 Whisper 只允许连接 127.0.0.1 或 ::1。";
                return resp;
            }
            cfg.connectionProxyDictionary = @{};
            cfg.HTTPCookieStorage = nil;
            cfg.URLCredentialStorage = nil;
            cfg.URLCache = nil;
            session = [NSURLSession sessionWithConfiguration:cfg delegate:[EcuLocalAudioDelegate new]
                                               delegateQueue:nil];
        } else {
            session = [NSURLSession sessionWithConfiguration:cfg];
        }
        __block long status = 0;
        __block std::string out_body;
        __block std::string out_err;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        NSURLSessionDataTask* task =
            [session dataTaskWithRequest:req
                       completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
                           if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
                               status = static_cast<long>([(NSHTTPURLResponse*)response statusCode]);
                           }
                           if (data && data.length > 0) {
                               out_body.assign(static_cast<const char*>(data.bytes), static_cast<size_t>(data.length));
                           }
                           if (error) {
                               const char* desc = error.localizedDescription.UTF8String;
                               out_err = desc ? desc : "网络请求失败";
                           }
                           dispatch_semaphore_signal(sem);
                       }];
        [task resume];
        auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_seconds);
        bool done = false;
        while (!(cancelled && cancelled->load()) && std::chrono::steady_clock::now() < deadline) {
            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC)) == 0) {
                done = true;
                break;
            }
        }
        if (!done) {
            [task cancel];
            resp.error = cancelled && cancelled->load() ? "请求已取消" : "请求超时";
        } else {
            resp.status = status;
            resp.body = std::move(out_body);
            resp.error = std::move(out_err);
        }
        [session invalidateAndCancel];
    }
    return resp;
}

}  // namespace

struct SSESession::Impl {
    NSURLSession* session;
    Impl() {
        @autoreleasepool {
            auto* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
            cfg.URLCache = nil;
            cfg.HTTPCookieStorage = nil;
            cfg.HTTPShouldSetCookies = NO;
            cfg.URLCredentialStorage = nil;
            cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
            NSOperationQueue* q = [NSOperationQueue new];
            q.maxConcurrentOperationCount = 1;
            session = [NSURLSession sessionWithConfiguration:cfg delegate:nil delegateQueue:q];
        }
    }
    ~Impl() { @autoreleasepool { [session invalidateAndCancel]; } }
};

SSESession::SSESession() = default;
SSESession::~SSESession() = default;

long post_sse_stream(const std::string& url,
                     const std::map<std::string, std::string>& headers,
                     const std::string& body, double timeout_seconds,
                     const std::function<bool(const std::string&)>& on_line,
                     const std::atomic<bool>* cancelled, std::string* error_out) {
    return SSESession().post(url, headers, body, timeout_seconds, on_line, cancelled, error_out);
}

long SSESession::post(const std::string& url,
                     const std::map<std::string, std::string>& headers,
                     const std::string& body,
                     double timeout_seconds,
                     const std::function<bool(const std::string& line)>& on_line,
                     const std::atomic<bool>* cancelled,
                     std::string* error_out) {
    @autoreleasepool {
        NSMutableURLRequest* req = build_request(url, "POST", headers, &body, timeout_seconds);
        if (!req) {
            if (error_out) *error_out = "无效的 URL";
            return 0;
        }
        if (!impl_) impl_ = std::make_unique<Impl>();
        EcuSSEDelegate* delegate = [[EcuSSEDelegate alloc] initWithCallback:on_line cancelled:cancelled];
        NSURLSessionDataTask* task = [impl_->session dataTaskWithRequest:req];
        task.delegate = delegate;
        [task resume];
        [delegate waitUntilDoneWithTimeout:timeout_seconds task:task];
        if (error_out) {
            if (delegate.errorText && delegate.errorText.UTF8String) {
                *error_out = delegate.errorText.UTF8String;
            } else if (delegate.errorBody && delegate.errorBody.UTF8String) {
                *error_out = delegate.errorBody.UTF8String;
            }
        }
        return delegate.statusCode;
    }
}

Response get_url(const std::string& url,
                 const std::map<std::string, std::string>& headers,
                 double timeout_seconds) {
    return run_sync(url, "GET", headers, nullptr, timeout_seconds);
}

Response post_url(const std::string& url,
                  const std::map<std::string, std::string>& headers,
                  const std::string& body,
                  double timeout_seconds) {
    return run_sync(url, "POST", headers, &body, timeout_seconds);
}

Response post_local_audio(const std::string& url, const std::string& content_type,
                          const std::string& body, const std::atomic_bool* cancelled) {
    if (url.find_first_of("\r\n\\") != std::string::npos || url.find('\0') != std::string::npos ||
        url.find('@') != std::string::npos || url.find('%') != std::string::npos)
        return {0, {}, "本机 Whisper 地址无效。"};
    return run_sync(url, "POST", {{"Content-Type", content_type}}, &body, 30.0, true, cancelled);
}

long download_file(const std::string& url,
                   const std::map<std::string, std::string>& headers,
                   const std::string& dest_path,
                   double timeout_seconds,
                   const std::function<void(uint64_t received, uint64_t expected)>& on_progress,
                   const std::atomic<bool>* cancelled,
                   std::string* error_out) {
    @autoreleasepool {
        NSMutableURLRequest* req = build_request(url, "GET", headers, nullptr, timeout_seconds);
        if (!req) {
            if (error_out) *error_out = "无效的 URL";
            return 0;
        }
        const int fd = ::open(dest_path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
        FILE* fp = fd >= 0 ? ::fdopen(fd, "wb") : nullptr;
        if (!fp) {
            if (fd >= 0) ::close(fd);
            if (error_out) *error_out = "无法创建下载临时文件";
            return 0;
        }
        NSURLSessionConfiguration* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = 30.0;
        cfg.timeoutIntervalForResource = timeout_seconds;
        EcuFileDelegate* delegate = [[EcuFileDelegate alloc] init];
        delegate.file = fp;
        delegate.onProgress = on_progress;
        delegate.cancelled = cancelled;
        NSOperationQueue* q = [[NSOperationQueue alloc] init];
        q.maxConcurrentOperationCount = 1;
        NSURLSession* session = [NSURLSession sessionWithConfiguration:cfg delegate:delegate delegateQueue:q];
        NSURLSessionDataTask* task = [session dataTaskWithRequest:req];
        [task resume];
        [delegate waitUntilDoneWithTimeout:timeout_seconds task:task];
        [session invalidateAndCancel];
        // Drain delegate callbacks before closing their file and releasing on_progress.
        [q waitUntilAllOperationsAreFinished];
        std::fclose(fp);
        if (error_out && delegate.errorText && delegate.errorText.UTF8String) {
            *error_out = delegate.errorText.UTF8String;
        }
        return delegate.statusCode;
    }
}

}  // namespace ecu::http
