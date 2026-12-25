#include "wpin_rtc.hpp"

#include <rtc/rtc.hpp>

#include <array>
#include <cstring>
#include <deque>
#include <random>
#include <stdexcept>
#include <thread>
#include <utility>

namespace wpin::client {
namespace {

constexpr char kLoopbackAddress[] = "127.0.0.1";
constexpr char kVideoMid[] = "video";
constexpr char kDataLabel[] = "wingpin-control";
constexpr uint8_t kPayloadType = 102;
constexpr size_t kMaximumControlBytes = 64 * 1024;
constexpr size_t kMaximumControlQueue = 64;
constexpr size_t kMaximumVideoBytes = 12 * 1024 * 1024;
constexpr size_t kMaximumVideoQueue = 16;

size_t endpoint_index(RtcEndpoint endpoint) {
    return endpoint == RtcEndpoint::Sender ? 0 : 1;
}

std::optional<uint16_t> loopback_udp_port(rtc::Candidate candidate) {
    if (candidate.transportType() != rtc::Candidate::TransportType::Udp ||
        !candidate.resolve(rtc::Candidate::ResolveMode::Simple) || candidate.address() != kLoopbackAddress) return {};
    const auto port = candidate.port();
    return port && *port ? port : std::nullopt;
}

rtc::Description loopback_description(const rtc::PeerConnection& peer) {
    auto description = peer.localDescription();
    if (!description) throw std::runtime_error("WebRTC did not generate a local description");
    auto candidates = description->candidates();
    if (candidates.empty()) throw std::runtime_error("WebRTC did not gather a loopback candidate");
    for (const auto& candidate : candidates) {
        if (candidate.type() != rtc::Candidate::Type::Host || !loopback_udp_port(candidate))
            throw std::runtime_error("WebRTC gathered an unexpected loopback host candidate");
    }
    return std::move(*description);
}

bool matches_advertised_endpoint(const rtc::Candidate& selected, const rtc::Description& description) {
    // An ICE binding can arrive before the answer is processed. libjuice may
    // label its source peer-reflexive even when it uses the advertised host port.
    if (selected.type() != rtc::Candidate::Type::Host && selected.type() != rtc::Candidate::Type::PeerReflexive)
        return false;
    const auto port = loopback_udp_port(selected);
    if (!port) return false;
    for (const auto& candidate : description.candidates()) {
        if (candidate.type() == rtc::Candidate::Type::Host && loopback_udp_port(candidate) == port) return true;
    }
    return false;
}

void verify_selected_pair(rtc::PeerConnection& peer, const rtc::Description& local_sdp,
                          const rtc::Description& remote_sdp) {
    rtc::Candidate local, remote;
    if (!peer.getSelectedCandidatePair(&local, &remote))
        throw std::runtime_error("WebRTC did not select a candidate pair");
    if (!matches_advertised_endpoint(local, local_sdp) || !matches_advertised_endpoint(remote, remote_sdp))
        throw std::runtime_error("WebRTC selected a candidate outside the advertised loopback endpoints");
}

bool starts_with_annex_b(std::span<const uint8_t> data) {
    if (data.size() < 4 || data[0] != 0 || data[1] != 0) return false;
    return data[2] == 1 || (data.size() >= 5 && data[2] == 0 && data[3] == 1);
}

}  // namespace

struct RtcLoopback::Impl : std::enable_shared_from_this<Impl> {
    using Clock = std::chrono::steady_clock;

    Impl(std::function<void()> control, std::function<void()> video) :
        notify_control(std::move(control)), notify_video(std::move(video)) {}

    std::mutex state;
    std::mutex send_video;
    std::array<std::mutex, 2> send_data;
    std::array<std::shared_ptr<rtc::PeerConnection>, 2> peers;
    std::array<std::shared_ptr<rtc::DataChannel>, 2> channels;
    std::array<std::shared_ptr<rtc::Track>, 2> tracks;
    std::array<std::deque<std::string>, 2> controls;
    std::deque<RtcH264Frame> frames;
    size_t queued_video_bytes = 0;
    std::string fault;
    bool opened = false;
    bool closed = false;
    const std::function<void()> notify_control;
    const std::function<void()> notify_video;

    void fail_locked(std::string message) {
        if (closed || !fault.empty()) return;
        fault = std::move(message);
        frames.clear();
        queued_video_bytes = 0;
        for (auto& queue : controls) queue.clear();
    }

    void fail(std::string message) {
        std::lock_guard lock(state);
        fail_locked(std::move(message));
    }

    void receive_frame(rtc::binary data, rtc::FrameInfo info) {
        if (data.empty()) return;
        {
            std::lock_guard lock(state);
            if (closed || !fault.empty()) return;
            if (frames.size() >= kMaximumVideoQueue || data.size() > kMaximumVideoBytes - queued_video_bytes) {
                fail_locked("WebRTC video receive queue is full");
                return;
            }
            RtcH264Frame frame;
            frame.annex_b.resize(data.size());
            std::memcpy(frame.annex_b.data(), data.data(), data.size());
            frame.timestamp_90k = info.timestamp;
            queued_video_bytes += frame.annex_b.size();
            frames.push_back(std::move(frame));
        }
        if (notify_video) notify_video();
    }

    void receive_text(size_t endpoint, std::string text) {
        {
            std::lock_guard lock(state);
            if (closed || !fault.empty()) return;
            auto& queue = controls[endpoint];
            if (text.size() > kMaximumControlBytes || queue.size() >= kMaximumControlQueue) {
                fail_locked("WebRTC control receive queue is full");
                return;
            }
            queue.push_back(std::move(text));
        }
        if (notify_control) notify_control();
    }

    void attach_channel(size_t endpoint, std::shared_ptr<rtc::DataChannel> channel) {
        if (channel->label() != kDataLabel) {
            fail("WebRTC received an unexpected DataChannel");
            return;
        }
        const std::weak_ptr<Impl> weak = weak_from_this();
        channel->onMessage([weak, endpoint](rtc::message_variant message) {
            if (auto self = weak.lock()) {
                if (auto* text = std::get_if<std::string>(&message)) self->receive_text(endpoint, std::move(*text));
                else self->fail("WebRTC control message is not text");
            }
        });
        channel->onError([weak](std::string error) {
            if (auto self = weak.lock()) self->fail("WebRTC DataChannel: " + error);
        });
        std::lock_guard lock(state);
        if (channels[endpoint]) {
            fail_locked("WebRTC received a second control DataChannel");
            return;
        }
        channels[endpoint] = std::move(channel);
    }

    void attach_receiver(std::shared_ptr<rtc::Track> track) {
        if (track->mid() != kVideoMid) {
            fail("WebRTC received an unexpected video track");
            return;
        }
        const std::weak_ptr<Impl> weak = weak_from_this();
        auto depacketizer = std::make_shared<rtc::H264RtpDepacketizer>(rtc::NalUnit::Separator::LongStartSequence);
        depacketizer->addToChain(std::make_shared<rtc::RtcpReceivingSession>());
        track->setMediaHandler(std::move(depacketizer));
        track->onFrame([weak](rtc::binary data, rtc::FrameInfo info) {
            if (auto self = weak.lock()) self->receive_frame(std::move(data), info);
        });
        std::lock_guard lock(state);
        if (tracks[1]) {
            fail_locked("WebRTC received a second video track");
            return;
        }
        tracks[1] = std::move(track);
    }

    template<class Predicate>
    void wait_for(Clock::time_point deadline, Predicate done, const char* operation) {
        for (;;) {
            {
                std::lock_guard lock(state);
                if (!fault.empty()) throw std::runtime_error(fault);
            }
            if (done()) return;
            if (Clock::now() >= deadline) throw std::runtime_error(operation);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    void connect(Clock::time_point deadline) {
        rtc::Configuration config;
        config.bindAddress = kLoopbackAddress;
        config.disableAutoNegotiation = true;
        config.disableAutoGathering = true;
        config.maxMessageSize = kMaximumControlBytes;
        // ICE TCP, UDP mux, STUN and TURN remain disabled. DTLS fingerprint
        // verification remains enabled, with in-memory SDP as the trust path.
        const std::weak_ptr<Impl> weak = weak_from_this();
        for (auto& peer : peers) {
            peer = std::make_shared<rtc::PeerConnection>(config);
            peer->onStateChange([weak](rtc::PeerConnection::State next) {
                if (next == rtc::PeerConnection::State::Failed ||
                    next == rtc::PeerConnection::State::Disconnected ||
                    next == rtc::PeerConnection::State::Closed) {
                    if (auto self = weak.lock()) self->fail("WebRTC peer connection closed");
                }
            });
        }
        peers[1]->onTrack([weak](std::shared_ptr<rtc::Track> track) {
            if (auto self = weak.lock()) {
                try {
                    self->attach_receiver(std::move(track));
                } catch (const std::exception& error) {
                    self->fail(error.what());
                }
            }
        });
        peers[1]->onDataChannel([weak](std::shared_ptr<rtc::DataChannel> channel) {
            if (auto self = weak.lock()) {
                try {
                    self->attach_channel(1, std::move(channel));
                } catch (const std::exception& error) {
                    self->fail(error.what());
                }
            }
        });

        const uint32_t ssrc = std::random_device{}();
        rtc::Description::Video video(kVideoMid, rtc::Description::Direction::SendOnly);
        video.addH264Codec(kPayloadType);
        video.addSSRC(ssrc, "wingpin", "capture", "capture-video");
        tracks[0] = peers[0]->addTrack(video);
        auto rtp = std::make_shared<rtc::RtpPacketizationConfig>(
            ssrc, "wingpin", kPayloadType, rtc::H264RtpPacketizer::ClockRate);
        auto packetizer = std::make_shared<rtc::H264RtpPacketizer>(
            rtc::NalUnit::Separator::StartSequence, rtp);
        packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp));
        packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>());
        tracks[0]->setMediaHandler(std::move(packetizer));
        attach_channel(0, peers[0]->createDataChannel(kDataLabel));

        peers[0]->setLocalDescription(rtc::Description::Type::Offer);
        peers[0]->gatherLocalCandidates();
        wait_for(deadline, [&] { return peers[0]->gatheringState() == rtc::PeerConnection::GatheringState::Complete; },
                 "WebRTC offer ICE gathering timed out");
        const auto offer = loopback_description(*peers[0]);
        peers[1]->setRemoteDescription(offer);
        peers[1]->setLocalDescription(rtc::Description::Type::Answer);
        peers[1]->gatherLocalCandidates();
        wait_for(deadline, [&] { return peers[1]->gatheringState() == rtc::PeerConnection::GatheringState::Complete; },
                 "WebRTC answer ICE gathering timed out");
        const auto answer = loopback_description(*peers[1]);
        peers[0]->setRemoteDescription(answer);
        wait_for(deadline, [&] {
            std::lock_guard lock(state);
            return transports_open();
        }, "WebRTC media and control channels did not open");
        verify_selected_pair(*peers[0], offer, answer);
        verify_selected_pair(*peers[1], answer, offer);
        std::lock_guard lock(state);
        if (!fault.empty()) throw std::runtime_error(fault);
        opened = true;
    }

    bool transports_open() const {
        return tracks[0] && tracks[1] && channels[0] && channels[1] &&
               tracks[0]->isOpen() && tracks[1]->isOpen() && channels[0]->isOpen() && channels[1]->isOpen();
    }

    bool usable() const { return opened && !closed && fault.empty(); }

    void shutdown() {
        {
            std::lock_guard lock(state);
            closed = true;
            frames.clear();
            queued_video_bytes = 0;
            for (auto& queue : controls) queue.clear();
        }
        for (const auto& peer : peers) {
            if (!peer) continue;
            try {
                peer->close();
            } catch (...) {
                // The second peer must be closed even after an upstream error.
            }
        }
    }
};

RtcLoopback::RtcLoopback(std::function<void()> notify_control, std::function<void()> notify_video) :
    notify_control_(std::move(notify_control)), notify_video_(std::move(notify_video)) {}
RtcLoopback::~RtcLoopback() { stop(); }

std::shared_ptr<RtcLoopback::Impl> RtcLoopback::current() const {
    std::lock_guard lock(lifecycle_);
    return impl_;
}

bool RtcLoopback::start(std::chrono::milliseconds timeout, std::string& error) {
    std::lock_guard lock(lifecycle_);
    if (impl_) impl_->shutdown();
    impl_ = std::make_shared<Impl>(notify_control_, notify_video_);
    try {
        impl_->connect(Impl::Clock::now() + timeout);
        error.clear();
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        impl_->fail(error);
        impl_->shutdown();
        return false;
    }
}

void RtcLoopback::stop() {
    std::lock_guard lock(lifecycle_);
    if (impl_) impl_->shutdown();
    impl_.reset();
}

bool RtcLoopback::is_open() const {
    auto impl = current();
    if (!impl) return false;
    std::lock_guard lock(impl->state);
    return impl->usable() && impl->transports_open();
}

std::string RtcLoopback::failure() const {
    auto impl = current();
    if (!impl) return {};
    std::lock_guard lock(impl->state);
    return impl->fault;
}

bool RtcLoopback::send_h264(std::span<const uint8_t> annex_b, uint32_t timestamp_90k) {
    auto impl = current();
    if (!impl || annex_b.size() > kMaximumVideoBytes || !starts_with_annex_b(annex_b)) return false;
    std::lock_guard send_lock(impl->send_video);
    std::shared_ptr<rtc::Track> track;
    {
        std::lock_guard lock(impl->state);
        if (!impl->usable()) return false;
        track = impl->tracks[0];
    }
    if (!track->isOpen()) return false;
    try {
        track->sendFrame(reinterpret_cast<const std::byte*>(annex_b.data()), annex_b.size(),
                         rtc::FrameInfo(timestamp_90k));
        return true;
    } catch (const std::exception& error) {
        impl->fail(error.what());
        return false;
    }
}

std::optional<RtcH264Frame> RtcLoopback::receive_h264() {
    auto impl = current();
    if (!impl) return std::nullopt;
    std::lock_guard lock(impl->state);
    if (!impl->usable() || impl->frames.empty()) return std::nullopt;
    auto frame = std::move(impl->frames.front());
    impl->frames.pop_front();
    impl->queued_video_bytes -= frame.annex_b.size();
    return frame;
}

bool RtcLoopback::send_control(RtcEndpoint sender, std::string_view message) {
    auto impl = current();
    if (!impl || message.size() > kMaximumControlBytes) return false;
    const auto endpoint = endpoint_index(sender);
    std::lock_guard send_lock(impl->send_data[endpoint]);
    std::shared_ptr<rtc::DataChannel> channel;
    {
        std::lock_guard lock(impl->state);
        if (!impl->usable()) return false;
        channel = impl->channels[endpoint];
    }
    if (!channel->isOpen() || channel->bufferedAmount() >= kMaximumControlBytes * kMaximumControlQueue)
        return false;
    try {
        // libdatachannel reports false when a send is buffered, not rejected.
        channel->send(std::string(message));
        return true;
    } catch (const std::exception& error) {
        impl->fail(error.what());
        return false;
    }
}

std::optional<std::string> RtcLoopback::receive_control(RtcEndpoint receiver) {
    auto impl = current();
    if (!impl) return std::nullopt;
    std::lock_guard lock(impl->state);
    auto& queue = impl->controls[endpoint_index(receiver)];
    if (!impl->usable() || queue.empty()) return std::nullopt;
    auto message = std::move(queue.front());
    queue.pop_front();
    return message;
}

}  // namespace wpin::client
