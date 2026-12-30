#include <asio.hpp>
#include <asio/ssl.hpp>
#include <minirtc.h>
#include <nlohmann/json.hpp>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "config_center.h"
#include "config_center/signal_server_settings.h"
#include "runtime/account_sync_client.h"

namespace {
using Json = nlohmann::json;
using Tcp = asio::ip::tcp;
namespace fs = std::filesystem;

void Expect(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

struct TempDirectory {
  fs::path path = fs::temp_directory_path() / ("farlink-server-tls-test-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  TempDirectory() { fs::create_directories(path); }
  ~TempDirectory() {
    std::error_code error;
    fs::remove_all(path, error);
  }
};

void Write(const fs::path& path, const std::string& text) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << text;
  Expect(output.good(), "could not write certificate fixture");
}

struct Certificate {
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr, EVP_PKEY_free};
  std::unique_ptr<X509, decltype(&X509_free)> cert{nullptr, X509_free};

  explicit Certificate(const char* san_ip, bool is_ca = true) {
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> generator(
        EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr), EVP_PKEY_CTX_free);
    Expect(generator && EVP_PKEY_keygen_init(generator.get()) == 1 &&
           EVP_PKEY_CTX_set_ec_paramgen_curve_nid(generator.get(), NID_X9_62_prime256v1) == 1,
           "could not initialize TLS fixture key generation");
    EVP_PKEY* generated = nullptr;
    Expect(EVP_PKEY_keygen(generator.get(), &generated) == 1, "could not generate TLS fixture key");
    key.reset(generated);
    cert.reset(X509_new());
    Expect(cert && X509_set_version(cert.get(), 2) == 1 &&
           ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1) == 1 &&
           X509_gmtime_adj(X509_getm_notBefore(cert.get()), -86400) &&
           X509_gmtime_adj(X509_getm_notAfter(cert.get()), 86400) &&
           X509_set_pubkey(cert.get(), key.get()) == 1, "could not initialize TLS fixture certificate");
    auto* subject = X509_get_subject_name(cert.get());
    Expect(X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
               reinterpret_cast<const unsigned char*>("Farlink local TLS test"), -1, -1, 0) == 1 &&
           X509_set_issuer_name(cert.get(), subject) == 1, "could not set TLS fixture subject");
    X509V3_CTX extensions{};
    X509V3_set_ctx(&extensions, cert.get(), cert.get(), nullptr, nullptr, 0);
    const auto add_extension = [&](int nid, const std::string& value) {
      std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> extension(
          X509V3_EXT_conf_nid(nullptr, &extensions, nid, value.c_str()), X509_EXTENSION_free);
      Expect(extension && X509_add_ext(cert.get(), extension.get(), -1) == 1,
             "could not add TLS fixture extension");
    };
    // A self-signed CA-capable leaf exercises both untrusted self-signing and
    // custom partial-chain/leaf trust without relying on an external CA store.
    add_extension(NID_basic_constraints, is_ca ? "critical,CA:TRUE" : "critical,CA:FALSE");
    add_extension(NID_key_usage, is_ca ? "critical,digitalSignature,keyCertSign,cRLSign"
                                     : "critical,digitalSignature");
    add_extension(NID_ext_key_usage, "serverAuth");
    add_extension(NID_subject_alt_name, std::string("IP:") + san_ip);
    Expect(X509_sign(cert.get(), key.get(), EVP_sha256()) > 0, "could not sign TLS fixture certificate");
  }
};

enum class ResponseMode { content_length, chunked, oversized_length, oversized_chunked, stalled };

class LocalTlsServer {
 public:
  explicit LocalTlsServer(const Certificate& certificate)
      : context_(asio::ssl::context::tls_server),
        acceptor_(io_, Tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)) {
    Expect(SSL_CTX_use_certificate(context_.native_handle(), certificate.cert.get()) == 1 &&
           SSL_CTX_use_PrivateKey(context_.native_handle(), certificate.key.get()) == 1,
           "could not install TLS fixture certificate");
    port_ = acceptor_.local_endpoint().port();
    Accept();
    worker_ = std::thread([this] { io_.run(); });
  }
  ~LocalTlsServer() {
    io_.stop();
    if (worker_.joinable()) worker_.join();
  }
  int port() const { return port_; }
  void SetMode(ResponseMode mode) { mode_.store(mode); }
  bool SawBearerHeader() const { return saw_bearer_.load(); }

 private:
  struct Session : std::enable_shared_from_this<Session> {
    asio::ssl::stream<Tcp::socket> stream;
    asio::steady_timer timer;
    asio::streambuf request;
    ResponseMode mode;
    std::atomic<bool>& saw_bearer;
    std::string response;

    Session(Tcp::socket socket, asio::ssl::context& context, ResponseMode response_mode,
            std::atomic<bool>& bearer)
        : stream(std::move(socket), context), timer(stream.get_executor()),
          request(16 * 1024), mode(response_mode), saw_bearer(bearer) {}

    void Close() {
      std::error_code ignored;
      timer.cancel(ignored);
      stream.next_layer().shutdown(Tcp::socket::shutdown_both, ignored);
      stream.next_layer().close(ignored);
    }
    void Start() {
      timer.expires_after(std::chrono::seconds(3));
      timer.async_wait([self = shared_from_this()](const std::error_code& error) {
        if (!error) self->Close();
      });
      stream.async_handshake(asio::ssl::stream_base::server,
          [self = shared_from_this()](const std::error_code& error) {
        if (error) { self->Close(); return; }
        asio::async_read_until(self->stream, self->request, "\r\n\r\n",
            [self](const std::error_code& read_error, size_t) {
          if (read_error) { self->Close(); return; }
          const auto data = self->request.data();
          const std::string headers(asio::buffers_begin(data), asio::buffers_end(data));
          if (headers.find("Authorization: Bearer test-token\r\n") != std::string::npos &&
              headers.find("Content-Type: application/json\r\n") != std::string::npos)
            self->saw_bearer.store(true);
          self->Reply();
        });
      });
    }
    void Reply() {
      if (mode == ResponseMode::stalled) return;
      constexpr std::string_view body = R"({"devices":[]})";
      response = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n";
      if (mode == ResponseMode::content_length) {
        response += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
        response += body;
      } else if (mode == ResponseMode::chunked) {
        response += "Transfer-Encoding: chunked\r\n\r\n5\r\n{\"dev\r\n9\r\nices\":[]}\r\n0\r\nX-Test: yes\r\n\r\n";
      } else if (mode == ResponseMode::oversized_length) {
        response += "Content-Length: 2097153\r\n\r\n";
      } else {
        response += "Transfer-Encoding: chunked\r\n\r\n200001\r\n";
        response.append(2097153, 'x');
        response += "\r\n0\r\n\r\n";
      }
      asio::async_write(stream, asio::buffer(response),
          [self = shared_from_this()](const std::error_code& error, size_t) {
        if (error) { self->Close(); return; }
        self->stream.async_shutdown([self](const std::error_code&) { self->Close(); });
      });
    }
  };

  void Accept() {
    acceptor_.async_accept([this](const std::error_code& error, Tcp::socket socket) {
      if (error) return;
      std::make_shared<Session>(std::move(socket), context_, mode_.load(), saw_bearer_)->Start();
      Accept();
    });
  }
  asio::io_context io_;
  asio::ssl::context context_;
  Tcp::acceptor acceptor_;
  std::atomic<ResponseMode> mode_{ResponseMode::content_length};
  std::atomic<bool> saw_bearer_{false};
  int port_ = 0;
  std::thread worker_;
};

Json Inspect(int port, const fs::path& ca = {}, bool bypass_tunnels = false) {
  std::unique_ptr<char, decltype(&MiniRtcFreeString)> response(
      bypass_tunnels
          ? MiniRtcInspectServerCertificateWithRoute("127.0.0.1", port, ca.string().c_str(), 2000, true)
          : MiniRtcInspectServerCertificate("127.0.0.1", port, ca.string().c_str(), 2000),
      MiniRtcFreeString);
  Expect(response != nullptr, "certificate inspector returned no JSON");
  const auto parsed = Json::parse(response.get(), nullptr, false);
  Expect(parsed.is_object(), "certificate inspector returned invalid JSON");
  return parsed;
}

void TestInspectionAndAccountTls(const fs::path& directory) {
  Certificate certificate("127.0.0.1");
  LocalTlsServer server(certificate);
  const auto inspection = Inspect(server.port());
  Expect(inspection.at("ok") == true && inspection.at("trusted") == false &&
         inspection.at("can_trust") == true && inspection.at("hostname_matched") == true &&
         inspection.at("verify_error_code") == "self_signed",
         "self-signed local server was not classified as safely trustable");
  Expect(!inspection.at("sha256_fingerprint").get<std::string>().empty() &&
         !inspection.at("trust_pem").get<std::string>().empty(),
         "inspection omitted the fingerprint or trust PEM");
  crossdesk::AccountEndpoint endpoint{"127.0.0.1", server.port(), "", 2};
  auto untrusted = crossdesk::AccountSyncClient::ListDevices(endpoint, "test-token");
  Expect(!untrusted.error.Ok() && untrusted.error.is_tls_error &&
         untrusted.error.code == "tls_cert_error" && !untrusted.error.message.empty(),
         "account API did not expose an untrusted certificate as a TLS error");

  const auto ca = directory / "trusted.pem";
  Write(ca, inspection.at("trust_pem").get<std::string>());
  const auto trusted = Inspect(server.port(), ca);
  Expect(trusted.at("ok") == true && trusted.at("trusted") == true &&
         trusted.at("trusted_by_system") == false && trusted.at("trusted_by_custom_ca") == true &&
         trusted.at("verify_error_code") == "ok", "custom PEM did not establish inspector trust");
  Expect(Inspect(server.port(), ca, true).at("trusted") == true,
         "pinned TCP connection lost the certificate identity");
  endpoint.bypass_tunnels = true;
  endpoint.ca_cert_path = ca.string();
  auto devices = crossdesk::AccountSyncClient::ListDevices(endpoint, "test-token");
  Expect(devices.error.Ok() && !devices.error.is_tls_error && server.SawBearerHeader(),
         "account API rejected custom trust or omitted JSON/bearer headers");
  server.SetMode(ResponseMode::chunked);
  devices = crossdesk::AccountSyncClient::ListDevices(endpoint, "test-token");
  Expect(devices.error.Ok(), "account API could not decode a chunked JSON response");
  for (auto mode : {ResponseMode::oversized_length, ResponseMode::oversized_chunked}) {
    server.SetMode(mode);
    const auto oversized = crossdesk::AccountSyncClient::ListDevices(endpoint, "test-token");
    Expect(!oversized.error.Ok() && !oversized.error.is_tls_error &&
           oversized.error.message == "response_too_large", "API response size cap was not enforced");
  }
  server.SetMode(ResponseMode::stalled);
  endpoint.timeout_seconds = 1;
  const auto before = std::chrono::steady_clock::now();
  const auto stalled = crossdesk::AccountSyncClient::ListDevices(endpoint, "test-token");
  Expect(!stalled.error.Ok() && !stalled.error.is_tls_error &&
         std::chrono::steady_clock::now() - before < std::chrono::seconds(3),
         "account API did not time out a stalled HTTP response");
}

void TestNonCaLeafPinning(const fs::path& directory) {
  Certificate certificate("127.0.0.1", false);
  LocalTlsServer server(certificate);
  const auto untrusted = Inspect(server.port());
  const auto ca = directory / "leaf-pin.pem";
  Write(ca, untrusted.at("trust_pem").get<std::string>());
  const auto inspected = Inspect(server.port(), ca);
  Expect(inspected.at("trusted") == true && inspected.at("trusted_by_custom_ca") == true,
         "the inspector could not pin a non-CA leaf certificate");
  const crossdesk::AccountEndpoint endpoint{"127.0.0.1", server.port(), ca.string(), 2};
  Expect(crossdesk::AccountSyncClient::ListDevices(endpoint, "test-token").error.Ok(),
         "account API could not pin a non-CA leaf certificate");
}

void TestHostnameMismatch(const fs::path& directory) {
  Certificate certificate("127.0.0.2");
  LocalTlsServer server(certificate);
  const auto inspection = Inspect(server.port());
  Expect(inspection.at("ok") == true && inspection.at("hostname_matched") == false &&
         inspection.at("can_trust") == false && inspection.at("verify_error_code") == "hostname_mismatch",
         "inspection allowed trust of a certificate for another IP");
  const auto ca = directory / "mismatch.pem";
  Write(ca, inspection.at("trust_pem").get<std::string>());
  const auto trusted_inspection = Inspect(server.port(), ca, true);
  Expect(trusted_inspection.at("trusted") == false && trusted_inspection.at("can_trust") == false &&
         trusted_inspection.at("verify_error_code") == "hostname_mismatch",
         "custom CA bypassed the inspector's hostname verification");
  crossdesk::AccountEndpoint endpoint{"127.0.0.1", server.port(), ca.string(), 2, true};
  const auto devices = crossdesk::AccountSyncClient::ListDevices(endpoint, "test-token");
  Expect(!devices.error.Ok() && devices.error.is_tls_error && devices.error.code == "tls_cert_error" &&
         devices.error.message.find("IP address mismatch") != std::string::npos,
         "account API accepted a custom certificate with the wrong IP SAN");
}

void TestConfigPersistence(const fs::path& directory) {
  const auto config_path = directory / "config.ini";
  const auto cert = directory / "trusted-server-certs" / "server.pem";
  fs::create_directories(cert.parent_path());
  Write(cert, "managed fixture");
  crossdesk::ConfigCenter config(config_path.string());
  Expect(config.SetServerEndpoint("127.0.0.1", 9443) == 0 && config.SetSelfHosted(true) == 0 &&
         config.SetSignalServerCaCertPath(cert.string()) == 0 && config.Save() == 0,
         "could not persist a server trust path");
  crossdesk::ConfigCenter reopened(config_path.string());
  Expect(reopened.GetSignalServerCaCertPath() == cert.string() && reopened.IsManagedSignalServerCaCert(),
         "managed server trust did not survive a config reload");
  crossdesk::ConfigCenter shared((directory / "shared.ini").string());
  Expect(shared.ApplySharedHostConfig(config.ExportSharedHostConfig()) == 0 &&
         shared.GetSignalServerCaCertPath() == cert.string(), "shared host config dropped TLS trust");
  const auto previous = crossdesk::GetSignalServerSettings(config);
  Expect(config.SetServerEndpoint("127.0.0.1/proxy", 9443) == 0 &&
         config.GetSignalServerCaCertPath() == cert.string(), "changing only a route cleared same-server trust");
  Expect(config.SetServerEndpoint("127.0.0.1", 9444) == 0 && config.GetSignalServerCaCertPath().empty() &&
         !fs::exists(cert) && crossdesk::GetSignalServerSettings(config) != previous &&
         crossdesk::ConfigCenter(config_path.string()).GetSignalServerCaCertPath().empty(),
         "switching servers retained the old managed trust");
  const auto external = directory / "external.pem";
  Write(external, "external fixture");
  Expect(config.SetSignalServerCaCertPath(external.string()) == 0 && !config.IsManagedSignalServerCaCert() &&
         config.SetServerEndpoint("other.test", 9444) == 0 &&
         config.GetSignalServerCaCertPath() == external.string() &&
         config.ClearSignalServerCaCertPath() == 0 && fs::exists(external) &&
         crossdesk::ConfigCenter(config_path.string()).GetSignalServerCaCertPath().empty(),
         "clearing server trust deleted an external certificate or failed to persist");
}
}  // namespace

int main() {
  try {
    TempDirectory temporary;
    TestInspectionAndAccountTls(temporary.path);
    TestNonCaLeafPinning(temporary.path);
    TestHostnameMismatch(temporary.path);
    TestConfigPersistence(temporary.path);
    std::cout << "Server certificate inspection, account TLS and managed trust tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
