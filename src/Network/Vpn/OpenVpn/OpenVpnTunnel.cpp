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

// The OpenVPN 2.x client tunnel (compatible with OpenVPN 2.4 to 2.6 servers, and with servers that speak their protocol).
//
// A session (one session id, one connection to one server) has up to three key states, each with its own key_id, its own reliability layer
// and its own TLS session over the control channel: the primary (whose data keys send), one being negotiated (the first, or a
// renegotiation started by either side), and the lame duck (the previous primary, kept for what is still in flight for transition-window
// seconds). A key state goes: reset sent and received -> TLS handshake (the server's certificate checked: CA, TOFU, remote-cert-tls,
// verify-x509-name) -> key method 2 exchanged -> data keys (TLS-EKM or the PRF) -> active. The first one also asks for the push
// (PUSH_REQUEST / PUSH_REPLY), after which the tunnel is Up.
//
// Static key mode (--secret) has no session and no key states: the data channel is sealed with the pre-shared key from the start, the
// addresses are the profile's (ifconfig), and OCC requests ask the peer for its options until it answers.
//
// Data packets go: (dev tap: an Ethernet frame, EthernetAdapter.hpp) -> compression (OpenVpnCompression.hpp) -> fragment (when on,
// OpenVpnFragment.hpp) -> each fragment sealed and sent. Incoming ones the other way round.
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Network/Vpn/EthernetAdapter.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnCompression.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnFragment.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnLink.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnProtocol.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnSettings.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnStaticKey.hpp"
#include "Network/Vpn/StreamPipe.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn {

using namespace openvpn;

namespace {

constexpr uint32_t kPushRequestIntervalMs = 3000;
constexpr uint32_t kExitLingerMs = 3000;
constexpr uint32_t kMaxReconnects = 8;
constexpr uint32_t kMaxPayload = Link::kMaxPacket;
constexpr uint32_t kOccIntervalMs = 10000, kOccTries = 12;   // OCC_INTERVAL_SECONDS, OCC_N_TRIES
constexpr uint32_t kTunMtuDefault = 1500;                    // TUN_MTU_DEFAULT
constexpr uint64_t kDhcpWindowMs = 60000;                    // how long DHCP over the tunnel may take

// The control channel's TLS session runs over a StreamPipe: what the TLS layer sends is taken out and carried in P_CONTROL_V1 messages;
// the messages' payloads, in order, are put in.
using ControlPipe = StreamPipe;

// A DER reader for the certificate's subject name (what verify-x509-name compares).
struct DerItem {
  uint8_t tag = 0;
  ConstByteView content;
};
bool der_next(ConstByteView data, uint64_t* at, DerItem* item) {
  if (*at + 2 > data.size()) return false;
  item->tag = data[*at];
  uint64_t length = data[*at + 1], header = 2;
  if (length & 0x80) {
    const uint32_t bytes = length & 0x7F;
    if (bytes == 0 || bytes > 3 || *at + 2 + bytes > data.size()) [[unlikely]] return false;
    length = 0;
    for (uint32_t i = 0; i < bytes; ++i) length = length << 8 | data[*at + 2 + i];
    header += bytes;
  }
  if (length > data.size() - *at - header) [[unlikely]] return false;
  item->content = data.subview(*at + header, length);
  *at += header + length;
  return true;
}

// The OpenSSL short name for an attribute OID (its DER content), or null.
const char* attribute_name(ConstByteView oid) {
  static constexpr struct {
    uint8_t bytes[10];
    uint8_t length;
    const char* name;
  } kNames[] = {
      {{0x55, 0x04, 0x03}, 3, "CN"},  {{0x55, 0x04, 0x06}, 3, "C"},           {{0x55, 0x04, 0x07}, 3, "L"},  {{0x55, 0x04, 0x08}, 3, "ST"},
      {{0x55, 0x04, 0x0A}, 3, "O"},   {{0x55, 0x04, 0x0B}, 3, "OU"},          {{0x55, 0x04, 0x05}, 3, "serialNumber"},
      {{0x55, 0x04, 0x04}, 3, "SN"},  {{0x55, 0x04, 0x2A}, 3, "GN"},          {{0x55, 0x04, 0x0C}, 3, "title"},
      {{0x55, 0x04, 0x09}, 3, "street"}, {{0x55, 0x04, 0x11}, 3, "postalCode"},
      {{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x01}, 9, "emailAddress"},
      {{0x09, 0x92, 0x26, 0x89, 0x93, 0xF2, 0x2C, 0x64, 0x01, 0x19}, 10, "DC"},
      {{0x09, 0x92, 0x26, 0x89, 0x93, 0xF2, 0x2C, 0x64, 0x01, 0x01}, 10, "UID"},
  };
  for (const auto& n : kNames)
    if (oid.size() == n.length && ConstByteView(n.bytes, n.length).equals(oid)) return n.name;
  return nullptr;
}

// The subject as OpenVPN prints it ("C=US, O=Example, CN=server") and its (last) common name. False if malformed.
bool read_subject(ConstByteView subject_der, String* text, String* common_name) {
  uint64_t at = 0;
  DerItem name;
  if (!der_next(subject_der, &at, &name) || name.tag != 0x30) [[unlikely]] return false;
  uint64_t rdn_at = 0;
  DerItem rdn;
  bool first = true;
  while (rdn_at < name.content.size()) {
    if (!der_next(name.content, &rdn_at, &rdn) || rdn.tag != 0x31) [[unlikely]] return false;
    uint64_t attr_at = 0;
    DerItem attr;
    while (attr_at < rdn.content.size()) {
      if (!der_next(rdn.content, &attr_at, &attr) || attr.tag != 0x30) [[unlikely]] return false;
      uint64_t in = 0;
      DerItem oid, value;
      if (!der_next(attr.content, &in, &oid) || oid.tag != 0x06 || !der_next(attr.content, &in, &value)) [[unlikely]] return false;
      const char* short_name = attribute_name(oid.content);
      bool ok = (first || text->append(", "));
      first = false;
      if (short_name) {
        ok = ok && text->append(short_name);
      } else {   // (a dotted OID for anything else)
        uint64_t v = 0;
        bool first_arc = true;
        for (uint8_t b : oid.content) {
          if (v >> 56) [[unlikely]] return false;   // (an arc too large to be real)
          v = v << 7 | (b & 0x7F);
          if (b & 0x80) continue;
          if (first_arc) {   // the first two arcs are folded into one number: 40 * X + Y
            const uint64_t x = v < 80 ? v / 40 : 2;
            ok = ok && text->append_uint(x) && text->push_back('.') && text->append_uint(v - 40 * x);
            first_arc = false;
          } else {
            ok = ok && text->push_back('.') && text->append_uint(v);
          }
          v = 0;
        }
      }
      ok = ok && text->push_back('=');
      // the value as text (the string types), escaping nothing: OpenVPN compares the printed form
      const StringView value_text(value.content);
      for (char c : value_text) ok = ok && text->push_back(static_cast<uint8_t>(c) < 0x20 ? '?' : c);
      if (short_name && StringView(short_name) == "CN") ok = ok && common_name->assign(value_text);
      if (!ok) [[unlikely]] return false;
    }
  }
  return true;
}

}  // namespace

class OpenVpnTunnel final : public IVpnTunnel, public IEthernetTunnel, public IDhcpListener {
 public:
  explicit OpenVpnTunnel(const TunnelEnvironment& env);
  // (destroyed through UniquePointer::make_as's destroyer for this class: IVpnTunnel's destructor is protected and not virtual)
  ~OpenVpnTunnel();

  bool start() override;
  void poll() override;
  bool send_packet(ConstByteView ip_packet) override;
  void stop() override;
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return error_text_.view(); }
  const TunnelAddresses& addresses() const override { return addresses_; }
  TunnelStatistics statistics() const override { return stats_; }
  uint32_t poll_interval_ms() const override { return state_ == TunnelState::Up ? 20 : 5; }
  StringView description() const override { return description_.view(); }

  // IEthernetTunnel (dev tap)
  bool send_frame(ConstByteView frame) override { return send_data(frame, true); }
  void deliver_packet(ConstByteView ip_packet) override;
  uint64_t ethernet_now_ms() const override { return now(); }
  // IDhcpListener (dev tap with the address from DHCP)
  void on_lease(const IpConfiguration& configuration) override;
  void on_lease_lost() override;

 private:
  struct Remote {
    explicit Remote(allocators::IAllocator& a) : host(a) {}
    String host;
    uint16_t port = 0;
    bool tcp = false;
    bool resolved = false;
    IpAddress address;
  };

  struct KeyState {
    explicit KeyState(allocators::IAllocator& a) : app_in(a), app_out(a), message(a) {}
    uint8_t key_id = 0;
    bool peer_reset_seen = false;
    Reliable reliable;
    SharedPointer<ControlPipe> pipe;
    UniquePointer<TlsSocket> tls;
    bool identity_checked = false, key_method_sent = false, key_method_received = false, data_ready = false;
    KeyMethodClient source;
    uint8_t server_random1[32] = {}, server_random2[32] = {};
    ByteBuffer app_in, app_out, message;
    DataChannel data;
    uint64_t created_ms = 0, established_ms = 0, expires_ms = 0;
    uint64_t bytes = 0, packets = 0;
    ~KeyState() {
      ByteView(server_random1).fill(0);
      ByteView(server_random2).fill(0);
    }
  };

  // setup
  bool read_profile();
  bool load_credentials();
  bool load_private_key();
  bool ask_static_challenge();
  bool build_peer_info();
  bool build_options_string();
  // sessions
  bool begin_session();
  void end_session();
  void reconnect(const char* why, bool next_remote);
  bool next_usable_remote();
  void fail(TunnelError error, StringView why);
  void fail_or_failover(TunnelError error, StringView why);
  void log(StringView a, StringView b = StringView(), StringView c = StringView());
  uint64_t now() const { return env_.transport->now_ms(); }
  uint32_t wire_time() const;
  // key states
  UniquePointer<KeyState> make_key_state(uint8_t key_id, bool send_reset_now);
  KeyState* key_state(uint8_t key_id);
  void drive_key_state(KeyState& ks);
  bool check_server_identity(KeyState& ks);
  void read_control_messages(KeyState& ks);
  bool derive_data_keys(KeyState& ks);
  void promote(UniquePointer<KeyState>& ks);
  void start_renegotiation();
  bool send_control_text(KeyState& ks, StringView text);
  void flush_control(KeyState& ks);
  bool send_control_packet(KeyState& ks, uint8_t opcode, uint32_t message_id, ConstByteView payload, bool with_message);
  // packets
  void receive_packets();
  void handle_control(ConstByteView packet);
  void handle_data(ConstByteView packet);
  void handle_payload(ConstByteView payload);
  void handle_occ(ConstByteView message);
  void handle_decrypted(ConstByteView payload);
  bool send_data(ConstByteView payload, bool count_as_traffic);
  bool seal_and_send(ConstByteView piece);
  bool send_occ(uint8_t opcode);
  // static key mode
  bool begin_static_session();
  // the data channel's sizes (OpenVPN's frame calculations: mtu.c, mss.c)
  bool data_cbc() const;
  uint32_t packet_id_size() const;
  uint32_t protocol_header_size() const;
  uint32_t adjust_payload_max_cbc(uint32_t target) const;
  uint32_t encap_overhead() const;
  void compute_frame();
  void start_compression(const CompressOptions& options);
  // messages over TLS
  void handle_message(KeyState& ks, StringView message);
  void handle_auth_failed(StringView reason);
  void handle_push_reply(StringView options);
  bool become_up();
  bool finish_up(TunnelAddresses& a);
  void timers();
  void finish_closing();
  void settle();
  void work();
  bool busy() const { return teardown_ || restart_ || tunnel_finished(state_); }

  TunnelEnvironment env_;
  allocators::IAllocator& allocator_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  String error_text_, description_;
  TunnelAddresses addresses_;
  TunnelStatistics stats_;

  // profile
  List<Remote> remotes_;
  uint32_t remote_index_ = 0;
  SharedPointer<IDnsQuery> remote_query_;
  bool default_tcp_ = false;
  TlsWrap wrap_mode_ = TlsWrap::None;
  int key_direction_ = -1;
  Digest auth_digest_ = Digest::Sha1;
  Cipher fallback_cipher_ = Cipher::BfCbc;
  Cipher data_ciphers_[8] = {};
  uint32_t data_cipher_count_ = 0;
  String data_ciphers_text_;
  CompressFraming compress_ = CompressFraming::None;   // the session's framing (for what comes in)
  CompressOptions profile_compress_, compress_options_;  // the profile's compression options, and the session's (after the push)
  UniquePointer<Compressor> compressor_;
  uint32_t fragment_ = 0;                                 // fragment max (0: off)
  bool fragment_mtu_ = false;                             // fragment max mtu: the outer IP and UDP headers count
  int32_t mssfix_ = -1;                                   // -1: OpenVPN's default
  bool mssfix_mtu_ = true, mssfix_fixed_ = false;
  uint32_t max_fragment_ = 0, mss_mtu_ = 0;
  bool static_mode_ = false;
  StaticKeyConfig static_config_;
  Key2 static_key_;
  bool tap_ = false;
  hardware::MacAddress mac_{};
  // the profile's own addresses (ifconfig, ifconfig-ipv6, topology, route-gateway)
  bool profile_ifconfig_ = false, profile_ifconfig6_ = false, profile_route_gateway_ = false, profile_gateway_dhcp_ = false;
  Ipv4Address profile_local_ = kAnyAddress, profile_second_ = kAnyAddress, profile_gateway_ = kAnyAddress;
  Ipv6Address profile_ipv6_ = kIpv6Any, profile_ipv6_remote_ = kIpv6Any;
  uint8_t profile_ipv6_prefix_ = 128;
  Topology profile_topology_ = Topology::Net30;
  uint64_t reneg_seconds_ = 3600, reneg_bytes_ = 0, reneg_packets_ = 0;
  uint64_t hand_window_ms_ = 60000, transition_window_ms_ = 60000;
  uint32_t profile_ping_ = 0, profile_ping_restart_ = 0, explicit_exit_notify_ = 1;
  bool remote_cert_tls_server_ = false;
  String verify_name_;
  enum class VerifyType : uint8_t { Subject, Name, NamePrefix } verify_type_ = VerifyType::Subject;
  bool allow_tls12_ = true, allow_tls13_ = true;
  bool auth_user_pass_ = false;
  String static_challenge_;
  bool static_challenge_echo_ = false;
  String pull_filter_;
  ProxySpec proxy_;
  String proxy_user_, proxy_password_;
  bool proxy_credentials_tried_ = false;
  uint16_t profile_mtu_ = 0;

  // credentials and keys (wiped when done)
  String user_, password_, challenge_password_, crv1_user_, crv1_password_, auth_token_, auth_token_user_;
  bool use_crv1_ = false;
  crypto::TrustStore ca_store_;
  bool have_ca_ = false, tofu_ = false, identity_confirmed_ = false;
  uint8_t accepted_fingerprint_[32] = {};
  tls::ClientIdentity identity_;
  Key2 wrap_key_;
  ByteBuffer wkc_;
  String peer_info_, options_string_;

  // session
  Link link_;
  ControlWrap wrap_;
  uint8_t session_id_[kSessionIdBytes] = {}, server_session_id_[kSessionIdBytes] = {};
  bool have_server_session_ = false;
  UniquePointer<KeyState> primary_, negotiating_, lame_;
  uint8_t next_key_id_ = 1;
  uint64_t session_started_ms_ = 0, handshake_deadline_ms_ = 0;
  bool push_done_ = false, push_requested_ = false;
  uint64_t last_push_request_ms_ = 0;
  PushedOptions pushed_;
  bool tls_ekm_ = false, cc_exit_ = false;
  Cipher cipher_ = Cipher::Aes256Gcm;
  Digest data_digest_ = Digest::Sha1;
  int32_t peer_id_ = -1;
  uint32_t ping_ = 0, ping_restart_ = 0;
  uint64_t last_sent_ms_ = 0, last_received_ms_ = 0;
  uint32_t reconnects_ = 0;
  bool ever_up_ = false, closing_ = false;
  uint64_t closing_deadline_ms_ = 0;
  uint32_t exit_notifications_left_ = 0;
  uint64_t next_exit_notification_ms_ = 0;
  uint64_t reconnect_at_ms_ = 0;   // a reconnect waits until then (AUTH_FAILED,TEMP backoff)
  UniquePointer<StaticKeyChannel> static_;
  uint32_t occ_tries_ = 0;
  uint64_t next_occ_ms_ = 0;
  bool occ_waiting_ = false;
  FragmentSender fragment_out_;
  FragmentReassembler fragment_in_;
  UniquePointer<EthernetAdapter> ether_;
  bool dhcp_waiting_ = false, dhcp_gateway_only_ = false;
  uint64_t dhcp_deadline_ms_ = 0;
  TunnelAddresses pending_addresses_;   // (dev tap: what is known while DHCP runs)
  bool teardown_ = false, restart_ = false, restart_next_ = false;   // decided during poll(), done by settle()

  // scratch
  ByteBuffer packet_, rest_, framed_, plain_, compressed_;
  uint8_t sealed_[kMaxPayload + DataChannel::kMaxOverhead + 64];
  uint8_t opened_[kMaxPayload + 64];
};

// ------------------------------------------------------------------------------------------------ construction

OpenVpnTunnel::OpenVpnTunnel(const TunnelEnvironment& env)
    : env_(env), allocator_(*env.allocator), error_text_(*env.allocator), description_(*env.allocator), remotes_(*env.allocator), data_ciphers_text_(*env.allocator),
      verify_name_(*env.allocator), static_challenge_(*env.allocator), pull_filter_(*env.allocator), proxy_user_(*env.allocator), proxy_password_(*env.allocator),
      user_(*env.allocator), password_(*env.allocator), challenge_password_(*env.allocator), crv1_user_(*env.allocator), crv1_password_(*env.allocator),
      auth_token_(*env.allocator), auth_token_user_(*env.allocator), ca_store_(*env.allocator), identity_(*env.allocator), wkc_(*env.allocator),
      peer_info_(*env.allocator), options_string_(*env.allocator), link_(*env.transport, *env.allocator), fragment_out_(*env.allocator),
      fragment_in_(*env.allocator, kMaxPayload), packet_(*env.allocator), rest_(*env.allocator), framed_(*env.allocator), plain_(*env.allocator), compressed_(*env.allocator) {}

namespace {
void wipe(String& s) {
  for (uint64_t i = 0; i < s.size(); ++i) s.set(i, 0);
  s.clear();
}
}  // namespace

OpenVpnTunnel::~OpenVpnTunnel() {
  end_session();
  wipe(password_);
  wipe(challenge_password_);
  wipe(crv1_password_);
  wipe(auth_token_);
  wipe(proxy_password_);
  wkc_.writable_view().fill(0);
  ByteView(sealed_).fill(0);
  ByteView(opened_).fill(0);
}

void OpenVpnTunnel::log(StringView a, StringView b, StringView c) {
  String line(allocator_);
  if (line.append("OpenVPN: ") && line.append(a) && line.append(b) && line.append(c)) env_.sink->log(line.view());
}

void OpenVpnTunnel::fail(TunnelError error, StringView why) {
  if (tunnel_finished(state_)) return;
  error_ = error;
  (void)error_text_.assign(why);
  log("failed: ", why);
  state_ = TunnelState::Failed;
  teardown_ = true;   // (settle() ends the session: a key state may be in use further up the stack)
}

void OpenVpnTunnel::settle() {
  // what fail(), reconnect() and HALT decided, done once nothing is using the key states
  for (uint32_t guard = 0; guard <= remotes_.count() + 1 && (teardown_ || restart_); ++guard) {
    if (teardown_) {
      teardown_ = false;
      restart_ = false;
      end_session();
      return;
    }
    restart_ = false;
    end_session();
    if (restart_next_) {
      restart_next_ = false;
      if (!next_usable_remote()) remote_index_ = 0;
    }
    if (now() >= reconnect_at_ms_) (void)begin_session();
  }
}

uint32_t OpenVpnTunnel::wire_time() const {
  const uint64_t wall = env_.wall_seconds();
  return static_cast<uint32_t>(wall ? wall : now() / 1000 + 1);
}

// ------------------------------------------------------------------------------------------------ the profile

bool OpenVpnTunnel::read_profile() {
  const VpnSettings& s = env_.profile->settings;
  const auto bad = [&](StringView why) {
    error_ = TunnelError::Configuration;
    (void)error_text_.assign(why);
    return false;
  };
  // transport and servers
  const StringView proto = s.get(openvpn::keys::kProto).trimmed();
  if (proto.empty() || proto.starts_with("udp")) default_tcp_ = false;
  else if (proto.starts_with("tcp")) default_tcp_ = true;
  else return bad("openvpn_proto must be udp or tcp");
  {
    Remote first(allocator_);
    if (!first.host.assign(env_.server_name)) [[unlikely]] return bad("out of memory");
    first.port = env_.port ? env_.port : 1194;
    first.tcp = default_tcp_;
    first.resolved = true;
    first.address = env_.server_address;
    if (!remotes_.push_back(static_cast<Remote&&>(first))) [[unlikely]] return bad("out of memory");
  }
  uint64_t cursor = 0;
  StringView line;
  const StringView remote_list = s.get(openvpn::keys::kRemotes);
  while (VpnSettings::next_line(remote_list, &cursor, &line)) {
    StringView words[4];
    char scratch[512];
    const int n = split_words(line, words, 4, ArrayView<char>(scratch));
    if (n < 1) return bad("an entry of openvpn_remotes is malformed");
    Remote r(allocator_);
    if (!r.host.assign(words[0])) [[unlikely]] return bad("out of memory");
    r.port = env_.port ? env_.port : 1194;
    r.tcp = default_tcp_;
    uint64_t port = 0;
    if (n >= 2 && (!words[1].parse_uint(&port) || port == 0 || port > 65535)) return bad("a port in openvpn_remotes is not a port number");
    if (n >= 2) r.port = static_cast<uint16_t>(port);
    if (n >= 3) {
      if (words[2].starts_with("udp")) r.tcp = false;
      else if (words[2].starts_with("tcp")) r.tcp = true;
      else return bad("a protocol in openvpn_remotes is not udp or tcp");
    }
    Ipv4Address v4;
    Ipv6Address v6;
    if (parse_ipv4(r.host.view(), &v4)) {
      r.resolved = true;
      r.address = IpAddress(v4);
    } else if (parse_ipv6(r.host.view(), &v6)) {
      r.resolved = true;
      r.address = IpAddress(v6);
    }
    if (!remotes_.push_back(static_cast<Remote&&>(r))) [[unlikely]] return bad("out of memory");
  }
  // the control channel's protection
  const StringView wrap = s.get(openvpn::keys::kTlsWrap).trimmed();
  if (wrap.empty() || wrap == "none") wrap_mode_ = TlsWrap::None;
  else if (wrap == "tls-auth") wrap_mode_ = TlsWrap::TlsAuth;
  else if (wrap == "tls-crypt") wrap_mode_ = TlsWrap::TlsCrypt;
  else if (wrap == "tls-crypt-v2") wrap_mode_ = TlsWrap::TlsCryptV2;
  else return bad("openvpn_tls_wrap must be none, tls-auth, tls-crypt or tls-crypt-v2");
  const StringView direction = s.get(openvpn::keys::kKeyDirection).trimmed();
  if (direction.empty()) key_direction_ = -1;
  else if (direction == "0") key_direction_ = 0;
  else if (direction == "1") key_direction_ = 1;
  else return bad("openvpn_key_direction must be 0, 1 or empty");
  const StringView auth = s.get(openvpn::keys::kAuth);
  if (!auth.trimmed().empty() && !parse_digest(auth, &auth_digest_)) return bad("openvpn_auth names a digest that is not supported");
  if (wrap_mode_ == TlsWrap::TlsAuth && auth_digest_ == Digest::None) return bad("tls-auth needs an auth digest other than none");
  // the mode: TLS, or static key (--secret)
  const StringView mode = s.get(openvpn::keys::kMode).trimmed();
  if (mode == "static") static_mode_ = true;
  else if (!mode.empty() && mode != "tls") return bad("openvpn_mode must be static or empty");
  // data channel
  const StringView fallback = s.get(openvpn::keys::kCipher);
  if (static_mode_ && fallback.trimmed().equals_ignore_case("none")) {
    static_config_.encrypt = false;
  } else if (!fallback.trimmed().empty() && !parse_cipher(fallback, &fallback_cipher_)) {
    return bad("openvpn_cipher names a cipher that is not supported");
  }
  if (static_mode_) {
    // static key mode: CBC (or none) with the profile's auth; no TLS, no push
    if (static_config_.encrypt && cipher_is_aead(fallback_cipher_)) return bad("static key mode cannot use an AEAD cipher (OpenVPN refuses it too): use a CBC cipher");
    if (wrap_mode_ != TlsWrap::None) return bad("static key mode has no control channel: openvpn_tls_wrap must be none");
    static_config_.cipher = fallback_cipher_;
    static_config_.digest = auth_digest_;
    static_config_.key_direction = key_direction_;
    static_config_.packet_ids = !s.get_bool(openvpn::keys::kNoReplay, false);
    StringView words[2];
    char scratch[64];
    const StringView window = s.get(openvpn::keys::kReplayWindow).trimmed();
    if (!window.empty()) {
      const int n = split_words(window, words, 2, ArrayView<char>(scratch));
      uint64_t v = 0, t = kDefaultReplayTime;
      if (n < 1 || !words[0].parse_uint(&v) || v > kMaxReplayWindow || (n >= 2 && (!words[1].parse_uint(&t) || t > kMaxReplayTime)))
        return bad("openvpn_replay_window must be \"n [t]\" with n at most 65536 and t at most 600");
      static_config_.replay_window = static_cast<uint32_t>(v);
      static_config_.replay_seconds = static_cast<uint32_t>(t);
    }
  }
  StringView ciphers = s.get(openvpn::keys::kDataCiphers).trimmed();
  if (ciphers.empty()) ciphers = "AES-256-GCM:AES-128-GCM:CHACHA20-POLY1305";
  StringView rest = ciphers, item;
  while (rest.next_token(':', &item)) {
    Cipher c;
    if (item.trimmed().empty()) continue;
    if (!parse_cipher(item, &c)) {
      log("ignoring the unsupported data cipher ", item.trimmed());
      continue;
    }
    if (data_cipher_count_ < 8) {
      data_ciphers_[data_cipher_count_++] = c;
      if (!((data_ciphers_text_.empty() || data_ciphers_text_.push_back(':')) && data_ciphers_text_.append(cipher_name(c)))) [[unlikely]] return bad("out of memory");
    }
  }
  if (data_cipher_count_ == 0) return bad("openvpn_data_ciphers names no supported cipher");
  // compression: the options as OpenVPN 2.6 would hold them after the profile (and its backwards-compatible default)
  {
    const char* why = "";
    if (!compress_options_from_settings(s.get(openvpn::keys::kCompress).trimmed(), s.get(openvpn::keys::kAllowCompression).trimmed(), &profile_compress_, &why))
      return bad(why);
    apply_compress_defaults(&profile_compress_);
    if (!compress_options_valid(profile_compress_, &why)) return bad(why);
    compressor_ = UniquePointer<Compressor>::make(allocator_, allocator_);
    if (!compressor_) [[unlikely]] return bad("out of memory");
  }
  // fragment max [mtu] (UDP only), mssfix [max] [mtu|fixed]
  {
    StringView words[2];
    char scratch[64];
    const StringView fragment = s.get(openvpn::keys::kFragment).trimmed();
    if (!fragment.empty()) {
      const int n = split_words(fragment, words, 2, ArrayView<char>(scratch));
      uint64_t v = 0;
      if (n < 1 || !words[0].parse_uint(&v) || v < 68 || v > 65535 || (n == 2 && words[1] != "mtu")) return bad("openvpn_fragment must be \"max [mtu]\" with max at least 68");
      fragment_ = static_cast<uint32_t>(v);
      fragment_mtu_ = n == 2;
      for (const Remote& r : remotes_)
        if (r.tcp) return bad("fragment can only be used with UDP (--fragment can only be used with --proto udp)");
    }
    const StringView mssfix = s.get(openvpn::keys::kMssfix).trimmed();
    if (!mssfix.empty()) {
      const int n = split_words(mssfix, words, 2, ArrayView<char>(scratch));
      uint64_t v = 0;
      if (n < 1) return bad("openvpn_mssfix is malformed");
      if (words[0] == "mtu" || words[0] == "fixed") return bad("openvpn_mssfix must start with the size");
      if (!words[0].parse_uint(&v) || v > 65535 || (n == 2 && words[1] != "mtu" && words[1] != "fixed")) return bad("openvpn_mssfix must be \"[max] [mtu|fixed]\"");
      mssfix_ = static_cast<int32_t>(v);
      mssfix_mtu_ = n == 2 && words[1] == "mtu";
      mssfix_fixed_ = n == 2 && words[1] == "fixed";
    }
  }
  // dev tun / tap, and the MAC address of the tap end
  const StringView dev = s.get(openvpn::keys::kDev).trimmed();
  if (dev == "tap") tap_ = true;
  else if (!dev.empty() && dev != "tun") return bad("openvpn_dev must be tun or tap");
  if (tap_) {
    const StringView lladdr = s.get(openvpn::keys::kLladdr).trimmed();
    if (!lladdr.empty()) {
      if (!parse_mac(lladdr, &mac_)) return bad("openvpn_lladdr is not a unicast MAC address");
    } else {
      // one of our own, the same each time for this profile
      String seed(allocator_);
      if (!(seed.append("openvpn-tap:") && seed.append(env_.profile->name.view()) && seed.push_back('/') && seed.append(env_.server_name) && seed.push_back('/') &&
            seed.append(s.get(network::vpn::keys::kUser)))) [[unlikely]]
        return bad("out of memory");
      mac_ = stable_mac(seed.view().bytes());
    }
  }
  // the profile's addresses
  {
    StringView words[3];
    char scratch[256];
    const StringView topology = s.get(openvpn::keys::kTopology).trimmed();
    if (topology.empty() || topology == "net30") profile_topology_ = Topology::Net30;
    else if (topology == "p2p") profile_topology_ = Topology::P2p;
    else if (topology == "subnet") profile_topology_ = Topology::Subnet;
    else return bad("openvpn_topology must be net30, p2p or subnet");
    const StringView ifconfig = s.get(openvpn::keys::kIfconfig).trimmed();
    if (!ifconfig.empty()) {
      if (split_words(ifconfig, words, 3, ArrayView<char>(scratch)) != 2 || !parse_ipv4(words[0], &profile_local_) || !parse_ipv4(words[1], &profile_second_))
        return bad("openvpn_ifconfig must be two IPv4 addresses (local and remote, or local and netmask)");
      profile_ifconfig_ = true;
    }
    const StringView ifconfig6 = s.get(openvpn::keys::kIfconfigIpv6).trimmed();
    if (!ifconfig6.empty()) {
      const int n = split_words(ifconfig6, words, 3, ArrayView<char>(scratch));
      StringView address, length;
      uint64_t bits = 0;
      if (n < 1 || n > 2 || !words[0].split_once('/', &address, &length) || !parse_ipv6(address, &profile_ipv6_) || !length.parse_uint(&bits) || bits > 128 ||
          (n == 2 && !parse_ipv6(words[1], &profile_ipv6_remote_)))
        return bad("openvpn_ifconfig_ipv6 must be \"address/bits [remote]\"");
      profile_ipv6_prefix_ = static_cast<uint8_t>(bits);
      profile_ifconfig6_ = true;
    }
    const StringView gateway = s.get(openvpn::keys::kRouteGateway).trimmed();
    if (gateway == "dhcp") profile_gateway_dhcp_ = true;
    else if (!gateway.empty() && !parse_ipv4(gateway, &profile_gateway_)) return bad("openvpn_route_gateway must be an IPv4 address or dhcp");
    profile_route_gateway_ = !gateway.empty() && !profile_gateway_dhcp_;
    if (profile_gateway_dhcp_ && !tap_) return bad("route-gateway dhcp needs dev tap");
  }
  reneg_seconds_ = s.get_uint(openvpn::keys::kRenegSeconds, 3600, 0xFFFFFFFFull);
  reneg_bytes_ = s.get_uint(openvpn::keys::kRenegBytes, 0);
  reneg_packets_ = s.get_uint(openvpn::keys::kRenegPackets, 0);
  hand_window_ms_ = s.get_uint(openvpn::keys::kHandWindow, 60, 86400) * 1000;
  if (hand_window_ms_ == 0) hand_window_ms_ = 60000;
  transition_window_ms_ = s.get_uint(openvpn::keys::kTransitionWindow, 60, 86400) * 1000;
  profile_ping_ = static_cast<uint32_t>(s.get_uint(openvpn::keys::kPing, 0, 86400));
  profile_ping_restart_ = static_cast<uint32_t>(s.get_uint(openvpn::keys::kPingRestart, 0, 86400));
  explicit_exit_notify_ = static_cast<uint32_t>(s.get_uint(openvpn::keys::kExplicitExitNotify, 1, 100));
  // the server's certificate
  const StringView cert_tls = s.get(openvpn::keys::kRemoteCertTls).trimmed();
  if (cert_tls == "server") remote_cert_tls_server_ = true;
  else if (!cert_tls.empty()) return bad("openvpn_remote_cert_tls must be server or empty (a client cannot require a client certificate of its server)");
  if (!verify_name_.assign(s.get(openvpn::keys::kVerifyX509Name).trimmed())) [[unlikely]] return bad("out of memory");
  const StringView verify_type = s.get(openvpn::keys::kVerifyX509Type).trimmed();
  if (verify_type.empty() || verify_type == "subject") verify_type_ = VerifyType::Subject;
  else if (verify_type == "name") verify_type_ = VerifyType::Name;
  else if (verify_type == "name-prefix") verify_type_ = VerifyType::NamePrefix;
  else return bad("openvpn_verify_x509_type must be subject, name or name-prefix");
  const StringView vmin = s.get(openvpn::keys::kTlsVersionMin).trimmed(), vmax = s.get(openvpn::keys::kTlsVersionMax).trimmed();
  if (vmin == "1.3") allow_tls12_ = false;
  else if (!(vmin.empty() || vmin == "1.0" || vmin == "1.1" || vmin == "1.2")) return bad("openvpn_tls_version_min must be 1.0, 1.1, 1.2 or 1.3");
  if (vmax == "1.2" || vmax == "1.1" || vmax == "1.0") allow_tls13_ = false;
  else if (!(vmax.empty() || vmax == "1.3")) return bad("openvpn_tls_version_max must be 1.2 or 1.3");
  if (vmax == "1.1" || vmax == "1.0") return bad("TLS 1.0 and 1.1 are not spoken: openvpn_tls_version_max must be at least 1.2");
  if (!allow_tls12_ && !allow_tls13_) return bad("openvpn_tls_version_min is above openvpn_tls_version_max");
  // authentication
  const StringView user = s.get(network::vpn::keys::kUser);
  auth_user_pass_ = s.get_bool(openvpn::keys::kAuthUserPass, !user.empty());
  if (!user_.assign(user)) [[unlikely]] return bad("out of memory");
  if (!static_challenge_.assign(s.get(openvpn::keys::kStaticChallenge))) [[unlikely]] return bad("out of memory");
  static_challenge_echo_ = s.get_bool(openvpn::keys::kStaticChallengeEcho, false);
  if (!pull_filter_.assign(s.get(openvpn::keys::kPullFilter))) [[unlikely]] return bad("out of memory");
  // CA
  const StringView ca = s.get(network::vpn::keys::kCaCertificate);
  if (!ca.trimmed().empty()) {
    if (ca_store_.add_pem(ca.data(), ca.size()) == 0) return bad("the profile's CA certificate (ca) holds no certificate");
    have_ca_ = true;
  }
  tofu_ = !have_ca_ && !env_.trust;
  const uint64_t mtu = s.get_uint(network::vpn::keys::kMtu, 0, 9000);
  profile_mtu_ = static_cast<uint16_t>(mtu >= 576 ? mtu : 0);
  // proxies: "host port"
  const StringView http = s.get(openvpn::keys::kHttpProxy).trimmed(), socks = s.get(openvpn::keys::kSocksProxy).trimmed();
  if (!http.empty() || !socks.empty()) {
    if (!http.empty() && !socks.empty()) return bad("openvpn_http_proxy and openvpn_socks_proxy cannot both be set");
    StringView words[3];
    char scratch[512];
    const int n = split_words(http.empty() ? socks : http, words, 3, ArrayView<char>(scratch));
    uint64_t port = 0;
    if (n < 1) return bad("the proxy setting is malformed");
    if (n >= 2 && (!words[1].parse_uint(&port) || port == 0 || port > 65535)) return bad("the proxy's port is not a port number");
    proxy_.kind = http.empty() ? ProxyKind::Socks5 : ProxyKind::Http;
    proxy_.port = static_cast<uint16_t>(n >= 2 ? port : (http.empty() ? 1080 : 8080));
    Ipv4Address v4;
    Ipv6Address v6;
    if (parse_ipv4(words[0], &v4)) proxy_.address = IpAddress(v4);
    else if (parse_ipv6(words[0], &v6)) proxy_.address = IpAddress(v6);
    else {
      // a proxy name is resolved once, here (start() may block for the user anyway)
      if (!env_.transport->resolve(words[0], 10000, &v4)) return bad("the proxy's name could not be resolved");
      proxy_.address = IpAddress(v4);
    }
    if (proxy_.kind == ProxyKind::Http && !default_tcp_) return bad("an HTTP proxy carries only TCP: set openvpn_proto to tcp");
    if (!proxy_user_.assign(s.get(openvpn::keys::kHttpProxyUser))) [[unlikely]] return bad("out of memory");
  }
  return true;
}

bool OpenVpnTunnel::load_private_key() {
  const StringView cert = env_.profile->settings.get(network::vpn::keys::kClientCertificate);
  if (cert.trimmed().empty()) return true;
  String key(allocator_), key_password(allocator_);
  if (!env_.secrets->secret(secrets::kPrivateKey, &key) || key.empty()) {
    error_ = TunnelError::Configuration;
    return error_text_.assign("the profile has a client certificate but no private key"), false;
  }
  tls::KeyLoadStatus status = tls::ClientIdentity::key_is_encrypted(key.view()) ? tls::KeyLoadStatus::NeedPassword : identity_.load(cert, key.view(), StringView());
  for (int attempt = 0; status == tls::KeyLoadStatus::NeedPassword || (status == tls::KeyLoadStatus::WrongPassword && attempt < 3); ++attempt) {
    const bool have = attempt == 0 && env_.secrets->secret(secrets::kKeyPassword, &key_password) && !key_password.empty();
    if (!have && !env_.secrets->ask("Private key password", attempt ? "The password was wrong. Password for the private key:" : "Password for the private key:", true,
                                    &key_password)) {
      wipe(key);
      error_ = TunnelError::Cancelled;
      return error_text_.assign("no password was given for the private key"), false;
    }
    status = identity_.load(cert, key.view(), key_password.view());
    wipe(key_password);
  }
  wipe(key);
  if (status == tls::KeyLoadStatus::Ok) return true;
  error_ = status == tls::KeyLoadStatus::WrongPassword ? TunnelError::Authentication : status == tls::KeyLoadStatus::Unsupported ? TunnelError::Unsupported : TunnelError::Configuration;
  const char* why = status == tls::KeyLoadStatus::WrongPassword ? "the private key's password is wrong"
                    : status == tls::KeyLoadStatus::Unsupported ? "the private key is of a kind that is not supported (RSA, ECDSA P-256 and P-384 are)"
                    : status == tls::KeyLoadStatus::OutOfMemory ? "out of memory"
                                                                 : "the client certificate or its private key is malformed, or they do not belong together";
  return error_text_.assign(why), false;
}

bool OpenVpnTunnel::load_credentials() {
  if (static_mode_) {
    // the pre-shared key (--secret): an OpenVPN static key file of 2048 bits
    String text(allocator_);
    const bool have = env_.secrets->secret(secrets::kTlsAuthKey, &text) && !text.empty();
    const bool ok = have && parse_static_key(text.view(), &static_key_);
    wipe(text);
    if (!ok) {
      error_ = TunnelError::Configuration;
      return error_text_.assign(!have ? "static key mode needs the shared key (secret), and the profile has none" : "the shared key (secret) is not an OpenVPN static key"),
             false;
    }
    return true;
  }
  if (!load_private_key()) return false;
  if (wrap_mode_ != TlsWrap::None) {
    String text(allocator_);
    const bool have = env_.secrets->secret(secrets::kTlsAuthKey, &text) && !text.empty();
    bool ok = have;
    if (ok) ok = wrap_mode_ == TlsWrap::TlsCryptV2 ? parse_tls_crypt_v2_client_key(text.view(), &wrap_key_, &wkc_) : parse_static_key(text.view(), &wrap_key_);
    wipe(text);
    if (!ok) {
      error_ = TunnelError::Configuration;
      return error_text_.assign(!have ? "the profile uses tls-auth / tls-crypt but has no key for it (tls_auth)"
                                : wrap_mode_ == TlsWrap::TlsCryptV2 ? "the tls-crypt-v2 client key is malformed"
                                                                    : "the tls-auth / tls-crypt key is not an OpenVPN static key"),
             false;
    }
  }
  if (auth_user_pass_) {
    if (user_.empty() && !env_.secrets->ask("OpenVPN sign-in", "User name:", false, &user_)) {
      error_ = TunnelError::Cancelled;
      return error_text_.assign("no user name was given"), false;
    }
    if (!env_.secrets->secret(secrets::kPassword, &password_)) {
      error_ = TunnelError::Cancelled;
      return error_text_.assign("no password was given"), false;
    }
  }
  if (proxy_.kind != ProxyKind::None && !proxy_user_.empty()) {
    if (!env_.secrets->secret(secrets::kProxyPassword, &proxy_password_)) {
      error_ = TunnelError::Cancelled;
      return error_text_.assign("no password was given for the proxy"), false;
    }
    proxy_.user = proxy_user_.view();
    proxy_.password = proxy_password_.view();
  }
  return true;
}

bool OpenVpnTunnel::ask_static_challenge() {
  wipe(challenge_password_);
  if (!auth_user_pass_ || static_challenge_.empty() || !auth_token_.empty() || use_crv1_) return true;
  String response(allocator_);
  if (!env_.secrets->ask("OpenVPN challenge", static_challenge_.view(), !static_challenge_echo_, &response)) {
    fail(TunnelError::Cancelled, "the challenge was not answered");
    return false;
  }
  // "SCRV1:" base64(password) ":" base64(response)
  const bool ok = challenge_password_.append("SCRV1:") && append_base64(password_.view().bytes(), &challenge_password_) && challenge_password_.push_back(':') &&
                  append_base64(response.view().bytes(), &challenge_password_);
  wipe(response);
  if (!ok) [[unlikely]] fail(TunnelError::Internal, "out of memory");
  return ok;
}

bool OpenVpnTunnel::build_peer_info() {
  peer_info_.clear();
  uint32_t proto = kIvProtoDataV2 | kIvProtoRequestPush | kIvProtoTlsKeyExport | kIvProtoAuthPendingKw | kIvProtoDnsOption | kIvProtoCcExitNotify |
                   kIvProtoAuthFailTemp;
  bool ok = peer_info_.append("IV_VER=2.6.12\nIV_PLAT=theorycraftos\nIV_PROTO=") && peer_info_.append_uint(proto) && peer_info_.append("\nIV_NCP=2\nIV_CIPHERS=") &&
            peer_info_.append(data_ciphers_text_.view()) && peer_info_.append("\nIV_MTU=1600\nIV_TCPNL=1\n");
  ok = ok && append_compress_peer_info(profile_compress_, &peer_info_);
  ok = ok && peer_info_.append("IV_SSO=crtext\n");
  return ok;
}

bool OpenVpnTunnel::build_options_string() {
  // the options string of OpenVPN 2.x (options_string()): only compared and warned about by servers
  options_string_.clear();
  const Remote& r = remotes_[remote_index_];
  const bool v6 = r.address.v6;
  const uint32_t mac = cipher_is_aead(fallback_cipher_) ? 0 : digest_bytes(auth_digest_);
  bool ok = options_string_.append(tap_ ? "V4,dev-type tap,link-mtu 1549,tun-mtu 1500,proto " : "V4,dev-type tun,link-mtu 1549,tun-mtu 1500,proto ") &&
            options_string_.append(r.tcp ? (v6 ? "TCPv6_CLIENT" : "TCPv4_CLIENT") : (v6 ? "UDPv6" : "UDPv4"));
  if (static_mode_) {
    // (only a peer that does not pull says its own addresses: ifconfig_options_string() with remote false)
    if (profile_ifconfig6_) ok = ok && options_string_.append(",tun-ipv6");
    const auto dotted = [&](Ipv4Address v) {
      return options_string_.append_uint(v.octets[0]) && options_string_.push_back('.') && options_string_.append_uint(v.octets[1]) && options_string_.push_back('.') &&
             options_string_.append_uint(v.octets[2]) && options_string_.push_back('.') && options_string_.append_uint(v.octets[3]);
    };
    if (profile_ifconfig_) ok = ok && options_string_.append(",ifconfig ") && dotted(profile_local_) && options_string_.push_back(' ') && dotted(profile_second_);
  }
  if (profile_compress_.algorithm != CompressAlgorithm::Undefined) ok = ok && options_string_.append(",comp-lzo");
  if (fragment_) ok = ok && options_string_.append(",mtu-dynamic");
  if (key_direction_ >= 0) ok = ok && options_string_.append(",keydir ") && options_string_.append_uint(static_cast<uint64_t>(key_direction_));
  const bool null_cipher = static_mode_ && !static_config_.encrypt;
  ok = ok && options_string_.append(",cipher ") && options_string_.append(null_cipher ? "[null-cipher]" : cipher_name(fallback_cipher_)) && options_string_.append(",auth ") &&
       options_string_.append(mac ? digest_name(auth_digest_) : "[null-digest]") && options_string_.append(",keysize ") &&
       options_string_.append_uint(null_cipher ? 0 : cipher_key_bytes(fallback_cipher_) * 8);
  if (static_mode_) {
    ok = ok && options_string_.append(",secret");
    if (!static_config_.packet_ids) ok = ok && options_string_.append(",no-replay");
    return ok;
  }
  if (wrap_mode_ == TlsWrap::TlsAuth) ok = ok && options_string_.append(",tls-auth");
  ok = ok && options_string_.append(",key-method 2,tls-client");
  return ok;
}

bool OpenVpnTunnel::start() {
  if (state_ != TunnelState::Idle) return state_ != TunnelState::Failed;
  state_ = TunnelState::Connecting;
  if (!env_.allocator || !env_.transport || !env_.profile || !env_.sink || !env_.secrets || !env_.random) [[unlikely]] {
    error_ = TunnelError::Internal;
    (void)error_text_.assign("the tunnel was given an incomplete environment");
    state_ = TunnelState::Failed;
    return false;
  }
  if (!read_profile() || !load_credentials()) {
    log("cannot start: ", error_text_.view());
    state_ = TunnelState::Failed;
    return false;
  }
  if (!build_peer_info()) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  if (!begin_session()) return false;
  return true;
}

// ------------------------------------------------------------------------------------------------ sessions

bool OpenVpnTunnel::begin_session() {
  end_session();
  Remote& r = remotes_[remote_index_];
  if (!r.resolved) return true;   // (poll() resolves it, then comes back here)
  if (!build_options_string()) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  // the data path of the new session: the profile's compression until a push changes it, nothing half put together
  start_compression(profile_compress_);
  fragment_out_.reset();
  fragment_in_.reset();
  dhcp_waiting_ = dhcp_gateway_only_ = false;
  if (tap_) {
    ether_ = UniquePointer<EthernetAdapter>::make(allocator_, allocator_, static_cast<IEthernetTunnel&>(*this), mac_);
    if (!ether_) [[unlikely]] {
      fail(TunnelError::Internal, "out of memory");
      return false;
    }
  }
  if (static_mode_) return begin_static_session();
  if (!ask_static_challenge()) return false;
  if (!env_.random->fill(ByteView(session_id_))) [[unlikely]] {
    fail(TunnelError::Internal, "no random numbers");
    return false;
  }
  have_server_session_ = false;
  if (!wrap_.init(wrap_mode_, wrap_mode_ == TlsWrap::None ? nullptr : &wrap_key_, key_direction_, auth_digest_, wkc_.view(), true)) [[unlikely]] {
    fail(TunnelError::Configuration, "the tls-auth / tls-crypt key cannot be used");
    return false;
  }
  const uint64_t t = now();
  if (!link_.open(r.address, r.port, r.tcp, proxy_, r.host.view(), t)) {
    fail_or_failover(link_.failure_error() == TunnelError::None ? TunnelError::Unreachable : link_.failure_error(), link_.failure());
    return state_ != TunnelState::Failed;
  }
  session_started_ms_ = t;
  handshake_deadline_ms_ = t + hand_window_ms_;
  last_received_ms_ = last_sent_ms_ = t;
  push_done_ = push_requested_ = false;
  pushed_ = PushedOptions();
  tls_ekm_ = cc_exit_ = false;
  peer_id_ = -1;
  ping_ = profile_ping_;
  ping_restart_ = profile_ping_restart_;
  next_key_id_ = 1;
  negotiating_ = make_key_state(0, true);
  if (!negotiating_) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  String text(allocator_);
  if (text.append(r.host.view()) && text.push_back(':') && text.append_uint(r.port) && text.append(r.tcp ? " over TCP" : " over UDP") &&
      text.append(proxy_.kind == ProxyKind::Http ? " through an HTTP proxy" : proxy_.kind == ProxyKind::Socks5 ? " through a SOCKS proxy" : ""))
    log("connecting to ", text.view());
  return true;
}

bool OpenVpnTunnel::begin_static_session() {
  Remote& r = remotes_[remote_index_];
  static_ = UniquePointer<StaticKeyChannel>::make(allocator_, allocator_);
  if (!static_) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  if (!static_->init(static_key_, static_config_, env_.random)) {
    fail(TunnelError::Configuration, "the shared key cannot be used with this cipher");
    return false;
  }
  const uint64_t t = now();
  if (!link_.open(r.address, r.port, r.tcp, proxy_, r.host.view(), t)) {
    fail_or_failover(link_.failure_error() == TunnelError::None ? TunnelError::Unreachable : link_.failure_error(), link_.failure());
    return state_ != TunnelState::Failed;
  }
  session_started_ms_ = t;
  handshake_deadline_ms_ = t + hand_window_ms_;
  last_received_ms_ = last_sent_ms_ = t;
  pushed_ = PushedOptions();
  peer_id_ = -1;
  cipher_ = fallback_cipher_;
  data_digest_ = auth_digest_;
  ping_ = profile_ping_;
  ping_restart_ = profile_ping_restart_;
  // OCC: an OCC_REQUEST every OCC_INTERVAL_SECONDS until the peer answers, at most OCC_N_TRIES times
  occ_tries_ = 0;
  occ_waiting_ = true;
  next_occ_ms_ = t + kOccIntervalMs;
  String text(allocator_);
  if (text.append(r.host.view()) && text.push_back(':') && text.append_uint(r.port) && text.append(r.tcp ? " over TCP" : " over UDP") &&
      text.append(" with a static key"))
    log("connecting to ", text.view());
  // nothing to negotiate: the data channel is ready now (as OpenVPN, which completes its initialization at once)
  return become_up();
}

void OpenVpnTunnel::start_compression(const CompressOptions& options) {
  compress_options_ = options;
  compressor_->configure(options);
  compress_ = compress_framing(options);
}

void OpenVpnTunnel::end_session() {
  primary_ = UniquePointer<KeyState>();
  negotiating_ = UniquePointer<KeyState>();
  lame_ = UniquePointer<KeyState>();
  static_ = UniquePointer<StaticKeyChannel>();
  ether_ = UniquePointer<EthernetAdapter>();
  dhcp_waiting_ = false;
  link_.close();
}

bool OpenVpnTunnel::next_usable_remote() {
  if (remote_index_ + 1 >= remotes_.count()) return false;
  ++remote_index_;
  return true;
}

void OpenVpnTunnel::fail_or_failover(TunnelError error, StringView why) {
  // before the tunnel was ever up, a server that cannot be reached gives way to the next one
  if (!ever_up_ && (error == TunnelError::Unreachable || error == TunnelError::Timeout) && remote_index_ + 1 < remotes_.count()) {
    log("trying the next server: ", why);
    restart_ = true;
    restart_next_ = true;
    return;
  }
  fail(error, why);
}

void OpenVpnTunnel::reconnect(const char* why, bool next_remote) {
  if (busy()) return;
  if (++reconnects_ > kMaxReconnects) {
    fail(TunnelError::Protocol, "the server made the tunnel reconnect too many times");
    return;
  }
  log("reconnecting: ", why);
  state_ = TunnelState::Connecting;
  restart_ = true;   // (settle() does it, and waits out reconnect_at_ms_ first)
  restart_next_ = next_remote;
}

// ------------------------------------------------------------------------------------------------ key states

UniquePointer<OpenVpnTunnel::KeyState> OpenVpnTunnel::make_key_state(uint8_t key_id, bool send_reset_now) {
  UniquePointer<KeyState> ks = UniquePointer<KeyState>::make(allocator_, allocator_);
  if (!ks) [[unlikely]] return ks;
  ks->key_id = key_id;
  ks->created_ms = now();
  ks->pipe = SharedPointer<ControlPipe>::make(allocator_, allocator_);
  if (!ks->pipe || !ks->pipe->initialize()) [[unlikely]] return UniquePointer<KeyState>();
  if (!env_.random->fill(ByteView(ks->source.pre_master)) || !env_.random->fill(ByteView(ks->source.random1)) || !env_.random->fill(ByteView(ks->source.random2)))
    [[unlikely]] return UniquePointer<KeyState>();
  TlsConfig config;
  config.server_name = nullptr;            // OpenVPN sends no SNI and checks no host name (verify-x509-name does that job)
  config.skip_hostname_check = true;
  config.trust = have_ca_ ? &ca_store_ : env_.trust;
  config.verify_certificates = !tofu_;
  config.clock = env_.wall_clock;
  config.clock_context = env_.wall_clock_context;
  config.random = env_.random;
  config.allow_tls12 = allow_tls12_;
  config.allow_tls13 = allow_tls13_;
  config.handshake_timeout_ms = static_cast<uint32_t>(hand_window_ms_);
  config.client_identity = identity_.loaded() ? &identity_ : nullptr;
  SharedPointer<ITcpSocket> inner = ks->pipe;
  ks->tls = UniquePointer<TlsSocket>::make(allocator_, *env_.transport, allocator_, config, static_cast<SharedPointer<ITcpSocket>&&>(inner));
  if (!ks->tls) [[unlikely]] return UniquePointer<KeyState>();
  const uint8_t reset = key_id == 0 ? (wrap_mode_ == TlsWrap::TlsCryptV2 ? kControlHardResetClientV3 : kControlHardResetClientV2) : kControlSoftResetV1;
  if (send_reset_now && !ks->reliable.send(reset, ConstByteView(), now())) [[unlikely]] return UniquePointer<KeyState>();
  return ks;
}

OpenVpnTunnel::KeyState* OpenVpnTunnel::key_state(uint8_t key_id) {
  if (primary_ && primary_->key_id == key_id) return primary_.get();
  if (negotiating_ && negotiating_->key_id == key_id) return negotiating_.get();
  if (lame_ && lame_->key_id == key_id) return lame_.get();
  return nullptr;
}

bool OpenVpnTunnel::send_control_packet(KeyState& ks, uint8_t opcode, uint32_t message_id, ConstByteView payload, bool with_message) {
  uint32_t acks[kMaxAcksInAck];
  const uint32_t ack_count = have_server_session_ ? ks.reliable.take_acks(acks, with_message ? kMaxAcksPiggyback : kMaxAcksInAck) : 0;
  if (!with_message && ack_count == 0) return true;
  const uint8_t sent_opcode = with_message ? opcode : static_cast<uint8_t>(kAckV1);
  rest_.clear();
  packet_.clear();
  if (!build_control_rest(sent_opcode, acks, ack_count, ConstByteView(server_session_id_), message_id, payload, &rest_) ||
      !wrap_.wrap(opcode_byte(sent_opcode, ks.key_id), ConstByteView(session_id_), rest_.view(), wire_time(), &packet_)) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  if (!link_.send(packet_.view())) {
    // (not sent: the acks go again with the next packet)
    ks.reliable.restore_acks(acks, ack_count);
    return false;
  }
  last_sent_ms_ = now();
  return true;
}

void OpenVpnTunnel::flush_control(KeyState& ks) {
  const uint64_t t = now();
  // what TLS has to send, in messages, once the peer's reset came (before it, the server has no session to put them in)
  const uint32_t overhead = 1 + kSessionIdBytes + wrap_.overhead() + 1 + kMaxAcksPiggyback * 4 + kSessionIdBytes + 4;
  uint32_t chunk = link_.path_payload() > overhead + 100 ? link_.path_payload() - overhead : 100;
  if (chunk > 1250) chunk = 1250;
  if (chunk > Reliable::kMaxPayload) chunk = Reliable::kMaxPayload;
  while (ks.peer_reset_seen && ks.pipe->waiting() && ks.reliable.can_send()) {
    uint8_t piece[Reliable::kMaxPayload];
    const uint32_t n = ks.pipe->take(ByteView(piece).first(chunk));
    if (!ks.reliable.send(kControlV1, ConstByteView(piece, n), t)) [[unlikely]] break;
  }
  for (int slot; (slot = ks.reliable.due(t)) >= 0;) {
    if (!send_control_packet(ks, ks.reliable.message_opcode(slot), ks.reliable.message_id(slot), ks.reliable.message_payload(slot), true)) break;
    ks.reliable.mark_sent(slot, t);
  }
  while (ks.reliable.pending_acks() && have_server_session_)
    if (!send_control_packet(ks, kAckV1, 0, ConstByteView(), false)) break;
}

bool OpenVpnTunnel::send_control_text(KeyState& ks, StringView text) {
  // a control message is the text and its NUL, as TLS application data
  return ks.app_out.append(text.bytes()) && ks.app_out.put8(0);
}

bool OpenVpnTunnel::check_server_identity(KeyState& ks) {
  const ConstByteView der = ks.tls->server_certificate();
  if (der.empty()) [[unlikely]] {
    fail(TunnelError::ServerIdentity, "the server sent no certificate");
    return false;
  }
  crypto::Certificate cert;
  if (crypto::parse_certificate(der, &cert) != crypto::CertStatus::Ok) [[unlikely]] {
    fail(TunnelError::ServerIdentity, "the server's certificate is malformed");
    return false;
  }
  String subject(allocator_), common_name(allocator_);
  if (!read_subject(cert.subject, &subject, &common_name)) [[unlikely]] {
    fail(TunnelError::ServerIdentity, "the server's certificate has a malformed subject");
    return false;
  }
  if (tofu_) {
    uint8_t fingerprint[32];
    crypto::hash(crypto::HashKind::Sha256, der, fingerprint);
    if (identity_confirmed_) {
      if (!crypto::equal_constant_time(fingerprint, accepted_fingerprint_, 32)) {
        fail(TunnelError::ServerIdentity, "the server's certificate changed while connected");
        return false;
      }
    } else {
      String key(allocator_), description(allocator_);
      const Remote& r = remotes_[remote_index_];
      const bool ok = key.append("openvpn:") && key.append(r.host.view()) && key.push_back(':') && key.append_uint(r.port) &&
                      description.append("OpenVPN server certificate for ") && description.append(subject.view());
      if (!ok) [[unlikely]] {
        fail(TunnelError::Internal, "out of memory");
        return false;
      }
      if (!env_.secrets->confirm_identity(key.view(), fingerprint, description.view())) {
        fail(TunnelError::ServerIdentity, "the server's certificate was not trusted");
        return false;
      }
      ByteView(accepted_fingerprint_).copy_from(ConstByteView(fingerprint));
      identity_confirmed_ = true;
    }
  }
  if (remote_cert_tls_server_) {
    // OpenVPN: the extended key usage must name TLS Web Server Authentication, and a key usage must be present
    if (!cert.has_ext_key_usage || !cert.server_auth) {
      fail(TunnelError::ServerIdentity, "the server's certificate is not for a TLS server (remote-cert-tls server: no serverAuth extended key usage)");
      return false;
    }
    if (!cert.has_key_usage || !(cert.key_usage & (crypto::Certificate::kDigitalSignature | crypto::Certificate::kKeyEncipherment | crypto::Certificate::kKeyAgreement))) {
      fail(TunnelError::ServerIdentity, "the server's certificate has no suitable key usage (remote-cert-tls server)");
      return false;
    }
  }
  if (!verify_name_.empty()) {
    const StringView want = verify_name_.view();
    const bool match = verify_type_ == VerifyType::Subject ? subject.view() == want
                       : verify_type_ == VerifyType::Name  ? common_name.view() == want
                                                           : common_name.view().starts_with(want);
    if (!match) {
      log("the server's certificate is ", subject.view());
      fail(TunnelError::ServerIdentity, "the server's certificate does not carry the expected name (verify-x509-name)");
      return false;
    }
  }
  if (!ks.identity_checked) log("server certificate: ", subject.view(), tofu_ ? " (trusted by the user)" : "");
  ks.identity_checked = true;
  return true;
}

void OpenVpnTunnel::drive_key_state(KeyState& ks) {
  if (busy()) return;
  // in-order messages from the server: resets, then the TLS stream
  uint8_t opcode = 0;
  while (ks.reliable.next_in_order(&opcode, &ks.message)) {
    if (opcode == kControlHardResetServerV2 || opcode == kControlSoftResetV1) {
      ks.peer_reset_seen = true;
    } else if (opcode == kControlV1) {
      if (!ks.peer_reset_seen) [[unlikely]] continue;
      if (!ks.pipe->put(ks.message.view())) [[unlikely]] {
        fail(TunnelError::Protocol, "the server sent more TLS data than fits");
        return;
      }
    }
  }
  if (ks.peer_reset_seen) {
    // pump TLS, read what came
    uint8_t buffer[2048];
    for (uint32_t n; (n = ks.tls->receive(ByteView(buffer))) > 0;)
      if (!ks.app_in.append(ConstByteView(buffer, n))) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (ks.tls->failed()) {
      const TlsError e = ks.tls->error();
      const uint8_t alert = ks.tls->alert_received();
      if (e == TlsError::Certificate) {
        const crypto::CertStatus status = ks.tls->certificate_status();
        if (status == crypto::CertStatus::UntrustedRoot && !have_ca_ && !tofu_) {
          // the system's roots do not vouch for it: the user is asked whether to trust it (a new session)
          tofu_ = true;
          log("the server's certificate is not from an authority the system trusts");
          reconnect("asking whether to trust the server's certificate", false);
          return;
        }
        String why(allocator_);
        (void)(why.append("the server's certificate was refused: ") && why.append(crypto::cert_status_name(status)));
        return fail(TunnelError::ServerIdentity, why.view());
      }
      if (e == TlsError::Alert && (alert == 42 || alert == 43 || alert == 44 || alert == 45 || alert == 46 || alert == 48 || alert == 49 || alert == 116))
        return fail(TunnelError::Authentication, "the server refused this computer's certificate");
      if (e == TlsError::Alert && (alert == 40 || alert == 70 || alert == 71))
        return fail(TunnelError::Unsupported, "the server has no TLS version, cipher suite or signature in common");
      if (e == TlsError::Unsupported) return fail(TunnelError::Unsupported, "the server has no TLS version, cipher suite or group in common");
      if (e == TlsError::Timeout) return fail_or_failover(TunnelError::Timeout, "the TLS handshake did not finish within hand-window");
      if (e == TlsError::Internal) return fail(TunnelError::Internal, "TLS ran out of memory or random numbers");
      return fail(TunnelError::Protocol, ks.key_method_received ? "the control channel's TLS session failed" : "the TLS handshake failed");
    }
    if (ks.tls->is_connected() && !ks.identity_checked) {
      if (!check_server_identity(ks)) return;
      if (ks.key_id == 0) {
        String d(allocator_);
        (void)(d.append(ks.tls->protocol_version() == 0x0304 ? "TLS 1.3, " : "TLS 1.2, ") && d.append(ks.tls->cipher_suite_name()));
        log("control channel: ", d.view(), ks.tls->client_certificate_sent() ? ", client certificate sent" : "");
      }
    }
    // key method 2, once the handshake is done and the server checked
    if (ks.identity_checked && !ks.key_method_sent) {
      ByteBuffer km(allocator_);
      const bool token = !auth_token_.empty() && !use_crv1_;
      const StringView user = use_crv1_ ? crv1_user_.view() : token && !auth_token_user_.empty() ? auth_token_user_.view() : user_.view();
      const StringView password = use_crv1_ ? crv1_password_.view() : token ? auth_token_.view() : !challenge_password_.empty() ? challenge_password_.view() : password_.view();
      const bool ok = build_key_method_2(ks.source, options_string_.view(), auth_user_pass_ || use_crv1_, user, password, peer_info_.view(), &km) && ks.app_out.append(km.view());
      km.writable_view().fill(0);
      if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
      ks.key_method_sent = true;
      if (use_crv1_) {   // (the challenge's answer goes once)
        use_crv1_ = false;
        wipe(crv1_password_);
      }
    }
    // what we have to say over TLS
    while (!(ks.app_out.size() == 0) && ks.tls->is_connected()) {
      const uint32_t n = ks.tls->send(ks.app_out.view());
      if (n == 0) break;
      ByteView all = ks.app_out.writable_view();
      for (uint64_t i = n; i < all.size(); ++i) all[i - n] = all[i];
      all.subview(all.size() - n).fill(0);
      ks.app_out.truncate(all.size() - n);
    }
    read_control_messages(ks);
  }
  if (!busy()) flush_control(ks);
}

void OpenVpnTunnel::read_control_messages(KeyState& ks) {
  if (!ks.key_method_received && ks.key_method_sent) {
    String server_options(allocator_);
    const int64_t used = parse_server_key_method_2(ks.app_in.view(), ks.server_random1, ks.server_random2, &server_options);
    if (used < 0) [[unlikely]] return fail(TunnelError::Protocol, "the server's key method 2 message is malformed");
    if (used == 0) return;
    ConstByteView rest = ks.app_in.view().subview(static_cast<uint64_t>(used));
    ByteBuffer remaining(allocator_);
    if (!remaining.append(rest)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    ks.app_in.writable_view().fill(0);
    ks.app_in.clear();
    if (!ks.app_in.append(remaining.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    ks.key_method_received = true;
    if (ks.key_id == 0) {
      log("server options: ", server_options.view());
      if (!push_requested_) {
        if (!send_control_text(ks, "PUSH_REQUEST")) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
        push_requested_ = true;
        last_push_request_ms_ = now();
      }
    } else if (!derive_data_keys(ks)) {
      return;
    }
  }
  // NUL-terminated text messages
  for (;;) {
    const ConstByteView data = ks.app_in.view();
    uint64_t end = 0;
    while (end < data.size() && data[end] != 0) ++end;
    if (end == data.size()) {
      if (data.size() > 64 * 1024) [[unlikely]] return fail(TunnelError::Protocol, "the server sent a control message that never ends");
      return;
    }
    String message(allocator_);
    if (!message.assign(StringView(data.first(end)))) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    ByteView all = ks.app_in.writable_view();
    for (uint64_t i = end + 1; i < all.size(); ++i) all[i - end - 1] = all[i];
    ks.app_in.truncate(all.size() - end - 1);
    if (!message.empty()) handle_message(ks, message.view());
    if (busy() || !key_state(ks.key_id)) return;
  }
}

bool OpenVpnTunnel::derive_data_keys(KeyState& ks) {
  Key2 keys;
  if (tls_ekm_) {
    if (!ks.tls->export_keying_material("EXPORTER-OpenVPN-datakeys", ConstByteView(), false, ByteView(keys.bytes))) [[unlikely]] {
      fail(TunnelError::Protocol, "the TLS keying material exporter failed");
      return false;
    }
  } else {
    derive_key2_prf(ks.source, ks.server_random1, ks.server_random2, session_id_, server_session_id_, &keys);
  }
  if (!ks.data.init(keys, cipher_, data_digest_, true, env_.random)) [[unlikely]] {
    fail(TunnelError::Internal, "the data channel keys could not be set");
    return false;
  }
  ks.data_ready = true;
  ks.established_ms = now();
  // the key state with this id becomes the primary
  if (negotiating_.get() == &ks) promote(negotiating_);
  return true;
}

void OpenVpnTunnel::promote(UniquePointer<KeyState>& ks) {
  if (primary_) {
    primary_->expires_ms = now() + transition_window_ms_;
    lame_ = static_cast<UniquePointer<KeyState>&&>(primary_);
    ++stats_.rekeys;
    String id(allocator_);
    (void)id.append_uint(ks->key_id);
    log("new data channel keys, key id ", id.view());
  }
  primary_ = static_cast<UniquePointer<KeyState>&&>(ks);
  stats_.handshake_ms = primary_->established_ms;
}

void OpenVpnTunnel::start_renegotiation() {
  const uint8_t id = next_key_id_;
  next_key_id_ = next_key_id_ == 7 ? 1 : next_key_id_ + 1;
  negotiating_ = make_key_state(id, true);
  if (!negotiating_) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  log("renegotiating the data channel keys");
}

// ------------------------------------------------------------------------------------------------ messages over the control channel

void OpenVpnTunnel::handle_message(KeyState& ks, StringView message) {
  if (message.starts_with("PUSH_REPLY")) {
    if (ks.key_id != 0 && push_done_) return;   // (a later push is not acted on: options change only with a new connection)
    handle_push_reply(message.substr(10));
    return;
  }
  if (message.starts_with("AUTH_FAILED")) return handle_auth_failed(message.substr(11));
  if (message.starts_with("AUTH_PENDING")) {
    // AUTH_PENDING[,timeout N]: the server is still deciding (a second factor, a web sign-in): wait for it longer
    uint64_t seconds = 0;
    const uint64_t at = message.find(StringView("timeout "));
    if (at != StringView::npos) {
      StringView number = message.substr(at + 8), tail;
      number.split_once(',', &number, &tail);
      if (!number.trimmed().parse_uint(&seconds)) seconds = 0;
    }
    if (seconds == 0 || seconds > 3600) seconds = 60;
    handshake_deadline_ms_ = now() + seconds * 1000;
    log("the server is waiting for the sign-in to be completed");
    return;
  }
  if (message.starts_with("INFO_PRE,") || message.starts_with("INFO,")) {
    const StringView info = message.substr(message.find(',') + 1);
    if (info.starts_with("CR_TEXT:")) {
      // CR_TEXT:flags:text: answer with CR_RESPONSE,base64(answer)
      StringView flags, text;
      if (!info.substr(8).split_once(':', &flags, &text)) text = info.substr(8);
      String answer(allocator_), reply(allocator_);
      if (!env_.secrets->ask("OpenVPN challenge", text, flags.find('E') == StringView::npos, &answer)) return fail(TunnelError::Cancelled, "the server's challenge was not answered");
      const bool ok = reply.append("CR_RESPONSE,") && append_base64(answer.view().bytes(), &reply) && send_control_text(ks, reply.view());
      wipe(answer);
      if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
      return;
    }
    if (info.starts_with("WEB_AUTH:") || info.starts_with("OPEN_URL:")) {
      // a web sign-in: this computer cannot open the page for the user; it is logged, and the server is waited for while the user
      // completes it elsewhere
      const uint64_t url = info.find(StringView("http"));
      log("the server asks for a web sign-in at ", url == StringView::npos ? info : info.substr(url));
      return;
    }
    log("server: ", info);
    return;
  }
  if (message.starts_with("RESTART")) {
    // RESTART[,[N]text]: reconnect (to the next server with N)
    const StringView tail = message.substr(7);
    const bool next = tail.starts_with(",[N]") || tail.starts_with(",[N");
    log("the server asks to reconnect", tail.empty() ? StringView() : StringView(": "), tail.empty() ? StringView() : tail.substr(1));
    reconnect("the server restarted the connection", next);
    return;
  }
  if (message.starts_with("HALT")) {
    const StringView tail = message.substr(4);
    log("the server ended the connection", tail.empty() ? StringView() : StringView(": "), tail.empty() ? StringView() : tail.substr(1));
    state_ = TunnelState::Closed;
    teardown_ = true;
    return;
  }
  if (message == "EXIT") {   // (the server is going away)
    reconnect("the server is shutting down", true);
    return;
  }
  log("unhandled control message: ", message.substr(0, message.size() > 80 ? 80 : message.size()));
}

void OpenVpnTunnel::handle_auth_failed(StringView reason) {
  if (reason.starts_with(",")) reason = reason.substr(1);
  if (reason.starts_with("CRV1:")) {
    // CRV1:flags:state_id:base64(user):text
    StringView rest = reason.substr(5), flags, state_id, user64, text;
    if (!rest.split_once(':', &flags, &rest) || !rest.split_once(':', &state_id, &rest) || !rest.split_once(':', &user64, &text)) [[unlikely]]
      return fail(TunnelError::Protocol, "the server's challenge is malformed");
    uint8_t user[512];
    const int64_t n = crypto::base64_decode(user64.data(), user64.size(), user, sizeof user);
    String answer(allocator_);
    if (n < 0) [[unlikely]] return fail(TunnelError::Protocol, "the server's challenge is malformed");
    if (!env_.secrets->ask("OpenVPN challenge", text, flags.find('E') == StringView::npos, &answer)) return fail(TunnelError::Cancelled, "the server's challenge was not answered");
    wipe(crv1_password_);
    const bool ok = crv1_user_.assign(StringView(ConstByteView(user, static_cast<uint64_t>(n)))) && crv1_password_.append("CRV1::") &&
                    crv1_password_.append(state_id) && crv1_password_.append("::") && crv1_password_.append(answer.view());
    wipe(answer);
    if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    use_crv1_ = true;
    reconnects_ = reconnects_ > 0 ? reconnects_ - 1 : 0;   // (a challenge is not a failure to count)
    reconnect("answering the server's challenge", false);
    return;
  }
  if (!auth_token_.empty()) {
    // the token expired or was refused: back to the password, once
    wipe(auth_token_);
    reconnect("the server refused the session token; signing in with the password again", false);
    return;
  }
  if (reason.starts_with("TEMP")) {
    // TEMP[backoff N]:text: try again later
    uint64_t backoff = 10;
    const uint64_t at = reason.find(StringView("backoff "));
    if (at != StringView::npos) {
      StringView number = reason.substr(at + 8), tail;
      number.split_once(']', &number, &tail);
      if (!number.trimmed().parse_uint(&backoff) || backoff > 600) backoff = 10;
    }
    reconnect_at_ms_ = now() + backoff * 1000;
    reconnect("the server refused the sign-in for now", false);
    return;
  }
  String why(allocator_);
  (void)(why.append("the server refused the sign-in") && (reason.empty() || (why.append(": ") && why.append(reason))));
  fail(TunnelError::Authentication, why.view());
}

void OpenVpnTunnel::handle_push_reply(StringView options) {
  const char* why = "";
  if (!parse_push_reply(options, pull_filter_.view(), &pushed_, &why)) return fail(TunnelError::Protocol, why);
  if (pushed_.more_follows) return;
  push_done_ = true;
  // the data channel: the pushed cipher (it must be one we offered), else the fallback
  cipher_ = fallback_cipher_;
  if (pushed_.have_cipher) {
    bool offered = false;
    for (uint32_t i = 0; i < data_cipher_count_; ++i) offered = offered || data_ciphers_[i] == pushed_.cipher;
    offered = offered || pushed_.cipher == fallback_cipher_;
    if (!offered) return fail(TunnelError::Unsupported, "the server pushed a data cipher that is not in openvpn_data_ciphers");
    cipher_ = pushed_.cipher;
  }
  data_digest_ = pushed_.have_auth ? pushed_.auth : auth_digest_;
  if (!cipher_is_aead(cipher_) && data_digest_ == Digest::None) log("warning: the data channel has no HMAC (auth none)");
  tls_ekm_ = pushed_.tls_ekm;
  cc_exit_ = pushed_.cc_exit;
  peer_id_ = pushed_.peer_id;
  if (pushed_.compress_count) {
    // each pushed compression option on top of the session's, as add_option() does; then OpenVPN 2.6's check of the result
    CompressOptions options = compress_options_;
    for (uint32_t i = 0; i < pushed_.compress_count; ++i) {
      const PushedOptions::CompressOption& c = pushed_.compress_options[i];
      const char* why = "";
      if (!apply_compress_option(c.kind == 0 ? "compress" : c.kind == 1 ? "comp-lzo" : "comp-noadapt", StringView(c.value), &options, &why))
        return fail(TunnelError::Protocol, why);
    }
    const char* why = "";
    if (!compress_options_valid(options, &why))
      return fail(TunnelError::Unsupported, "the server pushed compression settings that are not allowed and will result in a non-working connection (see allow-compression)");
    start_compression(options);
  }
  if (pushed_.ping) ping_ = pushed_.ping;
  if (pushed_.ping_restart) ping_restart_ = pushed_.ping_restart;
  if (pushed_.explicit_exit_notify) explicit_exit_notify_ = pushed_.explicit_exit_notify;
  if (pushed_.auth_token[0]) {
    wipe(auth_token_);
    if (!auth_token_.assign(StringView(pushed_.auth_token))) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    for (char& c : pushed_.auth_token) c = 0;
  }
  if (pushed_.auth_token_user[0] && !auth_token_user_.assign(StringView(pushed_.auth_token_user))) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  KeyState* ks = negotiating_ && negotiating_->key_id == 0 ? negotiating_.get() : nullptr;
  if (!ks) [[unlikely]] return fail(TunnelError::Protocol, "the push came on a key that is not being set up");
  if (!derive_data_keys(*ks)) return;
  become_up();
}

// ------------------------------------------------------------------------------------------------ the data channel's sizes

bool OpenVpnTunnel::data_cbc() const { return static_mode_ ? static_config_.encrypt : !cipher_is_aead(cipher_); }

// calc_packet_id_size_dc(): the long form (id and time) in static key mode, the short one with TLS; none with no-replay
uint32_t OpenVpnTunnel::packet_id_size() const {
  if (static_mode_) return static_config_.packet_ids ? 8 : 0;
  return 4;
}

// frame_calculate_protocol_header_size() with calculate_crypto_overhead() (occ false)
uint32_t OpenVpnTunnel::protocol_header_size() const {
  const Remote& r = remotes_[remote_index_];
  uint32_t size = 0;
  if (proxy_.kind == ProxyKind::Socks5 && !r.tcp) size += 10;
  if (r.tcp) size += 2;
  if (!static_mode_) size += peer_id_ >= 0 ? 4 : 1;
  const bool cbc = data_cbc();
  if (!cbc) size += packet_id_size();   // (with CBC the packet id is inside the encrypted payload)
  if (!static_mode_ && cipher_is_aead(cipher_)) return size + crypto::kAeadTagSize;
  if (cbc) size += cipher_block_bytes(cipher_);   // the IV
  return size + digest_bytes(data_digest_);
}

uint32_t OpenVpnTunnel::adjust_payload_max_cbc(uint32_t target) const {
  if (!data_cbc()) return target;
  const uint32_t block = cipher_block_bytes(cipher_);
  return target / block * block - 1;
}

// datagram_overhead(): the outer IP and UDP / TCP headers
uint32_t OpenVpnTunnel::encap_overhead() const {
  const Remote& r = remotes_[remote_index_];
  return r.address.v6 ? (r.tcp ? 60 : 48) : (r.tcp ? 40 : 28);
}

void OpenVpnTunnel::compute_frame() {
  const uint32_t header = protocol_header_size(), encap = encap_overhead();
  const uint32_t cbc_packet_id = data_cbc() ? packet_id_size() : 0;
  // frame_calculate_fragment()
  max_fragment_ = 0;
  if (fragment_) {
    const uint32_t overhead = header + (fragment_mtu_ ? encap : 0);
    const uint32_t target = fragment_ > overhead ? fragment_ - overhead : 0;
    const uint32_t adjusted = adjust_payload_max_cbc(target);
    max_fragment_ = adjusted > 4 + cbc_packet_id + 4 ? adjusted - 4 - cbc_packet_id : 4;
  }
  // the mssfix value (options_postprocess_mutate_ce()'s default), then frame_calculate_mssfix()
  mss_mtu_ = 0;
  uint32_t mssfix = 0;
  bool encap_counts = mssfix_mtu_, fixed = mssfix_fixed_;
  if (mssfix_ < 0) {
    encap_counts = true;
    fixed = false;
    const uint32_t tun_mtu = profile_mtu_ ? profile_mtu_ : kTunMtuDefault;
    if (fragment_) {
      mssfix = fragment_;
    } else if (tun_mtu == kTunMtuDefault) {
      mssfix = 1492;   // MSSFIX_DEFAULT
    } else {
      mssfix = tun_mtu;
      fixed = true;
    }
  } else {
    mssfix = static_cast<uint32_t>(mssfix_);
  }
  if (mssfix == 0) return;   // mssfix 0: off
  uint32_t mss = 0;
  if (fixed) {
    mss = mssfix > 40 ? mssfix - 40 : 0;
  } else {
    const uint32_t payload_overhead = (tap_ ? hardware::kEthernetHeaderSize : 0) + compress_overhead(compress_options_) + (fragment_ ? 4 : 0) + cbc_packet_id + 40;
    const uint32_t overhead = header + (encap_counts ? encap : 0);
    const uint32_t target = mssfix > overhead ? mssfix - overhead : 0;
    const uint32_t adjusted = adjust_payload_max_cbc(target);
    mss = adjusted > payload_overhead ? adjusted - payload_overhead : 0;
  }
  mss_mtu_ = mss + 40 < 64 + 40 ? 64 + 40 : mss + 40;   // (TunnelInterface clamps the MSS to this less 40, or 60 for IPv6: mss_fixup_ipv6's maxmss - 20)
}

bool OpenVpnTunnel::become_up() {
  compute_frame();
  TunnelAddresses a;
  const PushedOptions& p = pushed_;
  // the addresses: the push's, else the profile's own (ifconfig, ifconfig-ipv6, topology, route-gateway)
  const bool have4 = p.have_ifconfig || profile_ifconfig_;
  const Ipv4Address local = p.have_ifconfig ? p.ifconfig_local : profile_local_, second = p.have_ifconfig ? p.ifconfig_second : profile_second_;
  const Topology topology = p.have_ifconfig ? p.topology : profile_topology_;
  const bool have_gateway = p.have_route_gateway || profile_route_gateway_;
  const Ipv4Address gateway = p.have_route_gateway ? p.route_gateway : profile_gateway_;
  const bool gateway_dhcp = p.route_gateway_dhcp || (!p.have_route_gateway && profile_gateway_dhcp_);
  if (have4) {
    a.ipv4 = local;
    if (tap_ || topology == Topology::Subnet) {
      // dev tap, and topology subnet: the address and the netmask; the gateway is route-gateway
      uint8_t length = 32;
      if (!netmask_length(second, &length)) return fail(TunnelError::Protocol, "the ifconfig netmask is not contiguous"), false;
      a.ipv4_prefix = length;
      a.ipv4_peer = have_gateway ? gateway : kAnyAddress;
    } else {
      a.ipv4_prefix = topology == Topology::Net30 ? 30 : 32;
      a.ipv4_peer = second;
    }
  }
  if (p.have_ifconfig6) {
    a.ipv6 = p.ifconfig6;
    a.ipv6_prefix = p.ifconfig6_prefix;
  } else if (profile_ifconfig6_) {
    a.ipv6 = profile_ipv6_;
    a.ipv6_prefix = profile_ipv6_prefix_;
  }
  // dev tap with no address of its own (server-bridge with a DHCP server on the bridged network), or route-gateway dhcp
  const bool dhcp = tap_ && (!have4 || gateway_dhcp);
  if (!dhcp && a.ipv4.is_unspecified() && a.ipv6.is_unspecified())
    return fail(TunnelError::Protocol, static_mode_ ? "static key mode needs the addresses in the profile (openvpn_ifconfig)" : "the server pushed no address for this end of the tunnel"), false;
  for (uint32_t i = 0; i < p.route_count; ++i) (void)a.add_route(p.routes[i]);
  for (uint32_t i = 0; i < p.excluded_count; ++i) (void)a.add_excluded(p.excluded[i]);
  if (p.redirect_ipv4 || p.redirect_ipv6) {
    a.default_route = true;
    IpPrefix any;
    if (p.redirect_ipv4) {
      any.address = IpAddress(kAnyAddress);
      any.length = 0;
      (void)a.add_route(any);
    }
    if (p.redirect_ipv6) {
      any.address = IpAddress(kIpv6Any);
      any.length = 0;
      (void)a.add_route(any);
    }
  }
  for (uint32_t i = 0; i < p.dns_count; ++i) (void)a.add_dns(p.dns[i]);
  if (p.domain[0]) (void)a.set_domain(StringView(p.domain));
  // the inner MTU: with fragment, tun-mtu (OpenVPN cuts what does not fit a datagram); else what fits one datagram on the path after
  // this cipher's overhead (and, for dev tap, the Ethernet header); a pushed tun-mtu or the profile's MTU when smaller / given
  uint32_t mtu = 0;
  if (fragment_) {
    mtu = p.tun_mtu ? p.tun_mtu : kTunMtuDefault;
  } else {
    const uint32_t path = link_.path_payload();
    const uint32_t header = static_mode_ ? 0 : peer_id_ >= 0 ? 4 : 1;
    const uint32_t framing = compress_overhead(compress_options_) + (tap_ ? hardware::kEthernetHeaderSize : 0);
    const uint32_t pid = packet_id_size();
    const uint32_t mac = digest_bytes(data_digest_);
    uint32_t inner = 0;
    if (!static_mode_ && cipher_is_aead(cipher_)) {
      inner = path - header - 4 - crypto::kAeadTagSize - framing;
    } else if (data_cbc()) {
      const uint32_t block = cipher_block_bytes(cipher_);
      const uint32_t room = (path - header - mac - block) / block * block;   // the padded ciphertext
      inner = room - pid - 1 - framing;                                       // packet id, at least one byte of padding
    } else {
      inner = path - header - mac - pid - framing;                            // (static key mode, cipher none)
    }
    mtu = inner;
    if (p.tun_mtu && p.tun_mtu < mtu) mtu = p.tun_mtu;
  }
  if (profile_mtu_) mtu = profile_mtu_;
  a.mtu = static_cast<uint16_t>(mtu);
  a.mss_mtu = static_cast<uint16_t>(mss_mtu_);
  if (dhcp) {
    // the rest comes from DHCP over the tunnel: the tunnel is up once a lease is
    pending_addresses_ = a;
    dhcp_gateway_only_ = have4;
    if (!ether_ || !ether_->start_dhcp(*this)) [[unlikely]] return fail(TunnelError::Internal, "out of memory"), false;
    if (have4) ether_->set_ipv4(a.ipv4, a.ipv4_prefix, kAnyAddress);
    dhcp_waiting_ = true;
    dhcp_deadline_ms_ = now() + kDhcpWindowMs;
    log(have4 ? "asking DHCP over the tunnel for the gateway (route-gateway dhcp)" : "asking DHCP over the tunnel for an address (the server bridges this end to its network)");
    return true;
  }
  return finish_up(a);
}

void OpenVpnTunnel::on_lease(const IpConfiguration& lease) {
  if (!dhcp_waiting_ && state_ != TunnelState::Up) return;
  TunnelAddresses a = dhcp_waiting_ ? pending_addresses_ : addresses_;
  uint8_t length = 32;
  if (!netmask_length(lease.netmask, &length)) length = 24;   // (a lease always has a contiguous mask; this is only a guard)
  if (dhcp_gateway_only_) {
    a.ipv4_peer = lease.gateway;
  } else {
    a.ipv4 = lease.address;
    a.ipv4_prefix = length;
    a.ipv4_peer = lease.gateway;
    if (!lease.dns.is_unspecified()) (void)a.add_dns(IpAddress(lease.dns));
  }
  if (!dhcp_waiting_) {
    // a renewal that changed nothing the stack sees keeps the tunnel as it is; a new address reconnects it
    if (a.ipv4 != addresses_.ipv4 || a.ipv4_prefix != addresses_.ipv4_prefix) return reconnect("the DHCP lease over the tunnel changed the address", false);
    addresses_.ipv4_peer = a.ipv4_peer;
    if (ether_) ether_->set_ipv4(a.ipv4, a.ipv4_prefix, a.ipv4_peer);
    return;
  }
  dhcp_waiting_ = false;
  (void)finish_up(a);
}

void OpenVpnTunnel::on_lease_lost() {
  if (state_ == TunnelState::Up && !dhcp_gateway_only_) reconnect("the DHCP lease over the tunnel ran out", false);
}

bool OpenVpnTunnel::finish_up(TunnelAddresses& a) {
  if (ether_) {
    ether_->set_ipv4(a.ipv4, a.ipv4_prefix, a.ipv4_peer);
    Ipv6Address gateway6 = pushed_.have_ifconfig6 ? pushed_.ifconfig6_remote : profile_ipv6_remote_;
    ether_->set_ipv6(a.ipv6, a.ipv6_prefix, gateway6);
  }
  addresses_ = a;
  state_ = TunnelState::Up;
  ever_up_ = true;
  reconnects_ = 0;
  last_received_ms_ = last_sent_ms_ = now();
  description_.clear();
  const Remote& r = remotes_[remote_index_];
  if (static_mode_) {
    (void)(description_.append(static_config_.encrypt ? cipher_name(cipher_) : "no cipher") && description_.push_back('/') &&
           description_.append(digest_bytes(data_digest_) ? digest_name(data_digest_) : "no HMAC") && description_.append(", static key") &&
           description_.append(r.tcp ? ", TCP" : ", UDP"));
  } else {
    const bool tls13 = primary_ && primary_->tls->protocol_version() == 0x0304;
    (void)(description_.append(cipher_name(cipher_)) && (cipher_is_aead(cipher_) || (description_.push_back('/') && description_.append(digest_name(data_digest_)))) &&
           description_.append(tls13 ? ", TLS 1.3" : ", TLS 1.2") && description_.append(r.tcp ? ", TCP" : ", UDP") &&
           (!tls_ekm_ || description_.append(", TLS-EKM")));
  }
  if (tap_) (void)description_.append(", Ethernet (tap)");
  if (fragment_) (void)description_.append(", fragment");
  String summary(allocator_);
  (void)(summary.append_uint(a.mtu) && summary.append(" byte MTU, ") && summary.append(static_mode_ ? "static key" : peer_id_ >= 0 ? "P_DATA_V2" : "P_DATA_V1") &&
         summary.append(", compression ") && summary.append(compress_non_stub(compress_options_) ? compress_setting(compress_options_) : "off") &&
         (!compress_non_stub(compress_options_) || (compress_options_.flags & kCompAllowCompress) || summary.append(" (decompress only)")) &&
         (!fragment_ || (summary.append(", fragments of ") && summary.append_uint(max_fragment_))) &&
         (!a.mss_mtu || (summary.append(", MSS ") && summary.append_uint(a.mss_mtu - 40u))));
  log("up: ", description_.view());
  log("data channel: ", summary.view());
  if (pushed_.block_local) log("the server asks that the local network be blocked (redirect-gateway block-local)");
  return true;
}

// ------------------------------------------------------------------------------------------------ packets

void OpenVpnTunnel::receive_packets() {
  for (int budget = 0; budget < 256 && !busy(); ++budget) {
    if (!link_.receive(&framed_)) break;
    const ConstByteView packet = framed_.view();
    if (packet.empty()) continue;
    if (static_) {
      // static key mode: every packet is a data packet, sealed with the shared key
      uint32_t length = 0;
      if (!static_->open(packet, now() / 1000 + 2, ByteView(opened_), &length)) {
        ++stats_.packets_dropped;   // not authentic, malformed, or replayed
        continue;
      }
      last_received_ms_ = now();
      handle_decrypted(ConstByteView(opened_, length));
      continue;
    }
    const uint8_t opcode = packet[0] >> 3;
    if (opcode == kDataV1 || opcode == kDataV2) handle_data(packet);
    else handle_control(packet);
  }
}

void OpenVpnTunnel::handle_control(ConstByteView packet) {
  uint8_t op = 0, sid[kSessionIdBytes];
  if (!wrap_.unwrap(packet, &op, sid, &plain_)) {
    ++stats_.packets_dropped;   // (tampered, replayed or not ours)
    return;
  }
  ControlPacket c;
  if (!parse_control(op, sid, plain_.view(), &c)) {
    ++stats_.packets_dropped;
    return;
  }
  if (c.opcode == kControlHardResetServerV2) {
    if (!have_server_session_) {
      ByteView(server_session_id_).copy_from(ConstByteView(c.session));
      have_server_session_ = true;
    }
  } else if (c.opcode != kControlV1 && c.opcode != kAckV1 && c.opcode != kControlSoftResetV1) {
    ++stats_.packets_dropped;   // (client resets, WKc packets: not for a client)
    return;
  }
  if (!have_server_session_ || !crypto::equal_constant_time(c.session, server_session_id_, kSessionIdBytes)) {
    ++stats_.packets_dropped;
    return;
  }
  if (c.ack_count && !crypto::equal_constant_time(c.remote_session, session_id_, kSessionIdBytes)) {
    ++stats_.packets_dropped;
    return;
  }
  last_received_ms_ = now();
  KeyState* ks = key_state(c.key_id);
  if (!ks && c.opcode == kControlSoftResetV1 && c.key_id != 0 && !negotiating_ && primary_) {
    // the server starts a renegotiation
    negotiating_ = make_key_state(c.key_id, true);
    if (!negotiating_) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    next_key_id_ = c.key_id == 7 ? 1 : static_cast<uint8_t>(c.key_id + 1);
    log("the server renegotiates the data channel keys");
    ks = negotiating_.get();
  }
  if (!ks) {
    ++stats_.packets_dropped;
    return;
  }
  for (uint32_t i = 0; i < c.ack_count; ++i) ks->reliable.acknowledged(c.acks[i]);
  if (c.has_message_id && !ks->reliable.received(c.message_id, c.opcode, c.payload)) ++stats_.packets_dropped;
}

void OpenVpnTunnel::handle_data(ConstByteView packet) {
  const uint8_t opcode = packet[0] >> 3, key_id = packet[0] & 7;
  KeyState* ks = key_state(key_id);
  if (!ks || !ks->data_ready) {
    ++stats_.packets_dropped;
    return;
  }
  const uint32_t header = opcode == kDataV2 ? 4 : 1;
  uint32_t length = 0;
  if (!ks->data.open(packet, header, ByteView(opened_), &length)) {
    ++stats_.packets_dropped;   // not authentic, malformed, or replayed
    return;
  }
  last_received_ms_ = now();
  ks->bytes += length;
  ++ks->packets;
  handle_decrypted(ConstByteView(opened_, length));
}

void OpenVpnTunnel::handle_decrypted(ConstByteView payload) {
  // fragment_incoming(), then the decompression (process_incoming_link_part2())
  if (fragment_) {
    ConstByteView whole;
    const FragmentReassembler::Result r = fragment_in_.incoming(payload, now() / 1000, &whole);
    if (r == FragmentReassembler::Result::Error) [[unlikely]] {
      ++stats_.packets_dropped;
      return;
    }
    if (r == FragmentReassembler::Result::Pending) return;
    payload = whole;
  }
  if (payload.empty()) return;
  if (!unframe_incoming(compress_, payload, &plain_, kMaxPayload)) {
    ++stats_.packets_dropped;
    return;
  }
  handle_payload(plain_.view());
}

void OpenVpnTunnel::handle_payload(ConstByteView payload) {
  if (payload.size() == sizeof kPingMessage && payload.equals(ConstByteView(kPingMessage))) return;   // a keepalive
  if (payload.size() > sizeof kOccMagic && payload.first(sizeof kOccMagic).equals(ConstByteView(kOccMagic))) return handle_occ(payload.subview(sizeof kOccMagic));
  if (ether_) return ether_->receive_frame(payload);   // (dev tap: an Ethernet frame; the IP packets in it come back through deliver_packet())
  deliver_packet(payload);
}

void OpenVpnTunnel::deliver_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up && state_ != TunnelState::Closing) return;
  ++stats_.packets_received;
  stats_.bytes_received += ip_packet.size();
  env_.sink->deliver(ip_packet);
}

bool OpenVpnTunnel::send_occ(uint8_t opcode) {
  uint8_t message[sizeof kOccMagic + 1];
  ByteView(message).first(sizeof kOccMagic).copy_from(ConstByteView(kOccMagic));
  message[sizeof kOccMagic] = opcode;
  return send_data(ConstByteView(message), false);
}

void OpenVpnTunnel::handle_occ(ConstByteView message) {
  ByteBuffer reply(allocator_);
  bool ok = reply.append(ConstByteView(kOccMagic));
  switch (message[0]) {
    case kOccRequest:
      ok = ok && reply.put8(kOccReply) && reply.append(options_string_.view().bytes()) && reply.put8(0);
      break;
    case kOccMtuRequest: {
      // the largest packets this end has received and sent (the link's)
      const uint32_t size = link_.path_payload();
      const uint8_t sizes[4] = {static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size), static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size)};
      ok = ok && reply.put8(kOccMtuReply) && reply.append(ConstByteView(sizes));
      break;
    }
    case kOccMtuLoadRequest: {
      // a packet of the requested size, filled with random bytes
      if (message.size() < 3) return;
      uint32_t size = static_cast<uint32_t>(message[1]) << 8 | message[2];
      const uint32_t limit = addresses_.mtu;
      if (size > limit) size = limit;
      if (size < sizeof kOccMagic + 1) return;
      ok = ok && reply.put8(kOccMtuLoad) && reply.put_zeros(size - sizeof kOccMagic - 1);
      if (ok) (void)env_.random->fill(reply.writable_view().subview(sizeof kOccMagic + 1));
      break;
    }
    case kOccExit:
      log("the server is shutting down (OCC exit)");
      reconnect("the server is shutting down", true);
      return;
    case kOccReply:
      // (static key mode: the peer's options string came; OpenVPN only warns when it differs, and stops asking)
      if (occ_waiting_) {
        occ_waiting_ = false;
        const ConstByteView text = message.subview(1);
        uint64_t n = 0;
        while (n < text.size() && text[n]) ++n;
        log("the peer's options: ", StringView(text.first(n)));
      }
      return;
    default:
      return;   // OCC_MTU_REPLY, OCC_MTU_LOAD: nothing to answer
  }
  if (ok && state_ == TunnelState::Up) (void)send_data(reply.view(), false);
}

bool OpenVpnTunnel::send_data(ConstByteView payload, bool count_as_traffic) {
  KeyState* ks = primary_.get();
  if (!static_ && (!ks || !ks->data_ready)) return false;
  // compression (and its framing), then fragment (encrypt_sign()'s comp_frag part); every piece is sealed and sent by itself
  if (!compressor_->compress(payload, now() / 1000, &compressed_)) [[unlikely]] return false;
  if (fragment_) {
    if (!fragment_out_.send(compressed_.view(), max_fragment_, [&](ConstByteView piece) { return seal_and_send(piece); })) return false;
  } else if (!seal_and_send(compressed_.view())) {
    return false;
  }
  last_sent_ms_ = now();
  if (ks) {
    ks->bytes += payload.size();
    ++ks->packets;
  }
  if (count_as_traffic) {
    ++stats_.packets_sent;
    stats_.bytes_sent += payload.size();
  }
  return true;
}

bool OpenVpnTunnel::seal_and_send(ConstByteView piece) {
  if (static_) {
    const uint32_t n = static_->seal(piece, wire_time(), ByteView(sealed_));
    if (n == 0) [[unlikely]] return false;
    return link_.send(ConstByteView(sealed_, n));
  }
  KeyState* ks = primary_.get();
  uint8_t header[4];
  uint32_t header_length = 1;
  if (peer_id_ >= 0) {
    header[0] = opcode_byte(kDataV2, ks->key_id);
    header[1] = static_cast<uint8_t>(peer_id_ >> 16);
    header[2] = static_cast<uint8_t>(peer_id_ >> 8);
    header[3] = static_cast<uint8_t>(peer_id_);
    header_length = 4;
  } else {
    header[0] = opcode_byte(kDataV1, ks->key_id);
  }
  const uint32_t n = ks->data.seal(ConstByteView(header, header_length), piece, ByteView(sealed_));
  if (n == 0) [[unlikely]] {
    if (ks->data.next_packet_id() == 0 && !negotiating_) start_renegotiation();   // (the packet ids are used up: a new key now)
    return false;
  }
  return link_.send(ConstByteView(sealed_, n));
}

bool OpenVpnTunnel::send_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up || ip_packet.empty() || ip_packet.size() > addresses_.mtu) {
    ++stats_.packets_dropped;
    return false;
  }
  // (dev tap: framed for the next hop, which may first be asked for with ARP or neighbor discovery)
  if (!(ether_ ? ether_->send_packet(ip_packet) : send_data(ip_packet, true))) {
    ++stats_.packets_dropped;
    return false;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------ timers and the loop

void OpenVpnTunnel::timers() {
  const uint64_t t = now();
  if (state_ == TunnelState::Connecting && !dhcp_waiting_ && !static_ && t > handshake_deadline_ms_) {
    if (!have_server_session_) return fail_or_failover(TunnelError::Unreachable, "the server did not answer");
    return fail_or_failover(TunnelError::Timeout, push_requested_ ? "the server did not send its configuration in time" : "the key negotiation did not finish within hand-window");
  }
  // the push is asked for again until it comes
  if (state_ == TunnelState::Connecting && push_requested_ && !push_done_ && t - last_push_request_ms_ >= kPushRequestIntervalMs && negotiating_) {
    if (!send_control_text(*negotiating_, "PUSH_REQUEST")) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    last_push_request_ms_ = t;
  }
  if (ether_) ether_->poll();
  if (fragment_) fragment_in_.housekeeping(t / 1000);
  if (dhcp_waiting_ && t > dhcp_deadline_ms_) return fail_or_failover(TunnelError::Timeout, "no DHCP server answered over the tunnel (dev tap)");
  if (ether_ && ether_->dhcp_state() == DhcpState::Failed && (dhcp_waiting_ || state_ == TunnelState::Up))
    return fail(TunnelError::Timeout, "no DHCP server answered over the tunnel (dev tap)");
  if (state_ != TunnelState::Up && !(dhcp_waiting_ && state_ == TunnelState::Connecting)) return;
  // keepalive
  if (ping_restart_ && t - last_received_ms_ >= static_cast<uint64_t>(ping_restart_) * 1000) {
    return fail(TunnelError::Timeout, pushed_.ping_exit ? "the server stopped answering (ping-exit)" : "the server stopped answering (ping-restart)");
  }
  if (ping_ && t - last_sent_ms_ >= static_cast<uint64_t>(ping_) * 1000) (void)send_data(ConstByteView(kPingMessage), false);
  // static key mode: OCC requests until the peer answers (check_send_occ_req_dowork())
  if (static_ && occ_waiting_ && t >= next_occ_ms_) {
    if (++occ_tries_ >= kOccTries) {
      occ_waiting_ = false;
      log("no options consistency answer from the peer (OCC): this does not stop the tunnel");
    } else {
      (void)send_occ(kOccRequest);
      next_occ_ms_ = t + kOccIntervalMs;
    }
  }
  if (state_ != TunnelState::Up) return;
  // keys
  if (lame_ && t >= lame_->expires_ms) lame_ = UniquePointer<KeyState>();
  if (negotiating_ && t - negotiating_->created_ms > hand_window_ms_) return fail(TunnelError::Timeout, "the key renegotiation did not finish within hand-window");
  if (primary_ && !negotiating_) {
    const bool by_time = reneg_seconds_ && t - primary_->established_ms >= reneg_seconds_ * 1000;
    const bool by_bytes = reneg_bytes_ && primary_->bytes >= reneg_bytes_;
    const bool by_packets = reneg_packets_ && primary_->packets >= reneg_packets_;
    const bool by_ids = primary_->data.next_packet_id() >= DataChannel::kRenegotiateAtPacketId;
    if (by_time | by_bytes | by_packets | by_ids) start_renegotiation();
  }
}

void OpenVpnTunnel::finish_closing() {
  const uint64_t t = now();
  if (exit_notifications_left_ && t >= next_exit_notification_ms_) {
    (void)send_occ(kOccExit);
    --exit_notifications_left_;
    // (after the last one, a moment for it to leave before the socket closes)
    next_exit_notification_ms_ = t + (exit_notifications_left_ ? 1000 : 100);
  }
  bool done = exit_notifications_left_ == 0 && t >= next_exit_notification_ms_;
  if (cc_exit_ && primary_) done = done && primary_->app_out.size() == 0 && primary_->pipe->waiting() == 0 && primary_->reliable.all_acknowledged();
  if (link_.tcp()) done = done && link_.unsent() == 0;
  if (done || t >= closing_deadline_ms_) {
    end_session();
    state_ = TunnelState::Closed;
    log("closed");
  }
}

void OpenVpnTunnel::stop() {
  if (tunnel_finished(state_)) return;
  if (state_ != TunnelState::Up) {
    end_session();
    state_ = TunnelState::Closed;
    return;
  }
  state_ = TunnelState::Closing;
  closing_deadline_ms_ = now() + kExitLingerMs;
  exit_notifications_left_ = 0;
  if (cc_exit_ && primary_) {
    // the server takes "EXIT" over the control channel (protocol-flags cc-exit), for UDP and TCP alike
    if (!send_control_text(*primary_, "EXIT")) [[unlikely]] {
      end_session();
      state_ = TunnelState::Closed;
      return;
    }
  } else if (!link_.tcp()) {
    exit_notifications_left_ = explicit_exit_notify_;
    next_exit_notification_ms_ = now();
  }
  log("closing");
  finish_closing();
}

void OpenVpnTunnel::poll() {
  if (state_ == TunnelState::Idle || tunnel_finished(state_)) return;
  work();
  settle();
}

void OpenVpnTunnel::work() {
  const uint64_t t = now();
  // a session waiting to begin: a server name to resolve, a backoff to wait out
  if (state_ == TunnelState::Connecting && !negotiating_ && !primary_ && !static_) {
    if (t < reconnect_at_ms_) return;
    Remote& r = remotes_[remote_index_];
    if (!r.resolved) {
      if (!remote_query_) {
        remote_query_ = env_.transport->dns().query(r.host.view());
        if (!remote_query_) return fail_or_failover(TunnelError::Unreachable, "a server's name is not a valid host name");
      }
      const DnsStatus status = remote_query_->status();
      if (status == DnsStatus::Pending) return;
      SharedPointer<IDnsQuery> query = static_cast<SharedPointer<IDnsQuery>&&>(remote_query_);
      if (status != DnsStatus::Resolved) return fail_or_failover(TunnelError::Unreachable, "a server's name could not be resolved");
      r.address = query->ip_address();
      r.resolved = true;
    }
    if (!begin_session() || (!negotiating_ && !static_)) return;
  }
  link_.poll(t);
  if (link_.status() == Link::Status::Failed) {
    if (link_.proxy_wants_credentials() && !proxy_credentials_tried_) {
      proxy_credentials_tried_ = true;
      if (proxy_user_.empty() && !env_.secrets->ask("Proxy sign-in", "User name for the proxy:", false, &proxy_user_))
        return fail(TunnelError::Cancelled, "no user name was given for the proxy");
      if (proxy_password_.empty() && !env_.secrets->secret(secrets::kProxyPassword, &proxy_password_))
        return fail(TunnelError::Cancelled, "no password was given for the proxy");
      proxy_.user = proxy_user_.view();
      proxy_.password = proxy_password_.view();
      restart_ = true;
      return;
    }
    const TunnelError e = link_.failure_error();
    if (state_ == TunnelState::Closing) {
      state_ = TunnelState::Closed;
      teardown_ = true;
      return;
    }
    if (state_ == TunnelState::Up && e == TunnelError::Unreachable && link_.tcp()) return reconnect(link_.failure(), false);
    return fail_or_failover(e, link_.failure());
  }
  if (link_.status() != Link::Status::Ready) return;
  receive_packets();
  // the key states, in this order: a promotion moves one from negotiating to primary
  if (negotiating_ && !busy()) drive_key_state(*negotiating_);
  if (primary_ && !busy()) drive_key_state(*primary_);
  if (lame_ && !busy()) drive_key_state(*lame_);
  if (busy()) return;
  if (state_ == TunnelState::Closing) return finish_closing();
  timers();
}

}  // namespace network::vpn

namespace network::vpn {
UniquePointer<IVpnTunnel> make_openvpn_tunnel(const TunnelEnvironment& env) {
  if (!env.allocator) return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>::make_as<OpenVpnTunnel>(*env.allocator, env);
}
}  // namespace network::vpn
