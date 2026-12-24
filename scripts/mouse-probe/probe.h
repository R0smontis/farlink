#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#define _UNICODE
#include <windows.h>
#include "session.h"
#include <atomic>
#include <filesystem>
#include <mutex>

namespace fs = std::filesystem;

struct Settings {
  int scene = 1, seconds = 0, hz = 250;
  fs::path root;
  int rowsPerFile = 250000;
};

class Recording {
public:
  std::atomic<bool> stop{false};
  void request(int command) {
    std::lock_guard<std::mutex> lock(mutex);
    commands.push_back(command);
  }
  void take(std::vector<int> &out) {
    std::lock_guard<std::mutex> lock(mutex);
    commands.swap(out);
  }
  void publish(const Progress &update) {
    std::lock_guard<std::mutex> lock(mutex);
    progress = update;
  }
  Progress snapshot() {
    std::lock_guard<std::mutex> lock(mutex);
    return progress;
  }

private:
  std::mutex mutex;
  std::vector<int> commands;
  Progress progress;
};

void SetProbeDpi();
int Record(const Settings &settings, Recording &recording, fs::path &folder);
int RunConsole(int argc, wchar_t **argv);
