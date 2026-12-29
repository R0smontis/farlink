#ifndef RUNNER_FARLINK_NATIVE_PLUGIN_H_
#define RUNNER_FARLINK_NATIVE_PLUGIN_H_

#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>
#include <flutter/texture_registrar.h>
#include <windows.h>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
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
  enum class WindowKind { kSession, kFileTransfer, kAbout, kHistory };
  class AuxiliaryWindow;
  class PointerState;
  struct VideoRegistration;

  void HandleMethodCall(
      const flutter::MethodCall<flutter::EncodableValue>& call,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  void HandleHistoryCall(
      const flutter::MethodCall<flutter::EncodableValue>& call,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  int64_t RegisterVideoTexture(const std::string& remote_id,
                               int64_t core_address,
                               int64_t setter_address);
  void UnregisterVideoTexture(const std::string& remote_id, bool detach_core);

  HWND MainRootWindow() const;
  HWND ActiveTargetWindow() const;
  std::optional<int64_t> OpenAuxiliaryWindow(
      WindowKind kind, int64_t engine_id, const std::string& title,
      double width, double height, std::optional<POINT> origin,
      bool independent_icon = false);
  void CloseSessionWindow();
  void FitWindowToRemoteAspect(int video_width,
                               int video_height,
                               double top_chrome_height,
                               bool save_restore_frame,
                               bool native_size);
  void RestorePreSessionWindowFrame();
  void ApplySmallWindowMode(bool enabled, double opacity);

  flutter::FlutterEngine* engine_;
  flutter::TextureRegistrar* texture_registrar_ = nullptr;
  void* view_;
  std::unique_ptr<flutter::MethodChannel<flutter::EncodableValue>> channel_;
  std::unique_ptr<flutter::MethodChannel<flutter::EncodableValue>> history_channel_;
  std::map<std::string, std::shared_ptr<VideoRegistration>> registrations_;
  std::unique_ptr<AuxiliaryWindow> session_window_;
  std::unique_ptr<AuxiliaryWindow> file_transfer_window_;
  std::unique_ptr<AuxiliaryWindow> about_window_;
  std::unique_ptr<AuxiliaryWindow> history_window_;
  std::unique_ptr<PointerState> pointer_;
  std::optional<RECT> saved_pre_session_rect_;
  std::optional<RECT> saved_inline_small_rect_;
  bool inline_small_window_ = false;
};

#endif  // RUNNER_FARLINK_NATIVE_PLUGIN_H_
