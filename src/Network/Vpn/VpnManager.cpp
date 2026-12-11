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

#include "Network/Vpn/VpnManager.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Vpn/EndpointInfo.hpp"
#include "Network/Vpn/Ppp/LogLine.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

namespace {

// Copies `text` into a fixed array, cut to fit and NUL-terminated.
template <uint64_t N>
void copy_text(char (&to)[N], StringView text) {
  const uint64_t n = text.size() < N - 1 ? text.size() : N - 1;
  for (uint64_t i = 0; i < n; ++i) to[i] = text[i];
  to[n] = 0;
}

// The first of names kept one after another, each ended by a zero byte.
StringView until_nul(StringView names) {
  const uint64_t end = names.find('\0');
  return end == StringView::npos ? names : names.substr(0, end);
}

// Errors after which trying again cannot help: the user must change something first.
bool permanent(TunnelError error) {
  return error == TunnelError::Authentication || error == TunnelError::ServerIdentity || error == TunnelError::Configuration || error == TunnelError::Unsupported ||
         error == TunnelError::Cancelled;
}

constexpr uint32_t kFirstRetryMs = 1000;
constexpr uint32_t kTriesBeforeUp = 3;   // attempts of a connection that never came up, before giving up

}  // namespace

// The tunnel's packets go to the tunnel interface, its lines to the log.
namespace {
bool same_addresses(const TunnelAddresses& a, const TunnelAddresses& b) {
  bool same = a.ipv4 == b.ipv4 && a.ipv4_prefix == b.ipv4_prefix && a.ipv4_peer == b.ipv4_peer && a.ipv6 == b.ipv6 && a.ipv6_prefix == b.ipv6_prefix &&
              a.dns_count == b.dns_count && a.route_count == b.route_count && a.excluded_count == b.excluded_count &&
              a.default_route == b.default_route && a.mtu == b.mtu && a.domain_view() == b.domain_view() &&
              StringView(a.more_domains, a.more_domain_bytes) == StringView(b.more_domains, b.more_domain_bytes) &&
              a.dns_rule_count == b.dns_rule_count;
  for (uint32_t i = 0; same && i < a.dns_rule_count && i < TunnelAddresses::kMaxDnsRules; ++i) same = a.dns_rules[i] == b.dns_rules[i];
  for (uint32_t i = 0; same && i < a.dns_count && i < TunnelAddresses::kMaxDns; ++i) same = a.dns[i] == b.dns[i];
  same = same && a.extra_address_count == b.extra_address_count;
  for (uint32_t i = 0; same && i < a.extra_address_count && i < TunnelAddresses::kMaxExtraAddresses; ++i) same = a.extra_addresses[i] == b.extra_addresses[i];
  for (uint32_t i = 0; same && i < a.route_count && i < TunnelAddresses::kMaxRoutes; ++i)
    same = a.routes[i].address == b.routes[i].address && a.routes[i].length == b.routes[i].length;
  for (uint32_t i = 0; same && i < a.excluded_count && i < TunnelAddresses::kMaxRoutes; ++i)
    same = a.excluded[i].address == b.excluded[i].address && a.excluded[i].length == b.excluded[i].length;
  return same;
}
}  // namespace

class VpnManager::Sink final : public ITunnelSink {
 public:
  explicit Sink(VpnManager& manager) : manager_(manager) {}
  void deliver(ConstByteView packet) override {
    // (the answer to the DHCPINFORM is the manager's, not the network stack's)
    if (manager_.dhcp_inform_.take(packet)) {
      if (!manager_.dhcp_inform_.rejected().empty()) manager_.add_log_parts("A DHCP answer was left out: ", manager_.dhcp_inform_.rejected());
      return;
    }
    manager_.nic_->deliver(packet);
  }
  void log(StringView line) override { manager_.add_log(line); }

 private:
  VpnManager& manager_;
};

VpnManager::VpnManager(allocators::IAllocator& allocator, NetworkStackSet& stacks, VpnProfiles& profiles, crypto::IRandom& random, const crypto::TrustStore* trust,
                       HostTrust& known_servers)
    : allocator_(allocator), stacks_(stacks), profiles_(profiles), random_(random), trust_(trust), known_servers_(known_servers), log_(allocator) {
  UniquePointer<TunnelInterface> nic = UniquePointer<TunnelInterface>::make(allocator, allocator);
  nic_ = nic.get();
  nic_holder_ = util::move(nic);
}

VpnManager::~VpnManager() { stop(); }

// Stopped: the set may keep the tunnel's interface and its stack after this manager is gone, so nothing may reach the manager through it
// any more, and nothing is routed to it. (Done in stop(), which comes before the set is cleared: ~VpnManager calls it again, and by then
// the set may have let the interface go.)
void VpnManager::detach_interface() {
  if (!nic_ || detached_ || !sink_) return;
  detached_ = true;
  if (tunnel_stack_index() >= 0) stacks_.set_tunnel_routing(TunnelRouting{});
  nic_->set_down();
  nic_->set_outbound_wake(nullptr, nullptr);
  nic_->set_log(nullptr, nullptr);
}

void VpnManager::set_prompter(IVpnPrompter* prompter) { prompter_ = prompter; }

void VpnManager::set_wall_clock(uint64_t (*clock)(void*), void* context) {
  wall_clock_ = clock;
  wall_clock_context_ = context;
}

void VpnManager::set_tunnel_factory(TunnelFactory factory, void* context) {
  factory_ = factory;
  factory_context_ = context;
}

bool VpnManager::prepare() {
  if (sink_) {
    if (detached_) {   // (started again after a stop)
      nic_->set_outbound_wake(&VpnManager::wake, this);
      nic_->set_log([](void* self, StringView line) { static_cast<VpnManager*>(self)->add_log(line); }, this);
      detached_ = false;
    }
    return true;
  }
  if (!nic_) [[unlikely]] return false;
  UniquePointer<Sink> sink = UniquePointer<Sink>::make(allocator_, *this);
  if (!sink || !nic_->initialize()) [[unlikely]] return false;
  nic_->set_outbound_wake(&VpnManager::wake, this);
  nic_->set_log([](void* self, StringView line) { static_cast<VpnManager*>(self)->add_log(line); }, this);
  sink_ = util::move(sink);
  return true;
}

bool VpnManager::start() {
  if (thread_) return true;
  if (!prepare()) [[unlikely]] return false;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  thread_ = kernel::spawn(&VpnManager::thread_main, this, "vpn");
  return thread_ != nullptr;
}

void VpnManager::stop() {
  if (!thread_) {
    if (tunnel_) end_tunnel(true);
    detach_interface();
    return;
  }
  disconnect();
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  wake(this);
  kernel::join(thread_);
  thread_ = nullptr;
  if (tunnel_) end_tunnel(true);   // (the thread may have stopped before it saw the disconnect)
  detach_interface();
}

void VpnManager::wake(void* self) { static_cast<VpnManager*>(self)->stacks_.notify_progress(); }

void VpnManager::thread_main(void* self) {
  VpnManager& manager = *static_cast<VpnManager*>(self);
  while (!__atomic_load_n(&manager.stopping_, __ATOMIC_ACQUIRE)) {
    const uint64_t seen = manager.stacks_.progress();
    manager.step();
    if (manager.nic_->outbound_waiting() != 0) continue;
    uint64_t wait_ms = 250;
    if (manager.tunnel_) {
      wait_ms = manager.tunnel_->poll_interval_ms();
    } else if (manager.profile_ && manager.retry_at_ms_) {
      const uint64_t now = manager.now_ms();
      wait_ms = manager.retry_at_ms_ > now ? manager.retry_at_ms_ - now : 1;
    }
    wait_ms = wait_ms < 1 ? 1 : (wait_ms > 250 ? 250 : wait_ms);
    manager.stacks_.wait_for_progress(seen, wait_ms * 1000);
  }
  if (manager.tunnel_) manager.end_tunnel(true);
  manager.apply_down(false);
}

uint64_t VpnManager::now_ms() const {
  if (transport_) return transport_->now_ms();
  return stacks_.count() ? stacks_.at(0)->now_ms() : 0;
}

bool VpnManager::connect(uint32_t profile_id) {
  if (!profiles_.summary(profile_id, nullptr, nullptr)) return false;
  {
    kernel::ScopedMutex lock(request_lock_);
    request_ = Request::Connect;
    requested_profile_ = profile_id;
  }
  wake(this);
  return thread_ != nullptr;
}

void VpnManager::disconnect() {
  {
    kernel::ScopedMutex lock(request_lock_);
    request_ = Request::Disconnect;
  }
  wake(this);
}

bool VpnManager::auto_connect() {
  List<uint32_t> ids(allocator_);
  profiles_.auto_connect_ids(&ids);
  return ids.count() > 0 && connect(ids[0]);
}

void VpnManager::step() {
  Request request;
  uint32_t requested;
  {
    kernel::ScopedMutex lock(request_lock_);
    request = request_;
    requested = requested_profile_;
    request_ = Request::None;
  }
  nic_->set_time(now_ms());

  if (request == Request::Disconnect || request == Request::Connect) {
    if (tunnel_) {
      set_state(VpnState::Disconnecting);
      end_tunnel(true);
    }
    profile_.reset();
    retry_at_ms_ = 0;
    apply_down(false);
    {
      kernel::ScopedMutex lock(status_lock_);
      status_.profile_id = 0;
      status_.attempt = 0;
      status_.retry_in_ms = 0;
    }
    set_state(VpnState::Disconnected);
  }
  if (request == Request::Connect) {
    UniquePointer<VpnProfile> profile = UniquePointer<VpnProfile>::make(allocator_, allocator_);
    if (!profile || !profiles_.get(requested, profile.get())) [[unlikely]] {
      fail(TunnelError::Configuration, "The connection no longer exists.");
      return;
    }
    profile_ = util::move(profile);
    was_up_ = false;
    was_tunnel_ = false;
    cancelled_ = false;
    retry_delay_ms_ = 0;
    {
      kernel::ScopedMutex lock(status_lock_);
      status_.profile_id = profile_->id;
      copy_text(status_.profile_name, profile_->name.view());
      status_.protocol = profile_->protocol;
      status_.error = TunnelError::None;
      status_.error_text[0] = 0;
      status_.description[0] = 0;
      status_.attempt = 1;
    }
    (void)profiles_.set_text(VpnProfiles::kSettingLastProfile, StringView());
    String id(allocator_);
    if (id.append_uint(profile_->id)) (void)profiles_.set_text(VpnProfiles::kSettingLastProfile, id.view());
    add_log_parts("Connecting to ", profile_->name.view());
    begin_attempt();
    return;
  }

  if (!tunnel_) {
    if (profile_ && retry_at_ms_ && now_ms() >= retry_at_ms_) {
      retry_at_ms_ = 0;
      {
        kernel::ScopedMutex lock(status_lock_);
        ++status_.attempt;
        status_.retry_in_ms = 0;
      }
      add_log("Trying again.");
      begin_attempt();
    } else if (profile_ && retry_at_ms_) {
      const uint64_t now = now_ms();
      kernel::ScopedMutex lock(status_lock_);
      status_.retry_in_ms = static_cast<uint32_t>(retry_at_ms_ > now ? retry_at_ms_ - now : 0);
    }
    return;
  }

  tunnel_->poll();
  if (tunnel_->state() == TunnelState::Up && now_ms() >= route_check_ms_) {
    route_check_ms_ = now_ms() + 1000;
    INetworkStack* route = stacks_.route_physical(server_address_);
    if (route && route != transport_) {
      if (tunnel_->network_changed(*route)) {
        transport_ = route;
        __atomic_store_n(&clock_, transport_, __ATOMIC_RELEASE);
        add_log("The network changed; the connection moved to it.");
      } else if (!tunnel_finished(tunnel_->state())) {
        // (The old path is gone: the tunnel would only time out. Connect again over the new one now, as a drop would, unless the profile
        // says not to reconnect.)
        end_tunnel(false);
        const bool kill_switch = profile_ && profile_->settings.get_bool(keys::kKillSwitch, false);
        if (!profile_ || !profile_->settings.get_bool(keys::kReconnect, true)) {
          fail(TunnelError::Unreachable, "The network changed, and the connection cannot move to the new one.");
          return;
        }
        add_log("The network changed; connecting again.");
        apply_down(kill_switch);
        retry_delay_ms_ = 0;
        retry_at_ms_ = now_ms();
        set_state(VpnState::Reconnecting);
        return;
      }
    }
  }
  const TunnelState state = tunnel_->state();
  if (state == TunnelState::Up) {
    if (!tunnel_up_) {
      tunnel_up_ = true;
      was_up_ = true;
      was_tunnel_ = true;
      retry_delay_ms_ = 0;
      start_dhcp_inform();
      apply_up();
    } else if (!same_addresses(tunnel_->addresses(), applied_)) {
      // (The tunnel connected again by itself, to the server it was redirected to or after reauthentication, and was given other
      // addresses, or its MTU changed: the interface and the routes follow. Another IPv4 address asks the DHCP server again.)
      add_log("The connection's addresses changed.");
      if (tunnel_->addresses().ipv4 != applied_.ipv4) start_dhcp_inform();
      apply_up();
    }
    poll_dhcp_inform();
    if (!tunnel_ || tunnel_->state() != TunnelState::Up) return;
    uint8_t packet[hardware::kEthernetMaxFrame];
    uint32_t length = 0;
    for (uint32_t n = 0; n < 256 && nic_->take_outbound(ByteView(packet), &length); ++n) (void)tunnel_->send_packet(ConstByteView(packet, length));
    kernel::ScopedMutex lock(status_lock_);
    status_.statistics = tunnel_->statistics();
    return;
  }
  if (state == TunnelState::Inside) {
    serve_inside();
    return;
  }
  if (!tunnel_finished(state)) return;

  // The connection ended by itself (the server went away, said goodbye, or refused us).
  const TunnelError error = state == TunnelState::Failed ? tunnel_->error() : TunnelError::Unreachable;
  String text(allocator_);
  if (!text.assign(state == TunnelState::Failed ? tunnel_->error_text() : StringView("The server ended the connection."))) [[unlikely]] text.clear();
  const bool up_before = tunnel_up_ || tunnel_inside_;
  // (a tunnel that retries by itself has already gone through its servers as its settings say: before it was up, a server it could not
  // reach is final; other failures are tried again as for any tunnel)
  const bool retried = !up_before && tunnel_->retries_by_itself() && (error == TunnelError::Unreachable || error == TunnelError::Timeout);
  end_tunnel(false);
  const bool kill_switch = profile_ && profile_->settings.get_bool(keys::kKillSwitch, false);
  const bool reconnect = profile_ && profile_->settings.get_bool(keys::kReconnect, true) && !cancelled_ && !permanent(error) && !retried;
  uint32_t attempts = 0;
  {
    kernel::ScopedMutex lock(status_lock_);
    attempts = status_.attempt;
  }
  if (reconnect && (was_up_ || attempts < kTriesBeforeUp)) {
    retry_delay_ms_ = retry_delay_ms_ ? (retry_delay_ms_ * 2 > kMaxRetryMs ? kMaxRetryMs : retry_delay_ms_ * 2) : kFirstRetryMs;
    retry_at_ms_ = now_ms() + retry_delay_ms_;
    apply_down(kill_switch && was_tunnel_);
    {
      kernel::ScopedMutex lock(status_lock_);
      status_.error = error;
      copy_text(status_.error_text, text.view());
      status_.retry_in_ms = retry_delay_ms_;
    }
    add_log_parts(up_before ? "The connection dropped: " : "Could not connect: ", text.view());
    set_state(VpnState::Reconnecting);
    return;
  }
  fail(error, text.view());
}

// The tunnel found this computer inside the corporate network and keeps a session without a tunnel (TunnelState::Inside): nothing goes
// through the VPN (no addresses, no routes, no kill switch), and the state says so. When the network that reaches the server changes, the
// connection starts again from the beginning, which looks again whether this computer is inside.
void VpnManager::serve_inside() {
  if (!tunnel_inside_) {
    tunnel_inside_ = true;
    was_up_ = true;
    retry_delay_ms_ = 0;
    apply_down(false);
    {
      kernel::ScopedMutex lock(status_lock_);
      status_.addresses = TunnelAddresses();
      status_.connected_ms = now_ms();
      status_.attempt = 0;
      status_.retry_in_ms = 0;
      status_.error = TunnelError::None;
      status_.error_text[0] = 0;
      status_.full_tunnel = false;
      copy_text(status_.description, tunnel_->description());
    }
    route_check_ms_ = now_ms() + 1000;
    add_log_parts("Inside the corporate network: no tunnel is needed. ", tunnel_->description());
    set_state(VpnState::Inside);
  }
  if (now_ms() >= route_check_ms_) {
    route_check_ms_ = now_ms() + 1000;
    INetworkStack* route = stacks_.route_physical(server_address_);
    if (route != transport_) {
      end_tunnel(true);
      if (!profile_ || !profile_->settings.get_bool(keys::kReconnect, true)) {
        fail(TunnelError::Unreachable, "The network changed.");
        return;
      }
      add_log("The network changed; looking again for the corporate network.");
      retry_delay_ms_ = 0;
      retry_at_ms_ = now_ms();
      set_state(VpnState::Reconnecting);
      return;
    }
  }
  kernel::ScopedMutex lock(status_lock_);
  status_.statistics = tunnel_->statistics();
}

void VpnManager::begin_attempt() {
  set_state(was_up_ ? VpnState::Reconnecting : VpnState::Connecting);
  if (!prepare()) [[unlikely]] {
    fail(TunnelError::Internal, "Out of memory.");
    return;
  }
  if (!resolve_server(&server_address_)) {
    fail(TunnelError::Unreachable, "The server's name could not be found.");
    return;
  }
  // The kill switch keeps everything but the server blocked while reconnecting; the server must be reachable before the tunnel starts.
  transport_ = stacks_.route_physical(server_address_);
  if (transport_) __atomic_store_n(&clock_, transport_, __ATOMIC_RELEASE);
  if (!transport_) {
    fail(TunnelError::Unreachable, "No network connection reaches the server.");
    return;
  }
  if (was_tunnel_ && profile_->settings.get_bool(keys::kKillSwitch, false)) apply_down(true);
  TunnelEnvironment env;
  env.allocator = &allocator_;
  env.transport = transport_;
  env.server_address = server_address_;
  env.server_name = profile_->host();
  env.port = profile_->effective_port();
  env.profile = profile_.get();
  env.sink = sink_.get();
  env.secrets = this;
  env.random = &random_;
  env.locator = this;
  env.trust = trust_;
  env.wall_clock = wall_clock_;
  env.wall_clock_context = wall_clock_context_;
  env.tls_sessions = &tls_sessions_;
  env.endpoint = endpoint_;
  tunnel_ = factory_ ? factory_(env, factory_context_) : make_tunnel(env);
  if (!tunnel_) [[unlikely]] {
    fail(TunnelError::Internal, "Out of memory.");
    return;
  }
  if (!tunnel_->start()) {
    String text(allocator_);
    const TunnelError error = tunnel_->error() == TunnelError::None ? TunnelError::Internal : tunnel_->error();
    if (!text.assign(tunnel_->error_text().empty() ? StringView("The connection could not be started.") : tunnel_->error_text())) [[unlikely]] text.clear();
    tunnel_.reset();
    fail(error, text.view());
  }
}

bool VpnManager::resolve_server(IpAddress* out) { return resolve_host(profile_->host(), out); }

bool VpnManager::resolve_host(StringView host, IpAddress* out) {
  Ipv4Address v4;
  Ipv6Address v6;
  if (parse_ipv4(host, &v4)) {
    *out = IpAddress(v4);
    return true;
  }
  if (parse_ipv6(host, &v6)) {
    *out = IpAddress(v6);
    return true;
  }
  if (!stacks_.resolve(host, kResolveTimeoutMs, &v4, nullptr, true)) return false;
  *out = IpAddress(v4);
  return true;
}

bool VpnManager::resolve(StringView name, IpAddress* out) { return resolve_host(name, out); }

bool VpnManager::resolve_address(const IpAddress& address, String* name) {
  char host[256];
  uint32_t length = 0;
  if (stacks_.resolve_address(address, kResolveTimeoutMs, ArrayView<char>(host), &length, true) != NetworkStackSet::ReverseResult::Found) return false;
  return name->assign(StringView(host, length));
}

INetworkStack* VpnManager::move_server(const IpAddress& server) {
  INetworkStack* route = stacks_.route_physical(server);
  if (!route) return nullptr;
  server_address_ = server;
  transport_ = route;
  __atomic_store_n(&clock_, transport_, __ATOMIC_RELEASE);
  // The new server stays outside the tunnel, as the first one was: in the routes while up, past the kill switch while blocked.
  bool blocking = false;
  {
    kernel::ScopedMutex lock(status_lock_);
    blocking = status_.kill_switch_blocking;
  }
  TunnelRouting* routing = &routing_scratch_;
  if (tunnel_up_) {
    if (build_routing(routing, true)) stacks_.set_tunnel_routing(*routing);
  } else if (blocking) {
    if (build_routing(routing, false)) stacks_.set_tunnel_routing(*routing);
  }
  add_log("The server sent the connection to another server.");
  return route;
}

void VpnManager::end_tunnel(bool tell_server) {
  if (tunnel_ && tell_server && !tunnel_finished(tunnel_->state())) {
    tunnel_->stop();
    // A goodbye takes a round trip at most: give it a moment, then go regardless.
    const uint64_t until = now_ms() + 1000;
    while (!tunnel_finished(tunnel_->state()) && now_ms() < until) {
      const uint64_t seen = stacks_.progress();
      tunnel_->poll();
      stacks_.wait_for_progress(seen, 5000);
    }
  }
  if (tunnel_) {
    kernel::ScopedMutex lock(status_lock_);
    status_.statistics = tunnel_->statistics();
  }
  tunnel_.reset();
  dhcp_inform_.stop();
  dhcp_answered_ = false;
  transport_ = nullptr;
  if (tunnel_up_) {
    tunnel_up_ = false;
    nic_->set_down();
    add_log("Disconnected.");
  }
  if (tunnel_inside_) {
    tunnel_inside_ = false;
    add_log("The session inside the corporate network ended.");
  }
}

void VpnManager::apply_up(bool refresh) {
  applied_ = tunnel_->addresses();
  TunnelAddresses a = applied_;
  merge_dhcp(&a);
  effective_ = a;
  const VpnSettings& s = profile_->settings;
  // The profile's DNS servers replace the server's; ignore_server_dns drops the server's.
  const StringView own_dns = s.get(keys::kDns);
  if (!own_dns.empty() || s.get_bool(keys::kIgnoreServerDns, false)) a.dns_count = 0;
  if (s.get_bool(keys::kIgnoreServerDns, false)) a.dns_rule_count = 0;   // (the server's split-DNS rules are the server's DNS too)
  uint64_t cursor = 0;
  StringView line;
  while (VpnSettings::next_line(own_dns, &cursor, &line)) {
    Ipv4Address v4;
    Ipv6Address v6;
    if (parse_ipv4(line, &v4)) (void)a.add_dns(IpAddress(v4));
    else if (parse_ipv6(line, &v6)) (void)a.add_dns(IpAddress(v6));
  }
  nic_->set_up(a);

  // The tunnel's own stack: added to the set the first time, kept from then on (stacks are never taken out of the set).
  int32_t index = tunnel_stack_index();
  if (index < 0) {
    if (stacks_.add_owned(util::move(nic_holder_), NetworkStackSet::StackKind::Tunnel)) {
      for (uint32_t i = 0; i < stacks_.count(); ++i)
        if (&stacks_.at(i)->interface() == static_cast<hardware::INetworkInterface*>(nic_)) index = static_cast<int32_t>(i);
    }
    __atomic_store_n(&stack_index_, index, __ATOMIC_RELEASE);
  }
  if (index < 0) [[unlikely]] {
    add_log("The tunnel's network adapter could not be added.");
    tunnel_->stop();
    return;
  }
  NetworkStack* stack = stacks_.at(static_cast<uint32_t>(index));
  IpConfiguration c;
  c.address = a.ipv4;
  c.netmask = netmask_from_length(a.ipv4_prefix);
  // (a gateway outside a /32 or point-to-point subnet is made up: the tunnel interface answers ARP for every address)
  c.gateway = a.ipv4_peer.is_unspecified() ? Ipv4Address::make(10, 255, 255, 254) : a.ipv4_peer;
  Ipv6Address dns6 = kIpv6Any;
  for (uint32_t i = 0; i < a.dns_count; ++i) {
    if (!a.dns[i].v6 && c.dns.is_unspecified()) c.dns = a.dns[i].ipv4;
    if (a.dns[i].v6 && dns6.is_unspecified()) dns6 = a.dns[i].ipv6;
  }
  stack->configure(c);
  stack->configure6(a.ipv6, a.ipv6_prefix, TunnelInterface::kPeerLinkLocal, dns6);
  // The server's other addresses: secondary ones on the same interface (taken away first: a change of addresses replaces them all).
  static_assert(TunnelAddresses::kMaxExtraPerVersion <= INetworkStack::kMaxSecondaryAddresses, "the stack holds every extra address of a version");
  stack->clear_secondary_addresses();
  for (uint32_t i = 0; i < a.extra_address_count && i < TunnelAddresses::kMaxExtraAddresses; ++i)
    if (!stack->add_address(a.extra_addresses[i])) [[unlikely]] add_log("An address of the connection could not be put on the tunnel's adapter.");
  if (a.extra_address_count != 0) {   // (the window shows the addresses on one line; the log has each with its prefix)
    char line[40 + (TunnelAddresses::kMaxExtraAddresses + 2) * 46];
    uint32_t used = 0;
    const auto put = [&](StringView piece) {
      for (char ch : piece)
        if (used + 1 < sizeof line) line[used++] = ch;
    };
    put("Addresses: ");
    for (uint32_t i = 0, n = a.address_count(); i < n; ++i) {
      const InterfaceAddress entry = a.address_at(i);
      char text[64];
      const uint32_t length = format_prefix(IpPrefix{entry.address, entry.prefix_length}, ArrayView<char>(text, sizeof text));
      if (i) put(", ");
      put(StringView(text, length));
    }
    add_log(StringView(line, used));
  }
  // Split DNS by domain: the tunnel's resolver asks each rule's servers for the names under its domains.
  DnsServerRules* rules = &dns_rules_scratch_;
  *rules = DnsServerRules{};
  uint32_t left_out = 0;
  for (uint32_t r = 0; r < a.dns_rule_count && r < TunnelAddresses::kMaxDnsRules; ++r) {
    const TunnelAddresses::DnsRule& rule = a.dns_rules[r];
    const ArrayView<const IpAddress> servers(rule.dns, rule.dns_count < TunnelAddresses::kMaxDns ? rule.dns_count : TunnelAddresses::kMaxDns);
    for (uint32_t d = 0, n = rule.domain_count(); d < n; ++d) left_out += !rules->add(rule.domain_at(d), servers);
  }
  if (!stack->dns_resolver().set_domain_servers(*rules)) [[unlikely]] add_log("The split-DNS rules could not be put in force (out of memory).");
  else if (rules->count) {
    ppp::LogLine line("Split DNS: ");
    line.u(rules->count).s(rules->count == 1 ? " domain with servers of its own" : " domains with servers of their own");
    if (left_out) line.s(", ").u(left_out).s(" left out");
    add_log(line.view());
  }

  {
    kernel::ScopedMutex lock(status_lock_);
    status_.addresses = a;
    if (!refresh) status_.connected_ms = now_ms();
    status_.attempt = 0;
    status_.retry_in_ms = 0;
    status_.error = TunnelError::None;
    status_.error_text[0] = 0;
    copy_text(status_.description, tunnel_->description());
  }
  TunnelRouting* routing = &routing_scratch_;
  if (build_routing(routing, true)) stacks_.set_tunnel_routing(*routing);
  {
    kernel::ScopedMutex lock(status_lock_);
    status_.full_tunnel = routing->all_traffic;
    status_.kill_switch_blocking = false;
  }
  if (refresh) return;
  add_log_parts("Connected. ", tunnel_->description());
  set_state(VpnState::Connected);
}

bool VpnManager::dhcp_inform_wanted() const {
  if (!profile_ || !profile_->settings.get_bool(keys::kDhcpInform, true)) return false;
  // (the protocols of Windows' own VPN client, which servers made for it answer: RRAS, strongSwan set up for Windows clients)
  const VpnProtocol p = profile_->protocol;
  return p == VpnProtocol::Ikev2 || p == VpnProtocol::Sstp || p == VpnProtocol::Pptp || p == VpnProtocol::L2tpIpsec;
}

void VpnManager::start_dhcp_inform() {
  dhcp_inform_.stop();
  dhcp_answered_ = false;
  dhcp_send_failed_ = false;
  if (!tunnel_ || !dhcp_inform_wanted()) return;
  const Ipv4Address address = tunnel_->addresses().ipv4;
  if (address.is_unspecified()) return;   // (no IPv4 through the tunnel: nothing to ask from)
  // (option 12: the computer's name, as the endpoint checks give it)
  dhcp_inform_.start(address, endpoint_ ? endpoint_->host_name() : StringView(kEndpointHostName), random_, now_ms());
}

void VpnManager::poll_dhcp_inform() {
  if (!tunnel_ || tunnel_->state() != TunnelState::Up) return;
  if (dhcp_inform_.state() == DhcpInformClient::State::Waiting) {
    uint8_t packet[DhcpInformClient::kMaxPacket];
    const uint32_t length = dhcp_inform_.poll(now_ms(), ByteView(packet));
    if (length) {
      if (dhcp_inform_.transmissions() == 1) add_log("Asking the server for routes and the DNS suffix (DHCPINFORM).");
      if (!tunnel_->send_packet(ConstByteView(packet, length)) && !dhcp_send_failed_) {
        dhcp_send_failed_ = true;
        add_log("The DHCPINFORM could not be sent through the tunnel (the server's traffic selectors may leave out the broadcast address).");
      }
    }
  }
  if (dhcp_inform_.state() == DhcpInformClient::State::NoAnswer) {
    // (Never made up: the connection goes on with what the tunnel itself was given.)
    add_log("No answer to the DHCPINFORM: the connection keeps the routes and DNS settings the server gave when it connected.");
    dhcp_inform_.stop();
    return;
  }
  if (dhcp_inform_.state() != DhcpInformClient::State::Answered || dhcp_answered_) return;
  dhcp_answered_ = true;
  const DhcpInformResult& r = dhcp_inform_.result();
  ppp::LogLine line("DHCPINFORM answered by ");
  line.ip(IpAddress(r.server)).s(": ");
  const char* source = r.route_source == DhcpInformResult::RouteSource::Classless249 ? " (option 249)"
                       : r.route_source == DhcpInformResult::RouteSource::Classless121 ? " (option 121)"
                       : r.route_source == DhcpInformResult::RouteSource::Classful33   ? " (option 33)"
                                                                                       : "";
  line.u(r.route_count).s(r.route_count == 1 ? " route" : " routes").s(source);
  if (r.routes_dropped) line.s(", ").u(r.routes_dropped).s(" left out");
  if (r.dns_count) line.s(", ").u(r.dns_count).s(r.dns_count == 1 ? " DNS server" : " DNS servers");
  if (r.domain[0]) line.s(", DNS suffix ").s(r.domain_view());
  if (r.search_bytes) line.s(", a search list");
  line.s(".");
  add_log(line.view());
  apply_up(true);
}

void VpnManager::merge_dhcp(TunnelAddresses* a) const {
  if (!dhcp_answered_) return;
  const DhcpInformResult& r = dhcp_inform_.result();
  // Routes: through the tunnel whatever their router (inside a tunnel every next hop is the server); a route of length 0 is all traffic.
  for (uint32_t i = 0; i < r.route_count && i < DhcpInformResult::kMaxRoutes; ++i) {
    if (r.routes[i].destination.length == 0) a->default_route = true;
    else (void)a->add_route(r.routes[i].destination);   // (a full table keeps the tunnel's own routes first)
  }
  // DNS servers: DHCPINFORM's replace the IPv4 ones IPCP or IKEv2 gave (Microsoft KB 232703); IPv6 ones stay.
  if (r.dns_count) {
    IpAddress kept[TunnelAddresses::kMaxDns];
    uint32_t kept_count = 0;
    for (uint32_t i = 0; i < a->dns_count && i < TunnelAddresses::kMaxDns; ++i)
      if (a->dns[i].v6) kept[kept_count++] = a->dns[i];
    a->dns_count = 0;
    for (uint32_t i = 0; i < r.dns_count; ++i) (void)a->add_dns(IpAddress(r.dns[i]));
    for (uint32_t i = 0; i < kept_count; ++i) (void)a->add_dns(kept[i]);
  }
  // Names: option 15 becomes the connection's DNS suffix (the first domain), the tunnel's own follow, then option 119's search list.
  if (r.domain[0] || r.search_bytes) {
    char domain[TunnelAddresses::kMaxDomainBytes];
    char more[TunnelAddresses::kMaxDomainBytes];
    const uint32_t more_bytes = a->more_domain_bytes <= sizeof more ? a->more_domain_bytes : 0;
    for (uint32_t i = 0; i < sizeof domain; ++i) domain[i] = a->domain[i];
    domain[sizeof domain - 1] = 0;
    for (uint32_t i = 0; i < more_bytes; ++i) more[i] = a->more_domains[i];
    a->domain[0] = 0;
    a->more_domain_bytes = 0;
    if (r.domain[0]) (void)a->add_domain(r.domain_view());
    if (domain[0]) (void)a->add_domain(StringView(domain));
    for (uint32_t at = 0; at < more_bytes;) {
      const StringView name = until_nul(StringView(more + at, more_bytes - at));
      (void)a->add_domain(name);
      at += static_cast<uint32_t>(name.size()) + 1;
    }
    for (uint32_t at = 0; at < r.search_bytes;) {
      const StringView name = until_nul(StringView(r.search + at, r.search_bytes - at));
      (void)a->add_domain(name);
      at += static_cast<uint32_t>(name.size()) + 1;
    }
  }
}

void VpnManager::apply_down(bool keep_kill_switch) {
  TunnelRouting* routing = &routing_scratch_;
  const bool blocking = keep_kill_switch && profile_ && build_routing(routing, false);
  if (blocking) stacks_.set_tunnel_routing(*routing);
  else stacks_.set_tunnel_routing(TunnelRouting{});
  const int32_t index = tunnel_stack_index();
  if (index >= 0) {
    NetworkStack* stack = stacks_.at(static_cast<uint32_t>(index));
    stack->clear_secondary_addresses();
    stack->configure(IpConfiguration{});
    stack->configure6(kIpv6Any, 0, kIpv6Any, kIpv6Any);
    dns_rules_scratch_ = DnsServerRules{};
    if (!stack->dns_resolver().set_domain_servers(dns_rules_scratch_)) [[unlikely]] add_log("The split-DNS rules could not be cleared.");
  }
  kernel::ScopedMutex lock(status_lock_);
  status_.kill_switch_blocking = blocking;
  status_.full_tunnel = false;
  status_.addresses = TunnelAddresses{};
  status_.connected_ms = 0;
}

bool VpnManager::build_routing(TunnelRouting* routing, bool up) const {
  *routing = TunnelRouting{};
  const VpnSettings& s = profile_->settings;
  const TunnelAddresses* a = up && tunnel_ ? &effective_ : nullptr;
  const bool server_routes = a && !s.get_bool(keys::kIgnoreServerRoutes, false);
  // A full tunnel unless the profile says otherwise, or (when the profile does not say) the server pushed routes of its own and no default.
  bool full = s.get_bool(keys::kFullTunnel, true);
  if (!s.has(keys::kFullTunnel) && server_routes && a->route_count > 0 && !a->default_route) full = false;
  routing->stack = up ? tunnel_stack_index() : -1;
  routing->all_traffic = full;
  routing->allow_lan = s.get_bool(keys::kAllowLan, true);
  routing->block_outside = s.get_bool(keys::kKillSwitch, false);
  // The server itself never goes into the tunnel.
  const IpPrefix server{server_address_, static_cast<uint8_t>(server_address_.v6 ? 128 : 32)};
  bool good = routing->add_excluded(server);
  uint64_t cursor = 0;
  StringView line;
  IpPrefix prefix;
  const StringView excluded = s.get(keys::kExcludedRoutes);
  while (VpnSettings::next_line(excluded, &cursor, &line))
    if (parse_prefix(line, &prefix)) good = routing->add_excluded(prefix) && good;
  if (server_routes)
    for (uint32_t i = 0; i < a->excluded_count; ++i) good = routing->add_excluded(a->excluded[i]) && good;
  if (!full) {
    cursor = 0;
    const StringView routes = s.get(keys::kRoutes);
    while (VpnSettings::next_line(routes, &cursor, &line))
      if (parse_prefix(line, &prefix)) good = routing->add_included(prefix) && good;
    if (server_routes)
      for (uint32_t i = 0; i < a->route_count; ++i) good = routing->add_included(a->routes[i]) && good;
  }
  cursor = 0;
  const StringView domains = s.get(keys::kDnsDomains);
  while (VpnSettings::next_line(domains, &cursor, &line)) good = routing->add_domain(line) && good;
  if (a && !s.get_bool(keys::kIgnoreServerDns, false)) {
    for (uint32_t i = 0, n = a->domain_count(); i < n; ++i) good = routing->add_domain(a->domain_at(i)) && good;
    // (the split-DNS rules' domains are resolved inside the tunnel, by their own servers)
    for (uint32_t r = 0; r < a->dns_rule_count && r < TunnelAddresses::kMaxDnsRules; ++r)
      for (uint32_t i = 0, n = a->dns_rules[r].domain_count(); i < n; ++i) good = routing->add_domain(a->dns_rules[r].domain_at(i)) && good;
  }
  // (a list too long for the table loses its tail, which is logged; the server stays excluded, being first)
  return good || routing->excluded_count > 0;
}

void VpnManager::fail(TunnelError error, StringView text) {
  {
    kernel::ScopedMutex lock(status_lock_);
    status_.error = error;
    copy_text(status_.error_text, text);
    status_.retry_in_ms = 0;
  }
  add_log_parts("Failed: ", text);
  retry_at_ms_ = 0;
  const bool keep = was_tunnel_ && profile_ && profile_->settings.get_bool(keys::kKillSwitch, false);
  apply_down(keep);
  if (!keep) profile_.reset();
  set_state(VpnState::Failed);
}

void VpnManager::set_state(VpnState state) {
  {
    kernel::ScopedMutex lock(status_lock_);
    status_.state = state;
  }
  __atomic_add_fetch(&version_, 1, __ATOMIC_ACQ_REL);
  kernel::ScopedMutex guard(change_lock_);
  change_cv_.notify_all();
}

void VpnManager::wait_for_change(uint64_t seen, uint64_t timeout_us) {
  if (timeout_us == 0) return;
  kernel::ScopedMutex guard(change_lock_);
  if (version() == seen) change_cv_.wait(change_lock_, timeout_us);
}

VpnStatus VpnManager::status() const {
  // (the clock of the transport the connection last used: the one connected_ms was read from; transport_ itself is the VPN thread's)
  INetworkStack* clock = __atomic_load_n(&clock_, __ATOMIC_ACQUIRE);
  const uint64_t now = clock ? clock->now_ms() : stacks_.count() ? stacks_.at(0)->now_ms() : 0;
  kernel::ScopedMutex lock(status_lock_);
  VpnStatus out = status_;
  out.now_ms = now;
  return out;
}

void VpnManager::add_log(StringView line) {
  String copy(allocator_);
  if (!copy.assign(line)) [[unlikely]] return;
  kernel::ScopedMutex lock(status_lock_);
  if (log_.count() >= kLogLines) log_.remove_at(0);
  (void)log_.push_back(util::move(copy));
}

void VpnManager::add_log_parts(StringView a, StringView b) {
  String line(allocator_);
  if (line.assign(a) && line.append(b)) add_log(line.view());
}

void VpnManager::log_lines(List<String>* out) const {
  kernel::ScopedMutex lock(status_lock_);
  for (const String& line : log_) {
    String copy(allocator_);
    if (!copy.assign(line.view()) || !out->push_back(util::move(copy))) [[unlikely]] return;
  }
}

// --- the tunnel's questions

bool VpnManager::secret(StringView name, String* out) {
  if (!profile_) return false;
  const uint32_t id = profile_->id;
  if (profiles_.has_secret(id, name)) {
    if (!profiles_.unlocked() && prompter_ && !prompter_->unlock_vault(false)) {
      cancelled_ = true;
      return false;
    }
    if (profiles_.secret(id, name, out)) return true;
    add_log("A saved secret could not be opened; asking for it instead.");
  }
  if (!prompter_) return false;
  bool remember = false;
  if (!prompter_->ask_secret(profile_->name.view(), name, out, &remember)) {
    cancelled_ = true;
    return false;
  }
  if (remember) {
    if (!profiles_.unlocked()) (void)prompter_->unlock_vault(!profiles_.has_master());
    if (!profiles_.unlocked() || !profiles_.store_secret(id, name, out->view())) add_log("The secret was not saved (the vault is locked).");
  }
  return true;
}

bool VpnManager::ask(StringView title, StringView prompt, bool hidden, String* answer) {
  if (!prompter_ || !profile_) return false;
  if (prompter_->ask(profile_->name.view(), title, prompt, hidden, answer)) return true;
  cancelled_ = true;
  return false;
}

bool VpnManager::update_secret(StringView name, StringView value) {
  if (!profile_) [[unlikely]] return false;
  const uint32_t id = profile_->id;
  if (!profiles_.has_secret(id, name)) return false;   // (not saved: nothing to bring up to date)
  if (!profiles_.unlocked() && (!prompter_ || !prompter_->unlock_vault(false))) [[unlikely]] {
    add_log("The new password was not saved (the vault is locked): the saved one is out of date.");
    return false;
  }
  if (!profiles_.store_secret(id, name, value)) [[unlikely]] {
    add_log("The new password could not be saved: the saved one is out of date.");
    return false;
  }
  return true;
}

bool VpnManager::confirm_identity(StringView key, const uint8_t (&fingerprint)[32], StringView description) {
  if (!known_servers_.ask_first(key)) [[unlikely]] return false;
  const HostTrust::Result result = known_servers_.check(key, fingerprint);
  if (result == HostTrust::Result::Match) return true;
  if (result != HostTrust::Result::Unconfirmed && result != HostTrust::Result::Changed) return false;
  if (!prompter_ || !profile_ || !prompter_->confirm_identity(profile_->name.view(), key, fingerprint, description, result == HostTrust::Result::Changed)) {
    cancelled_ = true;
    return false;
  }
  if (!known_servers_.confirm(key)) [[unlikely]] return false;
  if (!profiles_.save_known_servers(known_servers_)) add_log("The server's identity could not be saved; it will be asked about again.");
  return true;
}

WebSignInResult VpnManager::web_sign_in(StringView title, StringView login_url, StringView final_url, StringView token_cookie, StringView error_cookie,
                                        String* value) {
  if (!prompter_ || !profile_) return WebSignInResult::NoBrowser;
  const WebSignInResult result = prompter_->web_sign_in(profile_->name.view(), title, login_url, final_url, token_cookie, error_cookie, value);
  if (result == WebSignInResult::Cancelled) cancelled_ = true;
  return result;
}

WebSignInResult VpnManager::web_sign_in_page(StringView title, StringView login_url, StringView final_url, StringView marker, String* page) {
  if (!prompter_ || !profile_) return WebSignInResult::NoBrowser;
  const WebSignInResult result = prompter_->web_sign_in_page(profile_->name.view(), title, login_url, final_url, marker, page);
  if (result == WebSignInResult::Cancelled) cancelled_ = true;
  return result;
}

WebSignInResult VpnManager::web_sign_in_response(StringView title, StringView login_url, StringView final_url, StringView marker, StringView header_marker,
                                                 String* page, String* headers) {
  headers->clear();
  if (!prompter_ || !profile_) return WebSignInResult::NoBrowser;
  const WebSignInResult result = prompter_->web_sign_in_response(profile_->name.view(), title, login_url, final_url, marker, header_marker, page, headers);
  if (result == WebSignInResult::Cancelled) cancelled_ = true;
  return result;
}

}  // namespace network::vpn
