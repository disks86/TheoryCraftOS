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

// The GlobalProtect tunnel (see GlobalProtect.hpp): HTTPS requests to the portal and the gateway, the session, ESP over UDP with the
// probe that proves it, the HTTPS tunnel when ESP does not work, the HIP check, new keys, reconnecting, and the logout.
#include "Crypto/X509.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Network/Udp/IUdpSocket.hpp"
#include "Network/Vpn/GlobalProtect/GlobalProtect.hpp"
#include "Network/Vpn/GlobalProtect/GpProtocol.hpp"
#include "Network/Vpn/Ipsec/Esp.hpp"
#include "Network/Vpn/OpenConnect/AnyConnectProtocol.hpp"

namespace network::vpn {

using namespace globalprotect;
using anyconnect::HttpHead;

namespace {

constexpr const char* kUserAgent = "PAN GlobalProtect";
constexpr const char* kDefaultAppVersion = "6.3.0-33";
constexpr const char* kDefaultComputer = "tcos";
constexpr uint64_t kMaxBody = 1024 * 1024;               // an answer larger than this is not one
constexpr uint64_t kMaxQueued = 512 * 1024;              // tunnel bytes waiting for TCP room before packets are dropped
constexpr uint64_t kRequestTimeoutMs = 60000;
constexpr uint64_t kProbeWaitMs = 5000;                  // ESP must answer a probe within this, or the HTTPS tunnel is used
constexpr uint64_t kProbeIntervalMs = 1000;              // probes while waiting
constexpr uint64_t kDpdMs = 10000;                       // keepalives and ESP probes while up (the Windows client's 10 seconds)
constexpr uint64_t kDeadMs = 3 * kDpdMs;                 // silence after which a transport is given up
constexpr uint64_t kReconnectWindowMs = 60000, kReconnectRetryMs = 2000;
constexpr uint64_t kLogoutTimeoutMs = 5000;
constexpr uint32_t kDefaultHipInterval = 3600;
constexpr uint32_t kMaxChallenges = 8;
constexpr uint32_t kMaxInnerPacket = 16384;
constexpr uint32_t kEspBuffer = kMaxInnerPacket + 256;

// A byte stream being read from the front.
class ByteQueue {
 public:
  explicit ByteQueue(allocators::IAllocator& a) : buffer_(a) {}
  ConstByteView view() const { return buffer_.view().subview(start_); }
  uint64_t size() const { return buffer_.size() - start_; }
  [[nodiscard]] bool append(ConstByteView bytes) {
    if (start_ > 0 && start_ >= buffer_.size() / 2) compact();
    return buffer_.append(bytes);
  }
  void consume(uint64_t n) {
    start_ += n < size() ? n : size();
    if (start_ == buffer_.size()) clear();
  }
  void clear() {
    ipsec::wipe_bytes(buffer_.writable_view());   // (requests carry the password)
    buffer_.clear();
    start_ = 0;
  }

 private:
  void compact() {
    const uint64_t n = size();
    ByteView all = buffer_.writable_view();
    for (uint64_t i = 0; i < n; ++i) all[i] = all[start_ + i];   // (overlapping move toward the front)
    buffer_.truncate(n);
    start_ = 0;
  }
  ByteBuffer buffer_;
  uint64_t start_ = 0;
};

// A line for the log, put together from pieces; long lines are cut.
class Line {
 public:
  Line& operator<<(StringView s) {
    for (char c : s)
      if (n_ < sizeof text_) text_[n_++] = static_cast<uint8_t>(c) < 0x20 ? ' ' : c;
    return *this;
  }
  Line& operator<<(const char* s) { return *this << StringView(s); }
  Line& operator<<(uint64_t v) {
    char digits[24];
    uint32_t k = 0;
    do {
      digits[k++] = static_cast<char>('0' + v % 10);
      v /= 10;
    } while (v);
    while (k) *this << StringView(&digits[--k], 1);
    return *this;
  }
  Line& operator<<(const IpAddress& a) {
    char text[48];
    uint32_t n = 0;
    if (a.v6) {
      n = format_ipv6(a.ipv6, ArrayView<char>(text, sizeof text));
    } else {
      IpPrefix p;
      p.address = a;
      p.length = 32;
      n = format_prefix(p, ArrayView<char>(text, sizeof text));
      if (n > 3) n -= 3;   // (without "/32")
    }
    return *this << StringView(text, n);
  }
  StringView view() const { return StringView(text_, n_); }

 private:
  char text_[600];
  uint64_t n_ = 0;
};

// An address as text (for the requests).
uint32_t address_text(const IpAddress& a, char (&text)[48]) {
  if (a.v6) return format_ipv6(a.ipv6, ArrayView<char>(text, sizeof text));
  IpPrefix p;
  p.address = a;
  p.length = 32;
  const uint32_t n = format_prefix(p, ArrayView<char>(text, sizeof text));
  return n > 3 ? n - 3 : 0;
}

// One HTTPS connection to a server.
struct Link {
  explicit Link(allocators::IAllocator& a) : in(a), out(a) {}
  SharedPointer<ITcpSocket> socket;
  TlsSocket* tls = nullptr;
  ByteQueue in, out;
  bool insecure = false;       // the certificate is checked by this tunnel (pin, fingerprint), not by TlsSocket
  bool ready = false;          // TLS is up and the server's identity accepted
  bool presented_certificate = false;
};

enum class Request : uint8_t {
  None, PortalPrelogin, PortalConfig, GatewayPrelogin, GatewayLogin, GatewayConfig, HipCheck, HipReport, Logout
};

// Who the server's certificate was accepted for by its fingerprint.
struct TrustedHost {
  char host[256] = {};
  uint8_t fingerprint[32] = {};
  bool set = false;
};

}  // namespace

class GlobalProtectTunnel final : public IVpnTunnel {
 public:
  explicit GlobalProtectTunnel(const TunnelEnvironment& env)
      : env_(env), alloc_(*env.allocator), portal_host_(alloc_), host_(alloc_), clientos_(alloc_), computer_(alloc_), app_version_(alloc_), ca_(alloc_),
        user_(alloc_), password_(alloc_), alt_name_(alloc_), alt_secret_(alloc_), input_str_(alloc_), region_(alloc_),
        portal_cookie_(alloc_), prelogon_cookie_(alloc_), reply_(alloc_), new_password_(alloc_), internal_gateway_(alloc_), certificate_pem_(alloc_), private_key_pem_(alloc_), key_password_(alloc_),
        identity_(alloc_), body_(alloc_), request_text_(alloc_), session_(alloc_), info_(alloc_), packet_(alloc_) {}

  // (destroyed through UniquePointer::make_as's destroyer for this class: IVpnTunnel's destructor is protected and not virtual)
  ~GlobalProtectTunnel() {
    close_everything();
    wipe_secrets();
    session_.wipe();
  }

  bool start() override;
  void poll() override;
  bool send_packet(ConstByteView ip_packet) override;
  void stop() override;
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return StringView(error_text_); }
  const TunnelAddresses& addresses() const override { return addresses_; }
  TunnelStatistics statistics() const override { return stats_; }
  uint32_t poll_interval_ms() const override { return 10; }
  StringView description() const override { return StringView(description_); }

 private:
  // Auth: the requests of signing in (one at a time on link_). Data: getconfig answered, the data path being made (ESP probes, the HTTPS
  // tunnel). Up: packets flow (requests for the HIP check and new keys go on link_ beside them). Reconnect: getconfig again after the
  // data path was lost.
  // Inside: no tunnel (TunnelState::Inside): this computer is inside the corporate network; with a session of an internal gateway, its HIP
  // check is made again every hip-report-interval, as for a tunnel.
  enum class Phase : uint8_t { Idle, Auth, Data, Up, Reconnect, Closing, Done, Inside };
  enum class Path : uint8_t { None, Probing, Esp, TunnelWaiting, Tunnel };

  // ---- basics
  bool fail(TunnelError error, StringView why);
  void log(StringView line) { env_.sink->log(line); }
  uint64_t now() const { return transport_->now_ms(); }
  const VpnSettings& settings() const { return env_.profile->settings; }
  void wipe_secrets();
  void close_everything();
  void close_link(UniquePointer<Link>& link);
  void close_esp();
  void update_description();

  // ---- HTTPS
  bool open_link(UniquePointer<Link>& link, bool insecure);
  bool pump(UniquePointer<Link>& link, bool fatal, TunnelError* error, const char** why);
  bool check_identity(Link& link);
  bool queue_post(Link& link, StringView path, StringView body);
  int take_response(Link& link);
  bool send_request(Request kind, StringView path, StringView body);
  void serve_control();
  void request_lost(Request kind);
  bool handle_response(Request kind);

  // ---- signing in
  bool send_prelogin(bool portal);
  bool handle_prelogin(bool portal);
  bool ensure_user(const Prelogin& prelogin);
  bool ensure_password();
  bool saml_sign_in(const Prelogin& prelogin, StringView cookie_name);
  bool ask_new_password(StringView reason);
  bool password_change(const Answer& answer, bool portal);
  bool password_changed();
  bool inside_network(const PortalConfig& config);
  bool append_login_body(String* body);
  bool send_login(bool portal);
  bool handle_portal_config();
  bool choose_gateway(PortalConfig& config);
  bool choose_from(List<UniquePointer<PortalGateway>>& gateways, bool internal);
  bool start_gateway(StringView entry);
  bool handle_gateway_login();
  bool http_error(StringView what, TunnelError fallback);

  // ---- the session
  bool send_getconfig();
  bool handle_getconfig();
  bool send_hip_check();
  bool handle_hip_check();
  bool handle_hip_report();
  bool begin_data();
  void apply_config();
  bool after_hip();
  bool enter_inside(bool with_session);
  bool append_client_addresses(String* body, bool* has4, IpAddress* v4, bool* has6, IpAddress* v6);

  // ---- the data paths
  bool start_esp();
  bool send_probe();
  void serve_esp();
  void esp_failed(const char* why);
  bool open_tunnel();
  void serve_tunnel();
  bool tunnel_send(uint16_t ethertype, ConstByteView payload);
  void deliver_inner(ConstByteView packet);
  void came_up();
  void path_lost(const char* why);
  void serve_reconnect();
  void run_timers();

  TunnelEnvironment env_;
  allocators::IAllocator& alloc_;
  INetworkStack* transport_ = nullptr;   // the physical stack to the current server
  IpAddress server_;                     // the current server (the portal, then the gateway)
  uint16_t port_ = 443;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  char error_text_[256] = {};
  char description_[128] = {};
  TunnelAddresses addresses_;
  TunnelStatistics stats_;
  Phase phase_ = Phase::Idle;
  Path path_ = Path::None;

  // configuration
  String portal_host_, host_, clientos_, computer_, app_version_;
  bool portal_mode_ = true, gateway_fallback_ = true, use_esp_ = true, hip_enabled_ = true, has_pins_ = false, have_trust_ = false;
  bool at_portal_ = true;
  char server_name_[256] = {};   // the name the current server's certificate must carry ("" : its address)
  TrustedHost trusted_[2];
  crypto::TrustStore ca_;
  const crypto::TrustStore* trust_ = nullptr;

  // credentials
  String user_, password_, alt_name_, alt_secret_, input_str_, region_, portal_cookie_, prelogon_cookie_, reply_;
  bool password_loaded_ = false, saml_ = false, portal_saml_ = false, challenged_ = false;
  uint32_t challenges_ = 0;
  // An expired password being changed: the new one (sent as new-passwd and confirm-new-passwd with the old one in passwd), kept until the
  // server takes it, then saved as the password.
  String new_password_;
  bool changing_password_ = false;
  uint32_t password_changes_ = 0;
  // The portal's gateway in use is one of its internal ones (internal host detection found this computer inside): internal=yes.
  bool internal_ = false;
  // The internal gateway's session gives no tunnel: no getconfig; the HIP check carries this end's physical addresses.
  bool no_tunnel_ = false;
  String internal_gateway_;
  String certificate_pem_, private_key_pem_, key_password_;
  tls::ClientIdentity identity_;

  // HTTP
  UniquePointer<Link> link_;
  Request request_ = Request::None;
  uint64_t request_sent_ms_ = 0;
  HttpHead head_;
  uint64_t response_length_ = 0;
  uint32_t status_ = 0;
  bool close_after_ = false;
  char reason_[96] = {};
  ByteBuffer body_;
  String request_text_;

  // the session
  Options session_, info_;
  GatewayConfig config_;
  uint32_t hip_interval_ = kDefaultHipInterval;
  uint64_t hip_due_ms_ = 0, renew_due_ms_ = 0;
  bool renewing_ = false, ever_up_ = false;
  char hip_md5_[33] = {};

  // ESP
  SharedPointer<IUdpSocket> udp_;
  ipsec::EspSa esp_out_, esp_in_;
  IpAddress probe_target_, probe_source_;
  uint16_t probe_sequence_ = 0;
  uint64_t probe_started_ms_ = 0, probe_sent_ms_ = 0, esp_last_rx_ms_ = 0;
  bool esp_spent_ = false;   // the HTTPS tunnel was opened with these keys: the gateway no longer takes them
  uint8_t esp_buffer_[kEspBuffer] = {};

  // the HTTPS tunnel
  UniquePointer<Link> tunnel_;
  ByteBuffer packet_;
  uint64_t tunnel_sent_ms_ = 0, last_rx_ms_ = 0, last_tx_ms_ = 0;

  // reconnecting and closing
  uint64_t reconnect_deadline_ms_ = 0, reconnect_retry_ms_ = 0, logout_deadline_ms_ = 0;
};

// ---------------------------------------------------------------- basics

bool GlobalProtectTunnel::fail(TunnelError error, StringView why) {
  if (tunnel_finished(state_)) return false;
  error_ = error;
  (void)why.first(why.size() < sizeof error_text_ - 1 ? why.size() : sizeof error_text_ - 1).copy_to(ArrayView<char>(error_text_, sizeof error_text_));
  Line line;
  line << "failed (" << tunnel_error_name(error) << "): " << why;
  log(line.view());
  close_everything();
  wipe_secrets();
  session_.wipe();
  state_ = TunnelState::Failed;
  phase_ = Phase::Done;
  return false;
}

void GlobalProtectTunnel::wipe_secrets() {
  password_.wipe();
  alt_secret_.wipe();
  portal_cookie_.wipe();
  prelogon_cookie_.wipe();
  input_str_.wipe();
  reply_.wipe();
  new_password_.wipe();
  changing_password_ = false;
  key_password_.wipe();
  private_key_pem_.wipe();
  request_text_.wipe();
  config_.esp.wipe();
  password_loaded_ = false;
}

void GlobalProtectTunnel::close_link(UniquePointer<Link>& link) {
  if (!link) return;
  if (link->socket) link->socket->abort();
  link->in.clear();
  link->out.clear();
  link = UniquePointer<Link>();
}

void GlobalProtectTunnel::close_esp() {
  if (udp_) udp_->close();
  udp_ = SharedPointer<IUdpSocket>();
  esp_out_.wipe();
  esp_in_.wipe();
  if (path_ == Path::Probing || path_ == Path::Esp) path_ = Path::None;
}

void GlobalProtectTunnel::close_everything() {
  close_esp();
  close_link(tunnel_);
  close_link(link_);
  request_ = Request::None;
  path_ = Path::None;
}

void GlobalProtectTunnel::update_description() {
  Line line;
  const Link* link = tunnel_ && tunnel_->tls ? tunnel_.get() : link_ && link_->tls ? link_.get() : nullptr;
  if (link) line << (link->tls->protocol_version() == 0x0304 ? "TLS 1.3 " : "TLS 1.2 ") << link->tls->cipher_suite_name();
  if (path_ == Path::Esp) {
    line << "; ESP " << ipsec::encryption_name(config_.esp.encryption, config_.esp.key_bits);
    if (!ipsec::is_aead(config_.esp.encryption)) line << " " << ipsec::integrity_name(config_.esp.integrity);
  } else if (path_ == Path::Tunnel) {
    line << "; HTTPS tunnel";
  }
  const StringView v = line.view();
  const uint64_t n = v.size() < sizeof description_ - 1 ? v.size() : sizeof description_ - 1;
  (void)v.first(n).copy_to(ArrayView<char>(description_, sizeof description_));
  description_[n] = 0;   // (a shorter description after a longer one)
}

// ---------------------------------------------------------------- start

bool GlobalProtectTunnel::start() {
  if (state_ != TunnelState::Idle) return false;
  state_ = TunnelState::Connecting;
  if (!env_.transport || !env_.profile || !env_.sink || !env_.secrets || !env_.random) [[unlikely]]
    return fail(TunnelError::Internal, "the tunnel was not given what it needs");
  transport_ = env_.transport;
  server_ = env_.server_address;
  port_ = env_.port ? env_.port : 443;
  const VpnProfile& profile = *env_.profile;
  const VpnSettings& s = settings();
  const char* why = nullptr;
  if (!valid_profile(profile, &why)) [[unlikely]] return fail(TunnelError::Configuration, why ? why : "the profile is not valid");
  const StringView host = profile.host();
  if (host.empty() || !portal_host_.assign(host) || !host_.assign(host)) [[unlikely]] return fail(TunnelError::Configuration, "no server");
  if (profile.server.view().trimmed().contains('/') && !profile.server.view().trimmed().starts_with('[')) [[unlikely]]
    return fail(TunnelError::Configuration, "the server is a host name or an address, without a path");

  const StringView mode = s.get(globalprotect_keys::kConnectTo).trimmed();
  if (mode.empty()) {
    portal_mode_ = true;
    gateway_fallback_ = true;
  } else if (mode.equals_ignore_case("portal")) {
    portal_mode_ = true;
    gateway_fallback_ = false;
  } else if (mode.equals_ignore_case("gateway")) {
    portal_mode_ = false;
    gateway_fallback_ = false;
  } else {
    return fail(TunnelError::Configuration, "connect_to must be portal or gateway");
  }
  const StringView os = s.get(globalprotect_keys::kOs).trimmed();
  StringView clientos;
  if (os.empty() || os.equals_ignore_case("linux")) clientos = "Linux";
  else if (os.equals_ignore_case("windows") || os.equals_ignore_case("win")) clientos = "Windows";
  else if (os.equals_ignore_case("mac") || os.equals_ignore_case("macos")) clientos = "Mac";
  else return fail(TunnelError::Configuration, "os must be Linux, Windows or Mac");
  const StringView computer = s.get(globalprotect_keys::kComputer).trimmed();
  const StringView version = s.get(globalprotect_keys::kAppVersion).trimmed();
  bool ok = clientos_.assign(clientos) && computer_.assign(computer.empty() ? StringView(kDefaultComputer) : computer) &&
            app_version_.assign(version.empty() ? StringView(kDefaultAppVersion) : version);
  for (char c : computer_.view())
    if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) ok = false;
  if (!ok) [[unlikely]] return fail(TunnelError::Configuration, "the computer name is not valid or memory ran out");
  use_esp_ = s.get_bool(globalprotect_keys::kUseEsp, true);
  hip_enabled_ = s.get_bool(globalprotect_keys::kHipReport, true);
  const StringView user = s.get(keys::kUser).trimmed();
  if (!user_.assign(user)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");

  // The portal's certificate name: remote_id, else the server's name (an address is checked against the certificate's addresses)
  StringView name = s.get(keys::kRemoteId).trimmed();
  if (name.empty()) name = env_.server_name.empty() ? host : env_.server_name;
  Ipv4Address v4;
  Ipv6Address v6;
  if (!parse_ipv4(name, &v4) && !parse_ipv6(name, &v6) && !name.copy_to(ArrayView<char>(server_name_, sizeof server_name_))) [[unlikely]]
    return fail(TunnelError::Configuration, "the server name is too long");

  // Server identity: pins, the profile's CA, the system's roots
  const StringView pins = s.get(globalprotect_keys::kServerCert);
  if (!pins.trimmed().empty()) {
    bool valid = true;
    (void)anyconnect::server_cert_matches(pins, ConstByteView(), &valid);
    if (!valid) [[unlikely]] return fail(TunnelError::Configuration, "servercert is not a pin (pin-sha256:..., sha256:..., sha1:... or hex)");
    has_pins_ = true;
  }
  const StringView ca = s.get(keys::kCaCertificate);
  if (!ca.trimmed().empty()) {
    if (ca_.add_pem(ca.data(), ca.size()) == 0) [[unlikely]] return fail(TunnelError::Configuration, "the ca setting holds no certificate");
    trust_ = &ca_;
  } else if (env_.trust && env_.trust->count() > 0) {
    trust_ = env_.trust;
  }
  have_trust_ = trust_ != nullptr;

  // A client certificate
  const StringView certificate = s.get(keys::kClientCertificate);
  if (!certificate.trimmed().empty()) {
    if (!certificate_pem_.assign(certificate)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (!env_.secrets->secret(secrets::kPrivateKey, &private_key_pem_)) [[unlikely]]
      return fail(TunnelError::Cancelled, "no private key for the client certificate");
    if (tls::ClientIdentity::key_is_encrypted(private_key_pem_.view()) && !env_.secrets->secret(secrets::kKeyPassword, &key_password_)) [[unlikely]]
      return fail(TunnelError::Cancelled, "no password for the encrypted private key");
    const tls::KeyLoadStatus loaded = identity_.load(certificate_pem_.view(), private_key_pem_.view(), key_password_.view());
    private_key_pem_.wipe();
    key_password_.wipe();
    switch (loaded) {
      case tls::KeyLoadStatus::Ok: break;
      case tls::KeyLoadStatus::NeedPassword:
      case tls::KeyLoadStatus::WrongPassword: return fail(TunnelError::Authentication, "the password of the client certificate's key is not right");
      case tls::KeyLoadStatus::Unsupported: return fail(TunnelError::Unsupported, "the client certificate's key is of a kind that cannot be used");
      case tls::KeyLoadStatus::OutOfMemory: return fail(TunnelError::Internal, "out of memory");
      case tls::KeyLoadStatus::Malformed:
        return fail(TunnelError::Configuration, "the client certificate or its key cannot be read, or they do not belong together");
    }
  }

  Line line;
  line << "connecting to the GlobalProtect " << (portal_mode_ ? "portal " : "gateway ") << host_.view() << " (" << server_ << ")";
  log(line.view());
  phase_ = Phase::Auth;
  at_portal_ = portal_mode_;
  return send_prelogin(portal_mode_);
}

// ---------------------------------------------------------------- HTTPS links

bool GlobalProtectTunnel::open_link(UniquePointer<Link>& link, bool insecure) {
  close_link(link);
  link = UniquePointer<Link>::make(alloc_, alloc_);
  if (!link) [[unlikely]] return false;
  TlsConfig config;
  config.server_name = server_name_[0] ? server_name_ : nullptr;
  config.random = env_.random;
  config.clock = env_.wall_clock;
  config.clock_context = env_.wall_clock_context;
  bool fingerprint = false;
  for (const TrustedHost& t : trusted_) fingerprint |= t.set && StringView(t.host).equals_ignore_case(host_.view());
  link->insecure = insecure || has_pins_ || fingerprint || !have_trust_;
  if (link->insecure) {
    config.verify_certificates = false;
    config.skip_hostname_check = true;
  } else {
    config.trust = trust_;
  }
  if (identity_.loaded()) {
    config.client_identity = &identity_;
    link->presented_certificate = true;
  }
  SharedPointer<ITcpSocket> made = SharedPointer<ITcpSocket>::make_as<TlsSocket>(alloc_, *transport_, alloc_, config);
  if (!made) [[unlikely]] return false;
  link->tls = static_cast<TlsSocket*>(made.get());   // (made_as<TlsSocket> just above: it is one)
  link->socket = util::move(made);
  return link->socket->connect_ip(server_, port_);
}

bool GlobalProtectTunnel::check_identity(Link& link) {
  const ConstByteView der = link.tls->server_certificate();
  if (der.empty()) [[unlikely]] return fail(TunnelError::ServerIdentity, "the server showed no certificate");
  if (has_pins_) {
    bool valid = true;
    if (!anyconnect::server_cert_matches(settings().get(globalprotect_keys::kServerCert), der, &valid)) [[unlikely]]
      return fail(TunnelError::ServerIdentity, "the server's certificate does not match the servercert pin");
    return true;
  }
  if (!link.insecure) return true;   // (TlsSocket verified the chain and the name)
  uint8_t fingerprint[32];
  crypto::hash(crypto::HashKind::Sha256, der, fingerprint);
  for (const TrustedHost& t : trusted_) {
    if (!t.set || !StringView(t.host).equals_ignore_case(host_.view())) continue;
    if (!crypto::equal_constant_time(fingerprint, t.fingerprint, 32)) [[unlikely]]
      return fail(TunnelError::ServerIdentity, "the server's certificate changed since it was accepted");
    return true;
  }
  Line key, description;
  key << "globalprotect:" << host_.view() << ":" << static_cast<uint64_t>(port_);
  crypto::Certificate parsed;
  const bool parsed_ok = crypto::parse_certificate(der, &parsed) == crypto::CertStatus::Ok;
  description << "the certificate of " << host_.view() << (have_trust_ ? ", which no trusted authority vouches for" : ", with no authority configured to check it")
              << (parsed_ok && parsed.self_issued() ? " (self-signed)" : "");
  if (!env_.secrets->confirm_identity(key.view(), fingerprint, description.view())) [[unlikely]]
    return fail(TunnelError::ServerIdentity, "the server's certificate was not trusted");
  TrustedHost& slot = trusted_[0].set && !StringView(trusted_[0].host).equals_ignore_case(host_.view()) ? trusted_[1] : trusted_[0];
  slot = TrustedHost();
  (void)host_.view().first(host_.size() < sizeof slot.host - 1 ? host_.size() : sizeof slot.host - 1).copy_to(ArrayView<char>(slot.host, sizeof slot.host));
  for (int i = 0; i < 32; ++i) slot.fingerprint[i] = fingerprint[i];
  slot.set = true;
  log("the server's certificate was accepted by its fingerprint");
  return true;
}

bool GlobalProtectTunnel::pump(UniquePointer<Link>& holder, bool fatal, TunnelError* error, const char** why) {
  Link& link = *holder;
  ITcpSocket& socket = *link.socket;
  for (uint32_t n; link.out.size() && (n = socket.send(link.out.view())) > 0;) link.out.consume(n);
  uint8_t buffer[16384];
  for (uint32_t n; (n = socket.receive(ByteView(buffer))) > 0;) {
    if (!link.in.append(ConstByteView(buffer, n))) [[unlikely]] {
      *error = TunnelError::Internal;
      *why = "out of memory";
      return fatal ? fail(*error, *why) : false;
    }
  }
  if (!link.ready && link.tls->handshake_complete()) {
    if (!check_identity(link)) return false;
    link.ready = true;
    for (uint32_t n; link.out.size() && (n = socket.send(link.out.view())) > 0;) link.out.consume(n);
  }
  if (!socket.failed()) return true;
  if (!link.ready) {
    const TlsError e = link.tls->error();
    if (e == TlsError::Certificate && !link.insecure) {
      Line line;
      line << "the server's certificate did not verify (" << crypto::cert_status_name(link.tls->certificate_status())
           << "); asking whether to trust it";
      log(line.view());
      // (a new connection that does not verify, with what it was to send; check_identity() then asks the user)
      ByteBuffer pending(alloc_);
      if (!pending.append(link.out.view())) [[unlikely]] {
        *error = TunnelError::Internal;
        *why = "out of memory";
        return fatal ? fail(*error, *why) : false;
      }
      if (!open_link(holder, true) || !holder->out.append(pending.view())) {
        ipsec::wipe_bytes(pending.writable_view());
        *error = TunnelError::Unreachable;
        *why = "could not open a connection to the server";
        return fatal ? fail(*error, *why) : false;
      }
      ipsec::wipe_bytes(pending.writable_view());
      return true;
    }
    if (!link.tls->reached_server()) {
      *error = TunnelError::Unreachable;
      *why = "the server did not answer";
    } else if (e == TlsError::Timeout) {
      *error = TunnelError::Timeout;
      *why = "the TLS handshake timed out";
    } else if (e == TlsError::Unsupported) {
      *error = TunnelError::Unsupported;
      *why = "no TLS version or cipher suite in common with the server";
    } else if (e == TlsError::Certificate) {
      *error = TunnelError::ServerIdentity;
      *why = "the server's certificate is not valid";
    } else if (e == TlsError::Alert && link.presented_certificate) {
      *error = TunnelError::Authentication;
      *why = "the server refused the TLS handshake (the client certificate?)";
    } else {
      *error = TunnelError::Protocol;
      *why = "the TLS handshake failed";
    }
  } else {
    *error = TunnelError::Unreachable;
    *why = "the connection to the server was lost";
  }
  return fatal ? fail(*error, *why) : false;
}

bool GlobalProtectTunnel::queue_post(Link& link, StringView path, StringView body) {
  String& r = request_text_;
  r.wipe();
  bool ok = r.append("POST ") && r.append(path) && r.append(" HTTP/1.1\r\nHost: ");
  Ipv6Address v6;
  if (parse_ipv6(host_.view(), &v6)) ok = ok && r.append("[") && r.append(host_.view()) && r.append("]");
  else ok = ok && r.append(host_.view());
  if (port_ != 443) ok = ok && r.append(":") && r.append_uint(port_);
  ok = ok && r.append("\r\nUser-Agent: ") && r.append(kUserAgent) &&
       r.append("\r\nAccept: */*\r\nAccept-Encoding: identity\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: ") &&
       r.append_uint(body.size()) && r.append("\r\n\r\n") && r.append(body);
  ok = ok && link.out.append(r.view().bytes());
  r.wipe();   // (it held the password)
  return ok;
}

int GlobalProtectTunnel::take_response(Link& link) {
  const StringView text(link.in.view());
  const uint64_t head_end = anyconnect::find_head_end(text);
  if (head_end == 0) return link.in.size() > 64 * 1024 ? -1 : 0;
  if (!anyconnect::parse_http_head(text.first(head_end), &head_)) [[unlikely]] return -1;
  if (head_.status == 100) {   // (an interim answer: the real one follows)
    link.in.consume(head_end);
    return take_response(link);
  }
  response_length_ = head_end;
  body_.clear();
  const ConstByteView rest = link.in.view().subview(head_end);
  if (head_.chunked) {
    uint64_t consumed = 0;
    const int r = anyconnect::decode_chunked(rest, &body_, kMaxBody, &consumed);
    if (r <= 0) return r;
    response_length_ += consumed;
  } else if (head_.has_length) {
    if (head_.content_length > kMaxBody) [[unlikely]] return -1;
    if (rest.size() < head_.content_length) return 0;
    if (!body_.append(rest.first(head_.content_length))) [[unlikely]] return -1;
    response_length_ += head_.content_length;
  } else if (head_.status == 204 || head_.status == 304) {
  } else {
    if (!link.socket->peer_closed()) return rest.size() > kMaxBody ? -1 : 0;
    if (!body_.append(rest)) [[unlikely]] return -1;
    response_length_ += rest.size();
    head_.close = true;
  }
  status_ = head_.status;
  close_after_ = head_.close;
  const StringView reason = head_.reason;
  for (char& c : reason_) c = 0;
  (void)reason.first(reason.size() < sizeof reason_ - 1 ? reason.size() : sizeof reason_ - 1).copy_to(ArrayView<char>(reason_, sizeof reason_));
  link.in.consume(response_length_);
  return 1;
}

bool GlobalProtectTunnel::send_request(Request kind, StringView path, StringView body) {
  if (!link_ || !link_->socket || link_->socket->failed() || link_->socket->peer_closed()) {
    if (!open_link(link_, false)) return tunnel_finished(state_) ? false : fail(TunnelError::Unreachable, "could not open a connection to the server");
  }
  if (!queue_post(*link_, path, body)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  request_ = kind;
  request_sent_ms_ = now();
  return true;
}

// The control link: the answer to the request on it.
void GlobalProtectTunnel::serve_control() {
  if (!link_ || request_ == Request::None) {
    // (an idle connection the server closed is dropped; a new one is made for the next request)
    if (link_ && link_->socket && (link_->socket->failed() || link_->socket->peer_closed())) close_link(link_);
    return;
  }
  TunnelError e = TunnelError::None;
  const char* why = "";
  const Request kind = request_;
  // Signing in, a failure is the end; once up (HIP, new keys), only that request is lost.
  const bool fatal = phase_ == Phase::Auth || phase_ == Phase::Data;
  if (!pump(link_, fatal, &e, &why)) {
    if (tunnel_finished(state_)) return;
    Line line;
    line << "a request to the gateway failed (" << why << ")";
    log(line.view());
    request_lost(kind);
    return;
  }
  if (!link_) return;
  const int r = take_response(*link_);
  if (r < 0) [[unlikely]] {
    if (fatal) {
      (void)fail(TunnelError::Protocol, "the server's answer is not HTTP");
      return;
    }
    log("the gateway's answer is not HTTP");
    request_lost(kind);
    return;
  }
  if (r == 0) {
    const bool closed = link_->socket->peer_closed() && link_->in.size() == 0;
    if (closed || now() - request_sent_ms_ > kRequestTimeoutMs) {
      if (fatal) {
        (void)fail(closed ? TunnelError::Protocol : TunnelError::Timeout,
                   closed ? "the server closed the connection without answering" : "the server did not answer");
        return;
      }
      request_lost(kind);
    }
    return;
  }
  request_ = Request::None;
  if (close_after_) close_link(link_);
  (void)handle_response(kind);
}

// A request made while up that got no answer: tried again later (the keys and the HIP check in a minute; a reconnect by its own timer).
void GlobalProtectTunnel::request_lost(Request kind) {
  close_link(link_);
  request_ = Request::None;
  renewing_ = false;
  if (phase_ == Phase::Inside && (kind == Request::HipCheck || kind == Request::HipReport)) hip_due_ms_ = now() + 60000;
  if (phase_ != Phase::Up) return;
  if (kind == Request::GatewayConfig) renew_due_ms_ = now() + 60000;
  if (kind == Request::HipCheck || kind == Request::HipReport) hip_due_ms_ = now() + 60000;
}

bool GlobalProtectTunnel::handle_response(Request kind) {
  switch (kind) {
    case Request::PortalPrelogin: return handle_prelogin(true);
    case Request::GatewayPrelogin: return handle_prelogin(false);
    case Request::PortalConfig: return handle_portal_config();
    case Request::GatewayLogin: return handle_gateway_login();
    case Request::GatewayConfig: return handle_getconfig();
    case Request::HipCheck: return handle_hip_check();
    case Request::HipReport: return handle_hip_report();
    case Request::Logout: {
      Answer answer(alloc_);
      const bool ok = status_ == 200 && classify_answer(StringView(body_.view()), &answer) && answer.kind != AnswerKind::Error;
      Line line;
      line << (ok ? "logged out" : "the logout was not accepted") << " (" << static_cast<uint64_t>(status_) << " " << StringView(reason_) << ")";
      log(line.view());
      close_everything();
      wipe_secrets();
      session_.wipe();
      state_ = TunnelState::Closed;
      phase_ = Phase::Done;
      return true;
    }
    case Request::None: return true;
  }
  return true;
}

// An HTTP status that is not 200: 512 (and 401/403) is how gateways refuse credentials.
bool GlobalProtectTunnel::http_error(StringView what, TunnelError fallback) {
  Line line;
  if (status_ == 512 || status_ == 401 || status_ == 403) {
    line << "the server refused the " << what << " (" << static_cast<uint64_t>(status_) << " " << StringView(reason_) << "): the user name or password is not right";
    return fail(TunnelError::Authentication, line.view());
  }
  line << "the server answered the " << what << " with " << static_cast<uint64_t>(status_) << " " << StringView(reason_);
  return fail(fallback, line.view());
}

// ---------------------------------------------------------------- signing in

bool GlobalProtectTunnel::send_prelogin(bool portal) {
  String path(alloc_), body(alloc_);
  const bool ok = path.append(portal ? "/global-protect/prelogin.esp" : "/ssl-vpn/prelogin.esp") && path.append("?tmp=tmp&clientVer=4100&clientos=") &&
                  append_encoded(&path, clientos_.view()) && append_form(&body, "ipv6-support", "yes") &&
                  append_form(&body, "os-version", kGlobalProtectSystemVersion);
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return send_request(portal ? Request::PortalPrelogin : Request::GatewayPrelogin, path.view(), body.view());
}

bool GlobalProtectTunnel::ensure_user(const Prelogin& prelogin) {
  if (!user_.empty()) return true;
  if (!prelogin.cc_username.empty()) return user_.assign(prelogin.cc_username.view()) || fail(TunnelError::Internal, "out of memory");
  const StringView label = prelogin.username_label.empty() ? StringView("Username:") : prelogin.username_label.view();
  const StringView title = prelogin.auth_message.empty() ? StringView("Sign in") : prelogin.auth_message.view();
  String answer(alloc_);
  if (!env_.secrets->ask(title, label, false, &answer) || answer.view().trimmed().empty()) [[unlikely]]
    return fail(TunnelError::Cancelled, "no user name was given");
  return user_.assign(answer.view().trimmed()) || fail(TunnelError::Internal, "out of memory");
}

bool GlobalProtectTunnel::ensure_password() {
  if (password_loaded_) return true;
  if (!env_.secrets->secret(secrets::kPassword, &password_)) {
    // A client certificate may be all the server wants: an empty password then
    if (!identity_.loaded()) [[unlikely]] return fail(TunnelError::Cancelled, "no password was given");
    password_.clear();
  }
  password_loaded_ = true;
  return true;
}

bool GlobalProtectTunnel::saml_sign_in(const Prelogin& prelogin, StringView cookie_name) {
  String url(alloc_);
  if (!saml_url(prelogin.saml_method.view(), prelogin.saml_request.view(), &url)) [[unlikely]]
    return fail(TunnelError::Protocol, "the server's SAML sign-in request is not a web address or page this client can show");
  Line note;
  note << "the server signs in by SAML (" << prelogin.saml_method.view() << ")";
  log(note.view());
  String answer(alloc_);
  // A browser window of the desktop's first: the identity provider posts back to this server, whose page carries the result in an HTML
  // comment (<saml-auth-status>, <saml-username>, <prelogin-cookie> or <portal-userauthcookie>)
  String final_url(alloc_);
  Ipv6Address v6;
  const bool bracket = parse_ipv6(host_.view(), &v6);
  bool ok = final_url.append("https://") && (!bracket || final_url.append("[")) && final_url.append(host_.view()) && (!bracket || final_url.append("]"));
  if (port_ != 443) ok = ok && final_url.append(":") && final_url.append_uint(port_);
  ok = ok && final_url.append("/");
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  bool from_browser = false;
  String headers(alloc_);
  // (the result is in the final page, in an HTML comment, or in that response's headers: the window watches for either)
  switch (env_.secrets->web_sign_in_response("Single sign-on", url.view(), final_url.view(), "<saml-auth-status>", "saml-auth-status", &answer, &headers)) {
    case WebSignInResult::Done: from_browser = true; break;
    case WebSignInResult::Cancelled: return fail(TunnelError::Cancelled, "the single sign-on was cancelled");
    case WebSignInResult::Refused: return fail(TunnelError::Authentication, "the single sign-on was refused");
    case WebSignInResult::NoBrowser: break;
  }
  if (from_browser) {
    // saml-auth-status 1 is success; anything else (-1) a refusal, with saml-message saying why
    SamlResult result(alloc_);
    const bool read = read_saml_result(answer.view(), headers.view(), cookie_name, &result);
    answer.wipe();
    headers.wipe();
    if (!read) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (!result.succeeded()) [[unlikely]] {
      Line line;
      line << "the single sign-on did not succeed";
      if (!result.message.empty()) line << ": " << result.message.view();
      result.wipe();
      return fail(TunnelError::Authentication, line.view());
    }
    if (result.cookie.empty()) [[unlikely]] {
      result.wipe();
      return fail(TunnelError::Authentication, "the single sign-on's final page holds no prelogin-cookie or portal-userauthcookie");
    }
    log("the single sign-on finished in the browser");
    if (!alt_name_.assign(result.cookie_name.view()) || !alt_secret_.assign(result.cookie.view()) ||
        (!result.user.empty() && !user_.assign(result.user.view()))) [[unlikely]] {
      result.wipe();
      return fail(TunnelError::Internal, "out of memory");
    }
    result.wipe();
    saml_ = true;
    return ensure_user(prelogin);
  }
  {   // no browser here: the user signs in elsewhere and pastes the result
    log("there is no browser here for the single sign-on; asking for its result");
    String prompt(alloc_);
    ok = prompt.append("This server signs in through a web page. Open this address in a web browser and sign in:\n\n") &&
         prompt.append(url.view()) &&
         prompt.append("\n\nAt the end the server shows a ") && prompt.append(cookie_name) &&
         prompt.append(" (in the page's source, or in the globalprotectcallback: address it opens). Paste it here.");
    if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (!env_.secrets->ask("Single sign-on", prompt.view(), false, &answer)) [[unlikely]] return fail(TunnelError::Cancelled, "the single sign-on was cancelled");
  }
  // The callback address: globalprotectcallback:<base64 of the page's XML>
  StringView pasted = answer.view().trimmed();
  String decoded(alloc_);
  if (pasted.starts_with("globalprotectcallback:")) {
    const StringView b64 = pasted.substr(22);
    ByteBuffer buffer(alloc_);
    if (b64.size() < 64 * 1024 && buffer.put_zeros(b64.size())) {
      const int64_t n = crypto::base64_decode(b64.data(), b64.size(), buffer.writable_view().data(), buffer.size());
      if (n > 0 && decoded.assign(StringView(buffer.view().first(static_cast<uint64_t>(n))))) pasted = decoded.view();
      ipsec::wipe_bytes(buffer.writable_view());
    }
  }
  String saml_user(alloc_);
  if (!parse_saml_paste(pasted, cookie_name, &alt_name_, &alt_secret_, &saml_user)) [[unlikely]] {
    answer.wipe();
    decoded.wipe();
    return fail(TunnelError::Authentication, "what was pasted holds no prelogin-cookie or portal-userauthcookie");
  }
  answer.wipe();
  decoded.wipe();
  if (!saml_user.empty() && !user_.assign(saml_user.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  saml_ = true;
  return ensure_user(prelogin);
}

bool GlobalProtectTunnel::handle_prelogin(bool portal) {
  const StringView document(body_.view());
  Prelogin prelogin(alloc_);
  const bool parsed = status_ == 200 && parse_prelogin(document, &prelogin);
  if (portal && gateway_fallback_) {
    const bool no_portal = !parsed || (!prelogin.success() && error_means_no_such_server(prelogin.message.view()));
    if (no_portal) {
      log("the server is no GlobalProtect portal; signing in to it as a gateway");
      at_portal_ = false;
      return send_prelogin(false);
    }
  }
  if (status_ != 200) [[unlikely]] return http_error(portal ? "portal's prelogin" : "gateway's prelogin", TunnelError::Protocol);
  if (!parsed) [[unlikely]] {
    return fail(TunnelError::Protocol, portal ? "the server is not a GlobalProtect portal (its prelogin answer is not one)"
                                              : "the server is not a GlobalProtect gateway (its prelogin answer is not one)");
  }
  if (!prelogin.success()) [[unlikely]] {
    Line line;
    line << "the " << (portal ? "portal" : "gateway") << " refused the sign-in: "
         << (prelogin.message.empty() ? StringView("no reason given") : prelogin.message.view());
    return fail(error_means_no_such_server(prelogin.message.view()) ? TunnelError::Configuration : TunnelError::Authentication, line.view());
  }
  if (!prelogin.region.empty() && !region_.assign(prelogin.region.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  if (!prelogin.auth_message.empty()) {
    Line line;
    line << (portal ? "portal: " : "gateway: ") << prelogin.auth_message.view();
    log(line.view());
  }
  alt_name_.clear();
  alt_secret_.wipe();
  saml_ = false;
  if (!prelogin.saml_method.empty()) {
    // The portal's cookie signs in to its gateways without SAML again
    if (!portal && !portal_cookie_.empty()) {
      log("the gateway signs in by SAML; using the portal's portal-userauthcookie instead");
      if (!ensure_user(prelogin)) return false;
    } else if (!saml_sign_in(prelogin, portal ? "portal-userauthcookie" : "prelogin-cookie")) {
      return false;
    }
  } else if (!portal && portal_saml_ && !portal_cookie_.empty()) {
    // (signed in to the portal by SAML: the portal's cookie is the credential, there is no password)
    if (!ensure_user(prelogin)) return false;
    password_.clear();
    password_loaded_ = true;
  } else {
    if (!ensure_user(prelogin) || !ensure_password()) return false;
  }
  challenges_ = 0;
  challenged_ = false;
  input_str_.wipe();
  return send_login(portal);
}

bool GlobalProtectTunnel::append_login_body(String* body) {
  char preferred[48];
  bool ok = body->append("jnlpReady=jnlpReady&ok=Login&direct=yes&clientVer=4100&prot=https:") && append_form(body, "internal", internal_ ? "yes" : "no") &&
            append_form(body, "ipv6-support", "yes") && append_form(body, "clientos", clientos_.view()) &&
            append_form(body, "os-version", kGlobalProtectSystemVersion) && append_form(body, "server", host_.view()) &&
            append_form(body, "computer", computer_.view());
  if (!portal_cookie_.empty()) ok = ok && append_form(body, "portal-userauthcookie", portal_cookie_.view());
  if (!prelogon_cookie_.empty()) ok = ok && append_form(body, "portal-prelogonuserauthcookie", prelogon_cookie_.view());
  if (!addresses_.ipv4.is_unspecified()) {
    const uint32_t n = address_text(IpAddress(addresses_.ipv4), preferred);
    ok = ok && append_form(body, "preferred-ip", StringView(preferred, n));
  }
  if (internal_) {
    // (an internal gateway is told this end's physical address, which is the one it sees: the real client's client-ip)
    bool has4 = false, has6 = false;
    IpAddress a4, a6;
    ok = ok && append_client_addresses(body, &has4, &a4, &has6, &a6);
  }
  if (!input_str_.empty()) ok = ok && append_form(body, "inputStr", input_str_.view());
  ok = ok && append_form(body, "user", user_.view());
  if (changing_password_) {
    // (the login page's change-password form: the old password, the new one and its confirmation)
    ok = ok && append_form(body, "passwd", password_.view()) && append_form(body, "new-passwd", new_password_.view()) &&
         append_form(body, "confirm-new-passwd", new_password_.view());
  } else if (challenged_) {
    ok = ok && append_form(body, "passwd", reply_.view());   // (the answer to a challenge)
  } else if (saml_ && !alt_name_.empty()) {
    ok = ok && append_form(body, alt_name_.view(), alt_secret_.view());
  } else {
    ok = ok && append_form(body, "passwd", password_.view());
  }
  return ok;
}

bool GlobalProtectTunnel::send_login(bool portal) {
  String body(alloc_);
  if (!append_login_body(&body)) [[unlikely]] {
    body.wipe();
    return fail(TunnelError::Internal, "out of memory");
  }
  const bool ok = send_request(portal ? Request::PortalConfig : Request::GatewayLogin, portal ? "/global-protect/getconfig.esp" : "/ssl-vpn/login.esp",
                               body.view());
  body.wipe();
  return ok;
}

// A challenge (the second factor): the answer goes in passwd, with the inputStr it came with. True if the request was sent again.
static bool challenge_prompt(const Answer& answer, Line* prompt) {
  *prompt << (answer.message.empty() ? StringView("Challenge:") : answer.message.view());
  return true;
}

bool GlobalProtectTunnel::handle_portal_config() {
  const StringView document(body_.view());
  Answer answer(alloc_);
  if (!classify_answer(document, &answer)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  if (status_ != 200 && answer.kind != AnswerKind::Challenge && answer.kind != AnswerKind::PasswordChange) {
    if (answer.kind == AnswerKind::Error && gateway_fallback_ && error_means_no_such_server(answer.message.view())) {
      log("the portal says it is none; signing in to the server as a gateway");
      at_portal_ = false;
      return send_prelogin(false);
    }
    return http_error("portal sign-in", TunnelError::Protocol);
  }
  if (answer.kind == AnswerKind::Error) [[unlikely]] {
    if (gateway_fallback_ && error_means_no_such_server(answer.message.view())) {
      log("the portal says it is none; signing in to the server as a gateway");
      at_portal_ = false;
      return send_prelogin(false);
    }
    Line line;
    line << "the portal refused the sign-in: " << answer.message.view();
    return fail(TunnelError::Authentication, line.view());
  }
  if (answer.kind == AnswerKind::Challenge) {
    if (++challenges_ > kMaxChallenges) [[unlikely]] return fail(TunnelError::Authentication, "the portal keeps asking: giving up");
    Line prompt;
    (void)challenge_prompt(answer, &prompt);
    String reply(alloc_);
    if (!env_.secrets->ask("Sign in", prompt.view(), true, &reply)) [[unlikely]] return fail(TunnelError::Cancelled, "the sign-in was cancelled");
    if (!input_str_.assign(answer.input.view()) || !reply_.assign(reply.view())) [[unlikely]]
      return fail(TunnelError::Internal, "out of memory");
    reply.wipe();
    challenged_ = true;
    return send_login(true);
  }
  if (answer.kind == AnswerKind::PasswordChange) return password_change(answer, true);
  PortalConfig config(alloc_);
  if (!parse_portal_config(document, region_.view(), &config)) [[unlikely]] return fail(TunnelError::Protocol, "the portal's configuration is not GlobalProtect's");
  input_str_.wipe();
  reply_.wipe();
  challenged_ = false;
  if (!password_changed()) return false;
  portal_saml_ = saml_;
  if (!portal_cookie_.assign(config.userauthcookie.view()) || !prelogon_cookie_.assign(config.prelogon_cookie.view())) [[unlikely]]
    return fail(TunnelError::Internal, "out of memory");
  if (config.hip_interval > 60) hip_interval_ = config.hip_interval;
  Line line;
  line << "portal " << (config.portal_name.empty() ? host_.view() : config.portal_name.view()) << ": "
       << static_cast<uint64_t>(config.gateways.count()) << " gateways" << (portal_cookie_.empty() ? "" : ", a portal-userauthcookie");
  log(line.view());
  return choose_gateway(config);
}

// Internal host detection, as the real client does it before choosing a gateway (Palo Alto's "Internal Host Detection": "the app does a
// reverse DNS lookup of an internal host using the specified IP Address", over the physical networks, never through a tunnel): the computer
// is inside the company network when the PTR record of a detection target's address names its host. The name must be the configured one
// exactly (Palo Alto: "Hostname is case-sensitive"), but for one trailing dot, which is only how a name is written. A failed lookup means
// outside. With an IPv4 and an IPv6 target, either one found is enough.
bool GlobalProtectTunnel::inside_network(const PortalConfig& config) {
  if (config.internal_checks.count() == 0) return false;
  if (!settings().get_bool(globalprotect_keys::kInternalHostDetection, true)) {
    log("internal host detection is turned off (internal_host_detection = 0): using the external gateways");
    return false;
  }
  if (!env_.locator) {
    log("internal host detection: no way to look up names here; taking this computer to be outside");
    return false;
  }
  for (const UniquePointer<InternalHostCheck>& check : config.internal_checks) {
    String found(alloc_);
    const bool resolved = env_.locator->resolve_address(check->address, &found);
    StringView want = check->host.view();
    StringView got = found.view();
    if (want.ends_with('.')) want = want.without_suffix(1);
    if (got.ends_with('.')) got = got.without_suffix(1);
    const bool same = resolved && got.equals(want);
    Line line;
    line << "internal host detection: the reverse lookup of " << check->address;
    if (!resolved) line << " found no name";
    else if (same) line << " names " << got << ", as the portal says: this computer is inside the company network";
    else if (got.equals_ignore_case(want)) line << " names " << got << ", not " << want << " (the case differs, and the client compares names exactly)";
    else line << " names " << got << ", not " << want;
    log(line.view());
    if (same) return true;
  }
  return false;
}

bool GlobalProtectTunnel::choose_gateway(PortalConfig& config) {
  if (inside_network(config)) {
    if (config.internal_gateways.count() == 0) {
      // (the real client then shows the connection as internal and signs in nowhere: Palo Alto's "If no internal gateway is configured, the
      // app displays the internal status")
      log("this computer is inside the company network and the portal lists no internal gateways: no tunnel and no gateway session are needed");
      return enter_inside(false);
    }
    internal_ = true;
    Line line;
    line << "connecting to an internal gateway (" << static_cast<uint64_t>(config.internal_gateways.count()) << " listed)";
    log(line.view());
    return choose_from(config.internal_gateways, true);
  }
  internal_ = false;
  return choose_from(config.gateways, false);
}

bool GlobalProtectTunnel::choose_from(List<UniquePointer<PortalGateway>>& gateways, bool internal) {
  if (gateways.count() == 0) [[unlikely]] return fail(TunnelError::Configuration, "the portal's configuration lists no gateways");
  auto label = [](const PortalGateway& g) { return g.description.empty() ? g.name.view() : g.description.view(); };
  auto find = [&](StringView wanted) -> const PortalGateway* {
    wanted = wanted.trimmed();
    for (const UniquePointer<PortalGateway>& g : gateways)
      if (g->name.view().equals_ignore_case(wanted) || g->description.view().equals_ignore_case(wanted)) return g.get();
    uint64_t index = 0;
    if (!wanted.empty() && wanted.size() < 4 && wanted.parse_uint(&index) && index >= 1 && index <= gateways.count())
      return gateways[index - 1].get();
    return nullptr;
  };
  const PortalGateway* chosen = nullptr;
  const StringView wanted = settings().get(globalprotect_keys::kGateway).trimmed();
  if (!wanted.empty()) {
    chosen = find(wanted);
    if (!chosen && !internal) [[unlikely]] {
      Line line;
      line << "the portal has no gateway \"" << wanted << "\"; it lists:";
      for (const UniquePointer<PortalGateway>& g : gateways) line << " " << g->name.view();
      return fail(TunnelError::Configuration, line.view());
    }
    // (inside, the gateway setting names an external gateway: the internal ones are chosen as the portal ranks them)
  }
  if (chosen) {
  } else if (gateways.count() == 1) {
    chosen = gateways[0].get();
  } else {
    // The portal's ranking (the lowest priority first) when it picks one alone
    const PortalGateway* best = nullptr;
    bool tie = false;
    for (const UniquePointer<PortalGateway>& g : gateways) {
      if (!g->has_priority) continue;
      if (!best || g->priority < best->priority) {
        best = g.get();
        tie = false;
      } else if (g->priority == best->priority) {
        tie = true;
      }
    }
    if (best && !tie) {
      chosen = best;
    } else {
      Line prompt;
      prompt << (internal ? "Internal gateway:" : "Gateway:");
      uint64_t i = 0;
      for (const UniquePointer<PortalGateway>& g : gateways) prompt << " " << ++i << " " << label(*g) << ";";
      String answer(alloc_);
      if (!env_.secrets->ask("Gateway", prompt.view(), false, &answer)) [[unlikely]] return fail(TunnelError::Cancelled, "no gateway was chosen");
      chosen = find(answer.view());
      if (!chosen) [[unlikely]] return fail(TunnelError::Configuration, "the gateway chosen is not one the portal lists");
    }
  }
  Line line;
  line << (internal ? "internal gateway " : "gateway ") << chosen->name.view();
  if (internal && !internal_gateway_.assign(chosen->name.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  if (!chosen->description.empty()) line << " (" << chosen->description.view() << ")";
  if (chosen->has_priority) line << ", priority " << uint64_t{chosen->priority};
  log(line.view());
  String entry(alloc_);
  if (!entry.assign(chosen->name.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return start_gateway(entry.view());
}

// The server says the password has expired (its login page's change-password form): the user types a new one twice (asked again if the
// two differ, three times at most). False if the user gave none.
bool GlobalProtectTunnel::ask_new_password(StringView reason) {
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    String first(alloc_), second(alloc_);
    Line prompt;
    if (attempt) prompt << "The two passwords typed differed. ";
    prompt << (reason.empty() ? StringView("The password has expired.") : reason) << " New password for " << user_.view() << ":";
    const bool given = env_.secrets->ask("New VPN password", prompt.view(), true, &first) && !first.view().empty() &&
                       env_.secrets->ask("Confirm the new VPN password", "Type the new password again:", true, &second);
    const bool same = given && first.view().equals(second.view());
    const bool kept = same && new_password_.assign(first.view());
    first.wipe();
    second.wipe();
    if (same) return kept || fail(TunnelError::Internal, "out of memory");
    if (!given) return false;
    log("the two new passwords differ; asking again");
  }
  return false;
}

// The answer to a sign-in is the change-password form: the login is sent again with the old password, the new one and its confirmation
// (passwd, new-passwd, confirm-new-passwd), and the inputStr if the server gave one. A server that shows the form again (the new password
// was not good enough) is answered the same way, a few times at most.
bool GlobalProtectTunnel::password_change(const Answer& answer, bool portal) {
  Line note;
  note << "the " << (portal ? "portal" : "gateway") << " says the password must be changed";
  if (!answer.message.empty()) note << ": " << answer.message.view();
  log(note.view());
  if (saml_ || (password_.empty() && !changing_password_)) [[unlikely]] {
    Line line;
    line << "the " << (portal ? "portal" : "gateway") << " wants a new password, but this sign-in has none to change"
         << (answer.message.empty() ? StringView() : StringView(": ")) << answer.message.view();
    return fail(TunnelError::Authentication, line.view());
  }
  if (++password_changes_ > 3) [[unlikely]] {
    Line line;
    line << "the " << (portal ? "portal" : "gateway") << " did not take the new password"
         << (answer.message.empty() ? StringView() : StringView(": ")) << answer.message.view();
    return fail(TunnelError::Authentication, line.view());
  }
  new_password_.wipe();
  if (!ask_new_password(answer.message.view().trimmed())) return tunnel_finished(state_) ? false : fail(TunnelError::Cancelled, "no new password was given");
  if (!input_str_.assign(answer.input.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  changing_password_ = true;
  challenged_ = false;
  reply_.wipe();
  return send_login(portal);
}

// The server took the sign-in: a password that was being changed is the password from now on (the gateway after the portal signs in with
// it), and the vault's copy is replaced if the profile saved it.
bool GlobalProtectTunnel::password_changed() {
  password_changes_ = 0;
  if (!changing_password_) return true;
  changing_password_ = false;
  if (!password_.assign(new_password_.view())) [[unlikely]] {
    new_password_.wipe();
    return fail(TunnelError::Internal, "out of memory");
  }
  new_password_.wipe();
  const bool saved = env_.secrets->update_secret(secrets::kPassword, password_.view());
  log(saved ? "the password was changed; the saved password was replaced" : "the password was changed");
  return true;
}

bool GlobalProtectTunnel::start_gateway(StringView entry) {
  // "host", "host:port", "[v6]:port"
  StringView host = entry.trimmed(), port_text;
  if (host.starts_with('[')) {
    const uint64_t close = host.find(']');
    if (close == StringView::npos) [[unlikely]] return fail(TunnelError::Protocol, "the portal lists a gateway whose address is not valid");
    port_text = close + 1 < host.size() && host[close + 1] == ':' ? host.substr(close + 2) : StringView();
    host = host.substr(1, close - 1);
  } else if (host.find(':') != StringView::npos && host.find(':') == host.rfind(':')) {
    StringView h;
    (void)host.split_once(':', &h, &port_text);
    host = h;
  }
  uint64_t port = port_;
  if (!port_text.empty() && (!port_text.parse_uint(&port) || port == 0 || port > 65535)) [[unlikely]]
    return fail(TunnelError::Protocol, "the portal lists a gateway whose port is not valid");
  if (host.empty()) [[unlikely]] return fail(TunnelError::Protocol, "the portal lists a gateway without a name");
  const bool same = host.equals_ignore_case(portal_host_.view()) && port == port_;
  if (!same) {
    IpAddress target;
    Ipv4Address v4;
    Ipv6Address v6;
    if (parse_ipv4(host, &v4)) target = IpAddress(v4);
    else if (parse_ipv6(host, &v6)) target = IpAddress(v6);
    else if (!env_.locator || !env_.locator->resolve(host, &target)) [[unlikely]] {
      Line line;
      line << "the gateway " << host << " was not found";
      return fail(TunnelError::Unreachable, line.view());
    }
    INetworkStack* stack = transport_;
    if (env_.locator) stack = env_.locator->move_server(target);
    if (!stack) [[unlikely]] return fail(TunnelError::Unreachable, "no network reaches the gateway");
    close_link(link_);
    transport_ = stack;
    server_ = target;
    port_ = static_cast<uint16_t>(port);
    for (char& c : server_name_) c = 0;
    if (!parse_ipv4(host, &v4) && !parse_ipv6(host, &v6) && !host.copy_to(ArrayView<char>(server_name_, sizeof server_name_))) [[unlikely]]
      return fail(TunnelError::Configuration, "the gateway's name is too long");
    Line line;
    line << "the gateway is at " << target;
    log(line.view());
  }
  if (!host_.assign(host)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  at_portal_ = false;
  return send_prelogin(false);
}

bool GlobalProtectTunnel::handle_gateway_login() {
  const StringView document(body_.view());
  Answer answer(alloc_);
  if (!classify_answer(document, &answer)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  if (status_ != 200 && answer.kind != AnswerKind::Challenge && answer.kind != AnswerKind::PasswordChange)
    return http_error("gateway sign-in", TunnelError::Protocol);
  if (answer.kind == AnswerKind::Error) [[unlikely]] {
    Line line;
    line << "the gateway refused the sign-in: " << answer.message.view();
    return fail(error_means_no_such_server(answer.message.view()) ? TunnelError::Configuration : TunnelError::Authentication, line.view());
  }
  if (answer.kind == AnswerKind::Challenge) {
    if (++challenges_ > kMaxChallenges) [[unlikely]] return fail(TunnelError::Authentication, "the gateway keeps asking: giving up");
    Line prompt;
    (void)challenge_prompt(answer, &prompt);
    String reply(alloc_);
    if (!env_.secrets->ask("Sign in", prompt.view(), true, &reply)) [[unlikely]] return fail(TunnelError::Cancelled, "the sign-in was cancelled");
    if (!input_str_.assign(answer.input.view()) || !reply_.assign(reply.view())) [[unlikely]]
      return fail(TunnelError::Internal, "out of memory");
    reply.wipe();
    challenged_ = true;
    return send_login(false);
  }
  if (answer.kind == AnswerKind::PasswordChange) return password_change(answer, false);
  session_.wipe();
  info_.wipe();
  const char* why = nullptr;
  if (!parse_login(document, &session_, &info_, &why)) [[unlikely]] return fail(TunnelError::Protocol, why ? why : "the gateway's answer is not a session");
  if (!session_.set("computer", computer_.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  if (!password_changed()) return false;
  // The credentials are not needed again: the session is the authcookie
  password_.wipe();
  alt_secret_.wipe();
  input_str_.wipe();
  reply_.wipe();
  password_loaded_ = false;
  Line line;
  line << "signed in to the gateway as " << session_.get("user");
  if (info_.has("authentication-source")) line << " (" << info_.get("authentication-source") << ")";
  log(line.view());
  if (internal_ && !info_.get("connection-type").equals("tunnel")) {
    // An internal gateway in non-tunnel mode ("notunnel", "non-tunnel", ...): this computer is inside and reaches the network directly. The
    // real client keeps the session for the gateway's user identification (User-ID) and HIP checks, without getconfig and without a
    // tunnel, its physical address standing in for the tunnel's; the HIP check every hip-report-interval keeps the session alive.
    Line line;
    line << "the internal gateway gives a session without a tunnel (connection type " << info_.get("connection-type")
         << "): no tunnel; the session is kept for the gateway's user identification and HIP checks";
    log(line.view());
    no_tunnel_ = true;
    config_ = GatewayConfig();
    phase_ = Phase::Data;
    return send_hip_check();
  }
  if (!info_.get("connection-type").equals("tunnel")) {
    Line warn;
    warn << "the gateway gives a connection of type " << info_.get("connection-type") << ", not tunnel";
    log(warn.view());
  }
  const StringView days = info_.get("password-expiration-days");
  if (!days.empty()) {
    Line warn;
    warn << "the password expires in " << days << " days";
    log(warn.view());
  }
  phase_ = Phase::Data;
  return send_getconfig();
}

// ---------------------------------------------------------------- the session

bool GlobalProtectTunnel::send_getconfig() {
  String body(alloc_);
  char preferred[48];
  bool ok = body.append("client-type=1&protocol-version=p1") && append_form(&body, "internal", internal_ ? "yes" : "no") &&
            append_form(&body, "app-version", app_version_.view()) &&
            append_form(&body, "ipv6-support", "yes") && append_form(&body, "clientos", clientos_.view()) &&
            append_form(&body, "os-version", kGlobalProtectSystemVersion) && append_form(&body, "hmac-algo", "sha1,md5,sha256") &&
            append_form(&body, "enc-algo", "aes-128-cbc,aes-256-cbc,aes-128-gcm,aes-256-gcm");
  // After the first configuration: ask for the same addresses again
  const bool again = ever_up_ && !addresses_.ipv4.is_unspecified();
  if (again) {
    const uint32_t n = address_text(IpAddress(addresses_.ipv4), preferred);
    ok = ok && append_form(&body, "preferred-ip", StringView(preferred, n));
    if (!addresses_.ipv6.is_unspecified()) {
      const uint32_t n6 = address_text(IpAddress(addresses_.ipv6), preferred);
      ok = ok && append_form(&body, "preferred-ipv6", StringView(preferred, n6));
    }
    ok = ok && session_.append_to(&body, StringView(), "preferred-ip,preferred-ipv6");
  } else {
    ok = ok && session_.append_to(&body);
  }
  if (!ok) [[unlikely]] {
    body.wipe();
    return fail(TunnelError::Internal, "out of memory");
  }
  const bool sent = send_request(Request::GatewayConfig, "/ssl-vpn/getconfig.esp", body.view());
  body.wipe();
  return sent;
}

bool GlobalProtectTunnel::handle_getconfig() {
  const StringView document(body_.view());
  Answer answer(alloc_);
  if (!classify_answer(document, &answer)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  const bool up = phase_ == Phase::Up || phase_ == Phase::Reconnect;
  if (answer.kind == AnswerKind::Error || status_ != 200) [[unlikely]] {
    Line line;
    if (answer.kind == AnswerKind::Error) line << "the gateway refused the configuration: " << answer.message.view();
    else line << "the gateway answered getconfig with " << static_cast<uint64_t>(status_) << " " << StringView(reason_);
    const bool refused = answer.kind == AnswerKind::Error || status_ == 512 || status_ == 401 || status_ == 403;
    if (up && !refused) {   // (a passing failure while up: tried again)
      log(line.view());
      renewing_ = false;
      if (phase_ == Phase::Up) renew_due_ms_ = now() + 60000;
      return true;
    }
    return fail(refused ? TunnelError::Authentication : TunnelError::Protocol, line.view());
  }
  config_.esp.wipe();
  config_ = GatewayConfig();
  if (!parse_gateway_config(document, alloc_, &config_)) [[unlikely]] {
    if (up) {
      log("the gateway's configuration is not GlobalProtect's; trying again later");
      renewing_ = false;
      return true;
    }
    return fail(TunnelError::Protocol, "the gateway's configuration is not GlobalProtect's");
  }
  if (!config_.has_ipv4 && !config_.has_ipv6) [[unlikely]] return fail(TunnelError::Protocol, "the gateway gave this end no address");
  if (!config_.tunnel_path_ok) log("the gateway names another tunnel address than /ssl-tunnel-connect.sslvpn; using that one anyway");
  if (config_.bad_value) log("some of the gateway's addresses or routes did not parse and are left out");
  if (config_.esp.present && !config_.esp.usable) {
    Line line;
    line << "ESP: " << config_.esp.why << "; packets go through the HTTPS tunnel";
    log(line.view());
  }
  return send_hip_check();
}

bool GlobalProtectTunnel::send_hip_check() {
  if (!hip_token(session_, hip_md5_)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  String body(alloc_);
  bool has4 = false, has6 = false;
  IpAddress a4, a6;
  bool ok = body.append("client-role=global-protect-full") && session_.append_to(&body) && append_client_addresses(&body, &has4, &a4, &has6, &a6);
  ok = ok && append_form(&body, "md5", StringView(hip_md5_, 32));
  if (!ok) [[unlikely]] {
    body.wipe();
    return fail(TunnelError::Internal, "out of memory");
  }
  const bool sent = send_request(Request::HipCheck, "/ssl-vpn/hipreportcheck.esp", body.view());
  body.wipe();
  return sent;
}

bool GlobalProtectTunnel::handle_hip_check() {
  hip_due_ms_ = now() + uint64_t{hip_interval_ - 60} * 1000;
  if (no_tunnel_ && (status_ == 512 || status_ == 401 || status_ == 403)) {
    // (without a tunnel the HIP check is all that keeps the session: a gateway that no longer knows the authcookie has ended it)
    Line line;
    line << "the internal gateway no longer knows the session (" << static_cast<uint64_t>(status_) << " " << StringView(reason_) << "): signing in again";
    return fail(TunnelError::Timeout, line.view());
  }
  const int needed = status_ == 200 ? parse_hip_check(StringView(body_.view()), alloc_) : -1;
  if (needed < 0) {
    Line line;
    line << "the gateway's HIP check answer was not understood (" << static_cast<uint64_t>(status_) << "); going on without";
    log(line.view());
    return after_hip();
  }
  if (needed == 0) return after_hip();
  if (!hip_enabled_) {
    log("the gateway asks for a HIP report, which this profile does not send (hip_report = 0): the gateway may limit the connection");
    return after_hip();
  }
  // The report: this computer as it is
  HipHost host;
  host.md5 = StringView(hip_md5_, 32);
  host.user = session_.get("user");
  host.domain = session_.get("domain");
  host.host_name = computer_.view();
  uint8_t id[32];
  crypto::hash(crypto::HashKind::Sha256, computer_.view().bytes(), id);
  char host_id[33];
  for (uint32_t i = 0; i < 16; ++i) {
    host_id[2 * i] = "0123456789abcdef"[id[i] >> 4];
    host_id[2 * i + 1] = "0123456789abcdef"[id[i] & 15];
  }
  host_id[32] = 0;
  host.host_id = StringView(host_id, 32);
  host.os = kGlobalProtectSystemVersion;
  host.os_vendor = kGlobalProtectSystemName;
  host.client_version = app_version_.view();
  host.unix_time = env_.wall_seconds();
  String report(alloc_), body(alloc_);
  bool has4 = false, has6 = false;
  IpAddress a4, a6;
  bool ok = body.append("client-role=global-protect-full") && session_.append_to(&body) && append_client_addresses(&body, &has4, &a4, &has6, &a6);
  if (has4) host.ipv4 = a4;
  if (has6) host.ipv6 = a6;
  ok = ok && build_hip_report(host, &report) && append_form(&body, "report", report.view());
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  log("the gateway asks for a HIP report; sending one (no security products installed)");
  const bool sent = send_request(Request::HipReport, "/ssl-vpn/hipreport.esp", body.view());
  body.wipe();
  return sent;
}

bool GlobalProtectTunnel::handle_hip_report() {
  Answer answer(alloc_);
  if (!classify_answer(StringView(body_.view()), &answer)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  Line line;
  if (status_ == 200 && answer.kind == AnswerKind::Document) line << "the HIP report was accepted";
  else line << "the gateway did not accept the HIP report (" << static_cast<uint64_t>(status_) << " " << answer.message.view() << "); going on";
  log(line.view());
  return after_hip();
}

// After the HIP check (and report): the data path, or, for a session without a tunnel, the inside state.
bool GlobalProtectTunnel::after_hip() {
  if (!no_tunnel_) return begin_data();
  if (phase_ == Phase::Inside) return true;   // (a later check)
  return enter_inside(true);
}

// No tunnel: inside the corporate network (TunnelState::Inside), with an internal gateway's session (HIP checks go on) or without one.
bool GlobalProtectTunnel::enter_inside(bool with_session) {
  no_tunnel_ = true;
  addresses_ = TunnelAddresses();
  phase_ = Phase::Inside;
  state_ = TunnelState::Inside;
  stats_.handshake_ms = now();
  if (!with_session) {
    session_.wipe();
    hip_due_ms_ = 0;
  }
  // The credentials are not needed again (a session's authcookie stands for them)
  wipe_secrets();
  Line line;
  line << "inside the corporate network";
  if (with_session) line << "; signed in to the internal gateway " << internal_gateway_.view();
  else line << "; no internal gateway";
  const StringView v = line.view();
  const uint64_t n = v.size() < sizeof description_ - 1 ? v.size() : sizeof description_ - 1;
  (void)v.first(n).copy_to(ArrayView<char>(description_, sizeof description_));
  description_[n] = 0;   // (a shorter description after a longer one)
  log(with_session ? "no tunnel: the internal gateway's session is kept, its HIP check made again every hip-report-interval"
                   : "no tunnel and no gateway session: nothing to keep up");
  return true;
}

// client-ip and client-ipv6: with a tunnel, the addresses getconfig gave; without one, this end's physical addresses on the network that
// reaches the gateway (the ones the gateway sees; Palo Alto: "the IP address of the physical network adapter on the endpoint is used").
bool GlobalProtectTunnel::append_client_addresses(String* body, bool* has4, IpAddress* v4, bool* has6, IpAddress* v6) {
  *has4 = *has6 = false;
  if (!no_tunnel_ && phase_ != Phase::Auth) {
    *has4 = config_.has_ipv4;
    *has6 = config_.has_ipv6;
    if (*has4) *v4 = IpAddress(config_.addresses.ipv4);
    if (*has6) *v6 = IpAddress(config_.addresses.ipv6);
  } else {
    const IpConfiguration c = transport_->configuration();
    const Ipv6Configuration c6 = transport_->configuration6();
    *has4 = c.configured() && !c.address.is_unspecified();
    *has6 = c6.global_ready && !c6.global.is_unspecified();
    if (*has4) *v4 = IpAddress(c.address);
    if (*has6) *v6 = IpAddress(c6.global);
  }
  char a4[48], a6[48];
  bool ok = true;
  if (*has4) ok = ok && append_form(body, "client-ip", StringView(a4, address_text(*v4, a4)));
  if (*has6) ok = ok && append_form(body, "client-ipv6", StringView(a6, address_text(*v6, a6)));
  return ok;
}

void GlobalProtectTunnel::apply_config() {
  addresses_ = config_.addresses;
  if (!config_.has_ipv4) addresses_.ipv4 = kAnyAddress;
  if (!config_.has_ipv6) addresses_.ipv6 = kIpv6Any;
  uint64_t mtu = settings().get_uint(keys::kMtu, 0, 9000);
  if (mtu < 576) mtu = config_.mtu ? config_.mtu : 1400;
  if (mtu < 576) mtu = 576;
  if (mtu > kMaxInnerPacket) mtu = kMaxInnerPacket;
  addresses_.mtu = static_cast<uint16_t>(mtu);
}

// After getconfig (and the HIP check): the data path, ESP first when it can be used.
bool GlobalProtectTunnel::begin_data() {
  if (phase_ == Phase::Up && !renewing_) return true;   // (a HIP check while up)
  const bool renewal = renewing_;
  renewing_ = false;
  // The old path goes: new keys for ESP, a new HTTPS tunnel
  close_esp();
  close_link(tunnel_);
  path_ = Path::None;
  apply_config();
  esp_spent_ = false;
  // New keys a minute before <timeout> (openconnect's rekey), or halfway through a shorter one
  const uint64_t lead = config_.timeout / 2 < 60 ? config_.timeout / 2 : 60;
  renew_due_ms_ = config_.timeout >= 10 ? now() + (uint64_t{config_.timeout} - lead) * 1000 : 0;
  if (renewal && phase_ == Phase::Up) ++stats_.rekeys;
  if (phase_ != Phase::Up) phase_ = Phase::Data;
  Line line;
  line << (renewal ? "new configuration:" : "configuration:");
  if (config_.has_ipv4) line << " " << IpAddress(addresses_.ipv4) << "/" << static_cast<uint64_t>(addresses_.ipv4_prefix);
  if (config_.has_ipv6) line << " " << IpAddress(addresses_.ipv6) << "/" << static_cast<uint64_t>(addresses_.ipv6_prefix);
  line << ", MTU " << static_cast<uint64_t>(addresses_.mtu) << ", " << static_cast<uint64_t>(addresses_.route_count) << " routes, "
       << static_cast<uint64_t>(addresses_.excluded_count) << " excluded, " << static_cast<uint64_t>(addresses_.dns_count) << " DNS servers";
  if (addresses_.default_route) line << ", all traffic";
  if (config_.timeout) line << ", keys for " << uint64_t{config_.timeout} << " s";
  if (config_.lifetime) line << ", session for " << uint64_t{config_.lifetime} << " s";
  log(line.view());
  if (use_esp_ && config_.esp.usable && start_esp()) return true;
  if (tunnel_finished(state_)) return false;
  return open_tunnel();
}

// ---------------------------------------------------------------- ESP

bool GlobalProtectTunnel::start_esp() {
  const EspParameters& p = config_.esp;
  // The probe goes to <gw-address> from this end's address of that family
  // (IPv6 first when both are there, as openconnect chooses)
  if (config_.has_gw_v6 && config_.has_ipv6) {
    probe_target_ = IpAddress(config_.gw_v6);
    probe_source_ = IpAddress(addresses_.ipv6);
  } else if (config_.has_gw_v4 && config_.has_ipv4) {
    probe_target_ = IpAddress(config_.gw_v4);
    probe_source_ = IpAddress(addresses_.ipv4);
  } else {
    log("ESP: the gateway gave no address to probe (gw-address); packets go through the HTTPS tunnel");
    return false;
  }
  ipsec::Suite suite;
  suite.encryption = p.encryption;
  suite.key_bits = p.key_bits;
  suite.integrity = p.integrity;
  const bool keyed = esp_out_.init(suite, p.c2s_spi, ConstByteView(p.c2s_encryption, p.c2s_encryption_bytes),
                                   ConstByteView(p.c2s_integrity, p.c2s_integrity_bytes), 0) &&
                     esp_in_.init(suite, p.s2c_spi, ConstByteView(p.s2c_encryption, p.s2c_encryption_bytes),
                                  ConstByteView(p.s2c_integrity, p.s2c_integrity_bytes), 128);
  if (!keyed) [[unlikely]] {
    close_esp();
    log("ESP: the gateway's keys could not be used; packets go through the HTTPS tunnel");
    return false;
  }
  udp_ = transport_->udp_open_families(0, server_.v6 ? IpFamilies::V6 : IpFamilies::V4);
  if (!udp_) udp_ = transport_->udp_open(0);
  if (!udp_) [[unlikely]] {
    close_esp();
    log("ESP: no UDP socket; packets go through the HTTPS tunnel");
    return false;
  }
  path_ = Path::Probing;
  probe_started_ms_ = now();
  probe_sent_ms_ = 0;
  esp_last_rx_ms_ = 0;
  Line line;
  line << "ESP: " << ipsec::encryption_name(p.encryption, p.key_bits);
  if (!ipsec::is_aead(p.encryption)) line << " " << ipsec::integrity_name(p.integrity);
  line << " to port " << uint64_t{p.port} << "; probing " << probe_target_;
  log(line.view());
  return send_probe();
}

bool GlobalProtectTunnel::send_probe() {
  uint8_t probe[64];
  uint32_t length = 0;
  if (!build_esp_probe(probe_source_, probe_target_, ++probe_sequence_, ByteView(probe), &length)) [[unlikely]] return false;
  uint32_t sealed = 0;
  const uint8_t next = probe_source_.v6 ? ipsec::kNextHeaderIpv6 : ipsec::kNextHeaderIpv4;
  if (!esp_out_.seal(next, ConstByteView(probe, length), ByteView(esp_buffer_), &sealed)) [[unlikely]] return false;
  probe_sent_ms_ = now();
  return udp_->send_to_ip(server_, config_.esp.port, ConstByteView(esp_buffer_, sealed));
}

void GlobalProtectTunnel::esp_failed(const char* why) {
  Line line;
  line << "ESP: " << why << "; packets go through the HTTPS tunnel";
  log(line.view());
  close_esp();
  update_description();
  if (!tunnel_) (void)open_tunnel();
}

void GlobalProtectTunnel::serve_esp() {
  if (!udp_) return;
  const uint64_t t = now();
  IpAddress from;
  uint16_t port = 0;
  uint32_t n = 0;
  while (udp_ && udp_->receive_from_ip(ByteView(esp_buffer_), &from, &port, &n)) {
    if (from != server_ || port != config_.esp.port) continue;
    const ByteView datagram = ByteView(esp_buffer_).first(n);
    if (ipsec::EspSa::spi_of(datagram) != esp_in_.spi()) {
      ++stats_.packets_dropped;
      continue;
    }
    uint8_t next = 0;
    ConstByteView payload;
    if (esp_in_.open(datagram, &next, &payload) != ipsec::EspSa::Opened::Ok) {
      ++stats_.packets_dropped;
      continue;
    }
    esp_last_rx_ms_ = t;
    if (next == ipsec::kNextHeaderNone) continue;   // (a dummy packet, RFC 4303 2.6)
    if (next != ipsec::kNextHeaderIpv4 && next != ipsec::kNextHeaderIpv6) {
      ++stats_.packets_dropped;
      continue;
    }
    if (is_probe_reply(payload, probe_target_)) {
      if (path_ == Path::Probing) {
        path_ = Path::Esp;
        log("ESP: the gateway answered the probe; packets go over ESP");
        update_description();
        if (phase_ != Phase::Up) came_up();
        if (tunnel_finished(state_)) return;
      }
      continue;
    }
    if (path_ == Path::Esp) deliver_inner(payload);
  }
  if (!udp_) return;
  if (path_ == Path::Probing) {
    if (t - probe_started_ms_ >= kProbeWaitMs) {
      esp_failed("the gateway did not answer the probe");
      return;
    }
    if (t - probe_sent_ms_ >= kProbeIntervalMs) (void)send_probe();
    return;
  }
  if (path_ == Path::Esp) {
    if (t - esp_last_rx_ms_ >= kDeadMs) {
      esp_failed("nothing came over ESP for 30 seconds");
      return;
    }
    if (t - probe_sent_ms_ >= kDpdMs) (void)send_probe();   // (the probes are ESP's keepalive)
  }
}

// ---------------------------------------------------------------- the HTTPS tunnel

bool GlobalProtectTunnel::open_tunnel() {
  if (!open_link(tunnel_, false)) return tunnel_finished(state_) ? false : fail(TunnelError::Unreachable, "could not open the tunnel connection");
  String& r = request_text_;
  r.wipe();
  String query(alloc_);   // ("user=..&authcookie=..": append_to() puts '&' only between them in an empty string)
  bool ok = session_.append_to(&query, "user,authcookie") && r.append("GET /ssl-tunnel-connect.sslvpn?") && r.append(query.view()) &&
            r.append(" HTTP/1.1\r\n\r\n");
  ok = ok && tunnel_->out.append(r.view().bytes());
  query.wipe();
  r.wipe();
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  path_ = Path::TunnelWaiting;
  tunnel_sent_ms_ = now();
  // (the gateway drops the ESP keys once the HTTPS tunnel is up)
  esp_spent_ = true;
  close_esp();
  path_ = Path::TunnelWaiting;
  return true;
}

bool GlobalProtectTunnel::tunnel_send(uint16_t ethertype, ConstByteView payload) {
  if (!tunnel_ || path_ != Path::Tunnel || !tunnel_->ready) return false;
  if (payload.size() > 0xFFFF || tunnel_->out.size() > kMaxQueued) return false;
  uint8_t header[kGpstHeader];
  if (ethertype == 0) write_gpst_keepalive(header);
  else write_gpst_header(ethertype, static_cast<uint16_t>(payload.size()), header);
  if (!tunnel_->out.append(ConstByteView(header)) || !tunnel_->out.append(payload)) [[unlikely]] return false;
  for (uint32_t n; tunnel_->out.size() && (n = tunnel_->socket->send(tunnel_->out.view())) > 0;) tunnel_->out.consume(n);
  last_tx_ms_ = now();
  return true;
}

void GlobalProtectTunnel::serve_tunnel() {
  if (!tunnel_) return;
  TunnelError e = TunnelError::None;
  const char* why = "";
  const bool first = !ever_up_ && phase_ == Phase::Data;
  if (!pump(tunnel_, first, &e, &why)) {
    if (!tunnel_finished(state_)) path_lost(why);
    return;
  }
  const uint64_t t = now();
  if (path_ == Path::TunnelWaiting) {
    static constexpr char kStart[] = "START_TUNNEL";
    const ConstByteView in = tunnel_->in.view();
    const StringView text(in);
    if (text.starts_with("HTTP/")) {
      // An answer instead of the tunnel: the session is refused (502 is how gateways say it), or something else is wrong
      const uint64_t end = anyconnect::find_head_end(text);
      if (end == 0 && !tunnel_->socket->peer_closed()) return;
      HttpHead head;
      const bool parsed = anyconnect::parse_http_head(text.first(end ? end : text.size()), &head);
      Line line;
      line << "the gateway refused the tunnel";
      if (parsed) line << " (" << static_cast<uint64_t>(head.status) << " " << head.reason << ")";
      (void)fail(parsed && (head.status == 502 || head.status == 401 || head.status == 403) ? TunnelError::Authentication : TunnelError::Protocol,
                 line.view());
      return;
    }
    if (in.size() < sizeof kStart - 1) {
      for (uint64_t i = 0; i < in.size(); ++i)
        if (static_cast<char>(in[i]) != kStart[i]) [[unlikely]] {
          path_lost("the gateway's answer to the tunnel request is not START_TUNNEL");
          return;
        }
      if (tunnel_->socket->peer_closed()) {
        path_lost("the gateway disconnected right after the tunnel request");
        return;
      }
      if (t - tunnel_sent_ms_ > kRequestTimeoutMs) path_lost("the gateway did not open the tunnel");
      return;
    }
    if (!text.starts_with(kStart)) [[unlikely]] {
      path_lost("the gateway's answer to the tunnel request is not START_TUNNEL");
      return;
    }
    tunnel_->in.consume(sizeof kStart - 1);
    path_ = Path::Tunnel;
    last_rx_ms_ = last_tx_ms_ = t;
    log("the HTTPS tunnel is open");
    update_description();
    if (phase_ != Phase::Up) came_up();
    if (tunnel_finished(state_)) return;
  }
  while (tunnel_ && path_ == Path::Tunnel) {
    uint16_t ethertype = 0;
    ConstByteView payload;
    uint64_t total = 0;
    const int r = read_gpst_packet(tunnel_->in.view(), &ethertype, &payload, &total);
    if (r == 0) break;
    if (r < 0) [[unlikely]] {
      path_lost("the gateway sent something that is not a tunnel packet");
      return;
    }
    last_rx_ms_ = t;
    packet_.clear();
    if (!packet_.append(payload)) [[unlikely]] {
      path_lost("out of memory");
      return;
    }
    tunnel_->in.consume(total);
    if (ethertype == kEtherIpv4 || ethertype == kEtherIpv6) {
      deliver_inner(packet_.view());
    } else if (ethertype != 0) {
      ++stats_.packets_dropped;
    }
  }
  if (!tunnel_ || path_ != Path::Tunnel) return;
  if (tunnel_->socket->peer_closed() && tunnel_->in.size() == 0) {
    path_lost("the gateway closed the tunnel");
    return;
  }
  if (t - last_rx_ms_ >= kDeadMs) {
    path_lost("the gateway stopped answering the keepalives");
    return;
  }
  if (t - last_tx_ms_ >= kDpdMs) (void)tunnel_send(0, ConstByteView());
}

void GlobalProtectTunnel::deliver_inner(ConstByteView packet) {
  uint8_t first = 0;
  if (!packet.try_get(0, &first) || ((first >> 4) != 4 && (first >> 4) != 6) || packet.size() > kMaxInnerPacket) [[unlikely]] {
    ++stats_.packets_dropped;
    return;
  }
  ++stats_.packets_received;
  stats_.bytes_received += packet.size();
  env_.sink->deliver(packet);
}

void GlobalProtectTunnel::came_up() {
  if (!ever_up_) {
    ever_up_ = true;
    state_ = TunnelState::Up;
    log("tunnel up");
  } else {
    log("tunnel up again");
  }
  phase_ = Phase::Up;
  stats_.handshake_ms = now();
  update_description();
}

// The data path is gone: getconfig again (the ESP keys are new then) and a new path, as long as the session lasts.
void GlobalProtectTunnel::path_lost(const char* why) {
  if (phase_ == Phase::Closing || phase_ == Phase::Done || tunnel_finished(state_)) return;
  if (!ever_up_) {
    (void)fail(TunnelError::Protocol, why);
    return;
  }
  Line line;
  line << "connection lost (" << why << "); asking the gateway for the configuration again";
  log(line.view());
  close_esp();
  close_link(tunnel_);
  close_link(link_);
  request_ = Request::None;
  renewing_ = false;
  path_ = Path::None;
  const uint64_t t = now();
  if (phase_ == Phase::Up) reconnect_deadline_ms_ = t + kReconnectWindowMs;   // (a failure while reconnecting keeps the first deadline)
  reconnect_retry_ms_ = t;
  phase_ = Phase::Reconnect;
}

void GlobalProtectTunnel::serve_reconnect() {
  const uint64_t t = now();
  if (t >= reconnect_deadline_ms_) {
    (void)fail(TunnelError::Timeout, "the gateway stopped answering and could not be reached again");
    return;
  }
  if (request_ == Request::None && path_ == Path::None) {
    if (t < reconnect_retry_ms_) return;
    reconnect_retry_ms_ = t + kReconnectRetryMs;
    renewing_ = true;
    if (!send_getconfig()) return;
    return;
  }
  if (request_ == Request::None && !link_ && path_ == Path::None) renewing_ = false;
}

void GlobalProtectTunnel::run_timers() {
  if ((phase_ != Phase::Up && phase_ != Phase::Inside) || request_ != Request::None) return;
  const uint64_t t = now();
  if (phase_ == Phase::Inside) {
    if (hip_due_ms_ && t >= hip_due_ms_ && session_.has("authcookie")) {
      hip_due_ms_ = 0;
      (void)send_hip_check();
    }
    return;
  }
  if (renew_due_ms_ && t >= renew_due_ms_) {
    renew_due_ms_ = 0;
    log("the keys are about to expire: asking the gateway for new ones");
    renewing_ = true;
    (void)send_getconfig();
    return;
  }
  if (hip_due_ms_ && t >= hip_due_ms_) {
    hip_due_ms_ = 0;
    (void)send_hip_check();
  }
}

// ---------------------------------------------------------------- the tunnel's calls

bool GlobalProtectTunnel::send_packet(ConstByteView packet) {
  uint8_t first = 0;
  if (state_ != TunnelState::Up || !packet.try_get(0, &first) || packet.size() > addresses_.mtu) {
    ++stats_.packets_dropped;
    return false;
  }
  const bool v6 = (first >> 4) == 6;
  bool sent = false;
  if (path_ == Path::Esp && udp_) {
    uint32_t length = 0;
    if (esp_out_.seal(v6 ? ipsec::kNextHeaderIpv6 : ipsec::kNextHeaderIpv4, packet, ByteView(esp_buffer_), &length))
      sent = udp_->send_to_ip(server_, config_.esp.port, ConstByteView(esp_buffer_, length));
  } else if (path_ == Path::Tunnel) {
    sent = tunnel_send(v6 ? kEtherIpv6 : kEtherIpv4, packet);
  }
  if (!sent) {
    ++stats_.packets_dropped;
    return false;
  }
  ++stats_.packets_sent;
  stats_.bytes_sent += packet.size();
  return true;
}

void GlobalProtectTunnel::poll() {
  if (tunnel_finished(state_) || phase_ == Phase::Idle) return;
  switch (phase_) {
    case Phase::Auth:
      serve_control();
      return;
    case Phase::Data:
      serve_control();
      if (phase_ == Phase::Data) serve_esp();
      if (phase_ == Phase::Data) serve_tunnel();
      return;
    case Phase::Up:
      serve_esp();
      if (phase_ == Phase::Up) serve_tunnel();
      if (phase_ == Phase::Up) serve_control();
      if (phase_ == Phase::Up) run_timers();
      return;
    case Phase::Reconnect:
      serve_control();
      if (phase_ == Phase::Reconnect) serve_esp();
      if (phase_ == Phase::Reconnect) serve_tunnel();
      if (phase_ == Phase::Reconnect) serve_reconnect();
      return;
    case Phase::Inside:
      serve_control();
      if (phase_ == Phase::Inside) run_timers();
      return;
    case Phase::Closing: {
      serve_control();
      if (phase_ == Phase::Closing && (now() >= logout_deadline_ms_ || request_ == Request::None)) {
        if (request_ != Request::None) log("the gateway did not answer the logout");
        close_everything();
        wipe_secrets();
        session_.wipe();
        state_ = TunnelState::Closed;
        phase_ = Phase::Done;
      }
      return;
    }
    case Phase::Idle:
    case Phase::Done:
      return;
  }
}

void GlobalProtectTunnel::stop() {
  if (tunnel_finished(state_) || phase_ == Phase::Closing) return;
  const bool had_session =
      session_.has("authcookie") && (phase_ == Phase::Up || phase_ == Phase::Reconnect || phase_ == Phase::Data || phase_ == Phase::Inside);
  close_esp();
  close_link(tunnel_);
  path_ = Path::None;
  if (!had_session) {
    close_everything();
    wipe_secrets();
    session_.wipe();
    state_ = TunnelState::Closed;
    phase_ = Phase::Done;
    return;
  }
  state_ = TunnelState::Closing;
  phase_ = Phase::Closing;
  logout_deadline_ms_ = now() + kLogoutTimeoutMs;
  // The logout ends the session on the gateway (the authcookie cannot be used again)
  close_link(link_);
  request_ = Request::None;
  String body(alloc_);
  if (session_.append_to(&body) && open_link(link_, false) && queue_post(*link_, "/ssl-vpn/logout.esp", body.view())) {
    request_ = Request::Logout;
    request_sent_ms_ = now();
  } else {
    close_link(link_);   // (poll() then closes at once)
  }
  body.wipe();
}

UniquePointer<IVpnTunnel> make_globalprotect_tunnel(const TunnelEnvironment& env) {
  if (!env.allocator) [[unlikely]] return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>::make_as<GlobalProtectTunnel>(*env.allocator, env);
}

}  // namespace network::vpn
