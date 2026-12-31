#import "CrossDeskRTCBridge.h"

#import <CoreMedia/CoreMedia.h>
#import <Security/Security.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <display_stream_id.h>
#include <app_version.h>
#include <file_transfer_format.h>
#include "../../../../libs/controller/include/file_transfer_core.h"
#include "../../../../libs/controller/include/file_transfer_network.h"
#include <gamepad_wire.h>
#include <video_quality_limits.h>
#include <remote_action.h>
#include <mobile_cursor.h>
#include <stream_names.h>
#include "minirtc.h"
#include "../../../../libs/controller/include/mobile_device_trust.h"
#include "../../../../libs/controller/include/mobile_direct_connection.h"

namespace {

using crossdesk::mobile_controller::DeviceTrustIdentity;
using crossdesk::mobile_controller::DirectConnection;
using crossdesk::mobile_controller::MobileDeviceLogin;

using crossdesk::ControlType;
using crossdesk::FileTransferAck;
using crossdesk::KeyFlag;
using crossdesk::MouseFlag;
using crossdesk::RemoteAction;
using crossdesk::ServiceCommandFlag;
using crossdesk::kFileAckMagic;
using crossdesk::kAudioStream;
using crossdesk::kClipboardStream;
using crossdesk::kControlStream;
using crossdesk::kDataStream;
using crossdesk::file_transfer::Session;
using crossdesk::kFileFeedbackStream;
using crossdesk::kFileStream;
using crossdesk::kKeyboardStream;
using crossdesk::kMaxClipboardBytes;
using crossdesk::kMouseStream;

struct IncomingFile {
  std::string name;
  std::string path;
  uint64_t total_size = 0;
  uint64_t received = 0;
  FILE *handle = nullptr;
};

struct OutgoingFile {
  NSURL *scopedURL = nil;
  std::unique_ptr<Session> session;
  std::vector<char> packet;

  ~OutgoingFile() {
    session.reset();  // Close the file before returning the sandbox extension.
    [scopedURL stopAccessingSecurityScopedResource];
  }
};

enum class PeerRole { Identity, Controller };

struct RTCState;
struct CallbackContext {
  __weak CrossDeskRTCBridge *owner = nil;
  PeerRole role = PeerRole::Identity;
  DirectConnection *direct = nullptr;
  RTCState *state = nullptr;
  uint64_t generation = 0;
};

struct PresenceRequest {
  uint64_t generation;
  bool subscription;
};

struct RTCState {
  DirectConnection direct;
  MobileDeviceLogin identity_login_exchange, controller_login_exchange;
  std::unique_ptr<DeviceTrustIdentity> trust;
  MiniRtcPeerPtr *identity_peer = nullptr;
  MiniRtcPeerPtr *controller_peer = nullptr;
  int controller_ip_family = 0;
  MiniRtcTurnMode controller_turn_mode = MiniRtcTurnAutoUdpTcp;
  CallbackContext identity_context;
  CallbackContext controller_context;
  std::string signal_host;
  std::string custom_ca_path;
  int signal_port = 0;
  MiniRtcVideoDegradationPreference video_adaptation_policy =
      MiniRtcVideoDegradationPreference::MaintainResolution;
  bool identity_ready = false;
  std::deque<PresenceRequest> presence_requests;
  bool identity_recovery_attempted = false;
  std::string identity_with_password;
  std::string identity_base;
  std::string controller_login;
  std::string pending_remote_id;
  std::vector<crossdesk::DisplayResolutionPreference> preferred_display_resolutions;
  uint64_t pending_controller_generation = 0;
  std::string pending_password;
  std::string transmission_id;
  std::string log_path;
  std::unordered_map<uint32_t, IncomingFile> incoming_files;
  std::unordered_map<uint32_t, std::shared_ptr<OutgoingFile>> outgoing_files;
  std::shared_ptr<crossdesk::file_transfer::FilePacer> file_pacer =
      std::make_shared<crossdesk::file_transfer::FilePacer>();
  std::unordered_set<NSUInteger> pressed_keys;
  std::unordered_set<int> pressed_buttons;
  bool supports_mouse_side_buttons = false;
  uint64_t gamepad_ticket = 0;
  float pointer_x = 0;
  float pointer_y = 0;
  uint64_t wallpaper_generation = 0;
  uint64_t wallpaper_chunk_id = 0;
  int wallpaper_chunk_w = 0;
  int wallpaper_chunk_h = 0;
  size_t wallpaper_chunk_total = 0;
  size_t wallpaper_chunk_received = 0;
  std::vector<std::string> wallpaper_chunks;
};

char kRTCQueueSpecificKey;

bool IsReusableIdentity(const std::string &identity) {
  const size_t separator = identity.find('@');
  return separator != std::string::npos && separator > 0 &&
         separator + 1 < identity.size();
}

std::string ProvisionedIdentityCredential(const std::string &received,
                                          const std::string &current) {
  // A successful re-login can acknowledge the ID without echoing its password.
  // Retain the credential used to authenticate that same ID.
  if (!IsReusableIdentity(received) && IsReusableIdentity(current) &&
      current.substr(0, current.find('@')) == received) return current;
  return received;
}

NSString *IdentityCredentialAccount(NSString *host, NSInteger port) {
  // Preserve the old server-scoped key so upgrades retain the same identity.
  return [NSString stringWithFormat:@"CrossDeskIdentity.%@.%ld", host, (long)port];
}

NSMutableDictionary *IdentityCredentialQuery(NSString *account) {
  return [@{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: @"cn.crossdesk.mobile.signaling-identity",
    (__bridge id)kSecAttrAccount: account,
    (__bridge id)kSecAttrSynchronizable: @NO,
  } mutableCopy];
}

bool IsReusableIdentityValue(NSString *value) {
  return [value isKindOfClass:NSString.class] && value.UTF8String &&
         IsReusableIdentity(std::string(value.UTF8String));
}

OSStatus SaveIdentityCredential(NSString *account, NSString *value) {
  if (!IsReusableIdentityValue(value)) return errSecParam;
  NSMutableDictionary *query = IdentityCredentialQuery(account);
  NSDictionary *attributes = @{
    (__bridge id)kSecValueData: [value dataUsingEncoding:NSUTF8StringEncoding],
    (__bridge id)kSecAttrAccessible:
        (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
  };
  // Update in place: deleting first could lose a valid credential on failure.
  OSStatus status = SecItemUpdate((__bridge CFDictionaryRef)query,
                                  (__bridge CFDictionaryRef)attributes);
  if (status == errSecItemNotFound) {
    NSMutableDictionary *item = [query mutableCopy];
    [item addEntriesFromDictionary:attributes];
    status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
    if (status == errSecDuplicateItem) {
      status = SecItemUpdate((__bridge CFDictionaryRef)query,
                             (__bridge CFDictionaryRef)attributes);
    }
  }
  if (status == errSecSuccess) {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:account];
  }
  return status;
}

OSStatus LoadIdentityCredential(NSString *account, NSString **value) {
  *value = nil;
  NSMutableDictionary *query = IdentityCredentialQuery(account);
  query[(__bridge id)kSecReturnData] = @YES;
  query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
  CFTypeRef result = nullptr;
  OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
  id object = CFBridgingRelease(result);
  NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
  if (status == errSecSuccess) {
    NSString *stored = [object isKindOfClass:NSData.class]
        ? [[NSString alloc] initWithData:object encoding:NSUTF8StringEncoding] : nil;
    if (!IsReusableIdentityValue(stored)) return errSecDecode;
    *value = stored;
    // A Keychain value wins over a stale copy left by an interrupted migration.
    [defaults removeObjectForKey:account];
    return errSecSuccess;
  }
  if (status != errSecItemNotFound) return status;

  NSString *legacy = [defaults objectForKey:account];
  if (!legacy) return errSecItemNotFound;
  if (!IsReusableIdentityValue(legacy)) {
    // Older passwordless IDs cannot authenticate on a subsequent app launch.
    [defaults removeObjectForKey:account];
    return errSecItemNotFound;
  }
  status = SaveIdentityCredential(account, legacy);
  if (status == errSecSuccess) *value = legacy;
  return status;
}

OSStatus MigrateLegacyIdentityCredentials() {
  OSStatus first_error = errSecSuccess;
  for (NSString *key in NSUserDefaults.standardUserDefaults.dictionaryRepresentation) {
    if (![key hasPrefix:@"CrossDeskIdentity."]) continue;
    NSString *unused = nil;
    OSStatus status = LoadIdentityCredential(key, &unused);
    if (status != errSecSuccess && status != errSecItemNotFound &&
        first_error == errSecSuccess) first_error = status;
  }
  return first_error;
}

OSStatus RemoveIdentityCredential(NSString *account) {
  OSStatus status = SecItemDelete((__bridge CFDictionaryRef)IdentityCredentialQuery(account));
  if (status == errSecSuccess || status == errSecItemNotFound) {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:account];
    return errSecSuccess;
  }
  return status;
}

std::unique_ptr<DeviceTrustIdentity> LoadDeviceTrustIdentity() {
  // Pairing export and all bridges share one installation-wide Keychain item.
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  NSDictionary *query = @{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: @"cn.crossdesk.mobile.device-trust",
    (__bridge id)kSecAttrAccount: @"v1",
    (__bridge id)kSecAttrSynchronizable: @NO,
  };
  for (int attempt = 0; attempt < 2; ++attempt) {
    NSMutableDictionary *read = [query mutableCopy];
    read[(__bridge id)kSecReturnData] = @YES;
    read[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
    CFTypeRef result = nullptr;
    OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)read, &result);
    id object = CFBridgingRelease(result);
    std::string seed;
    struct Clean { std::string& value; ~Clean() { DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    if (status == errSecSuccess && [object isKindOfClass:NSData.class]) {
      NSData *data = object;
      seed.assign(static_cast<const char *>(data.bytes), data.length);
    } else if (status == errSecItemNotFound &&
        ![NSUserDefaults.standardUserDefaults boolForKey:@"CrossDeskDeviceTrustInitialized.v1"]) {
      seed = DeviceTrustIdentity::GeneratePrivateKey();
      NSMutableDictionary *item = [query mutableCopy];
      item[(__bridge id)kSecValueData] = [NSData dataWithBytes:seed.data() length:seed.size()];
      item[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly;
      status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
      if (status == errSecDuplicateItem) continue;
      if (status != errSecSuccess) throw std::runtime_error("Device signing identity save failed");
    } else {
      throw std::runtime_error("Device signing identity unavailable");
    }
    auto identity = std::make_unique<DeviceTrustIdentity>(seed);
    [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"CrossDeskDeviceTrustInitialized.v1"];
    return identity;
  }
  throw std::runtime_error("Device signing identity unavailable");
}

void CopyCString(char *destination, size_t capacity,
                 const std::string &source) {
  if (!destination || capacity == 0) return;
  std::strncpy(destination, source.c_str(), capacity - 1);
  destination[capacity - 1] = '\0';
}

std::string BaseIdentity(const std::string &identity) {
  const size_t separator = identity.find('@');
  return separator == std::string::npos ? identity
                                        : identity.substr(0, separator);
}

std::string MouseJSON(float x, float y, int wheel, int flag) {
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m = {std::clamp(x, 0.0f, 1.0f), std::clamp(y, 0.0f, 1.0f),
              wheel, static_cast<MouseFlag>(flag)};
  if (flag == static_cast<int>(MouseFlag::wheel_vertical) ||
      flag == static_cast<int>(MouseFlag::wheel_horizontal)) {
    action.m.position = crossdesk::MousePosition::current;
  }
  return action.to_json();
}

std::string KeyJSON(NSUInteger key_code, bool is_down) {
  RemoteAction action{};
  action.type = ControlType::keyboard;
  action.k = {static_cast<std::size_t>(key_code), 0, false,
              is_down ? KeyFlag::key_down : KeyFlag::key_up};
  return action.to_json();
}

struct KeyMapping {
  NSUInteger key_code = 0;
  bool shift = false;
  bool valid = false;
};

KeyMapping MapASCII(unsigned char character) {
  if (character >= 'a' && character <= 'z') {
    return {static_cast<NSUInteger>(character - 'a' + 'A'), false, true};
  }
  if (character >= 'A' && character <= 'Z') {
    return {static_cast<NSUInteger>(character), true, true};
  }
  if (character >= '0' && character <= '9') {
    return {static_cast<NSUInteger>(character), false, true};
  }
  switch (character) {
    case ' ': return {0x20, false, true};
    case '\n': return {0x0D, false, true};
    case '\t': return {0x09, false, true};
    case '-': return {0xBD, false, true};
    case '_': return {0xBD, true, true};
    case '=': return {0xBB, false, true};
    case '+': return {0xBB, true, true};
    case '[': return {0xDB, false, true};
    case '{': return {0xDB, true, true};
    case ']': return {0xDD, false, true};
    case '}': return {0xDD, true, true};
    case '\\': return {0xDC, false, true};
    case '|': return {0xDC, true, true};
    case ';': return {0xBA, false, true};
    case ':': return {0xBA, true, true};
    case '\'': return {0xDE, false, true};
    case '"': return {0xDE, true, true};
    case ',': return {0xBC, false, true};
    case '<': return {0xBC, true, true};
    case '.': return {0xBE, false, true};
    case '>': return {0xBE, true, true};
    case '/': return {0xBF, false, true};
    case '?': return {0xBF, true, true};
    case '`': return {0xC0, false, true};
    case '~': return {0xC0, true, true};
    case '!': return {'1', true, true};
    case '@': return {'2', true, true};
    case '#': return {'3', true, true};
    case '$': return {'4', true, true};
    case '%': return {'5', true, true};
    case '^': return {'6', true, true};
    case '&': return {'7', true, true};
    case '*': return {'8', true, true};
    case '(': return {'9', true, true};
    case ')': return {'0', true, true};
    default: return {};
  }
}

NSDictionary *VerifiedDisplayInvitePayload(NSData *payload, const RTCState &state) {
  const auto *bytes = static_cast<const char *>(payload.bytes);
  const auto verified = state.trust->VerifyDisplayInvite(
      std::string_view(bytes, payload.length), state.identity_base);
  if (!verified) return nil;
  NSData *body = [NSData dataWithBytes:verified->data() length:verified->size()];
  return [NSJSONSerialization JSONObjectWithData:body options:0 error:nil];
}

void DispatchMain(dispatch_block_t block) {
  if ([NSThread isMainThread]) {
    block();
  } else {
    dispatch_async(dispatch_get_main_queue(), block);
  }
}

}  // namespace

@interface CrossDeskRTCBridge ()
- (void)handleSignalState:(CrossDeskSignalState)state
                     role:(PeerRole)role
               generation:(uint64_t)generation;
- (void)handleSignalMessage:(const char *)message
                       size:(size_t)size
                       role:(PeerRole)role
                 generation:(uint64_t)generation;
- (void)handleProvisionedIdentity:(const std::string &)identity
                       generation:(uint64_t)generation;
- (void)handleConnectionState:(CrossDeskConnectionState)state
                      remoteID:(const std::string &)remoteID
                    generation:(uint64_t)generation;
- (BOOL)isControllerGenerationActive:(uint64_t)generation;
- (BOOL)isControllerGenerationCurrent:(uint64_t)generation;
- (void)handleVideoFrame:(const MiniRtcVideoFrame *)frame
                sourceID:(const char *)sourceID
            sourceIDSize:(size_t)sourceIDSize;
- (void)enqueueVideoPixelBuffer:(CVPixelBufferRef)pixelBuffer
                           width:(NSInteger)width
                          height:(NSInteger)height
                   captureUptime:(NSTimeInterval)captureUptime
                      generation:(uint64_t)generation;
- (void)resetVideoDelivery;
- (void)notifyVideoSettings:(crossdesk::VideoSettings)settings
                generation:(uint64_t)generation;
- (void)handleAudio:(const char *)data size:(size_t)size generation:(uint64_t)generation;
- (void)handleData:(const char *)data
              size:(size_t)size
          sourceID:(const char *)sourceID
      sourceIDSize:(size_t)sourceIDSize
        generation:(uint64_t)generation;
- (void)handleStats:(const MiniRtcNetTrafficStats *)stats
               mode:(MiniRtcTraversalMode)mode
         generation:(uint64_t)generation;
- (void)sendMessage:(const std::string &)message
            reliable:(BOOL)reliable
              stream:(const char *)stream;
- (void)createIdentityPeer;
- (void)createControllerPeer;
- (void)destroyIdentityPeer;
- (void)reportIdentityStorageStatus:(OSStatus)status;
- (void)destroyControllerPeer;
- (void)releaseInputOnRTCQueue;
@end

namespace {

void OnVideoFrame(const MiniRtcVideoFrame *frame, const char *, size_t,
                  const char *source_id, size_t source_id_size,
                  void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller && frame &&
      [owner isControllerGenerationActive:context->generation]) {
    [owner handleVideoFrame:frame
                   sourceID:source_id
               sourceIDSize:source_id_size];
  }
}

void OnAudioBuffer(const char *data, size_t size, const char *, size_t,
                   const char *, size_t, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller && data && size > 0 &&
      [owner isControllerGenerationActive:context->generation]) {
    [owner handleAudio:data size:size generation:context->generation];
  }
}

void OnDataBuffer(const char *data, size_t size, const char *, size_t,
                  const char *source_id, size_t source_id_size,
                  void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller &&
      [owner isControllerGenerationActive:context->generation]) {
    [owner handleData:data
                 size:size
             sourceID:source_id
         sourceIDSize:source_id_size
           generation:context->generation];
  }
}

void OnSignalState(MiniRtcSignalStatus status, const char *, size_t, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner &&
      (context->role == PeerRole::Identity ||
       [owner isControllerGenerationActive:context->generation])) {
    [owner handleSignalState:static_cast<CrossDeskSignalState>(status)
                        role:context->role
                  generation:context->generation];
  }
}

int OnSignalExchange(MiniRtcSignalExchangeStage stage, const char *message, size_t size,
                     char *response, size_t capacity, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (!owner || !context->state || !message ||
      (context->role == PeerRole::Controller &&
       ![owner isControllerGenerationActive:context->generation])) return -1;
  auto *state = context->state;
  auto &exchange = context->role == PeerRole::Controller
                       ? state->controller_login_exchange : state->identity_login_exchange;
  return exchange.Exchange(stage, std::string_view(message, size), state->trust.get(),
                           response, capacity);
}

void OnSignalMessage(const char *message, size_t size, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && message && size > 0) {
    [owner handleSignalMessage:message size:size role:context->role
                     generation:context->generation];
  }
}

void OnConnectionState(MiniRtcConnectionStatus status, const char *remote_id,
                       size_t remote_id_size, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (!owner || context->role != PeerRole::Controller ||
      ![owner isControllerGenerationActive:context->generation]) {
    return;
  }
  if (context->direct && context->direct->Status(status)) return;
  const std::string identifier(remote_id ? remote_id : "", remote_id_size);
  [owner handleConnectionState:static_cast<CrossDeskConnectionState>(status)
                       remoteID:identifier
                     generation:context->generation];
}

void OnNetworkStats(const char *peer_id, size_t peer_id_size,
                    MiniRtcTraversalMode mode, const MiniRtcNetTrafficStats *stats,
                    const char *, size_t, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (!owner) return;
  if (context->role == PeerRole::Identity && mode == MiniRtcTraversalMode::MiniRtcTraversalUnknown &&
      peer_id && peer_id_size > 0) {
    [owner handleProvisionedIdentity:std::string(peer_id, peer_id_size)
                           generation:context->generation];
  } else if (context->role == PeerRole::Controller && stats &&
             [owner isControllerGenerationActive:context->generation]) {
    [owner handleStats:stats mode:mode generation:context->generation];
  }
}

MiniRtcParams MakeParams(const RTCState &state, const std::string &user_id,
                  CallbackContext *context) {
  MiniRtcParams params{};
  params.use_cfg_file = false;
  CopyCString(params.signal_server_ip, sizeof(params.signal_server_ip),
              state.signal_host);
  params.signal_server_port = state.signal_port;
  params.signal_server_ca_cert_path = state.custom_ca_path.empty() ? nullptr : state.custom_ca_path.c_str();
  CopyCString(params.log_path, sizeof(params.log_path), state.log_path);
  // iOS H.264 is provided exclusively by VideoToolbox.
  params.hardware_acceleration = true;
  params.native_video_output = true;
  params.av1_encoding = false;
  params.turn_mode = MiniRtcTurnMode::MiniRtcTurnAutoUdpTcp;
  params.enable_srtp = true;
  params.video_content_type = MiniRtcVideoContentType::ScreenContent;
  params.video_quality = MiniRtcVideoQuality::MiniRtcVideoQualityHigh;
  params.video_frame_rate = 60;
  params.video_degradation_preference = state.video_adaptation_policy;
  params.on_receive_video_buffer = nullptr;
  params.on_receive_audio_buffer = OnAudioBuffer;
  params.on_receive_data_buffer = OnDataBuffer;
  params.on_receive_video_frame = OnVideoFrame;
  params.on_signal_status = OnSignalState;
  params.on_signal_message = OnSignalMessage;
  params.on_signal_exchange = OnSignalExchange;
  params.on_connection_status = OnConnectionState;
  params.on_net_status_report = OnNetworkStats;
  params.user_id = user_id.c_str();
  params.user_data = context;
  return params;
}

}  // namespace

@implementation CrossDeskRTCBridge {
  std::unique_ptr<RTCState> _state;
  dispatch_queue_t _rtcQueue;
  dispatch_queue_t _fileQueue;
  CVPixelBufferPoolRef _videoPool;
  size_t _videoPoolWidth;
  size_t _videoPoolHeight;
  std::mutex _videoPoolMutex;
  std::mutex _pendingCursorMutex;
  crossdesk::mobile_cursor::Position _pendingCursor;
  uint64_t _pendingCursorGeneration;
  std::mutex _pendingVideoMutex;
  CVPixelBufferRef _pendingVideoBuffer;
  NSInteger _pendingVideoWidth;
  NSInteger _pendingVideoHeight;
  NSTimeInterval _pendingVideoCaptureUptime;
  bool _videoDeliveryScheduled;
  std::atomic<uint64_t> _videoDeliveryGeneration;
  std::mutex _fileMutex;
  std::atomic<int> _selectedDisplay;
  std::atomic<uint64_t> _receivedVideoFrames;
  std::atomic<uint64_t> _controllerGenerationCounter;
  std::atomic<uint64_t> _activeControllerGeneration;
  std::atomic<uint64_t> _identityGeneration;
  std::atomic<uint64_t> _signalGeneration;
  std::atomic<uint64_t> _presenceGeneration;
  std::atomic<uint64_t> _networkingGeneration;
  std::atomic<bool> _watchOnly;
}

+ (NSString *)appVersion {
  NSBundle *bundle = NSBundle.mainBundle;
  NSString *release = [bundle objectForInfoDictionaryKey:@"FarlinkReleaseVersion"];
  return release.length ? release : ([bundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"");
}

+ (nullable NSString *)directEndpoint:(NSString *)input {
  const auto endpoint = DirectConnection::Endpoint(input.UTF8String ?: "");
  return endpoint.empty() ? nil : [NSString stringWithUTF8String:endpoint.c_str()];
}

+ (nullable NSDictionary<NSString *, NSString *> *)deviceTrustInfoForDeviceID:(NSString *)deviceID {
  try {
    auto trust = LoadDeviceTrustIdentity();
    auto pairing = trust->PairingInfo(BaseIdentity(deviceID.UTF8String ?: ""), "CrossDesk iOS");
    return @{@"pairing": [NSString stringWithUTF8String:pairing.c_str()],
             @"fingerprint": [NSString stringWithUTF8String:trust->Fingerprint().c_str()]};
  } catch (const std::exception&) { return nil; }
}

+ (NSDictionary<NSString *, id> *)signAccountBindForUsername:(NSString *)username
                                                 deviceID:(NSString *)deviceID
                                                timestamp:(int64_t)timestamp {
  try {
    auto trust = LoadDeviceTrustIdentity();
    const auto proof = trust->SignAccountBind(
        std::string_view(username.UTF8String ?: "", [username lengthOfBytesUsingEncoding:NSUTF8StringEncoding]),
        std::string_view(deviceID.UTF8String ?: "", [deviceID lengthOfBytesUsingEncoding:NSUTF8StringEncoding]),
        timestamp);
    NSData *data = [NSData dataWithBytes:proof.data() length:proof.size()];
    return [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  } catch (const std::invalid_argument&) {
    return @{ @"ok": @NO, @"error": @"invalid_arguments" };
  } catch (const std::exception&) {
    return @{ @"ok": @NO, @"error": @"signing_unavailable" };
  }
}

- (instancetype)init {
  self = [super init];
  if (self) {
    _state = std::make_unique<RTCState>();
    _state->identity_context.owner = self;
    _state->identity_context.role = PeerRole::Identity;
    _state->identity_context.state = _state.get();
    _state->controller_context.owner = self;
    _state->controller_context.role = PeerRole::Controller;
    _state->controller_context.state = _state.get();
    _state->controller_context.direct = &_state->direct;
    _fileQueue = dispatch_queue_create("cn.crossdesk.mobile.files", DISPATCH_QUEUE_SERIAL);
    _rtcQueue = dispatch_queue_create("cn.crossdesk.mobile.minirtc",
                                      DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(_rtcQueue, &kRTCQueueSpecificKey,
                                _state.get(), nullptr);
    _videoPool = nullptr;
    _videoPoolWidth = 0;
    _videoPoolHeight = 0;
    _pendingVideoBuffer = nullptr;
    _pendingVideoWidth = 0;
    _pendingVideoHeight = 0;
    _pendingVideoCaptureUptime = 0;
    _videoDeliveryScheduled = false;
    _videoDeliveryGeneration = 0;
    _selectedDisplay.store(0);
    _receivedVideoFrames.store(0);
    _controllerGenerationCounter.store(0);
    _activeControllerGeneration.store(0);
    _identityGeneration.store(0);
    _signalGeneration.store(0);
    _presenceGeneration.store(0);
    _networkingGeneration.store(0);
    _watchOnly.store(false);
  }
  return self;
}

- (void)dealloc {
  _activeControllerGeneration.store(0);
  _state->identity_context.owner = nil;
  _state->controller_context.owner = nil;
  if (dispatch_get_specific(&kRTCQueueSpecificKey) == _state.get()) {
    [self destroyControllerPeer];
    [self destroyIdentityPeer];
  } else {
    dispatch_sync(_rtcQueue, ^{
      [self destroyControllerPeer];
      [self destroyIdentityPeer];
    });
  }
  [self resetVideoDelivery];
  std::lock_guard<std::mutex> lock(_videoPoolMutex);
  if (_videoPool) {
    CVPixelBufferPoolRelease(_videoPool);
    _videoPool = nullptr;
  }
}

+ (NSString *)inspectServerCertificateForHost:(NSString *)host
                                       port:(NSInteger)port
                               customCAPath:(NSString *)caPath {
  std::unique_ptr<char, decltype(&MiniRtcFreeString)> inspection(
      MiniRtcInspectServerCertificate(host.UTF8String, static_cast<int>(port),
          caPath.length ? caPath.fileSystemRepresentation : nullptr, 10000), MiniRtcFreeString);
  return inspection ? [NSString stringWithUTF8String:inspection.get()] : @"";
}

- (void)configureWithSignalHost:(NSString *)host
                     signalPort:(NSInteger)signalPort {
  [self configureWithSignalHost:host signalPort:signalPort customCAPath:nil];
}

- (void)configureWithSignalHost:(NSString *)host
                     signalPort:(NSInteger)signalPort
                   customCAPath:(NSString *)caPath {
  const std::string custom_ca_path = caPath.length ? caPath.fileSystemRepresentation : "";
  NSString *trimmed = [host stringByTrimmingCharactersInSet:
                                NSCharacterSet.whitespaceAndNewlineCharacterSet];
  const char *host_c_string = trimmed.UTF8String;
  const std::string host_value = host_c_string ? host_c_string : "";
  if ((!host_value.empty() && (signalPort <= 0 || signalPort > 65535)) ||
      (host_value.empty() && signalPort != 0)) return;

  NSString *cache = NSSearchPathForDirectoriesInDomains(
                        NSCachesDirectory, NSUserDomainMask, YES)
                        .firstObject;
  NSString *logDirectory = [cache stringByAppendingPathComponent:
                                     @"CrossDeskMobile/MiniRTC"];
  [[NSFileManager defaultManager] createDirectoryAtPath:logDirectory
                           withIntermediateDirectories:YES
                                            attributes:nil
                                                 error:nil];
  const char *log_c_string = logDirectory.UTF8String;
  const std::string log_path = log_c_string ? log_c_string : "logs";

  const uint64_t networking_generation = _networkingGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (networking_generation != self->_networkingGeneration.load()) return;
    const bool unchanged = self->_state->signal_host == host_value &&
                           self->_state->signal_port == signalPort &&
                           self->_state->custom_ca_path == custom_ca_path &&
                           self->_state->identity_peer != nullptr;
    const OSStatus migration_status = MigrateLegacyIdentityCredentials();
    [self reportIdentityStorageStatus:migration_status];
    if (unchanged) {
      if (IsReusableIdentity(self->_state->identity_with_password)) {
        NSString *value = [NSString stringWithUTF8String:self->_state->identity_with_password.c_str()];
        [self reportIdentityStorageStatus:SaveIdentityCredential(
            IdentityCredentialAccount(trimmed, signalPort), value)];
      }
      return;
    }

    [self destroyControllerPeer];
    [self destroyIdentityPeer];
    self->_state->signal_host = host_value;
    self->_state->signal_port = static_cast<int>(signalPort);
    self->_state->custom_ca_path = custom_ca_path;
    self->_state->log_path = log_path;
    self->_state->identity_ready = false;
    self->_state->identity_recovery_attempted = false;
    self->_state->identity_with_password.clear();
    self->_state->identity_base.clear();

    try {
      self->_state->trust = LoadDeviceTrustIdentity();
    } catch (const std::exception&) {
      [self reportIdentityStorageStatus:errSecDecode];
      [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                        role:PeerRole::Identity generation:self->_identityGeneration.load()];
      return;
    }
    // Farlink intentionally has no public default server; LAN still needs trust.
    if (host_value.empty()) return;

    NSString *cached = nil;
    OSStatus load_status = LoadIdentityCredential(
        IdentityCredentialAccount(trimmed, signalPort), &cached);
    if (load_status == errSecSuccess) {
      self->_state->identity_with_password = cached.UTF8String;
      self->_state->identity_base = BaseIdentity(self->_state->identity_with_password);
    } else if (load_status != errSecItemNotFound) {
      [self reportIdentityStorageStatus:load_status];
      // Locked/unavailable Keychain is not the same as a missing identity.
      [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                         role:PeerRole::Identity
                   generation:self->_identityGeneration.load()];
      return;
    }
    [self createIdentityPeer];
    if (load_status == errSecSuccess) {
      NSString *identifier = [NSString stringWithUTF8String:self->_state->identity_base.c_str()];
      const uint64_t identity_generation = self->_identityGeneration.load();
      DispatchMain(^{
        if (networking_generation != self->_networkingGeneration.load() ||
            identity_generation != self->_identityGeneration.load()) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didProvisionIdentity:)]) {
          [delegate rtcBridge:self didProvisionIdentity:identifier];
        }
      });
    }
  });
}

- (void)setVideoAdaptationPolicy:(CrossDeskVideoAdaptationPolicy)policy {
  dispatch_async(_rtcQueue, ^{
    switch (policy) {
      case CrossDeskVideoAdaptationPolicyFrameRatePriority:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreference::MaintainFrameRate;
        break;
      case CrossDeskVideoAdaptationPolicyBalanced:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreference::Balanced;
        break;
      case CrossDeskVideoAdaptationPolicyQualityPriority:
      default:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreference::MaintainResolution;
        break;
    }
  });
}

- (void)disconnectDeviceControls:(NSDictionary<NSString *, id> *)request
                      completion:(void (^)(BOOL sent))completion {
  if (![NSJSONSerialization isValidJSONObject:request]) { completion(NO); return; }
  NSData *payload = [NSJSONSerialization dataWithJSONObject:request options:0 error:nil];
  if (!payload.length || payload.length > 4096) { completion(NO); return; }
  const uint64_t generation = _identityGeneration.load();
  const uint64_t signal = _signalGeneration.load();
  dispatch_async(_rtcQueue, ^{
    const auto &state = *self->_state;
    BOOL sent = NO;
    if (generation == self->_identityGeneration.load() && signal == self->_signalGeneration.load() &&
        state.identity_ready && state.identity_peer && state.trust && !state.identity_base.empty()) {
      const auto data = state.trust->SignControlDisconnect(
          std::string_view(static_cast<const char *>(payload.bytes), payload.length), state.identity_base);
      sent = !data.empty() && MiniRtcSendSignalMessage(state.identity_peer, data.data(), data.size()) == 0;
    }
    DispatchMain(^{ completion(sent); });
  });
}

- (void)invalidatePresence {
  _presenceGeneration.fetch_add(1);
}

- (void)setControllerIPFamily:(NSInteger)family mode:(NSString *)mode {
  if (family != 0 && family != 4 && family != 6) return;
  const auto turn = [mode isEqualToString:@"relay"] ? MiniRtcTurnForceUdp :
      ([mode isEqualToString:@"p2p"] || [mode isEqualToString:@"direct"])
          ? MiniRtcTurnDisabled : MiniRtcTurnAutoUdpTcp;
  dispatch_async(_rtcQueue, ^{
    self->_state->controller_ip_family = static_cast<int>(family);
    self->_state->controller_turn_mode = turn;
  });
}

- (void)sendVideoSubscription:(NSInteger)preset
                    frameRate:(NSInteger)fps
                      bitrate:(NSInteger)bitrate
                  customWidth:(NSInteger)width
                 customHeight:(NSInteger)height
                   sourceSize:(CGSize)source
                     highRate:(BOOL)highRate
                        audio:(BOOL)audio
                    requestID:(uint32_t)requestID {
  if (preset < 0 || preset >= crossdesk::kVideoQualityPresetCount ||
      fps < 15 || fps > 240 || bitrate < 0 || bitrate > 500000000 ||
      width < 0 || width > 16384 || height < 0 || height > 16384) return;
  const auto message = crossdesk::BuildViewerSubscription(
      {int(preset), int(fps), int(bitrate), int(width), int(height),
       int(source.width), int(source.height), bool(highRate), bool(audio), _watchOnly.load()},
      requestID);
  if (!message.empty()) [self sendMessage:message reliable:YES stream:kControlStream];
}

- (void)sendVideoSettingsWithQuality:(NSInteger)quality
                          frameRate:(NSInteger)frameRate
                         preference:(NSInteger)preference
                          requestID:(uint32_t)requestID {
  if (quality < 0 || quality > 2 || (frameRate != 30 && frameRate != 60) ||
      preference < 0 || preference > 2) return;
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    RemoteAction action{};
    action.type = ControlType::video_settings;
    action.vs = {static_cast<int>(quality), static_cast<int>(frameRate),
                 static_cast<int>(preference), requestID, false};
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                              message.size(), kControlStream) != 0) {
      [self notifyVideoSettings:action.vs generation:generation];
    }
  });
}

- (void)sendDisplayResolution:(NSInteger)displayID
                  displayKey:(NSString *)displayKey
                       width:(NSInteger)width
                      height:(NSInteger)height
                   requestID:(uint32_t)requestID {
  if (displayID < 0 || displayID >= crossdesk::kMaxResolutionDisplays ||
      width <= 0 || width > 32768 || height <= 0 || height > 32768 || !requestID) return;
  NSString *key = [displayKey copy];
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    RemoteAction action{};
    action.type = ControlType::display_resolution;
    action.resolution_change = {int(displayID), key.UTF8String ?: "",
                                {int(width), int(height)}, requestID, false};
    const auto message = action.to_json();
    if (message.empty() || MiniRtcSendReliableDataFrame(self->_state->controller_peer,
            message.data(), message.size(), kControlStream) != 0) {
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didFailDisplayResolutionRequest:)])
          [delegate rtcBridge:self didFailDisplayResolutionRequest:requestID];
      });
    }
  });
}

- (void)notifyVideoSettings:(crossdesk::VideoSettings)settings
                generation:(uint64_t)generation {
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didReceiveVideoSettingsQuality:frameRate:
                                preference:requestID:accepted:)]) {
      [delegate rtcBridge:self
          didReceiveVideoSettingsQuality:settings.quality
                              frameRate:settings.frame_rate
                             preference:settings.preference
                              requestID:settings.request_id
                               accepted:settings.accepted];
    }
  });
}

- (void)requestPresenceForRemoteIDs:(NSArray<NSString *> *)remoteIDs
                         subscribe:(BOOL)subscribe {
  NSArray<NSString *> *owned_ids = [remoteIDs copy];
  const uint64_t generation = _presenceGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_presenceGeneration.load() ||
        !self->_state->identity_peer || !self->_state->identity_ready ||
        self->_state->identity_base.empty()) {
      return;
    }

    NSMutableArray<NSString *> *devices =
        [NSMutableArray arrayWithCapacity:owned_ids.count];
    for (NSString *remote_id in owned_ids) {
      if (![remote_id isKindOfClass:NSString.class]) continue;
      NSString *trimmed = [remote_id
          stringByTrimmingCharactersInSet:
              NSCharacterSet.whitespaceAndNewlineCharacterSet];
      if (trimmed.length > 0) [devices addObject:trimmed];
    }
    NSString *user_id = [NSString
        stringWithUTF8String:self->_state->identity_base.c_str()];
    NSDictionary *request = @{
      @"type" : @"recent_connections_presence",
      @"user_id" : user_id ?: @"",
      @"devices" : devices,
      @"subscribe" : @(subscribe),
    };
    NSData *payload = [NSJSONSerialization dataWithJSONObject:request
                                                      options:0
                                                        error:nil];
    if (!payload) return;
    if (MiniRtcSendSignalMessage(self->_state->identity_peer,
                           static_cast<const char *>(payload.bytes),
                           payload.length) == 0) {
      // Both old and new servers return snapshots in request order. Retain the
      // epoch so a pre-foreground response cannot satisfy a fresh query.
      self->_state->presence_requests.push_back({generation, bool(subscribe)});
    }
  });
}

- (void)connectToRemoteID:(NSString *)remoteID password:(NSString *)password
      displayResolutions:(NSData *)displayResolutions {
  std::vector<crossdesk::DisplayResolutionPreference> preferences;
  if (displayResolutions.length > 0 && displayResolutions.length <= 65536) {
    const auto *bytes = static_cast<const char *>(displayResolutions.bytes);
    crossdesk::ParseDisplayResolutionPreferences(
        std::string(bytes, displayResolutions.length), preferences);
  }
  NSString *cleanID = [remoteID
      stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  const char *identifier_c_string = cleanID.UTF8String;
  const char *password_c_string = password.UTF8String;
  const std::string identifier =
      identifier_c_string ? identifier_c_string : "";
  const std::string password_value =
      password_c_string ? password_c_string : "";
  if (identifier.empty()) return;

  // Invalidate queued callbacks immediately, before asynchronous teardown. A
  // canceled attempt for the same remote must not close a newly started one.
  const uint64_t generation = _controllerGenerationCounter.fetch_add(1) + 1;
  _activeControllerGeneration.store(0);
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_controllerGenerationCounter.load()) return;
    self->_state->pending_remote_id = identifier;
    self->_state->preferred_display_resolutions = preferences;
    self->_state->pending_controller_generation = generation;
    self->_state->pending_password = password_value;
    [self destroyControllerPeer];
    if (identifier.find(':') != std::string::npos ||
        (self->_state->identity_ready && !self->_state->identity_base.empty())) {
      [self createControllerPeer];
    }
  });
}

- (void)connectToTrustedRemoteID:(NSString *)remoteID {
  const std::string identifier = remoteID.UTF8String ?: "";
  const uint64_t signal = _signalGeneration.load();
  const uint64_t identity = _identityGeneration.load();
  const uint64_t previous = _controllerGenerationCounter.load();
  dispatch_async(_rtcQueue, ^{
    if (previous != self->_controllerGenerationCounter.load()) return;
    auto &state = *self->_state;
    if (state.controller_peer || !state.pending_remote_id.empty()) return;
    // A disconnect or manual connect queued since admission wins.
    uint64_t expected = previous;
    const uint64_t generation = previous + 1;
    if (!self->_controllerGenerationCounter.compare_exchange_strong(expected, generation)) return;
    if (identifier.empty() || identifier.find_first_of(":@") != std::string::npos ||
        identifier.size() != [remoteID lengthOfBytesUsingEncoding:NSUTF8StringEncoding] ||
        signal != self->_signalGeneration.load() || identity != self->_identityGeneration.load() ||
        !state.identity_ready || !state.identity_peer || state.identity_base.empty() ||
        state.identity_base == identifier || !state.trust) {
      [self handleConnectionState:CrossDeskConnectionStateFailed remoteID:identifier generation:generation];
      return;
    }
    state.pending_remote_id = identifier;
    state.pending_password.clear();
    state.preferred_display_resolutions.clear();
    state.pending_controller_generation = generation;
    [self createControllerPeer];
    // Never retry an invitation when a later identity login succeeds.
    state.pending_remote_id.clear();
  });
}

- (void)disconnect {
  _controllerGenerationCounter.fetch_add(1);
  _activeControllerGeneration.store(0);
  dispatch_async(_rtcQueue, ^{
    self->_state->pending_remote_id.clear();
    self->_state->pending_password.clear();
    [self destroyControllerPeer];
  });
}

- (void)stopNetworking {
  _networkingGeneration.fetch_add(1);
  _controllerGenerationCounter.fetch_add(1);
  _activeControllerGeneration.store(0);
  _identityGeneration.fetch_add(1);
  _signalGeneration.fetch_add(1);
  _presenceGeneration.fetch_add(1);
  dispatch_async(_rtcQueue, ^{
    self->_state->pending_remote_id.clear();
    self->_state->pending_password.clear();
    [self destroyControllerPeer];
    [self destroyIdentityPeer];
    self->_state->signal_host.clear();
    self->_state->identity_with_password.clear();
    self->_state->identity_base.clear();
  });
}

- (void)setWatchOnly:(BOOL)enabled {
  _watchOnly.store(enabled);
  if (enabled) [self releaseInput];
}

- (void)releaseInput {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if ([self isControllerGenerationActive:generation]) [self releaseInputOnRTCQueue];
  });
}

- (void)releaseInputOnRTCQueue {
  if (_state->controller_peer) {
    for (NSUInteger code : _state->pressed_keys) {
      const auto message = KeyJSON(code, false);
      MiniRtcSendReliableDataFrame(_state->controller_peer, message.data(), message.size(), kKeyboardStream);
    }
    for (int flag : _state->pressed_buttons) {
      const auto message = MouseJSON(_state->pointer_x, _state->pointer_y, 0, flag + 1);
      MiniRtcSendReliableDataFrame(_state->controller_peer, message.data(), message.size(), kMouseStream);
    }
  }
  _state->pressed_keys.clear();
  _state->pressed_buttons.clear();
}

- (void)requestKeyFrame {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if ([self isControllerGenerationActive:generation] && self->_state->controller_peer) {
      const std::string stream = crossdesk::MakeDisplayStreamId(
          static_cast<size_t>(self->_selectedDisplay.load()));
      MiniRtcRequestVideoKeyFrame(self->_state->controller_peer, stream.c_str());
    }
  });
}

- (void)sendPointerAtX:(float)x
                     y:(float)y
                action:(CrossDeskPointerAction)action {
  const std::string message = MouseJSON(x, y, 0, static_cast<int>(action));
  // Keep movement, button transitions, and scrolling ordered on the reliable
  // mouse stream.
#if DEBUG
  if (action != CrossDeskPointerActionMove) {
    NSLog(@"CrossDesk pointer action=%ld normalized=(%.5f, %.5f)",
          static_cast<long>(action), x, y);
  }
#endif
  [self sendMessage:message reliable:YES stream:kMouseStream];
}

- (void)sendScrollX:(float)x
                   y:(float)y
              deltaX:(NSInteger)deltaX
              deltaY:(NSInteger)deltaY {
  const bool vertical = std::abs(deltaY) >= std::abs(deltaX);
  const NSInteger raw_delta = vertical ? deltaY : deltaX;
  if (raw_delta == 0) return;
  const int flag = vertical ? 7 : 8;
  const int wheel = raw_delta > 0 ? 1 : -1;
  const std::string message = MouseJSON(x, y, wheel, flag);
  [self sendMessage:message reliable:YES stream:kMouseStream];
}

- (void)sendControllerReport:(NSData *)packet {
  const uint64_t generation = _activeControllerGeneration.load();
  NSData *bytes = packet.copy;
  dispatch_async(_rtcQueue, ^{
    crossdesk::pad::Frame frame;
    const char *data = static_cast<const char *>(bytes.bytes);
    if (![self isControllerGenerationActive:generation] || !self->_state->controller_peer ||
        !crossdesk::pad::Decode(data, bytes.length, frame) ||
        self->_state->gamepad_ticket != frame.ticket || (frame.attached && self->_watchOnly.load())) return;
    MiniRtcSendReliableDataFrame(self->_state->controller_peer, data, bytes.length, kControlStream);
  });
}

- (void)sendWindowsKeyCode:(NSUInteger)keyCode isDown:(BOOL)isDown {
  [self sendMessage:KeyJSON(keyCode, isDown)
           reliable:YES
             stream:kKeyboardStream];
}

- (void)sendKeyChord:(NSUInteger)keyCode modifiers:(NSArray<NSNumber *> *)modifiers {
  if (!keyCode || keyCode > 255 || modifiers.count > 4) return;
  std::vector<NSUInteger> keys;
  for (NSUInteger code : {17u, 16u, 18u, 91u}) {
    if ([modifiers containsObject:@(code)]) keys.push_back(code);
  }
  std::vector<std::string> messages;
  for (NSUInteger code : keys) messages.push_back(KeyJSON(code, true));
  messages.push_back(KeyJSON(keyCode, true));
  messages.push_back(KeyJSON(keyCode, false));
  for (auto it = keys.rbegin(); it != keys.rend(); ++it)
    messages.push_back(KeyJSON(*it, false));
  const uint64_t generation = _activeControllerGeneration.load();
  // A whole chord shares one RTC task and can never spill into a new session.
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer || self->_watchOnly.load()) return;
    for (const auto& message : messages) {
      MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                                  message.data(), message.size(), kKeyboardStream);
    }
  });
}

- (void)sendText:(NSString *)text {
  NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8.length) return;
  const std::string bytes(static_cast<const char *>(utf8.bytes), utf8.length);
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    if (self->_watchOnly.load()) return;
    for (unsigned char character : bytes) {
      KeyMapping mapping = MapASCII(character);
      if (!mapping.valid) continue;
      if (mapping.shift) {
        const std::string shift_down = KeyJSON(0x10, true);
        MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                              shift_down.data(), shift_down.size(),
                              kKeyboardStream);
      }
      const std::string key_down = KeyJSON(mapping.key_code, true);
      const std::string key_up = KeyJSON(mapping.key_code, false);
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, key_down.data(),
                            key_down.size(), kKeyboardStream);
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, key_up.data(),
                            key_up.size(), kKeyboardStream);
      if (mapping.shift) {
        const std::string shift_up = KeyJSON(0x10, false);
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, shift_up.data(),
                              shift_up.size(), kKeyboardStream);
      }
    }
  });
}

- (void)sendCommittedText:(NSString *)text {
  NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8.length || utf8.length > crossdesk::kMaxTextInputBytes ||
      std::memchr(utf8.bytes, '\0', utf8.length)) return;
  RemoteAction action{};
  action.type = ControlType::text_input;
  action.text.assign(static_cast<const char *>(utf8.bytes), utf8.length);
  [self sendMessage:action.to_json() reliable:YES stream:kKeyboardStream];
}

- (void)switchToDisplay:(NSInteger)displayIndex {
  if (displayIndex < 0 || displayIndex >= 8) return;
  _selectedDisplay.store(static_cast<int>(displayIndex));
  [self resetVideoDelivery];
  _receivedVideoFrames.store(0);
  RemoteAction action{};
  action.type = ControlType::display_id;
  action.d = static_cast<int>(displayIndex);
  [self sendMessage:action.to_json() reliable:YES stream:kControlStream];
  [self requestKeyFrame];
}

- (void)sendVirtualDisplayCreate:(BOOL)create
                      displayKey:(NSString *)displayKey
                            mode:(NSArray<NSNumber *> *)mode
                       requestID:(uint32_t)requestID {
  RemoteAction action{};
  action.type = ControlType::session_virtual_display;
  action.virtual_display.request_id = requestID;
  action.virtual_display.create = create;
  action.virtual_display.display_key = displayKey.UTF8String ?: "";
  if (create && mode.count == 3) {
    action.virtual_display.mode = crossdesk::SessionVirtualMode{
        mode[0].intValue, mode[1].intValue, mode[2].intValue};
  }
  const auto message = action.to_json();
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    if (!self->_watchOnly.load() && self->_state->controller_peer && !message.empty() &&
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                                     message.size(), kControlStream) == 0) return;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didFailVirtualDisplayRequest:)])
        [delegate rtcBridge:self didFailVirtualDisplayRequest:requestID];
    });
  });
}

- (void)setAudioEnabled:(BOOL)enabled {
  RemoteAction action{};
  action.type = ControlType::audio_capture;
  action.a = enabled;
  [self sendMessage:action.to_json() reliable:YES stream:kControlStream];
}

- (void)sendClipboardText:(NSString *)text {
  NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8.length || utf8.length > kMaxClipboardBytes) return;
  const std::string bytes(static_cast<const char *>(utf8.bytes), utf8.length);
  [self sendMessage:bytes reliable:YES stream:kClipboardStream];
}

// Run disk I/O and pacing on the file queue. Only a single transport submission
// crosses the serialized peer queue, so teardown and input can interleave.
- (void)pumpFile:(uint32_t)fileID generation:(uint64_t)generation {
  if (![self isControllerGenerationActive:generation]) return;
  std::shared_ptr<OutgoingFile> outgoing;
  {
    std::lock_guard lock(_fileMutex);
    auto it = _state->outgoing_files.find(fileID);
    if (it == _state->outgoing_files.end()) return;
    outgoing = it->second;
  }
  const auto until = Session::Clock::now() + std::chrono::milliseconds(2);
  for (int n = 0; n < 8; ++n) {
    if (!outgoing->session->PumpWithBuffer(outgoing->packet) ||
        Session::Clock::now() >= until) break;
  }
  if (!outgoing->session->Sending()) {
    std::lock_guard lock(_fileMutex);
    _state->outgoing_files.erase(fileID);
    return;
  }
  __weak CrossDeskRTCBridge *weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_MSEC), _fileQueue, ^{
    [weakSelf pumpFile:fileID generation:generation];
  });
}

- (void)sendFileAtURL:(NSURL *)fileURL {
  if (!fileURL.isFileURL) return;
  NSURL *url = [fileURL copy];
  NSString *fileName = url.lastPathComponent.length > 0 ? url.lastPathComponent : @"file";
  const uint64_t generation = _activeControllerGeneration.load();
  __weak CrossDeskRTCBridge *weakSelf = self;
  void (^reportProgress)(double) = ^(double progress) {
    DispatchMain(^{
      CrossDeskRTCBridge *bridge = weakSelf;
      if (![bridge isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = bridge.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didUpdateFileTransfer:progress:sending:)]) {
        [delegate rtcBridge:bridge didUpdateFileTransfer:fileName progress:progress sending:YES];
      }
    });
  };
  auto outgoing = std::make_shared<OutgoingFile>();
  if ([url startAccessingSecurityScopedResource]) outgoing->scopedURL = url;
  dispatch_async(_fileQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    outgoing->session = std::make_unique<Session>(
        [weakSelf, generation](const char *stream, const char *data, size_t size) {
          CrossDeskRTCBridge *bridge = weakSelf;
          if (!bridge) return -1;
          __block int result = -1;
          dispatch_sync(bridge->_rtcQueue, ^{
            if ([bridge isControllerGenerationActive:generation] && bridge->_state->controller_peer)
              result = MiniRtcSendReliableDataFrame(bridge->_state->controller_peer, data, size, stream);
          });
          return result;
        },
        [reportProgress](const std::string&, double progress, bool, const std::string&) {
          reportProgress(progress);
        });
    outgoing->session->SetPacer(self->_state->file_pacer);
    const char *path = url.path.fileSystemRepresentation;
    const uint32_t fileID = Session::NextFileId();
    if (!path || !outgoing->session->Start(path, fileName.UTF8String ?: "file",
                                             Session::Clock::now(), fileID)) {
      reportProgress(-1);
      return;
    }
    {
      std::lock_guard lock(self->_fileMutex);
      if (![self isControllerGenerationActive:generation]) return;
      self->_state->outgoing_files.emplace(fileID, outgoing);
    }
    [self pumpFile:fileID generation:generation];
  });
}

- (void)sendPrivacyCommand:(BOOL)enable
                      lock:(BOOL)lock
           blockLocalInput:(BOOL)blockLocalInput
                 requestID:(uint32_t)requestID {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    if (self->_watchOnly.load()) return;
    RemoteAction action{};
    action.type = ControlType::privacy_command;
    action.pc = {lock ? crossdesk::PrivacyCommandFlag::lock
                        : enable ? crossdesk::PrivacyCommandFlag::enable
                        : crossdesk::PrivacyCommandFlag::disable,
                 static_cast<bool>(blockLocalInput)};
    const auto message = action.to_json();
    const BOOL success = self->_state->controller_peer &&
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                              message.size(), kControlStream) == 0;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didSendPrivacyRequest:success:)])
        [delegate rtcBridge:self didSendPrivacyRequest:requestID success:success];
    });
  });
}

- (void)sendSecureAttentionSequence {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    RemoteAction action{};
    action.type = ControlType::service_command;
    action.c.flag = ServiceCommandFlag::send_sas;
    const auto message = action.to_json();
    const BOOL success = self->_state->controller_peer &&
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(), message.size(), kControlStream) == 0;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didSendSecureAttention:)]) {
        [delegate rtcBridge:self didSendSecureAttention:success];
      }
    });
  });
}

- (void)sendMessage:(const std::string &)message
            reliable:(BOOL)reliable
              stream:(const char *)stream {
  // This method always hops to the RTC queue. Own both values before the
  // caller's stack frame disappears; several callers pass local/temporary
  // std::strings.
  const std::string owned_message(message);
  const std::string owned_stream(stream ? stream : "");
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    const bool input = owned_stream == kMouseStream || owned_stream == kKeyboardStream;
    if (input) {
      if (self->_watchOnly.load()) return;
      RemoteAction action{};
      if (!action.from_json(owned_message)) return;
      if (action.type == ControlType::keyboard) {
        if (action.k.flag == KeyFlag::key_down) self->_state->pressed_keys.insert(action.k.key_value);
        else self->_state->pressed_keys.erase(action.k.key_value);
      } else if (action.type == ControlType::mouse) {
        if (!crossdesk::CanSendMouseFlag(action.m.flag, false,
                                        self->_state->supports_mouse_side_buttons)) return;
        self->_state->pointer_x = action.m.x;
        self->_state->pointer_y = action.m.y;
        const int flag = static_cast<int>(action.m.flag);
        if (crossdesk::IsMouseButtonDown(flag)) self->_state->pressed_buttons.insert(flag);
        else if (crossdesk::IsMouseButtonUp(flag)) self->_state->pressed_buttons.erase(flag - 1);
      }
    }
    if (reliable) {
      MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                            owned_message.data(), owned_message.size(),
                            owned_stream.c_str());
    } else {
      MiniRtcSendDataFrame(self->_state->controller_peer, owned_message.data(),
                    owned_message.size(), owned_stream.c_str());
    }
  });
}

- (void)reportIdentityStorageStatus:(OSStatus)status {
  const BOOL has_error = status != errSecSuccess;
  if (has_error) {
    // Log only the OSStatus, never an account, credential or Keychain payload.
    NSLog(@"CrossDesk identity Keychain operation failed (%d)", (int)status);
  }
  DispatchMain(^{
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:didChangeIdentityStorageError:)]) {
      [delegate rtcBridge:self didChangeIdentityStorageError:has_error];
    }
  });
}

- (void)createIdentityPeer {
  if (_state->identity_peer || _state->signal_host.empty()) return;
  _state->identity_context.generation = _identityGeneration.fetch_add(1) + 1;
  MiniRtcParams params = MakeParams(*_state, _state->identity_with_password,
                             &_state->identity_context);
  _state->identity_peer = MiniRtcCreatePeer(&params);
  if (!_state->identity_peer || MiniRtcInit(_state->identity_peer) != 0) {
    [self destroyIdentityPeer];
    [self handleSignalState:CrossDeskSignalStateFailed
                       role:PeerRole::Identity
                 generation:_identityGeneration.load()];
  }
}

- (void)createControllerPeer {
  const bool direct = _state->pending_remote_id.find(':') != std::string::npos;
  if (_state->controller_peer || _state->pending_remote_id.empty() ||
      (!direct && _state->identity_base.empty())) {
    return;
  }
  const uint64_t generation = _state->pending_controller_generation;
  if (generation == 0 || generation != _controllerGenerationCounter.load()) return;
  _state->controller_context.generation = generation;
  _state->supports_mouse_side_buttons = false;
  _state->gamepad_ticket = 0;
  _activeControllerGeneration.store(generation);
  _state->controller_login = "C-" + _state->identity_base;
  MiniRtcParams params = MakeParams(*_state, _state->controller_login,
                             &_state->controller_context);
  params.turn_mode = direct ? MiniRtcTurnDisabled : _state->controller_turn_mode;
  _state->controller_peer = MiniRtcCreatePeer(&params);
  if (!_state->controller_peer ||
      MiniRtcSetIceIpFamily(_state->controller_peer, _state->controller_ip_family) != 0) {
    if (_state->controller_peer) MiniRtcDestroyPeer(&_state->controller_peer);
    _activeControllerGeneration.store(0);
    [self handleConnectionState:CrossDeskConnectionStateFailed
                        remoteID:_state->pending_remote_id
                      generation:generation];
    return;
  }

  // This native iOS peer is controller-only and does not publish a local
  // display. Remote display receivers are created from the host's SDP.
  MiniRtcAddAudioStream(_state->controller_peer, kAudioStream);
  MiniRtcAddDataStream(_state->controller_peer, kDataStream, false);
  MiniRtcAddDataStream(_state->controller_peer, kMouseStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kKeyboardStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kControlStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kFileStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kFileFeedbackStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kClipboardStream, true);

  if (direct) {
    __weak CrossDeskRTCBridge *owner = self;
    const auto endpoint = _state->pending_remote_id;
    dispatch_queue_t queue = _rtcQueue;
    auto notify = [owner, queue, endpoint, generation](MiniRtcConnectionStatus status,
                                                     const std::string &reason) {
      const std::string remote = endpoint;
      const std::string error = reason;
      const uint64_t attempt = generation;
      __weak CrossDeskRTCBridge *bridge = owner;
      dispatch_async(queue, ^{
        CrossDeskRTCBridge *strong_bridge = bridge;
        if (!strong_bridge || ![strong_bridge isControllerGenerationCurrent:attempt]) return;
        if (!error.empty()) NSLog(@"CrossDesk LAN connection ended (%s)", error.c_str());
        [strong_bridge handleConnectionState:static_cast<CrossDeskConnectionState>(status)
                                   remoteID:remote generation:attempt];
      });
    };
    auto *state = _state.get();
    const std::string device_id = state->controller_login.size() > 2 ? state->controller_login : "ios";
    auto prove_trust = [state, device_id](const std::string &nonce) {
      return state->trust->ProveTrust(nonce, device_id, "CrossDesk iOS");
    };
    if (!_state->trust || !_state->direct.Start(_state->controller_peer, endpoint,
                                                _state->pending_password, notify, prove_trust))
      notify(MiniRtcConnectionFailed, {});
    _state->pending_password.clear();
    return;
  }
  if (MiniRtcInit(_state->controller_peer) != 0) {
    [self destroyControllerPeer];
    [self handleConnectionState:CrossDeskConnectionStateFailed
                        remoteID:_state->pending_remote_id
                      generation:generation];
    return;
  }
  const std::string join_id = _state->pending_remote_id + "@" +
                              _state->pending_password;
  if (MiniRtcJoinConnection(_state->controller_peer, join_id.c_str()) != 0) {
    [self handleConnectionState:CrossDeskConnectionStateFailed
                        remoteID:_state->pending_remote_id generation:generation];
    return;
  }

  // Joining authenticates with "remote-id@password", while leaving is routed
  // by the remote peer ID alone (the same contract used by the desktop app).
  _state->transmission_id = _state->pending_remote_id;
}

- (void)destroyIdentityPeer {
  _identityGeneration.fetch_add(1);
  _presenceGeneration.fetch_add(1);
  _state->presence_requests.clear();
  if (_state->identity_peer) {
    MiniRtcDestroyPeer(&_state->identity_peer);
  }
  _state->identity_ready = false;
}

- (void)destroyControllerPeer {
  _activeControllerGeneration.store(0);
  [self releaseInputOnRTCQueue];
  if (_state->controller_peer) {
    _state->direct.Stop();
    if (!_state->transmission_id.empty()) {
      MiniRtcLeaveConnection(_state->controller_peer,
                      _state->transmission_id.c_str());
    }
    MiniRtcDestroyPeer(&_state->controller_peer);
  }
  _state->controller_login.clear();
  _state->transmission_id.clear();
  {
    std::lock_guard<std::mutex> lock(_fileMutex);
    for (auto &entry : _state->incoming_files) {
      if (entry.second.handle) std::fclose(entry.second.handle);
    }
    _state->incoming_files.clear();
    _state->outgoing_files.clear();
    _state->file_pacer->Reset();
  }
  _selectedDisplay.store(0);
  _receivedVideoFrames.store(0);
  [self resetVideoDelivery];
}

- (void)handleSignalState:(CrossDeskSignalState)state
                     role:(PeerRole)role
               generation:(uint64_t)generation {
  // Only the long-lived identity peer drives presence and the home indicator.
  if (role != PeerRole::Identity || generation != _identityGeneration.load()) {
    return;
  }
  const uint64_t signal_generation = _signalGeneration.fetch_add(1) + 1;
  _presenceGeneration.fetch_add(1);
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        signal_generation != self->_signalGeneration.load()) return;
    self->_state->presence_requests.clear();
    if (role == PeerRole::Identity) {
      self->_state->identity_ready = state == CrossDeskSignalStateConnected;
      if (self->_state->identity_ready && self->_state->identity_peer) {
        // The server records client_info on the persistent identity peer,
        // before any remote session starts and again after reconnecting.
        NSData *clientInfo = [NSJSONSerialization dataWithJSONObject:@{
          @"type": @"client_info", @"platform": @"ios",
          @"version": [CrossDeskRTCBridge appVersion],
        } options:0 error:nil];
        if (clientInfo) {
          MiniRtcSendSignalMessage(self->_state->identity_peer,
                                   static_cast<const char *>(clientInfo.bytes), clientInfo.length);
        }
      }
      if (state == CrossDeskSignalStateFailed &&
          !self->_state->identity_with_password.empty() &&
          !self->_state->identity_recovery_attempted) {
        // The saved credential can become invalid after a server-side reset or
        // an interrupted password change. Retry once with an empty identity so
        // the signaling server provisions a new credential.
        self->_state->identity_recovery_attempted = true;
        NSString *host = [NSString stringWithUTF8String:
                                  self->_state->signal_host.c_str()];
        OSStatus status = RemoveIdentityCredential(
            IdentityCredentialAccount(host, self->_state->signal_port));
        [self reportIdentityStorageStatus:status];
        if (status != errSecSuccess) {
          [self destroyIdentityPeer];
          [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                             role:PeerRole::Identity
                       generation:self->_identityGeneration.load()];
          return;
        }
        [self destroyIdentityPeer];
        self->_state->identity_with_password.clear();
        self->_state->identity_base.clear();
        [self createIdentityPeer];
      }
      if (self->_state->identity_ready &&
          !self->_state->identity_base.empty() &&
          !self->_state->pending_remote_id.empty() &&
          !self->_state->controller_peer) {
        [self createControllerPeer];
      }
    }
    // The home-page signal indicator represents the long-lived identity peer.
    // A controller peer is created and destroyed for each session; forwarding
    // its shutdown would incorrectly make the server look disconnected.
    if (role == PeerRole::Identity) {
      DispatchMain(^{
        if (generation != self->_identityGeneration.load() ||
            signal_generation != self->_signalGeneration.load()) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:
                @selector(rtcBridge:didChangeSignalState:)]) {
          [delegate rtcBridge:self didChangeSignalState:state];
        }
      });
    }
  });
}

- (void)handleSignalMessage:(const char *)message
                       size:(size_t)size
                       role:(PeerRole)role
                 generation:(uint64_t)generation {
  // Twenty 8 KiB bodies may expand substantially when JSON-escaped.
  constexpr size_t kMaxSignalMessageSize = 1024 * 1024;
  if (role != PeerRole::Identity || generation != _identityGeneration.load() ||
      !message || size == 0 ||
      size > kMaxSignalMessageSize) {
    return;
  }

  const uint64_t signal_generation = _signalGeneration.load();
  const uint64_t presence_generation = _presenceGeneration.load();
  const uint64_t controller_generation = _controllerGenerationCounter.load();

  NSData *payload = [NSData dataWithBytes:message length:size];
  id decoded = [NSJSONSerialization JSONObjectWithData:payload
                                                options:0
                                                  error:nil];
  if (![decoded isKindOfClass:NSDictionary.class]) return;
  NSDictionary *object = static_cast<NSDictionary *>(decoded);
  NSString *type = object[@"type"];
  if (![type isKindOfClass:NSString.class]) return;

  if (([type isEqualToString:@"account_control_activity"] ||
       [type isEqualToString:@"account_control_policy_changed"]) && size <= 16384) {
    DispatchMain(^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveControlActivity:)])
        [delegate rtcBridge:self didReceiveControlActivity:object];
    });
    return;
  }

  if ([type isEqualToString:@"display_invite"] || [type isEqualToString:@"account_device_updated"]) {
    if (_activeControllerGeneration.load()) return;
    dispatch_async(_rtcQueue, ^{
      const auto &state = *self->_state;
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load() ||
          controller_generation != self->_controllerGenerationCounter.load() ||
          !state.identity_ready || !state.identity_peer || !state.trust ||
          state.identity_base.empty() || state.controller_peer || !state.pending_remote_id.empty()) return;
      NSDictionary *invite = VerifiedDisplayInvitePayload(payload, state);
      if (!invite) return;
      DispatchMain(^{
        if (generation != self->_identityGeneration.load() ||
            signal_generation != self->_signalGeneration.load() ||
            controller_generation != self->_controllerGenerationCounter.load() ||
            self->_activeControllerGeneration.load()) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveDisplayInvite:)])
          [delegate rtcBridge:self didReceiveDisplayInvite:invite];
      });
    });
    return;
  }

  NSMutableDictionary<NSString *, NSNumber *> *presence =
      [NSMutableDictionary dictionary];
  if ([type isEqualToString:@"presence"]) {
    NSArray *devices = object[@"devices"];
    if (![devices isKindOfClass:NSArray.class]) return;
    for (id value in devices) {
      if (![value isKindOfClass:NSDictionary.class]) continue;
      NSDictionary *device = static_cast<NSDictionary *>(value);
      NSString *remote_id = device[@"id"];
      NSNumber *online = device[@"online"];
      if ([remote_id isKindOfClass:NSString.class] && remote_id.length > 0 &&
          [online isKindOfClass:NSNumber.class]) {
        presence[remote_id] = @([online boolValue]);
      }
    }
  } else if ([type isEqualToString:@"presence_update"]) {
    NSString *remote_id = object[@"id"];
    NSNumber *online = object[@"online"];
    if ([remote_id isKindOfClass:NSString.class] && remote_id.length > 0 &&
        [online isKindOfClass:NSNumber.class]) {
      presence[remote_id] = @([online boolValue]);
    }
  } else {
    return;
  }
  NSDictionary<NSString *, NSNumber *> *result = [presence copy];
  const bool response = [type isEqualToString:@"presence"];
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        signal_generation != self->_signalGeneration.load() ||
        !self->_state->identity_ready) return;
    uint64_t delivery_generation = presence_generation;
    BOOL snapshot = NO;
    if (response) {
      if (self->_state->presence_requests.empty()) return;
      const auto request = self->_state->presence_requests.front();
      self->_state->presence_requests.pop_front();
      delivery_generation = request.generation;
      snapshot = request.subscription;
    }
    if (delivery_generation != self->_presenceGeneration.load()) return;
    DispatchMain(^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load() ||
          delivery_generation != self->_presenceGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceivePresence:snapshot:)]) {
        [delegate rtcBridge:self didReceivePresence:result snapshot:snapshot];
      }
    });
  });
}

- (void)handleProvisionedIdentity:(const std::string &)identity
                       generation:(uint64_t)generation {
  if (identity.empty()) return;
  const std::string identity_copy = identity;
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load()) return;
    const std::string credential = ProvisionedIdentityCredential(
        identity_copy, self->_state->identity_with_password);
    self->_state->identity_with_password = credential;
    self->_state->identity_base = BaseIdentity(credential);
    NSString *host = [NSString stringWithUTF8String:
                                self->_state->signal_host.c_str()];
    NSString *account = IdentityCredentialAccount(host, self->_state->signal_port);
    NSString *value = [NSString stringWithUTF8String:credential.c_str()];
    OSStatus status = IsReusableIdentity(credential)
        ? SaveIdentityCredential(account, value)
        : RemoveIdentityCredential(account);
    [self reportIdentityStorageStatus:status];
    // Only the public device ID crosses into UI state; keep its password here.
    NSString *identifier = [NSString stringWithUTF8String:self->_state->identity_base.c_str()];
    DispatchMain(^{
      if (generation != self->_identityGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didProvisionIdentity:)]) {
        [delegate rtcBridge:self didProvisionIdentity:identifier];
      }
    });
  });
}

- (void)handleConnectionState:(CrossDeskConnectionState)state
                      remoteID:(const std::string &)remoteID
                    generation:(uint64_t)generation {
  if (![self isControllerGenerationCurrent:generation]) return;
  if (state != CrossDeskConnectionStateFailed &&
      ![self isControllerGenerationActive:generation]) return;
  const std::string remote_copy = remoteID;
  if (state == CrossDeskConnectionStateConnected) {
    dispatch_async(_rtcQueue, ^{
      if (![self isControllerGenerationActive:generation] ||
          !self->_state->controller_peer) {
        return;
      }
      const std::string controller_name =
          self->_state->identity_base.empty()
              ? "iPhone"
              : "iPhone-" + self->_state->identity_base;
      RemoteAction action{};
      action.type = ControlType::host_infomation;
      action.preferred_display_resolutions = self->_state->preferred_display_resolutions;
      action.i.platform = crossdesk::HostPlatform::IOS;
      action.i.supports_cursor_image = true;
      action.i.supports_cursor_motion = true;
      action.i.supports_privacy_screen = true;
      action.i.supports_video_codec_status = true;
      action.i.supports_high_fps = true;
      CopyCString(action.i.host_name, sizeof(action.i.host_name),
                  controller_name);
      action.i.host_name_size = std::strlen(action.i.host_name);
      const std::string appVersion = [CrossDeskRTCBridge appVersion].UTF8String ?: "";
      // Like MakeHostInformation, never advertise a truncated pre counter.
      if (appVersion.size() < sizeof(action.i.app_version)) {
        CopyCString(action.i.app_version, sizeof(action.i.app_version), appVersion);
      }
      action.i.display_list = nullptr;
      action.i.display_num = 0;
      action.i.left = nullptr;
      action.i.top = nullptr;
      action.i.right = nullptr;
      action.i.bottom = nullptr;
      const std::string host_info = DeviceTrustIdentity::Advertise(action.to_json());
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, host_info.data(),
                            host_info.size(), kControlStream);
      const std::string stream = crossdesk::MakeDisplayStreamId(
          static_cast<size_t>(self->_selectedDisplay.load()));
      MiniRtcRequestVideoKeyFrame(self->_state->controller_peer, stream.c_str());
    });
  }
  DispatchMain(^{
    if (![self isControllerGenerationCurrent:generation]) return;
    if (state != CrossDeskConnectionStateFailed &&
        ![self isControllerGenerationActive:generation]) {
      return;
    }
    NSString *identifier = [NSString stringWithUTF8String:remote_copy.c_str()];
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didChangeConnectionState:remoteID:trustReason:)]) {
      [delegate rtcBridge:self didChangeConnectionState:state remoteID:identifier trustReason:@""];
    }
  });
}

- (BOOL)isControllerGenerationActive:(uint64_t)generation {
  return generation != 0 &&
         _controllerGenerationCounter.load() == generation &&
         _activeControllerGeneration.load() == generation;
}

- (BOOL)isControllerGenerationCurrent:(uint64_t)generation {
  if (generation == 0 ||
      _controllerGenerationCounter.load() != generation) {
    return NO;
  }
  const uint64_t active = _activeControllerGeneration.load();
  return active == 0 || active == generation;
}

- (void)handleVideoFrame:(const MiniRtcVideoFrame *)frame
                sourceID:(const char *)sourceID
            sourceIDSize:(size_t)sourceIDSize {
  if (!frame || frame->width == 0 || frame->height == 0) return;
  // A display switch can race with pixel conversion. Keep the generation
  // that was current when the stream ID was checked, through to enqueue.
  const uint64_t delivery = _videoDeliveryGeneration.load();
  const int slot = _selectedDisplay.load();
  if (sourceID && sourceIDSize > 0) {
    if (std::string_view(sourceID, sourceIDSize) != crossdesk::MakeDisplayStreamId(slot)) return;
  } else if (slot != 0) return;
  // Translate the transport's calibrated capture time once, while the peer is
  // alive. Carry it with the exact pixels through coalescing and UI submission.
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  const int64_t peer_now = MiniRtcGetSystemTimeMicros(_state->controller_peer);
  NSTimeInterval capture_uptime = 0;
  if (frame->captured_timestamp > 0 && peer_now > 0 &&
      frame->captured_timestamp <= static_cast<uint64_t>(peer_now) &&
      static_cast<uint64_t>(peer_now) - frame->captured_timestamp <= 5'000'000) {
    capture_uptime = now -
        (static_cast<uint64_t>(peer_now) - frame->captured_timestamp) / 1'000'000.0;
  }
  const MiniRtcNativeVideoFrame *native_frame = frame->native_frame;
  const bool has_native_pixel_buffer =
      native_frame &&
      native_frame->struct_size >=
          static_cast<uint32_t>(sizeof(MiniRtcNativeVideoFrame)) &&
      native_frame->type == MiniRtcNativeVideoFrameCVPixelBuffer &&
      native_frame->payload.cv_pixel_buffer;
  if (has_native_pixel_buffer) {
    CVPixelBufferRef pixel_buffer =
        static_cast<CVPixelBufferRef>(
            native_frame->payload.cv_pixel_buffer);
    [self enqueueVideoPixelBuffer:pixel_buffer
                            width:frame->width
                           height:frame->height
                    captureUptime:capture_uptime generation:delivery];
    return;
  }

  if (!frame->data) return;
  const size_t y_size = static_cast<size_t>(frame->width) * frame->height;
  const size_t required_size = y_size + y_size / 2;
  if (frame->size < required_size) return;

  CVPixelBufferRef pixel_buffer = nullptr;
  CVReturn result = kCVReturnError;
  {
    std::lock_guard<std::mutex> lock(_videoPoolMutex);
    if (!_videoPool || _videoPoolWidth != frame->width ||
        _videoPoolHeight != frame->height) {
      if (_videoPool) CVPixelBufferPoolRelease(_videoPool);
      _videoPool = nullptr;
      _videoPoolWidth = frame->width;
      _videoPoolHeight = frame->height;
      NSDictionary *poolAttributes = @{
        (NSString *)kCVPixelBufferPoolMinimumBufferCountKey : @3,
      };
      NSDictionary *pixelAttributes = @{
        (NSString *)kCVPixelBufferWidthKey : @(frame->width),
        (NSString *)kCVPixelBufferHeightKey : @(frame->height),
        (NSString *)kCVPixelBufferPixelFormatTypeKey :
            @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{},
        (NSString *)kCVPixelBufferMetalCompatibilityKey : @YES,
      };
      CVPixelBufferPoolCreate(kCFAllocatorDefault,
                              (__bridge CFDictionaryRef)poolAttributes,
                              (__bridge CFDictionaryRef)pixelAttributes,
                              &_videoPool);
    }
    if (_videoPool) {
      result = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault,
                                                   _videoPool, &pixel_buffer);
    }
  }
  if (result != kCVReturnSuccess || !pixel_buffer) return;

  CVPixelBufferLockBaseAddress(pixel_buffer, 0);
  const uint8_t *source_y = reinterpret_cast<const uint8_t *>(frame->data);
  const uint8_t *source_uv = source_y + y_size;
  uint8_t *destination_y = static_cast<uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 0));
  uint8_t *destination_uv = static_cast<uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 1));
  const size_t y_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 0);
  const size_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 1);
  for (size_t row = 0; row < frame->height; ++row) {
    std::memcpy(destination_y + row * y_stride,
                source_y + row * frame->width, frame->width);
  }
  for (size_t row = 0; row < frame->height / 2; ++row) {
    std::memcpy(destination_uv + row * uv_stride,
                source_uv + row * frame->width, frame->width);
  }
  CVPixelBufferUnlockBaseAddress(pixel_buffer, 0);
  CVBufferSetAttachment(pixel_buffer, kCVImageBufferYCbCrMatrixKey,
                        kCVImageBufferYCbCrMatrix_ITU_R_601_4,
                        kCVAttachmentMode_ShouldPropagate);

  const NSInteger frame_width = frame->width;
  const NSInteger frame_height = frame->height;
  if (_receivedVideoFrames.load() == 0) {
    uint8_t minimum_luma = std::numeric_limits<uint8_t>::max();
    uint8_t maximum_luma = std::numeric_limits<uint8_t>::min();
    uint64_t luma_total = 0;
    size_t luma_samples = 0;
    const size_t row_step = std::max<size_t>(1, frame->height / 96);
    const size_t column_step = std::max<size_t>(1, frame->width / 96);
    for (size_t row = 0; row < frame->height; row += row_step) {
      for (size_t column = 0; column < frame->width; column += column_step) {
        const uint8_t luma = source_y[row * frame->width + column];
        minimum_luma = std::min(minimum_luma, luma);
        maximum_luma = std::max(maximum_luma, luma);
        luma_total += luma;
        ++luma_samples;
      }
    }
    const double average_luma = luma_samples
                                    ? static_cast<double>(luma_total) /
                                          static_cast<double>(luma_samples)
                                    : 0.0;
    NSLog(@"CrossDesk first-frame luma min=%u max=%u average=%.1f",
          minimum_luma, maximum_luma, average_luma);
  }

  [self enqueueVideoPixelBuffer:pixel_buffer
                          width:frame_width
                         height:frame_height
                  captureUptime:capture_uptime generation:delivery];
  CVPixelBufferRelease(pixel_buffer);
}

- (void)enqueueVideoPixelBuffer:(CVPixelBufferRef)pixelBuffer
                           width:(NSInteger)width
                          height:(NSInteger)height
                   captureUptime:(NSTimeInterval)captureUptime
                      generation:(uint64_t)generation {
  if (!pixelBuffer) return;

  bool should_schedule = false;
  {
    std::lock_guard<std::mutex> lock(_pendingVideoMutex);
    if (generation != _videoDeliveryGeneration.load()) return;
    CVPixelBufferRetain(pixelBuffer);
    if (_pendingVideoBuffer) {
      CVPixelBufferRelease(_pendingVideoBuffer);
    }
    _pendingVideoBuffer = pixelBuffer;
    _pendingVideoWidth = width;
    _pendingVideoHeight = height;
    _pendingVideoCaptureUptime = captureUptime;
    if (!_videoDeliveryScheduled) {
      _videoDeliveryScheduled = true;
      should_schedule = true;
    }
  }

  if (!should_schedule) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    CVPixelBufferRef latest_buffer = nullptr;
    NSInteger latest_width = 0;
    NSInteger latest_height = 0;
    NSTimeInterval latest_capture_uptime = 0;
    {
      std::lock_guard<std::mutex> lock(self->_pendingVideoMutex);
      if (generation != self->_videoDeliveryGeneration) return;
      latest_buffer = self->_pendingVideoBuffer;
      latest_width = self->_pendingVideoWidth;
      latest_height = self->_pendingVideoHeight;
      latest_capture_uptime = self->_pendingVideoCaptureUptime;
      self->_pendingVideoBuffer = nullptr;
      self->_pendingVideoWidth = 0;
      self->_pendingVideoHeight = 0;
      self->_pendingVideoCaptureUptime = 0;
      self->_videoDeliveryScheduled = false;
    }

    if (!latest_buffer) return;
    const uint64_t frame_count = ++self->_receivedVideoFrames;
    if (frame_count == 1 || frame_count % 300 == 0) {
      NSLog(@"CrossDesk delivered latest frame %llu (%ld x %ld)",
            static_cast<unsigned long long>(frame_count), (long)latest_width,
            (long)latest_height);
    }
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didReceivePixelBuffer:width:height:captureUptime:)]) {
      [delegate rtcBridge:self
          didReceivePixelBuffer:latest_buffer
                         width:latest_width
                        height:latest_height
                  captureUptime:latest_capture_uptime];
    }
    CVPixelBufferRelease(latest_buffer);
  });
}

- (void)resetVideoDelivery {
  CVPixelBufferRef pending_buffer = nullptr;
  {
    std::lock_guard<std::mutex> lock(_pendingVideoMutex);
    ++_videoDeliveryGeneration;
    pending_buffer = _pendingVideoBuffer;
    _pendingVideoBuffer = nullptr;
    _pendingVideoWidth = 0;
    _pendingVideoHeight = 0;
    _pendingVideoCaptureUptime = 0;
    _videoDeliveryScheduled = false;
  }
  if (pending_buffer) CVPixelBufferRelease(pending_buffer);
}

- (void)handleAudio:(const char *)data size:(size_t)size generation:(uint64_t)generation {
  // The player consumes 48 kHz interleaved stereo. A legacy peer delivers
  // exactly 480 mono samples per callback. Duplicate them before dispatch
  // because MiniRTC reuses its decode buffer as soon as this call returns.
  constexpr size_t kMonoBytes = 480 * sizeof(int16_t);
  constexpr size_t kStereoBytes = 2 * kMonoBytes;
  if (!data || !size) return;
  NSData *pcm;
  if (size == kMonoBytes) {
    NSMutableData *stereo = [NSMutableData dataWithLength:kStereoBytes];
    auto *out = static_cast<int16_t *>(stereo.mutableBytes);
    for (size_t i = 0; i < size; i += sizeof(int16_t)) {
      int16_t sample;
      std::memcpy(&sample, data + i, sizeof(sample));
      *out++ = sample;
      *out++ = sample;
    }
    pcm = stereo;
  } else {
    if (size % kStereoBytes != 0) return;
    pcm = [NSData dataWithBytes:data length:size];
  }
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didReceiveAudioPCM:)]) {
      [delegate rtcBridge:self didReceiveAudioPCM:pcm];
    }
  });
}

- (void)handleData:(const char *)data
              size:(size_t)size
          sourceID:(const char *)sourceID
      sourceIDSize:(size_t)sourceIDSize
        generation:(uint64_t)generation {
  if (!data || size == 0 || !sourceID) return;
  const std::string source(sourceID, sourceIDSize);
  if (source == kControlStream) {
    NSData *payload = [NSData dataWithBytesNoCopy:const_cast<char *>(data) length:size freeWhenDone:NO];
    id message = [NSJSONSerialization JSONObjectWithData:payload options:0 error:nil];
    if ([message isKindOfClass:NSDictionary.class] &&
        [message[@"type"] isEqual:@"deskhub_preview_status"]) {
      NSNumber *request = message[@"request_id"], *accepted = message[@"accepted"];
      if (![request isKindOfClass:NSNumber.class] || request.longLongValue <= 0 ||
          request.longLongValue > UINT32_MAX || CFNumberIsFloatType((__bridge CFNumberRef)request) ||
          ![accepted isKindOfClass:NSNumber.class] ||
          CFGetTypeID((__bridge CFTypeRef)accepted) != CFBooleanGetTypeID()) return;
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveVideoSubscription:accepted:)])
          [delegate rtcBridge:self didReceiveVideoSubscription:request.unsignedIntValue
                     accepted:accepted.boolValue];
      });
      return;
    }
    if (size <= 512 && [message isKindOfClass:NSDictionary.class] &&
        ([message[@"type"] isEqual:@"host_disconnect"] ||
         ([message[@"type"] isEqual:@"host_restarting"] && [message[@"reason"] isEqual:@"update"]))) {
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveHostLifecycle:)])
          [delegate rtcBridge:self didReceiveHostLifecycle:message];
      });
      return;
    }
    if ([message isKindOfClass:NSDictionary.class] &&
        [message[@"type"] isEqual:@"desktop_wallpaper_preview"]) {
      constexpr size_t kMaxWallpaperControlBytes = 2200 * 1024;
      if (size > kMaxWallpaperControlBytes) return;

      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveWallpaperPreview:)])
          [delegate rtcBridge:self didReceiveWallpaperPreview:message];
      });
      return;
    }
    if ([message isKindOfClass:NSDictionary.class] &&
        [message[@"type"] isEqual:@"desktop_wallpaper_preview_chunk"]) {
      uint64_t cid = [message[@"id"] isKindOfClass:NSNumber.class] ? [message[@"id"] unsignedLongLongValue] : 0;
      NSUInteger idx = [message[@"index"] isKindOfClass:NSNumber.class] ? [message[@"index"] unsignedIntegerValue] : 0;
      NSUInteger total = [message[@"total"] isKindOfClass:NSNumber.class] ? [message[@"total"] unsignedIntegerValue] : 0;
      int w = [message[@"width"] isKindOfClass:NSNumber.class] ? [message[@"width"] intValue] : 0;
      int h = [message[@"height"] isKindOfClass:NSNumber.class] ? [message[@"height"] intValue] : 0;
      NSString *piece = [message[@"data"] isKindOfClass:NSString.class] ? message[@"data"] : nil;
      if (cid && total > 0 && total <= 32 && idx < total && w > 0 && h > 0 && piece.length > 0) {
        std::string pieceUtf8(piece.UTF8String ?: "");
        DispatchMain(^{
          if (![self isControllerGenerationActive:generation] || !self->_state) return;
          auto *st = self->_state.get();
          if (st->wallpaper_generation != generation || st->wallpaper_chunk_id != cid ||
              st->wallpaper_chunk_total != total) {
            st->wallpaper_generation = generation;
            st->wallpaper_chunk_id = cid;
            st->wallpaper_chunk_w = w;
            st->wallpaper_chunk_h = h;
            st->wallpaper_chunk_total = total;
            st->wallpaper_chunk_received = 0;
            st->wallpaper_chunks.assign(total, {});
          }
          if (st->wallpaper_chunks[idx].empty()) {
            st->wallpaper_chunks[idx] = pieceUtf8;
            ++st->wallpaper_chunk_received;
          }
          if (st->wallpaper_chunk_received == st->wallpaper_chunk_total) {
            std::string joined;
            for (const auto &c : st->wallpaper_chunks) joined.append(c);
            NSDictionary *full = @{
              @"type": @"desktop_wallpaper_preview",
              @"mime": @"image/jpeg",
              @"width": @(st->wallpaper_chunk_w),
              @"height": @(st->wallpaper_chunk_h),
              @"data_b64": [NSString stringWithUTF8String:joined.c_str()] ?: @"",
            };
            st->wallpaper_chunk_id = 0;
            st->wallpaper_chunks.clear();
            id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
            if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveWallpaperPreview:)])
              [delegate rtcBridge:self didReceiveWallpaperPreview:full];
          }
        });
      }
      return;
    }
    if ([message isKindOfClass:NSDictionary.class] &&
        [message[@"type"] isEqual:@"device_trust_rejected"]) {
      NSString *reason = [message[@"reason"] isKindOfClass:NSString.class] ? message[@"reason"] : @"rejected";
      const bool policy_failure = [reason isEqualToString:@"remote_assistance_disabled"] ||
          [reason isEqualToString:@"confirmation_denied"] || [reason isEqualToString:@"confirmation_timeout"];
      const auto state = policy_failure ? CrossDeskConnectionStateFailed
                                       : CrossDeskConnectionStateIncorrectPassword;
      NSString *trust_reason = reason.length ? reason : @"rejected";
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didChangeConnectionState:remoteID:trustReason:)])
          [delegate rtcBridge:self didChangeConnectionState:state remoteID:@"" trustReason:trust_reason];
      });
      return;
    }
    if (DeviceTrustIdentity::IsChallenge(std::string_view(data, size))) {
      const std::string challenge(data, size);
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation] || !self->_state->controller_peer ||
            !self->_state->trust) return;
        auto proof = self->_state->trust->ChallengeResponse(challenge,
            self->_state->identity_base.empty() ? "ios" : self->_state->identity_base, "CrossDesk iOS");
        if (proof && !proof->empty())
          MiniRtcSendReliableDataFrame(self->_state->controller_peer, proof->data(), proof->size(), kControlStream);
      });
      return;
    }
    RemoteAction action{};
    if (!action.from_json(std::string(data, size))) return;
    if (action.type == ControlType::video_codec_status) {
      NSString *encoder = [NSString stringWithUTF8String:action.vcs.encoder];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didUpdateRemoteVideoEncoder:)])
          [delegate rtcBridge:self didUpdateRemoteVideoEncoder:encoder ?: @""];
      });
      return;
    }
    if (action.type == ControlType::privacy_status) {
      const auto message = action.to_json();
      NSData *status = [NSData dataWithBytes:message.data() length:message.size()];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceivePrivacyStatus:)])
          [delegate rtcBridge:self didReceivePrivacyStatus:status];
      });
      return;
    }
    if (action.type == ControlType::session_virtual_display_status) {
      // The wire parser reserves id zero for restored screens. Never let a
      // restored flag on a nonzero id acknowledge a fresh creation.
      const auto &reply = action.virtual_display;
      NSDictionary *raw = [message isKindOfClass:NSDictionary.class] ? message[@"virtual_display"] : nil;
      if (![raw isKindOfClass:NSDictionary.class] ||
          (raw[@"restored"] && ![raw[@"restored"] isEqual:@(reply.request_id == 0)])) return;
      NSString *key = [NSString stringWithUTF8String:reply.display_key.c_str()];
      if (!key) return;
      NSDictionary *status = @{@"request_id": @(reply.request_id), @"create": @(reply.create),
                               @"accepted": @(reply.accepted), @"display_key": key,
                               @"restored": @(reply.request_id == 0)};
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveVirtualDisplayStatus:)])
          [delegate rtcBridge:self didReceiveVirtualDisplayStatus:status];
      });
      return;
    }
    if (action.type == ControlType::display_resolution_status ||
        action.type == ControlType::display_scale_status ||
        action.type == ControlType::restore_display_resolution_status ||
        action.type == ControlType::host_infomation) {
      const auto message = action.to_json();
      NSData *payload = [NSData dataWithBytes:message.data() length:message.size()];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveDisplayResolutions:)])
          [delegate rtcBridge:self didReceiveDisplayResolutions:payload];
      });
      if (action.type != ControlType::host_infomation) return;
    }
    if (action.type == ControlType::video_settings_status) {
      [self notifyVideoSettings:action.vs generation:generation];
      return;
    }
    if (action.type == ControlType::service_status) {
      const BOOL available = action.ss.available;
      NSString *stage = [NSString stringWithUTF8String:action.ss.interactive_stage];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveServiceAvailable:interactiveStage:)]) {
          [delegate rtcBridge:self didReceiveServiceAvailable:available interactiveStage:stage ?: @""];
        }
      });
      return;
    }
    if (action.type != ControlType::host_infomation) return;
    const BOOL supports_video_settings = action.i.supports_video_settings;
    const BOOL supports_text_input = action.i.supports_text_input;
    const auto gamepad_ticket = action.i.gamepad_ticket;
    const bool side_buttons = action.i.supports_mouse_side_buttons;
    dispatch_async(_rtcQueue, ^{
      if ([self isControllerGenerationActive:generation]) {
        self->_state->gamepad_ticket = gamepad_ticket;
        self->_state->supports_mouse_side_buttons = side_buttons;
      }
    });
    NSString *platform = [NSString stringWithUTF8String:
        crossdesk::HostPlatformName(action.i.platform)];
    NSString *host_name = [[NSString alloc]
        initWithBytes:action.i.host_name
               length:action.i.host_name_size
             encoding:NSUTF8StringEncoding];
    NSString *app_version = crossdesk::IsValidAppVersion(action.i.app_version)
        ? [NSString stringWithUTF8String:action.i.app_version] : nil;
    NSString *capture_method = [NSString stringWithUTF8String:action.i.capture_method];
    NSMutableArray<NSString *> *display_names =
        [NSMutableArray arrayWithCapacity:action.i.display_num];
    NSMutableArray<NSValue *> *display_sizes =
        [NSMutableArray arrayWithCapacity:action.i.display_num];
    for (std::size_t index = 0; index < action.i.display_num; ++index) {
      NSString *name = action.i.display_list && action.i.display_list[index]
          ? [NSString stringWithUTF8String:action.i.display_list[index]]
          : nil;
      [display_names addObject:name ?: @""];
      const int width = action.i.left && action.i.right
          ? std::max(action.i.right[index] - action.i.left[index], 0)
          : 0;
      const int height = action.i.top && action.i.bottom
          ? std::max(action.i.bottom[index] - action.i.top[index], 0)
          : 0;
      [display_sizes addObject:[NSValue valueWithCGSize:CGSizeMake(width,
                                                                  height)]];
    }
    crossdesk::FreeRemoteAction(action);
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceiveHostName:appVersion:captureMethod:platform:displayNames:
                                  displaySizes:supportsVideoSettings:supportsTextInput:)]) {
        [delegate rtcBridge:self
            didReceiveHostName:host_name ?: @""
                    appVersion:app_version ?: @""
                 captureMethod:capture_method ?: @""
                      platform:platform
                  displayNames:display_names
                  displaySizes:display_sizes
         supportsVideoSettings:supports_video_settings
             supportsTextInput:supports_text_input];
      }
    });
    return;
  }

  if (source == kDataStream) {
    if (!crossdesk::mobile_cursor::IsPosition({data, size})) return;
    // A busy main queue must not replay the pointer's old trajectory.
    // Retain only the latest position. Artwork below remains ordered.
    {
      std::lock_guard lock(_pendingCursorMutex);
      if (![self isControllerGenerationActive:generation]) return;
      const bool posted = _pendingCursorGeneration != 0;
      memcpy(_pendingCursor.data(), data, size);
      _pendingCursorGeneration = generation;
      if (posted) return;
    }
    DispatchMain(^{
      crossdesk::mobile_cursor::Position sample;
      uint64_t current;
      {
        std::lock_guard lock(self->_pendingCursorMutex);
        sample = self->_pendingCursor;
        current = self->_pendingCursorGeneration;
        self->_pendingCursorGeneration = 0;
      }
      if (![self isControllerGenerationActive:current]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveCursorPacket:)]) {
        NSData *packet = [NSData dataWithBytes:sample.data() length:sample.size()];
        [delegate rtcBridge:self didReceiveCursorPacket:packet];
      }
    });
    return;
  }
  if (source == kMouseStream) {
    if (size > crossdesk::kMaxCursorImageEncodedBytes + 2048) return;
    RemoteAction action{};
    if (!action.from_json(std::string(data, size))) return;
    if (action.type != ControlType::cursor_state) {
      crossdesk::FreeRemoteAction(action);
      return;
    }
    const auto bytes = crossdesk::mobile_cursor::Appearance(action);
    NSData *packet = bytes.empty() ? nil : [NSData dataWithBytes:bytes.data() length:bytes.size()];
    const BOOL visible = action.cs.visible;
    const NSInteger shape = static_cast<NSInteger>(action.cs.shape);
    const BOOL position_update = action.cs.position_update;
    const BOOL position_valid = action.cs.position_valid;
    const float position_x = action.cs.x;
    const float position_y = action.cs.y;
    const float visual_offset_x = action.cs.visual_offset_x;
    const float visual_offset_y = action.cs.visual_offset_y;
    const NSInteger display_index = action.cs.display_id;
    const uint32_t sequence = action.cs.seq;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      if (packet && [self.delegate respondsToSelector:@selector(rtcBridge:didReceiveCursorPacket:)])
        [self.delegate rtcBridge:self didReceiveCursorPacket:packet];
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceiveCursorVisible:shape:
                                    positionUpdate:positionValid:x:y:
                                    visualOffsetX:visualOffsetY:displayIndex:
                                    sequence:)]) {
        [delegate rtcBridge:self
            didReceiveCursorVisible:visible
                              shape:shape
                     positionUpdate:position_update
                      positionValid:position_valid
                                  x:position_x
                                  y:position_y
                      visualOffsetX:visual_offset_x
                      visualOffsetY:visual_offset_y
                       displayIndex:display_index
                           sequence:sequence];
      }
    });
    return;
  }

  if (source == kClipboardStream) {
    if (size > kMaxClipboardBytes || std::memchr(data, '\0', size)) return;
    NSString *text = [[NSString alloc] initWithBytes:data
                                              length:size
                                            encoding:NSUTF8StringEncoding];
    if (!text) return;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceiveClipboardText:)]) {
        [delegate rtcBridge:self didReceiveClipboardText:text];
      }
    });
    return;
  }

  if (source == kFileFeedbackStream) {
    FileTransferAck ack{};
    if (!crossdesk::DecodeFileTransferAck(data, size, &ack)) return;

    const auto received = Session::Clock::now();
    dispatch_async(_fileQueue, ^{
      if (![self isControllerGenerationActive:generation]) return;
      std::shared_ptr<OutgoingFile> outgoing;
      {
        std::lock_guard lock(self->_fileMutex);
        auto it = self->_state->outgoing_files.find(ack.file_id);
        if (it == self->_state->outgoing_files.end()) return;
        outgoing = it->second;
      }
      const auto packet = crossdesk::EncodeFileTransferAck(ack);
      outgoing->session->Ack(packet.data(), packet.size(), received);
    });
    return;
  }

  if (source != kFileStream) return;
  crossdesk::FileChunkView chunk;
  if (!crossdesk::DecodeFileChunk(data, size, &chunk)) return;
  const crossdesk::FileChunkHeader& header = chunk.header;

  NSURL *completed_url = nil;
  NSString *progress_name = nil;
  double progress = 0;
  FileTransferAck ack{};
  ack.magic = kFileAckMagic;
  ack.file_id = header.file_id;
  ack.acked_offset = header.offset;
  ack.total_size = header.total_size;

  {
    std::lock_guard<std::mutex> lock(_fileMutex);
    auto it = _state->incoming_files.find(header.file_id);
    if (it == _state->incoming_files.end()) {
      if ((header.flags & 0x01) == 0) return;
      NSString *raw_name = !chunk.file_name.empty()
          ? [[NSString alloc] initWithBytes:chunk.file_name.data()
                                     length:chunk.file_name.size()
                                   encoding:NSUTF8StringEncoding]
          : nil;
      NSString *safe_name = raw_name.lastPathComponent;
      safe_name = [safe_name stringByReplacingOccurrencesOfString:@"\\"
                                                        withString:@"_"];
      safe_name = [safe_name stringByReplacingOccurrencesOfString:@":"
                                                        withString:@"_"];
      if (safe_name.length == 0 || [safe_name isEqualToString:@"."] ||
          [safe_name isEqualToString:@".."]) {
        safe_name = [NSString stringWithFormat:@"received_%u", header.file_id];
      }

      NSURL *documents = [[NSFileManager defaultManager]
          URLsForDirectory:NSDocumentDirectory
                 inDomains:NSUserDomainMask].firstObject;
      NSURL *directory = [documents URLByAppendingPathComponent:@"Received"
                                                    isDirectory:YES];
      [[NSFileManager defaultManager] createDirectoryAtURL:directory
                               withIntermediateDirectories:YES
                                                attributes:nil
                                                     error:nil];
      NSURL *target = [directory URLByAppendingPathComponent:safe_name];
      if ([[NSFileManager defaultManager] fileExistsAtPath:target.path]) {
        NSString *stem = safe_name.stringByDeletingPathExtension;
        NSString *extension = safe_name.pathExtension;
        NSString *unique = extension.length > 0
            ? [NSString stringWithFormat:@"%@_%u.%@", stem, header.file_id,
                                         extension]
            : [NSString stringWithFormat:@"%@_%u", stem, header.file_id];
        target = [directory URLByAppendingPathComponent:unique];
        safe_name = unique;
      }

      FILE *output = std::fopen(target.path.fileSystemRepresentation, "wb+");
      if (!output) return;
      IncomingFile incoming;
      incoming.name = safe_name.UTF8String ?: "file";
      incoming.path = target.path.fileSystemRepresentation ?: "";
      incoming.total_size = header.total_size;
      incoming.handle = output;
      _state->incoming_files.emplace(header.file_id, std::move(incoming));
      it = _state->incoming_files.find(header.file_id);
    }

    IncomingFile &incoming = it->second;
    bool write_ok = incoming.total_size == header.total_size &&
                    fseeko(incoming.handle, static_cast<off_t>(header.offset),
                           SEEK_SET) == 0;
    if (write_ok && chunk.payload_size > 0) {
      write_ok = std::fwrite(chunk.payload, 1, chunk.payload_size,
                             incoming.handle) == chunk.payload_size;
    }
    if (!write_ok) {
      ack.flags |= 0x02;
      std::fclose(incoming.handle);
      _state->incoming_files.erase(it);
    } else {
      ack.acked_offset = header.offset + chunk.payload_size;
      incoming.received = std::max(incoming.received, ack.acked_offset);
      progress_name = [NSString stringWithUTF8String:incoming.name.c_str()];
      progress = incoming.total_size == 0
          ? 1
          : std::clamp(static_cast<double>(incoming.received) /
                           static_cast<double>(incoming.total_size),
                       0.0, 1.0);
      const bool completed = (header.flags & 0x02) != 0 ||
                             incoming.received >= incoming.total_size;
      if (completed) {
        ack.flags |= 0x01;
        std::fflush(incoming.handle);
        std::fclose(incoming.handle);
        completed_url = [NSURL fileURLWithPath:
            [NSString stringWithUTF8String:incoming.path.c_str()]];
        _state->incoming_files.erase(it);
      }
    }
  }

  dispatch_async(_rtcQueue, ^{
    if ([self isControllerGenerationActive:generation] && self->_state->controller_peer) {
      const auto encoded_ack =
          crossdesk::EncodeFileTransferAck(ack);
      MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                            encoded_ack.data(), encoded_ack.size(),
                            kFileFeedbackStream);
    }
  });
  if (progress_name) {
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didUpdateFileTransfer:progress:sending:)]) {
        [delegate rtcBridge:self
            didUpdateFileTransfer:progress_name
                         progress:progress
                          sending:NO];
      }
      if (completed_url &&
          [delegate respondsToSelector:
              @selector(rtcBridge:didReceiveFileAtURL:)]) {
        [delegate rtcBridge:self didReceiveFileAtURL:completed_url];
      }
    });
  }
}

- (void)handleStats:(const MiniRtcNetTrafficStats *)stats
               mode:(MiniRtcTraversalMode)mode
         generation:(uint64_t)generation {
  if (!stats || ![self isControllerGenerationActive:generation]) return;
  if (mode != MiniRtcTraversalUnknown)
    _state->file_pacer->Observe(crossdesk::file_transfer::TransferNetwork(mode, *stats));
  const auto traffic = [](const MiniRtcInboundStats &inbound,
                          const MiniRtcOutboundStats &outbound) {
    return CrossDeskTrafficStats{inbound.bitrate, outbound.bitrate,
                                 inbound.loss_rate};
  };
  const CrossDeskNetworkStats snapshot{
      traffic(stats->video_inbound_stats, stats->video_outbound_stats),
      traffic(stats->audio_inbound_stats, stats->audio_outbound_stats),
      traffic(stats->data_inbound_stats, stats->data_outbound_stats),
      traffic(stats->total_inbound_stats, stats->total_outbound_stats),
      stats->rtt_ms, static_cast<BOOL>(stats->srtp_active),
      mode == MiniRtcTraversalMode::MiniRtcTraversalLan ? CrossDeskTraversalModeLan
      : mode == MiniRtcTraversalMode::MiniRtcTraversalP2P ? CrossDeskTraversalModeDirect
      : mode == MiniRtcTraversalMode::MiniRtcTraversalRelay ? CrossDeskTraversalModeRelay
                                    : CrossDeskTraversalModeUnknown,
      static_cast<BOOL>(stats->audio_data_srtp_active)};
  NSString *decoder = [[NSString alloc]
      initWithBytes:stats->video_decoder
             length:strnlen(stats->video_decoder, sizeof(stats->video_decoder))
           encoding:NSUTF8StringEncoding];
  NSString *localEndpoint = [NSString stringWithUTF8String:stats->local_endpoint];
  NSString *remoteEndpoint = [NSString stringWithUTF8String:stats->remote_endpoint];
  DispatchMain(^{
    // Disconnect/reconnect can happen while this report waits on the UI queue.
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didUpdateNetworkStats:localDecoder:localEndpoint:remoteEndpoint:)]) {
      [delegate rtcBridge:self didUpdateNetworkStats:snapshot localDecoder:decoder ?: @""
            localEndpoint:localEndpoint remoteEndpoint:remoteEndpoint];
    }
  });
}

@end
