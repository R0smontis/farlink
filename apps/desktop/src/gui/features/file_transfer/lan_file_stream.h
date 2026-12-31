#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk::file_transfer {

// Derived from the selected encrypted LAN pair. Signalling never supplies
// an address to dial or a local interface to listen on.
struct LanRoute {
  std::string local, remote;
  static LanRoute FromEndpoints(std::string_view local, std::string_view remote);
  explicit operator bool() const { return !local.empty() && !remote.empty(); }
  bool operator==(const LanRoute&) const = default;
};

// One mutually pinned TLS connection per file. Only the worker owning the
// connection accesses the socket. Other threads can request cancellation.
class LanFileStream {
 public:
  static constexpr uint64_t kMinBytes = 1024 * 1024;
  // A name of 255 UTF-16 code units may use up to 765 bytes in UTF-8.
  static constexpr size_t kMaxNameBytes = 255 * 3;
  static bool ValidPin(std::string_view pin);
  static std::unique_ptr<LanFileStream> Create(const LanRoute& route);
  ~LanFileStream();
  std::string Fingerprint() const;
  unsigned Listen();
  bool Accept(const std::string& sender_pin);
  bool Connect(unsigned port, const std::string& receiver_pin);
  bool Write(const char* bytes, size_t size);
  bool Read(std::vector<char>& packet, uint32_t id, uint64_t total, uint64_t offset,
            bool adaptive_chunks = false);
  void Stop() { stopped_.store(true); }
  void Close();

 private:
  struct Impl;
  explicit LanFileStream(const LanRoute& route);
  std::atomic<bool> stopped_{false};
  std::unique_ptr<Impl> impl_;
};
}  // namespace crossdesk::file_transfer
