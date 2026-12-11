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

#include "Network/NetworkStack.hpp"
#include "Utility/AllocatedView.hpp"
#include "Network/Checksum.hpp"
#include "Kernel/Thread.hpp"

namespace network {

namespace {
constexpr uint32_t kArpPacketSize = 28;
constexpr uint64_t kArpLifetimeMs = 120000;
constexpr uint32_t kArpRetryMs = 1000, kArpMaxRequests = 3;
constexpr uint32_t kMaxPending = 8;
constexpr uint32_t kMaxLooped = 256;         // packets to itself not yet delivered; more are dropped (TCP sends them again)
constexpr uint32_t kLoopedPerPoll = 4096;    // a bound on the exchanges one poll() carries on over the loopback
constexpr uint32_t kFramesPerPoll = 64;  // bound the work done in one poll()
constexpr uint32_t kFramesPerBatch = 16;  // received frames handled per hold of the lock (see poll())
constexpr uint8_t kIcmpEchoReply = 0, kIcmpEchoRequest = 8;
constexpr uint16_t kArpRequest = 1, kArpReply = 2;
// RFC 3927: three probes about a second apart, two seconds of quiet, two announcements two seconds apart, ten conflicts before slowing down, defend an address once in ten seconds.
constexpr uint32_t kLinkLocalProbes = 3, kLinkLocalAnnouncements = 2, kLinkLocalMaxConflicts = 10;
constexpr uint64_t kLinkLocalProbeMs = 1000, kLinkLocalQuietMs = 2000, kLinkLocalAnnounceMs = 2000, kLinkLocalRateLimitMs = 60000, kLinkLocalDefendMs = 10000, kLinkLocalDhcpRetryMs = 60000;
}  // namespace

NetworkStack::NetworkStack(hardware::INetworkInterface& nic, hardware::IClock& clock, allocators::IAllocator& allocator)
    : mutex_(true),
      ip_lock_(true),
      nic_(nic),
      clock_(clock),
      allocator_(allocator),
      arp_(allocator),
      pending_(allocator),
      looped_(allocator),
      egress_(allocator),
      udp_(*this, allocator),
      raw_(*this, allocator),
      taps_(*this, allocator),
      tcp_(*this, allocator),
      pending6_(allocator) {}

NetworkStack::~NetworkStack() {
  for (UniquePointer<RxQueue>& rx : rx_)
    if (rx) release_view(allocator_, rx->storage);
  release_view(allocator_, segment_frame_);
}

bool NetworkStack::initialize() {
  dhcp_socket_ = udp_.open(DhcpClient::kClientPort);
  if (!dhcp_socket_) return false;
  IIpLayer& ip = *this;
  IDhcpListener& listener = *this;  // private base: converted here, where it is accessible
  dhcp_ = UniquePointer<DhcpClient>::make(allocator_, ip, dhcp_socket_, nic_.mac_address(), listener);
  INetworkStack& stack = *this;
  resolver_ = UniquePointer<DnsResolver>::make(allocator_, stack, allocator_);
  // A receive queue's state each (without the coalescing memory, its frames are just handled one by one).
  const uint32_t queues = nic_.receive_queue_count();
  queue_count_ = queues == 0 ? 1 : queues < kMaxQueues ? queues : kMaxQueues;
  for (uint32_t q = 0; q < queue_count_; ++q) {
    rx_[q] = UniquePointer<RxQueue>::make(allocator_);
    if (!rx_[q]) return false;
    rx_[q]->storage = allocate_view<uint8_t>(allocator_, kCoalesceBytes);
    rx_[q]->coalescer = TcpCoalescer(rx_[q]->storage);
  }
  return dhcp_ && resolver_;
}

// ------------------------------------------------------------------ configuration

IpConfiguration NetworkStack::configuration() const {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  return config_;
}

void NetworkStack::configure(const IpConfiguration& configuration) {
  kernel::ScopedRecursiveMutex guard(mutex_);
  dhcp_->stop();
  kernel::ScopedRecursiveMutex ip(ip_lock_);
  link_local_state_ = LinkLocalState::Off;
  config_ = configuration;
}

void NetworkStack::start_dhcp() {
  kernel::ScopedRecursiveMutex guard(mutex_);
  dhcp_->start();
}

void NetworkStack::on_lease(const IpConfiguration& configuration) {
  kernel::ScopedRecursiveMutex ip(ip_lock_);
  link_local_state_ = LinkLocalState::Off;  // a real lease replaces a made-up address
  config_ = configuration;
}

void NetworkStack::on_lease_lost() {
  kernel::ScopedRecursiveMutex ip(ip_lock_);
  if (link_local_state_ != LinkLocalState::Bound && link_local_state_ != LinkLocalState::Announcing) config_ = IpConfiguration{};
}

bool NetworkStack::wait_for_address(uint32_t timeout_ms) {
  const uint64_t deadline = now_ms() + timeout_ms;
  while (!configuration().configured()) {  // the lock is taken per step, never held while waiting
    if (now_ms() >= deadline) return false;
    poll();
    kernel::sleep_us(200);
  }
  return true;
}

SharedPointer<IFrameTap> NetworkStack::frame_open() { return taps_.open(); }

bool NetworkStack::send_link_frame(ConstByteView frame, const void* origin) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  taps_.sent(frame, origin);      // (the other taps see it; the one that sends it does not)
  return transmit_now(EgressQueue::Kind::Plain, frame, hardware::TransmitChecksum{}, 0);
}

void NetworkStack::want_all_frames(bool wanted) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (wanted) {
    if (all_frames_users_ == 0) nic_.accept_all_frames(true);      // (an interface that cannot goes on as before: nothing more arrives)
    __atomic_store_n(&all_frames_users_, all_frames_users_ + 1, __ATOMIC_RELEASE);
  } else if (all_frames_users_ != 0) {
    __atomic_store_n(&all_frames_users_, all_frames_users_ - 1, __ATOMIC_RELEASE);
    if (all_frames_users_ == 0) nic_.accept_all_frames(false);
  }
}

void NetworkStack::want_all_multicast(bool wanted) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (wanted) {
    if (all_multicast_users_ == 0) nic_.accept_all_multicast(true);
    __atomic_store_n(&all_multicast_users_, all_multicast_users_ + 1, __ATOMIC_RELEASE);
  } else if (all_multicast_users_ != 0) {
    __atomic_store_n(&all_multicast_users_, all_multicast_users_ - 1, __ATOMIC_RELEASE);
    // (the stack's own groups and IPv6's neighbour discovery need multicast frames too)
    if (all_multicast_users_ == 0 && group_count_ == 0 && !ipv6_started_) nic_.accept_all_multicast(false);
  }
}

bool NetworkStack::loop_ip_packet(ConstByteView packet) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (packet.empty() || packet.size() > kMtu || looped_.count() >= kMaxLooped) return false;
  LoopedPacket p;
  p.length = static_cast<uint16_t>(packet.size());
  if (!ByteView(p.ip_packet).copy_from(packet) || !looped_.enqueue(p)) return false;
  wake_service();
  return true;
}

SharedPointer<IRawSocket> NetworkStack::raw_open(bool v6, uint8_t protocol, RawKind kind, uint16_t identifier) {
  return raw_.open(v6, protocol, kind, identifier);
}

SharedPointer<IUdpSocket> NetworkStack::udp_open_families(uint16_t port, IpFamilies families) {
  return SharedPointer<IUdpSocket>(udp_.open(port, families));
}

SharedPointer<ITcpSocket> NetworkStack::tcp_open() {
  return SharedPointer<ITcpSocket>(tcp_.create());
}

// ------------------------------------------------------------------ receiving

void NetworkStack::poll() {
  bool saturated = false;
  for (uint32_t q = 0; q < queue_count_; ++q) saturated = poll_receive(q) || saturated;
  poll_control();
  if (saturated) __atomic_store_n(&saturated_, true, __ATOMIC_RELAXED);
}

bool NetworkStack::poll_receive(uint32_t queue) {
  if (queue >= queue_count_) return false;
  RxQueue& rx = *rx_[queue];
  kernel::ScopedMutex guard(rx.lock);
  uint8_t frame[hardware::kEthernetMaxFrame + 64];
  hardware::ReceivedFrame received;
  uint32_t taken = 0;
  for (; taken < kFramesPerPoll && nic_.receive_frame_from(queue, ByteView(frame), &received); ++taken) {
    if (taken == 0) {   // (counted while it handles frames: how many queues do that at once)
      const uint32_t now_receiving = __atomic_add_fetch(&receiving_now_, 1u, __ATOMIC_ACQ_REL);
      for (uint32_t peak = __atomic_load_n(&concurrent_peak_, __ATOMIC_RELAXED); now_receiving > peak;)
        if (__atomic_compare_exchange_n(&concurrent_peak_, &peak, now_receiving, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
    }
    if (received.length > sizeof(frame)) continue;
    const ConstByteView f = ConstByteView(frame).first(received.length);
    taps_.received(f);      // (frame taps see everything the interface hands up, before any of it is put together or dropped)
    // Receive offload: a TCP segment for this machine may join the run being put together; anything else hands the run on first (order is kept).
    const bool ours = received.length >= hardware::kEthernetHeaderSize && hardware::MacAddress{{f[0], f[1], f[2], f[3], f[4], f[5]}} == nic_.mac_address();
    if (ours && rx.coalescer.offer(f, received)) continue;
    flush_coalesced(rx);
    if (ours && rx.coalescer.offer(f, received)) continue;
    handle_frame(f, received);
  }
  // A poll that stopped at its limit is followed by another at once: the run may go on in it. Otherwise it is handed on now, so coalescing
  // never holds a segment back for longer than the frames already waiting take.
  const bool saturated = taken >= kFramesPerPoll;
  if (!saturated) flush_coalesced(rx);
  if (taken) {
    __atomic_sub_fetch(&receiving_now_, 1u, __ATOMIC_ACQ_REL);
    note_progress();
  }
  return saturated;
}

void NetworkStack::poll_control() {
  kernel::ScopedRecursiveMutex guard(mutex_);
  bool restart_dhcp = false;
  if (follow_link_) {
    const bool up = nic_.link_up();
    if (up != link_was_up_) {
      link_was_up_ = up;
      if (up) {
        dhcp_->start();
      } else {
        dhcp_->stop();
        kernel::ScopedRecursiveMutex ip(ip_lock_);
        link_local_state_ = LinkLocalState::Off;
        config_ = IpConfiguration{};
        stop_ipv6();  // (autoconfiguration starts over when the link is back)
        egress_.clear();
      }
    }
  }
  uint32_t looped = deliver_looped();
  dhcp_->poll();
  {
    kernel::ScopedRecursiveMutex ip(ip_lock_);
    service_ipv6();
    restart_dhcp = service_link_local();
    service_pending();
  }
  if (restart_dhcp) dhcp_->start();
  resolver_->poll();
  tcp_.poll();
  looped += deliver_looped();  // (what the timers and the received frames sent to this stack itself)
  udp_.reap();
  raw_.reap();
  taps_.reap();
  uint32_t drained = 0;
  bool looped_left;
  {
    kernel::ScopedRecursiveMutex ip(ip_lock_);
    if (!egress_.empty()) drained = egress_.drain(nic_, now_ms());
    looped_left = !looped_.empty();
  }
  // (the loopback's bound per poll was reached: go on at once)
  if (__atomic_load_n(&saturated_, __ATOMIC_RELAXED) != looped_left) __atomic_store_n(&saturated_, looped_left, __ATOMIC_RELAXED);   // (test, then set: every queue's worker passes here)
  if (looped || drained) note_progress();
}

uint64_t NetworkStack::coalesced_segments() const {
  uint64_t n = 0;
  for (uint32_t q = 0; q < queue_count_; ++q) n += rx_[q]->coalescer.merged();
  return n;
}

void NetworkStack::note_progress() {
  __atomic_add_fetch(&progress_, 1, __ATOMIC_ACQ_REL);
  {
    kernel::ScopedMutex guard(progress_mutex_);   // (so that a waiter between its check and its wait is not missed)
    progress_cv_.notify_all();
  }
  if (hooks_.progress) hooks_.progress(hooks_.context);
}

bool NetworkStack::wait_for_progress(uint64_t seen, uint64_t timeout_us) {
  if (timeout_us == 0) return true;   // (0 is "forever" to the condition variable: never that here)
  kernel::ScopedMutex guard(progress_mutex_);
  if (progress() == seen) progress_cv_.wait(progress_mutex_, timeout_us);
  return true;
}

// Packets to 127.0.0.0/8 or to our own address go no further than this queue. Delivering one may send
// others (an ACK, an answer), which are delivered in the same call, up to a bound.
uint32_t NetworkStack::deliver_looped() {
  uint32_t i = 0;
  for (; i < kLoopedPerPoll; ++i) {
    LoopedPacket p;
    {
      kernel::ScopedRecursiveMutex ip(ip_lock_);   // (taken off the queue under the IP lock, handled with it let go: it goes to sockets)
      if (!looped_.dequeue(&p)) break;
    }
    const ConstByteView packet = ConstByteView(p.ip_packet).first(p.length);
    taps_.looped(packet);
    if (p.length && (p.ip_packet[0] >> 4) == 6) handle_ipv6(packet, true);
    else handle_ipv4(packet, true);
  }
  return i;
}

// (also called before anything that must see the frames received so far in order: a send, a timer, another poll that is not straight after)
void NetworkStack::flush_coalesced(RxQueue& rx) {
  if (!rx.coalescer.holding()) return;
  hardware::ReceivedFrame checked;  // (every piece was checked before it joined)
  checked.ipv4_header_checksum_good = true;
  checked.transport_checksum_good = true;
  const ConstByteView run = rx.coalescer.held();
  if ((run[0] >> 4) == 6) handle_ipv6(run, false, checked);
  else handle_ipv4(run, false, checked);
  rx.coalescer.clear();
}

void NetworkStack::handle_frame(ConstByteView frame, const hardware::ReceivedFrame& checks) {
  ByteReader in(frame);
  const hardware::MacAddress destination = hardware::MacAddress::read(in);
  in.skip(6);  // the sender's address is not needed here
  const uint16_t type = in.be16();
  if (!in.ok()) return;  // shorter than an Ethernet header
  const bool multicast_mac = (destination.bytes[0] & 1) && !destination.is_broadcast();
  const bool ipv6_multicast = destination.bytes[0] == 0x33 && destination.bytes[1] == 0x33;
  if (multicast_mac) {
    kernel::ScopedRecursiveMutex ip(ip_lock_);
    if (!(group_count_ > 0 || (ipv6_multicast && ipv6_started_))) return;  // not a group we are in
  } else if (!destination.is_broadcast() && !(destination == nic_.mac_address())) {
    return;  // not for us
  }

  if (type == kEtherTypeArp) handle_arp(in.rest());
  else if (type == kEtherTypeIpv4) handle_ipv4(in.rest(), false, checks);
  else if (type == kEtherTypeIpv6) handle_ipv6(in.rest(), false, checks);
}

void NetworkStack::learn(Ipv4Address address, const hardware::MacAddress& mac) {
  if (address.is_unspecified()) return;
  arp_.put(address.value(), ArpEntry{mac, now_ms() + kArpLifetimeMs});
}

void NetworkStack::handle_arp(ConstByteView arp) {
  kernel::ScopedRecursiveMutex ip(ip_lock_);
  // Ethernet / IPv4 ARP only: hardware type 1, protocol 0x0800, sizes 6 and 4.
  ByteReader in(arp);
  if (in.be16() != 1 || in.be16() != kEtherTypeIpv4 || in.u8() != 6 || in.u8() != 4) return;
  const uint16_t operation = in.be16();
  const hardware::MacAddress sender_mac = hardware::MacAddress::read(in);
  const Ipv4Address sender_ip = Ipv4Address::read(in);
  in.skip(6);  // the target's hardware address
  const Ipv4Address target_ip = Ipv4Address::read(in);
  if (!in.ok()) return;  // truncated

  check_link_local_claim(operation, sender_mac, sender_ip, target_ip);
  if (using_link_local() && target_ip == link_local_address_ && (sender_ip.is_unspecified() || sender_ip == link_local_address_) && !(sender_mac == nic_.mac_address()))
    return;  // a probe or a claim on our address: check_link_local_claim has defended it, and answering would only confirm the clash
  const bool for_us = is_my_ipv4(target_ip);   // (the primary address or a secondary one)
  // Learn the sender if we were addressed or already know it (RFC 826): this
  // refreshes entries without letting every broadcast fill the cache.
  if (for_us || arp_.contains(sender_ip.value())) learn(sender_ip, sender_mac);
  if (operation == kArpRequest && for_us) send_arp_from(kArpReply, target_ip, sender_mac, sender_ip);   // (from the address asked about)
  if (for_us || operation == kArpReply) flush_pending(sender_ip);
}

bool NetworkStack::accepts_destination(Ipv4Address destination) const {
  if (!has_ipv4()) return true;  // before DHCP finishes we take what the server sends us
  return is_my_ipv4(destination) || destination.is_limited_broadcast() || is_subnet_broadcast4(destination) || is_member(destination);
}

// (a /31 or /32 has no broadcast address, RFC 3021: the other end of a /31 is a host)
bool NetworkStack::is_subnet_broadcast4(Ipv4Address address) const {
  const auto broadcast_of = [&](Ipv4Address own, Ipv4Address mask) { return (mask.value() & 2u) == 0 && address == Ipv4Address::subnet_broadcast(own, mask); };
  bool hit = config_.configured() && broadcast_of(config_.address, config_.netmask);
  for (uint32_t i = 0; i < secondary4_count_; ++i) hit |= broadcast_of(secondary4_[i], secondary4_mask_[i]);
  return hit;
}

bool NetworkStack::on_link4(Ipv4Address destination) const {
  bool hit = config_.configured() && destination.in_subnet(config_.address, config_.netmask);
  for (uint32_t i = 0; i < secondary4_count_; ++i) hit |= destination.in_subnet(secondary4_[i], secondary4_mask_[i]);
  return hit;
}

bool NetworkStack::next_hop4(Ipv4Address destination, Ipv4Address* next_hop) const {
  if (on_link4(destination)) {
    *next_hop = destination;
    return true;
  }
  if (config_.gateway.is_unspecified()) return false;
  *next_hop = config_.gateway;
  return true;
}

Ipv4Address NetworkStack::source_for(Ipv4Address destination) const {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (destination.is_loopback() || is_my_ipv4(destination)) return destination;
  const Ipv4Address primary = config_.configured() ? config_.address : secondary4_count_ ? secondary4_[0] : kAnyAddress;
  if (destination.is_limited_broadcast() || destination.is_multicast()) return primary;
  // The address on the next hop's subnet (Linux: the primary address of the subnet the route's gateway or destination is in).
  Ipv4Address hop = destination;
  if (!on_link4(destination) && !config_.gateway.is_unspecified()) hop = config_.gateway;
  if (config_.configured() && hop.in_subnet(config_.address, config_.netmask)) return config_.address;
  for (uint32_t i = 0; i < secondary4_count_; ++i)
    if (hop.in_subnet(secondary4_[i], secondary4_mask_[i])) return secondary4_[i];
  return primary;
}

bool NetworkStack::is_local_address(const IpAddress& address) const {
  if (address.is_loopback()) return true;
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  return address.v6 ? ipv6_started_ && is_my_ipv6(address.ipv6) : is_my_ipv4(address.ipv4);
}

bool NetworkStack::has_address(const IpAddress& address) const { return !address.is_loopback() && is_local_address(address); }

// ------------------------------------------------------------------ secondary addresses

bool NetworkStack::add_address(const InterfaceAddress& entry) {
  const IpAddress& a = entry.address;
  if (a.is_unspecified() || a.is_multicast() || a.is_loopback() || entry.prefix_length > (a.v6 ? 128 : 32)) [[unlikely]] return false;
  if (!a.v6 && a.ipv4.is_limited_broadcast()) [[unlikely]] return false;
  if (a.v6 && a.ipv6.is_link_local()) [[unlikely]] return false;   // (the interface's link-local address is its own, from the MAC address)
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (a.v6) {
    for (uint32_t i = 0; i < secondary6_count_; ++i) {
      if (secondary6_[i] != a.ipv6) continue;
      secondary6_length_[i] = entry.prefix_length;   // (there already: as `ip addr change`, the prefix follows)
      return true;
    }
    if (config6_.global_ready && a.ipv6 == config6_.global) return true;   // (the primary one)
    if (secondary6_count_ >= kMaxSecondaryAddresses) [[unlikely]] return false;
    secondary6_[secondary6_count_] = a.ipv6;
    secondary6_length_[secondary6_count_] = entry.prefix_length;
    ++secondary6_count_;
    if (!ipv6_started_ && manual_ipv6_) start_manual_ipv6();
    if (ipv6_started_) send_mld_report();   // (its solicited-node group: neighbors ask there)
    return true;
  }
  const Ipv4Address mask = Ipv4Address::from_value(entry.prefix_length == 0 ? 0 : 0xFFFFFFFFu << (32 - entry.prefix_length));
  for (uint32_t i = 0; i < secondary4_count_; ++i) {
    if (!(secondary4_[i] == a.ipv4)) continue;
    secondary4_mask_[i] = mask;
    return true;
  }
  if (config_.configured() && a.ipv4 == config_.address) return true;
  if (secondary4_count_ >= kMaxSecondaryAddresses) [[unlikely]] return false;
  secondary4_[secondary4_count_] = a.ipv4;
  secondary4_mask_[secondary4_count_] = mask;
  ++secondary4_count_;
  send_arp_from(kArpRequest, a.ipv4, hardware::MacAddress{}, a.ipv4);   // a gratuitous ARP: neighbors that knew the address elsewhere learn it is here
  return true;
}

bool NetworkStack::remove_address(const IpAddress& address) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (address.v6) {
    for (uint32_t i = 0; i < secondary6_count_; ++i) {
      if (secondary6_[i] != address.ipv6) continue;
      for (uint32_t j = i + 1; j < secondary6_count_; ++j) {   // (the order is kept: source selection breaks ties by it)
        secondary6_[j - 1] = secondary6_[j];
        secondary6_length_[j - 1] = secondary6_length_[j];
      }
      --secondary6_count_;
      return true;
    }
    return false;
  }
  for (uint32_t i = 0; i < secondary4_count_; ++i) {
    if (!(secondary4_[i] == address.ipv4)) continue;
    for (uint32_t j = i + 1; j < secondary4_count_; ++j) {
      secondary4_[j - 1] = secondary4_[j];
      secondary4_mask_[j - 1] = secondary4_mask_[j];
    }
    --secondary4_count_;
    return true;
  }
  return false;
}

void NetworkStack::clear_secondary_addresses() {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  secondary4_count_ = 0;
  secondary6_count_ = 0;
}

uint32_t NetworkStack::addresses(ArrayView<InterfaceAddress> out) const {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  uint32_t n = 0;
  const auto put = [&](const IpAddress& address, uint8_t length) {
    if (n < out.size()) out[n] = InterfaceAddress{address, length};
    ++n;
  };
  const auto length_of = [](Ipv4Address mask) { return static_cast<uint8_t>(__builtin_popcount(mask.value())); };
  if (config_.configured()) put(IpAddress(config_.address), length_of(config_.netmask));
  for (uint32_t i = 0; i < secondary4_count_; ++i) put(IpAddress(secondary4_[i]), length_of(secondary4_mask_[i]));
  if (ipv6_started_ && config6_.global_ready) put(IpAddress(config6_.global), config6_.prefix_length);
  for (uint32_t i = 0; i < secondary6_count_; ++i) put(IpAddress(secondary6_[i]), secondary6_length_[i]);
  return n;
}

SharedPointer<IUdpSocket> NetworkStack::udp_open_at(const IpAddress& local, uint16_t port, IpFamilies families) {
  if (local.is_unspecified()) return udp_open_families(port, families);
  if (!is_local_address(local)) [[unlikely]] return SharedPointer<IUdpSocket>();
  return SharedPointer<IUdpSocket>(udp_.open_at(local, port, families));
}

bool NetworkStack::is_member(Ipv4Address group) const {
  if (!group.is_multicast()) return false;
  if (group_count_ > 0 && group == Ipv4Address::make(224, 0, 0, 1)) return true;  // every member listens to "all hosts" (IGMP queries)
  for (uint32_t i = 0; i < group_count_; ++i)
    if (groups_[i] == group) return true;
  return false;
}

// ------------------------------------------------------------------ multicast

bool NetworkStack::join_multicast(Ipv4Address group) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (!group.is_multicast()) return false;
  if (is_member(group)) return true;
  if (group_count_ >= kMaxGroups) [[unlikely]] return false;
  groups_[group_count_++] = group;
  nic_.accept_all_multicast(true);
  send_igmp_report(group);
  return true;
}

void NetworkStack::leave_multicast(Ipv4Address group) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  for (uint32_t i = 0; i < group_count_; ++i) {
    if (!(groups_[i] == group)) continue;
    groups_[i] = groups_[--group_count_];
    if (group_count_ == 0 && all_multicast_users_ == 0) nic_.accept_all_multicast(false);
    return;
  }
}

// IGMPv2 (RFC 2236): a membership report is the 8 bytes {0x16, 0, checksum, group}, sent to the group itself.
void NetworkStack::send_igmp_report(Ipv4Address group) {
  if (!config_.configured()) return;
  uint8_t msg[8] = {0x16, 0, 0, 0};
  for (int i = 0; i < 4; ++i) msg[4 + i] = group.octets[i];
  const uint16_t sum = checksum_finish(checksum_add(0, ConstByteView(msg, 8)));
  msg[2] = static_cast<uint8_t>(sum >> 8);
  msg[3] = static_cast<uint8_t>(sum);
  send_ip(group, kProtocolIgmp, ConstByteView(msg, 8));
}

void NetworkStack::handle_igmp(ConstByteView igmp) {
  kernel::ScopedRecursiveMutex ip(ip_lock_);
  if (igmp.size() < 8 || checksum_finish(checksum_add(0, igmp.first(8))) != 0) return;
  if (igmp[0] != 0x11) return;  // only queries matter: a general query (group 0) or one for a group we are in
  const Ipv4Address asked = Ipv4Address::make(igmp[4], igmp[5], igmp[6], igmp[7]);
  for (uint32_t i = 0; i < group_count_; ++i)
    if (asked.is_unspecified() || asked == groups_[i]) send_igmp_report(groups_[i]);
}

void NetworkStack::handle_ipv4(ConstByteView packet, bool looped, const hardware::ReceivedFrame& checks) {
  ByteReader in(packet);
  const uint8_t version_and_length = in.u8();
  const uint8_t ecn = in.u8() & 3;  // type of service: the ECN field
  const uint16_t total = in.be16();
  in.skip(2);  // identification
  const uint16_t flags_and_offset = in.be16();
  in.skip(1);  // time to live
  const uint8_t protocol = in.u8();
  in.skip(2);  // header checksum (verified below over the whole header)
  const Ipv4Address source = Ipv4Address::read(in);
  const Ipv4Address destination = Ipv4Address::read(in);
  if (!in.ok() || (version_and_length >> 4) != 4) return;

  const uint32_t header = (version_and_length & 0x0F) * 4u;
  if (header < kIpv4HeaderSize || header > total || total > packet.size()) return;  // Ethernet padding makes the frame longer than total
  if (!checks.ipv4_header_checksum_good && checksum_finish(checksum_add(0, packet.first(header))) != 0) return;
  if (flags_and_offset & 0x3FFF) return;  // a fragment (more-fragments flag or an offset): unsupported
  bool accepted, to_me;
  {
    kernel::ScopedRecursiveMutex ip(ip_lock_);   // (the addresses looked at; let go before the packet goes to a socket)
    accepted = accepts_destination(destination);
    to_me = is_my_ipv4(destination);
  }
  if (!looped && (!accepted || destination.is_loopback())) return;  // (127/8 never arrives from a wire)

  ConstByteView payload = packet.subview(header, total - header);
  raw_.deliver(false, protocol, IpAddress(source), IpAddress(destination), packet.first(total), header);      // (raw sockets see every packet that is for this machine)
  if (protocol == kProtocolUdp) {
    udp_.handle(source, destination, payload, checks.transport_checksum_good);
  } else if (protocol == kProtocolTcp) {
    if (looped || to_me) tcp_.handle(source, destination, payload, checks.transport_checksum_good, ecn);
  } else if (protocol == kProtocolIcmp) {
    if (looped || to_me) handle_icmp(source, destination, payload);
  } else if (protocol == kProtocolIgmp) {
    handle_igmp(payload);
  }
}

void NetworkStack::handle_icmp(Ipv4Address source, Ipv4Address destination, ConstByteView icmp) {
  kernel::ScopedRecursiveMutex ip(ip_lock_);
  if (icmp.size() < 8 || checksum_finish(checksum_add(0, icmp)) != 0) return;
  ByteReader in(icmp);
  const uint8_t type = in.u8();
  const uint8_t code = in.u8();
  in.skip(2);  // checksum, verified above
  const uint16_t identifier = in.be16();
  const uint16_t sequence = in.be16();
  if (type == kIcmpEchoRequest && code == 0 && icmp.size() <= kMaxIpPayload) {
    uint8_t reply[kMaxIpPayload];
    ByteWriter out{ByteView(reply)};
    out.u8(kIcmpEchoReply);
    out.u8(0);
    out.be16(0);  // checksum, filled in below
    out.bytes(icmp.dropped(4));  // identifier, sequence and the echoed data
    if (!out.ok()) return;
    out.patch_be16(2, checksum_finish(checksum_add(0, out.written())));
    // (from the address the request was sent to: a secondary one answers as itself)
    if (destination.is_loopback() || is_my_ipv4(destination)) send_ip_from(destination, source, kProtocolIcmp, out.written(), false);
    else send_ip(source, kProtocolIcmp, out.written());
  } else if (type == kIcmpEchoReply && ping_active_ && source == ping_target_ && identifier == ping_id_ &&
             sequence == ping_sequence_) {
    ping_answered_ = true;
    ping_rtt_ms_ = now_ms() - ping_sent_ms_;
  }
}

// ------------------------------------------------------------------ sending

bool NetworkStack::send_frame(const hardware::MacAddress& destination, uint16_t ether_type, ConstByteView payload, hardware::TransmitChecksum checksum) {
  if (payload.size() > kMtu) [[unlikely]] return false;
  uint8_t frame[hardware::kEthernetMaxFrame];
  ByteWriter out{ByteView(frame)};
  destination.write(out);
  nic_.mac_address().write(out);
  out.be16(ether_type);
  out.bytes(payload);
  if (!out.ok()) [[unlikely]] return false;
  if (!checksum.requested()) return transmit(EgressQueue::Kind::Plain, out.written());
  checksum.start = static_cast<uint16_t>(checksum.start + hardware::kEthernetHeaderSize);
  checksum.field = static_cast<uint16_t>(checksum.field + hardware::kEthernetHeaderSize);
  if (nic_.offloads().transmit_checksums) return transmit(EgressQueue::Kind::Checksum, out.written(), checksum);
  const ByteView written = ByteView(frame).first(out.position());
  return hardware::finish_transmit_checksum(written, checksum) && transmit(EgressQueue::Kind::Plain, written);
}

bool NetworkStack::transmit(EgressQueue::Kind kind, ConstByteView frame, hardware::TransmitChecksum checksum, uint16_t mss) {
  if (taps_.any()) taps_.sent(frame, nullptr);      // (as it is handed to the interface: a checksum the interface is to write is not in it yet)
  return transmit_now(kind, frame, checksum, mss);
}

bool NetworkStack::transmit_now(EgressQueue::Kind kind, ConstByteView frame, hardware::TransmitChecksum checksum, uint16_t mss) {
  const uint64_t now = now_ms();
  if (!egress_.empty()) egress_.drain(nic_, now);
  if (egress_.empty()) {   // (with frames waiting, this one waits its turn too: a flow's frames stay in order)
    bool sent = false;
    switch (kind) {
      case EgressQueue::Kind::Plain: sent = nic_.transmit(frame); break;
      case EgressQueue::Kind::Checksum: sent = nic_.transmit_frame(frame, checksum); break;
      case EgressQueue::Kind::Segmented: sent = nic_.transmit_segmented(frame, checksum, mss); break;
    }
    if (sent) return true;
  }
  const bool queued = egress_.enqueue(EgressQueue::flow_of_frame(frame), kind, frame, checksum, mss, now);
  if (queued) wake_service();
  return queued;
}

bool NetworkStack::backlogged() const {
  {
    kernel::ScopedRecursiveMutex guard(ip_lock_);
    if (!egress_.empty() || !looped_.empty()) return true;
  }
  return tcp_.pacing();
}

EgressQueue::Stats NetworkStack::egress_stats() const {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  return egress_.stats();
}

uint32_t NetworkStack::queued_for(const IpAddress& remote, uint16_t local_port, uint16_t remote_port) const {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  return egress_.queued_in_flow(EgressQueue::flow_of(remote, kProtocolTcp, local_port, remote_port));
}

// The MAC address a packet to `destination` goes to, when it is known now (an ARP entry that has not expired): for unicast to the wire only.
bool NetworkStack::next_hop_for(Ipv4Address destination, hardware::MacAddress* mac) const {
  if (!has_ipv4() || destination.is_loopback() || is_my_ipv4(destination) || destination.is_multicast() ||
      destination.is_limited_broadcast() || is_subnet_broadcast4(destination))
    return false;
  Ipv4Address next_hop;
  if (!next_hop4(destination, &next_hop)) return false;
  const ArpEntry* entry = const_cast<Dictionary<uint32_t, ArpEntry>&>(arp_).find(next_hop.value());
  if (!entry || entry->expires_ms <= now_ms()) return false;
  *mac = entry->mac;
  return true;
}

// How large a frame the interface takes for segmentation (0: none), capped at what one IP packet can say.
static uint32_t segmentation_bytes(const hardware::INetworkInterface& nic) {
  const uint32_t bytes = nic.offloads().max_segmentation_bytes;
  if (bytes <= hardware::kEthernetMaxFrame) return 0;
  return bytes < 65535 + hardware::kEthernetHeaderSize ? bytes : 65535 + hardware::kEthernetHeaderSize;
}

uint32_t NetworkStack::max_segmented_payload(const IpAddress& destination) const {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  hardware::MacAddress mac;
  const uint32_t bytes = segmentation_bytes(nic_);
  if (bytes == 0) return 0;
  if (destination.v6) return link_address6_for(destination.ipv6, &mac) ? bytes - hardware::kEthernetHeaderSize - kIpv6HeaderSize : 0;
  if (!next_hop_for(destination.ipv4, &mac)) return 0;
  return bytes - hardware::kEthernetHeaderSize - kIpv4HeaderSize;
}

// The frame of a large TCP segment, built like any other (IP header, the pseudo-header seed in the checksum field) and given to the interface
// to cut up: TCP to a next hop whose address is known.
bool NetworkStack::send_tcp_segmented(const IpAddress& destination, ConstByteView segment, uint16_t mss, uint8_t ecn, const IpAddress& chosen) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  hardware::MacAddress mac;
  const uint32_t bytes = segmentation_bytes(nic_);
  const uint32_t ip_header = destination.v6 ? kIpv6HeaderSize : kIpv4HeaderSize;
  if (bytes == 0 || mss == 0 || segment.size() < 20) return false;
  if (destination.v6 ? !link_address6_for(destination.ipv6, &mac) : !next_hop_for(destination.ipv4, &mac)) return false;
  if (segment.size() > bytes - hardware::kEthernetHeaderSize - ip_header) [[unlikely]] return false;
  if (segment_frame_.size() != bytes) {  // (made when the first large segment goes out)
    release_view(allocator_, segment_frame_);
    segment_frame_ = allocate_view<uint8_t>(allocator_, bytes);
    if (segment_frame_.empty()) return false;
  }
  const IpAddress source = chosen.is_unspecified() ? source_for_ip(destination) : chosen;
  if (source.is_unspecified() || source.v6 != destination.v6) return false;
  if (!chosen.is_unspecified() && !is_local_address(source)) [[unlikely]] return false;   // (the connection's address was taken away)
  ByteWriter out{segment_frame_};
  mac.write(out);
  nic_.mac_address().write(out);
  if (destination.v6) {
    out.be16(kEtherTypeIpv6);
    out.be32(0x60000000u | (uint32_t{ecn & 3u} << 20));   // (the ECN field: the low bits of the traffic class)
    out.be16(static_cast<uint16_t>(segment.size()));
    out.u8(kProtocolTcp);
    out.u8(64);
    source.ipv6.write(out);
    destination.ipv6.write(out);
  } else {
    out.be16(kEtherTypeIpv4);
    out.u8(0x45);
    out.u8(ecn & 3);
    out.be16(static_cast<uint16_t>(kIpv4HeaderSize + segment.size()));
    out.be16(ip_id_);
    ip_id_ = static_cast<uint16_t>(ip_id_ + (segment.size() - 20 + mss - 1) / mss);  // (each frame takes the next identification)
    out.be16(0x4000);
    out.u8(64);
    out.u8(kProtocolTcp);
    out.be16(0);
    source.ipv4.write(out);
    destination.ipv4.write(out);
    out.patch_be16(hardware::kEthernetHeaderSize + 10, checksum_finish(checksum_add(0, out.written().dropped(hardware::kEthernetHeaderSize))));
  }
  out.bytes(segment);
  if (!out.ok()) [[unlikely]] return false;
  const ByteView frame = segment_frame_.first(out.position());
  const uint32_t tcp = hardware::kEthernetHeaderSize + ip_header;
  const uint16_t seed = static_cast<uint16_t>(~checksum_finish(pseudo_header_sum(source, destination, kProtocolTcp, static_cast<uint32_t>(segment.size()))));
  frame[tcp + 16] = static_cast<uint8_t>(seed >> 8);
  frame[tcp + 17] = static_cast<uint8_t>(seed);
  return transmit(EgressQueue::Kind::Segmented, frame, hardware::TransmitChecksum{static_cast<uint16_t>(tcp), static_cast<uint16_t>(tcp + 16)}, mss);
}

IpAddress NetworkStack::source_for_ip(const IpAddress& destination) const {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (destination.v6) return IpAddress(source_for6(destination.ipv6));
  return IpAddress(source_for(destination.ipv4));
}

bool NetworkStack::send_ip_to(const IpAddress& destination, uint8_t protocol, ConstByteView payload, uint8_t ecn) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  outgoing_ecn_ = ecn & 3;
  bool sent;
  if (!destination.v6) {
    sent = send_ip(destination.ipv4, protocol, payload);
  } else {
    const Ipv6Address source = source_for6(destination.ipv6);
    sent = !source.is_unspecified() && send_ip6(source, destination.ipv6, protocol, payload, 64);
  }
  outgoing_ecn_ = kEcnNotEct;
  return sent;
}

bool NetworkStack::send_ip_from_to(const IpAddress& source, const IpAddress& destination, uint8_t protocol, ConstByteView payload, uint8_t ecn) {
  if (source.is_unspecified()) return send_ip_to(destination, protocol, payload, ecn);
  if (source.v6 != destination.v6) [[unlikely]] return false;
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (!is_local_address(source)) [[unlikely]] return false;   // (not ours, or no longer: a packet from it would be a spoofed one)
  outgoing_ecn_ = ecn & 3;
  const bool sent = destination.v6 ? send_ip6(source.ipv6, destination.ipv6, protocol, payload, 64)
                                   : send_ip_from(source.ipv4, destination.ipv4, protocol, payload, false);
  outgoing_ecn_ = kEcnNotEct;
  return sent;
}

bool NetworkStack::send_raw(const IpAddress& from, const IpAddress& destination, uint8_t protocol, ConstByteView payload, uint8_t hop_limit) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (!from.is_unspecified() && from.v6 != destination.v6) [[unlikely]] return false;
  if (!destination.v6) {
    outgoing_ttl_ = hop_limit;
    const bool sent = from.is_unspecified() ? send_ip(destination.ipv4, protocol, payload) : send_ip_from(from.ipv4, destination.ipv4, protocol, payload, false);
    outgoing_ttl_ = 0;
    return sent;
  }
  const Ipv6Address source = from.is_unspecified() ? source_for6(destination.ipv6) : from.ipv6;
  if (source.is_unspecified()) return false;
  const uint8_t hops = hop_limit != 0 ? hop_limit : 64;
  if (protocol == kProtocolIcmpv6) return send_icmpv6(source, destination.ipv6, payload, hops);
  return send_ip6(source, destination.ipv6, protocol, payload, hops);
}

void NetworkStack::send_arp(uint16_t operation, const hardware::MacAddress& target_mac, Ipv4Address target_ip) {
  // (a request asks from the address on the target's subnet: a secondary one for a neighbor on its subnet)
  send_arp_from(operation, operation == kArpRequest ? source_for(target_ip) : config_.address, target_mac, target_ip);
}

void NetworkStack::send_arp_from(uint16_t operation, Ipv4Address sender_ip, const hardware::MacAddress& target_mac, Ipv4Address target_ip) {
  uint8_t arp[kArpPacketSize];
  ByteWriter out{ByteView(arp)};
  out.be16(1);  // Ethernet
  out.be16(kEtherTypeIpv4);
  out.u8(6);
  out.u8(4);
  out.be16(operation);
  nic_.mac_address().write(out);
  sender_ip.write(out);
  if (operation == kArpRequest) out.zeros(6);  // asking: the target's address is what we want to learn
  else target_mac.write(out);
  target_ip.write(out);
  if (!out.ok()) return;
  const hardware::MacAddress to = operation == kArpRequest ? hardware::MacAddress{{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}}
                                                           : target_mac;
  send_frame(to, kEtherTypeArp, out.written());
}

bool NetworkStack::send_ip(Ipv4Address destination, uint8_t protocol, ConstByteView payload) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (!has_ipv4() && !destination.is_loopback()) return false;  // (the loopback works before an address is configured)
  return send_ip_from(source_for(destination), destination, protocol, payload, false);
}

bool NetworkStack::send_ip_from(Ipv4Address source, Ipv4Address destination, uint8_t protocol, ConstByteView payload,
                                bool link_broadcast) {
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  if (payload.size() > kMaxIpPayload) [[unlikely]] return false;

  uint8_t packet_storage[kMtu];
  ByteWriter out{ByteView(packet_storage)};
  out.u8(0x45);  // IPv4, 5 words of header
  out.u8(outgoing_ecn_);   // type of service: only the ECN field is used
  out.be16(static_cast<uint16_t>(kIpv4HeaderSize + payload.size()));
  out.be16(ip_id_++);
  out.be16(0x4000);  // don't fragment
  out.u8(outgoing_ttl_ != 0 ? outgoing_ttl_ : destination.is_multicast() ? (protocol == kProtocolIgmp ? 1 : 255) : 64);  // TTL (mDNS wants 255 for multicast UDP)
  out.u8(protocol);
  out.be16(0);  // header checksum, filled in below
  source.write(out);
  destination.write(out);
  out.patch_be16(10, checksum_finish(checksum_add(0, out.written())));  // so far: just the 20 header bytes
  out.bytes(payload);
  if (!out.ok()) [[unlikely]] return false;
  const ByteView writable = ByteView(packet_storage).first(out.position());
  const ConstByteView packet = writable;

  // TCP and UDP come without their checksum: the pseudo-header sum goes into the field, and the rest of the sum is added by the interface
  // (on the way to the wire, when it offloads checksums) or right here (for everything else).
  hardware::TransmitChecksum checksum;
  if (protocol == kProtocolTcp || protocol == kProtocolUdp) {
    const uint16_t field = static_cast<uint16_t>(kIpv4HeaderSize + (protocol == kProtocolTcp ? 16 : 6));
    if (packet.size() < field + 2u) [[unlikely]] return false;
    const uint32_t seed = pseudo_header_sum(source, destination, protocol, static_cast<uint16_t>(payload.size()));
    const uint16_t folded = static_cast<uint16_t>(~checksum_finish(seed));  // (finish complements: undo that, keep the fold)
    writable[field] = static_cast<uint8_t>(folded >> 8);
    writable[field + 1] = static_cast<uint8_t>(folded);
    checksum = hardware::TransmitChecksum{static_cast<uint16_t>(kIpv4HeaderSize), field};
  }
  const auto finish_here = [&] {
    if (!hardware::finish_transmit_checksum(writable, checksum)) return false;
    checksum = hardware::TransmitChecksum{};
    return true;
  };

  if (destination.is_loopback() || is_my_ipv4(destination)) {  // to this machine: not to the wire
    if (looped_.count() >= kMaxLooped || !finish_here()) return false;
    LoopedPacket p;
    p.length = static_cast<uint16_t>(packet.size());
    if (!ByteView(p.ip_packet).copy_from(packet) || !looped_.enqueue(p)) return false;
    wake_service();   // (delivered by the next poll: right away, not at the service thread's next timer)
    return true;
  }

  const bool broadcast = link_broadcast || destination.is_limited_broadcast() || is_subnet_broadcast4(destination);
  if (broadcast) return send_frame(hardware::MacAddress{{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}}, kEtherTypeIpv4, packet, checksum);
  if (destination.is_multicast()) {  // the group's Ethernet address: 01:00:5e and the low 23 bits of the group
    return send_frame(hardware::MacAddress{{0x01, 0x00, 0x5E, static_cast<uint8_t>(destination.octets[1] & 0x7F), destination.octets[2], destination.octets[3]}}, kEtherTypeIpv4, packet, checksum);
  }

  // On one of our subnets we talk to the destination directly, otherwise to the gateway.
  Ipv4Address next_hop;
  if (!next_hop4(destination, &next_hop)) return false;

  ArpEntry* entry = arp_.find(next_hop.value());
  if (entry && entry->expires_ms > now_ms()) return send_frame(entry->mac, kEtherTypeIpv4, packet, checksum);

  // Unknown (or stale) next hop: park the packet (complete) and ask who has it.
  if (pending_.count() >= kMaxPending || !finish_here()) return false;
  PendingPacket p;
  p.next_hop = next_hop;
  p.requests = 1;
  p.next_request_ms = now_ms() + kArpRetryMs;
  p.length = static_cast<uint16_t>(packet.size());
  if (!ByteView(p.ip_packet).copy_from(packet)) [[unlikely]] return false;
  if (!pending_.enqueue(p)) return false;
  send_arp(kArpRequest, hardware::MacAddress{}, next_hop);
  return true;
}

void NetworkStack::flush_pending(Ipv4Address resolved) {
  ArpEntry* entry = arp_.find(resolved.value());
  if (!entry) return;
  const hardware::MacAddress mac = entry->mac;
  // Walk the queue once, sending what is now deliverable and re-queueing the rest.
  for (uint64_t n = pending_.count(); n > 0; --n) {
    PendingPacket p;
    if (!pending_.dequeue(&p)) break;
    if (p.next_hop == resolved) send_frame(mac, kEtherTypeIpv4, ConstByteView(p.ip_packet).first(p.length));
    else pending_.enqueue(p);
  }
}

void NetworkStack::service_pending() {
  if (pending_.empty()) return;
  const uint64_t now = now_ms();
  for (uint64_t n = pending_.count(); n > 0; --n) {
    PendingPacket p;
    if (!pending_.dequeue(&p)) break;
    ArpEntry* known = arp_.find(p.next_hop.value());
    if (known && known->expires_ms > now) {
      send_frame(known->mac, kEtherTypeIpv4, ConstByteView(p.ip_packet).first(p.length));
      continue;
    }
    if (now >= p.next_request_ms) {
      if (p.requests >= kArpMaxRequests) continue;  // nobody answered: drop the packet
      ++p.requests;
      p.next_request_ms = now + kArpRetryMs;
      send_arp(kArpRequest, hardware::MacAddress{}, p.next_hop);
    }
    pending_.enqueue(p);
  }
}

// ------------------------------------------------------------------ DNS

bool NetworkStack::resolve(StringView name, uint32_t timeout_ms, Ipv4Address* address) {
  SharedPointer<IDnsQuery> query = resolver_->query(name);
  if (!query) return false;
  const uint64_t deadline = now_ms() + timeout_ms;
  while (query->status() == DnsStatus::Pending && now_ms() < deadline) {
    poll();
    kernel::sleep_us(200);
  }
  if (query->status() != DnsStatus::Resolved) return false;
  if (address) *address = query->address();
  return true;
}

// ------------------------------------------------------------------ ping

bool NetworkStack::ping(Ipv4Address address, uint32_t timeout_ms, uint32_t* rtt_ms) {
  kernel::ScopedMutex one_at_a_time(ping_mutex_);
  if (!configuration().configured()) return false;
  uint8_t request_storage[8 + 32];
  ByteWriter request{ByteView(request_storage)};
  request.u8(kIcmpEchoRequest);
  request.u8(0);
  request.be16(0);  // checksum, filled in below
  request.be16(ping_id_);
  request.be16(++ping_sequence_);
  for (uint32_t i = 0; i < 32; ++i) request.u8(static_cast<uint8_t>('a' + i % 26));
  request.patch_be16(2, checksum_finish(checksum_add(0, request.written())));

  bool ok;
  uint64_t deadline;
  {
    kernel::ScopedRecursiveMutex guard(ip_lock_);
    ping_active_ = true;
    ping_answered_ = false;
    ping_target_ = address;
    ping_sent_ms_ = now_ms();
    deadline = ping_sent_ms_ + timeout_ms;
    ok = request.ok() && send_ip(address, kProtocolIcmp, request.written());
  }
  for (;;) {
    {
      kernel::ScopedRecursiveMutex guard(ip_lock_);
      if (!ok || ping_answered_ || now_ms() >= deadline) break;
    }
    poll();
    kernel::sleep_us(200);
  }
  kernel::ScopedRecursiveMutex guard(ip_lock_);
  ok = ok && ping_answered_;
  ping_active_ = false;
  if (ok && rtt_ms) *rtt_ms = static_cast<uint32_t>(ping_rtt_ms_);
  return ok;
}

}  // namespace network

namespace network {

// ------------------------------------------------------------------ link-local addresses (RFC 3927)

Ipv4Address NetworkStack::link_local_candidate(const hardware::MacAddress& mac, uint32_t attempt) {
  uint32_t hash = 2166136261u;  // FNV-1a over the MAC address and the attempt
  for (const uint8_t byte : mac.bytes) hash = (hash ^ byte) * 16777619u;
  for (uint32_t i = 0; i < 4; ++i) hash = (hash ^ ((attempt >> (8 * i)) & 0xFF)) * 16777619u;
  return Ipv4Address::make(169, 254, static_cast<uint8_t>(1 + (hash >> 8) % 254), static_cast<uint8_t>(hash >> 20));
}

bool NetworkStack::service_link_local() {
  if (!link_local_enabled_) return false;
  bool restart_dhcp = false;
  const uint64_t now = now_ms();
  if (link_local_state_ == LinkLocalState::Off) {
    if (config_.configured() || dhcp_->state() != DhcpState::Failed || (follow_link_ && !link_was_up_)) return false;
    link_local_address_ = link_local_candidate(nic_.mac_address(), link_local_attempt_);
    link_local_state_ = LinkLocalState::Probing;
    link_local_step_ = 0;
    link_local_next_ms_ = now;
    return false;
  }
  if (link_local_state_ == LinkLocalState::Bound && dhcp_->state() == DhcpState::Failed && now >= link_local_dhcp_retry_ms_) {
    link_local_dhcp_retry_ms_ = now + kLinkLocalDhcpRetryMs;  // a server may have appeared
    restart_dhcp = true;
  }
  if (now < link_local_next_ms_) return restart_dhcp;
  const uint32_t jitter = (nic_.mac_address().bytes[5] + link_local_step_ * 37u) % 1000;  // spreads two hosts that start together
  switch (link_local_state_) {
    case LinkLocalState::Probing:
      if (link_local_step_ < kLinkLocalProbes) {
        send_arp_from(kArpRequest, kAnyAddress, hardware::MacAddress{}, link_local_address_);  // "does anyone have this address?"
        ++link_local_step_;
        link_local_next_ms_ = now + (link_local_step_ == kLinkLocalProbes ? kLinkLocalQuietMs : kLinkLocalProbeMs + jitter);
      } else {
        config_ = IpConfiguration{link_local_address_, Ipv4Address::make(255, 255, 0, 0), kAnyAddress, kAnyAddress};
        link_local_state_ = LinkLocalState::Announcing;
        link_local_step_ = 0;
        link_local_next_ms_ = now;
      }
      break;
    case LinkLocalState::Announcing:
      if (link_local_step_ < kLinkLocalAnnouncements) {
        send_arp_from(kArpRequest, link_local_address_, hardware::MacAddress{}, link_local_address_);  // "this address is mine"
        ++link_local_step_;
        link_local_next_ms_ = now + kLinkLocalAnnounceMs;
      } else {
        link_local_state_ = LinkLocalState::Bound;
        link_local_dhcp_retry_ms_ = now + kLinkLocalDhcpRetryMs;
      }
      break;
    default:
      break;
  }
  return restart_dhcp;
}

// Picks another address after a conflict; after ten of them waits a minute between tries.
void NetworkStack::link_local_conflict() {
  if (link_local_state_ == LinkLocalState::Announcing || link_local_state_ == LinkLocalState::Bound) config_ = IpConfiguration{};
  ++link_local_attempt_;
  link_local_address_ = link_local_candidate(nic_.mac_address(), link_local_attempt_);
  link_local_state_ = LinkLocalState::Probing;
  link_local_step_ = 0;
  link_local_next_ms_ = now_ms() + (link_local_attempt_ % kLinkLocalMaxConflicts == 0 ? kLinkLocalRateLimitMs : 0);
}

// An ARP packet from another host that claims, or asks for, the address we are probing or hold.
void NetworkStack::check_link_local_claim(uint16_t operation, const hardware::MacAddress& sender_mac, Ipv4Address sender_ip, Ipv4Address target_ip) {
  if (link_local_state_ == LinkLocalState::Off || sender_mac == nic_.mac_address()) return;
  const bool claims = sender_ip == link_local_address_;                                                  // it uses the address
  const bool probes = sender_ip.is_unspecified() && target_ip == link_local_address_ && operation == kArpRequest;  // it is about to
  if (!claims && !probes) return;
  if (link_local_state_ == LinkLocalState::Probing || link_local_state_ == LinkLocalState::Announcing) {
    link_local_conflict();
    return;
  }
  // Bound. A probe is answered by defending; a claim is defended once, and the second one in ten seconds gives the address up.
  const uint64_t now = now_ms();
  if (claims && link_local_defended_ms_ != 0 && now - link_local_defended_ms_ < kLinkLocalDefendMs) {
    link_local_conflict();
    return;
  }
  if (claims) link_local_defended_ms_ = now;
  send_arp_from(kArpRequest, link_local_address_, hardware::MacAddress{}, link_local_address_);
}

}  // namespace network
