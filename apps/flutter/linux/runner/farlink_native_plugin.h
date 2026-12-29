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
  int64_t OpenSecondaryView(FlValue* args, bool session);
  void CloseSessionWindow();
  void SetSmallSession(FlValue* args);
  static gboolean RequestSessionClose(GtkWidget*, GdkEvent*, gpointer);
  static void SessionFocus(GObject*, GParamSpec*, gpointer);
  static gboolean SessionState(GtkWidget*, GdkEventWindowState*, gpointer);
  static void SessionDestroyed(GtkWidget*, gpointer);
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
  GtkWidget* session_window_ = nullptr;
  int64_t session_view_id_ = -1;
  int restore_width_ = 0;
  int restore_height_ = 0;
  GtkWidget* history_window_ = nullptr;
  int64_t history_view_id_ = -1;
  GHashTable* registrations_ = nullptr;
};

#endif  // FARLINK_LINUX_NATIVE_PLUGIN_H_
