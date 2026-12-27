#include "thumbnail.h"

#include "common/access_password.h"
#include "platform/common/desktop_wallpaper_preview.h"
#include <stream_names.h>

#include <openssl/aes.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <atomic>

#include <cmath>
#include <cstdio>
#include <iomanip>
#include <memory>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "libyuv.h"
#include "private_file.h"
#include "rd_log.h"
#include "network/lan/wake_on_lan.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace crossdesk {
namespace {
constexpr char kPasswordPrefix[] = "v3:";
constexpr char kPasswordAad[] = "farlink.recent-password.v3";
constexpr std::size_t kPasswordNonceSize = 12;
constexpr std::size_t kPasswordTagSize = 16;

void Wipe(std::string& value) {
  if (!value.empty()) OPENSSL_cleanse(value.data(), value.size());
  value.clear();
}

bool IsPasswordV3(const std::string& value) {
  return value.rfind(kPasswordPrefix, 0) == 0;
}

std::string PasswordCiphertext(const std::string& password,
                               const unsigned char* key) {
  if (password.empty()) return {};
  unsigned char nonce[kPasswordNonceSize];
  unsigned char tag[kPasswordTagSize];
  if (RAND_bytes(nonce, sizeof(nonce)) != 1) return {};
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return {};
  std::vector<unsigned char> ciphertext(password.size());
  int length = 0;
  int total = 0;
  bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, sizeof(nonce), nullptr) == 1 &&
      EVP_EncryptInit_ex(ctx, nullptr, nullptr, key, nonce) == 1 &&
      EVP_EncryptUpdate(ctx, nullptr, &length,
                        reinterpret_cast<const unsigned char*>(kPasswordAad),
                        sizeof(kPasswordAad) - 1) == 1 &&
      EVP_EncryptUpdate(ctx, ciphertext.data(), &length,
                        reinterpret_cast<const unsigned char*>(password.data()),
                        static_cast<int>(password.size())) == 1;
  if (ok) total = length;
  if (ok && EVP_EncryptFinal_ex(ctx, ciphertext.data() + total, &length) == 1)
    total += length;
  else ok = false;
  if (ok && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, sizeof(tag), tag) != 1)
    ok = false;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) return {};
  std::vector<unsigned char> encoded;
  encoded.insert(encoded.end(), nonce, nonce + sizeof(nonce));
  encoded.insert(encoded.end(), tag, tag + sizeof(tag));
  encoded.insert(encoded.end(), ciphertext.begin(), ciphertext.begin() + total);
  constexpr char hex[] = "0123456789abcdef";
  std::string result = std::string(kPasswordPrefix);
  result.reserve(result.size() + encoded.size() * 2);
  for (const auto byte : encoded) {
    result.push_back(hex[byte >> 4]);
    result.push_back(hex[byte & 0x0f]);
  }
  OPENSSL_cleanse(encoded.data(), encoded.size());
  return result;
}

std::string PasswordPlaintext(const std::string& encoded,
                              const unsigned char* key) {
  constexpr std::size_t prefix_size = sizeof(kPasswordPrefix) - 1;
  if (!IsPasswordV3(encoded) || encoded.size() <= prefix_size) return {};
  const std::size_t hex_size = encoded.size() - prefix_size;
  if ((hex_size & 1) != 0 ||
      hex_size > 2 * (kPasswordNonceSize + kPasswordTagSize +
                      access_password::kMaxLength))
    return {};
  std::vector<unsigned char> bytes(hex_size / 2);
  size_t length = 0;
  if (OPENSSL_hexstr2buf_ex(bytes.data(), bytes.size(), &length,
                            encoded.c_str() + prefix_size, '\0') != 1 ||
      length != bytes.size() ||
      length < kPasswordNonceSize + kPasswordTagSize)
    return {};
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return {};
  const auto* nonce = bytes.data();
  const auto* tag = nonce + kPasswordNonceSize;
  const auto* ciphertext = tag + kPasswordTagSize;
  const auto ciphertext_size = length - kPasswordNonceSize - kPasswordTagSize;
  std::string result(ciphertext_size, '\0');
  int written = 0;
  bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, nullptr,
                               nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kPasswordNonceSize,
                          nullptr) == 1 &&
      EVP_DecryptInit_ex(ctx, nullptr, nullptr, key, nonce) == 1 &&
      EVP_DecryptUpdate(ctx, nullptr, &written,
                        reinterpret_cast<const unsigned char*>(kPasswordAad),
                        sizeof(kPasswordAad) - 1) == 1 &&
      EVP_DecryptUpdate(ctx, reinterpret_cast<unsigned char*>(result.data()),
                        &written, ciphertext,
                        static_cast<int>(ciphertext_size)) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kPasswordTagSize,
                          const_cast<unsigned char*>(tag)) == 1;
  int final_length = 0;
  if (ok && EVP_DecryptFinal_ex(
                ctx, reinterpret_cast<unsigned char*>(result.data()) + written,
                &final_length) != 1)
    ok = false;
  EVP_CIPHER_CTX_free(ctx);
  OPENSSL_cleanse(bytes.data(), bytes.size());
  if (!ok) {
    Wipe(result);
    return {};
  }
  result.resize(static_cast<size_t>(written + final_length));
  return result;
}


// Keep enough detail for high-DPI cards, independently of the display used
// when the session closes. Preserve the source aspect ratio without bars.
constexpr int kPreviewMaxEdge = 1024;

void AppendImageBytes(void* output, void* data, int size) {
  static_cast<std::string*>(output)->append(static_cast<const char*>(data), size);
}

bool ScaleNv12ToABGR(const char* src, int src_w, int src_h, int dst_w,
                     int dst_h, uint8_t* dst_rgba) {
  const auto* y = reinterpret_cast<const uint8_t*>(src);
  const auto* uv = y + size_t(src_w) * src_h;
  const int src_cw = (src_w + 1) / 2, src_ch = (src_h + 1) / 2;
  const int dst_cw = (dst_w + 1) / 2, dst_ch = (dst_h + 1) / 2;
  std::vector<uint8_t> y_i420(size_t(src_w) * src_h);
  std::vector<uint8_t> u_i420(size_t(src_cw) * src_ch);
  std::vector<uint8_t> v_i420(u_i420.size());
  if (libyuv::NV12ToI420(y, src_w, uv, src_cw * 2, y_i420.data(), src_w,
                         u_i420.data(), src_cw, v_i420.data(), src_cw,
                         src_w, src_h) != 0)
    return false;

  std::vector<uint8_t> y_fit(size_t(dst_w) * dst_h);
  std::vector<uint8_t> u_fit(size_t(dst_cw) * dst_ch);
  std::vector<uint8_t> v_fit(u_fit.size());
  if (libyuv::I420Scale(y_i420.data(), src_w, u_i420.data(), src_cw,
                        v_i420.data(), src_cw, src_w, src_h, y_fit.data(), dst_w,
                        u_fit.data(), dst_cw, v_fit.data(), dst_cw, dst_w,
                        dst_h, libyuv::kFilterBox) != 0)
    return false;
  return libyuv::I420ToABGR(y_fit.data(), dst_w, u_fit.data(), dst_cw,
                            v_fit.data(), dst_cw, dst_rgba, dst_w * 4,
                            dst_w, dst_h) == 0;
}

}  // namespace

namespace wallpaper_preview {
namespace {
constexpr size_t kMaxBase64 = (kMaxBytes + 2) / 3 * 4;
static_assert(kMaxBase64 + 256 < kMaxWireBytes);
}  // namespace

std::string Message(const Image& image) {
  if (image.width <= 0 || image.width > kMaxWidth || image.height <= 0 ||
      image.height > kMaxHeight || image.jpeg.empty() || image.jpeg.size() > kMaxBytes)
    return {};
  std::string base64(4 * ((image.jpeg.size() + 2) / 3) + 1, '\0');
  const int count = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(base64.data()),
      reinterpret_cast<const unsigned char*>(image.jpeg.data()), static_cast<int>(image.jpeg.size()));
  if (count <= 0) return {};
  base64.resize(count);
  return nlohmann::json{{"type", kType}, {"mime", "image/jpeg"},
                        {"width", image.width}, {"height", image.height},
                        {"data_b64", std::move(base64)}}.dump();
}

std::vector<std::string> ChunkMessages(const Image& image) {
  if (image.width <= 0 || image.width > kMaxWidth || image.height <= 0 ||
      image.height > kMaxHeight || image.jpeg.empty() || image.jpeg.size() > kMaxBytes)
    return {};
  std::string base64(4 * ((image.jpeg.size() + 2) / 3) + 1, '\0');
  const int count = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(base64.data()),
      reinterpret_cast<const unsigned char*>(image.jpeg.data()), static_cast<int>(image.jpeg.size()));
  if (count <= 0) return {};
  base64.resize(static_cast<size_t>(count));
  std::string single = nlohmann::json{{"type", kType}, {"mime", "image/jpeg"},
                                      {"width", image.width}, {"height", image.height},
                                      {"data_b64", base64}}.dump();
  if (single.size() <= kMaxSingleFrameBytes) {
    return {std::move(single)};
  }
  static std::atomic<uint64_t> next_id{1};
  const uint64_t transfer_id = next_id.fetch_add(1, std::memory_order_relaxed);
  const size_t total = (base64.size() + kChunkBase64Bytes - 1) / kChunkBase64Bytes;
  if (total == 0 || total > kMaxChunks) return {};
  std::vector<std::string> frames;
  frames.reserve(total);
  for (size_t i = 0; i < total; ++i) {
    const size_t start = i * kChunkBase64Bytes;
    const size_t len = std::min(kChunkBase64Bytes, base64.size() - start);
    frames.push_back(nlohmann::json{
        {"type", kChunkType},
        {"id", transfer_id},
        {"index", i},
        {"total", total},
        {"width", image.width},
        {"height", image.height},
        {"data", base64.substr(start, len)},
    }.dump());
  }
  return frames;
}

std::shared_ptr<const std::string> ChunkAssembler::Feed(std::string_view message,
                                                        bool* matched) {
  if (matched) *matched = false;
  if (message.size() > kMaxSingleFrameBytes * 2 ||
      message.find(kChunkType) == std::string_view::npos)
    return {};
  const auto object = nlohmann::json::parse(message, nullptr, false);
  const auto type_it = object.is_object() ? object.find("type") : object.end();
  if (type_it == object.end() || !type_it->is_string() ||
      type_it->get_ref<const std::string&>() != kChunkType)
    return {};
  if (matched) *matched = true;
  if (!object.contains("id") || !object["id"].is_number_unsigned() ||
      !object.contains("index") || !object["index"].is_number_unsigned() ||
      !object.contains("total") || !object["total"].is_number_unsigned() ||
      !object.contains("width") || !object["width"].is_number_integer() ||
      !object.contains("height") || !object["height"].is_number_integer() ||
      !object.contains("data") || !object["data"].is_string()) {
    return {};
  }
  const uint64_t id = object["id"].get<uint64_t>();
  const size_t index = object["index"].get<size_t>();
  const size_t total = object["total"].get<size_t>();
  const int width = object["width"].get<int>();
  const int height = object["height"].get<int>();
  const auto& piece = object["data"].get_ref<const std::string&>();
  if (!id || !total || total > kMaxChunks || index >= total ||
      width <= 0 || width > kMaxWidth || height <= 0 || height > kMaxHeight ||
      piece.empty() || piece.size() > kChunkBase64Bytes + 16) {
    return {};
  }
  if (id != id_ || total != total_ || width != width_ || height != height_) {
    Reset();
    id_ = id;
    total_ = total;
    width_ = width;
    height_ = height;
    chunks_.assign(total, {});
  }
  if (chunks_[index].empty()) {
    chunks_[index] = piece;
    ++received_;
  }
  if (received_ < total_) return {};
  std::string joined;
  size_t total_len = 0;
  for (const auto& c : chunks_) total_len += c.size();
  if (total_len == 0 || total_len > kMaxBase64) {
    Reset();
    return {};
  }
  joined.reserve(total_len);
  for (const auto& c : chunks_) joined.append(c);
  const std::string full = nlohmann::json{
      {"type", kType},
      {"mime", "image/jpeg"},
      {"width", width_},
      {"height", height_},
      {"data_b64", std::move(joined)},
  }.dump();
  Reset();
  return Parse(full);
}


std::shared_ptr<const std::string> Parse(std::string_view message, bool* matched) {
  if (matched) *matched = false;
  if (message.size() > kMaxWireBytes || message.find(kType) == std::string_view::npos) return {};
  const auto object = nlohmann::json::parse(message, nullptr, false);
  const auto type_it = object.is_object() ? object.find("type") : object.end();
  if (type_it == object.end() || !type_it->is_string() ||
      type_it->get_ref<const std::string&>() != kType) return {};
  if (matched) *matched = true;
  const auto mime_it = object.find("mime");
  if (mime_it == object.end() || !mime_it->is_string() ||
      mime_it->get_ref<const std::string&>() != "image/jpeg" ||
      !object.contains("width") || !object["width"].is_number_integer() ||
      !object.contains("height") || !object["height"].is_number_integer()) return {};
  const auto data = object.find("data_b64");
  if (data == object.end() || !data->is_string()) return {};
  const auto& encoded = data->get_ref<const std::string&>();
  if (encoded.empty() || encoded.size() > kMaxBase64 || encoded.size() % 4) return {};
  const size_t padding =
      (encoded.size() >= 2 && encoded[encoded.size() - 2] == '=' && encoded.back() == '=')
          ? 2
          : (!encoded.empty() && encoded.back() == '=' ? 1 : 0);
  if (encoded.find('=') < encoded.size() - padding) return {};
  auto jpeg = std::make_shared<std::string>(encoded.size() / 4 * 3, '\0');
  const int count = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(jpeg->data()),
      reinterpret_cast<const unsigned char*>(encoded.data()), static_cast<int>(encoded.size()));
  if (count != static_cast<int>(jpeg->size())) return {};
  jpeg->resize(jpeg->size() - padding);
  if (jpeg->size() < 4 || jpeg->size() > kMaxBytes ||
      jpeg->compare(0, 2, "\xff\xd8", 2) != 0 ||
      jpeg->compare(jpeg->size() - 2, 2, "\xff\xd9", 2) != 0)
    return {};
  const auto* bytes = reinterpret_cast<const unsigned char*>(jpeg->data());
  int width = 0, height = 0, channels = 0;
  if (!stbi_info_from_memory(bytes, static_cast<int>(jpeg->size()), &width, &height, &channels) ||
      width <= 0 || width > kMaxWidth || height <= 0 || height > kMaxHeight ||
      object["width"] != width || object["height"] != height) return {};
  // Reject broken wallpaper before it can replace the last valid image.
  const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> decoded(
      stbi_load_from_memory(bytes, static_cast<int>(jpeg->size()), &width, &height, &channels, 3),
      stbi_image_free);
  return decoded ? jpeg : nullptr;
}

#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
Image ReadFile(const std::filesystem::path& path) {
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error)) return {};
#ifdef _WIN32
  FILE* file = _wfopen(path.c_str(), L"rb");
#else
  FILE* file = std::fopen(path.c_str(), "rb");
#endif
  if (!file) return {};
  std::unique_ptr<FILE, decltype(&std::fclose)> close_file(file, std::fclose);
  int w = 0, h = 0, channels = 0;
  if (!stbi_info_from_file(file, &w, &h, &channels) || w <= 0 || h <= 0 ||
      w > 32768 || h > 32768 || size_t(w) * h > 64 * 1024 * 1024) return {};
  const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> source(
      stbi_load_from_file(file, &w, &h, &channels, 4), stbi_image_free);
  if (!source) return {};
  const double scale = std::min({1.0, double(kMaxWidth) / w, double(kMaxHeight) / h});
  Image image;
  std::vector<uint8_t> scaled;
  for (double factor : {scale, scale * 0.65}) {
    image.width = std::max(1, int(std::lround(w * factor)));
    image.height = std::max(1, int(std::lround(h * factor)));
    const uint8_t* pixels = source.get();
    if (w != image.width || h != image.height) {
      scaled.resize(size_t(image.width) * image.height * 4);
      if (libyuv::ARGBScale(source.get(), w * 4, w, h, scaled.data(), image.width * 4,
                            image.width, image.height, libyuv::kFilterBox) != 0) return {};
      pixels = scaled.data();
    }
    for (int quality : {86, 84, 80, 74, 66, 58}) {
      image.jpeg.clear();
      if (!stbi_write_jpg_to_func(AppendImageBytes, &image.jpeg, image.width,
                                  image.height, 4, pixels, quality)) return {};
      if (image.jpeg.size() <= kMaxBytes) return image;
    }
  }
  return {};
}
#endif
}  // namespace wallpaper_preview

Thumbnail::Thumbnail(std::string save_path) {
  if (!save_path.empty()) {
    save_path_ = save_path;
  }

  if (RAND_bytes(aes128_key_, sizeof(aes128_key_)) != 1 ||
      RAND_bytes(aes128_iv_, sizeof(aes128_iv_)) != 1)
    throw std::runtime_error("Secure random source unavailable");
  private_file::EnsureDirectory(save_path_, true);
}

Thumbnail::Thumbnail(std::string save_path, unsigned char* aes128_key,
                     unsigned char* aes128_iv) {
  if (!save_path.empty()) {
    save_path_ = save_path;
  }

  std::memcpy(aes128_key_, aes128_key, sizeof(aes128_key_));
  std::memcpy(aes128_iv_, aes128_iv, sizeof(aes128_iv_));
  private_file::EnsureDirectory(save_path_, true);
}

namespace {

bool IsRemoteId(const std::string& id) {
  return id.size() == 9 &&
         std::all_of(id.begin(), id.end(),
                     [](unsigned char c) { return c >= '0' && c <= '9'; });
}

bool IsLanRecordId(const std::string& id) {
  return id.size() == 68 && id.rfind("lan-", 0) == 0 &&
         std::all_of(id.begin() + 4, id.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

bool IsLowerHex(const std::string& value, size_t bytes) {
  return value.size() == bytes * 2 &&
         std::all_of(value.begin(), value.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}
std::string ConnectionKey(const Thumbnail::RecentConnection& connection) {
  if (!connection.lan.device_id.empty()) return connection.remote_id;
  return connection.remote_id + (connection.remember_password ? "Y" : "N") +
         connection.remote_host_name +
         (connection.remember_password ? "@" + connection.password : "");
}

}  // namespace

std::string Thumbnail::LanRecordId(const std::string& device_id) {
  unsigned char digest[32]{};
  unsigned int size = 0;
  const std::string input = "lan_direct/" + device_id;
  if (EVP_Digest(input.data(), input.size(), digest, &size, EVP_sha256(),
                 nullptr) != 1 ||
      size != 32)
    return {};
  std::ostringstream text;
  text << "lan-" << std::hex << std::setfill('0');
  for (const auto byte : digest) text << std::setw(2) << unsigned(byte);
  return text.str();
}

std::string Thumbnail::PairedContactRecordId(const std::string& public_key) {
  if (!IsLowerHex(public_key, 32)) return {};
  unsigned char digest[32]{};
  unsigned int size = 0;
  const std::string input = "paired_contact/" + public_key;
  if (EVP_Digest(input.data(), input.size(), digest, &size, EVP_sha256(),
                 nullptr) != 1 ||
      size != 32)
    return {};
  std::ostringstream text;
  text << "lan-" << std::hex << std::setfill('0');
  for (const auto byte : digest) text << std::setw(2) << unsigned(byte);
  return text.str();
}

bool Thumbnail::WriteRecord(const RecentConnection& connection) {
  if (connection.remember_password && !connection.auto_paired &&
      !access_password::Valid(connection.password))
    return false;
  const auto password = connection.remember_password && !connection.auto_paired
      ? PasswordCiphertext(connection.password, aes128_key_) : "";
  if (connection.remember_password && !connection.auto_paired && password.empty()) return false;
  const auto path =
      std::filesystem::path(save_path_) / (connection.remote_id + ".json");
  nlohmann::json record = {
      {"version", 2},
      {"kind", connection.auto_paired
                   ? "paired_contact"
                   : (connection.lan.device_id.empty() ? "cloud_id"
                                                       : "lan_direct")},
      {"lan",
       {{"address", connection.lan.address},
        {"port", connection.lan.port},
        {"device_id", connection.lan.device_id}}},
      {"remote_id", connection.remote_id},
      {"host_name", connection.remote_host_name},
      {"password", password},
      {"platform", HostPlatformName(connection.platform)}};
  if (!connection.lan.certificate_sha256.empty())
    record["lan"]["certificate_sha256"] = connection.lan.certificate_sha256;
  if (connection.auto_paired) {
    record["public_key"] = connection.public_key;
    record["introduced_by"] = connection.introduced_by;
  }
  if (!connection.wake_mac_address.empty())
    record["wake_mac_address"] = connection.wake_mac_address;
  try {
    private_file::EnsureDirectory(save_path_, true);
    private_file::Write(path, record.dump());
  } catch (const std::exception& error) {
    LOG_ERROR("Failed to persist recent connection: {}", error.what());
    return false;
  }
  return true;
}

bool Thumbnail::ReadRecord(const std::filesystem::path& path,
                           RecentConnection* connection) const {
  std::string contents;
  try {
    contents = private_file::Read(path);
  } catch (const std::exception&) {
    try {
      contents = private_file::ReadLegacyAndRestrict(path);
    } catch (const std::exception&) {
      return false;
    }
  }
  const auto record = nlohmann::json::parse(contents, nullptr, false);
  if (!record.is_object()) return false;
  try {
    connection->remote_id = record.value("remote_id", "");
    connection->auto_paired = false;
    connection->public_key.clear();
    connection->introduced_by.clear();
    const auto kind = record.value("kind", "cloud_id");
    if (kind == "lan_direct") {
      const auto& target = record.at("lan");
      connection->lan = {target.at("address"), target.at("device_id"),
                         target.at("port")};
      if (!IsLanRecordId(connection->remote_id) ||
          !IsLowerHex(connection->lan.device_id, 16) ||
          connection->remote_id != LanRecordId(connection->lan.device_id) ||
          !connection->lan.port || connection->lan.port > 65535 ||
          connection->lan.address.empty() ||
          connection->lan.address.size() > 128)
        return false;
      const auto pin = target.value("certificate_sha256", std::string{});
      if (IsLowerHex(pin, 32)) connection->lan.certificate_sha256 = pin;
    } else if (kind == "paired_contact") {
      const auto& target = record.at("lan");
      connection->lan = {target.at("address"), target.at("device_id"),
                         target.at("port")};
      connection->auto_paired = true;
      connection->public_key = record.value("public_key", "");
      connection->introduced_by = record.value("introduced_by", "");
      // Credential-free by construction: a record that carries a password is
      // not one this build wrote and is rejected rather than trusted.
      if (!record.value("password", "").empty() ||
          !IsLowerHex(connection->public_key, 32) ||
          !IsLowerHex(connection->introduced_by, 32) ||
          !IsLanRecordId(connection->remote_id) ||
          connection->remote_id !=
              PairedContactRecordId(connection->public_key) ||
          !IsLowerHex(connection->lan.device_id, 16) ||
          !connection->lan.port || connection->lan.port > 65535 ||
          connection->lan.address.empty() ||
          connection->lan.address.size() > 128)
        return false;
    } else if (kind != "cloud_id" || !IsRemoteId(connection->remote_id))
      return false;
    if (path.stem() != connection->remote_id) return false;
    connection->remote_host_name = record.value("host_name", "");
    const auto password = record.value("password", "");
    if (password.empty()) {
      connection->password.clear();
    } else if (IsPasswordV3(password)) {
      connection->password = PasswordPlaintext(password, aes128_key_);
      if (connection->password.empty() ||
          !access_password::Valid(connection->password))
        return false;
    } else {
      connection->password = AES_decrypt(password, aes128_key_, aes128_iv_);
      if (connection->password.empty() ||
          !access_password::Valid(connection->password))
        return false;
    }
    connection->remember_password = !connection->password.empty();
    connection->wake_mac_address.clear();
    const auto wake_mac = record.value("wake_mac_address", "");
    if (!wake_mac.empty()) {
      const auto parsed = lan::ParseMacAddress(wake_mac);
      if (!parsed) return false;
      connection->wake_mac_address = lan::FormatMacAddress(*parsed);
    }
    connection->platform =
        ParseHostPlatform(record.value("platform", "unknown"));
    connection->image_path.clear();
    if (preview_mode_ != RemotePreviewMode::Disabled) {
      // The desktop cache uses JPEG for validated host wallpaper and PNG
      // for video frames, including the legacy automatic screenshot fallback.
      const auto* extension = preview_mode_ == RemotePreviewMode::Wallpaper ? ".jpg" : ".png";
      const auto image = path.parent_path() / (connection->remote_id + extension);
      if (std::filesystem::is_regular_file(image)) connection->image_path = image;
    }
    return true;
  } catch (const nlohmann::json::exception&) {
    return false;
  }
}

int Thumbnail::SetPreviewMode(RemotePreviewMode mode) {
  std::lock_guard lock(mutex_);
  preview_mode_ = mode;
  if (mode != RemotePreviewMode::Disabled) return 0;
  // Migrate legacy filenames before removing their image contents, preserving
  // credentials, names and recency even when previews have never been enabled.
  std::vector<std::pair<std::string, RecentConnection>> connections;
  return LoadThumbnailLocked(connections);
}

// Called with mutex_ held after the device id and metadata have been validated.
int Thumbnail::SaveEncodedPreview(const std::string& remote_id, const std::string& bytes,
                                  bool jpeg) {
  const auto directory = std::filesystem::path(save_path_);
  try {
    private_file::Write(directory / (remote_id + (jpeg ? ".jpg" : ".png")), bytes);
    return 0;
  } catch (const std::exception& error) {
    LOG_ERROR("Failed to persist recent preview: {}", error.what());
    return -1;
  }
}

int Thumbnail::SaveToThumbnail(const char* nv12, int width, int height,
                               const std::string& remote_id,
                               const std::string& host_name,
                               const std::string& password,
                               HostPlatform platform, const LanTarget* lan,
                               std::string_view wake_mac_address,
                               const std::string* wallpaper_jpeg) {
  std::lock_guard lock(mutex_);
  // Successful connections are history even without saved credentials.
  if (lan ? (!IsLanRecordId(remote_id) ||
             remote_id != LanRecordId(lan->device_id))
          : !IsRemoteId(remote_id))
    return -1;
  RecentConnection connection;
  ReadRecord(std::filesystem::path(save_path_) / (remote_id + ".json"),
             &connection);
  connection.remote_id = remote_id;
  if (!host_name.empty()) connection.remote_host_name = host_name;
  connection.lan = lan ? *lan : LanTarget{};
  connection.auto_paired = false;
  connection.public_key.clear();
  connection.introduced_by.clear();
  if (!password.empty()) {
    connection.password = password;
    connection.remember_password = true;
  } else {
    // Preserve an already-saved password across subsequent metadata/preview
    // saves (02-04). Explicit removal uses ForgetPassword().
    connection.remember_password = !connection.password.empty();
  }
  if (platform != HostPlatform::Unknown) connection.platform = platform;
  if (!wake_mac_address.empty()) {
    const auto wake_mac = lan::ParseMacAddress(wake_mac_address);
    if (!wake_mac) return -1;
    connection.wake_mac_address = lan::FormatMacAddress(*wake_mac);
  }
  if (!WriteRecord(connection)) return -1;

  if (preview_mode_ == RemotePreviewMode::Disabled) {
    for (const char* extension : {".jpg", ".png"}) {
      std::error_code error;
      std::filesystem::remove(std::filesystem::path(save_path_) / (remote_id + extension), error);
      if (error) return -1;
    }
    return 0;
  }
  // A close task may have been queued before the user changed this setting.
  // Leave both the record and any earlier wallpaper intact on a cache miss.
  if (preview_mode_ == RemotePreviewMode::Wallpaper) {
    if (!wallpaper_jpeg || wallpaper_jpeg->empty()) return 0;
    return SaveEncodedPreview(remote_id, *wallpaper_jpeg, true);
  }
  if (nv12 && width > 0 && height > 0) {
    const double scale = std::min(1.0, double(kPreviewMaxEdge) /
                                          std::max(width, height));
    const int image_width = std::max(1, int(std::lround(width * scale)));
    const int image_height = std::max(1, int(std::lround(height * scale)));
    std::vector<uint8_t> rgba(size_t(image_width) * image_height * 4);
    std::string png;
    if (!ScaleNv12ToABGR(nv12, width, height, image_width, image_height,
                         rgba.data()) ||
        !stbi_write_png_to_func(AppendImageBytes, &png, image_width, image_height,
                                4, rgba.data(), image_width * 4)) return -1;
    return SaveEncodedPreview(remote_id, png, false);
  }
  return 0;
}

int Thumbnail::ForgetPassword(const std::string& remote_id) {
  std::lock_guard lock(mutex_);
  if (!IsRemoteId(remote_id) && !IsLanRecordId(remote_id)) return -1;
  const auto path = std::filesystem::path(save_path_) / (remote_id + ".json");
  std::error_code error;
  if (!std::filesystem::exists(path, error)) return error ? -1 : 0;
  RecentConnection connection;
  if (!ReadRecord(path, &connection)) return -1;
  if (connection.auto_paired) return 0;
  if (!connection.remember_password && connection.password.empty()) return 0;
  const auto modified = std::filesystem::last_write_time(path, error);
  if (error) return -1;
  connection.password.clear();
  connection.remember_password = false;
  if (!WriteRecord(connection)) return -1;
  std::filesystem::last_write_time(path, modified, error);
  return 0;
}

int Thumbnail::SavePairedContact(const std::string& public_key,
                                 const std::string& introduced_by,
                                 const std::string& host_name,
                                 const LanTarget& lan) {
  if (!IsLowerHex(public_key, 32) || !IsLowerHex(introduced_by, 32) ||
      !IsLowerHex(lan.device_id, 16) || lan.address.empty() ||
      lan.address.size() > 128 || !lan.port || lan.port > 65535)
    return -1;
  const auto record_id = PairedContactRecordId(public_key);
  if (record_id.empty()) return -1;
  std::lock_guard lock(mutex_);
  // A manual connection record for the same LAN device wins. Never rewrite or
  // extend it with a suggestion: its remembered password belongs to the
  // endpoint the user authenticated, not to an introduced address.
  const auto manual =
      std::filesystem::path(save_path_) / (LanRecordId(lan.device_id) + ".json");
  if (std::filesystem::is_regular_file(manual)) return 0;
  if (std::filesystem::exists(manual)) return -1;
  const auto path = std::filesystem::path(save_path_) / (record_id + ".json");
  RecentConnection connection;
  if (std::filesystem::is_regular_file(path)) {
    if (!ReadRecord(path, &connection) || !connection.auto_paired) return -1;
  } else if (std::filesystem::exists(path)) {
    return -1;
  }
  connection.remote_id = record_id;
  connection.auto_paired = true;
  connection.public_key = public_key;
  connection.introduced_by = introduced_by;
  if (!host_name.empty()) connection.remote_host_name = host_name;
  connection.lan = lan;
  connection.password.clear();
  connection.remember_password = false;
  connection.wake_mac_address.clear();
  if (!WriteRecord(connection)) return -1;
  return 1;
}

int Thumbnail::DeletePairedContactRecord(const std::string& public_key) {
  const auto record_id = PairedContactRecordId(public_key);
  if (record_id.empty()) return -1;
  std::lock_guard lock(mutex_);
  const auto path = std::filesystem::path(save_path_) / (record_id + ".json");
  if (!std::filesystem::is_regular_file(path)) return 0;
  RecentConnection connection;
  if (!ReadRecord(path, &connection) || !connection.auto_paired) return 0;
  std::error_code error;
  std::filesystem::remove(path, error);
  for (const char* extension : {".jpg", ".png"})
    std::filesystem::remove(std::filesystem::path(save_path_) / (record_id + extension), error);
  return 1;
}

int Thumbnail::LoadThumbnail(
    std::vector<std::pair<std::string, RecentConnection>>& recent_connections) {
  std::lock_guard lock(mutex_);
  return LoadThumbnailLocked(recent_connections);
}

int Thumbnail::LoadThumbnailLocked(
    std::vector<std::pair<std::string, RecentConnection>>& recent_connections) {
  recent_connections.clear();
  int result = 0;
  std::map<std::string, RecentConnection> records;
  const auto paths = FindThumbnailPath(save_path_);
  for (const auto& path : paths) {
    if (path.extension() != ".json") continue;
    RecentConnection connection;
    if (ReadRecord(path, &connection))
      records.emplace(connection.remote_id, connection);
  }
  for (const auto& path : paths) {
    const auto filename = path.filename().string();
    if (filename.size() < 10 || !IsRemoteId(filename.substr(0, 9)) ||
        (filename[9] != 'Y' && filename[9] != 'N'))
      continue;
    const auto remote_id = filename.substr(0, 9);
    if (!records.count(remote_id)) {
      RecentConnection connection;
      connection.remote_id = remote_id;
      connection.remember_password = filename[9] == 'Y';
      const auto separator = filename.find('@', 10);
      if (connection.remember_password && separator == std::string::npos)
        continue;
      connection.remote_host_name =
          filename.substr(10, connection.remember_password ? separator - 10
                                                           : std::string::npos);
      if (connection.remember_password) {
        connection.password = AES_decrypt(filename.substr(separator + 1),
                                          aes128_key_, aes128_iv_);
      }
      if (!WriteRecord(connection)) {
        result = -1;
        recent_connections.emplace_back(ConnectionKey(connection), connection);
        continue;
      }
      const auto metadata =
          std::filesystem::path(save_path_) / (remote_id + ".json");
      std::filesystem::last_write_time(metadata,
                                       std::filesystem::last_write_time(path));
      records.emplace(remote_id, connection);
    }
    auto& connection = records.at(remote_id);
    if (preview_mode_ != RemotePreviewMode::Disabled && connection.image_path.empty()) {
      const auto image =
          std::filesystem::path(save_path_) / (remote_id + ".png");
      std::error_code error;
      std::filesystem::copy_file(path, image, std::filesystem::copy_options::skip_existing, error);
      if (error) {
        if (preview_mode_ == RemotePreviewMode::Screenshot) connection.image_path = path;
        result = -1;
        continue;
      }
      // Old filenames never held a verified wallpaper.
      if (preview_mode_ == RemotePreviewMode::Screenshot) connection.image_path = image;
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    if (error) result = -1;
  }
  // Assemble the list in a deterministic order: newest metadata first, ties
  // broken by record id. Relying on directory iteration order here made
  // entries with equal timestamps swap places between reloads, which the
  // recent-connections strip showed as names jumping back and forth.
  std::vector<std::pair<std::filesystem::file_time_type, std::string>> ordered;
  ordered.reserve(records.size());
  for (const auto& [remote_id, connection] : records) {
    std::error_code error;
    const auto metadata =
        std::filesystem::path(save_path_) / (remote_id + ".json");
    auto stamp = std::filesystem::last_write_time(metadata, error);
    if (error) stamp = std::filesystem::file_time_type::min();
    ordered.emplace_back(stamp, remote_id);
  }
  std::sort(ordered.begin(), ordered.end(),
            [](const auto& a, const auto& b) {
              if (a.first != b.first) return a.first > b.first;
              return a.second < b.second;
            });
  for (const auto& [stamp, remote_id] : ordered) {
    (void)stamp;
    const auto it = records.find(remote_id);
    if (it != records.end())
      recent_connections.emplace_back(ConnectionKey(it->second), it->second);
  }
  if (preview_mode_ == RemotePreviewMode::Disabled) {
    for (const auto& path : FindThumbnailPath(save_path_)) {
      if (path.extension() == ".png" || path.extension() == ".jpg") {
        std::error_code error;
        std::filesystem::remove(path, error);
        if (error) result = -1;
      }
    }
  }
  return result;
}

bool Thumbnail::DecodeImage(const std::filesystem::path& image_path,
                            int target_width, int target_height,
                            std::vector<unsigned char>* rgba, int* width,
                            int* height) const {
  if (!rgba || !width || !height || target_width <= 0 || target_height <= 0) {
    return false;
  }
  rgba->clear();
  *width = *height = 0;
  int source_width = 0, source_height = 0, channels = 0;
  std::unique_lock lock(mutex_);
  const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> pixels(
      stbi_load(image_path.string().c_str(), &source_width, &source_height,
                &channels, 4), stbi_image_free);
  lock.unlock();
  if (!pixels || source_width <= 0 || source_height <= 0)
    return false;

  // Match image-fit: cover, cropping once from the original cached image.
  int crop_width = source_width, crop_height = source_height;
  if (int64_t(source_width) * target_height >
      int64_t(source_height) * target_width)
    crop_width = std::max(1, int(int64_t(source_height) * target_width /
                                target_height));
  else
    crop_height = std::max(1, int(int64_t(source_width) * target_height /
                                 target_width));
  const double scale = std::min({1.0, double(crop_width) / target_width,
                                double(crop_height) / target_height});
  const int output_width = std::max(1, int(std::lround(target_width * scale)));
  const int output_height = std::max(1, int(std::lround(target_height * scale)));
  const auto* cropped = pixels.get() +
      (size_t((source_height - crop_height) / 2) * source_width +
       (source_width - crop_width) / 2) * 4;

  // ARGBScale falls back to bilinear for general box downsampling. Scale
  // separate color planes to get area filtering without another YUV conversion.
  const size_t source_area = size_t(crop_width) * crop_height;
  const size_t output_area = size_t(output_width) * output_height;
  std::vector<uint8_t> source_planes(source_area * 4);
  std::vector<uint8_t> output_planes(output_area * 4);
  libyuv::SplitARGBPlane(cropped, source_width * 4,
                         source_planes.data(), crop_width,
                         source_planes.data() + source_area, crop_width,
                         source_planes.data() + source_area * 2, crop_width,
                         source_planes.data() + source_area * 3, crop_width,
                         crop_width, crop_height);
  for (size_t channel = 0; channel < 4; ++channel) {
    if (libyuv::ScalePlane(source_planes.data() + source_area * channel,
                           crop_width, crop_width, crop_height,
                           output_planes.data() + output_area * channel,
                           output_width, output_width, output_height,
                           libyuv::kFilterBox) != 0)
      return false;
  }
  rgba->resize(output_area * 4);
  libyuv::MergeARGBPlane(output_planes.data(), output_width,
                         output_planes.data() + output_area, output_width,
                         output_planes.data() + output_area * 2, output_width,
                         output_planes.data() + output_area * 3, output_width,
                         rgba->data(), output_width * 4,
                         output_width, output_height);
  *width = output_width;
  *height = output_height;
  return true;
}

int Thumbnail::DeleteThumbnail(const std::string& filename_keyword) {
  std::lock_guard lock(mutex_);
  if (IsLanRecordId(filename_keyword)) {
    for (const auto* extension : {".json", ".png", ".jpg"})
      std::filesystem::remove(std::filesystem::path(save_path_) /
                              (filename_keyword + extension));
    return 0;
  }
  const auto remote_id = filename_keyword.substr(0, 9);
  if (!IsRemoteId(remote_id)) return -1;
  for (const auto& entry : std::filesystem::directory_iterator(save_path_)) {
    const auto name = entry.path().filename().string();
    if (entry.is_regular_file() && name.size() > 9 &&
        name.substr(0, 9) == remote_id &&
        (name[9] == '.' || name[9] == 'Y' || name[9] == 'N')) {
      std::filesystem::remove(entry.path());
    }
  }
  return 0;
}

std::vector<std::filesystem::path> Thumbnail::FindThumbnailPath(
    const std::filesystem::path& directory) {
  std::vector<std::filesystem::path> thumbnails_path;

  if (!std::filesystem::is_directory(directory)) {
    LOG_ERROR("Thumbnail directory does not exist");
    return thumbnails_path;
  }

  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.is_regular_file()) {
      thumbnails_path.push_back(entry.path());
    }
  }

  std::stable_sort(thumbnails_path.begin(), thumbnails_path.end(),
            [](const std::filesystem::path& a, const std::filesystem::path& b) {
              const auto a_time = std::filesystem::last_write_time(a);
              const auto b_time = std::filesystem::last_write_time(b);
              if (a_time != b_time) return a_time > b_time;
              // Equal timestamps must not depend on directory iteration order:
              // migration and record assembly both consume this list, and an
              // unstable order there shows up as entries swapping places.
              return a.filename() < b.filename();
            });

  return thumbnails_path;
}

int Thumbnail::DeleteAllFilesInDirectory() {
  std::lock_guard lock(mutex_);
  if (std::filesystem::exists(save_path_) &&
      std::filesystem::is_directory(save_path_)) {
    for (const auto& entry : std::filesystem::directory_iterator(save_path_)) {
      if (std::filesystem::is_regular_file(entry.status())) {
        std::filesystem::remove(entry.path());
      }
    }
    return 0;
  }
  return -1;
}


std::string Thumbnail::AES_decrypt(const std::string& ciphertext,
                                   const unsigned char* key, const unsigned char* iv) {
  std::array<unsigned char, 256> ciphertext_buf{};
  std::size_t ciphertext_buf_len = 0;
  std::array<unsigned char, 256> plaintext{};
  int plaintext_len = 0;
  int plaintext_final_len = 0;
  const auto clear_buffers = [&] {
    OPENSSL_cleanse(ciphertext_buf.data(), ciphertext_buf.size());
    OPENSSL_cleanse(plaintext.data(), plaintext.size());
  };
  if (OPENSSL_hexstr2buf_ex(ciphertext_buf.data(), ciphertext_buf.size(),
                            &ciphertext_buf_len, ciphertext.c_str(), '\0') != 1 ||
      ciphertext_buf_len == 0 || ciphertext_buf_len % AES_BLOCK_SIZE != 0) {
    clear_buffers();
    return {};
  }
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) {
    clear_buffers();
    return {};
  }
  bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, key, iv) == 1 &&
      EVP_DecryptUpdate(ctx, plaintext.data(), &plaintext_len,
                        ciphertext_buf.data(),
                        static_cast<int>(ciphertext_buf_len)) == 1 &&
      EVP_DecryptFinal_ex(ctx, plaintext.data() + plaintext_len,
                          &plaintext_final_len) == 1;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) {
    clear_buffers();
    return {};
  }
  plaintext_len += plaintext_final_len;
  std::string result(reinterpret_cast<const char*>(plaintext.data()),
                     static_cast<std::size_t>(plaintext_len));
  clear_buffers();
  return result;
}
}  // namespace crossdesk
