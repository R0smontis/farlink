#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, CrossDeskSignalState) {
  CrossDeskSignalStateConnecting = 0,
  CrossDeskSignalStateConnected,
  CrossDeskSignalStateFailed,
  CrossDeskSignalStateClosed,
  CrossDeskSignalStateReconnecting,
  CrossDeskSignalStateServerClosed,
  CrossDeskSignalStateTLSCertificateError,
  CrossDeskSignalStateCredentialUnavailable,
};

typedef NS_ENUM(NSInteger, CrossDeskConnectionState) {
  CrossDeskConnectionStateConnecting = 0,
  CrossDeskConnectionStateConnected,
  CrossDeskConnectionStateGathering,
  CrossDeskConnectionStateDisconnected,
  CrossDeskConnectionStateFailed,
  CrossDeskConnectionStateClosed,
  CrossDeskConnectionStateIncorrectPassword,
  CrossDeskConnectionStateNoSuchID,
  CrossDeskConnectionStateRemoteUnavailable,
};

typedef NS_ENUM(NSInteger, CrossDeskPointerAction) {
  CrossDeskPointerActionMove = 0,
  CrossDeskPointerActionLeftDown,
  CrossDeskPointerActionLeftUp,
  CrossDeskPointerActionRightDown,
  CrossDeskPointerActionRightUp,
  CrossDeskPointerActionMiddleDown,
  CrossDeskPointerActionMiddleUp,
  CrossDeskPointerActionBackDown = 10,
  CrossDeskPointerActionBackUp,
  CrossDeskPointerActionForwardDown,
  CrossDeskPointerActionForwardUp,
};

typedef NS_ENUM(NSInteger, CrossDeskVideoAdaptationPolicy) {
  CrossDeskVideoAdaptationPolicyFrameRatePriority = 0,
  CrossDeskVideoAdaptationPolicyQualityPriority,
  CrossDeskVideoAdaptationPolicyBalanced,
};

@class CrossDeskRTCBridge;

typedef NS_ENUM(NSInteger, CrossDeskTraversalMode) {
  CrossDeskTraversalModeUnknown = 0,
  CrossDeskTraversalModeDirect,
  CrossDeskTraversalModeRelay,
  CrossDeskTraversalModeLan,
};

typedef struct {
  uint32_t inboundBitrate;
  uint32_t outboundBitrate;
  float lossRate;
} CrossDeskTrafficStats;

/// Value snapshot: no MiniRTC callback-owned memory crosses the main queue.
typedef struct {
  CrossDeskTrafficStats video;
  CrossDeskTrafficStats audio;
  CrossDeskTrafficStats data;
  CrossDeskTrafficStats total;
  double rttMilliseconds;
  BOOL srtpActive;
  CrossDeskTraversalMode traversalMode;
  BOOL audioDataSrtpActive;
} CrossDeskNetworkStats;

@protocol CrossDeskRTCBridgeDelegate <NSObject>
@optional
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveVideoSubscription:(uint32_t)requestID accepted:(BOOL)accepted;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didChangeSignalState:(CrossDeskSignalState)state;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didChangeIdentityStorageError:(BOOL)hasError;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didChangeConnectionState:(CrossDeskConnectionState)state
                    remoteID:(NSString *)remoteID
                 trustReason:(NSString *)trustReason;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didProvisionIdentity:(NSString *)identity;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceivePixelBuffer:(CVPixelBufferRef)pixelBuffer
                    width:(NSInteger)width
                   height:(NSInteger)height
            captureUptime:(NSTimeInterval)captureUptime;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveHostName:(NSString *)hostName
            appVersion:(NSString *)appVersion
         captureMethod:(NSString *)captureMethod
              platform:(NSString *)platform
          displayNames:(NSArray<NSString *> *)displayNames
          displaySizes:(NSArray<NSValue *> *)displaySizes
 supportsVideoSettings:(BOOL)supportsVideoSettings
     supportsTextInput:(BOOL)supportsTextInput;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveVideoSettingsQuality:(NSInteger)quality
                        frameRate:(NSInteger)frameRate
                       preference:(NSInteger)preference
                        requestID:(uint32_t)requestID
                         accepted:(BOOL)accepted;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceivePresence:(NSDictionary<NSString *, NSNumber *> *)presence
               snapshot:(BOOL)snapshot;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveControlActivity:(NSDictionary<NSString *, id> *)activity;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveDisplayInvite:(NSDictionary<NSString *, id> *)invite;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveVirtualDisplayStatus:(NSDictionary<NSString *, id> *)status;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didFailVirtualDisplayRequest:(uint32_t)requestID;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveDisplayResolutions:(NSData *)message;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didFailDisplayResolutionRequest:(uint32_t)requestID;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveCursorPacket:(NSData *)packet;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveCursorVisible:(BOOL)visible
                      shape:(NSInteger)shape
             positionUpdate:(BOOL)positionUpdate
              positionValid:(BOOL)positionValid
                          x:(float)x
                          y:(float)y
              visualOffsetX:(float)visualOffsetX
              visualOffsetY:(float)visualOffsetY
               displayIndex:(NSInteger)displayIndex
                   sequence:(uint32_t)sequence;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveAudioPCM:(NSData *)pcmData;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveClipboardText:(NSString *)text;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveServiceAvailable:(BOOL)available
              interactiveStage:(NSString *)stage;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didSendSecureAttention:(BOOL)success;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceivePrivacyStatus:(NSData *)data;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveWallpaperPreview:(NSDictionary<NSString *, id> *)preview;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveHostLifecycle:(NSDictionary<NSString *, id> *)notice;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didSendPrivacyRequest:(uint32_t)requestID success:(BOOL)success;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didUpdateFileTransfer:(NSString *)fileName
                 progress:(double)progress
                  sending:(BOOL)sending;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveFileAtURL:(NSURL *)fileURL;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didUpdateNetworkStats:(CrossDeskNetworkStats)stats
             localDecoder:(NSString *)decoder
            localEndpoint:(NSString *)localEndpoint
           remoteEndpoint:(NSString *)remoteEndpoint
    NS_SWIFT_NAME(rtcBridge(_:didUpdateNetworkStats:localDecoder:localEndpoint:remoteEndpoint:));
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didUpdateRemoteVideoEncoder:(NSString *)encoder;
@end

/// Objective-C++ boundary around the native MiniRTC C API.
///
/// All MiniRTC ownership and calls are serialized internally. Delegate methods
/// are delivered on the main queue so SwiftUI never touches callback threads.
@interface CrossDeskRTCBridge : NSObject
+ (NSString *)appVersion;
+ (nullable NSString *)directEndpoint:(NSString *)input NS_SWIFT_NAME(directEndpoint(_:));
+ (nullable NSDictionary<NSString *, NSString *> *)deviceTrustInfoForDeviceID:(NSString *)deviceID;
+ (NSDictionary<NSString *, id> *)signAccountBindForUsername:(NSString *)username
                                                 deviceID:(NSString *)deviceID
                                                timestamp:(int64_t)timestamp;

@property(nonatomic, weak, nullable) id<CrossDeskRTCBridgeDelegate> delegate;

- (void)configureWithSignalHost:(NSString *)host
                     signalPort:(NSInteger)signalPort;
- (void)configureWithSignalHost:(NSString *)host
                     signalPort:(NSInteger)signalPort
                   customCAPath:(nullable NSString *)caPath;
+ (NSString *)inspectServerCertificateForHost:(NSString *)host
                                       port:(NSInteger)port
                               customCAPath:(nullable NSString *)caPath;
- (void)setVideoAdaptationPolicy:(CrossDeskVideoAdaptationPolicy)policy;
- (void)sendVideoSettingsWithQuality:(NSInteger)quality
                          frameRate:(NSInteger)frameRate
                         preference:(NSInteger)preference
                          requestID:(uint32_t)requestID
    NS_SWIFT_NAME(sendVideoSettings(quality:frameRate:preference:requestID:));
- (void)sendDisplayResolution:(NSInteger)displayID
                  displayKey:(NSString *)displayKey
                       width:(NSInteger)width
                      height:(NSInteger)height
                   requestID:(uint32_t)requestID
    NS_SWIFT_NAME(sendDisplayResolution(displayID:displayKey:width:height:requestID:));
- (void)requestPresenceForRemoteIDs:(NSArray<NSString *> *)remoteIDs
                         subscribe:(BOOL)subscribe
    NS_SWIFT_NAME(requestPresence(remoteIDs:subscribe:));
- (void)disconnectDeviceControls:(NSDictionary<NSString *, id> *)request
                      completion:(void (^)(BOOL sent))completion;
- (void)invalidatePresence;
- (void)connectToRemoteID:(NSString *)remoteID password:(NSString *)password
      displayResolutions:(NSData *)displayResolutions;
// Uses the current logged-in identity only. Never queues a LAN or password join.
- (void)connectToTrustedRemoteID:(NSString *)remoteID;
- (void)disconnect;
// Close both session and signaling peers, including automatic reconnection.
- (void)stopNetworking;
- (void)requestKeyFrame;
// Defaults to NO for the existing native UI. Releases are sent before teardown.
- (void)setWatchOnly:(BOOL)enabled;
- (void)setControllerIPFamily:(NSInteger)family mode:(NSString *)mode;
- (void)sendVideoSubscription:(NSInteger)preset
                    frameRate:(NSInteger)fps
                      bitrate:(NSInteger)bitrate
                  customWidth:(NSInteger)width
                 customHeight:(NSInteger)height
                   sourceSize:(CGSize)source
                     highRate:(BOOL)highRate
                        audio:(BOOL)audio
                    requestID:(uint32_t)requestID;
- (void)releaseInput;
- (void)sendControllerReport:(NSData *)packet;

- (void)sendPointerAtX:(float)x
                     y:(float)y
                action:(CrossDeskPointerAction)action
    NS_SWIFT_NAME(sendPointer(x:y:action:));
- (void)sendScrollX:(float)x y:(float)y deltaX:(NSInteger)deltaX
              deltaY:(NSInteger)deltaY;
- (void)sendWindowsKeyCode:(NSUInteger)keyCode isDown:(BOOL)isDown;
- (void)sendKeyChord:(NSUInteger)keyCode modifiers:(NSArray<NSNumber *> *)modifiers;
- (void)sendText:(NSString *)text;
- (void)sendCommittedText:(NSString *)text;
- (void)switchToDisplay:(NSInteger)displayIndex;
- (void)sendVirtualDisplayCreate:(BOOL)create
                      displayKey:(NSString *)displayKey
                            mode:(nullable NSArray<NSNumber *> *)mode
                       requestID:(uint32_t)requestID;
- (void)setAudioEnabled:(BOOL)enabled;
- (void)sendClipboardText:(NSString *)text;
- (void)sendFileAtURL:(NSURL *)fileURL;
- (void)sendSecureAttentionSequence;
- (void)sendPrivacyCommand:(BOOL)enable
                      lock:(BOOL)lock
           blockLocalInput:(BOOL)blockLocalInput
                 requestID:(uint32_t)requestID;

@end

NS_ASSUME_NONNULL_END
