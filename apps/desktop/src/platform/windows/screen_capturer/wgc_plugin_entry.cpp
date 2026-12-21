#include <mutex>

#include "captured_cursor_state.h"
#include "path_manager.h"
#include "platform/machine_identity.h"
#include "rd_log.h"
#include "screen_capturer_wgc.h"
#include "wgc_plugin_api.h"

namespace {

void InitializePluginLogger() {
  static std::once_flag once;
  std::call_once(once, []() {
    crossdesk::PathManager path_manager(crossdesk::platform::kMachineAppName);
    crossdesk::InitLogger(path_manager.GetLogPath().string(), "crossdesk-wgc");
  });
}

}  // namespace

extern "C" {

crossdesk::ScreenCapturer* CrossDeskCreateWgcCapturer() {
  InitializePluginLogger();
  return new crossdesk::ScreenCapturerWgc();
}

void CrossDeskDestroyWgcCapturer(crossdesk::ScreenCapturer* capturer) {
  delete capturer;
}

void CrossDeskSetWgcTrueColor(crossdesk::ScreenCapturer* capturer, bool enabled) {
  capturer->SetTrueColorEnabled(enabled);
}

void CrossDeskSetWgcHdr(crossdesk::ScreenCapturer* capturer, bool enabled) {
  capturer->SetHdrEnabled(enabled);
}

void CrossDeskSetWgcDesktopHdrMapping(crossdesk::ScreenCapturer* capturer, bool enabled) {
  capturer->SetDesktopHdrMapping(enabled);
}

bool CrossDeskWgcHdrSource(crossdesk::ScreenCapturer* capturer) {
  return capturer->IsHdrOutputActive();
}

int CrossDeskSetWgcCursorCapture(crossdesk::ScreenCapturer* capturer, bool enabled) {
  return static_cast<crossdesk::ScreenCapturerWgc*>(capturer)->SetCursorCapture(enabled);
}

int CrossDeskSwitchWgcKeyed(crossdesk::ScreenCapturer* capturer, int slot, const char* key) {
  return capturer && key ? capturer->SwitchToKeyed(slot, key) : -1;
}

bool CrossDeskWgcFrameCapturesCursor() {
  return crossdesk::current_frame_has_cursor;
}
}
