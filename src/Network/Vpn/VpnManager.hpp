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

// The system's VPN: one connection at a time, run on a thread of its own.
//
//   VpnManager vpn(allocator, stacks, profiles, random, trust_store, known_servers);
//   vpn.set_prompter(&windows);          // passwords, one-time codes, server identities, the vault's master password
//   vpn.start();                         // the thread
//   vpn.connect(profile_id);             // returns at once; status() and version() follow the connection
//   vpn.disconnect();
//
// Connecting: the server's name is resolved over the physical networks only, the physical stack that reaches it becomes the tunnel's
// transport, and the protocol's tunnel (make_tunnel, or the factory a test sets) is started. Once it is up, the tunnel interface (a
// virtual network adapter) gets the addresses the server gave, and NetworkStackSet's routing sends traffic into it: everything (a full
// tunnel) or only the profile's and the server's routes (a split tunnel), never the server itself, and the LAN only when allowed. Names
// under the profile's or the server's DNS domains are resolved by the tunnel's DNS server; with a full tunnel, every name is.
//
// When a connection that was up drops, the manager connects again (keys::kReconnect, waiting 1, 2, 4 ... up to 60 seconds between tries;
// not after the server refused the password). With the kill switch (keys::kKillSwitch) nothing but the LAN (if allowed) and the server
// is reachable from then on until the VPN is up again or the user disconnects.
#pragma once
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Network/HostTrust.hpp"
#include "Network/NetworkStackSet.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/TunnelInterface.hpp"
#include "Network/Vpn/VpnProfiles.hpp"

namespace network::vpn {

// The windows' side of a connection: asked from the VPN's thread, which waits for the answer (a call may take as long as the user does).
class IVpnPrompter {
 public:
  // The vault is locked (or has no master password yet, when `create` is true) and a secret is needed: ask for the master password and
  // open it (profiles.unlock(), or profiles.set_master("", ...) when creating). False if the user cancelled.
  virtual bool unlock_vault(VpnProfiles& profiles, bool create) = 0;
  // A secret the profile has not saved: `connection` is the profile's name, `name` the secret's (secrets::). *remember: the user wants it
  // saved in the vault.
  virtual bool ask_secret(StringView connection, StringView name, String* value, bool* remember) = 0;
  // Something the server asks (a one-time code, a group); `hidden` for something not to show as it is typed.
  virtual bool ask(StringView connection, StringView title, StringView prompt, bool hidden, String* answer) = 0;
  // A server nobody vouches for: shown for the first time (`changed` false) or showing another identity than the one accepted before
  // (`changed` true: a warning). True if the user trusts it.
  virtual bool confirm_identity(StringView connection, StringView key, const uint8_t (&fingerprint)[32], StringView description, bool changed) = 0;

 protected:
  IVpnPrompter() = default;
  ~IVpnPrompter() = default;
};

// What the windows show about the connection.
struct VpnStatus {
  VpnState state = VpnState::Disconnected;
  uint32_t profile_id = 0;               // the connection being made or up (0: none)
  char profile_name[VpnProfile::kMaxNameBytes + 1] = {};
  VpnProtocol protocol = VpnProtocol::WireGuard;
  TunnelError error = TunnelError::None; // why the last attempt failed
  char error_text[160] = {};
  char description[96] = {};             // what was negotiated
  TunnelAddresses addresses;             // while connected
  TunnelStatistics statistics;
  bool full_tunnel = false;
  bool kill_switch_blocking = false;     // nothing but the server (and the LAN, if allowed) is reachable
  uint64_t connected_ms = 0;             // when it came up (the transport's clock), while connected
  uint32_t attempt = 0;                  // reconnect attempts since it was last up
  uint32_t retry_in_ms = 0;              // Reconnecting: the wait before the next attempt
};

class VpnManager final : public ISecretSource {
 public:
  using TunnelFactory = UniquePointer<IVpnTunnel> (*)(const TunnelEnvironment& env, void* context);
  static constexpr uint32_t kMaxRetryMs = 60000;
  static constexpr uint32_t kResolveTimeoutMs = 5000;

  VpnManager(allocators::IAllocator& allocator, NetworkStackSet& stacks, VpnProfiles& profiles, crypto::IRandom& random, const crypto::TrustStore* trust,
             HostTrust& known_servers);
  ~VpnManager();
  VpnManager(const VpnManager&) = delete;
  VpnManager& operator=(const VpnManager&) = delete;

  void set_prompter(IVpnPrompter* prompter);
  // Seconds since 1970 (null: none).
  void set_wall_clock(uint64_t (*clock)(void* context), void* context);
  // Tests: tunnels come from `factory` instead of make_tunnel.
  void set_tunnel_factory(TunnelFactory factory, void* context);

  // Starts the VPN's thread. False if it could not be started (no memory, or the tunnel interface could not be set up).
  [[nodiscard]] bool start();
  // Ends the connection and the thread.
  void stop();

  // Connects to the profile (ending another connection first). Returns at once. False if there is no such profile or the manager is not
  // started.
  bool connect(uint32_t profile_id);
  // Ends the connection (and stops reconnecting, and lifts the kill switch).
  void disconnect();
  // Connects the first profile marked to connect at start-up, if any.
  bool auto_connect();

  VpnStatus status() const;
  // Counts changes to status() (state, error, addresses), for windows that follow it.
  uint64_t version() const { return __atomic_load_n(&version_, __ATOMIC_ACQUIRE); }
  // Waits until version() is no longer `seen` or `timeout_us` passes.
  void wait_for_change(uint64_t seen, uint64_t timeout_us);
  // The connection's log (the protocol's and the manager's lines, newest last, at most kLogLines).
  static constexpr uint32_t kLogLines = 200;
  void log_lines(List<String>* out) const;

  // The tunnel interface and its stack's index in the set (-1 before the first connection).
  TunnelInterface& tunnel_interface() { return nic_; }
  int32_t tunnel_stack_index() const { return __atomic_load_n(&stack_index_, __ATOMIC_ACQUIRE); }

  // Run by the thread; tests may call step() instead of start() to drive the manager from their own loop.
  void step();
  // ISecretSource (the tunnel's questions; on the VPN thread).
  bool secret(StringView name, String* out) override;
  bool ask(StringView title, StringView prompt, bool hidden, String* answer) override;
  bool confirm_identity(StringView key, const uint8_t (&fingerprint)[32], StringView description) override;

 private:
  enum class Request : uint8_t { None, Connect, Disconnect };
  class Sink;
  bool prepare();   // the sink and the tunnel interface's queues, made once
  static void thread_main(void* self);
  static void wake(void* self);
  void begin_attempt();
  void end_tunnel(bool tell_server);
  void apply_up();                           // the tunnel came up: addresses, routing
  void apply_down(bool keep_kill_switch);    // routing back to the physical networks (or blocked)
  void fail(TunnelError error, StringView text);
  void set_state(VpnState state);
  void add_log(StringView line);
  void add_log_parts(StringView a, StringView b);
  bool build_routing(TunnelRouting* routing, bool up) const;
  bool resolve_server(IpAddress* out);
  uint64_t now_ms() const;

  allocators::IAllocator& allocator_;
  NetworkStackSet& stacks_;
  VpnProfiles& profiles_;
  crypto::IRandom& random_;
  const crypto::TrustStore* trust_;
  HostTrust& known_servers_;
  IVpnPrompter* prompter_ = nullptr;
  uint64_t (*wall_clock_)(void*) = nullptr;
  void* wall_clock_context_ = nullptr;
  TunnelFactory factory_ = nullptr;
  void* factory_context_ = nullptr;

  TunnelInterface nic_;
  UniquePointer<Sink> sink_;
  int32_t stack_index_ = -1;
  kernel::Thread* thread_ = nullptr;
  bool stopping_ = false;

  // Requests from other threads (under request_lock_).
  kernel::Mutex request_lock_;
  Request request_ = Request::None;
  uint32_t requested_profile_ = 0;

  // The connection (the VPN thread's own).
  UniquePointer<VpnProfile> profile_;        // the profile being connected (a copy)
  UniquePointer<IVpnTunnel> tunnel_;
  INetworkStack* transport_ = nullptr;
  IpAddress server_address_;
  bool was_up_ = false;                      // the tunnel was up since connect(): a drop reconnects
  bool tunnel_up_ = false;
  uint64_t retry_at_ms_ = 0;
  uint32_t retry_delay_ms_ = 0;
  bool cancelled_ = false;                   // the user cancelled a question: no reconnecting
  TunnelRouting routing_scratch_;            // (large: kept off the thread's stack)

  // What status() reports (under status_lock_).
  mutable kernel::Mutex status_lock_;
  VpnStatus status_;
  List<String> log_;
  uint64_t version_ = 0;
  kernel::Mutex change_lock_;
  kernel::ConditionVariable change_cv_;
};

}  // namespace network::vpn
