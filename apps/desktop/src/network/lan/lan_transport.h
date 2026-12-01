/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LAN_TRANSPORT_H_
#define _LAN_TRANSPORT_H_

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "lan_identity.h"

namespace crossdesk::lan {
// One network thread; callbacks enqueue bounded value events for the UI-owned
// session manager. No network callback calls MiniRTC or destroys a Peer.
class Transport {
 public:
  struct Channel;
  using ChannelPtr = std::shared_ptr<Channel>;
  struct Event {
    enum Kind { Open, Message, PresenceConfirmed, Closed } kind;
    ChannelPtr channel;
    std::string payload;
  };
  Transport();
  ~Transport();
  Transport(const Transport&) = delete;
  Transport& operator=(const Transport&) = delete;
  struct Listener {
    uint64_t id;
    unsigned port;
  };
  // Port zero lets the OS allocate and hold a free port on this address.
  Listener Listen(const Identity& identity, const std::string& address,
                  unsigned port);
  void StopAccept(uint64_t listener);
  // A non-empty expected_certificate_sha256 pins the peer's leaf certificate.
  // Saved-device reconnects use it to verify a discovered physical endpoint
  // against the certificate seen on the saved endpoint before any credentials
  // travel over the new socket.
  ChannelPtr Connect(const Target& target,
                     const std::string& expected_certificate_sha256 = {});
  // No credentials or session negotiation: only a Pong to a fresh challenge
  // on the saved certificate's connection can confirm presence.
  ChannelPtr Probe(const Target& target, const std::string& certificate_sha256);
  bool Send(const ChannelPtr& channel, std::string message);
  void Authenticated(const ChannelPtr& channel);
  void Close(const ChannelPtr& channel);
  std::vector<Event> Poll();
  void Shutdown();
  struct Channel {
    uint64_t id = 0, listener = 0;
    bool incoming = false;
    bool presence_probe = false;
    // SHA-256 of the peer's leaf TLS certificate (lowercase hex), published by
    // Open and immutable thereafter. Saved-device reconnects use it as the
    // pin for a discovered physical alternative. Empty when no certificate
    // was presented.
    std::string certificate_sha256;
    // Published by Open, immutable thereafter.
    std::chrono::steady_clock::duration setup_time{};
    std::string local_address, remote_address;

   private:
    friend class Transport;
    struct State;
    std::shared_ptr<State> state;
  };

 private:
  ChannelPtr Dial(const Target& target, const std::string& certificate_sha256,
                  bool presence_probe);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace crossdesk::lan

#endif
