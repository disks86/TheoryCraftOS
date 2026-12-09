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

// The IKEv2 remote-access client (RFC 7296) with ESP in tunnel mode (RFC 4303): what Windows, macOS, iOS and strongSwan clients do.
//
//   IKE_SA_INIT   SA, KE, Ni, NAT detection, fragmentation and RFC 7427 hash announcements; INVALID_KE_PAYLOAD and COOKIE retries
//   IKE_AUTH      IDi, [CERT], CERTREQ, [IDr], [AUTH], CP (addresses, DNS, subnets, domain), SA, TSi, TSr
//                 - EAP-MSCHAPv2: the server signs first, the MSK then authenticates both ends (RFC 7296 2.16)
//                 - PSK: AUTH = prf(prf(PSK, "Key Pad for IKEv2"), octets)
//                 - certificate: RSA (method 1), ECDSA (9, 10, 11) or RFC 7427 signatures (14)
//   afterwards    ESP over IP protocol 50 or UDP 4500 (NAT-T, RFC 3948, keepalives); CREATE_CHILD_SA rekeying of the ESP SA (with PFS
//                 when the esp proposals carry a group) and of the IKE SA, both ways; INFORMATIONAL liveness checks and DELETE; IKE
//                 fragmentation (RFC 7383) both ways; reauthentication when the server asks for it (AUTH_LIFETIME, RFC 4478).
// Not done: MOBIKE (RFC 4555: the tunnel is rebuilt by the manager when the network changes), redirects (RFC 5685: not announced, so
// servers do not send them), EAP-TLS (start() fails with TunnelError::Unsupported), and IPComp.
#include "Network/Vpn/IpPacket.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/Ipsec/Esp.hpp"
#include "Network/Vpn/Ipsec/Ikev2Message.hpp"
#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"
#include "Network/Vpn/Ipsec/IpsecSettings.hpp"
#include "Network/Vpn/Ipsec/IpsecTransport.hpp"
#include "Network/Vpn/MsChapV2.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

namespace {

using namespace ipsec;
using namespace ipsec::ikev2;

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

// A log line built in place.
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
    do d[k++] = static_cast<char>('0' + v % 10); while (v /= 10);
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

enum class AuthMethod : uint8_t { EapMsChapV2, Psk, Certificate };

struct IkeSa {
  explicit IkeSa(allocators::IAllocator& allocator) : response(allocator) {}
  ~IkeSa() {
    wipe_bytes(ByteView(sk_d));
    wipe_bytes(ByteView(sk_pi));
    wipe_bytes(ByteView(sk_pr));
  }
  uint64_t spi_i = 0, spi_r = 0;
  bool initiator = true;   // this end is the original initiator of this IKE SA
  Suite suite;
  uint8_t sk_d[64] = {}, sk_pi[64] = {}, sk_pr[64] = {};
  uint32_t prf_bytes = 0;
  SkKeys out, in;
  uint32_t next_request_id = 0, peer_request_id = 0;
  Datagrams response;   // the last response sent, for a retransmitted request
  bool has_response = false;
  uint8_t flags() const { return initiator ? kFlagInitiator : 0; }
};

struct ChildSa {
  EspSa in, out;   // in.spi(): this end's SPI; out.spi(): the server's
  Suite suite;
  uint64_t created_ms = 0, rekey_at_ms = 0;
};

enum class Purpose : uint8_t { None, SaInit, Auth, AuthFinal, Dpd, RekeyChild, CreateChild, RekeyIke, DeleteChild, DeleteIke };

constexpr uint32_t kMaxChildren = 4;
constexpr uint32_t kNonceBytes = 32;

class Ikev2Tunnel final : public IVpnTunnel {
 public:
  explicit Ikev2Tunnel(const TunnelEnvironment& env)
      : env_(env), alloc_(*env.allocator), password_(alloc_), psk_(alloc_), user_(alloc_), eap_identity_(alloc_), local_certs_(alloc_), key_(alloc_),
        server_certs_(alloc_), cookie_(alloc_), message1_(alloc_), message2_(alloc_), pending_(alloc_), scratch_(alloc_), joined_(alloc_), build_(alloc_),
        body_(alloc_), body2_(alloc_), assembly_(alloc_) {}
  ~Ikev2Tunnel() override {
    wipe_bytes(password_.writable_view());
    wipe_bytes(psk_.writable_view());
    wipe_bytes(ByteView(msk_));
    transport_.close();
  }
  // (UniquePointer destroys the object and frees it through its allocator, so the deleting destructor that the interface's virtual
  // destructor implies is never called; this keeps it from naming a global operator delete, which the kernel does not have.)
  static void operator delete(void*) noexcept {}

  bool start() override;
  void poll() override;
  bool send_packet(ConstByteView ip_packet) override;
  void stop() override;
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return StringView(error_text_); }
  const TunnelAddresses& addresses() const override { return addresses_; }
  TunnelStatistics statistics() const override { return stats_; }
  uint32_t poll_interval_ms() const override { return 20; }
  StringView description() const override { return StringView(description_); }

 private:
  // ---- setup
  bool configure();
  bool load_secrets();
  void begin_handshake();
  bool send_sa_init();
  void handle_sa_init_response(ConstByteView message, const Header& h);
  bool send_auth();
  void handle_auth_response(const Payloads& p);
  bool handle_eap(ConstByteView eap);
  bool send_auth_final();
  void handle_auth_final(const Payloads& p);
  bool complete_child(const Payloads& p);
  bool check_server(const Payloads& p, bool msk_auth);
  bool auth_octets(const IkeSa& sa, bool ours, ConstByteView id_body, ByteBuffer* out);
  bool psk_auth(ConstByteView key, ConstByteView octets, uint8_t* out);

  // ---- running
  void handle_ike(ConstByteView message);
  void handle_response(IkeSa& sa, const Header& h, const Payloads& p);
  void handle_request(IkeSa& sa, const Header& h, const Payloads& p);
  void handle_esp(ConstByteView packet);
  void timers();
  bool start_rekey_child(bool create);
  void handle_rekey_child_response(const Payloads& p);
  bool start_rekey_ike();
  void handle_rekey_ike_response(const Payloads& p);
  void answer_create_child(IkeSa& sa, const Header& h, const Payloads& p);
  void answer_informational(IkeSa& sa, const Header& h, const Payloads& p);
  bool send_delete_child(uint32_t inbound_spi);
  bool send_delete_ike(IkeSa& sa);
  bool send_request(IkeSa& sa, Purpose purpose, uint8_t exchange, uint8_t first, ConstByteView inner);
  bool respond(IkeSa& sa, const Header& request, uint8_t first, ConstByteView inner);
  bool respond_notify(IkeSa& sa, const Header& request, uint16_t type, ConstByteView data);
  void send_datagrams(const Datagrams& d);
  uint32_t fragment_limit() const;

  // ---- keys
  bool derive_ike(IkeSa& sa, Prf skeyseed_prf, ConstByteView skeyseed_key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView ni,
                  ConstByteView nr);
  ChildSa* install_child(const Suite& suite, uint32_t our_spi, uint32_t their_spi, bool we_initiated, ConstByteView shared, ConstByteView ni,
                         ConstByteView nr);
  ChildSa* find_child_in(uint32_t spi);
  ChildSa* find_child_out(uint32_t spi);
  void remove_child(ChildSa* c);
  uint32_t new_spi32();
  uint64_t new_spi64();
  uint64_t jittered(uint64_t seconds) const;
  void update_mtu();

  // ---- outcome
  void fail(TunnelError error, StringView why);
  void closed(StringView why);
  void log(StringView line) {
    if (env_.sink) env_.sink->log(line);
  }
  void wipe_handshake();

  TunnelEnvironment env_;
  allocators::IAllocator& alloc_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  char error_text_[256] = {};
  char description_[200] = {};
  TunnelAddresses addresses_;
  TunnelStatistics stats_;

  // configuration
  AuthMethod auth_ = AuthMethod::Psk;
  ProposalList ike_proposals_, esp_proposals_;
  bool pfs_ = false;
  Identity local_id_, remote_id_;
  ByteBuffer password_, psk_;
  String user_, eap_identity_;
  CertificateSet local_certs_;
  LocalKey key_;
  StringView ca_pem_, server_name_;
  bool force_encap_ = false, fragmentation_ = true, request_ipv6_ = true, rsa_pss_ = false;
  uint16_t nat_port_ = 4500;
  uint32_t keepalive_ms_ = 20000, dpd_delay_ms_ = 30000, dpd_timeout_ms_ = 150000, retransmit_ms_ = 2000, retransmit_tries_ = 5;
  uint64_t ike_rekey_s_ = 14400, esp_rekey_s_ = 3600;
  uint32_t replay_window_ = 128, fragment_size_ = 1280, configured_mtu_ = 0;

  IpsecTransport transport_;

  // handshake
  uint64_t spi_i_ = 0;
  DhKey dh_;
  uint8_t ni_[kNonceBytes] = {}, nr_[256] = {};
  uint32_t nr_bytes_ = 0;
  DhGroup group_ = DhGroup::None;
  uint32_t ke_retries_ = 0, cookie_retries_ = 0;
  bool server_fragmentation_ = false, local_nat_ = false;
  uint32_t server_hashes_ = 0;
  uint32_t initial_child_spi_ = 0;
  CertificateSet server_certs_;
  crypto::Certificate server_leaf_;
  bool server_authenticated_ = false;
  // EAP-MSCHAPv2
  uint8_t auth_challenge_[16] = {}, peer_challenge_[16] = {}, nt_response_[24] = {}, msk_[64] = {};
  bool mschap_answered_ = false, have_msk_ = false, eap_started_ = false;
  ByteBuffer cookie_, message1_, message2_;
  bool reauthenticating_ = false;
  uint8_t server_idr_[4 + Identity::kMaxBytes] = {};
  uint32_t server_idr_bytes_ = 0;

  // SAs
  UniquePointer<IkeSa> ike_, old_ike_;
  UniquePointer<ChildSa> children_[kMaxChildren];
  ChildSa* current_ = nullptr;
  TrafficSelectors tsi_, tsr_;

  // the request in flight (one at a time: a window of 1)
  struct Pending {
    explicit Pending(allocators::IAllocator& a) : datagrams(a) {}
    Purpose purpose = Purpose::None;
    IkeSa* sa = nullptr;
    uint32_t message_id = 0;
    Datagrams datagrams;
    uint64_t first_ms = 0, next_ms = 0;
    uint32_t tries = 0;
    DhKey dh;
    uint8_t nonce[kNonceBytes] = {};
    uint32_t new_spi = 0, old_spi = 0;
    uint64_t new_ike_spi = 0;
  } pending_;
  bool want_dpd_ = false, want_rekey_child_ = false, want_create_child_ = false, want_rekey_ike_ = false;
  uint32_t want_delete_child_ = 0;   // this end's inbound SPI of a replaced child, to delete
  bool want_delete_old_ike_ = false, stopping_ = false;

  ByteBuffer scratch_, joined_, build_, body_, body2_;
  FragmentAssembly assembly_;
  uint8_t receive_buffer_[2048] = {};
  uint8_t esp_buffer_[2048] = {};
  DhGroup child_group_ = DhGroup::None;   // the group for PFS on ESP rekeys, once the server named one
  uint64_t last_received_ms_ = 0, last_keepalive_ms_ = 0, ike_rekey_at_ms_ = 0, reauth_at_ms_ = 0, close_deadline_ms_ = 0;
};

// ---------------------------------------------------------------- configuration

bool Ikev2Tunnel::configure() {
  const VpnSettings& s = env_.profile->settings;
  const StringView auth = s.get(vpn::keys::kAuth).trimmed();
  if (auth.empty()) {
    auth_ = !s.get(vpn::keys::kClientCertificate).empty() ? AuthMethod::Certificate : !s.get(vpn::keys::kUser).trimmed().empty() ? AuthMethod::EapMsChapV2
                                                                                                                                  : AuthMethod::Psk;
  } else if (auth.equals_ignore_case("eap-mschapv2") || auth.equals_ignore_case("eap")) {
    auth_ = AuthMethod::EapMsChapV2;
  } else if (auth.equals_ignore_case("psk")) {
    auth_ = AuthMethod::Psk;
  } else if (auth.equals_ignore_case("certificate") || auth.equals_ignore_case("pubkey") || auth.equals_ignore_case("cert")) {
    auth_ = AuthMethod::Certificate;
  } else if (auth.equals_ignore_case("eap-tls")) {
    // EAP-TLS needs a TLS 1.2 client running over EAP frames with client certificates; this client does not have one.
    fail(TunnelError::Unsupported, "EAP-TLS is not supported by this IKEv2 client (use certificate or EAP-MSCHAPv2 authentication)");
    return false;
  } else {
    fail(TunnelError::Configuration, "unknown IKEv2 authentication method");
    return false;
  }
  const char* why = nullptr;
  const StringView ike = s.get(ipsec::keys::kIke).trimmed(), esp = s.get(ipsec::keys::kEsp).trimmed();
  if (ike.empty()) default_ike_proposals(&ike_proposals_);
  else if (!parse_proposals(ike, ProposalKind::Ike, &ike_proposals_, &why)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  if (esp.empty()) default_esp_proposals(&esp_proposals_);
  else if (!parse_proposals(esp, ProposalKind::Esp, &esp_proposals_, &why)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  for (uint32_t i = 0; i < esp_proposals_.count; ++i) pfs_ |= esp_proposals_.items[i].group_count > 0;
  const StringView local = s.get(ipsec::keys::kLocalId).trimmed(), remote = s.get(vpn::keys::kRemoteId).trimmed();
  if (!local.empty() && !parse_identity(local, &local_id_)) {
    fail(TunnelError::Configuration, "the local identity cannot be read");
    return false;
  }
  if (!remote.empty() && !parse_identity(remote, &remote_id_)) {
    fail(TunnelError::Configuration, "the remote identity cannot be read");
    return false;
  }
  server_name_ = remote.empty() ? env_.server_name : remote;
  if (remote_id_.type == kIdDerAsn1Dn || remote_id_.type == kIdKeyId || remote_id_.type == kIdRfc822) server_name_ = env_.server_name;
  ca_pem_ = s.get(vpn::keys::kCaCertificate);
  force_encap_ = s.get_bool(ipsec::keys::kForceEncap, false);
  fragmentation_ = s.get_bool(ipsec::keys::kFragmentation, true);
  request_ipv6_ = s.get_bool(ipsec::keys::kRequestIpv6, true);
  rsa_pss_ = s.get_bool(ipsec::keys::kRsaPss, false);
  nat_port_ = static_cast<uint16_t>(s.get_uint(ipsec::keys::kNatTPort, 4500, 65535));
  if (nat_port_ == 0) nat_port_ = 4500;
  keepalive_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kNatKeepalive, 20, 3600) * 1000);
  dpd_delay_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kDpdDelay, 30, 86400) * 1000);
  dpd_timeout_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kDpdTimeout, 150, 86400) * 1000);
  if (dpd_timeout_ms_ < 1000) dpd_timeout_ms_ = 1000;
  retransmit_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kRetransmitTimeout, 2000, 60000));
  if (retransmit_ms_ < 100) retransmit_ms_ = 100;
  retransmit_tries_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kRetransmitTries, 5, 20));
  ike_rekey_s_ = s.get_uint(ipsec::keys::kIkeRekeyTime, 14400, 86400 * 30);
  esp_rekey_s_ = s.get_uint(ipsec::keys::kEspRekeyTime, 3600, 86400 * 30);
  replay_window_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kReplayWindow, 128, kMaxReplayWindow));
  fragment_size_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kFragmentSize, 1280, 1500));
  if (fragment_size_ < 576) fragment_size_ = 576;
  configured_mtu_ = static_cast<uint32_t>(s.get_uint(vpn::keys::kMtu, 0, 9000));
  if (!user_.assign(s.get(vpn::keys::kUser).trimmed())) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  const StringView eap_id = s.get(ipsec::keys::kEapIdentity).trimmed();
  if (!eap_identity_.assign(eap_id.empty() ? user_.view() : eap_id)) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  if (auth_ == AuthMethod::EapMsChapV2 && user_.empty()) {
    fail(TunnelError::Configuration, "EAP-MSCHAPv2 needs a user name");
    return false;
  }
  return true;
}

bool Ikev2Tunnel::load_secrets() {
  String text(alloc_);
  if (auth_ == AuthMethod::EapMsChapV2) {
    if (!env_.secrets || !env_.secrets->secret(secrets::kPassword, &text)) {
      fail(TunnelError::Cancelled, "no password was given");
      return false;
    }
    const bool ok = password_.append(text.view().bytes());
    wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
    if (!ok) [[unlikely]] {
      fail(TunnelError::Internal, "out of memory");
      return false;
    }
    uint8_t check[16];
    if (!mschapv2::nt_password_hash(StringView(password_.view()), check)) {
      fail(TunnelError::Configuration, "the password cannot be used with MS-CHAPv2 (not UTF-8, or longer than 256 characters)");
      return false;
    }
    wipe_bytes(ByteView(check));
  } else if (auth_ == AuthMethod::Psk) {
    if (!env_.secrets || !env_.secrets->secret(secrets::kPresharedKey, &text)) {
      fail(TunnelError::Cancelled, "no pre-shared key was given");
      return false;
    }
    const bool ok = decode_psk(text.view(), &psk_);
    wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
    if (!ok) {
      fail(TunnelError::Configuration, "the pre-shared key cannot be read");
      return false;
    }
  } else {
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
        wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
        fail(TunnelError::Cancelled, "the private key's password was not given");
        return false;
      }
      st = key_.load(text.view(), pass.view());
      wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(pass.c_str())), pass.size()));
    }
    wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
    if (st != LocalKey::Status::Ok) {
      fail(st == LocalKey::Status::NoMemory ? TunnelError::Internal : TunnelError::Configuration,
           st == LocalKey::Status::WrongPassword ? "the private key's password is wrong" : st == LocalKey::Status::Unsupported ? "the private key's type is not supported (RSA or ECDSA)"
                                                                                                                                : "the private key cannot be read");
      return false;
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
  }
  return true;
}

bool Ikev2Tunnel::start() {
  if (state_ != TunnelState::Idle) return false;
  state_ = TunnelState::Connecting;
  if (!env_.allocator || !env_.transport || !env_.profile || !env_.random) {
    fail(TunnelError::Internal, "the tunnel was given an incomplete environment");
    return false;
  }
  if (!configure() || !load_secrets()) return false;
  begin_handshake();
  return state_ != TunnelState::Failed;
}

void Ikev2Tunnel::begin_handshake() {
  const uint16_t port = env_.port ? env_.port : 500;
  if (!transport_.open(*env_.transport, env_.server_address, port, nat_port_, port == nat_port_)) {
    fail(TunnelError::Internal, "no UDP sockets for IKE");
    return;
  }
  if (!transport_.raw_esp()) force_encap_ = true;   // (no raw socket for ESP: everything goes in UDP)
  if (local_id_.empty()) local_id_ = identity_from_address(transport_.local_address());
  spi_i_ = new_spi64();
  group_ = ike_proposals_.items[0].groups[0];
  if (!env_.random->fill(ByteView(ni_))) {
    fail(TunnelError::Internal, "no random numbers");
    return;
  }
  ke_retries_ = cookie_retries_ = 0;
  cookie_.clear();
  server_authenticated_ = mschap_answered_ = have_msk_ = eap_started_ = false;
  server_certs_.clear();
  last_received_ms_ = env_.transport->now_ms();
  Line l;
  l << "IKEv2: connecting to " << env_.server_name << " (" << (auth_ == AuthMethod::EapMsChapV2 ? "EAP-MSCHAPv2" : auth_ == AuthMethod::Psk ? "pre-shared key" : "certificate")
    << ")";
  log(l.view());
  (void)send_sa_init();
}

// ---------------------------------------------------------------- IKE_SA_INIT

bool Ikev2Tunnel::send_sa_init() {
  if (!dh_.generate(group_, *env_.random)) {
    fail(TunnelError::Internal, "no Diffie-Hellman key");
    return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = true;
  if (cookie_.size()) {
    ok &= build_notify(&body_, 0, {}, kNotifyCookie, cookie_.view()) && chain.add(kPayloadNotify, body_.view());
  }
  ok &= build_sa(&body_, kProtocolIke, ike_proposals_, {}, true) && chain.add(kPayloadSa, body_.view());
  uint8_t ke_head[4] = {0, 0, 0, 0};
  put16(ke_head, static_cast<uint32_t>(group_));
  ok &= chain.add2(kPayloadKe, ConstByteView(ke_head), dh_.public_value());
  ok &= chain.add(kPayloadNonce, ConstByteView(ni_));
  // NAT detection (RFC 7296 2.23): SHA-1(SPIi | SPIr | address | port) of each end as this end sees it. With force_encap the source hash
  // is made wrong on purpose, so that the server believes in a NAT and encapsulates (as strongSwan's encap=yes does).
  uint8_t hash_input[8 + 8 + 16 + 2];
  auto nat_hash = [&](const IpAddress& a, uint16_t port, uint8_t (&out)[20]) {
    put64(hash_input, spi_i_);
    put64(hash_input + 8, 0);
    const uint32_t alen = a.v6 ? 16 : 4;
    ByteView(hash_input).subview(16, alen).copy_from(a.v6 ? ConstByteView(a.ipv6.bytes) : ConstByteView(a.ipv4.octets));
    put16(hash_input + 16 + alen, port);
    crypto::hash(crypto::HashKind::Sha1, ConstByteView(hash_input, 18 + alen), out);
  };
  uint8_t source[20], destination[20];
  nat_hash(transport_.local_address(), transport_.local_ike_port(), source);
  if (force_encap_ && !env_.random->fill(ByteView(source))) ok = false;
  nat_hash(env_.server_address, transport_.server_ike_port(), destination);
  ok &= build_notify(&body_, 0, {}, kNotifyNatDetectionSourceIp, ConstByteView(source)) && chain.add(kPayloadNotify, body_.view());
  ok &= build_notify(&body_, 0, {}, kNotifyNatDetectionDestinationIp, ConstByteView(destination)) && chain.add(kPayloadNotify, body_.view());
  if (fragmentation_) ok &= build_notify(&body_, 0, {}, kNotifyFragmentationSupported, {}) && chain.add(kPayloadNotify, body_.view());
  const uint8_t hashes[6] = {0, kHashSha256, 0, kHashSha384, 0, kHashSha512};
  ok &= build_notify(&body_, 0, {}, kNotifySignatureHashAlgorithms, ConstByteView(hashes)) && chain.add(kPayloadNotify, body_.view());
  if (!ok) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  Header h;
  h.spi_i = spi_i_;
  h.next_payload = chain.first();
  h.exchange = kExchangeSaInit;
  h.flags = kFlagInitiator;
  h.message_id = 0;
  h.length = static_cast<uint32_t>(kHeaderBytes + build_.size());
  uint8_t header[kHeaderBytes];
  write_header(h, header);
  message1_.clear();
  pending_.datagrams.clear();
  if (!message1_.append(ConstByteView(header)) || !message1_.append(build_.view()) || !pending_.datagrams.add(message1_.view())) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  pending_.purpose = Purpose::SaInit;
  pending_.sa = nullptr;
  pending_.message_id = 0;
  pending_.tries = 0;
  pending_.first_ms = env_.transport->now_ms();
  pending_.next_ms = pending_.first_ms + retransmit_ms_;
  send_datagrams(pending_.datagrams);
  return true;
}

void Ikev2Tunnel::handle_sa_init_response(ConstByteView message, const Header& h) {
  Payloads p;
  if (!parse_chain(h.next_payload, message.subview(kHeaderBytes), &p)) return;   // (unauthenticated: a forgery is ignored, not believed)
  // Errors and retries first.
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify) continue;
    Notify n;
    if (!parse_notify(p.items[i].body, &n)) return;
    if (n.type == kNotifyCookie) {
      if (++cookie_retries_ > 3 || n.data.empty() || n.data.size() > 64) {
        fail(TunnelError::Protocol, "the server keeps asking for a cookie");
        return;
      }
      cookie_.clear();
      if (!cookie_.append(n.data)) return;
      log("IKEv2: the server asked for a cookie; trying again");
      (void)send_sa_init();
      return;
    }
    if (n.type == kNotifyInvalidKePayload) {
      if (n.data.size() != 2) return;
      const DhGroup wanted = static_cast<DhGroup>(get16(n.data.data()));
      bool offered = false;
      for (uint32_t k = 0; k < ike_proposals_.count; ++k)
        for (uint32_t g = 0; g < ike_proposals_.items[k].group_count; ++g) offered |= ike_proposals_.items[k].groups[g] == wanted;
      if (!offered || wanted == group_ || ++ke_retries_ > 2) {
        fail(TunnelError::Unsupported, "the server wants a Diffie-Hellman group that was not offered");
        return;
      }
      Line l;
      l << "IKEv2: the server prefers " << dh_name(wanted) << "; trying again";
      log(l.view());
      group_ = wanted;
      (void)send_sa_init();
      return;
    }
    if (notify_is_error(n.type)) {
      Line l;
      l << "the server refused the IKE SA: " << notify_name(n.type);
      fail(n.type == kNotifyNoProposalChosen ? TunnelError::Unsupported : TunnelError::Protocol, l.view());
      return;
    }
  }
  const Payload* sa = p.find(kPayloadSa);
  const Payload* ke = p.find(kPayloadKe);
  const Payload* nonce = p.find(kPayloadNonce);
  if (!sa || !ke || !nonce || h.spi_r == 0) {
    fail(TunnelError::Protocol, "the server's IKE_SA_INIT answer lacks SA, KE or nonce");
    return;
  }
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!parse_sa(sa->body, &in) || !accept_chosen(in, kProtocolIke, ike_proposals_, true, &suite, spi, &spi_bytes) || suite.group != group_) {
    fail(TunnelError::Protocol, "the server chose an IKE proposal that was not offered");
    return;
  }
  if (ke->body.size() < 4 || get16(ke->body.data()) != static_cast<uint32_t>(group_) || nonce->body.size() < 16 || nonce->body.size() > 256) {
    fail(TunnelError::Protocol, "the server's key exchange or nonce is malformed");
    return;
  }
  uint8_t shared[256];
  const uint32_t shared_bytes = dh_shared_bytes(group_);
  if (!dh_.shared_secret(ke->body.subview(4), ByteView(shared).first(shared_bytes))) {
    fail(TunnelError::Protocol, "the server's Diffie-Hellman value is invalid");
    return;
  }
  dh_.wipe();
  nr_bytes_ = static_cast<uint32_t>(nonce->body.size());
  ByteView(nr_).first(nr_bytes_).copy_from(nonce->body);
  // NAT detection, now that SPIr is known.
  bool saw_source = false, saw_destination = false, source_ok = false, destination_ok = false;
  server_fragmentation_ = false;
  server_hashes_ = 0;
  uint8_t hash_input[8 + 8 + 16 + 2];
  auto nat_hash = [&](const IpAddress& a, uint16_t port, uint8_t (&out)[20]) {
    put64(hash_input, spi_i_);
    put64(hash_input + 8, h.spi_r);
    const uint32_t alen = a.v6 ? 16 : 4;
    ByteView(hash_input).subview(16, alen).copy_from(a.v6 ? ConstByteView(a.ipv6.bytes) : ConstByteView(a.ipv4.octets));
    put16(hash_input + 16 + alen, port);
    crypto::hash(crypto::HashKind::Sha1, ConstByteView(hash_input, 18 + alen), out);
  };
  uint8_t expect_source[20], expect_destination[20];
  nat_hash(env_.server_address, transport_.server_ike_port(), expect_source);
  nat_hash(transport_.local_address(), transport_.local_ike_port(), expect_destination);
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify) continue;
    Notify n;
    if (!parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyNatDetectionSourceIp) {
      saw_source = true;
      source_ok |= n.data.size() == 20 && n.data.equals(ConstByteView(expect_source));
    } else if (n.type == kNotifyNatDetectionDestinationIp) {
      saw_destination = true;
      destination_ok |= n.data.size() == 20 && n.data.equals(ConstByteView(expect_destination));
    } else if (n.type == kNotifyFragmentationSupported) {
      server_fragmentation_ = fragmentation_;
    } else if (n.type == kNotifySignatureHashAlgorithms) {
      for (uint64_t k = 0; k + 1 < n.data.size(); k += 2) server_hashes_ |= hash_bit(static_cast<uint16_t>(get16(n.data.data() + k)));
    }
  }
  const bool nat_t = saw_source && saw_destination;
  local_nat_ = nat_t && !destination_ok;
  const bool remote_nat = nat_t && !source_ok;
  if ((force_encap_ || !transport_.raw_esp()) && !nat_t) {
    fail(TunnelError::Unsupported, "ESP must be UDP-encapsulated here, but the server does not do NAT traversal");
    return;
  }
  // Keys (RFC 7296 2.14).
  UniquePointer<IkeSa> sa_new = UniquePointer<IkeSa>::make(alloc_, alloc_);
  if (!sa_new) {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  sa_new->spi_i = spi_i_;
  sa_new->spi_r = h.spi_r;
  sa_new->initiator = true;
  sa_new->suite = suite;
  uint8_t nonces[kNonceBytes + 256];
  ByteView(nonces).first(kNonceBytes).copy_from(ConstByteView(ni_));
  ByteView(nonces).subview(kNonceBytes, nr_bytes_).copy_from(ConstByteView(nr_, nr_bytes_));
  const bool derived = derive_ike(*sa_new, suite.prf, ConstByteView(nonces, kNonceBytes + nr_bytes_), ConstByteView(shared, shared_bytes), {}, {},
                                  ConstByteView(ni_), ConstByteView(nr_, nr_bytes_));
  wipe_bytes(ByteView(shared));
  if (!derived) {
    fail(TunnelError::Internal, "the IKE keys could not be made");
    return;
  }
  ike_ = util::move(sa_new);
  ike_->next_request_id = 1;
  message2_.clear();
  if (!message2_.append(message)) {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  pending_.purpose = Purpose::None;
  if (nat_t && (local_nat_ || remote_nat || force_encap_ || !transport_.raw_esp())) transport_.switch_to_nat_t();
  Line l;
  l << "IKEv2: IKE SA proposal " << encryption_name(suite.encryption, suite.key_bits);
  if (!is_aead(suite.encryption)) l << "/" << integrity_name(suite.integrity);
  l << ", " << prf_name(suite.prf) << ", " << dh_name(suite.group);
  if (transport_.encapsulated()) {
    l << (local_nat_ ? "; behind a NAT" : remote_nat ? "; the server is behind a NAT" : "; UDP encapsulation forced") << ", NAT-T port ";
    l.num(nat_port_);
  }
  log(l.view());
  (void)send_auth();
}

// ---------------------------------------------------------------- IKE_AUTH

bool Ikev2Tunnel::derive_ike(IkeSa& sa, Prf skeyseed_prf, ConstByteView skeyseed_key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView ni,
                             ConstByteView nr) {
  const Suite& s = sa.suite;
  uint8_t skeyseed[crypto::kMaxHashSize];
  prf_parts(skeyseed_prf, skeyseed_key, a, b, c, {}, skeyseed);
  const uint32_t prf_len = prf_bytes(s.prf), integ = is_aead(s.encryption) ? 0 : integrity_key_bytes(s.integrity),
                 encr = encryption_key_bytes(s.encryption, s.key_bits);
  const uint64_t total = 3ull * prf_len + 2ull * integ + 2ull * encr;
  uint8_t keymat[3 * 64 + 2 * 64 + 2 * 36];
  uint8_t seed[256 + 256 + 16];
  if (ni.size() + nr.size() + 16 > sizeof seed || total > sizeof keymat) [[unlikely]] return false;
  ByteView sv(seed);
  sv.first(ni.size()).copy_from(ni);
  sv.subview(ni.size(), nr.size()).copy_from(nr);
  put64(seed + ni.size() + nr.size(), sa.spi_i);
  put64(seed + ni.size() + nr.size() + 8, sa.spi_r);
  const bool ok = prf_plus(s.prf, ConstByteView(skeyseed, prf_bytes(skeyseed_prf)), ConstByteView(seed, ni.size() + nr.size() + 16), ByteView(keymat).first(total));
  wipe_bytes(ByteView(skeyseed));
  if (!ok) [[unlikely]] return false;
  uint64_t at = 0;
  auto next = [&](uint32_t n) {
    ConstByteView v(keymat + at, n);
    at += n;
    return v;
  };
  sa.prf_bytes = prf_len;
  ByteView(sa.sk_d).first(prf_len).copy_from(next(prf_len));
  const ConstByteView ai = next(integ), ar = next(integ), ei = next(encr), er = next(encr);
  ByteView(sa.sk_pi).first(prf_len).copy_from(next(prf_len));
  ByteView(sa.sk_pr).first(prf_len).copy_from(next(prf_len));
  bool keyed = sa.out.cipher.set_key(s.encryption, s.key_bits, sa.initiator ? ei : er) && sa.in.cipher.set_key(s.encryption, s.key_bits, sa.initiator ? er : ei);
  if (integ) keyed = keyed && sa.out.mac.set_key(s.integrity, sa.initiator ? ai : ar) && sa.in.mac.set_key(s.integrity, sa.initiator ? ar : ai);
  wipe_bytes(ByteView(keymat));
  return keyed;
}

// RFC 7296 2.15: the octets an AUTH payload signs. This end's (`ours`): its first message, the server's nonce, prf(SK_pi, IDi'); the
// server's: its first message, our nonce, prf(SK_pr, IDr').
bool Ikev2Tunnel::auth_octets(const IkeSa& sa, bool ours, ConstByteView id_body, ByteBuffer* out) {
  out->clear();
  uint8_t mac[crypto::kMaxHashSize];
  prf(sa.suite.prf, ConstByteView(ours ? sa.sk_pi : sa.sk_pr, sa.prf_bytes), id_body, mac);
  const bool ok = out->append(ours ? message1_.view() : message2_.view()) && out->append(ours ? ConstByteView(nr_, nr_bytes_) : ConstByteView(ni_)) &&
                  out->append(ConstByteView(mac, sa.prf_bytes));
  return ok;
}

bool Ikev2Tunnel::psk_auth(ConstByteView key, ConstByteView octets, uint8_t* out) {
  static constexpr char kKeyPad[] = "Key Pad for IKEv2";
  uint8_t inner[crypto::kMaxHashSize];
  prf(ike_->suite.prf, key, ConstByteView(reinterpret_cast<const uint8_t*>(kKeyPad), sizeof kKeyPad - 1), inner);
  prf(ike_->suite.prf, ConstByteView(inner, ike_->prf_bytes), octets, out);
  wipe_bytes(ByteView(inner));
  return true;
}

bool Ikev2Tunnel::send_auth() {
  IkeSa& sa = *ike_;
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = true;
  // IDi
  uint8_t idi[4 + Identity::kMaxBytes] = {local_id_.type, 0, 0, 0};
  ByteView(idi).subview(4, local_id_.length).copy_from(local_id_.view());
  const ConstByteView idi_body(idi, 4 + local_id_.length);
  ok &= chain.add(kPayloadIdi, idi_body);
  if (auth_ == AuthMethod::Certificate)
    for (uint32_t i = 0; i < local_certs_.count(); ++i) {
      const uint8_t encoding = kCertX509Signature;
      ok &= chain.add2(kPayloadCert, ConstByteView(&encoding, 1), local_certs_.at(i));
    }
  if (auth_ != AuthMethod::Psk) {
    // CERTREQ: the profile's CAs by the SHA-1 of their public keys; empty (any) without one.
    body_.clear();
    ok &= body_.put8(kCertX509Signature);
    CertificateSet cas(alloc_);
    (void)cas.add_pem(ca_pem_);
    for (uint32_t i = 0; i < cas.count(); ++i) {
      uint8_t hash[20];
      if (certificate_spki_sha1(cas.at(i), hash)) ok &= body_.append(ConstByteView(hash));
    }
    ok &= chain.add(kPayloadCertReq, body_.view());
  }
  ok &= build_notify(&body_, 0, {}, kNotifyInitialContact, {}) && chain.add(kPayloadNotify, body_.view());
  if (!remote_id_.empty()) {
    uint8_t idr[4 + Identity::kMaxBytes] = {remote_id_.type, 0, 0, 0};
    ByteView(idr).subview(4, remote_id_.length).copy_from(remote_id_.view());
    ok &= chain.add(kPayloadIdr, ConstByteView(idr, 4 + remote_id_.length));
  }
  if (auth_ != AuthMethod::EapMsChapV2) {
    if (!auth_octets(sa, true, idi_body, &body2_)) ok = false;
    body_.clear();
    if (auth_ == AuthMethod::Psk) {
      uint8_t value[crypto::kMaxHashSize];
      psk_auth(psk_.view(), body2_.view(), value);
      const uint8_t head[4] = {kAuthPsk, 0, 0, 0};
      ok &= body_.append(ConstByteView(head)) && body_.append(ConstByteView(value, sa.prf_bytes));
    } else {
      uint8_t method = 0;
      SignatureScheme used = SignatureScheme::None;
      ByteBuffer signature(alloc_);
      if (!sign_ikev2_auth(key_, server_hashes_, rsa_pss_, body2_.view(), *env_.random, &method, &signature, &used)) {
        fail(TunnelError::Configuration, "the AUTH payload could not be signed with the private key");
        return false;
      }
      const uint8_t head[4] = {method, 0, 0, 0};
      ok &= body_.append(ConstByteView(head)) && body_.append(signature.view());
      Line l;
      l << "IKEv2: signing with " << signature_scheme_name(used);
      log(l.view());
    }
    ok &= chain.add(kPayloadAuth, body_.view());
  }
  // CP request: the attributes are empty to ask for them.
  body_.clear();
  const uint8_t cp_head[4] = {kCfgRequest, 0, 0, 0};
  ok &= body_.append(ConstByteView(cp_head));
  auto attribute = [&](uint16_t type) {
    uint8_t a[4];
    put16(a, type);
    put16(a + 2, 0);
    ok &= body_.append(ConstByteView(a));
  };
  attribute(kCfgInternalIp4Address);
  attribute(kCfgInternalIp4Dns);
  if (request_ipv6_) {
    attribute(kCfgInternalIp6Address);
    attribute(kCfgInternalIp6Dns);
  }
  attribute(kCfgInternalDnsDomain);
  ok &= chain.add(kPayloadCp, body_.view());
  // SAi2 (no groups: the IKE_SA_INIT exchange made the keys), TSi, TSr.
  initial_child_spi_ = new_spi32();
  uint8_t spi[4];
  put32(spi, initial_child_spi_);
  ok &= build_sa(&body_, kProtocolEsp, esp_proposals_, ConstByteView(spi), false) && chain.add(kPayloadSa, body_.view());
  const bool v6 = request_ipv6_ || env_.server_address.v6;
  const TrafficSelectors all = all_traffic(true, v6);
  ok &= build_ts(&body_, all) && chain.add(kPayloadTsi, body_.view()) && chain.add(kPayloadTsr, body_.view());
  if (!ok) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return send_request(sa, Purpose::Auth, kExchangeAuth, chain.first(), build_.view());
}

bool Ikev2Tunnel::check_server(const Payloads& p, bool msk_auth) {
  const Payload* idr = p.find(kPayloadIdr);
  const Payload* auth = p.find(kPayloadAuth);
  if (!idr || !auth || idr->body.size() < 4 || auth->body.size() < 5) {
    fail(TunnelError::Protocol, "the server's IKE_AUTH answer lacks its identity or AUTH");
    return false;
  }
  const uint8_t id_type = idr->body[0];
  const ConstByteView id_data = idr->body.subview(4);
  if (idr->body.size() > sizeof server_idr_) {
    fail(TunnelError::Protocol, "the server's identity is too long");
    return false;
  }
  server_idr_bytes_ = static_cast<uint32_t>(idr->body.size());
  ByteView(server_idr_).first(server_idr_bytes_).copy_from(idr->body);
  if (!remote_id_.empty() && !identity_matches(remote_id_, id_type, id_data)) {
    char shown[160];
    format_identity(id_type, id_data, ArrayView<char>(shown, sizeof shown));
    Line l;
    l << "the server's identity is " << StringView(shown) << ", not the one configured";
    fail(TunnelError::ServerIdentity, l.view());
    return false;
  }
  if (!auth_octets(*ike_, false, idr->body, &body2_)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  const uint8_t method = auth->body[0];
  const ConstByteView data = auth->body.subview(4);
  if (method == kAuthPsk) {
    // A shared key: the MSK after EAP, else the pre-shared key (accepted only when this end uses one too).
    uint8_t expected[crypto::kMaxHashSize];
    if (msk_auth) psk_auth(ConstByteView(msk_), body2_.view(), expected);
    else if (auth_ == AuthMethod::Psk) psk_auth(psk_.view(), body2_.view(), expected);
    else {
      fail(TunnelError::ServerIdentity, "the server authenticated with a pre-shared key, which this profile does not have");
      return false;
    }
    if (data.size() != ike_->prf_bytes || !crypto::equal_constant_time(expected, data.data(), ike_->prf_bytes)) {
      fail(msk_auth ? TunnelError::Authentication : TunnelError::ServerIdentity,
           msk_auth ? "the server's AUTH after EAP is wrong" : "the server's AUTH is wrong (a different pre-shared key?)");
      return false;
    }
    log(msk_auth ? "IKEv2: the server proved the EAP keys" : "IKEv2: the server proved the pre-shared key");
    return true;
  }
  if (msk_auth) {
    fail(TunnelError::Protocol, "the server's final AUTH is not made with the EAP keys");
    return false;
  }
  // A signature: the chain first.
  server_certs_.clear();
  for (uint32_t i = 0; i < p.count; ++i) {
    const Payload& c = p.items[i];
    if (c.type != kPayloadCert || c.body.size() < 2) continue;
    if (c.body[0] != kCertX509Signature) continue;   // (hash-and-URL and the rest are not fetched)
    if (!server_certs_.add(c.body.subview(1))) break;
  }
  Line key;
  key << "ikev2:" << env_.server_name;
  const char* why = "";
  const TunnelError e = check_server_chain(env_, ca_pem_, server_certs_, server_name_, key.view(), &server_leaf_, &why);
  if (e != TunnelError::None) {
    Line l;
    l << "the server's certificate was refused: " << why;
    fail(e, l.view());
    return false;
  }
  if (id_type == kIdDerAsn1Dn && remote_id_.empty()) {
    // (An ID that is a DN must be the certificate's subject: the certificate is what vouches for it.)
    Identity subject;
    if (!subject.set(kIdDerAsn1Dn, server_leaf_.subject) || !identity_matches(subject, id_type, id_data)) {
      fail(TunnelError::ServerIdentity, "the server's identity is not its certificate's subject");
      return false;
    }
  }
  SignatureScheme used = SignatureScheme::None;
  if (!verify_ikev2_auth(server_leaf_, method, data, body2_.view(), &used, &why)) {
    fail(TunnelError::ServerIdentity, why);
    return false;
  }
  Line l;
  l << "IKEv2: the server signed with " << signature_scheme_name(used);
  log(l.view());
  return true;
}

void Ikev2Tunnel::handle_auth_response(const Payloads& p) {
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify) continue;
    Notify n;
    if (!parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyAuthenticationFailed) {
      fail(TunnelError::Authentication, "the server refused the authentication (AUTHENTICATION_FAILED)");
      return;
    }
    if (notify_is_error(n.type) && !(n.type == kNotifyTsUnacceptable || n.type == kNotifyNoProposalChosen || n.type == kNotifySinglePairRequired ||
                                     n.type == kNotifyInternalAddressFailure || n.type == kNotifyFailedCpRequired)) {
      Line l;
      l << "the server refused IKE_AUTH: " << notify_name(n.type);
      fail(TunnelError::Protocol, l.view());
      return;
    }
    if (n.type == kNotifyAuthLifetime && n.data.size() == 4) {
      const uint64_t seconds = get32(n.data.data());
      reauth_at_ms_ = env_.transport->now_ms() + (seconds > 60 ? seconds - 30 : seconds) * 1000;
    }
  }
  const Payload* eap = p.find(kPayloadEap);
  if (auth_ == AuthMethod::EapMsChapV2) {
    if (!server_authenticated_) {
      if (!check_server(p, false)) return;
      server_authenticated_ = true;
    }
    if (!eap) {
      fail(TunnelError::Protocol, "the server did not start EAP");
      return;
    }
    (void)handle_eap(eap->body);
    return;
  }
  if (eap) {
    fail(TunnelError::Protocol, "the server wants EAP, but this profile authenticates with a key");
    return;
  }
  if (!check_server(p, false)) return;
  (void)complete_child(p);
}

bool Ikev2Tunnel::handle_eap(ConstByteView eap) {
  ByteReader in(eap);
  const uint8_t code = in.u8(), identifier = in.u8();
  const uint16_t length = in.be16();
  if (!in.ok() || length != eap.size()) {
    fail(TunnelError::Protocol, "a malformed EAP message");
    return false;
  }
  if (code == kEapSuccess) {
    if (!mschap_answered_) {
      fail(TunnelError::Protocol, "EAP succeeded before MS-CHAPv2 finished");
      return false;
    }
    if (!mschapv2::eap_msk(StringView(password_.view()), nt_response_, msk_)) {
      fail(TunnelError::Internal, "the EAP keys could not be made");
      return false;
    }
    have_msk_ = true;
    log("IKEv2: EAP-MSCHAPv2 succeeded");
    return send_auth_final();
  }
  if (code == kEapFailure) {
    fail(TunnelError::Authentication, "the server refused the user name or password (EAP failure)");
    return false;
  }
  if (code != kEapRequest) {
    fail(TunnelError::Protocol, "an unexpected EAP message");
    return false;
  }
  const uint8_t type = in.u8();
  if (!in.ok()) {
    fail(TunnelError::Protocol, "a malformed EAP request");
    return false;
  }
  body_.clear();
  auto header = [&](uint16_t total) {
    uint8_t h[4] = {kEapResponse, identifier, 0, 0};
    put16(h + 2, total);
    return body_.append(ConstByteView(h));
  };
  bool ok = true;
  if (type == kEapTypeIdentity) {
    eap_started_ = true;
    const ConstByteView id = eap_identity_.view().bytes();
    ok = id.size() < 1000 && header(static_cast<uint16_t>(5 + id.size())) && body_.put8(kEapTypeIdentity) && body_.append(id);
  } else if (type == kEapTypeMsChapV2) {
    eap_started_ = true;
    const uint8_t opcode = in.u8(), ms_id = in.u8();
    const uint16_t ms_length = in.be16();
    if (!in.ok() || ms_length != eap.size() - 5) {
      fail(TunnelError::Protocol, "a malformed MS-CHAPv2 message");
      return false;
    }
    if (opcode == 1) {   // Challenge
      const uint8_t value_size = in.u8();
      if (value_size != 16 || !in.read_into(ByteView(auth_challenge_))) {
        fail(TunnelError::Protocol, "a malformed MS-CHAPv2 challenge");
        return false;
      }
      if (!env_.random->fill(ByteView(peer_challenge_)) ||
          !mschapv2::generate_nt_response(auth_challenge_, peer_challenge_, user_.view(), StringView(password_.view()), nt_response_)) {
        fail(TunnelError::Internal, "the MS-CHAPv2 response could not be made");
        return false;
      }
      const ConstByteView name = user_.view().bytes();
      if (name.size() > 900) {
        fail(TunnelError::Configuration, "the user name is too long");
        return false;
      }
      const uint16_t ms = static_cast<uint16_t>(4 + 1 + 49 + name.size());
      uint8_t head[5] = {kEapTypeMsChapV2, 2, ms_id, 0, 0};
      put16(head + 3, ms);
      const uint8_t value_size_out = 49, reserved[8] = {}, flags = 0;
      ok = header(static_cast<uint16_t>(4 + 1 + ms)) && body_.append(ConstByteView(head)) && body_.put8(value_size_out) && body_.append(ConstByteView(peer_challenge_)) &&
           body_.append(ConstByteView(reserved)) && body_.append(ConstByteView(nt_response_)) && body_.put8(flags) && body_.append(name);
      mschap_answered_ = true;
    } else if (opcode == 3) {   // Success: the server proves it knows the password
      const ConstByteView message = in.rest();
      if (!mschap_answered_ || message.size() < mschapv2::kAuthenticatorResponseChars ||
          !mschapv2::check_authenticator_response(StringView(password_.view()), nt_response_, peer_challenge_, auth_challenge_, user_.view(),
                                                  StringView(message.first(mschapv2::kAuthenticatorResponseChars)))) {
        fail(TunnelError::ServerIdentity, "the server's MS-CHAPv2 answer does not prove it knows the password");
        return false;
      }
      ok = header(6) && body_.put8(kEapTypeMsChapV2) && body_.put8(3);
    } else if (opcode == 4) {   // Failure: "E=691 R=0 C=... V=3 M=..."
      const StringView text(in.rest());
      Line l;
      l << "the server refused the user name or password";
      if (text.starts_with("E=648")) l << " (the password has expired)";
      else if (text.starts_with("E=647")) l << " (the account is disabled)";
      else if (text.starts_with("E=649")) l << " (no dial-in permission)";
      const uint64_t m = text.find("M=");
      if (m != StringView::npos) l << ": " << text.substr(m + 2).first(text.size() - m - 2 < 120 ? text.size() - m - 2 : 120);
      fail(TunnelError::Authentication, l.view());
      return false;
    } else {
      fail(TunnelError::Protocol, "an unknown MS-CHAPv2 message");
      return false;
    }
  } else {
    // Another method: ask for MS-CHAPv2 (Legacy Nak, RFC 3748 5.3.1).
    ok = header(6) && body_.put8(kEapTypeNak) && body_.put8(kEapTypeMsChapV2);
    Line l;
    l << "IKEv2: the server offered EAP method ";
    l.num(type) << "; asking for MS-CHAPv2";
    log(l.view());
  }
  if (!ok) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  if (!chain.add(kPayloadEap, body_.view())) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return send_request(*ike_, Purpose::Auth, kExchangeAuth, chain.first(), build_.view());
}

bool Ikev2Tunnel::send_auth_final() {
  uint8_t idi[4 + Identity::kMaxBytes] = {local_id_.type, 0, 0, 0};
  ByteView(idi).subview(4, local_id_.length).copy_from(local_id_.view());
  if (!auth_octets(*ike_, true, ConstByteView(idi, 4 + local_id_.length), &body2_)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  uint8_t value[crypto::kMaxHashSize];
  psk_auth(ConstByteView(msk_), body2_.view(), value);
  body_.clear();
  const uint8_t head[4] = {kAuthPsk, 0, 0, 0};
  build_.clear();
  ChainBuilder chain(build_);
  if (!body_.append(ConstByteView(head)) || !body_.append(ConstByteView(value, ike_->prf_bytes)) || !chain.add(kPayloadAuth, body_.view())) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return send_request(*ike_, Purpose::AuthFinal, kExchangeAuth, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_auth_final(const Payloads& p) {
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify) continue;
    Notify n;
    if (!parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyAuthenticationFailed) {
      fail(TunnelError::Authentication, "the server refused the authentication (AUTHENTICATION_FAILED)");
      return;
    }
    if (n.type == kNotifyAuthLifetime && n.data.size() == 4) {
      const uint64_t seconds = get32(n.data.data());
      reauth_at_ms_ = env_.transport->now_ms() + (seconds > 60 ? seconds - 30 : seconds) * 1000;
    }
  }
  const Payload* auth = p.find(kPayloadAuth);
  if (!auth || auth->body.size() < 5 || auth->body[0] != kAuthPsk) {
    fail(TunnelError::Protocol, "the server's final IKE_AUTH answer lacks the AUTH made with the EAP keys");
    return;
  }
  // The server's octets use the IDr of its first answer (the final one does not repeat it), kept in server_idr_.
  uint8_t expected[crypto::kMaxHashSize];
  ByteBuffer octets(alloc_);
  if (!auth_octets(*ike_, false, ConstByteView(server_idr_, server_idr_bytes_), &octets)) {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  psk_auth(ConstByteView(msk_), octets.view(), expected);
  if (auth->body.size() - 4 != ike_->prf_bytes || !crypto::equal_constant_time(expected, auth->body.data() + 4, ike_->prf_bytes)) {
    fail(TunnelError::ServerIdentity, "the server's AUTH after EAP is wrong");
    return;
  }
  (void)complete_child(p);
}


// ---------------------------------------------------------------- the CHILD SA

uint32_t Ikev2Tunnel::new_spi32() {
  for (;;) {
    uint8_t b[4];
    if (!env_.random->fill(ByteView(b))) [[unlikely]] return 0x01000001u;
    const uint32_t spi = get32(b);
    if (spi >= 256 && !find_child_in(spi)) return spi;   // (SPIs 1..255 are reserved, RFC 4303 2.1)
  }
}

uint64_t Ikev2Tunnel::new_spi64() {
  uint8_t b[8];
  if (!env_.random->fill(ByteView(b))) [[unlikely]] return 0x0102030405060708ull;
  const uint64_t spi = (uint64_t{get32(b)} << 32) | get32(b + 4);
  return spi ? spi : 1;
}

uint64_t Ikev2Tunnel::jittered(uint64_t seconds) const {
  // Up to a tenth earlier, so that both ends do not rekey at the same moment.
  uint8_t b[2] = {};
  (void)env_.random->fill(ByteView(b));
  const uint64_t ms = seconds * 1000;
  return ms - (ms / 10) * get16(b) / 65535;
}

ChildSa* Ikev2Tunnel::find_child_in(uint32_t spi) {
  for (UniquePointer<ChildSa>& c : children_)
    if (c && c->in.spi() == spi) return c.get();
  return nullptr;
}

ChildSa* Ikev2Tunnel::find_child_out(uint32_t spi) {
  for (UniquePointer<ChildSa>& c : children_)
    if (c && c->out.spi() == spi) return c.get();
  return nullptr;
}

void Ikev2Tunnel::remove_child(ChildSa* child) {
  for (UniquePointer<ChildSa>& c : children_)
    if (c && c.get() == child) {
      if (current_ == child) current_ = nullptr;
      c->in.wipe();
      c->out.wipe();
      c = UniquePointer<ChildSa>();
    }
}

ChildSa* Ikev2Tunnel::install_child(const Suite& suite, uint32_t our_spi, uint32_t their_spi, bool we_initiated, ConstByteView shared, ConstByteView ni,
                                    ConstByteView nr) {
  // KEYMAT = prf+(SK_d, [g^ir (new)] | Ni | Nr) (RFC 7296 2.17): the initiator-to-responder keys first, encryption then integrity.
  const uint32_t encr = encryption_key_bytes(suite.encryption, suite.key_bits), integ = is_aead(suite.encryption) ? 0 : integrity_key_bytes(suite.integrity);
  uint8_t seed[256 + 256 + 256];
  uint8_t keymat[2 * (36 + 64)];
  if (shared.size() > sizeof seed - ni.size() - nr.size() || ni.size() + nr.size() > sizeof seed) [[unlikely]] return nullptr;
  ByteView sv(seed);
  sv.first(shared.size()).copy_from(shared);
  sv.subview(shared.size(), ni.size()).copy_from(ni);
  sv.subview(shared.size() + ni.size(), nr.size()).copy_from(nr);
  const uint64_t total = 2ull * (encr + integ);
  const bool expanded = total <= sizeof keymat && prf_plus(ike_->suite.prf, ConstByteView(ike_->sk_d, ike_->prf_bytes),
                                                            ConstByteView(seed, shared.size() + ni.size() + nr.size()), ByteView(keymat).first(total));
  wipe_bytes(ByteView(seed));
  if (!expanded) [[unlikely]] return nullptr;
  const ConstByteView ei(keymat, encr), ai(keymat + encr, integ), er(keymat + encr + integ, encr), ar(keymat + 2 * encr + integ, integ);
  UniquePointer<ChildSa>* slot = nullptr;
  for (UniquePointer<ChildSa>& c : children_)
    if (!c) {
      slot = &c;
      break;
    }
  if (!slot) {
    // (Four at once only when the server rekeys faster than it deletes: drop the oldest that is not current.)
    for (UniquePointer<ChildSa>& c : children_)
      if (c.get() != current_) {
        remove_child(c.get());
        slot = &c;
        break;
      }
  }
  if (!slot) [[unlikely]] {
    wipe_bytes(ByteView(keymat));
    return nullptr;
  }
  *slot = UniquePointer<ChildSa>::make(alloc_);
  ChildSa* child = slot->get();
  if (!child) [[unlikely]] {
    wipe_bytes(ByteView(keymat));
    return nullptr;
  }
  child->suite = suite;
  const bool ok = child->out.init(suite, their_spi, we_initiated ? ei : er, we_initiated ? ai : ar, 0) &&
                  child->in.init(suite, our_spi, we_initiated ? er : ei, we_initiated ? ar : ai, replay_window_);
  wipe_bytes(ByteView(keymat));
  if (!ok) [[unlikely]] {
    remove_child(child);
    return nullptr;
  }
  child->created_ms = env_.transport->now_ms();
  child->rekey_at_ms = esp_rekey_s_ ? child->created_ms + jittered(esp_rekey_s_) : 0;
  return child;
}

void Ikev2Tunnel::update_mtu() {
  if (!current_) return;
  if (configured_mtu_) {
    addresses_.mtu = static_cast<uint16_t>(configured_mtu_);
    return;
  }
  const uint32_t max = transport_.max_esp_packet(), overhead = current_->out.max_overhead();
  const uint32_t room = max > overhead ? max - overhead : 576;
  addresses_.mtu = static_cast<uint16_t>(room < 1400 ? room : 1400);
}

bool Ikev2Tunnel::complete_child(const Payloads& p) {
  const Payload* sa = p.find(kPayloadSa);
  const Payload* tsi = p.find(kPayloadTsi);
  const Payload* tsr = p.find(kPayloadTsr);
  if (!sa || !tsi || !tsr) {
    for (uint32_t i = 0; i < p.count; ++i) {
      Notify n;
      if (p.items[i].type == kPayloadNotify && parse_notify(p.items[i].body, &n) && notify_is_error(n.type)) {
        Line l;
        l << "the server did not set up the tunnel: " << notify_name(n.type);
        fail(n.type == kNotifyNoProposalChosen ? TunnelError::Unsupported : TunnelError::Protocol, l.view());
        return false;
      }
    }
    fail(TunnelError::Protocol, "the server's answer lacks the ESP SA or traffic selectors");
    return false;
  }
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!parse_sa(sa->body, &in) || !accept_chosen(in, kProtocolEsp, esp_proposals_, false, &suite, spi, &spi_bytes) || spi_bytes != 4 ||
      suite.group != DhGroup::None) {
    fail(TunnelError::Protocol, "the server chose an ESP proposal that was not offered");
    return false;
  }
  if (!parse_ts(tsi->body, &tsi_) || !parse_ts(tsr->body, &tsr_) || tsi_.count == 0 || tsr_.count == 0) {
    fail(TunnelError::Protocol, "the server's traffic selectors are malformed");
    return false;
  }
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type == kPayloadNotify && parse_notify(p.items[i].body, &n) && n.type == kNotifyUseTransportMode) {
      fail(TunnelError::Protocol, "the server set up transport mode, not a tunnel");
      return false;
    }
  }
  // What the server gave this end.
  TunnelAddresses a;
  a.mtu = addresses_.mtu;
  bool have_mask = false;
  if (const Payload* cp = p.find(kPayloadCp); cp && cp->body.size() >= 4 && cp->body[0] == kCfgReply) {
    ByteReader r(cp->body.subview(4));
    while (r.ok() && !r.at_end()) {
      const uint16_t type = r.be16() & 0x7FFF, length = r.be16();
      const ConstByteView v = r.take(length);
      if (!r.ok()) break;
      if (type == kCfgInternalIp4Address && length == 4 && a.ipv4.is_unspecified()) {
        a.ipv4 = Ipv4Address::make(v[0], v[1], v[2], v[3]);
      } else if (type == kCfgInternalIp4Netmask && length == 4) {
        uint8_t prefix = 32;
        if (netmask_length(Ipv4Address::make(v[0], v[1], v[2], v[3]), &prefix)) {
          a.ipv4_prefix = prefix;
          have_mask = true;
        }
      } else if (type == kCfgInternalIp4Dns && length == 4) {
        (void)a.add_dns(IpAddress(Ipv4Address::make(v[0], v[1], v[2], v[3])));
      } else if (type == kCfgInternalIp6Address && length == 17 && a.ipv6.is_unspecified()) {
        ByteView(a.ipv6.bytes).copy_from(v.first(16));
        a.ipv6_prefix = v[16] > 128 ? 128 : v[16];
      } else if (type == kCfgInternalIp6Dns && length == 16) {
        Ipv6Address d;
        ByteView(d.bytes).copy_from(v);
        (void)a.add_dns(IpAddress(d));
      } else if (type == kCfgInternalIp4Subnet && length == 8) {
        IpPrefix prefix;
        prefix.address = IpAddress(Ipv4Address::make(v[0], v[1], v[2], v[3]));
        if (netmask_length(Ipv4Address::make(v[4], v[5], v[6], v[7]), &prefix.length)) {
          prefix.normalize();
          (void)a.add_route(prefix);
        }
      } else if (type == kCfgInternalIp6Subnet && length == 17) {
        IpPrefix prefix;
        Ipv6Address net;
        ByteView(net.bytes).copy_from(v.first(16));
        prefix.address = IpAddress(net);
        prefix.length = v[16] > 128 ? 128 : v[16];
        prefix.normalize();
        (void)a.add_route(prefix);
      } else if (type == kCfgInternalDnsDomain && length > 0 && a.domain_view().empty()) {
        (void)a.set_domain(StringView(v));
      }
    }
  }
  if (!have_mask) a.ipv4_prefix = 32;
  if (a.ipv4.is_unspecified() && a.ipv6.is_unspecified()) {
    fail(TunnelError::Protocol, "the server assigned no address to this end (no virtual IP)");
    return false;
  }
  for (uint32_t i = 0; i < tsr_.count; ++i) {
    IpPrefix prefixes[TunnelAddresses::kMaxRoutes];
    const int32_t n = range_to_prefixes(tsr_.items[i], prefixes, TunnelAddresses::kMaxRoutes);
    for (int32_t k = 0; k < n; ++k) {
      if (prefixes[k].length == 0) a.default_route = true;
      else (void)a.add_route(prefixes[k]);
    }
  }
  ChildSa* child = install_child(suite, initial_child_spi_, get32(spi), true, {}, ConstByteView(ni_), ConstByteView(nr_, nr_bytes_));
  if (!child) {
    fail(TunnelError::Internal, "the ESP keys could not be made");
    return false;
  }
  current_ = child;
  addresses_ = a;
  update_mtu();
  const uint64_t now = env_.transport->now_ms();
  stats_.handshake_ms = now;
  ike_rekey_at_ms_ = ike_rekey_s_ ? now + jittered(ike_rekey_s_) : 0;
  last_received_ms_ = now;
  Line d;
  d << "IKEv2 " << encryption_name(ike_->suite.encryption, ike_->suite.key_bits) << "; ESP " << encryption_name(suite.encryption, suite.key_bits);
  if (!is_aead(suite.encryption)) d << "/" << integrity_name(suite.integrity);
  if (transport_.encapsulated()) d << ", NAT-T";
  const StringView dv = d.view();
  const uint64_t n = dv.size() < sizeof description_ - 1 ? dv.size() : sizeof description_ - 1;
  ArrayView<char>(description_, sizeof description_).first(n).copy_from(dv.chars().first(n));
  description_[n] = 0;
  Line l;
  l << "IKEv2: connected; ESP SA in 0x";
  l.hex(child->in.spi(), 8) << " out 0x";
  l.hex(child->out.spi(), 8) << ", " << encryption_name(suite.encryption, suite.key_bits);
  if (!is_aead(suite.encryption)) l << "/" << integrity_name(suite.integrity);
  l << "; MTU ";
  l.num(addresses_.mtu);
  l << (a.default_route ? ", all traffic" : ", split tunnel");
  log(l.view());
  wipe_handshake();
  reauthenticating_ = false;
  state_ = TunnelState::Up;
  return true;
}

void Ikev2Tunnel::wipe_handshake() {
  dh_.wipe();
  wipe_bytes(ByteView(auth_challenge_));
  wipe_bytes(ByteView(peer_challenge_));
  wipe_bytes(ByteView(nt_response_));
  wipe_bytes(ByteView(msk_));
  have_msk_ = false;
  message1_.clear();
  message2_.clear();
}

// ---------------------------------------------------------------- requests and responses

uint32_t Ikev2Tunnel::fragment_limit() const {
  if (!server_fragmentation_) return 0;
  const uint32_t overhead = (env_.server_address.v6 ? 40 : 20) + 8 + (transport_.encapsulated() ? 4 : 0);
  const uint32_t limit = fragment_size_ > overhead ? fragment_size_ - overhead : 0;
  const uint32_t max = transport_.max_ike_message();
  return limit < max ? limit : max;
}

void Ikev2Tunnel::send_datagrams(const Datagrams& d) {
  for (uint32_t i = 0; i < d.count(); ++i) (void)transport_.send_ike(d.at(i));
}

bool Ikev2Tunnel::send_request(IkeSa& sa, Purpose purpose, uint8_t exchange, uint8_t first, ConstByteView inner) {
  Header h;
  h.spi_i = sa.spi_i;
  h.spi_r = sa.spi_r;
  h.exchange = exchange;
  h.flags = sa.flags();
  h.message_id = sa.next_request_id;
  if (!seal(h, first, inner, sa.out, *env_.random, fragment_limit(), &pending_.datagrams)) [[unlikely]] {
    fail(TunnelError::Internal, "an IKE message could not be made");
    return false;
  }
  for (uint32_t i = 0; i < pending_.datagrams.count(); ++i)
    if (pending_.datagrams.at(i).size() > transport_.max_ike_message()) [[unlikely]] {
      fail(TunnelError::Protocol, "an IKE message is too large for one datagram and the server does not do IKE fragmentation");
      return false;
    }
  pending_.purpose = purpose;
  pending_.sa = &sa;
  pending_.message_id = sa.next_request_id++;
  pending_.tries = 0;
  pending_.first_ms = env_.transport->now_ms();
  pending_.next_ms = pending_.first_ms + retransmit_ms_;
  send_datagrams(pending_.datagrams);
  return true;
}

bool Ikev2Tunnel::respond(IkeSa& sa, const Header& request, uint8_t first, ConstByteView inner) {
  Header h;
  h.spi_i = sa.spi_i;
  h.spi_r = sa.spi_r;
  h.exchange = request.exchange;
  h.flags = static_cast<uint8_t>(sa.flags() | kFlagResponse);
  h.message_id = request.message_id;
  if (!seal(h, first, inner, sa.out, *env_.random, fragment_limit(), &sa.response)) [[unlikely]] return false;
  sa.has_response = true;
  sa.peer_request_id = request.message_id + 1;
  send_datagrams(sa.response);
  return true;
}

bool Ikev2Tunnel::respond_notify(IkeSa& sa, const Header& request, uint16_t type, ConstByteView data) {
  build_.clear();
  ChainBuilder chain(build_);
  return build_notify(&body_, 0, {}, type, data) && chain.add(kPayloadNotify, body_.view()) && respond(sa, request, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_ike(ConstByteView message) {
  Header h;
  if (!parse_header(message, &h)) return;
  if (h.exchange == kExchangeSaInit) {
    if (pending_.purpose == Purpose::SaInit && (h.flags & kFlagResponse) && h.spi_i == spi_i_ && h.message_id == 0) handle_sa_init_response(message, h);
    return;
  }
  IkeSa* sa = nullptr;
  if (ike_ && h.spi_i == ike_->spi_i && h.spi_r == ike_->spi_r) sa = ike_.get();
  else if (old_ike_ && h.spi_i == old_ike_->spi_i && h.spi_r == old_ike_->spi_r) sa = old_ike_.get();
  if (!sa || (h.next_payload != kPayloadSk && h.next_payload != kPayloadSkf)) return;
  const bool response = (h.flags & kFlagResponse) != 0;
  // The I flag names the original initiator of this SA: the other end's messages carry it exactly when this end is not the initiator.
  if (((h.flags & kFlagInitiator) != 0) == sa->initiator) return;
  if (response) {
    if (pending_.purpose == Purpose::None || pending_.purpose == Purpose::SaInit || pending_.sa != sa || h.message_id != pending_.message_id) return;
  } else {
    if (sa->has_response && h.message_id + 1 == sa->peer_request_id) {
      // A retransmitted request: the same answer again (after checking it is genuine).
      Payloads outer;
      scratch_.clear();
      if (parse_chain(h.next_payload, message.subview(kHeaderBytes), &outer) && outer.count == 1 && open(message, outer.items[0], sa->in, &scratch_))
        send_datagrams(sa->response);
      return;
    }
    if (h.message_id != sa->peer_request_id) return;
  }
  Payloads outer;
  if (!parse_chain(h.next_payload, message.subview(kHeaderBytes), &outer) || outer.count != 1) return;
  scratch_.clear();
  if (!open(message, outer.items[0], sa->in, &scratch_)) return;   // (does not authenticate: dropped)
  ConstByteView chain = scratch_.view();
  uint8_t first = outer.items[0].next;
  if (outer.items[0].type == kPayloadSkf) {
    const ConstByteView f = outer.items[0].body;
    if (f.size() < 4) return;
    const int r = assembly_.add(h.message_id, response, static_cast<uint16_t>(get16(f.data())), static_cast<uint16_t>(get16(f.data() + 2)), first,
                                scratch_.view(), &joined_, &first);
    if (r != 1) return;
    chain = joined_.view();
  }
  Payloads p;
  last_received_ms_ = env_.transport->now_ms();
  if (!parse_chain(first, chain, &p)) {
    if (!response) (void)respond_notify(*sa, h, kNotifyInvalidSyntax, {});
    else fail(TunnelError::Protocol, "the server sent a malformed IKE message");
    return;
  }
  if (p.unsupported_critical) {
    if (!response) {
      const uint8_t type = p.unsupported_critical;
      (void)respond_notify(*sa, h, kNotifyUnsupportedCriticalPayload, ConstByteView(&type, 1));
    } else {
      fail(TunnelError::Protocol, "the server sent a critical payload this client does not know");
    }
    return;
  }
  if (response) handle_response(*sa, h, p);
  else handle_request(*sa, h, p);
}

void Ikev2Tunnel::handle_response(IkeSa& sa, const Header&, const Payloads& p) {
  const Purpose purpose = pending_.purpose;
  pending_.purpose = Purpose::None;
  switch (purpose) {
    case Purpose::Auth: handle_auth_response(p); break;
    case Purpose::AuthFinal: handle_auth_final(p); break;
    case Purpose::Dpd: break;
    case Purpose::RekeyChild:
    case Purpose::CreateChild: handle_rekey_child_response(p); break;
    case Purpose::RekeyIke: handle_rekey_ike_response(p); break;
    case Purpose::DeleteChild:
      if (ChildSa* c = find_child_in(pending_.old_spi)) remove_child(c);
      break;
    case Purpose::DeleteIke:
      if (&sa == old_ike_.get()) old_ike_ = UniquePointer<IkeSa>();
      else if (stopping_) closed("IKEv2: disconnected");
      break;
    case Purpose::None:
    case Purpose::SaInit: break;
  }
}

void Ikev2Tunnel::handle_request(IkeSa& sa, const Header& h, const Payloads& p) {
  if (h.exchange == kExchangeInformational) answer_informational(sa, h, p);
  else if (h.exchange == kExchangeCreateChild) answer_create_child(sa, h, p);
  else (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
}

void Ikev2Tunnel::answer_informational(IkeSa& sa, const Header& h, const Payloads& p) {
  bool delete_ike = false;
  uint8_t ours[4 * 16];
  uint32_t our_count = 0;
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadDelete) continue;
    ByteReader r(p.items[i].body);
    const uint8_t protocol = r.u8(), spi_bytes = r.u8();
    const uint16_t count = r.be16();
    if (!r.ok()) continue;
    if (protocol == kProtocolIke) {
      delete_ike = true;
      continue;
    }
    if (protocol != kProtocolEsp || spi_bytes != 4) continue;
    for (uint32_t k = 0; k < count; ++k) {
      const uint32_t spi = r.be32();
      if (!r.ok()) break;
      ChildSa* c = find_child_out(spi);
      if (!c) continue;
      if (our_count < 16) put32(ours + 4 * our_count++, c->in.spi());
      remove_child(c);
    }
  }
  build_.clear();
  ChainBuilder chain(build_);
  if (our_count) {
    uint8_t head[4] = {kProtocolEsp, 4, 0, 0};
    put16(head + 2, our_count);
    if (!chain.add2(kPayloadDelete, ConstByteView(head), ConstByteView(ours, 4 * our_count))) return;
  }
  (void)respond(sa, h, chain.first(), build_.view());
  if (delete_ike) {
    if (&sa == old_ike_.get()) {
      if (pending_.sa == &sa) pending_.purpose = Purpose::None;
      want_delete_old_ike_ = false;
      old_ike_ = UniquePointer<IkeSa>();
    } else if (&sa == ike_.get()) {
      closed("IKEv2: the server closed the connection");
    }
    return;
  }
  if (!current_) {
    // (A replaced SA's successor may already be current; otherwise pick any that is left, or make a new one.)
    for (UniquePointer<ChildSa>& c : children_)
      if (c) current_ = c.get();
    if (!current_ && state_ == TunnelState::Up && !stopping_) want_create_child_ = true;
  }
}

void Ikev2Tunnel::answer_create_child(IkeSa& sa, const Header& h, const Payloads& p) {
  if (&sa != ike_.get() || state_ != TunnelState::Up) {
    (void)respond_notify(sa, h, kNotifyTemporaryFailure, {});
    return;
  }
  const Payload* sap = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  ProposalsIn in;
  if (!sap || !nonce || nonce->body.size() < 16 || nonce->body.size() > 256 || !parse_sa(sap->body, &in) || in.count == 0) {
    (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
    return;
  }
  // A collision with a rekey of this end's (RFC 7296 2.25): the server is asked to try again later.
  if (pending_.purpose == Purpose::RekeyIke || pending_.purpose == Purpose::RekeyChild || pending_.purpose == Purpose::CreateChild) {
    (void)respond_notify(sa, h, kNotifyTemporaryFailure, {});
    return;
  }
  uint8_t nr[kNonceBytes];
  if (!env_.random->fill(ByteView(nr))) [[unlikely]] return;
  DhKey dh;
  uint8_t shared[256];
  uint32_t shared_bytes = 0;
  auto key_exchange = [&](DhGroup group) -> bool {   // false: answered with an error
    if (!ke || ke->body.size() < 4) {
      (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
      return false;
    }
    if (get16(ke->body.data()) != static_cast<uint32_t>(group)) {
      uint8_t g[2];
      put16(g, static_cast<uint32_t>(group));
      (void)respond_notify(sa, h, kNotifyInvalidKePayload, ConstByteView(g));
      return false;
    }
    shared_bytes = dh_shared_bytes(group);
    if (!dh.generate(group, *env_.random) || !dh.shared_secret(ke->body.subview(4), ByteView(shared).first(shared_bytes))) {
      (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
      return false;
    }
    return true;
  };
  if (in.items[0].protocol == kProtocolIke) {
    Suite suite;
    const ProposalIn* chosen = nullptr;
    if (!select_proposal(in, kProtocolIke, ike_proposals_, true, &suite, &chosen) || chosen->spi_bytes != 8) {
      (void)respond_notify(sa, h, kNotifyNoProposalChosen, {});
      return;
    }
    if (!key_exchange(suite.group)) return;
    UniquePointer<IkeSa> fresh = UniquePointer<IkeSa>::make(alloc_, alloc_);
    if (!fresh) [[unlikely]] return;
    uint64_t their = 0;
    for (uint32_t i = 0; i < 8; ++i) their = (their << 8) | chosen->spi[i];
    fresh->spi_i = their;
    fresh->spi_r = new_spi64();
    fresh->initiator = false;
    fresh->suite = suite;
    // SKEYSEED = prf(SK_d (old), g^ir (new) | Ni | Nr), with the old SA's PRF (RFC 7296 2.18).
    const bool derived = derive_ike(*fresh, sa.suite.prf, ConstByteView(sa.sk_d, sa.prf_bytes), ConstByteView(shared, shared_bytes), nonce->body,
                                    ConstByteView(nr), nonce->body, ConstByteView(nr));
    wipe_bytes(ByteView(shared));
    if (!derived) [[unlikely]] return;
    build_.clear();
    ChainBuilder chain(build_);
    uint8_t spi[8];
    put64(spi, fresh->spi_r);
    uint8_t ke_head[4] = {0, 0, 0, 0};
    put16(ke_head, static_cast<uint32_t>(suite.group));
    if (!build_sa_chosen(&body_, kProtocolIke, chosen->number, suite, ConstByteView(spi), true) || !chain.add(kPayloadSa, body_.view()) ||
        !chain.add(kPayloadNonce, ConstByteView(nr)) || !chain.add2(kPayloadKe, ConstByteView(ke_head), dh.public_value()))
      return;
    if (!respond(sa, h, chain.first(), build_.view())) return;
    // The old SA stays until the server deletes it; this end's requests move to the new one.
    if (pending_.purpose != Purpose::None && pending_.sa == &sa) pending_.purpose = Purpose::None;
    old_ike_ = util::move(ike_);
    ike_ = util::move(fresh);
    ike_->next_request_id = 0;
    ike_rekey_at_ms_ = ike_rekey_s_ ? env_.transport->now_ms() + jittered(ike_rekey_s_) : 0;
    ++stats_.rekeys;
    Line l;
    l << "IKEv2: the server rekeyed the IKE SA (" << encryption_name(suite.encryption, suite.key_bits) << ", " << dh_name(suite.group) << ")";
    log(l.view());
    return;
  }
  // A CHILD SA: only the rekeying of one (an additional SA is not taken).
  const ChildSa* old = nullptr;
  bool rekey = false;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || n.type != kNotifyRekeySa) continue;
    rekey = true;
    if (n.protocol == kProtocolEsp && n.spi.size() == 4) old = find_child_out(get32(n.spi.data()));
  }
  if (!rekey) {
    (void)respond_notify(sa, h, kNotifyNoAdditionalSas, {});
    return;
  }
  if (!old) {
    (void)respond_notify(sa, h, kNotifyChildSaNotFound, {});
    return;
  }
  const Payload* tsi = p.find(kPayloadTsi);
  const Payload* tsr = p.find(kPayloadTsr);
  // The server is the initiator of this exchange: its TSi is the server's side, its TSr this end's.
  TrafficSelectors server_side, our_side;
  if (!tsi || !tsr || !parse_ts(tsi->body, &server_side) || !parse_ts(tsr->body, &our_side)) {
    (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
    return;
  }
  Suite suite;
  const ProposalIn* chosen = nullptr;
  if (!select_proposal(in, kProtocolEsp, esp_proposals_, ke != nullptr, &suite, &chosen) || chosen->spi_bytes != 4) {
    (void)respond_notify(sa, h, kNotifyNoProposalChosen, {});
    return;
  }
  if (ke && !key_exchange(suite.group)) return;
  const uint32_t our_spi = new_spi32();
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t spi[4];
  put32(spi, our_spi);
  bool ok = build_sa_chosen(&body_, kProtocolEsp, chosen->number, suite, ConstByteView(spi), ke != nullptr) && chain.add(kPayloadSa, body_.view()) &&
            chain.add(kPayloadNonce, ConstByteView(nr));
  if (ke) {
    uint8_t ke_head[4] = {0, 0, 0, 0};
    put16(ke_head, static_cast<uint32_t>(suite.group));
    ok = ok && chain.add2(kPayloadKe, ConstByteView(ke_head), dh.public_value());
  }
  ok = ok && chain.add(kPayloadTsi, tsi->body) && chain.add(kPayloadTsr, tsr->body);
  if (!ok || !respond(sa, h, chain.first(), build_.view())) {
    wipe_bytes(ByteView(shared));
    return;
  }
  const uint32_t their_spi = get32(chosen->spi);
  ChildSa* child = install_child(suite, our_spi, their_spi, false, ConstByteView(shared, shared_bytes), nonce->body, ConstByteView(nr));
  wipe_bytes(ByteView(shared));
  if (!child) [[unlikely]] return;
  current_ = child;
  tsi_ = our_side;
  tsr_ = server_side;
  update_mtu();
  ++stats_.rekeys;
  Line l;
  l << "IKEv2: the server rekeyed the ESP SA; in 0x";
  l.hex(our_spi, 8) << " out 0x";
  l.hex(their_spi, 8);
  log(l.view());
}

// ---------------------------------------------------------------- rekeying, liveness, deletion

bool Ikev2Tunnel::start_rekey_child(bool create) {
  if (!create && !current_) return false;
  pending_.new_spi = new_spi32();
  pending_.old_spi = create ? 0 : current_->in.spi();
  if (!env_.random->fill(ByteView(pending_.nonce))) [[unlikely]] return false;
  DhGroup group = DhGroup::None;
  if (pfs_) {
    for (uint32_t i = 0; i < esp_proposals_.count && group == DhGroup::None; ++i)
      if (esp_proposals_.items[i].group_count) group = esp_proposals_.items[i].groups[0];
    if (child_group_ != DhGroup::None) group = child_group_;
    if (!pending_.dh.generate(group, *env_.random)) [[unlikely]] return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = true;
  if (!create) {
    uint8_t old[4];
    put32(old, pending_.old_spi);
    ok &= build_notify(&body_, kProtocolEsp, ConstByteView(old), kNotifyRekeySa, {}) && chain.add(kPayloadNotify, body_.view());
  }
  uint8_t spi[4];
  put32(spi, pending_.new_spi);
  ok &= build_sa(&body_, kProtocolEsp, esp_proposals_, ConstByteView(spi), pfs_) && chain.add(kPayloadSa, body_.view());
  ok &= chain.add(kPayloadNonce, ConstByteView(pending_.nonce));
  if (pfs_) {
    uint8_t ke_head[4] = {0, 0, 0, 0};
    put16(ke_head, static_cast<uint32_t>(group));
    ok &= chain.add2(kPayloadKe, ConstByteView(ke_head), pending_.dh.public_value());
  }
  ok &= build_ts(&body_, tsi_) && chain.add(kPayloadTsi, body_.view()) && build_ts(&body_, tsr_) && chain.add(kPayloadTsr, body_.view());
  if (!ok) [[unlikely]] return false;
  return send_request(*ike_, create ? Purpose::CreateChild : Purpose::RekeyChild, kExchangeCreateChild, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_rekey_child_response(const Payloads& p) {
  const bool create = pending_.old_spi == 0;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || !notify_is_error(n.type)) continue;
    bool again_now = false;
    if (n.type == kNotifyInvalidKePayload && n.data.size() == 2 && pfs_) {
      // Ask again with the group the server wants, if it was offered.
      const DhGroup wanted = static_cast<DhGroup>(get16(n.data.data()));
      for (uint32_t k = 0; k < esp_proposals_.count; ++k)
        for (uint32_t g = 0; g < esp_proposals_.items[k].group_count; ++g)
          if (esp_proposals_.items[k].groups[g] == wanted && child_group_ != wanted) {
            child_group_ = wanted;
            again_now = true;
          }
    }
    Line l;
    l << "IKEv2: the server refused to " << (create ? "create" : "rekey") << " the ESP SA (" << notify_name(n.type) << "); trying again "
      << (again_now ? "with its group" : "later");
    log(l.view());
    pending_.dh.wipe();
    if (create) want_create_child_ = true;
    else if (current_) current_->rekey_at_ms = env_.transport->now_ms() + (again_now ? 0 : 10000);
    return;
  }
  const Payload* sa = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!sa || !nonce || nonce->body.size() < 16 || nonce->body.size() > 256 || !parse_sa(sa->body, &in) ||
      !accept_chosen(in, kProtocolEsp, esp_proposals_, pfs_, &suite, spi, &spi_bytes) || spi_bytes != 4) {
    fail(TunnelError::Protocol, "the server's answer to an ESP rekey is malformed");
    return;
  }
  uint8_t shared[256];
  uint32_t shared_bytes = 0;
  if (pfs_) {
    shared_bytes = dh_shared_bytes(suite.group);
    if (!ke || ke->body.size() < 4 || get16(ke->body.data()) != static_cast<uint32_t>(suite.group) || suite.group != pending_.dh.group() ||
        !pending_.dh.shared_secret(ke->body.subview(4), ByteView(shared).first(shared_bytes))) {
      fail(TunnelError::Protocol, "the server's key exchange for an ESP rekey is invalid");
      return;
    }
    pending_.dh.wipe();
  }
  if (const Payload* tsi = p.find(kPayloadTsi)) (void)parse_ts(tsi->body, &tsi_);
  if (const Payload* tsr = p.find(kPayloadTsr)) (void)parse_ts(tsr->body, &tsr_);
  ChildSa* child = install_child(suite, pending_.new_spi, get32(spi), true, ConstByteView(shared, shared_bytes), ConstByteView(pending_.nonce), nonce->body);
  wipe_bytes(ByteView(shared));
  if (!child) [[unlikely]] {
    fail(TunnelError::Internal, "the ESP keys could not be made");
    return;
  }
  current_ = child;
  update_mtu();
  if (!create) {
    want_delete_child_ = pending_.old_spi;
    ++stats_.rekeys;
  }
  Line l;
  l << "IKEv2: ESP SA " << (create ? "created" : "rekeyed") << "; in 0x";
  l.hex(child->in.spi(), 8) << " out 0x";
  l.hex(child->out.spi(), 8);
  if (pfs_) l << ", PFS " << dh_name(suite.group);
  log(l.view());
}

bool Ikev2Tunnel::start_rekey_ike() {
  pending_.new_ike_spi = new_spi64();
  if (!env_.random->fill(ByteView(pending_.nonce))) [[unlikely]] return false;
  const DhGroup group = group_ != DhGroup::None ? group_ : ike_->suite.group;
  if (!pending_.dh.generate(group, *env_.random)) [[unlikely]] return false;
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t spi[8];
  put64(spi, pending_.new_ike_spi);
  uint8_t ke_head[4] = {0, 0, 0, 0};
  put16(ke_head, static_cast<uint32_t>(group));
  if (!build_sa(&body_, kProtocolIke, ike_proposals_, ConstByteView(spi), true) || !chain.add(kPayloadSa, body_.view()) ||
      !chain.add(kPayloadNonce, ConstByteView(pending_.nonce)) || !chain.add2(kPayloadKe, ConstByteView(ke_head), pending_.dh.public_value()))
    [[unlikely]] return false;
  return send_request(*ike_, Purpose::RekeyIke, kExchangeCreateChild, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_rekey_ike_response(const Payloads& p) {
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || !notify_is_error(n.type)) continue;
    pending_.dh.wipe();
    if (n.type == kNotifyInvalidKePayload && n.data.size() == 2) {
      group_ = static_cast<DhGroup>(get16(n.data.data()));
      ike_rekey_at_ms_ = env_.transport->now_ms();
    } else {
      ike_rekey_at_ms_ = env_.transport->now_ms() + 10000;
    }
    Line l;
    l << "IKEv2: the server refused to rekey the IKE SA (" << notify_name(n.type) << "); trying again";
    log(l.view());
    return;
  }
  const Payload* sa = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!sa || !nonce || !ke || nonce->body.size() < 16 || nonce->body.size() > 256 || ke->body.size() < 4 || !parse_sa(sa->body, &in) ||
      !accept_chosen(in, kProtocolIke, ike_proposals_, true, &suite, spi, &spi_bytes) || spi_bytes != 8 || suite.group != pending_.dh.group() ||
      get16(ke->body.data()) != static_cast<uint32_t>(suite.group)) {
    fail(TunnelError::Protocol, "the server's answer to an IKE rekey is malformed");
    return;
  }
  uint8_t shared[256];
  const uint32_t shared_bytes = dh_shared_bytes(suite.group);
  if (!pending_.dh.shared_secret(ke->body.subview(4), ByteView(shared).first(shared_bytes))) {
    fail(TunnelError::Protocol, "the server's key exchange for an IKE rekey is invalid");
    return;
  }
  pending_.dh.wipe();
  UniquePointer<IkeSa> fresh = UniquePointer<IkeSa>::make(alloc_, alloc_);
  if (!fresh) [[unlikely]] {
    wipe_bytes(ByteView(shared));
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  fresh->spi_i = pending_.new_ike_spi;
  fresh->spi_r = (uint64_t{get32(spi)} << 32) | get32(spi + 4);
  fresh->initiator = true;
  fresh->suite = suite;
  const bool ok = derive_ike(*fresh, ike_->suite.prf, ConstByteView(ike_->sk_d, ike_->prf_bytes), ConstByteView(shared, shared_bytes),
                             ConstByteView(pending_.nonce), nonce->body, ConstByteView(pending_.nonce), nonce->body);
  wipe_bytes(ByteView(shared));
  if (!ok) [[unlikely]] {
    fail(TunnelError::Internal, "the IKE keys could not be made");
    return;
  }
  old_ike_ = util::move(ike_);
  ike_ = util::move(fresh);
  ike_->next_request_id = 0;
  want_delete_old_ike_ = true;
  ike_rekey_at_ms_ = ike_rekey_s_ ? env_.transport->now_ms() + jittered(ike_rekey_s_) : 0;
  ++stats_.rekeys;
  Line l;
  l << "IKEv2: IKE SA rekeyed (" << encryption_name(suite.encryption, suite.key_bits) << ", " << dh_name(suite.group) << ")";
  log(l.view());
}

bool Ikev2Tunnel::send_delete_child(uint32_t inbound_spi) {
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t d[8] = {kProtocolEsp, 4, 0, 1};
  put32(d + 4, inbound_spi);
  if (!chain.add(kPayloadDelete, ConstByteView(d))) [[unlikely]] return false;
  if (!send_request(*ike_, Purpose::DeleteChild, kExchangeInformational, chain.first(), build_.view())) return false;
  pending_.old_spi = inbound_spi;
  return true;
}

bool Ikev2Tunnel::send_delete_ike(IkeSa& sa) {
  build_.clear();
  ChainBuilder chain(build_);
  const uint8_t d[4] = {kProtocolIke, 0, 0, 0};
  return chain.add(kPayloadDelete, ConstByteView(d)) && send_request(sa, Purpose::DeleteIke, kExchangeInformational, chain.first(), build_.view());
}

void Ikev2Tunnel::timers() {
  const uint64_t now = env_.transport->now_ms();
  if (pending_.purpose != Purpose::None && now >= pending_.next_ms) {
    const bool handshake = pending_.purpose == Purpose::SaInit || pending_.purpose == Purpose::Auth || pending_.purpose == Purpose::AuthFinal;
    if (handshake) {
      if (pending_.tries >= retransmit_tries_) {
        if (pending_.purpose == Purpose::SaInit) fail(TunnelError::Unreachable, "the server does not answer IKE");
        else fail(TunnelError::Timeout, "the server stopped answering during authentication");
        return;
      }
    } else if (now - pending_.first_ms >= dpd_timeout_ms_) {
      if (pending_.purpose == Purpose::DeleteIke && pending_.sa == old_ike_.get()) {
        pending_.purpose = Purpose::None;
        old_ike_ = UniquePointer<IkeSa>();
      } else if (stopping_) {
        closed("IKEv2: disconnected (the server did not confirm)");
        return;
      } else {
        fail(TunnelError::Timeout, "the server stopped answering (dead peer detection)");
        return;
      }
    }
    if (pending_.purpose != Purpose::None) {
      ++pending_.tries;
      const uint32_t shift = pending_.tries < 6 ? pending_.tries : 6;
      pending_.next_ms = now + (uint64_t{retransmit_ms_} << shift);
      send_datagrams(pending_.datagrams);
    }
  }
  if (stopping_) {
    if (now >= close_deadline_ms_) closed("IKEv2: disconnected");
    return;
  }
  if (state_ != TunnelState::Up || !ike_) return;
  if (reauth_at_ms_ && now >= reauth_at_ms_ && pending_.purpose == Purpose::None) {
    // Reauthentication (RFC 4478): a new IKE SA from the start; the old one is deleted first (break-before-make).
    log("IKEv2: the server asked for reauthentication; signing in again");
    reauth_at_ms_ = 0;
    (void)send_delete_ike(*ike_);
    pending_.purpose = Purpose::None;
    for (UniquePointer<ChildSa>& c : children_)
      if (c) remove_child(c.get());
    ike_ = UniquePointer<IkeSa>();
    old_ike_ = UniquePointer<IkeSa>();
    reauthenticating_ = true;
    state_ = TunnelState::Connecting;
    transport_.close();
    begin_handshake();
    return;
  }
  if (current_ && current_->rekey_at_ms && now >= current_->rekey_at_ms) want_rekey_child_ = true;
  if (current_ && !current_->suite.esn && current_->out.sent() >= 0xF0000000ull) want_rekey_child_ = true;
  if (ike_rekey_at_ms_ && now >= ike_rekey_at_ms_) want_rekey_ike_ = true;
  if (dpd_delay_ms_ && now - last_received_ms_ >= dpd_delay_ms_) want_dpd_ = true;
  if (pending_.purpose == Purpose::None) {
    if (want_delete_old_ike_ && old_ike_) {
      want_delete_old_ike_ = false;
      (void)send_delete_ike(*old_ike_);
    } else if (want_delete_child_) {
      const uint32_t spi = want_delete_child_;
      want_delete_child_ = 0;
      if (find_child_in(spi)) (void)send_delete_child(spi);
    } else if (want_create_child_) {
      want_create_child_ = false;
      if (!start_rekey_child(true)) fail(TunnelError::Internal, "the ESP SA could not be requested");
    } else if (want_rekey_ike_) {
      want_rekey_ike_ = false;
      ike_rekey_at_ms_ = 0;
      if (!start_rekey_ike()) fail(TunnelError::Internal, "the IKE rekey could not be requested");
    } else if (want_rekey_child_ && current_) {
      want_rekey_child_ = false;
      current_->rekey_at_ms = 0;
      if (!start_rekey_child(false)) fail(TunnelError::Internal, "the ESP rekey could not be requested");
    } else if (want_dpd_) {
      want_dpd_ = false;
      last_received_ms_ = now;   // (the check itself counts; an unanswered one ends in the time-out above)
      build_.clear();
      (void)send_request(*ike_, Purpose::Dpd, kExchangeInformational, kPayloadNone, build_.view());
    }
  }
  if (state_ == TunnelState::Up && transport_.encapsulated() && keepalive_ms_ && now - last_keepalive_ms_ >= keepalive_ms_) {
    last_keepalive_ms_ = now;
    transport_.send_keepalive();
  }
}

// ---------------------------------------------------------------- packets

bool address_in(const TrafficSelector& t, const IpAddress& a) {
  if (t.v6 != a.v6) return false;
  const ConstByteView bytes = a.v6 ? ConstByteView(a.ipv6.bytes) : ConstByteView(a.ipv4.octets);
  int below = 0, above = 0;   // against start and end, most significant byte first
  for (uint32_t i = 0; i < bytes.size() && !below; ++i)
    if (bytes[i] != t.start[i]) below = bytes[i] < t.start[i] ? 1 : -1;
  for (uint32_t i = 0; i < bytes.size() && !above; ++i)
    if (bytes[i] != t.end[i]) above = bytes[i] > t.end[i] ? 1 : -1;
  return below != 1 && above != 1;
}

bool selected(const TrafficSelectors& set, const IpAddress& a, uint8_t protocol) {
  for (uint32_t i = 0; i < set.count; ++i)
    if ((set.items[i].protocol == 0 || set.items[i].protocol == protocol) && address_in(set.items[i], a)) return true;
  return false;
}

void Ikev2Tunnel::handle_esp(ConstByteView packet) {
  if (packet.size() > sizeof esp_buffer_) {
    ++stats_.packets_dropped;
    return;
  }
  ByteView p = ByteView(esp_buffer_).first(packet.size());
  p.copy_from(packet);
  ChildSa* c = find_child_in(EspSa::spi_of(packet));
  if (!c) {
    ++stats_.packets_dropped;
    return;
  }
  uint8_t next = 0;
  ConstByteView opened;
  if (c->in.open(p, &next, &opened) != EspSa::Opened::Ok) {
    ++stats_.packets_dropped;
    return;
  }
  last_received_ms_ = env_.transport->now_ms();
  if (next == kNextHeaderNone) return;   // (a dummy packet, RFC 4303 2.6)
  PacketInfo info;
  if ((next != kNextHeaderIpv4 && next != kNextHeaderIpv6) || !parse_packet(opened, &info) || info.v6 != (next == kNextHeaderIpv6) ||
      !selected(tsr_, info.source, info.protocol) || !selected(tsi_, info.destination, info.protocol)) {
    ++stats_.packets_dropped;
    return;
  }
  // (The payload lies inside esp_buffer_, which this tunnel owns: take the same bytes writable for the MSS clamp.)
  ByteView packet_view = p.subview(static_cast<uint64_t>(opened.data() - p.data()), info.total_bytes);
  (void)clamp_mss(packet_view, static_cast<uint16_t>(addresses_.mtu - (info.v6 ? 60 : 40)));
  ++stats_.packets_received;
  stats_.bytes_received += info.total_bytes;
  env_.sink->deliver(ConstByteView(packet_view));
}

bool Ikev2Tunnel::send_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up || !current_ || stopping_) return false;
  PacketInfo info;
  if (!parse_packet(ip_packet, &info)) {
    ++stats_.packets_dropped;
    return false;
  }
  const ConstByteView packet = ip_packet.first(info.total_bytes);
  if (packet.size() > addresses_.mtu) {
    if (!info.v6 && !info.dont_fragment) return fragment_ipv4(packet, addresses_.mtu, [&](ConstByteView piece) { return send_packet(piece); });
    uint8_t icmp[1280];
    const IpAddress router = info.v6 ? IpAddress(addresses_.ipv6) : IpAddress(addresses_.ipv4);
    const uint32_t n = make_too_big(packet, router, addresses_.mtu, ByteView(icmp));
    if (n) env_.sink->deliver(ConstByteView(icmp, n));
    ++stats_.packets_dropped;
    return false;
  }
  if (!selected(tsi_, info.source, info.protocol) || !selected(tsr_, info.destination, info.protocol)) {
    ++stats_.packets_dropped;
    return false;
  }
  uint8_t copy[2048];
  ByteView inner = ByteView(copy).first(packet.size());
  inner.copy_from(packet);
  (void)clamp_mss(inner, static_cast<uint16_t>(addresses_.mtu - (info.v6 ? 60 : 40)));
  uint8_t esp[2048 + 128];
  uint32_t length = 0;
  if (!current_->out.seal(info.v6 ? kNextHeaderIpv6 : kNextHeaderIpv4, ConstByteView(inner), ByteView(esp), &length) ||
      !transport_.send_esp(ConstByteView(esp, length))) {
    ++stats_.packets_dropped;
    return false;
  }
  last_keepalive_ms_ = env_.transport->now_ms();
  ++stats_.packets_sent;
  stats_.bytes_sent += packet.size();
  if (!current_->suite.esn && current_->out.sent() >= 0xF0000000ull) want_rekey_child_ = true;
  return true;
}

void Ikev2Tunnel::poll() {
  if (tunnel_finished(state_) || state_ == TunnelState::Idle) return;
  for (uint32_t budget = 0; budget < 256 && !tunnel_finished(state_); ++budget) {
    ConstByteView data;
    const IpsecTransport::Kind kind = transport_.receive(ByteView(receive_buffer_), &data);
    if (kind == IpsecTransport::Kind::None) break;
    if (kind == IpsecTransport::Kind::Ike) handle_ike(data);
    else if (state_ == TunnelState::Up || state_ == TunnelState::Closing) handle_esp(data);
  }
  if (!tunnel_finished(state_)) timers();
}

void Ikev2Tunnel::stop() {
  if (tunnel_finished(state_)) return;
  if (state_ == TunnelState::Idle || !ike_ || (state_ == TunnelState::Connecting && pending_.purpose == Purpose::SaInit)) {
    closed("IKEv2: stopped");
    return;
  }
  if (stopping_) return;
  stopping_ = true;
  state_ = TunnelState::Closing;
  close_deadline_ms_ = env_.transport->now_ms() + 3000;
  pending_.purpose = Purpose::None;
  if (!send_delete_ike(*ike_)) closed("IKEv2: stopped");
}

void Ikev2Tunnel::fail(TunnelError error, StringView why) {
  if (tunnel_finished(state_)) return;
  state_ = TunnelState::Failed;
  error_ = error;
  const uint64_t n = why.size() < sizeof error_text_ - 1 ? why.size() : sizeof error_text_ - 1;
  ArrayView<char>(error_text_, sizeof error_text_).first(n).copy_from(why.chars().first(n));
  error_text_[n] = 0;
  Line l;
  l << "IKEv2: failed: " << why;
  log(l.view());
  pending_.purpose = Purpose::None;
  wipe_handshake();
  for (UniquePointer<ChildSa>& c : children_)
    if (c) remove_child(c.get());
  transport_.close();
}

void Ikev2Tunnel::closed(StringView why) {
  if (tunnel_finished(state_)) return;
  state_ = TunnelState::Closed;
  log(why);
  pending_.purpose = Purpose::None;
  wipe_handshake();
  for (UniquePointer<ChildSa>& c : children_)
    if (c) remove_child(c.get());
  transport_.close();
}

}  // namespace

UniquePointer<IVpnTunnel> make_ikev2_tunnel(const TunnelEnvironment& env) {
  if (!env.allocator) [[unlikely]] return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>::make_as<Ikev2Tunnel>(*env.allocator, env);
}

}  // namespace network::vpn
