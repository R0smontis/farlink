/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CREDENTIAL_CACHE_H_
#define _CREDENTIAL_CACHE_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "access_password.h"

namespace crossdesk::credential_cache {
inline constexpr uint32_t kMagic = 0x33444358;
inline constexpr uint32_t kLegacyVersion = 3;
inline constexpr uint32_t kVersion = 4;
inline constexpr std::size_t kIdentityCapacity = 9 + 1 + access_password::kMaxLength + 1;
inline constexpr char kCacheName[] = "secure_cache_v4.enc";

struct CacheV1 {
  char client_id_with_password[17];
  int language;
  // Reserved legacy slots: retain the on-disk cache layout.
  int legacy_video_quality;
  int legacy_video_frame_rate;
  int video_encode_format;
  bool legacy_enable_hardware_video_codec;
  bool enable_turn;
  bool enable_srtp;
  unsigned char key[16];
  unsigned char iv[16];
};

struct CacheV2 {
  char client_id_with_password[17];
  int language;
  // Reserved legacy slots: retain the on-disk cache layout.
  int legacy_video_quality;
  int legacy_video_frame_rate;
  int video_encode_format;
  bool legacy_enable_hardware_video_codec;
  bool enable_turn;
  bool enable_srtp;
  unsigned char key[16];
  unsigned char iv[16];
  char self_hosted_id[17];
};

struct CacheV3 {
  uint32_t magic;
  uint32_t version;
  CacheV2 base;
  char pending_identity[17];
  char pending_server_host[256];
  int pending_server_port;
  bool pending_self_hosted;
  char pending_request_id[64];
  uint32_t checksum;
};

struct CacheV4 {
  uint32_t magic;
  uint32_t version;
  char client_id_with_password[kIdentityCapacity];
  char self_hosted_id[kIdentityCapacity];
  unsigned char key[16];
  unsigned char iv[16];
  char pending_identity[kIdentityCapacity];
  char pending_server_host[256];
  int pending_server_port;
  bool pending_self_hosted;
  char pending_request_id[64];
  uint32_t checksum;
};

inline constexpr std::string_view PasswordPart(std::string_view identity) {
  const auto at = identity.find('@');
  return at == std::string_view::npos ? std::string_view{} : identity.substr(at + 1);
}

inline constexpr bool ValidIdentity(std::string_view identity) {
  return identity.size() > 10 && identity[9] == '@' &&
      identity.substr(0, 9).find_first_not_of("0123456789") == std::string_view::npos &&
      access_password::Valid(PasswordPart(identity));
}


inline uint32_t Checksum(const void* data, size_t size) {
  const auto* bytes = static_cast<const unsigned char*>(data);
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < size; ++i) { hash ^= bytes[i]; hash *= 16777619u; }
  return hash;
}
inline bool Valid(const CacheV3& cache) {
  return cache.magic == kMagic && cache.version == kLegacyVersion &&
      cache.checksum == Checksum(&cache, offsetof(CacheV3, checksum));
}
inline bool Valid(const CacheV4& cache) {
  return cache.magic == kMagic && cache.version == kVersion &&
      cache.checksum == Checksum(&cache, offsetof(CacheV4, checksum));
}

inline void Seal(CacheV4& cache) {
  cache.magic = kMagic;
  cache.version = kVersion;
  cache.checksum = Checksum(&cache, offsetof(CacheV4, checksum));
}

inline CacheV4 Upgrade(const CacheV2& legacy) {
  CacheV4 next{};
  std::memcpy(next.client_id_with_password, legacy.client_id_with_password,
              sizeof(legacy.client_id_with_password) - 1);
  std::memcpy(next.self_hosted_id, legacy.self_hosted_id,
              sizeof(legacy.self_hosted_id) - 1);
  std::memcpy(next.key, legacy.key, sizeof(legacy.key));
  std::memcpy(next.iv, legacy.iv, sizeof(legacy.iv));
  return next;
}

inline CacheV4 Upgrade(const CacheV3& legacy) {
  auto next = Upgrade(legacy.base);
  std::memcpy(next.pending_identity, legacy.pending_identity,
              sizeof(legacy.pending_identity) - 1);
  std::memcpy(next.pending_server_host, legacy.pending_server_host,
              sizeof(legacy.pending_server_host) - 1);
  next.pending_server_port = legacy.pending_server_port;
  next.pending_self_hosted = legacy.pending_self_hosted;
  std::memcpy(next.pending_request_id, legacy.pending_request_id,
              sizeof(legacy.pending_request_id) - 1);
  return next;
}
}  // namespace crossdesk::credential_cache

#endif