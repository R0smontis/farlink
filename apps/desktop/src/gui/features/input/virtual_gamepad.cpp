// SPDX-License-Identifier: GPL-3.0-only
#include "virtual_gamepad.h"
#include <algorithm>
#include <cstdio>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <setupapi.h>
#include <winioctl.h>

namespace crossdesk::pad {
namespace {
// ViGEmBus public v1 ABI (nefarius/ViGEmClient, km/BusShared.h).
// No DLL search, driver installation or changes to system input settings.
constexpr GUID kBus{0x96e42b22, 0xf5e9, 0x42f8, {0xb0,0x43,0xed,0x0f,0x93,0x2f,0x01,0x4f}};
HANDLE OpenBus() {
  auto list = SetupDiGetClassDevsW(&kBus, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
  if (list == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
  SP_DEVICE_INTERFACE_DATA entry{};
  entry.cbSize = sizeof(entry);
  HANDLE bus = INVALID_HANDLE_VALUE;
  for (DWORD i = 0; SetupDiEnumDeviceInterfaces(list, nullptr, &kBus, i, &entry); ++i) {
    DWORD bytes = 0;
    SetupDiGetDeviceInterfaceDetailW(list, &entry, nullptr, 0, &bytes, nullptr);
    if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) || bytes > 65536) continue;
    std::vector<unsigned char> buf(bytes);
    auto* path = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
    path->cbSize = sizeof(*path);
    if (!SetupDiGetDeviceInterfaceDetailW(list, &entry, path, bytes, nullptr, nullptr)) continue;
    bus = CreateFileW(path->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (bus != INVALID_HANDLE_VALUE) break;
  }
  SetupDiDestroyDeviceInfoList(list);
  return bus;
}
class Xbox final : public Device {
  HANDLE bus_ = OpenBus();
  HANDLE event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  DWORD serial_ = 0;
  struct Request { DWORD size, value; };
  struct Report { DWORD size, serial; State input; };
  static_assert(sizeof(Report) == 20 && sizeof(State) == 12);
  template <typename T>
  bool Call(DWORD operation, T request, DWORD timeout = 100) {
    const auto code = CTL_CODE(FILE_DEVICE_BUS_EXTENDER, operation, METHOD_BUFFERED, FILE_WRITE_DATA);
    OVERLAPPED ov{};
    ov.hEvent = event_;
    ResetEvent(event_);
    DWORD result = 0;
    if (DeviceIoControl(bus_, code, &request, sizeof(request), nullptr, 0, &result, &ov)) return true;
    if (GetLastError() != ERROR_IO_PENDING) return false;
    if (WaitForSingleObject(event_, timeout) != WAIT_OBJECT_0) CancelIoEx(bus_, &ov);
    return GetOverlappedResult(bus_, &ov, &result, TRUE) != FALSE;
  }
 public:
  bool Connect() {
    if (!event_ || bus_ == INVALID_HANDLE_VALUE || !Call(0x803, Request{8, 1})) return false;
    struct Plug { DWORD size, serial, type; WORD vendor, product; };
    for (DWORD id = 1; id <= 16; ++id) {
      if (!Call(0x801, Plug{16, id, 0, 0x045e, 0x028e}, 800)) continue;
      serial_ = id;
      return Call(0x804, Request{8, id}, 1500);
    }
    return false;
  }
  bool Write(const State& input) override {
    return serial_ && Call(0xa02, Report{20, serial_, input});
  }
  ~Xbox() override {
    if (serial_) {
      Write({});
      Call(0x802, Request{8, serial_});
    }
    if (event_) CloseHandle(event_);
    if (bus_ != INVALID_HANDLE_VALUE) CloseHandle(bus_);
  }
};
}  // namespace
bool Available() {
  auto bus = OpenBus();
  if (bus == INVALID_HANDLE_VALUE) return false;
  CloseHandle(bus);
  return true;
}
std::unique_ptr<Device> CreateDevice(unsigned) {
  auto device = std::make_unique<Xbox>();
  if (!device->Connect()) return {};
  return device;
}
}  // namespace crossdesk::pad
#elif defined(__linux__) && !defined(__OHOS__)
#include <fcntl.h>
#include <linux/uinput.h>
#include <unistd.h>

namespace crossdesk::pad {
namespace {
class LinuxPad final : public Device {
  int fd_ = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  static constexpr int keys[] = {0,0,0,0, BTN_START, BTN_SELECT, BTN_THUMBL, BTN_THUMBR,
      BTN_TL, BTN_TR, BTN_MODE, 0, BTN_SOUTH, BTN_EAST, BTN_WEST, BTN_NORTH};
  static constexpr int axes[] = {ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_Z, ABS_RZ, ABS_HAT0X, ABS_HAT0Y};
 public:
  bool Connect(unsigned player) {
    if (fd_ < 0 || ioctl(fd_, UI_SET_EVBIT, EV_KEY) || ioctl(fd_, UI_SET_EVBIT, EV_ABS)) return false;
    for (int key : keys) if (key && ioctl(fd_, UI_SET_KEYBIT, key)) return false;
    uinput_user_dev device{};
    device.id = {BUS_VIRTUAL, 0x045e, 0x028e, 1};
    std::snprintf(device.name, sizeof(device.name), "Farlink Gamepad %u", player + 1);
    for (int axis : axes) {
      if (ioctl(fd_, UI_SET_ABSBIT, axis)) return false;
      const bool trigger = axis == ABS_Z || axis == ABS_RZ;
      const bool hat = axis == ABS_HAT0X || axis == ABS_HAT0Y;
      device.absmin[axis] = hat ? -1 : trigger ? 0 : -32768;
      device.absmax[axis] = hat ? 1 : trigger ? 255 : 32767;
    }
    return write(fd_, &device, sizeof(device)) == sizeof(device) && !ioctl(fd_, UI_DEV_CREATE);
  }
  bool Write(const State& s) override {
    input_event events[25]{};
    int count = 0;
    const auto add = [&](unsigned short type, unsigned short code, int value) {
      auto& e = events[count++];
      e.type = type; e.code = code; e.value = value;
    };
    for (int i = 0; i < 16; ++i)
      if (keys[i]) add(EV_KEY, keys[i], (s.buttons >> i) & 1);
    const int values[] = {s.lx, FlipY(s.ly), s.rx, FlipY(s.ry), s.lt, s.rt,
        !!(s.buttons & 8) - !!(s.buttons & 4), !!(s.buttons & 2) - !!(s.buttons & 1)};
    for (int i = 0; i < 8; ++i) add(EV_ABS, axes[i], values[i]);
    add(EV_SYN, SYN_REPORT, 0);
    const auto bytes = count * sizeof(input_event);
    return write(fd_, events, bytes) == static_cast<ssize_t>(bytes);
  }
  ~LinuxPad() override {
    if (fd_ >= 0) {
      Write({});
      ioctl(fd_, UI_DEV_DESTROY);
      close(fd_);
    }
  }
};
}  // namespace
bool Available() { return access("/dev/uinput", W_OK) == 0; }
std::unique_ptr<Device> CreateDevice(unsigned player) {
  auto device = std::make_unique<LinuxPad>();
  if (!device->Connect(player)) return {};
  return device;
}
}  // namespace crossdesk::pad
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/SecTask.h>
#include <IOKit/hidsystem/IOHIDUserDevice.h>
#include <mach/mach_time.h>

namespace crossdesk::pad {
bool Available() {
  auto task = SecTaskCreateFromSelf(nullptr);
  if (!task) return false;
  auto value = SecTaskCopyValueForEntitlement(task, CFSTR("com.apple.developer.hid.virtual.device"), nullptr);
  const bool allowed = value && CFEqual(value, kCFBooleanTrue);
  if (value) CFRelease(value);
  CFRelease(task);
  return allowed;
}
namespace {
class MacPad final : public Device {
  IOHIDUserDeviceRef pad_ = nullptr;
 public:
  bool Connect(unsigned player) {
    // 16 buttons, 2 unsigned triggers and a pair of signed X/Y sticks.
    const uint8_t descriptor[] = {
      0x05,1, 0x09,5, 0xa1,1,
      0x05,9, 0x19,1, 0x29,16, 0x15,0, 0x25,1, 0x75,1, 0x95,16, 0x81,2,
      0x05,1, 0x09,0x32, 0x09,0x35, 0x15,0, 0x26,0xff,0, 0x75,8, 0x95,2, 0x81,2,
      0x09,0x30, 0x09,0x31, 0x09,0x33, 0x09,0x34, 0x16,0,0x80, 0x26,0xff,0x7f,
      0x75,16, 0x95,4, 0x81,2, 0xc0
    };
    auto data = CFDataCreate(nullptr, descriptor, sizeof(descriptor));
    auto name = CFStringCreateWithFormat(nullptr, nullptr, CFSTR("Farlink Gamepad %u"), player+1);
    const void* keys[] = {CFSTR("ReportDescriptor"), CFSTR("Product"), CFSTR("Transport")};
    const void* values[] = {data, name, CFSTR("Virtual")};
    auto config = CFDictionaryCreate(nullptr, keys, values, 3,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    pad_ = IOHIDUserDeviceCreateWithProperties(nullptr, config, 0);
    CFRelease(config); CFRelease(data); CFRelease(name);
    if (!pad_) return false;
    IOHIDUserDeviceSetDispatchQueue(pad_, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0));
    IOHIDUserDeviceActivate(pad_);
    return true;
  }
  bool Write(const State& s) override {
    static_assert(sizeof(State) == 12);
    auto input = s;
    input.ly = FlipY(s.ly);
    input.ry = FlipY(s.ry);
    input.buttons = static_cast<uint16_t>((s.buttons >> 12) | (s.buttons & 0x7f0) |
                                          ((s.buttons & 15) << 12));
    return IOHIDUserDeviceHandleReportWithTimeStamp(pad_, mach_absolute_time(),
        reinterpret_cast<const uint8_t*>(&input), sizeof(input)) == kIOReturnSuccess;
  }
  ~MacPad() override {
    if (pad_) {
      Write({});
      IOHIDUserDeviceCancel(pad_);
      CFRelease(pad_);
    }
  }
};
}  // namespace
std::unique_ptr<Device> CreateDevice(unsigned player) {
  auto device = std::make_unique<MacPad>();
  if (!Available() || !device->Connect(player)) return {};
  return device;
}
}  // namespace crossdesk::pad
#else
namespace crossdesk::pad {
bool Available() { return false; }
std::unique_ptr<Device> CreateDevice(unsigned) { return {}; }
}
#endif
