#import "ECUWebRTC.h"
#import <WebRTC/WebRTC.h>
#include <atomic>
#include <optional>

namespace {
// The 32-bit watermark is confined to one luma row. VideoToolbox already
// supplies NV12, so avoid allocating and converting an entire I420 image.
uint32_t readSequence(const uint8_t *row) {
    if (row[32] < 180 || row[56] > 65) return 0;
    uint32_t sequence = 0;
    for (int bit = 0; bit < 32; ++bit) {
        const uint8_t luma = row[80 + bit * 24];
        if (luma > 180) sequence |= uint32_t{1} << bit;
        else if (luma > 65) return 0;
    }
    return sequence;
}

std::optional<uint32_t> nv12Sequence(CVPixelBufferRef buffer, size_t width, size_t height) {
    if (!buffer) return std::nullopt;
    const auto format = CVPixelBufferGetPixelFormatType(buffer);
    if (format != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
        format != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) return std::nullopt;
    // A cropped RTCCVPixelBuffer can reference a larger backing surface. Only
    // read directly when the plane is exactly the displayed frame.
    if (CVPixelBufferGetPlaneCount(buffer) != 2 ||
        CVPixelBufferGetWidthOfPlane(buffer, 0) != width ||
        CVPixelBufferGetHeightOfPlane(buffer, 0) != height ||
        CVPixelBufferGetBytesPerRowOfPlane(buffer, 0) < width) return std::nullopt;
    if (CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
        return std::nullopt;
    const auto *base = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(buffer, 0));
    const auto stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, 0);
    const uint32_t sequence = base ? readSequence(base + (height - 8) * stride) : 0;
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    return sequence;
}

constexpr uint64_t canvasKey(uint32_t width, uint32_t height) {
    return (static_cast<uint64_t>(width) << 32) | height;
}

constexpr NSUInteger maxMessage = 16384;
constexpr uint64_t maxQueue = 65536;
NSError *failed() {
    return [NSError errorWithDomain:@"Wingpin WebRTC" code:1 userInfo:nil];
}

bool loopbackCandidate(NSString *line) {
    NSArray<NSString *> *parts = [line componentsSeparatedByString:@" "];
    return parts.count >= 8 && [parts[7] isEqualToString:@"host"] &&
        ([parts[4] isEqualToString:@"127.0.0.1"] || [parts[4] isEqualToString:@"::1"]);
}

NSString *localCandidates(NSString *sdp) {
    NSMutableArray<NSString *> *allowed = [NSMutableArray array];
    bool found = false;
    for (NSString *line in [sdp componentsSeparatedByString:@"\r\n"]) {
        if ([line hasPrefix:@"a=candidate:"]) {
            if (!loopbackCandidate(line)) continue;
            found = true;
        }
        // Do not advertise interface IPs on default-candidate or RTCP lines.
        if ([line hasPrefix:@"c=IN IP4 "]) { [allowed addObject:@"c=IN IP4 0.0.0.0"]; continue; }
        if ([line hasPrefix:@"c=IN IP6 "]) { [allowed addObject:@"c=IN IP6 ::"]; continue; }
        if ([line hasPrefix:@"a=rtcp:"]) { [allowed addObject:@"a=rtcp:9 IN IP4 0.0.0.0"]; continue; }
        [allowed addObject:line];
    }
    return found ? [allowed componentsJoinedByString:@"\r\n"] : nil;
}
}

// The macOS WebRTC factory advertises H.264 Level 3.1 by default. VideoToolbox
// rejects the larger WPin canvases at that level. Only the local WPin pair uses
// Level 5.1 (1920×1248 at 60 fps); leave public service negotiation untouched.
static NSArray<RTCVideoCodecInfo *> *h264Codecs(NSArray<RTCVideoCodecInfo *> *offered, BOOL localECU) {
    NSMutableArray<RTCVideoCodecInfo *> *result = [NSMutableArray array];
    for (RTCVideoCodecInfo *codec in offered) {
        if (![codec.name isEqualToString:@"H264"]) continue;
        NSString *value = codec.parameters[@"profile-level-id"];
        if (!localECU || value.length != 6) {
            [result addObject:codec];
            continue;
        }
        RTCH264ProfileLevelId *profile = [[RTCH264ProfileLevelId alloc] initWithHexString:value];
        if (!profile || profile.level >= RTCH264Level5_1) {
            [result addObject:codec];
            continue;
        }
        NSMutableDictionary *parameters = [codec.parameters mutableCopy];
        parameters[@"profile-level-id"] =
            [[RTCH264ProfileLevelId alloc] initWithProfile:profile.profile level:RTCH264Level5_1].hexString;
        [result addObject:[[RTCVideoCodecInfo alloc] initWithName:codec.name parameters:parameters
                                                scalabilityModes:codec.scalabilityModes]];
    }
    return result;
}

@interface ECUH264Encoder : RTCDefaultVideoEncoderFactory
@property (nonatomic) BOOL localECU;
@end
@implementation ECUH264Encoder
- (NSArray<RTCVideoCodecInfo *> *)supportedCodecs {
    return h264Codecs(super.supportedCodecs, _localECU);
}
@end

@interface ECUH264Decoder : RTCDefaultVideoDecoderFactory
@property (nonatomic) BOOL localECU;
@end
@implementation ECUH264Decoder
- (NSArray<RTCVideoCodecInfo *> *)supportedCodecs {
    return h264Codecs(super.supportedCodecs, _localECU);
}
@end

@interface ECURTCPeer () <RTCPeerConnectionDelegate, RTCDataChannelDelegate, RTCVideoRenderer>
@property (atomic, strong) RTCPeerConnection *peer;
@property (atomic, strong, nullable) RTCDataChannel *channel;
@property (atomic, strong, nullable) RTCVideoTrack *remoteTrack;
@property (atomic, strong, nullable) RTCVideoCapturer *capturer;
@property (atomic, strong, nullable) RTCVideoSource *source;
@property (atomic, strong, nullable) RTCRtpTransceiver *video;
@property (atomic, copy, nullable) ECURTCDescription pendingDescription;
@end

@implementation ECURTCPeer {
    RTCPeerConnectionFactory *_factory;
    RTCMediaConstraints *_constraints;
    NSString *_label;
    bool _loopbackOnly;
    std::atomic_bool _closed;
    std::atomic_bool _revoked;
    std::atomic_bool _notified;
    std::atomic<uint64_t> _expectedCanvas;
}

- (instancetype)initWithLoopbackOnly:(BOOL)loopbackOnly publisher:(BOOL)publisher audio:(BOOL)audio label:(NSString *)label {
    self = [super init];
    if (!self) return nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ RTCInitializeSSL(); RTCSetMinDebugLogLevel(RTCLoggingSeverityError); });
    _loopbackOnly = loopbackOnly;
    _label = [label copy];
    _expectedCanvas = 0;
    ECUH264Encoder *encoder = [ECUH264Encoder new];
    ECUH264Decoder *decoder = [ECUH264Decoder new];
    encoder.localECU = decoder.localECU = loopbackOnly && [label isEqualToString:@"ecu-control"];
    _factory = [[RTCPeerConnectionFactory alloc] initWithEncoderFactory:encoder decoderFactory:decoder];
    if (loopbackOnly) {
        RTCPeerConnectionFactoryOptions *options = [RTCPeerConnectionFactoryOptions new];
        options.ignoreWiFiNetworkAdapter = YES;
        options.ignoreEthernetNetworkAdapter = YES;
        options.ignoreVPNNetworkAdapter = YES;
        options.ignoreCellularNetworkAdapter = YES;
        [_factory setOptions:options];
    }
    RTCConfiguration *config = [RTCConfiguration new];
    config.iceServers = @[];
    config.sdpSemantics = RTCSdpSemanticsUnifiedPlan;
    config.tcpCandidatePolicy = RTCTcpCandidatePolicyDisabled;
    _constraints = [[RTCMediaConstraints alloc] initWithMandatoryConstraints:nil optionalConstraints:nil];
    self.peer = [_factory peerConnectionWithConfiguration:config constraints:_constraints delegate:self];
    if (!self.peer) return nil;
    if (audio) {
        RTCRtpTransceiverInit *options = [RTCRtpTransceiverInit new];
        options.direction = RTCRtpTransceiverDirectionRecvOnly;
        // Negotiate the required media section without installing a microphone.
        if (![self.peer addTransceiverOfType:RTCRtpMediaTypeAudio init:options]) return nil;
    }
    if (!publisher) return self;

    RTCVideoSource *source = [_factory videoSourceForScreenCast:YES];
    RTCVideoTrack *track = [_factory videoTrackWithSource:source trackId:@"ecu-screen"];
    RTCRtpTransceiverInit *options = [RTCRtpTransceiverInit new];
    options.direction = RTCRtpTransceiverDirectionSendOnly;
    options.streamIds = @[@"ecu"];
    RTCRtpTransceiver *video = [self.peer addTransceiverWithTrack:track init:options];
    if (!video) return nil;
    self.source = source;
    self.capturer = [[RTCVideoCapturer alloc] initWithDelegate:source];
    self.video = video;
    RTCDataChannelConfiguration *data = [RTCDataChannelConfiguration new];
    data.isOrdered = YES;
    self.channel = [self.peer dataChannelForLabel:_label configuration:data];
    if (!self.channel) return nil;
    self.channel.delegate = self;
    return self;
}

- (BOOL)expectVideoWidth:(NSInteger)width height:(NSInteger)height {
    if (!_loopbackOnly || _closed || _revoked || self.source || self.isReady ||
        !((width == 1024 && height == 664) || (width == 1440 && height == 936) ||
          (width == 1920 && height == 1248))) return NO;
    uint64_t unset = 0;
    return _expectedCanvas.compare_exchange_strong(unset, canvasKey(width, height));
}

- (void)dealloc { [self close]; }

- (BOOL)isReady {
    RTCDataChannel *dc = self.channel;
    return !_closed && !_revoked && dc != nil && dc.readyState == RTCDataChannelStateOpen;
}

- (uint64_t)bufferedAmount { return self.channel.bufferedAmount; }

- (void)completeGathering {
    ECURTCDescription done = nil;
    @synchronized(self) {
        if (_closed || self.peer.iceGatheringState != RTCIceGatheringStateComplete) return;
        done = self.pendingDescription;
        self.pendingDescription = nil;
    }
    if (done) {
        NSString *sdp = self.peer.localDescription.sdp;
        if (_loopbackOnly && sdp) sdp = localCandidates(sdp);
        done(sdp, sdp ? nil : failed());
    }
}

- (void)setLocal:(RTCSessionDescription *)description completion:(ECURTCDescription)done {
    if (_closed || !description) { done(nil, failed()); return; }
    __weak ECURTCPeer *weakSelf = self;
    [self.peer setLocalDescription:description completionHandler:^(NSError *error) {
        ECURTCPeer *owner = weakSelf;
        if (error || !owner || owner->_closed) { done(nil, error ?: failed()); return; }
        @synchronized(owner) { owner.pendingDescription = done; }
        [owner completeGathering];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            ECURTCPeer *current = weakSelf;
            if (!current) return;
            ECURTCDescription expired = nil;
            @synchronized(current) {
                expired = current.pendingDescription;
                current.pendingDescription = nil;
            }
            if (expired) expired(nil, failed());
        });
    }];
}

- (void)makeOffer:(ECURTCDescription)done {
    if (_closed) { done(nil, failed()); return; }
    __weak ECURTCPeer *weakSelf = self;
    [self.peer offerForConstraints:_constraints completionHandler:^(RTCSessionDescription *sdp, NSError *error) {
        ECURTCPeer *owner = weakSelf;
        if (!owner || error) done(nil, error ?: failed());
        else [owner setLocal:sdp completion:done];
    }];
}

- (void)makeAnswer:(NSString *)offer completion:(ECURTCDescription)done {
    if (_loopbackOnly) offer = localCandidates(offer);
    if (_closed || !offer) { done(nil, failed()); return; }
    __weak ECURTCPeer *weakSelf = self;
    [self.peer setRemoteDescription:[[RTCSessionDescription alloc] initWithType:RTCSdpTypeOffer sdp:offer]
                  completionHandler:^(NSError *error) {
        ECURTCPeer *owner = weakSelf;
        if (error || !owner || owner->_closed) { done(nil, error ?: failed()); return; }
        [owner.peer answerForConstraints:owner->_constraints completionHandler:^(RTCSessionDescription *sdp, NSError *error) {
            if (error) done(nil, error);
            else [owner setLocal:sdp completion:done];
        }];
    }];
}

- (void)applyAnswer:(NSString *)answer completion:(ECURTCResult)done {
    if (_loopbackOnly) answer = localCandidates(answer);
    if (_closed || !answer) { done(failed()); return; }
    __weak ECURTCPeer *weakSelf = self;
    [self.peer setRemoteDescription:[[RTCSessionDescription alloc] initWithType:RTCSdpTypeAnswer sdp:answer]
                  completionHandler:^(NSError *error) {
        ECURTCPeer *owner = weakSelf;
        RTCRtpTransceiverDirection direction;
        if (error || !owner || owner->_closed || owner->_revoked ||
            ![owner.video currentDirection:&direction] || direction != RTCRtpTransceiverDirectionSendOnly) {
            done(error ?: failed());
        } else {
            done(nil);
        }
    }];
}

- (BOOL)publish:(CVPixelBufferRef)image atNanoseconds:(int64_t)timestamp {
    if (!self.ready || !image || !self.source) return NO;
    RTCCVPixelBuffer *pixels = [[RTCCVPixelBuffer alloc] initWithPixelBuffer:image];
    RTCVideoFrame *frame = [[RTCVideoFrame alloc] initWithBuffer:pixels rotation:RTCVideoRotation_0 timeStampNs:timestamp];
    [self.source capturer:self.capturer didCaptureVideoFrame:frame];
    return YES;
}

- (BOOL)sendMessage:(NSData *)data {
    RTCDataChannel *channel = self.channel;
    if (!self.ready || !data.length || data.length > maxMessage || self.bufferedAmount > maxQueue) return NO;
    return [channel sendData:[[RTCDataBuffer alloc] initWithData:data isBinary:NO]];
}

- (void)setBitrateLimit:(int)bitsPerSecond {
    RTCRtpSender *sender = self.video.sender;
    if (_closed || !sender) return;
    RTCRtpParameters *parameters = sender.parameters;
    parameters.encodings.firstObject.maxBitrateBps = @(bitsPerSecond);
    parameters.encodings.firstObject.maxFramerate = @60;
    sender.parameters = parameters;
}

- (void)videoStatistics:(void (^)(NSDictionary<NSString *, NSObject *> *values))completion {
    if (_closed || _revoked) { completion(@{}); return; }
    // Layer 1: configured RTP sender ceilings (whitelisted scalars only).
    NSMutableDictionary<NSString *, NSObject *> *configured = [NSMutableDictionary dictionary];
    RTCRtpSender *sender = self.video.sender;
    if (sender) {
        RTCRtpParameters *params = sender.parameters;
        RTCRtpEncodingParameters *enc = params.encodings.firstObject;
        if (enc.maxBitrateBps) configured[@"maxBitrateBps"] = enc.maxBitrateBps;
        if (enc.maxFramerate) configured[@"maxFramerate"] = enc.maxFramerate;
        if (params.degradationPreference) configured[@"degradationPreference"] = params.degradationPreference;
    }
    [self.peer statisticsWithCompletionHandler:^(RTCStatisticsReport *report) {
        NSMutableDictionary<NSString *, NSObject *> *values = [NSMutableDictionary dictionaryWithDictionary:configured];
        for (RTCStatistics *stats in report.statistics.allValues) {
            NSDictionary<NSString *, NSObject *> *fields = stats.values;
            if ([stats.type isEqualToString:@"outbound-rtp"] && [fields[@"kind"] isEqual:@"video"]) {
                // Layer 2 (encoder target/status) + Layer 3 (actual outbound counters).
                for (NSString *key in @[@"encoderImplementation", @"powerEfficientEncoder", @"framesEncoded",
                                        @"framesSent", @"bytesSent", @"keyFramesEncoded", @"totalEncodeTime",
                                        @"frameWidth", @"frameHeight", @"targetBitrate", @"qualityLimitationReason"]) {
                    if (fields[key]) values[key] = fields[key];
                }
            } else if ([stats.type isEqualToString:@"candidate-pair"] && [fields[@"nominated"] isEqual:@YES] &&
                       [fields[@"state"] isEqual:@"succeeded"] && fields[@"availableOutgoingBitrate"]) {
                values[@"availableOutgoingBitrate"] = fields[@"availableOutgoingBitrate"];
            }
        }
        completion(values);
    }];
}

- (void)revoke { _revoked = true; }

- (void)close {
    if (_closed.exchange(true)) return;
    ECURTCDescription pending = nil;
    @synchronized(self) { pending = self.pendingDescription; self.pendingDescription = nil; }
    RTCDataChannel *channel = self.channel;
    channel.delegate = nil;
    [channel close];
    [self.remoteTrack removeRenderer:self];
    [self.peer close];
    if (pending) pending(nil, failed());
}

- (void)peerConnection:(RTCPeerConnection *)p didChangeSignalingState:(RTCSignalingState)s {}
- (void)peerConnection:(RTCPeerConnection *)p didAddStream:(RTCMediaStream *)s {}
- (void)peerConnection:(RTCPeerConnection *)p didRemoveStream:(RTCMediaStream *)s {}
- (void)peerConnectionShouldNegotiate:(RTCPeerConnection *)p {}
- (void)peerConnection:(RTCPeerConnection *)p didGenerateIceCandidate:(RTCIceCandidate *)c {}
- (void)peerConnection:(RTCPeerConnection *)p didRemoveIceCandidates:(NSArray<RTCIceCandidate *> *)c {}
- (void)peerConnection:(RTCPeerConnection *)p didChangeIceGatheringState:(RTCIceGatheringState)s {
    if (s == RTCIceGatheringStateComplete) [self completeGathering];
}
- (void)peerConnection:(RTCPeerConnection *)p didChangeIceConnectionState:(RTCIceConnectionState)s {
    if (s == RTCIceConnectionStateFailed || s == RTCIceConnectionStateDisconnected) [self lost];
}
- (void)peerConnection:(RTCPeerConnection *)p didAddReceiver:(RTCRtpReceiver *)receiver streams:(NSArray<RTCMediaStream *> *)streams {
    if (!_closed && [receiver.track isKindOfClass:RTCVideoTrack.class]) {
        self.remoteTrack = (RTCVideoTrack *)receiver.track;
        [self.remoteTrack addRenderer:self];
    }
}
- (void)peerConnection:(RTCPeerConnection *)p didOpenDataChannel:(RTCDataChannel *)channel {
    if (_closed || ![channel.label isEqualToString:_label] || self.channel) { [channel close]; return; }
    self.channel = channel;
    channel.delegate = self;
    [self dataChannelDidChangeState:channel];
}
- (void)dataChannelDidChangeState:(RTCDataChannel *)channel {
    if (self.ready && !_notified.exchange(true)) {
        void (^ready)(void) = self.onReady;
        if (ready) ready();
    } else if (channel.readyState == RTCDataChannelStateClosed) {
        [self lost];
    }
}
- (void)dataChannel:(RTCDataChannel *)channel didReceiveMessageWithBuffer:(RTCDataBuffer *)buffer {
    if (_closed || _revoked || buffer.isBinary || buffer.data.length > maxMessage) return;
    void (^message)(NSData *) = self.onMessage;
    if (message) message(buffer.data);
}
- (void)setSize:(CGSize)size {}
- (void)renderFrame:(RTCVideoFrame *)frame {
    if (_closed || _revoked || !frame) return;
    const auto configured = _expectedCanvas.load();
    if (canvasKey(frame.width, frame.height) != (configured ? configured : canvasKey(1024, 664))) return;
    auto *pixels = [frame.buffer isKindOfClass:RTCCVPixelBuffer.class] ? (RTCCVPixelBuffer *)frame.buffer : nil;
    // Never pair metadata for one geometry with a cropped, scaled, or larger
    // backing surface. The receiver passes the original CVPixelBuffer onward.
    if (pixels && ([pixels requiresCropping] || [pixels requiresScalingToWidth:frame.width height:frame.height] ||
                   CVPixelBufferGetWidth(pixels.pixelBuffer) != static_cast<size_t>(frame.width) ||
                   CVPixelBufferGetHeight(pixels.pixelBuffer) != static_cast<size_t>(frame.height))) return;
    void (^render)(CVPixelBufferRef, int64_t) = self.onFrame;
    if (pixels && render) render(pixels.pixelBuffer, frame.timeStampNs);
    void (^decoded)(uint32_t, int64_t) = self.onFrameSequence;
    if (!decoded) return;
    auto fromPlane = pixels
        ? nv12Sequence(pixels.pixelBuffer, frame.width, frame.height) : std::nullopt;
    uint32_t sequence = 0;
    if (fromPlane.has_value()) {
        sequence = *fromPlane;
    } else {
        id<RTCI420Buffer> planar = [frame.buffer toI420];
        if (!planar || !planar.dataY || planar.strideY < frame.width ||
            planar.width != frame.width || planar.height != frame.height) return;
        sequence = readSequence(planar.dataY + (frame.height - 8) * planar.strideY);
    }
    if (sequence > 0 && !_closed && !_revoked) decoded(sequence, frame.timeStampNs);
}
- (void)lost {
    if (_closed) return;
    void (^ended)(void) = self.onEnded;
    if (ended) ended();
}
@end
