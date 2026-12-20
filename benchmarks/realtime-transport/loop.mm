// 基于 ECU 交接包 S7 的独立原型，使用公开 WebRTC M159。
// 离线传输实验。两端只交换本进程生成的回环候选，永远不接触屏幕、音频或实际输入。
#import <Foundation/Foundation.h>
#import <CoreVideo/CoreVideo.h>
#import <WebRTC/WebRTC.h>
#include "ECUNative.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using Clock=std::chrono::steady_clock;
static int64_t nowNs(){return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();}
static void require(bool b,const char* msg){if(!b){fprintf(stderr,"未通过：%s\n",msg);std::exit(2);}}
#if defined(LAB_800P)
static constexpr int W=1280,H=800;
#elif defined(LAB_720P)
static constexpr int W=1280,H=720;
#else
static constexpr int W=1024,H=664;
#endif
static constexpr int N=120,skip=15;
static std::atomic<int64_t> sent[N+1],decoded[N+1],command[N+1],reply[N+1];
static std::atomic<int> errCount{0},highest{0},frames{0},ackCount{0},maskOk{0},repeated{0};
static std::atomic<bool> running{true};
static void run_for(double seconds) {
    @autoreleasepool { [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]]; }
}
static void wait_until(bool (^test)(void),double seconds,const char* what) {
    const auto limit=nowNs()+int64_t(seconds*1e9);
    while(!test() && nowNs()<limit)run_for(0.002);
    require(test(),what);
}
static void done(NSError *e) {if(e){fprintf(stderr,"信令失败，错误码 %ld\n",(long)e.code);std::exit(3);}}
static void emit(RTCDataChannel *ch,NSString *kind,int idx) {
    NSData *data=[NSJSONSerialization dataWithJSONObject:@{@"kind":kind,@"frame":@(idx),@"session":@1}
                                        options:0 error:nil];
    if(ch.readyState!=RTCDataChannelStateOpen||![ch sendData:[[RTCDataBuffer alloc] initWithData:data isBinary:NO]])++errCount;
}
// The test uses a cursor in memory. There is no CGEvent or Accessibility path.
struct Control {
    int epoch = 1;
    int lastId = 0;
    double x = 0;
    int pathPoints = 0;
    bool enabled = true;
    int applied = 0;

    NSString* admit(int requestEpoch, int id, int frame, int xNext) {
        if (requestEpoch != epoch || !enabled) return @"epoch";
        if (frame < 1 || frame > N || !reply[frame] ||
            nowNs() - sent[frame] > 1'500'000'000) return @"frame";
        if (id <= lastId) return @"duplicate";
        if (xNext < 0 || xNext >= W) return @"target";
        lastId = id;
        return nil;
    }

    bool current(int requestEpoch, int frame) const {
        return enabled && epoch == requestEpoch &&
               nowNs() - sent[frame] <= 1'500'000'000;
    }

    void stop() {
        enabled = false;
        ++epoch;
    }
};

// Control state and test receipts are owned by the main queue.
static Control control;
static NSMutableDictionary<NSNumber*, NSString*>* controlReceipts;

static void emitControl(RTCDataChannel* channel, NSDictionary* message) {
    NSData* bytes = [NSJSONSerialization dataWithJSONObject:message options:0 error:nil];
    if (channel.readyState != RTCDataChannelStateOpen ||
        ![channel sendData:[[RTCDataBuffer alloc] initWithData:bytes isBinary:NO]]) ++errCount;
}

static void handleControl(RTCDataChannel* channel, NSDictionary* obj, bool isSource) {
    NSString* kind = obj[@"kind"];
    if ([kind isEqual:@"control.ack"] && !isSource) {
        if (controlReceipts[obj[@"token"]]) ++errCount;
        controlReceipts[obj[@"token"]] = obj[@"status"];
        return;
    }
    if (!isSource || ![obj[@"token"] isKindOfClass:NSNumber.class]) { ++errCount; return; }
    auto acknowledge = ^(NSString* status) {
        emitControl(channel, @{@"kind": @"control.ack", @"token": obj[@"token"], @"status": status});
    };
    const int epoch = [obj[@"session_epoch"] intValue];
    if ([kind isEqual:@"control.stop"]) {
        if (epoch != control.epoch) { acknowledge(@"epoch"); return; }
        control.stop();
        acknowledge(@"stopped");
        return;
    }

    const int frame = [obj[@"frame_seq"] intValue];
    const int x = [obj[@"x"] intValue];
    if (![obj[@"target"] isEqual:@"synthetic-canvas"] || ![kind isEqual:@"control.move"]) {
        acknowledge(@"target");
        return;
    }
    if (NSString* reason = control.admit(epoch, [obj[@"id"] intValue], frame, x)) {
        acknowledge(reason);
        return;
    }
    std::array<CGPoint, ECUMaxDragSteps> points;
    const auto path = ecu_drag_path({control.x, 0}, {static_cast<double>(x), 0}, true, 0, points.data());
    const int64_t delay = [obj[@"scheduled"] boolValue] ? 60 * NSEC_PER_MSEC : 0;
    const dispatch_time_t start = dispatch_time(DISPATCH_TIME_NOW, delay);
    for (intptr_t i = 0; i < path.count; ++i) {
        const double point = points[i].x;
        const bool last = i + 1 == path.count;
        const dispatch_time_t due = dispatch_time(start, i * (NSEC_PER_SEC / 60));
        dispatch_after(due, dispatch_get_main_queue(), ^{
            // Recheck immediately before each scheduled sample.
            const bool allowed = control.current(epoch, frame);
            if (allowed) {
                control.x = point;
                ++control.pathPoints;
            }
            if (last) {
                if (allowed) ++control.applied;
                acknowledge(allowed ? @"applied" : @"cancelled");
            }
        });
    }
}

@interface End : NSObject <RTCPeerConnectionDelegate, RTCDataChannelDelegate, RTCVideoRenderer>
@property(atomic,strong) RTCDataChannel *dc;
@property(atomic,strong) RTCVideoTrack *track;
@property(atomic,assign) BOOL isSource;
@property(atomic,assign) BOOL gathered;
@property(atomic,strong) NSMutableArray<RTCIceCandidate *> *candidates;
@end
@implementation End
-(instancetype)init {self=[super init];if(self)_candidates=[NSMutableArray array];return self;}
-(void)peerConnection:(RTCPeerConnection*)p didChangeSignalingState:(RTCSignalingState)s {}
-(void)peerConnection:(RTCPeerConnection*)p didAddStream:(RTCMediaStream*)s {}
-(void)peerConnection:(RTCPeerConnection*)p didRemoveStream:(RTCMediaStream*)s {}
-(void)peerConnectionShouldNegotiate:(RTCPeerConnection*)p {}
-(void)peerConnection:(RTCPeerConnection*)p didChangeIceConnectionState:(RTCIceConnectionState)s {}
-(void)peerConnection:(RTCPeerConnection*)p didChangeIceGatheringState:(RTCIceGatheringState)s {
    if(s==RTCIceGatheringStateComplete)self.gathered=YES;
}
-(void)peerConnection:(RTCPeerConnection*)p didGenerateIceCandidate:(RTCIceCandidate*)c {
    NSArray<NSString*>* fields=[c.sdp componentsSeparatedByString:@" "];
    if(fields.count>=8 && ([fields[4] isEqual:@"127.0.0.1"] || [fields[4] isEqual:@"::1"]) &&
       [fields[7] isEqual:@"host"]){@synchronized(self){[self.candidates addObject:c];}}
}
-(void)peerConnection:(RTCPeerConnection*)p didRemoveIceCandidates:(NSArray<RTCIceCandidate*>*)x {}
-(void)peerConnection:(RTCPeerConnection*)p didOpenDataChannel:(RTCDataChannel*)dc {
    self.dc=dc;dc.delegate=self;
}
-(void)peerConnection:(RTCPeerConnection*)p didAddReceiver:(RTCRtpReceiver*)rx streams:(NSArray<RTCMediaStream*>*)streams {
    if(!self.isSource && [rx.track isKindOfClass:RTCVideoTrack.class]){
        self.track=(RTCVideoTrack*)rx.track;[self.track addRenderer:self];
    }
}
-(void)dataChannelDidChangeState:(RTCDataChannel*)dc {}
-(void)dataChannel:(RTCDataChannel*)dc didReceiveMessageWithBuffer:(RTCDataBuffer*)buf {
    if(!running)return;
    NSDictionary *obj=[NSJSONSerialization JSONObjectWithData:buf.data options:0 error:nil];
    if (![obj isKindOfClass:NSDictionary.class] || ![obj[@"kind"] isKindOfClass:NSString.class]) {
        ++errCount; return;
    }
    if ([obj[@"kind"] hasPrefix:@"control."]) {
        const bool isSource = self.isSource;
        dispatch_async(dispatch_get_main_queue(), ^{ handleControl(dc, obj, isSource); });
        return;
    }
    if(![obj[@"frame"] isKindOfClass:NSNumber.class]||
       ![obj[@"session"] isKindOfClass:NSNumber.class]){++errCount;return;}
    int i=[obj[@"frame"] intValue];
    if(i<1||i>N||[obj[@"session"] intValue]!=1||!sent[i]||!command[i]){ ++errCount;return; }
    if(self.isSource && [obj[@"kind"] isEqual:@"probe"]){
        if(highest>=i || nowNs()-sent[i]>2'000'000'000){++errCount;return;}
        highest=i;
        // 只确认上游视频帧的序号。这里没有系统执行接口。
        dispatch_async(dispatch_get_main_queue(), ^{if(running)emit(self.dc,@"ack",i);});
    }else if(!self.isSource && [obj[@"kind"] isEqual:@"ack"]){
        if(reply[i].exchange(nowNs())){++errCount;return;} ++ackCount;
    }else ++errCount;
}
-(void)setSize:(CGSize)s {}
-(void)renderFrame:(RTCVideoFrame *)frame {
    if(!running||!frame)return;
    const int64_t t=nowNs();
    id<RTCI420Buffer> pix=[frame.buffer toI420];
    if(!pix||pix.width!=W||pix.height!=H){++errCount;return;}
    auto luma=[&](int x,int y){return pix.dataY[y*pix.strideY+x];};
    int i=0;
    for(int bit=0;bit<8;bit++)if(luma(40+bit*64,48)>128)i|=1<<bit;
    if(i<1||i>N||!sent[i]){++errCount;return;}
    int64_t zero=0;
    if(!decoded[i].compare_exchange_strong(zero,t)){++repeated;return;}
    if(luma(760,456)>38 || luma(800,496)>38 || luma(760,400)<130){++errCount;return;}
    ++maskOk; ++frames;
    dispatch_async(dispatch_get_main_queue(),^{
        if(!running)return;
        command[i]=nowNs();
        emit(self.dc,@"probe",i);
    });
}
@end
static RTCVideoFrame *nextFrame(int i) {
    CVPixelBufferRef pb=nullptr;
    NSDictionary* attrs=@{(id)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    require(CVPixelBufferCreate(nullptr,W,H,kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
      (__bridge CFDictionaryRef)attrs,&pb)==kCVReturnSuccess,"生成像素缓冲");
    require(CVPixelBufferLockBaseAddress(pb,0)==kCVReturnSuccess,"访问像素缓冲");
    auto y0=static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb,0));
    auto stride=CVPixelBufferGetBytesPerRowOfPlane(pb,0);
    memset(y0,203,stride*H);
    memset(CVPixelBufferGetBaseAddressOfPlane(pb,1),128,CVPixelBufferGetBytesPerRowOfPlane(pb,1)*(H/2));
    auto paint=[&](int x,int y,int w,int h,int luma){for(int n=0;n<h;n++)memset(y0+(y+n)*stride+x,luma,w);};
    for(int j=0;j<8;j++)paint(16+j*64,20,48,56,(i&(1<<j))?235:16);
    for(int j=0;j<10;j++)paint(56,140+52*j,160+(j*113)%395,18,60+9*j);
    paint(580+i*3,210,62,94,33);
    // 合成的保密区域在编码之前覆盖。接收端检查黑块与相邻可见区。
    paint(720,432,272,128,16);
    CVPixelBufferUnlockBaseAddress(pb,0);
    RTCCVPixelBuffer *pixel=[[RTCCVPixelBuffer alloc] initWithPixelBuffer:pb];CVPixelBufferRelease(pb);
    int64_t t=nowNs();
    RTCVideoFrame *frame=[[RTCVideoFrame alloc] initWithBuffer:pixel rotation:RTCVideoRotation_0 timeStampNs:t];
    sent[i]=t;
    return frame;
}

static void summarize(const char* label,std::vector<double> a){
    std::sort(a.begin(),a.end());size_t n=a.size();require(n>0,"样本为空");
    printf("%s %zu 条，中位数 %.3f ms，P95 %.3f ms\n",label,n,(a[n/2]+a[(n-1)/2])/2,a[(n*95-1)/100]);
}
#if defined(LAB_LEVEL32)
// 这两端都是本机实验端。保留原有编码档次，只将告知对端的 H.264 等级改为 3.2。
static NSArray<RTCVideoCodecInfo*> *level32(NSArray<RTCVideoCodecInfo*> *xs){
    NSMutableArray *out=[NSMutableArray array];
    for(RTCVideoCodecInfo* x in xs){
        if(![x.name.uppercaseString isEqual:@"H264"])continue;
        NSMutableDictionary *parameters=[x.parameters mutableCopy];
        NSString *profile=parameters[@"profile-level-id"];
        if(profile.length!=6)continue;
#ifdef LAB_BASELINE
        if(![profile.lowercaseString hasPrefix:@"42"])continue;
#endif
        parameters[@"profile-level-id"]=[[profile substringToIndex:4] stringByAppendingString:@"20"];
        [out addObject:[[RTCVideoCodecInfo alloc] initWithName:x.name parameters:parameters scalabilityModes:x.scalabilityModes]];
    }
    require(out.count>0,"找不到 H.264 配置");
    return out;
}
@interface LabEncoder : RTCVideoEncoderFactoryH264
@end
@implementation LabEncoder
-(NSArray<RTCVideoCodecInfo*>*)supportedCodecs{return level32([super supportedCodecs]);}
@end
@interface LabDecoder : RTCVideoDecoderFactoryH264
@end
@implementation LabDecoder
-(NSArray<RTCVideoCodecInfo*>*)supportedCodecs{return level32([super supportedCodecs]);}
@end
#else
@compatibility_alias LabEncoder RTCVideoEncoderFactoryH264;
@compatibility_alias LabDecoder RTCVideoDecoderFactoryH264;
#endif

static void verifyReport(RTCPeerConnection *pc) {
    __block bool ready=false;
    [pc statisticsWithCompletionHandler:^(RTCStatisticsReport *report){
        dispatch_async(dispatch_get_main_queue(), ^{
            bool video=false,data=false,local=false,remote=false;
            for(RTCStatistics *row in report.statistics.allValues){
                NSDictionary *v=row.values;
                if([row.type isEqualToString:@"outbound-rtp"]&&[v[@"kind"] isEqual:@"video"]&&
                   [v[@"framesEncoded"] integerValue]>0){
                    NSString *name=(NSString *)report.statistics[v[@"codecId"]].values[@"mimeType"];
                    video=[name.lowercaseString isEqualToString:@"video/h264"] &&
                      [v[@"frameWidth"] integerValue]==W && [v[@"frameHeight"] integerValue]==H;
                    NSString *fmt=(NSString*)report.statistics[v[@"codecId"]].values[@"sdpFmtpLine"];
                    if(fmt.length)printf("视频参数 %s\n",fmt.UTF8String);
                    printf("出站编码 %s，分辨率 %ld × %ld，编码 %ld 帧，发送 %ld 帧\n",
                        name.UTF8String,(long)[v[@"frameWidth"] integerValue],(long)[v[@"frameHeight"] integerValue],
                        (long)[v[@"framesEncoded"] integerValue],(long)[v[@"framesSent"] integerValue]);
                }
                if([row.type isEqualToString:@"data-channel"]&&[v[@"label"] isEqual:@"frame-receipts"]){
                    NSInteger tx=[v[@"messagesSent"] integerValue],rx=[v[@"messagesReceived"] integerValue];
                    data=[v[@"state"] isEqual:@"open"]&&tx==ackCount.load()&&rx==frames.load()&&tx>0;
                    printf("数据通道接收与发送 %ld / %ld 条\n",(long)rx,(long)tx);
                }
                if([row.type isEqualToString:@"candidate-pair"]&&[v[@"nominated"] boolValue]&&
                   [v[@"state"] isEqual:@"succeeded"]){
                    for(NSString *key in @[@"localCandidateId",@"remoteCandidateId"]){
                        NSDictionary *c=report.statistics[v[key]].values;
                        NSString *addr=c[@"address"]?:c[@"ip"];
                        bool ok=([addr isEqual:@"127.0.0.1"]||[addr isEqual:@"::1"])&&[c[@"candidateType"] isEqual:@"host"];
                        if([key isEqual:@"localCandidateId"])local=ok;else remote=ok;
                    }
                }
            }
            printf("已核验本机候选 %d / %d，视频 %d，数据通道 %d\n",local,remote,video,data);
            require(local&&remote&&video&&data,"WebRTC 统计与实际收发不一致");
            ready=true;
        });
    }];
    wait_until(^bool{return ready;},4,"统计超时");
}

static void setBitrate(RTCRtpSender* sender, int bitsPerSecond) {
    RTCRtpParameters* parameters = sender.parameters;
    require(parameters.encodings.count == 1, "单路屏幕编码参数");
    parameters.encodings.firstObject.maxBitrateBps = @(bitsPerSecond);
    parameters.encodings.firstObject.maxFramerate = @30;
    sender.parameters = parameters;
    const auto* configured = sender.parameters.encodings.firstObject;
    require(configured.maxBitrateBps.intValue == bitsPerSecond && configured.maxFramerate.intValue == 30,
            "读取 WebRTC 帧率与码率上限");
    printf("发送轨道上限 %d bit/s，30 fps\n", bitsPerSecond);
}

static void validateLiveOffer(RTCPeerConnection* peer, RTCMediaConstraints* constraints) {
    // The documented offer shape requires an audio m-line. Create a
    // transceiver without attaching a microphone or starting a connection.
    require([peer addTransceiverOfType:RTCRtpMediaTypeAudio] != nil, "预留音频 m-line");
    __block BOOL checked = NO;
    [peer offerForConstraints:constraints completionHandler:^(RTCSessionDescription* offer, NSError* error) {
        done(error);
        NSString* sdp = offer.sdp;
        require([sdp containsString:@"m=audio "] && [sdp containsString:@"m=video "] &&
                [sdp containsString:@"m=application "] && [sdp containsString:@"H264/90000"] &&
                ![sdp containsString:@"a=candidate:"], "本地 GPT-Live 提议形状");
        NSDictionary* body = @{@"session": @{@"model": @"gpt-live-1.2"},
                               @"transport": @{@"type": @"webrtc", @"sdp": sdp}};
        NSData* json = [NSJSONSerialization dataWithJSONObject:body options:0 error:nil];
        require(json.length > 0, "序列化公开会话请求");
        dispatch_async(dispatch_get_main_queue(), ^{ checked = YES; });
    }];
    wait_until(^bool{ return checked; }, 5, "本地提议超时");
    printf("GPT-Live 1.2 本地提议通过，包含音频 m-line、H.264 视频与数据通道，未启动信令或采集。\n");
}

int main() { @autoreleasepool {
    setvbuf(stdout,nullptr,_IOLBF,0);
    RTCInitializeSSL();
    RTCSetMinDebugLogLevel(RTCLoggingSeverityError);
    auto* factory=[[RTCPeerConnectionFactory alloc] initWithEncoderFactory:[LabEncoder new] decoderFactory:[LabDecoder new]];
    auto* options=[RTCPeerConnectionFactoryOptions new];
    options.ignoreWiFiNetworkAdapter=YES;options.ignoreEthernetNetworkAdapter=YES;
    options.ignoreVPNNetworkAdapter=YES;options.ignoreCellularNetworkAdapter=YES;
    options.ignoreLoopbackNetworkAdapter=NO;[factory setOptions:options];
    auto* config=[RTCConfiguration new];
    config.iceServers=@[];config.sdpSemantics=RTCSdpSemanticsUnifiedPlan;
    config.tcpCandidatePolicy=RTCTcpCandidatePolicyDisabled;
    auto* constraints=[[RTCMediaConstraints alloc] initWithMandatoryConstraints:nil optionalConstraints:nil];
    End *src=[End new],*dst=[End new];src.isSource=YES;
    auto *a=[factory peerConnectionWithConfiguration:config constraints:constraints delegate:src];
    auto *b=[factory peerConnectionWithConfiguration:config constraints:constraints delegate:dst];
    require(a && b,"创建端点");
    auto *source=[factory videoSourceForScreenCast:YES];
    auto *capture=[[RTCVideoCapturer alloc] initWithDelegate:source];
    auto *track=[factory videoTrackWithSource:source trackId:@"synthetic-video"];
    auto* sender = [a addTrack:track streamIds:@[@"lab"]];
    require(sender != nil, "视频轨道");
    auto *chan=[RTCDataChannelConfiguration new];chan.isOrdered=YES;
#ifndef LAB_IN_BAND
    // 实验双方预先约定自己的通道参数。没有连接任何外部服务。
    chan.isNegotiated=YES;chan.channelId=8;
    dst.dc=[b dataChannelForLabel:@"frame-receipts" configuration:chan];dst.dc.delegate=dst;
    require(dst.dc!=nil,"接收方数据通道");
#endif
    src.dc=[a dataChannelForLabel:@"frame-receipts" configuration:chan];src.dc.delegate=src;
    require(src.dc!=nil,"发送方数据通道");
    const char* offerOnly = std::getenv("LAB_GPT_LIVE_OFFER");
    if (offerOnly && std::strcmp(offerOnly, "1") == 0) {
        validateLiveOffer(a, constraints);
        [a close];
        [b close];
        return 0;
    }
    // 进程内交换初始 SDP。只添加本机回环的 host 候选。
    __block BOOL negotiated=NO;
    __weak RTCPeerConnection *offerer=a;
    __weak RTCPeerConnection *answerer=b;
    int64_t setup=nowNs();
    [a offerForConstraints:constraints completionHandler:^(RTCSessionDescription *offer,NSError *e){
        done(e);
        require([offer.sdp containsString:@"H264/90000"] && ![offer.sdp containsString:@"m=audio"] &&
                [offer.sdp containsString:@"m=application"] && ![offer.sdp containsString:@"a=candidate:"],"初始提议");
        [offerer setLocalDescription:offer completionHandler:^(NSError *e){
            done(e);
            [answerer setRemoteDescription:offer completionHandler:^(NSError *e){
                done(e);
                [answerer answerForConstraints:constraints completionHandler:^(RTCSessionDescription *answer,NSError *e){
                    done(e);
                    require([answer.sdp containsString:@"H264/90000"] && ![answer.sdp containsString:@"a=candidate:"],"视频协商");
                    for(NSString *line in [answer.sdp componentsSeparatedByString:@"\n"]){
                        if([line hasPrefix:@"a=fmtp:"] && [line containsString:@"profile-level-id="])
                            printf("双方约定 %s\n",[[line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet] UTF8String]);
                    }
                    [answerer setLocalDescription:answer completionHandler:^(NSError *e){
                        done(e);
                        [offerer setRemoteDescription:answer completionHandler:^(NSError *e){
                            done(e);dispatch_async(dispatch_get_main_queue(),^{negotiated=YES;});
                        }];
                    }];
                }];
            }];
        }];
    }];
    wait_until(^bool{return negotiated && src.gathered && dst.gathered;},8,"协商超时");
    printf("回环候选 %lu / %lu\n",(unsigned long)src.candidates.count,(unsigned long)dst.candidates.count);
    require(src.candidates.count>0&&dst.candidates.count>0,"无回环候选");
    for(RTCIceCandidate *c in src.candidates)[b addIceCandidate:c completionHandler:^(NSError *e){done(e);}];
    for(RTCIceCandidate *c in dst.candidates)[a addIceCandidate:c completionHandler:^(NSError *e){done(e);}];
    wait_until(^bool{return dst.track!=nil&&dst.dc!=nil&&dst.dc.readyState==RTCDataChannelStateOpen&&src.dc.readyState==RTCDataChannelStateOpen;},8,"视频或数据通道未连接");
    require(src.dc.isOrdered&&dst.dc.isOrdered,"有序数据通道");
#ifndef LAB_IN_BAND
    require(dst.dc.isNegotiated&&src.dc.isNegotiated&&dst.dc.channelId==src.dc.channelId,"双方约定的通道");
#endif
    printf("本机连接就绪 %.3f ms\n",(nowNs()-setup)/1e6);
    setBitrate(sender, 2'719'000);
    int64_t start=nowNs();
    for(int i=1;i<=N;i++) { @autoreleasepool {
        if (i == N / 2 + 1) setBitrate(sender, 900'000);
        const int64_t due=start+(i-1)*1'000'000'000LL/30;
        while(nowNs()<due)run_for(std::min(0.001,(due-nowNs())/1e9));
        [source capturer:capture didCaptureVideoFrame:nextFrame(i)];
    }}
    run_for(0.6);
    verifyReport(a);
    const int latest = highest.load();
    require(latest > N - 5, "控制需要已回执的新帧");
    controlReceipts = [NSMutableDictionary dictionary];
    auto move = [&](int token, int commandId, int epoch, int frame, NSString* target, BOOL scheduled) {
        emitControl(dst.dc, @{@"kind": @"control.move", @"token": @(token), @"id": @(commandId),
                              @"session_epoch": @(epoch), @"frame_seq": @(frame), @"target": target,
                              @"x": @(10 + token), @"scheduled": @(scheduled)});
    };
    const int64_t controlStart = nowNs();
    move(1, 1, 1, latest, @"synthetic-canvas", NO);
    wait_until(^bool{ return controlReceipts[@1] != nil; }, 1, "首段模拟位移超时");
    const auto motionDone = nowNs();
    move(2, 1, 1, latest, @"synthetic-canvas", NO);
    move(3, 2, 1, 4, @"synthetic-canvas", NO);
    move(4, 2, 0, latest, @"synthetic-canvas", NO);
    move(5, 2, 1, latest, @"another-canvas", NO);
    move(6, 2, 1, N + 1, @"synthetic-canvas", NO);
    move(7, 2, 1, latest, @"synthetic-canvas", YES);
    emitControl(dst.dc, @{@"kind": @"control.stop", @"token": @8, @"session_epoch": @1});
    move(9, 3, 1, latest, @"synthetic-canvas", NO);
    wait_until(^bool{ return controlReceipts.count == 9; }, 2, "控制回执超时");
    NSArray<NSString*>* statuses = @[@"applied", @"duplicate", @"frame", @"epoch", @"target",
                                     @"frame", @"cancelled", @"stopped", @"epoch"];
    for (NSUInteger i = 0; i < statuses.count; ++i) {
        require([controlReceipts[@(i + 1)] isEqual:statuses[i]], "控制回执与预期不同");
    }
    require(control.applied == 1 && control.pathPoints == 3 && control.x == 11 && !control.enabled,
            "有重复、过期、越界或停止后执行的模拟动作");
    printf("同一通道 9 条控制回执通过，唯一模拟位移 %d 次，%d 个轨迹点。完成首段 %.3f ms，含排队取消 %.3f ms\n",
           control.applied, control.pathPoints, (motionDone - controlStart) / 1e6, (nowNs() - controlStart) / 1e6);
    running=false;
    [dst.track removeRenderer:dst];
    src.dc.delegate=nil;dst.dc.delegate=nil;
    [src.dc close];
    wait_until(^bool{return src.dc.readyState==RTCDataChannelStateClosed&&dst.dc.readyState==RTCDataChannelStateClosed;},3,"关闭数据通道");
    run_for(0.05);
    [a close];[b close];run_for(0.06);
    printf("发送 %d 帧，唯一解码 %d，遮挡检查 %d，回执 %d，重复 %d，错误 %d\n",N,frames.load(),maskOk.load(),ackCount.load(),repeated.load(),errCount.load());
    std::vector<double> video, rtt, total;
    FILE *csv=fopen("frames.csv","wx");require(csv!=nullptr,"请在空目录运行测量");
    fprintf(csv,"frame,warmup,render_ms,ack_ms,pipeline_ms\n");
    for(int i=1;i<=N;i++){
        if(!decoded[i]||!command[i]||!reply[i])continue;
        double a1=(decoded[i]-sent[i])/1e6,b1=(reply[i]-command[i])/1e6,t1=(reply[i]-sent[i])/1e6;
        fprintf(csv,"%d,%d,%.6f,%.6f,%.6f\n",i,int(i<=skip),a1,b1,t1);
        if(i>skip){video.push_back(a1);rtt.push_back(b1);total.push_back(t1);}
    }
    fclose(csv);
    summarize("帧进入编码至解码回调",video);
    summarize("数据通道消息往返",rtt);
    summarize("帧进入编码至收到回执",total);
    require(frames>=N*9/10&&maskOk==frames&&frames==ackCount&&!errCount,"需检查丢帧、遮挡或回执错误");
    return 0;
}}
