/*
 * @Author: Farlink contributors
 * @Date: 2026-11-29
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Round-trip checks for the per-device cursor mode preference:
 *   0 = smart, 1 = controller-side cursor, 2 = host-side cursor.
 * The controller menu calls ConfigCenter::SetDeviceCursorMode and restores
 * selection with GetDeviceCursorMode; this test drives that exact pair against
 * a temporary INI file and confirms:
 *   1. a written explicit mode survives a restart-equivalent reload;
 *   2. modes are stored per device and unknown devices fall back to smart;
 *   3. explicit smart is persisted instead of resurrecting the previous mode;
 *   4. out-of-range values in the file or through the setter are rejected;
 *   5. Save() does not drop the per-device map.
 * No GUI, no network: ConfigCenter is plain INI I/O.
 */

#include "config_center.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

using crossdesk::ConfigCenter;

int failures = 0;

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

// Seed a raw INI body so we can exercise values the setter never produces.
void SeedIni(const std::string& path, const std::string& body) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << body;
}

std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream contents;
  contents << in.rdbuf();
  return contents.str();
}

}  // namespace

int main() {
  namespace fs = std::filesystem;
#ifdef _WIN32
  const auto process_id = ::_getpid();
#else
  const auto process_id = ::getpid();
#endif
  const fs::path dir = fs::temp_directory_path() /
      ("farlink_cursor_mode_test_" + std::to_string(process_id));
  fs::create_directories(dir);
  const std::string config = (dir / "config.ini").string();

  // 1. A fresh profile resolves every device to smart and rejects bad input
  //    without writing anything.
  {
    ConfigCenter fresh(config);
    Expect(fresh.GetDeviceCursorMode("unknown-device") == 0,
           "fresh profile must default an unknown device to smart");
    Expect(fresh.SetDeviceCursorMode("", 1) != 0,
           "empty device key must be rejected");
    Expect(fresh.SetDeviceCursorMode("unknown-device", -1) != 0,
           "mode below the valid range must be rejected");
    Expect(fresh.SetDeviceCursorMode("unknown-device", 3) != 0,
           "mode above the valid range must be rejected");
    Expect(fresh.GetDeviceCursorMode("unknown-device") == 0,
           "rejected mode must leave the smart default in place");
  }

  // 2. Explicit modes are stored per device and survive reload.
  {
    ConfigCenter writer(config);
    Expect(writer.SetDeviceCursorMode("device-a", 1) == 0,
           "persisting controller-side mode must succeed");
    Expect(writer.SetDeviceCursorMode("device-b", 2) == 0,
           "persisting host-side mode must succeed");
    Expect(writer.GetDeviceCursorMode("device-a") == 1,
           "in-memory controller-side mode must be readable immediately");
  }
  {
    ConfigCenter reader(config);
    Expect(reader.GetDeviceCursorMode("device-a") == 1,
           "controller-side mode must survive reload");
    Expect(reader.GetDeviceCursorMode("device-b") == 2,
           "host-side mode must survive reload");
    Expect(reader.GetDeviceCursorMode("device-c") == 0,
           "device without an entry must default to smart");
  }

  // 3. Picking smart again is persisted for that device rather than leaving
  //    the previous explicit mode as the last stored preference.
  {
    ConfigCenter writer(config);
    Expect(writer.SetDeviceCursorMode("device-a", 0) == 0,
           "selecting smart must succeed");
    Expect(ReadFile(config).find("\"device-a\":0") != std::string::npos,
           "explicit smart pick must be written, not treated as 'no entry'");
  }
  {
    ConfigCenter reader(config);
    Expect(reader.GetDeviceCursorMode("device-a") == 0,
           "explicit smart pick must survive reload");
    Expect(reader.GetDeviceCursorMode("device-b") == 2,
           "writing one device must not disturb another");
  }

  // 4. Out-of-range, wrong-typed, and non-object stored JSON sanitizes per
  //    entry: only 0/1/2 integer values survive, unknown entry types vanish.
  SeedIni(config,
          "[Settings]\n"
          "device_cursor_mode = "
          "{\"legacy\":7,\"host\":2,\"negative\":-1,\"string\":\"1\","
          "\"empty\":\"\",\"smart\":0}\n");
  {
    ConfigCenter reader(config);
    Expect(reader.GetDeviceCursorMode("legacy") == 0,
           "out-of-range stored mode must fall back to smart");
    Expect(reader.GetDeviceCursorMode("negative") == 0,
           "negative stored mode must fall back to smart");
    Expect(reader.GetDeviceCursorMode("string") == 0,
           "non-integer stored mode must fall back to smart");
    Expect(reader.GetDeviceCursorMode("host") == 2,
           "valid stored host-side mode must be kept");
    Expect(reader.GetDeviceCursorMode("smart") == 0,
           "stored explicit smart must be kept");
  }

  // 5. Corrupt JSON never crashes or selects a mode.
  SeedIni(config, "[Settings]\ndevice_cursor_mode = not-json\n");
  {
    ConfigCenter reader(config);
    Expect(reader.GetDeviceCursorMode("anything") == 0,
           "corrupt stored JSON must fall back to smart");
  }

  // 6. A full Save() retains the per-device cursor preference.
  {
    ConfigCenter writer(config);
    Expect(writer.SetDeviceCursorMode("device-a", 2) == 0,
           "persisting host-side mode before Save must succeed");
    Expect(writer.Save() == 0, "full save must succeed");
  }
  {
    ConfigCenter reader(config);
    Expect(reader.GetDeviceCursorMode("device-a") == 2,
           "full save must retain the per-device cursor mode");
  }

  fs::remove_all(dir);
  if (failures != 0) {
    std::cerr << failures << " cursor-mode preference check(s) failed\n";
    return 1;
  }
  std::cout << "cursor-mode preference round-trip checks passed\n";
  return 0;
}
