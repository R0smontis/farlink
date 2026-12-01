#include <asio/ssl/context.hpp>
#include <openssl/pem.h>
#include <websocketpp/config/asio.hpp>
#include <websocketpp/server.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>

#include "network/lan/lan_certificate.h"
#include "network/lan/lan_session_manager.h"

namespace {
using namespace std::chrono_literals;
using crossdesk::lan::Identity;
using crossdesk::lan::SessionManager;
using crossdesk::lan::Transport;
using Clock = SessionManager::PresenceClock;

auto PrepareIdentity(const std::filesystem::path& path) {
  Identity identity(path);
  identity.Load();
  return identity;
}

std::string Fingerprint(const Identity& identity) {
  std::unique_ptr<BIO, decltype(&BIO_free)> file(
      BIO_new_file(identity.certificate().string().c_str(), "rb"), BIO_free);
  if (!file) throw std::runtime_error("Cannot open the fixture certificate");
  std::unique_ptr<X509, decltype(&X509_free)> certificate(
      PEM_read_bio_X509(file.get(), nullptr, nullptr, nullptr), X509_free);
  const auto pin = crossdesk::lan::CertificateFingerprint(certificate.get());
  if (pin.empty()) throw std::runtime_error("Cannot fingerprint the fixture certificate");
  return pin;
}

class NonResponsiveFarlink {
 public:
  NonResponsiveFarlink(const Identity& identity, const std::string& address) {
    auto tls = std::make_shared<asio::ssl::context>(asio::ssl::context::tls_server);
    tls->use_certificate_chain_file(identity.certificate().string());
    tls->use_private_key_file(identity.private_key().string(), asio::ssl::context::pem);
    server_.clear_access_channels(websocketpp::log::alevel::all);
    server_.clear_error_channels(websocketpp::log::elevel::all);
    server_.init_asio();
    server_.set_tls_init_handler([tls](auto) { return tls; });
    server_.set_validate_handler([this](auto handle) {
      auto connection = server_.get_con_from_hdl(handle);
      if (connection->get_resource() != "/crossdesk/lan/v2") return false;
      connection->select_subprotocol("crossdesk.lan.v2");
      return true;
    });
    // The peer can complete TLS/WSS but never answers the challenge.
    server_.set_ping_handler([this](auto, const auto&) {
      challenged_.store(true);
      return false;
    });
    server_.listen(asio::ip::tcp::endpoint(asio::ip::make_address(address), 0));
    websocketpp::lib::error_code error;
    port_ = server_.get_local_endpoint(error).port();
    if (error) throw std::runtime_error("Cannot find the silent fixture port");
    server_.start_accept();
    event_thread_ = std::thread([this] { server_.run(); });
  }
  ~NonResponsiveFarlink() {
    server_.get_io_service().stop();
    event_thread_.join();
  }
  unsigned port() const { return port_; }
  bool challenged() const { return challenged_.load(); }

 private:
  std::atomic<bool> challenged_{false};
  websocketpp::server<websocketpp::config::asio_tls> server_;
  std::thread event_thread_;
  unsigned port_ = 0;
};

void Require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void TestPresence(const std::filesystem::path& root, const std::string& address) {
  const auto host = PrepareIdentity(root / "host");
  const auto other = PrepareIdentity(root / "other");
  const auto pin = Fingerprint(host);
  const auto wrong_pin = Fingerprint(other);
  Transport server;
  const auto port = server.Listen(host, address, 0).port;
  NonResponsiveFarlink silent(host, address);

  MiniRtcParams params{};
  const auto destroy_peer = [](MiniRtcPeerPtr* peer) { MiniRtcDestroyPeer(&peer); };
  std::unique_ptr<MiniRtcPeerPtr, decltype(destroy_peer)> peer(
      MiniRtcCreatePeerWithLogDirectory(&params, root.string().c_str()), destroy_peer);
  Require(bool(peer), "Cannot create the offline controller fixture");
  SessionManager client(peer.get(), {});
  client.SetPresenceTargets({{"ready", address, port, pin},
                             {"wrong-cert", address, port, wrong_pin},
                             {"no-pong", address, silent.port(), pin},
                             {"no-pin", address, port, {}}});
  Require(!client.RecentPresence("ready", Clock::now()), "Saved address alone showed online");
  Require(!client.RecentPresence("no-pin", Clock::now()), "Unpinned record showed a known status");
  const auto deadline = Clock::now() + 5s;
  std::optional<bool> ready, wrong, timeout;
  do {
    client.Tick();
    client.RefreshPresence();
    for (const auto& event : server.Poll())
      Require(event.kind != Transport::Event::Message, "Presence probe sent session data");
    const auto now = Clock::now();
    ready = client.RecentPresence("ready", now);
    wrong = client.RecentPresence("wrong-cert", now);
    timeout = client.RecentPresence("no-pong", now);
    Require(!wrong.value_or(false), "A different certificate reported online");
    Require(!timeout.value_or(false), "TLS/WSS without a Pong reported online");
    if (ready && wrong && timeout) break;
    std::this_thread::sleep_for(5ms);
  } while (Clock::now() < deadline);
  Require(ready == true, "The pinned Farlink response did not report online");
  Require(wrong == false, "The wrong certificate did not resolve to a failed check");
  Require(timeout == false, "The unanswered challenge did not time out");
  Require(silent.challenged(), "The silent peer never received the challenge after TLS/WSS");
  Require(!client.RecentPresence("ready", Clock::now() + 13s), "Stale Pong kept the device online");
  client.SetPresenceTargets({{"ready", address, port, wrong_pin}});
  Require(!client.RecentPresence("ready", Clock::now()), "Old proof survived certificate replacement");
}
}  // namespace

int main() {
  const auto interfaces = crossdesk::lan::LocalIpInterfaces();
  if (interfaces.empty()) {
    std::cout << "SKIP: requires a local unicast interface\n";
    return 0;
  }
  const auto root = std::filesystem::temp_directory_path() /
      ("farlink-presence-" + crossdesk::lan::RandomHex(8));
  if (!std::filesystem::create_directory(root)) {
    std::cerr << "FAIL: Cannot create fixture directory\n";
    return 1;
  }
  bool passed = false;
  try {
    TestPresence(root, interfaces.front().address);
    passed = true;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
  }
  std::error_code cleanup_error;
  std::filesystem::remove_all(root, cleanup_error);
  if (passed) std::cout << "LAN presence: pinned response, wrong identity, timeout, and expiry passed\n";
  return passed ? 0 : 1;
}
