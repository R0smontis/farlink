#include "lan_file_stream.h"

#include <asio.hpp>
#include <asio/ssl.hpp>
#include <openssl/ssl.h>

#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstring>
#include <stdexcept>

#include <file_transfer_format.h>
#include <stream_names.h>
#include "network/lan/lan_certificate.h"

namespace crossdesk::file_transfer {
namespace {
using namespace std::chrono_literals;
using Tcp = asio::ip::tcp;
using Tls = asio::ssl::stream<Tcp::socket>;
using Clock = std::chrono::steady_clock;
using Error = asio::error_code;

bool PortSuffix(std::string_view suffix) {
  if (suffix.empty()) return true;
  if (suffix.front() != ':') return false;
  unsigned port = 0;
  const auto end = suffix.data() + suffix.size();
  const auto parsed = std::from_chars(suffix.data() + 1, end, port);
  return parsed.ec == std::errc{} && parsed.ptr == end && port && port <= 65535;
}

asio::ip::address Address(std::string_view s) {
  if (s.empty() || s.size() >= 64) return {};
  if (s.front() == '[') {
    auto end = s.find(']');
    if (end == s.npos || !PortSuffix(s.substr(end + 1))) return {};
    s = s.substr(1, end - 1);
  } else if (auto colon = s.find(':'); colon != s.npos && colon == s.rfind(':')) {
    if (!PortSuffix(s.substr(colon))) return {};
    s = s.substr(0, colon);
  }
  Error ec;
  auto ip = asio::ip::make_address(std::string(s), ec);
  if (ec || ip.is_unspecified() || ip.is_multicast()) return {};
  if (ip.is_v6() && ip.to_v6().is_v4_mapped())
    return asio::ip::make_address_v4(asio::ip::v4_mapped, ip.to_v6());
  return ip;
}

bool Private(const asio::ip::address& ip) {
  if (ip.is_v4()) {
    auto b = ip.to_v4().to_bytes();
    return b[0] == 10 || (b[0] == 172 && b[1] >= 16 && b[1] <= 31) ||
           (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254);
  }
  const auto v6 = ip.to_v6();
  return (v6.to_bytes()[0] & 0xfe) == 0xfc || (v6.is_link_local() && v6.scope_id());
}

std::string Configure(asio::ssl::context& context) {
  auto* ctx = context.native_handle();
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
      EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "prime256v1"), EVP_PKEY_free);
  std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
  if (!key || !cert || SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1 ||
      SSL_CTX_set_num_tickets(ctx, 0) != 1 ||
      SSL_CTX_set_max_early_data(ctx, 0) != 1 ||
      !X509_set_version(cert.get(), 2) || !ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1) ||
      !X509_gmtime_adj(X509_getm_notBefore(cert.get()), -60) ||
      !X509_gmtime_adj(X509_getm_notAfter(cert.get()), 86400) ||
      !X509_set_pubkey(cert.get(), key.get()) ||
      !X509_NAME_add_entry_by_txt(X509_get_subject_name(cert.get()), "CN", MBSTRING_ASC,
          reinterpret_cast<const unsigned char*>("Farlink file"), -1, -1, 0) ||
      !X509_set_issuer_name(cert.get(), X509_get_subject_name(cert.get())) ||
      X509_sign(cert.get(), key.get(), EVP_sha256()) <= 0 ||
      SSL_CTX_use_certificate(ctx, cert.get()) != 1 ||
      SSL_CTX_use_PrivateKey(ctx, key.get()) != 1 || SSL_CTX_check_private_key(ctx) != 1)
    throw std::runtime_error("file stream identity unavailable");
  SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
  return lan::CertificateFingerprint(cert.get());
}
}  // namespace

LanRoute LanRoute::FromEndpoints(std::string_view local, std::string_view remote) {
  const auto a = Address(local), b = Address(remote);
  if (a.is_v4() != b.is_v4() || a == b || !Private(a) || !Private(b)) return {};
  return {a.to_string(), b.to_string()};
}

bool LanFileStream::ValidPin(std::string_view pin) {
  return pin.size() == 64 && pin.find_first_not_of("0123456789abcdef") == pin.npos;
}

struct LanFileStream::Impl {
  explicit Impl(const LanRoute& route, const std::atomic<bool>& stopped)
      : stopped(stopped), local(Address(route.local)), remote(Address(route.remote)) {}
  const std::atomic<bool>& stopped;
  const asio::ip::address local, remote;
  asio::io_context io;
  asio::ssl::context context{asio::ssl::context::tls};
  const std::string pin = Configure(context);
  Tls tls{io, context};
  Tcp::acceptor acceptor{io};
  bool ready = false;

  void Close() {
    ready = false;
    Error ec;
    acceptor.close(ec);
    tls.next_layer().close(ec);
  }

  // Poll cancellation only when an operation blocks. Drain the cancelled
  // operation before its stack-backed buffers or completion handler go away.
  template <class Start>
  bool Run(Start start, std::chrono::milliseconds timeout) {
    if (stopped) return false;
    const auto deadline = Clock::now() + timeout;
    bool done = false, ok = false;
    io.restart();
    start([&](const Error& error, auto...) { ok = !error; done = true; });
    while (!done && !stopped && Clock::now() < deadline) io.run_one_for(50ms);
    if (!done) {
      Close();
      io.run();
      return false;
    }
    return ok && !stopped;
  }

  bool Transfer(char* data, size_t size, bool read, std::chrono::milliseconds timeout) {
    return Run([&](auto finish) {
      if (read) asio::async_read(tls, asio::buffer(data, size), finish);
      else asio::async_write(tls, asio::buffer(data, size), finish);
    }, timeout);
  }

  bool Handshake(const std::string& expected, bool server) {
    if (!ValidPin(expected) || tls.next_layer().remote_endpoint().address() != remote) return false;
    Error ec;
    tls.next_layer().set_option(Tcp::no_delay(true), ec);
    tls.next_layer().set_option(asio::socket_base::send_buffer_size(1024 * 1024), ec);
    tls.next_layer().set_option(asio::socket_base::receive_buffer_size(1024 * 1024), ec);
    tls.set_verify_mode(asio::ssl::verify_peer | asio::ssl::verify_fail_if_no_peer_cert);
    tls.set_verify_callback([expected](bool ok, asio::ssl::verify_context& verification) {
      auto* store = verification.native_handle();
      if (X509_STORE_CTX_get_error_depth(store) != 0 ||
          (!ok && X509_STORE_CTX_get_error(store) != X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT))
        return false;
      return lan::CertificateMatchesPin(
          lan::CertificateFingerprint(X509_STORE_CTX_get_current_cert(store)), expected);
    });
    if (!Run([&](auto finish) {
          tls.async_handshake(server ? Tls::server : Tls::client, finish);
        }, 900ms)) return false;
    // TLS 1.3 clients finish before the server authenticates the client.
    // Wait for explicit acceptance before switching away from the RTC path.
    char marker = server ? 'F' : 0;
    ready = Transfer(&marker, 1, !server, 700ms) && marker == 'F';
    return ready;
  }
};

LanFileStream::LanFileStream(const LanRoute& route) : impl_(new Impl(route, stopped_)) {}
LanFileStream::~LanFileStream() = default;
std::unique_ptr<LanFileStream> LanFileStream::Create(const LanRoute& route) {
  try {
    if (!route) return {};
    auto stream = std::unique_ptr<LanFileStream>(new LanFileStream(route));
    if (ValidPin(stream->impl_->pin)) return stream;
  } catch (...) {}
  return {};
}
std::string LanFileStream::Fingerprint() const { return impl_->pin; }
void LanFileStream::Close() { impl_->Close(); }
unsigned LanFileStream::Listen() {
  try {
    auto& a = impl_->acceptor;
    Tcp::endpoint ep(impl_->local, 0);
    if (ep.address().is_unspecified()) return 0;
    a.open(ep.protocol());
    a.bind(ep);
    a.listen(1);
    return a.local_endpoint().port();
  } catch (...) { Close(); return 0; }
}
bool LanFileStream::Accept(const std::string& sender_pin) {
  try {
    auto& a = impl_->acceptor;
    if (impl_->Run([&](auto finish) { a.async_accept(impl_->tls.next_layer(), finish); }, 1300ms)) {
      a.close();
      if (impl_->Handshake(sender_pin, true)) return true;
    }
  } catch (...) {}
  Close();
  return false;
}
bool LanFileStream::Connect(unsigned port, const std::string& receiver_pin) {
  try {
    if (port < 1024 || port > 65535 || !ValidPin(receiver_pin)) return false;
    auto& socket = impl_->tls.next_layer();
    Tcp::endpoint ep(impl_->remote, static_cast<unsigned short>(port));
    socket.open(ep.protocol());
    socket.bind(Tcp::endpoint(impl_->local, 0));
    if (impl_->Run([&](auto finish) { socket.async_connect(ep, finish); }, 550ms) &&
        impl_->Handshake(receiver_pin, false)) return true;
  } catch (...) {}
  Close();
  return false;
}
bool LanFileStream::Write(const char* bytes, size_t size) {
  try {
    if (impl_->ready && impl_->Transfer(const_cast<char*>(bytes), size, false, 2500ms)) return true;
  } catch (...) {}
  Close();
  return false;
}
bool LanFileStream::Read(std::vector<char>& packet, uint32_t id, uint64_t total, uint64_t offset,
                         bool adaptive_chunks) {
  if (!impl_->ready) return false;
  try {
    FileChunkHeader h{};
    if (!impl_->Transfer(reinterpret_cast<char*>(&h), sizeof(h), true, 12s) ||
        h.magic != kFileChunkMagic || h.file_id != id || h.total_size != total ||
        h.chunk_size > kFileChunkSize || h.name_len > kMaxNameBytes) return false;
    if (h.flags == kFileHoldFlag || h.flags == kFileCancelFlag) {
      if (h.name_len || h.chunk_size || h.offset) return false;
    } else if (offset >= total || h.offset != offset ||
               h.chunk_size > total - offset ||
               h.chunk_size < (std::min<uint64_t>)(adaptive_chunks ? kFileMinPacedChunkSize
                                                                   : kFileChunkSize,
                                                   total - offset) ||
               (h.name_len != 0) != (offset == 0) ||
               h.flags != ((offset == 0 ? 1 : 0) | (offset + h.chunk_size == total ? 2 : 0))) {
      return false;
    }
    const size_t body = h.chunk_size + h.name_len;
    packet.resize(sizeof(h) + body);
    std::memcpy(packet.data(), &h, sizeof(h));
    return !body || impl_->Transfer(packet.data() + sizeof(h), body, true, 5s);
  } catch (...) { return false; }
}
}  // namespace crossdesk::file_transfer
