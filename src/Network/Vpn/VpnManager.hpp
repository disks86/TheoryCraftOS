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
// is reachable from then on until the VPN is up again or the user disconnects. Once a second, the manager checks which physical network
// reaches the server: when another one does now, the tunnel is told (IVpnTunnel::network_changed), and one that cannot move with it is
// connected again from the start at once.
//
// A tunnel that finds this computer inside the corporate network (TunnelState::Inside: GlobalProtect's internal host detection) brings no
// interface up and changes no route; the state is VpnState::Inside, and when the network that reaches the server changes the connection
// starts again from the beginning, which looks again where this computer is.
// IKEv2, SSTP, PPTP and L2TP connections then ask the server, as Windows does, for split routes, DNS servers and the DNS suffix with a
// DHCPINFORM through the tunnel (DhcpInform.hpp; keys::kDhcpInform turns it off). When the DHCPACK comes, its routes and names join the
// tunnel's own and the interface, the resolver and the routing are updated while the connection stays up; with no answer the connection
// keeps what the tunnel gave, and the log says so.
#pragma once
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Network/HostTrust.hpp"
#include "Network/NetworkStackSet.hpp"
#include "Network/Tls/TlsSession.hpp"
#include "Network/Vpn/DhcpInform.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/TunnelInterface.hpp"
#include "Network/Vpn/VpnControl.hpp"
#include "Network/Vpn/VpnProfiles.hpp"

namespace network::vpn {

class VpnManager final : public ISecretSource, public IServerLocator {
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
  // What a host scan the server asks for is told about this computer (EndpointInfo.hpp; null: nothing, and such servers are refused).
  // Set before start(); it must outlive the manager.
  void set_endpoint_info(IEndpointInfo* endpoint) { endpoint_ = endpoint; }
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
  int32_t tunnel_stack_index() const { return __atomic_load_n(&stack_index_, __ATOMIC_ACQUIRE); }

  // Run by the thread; tests may call step() instead of start() to drive the manager from their own loop.
  void step();
  // ISecretSource (the tunnel's questions; on the VPN thread).
  bool secret(StringView name, String* out) override;
  bool ask(StringView title, StringView prompt, bool hidden, String* answer) override;
  bool confirm_identity(StringView key, const uint8_t (&fingerprint)[32], StringView description) override;
  WebSignInResult web_sign_in(StringView title, StringView login_url, StringView final_url, StringView token_cookie, StringView error_cookie,
                              String* value) override;
  WebSignInResult web_sign_in_page(StringView title, StringView login_url, StringView final_url, StringView marker, String* page) override;
  WebSignInResult web_sign_in_response(StringView title, StringView login_url, StringView final_url, StringView marker, StringView header_marker, String* page,
                                       String* headers) override;
  bool update_secret(StringView name, StringView value) override;
  // IServerLocator (a tunnel the server redirects; on the VPN thread).
  bool resolve(StringView name, IpAddress* out) override;
  bool resolve_address(const IpAddress& address, String* name) override;
  INetworkStack* move_server(const IpAddress& server) override;

 private:
  enum class Request : uint8_t { None, Connect, Disconnect };
  class Sink;
  bool prepare();   // the sink and the tunnel interface's queues, made once
  static void thread_main(void* self);
  static void wake(void* self);
  void begin_attempt();
  void end_tunnel(bool tell_server);
  // The tunnel came up: addresses, routing. `refresh`: it was up already and only what it is given changed (a DHCPINFORM's answer): the
  // connection's time and state stay as they are.
  void apply_up(bool refresh = false);
  void apply_down(bool keep_kill_switch);    // routing back to the physical networks (or blocked)
  void fail(TunnelError error, StringView text);
  void set_state(VpnState state);
  void add_log(StringView line);
  void add_log_parts(StringView a, StringView b);
  bool build_routing(TunnelRouting* routing, bool up) const;
  // DHCPINFORM through the tunnel (DhcpInform.hpp), on the VPN thread: started when the tunnel comes up (or its address changes), polled
  // every step while it is up, its answer merged into what the tunnel gave.
  bool dhcp_inform_wanted() const;
  void start_dhcp_inform();
  void poll_dhcp_inform();
  void merge_dhcp(TunnelAddresses* a) const;
  bool resolve_server(IpAddress* out);
  bool resolve_host(StringView host, IpAddress* out);
  void serve_inside();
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
  IEndpointInfo* endpoint_ = nullptr;
  TunnelFactory factory_ = nullptr;
  void* factory_context_ = nullptr;

  // The tunnel's interface: made with the manager, kept by `nic_holder_` until its stack is added to the set, which then keeps it (the set
  // may outlive the manager: the stack stays, Down, on it). Null only if memory ran out (prepare() fails then).
  UniquePointer<hardware::INetworkInterface> nic_holder_;
  TunnelInterface* nic_ = nullptr;
  bool detached_ = false;   // stop() cut the interface off from this manager (prepare() joins them again)
  void detach_interface();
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
  TlsSessionCache tls_sessions_{allocator_};   // EAP-TLS sessions to resume, in memory only (named by profile: see TunnelEnvironment)
  UniquePointer<IVpnTunnel> tunnel_;
  INetworkStack* transport_ = nullptr;
  INetworkStack* clock_ = nullptr;           // the last transport, for status() on other threads (stacks are never removed)
  IpAddress server_address_;
  bool was_up_ = false;                      // the tunnel was up since connect(): a drop reconnects
  bool was_tunnel_ = false;                  // ... and carried traffic (TunnelState::Up, not only Inside): the kill switch holds after a drop
  bool tunnel_up_ = false;
  bool tunnel_inside_ = false;               // the tunnel is TunnelState::Inside (no tunnel: inside the corporate network)
  uint64_t retry_at_ms_ = 0;
  uint32_t retry_delay_ms_ = 0;
  uint64_t route_check_ms_ = 0;               // when to see again which physical network reaches the server
  bool cancelled_ = false;                   // the user cancelled a question: no reconnecting
  TunnelRouting routing_scratch_;            // (large: kept off the thread's stack)
  DnsServerRules dns_rules_scratch_;         // (the same)
  TunnelAddresses applied_;                  // what the tunnel gave when apply_up() last ran (a change while up is applied again)
  TunnelAddresses effective_;                // applied_ with the DHCPINFORM's answer merged in: what routing is built from
  DhcpInformClient dhcp_inform_;
  bool dhcp_answered_ = false;               // dhcp_inform_'s answer is merged into effective_
  bool dhcp_send_failed_ = false;            // (logged once per connection)

  // What status() reports (under status_lock_).
  mutable kernel::Mutex status_lock_;
  VpnStatus status_;
  List<String> log_;
  uint64_t version_ = 0;
  kernel::Mutex change_lock_;
  kernel::ConditionVariable change_cv_;
};

}  // namespace network::vpn
