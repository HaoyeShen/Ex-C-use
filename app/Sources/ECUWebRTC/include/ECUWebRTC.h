#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef void (^ECURTCDescription)(NSString * _Nullable sdp, NSError * _Nullable error);
typedef void (^ECURTCResult)(NSError * _Nullable error);

/// One peer, one sharing generation. Any failure closes the peer.
@interface ECURTCPeer : NSObject
@property (atomic, copy, nullable) void (^onMessage)(NSData *data);
@property (atomic, copy, nullable) void (^onReady)(void);
@property (atomic, copy, nullable) void (^onEnded)(void);
@property (atomic, copy, nullable) void (^onFrame)(CVPixelBufferRef image, int64_t timestamp);
@property (atomic, copy, nullable) void (^onFrameSequence)(uint32_t sequence, int64_t timestamp);
@property (atomic, readonly, getter=isReady) BOOL ready;
@property (atomic, readonly) uint64_t bufferedAmount;

- (nullable instancetype)initWithLoopbackOnly:(BOOL)loopbackOnly
                                   publisher:(BOOL)publisher
                                       audio:(BOOL)audio
                                       label:(NSString *)label;
/// Bind one exact local receiver canvas before answering. Legacy peers use 1024×664.
- (BOOL)expectVideoWidth:(NSInteger)width height:(NSInteger)height
    NS_SWIFT_NAME(expectVideo(width:height:));
- (void)makeOffer:(ECURTCDescription)completion;
- (void)makeAnswer:(NSString *)offer completion:(ECURTCDescription)completion;
- (void)applyAnswer:(NSString *)answer completion:(ECURTCResult)completion;
- (BOOL)publish:(CVPixelBufferRef)image atNanoseconds:(int64_t)timestamp;
- (BOOL)sendMessage:(NSData *)data;
- (void)setBitrateLimit:(int)bitsPerSecond;
/// Whitelisted measurements; no candidates, SDP, frames, or peer identifiers.
- (void)videoStatistics:(void (^)(NSDictionary<NSString *, NSObject *> *values))completion;
/// Immediately reject new frame and control submissions before async teardown.
- (void)revoke;
- (void)close;
@end

NS_ASSUME_NONNULL_END
