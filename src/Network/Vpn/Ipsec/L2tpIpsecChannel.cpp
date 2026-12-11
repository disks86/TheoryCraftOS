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

// IKEv1 for L2TP/IPsec, as Windows, macOS and the common servers (strongSwan, Libreswan, Windows RRAS, routers) do it:
//
//   Main Mode    HDR, SA, VID...            ->   <- HDR, SA, VID...
//                HDR, KE, Ni, [CR], NAT-D x2 ->   <- HDR, KE, Nr, [CR], NAT-D x2      (then port 4500 when a NAT was found)
//                HDR*, IDii, [CERT], HASH_I/SIG_I, [N] ->   <- HDR*, IDir, [CERT], HASH_R/SIG_R
//   Quick Mode   HDR*, HASH(1), SA, Ni, [KE], IDci, IDcr, [NAT-OAi, NAT-OAr] ->   <- HDR*, HASH(2), SA, Nr, [KE], IDci, IDcr, [NAT-OA..]
//                HDR*, HASH(3) ->
//   Informational  HDR*, HASH(1), N | D      (R-U-THERE / ACK, DELETE, errors)
//
// The server may also start a Quick Mode (to rekey the ESP SA) or a Main Mode (to renew phase 1) once the connection is up; this end
// answers both as the responder (MM2, MM4 and MM6 above in the other direction), and the new phase 1 SA takes over from the old one,
// which the server deletes. This end also renews phase 1 itself before it expires, and starts a new one when the server deletes it.
#include "Network/Vpn/Ipsec/L2tpIpsecChannel.hpp"
#include "Network/Vpn/Ipsec/Esp.hpp"
#include "Network/Vpn/Ipsec/Ikev1Message.hpp"
#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"
#include "Network/Vpn/Ipsec/IpsecSettings.hpp"
#include "Network/Vpn/Ipsec/IpsecTransport.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

namespace {

using namespace ipsec;
using namespace ipsec::ikev1;

constexpr uint16_t kL2tpPort = 1701;
constexpr uint32_t kNonceBytes = 32;
constexpr uint32_t kMaxChildren = 4;
constexpr uint32_t kQueueSlots = 64, kSlotBytes = 2048;

void put16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}
void put32(uint8_t* p, uint32_t v) {
  put16(p, v >> 16);
  put16(p + 2, v);
}
void put64(uint8_t* p, uint64_t v) {
  put32(p, static_cast<uint32_t>(v >> 32));
  put32(p + 4, static_cast<uint32_t>(v));
}
uint32_t get16(const uint8_t* p) { return (uint32_t{p[0]} << 8) | p[1]; }
uint32_t get32(const uint8_t* p) { return (get16(p) << 16) | get16(p + 2); }

class Line {
 public:
  Line& operator<<(StringView s) {
    for (char c : s)
      if (n_ + 1 < sizeof buf_) buf_[n_++] = c;
    return *this;
  }
  Line& operator<<(const char* s) { return *this << StringView(s); }
  Line& num(uint64_t v) {
    char d[20];
    uint32_t k = 0;
    do d[k++] = static_cast<char>('0' + v % 10);
    while (v /= 10);
    while (k) *this << StringView(&d[--k], 1);
    return *this;
  }
  Line& hex(uint64_t v, uint32_t digits) {
    constexpr char kHex[] = "0123456789abcdef";
    for (uint32_t i = digits; i-- > 0;) *this << StringView(&kHex[(v >> (4 * i)) & 15], 1);
    return *this;
  }
  StringView view() const { return StringView(buf_, n_); }

 private:
  char buf_[400];
  uint32_t n_ = 0;
};

// The UDP checksum (RFC 768) over the pseudo-header of `source` -> `destination` and `datagram` (header with a zero checksum, data).
uint16_t udp_checksum(const IpAddress& source, const IpAddress& destination, ConstByteView datagram) {
  uint64_t sum = 0;
  auto add = [&](ConstByteView bytes) {
    for (uint64_t i = 0; i + 1 < bytes.size(); i += 2) sum += get16(bytes.data() + i);
    if (bytes.size() & 1) sum += uint32_t{bytes[bytes.size() - 1]} << 8;
  };
  add(source.v6 ? ConstByteView(source.ipv6.bytes) : ConstByteView(source.ipv4.octets));
  add(destination.v6 ? ConstByteView(destination.ipv6.bytes) : ConstByteView(destination.ipv4.octets));
  sum += 17 + datagram.size();
  add(datagram);
  while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
  const uint16_t c = static_cast<uint16_t>(~sum);
  return c ? c : 0xFFFF;
}

// The lifetime in seconds a RESPONDER-LIFETIME notify's data states (RFC 2407 4.6.3.1: SA attributes, a life type and a duration, the
// phase 1 numbers for an ISAKMP SA and the phase 2 ones for ESP), or 0 when it states none in seconds.
uint32_t responder_lifetime(ConstByteView data, bool phase1) {
  const uint16_t type_attribute = phase1 ? kAttrLifeType : kAttrSaLifeType, duration_attribute = phase1 ? kAttrLifeDuration : kAttrSaLifeDuration;
  ByteReader r(data);
  uint16_t life_type = 0;
  uint32_t seconds = 0;
  while (r.ok() && !r.at_end()) {
    const uint16_t head = r.be16();
    uint64_t value = 0;
    if (head & 0x8000) {
      value = r.be16();
    } else {
      const ConstByteView v = r.take(r.be16());
      for (uint8_t b : v) value = value > 0xFFFFFFFFull ? value : (value << 8) | b;
    }
    if (!r.ok()) [[unlikely]] break;
    const uint32_t v32 = value > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(value);
    if ((head & 0x7FFF) == type_attribute) life_type = static_cast<uint16_t>(v32);
    else if ((head & 0x7FFF) == duration_attribute && life_type == kLifeSeconds && v32) seconds = v32;
  }
  return seconds;
}

// One phase 1 (ISAKMP) SA, while it is negotiated and after.
struct Isakmp {
  explicit Isakmp(allocators::IAllocator& a) : sai(a) {}
  ~Isakmp() {
    wipe_bytes(ByteView(nr));
    wipe_bytes(ByteView(iv));
  }
  uint64_t cookie_i = 0, cookie_r = 0;
  // This end started it: 1: MM1 sent; 2: MM3 sent; 3: MM5 sent. The server did: 11: MM2 sent; 12: MM4 sent. Both: 4: established.
  uint8_t stage = 0;
  bool initiator = true;
  uint8_t natt = 0;              // (a server-started one: the NAT traversal its MM1 offered)
  uint64_t deadline_ms = 0;      // (a server-started one: dropped if not done by then)
  Suite suite;
  Phase1Keys keys;
  uint8_t iv[16] = {};   // the Main Mode CBC chain
  DhKey dh;
  // This end's nonce in `ni`; the server's nonce and public value in `nr` and `gxr`, whichever end started.
  uint8_t ni[kNonceBytes] = {}, nr[256] = {};
  uint32_t nr_bytes = 0;
  uint8_t gxr[kMaxDhPublicBytes] = {};
  uint32_t gxr_bytes = 0;
  ByteBuffer sai;   // the initiator's SA payload body, SAi_b (for HASH_I and HASH_R)
  uint64_t renew_ms = 0, expire_ms = 0;
  uint32_t dpd_sequence = 0;
  bool established() const { return stage == 4; }
};

struct Child {
  EspSa in, out;
  Suite suite;
  uint64_t rekey_ms = 0, expire_ms = 0, retire_ms = 0;
};

// A Quick Mode in progress (this end initiating it, or answering the server's).
struct QuickMode {
  bool active = false, initiator = true;
  uint32_t message_id = 0;
  uint8_t iv[16] = {};
  uint8_t ni[256] = {}, nr[256] = {};
  uint32_t ni_bytes = 0, nr_bytes = 0;
  uint32_t our_spi = 0, their_spi = 0;
  Transform chosen;
  DhKey dh;
  uint8_t shared[kMaxDhSharedBytes] = {};
  uint32_t shared_bytes = 0;
  bool rekey = false;
  void wipe() {
    wipe_bytes(ByteView(shared));
    wipe_bytes(ByteView(iv));
    dh.wipe();
    active = false;
  }
  // Ready for a new exchange (DhKey is not copyable, so this is not an assignment).
  void reset() {
    wipe();
    initiator = true;
    rekey = false;
    message_id = ni_bytes = nr_bytes = our_spi = their_spi = shared_bytes = 0;
    chosen = Transform();
  }
};

enum class Pending : uint8_t { None, Main1, Main2, Main3, Quick };

class L2tpIpsecChannel final : public IDatagramChannel {
 public:
  explicit L2tpIpsecChannel(const TunnelEnvironment& env)
      : env_(env), alloc_(*env.allocator), psk_(alloc_), key_(alloc_), local_certs_(alloc_), server_certs_(alloc_), pending_bytes_(alloc_),
        response_bytes_(alloc_), build_(alloc_), body_(alloc_), body2_(alloc_), plain_(alloc_), joined_(alloc_), queue_(alloc_), assembly_(alloc_) {}
  // (destroyed through UniquePointer::make_as's destroyer for this class: the interface's destructor is protected and not virtual)
  ~L2tpIpsecChannel() {
    wipe_bytes(psk_.writable_view());
    qm_.wipe();
    transport_.close();
  }

  bool start() override;
  void poll() override;
  bool send(ConstByteView datagram) override;
  bool receive(ByteView buffer, uint32_t* length) override;
  void close() override;
  State state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return StringView(error_text_); }
  uint32_t max_datagram() const override;
  StringView description() const override { return StringView(description_); }
  uint32_t poll_interval_ms() const override { return 20; }

 private:
  bool configure();
  bool load_secrets();
  uint16_t auth_method() const;
  // phase 1
  bool begin_main_mode();
  void handle_main(Isakmp& sa, ConstByteView message, const Header& h);
  bool send_main2(Isakmp& sa);
  bool send_main3(Isakmp& sa);
  bool finish_main(Isakmp& sa, const Payloads& p);
  void nat_hash(const Isakmp& sa, const IpAddress& a, uint16_t port, uint8_t* out) const;
  [[nodiscard]] bool add_nat_d(const Isakmp& sa, uint8_t natt, ChainBuilder& chain);
  [[nodiscard]] bool add_cert_request(ChainBuilder& chain);
  bool id_payload(ByteBuffer* out) const;
  void main_hash(const Isakmp& sa, bool of_initiator, ConstByteView id_body, uint8_t* out) const;
  [[nodiscard]] bool add_proof(const Isakmp& sa, ConstByteView hash, ChainBuilder& chain);
  TunnelError check_server_proof(const Isakmp& sa, const Payloads& p, bool of_initiator, Line* why);
  // phase 1 started by the server
  void answer_main1(ConstByteView message, const Header& h);
  void responder_main(Isakmp& sa, ConstByteView message, const Header& h);
  void drop_responder(StringView why);
  void adopt_isakmp(bool delete_previous);
  // phase 2
  bool begin_quick(bool rekey);
  void handle_quick(Isakmp& sa, ConstByteView message, const Header& h);
  void quick_response(Isakmp& sa, const Header& h, const Payloads& p, uint64_t rest_at, uint64_t rest_end);
  void quick_request(Isakmp& sa, const Header& h, const Payloads& p, uint64_t rest_at, uint64_t rest_end);
  void quick_final(Isakmp& sa, const Header& h, const Payloads& p);
  Child* install(const Isakmp& sa, const QuickMode& q);
  bool build_quick_ids(ByteBuffer* chain_out, ChainBuilder& chain, bool nat_oa);
  // informational
  void handle_informational(Isakmp& sa, ConstByteView message, const Header& h);
  bool send_informational(Isakmp& sa, uint8_t type, ConstByteView body);
  bool send_notify(Isakmp& sa, uint16_t type, ConstByteView data);
  bool send_delete_esp(Isakmp& sa, uint32_t inbound_spi);
  bool send_delete_isakmp(Isakmp& sa);
  // messages
  void handle_datagram(ConstByteView message);
  bool hashed(const Isakmp& sa, uint32_t message_id, ConstByteView extra, uint8_t first, ConstByteView rest, ByteBuffer* out, uint8_t* first_out);
  bool check_hash(const Isakmp& sa, uint32_t message_id, ConstByteView extra, const Payloads& p, ConstByteView plain, uint64_t* rest_at, uint64_t* rest_end);
  bool send_message(ConstByteView message, bool remember_as_request, Pending kind);
  bool emit(ConstByteView message, ByteBuffer* store, uint32_t* lengths, uint32_t* count);
  void handle_esp(ConstByteView packet);
  void timers();
  Child* find_in(uint32_t spi);
  Child* find_out(uint32_t spi);
  void remove(Child* c);
  uint64_t jittered_90(uint64_t seconds) const;
  uint32_t random32();
  void fail(TunnelError error, StringView why);
  void log(StringView line) {
    if (env_.sink) env_.sink->log(line);
  }

  TunnelEnvironment env_;
  allocators::IAllocator& alloc_;
  State state_ = State::Connecting;
  bool started_ = false, closing_ = false;
  TunnelError error_ = TunnelError::None;
  char error_text_[256] = {};
  char description_[160] = {};

  // configuration
  bool certificate_ = false;
  ByteBuffer psk_;
  LocalKey key_;
  CertificateSet local_certs_, server_certs_;
  StringView ca_pem_, server_name_;
  Identity local_id_, remote_id_;
  ProposalList ike_proposals_, esp_proposals_;
  DhGroup pfs_group_ = DhGroup::None;
  bool force_encap_ = false, fragmentation_ = true;
  uint16_t nat_port_ = 4500;
  uint32_t keepalive_ms_ = 20000, dpd_delay_ms_ = 30000, dpd_timeout_ms_ = 150000, retransmit_ms_ = 2000, retransmit_tries_ = 5;
  uint32_t ike_life_s_ = 28800, esp_life_s_ = 3600, replay_window_ = 128, fragment_size_ = 1280;

  IpsecTransport transport_;
  // NAT traversal as agreed in Main Mode: 0 none, 1 RFC 3947, 2 a draft (private payload and mode numbers).
  uint8_t natt_ = 0;
  bool local_nat_ = false, remote_nat_ = false, server_dpd_ = false, server_fragmentation_ = false, initial_contact_ = true;

  UniquePointer<Isakmp> isakmp_, handshake_, old_isakmp_;
  UniquePointer<Child> children_[kMaxChildren];
  Child* current_ = nullptr;
  QuickMode qm_;
  bool want_quick_ = false, quick_after_main_ = false;
  crypto::Certificate server_leaf_;

  // the request in flight, and the last answer (resent when the request that caused it comes again)
  Pending pending_ = Pending::None;
  ByteBuffer pending_bytes_;
  uint32_t pending_lengths_[kMaxFragments] = {}, pending_count_ = 0, pending_tries_ = 0;
  uint64_t pending_next_ms_ = 0;
  ByteBuffer response_bytes_;
  uint32_t response_lengths_[kMaxFragments] = {}, response_count_ = 0;
  uint8_t last_in_[20] = {};
  bool have_last_in_ = false;
  uint16_t fragment_id_ = 1;

  // liveness
  uint64_t last_received_ms_ = 0, last_sent_ms_ = 0, dpd_started_ms_ = 0, dpd_next_ms_ = 0;
  bool dpd_outstanding_ = false;

  ByteBuffer build_, body_, body2_, plain_, joined_;
  // received L2TP datagrams: kQueueSlots slots of kSlotBytes
  ByteBuffer queue_;
  uint32_t queue_lengths_[kQueueSlots] = {};
  uint32_t queue_head_ = 0, queue_count_ = 0;
  FragmentAssembly assembly_;
  uint8_t receive_buffer_[4096] = {};
  uint8_t esp_buffer_[4096] = {};
};

// ---------------------------------------------------------------- configuration

bool L2tpIpsecChannel::configure() {
  const VpnSettings& s = env_.profile->settings;
  const StringView auth = s.get(vpn::keys::kAuth).trimmed();
  if (auth.empty()) certificate_ = !s.get(vpn::keys::kClientCertificate).trimmed().empty();
  else if (auth.equals_ignore_case("psk")) certificate_ = false;
  else if (auth.equals_ignore_case("certificate") || auth.equals_ignore_case("cert") || auth.equals_ignore_case("pubkey")) certificate_ = true;
  else {
    fail(TunnelError::Configuration, "L2TP/IPsec authenticates with \"psk\" or \"certificate\"");
    return false;
  }
  const char* why = nullptr;
  const StringView ike = s.get(ipsec::keys::kIke).trimmed(), esp = s.get(ipsec::keys::kEsp).trimmed();
  if (ike.empty()) default_ikev1_proposals(&ike_proposals_);
  else if (!parse_proposals(ike, ProposalKind::Ike, &ike_proposals_, &why, true)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  if (esp.empty()) default_ikev1_esp_proposals(&esp_proposals_);
  else if (!parse_proposals(esp, ProposalKind::Esp, &esp_proposals_, &why, true)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  for (uint32_t i = 0; i < esp_proposals_.count && pfs_group_ == DhGroup::None; ++i)
    if (esp_proposals_.items[i].group_count) pfs_group_ = esp_proposals_.items[i].groups[0];
  // (IKEv1's groups: MODP-1024/1536/2048/3072/4096 and ECP-256/384/521. Curve25519 and Curve448 have no IKEv1 group description: RFC 8031
  // defines them for IKEv2 only.)
  if (pfs_group_ == DhGroup::Curve25519 || pfs_group_ == DhGroup::Curve448) {
    fail(TunnelError::Configuration, pfs_group_ == DhGroup::Curve25519 ? "Curve25519 is not defined for IKEv1 (RFC 8031 is IKEv2 only); choose ECP or MODP for PFS"
                                                                         : "Curve448 is not defined for IKEv1 (RFC 8031 is IKEv2 only); choose ECP or MODP for PFS");
    return false;
  }
  const StringView local = s.get(ipsec::keys::kLocalId).trimmed(), remote = s.get(vpn::keys::kRemoteId).trimmed();
  if (!local.empty() && !parse_identity(local, &local_id_)) {
    fail(TunnelError::Configuration, "the local identity cannot be read");
    return false;
  }
  if (!remote.empty() && !parse_identity(remote, &remote_id_)) {
    fail(TunnelError::Configuration, "the remote identity cannot be read");
    return false;
  }
  server_name_ = remote.empty() || remote_id_.type == kIdDerAsn1Dn || remote_id_.type == kIdKeyId || remote_id_.type == kIdRfc822 ? env_.server_name : remote;
  ca_pem_ = s.get(vpn::keys::kCaCertificate);
  force_encap_ = s.get_bool(ipsec::keys::kForceEncap, false);
  fragmentation_ = s.get_bool(ipsec::keys::kFragmentation, true);
  nat_port_ = static_cast<uint16_t>(s.get_uint(ipsec::keys::kNatTPort, 4500, 65535));
  if (nat_port_ == 0) nat_port_ = 4500;
  keepalive_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kNatKeepalive, 20, 3600) * 1000);
  dpd_delay_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kDpdDelay, 30, 86400) * 1000);
  dpd_timeout_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kDpdTimeout, 150, 86400) * 1000);
  if (dpd_timeout_ms_ < 1000) dpd_timeout_ms_ = 1000;
  retransmit_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kRetransmitTimeout, 2000, 60000));
  if (retransmit_ms_ < 100) retransmit_ms_ = 100;
  retransmit_tries_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kRetransmitTries, 5, 20));
  ike_life_s_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kIkeRekeyTime, 28800, 86400 * 30));
  esp_life_s_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kEspRekeyTime, 3600, 86400 * 30));
  replay_window_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kReplayWindow, 128, kMaxReplayWindow));
  fragment_size_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kFragmentSize, 1280, 1500));
  if (fragment_size_ < 576) fragment_size_ = 576;
  return true;
}

bool L2tpIpsecChannel::load_secrets() {
  String text(alloc_);
  auto wipe_text = [](String& t) { wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(t.c_str())), t.size())); };
  if (!certificate_) {
    if (!env_.secrets || !env_.secrets->secret(secrets::kPresharedKey, &text)) {
      fail(TunnelError::Cancelled, "no pre-shared key was given");
      return false;
    }
    const bool ok = decode_psk(text.view(), &psk_);
    wipe_text(text);
    if (!ok) {
      fail(TunnelError::Configuration, "the pre-shared key cannot be read");
      return false;
    }
    return true;
  }
  if (local_certs_.add_pem(env_.profile->settings.get(vpn::keys::kClientCertificate)) == 0) {
    fail(TunnelError::Configuration, "the client certificate cannot be read");
    return false;
  }
  if (!env_.secrets || !env_.secrets->secret(secrets::kPrivateKey, &text)) {
    fail(TunnelError::Cancelled, "no private key was given");
    return false;
  }
  LocalKey::Status st = key_.load(text.view(), StringView());
  if (st == LocalKey::Status::NeedsPassword) {
    String pass(alloc_);
    if (!env_.secrets->secret(secrets::kKeyPassword, &pass)) {
      wipe_text(text);
      fail(TunnelError::Cancelled, "the private key's password was not given");
      return false;
    }
    st = key_.load(text.view(), pass.view());
    wipe_text(pass);
  }
  wipe_text(text);
  if (st != LocalKey::Status::Ok) {
    fail(st == LocalKey::Status::NoMemory ? TunnelError::Internal : TunnelError::Configuration,
         st == LocalKey::Status::WrongPassword ? "the private key's password is wrong"
         : st == LocalKey::Status::Unsupported ? "the private key's type is not supported (RSA or ECDSA)"
                                                 : "the private key cannot be read");
    return false;
  }
  if (key_.kind() == LocalKey::Kind::EcP521) {
    // (ECDSA-521 is defined for IKEv1 by RFC 4754 too, but no L2TP/IPsec server takes it; it is offered all the same.)
  }
  crypto::Certificate mine;
  if (crypto::parse_certificate(local_certs_.at(0), &mine) != crypto::CertStatus::Ok) {
    fail(TunnelError::Configuration, "the client certificate cannot be read");
    return false;
  }
  if (local_id_.empty() && !local_id_.set(kIdDerAsn1Dn, mine.subject)) {
    fail(TunnelError::Configuration, "the client certificate's subject is too long for an identity");
    return false;
  }
  return true;
}

uint16_t L2tpIpsecChannel::auth_method() const {
  if (!certificate_) return ikev1::kAuthPsk;
  switch (key_.kind()) {
    case LocalKey::Kind::EcP256: return ikev1::kAuthEcdsa256;
    case LocalKey::Kind::EcP384: return ikev1::kAuthEcdsa384;
    case LocalKey::Kind::EcP521: return ikev1::kAuthEcdsa521;
    default: return kAuthRsaSig;
  }
}

bool L2tpIpsecChannel::start() {
  if (started_) return false;
  started_ = true;
  if (!env_.allocator || !env_.transport || !env_.profile || !env_.random) {
    fail(TunnelError::Internal, "the channel was given an incomplete environment");
    return false;
  }
  if (!configure() || !load_secrets()) return false;
  if (!queue_.put_zeros(uint64_t{kQueueSlots} * kSlotBytes)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  if (!transport_.open(*env_.transport, env_.server_address, 500, nat_port_, false)) {
    fail(TunnelError::Internal, "no UDP sockets for IKE");
    return false;
  }
  if (!transport_.raw_esp()) force_encap_ = true;
  if (local_id_.empty()) local_id_ = identity_from_address(transport_.local_address());
  last_received_ms_ = env_.transport->now_ms();
  Line l;
  l << "L2TP/IPsec: IKEv1 Main Mode with " << env_.server_name << " (" << (certificate_ ? "certificate" : "pre-shared key") << ")";
  log(l.view());
  quick_after_main_ = true;
  return begin_main_mode();
}

uint32_t L2tpIpsecChannel::random32() {
  uint8_t b[4] = {};
  if (!env_.random->fill(ByteView(b))) [[unlikely]] return 0x5a5a5a5au;
  return get32(b);
}

uint64_t L2tpIpsecChannel::jittered_90(uint64_t seconds) const {
  // 90 % of the lifetime, less up to another 5 % at random, so both ends do not renew at the same moment.
  uint8_t b[2] = {};
  (void)env_.random->fill(ByteView(b));
  const uint64_t ms = seconds * 1000;
  return ms * 9 / 10 - (ms / 20) * get16(b) / 65535;
}

uint32_t L2tpIpsecChannel::max_datagram() const {
  // ESP AES-CBC with HMAC-SHA-512 (the largest overhead) until one is agreed, in UDP on the NAT-T port.
  const uint32_t packet = transport_.max_esp_packet() ? transport_.max_esp_packet() : 1472;
  const uint32_t overhead = current_ ? current_->out.max_overhead() : 8 + 16 + 17 + 32;
  const uint32_t room = packet > overhead + 8 + 8 ? packet - overhead - 8 - 8 : 0;   // (UDP-in-ESP header; NAT-T header headroom)
  return room;
}

// ---------------------------------------------------------------- sending

bool L2tpIpsecChannel::emit(ConstByteView message, ByteBuffer* store, uint32_t* lengths, uint32_t* count) {
  store->clear();
  *count = 0;
  if (message.size() <= transport_.max_ike_message()) {
    lengths[0] = static_cast<uint32_t>(message.size());
    *count = 1;
    return store->append(message);
  }
  if (!server_fragmentation_) {
    fail(TunnelError::Protocol, "an IKE message is too large for one datagram and the server does not take IKE fragments");
    return false;
  }
  const uint32_t overhead = (env_.server_address.v6 ? 40 : 20) + 8 + (transport_.encapsulated() ? 4 : 0);
  uint32_t limit = fragment_size_ > overhead ? fragment_size_ - overhead : 0;
  if (limit > transport_.max_ike_message()) limit = transport_.max_ike_message();
  if (!fragment(message, fragment_id_++, limit, store, lengths, count)) {
    fail(TunnelError::Protocol, "an IKE message could not be fragmented");
    return false;
  }
  return true;
}

bool L2tpIpsecChannel::send_message(ConstByteView message, bool request, Pending kind) {
  ByteBuffer& store = request ? pending_bytes_ : response_bytes_;
  uint32_t* lengths = request ? pending_lengths_ : response_lengths_;
  uint32_t& count = request ? pending_count_ : response_count_;
  if (!emit(message, &store, lengths, &count)) return false;
  uint64_t at = 0;
  for (uint32_t i = 0; i < count; ++i) {
    (void)transport_.send_ike(store.view().subview(at, lengths[i]));
    at += lengths[i];
  }
  last_sent_ms_ = env_.transport->now_ms();
  if (request) {
    pending_ = kind;
    pending_tries_ = 0;
    pending_next_ms_ = last_sent_ms_ + retransmit_ms_;
  }
  return true;
}

// [HASH(prf(SKEYID_a, M-ID | extra | rest))] followed by the chain `rest` (whose first payload is `first`).
bool L2tpIpsecChannel::hashed(const Isakmp& sa, uint32_t message_id, ConstByteView extra, uint8_t first, ConstByteView rest, ByteBuffer* out, uint8_t* first_out) {
  uint8_t mid[4];
  put32(mid, message_id);
  uint8_t hash[crypto::kMaxHashSize];
  hash_parts(sa.keys, ConstByteView(sa.keys.skeyid_a, sa.keys.prf_bytes), ConstByteView(mid), extra, rest, {}, hash);
  out->clear();
  uint8_t head[4] = {first, 0, 0, 0};
  put16(head + 2, 4 + sa.keys.prf_bytes);
  *first_out = kPayloadHash;
  return out->append(ConstByteView(head)) && out->append(ConstByteView(hash, sa.keys.prf_bytes)) && out->append(rest);
}

// The first payload must be HASH = prf(SKEYID_a, M-ID | extra | everything after it); *rest_at and *rest_end bound that part in `plain`.
bool L2tpIpsecChannel::check_hash(const Isakmp& sa, uint32_t message_id, ConstByteView extra, const Payloads& p, ConstByteView plain, uint64_t* rest_at,
                                  uint64_t* rest_end) {
  if (p.count == 0 || p.items[0].type != kPayloadHash || p.items[0].body.size() != sa.keys.prf_bytes) return false;
  const Payload& last = p.items[p.count - 1];
  *rest_at = static_cast<uint64_t>(p.items[0].whole.data() - plain.data()) + p.items[0].whole.size();
  *rest_end = static_cast<uint64_t>(last.whole.data() - plain.data()) + last.whole.size();
  uint8_t mid[4];
  put32(mid, message_id);
  uint8_t expected[crypto::kMaxHashSize];
  hash_parts(sa.keys, ConstByteView(sa.keys.skeyid_a, sa.keys.prf_bytes), ConstByteView(mid), extra, plain.subview(*rest_at, *rest_end - *rest_at), {}, expected);
  return crypto::equal_constant_time(expected, p.items[0].body.data(), sa.keys.prf_bytes);
}

// ---------------------------------------------------------------- Main Mode

bool L2tpIpsecChannel::begin_main_mode() {
  UniquePointer<Isakmp> sa = UniquePointer<Isakmp>::make(alloc_, alloc_);
  if (!sa) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  uint8_t c[8];
  if (!env_.random->fill(ByteView(c)) || !env_.random->fill(ByteView(sa->ni))) {
    fail(TunnelError::Internal, "no random numbers");
    return false;
  }
  sa->cookie_i = (uint64_t{get32(c)} << 32) | get32(c + 4);
  if (!sa->cookie_i) sa->cookie_i = 1;
  if (!build_phase1_sa(ike_proposals_, auth_method(), ike_life_s_, &sa->sai)) {
    fail(TunnelError::Configuration, "the IKE proposals have nothing IKEv1 can offer (AES-CBC or 3DES, SHA-1/2, MODP or ECP groups; Curve25519 and Curve448 are not defined for IKEv1)");
    return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = chain.add(kPayloadSa, sa->sai.view()) && chain.add(kPayloadVendor, ConstByteView(kVendorNatTRfc3947)) &&
            chain.add(kPayloadVendor, ConstByteView(kVendorNatTDraft03)) && chain.add(kPayloadVendor, ConstByteView(kVendorNatTDraft02n)) &&
            chain.add(kPayloadVendor, ConstByteView(kVendorNatTDraft02)) && chain.add(kPayloadVendor, ConstByteView(kVendorDpd));
  if (fragmentation_) ok = ok && chain.add(kPayloadVendor, ConstByteView(kVendorFragmentation));
  Header h;
  h.cookie_i = sa->cookie_i;
  h.exchange = kExchangeMain;
  ByteBuffer message(alloc_);
  if (!ok || !seal(h, chain.first(), build_.view(), nullptr, nullptr, &message)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  sa->stage = 1;
  handshake_ = util::move(sa);
  return send_message(message.view(), true, Pending::Main1);
}

void L2tpIpsecChannel::nat_hash(const Isakmp& sa, const IpAddress& a, uint16_t port, uint8_t* out) const {
  // NAT-D = HASH(CKY-I | CKY-R | IP | Port) with the negotiated hash (RFC 3947 3.2).
  uint8_t input[8 + 8 + 16 + 2];
  put64(input, sa.cookie_i);
  put64(input + 8, sa.cookie_r);
  const uint32_t n = a.v6 ? 16 : 4;
  ByteView(input).subview(16, n).copy_from(a.v6 ? ConstByteView(a.ipv6.bytes) : ConstByteView(a.ipv4.octets));
  put16(input + 16 + n, port);
  crypto::hash(prf_hash(sa.suite.prf), ConstByteView(input, 18 + n), out);
}

bool L2tpIpsecChannel::send_main2(Isakmp& sa) {
  if (!sa.dh.generate(sa.suite.group, *env_.random)) {
    fail(TunnelError::Internal, "no Diffie-Hellman key");
    return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = chain.add(kPayloadKe, sa.dh.public_value()) && chain.add(kPayloadNonce, ConstByteView(sa.ni)) && add_cert_request(chain) &&
            add_nat_d(sa, natt_, chain);
  Header h;
  h.cookie_i = sa.cookie_i;
  h.cookie_r = sa.cookie_r;
  h.exchange = kExchangeMain;
  ByteBuffer message(alloc_);
  if (!ok || !seal(h, chain.first(), build_.view(), nullptr, nullptr, &message)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  sa.stage = 2;
  return send_message(message.view(), true, Pending::Main2);
}

bool L2tpIpsecChannel::id_payload(ByteBuffer* out) const {
  out->clear();
  const uint8_t head[4] = {local_id_.type, 0, 0, 0};   // (phase 1: protocol and port 0, RFC 2407 4.6.2)
  return out->append(ConstByteView(head)) && out->append(local_id_.view());
}

bool L2tpIpsecChannel::send_main3(Isakmp& sa) {
  if (!id_payload(&body2_)) return false;
  uint8_t hash_i[crypto::kMaxHashSize];
  main_hash(sa, true, body2_.view(), hash_i);
  uint8_t cookies[16];
  put64(cookies, sa.cookie_i);
  put64(cookies + 8, sa.cookie_r);
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = chain.add(kPayloadId, body2_.view());
  if (!add_proof(sa, ConstByteView(hash_i, sa.keys.prf_bytes), chain)) return false;
  if (initial_contact_) {
    uint8_t n[12 + 16] = {0, 0, 0, 1, kProtocolIsakmp, 16, 0, 0};
    put16(n + 6, kNotifyInitialContact);
    ByteView(n).subview(8, 16).copy_from(ConstByteView(cookies));
    ok = ok && chain.add(kPayloadNotify, ConstByteView(n, 8 + 16));
  }
  Header h;
  h.cookie_i = sa.cookie_i;
  h.cookie_r = sa.cookie_r;
  h.exchange = kExchangeMain;
  ByteBuffer message(alloc_);
  if (!ok || !seal(h, chain.first(), build_.view(), &sa.keys, sa.iv, &message)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  sa.stage = 3;
  return send_message(message.view(), true, Pending::Main3);
}

void L2tpIpsecChannel::handle_main(Isakmp& sa, ConstByteView message, const Header& h) {
  if (!sa.initiator) {
    responder_main(sa, message, h);
    return;
  }
  if (sa.stage == 1) {
    if (pending_ != Pending::Main1 || h.cookie_r == 0 || (h.flags & kFlagEncryption)) return;
    Payloads p;
    if (!parse_chain(h.next_payload, message.subview(kHeaderBytes, h.length - kHeaderBytes), &p)) return;
    const Payload* sap = p.find(kPayloadSa);
    SaIn in;
    if (!sap || !parse_sa(sap->body, true, &in) || in.count != 1 || in.items[0].protocol != kProtocolIsakmp || in.items[0].count != 1 ||
        !phase1_acceptable(ike_proposals_, auth_method(), in.items[0].transforms[0])) {
      fail(TunnelError::Protocol, "the server chose a Main Mode proposal that was not offered");
      return;
    }
    const Transform& t = in.items[0].transforms[0];
    sa.suite.encryption = t.encryption;
    sa.suite.key_bits = t.key_bits;
    sa.suite.prf = t.prf;
    sa.suite.group = t.group;
    const uint64_t life = t.life_seconds && t.life_seconds < ike_life_s_ ? t.life_seconds : ike_life_s_;
    const uint64_t now = env_.transport->now_ms();
    sa.renew_ms = life ? now + jittered_90(life) : 0;
    sa.expire_ms = life ? now + life * 1000 : 0;
    sa.cookie_r = h.cookie_r;
    natt_ = 0;
    server_dpd_ = server_fragmentation_ = false;
    for (uint32_t i = 0; i < p.count; ++i) {
      if (p.items[i].type != kPayloadVendor) continue;
      const ConstByteView v = p.items[i].body;
      if (v.equals(ConstByteView(kVendorNatTRfc3947))) natt_ = 1;
      else if ((v.equals(ConstByteView(kVendorNatTDraft03)) || v.equals(ConstByteView(kVendorNatTDraft02n)) || v.equals(ConstByteView(kVendorNatTDraft02))) &&
               natt_ == 0)
        natt_ = 2;
      else if (v.equals(ConstByteView(kVendorDpd))) server_dpd_ = true;
      else if (v.size() >= 16 && v.first(16).equals(ConstByteView(kVendorFragmentation))) server_fragmentation_ = fragmentation_;
    }
    if (force_encap_ && !natt_) {
      fail(TunnelError::Unsupported, "ESP must be UDP-encapsulated here, but the server does not do NAT traversal");
      return;
    }
    Line l;
    l << "L2TP/IPsec: Main Mode " << encryption_name(t.encryption, t.key_bits) << ", " << prf_name(t.prf) << ", " << dh_name(t.group);
    if (natt_) l << (natt_ == 1 ? "; NAT-T (RFC 3947)" : "; NAT-T (draft)");
    if (server_dpd_) l << "; DPD";
    log(l.view());
    (void)send_main2(sa);
    return;
  }
  if (sa.stage == 2) {
    if (pending_ != Pending::Main2 || h.cookie_r != sa.cookie_r || (h.flags & kFlagEncryption)) return;
    Payloads p;
    if (!parse_chain(h.next_payload, message.subview(kHeaderBytes, h.length - kHeaderBytes), &p)) return;
    const Payload* ke = p.find(kPayloadKe);
    const Payload* nonce = p.find(kPayloadNonce);
    if (!ke || !nonce || nonce->body.size() < 8 || nonce->body.size() > 256 || ke->body.size() != dh_public_bytes(sa.suite.group)) {
      fail(TunnelError::Protocol, "the server's key exchange or nonce is malformed");
      return;
    }
    uint8_t shared[kMaxDhSharedBytes];
    const uint32_t shared_bytes = dh_shared_bytes(sa.suite.group);
    if (!sa.dh.shared_secret(ke->body, ByteView(shared).first(shared_bytes))) {
      fail(TunnelError::Protocol, "the server's Diffie-Hellman value is invalid");
      return;
    }
    sa.gxr_bytes = static_cast<uint32_t>(ke->body.size());
    ByteView(sa.gxr).first(sa.gxr_bytes).copy_from(ke->body);
    sa.nr_bytes = static_cast<uint32_t>(nonce->body.size());
    ByteView(sa.nr).first(sa.nr_bytes).copy_from(nonce->body);
    // NAT detection: the server's first NAT-D is this end's address as it saw it; the others its own.
    local_nat_ = remote_nat_ = false;
    bool nat = false;
    if (natt_) {
      const uint8_t type = natt_ == 1 ? kPayloadNatD : kPayloadNatDDraft;
      const uint32_t n = crypto::hash_size(prf_hash(sa.suite.prf));
      uint8_t mine[crypto::kMaxHashSize], theirs[crypto::kMaxHashSize];
      nat_hash(sa, transport_.local_address(), transport_.local_ike_port(), mine);
      nat_hash(sa, env_.server_address, transport_.server_ike_port(), theirs);
      const uint32_t count = p.count_of(type);
      if (count >= 2) {
        local_nat_ = !p.find(type, 0)->body.equals(ConstByteView(mine, n));
        bool server_ok = false;
        for (uint32_t i = 1; i < count; ++i) server_ok |= p.find(type, i)->body.equals(ConstByteView(theirs, n));
        remote_nat_ = !server_ok;
        nat = local_nat_ || remote_nat_ || force_encap_;
      } else if (force_encap_) {
        fail(TunnelError::Unsupported, "ESP must be UDP-encapsulated here, but the server sent no NAT detection");
        return;
      }
    }
    if (!nat && !transport_.raw_esp()) {
      fail(TunnelError::Unsupported, "ESP must be UDP-encapsulated here, but the server does not do NAT traversal");
      return;
    }
    const bool derived = derive_phase1(sa.suite, certificate_ ? ConstByteView() : psk_.view(), ConstByteView(sa.ni), ConstByteView(sa.nr, sa.nr_bytes),
                                       ConstByteView(shared, shared_bytes), sa.dh.public_value(), ConstByteView(sa.gxr, sa.gxr_bytes), sa.cookie_i, sa.cookie_r,
                                       &sa.keys, sa.iv);
    wipe_bytes(ByteView(shared));
    if (!derived) {
      fail(TunnelError::Internal, "the phase 1 keys could not be made");
      return;
    }
    if (nat) {
      transport_.switch_to_nat_t();
      Line l;
      l << "L2TP/IPsec: " << (local_nat_ ? "behind a NAT" : remote_nat_ ? "the server is behind a NAT" : "UDP encapsulation forced") << "; moving to port ";
      l.num(nat_port_);
      log(l.view());
    }
    (void)send_main3(sa);
    return;
  }
  if (sa.stage == 3) {
    if (pending_ != Pending::Main3 || h.cookie_r != sa.cookie_r || !(h.flags & kFlagEncryption)) return;
    uint8_t iv[16];
    ByteView(iv).copy_from(ConstByteView(sa.iv));
    if (!open(message, sa.keys, iv, &plain_)) return;
    Payloads p;
    if (!parse_chain(h.next_payload, plain_.view(), &p) || !p.find(kPayloadId)) {
      // (A different pre-shared key decrypts to noise.)
      fail(certificate_ ? TunnelError::Protocol : TunnelError::Authentication,
           certificate_ ? "the server's last Main Mode message is malformed" : "the server's last Main Mode message does not decrypt: the pre-shared keys differ");
      return;
    }
    ByteView(sa.iv).copy_from(ConstByteView(iv));
    (void)finish_main(sa, p);
  }
}

// The prf of RFC 2409 5 over a Main Mode, from either end's view:
//   HASH_I = prf(SKEYID, g^xi | g^xr | CKY-I | CKY-R | SAi_b | IDii_b)   HASH_R = prf(SKEYID, g^xr | g^xi | CKY-R | CKY-I | SAi_b | IDir_b)
void L2tpIpsecChannel::main_hash(const Isakmp& sa, bool of_initiator, ConstByteView id_body, uint8_t* out) const {
  const ConstByteView ours = sa.dh.public_value(), theirs(sa.gxr, sa.gxr_bytes);
  const ConstByteView gxi = sa.initiator ? ours : theirs, gxr = sa.initiator ? theirs : ours;
  const ConstByteView first = of_initiator ? gxi : gxr, second = of_initiator ? gxr : gxi;
  uint8_t gx[1024];
  ByteView(gx).first(first.size()).copy_from(first);
  ByteView(gx).subview(first.size(), second.size()).copy_from(second);
  uint8_t cookies[16];
  put64(cookies, of_initiator ? sa.cookie_i : sa.cookie_r);
  put64(cookies + 8, of_initiator ? sa.cookie_r : sa.cookie_i);
  hash_parts(sa.keys, ConstByteView(sa.keys.skeyid, sa.keys.prf_bytes), ConstByteView(gx, first.size() + second.size()), ConstByteView(cookies), sa.sai.view(),
             id_body, out);
}

// This end's proof after its ID: the certificates and a signature of `hash`, or `hash` itself (pre-shared key).
bool L2tpIpsecChannel::add_proof(const Isakmp&, ConstByteView hash, ChainBuilder& chain) {
  if (!certificate_) return chain.add(kPayloadHash, hash);
  for (uint32_t i = 0; i < local_certs_.count(); ++i) {
    const uint8_t encoding = kCertX509Signature;
    if (!chain.add2(kPayloadCert, ConstByteView(&encoding, 1), local_certs_.at(i))) [[unlikely]] return false;
  }
  ByteBuffer signature(alloc_);
  if (!key_.sign_raw(hash, *env_.random, &signature)) [[unlikely]] {
    fail(TunnelError::Configuration, "the Main Mode signature could not be made with the private key");
    return false;
  }
  return chain.add(kPayloadSig, signature.view());
}

// Checks the server's Main Mode proof: its ID against the one configured, then HASH or its certificate chain and SIG, over HASH_I when the
// server started the exchange (`of_initiator`), else HASH_R. TunnelError::None, or the error with its reason in *why.
TunnelError L2tpIpsecChannel::check_server_proof(const Isakmp& sa, const Payloads& p, bool of_initiator, Line* why) {
  const Payload* id = p.find(kPayloadId);
  if (!id || id->body.size() < 4) [[unlikely]] {
    *why << "the server's identity is malformed";
    return TunnelError::Protocol;
  }
  const uint8_t id_type = id->body[0];
  const ConstByteView id_data = id->body.subview(4);
  if (!remote_id_.empty() && !identity_matches(remote_id_, id_type, id_data)) [[unlikely]] {
    char shown[160];
    format_identity(id_type, id_data, ArrayView<char>(shown, sizeof shown));
    *why << "the server's identity is " << StringView(shown) << ", not the one configured";
    return TunnelError::ServerIdentity;
  }
  uint8_t expected[crypto::kMaxHashSize];
  main_hash(sa, of_initiator, id->body, expected);
  if (!certificate_) {
    const Payload* hash = p.find(kPayloadHash);
    if (!hash || hash->body.size() != sa.keys.prf_bytes || !crypto::equal_constant_time(expected, hash->body.data(), sa.keys.prf_bytes)) [[unlikely]] {
      *why << "the server's Main Mode hash is wrong: the pre-shared keys differ";
      return TunnelError::Authentication;
    }
    log("L2TP/IPsec: the server proved the pre-shared key");
    return TunnelError::None;
  }
  server_certs_.clear();
  for (uint32_t i = 0; i < p.count; ++i)
    if (p.items[i].type == kPayloadCert && p.items[i].body.size() > 1 && p.items[i].body[0] == kCertX509Signature)
      if (!server_certs_.add(p.items[i].body.subview(1))) break;
  const Payload* sig = p.find(kPayloadSig);
  if (!sig) [[unlikely]] {
    *why << "the server's Main Mode message has no signature";
    return TunnelError::Protocol;
  }
  Line key;
  key << "l2tp-ipsec:" << env_.server_name;
  const char* reason = "";
  const TunnelError e = check_server_chain(env_, ca_pem_, server_certs_, server_name_, key.view(), &server_leaf_, &reason);
  if (e != TunnelError::None) [[unlikely]] {
    *why << "the server's certificate was refused: " << reason;
    return e;
  }
  if (id_type == kIdDerAsn1Dn && remote_id_.empty()) {
    Identity subject;
    if (!subject.set(kIdDerAsn1Dn, server_leaf_.subject) || !identity_matches(subject, id_type, id_data)) [[unlikely]] {
      *why << "the server's identity is not its certificate's subject";
      return TunnelError::ServerIdentity;
    }
  }
  if (!verify_ikev1_signature(server_leaf_, ConstByteView(expected, sa.keys.prf_bytes), sig->body)) [[unlikely]] {
    *why << "the server's Main Mode signature does not verify with its certificate";
    return TunnelError::ServerIdentity;
  }
  log("L2TP/IPsec: the server's certificate and signature were accepted");
  return TunnelError::None;
}

bool L2tpIpsecChannel::finish_main(Isakmp& sa, const Payloads& p) {
  Line why;
  const TunnelError e = check_server_proof(sa, p, false, &why);
  if (e != TunnelError::None) [[unlikely]] {
    fail(e, why.view());
    return false;
  }
  ByteView(sa.keys.last_block).first(sa.keys.block).copy_from(ConstByteView(sa.iv, sa.keys.block));
  sa.stage = 4;
  sa.dh.wipe();
  pending_ = Pending::None;
  initial_contact_ = false;
  adopt_isakmp(true);
  log("L2TP/IPsec: Main Mode done");
  if (quick_after_main_ || want_quick_) {
    const bool rekey = current_ != nullptr;
    quick_after_main_ = want_quick_ = false;
    return begin_quick(rekey);
  }
  return true;
}

// The new phase 1 SA (handshake_) takes over from the current one. This end deletes the old one when it started the new exchange; when the
// server did, the server deletes it (RFC 2409 leaves that to the end that renews), and it is kept until then for the server's last
// messages on it.
void L2tpIpsecChannel::adopt_isakmp(bool delete_previous) {
  UniquePointer<Isakmp> previous = util::move(isakmp_);
  isakmp_ = util::move(handshake_);
  old_isakmp_ = UniquePointer<Isakmp>();
  if (!previous || !previous->established()) return;
  if (delete_previous) (void)send_delete_isakmp(*previous);
  else old_isakmp_ = util::move(previous);
}

bool L2tpIpsecChannel::add_cert_request(ChainBuilder& chain) {
  if (!certificate_) return true;
  // CR: the profile's CA by its subject, or any.
  body_.clear();
  bool ok = body_.put8(kCertX509Signature);
  CertificateSet cas(alloc_);
  crypto::Certificate ca;
  if (cas.add_pem(ca_pem_) && crypto::parse_certificate(cas.at(0), &ca) == crypto::CertStatus::Ok) ok = ok && body_.append(ca.subject);
  return ok && chain.add(kPayloadCertReq, body_.view());
}

// NAT-D (RFC 3947 3.2): first the other end's address and port as this end sends to them, then this end's own.
bool L2tpIpsecChannel::add_nat_d(const Isakmp& sa, uint8_t natt, ChainBuilder& chain) {
  if (!natt) return true;
  const uint8_t type = natt == 1 ? kPayloadNatD : kPayloadNatDDraft;
  const uint32_t n = prf_bytes(sa.suite.prf) == 0 ? 0 : crypto::hash_size(prf_hash(sa.suite.prf));
  uint8_t remote[crypto::kMaxHashSize], local[crypto::kMaxHashSize];
  nat_hash(sa, env_.server_address, transport_.server_ike_port(), remote);
  nat_hash(sa, transport_.local_address(), transport_.local_ike_port(), local);
  // (force_encap: a local hash that cannot match, so the server believes in a NAT and encapsulates.)
  if (force_encap_ && !env_.random->fill(ByteView(local, n))) [[unlikely]] return false;
  return chain.add(type, ConstByteView(remote, n)) && chain.add(type, ConstByteView(local, n));
}

void L2tpIpsecChannel::drop_responder(StringView why) {
  Line l;
  l << "L2TP/IPsec: the server's new Main Mode was refused: " << why << "; the current IKE SA stays";
  log(l.view());
  handshake_ = UniquePointer<Isakmp>();
}

// MM1 of a Main Mode the server starts (to renew phase 1): answered only while connected and while this end is not renewing phase 1
// itself (the server then retries, or takes this end's).
void L2tpIpsecChannel::answer_main1(ConstByteView message, const Header& h) {
  if (state_ != State::Ready || closing_ || !isakmp_ || !isakmp_->established() || h.cookie_i == 0) return;
  if (handshake_ && handshake_->initiator) return;
  Payloads p;
  if (!parse_chain(h.next_payload, message.subview(kHeaderBytes, h.length - kHeaderBytes), &p)) return;
  const Payload* sap = p.find(kPayloadSa);
  SaIn in;
  if (!sap || !parse_sa(sap->body, true, &in)) return;
  const ProposalIn* proposal = nullptr;
  const Transform* chosen = nullptr;
  for (uint32_t i = 0; i < in.count && !chosen; ++i) {
    if (in.items[i].protocol != kProtocolIsakmp) continue;
    for (uint32_t k = 0; k < in.items[i].count && !chosen; ++k)
      if (phase1_acceptable(ike_proposals_, auth_method(), in.items[i].transforms[k])) {
        proposal = &in.items[i];
        chosen = &in.items[i].transforms[k];
      }
  }
  if (!chosen) {
    log("L2TP/IPsec: the server started a Main Mode with no proposal this end takes; not answered");
    return;
  }
  UniquePointer<Isakmp> sa = UniquePointer<Isakmp>::make(alloc_, alloc_);
  if (!sa) [[unlikely]] return;
  sa->initiator = false;
  sa->cookie_i = h.cookie_i;
  uint8_t c[8];
  if (!env_.random->fill(ByteView(c)) || !env_.random->fill(ByteView(sa->ni))) [[unlikely]] return;
  sa->cookie_r = (uint64_t{get32(c)} << 32) | get32(c + 4);
  if (!sa->cookie_r) sa->cookie_r = 1;
  if (!sa->sai.append(sap->body)) [[unlikely]] return;
  sa->suite.encryption = chosen->encryption;
  sa->suite.key_bits = chosen->key_bits;
  sa->suite.prf = chosen->prf;
  sa->suite.group = chosen->group;
  const uint64_t now = env_.transport->now_ms();
  const uint64_t life = chosen->life_seconds && chosen->life_seconds < ike_life_s_ ? chosen->life_seconds : ike_life_s_;
  // (The server renews it again; this end only does when the server has not, a little before it ends.)
  sa->renew_ms = life ? now + life * 1000 * 19 / 20 : 0;
  sa->expire_ms = life ? now + life * 1000 : 0;
  sa->deadline_ms = now + dpd_timeout_ms_;
  // The vendor IDs to answer with: the NAT traversal the server offered (RFC 3947 before the drafts), DPD, fragmentation.
  const uint8_t* natt_vendor = nullptr;
  bool fragmentation = false;
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadVendor) continue;
    const ConstByteView v = p.items[i].body;
    if (v.equals(ConstByteView(kVendorNatTRfc3947))) {
      sa->natt = 1;
      natt_vendor = kVendorNatTRfc3947;
    } else if (sa->natt != 1) {
      const uint8_t* const drafts[] = {kVendorNatTDraft03, kVendorNatTDraft02n, kVendorNatTDraft02};
      for (const uint8_t* draft : drafts)
        if (v.equals(ConstByteView(draft, 16)) && !natt_vendor) {
          sa->natt = 2;
          natt_vendor = draft;
        }
    }
    if (v.size() >= 16 && v.first(16).equals(ConstByteView(kVendorFragmentation))) fragmentation = fragmentation_;
  }
  if (transport_.encapsulated() && !sa->natt) {
    log("L2TP/IPsec: the server started a Main Mode without NAT traversal while ESP is UDP-encapsulated; not answered");
    return;
  }
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = build_phase1_sa(ike_proposals_, auth_method(), 0, &body_, chosen, proposal->number) && chain.add(kPayloadSa, body_.view());
  if (natt_vendor) ok = ok && chain.add(kPayloadVendor, ConstByteView(natt_vendor, 16));
  ok = ok && chain.add(kPayloadVendor, ConstByteView(kVendorDpd));
  if (fragmentation) ok = ok && chain.add(kPayloadVendor, ConstByteView(kVendorFragmentation));
  Header out;
  out.cookie_i = sa->cookie_i;
  out.cookie_r = sa->cookie_r;
  out.exchange = kExchangeMain;
  ByteBuffer reply(alloc_);
  if (!ok || !seal(out, chain.first(), build_.view(), nullptr, nullptr, &reply)) [[unlikely]] return;
  sa->stage = 11;
  handshake_ = util::move(sa);
  Line l;
  l << "L2TP/IPsec: the server is renewing the IKE SA: Main Mode " << encryption_name(chosen->encryption, chosen->key_bits) << ", " << prf_name(chosen->prf)
    << ", " << dh_name(chosen->group);
  log(l.view());
  (void)send_message(reply.view(), false, Pending::None);
}

// MM3 and MM5 of a Main Mode the server started.
void L2tpIpsecChannel::responder_main(Isakmp& sa, ConstByteView message, const Header& h) {
  if (h.cookie_r != sa.cookie_r) return;
  if (sa.stage == 11) {
    // MM3: KE, Ni, [CR], NAT-D. Answered with MM4: KE, Nr, [CR], NAT-D; the keys follow.
    if (h.flags & kFlagEncryption) return;
    Payloads p;
    if (!parse_chain(h.next_payload, message.subview(kHeaderBytes, h.length - kHeaderBytes), &p)) return;
    const Payload* ke = p.find(kPayloadKe);
    const Payload* nonce = p.find(kPayloadNonce);
    if (!ke || !nonce || nonce->body.size() < 8 || nonce->body.size() > 256 || ke->body.size() != dh_public_bytes(sa.suite.group)) [[unlikely]] {
      drop_responder("its key exchange or nonce is malformed");
      return;
    }
    if (!sa.dh.generate(sa.suite.group, *env_.random)) [[unlikely]] return;
    uint8_t shared[kMaxDhSharedBytes];
    const uint32_t shared_bytes = dh_shared_bytes(sa.suite.group);
    if (!sa.dh.shared_secret(ke->body, ByteView(shared).first(shared_bytes))) [[unlikely]] {
      drop_responder("its Diffie-Hellman value is invalid");
      return;
    }
    sa.gxr_bytes = static_cast<uint32_t>(ke->body.size());
    ByteView(sa.gxr).first(sa.gxr_bytes).copy_from(ke->body);
    sa.nr_bytes = static_cast<uint32_t>(nonce->body.size());
    ByteView(sa.nr).first(sa.nr_bytes).copy_from(nonce->body);
    // (The server is the initiator: its nonce and value come first.)
    const bool derived = derive_phase1(sa.suite, certificate_ ? ConstByteView() : psk_.view(), ConstByteView(sa.nr, sa.nr_bytes), ConstByteView(sa.ni),
                                       ConstByteView(shared, shared_bytes), ConstByteView(sa.gxr, sa.gxr_bytes), sa.dh.public_value(), sa.cookie_i, sa.cookie_r,
                                       &sa.keys, sa.iv);
    wipe_bytes(ByteView(shared));
    if (!derived) [[unlikely]] {
      fail(TunnelError::Internal, "the phase 1 keys could not be made");
      return;
    }
    if (sa.natt) {
      // The server's NAT-D: first this end's address as the server sends to it. A NAT that comes or goes now is only logged: ESP keeps the
      // encapsulation the connection started with.
      const uint8_t type = sa.natt == 1 ? kPayloadNatD : kPayloadNatDDraft;
      uint8_t mine[crypto::kMaxHashSize];
      nat_hash(sa, transport_.local_address(), transport_.local_ike_port(), mine);
      const Payload* first = p.find(type, 0);
      const bool nat = !first || !first->body.equals(ConstByteView(mine, crypto::hash_size(prf_hash(sa.suite.prf))));
      if (nat != (local_nat_ || force_encap_) && transport_.encapsulated() != nat) log("L2TP/IPsec: the NAT detection of the new Main Mode differs; ESP stays as it is");
    }
    build_.clear();
    ChainBuilder chain(build_);
    const bool ok = chain.add(kPayloadKe, sa.dh.public_value()) && chain.add(kPayloadNonce, ConstByteView(sa.ni)) && add_cert_request(chain) &&
                    add_nat_d(sa, sa.natt, chain);
    Header out;
    out.cookie_i = sa.cookie_i;
    out.cookie_r = sa.cookie_r;
    out.exchange = kExchangeMain;
    ByteBuffer reply(alloc_);
    if (!ok || !seal(out, chain.first(), build_.view(), nullptr, nullptr, &reply)) [[unlikely]] return;
    sa.stage = 12;
    (void)send_message(reply.view(), false, Pending::None);
    return;
  }
  if (sa.stage != 12 || !(h.flags & kFlagEncryption)) return;
  // MM5: IDii, [CERT], HASH_I or SIG_I, [N]. Answered with MM6: IDir, [CERT], HASH_R or SIG_R.
  uint8_t iv[16];
  ByteView(iv).copy_from(ConstByteView(sa.iv));
  if (!open(message, sa.keys, iv, &plain_)) return;
  Payloads p;
  if (!parse_chain(h.next_payload, plain_.view(), &p) || !p.find(kPayloadId)) {
    drop_responder(certificate_ ? "its MM5 is malformed" : "its MM5 does not decrypt: the pre-shared keys differ");
    return;
  }
  Line why;
  const TunnelError e = check_server_proof(sa, p, true, &why);
  if (e != TunnelError::None) {
    drop_responder(why.view());
    return;
  }
  ByteView(sa.iv).copy_from(ConstByteView(iv));
  if (!id_payload(&body2_)) [[unlikely]] return;
  uint8_t hash_r[crypto::kMaxHashSize];
  main_hash(sa, false, body2_.view(), hash_r);
  build_.clear();
  ChainBuilder chain(build_);
  if (!chain.add(kPayloadId, body2_.view()) || !add_proof(sa, ConstByteView(hash_r, sa.keys.prf_bytes), chain)) [[unlikely]] return;
  Header out;
  out.cookie_i = sa.cookie_i;
  out.cookie_r = sa.cookie_r;
  out.exchange = kExchangeMain;
  ByteBuffer reply(alloc_);
  if (!seal(out, chain.first(), build_.view(), &sa.keys, sa.iv, &reply)) [[unlikely]] return;
  (void)send_message(reply.view(), false, Pending::None);
  // (The IVs of later exchanges come from MM6's last block, RFC 2409 appendix B.)
  ByteView(sa.keys.last_block).first(sa.keys.block).copy_from(ConstByteView(sa.iv, sa.keys.block));
  sa.stage = 4;
  sa.dh.wipe();
  natt_ = sa.natt;
  adopt_isakmp(false);
  log("L2TP/IPsec: the server renewed the IKE SA");
}

// ---------------------------------------------------------------- Quick Mode

bool L2tpIpsecChannel::build_quick_ids(ByteBuffer*, ChainBuilder& chain, bool nat_oa) {
  // IDci: this end's address, UDP 1701; IDcr: the server's, UDP 1701 (RFC 3193 4).
  const IpAddress local = transport_.local_address(), &server = env_.server_address;
  uint8_t idci[4 + 16] = {static_cast<uint8_t>(local.v6 ? kIdIpv6 : kIdIpv4), 17, 0, 0};
  put16(idci + 2, kL2tpPort);
  const uint32_t ln = local.v6 ? 16 : 4;
  ByteView(idci).subview(4, ln).copy_from(local.v6 ? ConstByteView(local.ipv6.bytes) : ConstByteView(local.ipv4.octets));
  uint8_t idcr[4 + 16] = {static_cast<uint8_t>(server.v6 ? kIdIpv6 : kIdIpv4), 17, 0, 0};
  put16(idcr + 2, kL2tpPort);
  const uint32_t sn = server.v6 ? 16 : 4;
  ByteView(idcr).subview(4, sn).copy_from(server.v6 ? ConstByteView(server.ipv6.bytes) : ConstByteView(server.ipv4.octets));
  bool ok = chain.add(kPayloadId, ConstByteView(idci, 4 + ln)) && chain.add(kPayloadId, ConstByteView(idcr, 4 + sn));
  if (nat_oa) {
    // NAT-OAi and NAT-OAr: the addresses as this end sees them (RFC 3947 5.2), for transport mode's checksums.
    const uint8_t type = natt_ == 1 ? kPayloadNatOa : kPayloadNatOaDraft;
    uint8_t oai[4 + 16] = {static_cast<uint8_t>(local.v6 ? kIdIpv6 : kIdIpv4), 0, 0, 0};
    ByteView(oai).subview(4, ln).copy_from(ConstByteView(idci + 4, ln));
    uint8_t oar[4 + 16] = {static_cast<uint8_t>(server.v6 ? kIdIpv6 : kIdIpv4), 0, 0, 0};
    ByteView(oar).subview(4, sn).copy_from(ConstByteView(idcr + 4, sn));
    ok = ok && chain.add(type, ConstByteView(oai, 4 + ln)) && chain.add(type, ConstByteView(oar, 4 + sn));
  }
  return ok;
}

bool L2tpIpsecChannel::begin_quick(bool rekey) {
  if (!isakmp_ || !isakmp_->established()) {
    want_quick_ = true;
    return true;
  }
  Isakmp& sa = *isakmp_;
  qm_.reset();
  qm_.active = true;
  qm_.initiator = true;
  qm_.rekey = rekey;
  qm_.message_id = random32() | 1;
  qm_.our_spi = random32();
  while (qm_.our_spi < 256 || find_in(qm_.our_spi)) qm_.our_spi = random32();
  qm_.ni_bytes = kNonceBytes;
  if (!env_.random->fill(ByteView(qm_.ni).first(kNonceBytes))) {
    fail(TunnelError::Internal, "no random numbers");
    return false;
  }
  if (pfs_group_ != DhGroup::None && !qm_.dh.generate(pfs_group_, *env_.random)) {
    fail(TunnelError::Internal, "no Diffie-Hellman key");
    return false;
  }
  const uint16_t encap = transport_.encapsulated() ? (natt_ == 1 ? kEncapUdpTransport : kEncapUdpTransportDraft) : kEncapTransport;
  body2_.clear();
  ChainBuilder chain(body2_);
  bool ok = build_phase2_sa(esp_proposals_, qm_.our_spi, encap, pfs_group_, esp_life_s_, &body_) && chain.add(kPayloadSa, body_.view()) &&
            chain.add(kPayloadNonce, ConstByteView(qm_.ni, qm_.ni_bytes));
  if (pfs_group_ != DhGroup::None) ok = ok && chain.add(kPayloadKe, qm_.dh.public_value());
  ok = ok && build_quick_ids(&body2_, chain, transport_.encapsulated() && natt_);
  uint8_t first = 0;
  if (!ok || !hashed(sa, qm_.message_id, {}, chain.first(), body2_.view(), &build_, &first)) {
    fail(TunnelError::Configuration, "the ESP proposals have nothing IKEv1 can offer (AES-GCM, or AES-CBC or 3DES with SHA-1/2)");
    return false;
  }
  phase2_iv(sa.keys, qm_.message_id, qm_.iv);
  Header h;
  h.cookie_i = sa.cookie_i;
  h.cookie_r = sa.cookie_r;
  h.exchange = kExchangeQuick;
  h.message_id = qm_.message_id;
  ByteBuffer message(alloc_);
  if (!seal(h, first, build_.view(), &sa.keys, qm_.iv, &message)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return send_message(message.view(), true, Pending::Quick);
}

void L2tpIpsecChannel::handle_quick(Isakmp& sa, ConstByteView message, const Header& h) {
  if (!(h.flags & kFlagEncryption) || h.message_id == 0) return;
  const bool ours = qm_.active && h.message_id == qm_.message_id;
  uint8_t iv[16];
  if (ours) ByteView(iv).copy_from(ConstByteView(qm_.iv));
  else phase2_iv(sa.keys, h.message_id, iv);
  if (!open(message, sa.keys, iv, &plain_)) return;
  Payloads p;
  if (!parse_chain(h.next_payload, plain_.view(), &p)) return;
  if (ours && qm_.initiator) {
    // QR1: HASH(2) = prf(SKEYID_a, M-ID | Ni_b | rest)
    uint64_t at = 0, end = 0;
    if (pending_ != Pending::Quick || !check_hash(sa, h.message_id, ConstByteView(qm_.ni, qm_.ni_bytes), p, plain_.view(), &at, &end)) return;
    ByteView(qm_.iv).copy_from(ConstByteView(iv));
    quick_response(sa, h, p, at, end);
  } else if (ours) {
    quick_final(sa, h, p);
  } else {
    // The server starts one: HASH(1) = prf(SKEYID_a, M-ID | rest)
    uint64_t at = 0, end = 0;
    if (!check_hash(sa, h.message_id, {}, p, plain_.view(), &at, &end)) return;
    if (qm_.active && qm_.initiator) {
      // (Both ends rekeying at once: this end's own Quick Mode goes on; the server's is answered too, and whichever SA comes last wins.)
    }
    qm_.reset();
    qm_.active = true;
    qm_.initiator = false;
    qm_.message_id = h.message_id;
    ByteView(qm_.iv).copy_from(ConstByteView(iv));
    quick_request(sa, h, p, at, end);
  }
}

void L2tpIpsecChannel::quick_response(Isakmp& sa, const Header& h, const Payloads& p, uint64_t, uint64_t) {
  const Payload* sap = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  SaIn in;
  if (!sap || !nonce || nonce->body.size() < 8 || nonce->body.size() > 256 || !parse_sa(sap->body, false, &in) || in.count != 1 ||
      in.items[0].protocol != kProtocolEsp || in.items[0].spi_bytes != 4 || in.items[0].count != 1 || !phase2_acceptable(esp_proposals_, in.items[0].transforms[0])) {
    fail(TunnelError::Protocol, "the server chose an ESP proposal that was not offered");
    return;
  }
  const Transform& t = in.items[0].transforms[0];
  const bool udp = t.encapsulation == kEncapUdpTransport || t.encapsulation == kEncapUdpTransportDraft;
  if ((t.encapsulation != kEncapTransport && !udp) || udp != transport_.encapsulated() || t.group != pfs_group_) {
    fail(TunnelError::Protocol, "the server answered with another encapsulation mode or PFS group than asked");
    return;
  }
  qm_.chosen = t;
  qm_.their_spi = get32(in.items[0].spi);
  qm_.nr_bytes = static_cast<uint32_t>(nonce->body.size());
  ByteView(qm_.nr).first(qm_.nr_bytes).copy_from(nonce->body);
  if (pfs_group_ != DhGroup::None) {
    qm_.shared_bytes = dh_shared_bytes(pfs_group_);
    if (!ke || !qm_.dh.shared_secret(ke->body, ByteView(qm_.shared).first(qm_.shared_bytes))) {
      fail(TunnelError::Protocol, "the server's Quick Mode key exchange is invalid");
      return;
    }
  }
  uint32_t life = esp_life_s_;
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify || p.items[i].body.size() < 8) continue;
    const ConstByteView n = p.items[i].body;
    const uint16_t type = static_cast<uint16_t>(get16(n.data() + 6));
    if (type != kNotifyResponderLifetime || n.size() < 8u + n[5]) continue;
    const uint32_t stated = responder_lifetime(n.subview(8 + n[5]), false);
    if (stated && stated < life) life = stated;
  }
  if (t.life_seconds && t.life_seconds < life) life = t.life_seconds;
  // QM2: HASH(3) = prf(SKEYID_a, 0 | M-ID | Ni_b | Nr_b)
  uint8_t zero_mid[5] = {0};
  put32(zero_mid + 1, h.message_id);
  uint8_t hash3[crypto::kMaxHashSize];
  hash_parts(sa.keys, ConstByteView(sa.keys.skeyid_a, sa.keys.prf_bytes), ConstByteView(zero_mid), ConstByteView(qm_.ni, qm_.ni_bytes),
             ConstByteView(qm_.nr, qm_.nr_bytes), {}, hash3);
  build_.clear();
  ChainBuilder chain(build_);
  Header out = h;
  out.flags = 0;
  ByteBuffer message(alloc_);
  if (!chain.add(kPayloadHash, ConstByteView(hash3, sa.keys.prf_bytes)) || !seal(out, chain.first(), build_.view(), &sa.keys, qm_.iv, &message)) {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  pending_ = Pending::None;
  (void)send_message(message.view(), false, Pending::None);   // (sent again if the server repeats its answer)
  Child* child = install(sa, qm_);
  if (!child) {
    fail(TunnelError::Internal, "the ESP keys could not be made");
    return;
  }
  const uint64_t now = env_.transport->now_ms();
  child->rekey_ms = life ? now + jittered_90(life) : 0;
  child->expire_ms = life ? now + uint64_t{life} * 1000 : 0;
  Child* previous = current_;
  current_ = child;
  if (previous && previous != child) {
    previous->retire_ms = now + 5000;
    (void)send_delete_esp(sa, previous->in.spi());
  }
  qm_.wipe();
  Line l;
  l << "L2TP/IPsec: ESP SA " << (previous ? "rekeyed" : "established") << " in transport mode; in 0x";
  l.hex(child->in.spi(), 8) << " out 0x";
  l.hex(child->out.spi(), 8) << ", " << encryption_name(child->suite.encryption, child->suite.key_bits);
  if (!is_aead(child->suite.encryption)) l << "/" << integrity_name(child->suite.integrity);
  if (transport_.encapsulated()) l << ", UDP-encapsulated";
  if (pfs_group_ != DhGroup::None) l << ", PFS " << dh_name(pfs_group_);
  l << ", lifetime ";
  l.num(life) << " s";
  log(l.view());
  Line d;
  d << "IKEv1 " << encryption_name(sa.suite.encryption, sa.suite.key_bits) << "; ESP " << encryption_name(child->suite.encryption, child->suite.key_bits);
  if (!is_aead(child->suite.encryption)) d << "/" << integrity_name(child->suite.integrity);
  if (transport_.encapsulated()) d << ", NAT-T";
  const StringView dv = d.view();
  const uint64_t n = dv.size() < sizeof description_ - 1 ? dv.size() : sizeof description_ - 1;
  ArrayView<char>(description_, sizeof description_).first(n).copy_from(dv.chars().first(n));
  description_[n] = 0;
  if (state_ == State::Connecting) state_ = State::Ready;
}

void L2tpIpsecChannel::quick_request(Isakmp& sa, const Header& h, const Payloads& p, uint64_t, uint64_t) {
  const Payload* sap = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  SaIn in;
  auto refuse = [&](uint16_t type) {
    qm_.wipe();
    uint8_t spi[4] = {};
    (void)send_notify(sa, type, ConstByteView(spi, 0));
  };
  if (!sap || !nonce || nonce->body.size() < 8 || nonce->body.size() > 256 || !parse_sa(sap->body, false, &in)) {
    refuse(kNotifyPayloadMalformed);
    return;
  }
  // The IDs, when present, must be the L2TP pair (the server's UDP 1701 and this end's).
  if (p.count_of(kPayloadId) != 0 && p.count_of(kPayloadId) != 2) {
    refuse(kNotifyInvalidIdInformation);
    return;
  }
  for (uint32_t i = 0; i < p.count_of(kPayloadId); ++i) {
    const ConstByteView id = p.find(kPayloadId, i)->body;
    if (id.size() < 4 || (id[1] != 17 && id[1] != 0) || (get16(id.data() + 2) != kL2tpPort && get16(id.data() + 2) != 0)) {
      refuse(kNotifyInvalidIdInformation);
      return;
    }
  }
  const ProposalIn* chosen_proposal = nullptr;
  const Transform* chosen = nullptr;
  for (uint32_t i = 0; i < in.count && !chosen; ++i) {
    const ProposalIn& pr = in.items[i];
    if (pr.protocol != kProtocolEsp || pr.spi_bytes != 4) continue;
    for (uint32_t k = 0; k < pr.count && !chosen; ++k) {
      const Transform& t = pr.transforms[k];
      const bool udp = t.encapsulation == kEncapUdpTransport || t.encapsulation == kEncapUdpTransportDraft;
      if (!phase2_acceptable(esp_proposals_, t) || (t.encapsulation != kEncapTransport && !udp) || udp != transport_.encapsulated()) continue;
      if (t.group != DhGroup::None && (!ke || t.group == DhGroup::Curve25519 || t.group == DhGroup::Curve448)) continue;
      chosen_proposal = &pr;
      chosen = &t;
    }
  }
  if (!chosen) {
    refuse(kNotifyNoProposalChosen);
    return;
  }
  qm_.chosen = *chosen;
  qm_.their_spi = get32(chosen_proposal->spi);
  qm_.our_spi = random32();
  while (qm_.our_spi < 256 || find_in(qm_.our_spi)) qm_.our_spi = random32();
  qm_.ni_bytes = static_cast<uint32_t>(nonce->body.size());
  ByteView(qm_.ni).first(qm_.ni_bytes).copy_from(nonce->body);
  qm_.nr_bytes = kNonceBytes;
  if (!env_.random->fill(ByteView(qm_.nr).first(kNonceBytes))) return;
  if (chosen->group != DhGroup::None) {
    qm_.shared_bytes = dh_shared_bytes(chosen->group);
    if (!qm_.dh.generate(chosen->group, *env_.random) || !qm_.dh.shared_secret(ke->body, ByteView(qm_.shared).first(qm_.shared_bytes))) {
      refuse(kNotifyInvalidKeyInformation);
      return;
    }
  }
  // QR1: HASH(2), SA (the chosen transform, this end's SPI), Nr, [KE], [the IDs as received]
  body2_.clear();
  ChainBuilder chain(body2_);
  bool ok = build_phase2_sa(esp_proposals_, qm_.our_spi, chosen->encapsulation, chosen->group, chosen->life_seconds, &body_, chosen, chosen_proposal->number) &&
            chain.add(kPayloadSa, body_.view()) && chain.add(kPayloadNonce, ConstByteView(qm_.nr, qm_.nr_bytes));
  if (chosen->group != DhGroup::None) ok = ok && chain.add(kPayloadKe, qm_.dh.public_value());
  for (uint32_t i = 0; i < p.count_of(kPayloadId); ++i) ok = ok && chain.add(kPayloadId, p.find(kPayloadId, i)->body);
  uint8_t first = 0;
  if (!ok || !hashed(sa, h.message_id, ConstByteView(qm_.ni, qm_.ni_bytes), chain.first(), body2_.view(), &build_, &first)) return;
  Header out = h;
  out.flags = 0;
  ByteBuffer message(alloc_);
  if (!seal(out, first, build_.view(), &sa.keys, qm_.iv, &message)) return;
  (void)send_message(message.view(), false, Pending::None);
}

void L2tpIpsecChannel::quick_final(Isakmp& sa, const Header& h, const Payloads& p) {
  // QM2 from the server: HASH(3) = prf(SKEYID_a, 0 | M-ID | Ni_b | Nr_b)
  if (p.count < 1 || p.items[0].type != kPayloadHash || p.items[0].body.size() != sa.keys.prf_bytes) return;
  uint8_t zero_mid[5] = {0};
  put32(zero_mid + 1, h.message_id);
  uint8_t expected[crypto::kMaxHashSize];
  hash_parts(sa.keys, ConstByteView(sa.keys.skeyid_a, sa.keys.prf_bytes), ConstByteView(zero_mid), ConstByteView(qm_.ni, qm_.ni_bytes),
             ConstByteView(qm_.nr, qm_.nr_bytes), {}, expected);
  if (!crypto::equal_constant_time(expected, p.items[0].body.data(), sa.keys.prf_bytes)) return;
  Child* child = install(sa, qm_);
  qm_.wipe();
  if (!child) {
    fail(TunnelError::Internal, "the ESP keys could not be made");
    return;
  }
  const uint64_t now = env_.transport->now_ms();
  const uint32_t life = qm_.chosen.life_seconds ? qm_.chosen.life_seconds : esp_life_s_;
  // (The server rekeys this one itself; this end renews it a little later, should the server not.)
  child->rekey_ms = life ? now + uint64_t{life} * 1000 * 19 / 20 : 0;
  child->expire_ms = life ? now + uint64_t{life} * 1000 : 0;
  Child* previous = current_;
  current_ = child;
  if (previous && previous != child) previous->retire_ms = now + 30000;   // (the server deletes it; this is the fallback)
  Line l;
  l << "L2TP/IPsec: the server rekeyed the ESP SA; in 0x";
  l.hex(child->in.spi(), 8) << " out 0x";
  l.hex(child->out.spi(), 8);
  log(l.view());
  if (state_ == State::Connecting) state_ = State::Ready;
}

Child* L2tpIpsecChannel::install(const Isakmp& sa, const QuickMode& q) {
  Suite suite;
  suite.encryption = q.chosen.encryption;
  suite.key_bits = q.chosen.key_bits;
  suite.integrity = q.chosen.integrity;
  suite.group = q.chosen.group;
  const uint32_t encr = encryption_key_bytes(suite.encryption, suite.key_bits), integ = integrity_key_bytes(suite.integrity);
  uint8_t in_keys[64 + 64], out_keys[64 + 64];
  if (encr + integ > sizeof in_keys) [[unlikely]] return nullptr;
  // KEYMAT for each direction uses the SPI of the SA it keys (the receiver's): this end's for inbound, the server's for outbound. The
  // nonces are in Quick Mode order: the initiator's first.
  const ConstByteView ni(q.ni, q.ni_bytes), nr(q.nr, q.nr_bytes), shared(q.shared, q.shared_bytes);
  if (!derive_keymat(sa.keys, shared, kProtocolEsp, q.our_spi, ni, nr, ByteView(in_keys).first(encr + integ)) ||
      !derive_keymat(sa.keys, shared, kProtocolEsp, q.their_spi, ni, nr, ByteView(out_keys).first(encr + integ))) [[unlikely]] {
    wipe_bytes(ByteView(in_keys));
    wipe_bytes(ByteView(out_keys));
    return nullptr;
  }
  UniquePointer<Child>* slot = nullptr;
  for (UniquePointer<Child>& c : children_)
    if (!c) {
      slot = &c;
      break;
    }
  if (!slot)
    for (UniquePointer<Child>& c : children_)
      if (c.get() != current_) {
        remove(c.get());
        slot = &c;
        break;
      }
  bool ok = slot != nullptr;
  if (ok) {
    *slot = UniquePointer<Child>::make(alloc_);
    ok = static_cast<bool>(*slot);
  }
  Child* child = ok ? slot->get() : nullptr;
  if (child) {
    child->suite = suite;
    ok = child->in.init(suite, q.our_spi, ConstByteView(in_keys, encr), ConstByteView(in_keys + encr, integ), replay_window_) &&
         child->out.init(suite, q.their_spi, ConstByteView(out_keys, encr), ConstByteView(out_keys + encr, integ), 0);
  }
  wipe_bytes(ByteView(in_keys));
  wipe_bytes(ByteView(out_keys));
  if (!ok) [[unlikely]] {
    if (child) remove(child);
    return nullptr;
  }
  return child;
}

Child* L2tpIpsecChannel::find_in(uint32_t spi) {
  for (UniquePointer<Child>& c : children_)
    if (c && c->in.spi() == spi) return c.get();
  return nullptr;
}

Child* L2tpIpsecChannel::find_out(uint32_t spi) {
  for (UniquePointer<Child>& c : children_)
    if (c && c->out.spi() == spi) return c.get();
  return nullptr;
}

void L2tpIpsecChannel::remove(Child* child) {
  for (UniquePointer<Child>& c : children_)
    if (c && c.get() == child) {
      if (current_ == child) current_ = nullptr;
      c->in.wipe();
      c->out.wipe();
      c = UniquePointer<Child>();
    }
}

// ---------------------------------------------------------------- Informational

bool L2tpIpsecChannel::send_informational(Isakmp& sa, uint8_t type, ConstByteView body) {
  if (!sa.established()) return false;
  const uint32_t mid = random32() | 1;
  body2_.clear();
  ChainBuilder chain(body2_);
  uint8_t first = 0;
  if (!chain.add(type, body) || !hashed(sa, mid, {}, chain.first(), body2_.view(), &build_, &first)) return false;
  uint8_t iv[16];
  phase2_iv(sa.keys, mid, iv);
  Header h;
  h.cookie_i = sa.cookie_i;
  h.cookie_r = sa.cookie_r;
  h.exchange = kExchangeInformational;
  h.message_id = mid;
  ByteBuffer message(alloc_);
  if (!seal(h, first, build_.view(), &sa.keys, iv, &message)) return false;
  ByteBuffer store(alloc_);
  uint32_t lengths[kMaxFragments];
  uint32_t count = 0;
  if (!emit(message.view(), &store, lengths, &count)) return false;
  uint64_t at = 0;
  for (uint32_t i = 0; i < count; ++i) {
    (void)transport_.send_ike(store.view().subview(at, lengths[i]));
    at += lengths[i];
  }
  last_sent_ms_ = env_.transport->now_ms();
  return true;
}

bool L2tpIpsecChannel::send_notify(Isakmp& sa, uint16_t type, ConstByteView data) {
  // DOI, protocol ISAKMP, SPI = the cookies, type, data.
  uint8_t n[8 + 16 + 4] = {0, 0, 0, 1, kProtocolIsakmp, 16, 0, 0};
  put16(n + 6, type);
  put64(n + 8, sa.cookie_i);
  put64(n + 16, sa.cookie_r);
  if (data.size() > 4) return false;
  ByteView(n).subview(24, data.size()).copy_from(data);
  return send_informational(sa, kPayloadNotify, ConstByteView(n, 24 + data.size()));
}

bool L2tpIpsecChannel::send_delete_esp(Isakmp& sa, uint32_t inbound_spi) {
  uint8_t d[12 + 4] = {0, 0, 0, 1, kProtocolEsp, 4, 0, 1};
  put32(d + 8, inbound_spi);
  return send_informational(sa, kPayloadDelete, ConstByteView(d, 12));
}

bool L2tpIpsecChannel::send_delete_isakmp(Isakmp& sa) {
  uint8_t d[8 + 16] = {0, 0, 0, 1, kProtocolIsakmp, 16, 0, 1};
  put64(d + 8, sa.cookie_i);
  put64(d + 16, sa.cookie_r);
  return send_informational(sa, kPayloadDelete, ConstByteView(d));
}

void L2tpIpsecChannel::handle_informational(Isakmp& sa, ConstByteView message, const Header& h) {
  if (!sa.initiator && !sa.established()) {
    // (An error about a Main Mode the server started: that one is given up; the connection goes on with the current IKE SA.)
    drop_responder("the server sent an error during it");
    return;
  }
  if (!(h.flags & kFlagEncryption)) {
    // An error in the clear: only believed while Main Mode is under way (there are no keys to protect it yet).
    if (sa.established()) return;
    Payloads p;
    if (!parse_chain(h.next_payload, message.subview(kHeaderBytes, h.length - kHeaderBytes), &p)) return;
    const Payload* n = p.find(kPayloadNotify);
    if (!n || n->body.size() < 8) return;
    const uint16_t type = static_cast<uint16_t>(get16(n->body.data() + 6));
    if (type >= 8192) return;
    Line l;
    l << "the server refused Main Mode: " << notify_name(type);
    const bool auth = type == kNotifyAuthenticationFailed || type == kNotifyInvalidHashInformation || type == kNotifyInvalidSignature ||
                      type == kNotifyInvalidKeyInformation || type == kNotifyPayloadMalformed || type == kNotifyInvalidIdInformation;
    fail(type == kNotifyNoProposalChosen ? TunnelError::Unsupported : auth && sa.stage >= 3 ? TunnelError::Authentication : TunnelError::Protocol, l.view());
    return;
  }
  if (!sa.established()) {
    // (Encrypted before Main Mode is done: an error about the last message, protected with the new keys and its own IV.)
    if (sa.stage < 3) return;
  }
  if (!sa.established()) ByteView(sa.keys.last_block).first(sa.keys.block).copy_from(ConstByteView(sa.iv, sa.keys.block));
  uint8_t iv[16];
  phase2_iv(sa.keys, h.message_id, iv);
  if (!open(message, sa.keys, iv, &plain_)) return;
  Payloads p;
  uint64_t at = 0, end = 0;
  if (!parse_chain(h.next_payload, plain_.view(), &p) || !check_hash(sa, h.message_id, {}, p, plain_.view(), &at, &end)) {
    if (!sa.established()) fail(TunnelError::Authentication, "the server refused Main Mode (the pre-shared keys differ)");
    return;
  }
  last_received_ms_ = env_.transport->now_ms();
  for (uint32_t i = 1; i < p.count; ++i) {
    const Payload& item = p.items[i];
    if (item.type == kPayloadNotify && item.body.size() >= 8) {
      const ConstByteView n = item.body;
      const uint8_t spi_bytes = n[5];
      const uint16_t type = static_cast<uint16_t>(get16(n.data() + 6));
      if (n.size() < 8u + spi_bytes) continue;
      const ConstByteView data = n.subview(8 + spi_bytes);
      if (type == kNotifyRUThere && data.size() == 4) {
        (void)send_notify(sa, kNotifyRUThereAck, data);
      } else if (type == kNotifyRUThereAck && data.size() == 4) {
        if (dpd_outstanding_ && get32(data.data()) == sa.dpd_sequence) dpd_outstanding_ = false;
      } else if (type == kNotifyResponderLifetime) {
        // A shorter lifetime than this end proposed (RFC 2407 4.6.3.1), for the ISAKMP SA or an ESP SA (by its SPI, either direction).
        const bool phase1 = n[4] == kProtocolIsakmp;
        const uint32_t seconds = responder_lifetime(data, phase1);
        const uint64_t now = env_.transport->now_ms(), end = now + uint64_t{seconds} * 1000;
        if (seconds && phase1 && sa.established() && (!sa.expire_ms || end < sa.expire_ms)) {
          sa.renew_ms = now + jittered_90(seconds);
          sa.expire_ms = end;
          Line l;
          l << "L2TP/IPsec: the server shortened the IKE SA's lifetime to ";
          l.num(seconds) << " s";
          log(l.view());
        } else if (seconds && n[4] == kProtocolEsp && spi_bytes == 4) {
          const uint32_t spi = get32(n.data() + 8);
          Child* c = find_out(spi);
          if (!c) c = find_in(spi);
          if (c && (!c->expire_ms || end < c->expire_ms)) {
            c->rekey_ms = now + jittered_90(seconds);
            c->expire_ms = end;
          }
        }
      } else if (type < 8192) {
        Line l;
        l << "the server refused " << (pending_ == Pending::Quick ? "Quick Mode" : sa.established() ? "a request" : "Main Mode") << ": " << notify_name(type);
        if (!sa.established()) {
          fail(TunnelError::Authentication, l.view());
          return;
        }
        if (pending_ == Pending::Quick) {
          fail(type == kNotifyNoProposalChosen ? TunnelError::Unsupported : TunnelError::Protocol, l.view());
          return;
        }
        log(l.view());
      }
    } else if (item.type == kPayloadDelete && item.body.size() >= 8) {
      ByteReader r(item.body);
      (void)r.be32();
      const uint8_t protocol = r.u8(), spi_bytes = r.u8();
      const uint16_t count = r.be16();
      if (protocol == kProtocolIsakmp && spi_bytes == 16) {
        // The SPI is the cookie pair of the SA deleted: the one the message came under, or (after a renewal) the one it replaces.
        const ConstByteView cookies = r.take(16);
        if (!r.ok()) return;
        const uint64_t ci = (uint64_t{get32(cookies.data())} << 32) | get32(cookies.data() + 4);
        const uint64_t cr = (uint64_t{get32(cookies.data() + 8)} << 32) | get32(cookies.data() + 12);
        auto named = [&](const UniquePointer<Isakmp>& s) { return s && s->cookie_i == ci && s->cookie_r == cr; };
        if (named(old_isakmp_)) {
          old_isakmp_ = UniquePointer<Isakmp>();
          log("L2TP/IPsec: the server deleted the IKE SA it renewed");
        } else if (named(isakmp_)) {
          log("L2TP/IPsec: the server deleted the IKE SA; starting a new one");
          isakmp_ = UniquePointer<Isakmp>();
          if (current_ && !handshake_ && !closing_) (void)begin_main_mode();
        }
        return;
      }
      if (protocol != kProtocolEsp || spi_bytes != 4) continue;
      for (uint32_t k = 0; k < count; ++k) {
        const uint32_t spi = r.be32();
        if (!r.ok()) break;
        if (Child* c = find_out(spi)) remove(c);
      }
      if (!current_) {
        for (UniquePointer<Child>& c : children_)
          if (c && !c->retire_ms) current_ = c.get();
        if (!current_ && !closing_ && state_ == State::Ready) {
          log("L2TP/IPsec: the server deleted the ESP SA; the connection is over");
          state_ = State::Closed;
          transport_.close();
          return;
        }
      }
    }
  }
}

// ---------------------------------------------------------------- receiving

void L2tpIpsecChannel::handle_datagram(ConstByteView message) {
  Header h;
  if (!parse_header(message, &h)) return;
  if (h.next_payload == kPayloadFragment) {
    const int r = assembly_.add(message, &joined_);
    if (r != 1) return;
    ByteBuffer whole(alloc_);
    if (!whole.append(joined_.view())) return;
    if (!parse_header(whole.view(), &h) || h.next_payload == kPayloadFragment) return;
    handle_datagram(whole.view());
    return;
  }
  // A message seen just before comes again when the server missed the answer: send it again, without touching the CBC state.
  uint8_t digest[20];
  crypto::hash(crypto::HashKind::Sha1, message.first(h.length), digest);
  if (have_last_in_ && ConstByteView(digest).equals(ConstByteView(last_in_))) {
    uint64_t at = 0;
    for (uint32_t i = 0; i < response_count_; ++i) {
      (void)transport_.send_ike(response_bytes_.view().subview(at, response_lengths_[i]));
      at += response_lengths_[i];
    }
    return;
  }
  Isakmp* sa = nullptr;
  if (handshake_ && h.cookie_i == handshake_->cookie_i && (handshake_->stage == 1 || h.cookie_r == handshake_->cookie_r)) sa = handshake_.get();
  else if (isakmp_ && h.cookie_i == isakmp_->cookie_i && h.cookie_r == isakmp_->cookie_r) sa = isakmp_.get();
  else if (old_isakmp_ && h.cookie_i == old_isakmp_->cookie_i && h.cookie_r == old_isakmp_->cookie_r) sa = old_isakmp_.get();
  const bool new_main = !sa && h.exchange == kExchangeMain && h.cookie_r == 0 && !(h.flags & kFlagEncryption);
  if (!sa && !new_main) return;
  const uint32_t before = response_count_;
  response_count_ = 0;
  const ConstByteView m = message.first(h.length);
  if (new_main) {
    answer_main1(m, h);
  } else if (h.exchange == kExchangeMain) {
    if (sa == handshake_.get()) handle_main(*sa, m, h);
  } else if (h.exchange == kExchangeQuick) {
    if (sa->established()) handle_quick(*sa, m, h);
  } else if (h.exchange == kExchangeInformational) {
    handle_informational(*sa, m, h);
  }
  if (response_count_) {
    ByteView(last_in_).copy_from(ConstByteView(digest));
    have_last_in_ = true;
  } else {
    response_count_ = before;
  }
  if (h.exchange != kExchangeInformational) last_received_ms_ = env_.transport->now_ms();
}

void L2tpIpsecChannel::handle_esp(ConstByteView packet) {
  if (packet.size() > sizeof esp_buffer_) return;
  ByteView p = ByteView(esp_buffer_).first(packet.size());
  p.copy_from(packet);
  Child* c = find_in(EspSa::spi_of(packet));
  if (!c) return;
  uint8_t next = 0;
  ConstByteView payload;
  if (c->in.open(p, &next, &payload) != EspSa::Opened::Ok) return;
  last_received_ms_ = env_.transport->now_ms();
  if (next != kNextHeaderUdp) return;   // (dummy packets, next header 59, and anything not UDP)
  // UDP: the server's port 1701 (or another, RFC 3193 allows the server to answer from one) to this end's 1701. The checksum is not
  // checked: ESP authenticated the datagram, and behind a NAT it was computed over addresses this end never sees (RFC 3948 3.1.2).
  ByteReader r(payload);
  (void)r.be16();
  const uint16_t destination = r.be16(), length = r.be16();
  (void)r.be16();
  if (!r.ok() || destination != kL2tpPort || length < 8 || length > payload.size()) return;
  const ConstByteView data = payload.subview(8, length - 8u);
  if (queue_count_ >= kQueueSlots || data.size() > kSlotBytes) return;
  const uint32_t slot = (queue_head_ + queue_count_) % kQueueSlots;
  queue_.writable_view().subview(uint64_t{slot} * kSlotBytes, data.size()).copy_from(data);
  queue_lengths_[slot] = static_cast<uint32_t>(data.size());
  ++queue_count_;
}

bool L2tpIpsecChannel::receive(ByteView buffer, uint32_t* length) {
  if (queue_count_ == 0) return false;
  const uint32_t slot = queue_head_;
  const uint32_t n = queue_lengths_[slot];
  queue_head_ = (queue_head_ + 1) % kQueueSlots;
  --queue_count_;
  if (n > buffer.size()) return false;
  buffer.first(n).copy_from(queue_.view().subview(uint64_t{slot} * kSlotBytes, n));
  *length = n;
  return true;
}

bool L2tpIpsecChannel::send(ConstByteView datagram) {
  if (state_ != State::Ready || !current_ || closing_ || datagram.size() > max_datagram()) return false;
  uint8_t udp[2048];
  if (datagram.size() + 8 > sizeof udp) return false;
  put16(udp, kL2tpPort);
  put16(udp + 2, kL2tpPort);
  put16(udp + 4, static_cast<uint32_t>(datagram.size() + 8));
  put16(udp + 6, 0);
  ByteView(udp).subview(8, datagram.size()).copy_from(datagram);
  const ConstByteView whole(udp, datagram.size() + 8);
  put16(udp + 6, udp_checksum(transport_.local_address(), env_.server_address, whole));
  uint8_t esp[2048 + 128];
  uint32_t length = 0;
  if (!current_->out.seal(kNextHeaderUdp, whole, ByteView(esp), &length) || !transport_.send_esp(ConstByteView(esp, length))) return false;
  last_sent_ms_ = env_.transport->now_ms();
  if (current_->out.sent() >= 0xF0000000ull && !qm_.active) (void)begin_quick(true);
  return true;
}

// ---------------------------------------------------------------- time

void L2tpIpsecChannel::timers() {
  const uint64_t now = env_.transport->now_ms();
  if (pending_ != Pending::None && now >= pending_next_ms_) {
    if (pending_tries_ >= retransmit_tries_) {
      if (pending_ == Pending::Main1) fail(TunnelError::Unreachable, "the server does not answer IKE");
      else fail(TunnelError::Timeout, pending_ == Pending::Quick ? "the server stopped answering Quick Mode" : "the server stopped answering Main Mode");
      return;
    }
    ++pending_tries_;
    const uint32_t shift = pending_tries_ < 6 ? pending_tries_ : 6;
    pending_next_ms_ = now + (uint64_t{retransmit_ms_} << shift);
    uint64_t at = 0;
    for (uint32_t i = 0; i < pending_count_; ++i) {
      (void)transport_.send_ike(pending_bytes_.view().subview(at, pending_lengths_[i]));
      at += pending_lengths_[i];
    }
  }
  if (handshake_ && !handshake_->initiator && now >= handshake_->deadline_ms) drop_responder("it was not finished in time");
  // Retired and expired ESP SAs.
  for (UniquePointer<Child>& c : children_) {
    if (!c) continue;
    if ((c->retire_ms && now >= c->retire_ms) || (c->expire_ms && now >= c->expire_ms && c.get() != current_)) remove(c.get());
  }
  if (current_ && current_->expire_ms && now >= current_->expire_ms) {
    fail(TunnelError::Timeout, "the ESP SA expired before it could be renewed");
    return;
  }
  if (state_ != State::Ready) return;
  // Phase 1 renewal (before its lifetime ends) and phase 2 rekeying.
  if (isakmp_ && isakmp_->renew_ms && now >= isakmp_->renew_ms && !handshake_ && pending_ == Pending::None) {
    isakmp_->renew_ms = 0;
    log("L2TP/IPsec: renewing the IKE SA");
    (void)begin_main_mode();
    return;
  }
  if (isakmp_ && isakmp_->expire_ms && now >= isakmp_->expire_ms) {
    isakmp_ = UniquePointer<Isakmp>();
    if (!handshake_ && pending_ == Pending::None) (void)begin_main_mode();
  }
  if (current_ && current_->rekey_ms && now >= current_->rekey_ms && pending_ == Pending::None && !qm_.active) {
    current_->rekey_ms = 0;
    if (isakmp_ && isakmp_->established()) (void)begin_quick(true);
    else {
      want_quick_ = true;
      if (!handshake_) (void)begin_main_mode();
    }
    if (state_ == State::Failed) return;
  }
  // Dead peer detection (RFC 3706): an R-U-THERE after dpd_delay of silence, repeated until it is acknowledged or dpd_timeout passes.
  if (server_dpd_ && dpd_delay_ms_ && isakmp_ && isakmp_->established()) {
    if (!dpd_outstanding_ && now - last_received_ms_ >= dpd_delay_ms_) {
      dpd_outstanding_ = true;
      dpd_started_ms_ = now;
      dpd_next_ms_ = now;
      if (!isakmp_->dpd_sequence) isakmp_->dpd_sequence = random32() & 0x7FFFFFFF;
    }
    if (dpd_outstanding_ && now - dpd_started_ms_ >= dpd_timeout_ms_) {
      fail(TunnelError::Timeout, "the server stopped answering (dead peer detection)");
      return;
    }
    if (dpd_outstanding_ && now >= dpd_next_ms_) {
      ++isakmp_->dpd_sequence;
      uint8_t seq[4];
      put32(seq, isakmp_->dpd_sequence);
      (void)send_notify(*isakmp_, kNotifyRUThere, ConstByteView(seq));
      dpd_next_ms_ = now + retransmit_ms_ * 2;
    }
  }
  if (transport_.encapsulated() && keepalive_ms_ && now - last_sent_ms_ >= keepalive_ms_) {
    last_sent_ms_ = now;
    transport_.send_keepalive();
  }
}

void L2tpIpsecChannel::poll() {
  if (!started_ || state_ == State::Closed || state_ == State::Failed) return;
  for (uint32_t budget = 0; budget < 256 && state_ != State::Closed && state_ != State::Failed; ++budget) {
    ConstByteView data;
    const IpsecTransport::Kind kind = transport_.receive(ByteView(receive_buffer_), &data);
    if (kind == IpsecTransport::Kind::None) break;
    if (kind == IpsecTransport::Kind::Ike) handle_datagram(data);
    else handle_esp(data);
  }
  if (state_ != State::Closed && state_ != State::Failed) timers();
}

void L2tpIpsecChannel::close() {
  if (state_ == State::Closed || state_ == State::Failed) return;
  closing_ = true;
  if (isakmp_ && isakmp_->established()) {
    for (UniquePointer<Child>& c : children_)
      if (c) (void)send_delete_esp(*isakmp_, c->in.spi());
    (void)send_delete_isakmp(*isakmp_);
  }
  log("L2TP/IPsec: closed");
  state_ = State::Closed;
  pending_ = Pending::None;
  qm_.wipe();
  for (UniquePointer<Child>& c : children_)
    if (c) remove(c.get());
  isakmp_ = UniquePointer<Isakmp>();
  handshake_ = UniquePointer<Isakmp>();
  old_isakmp_ = UniquePointer<Isakmp>();
  transport_.close();
}

void L2tpIpsecChannel::fail(TunnelError error, StringView why) {
  if (state_ == State::Closed || state_ == State::Failed) return;
  state_ = State::Failed;
  error_ = error;
  const uint64_t n = why.size() < sizeof error_text_ - 1 ? why.size() : sizeof error_text_ - 1;
  ArrayView<char>(error_text_, sizeof error_text_).first(n).copy_from(why.chars().first(n));
  error_text_[n] = 0;
  Line l;
  l << "L2TP/IPsec: failed: " << why;
  log(l.view());
  pending_ = Pending::None;
  qm_.wipe();
  for (UniquePointer<Child>& c : children_)
    if (c) remove(c.get());
  isakmp_ = UniquePointer<Isakmp>();
  handshake_ = UniquePointer<Isakmp>();
  old_isakmp_ = UniquePointer<Isakmp>();
  transport_.close();
}

}  // namespace

UniquePointer<IDatagramChannel> make_l2tp_ipsec_channel(const TunnelEnvironment& env) {
  if (!env.allocator) [[unlikely]] return UniquePointer<IDatagramChannel>();
  return UniquePointer<IDatagramChannel>::make_as<L2tpIpsecChannel>(*env.allocator, env);
}

}  // namespace network::vpn
