#include "ws_client.h"

#include <asio/use_future.hpp>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace std::chrono_literals;
using asio::ip::tcp;

template<class T>
void Await(asio::io_context& io, std::future<T> operation) {
  io.restart();
  io.run_for(2s);
  if (operation.wait_for(0s) != std::future_status::ready)
    throw std::runtime_error("loopback proxy timed out");
  (void)operation.get();
}

void CheckDirect(bool bypass_tunnels) {
  asio::io_context io;
  tcp::acceptor listener(io, {asio::ip::address_v4::loopback(), 0});
  tcp::socket socket(io);
  auto client = std::make_shared<minirtc::WsClient>([](const std::string&) {}, [](WsStatus) {});
  client->SetProxy(MiniRtcProxyDirect, "", 0, bypass_tunnels);
  const auto port = std::to_string(listener.local_endpoint().port());
  if (client->Connect("wss://127.0.0.1:" + port + "/session") != 0)
    throw std::runtime_error("failed to start direct signaling");
  Await(io, listener.async_accept(socket, asio::use_future));
  std::array<unsigned char, 2> hello{};
  Await(io, asio::async_read(socket, asio::buffer(hello), asio::use_future));
  if (hello[0] != 0x16 || hello[1] != 0x03)
    throw std::runtime_error("direct signaling lost TLS");
  client->Shutdown();
}

void CheckDirectFallback() {
  asio::io_context io;
  tcp::socket unavailable(io);
  asio::error_code error;
  unavailable.open(tcp::v6(), error);
  if (error) return;  // IPv4-only test host.
  unavailable.bind({asio::ip::address_v6::loopback(), 0}, error);
  if (error) return;
  tcp::acceptor listener(io, {asio::ip::address_v4::loopback(), 0});
  const auto first = unavailable.local_endpoint();  // Bound, deliberately not listening.
  const std::vector<tcp::endpoint> addresses{first, first, listener.local_endpoint()};
  minirtc::route::DirectTargets targets(tcp::resolver::results_type::create(
      addresses.begin(), addresses.end(), "example.invalid", "443"));
  tcp::socket socket(io);
  tcp::endpoint endpoint;
  if (!targets.OpenNext(socket, endpoint, error) || endpoint != first || !targets.HasNext())
    throw std::runtime_error("unexpected direct address order");
  unsigned callbacks = 0;
  targets.Connect(socket, endpoint, [&](asio::error_code result) {
    if (!result || ++callbacks != 1 || !targets.OpenNext(socket, endpoint, result) ||
        endpoint != listener.local_endpoint())
      throw std::runtime_error("direct connection failed to switch address families");
    targets.Connect(socket, endpoint, [&](asio::error_code retry) {
      if (retry || ++callbacks != 2 || socket.remote_endpoint() != listener.local_endpoint())
        throw std::runtime_error("direct connection did not recover");
    });
  });
  io.run_for(4s);
  if (callbacks != 2) throw std::runtime_error("direct connection fallback timed out");
}

void CheckTunnel(MiniRtcProxyMode mode) {
  asio::io_context io;
  tcp::acceptor listener(io, {asio::ip::address_v4::loopback(), 0});
  tcp::socket socket(io);
  auto client = std::make_shared<minirtc::WsClient>([](const std::string&) {}, [](WsStatus) {});
  client->SetProxy(mode, "127.0.0.1", listener.local_endpoint().port());
  if (client->Connect("wss://example.invalid:9443/session") != 0)
    throw std::runtime_error("could not start proxied WebSocket");
  Await(io, listener.async_accept(socket, asio::use_future));
  auto read = [&](std::size_t size) {
    std::string bytes(size, '\0');
    Await(io, asio::async_read(socket, asio::buffer(bytes), asio::use_future));
    return bytes;
  };
  if (mode == MiniRtcProxyHttp) {
    std::string request;
    Await(io, asio::async_read_until(socket, asio::dynamic_buffer(request, 2048), "\r\n\r\n", asio::use_future));
    if (request.find("CONNECT example.invalid:9443 HTTP/1.") != 0)
      throw std::runtime_error("HTTP CONNECT did not target the signaling server");
    const std::string response = "HTTP/1.1 200 Connection established\r\n\r\n";
    asio::write(socket, asio::buffer(response));
  } else {
    if (read(3) != std::string("\x05\x01\x00", 3)) throw std::runtime_error("bad SOCKS5 greeting");
    asio::write(socket, asio::buffer("\x05\x00", 2));
    const auto destination = std::string("\x05\x01\x00\x03\x0f", 5) + "example.invalid" + "\x24\xe3";
    if (read(destination.size()) != destination)
      throw std::runtime_error("SOCKS5 did not request proxy-side resolution of the signaling host");
    asio::write(socket, asio::buffer("\x05\x00\x00\x01\x7f\x00\x00\x01\x00\x00", 10));
  }
  if (read(2) != "\x16\x03") throw std::runtime_error("signaling did not start TLS inside the tunnel");
  client->Shutdown();
}
}  // namespace

int main() {
  MiniRtcConfigureLogging(MiniRtcLogOff, [](const MiniRtcLogRecord*, void*) {}, nullptr);
  try {
    CheckDirect(false);
    CheckDirect(true);
    CheckDirectFallback();
    CheckTunnel(MiniRtcProxyHttp);
    CheckTunnel(MiniRtcProxySocks5);
    std::cout << "Direct, HTTP CONNECT and SOCKS5 signaling handshakes passed on loopback\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
