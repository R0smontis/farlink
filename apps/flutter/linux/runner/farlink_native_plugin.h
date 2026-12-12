#ifndef FARLINK_LINUX_NATIVE_PLUGIN_H_
#define FARLINK_LINUX_NATIVE_PLUGIN_H_

#include <flutter_linux/flutter_linux.h>

class FarlinkNativePlugin final {
 public:
  explicit FarlinkNativePlugin(FlPluginRegistrar* registrar);
  ~FarlinkNativePlugin();

  FarlinkNativePlugin(const FarlinkNativePlugin&) = delete;
  FarlinkNativePlugin& operator=(const FarlinkNativePlugin&) = delete;

 private:
  struct VideoRegistration;

  void HandleMethodCall(FlMethodChannel* channel, FlMethodCall* method_call);
  int64_t RegisterVideoTexture(const char* remote_id,
                               int64_t core_address,
                               int64_t setter_address);
  void UnregisterVideoTexture(const char* remote_id, bool detach_core);

  FlTextureRegistrar* texture_registrar_ = nullptr;
  FlMethodChannel* channel_ = nullptr;
  GHashTable* registrations_ = nullptr;
};

#endif  // FARLINK_LINUX_NATIVE_PLUGIN_H_
