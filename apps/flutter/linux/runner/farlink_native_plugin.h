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
  void HandleHistoryCall(FlMethodCall* call);
  int64_t OpenHistoryWindow(FlValue* args);
  void CloseHistoryWindow();
  static void HistoryDestroyed(GtkWidget* widget, gpointer user_data);
  int64_t RegisterVideoTexture(const char* remote_id,
                               int64_t core_address,
                               int64_t setter_address);
  void UnregisterVideoTexture(const char* remote_id, bool detach_core);

  FlTextureRegistrar* texture_registrar_ = nullptr;
  FlMethodChannel* channel_ = nullptr;
  FlMethodChannel* history_channel_ = nullptr;
  GWeakRef main_view_;
  GtkWidget* history_window_ = nullptr;
  int64_t history_view_id_ = -1;
  GHashTable* registrations_ = nullptr;
};

#endif  // FARLINK_LINUX_NATIVE_PLUGIN_H_
