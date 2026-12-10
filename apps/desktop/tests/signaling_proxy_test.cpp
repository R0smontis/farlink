#include "ws_client.h"

#include <asio/use_future.hpp>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
using asio::ip::tcp;

template<class T>
void Await(asio::io_context& io, std::future<T> operation) {
  io.restart();
  io.run_for(2s);
  if (operation.wait_for(0s) != std::future_status::ready)
    throw std::runtime_error("loopback proxy timed out");
  operation.get();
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
    CheckTunnel(MiniRtcProxyHttp);
    CheckTunnel(MiniRtcProxySocks5);
    std::cout << "HTTP CONNECT and SOCKS5 signaling handshakes passed on loopback\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
