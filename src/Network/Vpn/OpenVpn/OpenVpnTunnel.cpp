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
#include "Crypto/Pkcs12.hpp"
#include "Crypto/X509.hpp"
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
#include "Network/Vpn/OpenVpn/OpenVpnTlsOptions.hpp"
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

// ---- certificate checks: hashes, OIDs, cipher suite names

// A fingerprint as OpenVPN writes it ("AB:CD:...", the colons optional, either case) into out[size]. False if it is not one of that size.
bool parse_fingerprint(StringView text, uint8_t* out, uint32_t size) {
  uint32_t n = 0;
  int high = -1;
  for (char c : text.trimmed()) {
    if (c == ':' && high < 0) continue;
    const uint32_t digit = uint32_t(c - '0') < 10 ? uint32_t(c - '0') : uint32_t((c | 0x20) - 'a') < 6 ? uint32_t((c | 0x20) - 'a' + 10) : 16u;
    if (digit == 16 || n >= size) [[unlikely]] return false;
    if (high < 0) {
      high = static_cast<int>(digit);
    } else {
      out[n++] = static_cast<uint8_t>(high << 4 | static_cast<int>(digit));
      high = -1;
    }
  }
  return n == size && high < 0;
}

// A hexadecimal number (remote-cert-ku's values), at most 16 digits.
bool parse_hex(StringView text, uint64_t* out) {
  if (text.empty() || text.size() > 16) return false;
  uint64_t v = 0;
  for (char c : text) {
    const uint32_t digit = uint32_t(c - '0') < 10 ? uint32_t(c - '0') : uint32_t((c | 0x20) - 'a') < 6 ? uint32_t((c | 0x20) - 'a' + 10) : 16u;
    if (digit == 16) return false;
    v = v << 4 | digit;
  }
  *out = v;
  return true;
}

// Whether one of the fingerprints (one per line) in `list` is `hash` (size bytes). Lines that are not fingerprints of that size do not match.
bool fingerprint_listed(StringView list, const uint8_t* hash, uint32_t size) {
  uint64_t cursor = 0;
  StringView line;
  bool found = false;
  while (VpnSettings::next_line(list, &cursor, &line)) {
    uint8_t want[32];
    if (parse_fingerprint(line, want, size)) found |= crypto::equal_constant_time(want, hash, size);
  }
  return found;
}

// A dotted OID ("1.3.6.1.5.5.7.3.1") as its DER content. False if it is not one.
bool encode_oid(StringView dotted, ByteBuffer* out) {
  uint64_t arcs[32];
  uint32_t count = 0;
  StringView rest = dotted.trimmed(), item;
  while (rest.next_token('.', &item)) {
    if (count == 32 || item.empty() || !item.parse_uint(&arcs[count]) || arcs[count] > (uint64_t{1} << 56)) [[unlikely]] return false;
    ++count;
  }
  if (count < 2 || arcs[0] > 2 || (arcs[0] < 2 && arcs[1] > 39)) [[unlikely]] return false;
  for (uint32_t i = 1; i < count; ++i) {
    const uint64_t v = i == 1 ? arcs[0] * 40 + arcs[1] : arcs[i];
    uint8_t bytes[10];
    uint32_t n = 0;
    uint64_t x = v;
    do {
      bytes[n++] = static_cast<uint8_t>(x & 0x7F);
      x >>= 7;
    } while (x);
    while (n) {
      --n;
      if (!out->put8(static_cast<uint8_t>(bytes[n] | (n ? 0x80 : 0)))) [[unlikely]] return false;
    }
  }
  return true;
}

// remote-cert-eku: the OID an OpenSSL short or long name of an extended key usage stands for, or the text itself (a dotted OID).
StringView eku_oid(StringView name) {
  static constexpr struct {
    const char* short_name;
    const char* long_name;
    const char* oid;
  } kNames[] = {
      {"serverAuth", "TLS Web Server Authentication", "1.3.6.1.5.5.7.3.1"},
      {"clientAuth", "TLS Web Client Authentication", "1.3.6.1.5.5.7.3.2"},
      {"codeSigning", "Code Signing", "1.3.6.1.5.5.7.3.3"},
      {"emailProtection", "E-mail Protection", "1.3.6.1.5.5.7.3.4"},
      {"timeStamping", "Time Stamping", "1.3.6.1.5.5.7.3.8"},
      {"OCSPSigning", "OCSP Signing", "1.3.6.1.5.5.7.3.9"},
      {"ipsecIKE", "ipsec Internet Key Exchange", "1.3.6.1.5.5.7.3.17"},
      {"msSGC", "Microsoft Server Gated Crypto", "1.3.6.1.4.1.311.10.3.3"},
      {"nsSGC", "Netscape Server Gated Crypto", "2.16.840.1.113730.4.1"},
      {"anyExtendedKeyUsage", "Any Extended Key Usage", "2.5.29.37.0"},
  };
  const StringView n = name.trimmed();
  for (const auto& e : kNames)
    if (n == e.short_name || n == e.long_name) return e.oid;
  return n;
}

// DER as a PEM block ("-----BEGIN <label>-----", base64 in lines of 64, "-----END <label>-----").
bool append_pem(StringView label, ConstByteView der, String* out, allocators::IAllocator& allocator) {
  String b64(allocator);
  bool ok = append_base64(der, &b64) && out->append("-----BEGIN ") && out->append(label) && out->append("-----\n");
  for (uint64_t at = 0; ok && at < b64.size(); at += 64) {
    const uint64_t n = b64.size() - at < 64 ? b64.size() - at : 64;
    ok = out->append(b64.view().substr(at, n)) && out->push_back('\n');
  }
  ok = ok && out->append("-----END ") && out->append(label) && out->append("-----\n");
  for (uint64_t i = 0; i < b64.size(); ++i) b64.set(i, 0);
  return ok;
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
  bool retries_by_itself() const override { return true; }

  // IEthernetTunnel (dev tap)
  bool send_frame(ConstByteView frame) override { return send_data(frame, true); }
  void deliver_packet(ConstByteView ip_packet) override;
  uint64_t ethernet_now_ms() const override { return now(); }
  // IDhcpListener (dev tap with the address from DHCP)
  void on_lease(const IpConfiguration& configuration) override;
  void on_lease_lost() override;

 private:
  // A server to try, and what an OpenVPN <connection> block gave it of its own (otherwise the profile's settings apply).
  struct Remote {
    explicit Remote(allocators::IAllocator& a) : host(a), wrap_secret(a), proxy_user(a), proxy_password(a), proxy_secret(a) {}
    String host;
    uint16_t port = 0;
    bool tcp = false;
    bool resolved = false;
    bool profile_server = false;   // the profile's own server (the one the VPN manager routed outside the tunnel)
    IpAddress address;
    enum class ProxyChoice : uint8_t { Profile, Direct, Http, Socks } proxy = ProxyChoice::Profile;
    IpAddress proxy_address;
    uint16_t proxy_port = 0;
    uint32_t poll_timeout_s = 0;   // 0: the profile's
    int32_t exit_notify = -1;      // -1: the profile's
    uint16_t mtu = 0;              // 0: the profile's
    bool has_fragment = false;     // fragment of its own (0: off)
    uint32_t fragment = 0;
    bool fragment_mtu = false;
    bool has_mssfix = false;       // mssfix of its own (-1: OpenVPN's default)
    int32_t mssfix = -1;
    bool mssfix_mtu = true, mssfix_fixed = false;
    bool has_retry = false;
    uint32_t retry_s = 1, retry_max_s = 300;
    bool has_wrap = false;         // the control channel's protection is its own:
    TlsWrap wrap = TlsWrap::None;
    int key_direction = -1;
    String wrap_secret;            // the secret with its key
    Key2 key;
    UniquePointer<ByteBuffer> wkc;   // (tls-crypt-v2: the wrapped client key)
    bool own_proxy_sign_in = false;  // its proxy's sign-in is its own (proxy-auth / proxy-user / proxy-password), not the profile's:
    HttpProxyAuth proxy_auth = HttpProxyAuth::Auto;
    String proxy_user, proxy_password;   // (the password comes from the vault, or the user, when this server is first tried through its proxy)
    String proxy_secret;                 // the secret with the password
    bool proxy_password_loaded = false, proxy_credentials_tried = false;
    bool has_link_mtu = false;     // link-mtu of its own (0: none)
    uint32_t link_mtu = 0;
    int32_t mtu_extra = -1;        // tun-mtu-extra of its own (-1: the profile's)
    uint32_t tun_mtu = 0;          // the tun MTU its options give (tun-mtu, or link-mtu less the header; 0: none given)
    uint32_t max_inbound = 0;      // the largest packet taken from the server through it (OpenVPN's buffer)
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
  bool read_remote_options(StringView* words, int count, Remote* r);
  bool read_tls_options();
  bool load_pkcs12();
  bool load_wrap_key(TlsWrap mode, StringView secret_name, Key2* key, ByteBuffer* wkc);
  bool ensure_password();
  bool check_certificate_extras(KeyState& ks, const crypto::Certificate& cert, ConstByteView der);
  [[nodiscard]] bool check_crl_folder(KeyState& ks, const crypto::Certificate& leaf);
  ProxySpec proxy_for(const Remote& r) const;
  [[nodiscard]] bool load_proxy_password(Remote& r);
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
  bool begin_static_session(const ProxySpec& proxy);
  // the data channel's sizes (OpenVPN's frame calculations: mtu.c, mss.c)
  bool data_cbc() const;
  uint32_t packet_id_size() const;
  uint32_t protocol_header_size() const;
  uint32_t link_mtu_header(const Remote& r) const;
  [[nodiscard]] bool work_out_mtus();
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
  TlsWrap wrap_mode_ = TlsWrap::None, profile_wrap_mode_ = TlsWrap::None;   // (the first: the server being talked to's)
  int key_direction_ = -1, profile_key_direction_ = -1;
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
  // the profile's fragment and mssfix (a server in openvpn_remotes may have its own: begin_session() takes the server's)
  uint32_t profile_fragment_ = 0;
  bool profile_fragment_mtu_ = false;
  int32_t profile_mssfix_ = -1;
  bool profile_mssfix_mtu_ = true, profile_mssfix_fixed_ = false;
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
  bool remote_cert_tls_server_ = false, ns_cert_type_server_ = false;
  String remote_cert_ku_, remote_cert_eku_, peer_fingerprints_, verify_hashes_;
  bool verify_hash_sha256_ = false;
  List<UniquePointer<ByteBuffer>> crls_;
  bool crl_dir_ = false;   // crl-verify dir: crl_revoked_ lists the revoked serial numbers (decimal, a line each)
  String crl_revoked_;
  uint16_t suites_[2 * kMaxTlsSuites] = {};
  uint32_t suite_count_ = 0;
  uint16_t groups_[kMaxTlsGroups] = {};   // tls-groups (none: the TLS's own)
  uint32_t group_count_ = 0;
  uint32_t min_rsa_bits_ = 2048;
  bool sha1_signatures_ = false;
  // server selection: connect-retry, connect-retry-max, server-poll-timeout, remote-random-hostname
  uint32_t retry_s_ = 1, retry_max_s_ = 300, retry_rounds_ = 0, poll_timeout_s_ = 120;
  bool random_hostname_ = false;
  uint32_t unsuccessful_attempts_ = 0;
  uint64_t first_answer_deadline_ms_ = 0;
  bool routed_set_ = false;
  IpAddress routed_;
  bool auth_nocache_ = false, password_loaded_ = false;
  String verify_name_;
  enum class VerifyType : uint8_t { Subject, Name, NamePrefix } verify_type_ = VerifyType::Subject;
  bool allow_tls12_ = true, allow_tls13_ = true;
  bool auth_user_pass_ = false;
  String static_challenge_;
  bool static_challenge_echo_ = false;
  String pull_filter_;
  ProxySpec proxy_;   // the profile's proxy (a server's own replaces its kind and address)
  String proxy_user_, proxy_password_;
  String setenv_;
  bool push_peer_info_ = false;
  bool proxy_credentials_tried_ = false, proxy_password_loaded_ = false;
  bool cipher_given_ = false;   // openvpn_cipher is set (OpenVPN's --cipher / --data-ciphers-fallback)
  uint16_t profile_mtu_ = 0;
  uint32_t profile_link_mtu_ = 0;   // link-mtu (0: none)
  int32_t profile_mtu_extra_ = -1;  // tun-mtu-extra (-1: OpenVPN's default: 32 for dev tap, else 0)
  uint32_t max_inbound_payload_ = 0;   // the largest decrypted payload taken (OpenVPN's buffer: the tun MTU, at least 1600, + tun-mtu-extra)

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
      remote_cert_ku_(*env.allocator), remote_cert_eku_(*env.allocator), peer_fingerprints_(*env.allocator), verify_hashes_(*env.allocator), crls_(*env.allocator), crl_revoked_(*env.allocator),
      verify_name_(*env.allocator), static_challenge_(*env.allocator), pull_filter_(*env.allocator), proxy_user_(*env.allocator), proxy_password_(*env.allocator),
      setenv_(*env.allocator),
      user_(*env.allocator), password_(*env.allocator), challenge_password_(*env.allocator), crv1_user_(*env.allocator), crv1_password_(*env.allocator),
      auth_token_(*env.allocator), auth_token_user_(*env.allocator), ca_store_(*env.allocator), identity_(*env.allocator), wkc_(*env.allocator),
      peer_info_(*env.allocator), options_string_(*env.allocator), link_(*env.transport, *env.allocator), fragment_out_(*env.allocator),
      fragment_in_(*env.allocator, kMaxPayload), packet_(*env.allocator), rest_(*env.allocator), framed_(*env.allocator), plain_(*env.allocator), compressed_(*env.allocator) {}

namespace {
// openvpn_http_proxy_auth's values ("" is auto)
[[nodiscard]] bool parse_proxy_auth(StringView method, HttpProxyAuth* out) {
  if (method.empty() || method == "auto") *out = HttpProxyAuth::Auto;
  else if (method == "auto-nct") *out = HttpProxyAuth::AutoNoCleartext;
  else if (method == "none") *out = HttpProxyAuth::None;
  else if (method == "basic") *out = HttpProxyAuth::Basic;
  else if (method == "ntlm") *out = HttpProxyAuth::Ntlm;
  else if (method == "ntlm2") *out = HttpProxyAuth::Ntlm2;
  else [[unlikely]] return false;
  return true;
}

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
  for (Remote& r : remotes_) wipe(r.proxy_password);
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
    first.profile_server = true;
    first.address = env_.server_address;
    StringView words[16];
    char scratch[1024];
    const int n = split_words(s.get(openvpn::keys::kServerOptions), words, 16, ArrayView<char>(scratch));
    if (n < 0) return bad("openvpn_server_options is malformed");
    if (!read_remote_options(words, n, &first)) return false;
    if (first.own_proxy_sign_in) return bad("openvpn_server_options cannot give the proxy's sign-in: the profile's own settings are the first server's");
    if (!remotes_.push_back(static_cast<Remote&&>(first))) [[unlikely]] return bad("out of memory");
  }
  uint64_t cursor = 0;
  StringView line;
  const StringView remote_list = s.get(openvpn::keys::kRemotes);
  while (VpnSettings::next_line(remote_list, &cursor, &line)) {
    StringView words[40];
    char scratch[2048];
    const int n = split_words(line, words, 40, ArrayView<char>(scratch));
    if (n < 1) return bad("an entry of openvpn_remotes is malformed");
    Remote r(allocator_);
    if (!r.host.assign(words[0])) [[unlikely]] return bad("out of memory");
    r.port = env_.port ? env_.port : 1194;
    r.tcp = default_tcp_;
    // "host [port [proto]] [options]": the port and proto are the words before the first option name
    int at = 1;
    uint64_t port = 0;
    if (at < n && words[at].parse_uint(&port)) {
      if (port == 0 || port > 65535) return bad("a port in openvpn_remotes is not a port number");
      r.port = static_cast<uint16_t>(port);
      ++at;
    }
    if (at < n && (words[at].starts_with("udp") || words[at].starts_with("tcp"))) {
      r.tcp = words[at].starts_with("tcp");
      ++at;
    }
    if (!read_remote_options(words + at, n - at, &r)) return false;
    // its own proxy sign-in: the password's secret is proxy_password_<n> unless the line names one (n: its place, 2 for the first line)
    if (r.own_proxy_sign_in && r.proxy_secret.empty() &&
        !(r.proxy_secret.append(secrets::kProxyPassword) && r.proxy_secret.push_back('_') && r.proxy_secret.append_uint(remotes_.count() + 1))) [[unlikely]]
      return bad("out of memory");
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
  // remote-random: one shuffle (Fisher-Yates) when the tunnel starts
  if (s.get_bool(openvpn::keys::kRemoteRandom, false) && remotes_.count() > 1) {
    for (uint32_t i = remotes_.count() - 1; i > 0; --i) {
      uint8_t bytes[4] = {};
      if (!env_.random->fill(ByteView(bytes))) [[unlikely]] return bad("no random numbers");
      const uint32_t j = (static_cast<uint32_t>(bytes[0]) | static_cast<uint32_t>(bytes[1]) << 8 | static_cast<uint32_t>(bytes[2]) << 16 |
                          static_cast<uint32_t>(bytes[3]) << 24) % (i + 1);
      if (j != i) {
        Remote t(static_cast<Remote&&>(remotes_[i]));
        remotes_[i] = static_cast<Remote&&>(remotes_[j]);
        remotes_[j] = static_cast<Remote&&>(t);
      }
    }
  }
  random_hostname_ = s.get_bool(openvpn::keys::kRemoteRandomHostname, false);
  {
    StringView words[2];
    char scratch[64];
    const int n = split_words(s.get(openvpn::keys::kConnectRetry), words, 2, ArrayView<char>(scratch));
    uint64_t v = 0;
    if (n >= 1 && (!words[0].parse_uint(&v) || v > 86400)) return bad("openvpn_connect_retry is not a number of seconds");
    if (n >= 1) retry_s_ = static_cast<uint32_t>(v);
    if (n >= 2 && (!words[1].parse_uint(&v) || v > 86400)) return bad("openvpn_connect_retry's maximum is not a number of seconds");
    if (n >= 2) retry_max_s_ = static_cast<uint32_t>(v);
  }
  retry_rounds_ = static_cast<uint32_t>(s.get_uint(openvpn::keys::kConnectRetryMax, 0, 1000000));   // (0: for ever, OpenVPN's default)
  poll_timeout_s_ = static_cast<uint32_t>(s.get_uint(openvpn::keys::kServerPollTimeout, 120, 86400));
  if (poll_timeout_s_ == 0) poll_timeout_s_ = 120;
  // the control channel's protection
  const StringView wrap = s.get(openvpn::keys::kTlsWrap).trimmed();
  if (wrap.empty() || wrap == "none") profile_wrap_mode_ = TlsWrap::None;
  else if (wrap == "tls-auth") profile_wrap_mode_ = TlsWrap::TlsAuth;
  else if (wrap == "tls-crypt") profile_wrap_mode_ = TlsWrap::TlsCrypt;
  else if (wrap == "tls-crypt-v2") profile_wrap_mode_ = TlsWrap::TlsCryptV2;
  else return bad("openvpn_tls_wrap must be none, tls-auth, tls-crypt or tls-crypt-v2");
  const StringView direction = s.get(openvpn::keys::kKeyDirection).trimmed();
  if (direction.empty()) profile_key_direction_ = -1;
  else if (direction == "0") profile_key_direction_ = 0;
  else if (direction == "1") profile_key_direction_ = 1;
  else return bad("openvpn_key_direction must be 0, 1 or empty");
  wrap_mode_ = profile_wrap_mode_;
  key_direction_ = profile_key_direction_;
  const StringView auth = s.get(openvpn::keys::kAuth);
  if (!auth.trimmed().empty() && !parse_digest(auth, &auth_digest_)) return bad("openvpn_auth names a digest that is not supported");
  bool any_tls_auth = profile_wrap_mode_ == TlsWrap::TlsAuth, any_wrap = profile_wrap_mode_ != TlsWrap::None;
  for (const Remote& r : remotes_) {
    any_tls_auth |= r.has_wrap && r.wrap == TlsWrap::TlsAuth;
    any_wrap |= r.has_wrap && r.wrap != TlsWrap::None;
  }
  if (any_tls_auth && auth_digest_ == Digest::None) return bad("tls-auth needs an auth digest other than none");
  // the mode: TLS, or static key (--secret)
  const StringView mode = s.get(openvpn::keys::kMode).trimmed();
  if (mode == "static") static_mode_ = true;
  else if (!mode.empty() && mode != "tls") return bad("openvpn_mode must be static or empty");
  if (static_mode_ && any_wrap) return bad("static key mode (secret) cannot be used with tls-auth / tls-crypt, on any server");
  // data channel
  const StringView fallback = s.get(openvpn::keys::kCipher);
  if (static_mode_ && fallback.trimmed().equals_ignore_case("none")) {
    static_config_.encrypt = false;
  } else if (!fallback.trimmed().empty() && !parse_cipher(fallback, &fallback_cipher_)) {
    return bad("openvpn_cipher names a cipher that is not supported");
  }
  cipher_given_ = !fallback.trimmed().empty();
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
    }
    for (const Remote& r : remotes_)
      if ((r.has_fragment ? r.fragment : fragment_) && r.tcp) return bad("fragment can only be used with UDP (--fragment can only be used with --proto udp)");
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
    profile_fragment_ = fragment_;
    profile_fragment_mtu_ = fragment_mtu_;
    profile_mssfix_ = mssfix_;
    profile_mssfix_mtu_ = mssfix_mtu_;
    profile_mssfix_fixed_ = mssfix_fixed_;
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
  const StringView ns = s.get(openvpn::keys::kNsCertType).trimmed();
  if (ns == "server") ns_cert_type_server_ = true;
  else if (!ns.empty()) return bad("openvpn_ns_cert_type must be server or empty (a client cannot require a client certificate of its server)");
  if (!remote_cert_ku_.assign(s.get(openvpn::keys::kRemoteCertKu).trimmed()) || !remote_cert_eku_.assign(s.get(openvpn::keys::kRemoteCertEku).trimmed()) ||
      !peer_fingerprints_.assign(s.get(openvpn::keys::kPeerFingerprint)) || !verify_hashes_.assign(s.get(openvpn::keys::kVerifyHash))) [[unlikely]]
    return bad("out of memory");
  {
    StringView rest = remote_cert_ku_.view(), item;
    while (rest.next_token(' ', &item)) {
      uint64_t v = 0;
      if (item.trimmed().empty() || item.trimmed() == "*") continue;
      if (!parse_hex(item.trimmed(), &v) || v > 0xFFFF) return bad("openvpn_remote_cert_ku holds a value that is not a hexadecimal key usage");
    }
    ByteBuffer oid(allocator_);
    if (!remote_cert_eku_.empty() && !encode_oid(eku_oid(remote_cert_eku_.view()), &oid)) return bad("openvpn_remote_cert_eku is neither an OID nor a known name");
  }
  {
    uint64_t c = 0;
    StringView l;
    while (VpnSettings::next_line(peer_fingerprints_.view(), &c, &l)) {
      uint8_t f[32];
      if (!parse_fingerprint(l, f, 32)) return bad("openvpn_peer_fingerprint holds a line that is not a SHA-256 fingerprint");
    }
    const StringView algorithm = s.get(openvpn::keys::kVerifyHashAlgorithm).trimmed();
    if (algorithm.empty() || algorithm.equals_ignore_case("SHA1")) verify_hash_sha256_ = false;
    else if (algorithm.equals_ignore_case("SHA256")) verify_hash_sha256_ = true;
    else return bad("openvpn_verify_hash_algorithm must be SHA1 or SHA256");
    c = 0;
    while (VpnSettings::next_line(verify_hashes_.view(), &c, &l)) {
      uint8_t f[32];
      if (!parse_fingerprint(l, f, verify_hash_sha256_ ? 32 : 20)) return bad("openvpn_verify_hash holds a line that is not a fingerprint of its hash");
    }
  }
  crl_dir_ = s.get_bool(openvpn::keys::kCrlDir, false);
  if (!crl_revoked_.assign(s.get(openvpn::keys::kCrlRevoked))) [[unlikely]] return bad("out of memory");
  if (!crl_dir_ && !crl_revoked_.view().trimmed().empty()) return bad("openvpn_crl_revoked is set without openvpn_crl_dir");
  const StringView crl = s.get(openvpn::keys::kCrl);
  if (crl_dir_ && !crl.trimmed().empty()) return bad("openvpn_crl and openvpn_crl_dir cannot both be set: crl-verify is a file or a folder");
  if (!crl.trimmed().empty()) {
    if (!crypto::pem_crls(crl, allocator_, &crls_)) return bad("openvpn_crl is not valid PEM");
    if (crls_.count() == 0) return bad("openvpn_crl holds no CRL (X509 CRL block)");
    for (const UniquePointer<ByteBuffer>& one : crls_) {
      crypto::Crl parsed;
      if (crypto::parse_crl(one->view(), &parsed) == crypto::CertStatus::Malformed) return bad("a CRL in openvpn_crl is malformed");
    }
  }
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
  if (!read_tls_options()) return false;
  // authentication
  const StringView user = s.get(network::vpn::keys::kUser);
  auth_user_pass_ = s.get_bool(openvpn::keys::kAuthUserPass, !user.empty());
  if (!user_.assign(user)) [[unlikely]] return bad("out of memory");
  if (!static_challenge_.assign(s.get(openvpn::keys::kStaticChallenge))) [[unlikely]] return bad("out of memory");
  static_challenge_echo_ = s.get_bool(openvpn::keys::kStaticChallengeEcho, false);
  if (!pull_filter_.assign(s.get(openvpn::keys::kPullFilter))) [[unlikely]] return bad("out of memory");
  auth_nocache_ = s.get_bool(openvpn::keys::kAuthNoCache, false);
  push_peer_info_ = s.get_bool(openvpn::keys::kPushPeerInfo, false);
  if (!setenv_.assign(s.get(openvpn::keys::kSetenv))) [[unlikely]] return bad("out of memory");
  // CA
  const StringView ca = s.get(network::vpn::keys::kCaCertificate);
  if (!ca.trimmed().empty()) {
    if (ca_store_.add_pem(ca.data(), ca.size()) == 0) return bad("the profile's CA certificate (ca) holds no certificate");
    have_ca_ = true;
  }
  const uint64_t mtu = s.get_uint(network::vpn::keys::kMtu, 0, 9000);
  profile_mtu_ = static_cast<uint16_t>(mtu >= 576 ? mtu : 0);
  profile_link_mtu_ = static_cast<uint32_t>(s.get_uint(openvpn::keys::kLinkMtu, 0, 65535));
  {
    const StringView extra = s.get(openvpn::keys::kTunMtuExtra).trimmed();
    uint64_t v = 0;
    if (!extra.empty() && (!extra.parse_uint(&v) || v > 65535)) return bad("openvpn_tun_mtu_extra must be a size");
    profile_mtu_extra_ = extra.empty() ? -1 : static_cast<int32_t>(v);
  }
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
  }
  if (!proxy_user_.assign(s.get(openvpn::keys::kHttpProxyUser))) [[unlikely]] return bad("out of memory");
  if (!parse_proxy_auth(s.get(openvpn::keys::kHttpProxyAuth).trimmed(), &proxy_.http_auth)) return bad("openvpn_http_proxy_auth must be auto, auto-nct, none, basic, ntlm or ntlm2");

  proxy_.random = env_.random;
  proxy_.wall_clock = env_.wall_clock;
  proxy_.wall_clock_context = env_.wall_clock_context;
  for (const Remote& r : remotes_) {
    const ProxySpec p = proxy_for(r);
    if (p.kind == ProxyKind::Http && !r.tcp) return bad("an HTTP proxy carries only TCP: set openvpn_proto (or the server's protocol) to tcp");
  }
  if (!work_out_mtus()) return false;
  return true;
}

// tls-cipher, tls-ciphersuites, tls-groups and the security level that @SECLEVEL sets, as OpenVPN with OpenSSL 3 takes them
// (OpenVpnTlsOptions.hpp): the suites in the order OpenSSL offers them (TLS 1.3 first), the groups, and what the level allows.
bool OpenVpnTunnel::read_tls_options() {
  const VpnSettings& s = env_.profile->settings;
  const auto bad = [&](StringView why) {
    error_ = TunnelError::Configuration;
    (void)error_text_.assign(why);
    return false;
  };
  TlsCipherChoice tls12;
  const char* why = "";
  if (!parse_tls_cipher(s.get(openvpn::keys::kTlsCipher).trimmed(), &tls12, &why)) return bad(why);
  // (OpenVPN's default tls-cert-profile, legacy, is level 1; the RSA key size and SHA-1 signatures follow a level only when @SECLEVEL
  // names one: otherwise this TLS's own minimums, 2048 bits and no SHA-1, stay)
  const int level = tls12.security_level >= 0 ? tls12.security_level : 1;
  if (tls12.security_level >= 0) {
    min_rsa_bits_ = tls_min_rsa_bits_at(level);
    sha1_signatures_ = tls_sha1_signatures_at(level);
  }
  uint16_t tls13[kMaxTlsSuites];
  uint32_t n13 = 0;
  parse_tls_ciphersuites(s.get(openvpn::keys::kTlsCiphersuites).trimmed(), tls13, &n13);
  suite_count_ = 0;
  for (uint32_t i = 0; i < n13; ++i)
    if (tls_suite_allowed_at(tls13[i], level)) suites_[suite_count_++] = tls13[i];
  const uint32_t count13 = suite_count_;
  for (uint32_t i = 0; i < tls12.count; ++i)
    if (tls_suite_allowed_at(tls12.suites[i], level)) suites_[suite_count_++] = tls12.suites[i];
  if (allow_tls13_ && count13 == 0) {
    allow_tls13_ = false;
    log("TLS 1.3 is not offered: openvpn_tls_ciphersuites leaves none of its cipher suites");
  }
  if (allow_tls12_ && suite_count_ == count13) {
    allow_tls12_ = false;
    log("TLS 1.2 is not offered: openvpn_tls_cipher leaves none of the cipher suites this TLS has");
  }
  if (!allow_tls12_ && !allow_tls13_) return bad("openvpn_tls_cipher and openvpn_tls_ciphersuites leave no cipher suite for the TLS versions allowed");
  // the groups: tls-groups, or OpenSSL 3's default list (X25519, P-256, X448, P-521, P-384, then ffdhe2048 to ffdhe8192)
  TlsGroupChoice groups;
  const StringView named = s.get(openvpn::keys::kTlsGroups).trimmed();
  if (named.empty()) {
    static constexpr uint16_t kDefault[] = {0x001d, 0x0017, 0x001e, 0x0019, 0x0018, 0x0100, 0x0101, 0x0102, 0x0103, 0x0104};
    for (uint16_t g : kDefault) groups.groups[groups.count++] = g;
  } else if (!parse_tls_groups(named, &groups, &why)) {
    return bad(why);
  } else if (groups.left_out) {
    log("openvpn_tls_groups names groups this TLS does not have (secp224r1, binary curves, ML-KEM or hybrids): they are not offered");
  }
  group_count_ = 0;
  for (uint32_t i = 0; i < groups.count; ++i)
    if (tls_group_allowed_at(groups.groups[i], level)) groups_[group_count_++] = groups.groups[i];
  if (group_count_ == 0) return bad("openvpn_tls_groups leaves no key exchange group this TLS has (X25519, X448, the NIST and Brainpool curves, ffdhe2048-8192) at the security level");
  return true;
}

bool OpenVpnTunnel::read_remote_options(StringView* words, int count, Remote* r) {
  const auto bad = [&](StringView why) {
    error_ = TunnelError::Configuration;
    (void)error_text_.assign(why);
    return false;
  };
  const auto number = [&](int at, uint64_t limit, uint64_t* out) { return at < count && words[at].parse_uint(out) && *out <= limit; };
  const auto address = [&](StringView host, IpAddress* out) {
    Ipv4Address v4;
    Ipv6Address v6;
    if (parse_ipv4(host, &v4)) *out = IpAddress(v4);
    else if (parse_ipv6(host, &v6)) *out = IpAddress(v6);
    else if (env_.transport->resolve(host, 10000, &v4)) *out = IpAddress(v4);   // (once, here, as the profile's proxy is)
    else return false;
    return true;
  };
  for (int i = 0; i < count;) {
    const StringView name = words[i];
    uint64_t a = 0, b = 0;
    if (name == "direct") {
      r->proxy = Remote::ProxyChoice::Direct;
      i += 1;
    } else if (name == "http-proxy" || name == "socks-proxy") {
      if (i + 1 >= count) return bad("a server's proxy in openvpn_remotes has no host");
      const bool http = name == "http-proxy";
      uint64_t port = http ? 8080 : 1080;
      int used = 2;
      if (i + 2 < count && words[i + 2].parse_uint(&port)) used = 3;
      if (port == 0 || port > 65535) return bad("a server's proxy port in openvpn_remotes is not a port number");
      if (!address(words[i + 1], &r->proxy_address)) return bad("a server's proxy name in openvpn_remotes could not be resolved");
      r->proxy = http ? Remote::ProxyChoice::Http : Remote::ProxyChoice::Socks;
      r->proxy_port = static_cast<uint16_t>(port);
      i += used;
    } else if (name == "proxy-auth") {
      if (i + 1 >= count) return bad("a server's proxy-auth in openvpn_remotes needs a method");
      HttpProxyAuth method;
      if (!parse_proxy_auth(words[i + 1], &method)) return bad("a server's proxy-auth in openvpn_remotes must be auto, auto-nct, none, basic, ntlm or ntlm2");
      r->own_proxy_sign_in = true;
      r->proxy_auth = method;
      i += 2;
    } else if (name == "proxy-user" || name == "proxy-password") {
      if (i + 1 >= count || words[i + 1].empty()) return bad("a server's proxy-user / proxy-password in openvpn_remotes needs a value");
      r->own_proxy_sign_in = true;
      if (!(name == "proxy-user" ? r->proxy_user : r->proxy_secret).assign(words[i + 1])) [[unlikely]] return bad("out of memory");
      i += 2;
    } else if (name == "link-mtu") {
      if (!number(i + 1, 65535, &a)) return bad("a server's link-mtu in openvpn_remotes is not a size");
      r->has_link_mtu = true;
      r->link_mtu = static_cast<uint32_t>(a);
      i += 2;
    } else if (name == "tun-mtu-extra") {
      if (i + 1 >= count) return bad("a server's tun-mtu-extra in openvpn_remotes needs a size or -");
      r->mtu_extra = -1;
      if (words[i + 1] != "-") {
        if (!number(i + 1, 65535, &a)) return bad("a server's tun-mtu-extra in openvpn_remotes is not a size");
        r->mtu_extra = static_cast<int32_t>(a);
      }
      i += 2;
    } else if (name == "server-poll-timeout" || name == "connect-timeout") {
      if (!number(i + 1, 86400, &a) || a == 0) return bad("a server's server-poll-timeout in openvpn_remotes is not a number of seconds");
      r->poll_timeout_s = static_cast<uint32_t>(a);
      i += 2;
    } else if (name == "explicit-exit-notify") {
      if (!number(i + 1, 100, &a)) return bad("a server's explicit-exit-notify in openvpn_remotes is not a count");
      r->exit_notify = static_cast<int32_t>(a);
      i += 2;
    } else if (name == "tun-mtu") {
      if (!number(i + 1, 9000, &a)) return bad("a server's tun-mtu in openvpn_remotes is not a size");
      r->mtu = static_cast<uint16_t>(a >= 576 ? a : 0);
      i += 2;
    } else if (name == "connect-retry") {
      if (!number(i + 1, 86400, &a)) return bad("a server's connect-retry in openvpn_remotes is not a number of seconds");
      r->has_retry = true;
      r->retry_s = static_cast<uint32_t>(a);
      r->retry_max_s = 300;
      i += 2;
      if (number(i, 86400, &b)) {
        r->retry_max_s = static_cast<uint32_t>(b);
        ++i;
      }
    } else if (name == "fragment") {
      // fragment max [mtu]; 0: off on this server
      if (!number(i + 1, 65535, &a) || (a && a < 68)) return bad("a server's fragment in openvpn_remotes must be 0 or at least 68");
      r->has_fragment = true;
      r->fragment = static_cast<uint32_t>(a);
      r->fragment_mtu = i + 2 < count && words[i + 2] == "mtu";
      i += r->fragment_mtu ? 3 : 2;
    } else if (name == "mssfix") {
      // mssfix max|- [mtu|fixed] (-: OpenVPN's default)
      if (i + 1 >= count) return bad("a server's mssfix in openvpn_remotes needs a size or -");
      r->has_mssfix = true;
      r->mssfix = -1;
      if (words[i + 1] != "-") {
        if (!number(i + 1, 65535, &a)) return bad("a server's mssfix in openvpn_remotes is not a size");
        r->mssfix = static_cast<int32_t>(a);
      }
      i += 2;
      r->mssfix_mtu = r->mssfix < 0;
      r->mssfix_fixed = false;
      if (i < count && (words[i] == "mtu" || words[i] == "fixed")) {
        r->mssfix_mtu = words[i] == "mtu";
        r->mssfix_fixed = words[i] == "fixed";
        ++i;
      }
    } else if (name == "tls-wrap") {
      if (i + 3 >= count) return bad("a server's tls-wrap in openvpn_remotes needs a mode, a direction and a secret");
      const StringView mode = words[i + 1], direction = words[i + 2];
      if (mode == "none") r->wrap = TlsWrap::None;
      else if (mode == "tls-auth") r->wrap = TlsWrap::TlsAuth;
      else if (mode == "tls-crypt") r->wrap = TlsWrap::TlsCrypt;
      else if (mode == "tls-crypt-v2") r->wrap = TlsWrap::TlsCryptV2;
      else return bad("a server's tls-wrap in openvpn_remotes is not none, tls-auth, tls-crypt or tls-crypt-v2");
      if (direction == "-") r->key_direction = -1;
      else if (direction == "0" || direction == "1") r->key_direction = direction == "1";
      else return bad("a server's tls-wrap direction in openvpn_remotes is not 0, 1 or -");
      if (!r->wrap_secret.assign(words[i + 3])) [[unlikely]] return bad("out of memory");
      r->has_wrap = true;
      i += 4;
    } else {
      return bad("an entry of openvpn_remotes has an option that is not known (see OpenVpnSettings.hpp)");
    }
  }
  return true;
}

ProxySpec OpenVpnTunnel::proxy_for(const Remote& r) const {
  ProxySpec p = proxy_;
  if (r.own_proxy_sign_in) {
    p.http_auth = r.proxy_auth;
    p.user = r.proxy_user.view();
    p.password = r.proxy_password.view();
  }
  switch (r.proxy) {
    case Remote::ProxyChoice::Profile: break;
    case Remote::ProxyChoice::Direct: p.kind = ProxyKind::None; break;
    case Remote::ProxyChoice::Http:
    case Remote::ProxyChoice::Socks:
      p.kind = r.proxy == Remote::ProxyChoice::Http ? ProxyKind::Http : ProxyKind::Socks5;
      p.address = r.proxy_address;
      p.port = r.proxy_port;
      break;
  }
  return p;
}

bool OpenVpnTunnel::load_pkcs12() {
  // the bundle (base64 in the vault): its certificate and key become the client identity, its other certificates the CAs (with no ca) or
  // the chain sent with the certificate (with one), as OpenSSL takes them in OpenVPN
  String text(allocator_), password(allocator_);
  if (!env_.secrets->secret(secrets::kPkcs12, &text) || text.view().trimmed().empty()) {
    wipe(text);
    return true;
  }
  const auto bad = [&](TunnelError e, StringView why) {
    wipe(text);
    wipe(password);
    error_ = e;
    (void)error_text_.assign(why);
    return false;
  };
  if (!env_.profile->settings.get(network::vpn::keys::kClientCertificate).trimmed().empty())
    return bad(TunnelError::Configuration, "the profile has both a client certificate (cert) and a PKCS #12 bundle (pkcs12)");
  ByteBuffer der(allocator_);
  if (!der.append_unwritten(text.size())) [[unlikely]] return bad(TunnelError::Internal, "out of memory");
  const int64_t n = crypto::base64_decode(text.view().data(), text.size(), der.writable_view().data(), der.size());
  if (n <= 0) return bad(TunnelError::Configuration, "the PKCS #12 bundle (pkcs12) is not valid base64");
  der.truncate(static_cast<uint64_t>(n));
  crypto::Pkcs12Contents contents(allocator_);
  crypto::Pkcs12Status status = crypto::pkcs12_parse(der.view(), StringView(), allocator_, &contents);
  // (a bundle without a password opens with the empty one; otherwise the saved password (askpass), then the user, three more times)
  for (int attempt = 0; status == crypto::Pkcs12Status::WrongPassword && attempt < 4; ++attempt) {
    const bool have = attempt == 0 && env_.secrets->secret(secrets::kKeyPassword, &password) && !password.empty();
    if (!have && !env_.secrets->ask("Certificate password", attempt ? "The password was wrong. Password for the certificate bundle (PKCS #12):"
                                                                    : "Password for the certificate bundle (PKCS #12):",
                                    true, &password)) {
      der.writable_view().fill(0);
      return bad(TunnelError::Cancelled, "no password was given for the PKCS #12 bundle");
    }
    status = crypto::pkcs12_parse(der.view(), password.view(), allocator_, &contents);
    wipe(password);
  }
  der.writable_view().fill(0);
  if (status != crypto::Pkcs12Status::Ok) {
    return bad(status == crypto::Pkcs12Status::WrongPassword ? TunnelError::Authentication : status == crypto::Pkcs12Status::Unsupported ? TunnelError::Unsupported
               : status == crypto::Pkcs12Status::OutOfMemory                                ? TunnelError::Internal
                                                                                            : TunnelError::Configuration,
               status == crypto::Pkcs12Status::WrongPassword ? "the PKCS #12 bundle's password is wrong"
               : status == crypto::Pkcs12Status::Unsupported ? "the PKCS #12 bundle uses an encryption or integrity scheme that is not supported"
               : status == crypto::Pkcs12Status::OutOfMemory ? "out of memory"
                                                             : "the PKCS #12 bundle is malformed");
  }
  if (contents.private_key.size() == 0 || contents.key_certificate < 0) return bad(TunnelError::Configuration, "the PKCS #12 bundle has no certificate with its private key");
  String cert_pem(allocator_), key_pem(allocator_);
  bool ok = append_pem("CERTIFICATE", contents.certificates[static_cast<uint32_t>(contents.key_certificate)]->view(), &cert_pem, allocator_) &&
            append_pem("PRIVATE KEY", contents.private_key.view(), &key_pem, allocator_);
  for (uint32_t i = 0; ok && i < contents.certificates.count(); ++i) {
    if (static_cast<int32_t>(i) == contents.key_certificate) continue;
    if (have_ca_) ok = append_pem("CERTIFICATE", contents.certificates[i]->view(), &cert_pem, allocator_);   // (sent with it)
    else ok = ca_store_.add(contents.certificates[i]->view());
  }
  if (!ok) [[unlikely]] {
    wipe(key_pem);
    return bad(TunnelError::Internal, "out of memory");
  }
  if (!have_ca_ && ca_store_.count() > 0) have_ca_ = true;
  const tls::KeyLoadStatus key_status = identity_.load(cert_pem.view(), key_pem.view(), StringView());
  wipe(key_pem);
  wipe(text);
  if (key_status == tls::KeyLoadStatus::Ok) return true;
  return bad(key_status == tls::KeyLoadStatus::Unsupported ? TunnelError::Unsupported : TunnelError::Configuration,
             key_status == tls::KeyLoadStatus::Unsupported ? "the PKCS #12 bundle's key is of a kind that is not supported (RSA, ECDSA P-256 and P-384 are)"
                                                           : "the PKCS #12 bundle's certificate and key cannot be used");
}

bool OpenVpnTunnel::load_wrap_key(TlsWrap mode, StringView secret_name, Key2* key, ByteBuffer* wkc) {
  String text(allocator_);
  const bool have = env_.secrets->secret(secret_name, &text) && !text.empty();
  bool ok = have;
  if (ok) ok = mode == TlsWrap::TlsCryptV2 ? parse_tls_crypt_v2_client_key(text.view(), key, wkc) : parse_static_key(text.view(), key);
  wipe(text);
  if (ok) return true;
  error_ = TunnelError::Configuration;
  return error_text_.assign(!have ? "the profile uses tls-auth / tls-crypt but has no key for it (tls_auth)"
                            : mode == TlsWrap::TlsCryptV2 ? "the tls-crypt-v2 client key is malformed"
                                                          : "the tls-auth / tls-crypt key is not an OpenVPN static key"),
         false;
}

bool OpenVpnTunnel::ensure_password() {
  // auth-nocache forgets the password once sent: it is read (or asked for) again when it is needed again
  if (!auth_user_pass_ || password_loaded_) return true;
  if (!env_.secrets->secret(secrets::kPassword, &password_)) {
    error_ = TunnelError::Cancelled;
    return error_text_.assign("no password was given"), false;
  }
  password_loaded_ = true;
  return true;
}

bool OpenVpnTunnel::load_private_key() {
  const StringView cert = env_.profile->settings.get(network::vpn::keys::kClientCertificate);
  if (cert.trimmed().empty()) return load_pkcs12();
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
  // the control channel's keys: the profile's, and those of servers with their own
  bool profile_key_used = false;
  for (const Remote& r : remotes_) profile_key_used |= !r.has_wrap;
  if (profile_wrap_mode_ != TlsWrap::None && profile_key_used && !load_wrap_key(profile_wrap_mode_, secrets::kTlsAuthKey, &wrap_key_, &wkc_)) return false;
  for (Remote& r : remotes_) {
    if (!r.has_wrap || r.wrap == TlsWrap::None) continue;
    r.wkc = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    if (!r.wkc) [[unlikely]] return error_ = TunnelError::Internal, error_text_.assign("out of memory"), false;
    if (!load_wrap_key(r.wrap, r.wrap_secret.view(), &r.key, r.wkc.get())) return false;
  }
  if (auth_user_pass_) {
    if (user_.empty() && !env_.secrets->ask("OpenVPN sign-in", "User name:", false, &user_)) {
      error_ = TunnelError::Cancelled;
      return error_text_.assign("no user name was given"), false;
    }
    if (!ensure_password()) return false;
  }
  return true;
}

// The password of the proxy `r` is tried through, when it has a user name and the password is not yet known: from the vault, or asked for
// (OpenVPN reads the proxy's auth file when it first connects through it). False: none was given.
bool OpenVpnTunnel::load_proxy_password(Remote& r) {
  if (proxy_for(r).kind == ProxyKind::None) return true;
  if (r.own_proxy_sign_in) {
    if (r.proxy_user.empty() || r.proxy_password_loaded) return true;
    if (!env_.secrets->secret(r.proxy_secret.view(), &r.proxy_password)) return fail(TunnelError::Cancelled, "no password was given for the proxy"), false;
    r.proxy_password_loaded = true;
    return true;
  }
  if (proxy_user_.empty() || proxy_password_loaded_) return true;
  if (!env_.secrets->secret(secrets::kProxyPassword, &proxy_password_)) return fail(TunnelError::Cancelled, "no password was given for the proxy"), false;
  proxy_password_loaded_ = true;
  proxy_.user = proxy_user_.view();
  proxy_.password = proxy_password_.view();
  return true;
}

bool OpenVpnTunnel::ask_static_challenge() {
  wipe(challenge_password_);
  if (!auth_user_pass_ || static_challenge_.empty() || !auth_token_.empty() || use_crv1_) return true;
  if (!ensure_password()) {
    fail(error_, error_text_.view());
    return false;
  }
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
  // setenv IV_GUI_VER always; UV_ variables with push-peer-info (as OpenVPN sends them)
  uint64_t cursor = 0;
  StringView line;
  while (ok && VpnSettings::next_line(setenv_.view(), &cursor, &line)) {
    StringView name, value;
    if (!line.split_once('=', &name, &value)) continue;
    name = name.trimmed();
    const bool send = name == "IV_GUI_VER" || (push_peer_info_ && name.starts_with("UV_") && name.size() > 3);
    bool clean = true;
    for (char c : line) clean &= c != '\n' && c != '\r';
    if (send && clean) ok = peer_info_.append(name) && peer_info_.push_back('=') && peer_info_.append(value) && peer_info_.push_back('\n');
  }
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
  // without a CA: the fingerprints of peer-fingerprint, else the user (trust on first use), else the system's roots
  tofu_ = !have_ca_ && !env_.trust && peer_fingerprints_.empty();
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
  // what this server has of its own: the control channel's protection, the proxy
  wrap_mode_ = r.has_wrap ? r.wrap : profile_wrap_mode_;
  key_direction_ = r.has_wrap ? r.key_direction : profile_key_direction_;
  const Key2& wrap_key = r.has_wrap ? r.key : wrap_key_;
  const ConstByteView wkc = r.has_wrap ? (r.wkc ? r.wkc->view() : ConstByteView()) : wkc_.view();
  if (!load_proxy_password(r)) return false;
  const ProxySpec proxy = proxy_for(r);
  // and its fragment and mssfix (the frame is worked out again when the tunnel comes up)
  fragment_ = r.has_fragment ? r.fragment : profile_fragment_;
  fragment_mtu_ = r.has_fragment ? r.fragment_mtu : profile_fragment_mtu_;
  mssfix_ = r.has_mssfix ? r.mssfix : profile_mssfix_;
  mssfix_mtu_ = r.has_mssfix ? r.mssfix_mtu : profile_mssfix_mtu_;
  mssfix_fixed_ = r.has_mssfix ? r.mssfix_fixed : profile_mssfix_fixed_;
  // a server other than the one the VPN manager routed outside the tunnel: moved there (and the stack that reaches it taken)
  const IpAddress target = proxy.kind == ProxyKind::None ? r.address : proxy.address;
  if (!routed_set_ && r.profile_server && r.proxy == Remote::ProxyChoice::Profile) {
    routed_ = target;
    routed_set_ = true;
  } else if (!routed_set_ || !(routed_ == target)) {
    if (env_.locator) {
      INetworkStack* stack = env_.locator->move_server(target);
      if (!stack) {
        fail_or_failover(TunnelError::Unreachable, "no network reaches the server");
        return state_ != TunnelState::Failed;
      }
      if (stack != env_.transport) {
        link_.close();
        env_.transport = stack;
        link_.set_stack(*stack);
      }
    }
    routed_ = target;
    routed_set_ = true;
  }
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
  if (static_mode_) return begin_static_session(proxy);
  if (!ask_static_challenge()) return false;
  if (!env_.random->fill(ByteView(session_id_))) [[unlikely]] {
    fail(TunnelError::Internal, "no random numbers");
    return false;
  }
  have_server_session_ = false;
  if (!wrap_.init(wrap_mode_, wrap_mode_ == TlsWrap::None ? nullptr : &wrap_key, key_direction_, auth_digest_, wkc, true)) [[unlikely]] {
    fail(TunnelError::Configuration, "the tls-auth / tls-crypt key cannot be used");
    return false;
  }
  const uint64_t t = now();
  const uint64_t poll_ms = static_cast<uint64_t>(r.poll_timeout_s ? r.poll_timeout_s : poll_timeout_s_) * 1000;
  link_.set_connect_timeout(static_cast<uint32_t>(poll_ms));
  if (!link_.open(r.address, r.port, r.tcp, proxy, r.host.view(), t)) {
    fail_or_failover(link_.failure_error() == TunnelError::None ? TunnelError::Unreachable : link_.failure_error(), link_.failure());
    return state_ != TunnelState::Failed;
  }
  session_started_ms_ = t;
  handshake_deadline_ms_ = t + hand_window_ms_;
  first_answer_deadline_ms_ = t + poll_ms;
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
      text.append(proxy.kind == ProxyKind::Http ? " through an HTTP proxy" : proxy.kind == ProxyKind::Socks5 ? " through a SOCKS proxy" : ""))
    log("connecting to ", text.view());
  return true;
}

bool OpenVpnTunnel::begin_static_session(const ProxySpec& proxy) {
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
  link_.set_connect_timeout(static_cast<uint32_t>(r.poll_timeout_s ? r.poll_timeout_s : poll_timeout_s_) * 1000);
  if (!link_.open(r.address, r.port, r.tcp, proxy, r.host.view(), t)) {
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
      text.append(proxy.kind == ProxyKind::Http ? " through an HTTP proxy" : proxy.kind == ProxyKind::Socks5 ? " through a SOCKS proxy" : "") &&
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
  // before the tunnel was ever up, a server that cannot be reached gives way to the next one (round after round, connect-retry-max
  // times each), after the connect-retry pause: doubled for every round past the fifth, up to its maximum (OpenVPN's socket_restart_pause)
  if (ever_up_ || !(error == TunnelError::Unreachable || error == TunnelError::Timeout)) return fail(error, why);
  ++unsuccessful_attempts_;
  const uint32_t count = remotes_.count();
  if (retry_rounds_ && unsuccessful_attempts_ >= static_cast<uint64_t>(retry_rounds_) * count) {
    // ("All connections have been connect-retry-max (n) times unsuccessful, exiting")
    log("every server has been tried connect-retry-max times");
    return fail(error, why);
  }
  if (unsuccessful_attempts_ == UINT32_MAX) unsuccessful_attempts_ = UINT32_MAX - count;   // (for ever: the count cannot wrap)
  const Remote& next = remotes_[(remote_index_ + 1) % count];
  uint64_t seconds = next.has_retry ? next.retry_s : retry_s_;
  const uint64_t cap = next.has_retry ? next.retry_max_s : retry_max_s_;
  const int64_t backoff = static_cast<int64_t>(unsuccessful_attempts_ / count) - 4;
  if (backoff > 0) seconds = (seconds ? seconds : 1) << (backoff < 15 ? backoff : 15);
  if (seconds > cap) seconds = cap;
  reconnect_at_ms_ = now() + seconds * 1000;
  log("trying the next server: ", why);
  restart_ = true;
  restart_next_ = true;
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
  config.verify_certificates = !tofu_ && (have_ca_ || peer_fingerprints_.empty());   // (peer-fingerprint without a CA: the fingerprint alone)
  config.suites = ArrayView<const uint16_t>(suites_, suite_count_);
  config.suites_in_order = true;   // (the order OpenSSL gives the list)
  config.groups = ArrayView<const uint16_t>(groups_, group_count_);
  config.min_rsa_bits = min_rsa_bits_;
  config.allow_sha1_certificates = sha1_signatures_;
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
  if (!check_certificate_extras(ks, cert, der)) return false;
  if (!ks.identity_checked) log("server certificate: ", subject.view(), tofu_ ? " (trusted by the user)" : "");
  ks.identity_checked = true;
  return true;
}

bool OpenVpnTunnel::check_certificate_extras(KeyState& ks, const crypto::Certificate& cert, ConstByteView der) {
  // peer-fingerprint: the server's certificate's SHA-256 must be listed (with a CA as well as the chain; without one, instead of it)
  if (!peer_fingerprints_.empty()) {
    uint8_t fingerprint[32];
    crypto::hash(crypto::HashKind::Sha256, der, fingerprint);
    if (!fingerprint_listed(peer_fingerprints_.view(), fingerprint, 32)) {
      fail(TunnelError::ServerIdentity, "the server's certificate is not one of those peer-fingerprint names");
      return false;
    }
    if (!have_ca_) {   // (no chain was checked: its dates are, as OpenSSL does for the depth 0 certificate)
      const uint64_t wall = env_.wall_seconds();
      if (wall && (wall < cert.not_before || wall > cert.not_after)) {
        fail(TunnelError::ServerIdentity, "the server's certificate has expired or is not yet valid");
        return false;
      }
    }
  }
  // ns-cert-type server: Netscape's SSL server bit, or the serverAuth extended key usage
  if (ns_cert_type_server_ && !((cert.has_ns_cert_type && (cert.ns_cert_type & 0x40)) || (cert.has_ext_key_usage && cert.server_auth))) {
    fail(TunnelError::ServerIdentity, "the server's certificate is not for an SSL server (ns-cert-type server)");
    return false;
  }
  // remote-cert-ku: the key usage, as OpenSSL's bit order gives it (digitalSignature 0x80), must have all the bits of one of the values
  if (!remote_cert_ku_.empty()) {
    if (!cert.has_key_usage) {
      fail(TunnelError::ServerIdentity, "the server's certificate has no key usage (remote-cert-ku)");
      return false;
    }
    uint64_t ku = 0;
    for (uint32_t i = 0; i < 8; ++i) ku |= static_cast<uint64_t>((cert.key_usage >> i) & 1) << (7 - i);
    bool match = false;
    StringView rest = remote_cert_ku_.view(), item;
    while (rest.next_token(' ', &item)) {
      uint64_t want = 0;
      item = item.trimmed();
      if (item == "*") match = true;
      else if (parse_hex(item, &want) && want != 0 && (ku & want) == want) match = true;
    }
    if (!match) {
      fail(TunnelError::ServerIdentity, "the server's certificate does not have the key usage remote-cert-ku asks for");
      return false;
    }
  }
  if (!remote_cert_eku_.empty()) {
    ByteBuffer want(allocator_);
    bool match = false;
    if (encode_oid(eku_oid(remote_cert_eku_.view()), &want)) {
      uint64_t at = 0;
      DerItem oid;
      while (at < cert.ext_key_usage.size() && der_next(cert.ext_key_usage, &at, &oid))
        if (oid.tag == 0x06 && oid.content.equals(want.view())) match = true;
    }
    if (!match) {
      fail(TunnelError::ServerIdentity, "the server's certificate does not have the extended key usage remote-cert-eku asks for");
      return false;
    }
  }
  if (crl_dir_ && !check_crl_folder(ks, cert)) return false;
  // the certificate that issued the server's: verify-hash (its fingerprint) and crl-verify (its CRL lists the server's or not)
  if (verify_hashes_.view().trimmed().empty() && crls_.count() == 0) return true;
  crypto::Certificate issuer;
  ConstByteView issuer_der;
  const auto try_issuer = [&](ConstByteView candidate) {
    if (!issuer_der.empty()) return;
    crypto::Certificate c;
    if (crypto::parse_certificate(candidate, &c) != crypto::CertStatus::Ok || !c.subject.equals(cert.issuer)) return;
    if (crypto::verify_signature(cert, c) != crypto::CertStatus::Ok) return;
    issuer = c;
    issuer_der = candidate;
  };
  for (uint32_t i = 1; i < ks.tls->server_chain_length(); ++i) try_issuer(ks.tls->server_chain_certificate(i));
  for (uint32_t i = 0; i < ca_store_.count(); ++i) try_issuer(ca_store_.at(i));
  if (!verify_hashes_.view().trimmed().empty()) {
    uint8_t fingerprint[32];
    const uint32_t size = verify_hash_sha256_ ? 32 : 20;
    if (!issuer_der.empty()) crypto::hash(verify_hash_sha256_ ? crypto::HashKind::Sha256 : crypto::HashKind::Sha1, issuer_der, fingerprint);
    if (issuer_der.empty() || !fingerprint_listed(verify_hashes_.view(), fingerprint, size)) {
      fail(TunnelError::ServerIdentity, "the certificate that issued the server's is not one verify-hash names");
      return false;
    }
  }
  if (crls_.count() > 0) {
    if (issuer_der.empty()) {
      fail(TunnelError::ServerIdentity, "the server's certificate cannot be checked against the CRL: its issuer is not known (crl-verify)");
      return false;
    }
    ConstByteView views[16];
    uint32_t n = 0;
    for (const UniquePointer<ByteBuffer>& one : crls_)
      if (n < 16) views[n++] = one->view();
    const crypto::CertStatus status = crypto::check_revocation(cert, issuer, views, n, env_.wall_seconds());
    if (status == crypto::CertStatus::Revoked) {
      fail(TunnelError::ServerIdentity, "the server's certificate has been revoked (crl-verify)");
      return false;
    }
    if (status != crypto::CertStatus::Ok) {
      log("the CRL check failed: ", crypto::cert_status_name(status));
      fail(TunnelError::ServerIdentity, "the server's certificate could not be checked against a current CRL from its issuer (crl-verify)");
      return false;
    }
  }
  return true;
}

// crl-verify dir (OpenVPN's verify_check_crl_dir, which OpenVPN's verify callback runs for every certificate of the chain OpenSSL built:
// the server's, those above it, and the CA): a certificate whose serial number has a file in the folder is refused.
bool OpenVpnTunnel::check_crl_folder(KeyState& ks, const crypto::Certificate& leaf) {
  constexpr uint32_t kMaxDepth = 16;
  crypto::Certificate cert = leaf;
  String serial(allocator_);
  for (uint32_t depth = 0; depth < kMaxDepth; ++depth) {
    if (!serial_to_decimal(cert.serial, &serial)) [[unlikely]] {
      fail(TunnelError::ServerIdentity, "a certificate of the server's chain has a serial number that cannot be checked against the crl-verify folder");
      return false;
    }
    bool listed = false;
    uint64_t cursor = 0;
    StringView line;
    while (!listed && VpnSettings::next_line(crl_revoked_.view(), &cursor, &line)) listed = line.trimmed() == serial.view();
    if (listed) {
      log("crl-verify: the certificate with serial number ", serial.view(), " is revoked (its file is in the folder)");
      fail(TunnelError::ServerIdentity, depth == 0 ? "the server's certificate has been revoked (crl-verify dir)"
                                                   : "a certificate above the server's has been revoked (crl-verify dir)");
      return false;
    }
    if (cert.subject.equals(cert.issuer)) return true;   // (the root)
    // the one that issued it: in what the server sent, or among the CAs
    crypto::Certificate issuer;
    bool found = false;
    const auto try_issuer = [&](ConstByteView candidate) {
      crypto::Certificate c;
      if (found || crypto::parse_certificate(candidate, &c) != crypto::CertStatus::Ok || !c.subject.equals(cert.issuer)) return;
      if (crypto::verify_signature(cert, c) != crypto::CertStatus::Ok) return;
      issuer = c;
      found = true;
    };
    for (uint32_t i = 1; i < ks.tls->server_chain_length(); ++i) try_issuer(ks.tls->server_chain_certificate(i));
    for (uint32_t i = 0; i < ca_store_.count(); ++i) try_issuer(ca_store_.at(i));
    if (!found) return true;   // (the chain ends at a CA that is trusted otherwise: the TLS check already decided)
    cert = issuer;
  }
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
      if (!token && !use_crv1_ && !ensure_password()) return fail(error_, error_text_.view());
      const StringView user = use_crv1_ ? crv1_user_.view() : token && !auth_token_user_.empty() ? auth_token_user_.view() : user_.view();
      const StringView password = use_crv1_ ? crv1_password_.view() : token ? auth_token_.view() : !challenge_password_.empty() ? challenge_password_.view() : password_.view();
      const bool ok = build_key_method_2(ks.source, options_string_.view(), auth_user_pass_ || use_crv1_, user, password, peer_info_.view(), &km) && ks.app_out.append(km.view());
      km.writable_view().fill(0);
      if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
      ks.key_method_sent = true;
      if (auth_nocache_ && password_loaded_) {   // auth-nocache: forgotten once sent
        wipe(password_);
        password_loaded_ = false;
      }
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

// OpenVPN 2.6's get_frame_mtu() with --link-mtu: the link MTU less frame_calculate_protocol_header_size(key type, options, occ true), worked
// out when it starts: the key type is the options' (the cipher given, else BF-CBC when data-ciphers has it, else none; the auth digest),
// with no peer id yet. calculate_crypto_overhead(): the packet id unless CBC; for AEAD the tag, and (occ) the IV and the block (1); else
// (occ) the block, the IV and the HMAC.
uint32_t OpenVpnTunnel::link_mtu_header(const Remote& r) const {
  uint32_t size = 0;
  if (proxy_for(r).kind == ProxyKind::Socks5 && !r.tcp) size += 10;
  if (r.tcp) size += 2;
  if (!static_mode_) size += 1;
  bool none = true;
  Cipher cipher = fallback_cipher_;
  if (static_mode_) {
    none = !static_config_.encrypt;
  } else if (cipher_given_) {
    none = false;
  } else {
    for (uint32_t i = 0; i < data_cipher_count_; ++i) none &= data_ciphers_[i] != Cipher::BfCbc;
    cipher = Cipher::BfCbc;
  }
  const bool aead = !none && cipher_is_aead(cipher), cbc = !none && !aead;
  if (!cbc) size += static_mode_ ? (static_config_.packet_ids ? 8 : 0) : 4;
  if (aead) return size + crypto::kAeadTagSize + 12 + 1;   // (GCM and ChaCha20-Poly1305: a 12-byte IV, block size 1)
  const uint32_t block = cbc ? cipher_block_bytes(cipher) : 0;
  return size + block + block + digest_bytes(auth_digest_);
}

// Each server's tun MTU (its tun-mtu, else its link-mtu less the header, else the profile's), and the largest packet it is taken from
// it: OpenVPN's buffers hold max(tun MTU, 1600) and, when tun-mtu is in effect, tun-mtu-extra (dev tap: 32 by default) beyond it.
bool OpenVpnTunnel::work_out_mtus() {
  for (Remote& r : remotes_) {
    const uint32_t link_mtu = r.has_link_mtu ? r.link_mtu : profile_link_mtu_;
    const bool tun_defined = r.mtu || profile_mtu_;
    if (link_mtu && tun_defined) return error_ = TunnelError::Configuration, (void)error_text_.assign("only one of --tun-mtu or --link-mtu may be defined"), false;
    uint32_t tun_mtu = r.mtu ? r.mtu : profile_mtu_;
    if (link_mtu) {
      const uint32_t header = link_mtu_header(r);
      if (link_mtu < header + 100) return error_ = TunnelError::Configuration, (void)error_text_.assign("link-mtu leaves a tun MTU below 100 (TUN_MTU_MIN)"), false;
      tun_mtu = link_mtu - header;
    }
    r.tun_mtu = tun_mtu;
    const int32_t extra_given = r.mtu_extra >= 0 ? r.mtu_extra : profile_mtu_extra_;
    const uint32_t extra = link_mtu ? 0 : extra_given >= 0 ? static_cast<uint32_t>(extra_given) : tap_ ? 32 : 0;
    const uint32_t base = tun_mtu ? tun_mtu : kTunMtuDefault;
    r.max_inbound = (base > 1600 ? base : 1600) + extra;
  }
  return true;
}

// frame_calculate_protocol_header_size() with calculate_crypto_overhead() (occ false)
uint32_t OpenVpnTunnel::protocol_header_size() const {
  const Remote& r = remotes_[remote_index_];
  uint32_t size = 0;
  if (proxy_for(r).kind == ProxyKind::Socks5 && !r.tcp) size += 10;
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
    const uint32_t tun_mtu = remotes_[remote_index_].tun_mtu ? remotes_[remote_index_].tun_mtu : kTunMtuDefault;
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
  unsuccessful_attempts_ = 0;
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
  if (remotes_[remote_index_].tun_mtu) mtu = remotes_[remote_index_].tun_mtu;   // (this server's tun-mtu or link-mtu, then the profile's)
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
  if (payload.size() > remotes_[remote_index_].max_inbound) {
    ++stats_.packets_dropped;   // (larger than OpenVPN's buffers take: tun-mtu and tun-mtu-extra)
    return;
  }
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
  // (static key mode has no answer to wait for: the tunnel is up at once, and ping-restart notices a server that is not there)
  if (state_ == TunnelState::Connecting && !static_ && !dhcp_waiting_ && !have_server_session_ && t > first_answer_deadline_ms_)
    return fail_or_failover(TunnelError::Unreachable, "the server did not answer (server-poll-timeout)");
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
    // static key mode is up without hearing from the server: ping-restart is what tells a server that is not there, and OpenVPN then
    // goes on to the next one (SIGUSR1)
    if (static_ && remotes_.count() > 1 && !pushed_.ping_exit) return reconnect("the server stopped answering (ping-restart): trying the next server", true);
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
    exit_notifications_left_ = remotes_[remote_index_].exit_notify >= 0 ? static_cast<uint32_t>(remotes_[remote_index_].exit_notify) : explicit_exit_notify_;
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
        String name(allocator_);
        if (random_hostname_) {   // remote-random-hostname: 12 random hexadecimal digits and a dot in front
          uint8_t bytes[6];
          if (!env_.random->fill(ByteView(bytes))) [[unlikely]] return fail(TunnelError::Internal, "no random numbers");
          static constexpr char kHex[] = "0123456789abcdef";
          for (uint8_t b : bytes) (void)(name.push_back(kHex[b >> 4]) && name.push_back(kHex[b & 15]));
          (void)name.push_back('.');
        }
        if (!name.append(r.host.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
        remote_query_ = env_.transport->dns().query(name.view());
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
  link_.poll(now());
  if (link_.status() == Link::Status::Failed) {
    Remote& current = remotes_[remote_index_];
    bool& tried = current.own_proxy_sign_in ? current.proxy_credentials_tried : proxy_credentials_tried_;
    if (link_.proxy_wants_credentials() && !tried) {
      // the sign-in of this server's proxy (its own, or the profile's), asked for now that the proxy wants it
      tried = true;
      String& user = current.own_proxy_sign_in ? current.proxy_user : proxy_user_;
      String& password = current.own_proxy_sign_in ? current.proxy_password : proxy_password_;
      const StringView secret = current.own_proxy_sign_in ? current.proxy_secret.view() : StringView(secrets::kProxyPassword);
      if (user.empty() && !env_.secrets->ask("Proxy sign-in", "User name for the proxy:", false, &user))
        return fail(TunnelError::Cancelled, "no user name was given for the proxy");
      if (password.empty() && !env_.secrets->secret(secret, &password)) return fail(TunnelError::Cancelled, "no password was given for the proxy");
      if (current.own_proxy_sign_in) {
        current.proxy_password_loaded = true;
      } else {
        proxy_password_loaded_ = true;
        proxy_.user = proxy_user_.view();
        proxy_.password = proxy_password_.view();
      }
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
