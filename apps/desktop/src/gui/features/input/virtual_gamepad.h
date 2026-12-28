// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <gamepad_wire.h>
#include <memory>

namespace crossdesk::pad {
class Device {
 public:
  virtual ~Device() = default;
  virtual bool Write(const State& state) = 0;
};
bool Available();
std::unique_ptr<Device> CreateDevice(unsigned player);
}  // namespace crossdesk::pad
