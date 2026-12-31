#include "lan_file_link.h"

namespace crossdesk::file_transfer {
namespace {
using Json = nlohmann::json;
using namespace std::chrono_literals;

bool Unsigned(const Json& value, uint64_t min, uint64_t max) {
  return value.is_number_unsigned() && value.get<uint64_t>() >= min &&
         value.get<uint64_t>() <= max;
}
}  // namespace

std::optional<LanOffer> LanOffer::Parse(const Json& j) {
  if (!j.is_object() || j.value("type", Json{}) != kLanFileType ||
      j.value("op", Json{}) != "offer" ||
      !Unsigned(j.value("id", Json{}), 1, UINT32_MAX) ||
      !Unsigned(j.value("total", Json{}), LanFileStream::kMinBytes, INT64_MAX) ||
      !j.value("pin", Json{}).is_string()) return {};
  LanOffer offer{j.at("id").get<uint32_t>(), j.at("total").get<uint64_t>(),
                 j.at("pin").get<std::string>()};
  if (!LanFileStream::ValidPin(offer.pin)) return {};
  offer.adaptive_chunks = j.value("adaptive_chunks", Json{}) == true;
  if (j.contains("scope") || j.contains("token")) {
    if (!Unsigned(j.value("token", Json{}), 1, UINT32_MAX)) return {};
    const auto scope = j.value("scope", Json{});
    if (scope != "drag" && scope != "paste") return {};
    offer.target = {scope == "drag" ? LanTarget::Drag : LanTarget::Paste,
                    j.at("token").get<uint32_t>()};
  }
  return offer;
}

void LanOffer::Receive(LanFileStream& stream, const Control& send, const Deliver& deliver) const {
  const auto port = stream.Listen();
  if (!send({{"type", kLanFileType}, {"op", "answer"}, {"id", id}, {"pin", pin},
             {"port", port}, {"peer_pin", stream.Fingerprint()}, {"adaptive_chunks", adaptive_chunks}}) ||
      !port || !stream.Accept(pin)) return;
  uint64_t offset = 0;
  std::vector<char> packet;
  while (offset < total) {
    if (!stream.Read(packet, id, total, offset, adaptive_chunks)) {
      // Stop this reader before acknowledging the precise handoff boundary.
      // No overlap is permitted by Session::AddRange, including ACK lag.
      stream.Close();
      send({{"type", kLanFileType}, {"op", "resume"}, {"id", id}, {"pin", pin}, {"offset", offset}});
      return;
    }
    FileChunkHeader h;
    std::memcpy(&h, packet.data(), sizeof(h));
    if (!deliver(packet.data(), packet.size()) || h.flags == kFileCancelFlag) return;
    offset += h.chunk_size;
  }
}

void LanSend::Start(const LanRoute& route, const SendState& file, const Control& send,
                    LanTarget target) {
  if (!route || file.total < LanFileStream::kMinBytes || !file.id) return;
  if ((target.kind == LanTarget::File) != (target.token == 0)) return;
  auto stream = LanFileStream::Create(route);
  if (!stream) return;
  {
    std::lock_guard lock(mutex_);
    if (stopped_) return;
    stream_ = std::move(stream);
    id_ = file.id;
    pin_ = stream_->Fingerprint();
  }
  Json offer{{"type", kLanFileType}, {"op", "offer"}, {"id", id_},
             {"total", file.total}, {"pin", pin_}, {"adaptive_chunks", true}};
  if (target.token) {
    offer["scope"] = target.kind == LanTarget::Drag ? "drag" : "paste";
    offer["token"] = target.token;
  }
  const bool sent = send(offer);
  {
    std::unique_lock lock(mutex_);
    // Allow the receiver one MiniRTC stats interval to confirm SRTP.
    if (sent) changed_.wait_for(lock, kLanReportWait + 300ms, [&] { return answered_ || stopped_; });
    if (!sent || !answered_ || !port_ || stopped_) {
      switched_ = true;
      return;
    }
  }
  active_ = stream_->Connect(port_, peer_pin_);
  if (!active_) {
    std::lock_guard lock(mutex_);
    switched_ = true;
  }
}

void LanSend::Reply(const Json& j) {
  std::lock_guard lock(mutex_);
  if (!stream_ || switched_ || !j.is_object() || j.value("type", Json{}) != kLanFileType ||
      !Unsigned(j.value("id", Json{}), id_, id_) || j.value("pin", Json{}) != pin_) return;
  const auto op = j.value("op", Json{});
  if (op == "answer" && !answered_ && !stopped_) {
    answered_ = true;
    if (Unsigned(j.value("port", Json{}), 1024, 65535) && j.value("peer_pin", Json{}).is_string()) {
      adaptive_chunks_ = j.value("adaptive_chunks", Json{}) == true;
      peer_pin_ = j.at("peer_pin").get<std::string>();
      if (LanFileStream::ValidPin(peer_pin_)) port_ = j.at("port").get<unsigned>();
    }
  } else if (op == "resume" && answered_ && !resume_ &&
             Unsigned(j.value("offset", Json{}), 0, INT64_MAX)) {
    resume_ = j.at("offset").get<uint64_t>();
    stream_->Stop();
  }
  changed_.notify_one();
}

void LanSend::Stop() {
  std::lock_guard lock(mutex_);
  stopped_ = true;
  if (stream_) stream_->Stop();
  changed_.notify_one();
}

bool LanSend::Write(const char* bytes, size_t size) {
  if (!active_ || !bytes || size < sizeof(FileChunkHeader)) return false;
  FileChunkHeader h;
  std::memcpy(&h, bytes, sizeof(h));
  // Cancellation must work even when the TLS socket is blocked or broken.
  if (h.flags == kFileCancelFlag) {
    stream_->Close();
    active_ = false;
    return false;
  }
  if (!stream_->Write(bytes, size)) failed_ = Session::Clock::now();
  // A failed write is ambiguous. Wait for the receiver instead of duplicating
  // this packet on the legacy stream or rolling back to a stale batched ACK.
  return true;
}

bool LanSend::Pump(Session& session, std::vector<char>& packet, bool paused) {
  if (active_) {
    std::unique_lock lock(mutex_);
    if (resume_) {
      const uint64_t offset = *resume_;
      active_ = false;
      switched_ = true;
      lock.unlock();
      stream_->Close();
      if (!session.ResumeAt(id_, offset)) {
        session.Cancel();
        return false;
      }
    } else if (stopped_ || failed_ != Session::Clock::time_point{}) {
      // A route change can arrive while the ACK window is full or the file
      // is paused. Close now to wake the reader even without another write.
      lock.unlock();
      if (failed_ == Session::Clock::time_point{}) {
        stream_->Close();
        failed_ = Session::Clock::now();
      }
      if (Session::Clock::now() - failed_ >= 15s) session.Cancel();
      return false;
    }
  }
  return session.PumpWithBuffer(packet, Session::Clock::now(), paused, active_ && !adaptive_chunks_);
}
}  // namespace crossdesk::file_transfer
