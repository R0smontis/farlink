#import "FarlinkMobilePlugin.h"
#import "FarlinkReleaseCheck.h"
#import "CrossDeskRTCBridge.h"
#import <AVFoundation/AVFoundation.h>
#import <CommonCrypto/CommonDigest.h>
#import <CoreImage/CoreImage.h>
#import <ImageIO/ImageIO.h>
#import <Security/Security.h>
#import <UIKit/UIKit.h>
#import <GameController/GameController.h>
#include <gamepad_wire.h>
#include <algorithm>
#include <cmath>

@interface FarlinkVideoTexture : NSObject <FlutterTexture>
- (void)update:(CVPixelBufferRef)buffer;
@end
@implementation FarlinkVideoTexture {
  NSLock *_lock;
  CVPixelBufferRef _buffer;
}
- (instancetype)init { if ((self = [super init])) _lock = [NSLock new]; return self; }
- (void)update:(CVPixelBufferRef)buffer {
  if (buffer) CVPixelBufferRetain(buffer);
  [_lock lock];
  CVPixelBufferRef old = _buffer;
  _buffer = buffer;
  [_lock unlock];
  if (old) CVPixelBufferRelease(old);
}
- (CVPixelBufferRef)copyPixelBuffer {
  [_lock lock];
  CVPixelBufferRef buffer = _buffer;
  if (buffer) CVPixelBufferRetain(buffer);
  [_lock unlock];
  return buffer;
}
- (void)dealloc { if (_buffer) CVPixelBufferRelease(_buffer); }
@end

static NSMutableDictionary *PasswordQuery(NSString *account) {
  return [@{(__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
            (__bridge id)kSecAttrService: @"cn.farlink.mobile.saved-password",
            (__bridge id)kSecAttrAccount: account,
            (__bridge id)kSecAttrSynchronizable: @NO} mutableCopy];
}
static OSStatus ReadPassword(NSString *account, NSString **password) {
  NSMutableDictionary *query = PasswordQuery(account);
  query[(__bridge id)kSecReturnData] = @YES;
  query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
  CFTypeRef result = nullptr;
  OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
  id value = CFBridgingRelease(result);
  if (status == errSecSuccess) {
    *password = [value isKindOfClass:NSData.class] ? [[NSString alloc] initWithData:value encoding:NSUTF8StringEncoding] : nil;
    if (!*password) return errSecDecode;
  }
  return status;
}
static OSStatus StorePassword(NSString *account, NSString *password) {
  NSMutableDictionary *query = PasswordQuery(account);
  NSDictionary *values = @{(__bridge id)kSecValueData: [password dataUsingEncoding:NSUTF8StringEncoding],
      (__bridge id)kSecAttrAccessible: (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly};
  OSStatus status = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)values);
  if (status == errSecItemNotFound) {
    [query addEntriesFromDictionary:values];
    status = SecItemAdd((__bridge CFDictionaryRef)query, nullptr);
  }
  return status;
}
static NSMutableDictionary *AccountSessionQuery(void) {
  return [@{(__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
            (__bridge id)kSecAttrService: @"cn.farlink.app.account",
            (__bridge id)kSecAttrAccount: @"mobile_account_session",
            (__bridge id)kSecAttrSynchronizable: @NO} mutableCopy];
}
static NSString *ReadAccountSession(void) {
  NSMutableDictionary *query = AccountSessionQuery();
  query[(__bridge id)kSecReturnData] = @YES;
  query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
  CFTypeRef result = nullptr;
  OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
  id value = CFBridgingRelease(result);
  if (status != errSecSuccess || ![value isKindOfClass:NSData.class]) return nil;
  NSString *json = [[NSString alloc] initWithData:value encoding:NSUTF8StringEncoding];
  return json.length ? json : nil;
}
static BOOL SaveAccountSession(NSString *json) {
  NSData *data = [json dataUsingEncoding:NSUTF8StringEncoding];
  if (!data) return NO;
  NSMutableDictionary *query = AccountSessionQuery();
  if (!json.length) {
    OSStatus status = SecItemDelete((__bridge CFDictionaryRef)query);
    return status == errSecSuccess || status == errSecItemNotFound;
  }
  NSDictionary *values = @{(__bridge id)kSecValueData: data,
      (__bridge id)kSecAttrAccessible: (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly};
  OSStatus status = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)values);
  if (status == errSecItemNotFound) {
    [query addEntriesFromDictionary:values];
    status = SecItemAdd((__bridge CFDictionaryRef)query, nullptr);
  }
  return status == errSecSuccess;
}
static BOOL ClearAccountSession(void) {
  OSStatus status = SecItemDelete((__bridge CFDictionaryRef)AccountSessionQuery());
  return status == errSecSuccess || status == errSecItemNotFound;
}
static FlutterError *Failure(NSString *code, NSString *message) {
  return [FlutterError errorWithCode:code message:message details:nil];
}
static NSNumber *Number(NSDictionary *args, NSString *key) {
  id value = args[key];
  return [value isKindOfClass:NSNumber.class] ? value : nil;
}
static NSString *Text(NSDictionary *args, NSString *key) {
  id value = args[key];
  return [value isKindOfClass:NSString.class] ? value : @"";
}

static NSString *const SkipCloseSessionConfirmKey = @"skip_close_session_confirm";
static NSString *const SavePreviewsKey = @"save_remote_previews";
static NSString *const PreviewSourceKey = @"remote_preview_source";
static NSString *const PreviewDevicesKey = @"remote_preview_devices";

static NSData *WallpaperJPEG(NSDictionary *message) {
  NSString *base64 = Text(message, @"data_b64");
  NSInteger width = Number(message, @"width").integerValue;
  NSInteger height = Number(message, @"height").integerValue;
  if (![Text(message, @"mime") isEqualToString:@"image/jpeg"] || !base64.length ||
      base64.length > 4 * ((80 * 1024 + 2) / 3) || width < 1 || width > 640 || height < 1 || height > 360) return nil;
  NSData *jpeg = [[NSData alloc] initWithBase64EncodedString:base64 options:0];
  if (jpeg.length < 4 || jpeg.length > 80 * 1024) return nil;
  const uint8_t *bytes = static_cast<const uint8_t *>(jpeg.bytes);
  if (bytes[0] != 0xff || bytes[1] != 0xd8 || bytes[jpeg.length - 2] != 0xff || bytes[jpeg.length - 1] != 0xd9) return nil;
  CGImageSourceRef image = CGImageSourceCreateWithData((__bridge CFDataRef)jpeg, nullptr);
  if (!image) return nil;
  NSDictionary *metadata = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(image, 0, nullptr));
  BOOL valid = [metadata[(__bridge NSString *)kCGImagePropertyPixelWidth] integerValue] == width &&
      [metadata[(__bridge NSString *)kCGImagePropertyPixelHeight] integerValue] == height;
  if (valid) {
    NSDictionary *options = @{(__bridge NSString *)kCGImageSourceShouldCacheImmediately: @YES};
    CGImageRef decoded = CGImageSourceCreateImageAtIndex(image, 0, (__bridge CFDictionaryRef)options);
    valid = decoded && CGImageSourceGetStatusAtIndex(image, 0) == kCGImageStatusComplete;
    if (decoded) CGImageRelease(decoded);
  }
  CFRelease(image);
  return valid ? jpeg : nil;
}

static NSData *VideoJPEG(CVPixelBufferRef buffer, bool updateStill = false) {
  CIImage *image = [CIImage imageWithCVPixelBuffer:buffer];
  if (!image || CGRectIsEmpty(image.extent)) return nil;
  CGFloat scale = MIN(1.0, MIN((updateStill ? 1280.0 : 640.0) / image.extent.size.width,
                              (updateStill ? 1280.0 : 360.0) / image.extent.size.height));
  image = [image imageByApplyingTransform:CGAffineTransformMakeScale(scale, scale)];
  static CIContext *context;
  static dispatch_once_t once;
  dispatch_once(&once, ^{ context = [CIContext contextWithOptions:nil]; });
  CGColorSpaceRef color = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  NSData *jpeg = [context JPEGRepresentationOfImage:image colorSpace:color
      options:@{(__bridge NSString *)kCGImageDestinationLossyCompressionQuality: @0.78}];
  CGColorSpaceRelease(color);
  return jpeg;
}

static NSString *CodecLabel(NSString *name) {
  NSString *value = name.lowercaseString;
  if ([value containsString:@"h.265"] || [value containsString:@"h265"] || [value containsString:@"hevc"]) return @"H.265";
  if ([value containsString:@"h.264"] || [value containsString:@"h264"] || [value containsString:@"avc"]) return @"H.264";
  if ([value containsString:@"av1"]) return @"AV1";
  if ([value containsString:@"vp9"]) return @"VP9";
  if ([value containsString:@"vp8"]) return @"VP8";
  return @"";
}
static BOOL HardwareCodec(NSString *name) {
  NSString *value = name.lowercaseString;
  if ([value containsString:@"software"] || [value containsString:@", sw"] ||
      [value containsString:@"x265"] || [value containsString:@"x264"] ||
      [value containsString:@"ffmpeg ("] || [value containsString:@"openh264"] ||
      [value containsString:@"libvpx"]) return NO;
  return [value containsString:@"ffmpeg hardware"] || [value containsString:@"dxva2"] ||
      [value containsString:@"cuda"] || [value containsString:@"videotoolbox"] || [value containsString:@"nvenc"] ||
      [value containsString:@"nvdec"] || [value containsString:@"mediacodec"] ||
      [value containsString:@"d3d11va"] || [value containsString:@"vaapi"] ||
      [value containsString:@"va-api"] || [value containsString:@"qsv"] ||
      [value containsString:@"amf"] || [value containsString:@"ohcodec"] ||
      ([value containsString:@"media foundation"] && [value containsString:@", hw"]);
}
static NSString *EndpointIp(NSString *endpoint) {
  if ([endpoint hasPrefix:@"["]) {
    NSRange end = [endpoint rangeOfString:@"]"];
    if (end.location != NSNotFound) return [endpoint substringWithRange:NSMakeRange(1, end.location - 1)];
  }
  NSRange colon = [endpoint rangeOfString:@":"];
  if (colon.location != NSNotFound &&
      [endpoint rangeOfString:@":" options:0 range:NSMakeRange(colon.location + 1, endpoint.length - colon.location - 1)].location == NSNotFound &&
      [[endpoint substringToIndex:colon.location] containsString:@"."])
    return [endpoint substringToIndex:colon.location];
  return endpoint;
}

static NSString *NormalizedHost(NSString *host) {
  NSString *value = [host stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet].lowercaseString;
  if ([value hasPrefix:@"["] && [value hasSuffix:@"]"]) value = [value substringWithRange:NSMakeRange(1, value.length - 2)];
  return value;
}
static BOOL ValidCertificateEndpoint(NSString *host, NSInteger port) {
  return host.length && port >= 1 && port <= 65535 && [host lengthOfBytesUsingEncoding:NSUTF8StringEncoding] <= 255 &&
      ![host containsString:@"\0"] && ![host containsString:@"@"] &&
      [host rangeOfCharacterFromSet:NSCharacterSet.whitespaceAndNewlineCharacterSet].location == NSNotFound;
}
static NSString *TrustedCertPath(NSString *host, NSInteger port) {
  NSString *support = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
  NSString *name = [NormalizedHost(host) stringByAddingPercentEncodingWithAllowedCharacters:
      [NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyz0123456789.-_"]];
  return [[support stringByAppendingPathComponent:@"Farlink/trusted-server-certs"]
      stringByAppendingPathComponent:[NSString stringWithFormat:@"%@_%ld.pem", name, (long)port]];
}
static NSData *CertificateDER(NSString *pem) {
  NSRange begin = [pem rangeOfString:@"-----BEGIN CERTIFICATE-----"];
  if (begin.location == NSNotFound) return nil;
  NSUInteger offset = NSMaxRange(begin);
  NSRange end = [pem rangeOfString:@"-----END CERTIFICATE-----" options:0 range:NSMakeRange(offset, pem.length - offset)];
  if (end.location == NSNotFound) return nil;
  NSData *der = [[NSData alloc] initWithBase64EncodedString:[pem substringWithRange:NSMakeRange(offset, end.location - offset)]
      options:NSDataBase64DecodingIgnoreUnknownCharacters];
  if (!der) return nil;
  SecCertificateRef certificate = SecCertificateCreateWithData(nullptr, (__bridge CFDataRef)der);
  if (!certificate) return nil;
  NSData *canonical = CFBridgingRelease(SecCertificateCopyData(certificate));
  CFRelease(certificate);
  return canonical;
}
static NSString *CertificateFingerprint(NSData *der) {
  if (!der) return nil;
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256(der.bytes, (CC_LONG)der.length, digest);
  NSMutableString *fingerprint = [NSMutableString stringWithCapacity:CC_SHA256_DIGEST_LENGTH * 3 - 1];
  for (NSUInteger i = 0; i < CC_SHA256_DIGEST_LENGTH; ++i)
    [fingerprint appendFormat:i ? @":%02X" : @"%02X", digest[i]];
  return fingerprint;
}
static NSString *TrustedFingerprint(NSString *path) {
  if (!path.length) return @"";
  NSString *pem = [NSString stringWithContentsOfFile:path encoding:NSASCIIStringEncoding error:nil];
  return pem ? CertificateFingerprint(CertificateDER(pem)) : nil;
}
static NSString *SaveTrustedCertificate(NSString *host, NSInteger port, NSString *expected, NSString *pem, NSError **error) {
  NSData *der = CertificateDER(pem);
  NSString *actual = CertificateFingerprint(der);
  NSString *normalized = [[expected stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]
      stringByReplacingOccurrencesOfString:@":" withString:@""].uppercaseString;
  if (!actual || normalized.length != CC_SHA256_DIGEST_LENGTH * 2 ||
      ![normalized isEqualToString:[actual stringByReplacingOccurrencesOfString:@":" withString:@""]]) {
    *error = [NSError errorWithDomain:@"FarlinkCertificate" code:1
        userInfo:@{NSLocalizedDescriptionKey: @"Certificate fingerprint does not match"}];
    return nil;
  }
  NSString *path = TrustedCertPath(host, port);
  if (![NSFileManager.defaultManager createDirectoryAtPath:path.stringByDeletingLastPathComponent
      withIntermediateDirectories:YES attributes:nil error:error]) return nil;
  NSString *canonical = [NSString stringWithFormat:@"-----BEGIN CERTIFICATE-----\n%@\n-----END CERTIFICATE-----\n",
      [der base64EncodedStringWithOptions:0]];
  if (![[canonical dataUsingEncoding:NSASCIIStringEncoding] writeToFile:path
      options:NSDataWritingAtomic | NSDataWritingFileProtectionCompleteUntilFirstUserAuthentication error:error]) return nil;
  [[NSURL fileURLWithPath:path] setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
  return actual;
}

static BOOL IsInteractiveForeground(void) {
  UIApplication *app = UIApplication.sharedApplication;
  if (app.applicationState != UIApplicationStateActive || !app.protectedDataAvailable) return NO;
  for (UIScene *scene in app.connectedScenes) {
    if (scene.activationState != UISceneActivationStateForegroundActive ||
        ![scene isKindOfClass:UIWindowScene.class]) continue;
    UIWindow *window = ((UIWindowScene *)scene).keyWindow;
    if (window && !window.hidden && window.userInteractionEnabled &&
        window.rootViewController.viewIfLoaded.userInteractionEnabled &&
        !window.rootViewController.presentedViewController) return YES;
  }
  return NO;
}

static BOOL IsBoolean(id value) {
  return [value isKindOfClass:NSNumber.class] && CFGetTypeID((__bridge CFTypeRef)value) == CFBooleanGetTypeID();
}

static BOOL IsInteger(id value) {
  return [value isKindOfClass:NSNumber.class] && !IsBoolean(value) &&
      !CFNumberIsFloatType((__bridge CFNumberRef)value);
}

static BOOL IsTrustedDisplayTarget(NSString *host, NSString *mode, NSString *remote, NSString *local) {
  // Match the nine ASCII digits required by the signed invitation.
  NSCharacterSet *digits = [NSCharacterSet characterSetWithCharactersInString:@"0123456789"];
  return !host.length && ![mode isEqualToString:@"direct"] && local.length &&
      ![remote isEqualToString:local] && remote.length == 9 &&
      [remote rangeOfCharacterFromSet:digits.invertedSet].location == NSNotFound;
}

// One instance per attempt. The bridge supplies wire-validated host and
// resolution envelopes. Slot numbers are MiniRTC stream IDs, never row indices.
@interface FarlinkSessionDisplays : NSObject
@property(nonatomic) NSInteger selected;
@property(nonatomic, readonly) NSString *releaseKey;
- (void)updateHost:(NSDictionary *)info;
- (void)updateResolutions:(NSArray *)resolutions;
- (NSDictionary *)sourceAt:(NSInteger)slot;
- (NSInteger)firstSlot;
- (BOOL)selectedIsVirtual;
- (NSDictionary *)snapshot;
- (BOOL)begin:(NSDictionary *)args requestID:(uint32_t)requestID;
- (NSDictionary *)acceptStatus:(NSDictionary *)status;
- (NSDictionary *)fail:(uint32_t)requestID error:(NSString *)error;
@end

@implementation FarlinkSessionDisplays {
  NSArray<NSDictionary *> *_slots;
  NSUInteger _slotCount;
  NSArray<NSDictionary *> *_sources;
  BOOL _supported;
  BOOL _nativeMode;
  NSUInteger _limit;
  NSArray *_modes;
  NSMutableArray<NSString *> *_owned;
  uint32_t _pending;
  NSString *_error;
}
- (instancetype)init {
  if ((self = [super init])) {
    _owned = [NSMutableArray array];
    _sources = _modes = @[];
    _limit = 4;
    _error = @"";
  }
  return self;
}
- (void)updateHost:(NSDictionary *)info {
  _slots = info[@"displays"];
  _supported = [info[@"supports_session_virtual_display"] boolValue];
  _nativeMode = _supported && [info[@"supports_native_virtual_mode"] isEqual:@YES];
  NSInteger limit = [info[@"virtual_display_limit"] integerValue];
  _limit = limit > 0 && limit <= 4 ? limit : [info[@"platform"] isEqual:@"macos"] ? 1 : 4;
  _modes = [NSOrderedSet orderedSetWithArray:info[@"virtual_display_modes"] ?: @[]].array;
  [self updateResolutions:info[@"display_resolutions"]];
}
- (void)updateResolutions:(NSArray *)resolutions {
  NSMutableDictionary *bySlot = [NSMutableDictionary dictionary];
  _slotCount = MIN(8, _slots.count);
  for (NSDictionary *row in resolutions) {
    NSNumber *slot = row[@"display_id"];
    if (slot.unsignedIntegerValue >= 8) continue;
    bySlot[slot] = row;
    _slotCount = MAX(_slotCount, slot.unsignedIntegerValue + 1);
  }
  NSMutableArray *sources = [NSMutableArray array];
  for (NSUInteger i = 0; i < _slotCount; ++i) {
    NSDictionary *slot = i < _slots.count ? _slots[i] : nil;
    NSDictionary *row = bySlot[@(i)];
    // A compact resolution report can already bind slot 7 before the full
    // geometry arrives. Slots with neither a row nor usable bounds are holes.
    if (!row && ([slot[@"right"] integerValue] <= [slot[@"left"] integerValue] ||
                 [slot[@"bottom"] integerValue] <= [slot[@"top"] integerValue])) continue;
    NSMutableDictionary *item = [@{@"display_id": @(i), @"name": Text(slot, @"name")} mutableCopy];
    if (row) {
      item[@"display_key"] = item[@"mode_key"] = row[@"display_key"];
      item[@"is_virtual"] = row[@"is_virtual"];
      item[@"scale_percent"] = row[@"scale_percent"];
      item[@"refresh_hz"] = row[@"refresh_hz"];
      item[@"current_mode"] = @[row[@"width"], row[@"height"]];
    }
    [sources addObject:item];
  }
  _sources = [sources copy];
}
- (NSDictionary *)sourceAt:(NSInteger)slot {
  for (NSDictionary *item in _sources)
    if ([item[@"display_id"] integerValue] == slot) return item;
  return nil;
}
- (NSInteger)firstSlot {
  return [_sources.firstObject[@"display_id"] integerValue];
}
- (BOOL)selectedIsVirtual {
  NSDictionary *source = [self sourceAt:_selected];
  return [source[@"is_virtual"] boolValue] || [_owned containsObject:Text(source, @"display_key")];
}
- (NSDictionary *)snapshot {
  return @{@"display_sources": _sources, @"displayCount": @(_slotCount),
           @"selectedDisplay": @(_selected), @"displayName": Text([self sourceAt:_selected], @"name"),
           @"can_create_virtual_display": @(_supported), @"virtual_display_limit": @(_limit),
           @"virtual_display_modes": _modes, @"supports_native_virtual_mode": @(_nativeMode),
           @"owned_virtual_keys": [_owned copy],
           @"owned_virtual_key": _owned.lastObject ?: NSNull.null,
           @"virtual_display_pending": @(_pending != 0), @"virtual_display_error": _error};
}
- (BOOL)begin:(NSDictionary *)args requestID:(uint32_t)requestID {
  if (!_supported || _pending || !requestID || !IsBoolean(args[@"create"])) return NO;
  BOOL create = [args[@"create"] boolValue];
  NSArray *mode = args[@"mode"];
  if (mode) {
    if (!create || ![mode isKindOfClass:NSArray.class] || mode.count != 3 ||
        !IsInteger(mode[0]) || !IsInteger(mode[1]) || !IsInteger(mode[2])) return NO;
    if (![_modes containsObject:mode]) {
      const NSInteger w = [mode[0] integerValue], h = [mode[1] integerValue];
      const NSInteger hz = [mode[2] integerValue];
      if (!_nativeMode || w < 800 || w > 5120 || h < 600 || h > 2880 ||
          w < h || w > 3 * h || (w & 1) || (h & 1) || hz < 30 || hz > 144) return NO;
    }
  }
  NSString *key = @"";
  if (create) {
    if (_owned.count >= _limit) return NO;
  } else {
    if ((args[@"display_key"] && ![args[@"display_key"] isKindOfClass:NSString.class]) ||
        (args[@"displayKey"] && ![args[@"displayKey"] isKindOfClass:NSString.class])) return NO;
    key = Text(args, @"display_key");
    if (!key.length) key = Text(args, @"displayKey");
    if (!key.length) key = _owned.lastObject;
    if (!key.length || ![_owned containsObject:key]) return NO;
  }
  _pending = requestID;
  _releaseKey = key;
  _error = @"";
  return YES;
}
- (NSDictionary *)fail:(uint32_t)requestID error:(NSString *)error {
  if (!_pending || _pending != requestID) return nil;
  _pending = 0;
  _releaseKey = nil;
  _error = error;
  return [self snapshot];
}
- (NSDictionary *)acceptStatus:(NSDictionary *)status {
  uint32_t requestID = [status[@"request_id"] unsignedIntValue];
  BOOL create = [status[@"create"] boolValue];
  BOOL accepted = [status[@"accepted"] boolValue];
  NSString *key = Text(status, @"display_key");
  if ([status[@"restored"] boolValue]) {
    if (requestID || !create || !accepted || !key.length || _owned.count >= 4 ||
        [_owned containsObject:key]) return nil;
    [_owned addObject:key];
    return [self snapshot];
  }
  if (!_pending || requestID != _pending || create != (_releaseKey.length == 0) ||
      (!create && ![_releaseKey isEqualToString:key])) return nil;
  if (!accepted || !key.length || (create && _owned.count >= 4 && ![_owned containsObject:key]))
    return [self fail:requestID error:@"virtual_rejected"];
  _pending = 0;
  _releaseKey = nil;
  if (!create) {
    [_owned removeObject:key];
    return [self snapshot];
  }
  if (![_owned containsObject:key]) [_owned addObject:key];
  NSMutableDictionary *event = [[self snapshot] mutableCopy];
  event[@"created_virtual_key"] = key;
  return event;
}
@end

@interface FarlinkMobilePlugin () <CrossDeskRTCBridgeDelegate>
@end
@implementation FarlinkMobilePlugin {
  FlutterMethodChannel *_channel;
  NSObject<FlutterTextureRegistry> *_textures;
  CrossDeskRTCBridge *_bridge;
  FarlinkVideoTexture *_texture;
  int64_t _textureID;
  NSNumber *_attempt;
  int64_t _lastAttempt;
  NSString *_signalHost;
  NSInteger _signalPort;
  NSString *_deviceID;
  NSString *_signalStatus;
  NSString *_customCAPath;
  NSString *_trustedCertFingerprint;
  NSString *_target;
  NSString *_connectionPhase;
  NSString *_connectionDetail;
  CrossDeskTraversalMode _traversalMode;
  dispatch_queue_t _previewQueue;
  NSURL *_updateReleaseURL;
  NSString *_previewDirectory;
  NSMutableArray<NSMutableDictionary *> *_previewDevices;
  NSMutableDictionary *_previewDevice;
  BOOL _savePreviews;
  NSString *_previewSource;
  NSUInteger _previewGeneration;
  NSData *_wallpaper;
  BOOL _previewScheduled;
  NSString *_credentialAccount;
  NSString *_pendingPassword;
  BOOL _remember;
  BOOL _connected;
  BOOL _updateFrameArmed;
  NSTimer *_padHeartbeat;
  GCController *_pads[4];
  uint64_t _padTicket;
  uint32_t _padSequence;
  BOOL _watchOnly;
  BOOL _viewOnlyLocked;
  BOOL _supportsText;
  BOOL _supportsQuality;
  BOOL _privacyAvailable;
  BOOL _privacyActive;
  NSTimeInterval _privacyTime;
  BOOL _videoSubscription, _videoHighRate;
  NSInteger _maxBitrateMbps;
  NSArray<NSValue *> *_sourceSizes;
  NSDictionary *_videoSelection, *_videoPending;
  FlutterResult _videoCompletion;
  uint32_t _videoRequest;
  uint32_t _requestID;
  FarlinkSessionDisplays *_displays;
  BOOL _accountTrustOnly, _awaitingDisplay;
  NSString *_missingDisplayKey;
  NSUInteger _displayRecoveryGeneration;
  NSInteger _width;
  NSInteger _height;
  NSUInteger _frames;
  NSTimeInterval _frameStart;
  double _frameLatencyTotal;
  NSUInteger _frameLatencySamples;
  NSString *_localDecoder;
  NSString *_remoteEncoder;
  AVAudioEngine *_audioEngine;
  AVAudioPlayerNode *_audioPlayer;
  AVAudioFormat *_audioFormat;
  BOOL _audioEnabled;
  NSUInteger _queuedAudio;
  NSUInteger _audioGeneration;
}
+ (void)registerWithRegistrar:(NSObject<FlutterPluginRegistrar> *)registrar {
  FarlinkMobilePlugin *plugin = [FarlinkMobilePlugin new];
  plugin->_channel = [FlutterMethodChannel methodChannelWithName:@"cn.farlink.app/native" binaryMessenger:registrar.messenger];
  plugin->_textures = registrar.textures;
  plugin->_textureID = -1;
  [plugin loadPreviews];
  [registrar addMethodCallDelegate:plugin channel:plugin->_channel];
  [registrar addApplicationDelegate:plugin];
  [NSNotificationCenter.defaultCenter addObserver:plugin selector:@selector(releaseInput) name:UIApplicationWillResignActiveNotification object:nil];
  [NSNotificationCenter.defaultCenter addObserver:plugin selector:@selector(recoverVideo) name:UIApplicationDidBecomeActiveNotification object:nil];
}
- (void)loadPreviews {
  _previewQueue = dispatch_queue_create("cn.farlink.mobile.previews", DISPATCH_QUEUE_SERIAL);
  NSString *support = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
  _previewDirectory = [support stringByAppendingPathComponent:@"RecentConnectionThumbnails"];
  NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
  [defaults registerDefaults:@{SavePreviewsKey: @YES, PreviewSourceKey: @"wallpaper"}];
  _savePreviews = [defaults boolForKey:SavePreviewsKey];
  _previewSource = [[defaults stringForKey:PreviewSourceKey] isEqualToString:@"screenshot"] ? @"screenshot" : @"wallpaper";
  _previewDevices = [NSMutableArray array];
  for (id entry in [defaults arrayForKey:PreviewDevicesKey]) {
    if ([entry isKindOfClass:NSDictionary.class] && Text(entry, @"id").length)
      [_previewDevices addObject:[entry mutableCopy]];
  }
  if (!_savePreviews) [self clearPreviewFiles:nil];
}
- (void)clearPreviewFiles:(FlutterResult)result {
  for (NSMutableDictionary *device in _previewDevices)
    [device removeObjectsForKeys:@[@"file", @"wallpaper_file", @"screenshot_file"]];
  [NSUserDefaults.standardUserDefaults setObject:_previewDevices forKey:PreviewDevicesKey];
  dispatch_async(_previewQueue, ^{
    NSFileManager *files = NSFileManager.defaultManager;
    BOOL ok = ![files fileExistsAtPath:self->_previewDirectory] ||
        [files removeItemAtPath:self->_previewDirectory error:nil];
    if (result) dispatch_async(dispatch_get_main_queue(), ^{ result(@(ok)); });
  });
}
- (NSString *)previewScope {
  return [NSString stringWithFormat:@"%@:%ld", NormalizedHost(_signalHost), (long)_signalPort];
}
- (NSString *)previewPath:(NSString *)name {
  if (![name hasSuffix:@".jpg"] || [name containsString:@"/"]) return nil;
  return [_previewDirectory stringByAppendingPathComponent:name];
}
- (NSDictionary *)previewState {
  NSMutableArray *devices = [NSMutableArray array];
  NSString *scope = [self previewScope];
  for (NSDictionary *record in _previewDevices) {
    if (![record[@"lan"] boolValue] && ![scope isEqualToString:record[@"scope"]]) continue;
    NSMutableDictionary *device = [record mutableCopy];
    // Older JPEGs may contain video frames even when wallpaper was selected.
    NSString *path = [self previewPath:Text(record, [_previewSource stringByAppendingString:@"_file"])];
    [device removeObjectsForKeys:@[@"scope", @"file", @"wallpaper_file", @"screenshot_file"]];
    device[@"thumbnail_path"] = _savePreviews && path && [NSFileManager.defaultManager fileExistsAtPath:path] ? path : @"";
    [devices addObject:device];
  }
  return @{@"settings": @{SavePreviewsKey: @(_savePreviews), PreviewSourceKey: _previewSource,
      SkipCloseSessionConfirmKey: @([NSUserDefaults.standardUserDefaults boolForKey:SkipCloseSessionConfirmKey]),
      @"device_name": UIDevice.currentDevice.name}, @"devices": devices};
}
- (void)publishPreviews {
  [NSUserDefaults.standardUserDefaults setObject:_previewDevices forKey:PreviewDevicesKey];
  [_channel invokeMethod:@"mobilePreviewState" arguments:[self previewState]];
}
- (void)rememberDevice {
  for (NSUInteger i = 0; i < _previewDevices.count; ++i) {
    NSDictionary *old = _previewDevices[i];
    if (![old[@"id"] isEqual:_previewDevice[@"id"]] || ![old[@"scope"] isEqual:_previewDevice[@"scope"]]) continue;
    for (NSString *key in @[@"file", @"wallpaper_file", @"screenshot_file", @"host_name", @"platform", @"wake_mac"]) {
      if (!_previewDevice[key] && old[key]) _previewDevice[key] = old[key];
    }
    if (_previewDevice[@"host_name"]) _previewDevice[@"display_name"] = _previewDevice[@"host_name"];
    [_previewDevices removeObjectAtIndex:i];
    break;
  }
  [_previewDevices insertObject:_previewDevice atIndex:0];
  [self publishPreviews];
  [self refreshPreview];
}
- (BOOL)useWallpaper { return [_previewSource isEqualToString:@"wallpaper"]; }
- (void)savePreview {
  if (!_savePreviews || !_connected || !_previewDevice || [_displays selectedIsVirtual]) return;
  BOOL screenshot = [_previewSource isEqualToString:@"screenshot"];
  NSData *wallpaper = screenshot ? nil : _wallpaper;
  CVPixelBufferRef frame = screenshot ? [_texture copyPixelBuffer] : nullptr;
  if (!wallpaper && !frame) return;
  NSUInteger generation = _previewGeneration;
  NSMutableDictionary *record = _previewDevice;
  dispatch_async(_previewQueue, ^{
    @autoreleasepool {
      NSData *jpeg = wallpaper ?: VideoJPEG(frame);
      if (frame) CVPixelBufferRelease(frame);
      if (!jpeg.length) return;
      NSFileManager *files = NSFileManager.defaultManager;
      if (![files createDirectoryAtPath:self->_previewDirectory withIntermediateDirectories:YES attributes:nil error:nil]) return;
      [[NSURL fileURLWithPath:self->_previewDirectory] setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
      NSString *name = [NSUUID.UUID.UUIDString stringByAppendingPathExtension:@"jpg"];
      NSString *path = [self previewPath:name];
      if (![jpeg writeToFile:path options:NSDataWritingAtomic | NSDataWritingFileProtectionCompleteUntilFirstUserAuthentication
                       error:nil]) return;
      dispatch_async(dispatch_get_main_queue(), ^{
        if (!self->_savePreviews || self->_previewGeneration != generation ||
            [self->_previewDevices indexOfObjectIdenticalTo:record] == NSNotFound) {
          [files removeItemAtPath:path error:nil];
          return;
        }
        NSString *key = screenshot ? @"screenshot_file" : @"wallpaper_file";
        NSString *previous = [self previewPath:Text(record, key)];
        NSString *legacy = [self previewPath:Text(record, @"file")];
        [record removeObjectForKey:@"file"];
        record[key] = name;
        [self publishPreviews];
        if (previous) [files removeItemAtPath:previous error:nil];
        if (legacy) [files removeItemAtPath:legacy error:nil];
      });
    }
  });
}
- (void)refreshPreview {
  _previewScheduled = NO;
  if (!_savePreviews) { _wallpaper = nil; return; }
  if (!_connected || !_previewDevice || [_displays selectedIsVirtual]) return;
  if ([self useWallpaper]) { [self savePreview]; return; }
  if (!_width || !_height) return;
  _previewScheduled = YES;
  NSMutableDictionary *record = _previewDevice;
  NSUInteger generation = _previewGeneration;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
    if (self->_previewDevice == record && generation == self->_previewGeneration &&
        self->_previewScheduled && ![self useWallpaper]) [self savePreview];
  });
}
- (void)emitSignal {
  [_channel invokeMethod:@"mobileSignal" arguments:@{@"status": _signalStatus ?: @"closed", @"deviceId": _deviceID ?: @"",
      @"trustedCertFingerprint": _trustedCertFingerprint ?: @""}];
}
- (void)emitSession:(NSDictionary *)values {
  if (!_attempt) return;
  NSMutableDictionary *event = [values mutableCopy];
  event[@"attempt"] = _attempt;
  // Session events are deltas. Keep unrelated FPS and privacy updates small.
  NSString *status = values[@"status"];
  if (_accountTrustOnly && [status isEqualToString:@"connected"]) {
    for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
      if (scene.activationState != UISceneActivationStateForegroundActive ||
          ![scene isKindOfClass:UIWindowScene.class]) continue;
      UIWindowScene *windowScene = (UIWindowScene *)scene;
      if (!windowScene.keyWindow) continue;
      event[@"panel_refresh_hz"] = @(windowScene.screen.maximumFramesPerSecond);
      break;
    }
  }
  if (status || values[@"width"] || values[@"traversal"] || values[@"connection_phase"]) {
    if ([status isEqualToString:@"failed"] || [status isEqualToString:@"disconnected"] ||
        [status isEqualToString:@"closed"]) {
      _connectionPhase = status;
    } else if (_connected) {
      _connectionPhase = _width > 0 && _height > 0 ? @"connected" : @"waiting_frame";
    } else if (values[@"connection_phase"]) {
      _connectionPhase = values[@"connection_phase"];
    }
    event[@"connection_phase"] = _connectionPhase;
    if (_connectionDetail.length) event[@"connection_detail"] = _connectionDetail;
  }
  [_channel invokeMethod:@"mobileSession" arguments:event];
}
- (NSString *)certificatePathForHost:(NSString *)host port:(NSInteger)port {
  if ([NormalizedHost(host) isEqualToString:NormalizedHost(_signalHost)] && port == _signalPort && _customCAPath.length)
    return _customCAPath;
  if (!host.length) return @"";
  NSString *path = TrustedCertPath(host, port);
  return [NSFileManager.defaultManager fileExistsAtPath:path] ? path : @"";
}
- (BOOL)configureSignalHost:(NSString *)host port:(NSInteger)port caPath:(NSString *)caPath {
  if ((host.length && !ValidCertificateEndpoint(host, port)) || [caPath containsString:@"\0"]) return NO;
  NSString *path = caPath.length ? caPath : host.length ? TrustedCertPath(host, port) : @"";
  if (!caPath.length && ![NSFileManager.defaultManager fileExistsAtPath:path]) path = @"";
  NSString *fingerprint = TrustedFingerprint(path);
  if (!fingerprint) return NO;
  [self endSession:YES];
  [_bridge stopNetworking];
  _signalHost = host;
  _signalPort = host.length ? port : 9092;
  _customCAPath = caPath;
  _trustedCertFingerprint = fingerprint;
  _deviceID = @"";
  _signalStatus = host.length ? @"connecting" : @"closed";
  if (host.length) [NSUserDefaults.standardUserDefaults setObject:@{@"host": host, @"port": @(port), @"caCertPath": caPath}
      forKey:@"crossdesk.mobile.custom-signal-server"];
  else [NSUserDefaults.standardUserDefaults removeObjectForKey:@"crossdesk.mobile.custom-signal-server"];
  [_bridge configureWithSignalHost:host signalPort:host.length ? port : 0 customCAPath:path];
  [self emitSignal];
  [self publishPreviews];
  return YES;
}
- (void)start {
  if (_bridge) { [self emitSignal]; return; }
  NSDictionary *saved = [NSUserDefaults.standardUserDefaults dictionaryForKey:@"crossdesk.mobile.custom-signal-server"];
  _signalHost = [Text(saved, @"host") stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  NSInteger port = [Number(saved, @"port") integerValue];
  if (!_signalHost.length || port < 1 || port > 65535) { _signalHost = @""; port = 9092; }
  _signalPort = port;
  _customCAPath = Text(saved, @"caCertPath");
  NSString *caPath = [self certificatePathForHost:_signalHost port:_signalPort];
  _trustedCertFingerprint = TrustedFingerprint(caPath) ?: @"";
  _deviceID = @"";
  _signalStatus = _signalHost.length ? @"connecting" : @"closed";
  _bridge = [CrossDeskRTCBridge new];
  _bridge.delegate = self;
  [_bridge configureWithSignalHost:_signalHost signalPort:_signalHost.length ? _signalPort : 0 customCAPath:caPath];
  [self emitSignal];
}
- (void)sendPad:(uint8_t)slot profile:(GCExtendedGamepad *)profile {
  crossdesk::pad::Frame frame{_padTicket, ++_padSequence, slot, profile != nil};
  if (profile) {
    if (!_connected || _watchOnly || _viewOnlyLocked || _accountTrustOnly ||
        !IsInteractiveForeground() || _pads[slot].extendedGamepad != profile) return;
    auto& s = frame.state;
    const auto axis = [](float v) {
      return static_cast<int16_t>(std::lround(std::clamp(v, -1.f, 1.f) * 32767));
    };
    const auto trigger = [](float v) {
      return static_cast<uint8_t>(std::lround(std::clamp(v, 0.f, 1.f) * 255));
    };
    GCControllerButtonInput *buttons[] = {profile.dpad.up, profile.dpad.down,
        profile.dpad.left, profile.dpad.right, profile.buttonMenu, profile.buttonOptions,
        profile.leftThumbstickButton, profile.rightThumbstickButton, profile.leftShoulder,
        profile.rightShoulder, profile.buttonHome, nil, profile.buttonA, profile.buttonB,
        profile.buttonX, profile.buttonY};
    for (unsigned b = 0; b < 16; ++b) if (buttons[b].pressed) s.buttons |= uint16_t(1u << b);
    s.lx = axis(profile.leftThumbstick.xAxis.value);
    s.ly = axis(profile.leftThumbstick.yAxis.value);
    s.rx = axis(profile.rightThumbstick.xAxis.value);
    s.ry = axis(profile.rightThumbstick.yAxis.value);
    s.lt = trigger(profile.leftTrigger.value);
    s.rt = trigger(profile.rightTrigger.value);
  }
  const auto report = crossdesk::pad::Encode(frame);
  [_bridge sendControllerReport:[NSData dataWithBytes:report.data() length:report.size()]];
}

- (void)detachPad:(uint8_t)slot {
  if (!_pads[slot]) return;
  _pads[slot].extendedGamepad.valueChangedHandler = nil;
  _pads[slot] = nil;
  [self sendPad:slot profile:nil];
}

- (void)stopGamepads {
  [_padHeartbeat invalidate];
  _padHeartbeat = nil;
  for (uint8_t i = 0; i < 4; ++i) [self detachPad:i];
}

- (void)pollGamepads {
  NSArray<GCController *> *all = GCController.controllers;
  for (uint8_t i = 0; i < 4; ++i)
    if (_pads[i] && (![all containsObject:_pads[i]] || !IsInteractiveForeground())) [self detachPad:i];
  if (!IsInteractiveForeground()) return;
  for (GCController *controller in all) {
    if (!controller.extendedGamepad || _pads[0] == controller || _pads[1] == controller ||
        _pads[2] == controller || _pads[3] == controller) continue;
    for (uint8_t i = 0; i < 4; ++i) {
      if (_pads[i]) continue;
      _pads[i] = controller;
      __weak FarlinkMobilePlugin *weakSelf = self;
      controller.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad *profile, GCControllerElement *) {
        dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf sendPad:i profile:profile]; });
      };
      break;
    }
  }
  for (uint8_t i = 0; i < 4; ++i)
    if (_pads[i]) [self sendPad:i profile:_pads[i].extendedGamepad];
}

- (void)syncGamepads {
  if (!_connected || _watchOnly || _viewOnlyLocked || _accountTrustOnly || _missingDisplayKey || !_padTicket) {
    [self stopGamepads];
    return;
  }
  if (_padHeartbeat) return;
  __weak FarlinkMobilePlugin *weakSelf = self;
  _padHeartbeat = [NSTimer scheduledTimerWithTimeInterval:0.15 repeats:YES
      block:^(NSTimer *) { [weakSelf pollGamepads]; }];
  [self pollGamepads];
}

- (void)releaseInput { [self stopGamepads]; [_bridge releaseInput]; }
- (void)recoverVideo { if (_connected) { [_bridge requestKeyFrame]; [self syncGamepads]; } }
- (void)stopAudio {
  _audioGeneration++;
  _audioEnabled = NO;
  [_audioPlayer stop];
  [_audioEngine stop];
  _audioPlayer = nil;
  _audioEngine = nil;
  _audioFormat = nil;
  _queuedAudio = 0;
  [AVAudioSession.sharedInstance setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:nil];
}
- (BOOL)enableAudio {
  NSError *error = nil;
  AVAudioSession *session = AVAudioSession.sharedInstance;
  if (![session setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeMoviePlayback options:AVAudioSessionCategoryOptionMixWithOthers error:&error] ||
      ![session setActive:YES error:&error]) return NO;
  _audioEngine = [AVAudioEngine new];
  _audioPlayer = [AVAudioPlayerNode new];
  _audioFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:48000 channels:2];
  [_audioEngine attachNode:_audioPlayer];
  [_audioEngine connect:_audioPlayer to:_audioEngine.mainMixerNode format:_audioFormat];
  if (![_audioEngine startAndReturnError:&error]) { [self stopAudio]; return NO; }
  [_audioPlayer play];
  _audioEnabled = YES;
  return YES;
}
- (void)endSession:(BOOL)notify {
  if (!_attempt) return;
  _missingDisplayKey = nil;
  ++_displayRecoveryGeneration;
  if (![self useWallpaper]) [self savePreview];
  _previewDevice = nil;
  _wallpaper = nil;
  _previewScheduled = NO;
  if (notify) [self emitSession:@{@"status": @"closed"}];
  [self stopGamepads];
  _padTicket = 0;
  [_bridge disconnect]; // Native teardown releases every successfully sent pressed edge.
  [self stopAudio];
  _attempt = nil;
  _updateFrameArmed = NO;
  _displays = nil;
  _accountTrustOnly = NO;
  _connected = NO;
  _pendingPassword = nil;
  _credentialAccount = nil;
  _supportsText = NO;
  _supportsQuality = _videoSubscription = _videoHighRate = NO;
  _maxBitrateMbps = 0;
  _sourceSizes = nil;
  [self completeVideoRequest:_videoRequest accepted:NO];
  _videoSelection = nil;
  _privacyAvailable = NO;
  if (_textureID >= 0) [_textures unregisterTexture:_textureID];
  [_texture update:nil];
  _texture = nil;
  _textureID = -1;
}
- (void)handleMethodCall:(FlutterMethodCall *)call result:(FlutterResult)result {
  NSAssert(NSThread.isMainThread, @"Flutter runner state is main-queue owned");
  NSDictionary *args = [call.arguments isKindOfClass:NSDictionary.class] ? call.arguments : @{};
  if ([call.method isEqualToString:@"mobileStart"]) {
    [self start];
    NSMutableDictionary *initial = [[self previewState] mutableCopy];
    [initial addEntriesFromDictionary:@{@"host": _signalHost, @"port": @(_signalPort),
        @"app_version": [CrossDeskRTCBridge appVersion],
        @"trustedCertFingerprint": _trustedCertFingerprint ?: @""}];
    result(initial);
  } else if ([call.method isEqualToString:@"mobileCheckUpdate"]) {
    _updateReleaseURL = nil;
    [FarlinkReleaseCheck checkVersion:[CrossDeskRTCBridge appVersion] completion:^(NSDictionary *response) {
      NSString *url = response[@"releaseUrl"];
      self->_updateReleaseURL = url.length ? [NSURL URLWithString:url] : nil;
      result(response);
    }];
  } else if ([call.method isEqualToString:@"mobileOpenUpdateRelease"]) {
    if (!_updateReleaseURL) { result(@NO); return; }
    [UIApplication.sharedApplication openURL:_updateReleaseURL options:@{}
                           completionHandler:^(BOOL success) { result(@(success)); }];
  } else if ([call.method isEqualToString:@"getDeviceName"]) {
    result(UIDevice.currentDevice.name);
  } else if ([call.method isEqualToString:@"setSkipCloseSessionConfirm"]) {
    NSNumber *enabled = Number(args, @"enabled");
    if (!enabled || CFGetTypeID((__bridge CFTypeRef)enabled) != CFBooleanGetTypeID()) { result(@NO); return; }
    [NSUserDefaults.standardUserDefaults setBool:enabled.boolValue forKey:SkipCloseSessionConfirmKey];
    result(@YES);
  } else if ([call.method isEqualToString:@"setSaveRemotePreviews"]) {
    NSNumber *enabled = Number(args, @"enabled");
    if (!enabled || CFGetTypeID((__bridge CFTypeRef)enabled) != CFBooleanGetTypeID()) { result(@NO); return; }
    _savePreviews = enabled.boolValue;
    [NSUserDefaults.standardUserDefaults setBool:_savePreviews forKey:SavePreviewsKey];
    ++_previewGeneration;
    [self refreshPreview];
    if (!_savePreviews) [self clearPreviewFiles:result];
    else result(@YES);
    [self publishPreviews];
  } else if ([call.method isEqualToString:@"setRemotePreviewSource"]) {
    NSString *source = Text(args, @"source");
    if (![source isEqualToString:@"wallpaper"] && ![source isEqualToString:@"screenshot"]) { result(@NO); return; }
    _previewSource = source;
    [NSUserDefaults.standardUserDefaults setObject:source forKey:PreviewSourceKey];
    ++_previewGeneration;
    [self refreshPreview];
    [self publishPreviews];
    result(@YES);
  } else if ([call.method isEqualToString:@"mobileConfigure"]) {
    [self start];
    NSString *host = [Text(args, @"host") stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSInteger port = [Number(args, @"port") integerValue];
    result(@([self configureSignalHost:host port:port caPath:Text(args, @"caCertPath")]));
  } else if ([call.method isEqualToString:@"mobileInspectServerCert"]) {
    [self start];
    NSString *host = [Text(args, @"host") stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSInteger port = [Number(args, @"port") integerValue];
    if (!ValidCertificateEndpoint(host, port)) { result(Failure(@"arguments", @"Invalid certificate endpoint")); return; }
    NSString *path = Text(args, @"caCertPath");
    if (!path.length) path = [self certificatePathForHost:host port:port];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      NSString *inspection = [CrossDeskRTCBridge inspectServerCertificateForHost:host port:port customCAPath:path];
      dispatch_async(dispatch_get_main_queue(), ^{ result(inspection); });
    });
  } else if ([call.method isEqualToString:@"mobileTrustServerCert"]) {
    [self start];
    NSString *host = [Text(args, @"host") stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSInteger port = [Number(args, @"port") integerValue];
    if (!ValidCertificateEndpoint(host, port)) { result(Failure(@"arguments", @"Invalid certificate endpoint")); return; }
    NSError *error = nil;
    NSString *fingerprint = SaveTrustedCertificate(host, port, Text(args, @"sha256_fingerprint"), Text(args, @"pem"), &error);
    if (!fingerprint || ![self configureSignalHost:host port:port caPath:@""]) {
      result(Failure(@"certificate_trust", error.localizedDescription ?: @"Could not configure trusted certificate")); return;
    }
    result(@{@"ok": @YES, @"trustedCertFingerprint": fingerprint});
  } else if ([call.method isEqualToString:@"mobileClearTrustedServerCert"]) {
    [self start];
    if (_signalHost.length) {
      NSString *path = TrustedCertPath(_signalHost, _signalPort);
      NSError *error = nil;
      if ([NSFileManager.defaultManager fileExistsAtPath:path] && ![NSFileManager.defaultManager removeItemAtPath:path error:&error]) {
        result(Failure(@"certificate_trust", error.localizedDescription)); return;
      }
    }
    result(@([self configureSignalHost:_signalHost port:_signalPort caPath:@""]));
  } else if ([call.method isEqualToString:@"mobileSignAccountBind"]) {
    NSNumber *timestamp = Number(args, @"timestamp");
    if (![args[@"username"] isKindOfClass:NSString.class] || ![args[@"deviceId"] isKindOfClass:NSString.class] ||
        !timestamp || CFGetTypeID((__bridge CFTypeRef)timestamp) == CFBooleanGetTypeID() ||
        CFNumberIsFloatType((__bridge CFNumberRef)timestamp)) {
      result(@{@"ok": @NO, @"error": @"invalid_arguments"}); return;
    }
    NSString *username = [Text(args, @"username") copy];
    NSString *deviceID = [Text(args, @"deviceId") copy];
    int64_t timestampValue = timestamp.longLongValue;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      NSDictionary *proof = [CrossDeskRTCBridge signAccountBindForUsername:username deviceID:deviceID timestamp:timestampValue];
      dispatch_async(dispatch_get_main_queue(), ^{ result(proof); });
    });
  } else if ([call.method isEqualToString:@"mobileLoadAccountSession"]) {
    result(ReadAccountSession());
  } else if ([call.method isEqualToString:@"mobileSaveAccountSession"]) {
    if (![args[@"json"] isKindOfClass:NSString.class]) {
      result(Failure(@"invalid_arguments", @"Expected json string")); return;
    }
    result(@(SaveAccountSession(args[@"json"])));
  } else if ([call.method isEqualToString:@"mobileClearAccountSession"]) {
    result(@(ClearAccountSession()));
  } else if ([call.method isEqualToString:@"mobileConnect"]) {
    id trustOnly = args[@"accountTrustOnly"];
    if (trustOnly && !IsBoolean(trustOnly)) {
      result(Failure(@"arguments", @"Expected boolean accountTrustOnly")); return;
    }
    BOOL accountTrustOnly = [trustOnly boolValue];
    if (!accountTrustOnly) [self start];
    NSNumber *attempt = Number(args, @"attempt");
    NSString *host = [Text(args, @"host") stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSString *remote = [Text(args, @"remoteId") stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSInteger port = [Number(args, @"port") integerValue];
    if (!IsInteger(attempt) || attempt.longLongValue < 1 || (!host.length && !remote.length)) { result(Failure(@"arguments", @"Missing connection target or attempt")); return; }
    if (attempt.longLongValue <= _lastAttempt) {
      result(Failure(@"stale_attempt", @"Connection attempt cancelled or superseded")); return;
    }
    NSNumber *family = args[@"ipFamily"] ?: @0;
    NSString *mode = Text(args, @"connectionMode");
    if (!IsInteger(family) || (family.integerValue != 0 && family.integerValue != 4 && family.integerValue != 6) ||
        (mode.length && ![@[@"auto", @"p2p", @"relay", @"direct"] containsObject:mode])) {
      result(Failure(@"arguments", @"Invalid address family or connection mode")); return;
    }
    if (accountTrustOnly) {
      if (!IsTrustedDisplayTarget(host, mode, remote, _deviceID) || ![self canAcceptDisplayInvite]) {
        result(Failure(@"display_unavailable", @"Trusted connection unavailable")); return;
      }
    }
    NSString *target = remote;
    if (host.length) {
      if (port < 1 || port > 65535) { result(Failure(@"arguments", @"Invalid LAN port")); return; }
      NSString *address = host;
      if ([host containsString:@":"] && ![host hasPrefix:@"["]) address = [NSString stringWithFormat:@"[%@]", host];
      target = [CrossDeskRTCBridge directEndpoint:[NSString stringWithFormat:@"%@:%ld", address, (long)port]];
      if (!target) { result(Failure(@"arguments", @"Invalid LAN address")); return; }
    } else if (!_signalHost.length) { result(Failure(@"signal_unconfigured", @"Configure a signaling server before connecting by device ID")); return; }
    if ([target containsString:@"\0"] || [target containsString:@"@"] || [target lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > 255) { result(Failure(@"arguments", @"Invalid remote ID")); return; }
    if (!accountTrustOnly) [self endSession:YES];
    _accountTrustOnly = accountTrustOnly;
    _awaitingDisplay = accountTrustOnly;
    _lastAttempt = attempt.longLongValue;
    _attempt = attempt;
    _target = target;
    _traversalMode = host.length ? CrossDeskTraversalModeLan : CrossDeskTraversalModeUnknown;
    _connectionPhase = host.length ? @"lan_connecting" :
        (_deviceID.length && [_signalStatus isEqualToString:@"connected"]) ? @"signaling" : @"signaling_identity";
    _connectionDetail = host.length ? [@"LAN · " stringByAppendingString:target] : @"";
    // A trusted invitation never opens the saved-password store or creates
    // a recent-device record, even while the host is still streaming its main display.
    _remember = NO;
    if (!accountTrustOnly) {
      _credentialAccount = [NSString stringWithFormat:@"flutter.v1|%@|%ld|%@", host.length ? @"LAN" : _signalHost, host.length ? 0L : (long)_signalPort, target];
      NSString *password = Text(args, @"password");
      _remember = [Number(args, @"rememberPassword") boolValue];
      NSString *savedID = [Text(args, @"savedDeviceId") stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
      NSString *recordID = host.length ? [@"lan:" stringByAppendingString:savedID.length ? savedID : target] : remote;
      _previewDevice = [@{@"id": recordID, @"scope": host.length ? @"" : [self previewScope],
          @"display_name": target, @"lan": @(host.length > 0), @"has_saved_password": @(_remember)} mutableCopy];
      if (host.length) {
        _previewDevice[@"endpoint"] = target;
        _previewDevice[@"lan_address"] = EndpointIp(target);
        _previewDevice[@"lan_port"] = @(port);
        _previewDevice[@"lan_device_id"] = savedID;
      }
      if (_remember && !password.length) {
        NSString *stored = nil;
        OSStatus status = ReadPassword(_credentialAccount, &stored);
        if (status != errSecSuccess && status != errSecItemNotFound) { [self endSession:NO]; result(Failure(@"keychain", @"Saved password unavailable; unlock this device and retry")); return; }
        password = stored ?: @"";
      }
      _pendingPassword = password;
    }
    _watchOnly = [Number(args, @"viewOnly") boolValue];
    _viewOnlyLocked = _watchOnly;
    [_bridge setControllerIPFamily:family.integerValue mode:host.length ? @"direct" : mode];
    _displays = [FarlinkSessionDisplays new];
    _width = _height = 0;
    _frames = 0;
    _frameLatencyTotal = 0;
    _frameLatencySamples = 0;
    _localDecoder = @"";
    _remoteEncoder = @"";
    _frameStart = NSProcessInfo.processInfo.systemUptime;
    _privacyTime = 0;
    _privacyActive = NO;
    _texture = [FarlinkVideoTexture new];
    _textureID = [_textures registerTexture:_texture];
    if (_textureID < 0) { [self endSession:NO]; result(Failure(@"texture", @"Unable to register video texture")); return; }
    [_bridge setWatchOnly:_watchOnly];
    [self emitSession:@{@"status": @"connecting", @"privacyAvailable": @NO, @"privacyActive": @NO}];
    if (accountTrustOnly) [_bridge connectToTrustedRemoteID:target];
    else [_bridge connectToRemoteID:target password:_pendingPassword displayResolutions:NSData.data];
    result(@(_textureID));
  } else if ([call.method isEqualToString:@"mobileUpdateFrame"]) {
    NSNumber *attempt = Number(args, @"attempt");
    if (!_updateFrameArmed || !_connected || _accountTrustOnly || !IsInteger(attempt) ||
        ![_attempt isEqual:attempt]) { result(nil); return; }
    _updateFrameArmed = NO;
    CVPixelBufferRef frame = [_texture copyPixelBuffer];
    if (!frame) { result(nil); return; }
    // Hold exactly one image across native decoder teardown. No preview file.
    dispatch_async(_previewQueue, ^{
      @autoreleasepool {
        NSData *jpeg = VideoJPEG(frame, true);
        CVPixelBufferRelease(frame);
        dispatch_async(dispatch_get_main_queue(), ^{
          result(jpeg.length ? [FlutterStandardTypedData typedDataWithBytes:jpeg] : nil);
        });
      }
    });
  } else if ([call.method isEqualToString:@"mobileDisconnect"]) {
    NSNumber *attempt = Number(args, @"attempt");
    if (IsInteger(attempt)) {
      _lastAttempt = MAX(_lastAttempt, attempt.longLongValue);
      if ([_attempt isEqual:attempt]) [self endSession:YES];
    }
    result(nil);
  } else if ([call.method isEqualToString:@"mobileStop"]) {
    [self endSession:YES];
    _lastAttempt = 0;
    _bridge.delegate = nil;
    [_bridge stopNetworking];
    _bridge = nil;
    _deviceID = @"";
    _signalStatus = @"closed";
    [self emitSignal];
    result(nil);
  } else if ([call.method isEqualToString:@"disconnectDeviceControls"]) {
    if (!_bridge || !IsInteractiveForeground() || ![_deviceID isEqual:args[@"from"]]) {
      result(@NO);
    } else {
      [_bridge disconnectDeviceControls:args completion:^(BOOL sent) { result(@(sent)); }];
    }
  } else if ([call.method isEqualToString:@"mobileCommand"]) {
    if ([Text(args, @"action") isEqual:@"quality"]) {
      [self requestQuality:args completion:result];
    } else {
      result(@([self command:args]));
    }
  } else result(FlutterMethodNotImplemented);
}
- (void)completeVideoRequest:(uint32_t)requestID accepted:(BOOL)accepted {
  if (!_videoPending || !requestID || requestID != _videoRequest) return;
  FlutterResult completion = _videoCompletion;
  if (accepted) _videoSelection = _videoPending;
  _videoPending = nil;
  _videoCompletion = nil;
  _videoRequest = 0;
  if (completion) completion(@(accepted));
}

- (void)sendVideoRequest {
  if (!_videoPending) return;
  if (++_requestID == 0) ++_requestID;
  const uint32_t request = _videoRequest = _requestID;
  NSInteger preset = [_videoPending[@"preset"] integerValue];
  NSInteger fps = [_videoPending[@"fps"] integerValue];
  if (_videoSubscription) {
    const NSInteger slot = _displays.selected;
    CGSize source = slot >= 0 && (NSUInteger)slot < _sourceSizes.count
        ? _sourceSizes[slot].CGSizeValue : CGSizeZero;
    if (source.width < 2 || source.height < 2) source = CGSizeMake(_width, _height);
    [_bridge sendVideoSubscription:preset frameRate:fps bitrate:[_videoPending[@"bitrate"] integerValue]
        customWidth:[_videoPending[@"width"] integerValue] customHeight:[_videoPending[@"height"] integerValue]
        sourceSize:source highRate:_videoHighRate audio:_audioEnabled requestID:request];
  } else {
    [_bridge sendVideoSettingsWithQuality:preset <= 2 ? 2 : preset == 3 ? 1 : 0
        frameRate:fps preference:1 requestID:request];
  }
  __weak FarlinkMobilePlugin *weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    [weakSelf completeVideoRequest:request accepted:NO];
  });
}

- (void)refreshVideoSubscription {
  if (!_connected || !_supportsQuality || !_videoSubscription) return;
  if (!_videoPending) _videoPending = _videoSelection;
  [self sendVideoRequest];
}

- (void)requestQuality:(NSDictionary *)args completion:(FlutterResult)result {
  if (!_connected || !_supportsQuality || !IsInteger(args[@"attempt"]) ||
      ![_attempt isEqual:args[@"attempt"]] || args[@"trueColor"]) { result(@NO); return; }
  NSNumber *preset = args[@"preset"], *fps = args[@"fps"], *bps = args[@"bitrate"] ?: @0;
  NSNumber *w = args[@"width"] ?: @0, *h = args[@"height"] ?: @0;
  if (!IsInteger(preset) || !IsInteger(fps) || !IsInteger(bps) || !IsInteger(w) || !IsInteger(h) ||
      preset.integerValue < 0 || preset.integerValue > 4 || fps.integerValue < 15 || fps.integerValue > 240 ||
      (!_videoHighRate && fps.integerValue != 30 && fps.integerValue != 60) ||
      bps.integerValue < 0 || bps.integerValue > _maxBitrateMbps * 1000000 ||
      ((w.integerValue || h.integerValue) &&
       (!bps.integerValue || w.integerValue < 2 || h.integerValue < 2 ||
        w.integerValue > 16384 || h.integerValue > 16384 || ((w.integerValue | h.integerValue) & 1)))) {
    result(@NO); return;
  }
  [self completeVideoRequest:_videoRequest accepted:NO];
  _videoPending = @{@"preset":preset, @"fps":fps, @"bitrate":bps, @"width":w, @"height":h};
  _videoCompletion = [result copy];
  [self sendVideoRequest];
}

- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveVideoSubscription:(uint32_t)requestID
           accepted:(BOOL)accepted {
  if (bridge == _bridge && _videoSubscription) [self completeVideoRequest:requestID accepted:accepted];
}

- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveVideoSettingsQuality:(NSInteger)quality
        frameRate:(NSInteger)rate preference:(NSInteger)preference requestID:(uint32_t)requestID
         accepted:(BOOL)accepted {
  if (bridge == _bridge && !_videoSubscription) [self completeVideoRequest:requestID accepted:accepted];
}

- (BOOL)command:(NSDictionary *)args {
  if (!_attempt || !IsInteger(args[@"attempt"]) || ![_attempt isEqual:args[@"attempt"]]) return NO;
  NSString *action = Text(args, @"action");
  if ([action isEqualToString:@"releaseInput"]) { [self releaseInput]; return YES; }
  if ([action isEqualToString:@"watchOnly"]) {
    NSNumber *enabled = Number(args, @"enabled");
    if (!enabled || (_viewOnlyLocked && !enabled.boolValue)) return NO;
    _watchOnly = enabled.boolValue;
    [_bridge setWatchOnly:_watchOnly];
    [self refreshVideoSubscription];
    [self syncGamepads];
    return YES;
  }
  if (!_connected || _missingDisplayKey) return NO;
  if (_awaitingDisplay && ([action isEqualToString:@"mouse"] ||
      [action isEqualToString:@"key"] || [action isEqualToString:@"text"])) return NO;
  if ([action isEqualToString:@"mouse"]) {
    NSNumber *flag = Number(args, @"flag"), *x = Number(args, @"x"), *y = Number(args, @"y"), *wheel = Number(args, @"wheel");
    if (_watchOnly || !flag || !x || !y || !std::isfinite(x.doubleValue) || !std::isfinite(y.doubleValue) || x.doubleValue < 0 || x.doubleValue > 1 || y.doubleValue < 0 || y.doubleValue > 1 || flag.integerValue < 0 ||
        flag.integerValue == 9 || flag.integerValue > CrossDeskPointerActionForwardUp) return NO;
    if (flag.integerValue <= CrossDeskPointerActionMiddleUp ||
        flag.integerValue >= CrossDeskPointerActionBackDown)
      [_bridge sendPointerAtX:x.floatValue y:y.floatValue action:(CrossDeskPointerAction)flag.integerValue];
    else {
      if (!wheel || !std::isfinite(wheel.doubleValue) || wheel.doubleValue == 0) return NO;
      NSInteger delta = wheel.doubleValue > 0 ? 1 : -1;
      [_bridge sendScrollX:x.floatValue y:y.floatValue deltaX:flag.integerValue == 8 ? delta : 0 deltaY:flag.integerValue == 7 ? delta : 0];
    }
    return YES;
  }
  if ([action isEqualToString:@"key"]) {
    NSNumber *code = Number(args, @"code"), *down = Number(args, @"down");
    if (_watchOnly || !code || !down || code.integerValue < 1 || code.integerValue > 255) return NO;
    [_bridge sendWindowsKeyCode:code.unsignedIntegerValue isDown:down.boolValue];
    return YES;
  }
  if ([action isEqualToString:@"text"]) {
    NSString *text = Text(args, @"text");
    if (_watchOnly || !_supportsText || !text.length || [text lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > 16384 || [text containsString:@"\0"]) return NO;
    [_bridge sendCommittedText:text];
    return YES;
  }
  if ([action isEqualToString:@"display"] || [action isEqualToString:@"virtualDisplay"]) {
    if (_watchOnly || _viewOnlyLocked || (_accountTrustOnly && !IsInteractiveForeground())) return NO;
    if ([action isEqualToString:@"display"]) {
      NSNumber *index = Number(args, @"index");
      if (!IsInteger(index) || ![_displays sourceAt:index.integerValue]) return NO;
      NSString *key = Text(args, @"display_key");
      if (key.length && (![[_displays sourceAt:index.integerValue][@"display_key"] isEqual:key] ||
                         ![[_displays snapshot][@"owned_virtual_keys"] containsObject:key])) return NO;
      if (_accountTrustOnly && !key.length) return NO;
      if (key.length && [[_displays sourceAt:index.integerValue][@"is_virtual"] isEqual:@NO]) return NO;
      [self selectDisplay:index.integerValue];
      _awaitingDisplay = NO;
      [self emitSession:[_displays snapshot]];
      return YES;
    }
    if (++_requestID == 0) ++_requestID;
    const uint32_t requestID = _requestID;
    if (![_displays begin:args requestID:requestID]) return NO;
    BOOL create = [args[@"create"] boolValue];
    [self emitSession:[_displays snapshot]];
    [_bridge sendVirtualDisplayCreate:create displayKey:_displays.releaseKey
                                mode:args[@"mode"] requestID:requestID];
    __weak FarlinkMobilePlugin *weakSelf = self;
    __weak FarlinkSessionDisplays *session = _displays;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (create ? 35LL : 17LL) * NSEC_PER_SEC),
                   dispatch_get_main_queue(), ^{
      FarlinkMobilePlugin *plugin = weakSelf;
      if (!plugin || !plugin->_displays || plugin->_displays != session) return;
      NSDictionary *event = [session fail:requestID error:@"virtual_unconfirmed"];
      if (event) [plugin emitSession:event];
    });
    return YES;
  }
  if ([action isEqualToString:@"audio"]) {
    NSNumber *enabled = Number(args, @"enabled");
    if (!enabled) return NO;
    if (enabled.boolValue && !_audioEnabled && ![self enableAudio]) return NO;
    if (!enabled.boolValue) [self stopAudio];
    [_bridge setAudioEnabled:enabled.boolValue];
    [self refreshVideoSubscription];
    return YES;
  }
  if ([action isEqualToString:@"privacy"]) {
    NSNumber *enabled = Number(args, @"enabled");
    if (_watchOnly || !enabled || !_privacyAvailable || NSProcessInfo.processInfo.systemUptime - _privacyTime > 5) return NO;
    [_bridge sendPrivacyCommand:enabled.boolValue lock:NO blockLocalInput:YES requestID:++_requestID];
    return YES;
  }
  return NO;
}
- (void)selectDisplay:(NSInteger)slot {
  [self releaseInput];
  _displays.selected = slot;
  // Equal-size monitors still need a distinct first-frame acknowledgement.
  _width = _height = 0;
  [_texture update:nil];
  [_bridge switchToDisplay:slot];
  [self refreshVideoSubscription];
  [self syncGamepads];
}
- (BOOL)canAcceptDisplayInvite {
  return _bridge && !_attempt && !_connected && _deviceID.length &&
      [_signalStatus isEqualToString:@"connected"] && IsInteractiveForeground();
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveControlActivity:(NSDictionary<NSString *, id> *)activity {
  if (bridge != _bridge || ![_signalStatus isEqualToString:@"connected"]) return;
  if ([activity[@"type"] isEqual:@"account_control_policy_changed"])
    [_channel invokeMethod:@"mobileControlPolicyChanged" arguments:@{}];
  else if ([_deviceID isEqual:activity[@"to"]])
    [_channel invokeMethod:@"mobileControlActivity" arguments:activity];
}

- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveDisplayInvite:(NSDictionary<NSString *, id> *)invite {
  if (bridge != _bridge || ![self canAcceptDisplayInvite] || ![_deviceID isEqual:invite[@"to"]]) return;
  [_channel invokeMethod:@"mobileDisplayInvite" arguments:invite];
}
// These two delegate callbacks belong to the long-lived identity peer only.
// Once a controller starts, identity reconnects must not rewind its progress.
- (void)advanceIdentityProgress {
  if (_attempt && !_connected && [_connectionPhase isEqualToString:@"signaling_identity"] &&
      _deviceID.length && [_signalStatus isEqualToString:@"connected"])
    [self emitSession:@{@"connection_phase": @"signaling"}];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didChangeSignalState:(CrossDeskSignalState)state {
  if (bridge != _bridge) return;
  switch (state) {
    case CrossDeskSignalStateConnecting: _signalStatus = @"connecting"; break;
    case CrossDeskSignalStateConnected: _signalStatus = @"connected"; break;
    case CrossDeskSignalStateReconnecting: _signalStatus = @"reconnecting"; break;
    case CrossDeskSignalStateTLSCertificateError: _signalStatus = @"tls_cert_error"; break;
    case CrossDeskSignalStateClosed: case CrossDeskSignalStateServerClosed: _signalStatus = @"closed"; break;
    default: _signalStatus = @"failed"; break;
  }
  [self emitSignal];
  [self advanceIdentityProgress];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didProvisionIdentity:(NSString *)identity {
  if (bridge != _bridge) return;
  _deviceID = [[identity componentsSeparatedByString:@"@"] firstObject];
  [self emitSignal];
  [self advanceIdentityProgress];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didChangeIdentityStorageError:(BOOL)hasError {
  if (bridge != _bridge || !hasError) return;
  _signalStatus = @"failed";
  [self emitSignal];
  if (_attempt) { [self emitSession:@{@"status": @"failed"}]; [self endSession:NO]; }
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didChangeConnectionState:(CrossDeskConnectionState)state remoteID:(NSString *)remoteID trustReason:(NSString *)trustReason {
  if (bridge != _bridge || !_attempt || (remoteID.length && ![remoteID isEqualToString:_target])) return;
  if (state == CrossDeskConnectionStateConnected) {
    if (_connected) return;
    if (!_accountTrustOnly && _remember && _pendingPassword.length) {
      if (StorePassword(_credentialAccount, _pendingPassword) != errSecSuccess) {
        [self emitSession:@{@"status": @"failed"}]; [self endSession:NO]; return;
      }
    } else if (!_accountTrustOnly && !_remember) {
      OSStatus status = SecItemDelete((__bridge CFDictionaryRef)PasswordQuery(_credentialAccount));
      if (status != errSecSuccess && status != errSecItemNotFound) {
        [self emitSession:@{@"status": @"failed"}]; [self endSession:NO]; return;
      }
    }
    _pendingPassword = nil;
    _connected = YES;
    [self syncGamepads];
    if (!_accountTrustOnly) [self rememberDevice];
    [_bridge setAudioEnabled:[self enableAudio]];
    [self emitSession:@{@"status": @"connected"}];
  } else if (state == CrossDeskConnectionStateConnecting || state == CrossDeskConnectionStateGathering) {
    // A late negotiation callback would otherwise undo 'connected'. A second
    // Connected event is ignored above, so the viewport could remain stuck.
    if (_connected) return;
    NSString *phase = state == CrossDeskConnectionStateGathering ? @"gathering" :
        _traversalMode == CrossDeskTraversalModeRelay ? @"turn_connecting" : @"ice_checking";
    [self emitSession:@{@"status": @"connecting", @"connection_phase": phase}];
  } else {
    BOOL rejected = !_accountTrustOnly && state == CrossDeskConnectionStateIncorrectPassword;
    if (rejected && _credentialAccount) SecItemDelete((__bridge CFDictionaryRef)PasswordQuery(_credentialAccount));
    NSString *status = rejected ? @"failed" : state == CrossDeskConnectionStateClosed ? @"closed" : state == CrossDeskConnectionStateDisconnected ? @"disconnected" : @"failed";
    NSMutableDictionary *values = [@{@"status": status, @"credentialRejected": @(rejected)} mutableCopy];
    if (trustReason.length) {
      values[@"trust_reject_reason"] = trustReason;
      if ([trustReason isEqualToString:@"remote_assistance_disabled"])
        values[@"error"] = @"对方未开启「允许他人远程协助」";
      else if ([trustReason isEqualToString:@"confirmation_denied"])
        values[@"error"] = @"对方拒绝了远程连接请求";
      else if ([trustReason isEqualToString:@"confirmation_timeout"])
        values[@"error"] = @"等待对方确认连接超时";
      else if (_accountTrustOnly)
        values[@"error"] = @"同账号设备信任验证失败";
      else if ([trustReason isEqualToString:@"public_key_not_trusted"])
        values[@"error"] = @"对方未开启同账号免密或当前设备未受信任，请输入访问密码";
      else
        values[@"error"] = @"设备信任验证失败，请输入访问密码";
      values[@"status"] = rejected || !_connected ? @"failed" : @"disconnected";
    } else if (state == CrossDeskConnectionStateIncorrectPassword) {
      values[@"error"] = _accountTrustOnly ? @"同账号设备信任验证失败" : @"远端密码错误";
    }
    [self emitSession:values];
    [self endSession:NO];
  }
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceivePixelBuffer:(CVPixelBufferRef)pixelBuffer width:(NSInteger)width height:(NSInteger)height captureUptime:(NSTimeInterval)captureUptime {
  if (bridge != _bridge || !_attempt || !_connected || !_texture || _awaitingDisplay || _missingDisplayKey) return;
  [_texture update:pixelBuffer];
  [_textures textureFrameAvailable:_textureID];
  if (_width != width || _height != height) {
    _width = width; _height = height;
    if (!_previewScheduled && ![self useWallpaper]) [self refreshPreview];
    [self emitSession:@{@"width": @(width), @"height": @(height),
                        @"frame_display": @(_displays.selected)}];
  }
  _frames++;
  NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  if (std::isfinite(captureUptime) && captureUptime > 0 && now >= captureUptime) {
    _frameLatencyTotal += (now - captureUptime) * 1000;
    _frameLatencySamples++;
  }
  if (now - _frameStart >= 1) {
    NSMutableDictionary *values = [@{@"fps": @((NSInteger)llround(_frames / (now - _frameStart)))} mutableCopy];
    if (_frameLatencySamples) values[@"frame_latency_ms"] = @(_frameLatencyTotal / _frameLatencySamples);
    [self emitSession:values];
    _frameLatencyTotal = 0; _frameLatencySamples = 0;
    _frames = 0; _frameStart = now;
    if (_privacyAvailable && now - _privacyTime > 5) { _privacyAvailable = NO; [self emitSession:@{@"privacyAvailable": @NO}]; }
  }
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveCursorPacket:(NSData *)packet {
  if (bridge != _bridge || !_attempt || !_connected || _missingDisplayKey || ![_displays selectedIsVirtual]) return;
  [_channel invokeMethod:@"mobileCursor" arguments:@{
    @"attempt": _attempt, @"slot": @(_displays.selected),
    @"packet": [FlutterStandardTypedData typedDataWithBytes:packet]
  }];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveVirtualDisplayStatus:(NSDictionary<NSString *, id> *)status {
  if (bridge != _bridge || !_attempt) return;
  NSDictionary *event = [_displays acceptStatus:status];
  if (event) [self emitSession:event];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didFailVirtualDisplayRequest:(uint32_t)requestID {
  if (bridge != _bridge || !_attempt) return;
  NSDictionary *event = [_displays fail:requestID error:@"virtual_rejected"];
  if (event) [self emitSession:event];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveDisplayResolutions:(NSData *)message {
  if (bridge != _bridge || !_attempt) return;
  NSDictionary *envelope = [NSJSONSerialization JSONObjectWithData:message options:0 error:nil];
  if (![envelope isKindOfClass:NSDictionary.class]) return;
  NSString *previous = _missingDisplayKey ?: Text([_displays sourceAt:_displays.selected], @"display_key");
  BOOL owned = previous.length && [[_displays snapshot][@"owned_virtual_keys"] containsObject:previous];
  NSString *pinnedKey = ((_accountTrustOnly && !_awaitingDisplay) ||
                         (owned && ![_displays.releaseKey isEqual:previous])) ? previous : nil;
  NSDictionary *info = envelope[@"host_info"];
  if ([info isKindOfClass:NSDictionary.class]) {
    _videoSubscription = [Number(info, @"supports_deskhub_preview") boolValue] &&
        [Number(info, @"supports_deskhub_resolution") boolValue];
    _videoHighRate = _videoSubscription && [Number(info, @"supports_high_fps") boolValue];
    _maxBitrateMbps = !_videoSubscription ? 0 :
        [Number(info, @"supports_high_bitrate") boolValue] ? 500 : 100;
    NSString *mac = Text(info, @"mac_address");
    if (mac.length) _previewDevice[@"wake_mac"] = mac;
    const auto ticket = [Number(info, @"gamepad_ticket") unsignedLongLongValue];
    if (ticket != _padTicket) {
      [self stopGamepads];
      _padTicket = ticket;
      [self syncGamepads];
    }
    [_displays updateHost:info];
  } else if ([envelope[@"display_resolutions"] isKindOfClass:NSArray.class]) {
    [_displays updateResolutions:envelope[@"display_resolutions"]];
  } else return;
  // A hotplug can reuse a slot or leave stale geometry without a key.
  // Only an ordinary viewer may follow the first remaining stream.
  if (pinnedKey) {
    NSDictionary *source = [_displays sourceAt:_displays.selected];
    NSString *key = Text(source, @"display_key");
    if (!pinnedKey.length || (key.length && ![pinnedKey isEqual:key]) ||
        [source[@"is_virtual"] isEqual:@NO] ||
        ![[_displays snapshot][@"owned_virtual_keys"] containsObject:pinnedKey]) {
      [self endSession:YES];
      return;
    }
    if (!key.length) {
      if (!_missingDisplayKey) {
        [self releaseInput];
        _missingDisplayKey = [pinnedKey copy];
        NSUInteger generation = ++_displayRecoveryGeneration;
        __weak __typeof__(self) weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC),
                       dispatch_get_main_queue(), ^{
          __typeof__(self) strongSelf = weakSelf;
          if (strongSelf && strongSelf->_displayRecoveryGeneration == generation &&
              strongSelf->_missingDisplayKey) [strongSelf endSession:YES];
        });
      }
      return;
    }
    if (_missingDisplayKey) {
      _missingDisplayKey = nil;
      ++_displayRecoveryGeneration;
      [_bridge switchToDisplay:_displays.selected];
      [self syncGamepads];
      [self refreshVideoSubscription];
    }
  } else if (!_accountTrustOnly && !_awaitingDisplay && !_watchOnly && !_viewOnlyLocked &&
             ![_displays sourceAt:_displays.selected] && [_displays sourceAt:_displays.firstSlot]) {
    [self selectDisplay:_displays.firstSlot];
  }
  // didReceiveHostName publishes the combined host and topology event.
  if (!info) [self emitSession:[_displays snapshot]];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveHostName:(NSString *)hostName appVersion:(NSString *)appVersion captureMethod:(NSString *)captureMethod platform:(NSString *)platform displayNames:(NSArray<NSString *> *)displayNames displaySizes:(NSArray<NSValue *> *)displaySizes supportsVideoSettings:(BOOL)supportsVideoSettings supportsTextInput:(BOOL)supportsTextInput {
  if (bridge != _bridge || !_attempt) return;
  if (hostName.length) {
    _previewDevice[@"host_name"] = hostName;
    _previewDevice[@"display_name"] = hostName;
  }
  if (platform.length) _previewDevice[@"platform"] = platform;
  if (_connected && _previewDevice) [self publishPreviews];
  _supportsQuality = supportsVideoSettings;
  const NSInteger slot = _displays.selected;
  const BOOL geometryChanged = slot >= 0 && (NSUInteger)slot < displaySizes.count &&
      ((NSUInteger)slot >= _sourceSizes.count || ![_sourceSizes[slot] isEqual:displaySizes[slot]]);
  _sourceSizes = [displaySizes copy];
  if (geometryChanged) [self refreshVideoSubscription];
  _supportsText = supportsTextInput;
  NSMutableDictionary *values = [[_displays snapshot] mutableCopy];
  [values addEntriesFromDictionary:@{@"platform": platform, @"remote_version": appVersion,
                                     @"capture_method": captureMethod,
                                     @"supportsVideoSettings": @(_supportsQuality),
                                     @"supportsHighFps": @(_videoHighRate),
                                     @"maxFps": @(_videoHighRate ? 144 : 60),
                                     @"supportsResolutionCap": @(_supportsQuality && _videoSubscription),
                                     @"maxCustomBitrateMbps": @(_supportsQuality ? _maxBitrateMbps : 0)}];
  [self emitSession:values];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveHostLifecycle:(NSDictionary<NSString *, id> *)notice {
  if (bridge != _bridge || !_attempt || !_connected) return;
  if ([notice[@"type"] isEqual:@"host_disconnect"]) {
    [self emitSession:@{@"host_update_cancelled": @YES, @"host_disconnected": @YES}];
  } else if (!_accountTrustOnly) {
    _updateFrameArmed = YES;
    [self emitSession:@{@"host_update": notice}];
  }
}

- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveWallpaperPreview:(NSDictionary<NSString *, id> *)preview {
  if (bridge != _bridge || !_attempt || !_previewDevice || !_savePreviews || _wallpaper) return;
  _wallpaper = WallpaperJPEG(preview);
  if ([self useWallpaper]) [self refreshPreview];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveAudioPCM:(NSData *)pcmData {
  if (bridge != _bridge || !_attempt || !_connected || !_audioEnabled || !_audioEngine.isRunning || _queuedAudio >= 80 || pcmData.length % 4) return;
  AVAudioFrameCount count = (AVAudioFrameCount)(pcmData.length / 4);
  AVAudioPCMBuffer *buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:_audioFormat frameCapacity:count];
  if (!buffer || !count) return;
  buffer.frameLength = count;
  const uint8_t *bytes = (const uint8_t *)pcmData.bytes;
  for (AVAudioFrameCount i = 0; i < count; ++i) {
    int16_t stereo[2];
    memcpy(stereo, bytes + i * sizeof(stereo), sizeof(stereo));
    buffer.floatChannelData[0][i] = stereo[0] / 32768.0f;
    buffer.floatChannelData[1][i] = stereo[1] / 32768.0f;
  }
  _queuedAudio++;
  NSUInteger generation = _audioGeneration;
  __weak FarlinkMobilePlugin *weakSelf = self;
  [_audioPlayer scheduleBuffer:buffer completionHandler:^{
    dispatch_async(dispatch_get_main_queue(), ^{
      FarlinkMobilePlugin *owner = weakSelf;
      if (owner && owner->_audioGeneration == generation && owner->_queuedAudio) owner->_queuedAudio--;
    });
  }];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceivePrivacyStatus:(NSData *)data {
  if (bridge != _bridge || !_attempt) return;
  NSDictionary *envelope = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  if (![envelope isKindOfClass:NSDictionary.class]) return;
  NSDictionary *status = envelope[@"privacy_status"];
  if (![status isKindOfClass:NSDictionary.class]) return;
  _privacyTime = NSProcessInfo.processInfo.systemUptime;
  _privacyAvailable = [Number(status, @"supported") boolValue];
  NSInteger state = [Number(status, @"state") integerValue];
  _privacyActive = [Number(status, @"overlay_active") boolValue] || [Number(status, @"remote_paused") boolValue] || state == 2 || state == 3 || state == 4;
  [self emitSession:@{@"privacyAvailable": @(_privacyAvailable), @"privacyActive": @(_privacyActive)}];
}
- (void)emitCodecStats {
  NSMutableDictionary *values = [NSMutableDictionary dictionary];
  NSString *codec = CodecLabel(_localDecoder);
  if (!codec.length) codec = CodecLabel(_remoteEncoder);
  if (codec.length) values[@"codec"] = codec;
  if (_localDecoder.length) {
    values[@"video_decoder"] = _localDecoder;
    values[@"hardware_decoder"] = @(HardwareCodec(_localDecoder));
  }
  if (_remoteEncoder.length) {
    values[@"video_encoder"] = _remoteEncoder;
    values[@"hardware_encoder"] = @(HardwareCodec(_remoteEncoder));
  }
  if (values.count) [self emitSession:values];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didUpdateRemoteVideoEncoder:(NSString *)encoder {
  if (bridge != _bridge || !_attempt) return;
  _remoteEncoder = encoder;
  [self emitCodecStats];
}
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didUpdateNetworkStats:(CrossDeskNetworkStats)stats localDecoder:(NSString *)decoder localEndpoint:(NSString *)localEndpoint remoteEndpoint:(NSString *)remoteEndpoint {
  if (bridge != _bridge || !_attempt) return;
  _localDecoder = decoder;
  [self emitCodecStats];
  NSString *traversal = stats.traversalMode == CrossDeskTraversalModeLan ? @"lan" : stats.traversalMode == CrossDeskTraversalModeDirect ? @"direct" : stats.traversalMode == CrossDeskTraversalModeRelay ? @"relay" : @"unknown";
  // CrossDeskRTCBridge only forwards statistics from the active controller.
  // MiniRTC's initial login report has no route, traffic, endpoints or RTT.
  // The bridge queues Join during controller creation. Neither a LAN peer
  // nor later empty reports during ICE should enter this phase.
  if (!_connected && ([_connectionPhase isEqualToString:@"signaling"] ||
                      [_connectionPhase isEqualToString:@"signaling_identity"]) &&
      stats.traversalMode == CrossDeskTraversalModeUnknown && stats.rttMilliseconds < 0 &&
      !stats.total.inboundBitrate && !stats.total.outboundBitrate &&
      !localEndpoint.length && !remoteEndpoint.length)
    _connectionPhase = @"requesting";
  if (stats.traversalMode != CrossDeskTraversalModeUnknown) {
    _traversalMode = stats.traversalMode;
    NSString *route = stats.traversalMode == CrossDeskTraversalModeRelay ? @"TURN relay" :
        stats.traversalMode == CrossDeskTraversalModeLan ? @"LAN" : @"P2P direct";
    _connectionDetail = remoteEndpoint.length ? [NSString stringWithFormat:@"%@ · %@", route, remoteEndpoint] : route;
    if (!_connected && ([_connectionPhase isEqualToString:@"ice_checking"] ||
                        [_connectionPhase isEqualToString:@"turn_connecting"]))
      _connectionPhase = stats.traversalMode == CrossDeskTraversalModeRelay ? @"turn_connecting" : @"ice_checking";
  }
  [self emitSession:@{@"traversal": traversal, @"rtt_ms": @(stats.rttMilliseconds),
      @"video_bitrate_bps": @(stats.video.inboundBitrate), @"video_loss": @(stats.video.lossRate),
      @"encrypted": @(stats.srtpActive), @"audio_data_encrypted": @(stats.audioDataSrtpActive),
      @"client_ip": EndpointIp(localEndpoint), @"remote_ip": EndpointIp(remoteEndpoint)}];
}
- (void)detachFromEngineForRegistrar:(NSObject<FlutterPluginRegistrar> *)registrar {
  [NSNotificationCenter.defaultCenter removeObserver:self];
  [self endSession:NO];
  _bridge.delegate = nil;
  [_bridge stopNetworking];
  _bridge = nil;
  [_channel setMethodCallHandler:nil];
  _channel = nil;
}
- (void)dealloc { [self stopGamepads]; [NSNotificationCenter.defaultCenter removeObserver:self]; }
@end
