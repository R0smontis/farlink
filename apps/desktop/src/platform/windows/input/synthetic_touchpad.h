#pragma once
#include <trackpad_contacts.h>
#include <windows.h>

#include <algorithm>
#include <chrono>

namespace crossdesk::trackpad {
// Late binding keeps the same executable loadable on Windows 10 and on
// Windows 11 builds whose user32 predates CreateSyntheticPointerDevice2.
class SyntheticPad {
 public:
  SyntheticPad() = default;
  SyntheticPad(const SyntheticPad&) = delete;
  SyntheticPad& operator=(const SyntheticPad&) = delete;
  ~SyntheticPad() { Close(); }
  void Close() {
    if (device_) destroy_(device_);
    device_ = nullptr;
    timestamp_ = 0;
  }
  bool Open() {
    if (device_) return true;
    if (!create_ || !inject_ || !destroy_) {
      SetLastError(ERROR_PROC_NOT_FOUND);
      return false;
    }
    // SDCO_PHYSICAL_SIZE | SDCO_TOUCHPAD_GESTURE_ONLY. No second mouse.
    Params config{PT_TOUCHPAD, kMax, POINTER_FEEDBACK_NONE, nullptr, kWidth,
                  kHeight,     3};
    device_ = create_(&config);
    return device_ != nullptr;
  }
  bool Tap(int count) {
    // TA_3FINGER_TAP, TA_4FINGER_TAP and TA_5FINGER_TAP.
    return device_ && action_ && count >= 3 && count <= 5 &&
           action_(device_, (count - 3) * 3);
  }
  // For PT_TOUCHPAD, report contact state. User32 infers the transitions
  // from the previous frame for each slot.
  static UINT Pack(const Points& previous, const Points& current, DWORD time,
                   POINTER_TYPE_INFO (&pointers)[kMax]) {
    UINT count = 0;
    Transitions(previous, current, [&](int slot, Point p, Frame::Phase phase) {
      auto& pointer = pointers[count++];
      pointer.type = PT_TOUCHPAD;
      auto& info = pointer.touchInfo.pointerInfo;
      info.pointerId = slot;
      info.ptHimetricLocation = {p.x, p.y};
      info.dwTime = time;
      info.pointerFlags = POINTER_FLAG_CONFIDENCE;
      if (phase != Frame::end)
        info.pointerFlags |= POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
    });
    return count;
  }
  bool Send(const Points& previous, const Points& current, bool cancel) {
    if (!device_) return false;
    const auto now = std::chrono::steady_clock::now();
    if (!timestamp_) origin_ = now;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - origin_).count();
    // AppKit can emit the start frame and first movement in one tick.
    timestamp_ = (std::max)(timestamp_ + 1, static_cast<DWORD>(elapsed + 1));
    POINTER_TYPE_INFO pointers[kMax]{};
    const UINT count = Pack(previous, current, timestamp_, pointers);
    if (count && !inject_(device_, pointers, count)) return false;
    if (cancel && action_) action_(device_, 9);  // TA_INERTIA_STOP
    return true;
  }

 private:
  // ABI of SYNTHETIC_DEVICE_CREATION_PARAMS on SDKs before NTDDI_WIN11_GE.
  struct Params {
    POINTER_INPUT_TYPE type;
    ULONG count;
    POINTER_FEEDBACK_MODE feedback;
    HMONITOR monitor;
    ULONG width, height, options;
  };
#if defined(NTDDI_WIN11_GE) && NTDDI_VERSION >= NTDDI_WIN11_GE
  static_assert(sizeof(Params) == sizeof(SYNTHETIC_DEVICE_CREATION_PARAMS));
#endif
  template <typename Fn>
  static Fn Api(const char* name) {
    return reinterpret_cast<Fn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), name));
  }
  using Create = HANDLE(WINAPI*)(Params*);
  using Inject = BOOL(WINAPI*)(HANDLE, const POINTER_TYPE_INFO*, UINT32);
  using Action = BOOL(WINAPI*)(HANDLE, int);
  const Action action_ = Api<Action>("InjectTouchpadAction");
  using Destroy = void(WINAPI*)(HANDLE);
  const Create create_ = Api<Create>("CreateSyntheticPointerDevice2");
  const Inject inject_ = Api<Inject>("InjectSyntheticPointerInput");
  const Destroy destroy_ = Api<Destroy>("DestroySyntheticPointerDevice");
  std::chrono::steady_clock::time_point origin_{};
  DWORD timestamp_ = 0;
  HANDLE device_ = nullptr;
};
}  // namespace crossdesk::trackpad
