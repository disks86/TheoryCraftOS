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

// The WireGuard tunnel: one peer (the server), reached over UDP. The handshake and the transport keys are WireGuardNoise's; this file has
// the protocol's state around them as the whitepaper (section 6) and Linux's implementation run it:
//   - keypairs previous / current / next: an initiator's new session is used at once, a responder's only once the peer used it;
//   - the timers: handshake retransmission (REKEY_TIMEOUT plus jitter), a new handshake when sent data had no answer for
//     KEEPALIVE_TIMEOUT + REKEY_TIMEOUT, the passive keepalive (KEEPALIVE_TIMEOUT after data arrived with nothing sent), the persistent
//     keepalive, rekeying after REKEY_AFTER_TIME / REKEY_AFTER_MESSAGES (and on receipt 165 s into a session we started), and wiping all
//     keys REJECT_AFTER_TIME * 3 after the last handshake;
//   - packets waiting for a session (at most 128, the oldest dropped), sent once a handshake completes;
//   - cryptokey routing: a decrypted packet whose source is not in the allowed ranges is dropped, and so is one to send whose
//     destination is not;
//   - roaming: the endpoint follows the source address of authenticated packets.
// As a VPN client it adds one rule of its own: a server that has not completed a handshake for REKEY_ATTEMPT_TIME + REKEY_TIMEOUT
// (about 95 s, Linux's 18 retries) while one was wanted is gone, and the tunnel fails (Unreachable before it was ever up, Timeout after).
// Linux would go on retrying as long as packets are queued; a VPN connection has to tell its user instead.
#include "Crypto/Crypto.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/IpPacket.hpp"
#include "Network/Vpn/WireGuard/WireGuard.hpp"
#include "Network/Vpn/WireGuard/WireGuardNoise.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

namespace {

using namespace wireguard;

constexpr uint64_t kNever = ~uint64_t{0};
constexpr uint32_t kMaxStaged = 128;            // Linux's MAX_STAGED_PACKETS
constexpr uint32_t kMaxMtuV4 = 1472 - kDataOverhead, kMaxMtuV6 = 1452 - kDataOverhead;   // what the transport's UDP carries unfragmented
constexpr uint32_t kMinMtu = 576;
constexpr uint32_t kBufferBytes = 2048;
constexpr uint32_t kMaxDatagramsPerPoll = 256;
constexpr uint16_t kDefaultPort = 51820;

// The last initiation timestamp this system made, as (seconds since 1970 << 30) | nanoseconds: a new one is always later, also across
// tunnels of the same profile made one after another within a second (the server refuses one that is not).
uint64_t g_last_timestamp = 0;

void wipe_string(String* s) {
  for (uint64_t i = 0; i < s->size(); ++i) s->set(i, '\0');
  s->clear();
}

bool append_address(String* out, const IpAddress& address) {
  char text[64];
  IpPrefix p;
  p.address = address;
  p.length = address.v6 ? 128 : 32;
  const uint32_t n = format_prefix(p, ArrayView<char>(text, sizeof text));
  const StringView s(text, n);
  const uint64_t slash = s.rfind('/');
  return out->append(slash == StringView::npos ? s : s.first(slash));
}

class WireGuardTunnel final : public IVpnTunnel {
 public:
  explicit WireGuardTunnel(const TunnelEnvironment& env)
      : env_(env), error_text_(*env.allocator), description_(*env.allocator), staged_(*env.allocator) {}
  ~WireGuardTunnel() override { wipe_all(); }
  // IVpnTunnel's destructor is virtual, so the compiler emits a deleting destructor that names operator delete, which the kernel does not
  // have. Nothing ever deletes a tunnel: UniquePointer::make_as destroys it and returns its memory to the allocator it came from. This
  // class-scope operator delete satisfies the reference and stops the machine if it were ever reached.
  static void operator delete(void*) noexcept { __builtin_trap(); }

  bool start() override;
  void poll() override;
  bool send_packet(ConstByteView ip_packet) override;
  void stop() override;
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return error_text_.view(); }
  const TunnelAddresses& addresses() const override { return addresses_; }
  TunnelStatistics statistics() const override { return stats_; }
  uint32_t poll_interval_ms() const override;
  StringView description() const override { return description_.view(); }

 private:
  uint64_t now() const { return env_.transport->now_ms(); }
  void log(StringView a, StringView b = StringView(), StringView c = StringView());
  void fail(TunnelError error, StringView text);
  void wipe_all();
  [[nodiscard]] bool configure();
  [[nodiscard]] bool read_key_secret(const char* name, uint8_t (&key)[32]);
  [[nodiscard]] bool random_bytes(ByteView out);
  [[nodiscard]] bool new_index(uint32_t* index);
  uint64_t jitter_ms();
  void make_timestamp(uint8_t (&out)[kTimestampBytes]);
  bool allowed(const IpAddress& address) const;
  bool send_datagram(ConstByteView datagram);
  void set_endpoint(const IpAddress& from, uint16_t port);

  // The handshake.
  void send_initiation(bool is_retry);
  void retransmit_expired();
  void give_up();
  void handle_datagram(ByteView datagram, const IpAddress& from, uint16_t port);
  void handle_initiation(ConstByteView message, const IpAddress& from, uint16_t port);
  void handle_response(ConstByteView message, const IpAddress& from, uint16_t port);
  void handle_cookie_reply(ConstByteView message);
  void handle_data(ByteView message, const IpAddress& from, uint16_t port);
  void begin_session(bool initiator);
  void handshake_complete();
  void session_up();

  // Sending.
  void stage(ConstByteView packet);
  void send_staged();
  void send_keepalive();
  void keep_key_fresh_on_send();
  void keep_key_fresh_on_receive();

  // The timers' events (Linux's timers.c).
  void any_authenticated_packet_sent() { send_keepalive_at_ = kNever; }
  void any_authenticated_packet_received() { new_handshake_at_ = kNever; }
  void any_authenticated_packet_traversal() {
    if (persistent_keepalive_ms_) persistent_keepalive_at_ = now() + persistent_keepalive_ms_;
  }
  void data_sent() {
    if (new_handshake_at_ == kNever) new_handshake_at_ = now() + kKeepaliveTimeoutMs + kRekeyTimeoutMs + jitter_ms();
  }
  void data_received() {
    if (send_keepalive_at_ == kNever) send_keepalive_at_ = now() + kKeepaliveTimeoutMs;
    else need_another_keepalive_ = true;
  }

  TunnelEnvironment env_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  String error_text_, description_;
  TunnelAddresses addresses_;
  TunnelStatistics stats_;
  bool ever_up_ = false;

  Identity identity_;
  Handshake handshake_;
  CookieState cookie_;
  UniquePointer<Keypair> previous_, current_, next_;
  uint8_t latest_timestamp_[kTimestampBytes] = {};   // the newest initiation timestamp taken from the peer
  bool have_latest_timestamp_ = false;
  uint64_t last_initiation_consumed_ms_ = 0;
  bool have_consumed_initiation_ = false;
  uint64_t last_initiation_sent_ms_ = 0;
  bool have_sent_initiation_ = false;
  uint32_t handshake_attempts_ = 0;
  uint64_t handshake_wanted_since_ = kNever;   // when the current run of initiations began (kNever: none wanted)
  bool sent_lastminute_handshake_ = false;
  uint32_t failed_responses_ = 0;              // responses that passed MAC1 and the index but did not authenticate

  SharedPointer<IUdpSocket> socket_;
  IpAddress endpoint_;
  uint16_t endpoint_port_ = 0;
  uint32_t mtu_ = kWireGuardDefaultMtu;
  uint64_t persistent_keepalive_ms_ = 0;
  uint16_t listen_port_ = 0;

  uint64_t retransmit_at_ = kNever, new_handshake_at_ = kNever, send_keepalive_at_ = kNever, persistent_keepalive_at_ = kNever,
           zero_keys_at_ = kNever;
  bool need_another_keepalive_ = false;

  // Packets waiting for a session: kMaxStaged slots of kMaxMtuV4 bytes.
  ByteBuffer staged_;
  uint16_t staged_lengths_[kMaxStaged] = {};
  uint32_t staged_head_ = 0, staged_count_ = 0;

  uint8_t receive_buffer_[kBufferBytes] = {};
  uint8_t send_buffer_[kBufferBytes] = {};
  uint64_t dropped_source_logged_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------- set-up

void WireGuardTunnel::log(StringView a, StringView b, StringView c) {
  String line(*env_.allocator);
  if (line.append("WireGuard: ") && line.append(a) && line.append(b) && line.append(c)) env_.sink->log(line.view());
}

void WireGuardTunnel::fail(TunnelError error, StringView text) {
  if (tunnel_finished(state_)) return;
  state_ = TunnelState::Failed;
  error_ = error;
  (void)error_text_.assign(text);
  log(text);
  wipe_all();
}

void WireGuardTunnel::wipe_all() {
  identity_.wipe();
  handshake_.wipe();
  cookie_.wipe();
  previous_.reset();
  current_.reset();
  next_.reset();
  if (staged_.size()) wipe(staged_.writable_view());
  staged_count_ = 0;
  if (socket_) socket_->close();
  socket_ = SharedPointer<IUdpSocket>();
  retransmit_at_ = new_handshake_at_ = send_keepalive_at_ = persistent_keepalive_at_ = zero_keys_at_ = kNever;
}

bool WireGuardTunnel::read_key_secret(const char* name, uint8_t (&key)[32]) {
  String text(*env_.allocator);
  if (!env_.secrets->secret(StringView(name), &text)) [[unlikely]] {
    wipe_string(&text);
    fail(TunnelError::Cancelled, StringView(name).equals(secrets::kPrivateKey) ? "No private key was given for the connection."
                                                                                 : "No preshared key was given for the connection.");
    return false;
  }
  const bool good = wireguard_key_from_base64(text.view(), key);
  wipe_string(&text);
  if (!good) [[unlikely]] {
    fail(TunnelError::Configuration, StringView(name).equals(secrets::kPrivateKey)
                                         ? "The private key is not a WireGuard key (44 characters of base64, as wg genkey writes it)."
                                         : "The preshared key is not a WireGuard key (44 characters of base64, as wg genpsk writes it).");
    return false;
  }
  return true;
}

bool WireGuardTunnel::configure() {
  const VpnSettings& settings = env_.profile->settings;
  uint8_t peer[32], own[32] = {}, psk[32] = {};
  if (!wireguard_key_from_base64(settings.get(wireguard_keys::kPublicKey), peer)) [[unlikely]] {
    fail(TunnelError::Configuration, "The server's public key is missing or is not a WireGuard key (44 characters of base64).");
    return false;
  }
  // Everything but the keys first: a profile that cannot work fails before the user is asked for anything.
  const StringView address_list = settings.get(wireguard_keys::kAddress);
  uint64_t cursor = 0;
  StringView line;
  bool have_v4 = false, have_v6 = false;
  while (VpnSettings::next_line(address_list, &cursor, &line)) {
    IpAddress a;
    uint8_t length = 0;
    if (!wireguard_parse_address(line, &a, &length) || a.is_unspecified()) [[unlikely]] {
      fail(TunnelError::Configuration, "A tunnel address is not an address with its prefix, such as 10.66.0.2/32.");
      return false;
    }
    if (a.v6 ? have_v6 : have_v4) {
      log("only one tunnel address of each IP version is used; left out: ", line);
      continue;
    }
    if (a.v6) {
      addresses_.ipv6 = a.ipv6;
      addresses_.ipv6_prefix = length;
      have_v6 = true;
    } else {
      addresses_.ipv4 = a.ipv4;
      addresses_.ipv4_prefix = length;
      have_v4 = true;
    }
  }
  if (!have_v4 && !have_v6) [[unlikely]] {
    fail(TunnelError::Configuration, "The connection has no tunnel address (the Address line of a WireGuard configuration).");
    return false;
  }
  cursor = 0;
  while (VpnSettings::next_line(settings.get(keys::kDns), &cursor, &line)) {
    Ipv4Address v4;
    Ipv6Address v6;
    IpAddress server;
    if (parse_ipv4(line, &v4)) server = IpAddress(v4);
    else if (parse_ipv6(line, &v6)) server = IpAddress(v6);
    else {
      fail(TunnelError::Configuration, "A DNS server is not an address.");
      return false;
    }
    if (!addresses_.add_dns(server)) log("more DNS servers than are used; left out: ", line);
  }
  cursor = 0;
  if (VpnSettings::next_line(settings.get(keys::kDnsDomains), &cursor, &line) && !addresses_.set_domain(line)) log("a search domain is too long: ", line);
  // AllowedIPs: everything, or the routes.
  addresses_.default_route = settings.get_bool(keys::kFullTunnel, true);
  if (!addresses_.default_route) {
    cursor = 0;
    while (VpnSettings::next_line(settings.get(keys::kRoutes), &cursor, &line)) {
      IpPrefix p;
      if (!parse_prefix(line, &p)) [[unlikely]] {
        fail(TunnelError::Configuration, "An allowed address range is not a range such as 10.66.0.0/16.");
        return false;
      }
      if (!addresses_.add_route(p)) [[unlikely]] {
        fail(TunnelError::Configuration, "The connection has more allowed address ranges than a tunnel can carry (64).");
        return false;
      }
    }
    if (addresses_.route_count == 0) [[unlikely]] {
      fail(TunnelError::Configuration, "The connection has no allowed address ranges (AllowedIPs): nothing would go through it.");
      return false;
    }
  }
  // The endpoint, and the MTU that fits it.
  endpoint_ = env_.server_address;
  endpoint_port_ = env_.port ? env_.port : kDefaultPort;
  const uint32_t ceiling = endpoint_.v6 ? kMaxMtuV6 : kMaxMtuV4;
  if (settings.has(keys::kMtu)) {
    const uint64_t mtu = settings.get_uint(keys::kMtu, ~uint64_t{0}, 65535);
    if (mtu == ~uint64_t{0} || (mtu != 0 && mtu < kMinMtu)) [[unlikely]] {
      fail(TunnelError::Configuration, "The largest packet size (MTU) must be at least 576 bytes.");
      return false;
    }
    mtu_ = mtu ? static_cast<uint32_t>(mtu) : kWireGuardDefaultMtu;
  }
  if (mtu_ > ceiling) {
    String text(*env_.allocator);
    (void)(text.append("the MTU is lowered to ") && text.append_uint(ceiling) && text.append(", what fits one UDP datagram on a 1500-byte path"));
    log(text.view());
    mtu_ = ceiling;
  }
  addresses_.mtu = static_cast<uint16_t>(mtu_);
  const StringView keepalive = settings.get(wireguard_keys::kPersistentKeepalive).trimmed();
  if (!keepalive.empty() && !keepalive.equals_ignore_case("off")) {
    uint64_t seconds = 0;
    if (keepalive.size() > 5 || !keepalive.parse_uint(&seconds) || seconds > 65535) [[unlikely]] {
      fail(TunnelError::Configuration, "The persistent keepalive must be a number of seconds from 1 to 65535, or off.");
      return false;
    }
    persistent_keepalive_ms_ = seconds * 1000;
  }
  if (settings.has(wireguard_keys::kListenPort)) {
    const uint64_t port = settings.get_uint(wireguard_keys::kListenPort, ~uint64_t{0}, 65535);
    if (port == ~uint64_t{0}) [[unlikely]] {
      fail(TunnelError::Configuration, "The listen port must be a number from 1 to 65535.");
      return false;
    }
    listen_port_ = static_cast<uint16_t>(port);
  }
  // The keys.
  const bool use_psk = settings.get_bool(wireguard_keys::kPresharedKey, false);
  if (!read_key_secret(secrets::kPrivateKey, own)) return false;
  if (use_psk && !read_key_secret(secrets::kPresharedKey, psk)) {
    wipe(ByteView(own));
    return false;
  }
  const bool good = identity_.set(own, peer, psk);
  wipe(ByteView(own));
  wipe(ByteView(psk));
  if (!good) [[unlikely]] {
    fail(TunnelError::Configuration, "The server's public key cannot be used: it is this computer's own key, or a weak key.");
    return false;
  }
  (void)(description_.assign("WireGuard: Curve25519, ChaCha20-Poly1305, BLAKE2s") && (!use_psk || description_.append(", preshared key")));
  String text(*env_.allocator);
  (void)(text.append("peer ") && wireguard_key_to_base64(peer, &text) && text.append(" at ") && append_address(&text, endpoint_) &&
         text.push_back(' ') && text.append_uint(endpoint_port_) && text.append(", MTU ") && text.append_uint(mtu_) &&
         (!use_psk || text.append(", preshared key")) &&
         (!persistent_keepalive_ms_ || (text.append(", persistent keepalive every ") && text.append_uint(persistent_keepalive_ms_ / 1000) && text.append(" s"))));
  log(text.view());
  return true;
}

bool WireGuardTunnel::start() {
  if (state_ != TunnelState::Idle) return false;
  state_ = TunnelState::Connecting;
  if (!env_.allocator || !env_.transport || !env_.profile || !env_.sink || !env_.secrets || !env_.random) [[unlikely]] {
    state_ = TunnelState::Failed;
    error_ = TunnelError::Internal;
    (void)error_text_.assign("The tunnel was started without what it needs.");
    return false;
  }
  if (!configure()) return false;
  if (!staged_.put_zeros(uint64_t{kMaxStaged} * kMaxMtuV4)) [[unlikely]] {
    fail(TunnelError::Internal, "Out of memory.");
    return false;
  }
  socket_ = env_.transport->udp_open(listen_port_);
  if (!socket_) [[unlikely]] {
    fail(listen_port_ ? TunnelError::Configuration : TunnelError::Internal,
         listen_port_ ? "The listen port is in use by something else." : "No UDP port could be opened.");
    return false;
  }
  send_initiation(false);
  return state_ != TunnelState::Failed;
}

void WireGuardTunnel::stop() {
  if (tunnel_finished(state_)) return;
  // WireGuard has no message that ends a session: the keys are wiped and the peer's run out by themselves.
  if (state_ != TunnelState::Idle) log("stopped; keys wiped");
  state_ = TunnelState::Closed;
  wipe_all();
}

// ---------------------------------------------------------------------------------------------------------------- helpers

bool WireGuardTunnel::random_bytes(ByteView out) {
  if (!env_.random->fill(out)) [[unlikely]] {
    fail(TunnelError::Internal, "No random numbers for the keys.");
    return false;
  }
  return true;
}

bool WireGuardTunnel::new_index(uint32_t* index) {
  for (;;) {
    uint8_t b[4];
    if (!random_bytes(ByteView(b))) return false;
    const uint32_t value = uint32_t{b[0]} | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24);
    const bool taken = (handshake_.state != Handshake::State::Zeroed && handshake_.local_index == value) ||
                       (previous_ && previous_->local_index() == value) || (current_ && current_->local_index() == value) ||
                       (next_ && next_->local_index() == value);
    if (!taken) {
      *index = value;
      return true;
    }
  }
}

uint64_t WireGuardTunnel::jitter_ms() {
  uint8_t b[2] = {};
  if (!env_.random->fill(ByteView(b))) return 0;   // (a jitter of zero is still correct)
  return (uint32_t{b[0]} | (uint32_t{b[1]} << 8)) % kRekeyTimeoutJitterMaxMs;
}

void WireGuardTunnel::make_timestamp(uint8_t (&out)[kTimestampBytes]) {
  constexpr uint64_t kNanoBits = 30, kNanoMask = (uint64_t{1} << kNanoBits) - 1;
  const uint64_t ms = now();
  const uint64_t seconds = env_.wall_clock ? env_.wall_seconds() : ms / 1000;
  // Nanoseconds rounded down to 2^24 (about 16.8 ms), as Linux does, so the timestamp does not tell the precise time.
  const uint64_t nanoseconds = ((ms % 1000) * 1000000) & ~((uint64_t{1} << 24) - 1);
  uint64_t value = (seconds << kNanoBits) | nanoseconds;
  uint64_t last = __atomic_load_n(&g_last_timestamp, __ATOMIC_ACQUIRE);
  for (;;) {
    uint64_t next = value > last ? value : last + 1;
    if ((next & kNanoMask) >= 1000000000) next = ((next >> kNanoBits) + 1) << kNanoBits;
    if (__atomic_compare_exchange_n(&g_last_timestamp, &last, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      value = next;
      break;
    }
  }
  tai64n(value >> kNanoBits, static_cast<uint32_t>(value & kNanoMask), out);
}

bool WireGuardTunnel::allowed(const IpAddress& address) const {
  if (addresses_.default_route) return true;
  for (uint32_t i = 0; i < addresses_.route_count; ++i)
    if (addresses_.routes[i].contains(address)) return true;
  return false;
}

bool WireGuardTunnel::send_datagram(ConstByteView datagram) {
  return socket_ && socket_->send_to_ip(endpoint_, endpoint_port_, datagram);
}

void WireGuardTunnel::set_endpoint(const IpAddress& from, uint16_t port) {
  if (from == endpoint_ && port == endpoint_port_) return;
  if (from.is_unspecified() || port == 0) return;
  endpoint_ = from;
  endpoint_port_ = port;
  String text(*env_.allocator);
  (void)(append_address(&text, from) && text.push_back(' ') && text.append_uint(port));
  log("the server now answers from ", text.view());
}

uint32_t WireGuardTunnel::poll_interval_ms() const {
  if (state_ != TunnelState::Connecting && state_ != TunnelState::Up) return 250;
  const uint64_t t = now();
  const uint64_t deadlines[] = {retransmit_at_, new_handshake_at_, send_keepalive_at_, persistent_keepalive_at_, zero_keys_at_};
  uint64_t due = kNever;
  for (uint64_t d : deadlines) due = d < due ? d : due;
  if (due == kNever) return 250;
  const uint64_t wait = due > t ? due - t : 1;
  return static_cast<uint32_t>(wait < 1 ? 1 : wait > 250 ? 250 : wait);
}

// ---------------------------------------------------------------------------------------------------------------- the handshake

void WireGuardTunnel::send_initiation(bool is_retry) {
  if (tunnel_finished(state_)) return;
  if (!is_retry) handshake_attempts_ = 0;
  const uint64_t t = now();
  if (have_sent_initiation_ && t - last_initiation_sent_ms_ < kRekeyTimeoutMs) return;   // at most one per REKEY_TIMEOUT
  if (handshake_wanted_since_ == kNever) handshake_wanted_since_ = t;
  uint8_t ephemeral[32], timestamp[kTimestampBytes], message[kInitiationBytes];
  uint32_t index = 0;
  if (!random_bytes(ByteView(ephemeral)) || !new_index(&index)) return;
  make_timestamp(timestamp);
  const bool made = create_initiation(identity_, &handshake_, ephemeral, index, timestamp, ByteView(message));
  wipe(ByteView(ephemeral));
  if (!made) [[unlikely]] {   // (an ephemeral key whose DH with the server's key is zero: the server's key is weak, refused in configure())
    fail(TunnelError::Internal, "The handshake could not be made.");
    return;
  }
  write_macs(ByteView(message), identity_, &cookie_, t);
  last_initiation_sent_ms_ = t;
  have_sent_initiation_ = true;
  if (!send_datagram(ConstByteView(message))) log("the handshake initiation could not be sent (the network refused it)");
  any_authenticated_packet_traversal();
  any_authenticated_packet_sent();
  retransmit_at_ = t + kRekeyTimeoutMs + jitter_ms();
}

void WireGuardTunnel::retransmit_expired() {
  if (handshake_attempts_ > kMaxTimerHandshakes) {
    give_up();
    return;
  }
  ++handshake_attempts_;
  String text(*env_.allocator);
  (void)(text.append("no answer to the handshake for ") && text.append_uint(kRekeyTimeoutMs / 1000) && text.append(" s; trying again (attempt ") &&
         text.append_uint(handshake_attempts_ + 1) && text.push_back(')'));
  log(text.view());
  send_initiation(true);
}

void WireGuardTunnel::give_up() {
  if (failed_responses_) [[unlikely]] {
    fail(TunnelError::Authentication,
         "The server answered, but its answers did not authenticate: the preshared key, or the server's public key, is not the one the server has.");
  } else if (!ever_up_) [[unlikely]] {
    fail(TunnelError::Unreachable,
         "The server did not answer the handshake for 90 seconds. Check its address and port, its public key, and that it knows this "
         "computer's public key.");
  } else {
    fail(TunnelError::Timeout, "The server stopped answering: no handshake completed for 90 seconds.");
  }
}

void WireGuardTunnel::handle_datagram(ByteView datagram, const IpAddress& from, uint16_t port) {
  if (datagram.size() < 4) [[unlikely]] return;
  // The type is a little-endian 32-bit word: the three reserved bytes must be zero.
  if (datagram[1] | datagram[2] | datagram[3]) [[unlikely]] return;
  switch (datagram[0]) {
    case kTypeInitiation:
      if (datagram.size() == kInitiationBytes) handle_initiation(ConstByteView(datagram), from, port);
      break;
    case kTypeResponse:
      if (datagram.size() == kResponseBytes) handle_response(ConstByteView(datagram), from, port);
      break;
    case kTypeCookieReply:
      if (datagram.size() == kCookieReplyBytes) handle_cookie_reply(ConstByteView(datagram));
      break;
    case kTypeData:
      if (datagram.size() >= kDataOverhead) handle_data(datagram, from, port);
      break;
    default:
      break;
  }
}

void WireGuardTunnel::handle_initiation(ConstByteView message, const IpAddress& from, uint16_t port) {
  if (!check_mac1(message, identity_)) [[unlikely]] return;
  Handshake h;
  if (!consume_initiation(identity_, message, &h)) [[unlikely]] {
    h.wipe();
    return;
  }
  const uint64_t t = now();
  // Replay: the timestamp must be later than the last one taken (big-endian, so bytewise order is time order). Flood: at most 50 a second.
  bool newer = !have_latest_timestamp_;
  for (uint32_t i = 0; i < kTimestampBytes && !newer; ++i) {
    if (h.timestamp[i] != latest_timestamp_[i]) {
      newer = h.timestamp[i] > latest_timestamp_[i];
      break;
    }
  }
  const bool flood = have_consumed_initiation_ && t - last_initiation_consumed_ms_ < kInitiationsMinIntervalMs;
  if (!newer || flood) [[unlikely]] {
    log(!newer ? "dropped a handshake initiation that is not newer than the last (a replay)" : "dropped a handshake initiation: too many");
    h.wipe();
    return;
  }
  ByteView(latest_timestamp_).copy_from(ConstByteView(h.timestamp));
  have_latest_timestamp_ = true;
  last_initiation_consumed_ms_ = t;
  have_consumed_initiation_ = true;
  handshake_ = h;   // (replaces a handshake of ours in progress, as Linux does)
  h.wipe();
  set_endpoint(from, port);
  any_authenticated_packet_received();
  any_authenticated_packet_traversal();
  // The response, and the session it makes (used for sending once the peer used it: the next keypair).
  uint8_t ephemeral[32], response[kResponseBytes];
  uint32_t index = 0;
  if (!random_bytes(ByteView(ephemeral)) || !new_index(&index)) return;
  const bool made = create_response(identity_, &handshake_, ephemeral, index, ByteView(response));
  wipe(ByteView(ephemeral));
  if (!made) [[unlikely]] {
    handshake_.wipe();
    return;
  }
  write_macs(ByteView(response), identity_, &cookie_, t);
  if (!send_datagram(ConstByteView(response))) log("the handshake response could not be sent (the network refused it)");
  any_authenticated_packet_traversal();
  any_authenticated_packet_sent();
  log("the server started a handshake; answered");
  begin_session(false);
}

void WireGuardTunnel::handle_response(ConstByteView message, const IpAddress& from, uint16_t port) {
  if (!check_mac1(message, identity_)) [[unlikely]] return;
  ByteReader r(message);
  r.take(8);
  const uint32_t receiver = r.le32();
  if (handshake_.state != Handshake::State::InitiationCreated || receiver != handshake_.local_index) [[unlikely]] return;
  if (!consume_response(identity_, &handshake_, message)) [[unlikely]] {
    if (failed_responses_++ == 0) log("a handshake response did not authenticate (a wrong preshared key, or not the configured server)");
    return;
  }
  set_endpoint(from, port);
  any_authenticated_packet_received();
  any_authenticated_packet_traversal();
  begin_session(true);
  handshake_complete();
  session_up();
  // The responder uses the session only once it saw it used: send what waits, or a keepalive to confirm it.
  if (staged_count_) send_staged();
  else send_keepalive();
}

void WireGuardTunnel::handle_cookie_reply(ConstByteView message) {
  ByteReader r(message);
  r.take(4);
  const uint32_t receiver = r.le32();
  const bool ours = (handshake_.state != Handshake::State::Zeroed && handshake_.local_index == receiver) ||
                    (previous_ && previous_->local_index() == receiver) || (current_ && current_->local_index() == receiver) ||
                    (next_ && next_->local_index() == receiver);
  if (!ours) [[unlikely]] return;
  if (consume_cookie_reply(message, identity_, &cookie_, now())) log("the server is under load and sent a cookie; the next handshake carries it");
}

void WireGuardTunnel::begin_session(bool initiator) {
  const uint32_t local = handshake_.local_index, remote = handshake_.remote_index;
  uint8_t send_key[32], receive_key[32];
  derive_keys(&handshake_, send_key, receive_key);
  UniquePointer<Keypair> made = UniquePointer<Keypair>::make(*env_.allocator, send_key, receive_key, initiator, local, remote, now());
  wipe(ByteView(send_key));
  wipe(ByteView(receive_key));
  if (!made) [[unlikely]] {
    log("out of memory for a new session");
    return;
  }
  // Linux's wg_noise_handshake_begin_session / add_new_keypair.
  if (initiator) {
    if (next_) {
      // A session the peer started that it never used: it becomes the previous one, and the current one goes.
      previous_ = util::move(next_);
      current_.reset();
    } else {
      previous_ = util::move(current_);
    }
    current_ = util::move(made);
  } else {
    next_ = util::move(made);
    previous_.reset();
  }
  zero_keys_at_ = now() + 3 * kRejectAfterTimeMs;   // session derived
}

void WireGuardTunnel::handshake_complete() {
  retransmit_at_ = kNever;
  handshake_attempts_ = 0;
  sent_lastminute_handshake_ = false;
  handshake_wanted_since_ = kNever;
  failed_responses_ = 0;
}

void WireGuardTunnel::session_up() {
  stats_.handshake_ms = now();
  if (!ever_up_) {
    ever_up_ = true;
    state_ = TunnelState::Up;
    log("handshake complete; the tunnel is up");
  } else {
    ++stats_.rekeys;
    log("new session keys");
  }
}

// ---------------------------------------------------------------------------------------------------------------- data

void WireGuardTunnel::handle_data(ByteView message, const IpAddress& from, uint16_t port) {
  ByteReader r{ConstByteView(message)};
  r.take(4);
  const uint32_t receiver = r.le32();
  Keypair* keypair = nullptr;
  Keypair* const candidates[] = {current_.get(), previous_.get(), next_.get()};
  for (Keypair* k : candidates)
    if (k && k->local_index() == receiver) keypair = k;
  if (!keypair) [[unlikely]] return;
  const uint64_t t = now();
  ConstByteView plain;
  if (!keypair->can_receive(t) || !keypair->open(message, &plain)) [[unlikely]] {
    ++stats_.packets_dropped;
    return;
  }
  set_endpoint(from, port);
  if (keypair == next_.get()) {
    // The peer used the session it started: it is the current one now (Linux's wg_noise_received_with_keypair).
    previous_ = util::move(current_);
    current_ = util::move(next_);
    handshake_complete();
    session_up();
    send_staged();
  }
  keep_key_fresh_on_receive();
  any_authenticated_packet_received();
  any_authenticated_packet_traversal();
  if (plain.empty()) return;   // a keepalive
  // The inner packet: its own length (the rest is padding), a whole IPv4 or IPv6 packet, from an allowed source.
  uint32_t length = 0;
  const uint8_t version = plain[0] >> 4;
  if (version == 4 && plain.size() >= 20) length = (uint32_t{plain[2]} << 8) | plain[3];
  else if (version == 6 && plain.size() >= 40) length = 40 + ((uint32_t{plain[4]} << 8) | plain[5]);
  PacketInfo info;
  if (length == 0 || length > plain.size() || !parse_packet(plain.first(length), &info)) [[unlikely]] {
    ++stats_.packets_dropped;
    return;
  }
  if (!allowed(info.source)) [[unlikely]] {
    ++stats_.packets_dropped;
    if (dropped_source_logged_++ == 0) log("dropped a packet from an address outside the allowed ranges (AllowedIPs)");
    return;
  }
  data_received();
  ++stats_.packets_received;
  stats_.bytes_received += length;
  env_.sink->deliver(plain.first(length));
}

void WireGuardTunnel::stage(ConstByteView packet) {
  if (staged_count_ == kMaxStaged) {   // full: the oldest goes
    staged_head_ = (staged_head_ + 1) % kMaxStaged;
    --staged_count_;
    ++stats_.packets_dropped;
  }
  const uint32_t slot = (staged_head_ + staged_count_) % kMaxStaged;
  staged_.writable_view().subview(uint64_t{slot} * kMaxMtuV4, kMaxMtuV4).copy_from(packet);
  staged_lengths_[slot] = static_cast<uint16_t>(packet.size());
  ++staged_count_;
}

bool WireGuardTunnel::send_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up) return false;
  PacketInfo info;
  if (ip_packet.empty() || ip_packet.size() > mtu_ || !parse_packet(ip_packet, &info) || !allowed(info.destination)) [[unlikely]] {
    ++stats_.packets_dropped;
    return false;
  }
  stage(ip_packet);
  send_staged();
  return state_ == TunnelState::Up;
}

void WireGuardTunnel::send_keepalive() {
  if (staged_count_ == 0) stage(ConstByteView());
  send_staged();
}

void WireGuardTunnel::send_staged() {
  const uint64_t t = now();
  Keypair* keypair = current_.get();
  if (!keypair || !keypair->can_send(t)) {
    send_initiation(false);
    return;
  }
  bool sent_any = false;
  while (staged_count_) {
    const uint32_t slot = staged_head_;
    const ConstByteView packet = ConstByteView(staged_.view()).subview(uint64_t{slot} * kMaxMtuV4, staged_lengths_[slot]);
    const uint32_t size = keypair->seal(packet, Keypair::message_size(static_cast<uint32_t>(packet.size()), mtu_) - kDataOverhead, ByteView(send_buffer_));
    if (size == 0) [[unlikely]] {   // the counter ran out: a new session is needed first
      send_initiation(false);
      return;
    }
    staged_head_ = (staged_head_ + 1) % kMaxStaged;
    --staged_count_;
    if (!send_datagram(ConstByteView(send_buffer_).first(size))) [[unlikely]] {
      ++stats_.packets_dropped;
      continue;
    }
    sent_any = true;
    if (!packet.empty()) {
      ++stats_.packets_sent;
      stats_.bytes_sent += packet.size();
      data_sent();
    }
  }
  if (sent_any) {
    any_authenticated_packet_sent();
    any_authenticated_packet_traversal();
  }
  keep_key_fresh_on_send();
}

void WireGuardTunnel::keep_key_fresh_on_send() {
  const Keypair* k = current_.get();
  if (k && (k->send_counter() > kRekeyAfterMessages || (k->initiator() && now() - k->created_ms() >= kRekeyAfterTimeMs))) send_initiation(false);
}

void WireGuardTunnel::keep_key_fresh_on_receive() {
  const Keypair* k = current_.get();
  if (k && k->initiator() && !sent_lastminute_handshake_ && now() - k->created_ms() >= kRejectAfterTimeMs - kKeepaliveTimeoutMs - kRekeyTimeoutMs) {
    sent_lastminute_handshake_ = true;
    send_initiation(false);
  }
}

// ---------------------------------------------------------------------------------------------------------------- poll

void WireGuardTunnel::poll() {
  if (state_ != TunnelState::Connecting && state_ != TunnelState::Up) return;
  for (uint32_t n = 0; n < kMaxDatagramsPerPoll && socket_; ++n) {
    IpAddress from;
    uint16_t port = 0;
    uint32_t length = 0;
    if (!socket_->receive_from_ip(ByteView(receive_buffer_), &from, &port, &length)) break;
    if (length > kBufferBytes) [[unlikely]] continue;   // (larger than any packet this tunnel takes: cut short, dropped)
    handle_datagram(ByteView(receive_buffer_).first(length), from, port);
    if (tunnel_finished(state_)) return;
  }
  const uint64_t t = now();
  // The VPN client's rule: a handshake wanted for longer than REKEY_ATTEMPT_TIME + REKEY_TIMEOUT means the server is gone. (Checked here,
  // not only when the retransmission timer fires: initiations made because packets wait push that timer out each time.)
  if (handshake_wanted_since_ != kNever && t - handshake_wanted_since_ >= kRekeyAttemptTimeMs + kRekeyTimeoutMs) {
    give_up();
    return;
  }
  if (retransmit_at_ <= t) {
    retransmit_at_ = kNever;
    retransmit_expired();
    if (tunnel_finished(state_)) return;
  }
  if (send_keepalive_at_ <= t) {
    send_keepalive_at_ = kNever;
    send_keepalive();
    if (need_another_keepalive_) {
      need_another_keepalive_ = false;
      send_keepalive_at_ = t + kKeepaliveTimeoutMs;
    }
  }
  if (new_handshake_at_ <= t) {
    new_handshake_at_ = kNever;
    log("sent data had no answer for 15 s; making a new handshake");
    send_initiation(false);
  }
  if (zero_keys_at_ <= t) {
    zero_keys_at_ = kNever;
    previous_.reset();
    current_.reset();
    next_.reset();
    handshake_.wipe();
    log("no handshake for 9 minutes: the session keys are wiped");
  }
  if (persistent_keepalive_at_ <= t) {
    persistent_keepalive_at_ = kNever;
    send_keepalive();
  }
}

}  // namespace

UniquePointer<IVpnTunnel> make_wireguard_tunnel(const TunnelEnvironment& env) {
  if (!env.allocator) return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>::make_as<WireGuardTunnel>(*env.allocator, env);
}

}  // namespace network::vpn
