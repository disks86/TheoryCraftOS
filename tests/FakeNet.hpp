/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// A network for host tests whose servers are objects in the test: IServerNetwork::connect() hands out a socket whose other end is an IPeer, which
// is given what the client sends as it is sent and answers into the socket's receive queue (so no thread is needed for the server). Each socket
// belongs to the thread that uses it; the network itself (the list of servers, the log of connections) may be used from several.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "Network/ServerNetwork.hpp"

namespace fakenet {

using namespace network;

struct IPeer {
  virtual ~IPeer() = default;
  // The connection is there: what the server says first goes to `out`.
  virtual void on_connect(std::vector<uint8_t>& out) { (void)out; }
  // The client sent `data`; answers go to `out`. Return false to close the connection (after `out` has been read).
  virtual bool on_data(const std::vector<uint8_t>& data, std::vector<uint8_t>& out) = 0;
};

struct FakeStack final : INetworkStack {
  kernel::RecursiveMutex m;
  mutable std::atomic<uint64_t> now{0};
  kernel::RecursiveMutex& mutex() override { return m; }
  void poll() override {}
  uint64_t now_ms() const override { return now.fetch_add(1) + 1; }   // (every look at the clock is a millisecond: a wait for nothing ends soon)
  IpConfiguration configuration() const override { return {}; }
  void configure(const IpConfiguration&) override {}
  void start_dhcp() override {}
  const IDhcpClient& dhcp() const override { abort(); }
  bool wait_for_address(uint32_t) override { return true; }
  bool resolve(StringView, uint32_t, Ipv4Address*) override { return false; }
  IDnsResolver& dns() override { abort(); }
  bool ping(Ipv4Address, uint32_t, uint32_t*) override { return false; }
  std::function<SharedPointer<IUdpSocket>()> udp_factory;   // what udp_open() gives (none: no UDP)
  SharedPointer<IUdpSocket> udp_open(uint16_t) override { return udp_factory ? udp_factory() : SharedPointer<IUdpSocket>(); }
  SharedPointer<ITcpSocket> tcp_open() override { return SharedPointer<ITcpSocket>(); }
};

struct PeerSocket final : ITcpSocket {
  std::unique_ptr<IPeer> peer;
  std::vector<uint8_t> inbox;     // what the peer has said and the client has not read yet
  size_t read_at = 0;
  size_t piece = 1u << 20;        // receive() gives at most this much at once
  bool peer_gone = false, aborted = false, closed = false;
  uint32_t calls = 0;
  bool stutter = false;           // every third receive() has nothing yet

  TcpState state() const override { return TcpState::Established; }
  bool connect(Ipv4Address, uint16_t) override { return true; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override {
    if (aborted || closed || peer_gone) return 0;
    std::vector<uint8_t> bytes(data.data(), data.data() + data.size());
    if (!peer->on_data(bytes, inbox)) peer_gone = true;
    return static_cast<uint32_t>(data.size());
  }
  uint32_t receive(ByteView buffer) override {
    if (aborted) return 0;
    if (stutter && ++calls % 3 == 0) return 0;
    size_t n = inbox.size() - read_at;
    if (n > buffer.size()) n = buffer.size();
    if (n > piece) n = piece;
    for (size_t i = 0; i < n; ++i) buffer[i] = inbox[read_at + i];
    read_at += n;
    if (read_at == inbox.size()) {
      inbox.clear();
      read_at = 0;
    }
    return static_cast<uint32_t>(n);
  }
  uint32_t available() const override { return static_cast<uint32_t>(inbox.size() - read_at); }
  uint32_t unsent_or_unacknowledged() const override { return 0; }
  bool is_connected() const override { return !aborted && !closed; }
  bool peer_closed() const override { return peer_gone; }
  bool failed() const override { return aborted; }
  void close() override { closed = true; }
  void abort() override { aborted = true; }
  uint16_t local_port() const override { return 40000; }
  Ipv4Address remote_address() const override { return Ipv4Address::make(10, 0, 0, 2); }
  uint16_t remote_port() const override { return 1; }
};

// "host:port" -> what answers there.
struct FakeNetwork final : IServerNetwork {
  using Factory = std::function<std::unique_ptr<IPeer>()>;
  explicit FakeNetwork(allocators::IAllocator& a) : allocator(a) {}
  allocators::IAllocator& allocator;
  FakeStack stack;
  std::mutex lock;
  std::vector<std::pair<std::string, Factory>> servers;
  std::vector<std::string> connects;   // every connect() that was asked for, "host:port"
  size_t piece = 1u << 20;
  bool stutter = false;

  void serve(const std::string& where, Factory factory) {
    std::lock_guard<std::mutex> hold(lock);
    for (auto& s : servers)
      if (s.first == where) {
        s.second = std::move(factory);
        return;
      }
    servers.emplace_back(where, std::move(factory));
  }
  size_t connect_count() {
    std::lock_guard<std::mutex> hold(lock);
    return connects.size();
  }
  filesystem::Status connect(StringView host, uint16_t port, uint32_t, SharedPointer<ITcpSocket>* socket, INetworkStack** out_stack) override {
    const std::string where = std::string(host.data(), host.size()) + ":" + std::to_string(port);
    std::unique_ptr<IPeer> peer;
    {
      std::lock_guard<std::mutex> hold(lock);
      connects.push_back(where);
      for (auto& s : servers)
        if (s.first == where) peer = s.second();
    }
    if (!peer) return filesystem::Status::Network;
    SharedPointer<PeerSocket> made = SharedPointer<PeerSocket>::make(allocator);
    if (!made) return filesystem::Status::OutOfMemory;
    made->piece = piece;
    made->stutter = stutter;
    made->peer = std::move(peer);
    made->peer->on_connect(made->inbox);
    *socket = SharedPointer<ITcpSocket>(made);
    *out_stack = &stack;
    return filesystem::Status::Ok;
  }
};

// A peer that expects exact bytes and answers with fixed ones, step by step; then hands over to `then` (if any).
struct ScriptedPeer final : IPeer {
  struct Step {
    std::vector<uint8_t> expect, reply;
  };
  std::vector<Step> steps;
  size_t at = 0;
  std::vector<uint8_t> got;
  std::unique_ptr<IPeer> then;
  bool connected_then = false;
  bool* mismatch = nullptr;    // set when the client said something else than expected
  bool* finished = nullptr;    // set when every step has been played

  bool on_data(const std::vector<uint8_t>& data, std::vector<uint8_t>& out) override {
    if (at >= steps.size()) {
      if (!then) {
        if (mismatch) *mismatch = true;
        return false;
      }
      return then->on_data(data, out);
    }
    got.insert(got.end(), data.begin(), data.end());
    const Step& step = steps[at];
    if (got.size() > step.expect.size() || !std::equal(got.begin(), got.end(), step.expect.begin())) {
      if (mismatch) *mismatch = true;
      return false;
    }
    if (got.size() < step.expect.size()) return true;
    out.insert(out.end(), step.reply.begin(), step.reply.end());
    got.clear();
    if (++at == steps.size()) {
      if (finished) *finished = true;
      if (then) then->on_connect(out);
    }
    return true;
  }
};

inline std::vector<uint8_t> octets_of(const std::string& text) { return std::vector<uint8_t>(text.begin(), text.end()); }

}  // namespace fakenet
