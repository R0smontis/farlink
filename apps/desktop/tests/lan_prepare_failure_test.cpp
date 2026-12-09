/*
 * @Author: Farlink contributors
 * @Date: 2026-12-02
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 */

// A controller whose prepare hook rejects synchronously (the macOS
// capture-permission failure seen in the field) must surface
// PeerPreparationFailed. Before the fix the throw escaped Message() and was
// reported as InvalidSignal, which the UI renders as an invalid negotiation.

#include <asio.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "minirtc.h"
#include "network/lan/lan_identity.h"
#include "network/lan/lan_session_manager.h"

namespace {

using namespace std::chrono_literals;
namespace lan = crossdesk::lan;
using SessionPtr = lan::SessionManager::SessionPtr;

void NoopSignal(MiniRtcSignalStatus, const char*, size_t, void*) {}
void NoopConnection(MiniRtcConnectionStatus, const char*, size_t, void*) {}
void NoopNet(const char*, size_t, MiniRtcTraversalMode,
             const MiniRtcNetTrafficStats*, const char*, size_t, void*) {}

bool WaitFor(const std::function<bool()>& condition,
             std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (condition()) return true;
    std::this_thread::sleep_for(2ms);
  }
  return condition();
}

unsigned FreePort(const std::string& address) {
  asio::io_context io;
  asio::ip::tcp::acceptor acceptor(
      io, asio::ip::tcp::endpoint(asio::ip::make_address(address), 0));
  return acceptor.local_endpoint().port();
}

std::string UniqueDirectory() {
  static std::atomic<unsigned> counter{0};
  const auto path = std::filesystem::temp_directory_path() /
                    ("farlink-lan-prepare-" +
                     std::to_string(std::chrono::steady_clock::now()
                                        .time_since_epoch()
                                        .count()) +
                     "-" + std::to_string(counter.fetch_add(1)));
  std::filesystem::create_directories(path);
  return path.string();
}

}  // namespace

int main() {
  const auto interfaces = crossdesk::lan::LocalIpInterfaces();
  const auto local = std::find_if(interfaces.begin(), interfaces.end(),
                                  [](const auto& entry) {
                                    return entry.address.find(':') ==
                                           std::string::npos;
                                  });
  if (local == interfaces.end()) {
    std::cout << "SKIP: requires a local IPv4 interface\n";
    return 0;
  }
  const std::string address = local->address;
  const std::string root = UniqueDirectory();
  const unsigned port = FreePort(address);
  std::string host_error;
  std::string controller_error;
  std::atomic<bool> host_prepared{false};
  const std::string password = " ABC123 " + std::string(55, '!') + " ";
  std::atomic<bool> controller_prepared{false};

  lan::SessionManager::Hooks host_hooks;
  host_hooks.prepare = [&](const SessionPtr&) {
    host_prepared.store(true);
    MiniRtcParams params{};
    params.on_signal_status = NoopSignal;
    params.on_connection_status = NoopConnection;
    params.on_net_status_report = NoopNet;
    MiniRtcPeerPtr* peer =
        MiniRtcCreatePeerWithLogDirectory(&params, (root + "/host").c_str());
    if (!peer) throw std::runtime_error("host peer creation failed");
    return [peer] {
      lan::SessionManager::Prepared prepared;
      prepared.peer = peer;
      return prepared;
    };
  };
  host_hooks.attached = [](const SessionPtr&) {};
  host_hooks.connected = [](const SessionPtr&) {};
  host_hooks.closed = [](const SessionPtr&) {};
  host_hooks.error = [&](const std::string& error) { host_error = error; };

  lan::SessionManager::Hooks controller_hooks;
  controller_hooks.prepare = [&](const SessionPtr&) -> std::function<lan::SessionManager::Prepared()> {
    controller_prepared.store(true);
    throw std::runtime_error("Capture initialization failed");
  };
  controller_hooks.attached = [](const SessionPtr&) {};
  controller_hooks.connected = [](const SessionPtr&) {};
  controller_hooks.closed = [](const SessionPtr&) {};
  controller_hooks.error = [&](const std::string& error) {
    controller_error = error;
  };

  int failures = 0;
  {
    lan::SessionManager host(root + "/host", host_hooks);
    lan::SessionManager controller(root + "/controller", controller_hooks);

    if (!WaitFor([&] { host.Tick(); return !host.password_pending(); }, 10s)) {
      std::cerr << "host password reset did not finish\n";
      return 1;
    }
    host.SetPassword(password);
    if (!WaitFor([&] { host.Tick(); return !host.password_pending(); }, 10s)) {
      std::cerr << "host password change did not finish\n";
      return 1;
    }
    host.Configure(address, port);
    if (!host.listening()) {
      std::cerr << "host listener failed: " << host.ListenerError(address)
                << '\n';
      return 1;
    }

    host.SetIncomingEnabled(false);
    if (!WaitFor([&] {
          host.Tick();
          asio::io_context io;
          asio::ip::tcp::socket socket(io);
          asio::error_code ec;
          socket.connect({asio::ip::make_address(address), static_cast<unsigned short>(port)}, ec);
          return ec == asio::error::connection_refused;
        }, 2s)) {
      std::cerr << "disabled host still accepts TCP connections\n";
      return 1;
    }
    host.SetIncomingEnabled(true);
    host.Tick();

    controller.Connect(address, port, password, "");
    const auto deadline = std::chrono::steady_clock::now() + 12s;
    while (std::chrono::steady_clock::now() < deadline &&
           controller_error.empty()) {
      host.Tick();
      controller.Tick();
      std::this_thread::sleep_for(2ms);
    }
    controller.Tick();
    host.Tick();
    host.Stop();
    controller.Stop();
  }

  if (!host_prepared.load()) {
    std::cerr << "host never prepared the authenticated session\n";
    ++failures;
  }
  if (!controller_prepared.load()) {
    std::cerr << "controller never reached its prepare hook\n";
    ++failures;
  }
  if (controller_error != "PeerPreparationFailed") {
    std::cerr << "controller error: expected PeerPreparationFailed, got ["
              << controller_error << "]"
              << " (host error [" << host_error << "])\n";
    ++failures;
  }
  if (host_error == "InvalidSignal") {
    std::cerr << "host observed InvalidSignal instead of a clear close\n";
    ++failures;
  }

  // MiniRTC keeps its rotating sink for the process lifetime. Close it before
  // deleting the fixture directory on Windows, where the log cannot be unlinked.
  if (MiniRtcConfigureLogging(MiniRtcLogOff, nullptr, nullptr) != 0) {
    std::cerr << "could not close the fixture log\n";
    ++failures;
  }
  std::filesystem::remove_all(root);
  if (failures != 0) return 1;
  std::cout << "lan prepare failure: ok\n";
  return 0;
}
