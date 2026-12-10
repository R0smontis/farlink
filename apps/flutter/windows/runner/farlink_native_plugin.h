#ifndef RUNNER_FARLINK_NATIVE_PLUGIN_H_
#define RUNNER_FARLINK_NATIVE_PLUGIN_H_

#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>
#include <flutter/texture_registrar.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace flutter {
class FlutterEngine;
class TextureRegistrar;
}  // namespace flutter

class FarlinkNativePlugin final {
 public:
  FarlinkNativePlugin(flutter::FlutterEngine* engine, void* view);
  ~FarlinkNativePlugin();

  FarlinkNativePlugin(const FarlinkNativePlugin&) = delete;
  FarlinkNativePlugin& operator=(const FarlinkNativePlugin&) = delete;

 private:
  struct VideoRegistration;

  void HandleMethodCall(
      const flutter::MethodCall<flutter::EncodableValue>& call,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  int64_t RegisterVideoTexture(const std::string& remote_id,
                               int64_t core_address,
                               int64_t setter_address);
  void UnregisterVideoTexture(const std::string& remote_id, bool detach_core);

  flutter::TextureRegistrar* texture_registrar_ = nullptr;
  void* view_;
  std::unique_ptr<flutter::MethodChannel<flutter::EncodableValue>> channel_;
  std::map<std::string, std::shared_ptr<VideoRegistration>> registrations_;
};

#endif  // RUNNER_FARLINK_NATIVE_PLUGIN_H_
