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

// The AnyConnect tunnel (see OpenConnect.hpp): HTTPS links to the server, the XML sign-in, CONNECT and CSTP, DTLS beside it.
#include "Crypto/X509.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Udp/IUdpSocket.hpp"
#include "Network/Vpn/OpenConnect/AnyConnectDtls.hpp"
#include "Network/Vpn/OpenConnect/AnyConnectProtocol.hpp"
#include "Network/Vpn/OpenConnect/HostScan.hpp"
#include "Network/Vpn/OpenConnect/OpenConnect.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn {

using namespace anyconnect;

namespace {

constexpr const char* kDefaultUserAgent = "Open AnyConnect VPN Agent v9.12";
constexpr const char* kVersion = "v9.12";
constexpr uint64_t kMaxBody = 1024 * 1024;              // an auth page larger than this is not one
constexpr uint64_t kMaxQueued = 512 * 1024;             // CSTP bytes waiting for TCP room before packets are dropped
constexpr uint64_t kRequestTimeoutMs = 30000;
constexpr uint64_t kDtlsAttemptMs = 10000, kDtlsRetryMs = 60000;
constexpr uint64_t kLogoutTimeoutMs = 5000;
constexpr uint32_t kMaxAuthRounds = 16, kMaxRedirects = 5;
constexpr uint32_t kMaxCookies = 16;
constexpr uint32_t kMaxInnerPacket = 16384;
constexpr uint64_t kHostScanPollMs = 1000;   // (openconnect waits a second between looks at the wait page)
constexpr uint32_t kMaxHostScanPolls = 60;

void wipe_bytes(ByteView bytes) {
  for (uint8_t& b : bytes) {
    volatile uint8_t* p = &b;   // (volatile: the stores are not optimized away)
    *p = 0;
  }
}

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
  char text_[400];
  uint64_t n_ = 0;
};

struct Cookie {
  explicit Cookie(allocators::IAllocator& a) : name(a), value(a) {}
  String name, value;
};

// One HTTPS connection to the server.
struct Link {
  explicit Link(allocators::IAllocator& a) : in(a), out(a) {}
  SharedPointer<ITcpSocket> socket;
  TlsSocket* tls = nullptr;
  ByteQueue in, out;
  bool insecure = false;       // the certificate is checked by this tunnel (pin, fingerprint), not by TlsSocket
  bool ready = false;          // TLS is up and the server's identity accepted
  bool presented_certificate = false;
  uint64_t opened_ms = 0;
};

enum class Request : uint8_t { None, Init, Reply, Connect, Logout, ScanToken, ScanData, ScanReport, ScanWait };

}  // namespace

class OpenConnectTunnel final : public IVpnTunnel, public IDtlsTransport {
 public:
  OpenConnectTunnel(const TunnelEnvironment& env, const OpenConnectTlsHooks& hooks)
      : env_(env), hooks_(hooks), alloc_(*env.allocator), host_(alloc_), path_(alloc_), url_(alloc_), user_agent_(alloc_),
        platform_(alloc_), group_select_(alloc_), cookie_(alloc_), webvpn_(alloc_), location_(alloc_), certificate_pem_(alloc_), private_key_pem_(alloc_), key_password_(alloc_),
        identity_(alloc_), body_(alloc_), request_(alloc_), authorization_(alloc_), cookies_(alloc_), ca_(alloc_), deflate_(alloc_),
        compressor_(alloc_), packet_(alloc_), send_buffer_(alloc_), inflated_(alloc_), dtls_datagram_(alloc_), scan_token_(alloc_), report_token_(alloc_), scan_ticket_(alloc_),
        scan_wait_(alloc_), scan_form_path_(alloc_) {}

  // (destroyed through UniquePointer::make_as's destroyer for this class: IVpnTunnel's destructor is protected and not virtual)
  ~OpenConnectTunnel() {
    close_everything();
    wipe_secrets();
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
  enum class Phase : uint8_t { Idle, Auth, Connect, Up, Reconnect, Closing, Done };

  // ---- IDtlsTransport
  bool send_datagram(ConstByteView datagram) override;
  void deliver(ConstByteView application_data) override;

  // ---- helpers
  bool fail(TunnelError error, StringView why);
  void log(StringView line) { env_.sink->log(line); }
  uint64_t now() const { return env_.transport->now_ms(); }
  const VpnSettings& settings() const { return env_.profile->settings; }
  void wipe_secrets();
  void close_everything();
  void close_link(UniquePointer<Link>& link);
  void close_dtls();

  // ---- links
  bool open_link(UniquePointer<Link>& link, bool insecure);
  // Moves bytes, completes TLS and checks the server. False when the link failed (the tunnel failed too if `fatal`, else *why is set).
  bool pump(UniquePointer<Link>& link, bool fatal, TunnelError* error, const char** why);
  bool check_identity(Link& link);
  // (`content_type`: the body's type; "" for the sign-in's own, XML or an HTML form post)
  bool queue_request(Link& link, StringView method, StringView path, StringView body, StringView content_type = StringView());
  // A whole response at the front of link.in: 1 (head parsed into head_, the body into body_), 0 not yet, -1 malformed.
  int take_response(Link& link, bool connect);

  // ---- sign-in
  bool send_init();
  bool handle_auth_response();
  bool answer_form(AuthMessage& form);
  bool sign_in_sso(const AuthMessage& form, FormField& field, StringView title);
  bool post_legacy_reply(const AuthMessage& form);
  bool cstp_ready(uint64_t payload) const;
  bool choose_group(AuthMessage& form, bool* restarted);
  void remember_cookies();
  bool put_cookie(StringView name, StringView value);
  bool follow_redirect();
  // ---- the Cisco Secure Desktop host scan (HostScan.hpp)
  bool start_host_scan(const AuthMessage& message);
  bool request_scan(Request kind, StringView method, StringView path, StringView body, StringView content_type);
  bool handle_scan_response();
  bool send_host_scan_report();
  bool server_path(StringView address, String* out) const;

  // ---- the tunnel
  bool send_connect(Link& link);
  bool handle_connect_response(UniquePointer<Link>& link, bool rekey);
  static void log_thunk(void* context, StringView line);
  void serve_reconnect();
  void came_up(bool first);
  void serve_cstp();
  bool cstp_send(uint8_t type, ConstByteView payload);
  void handle_cstp(uint8_t type, ConstByteView payload);
  void deliver_inner(ConstByteView packet);
  void start_reconnect(const char* why);
  void run_timers();
  void start_dtls();
  void serve_dtls();
  void dtls_failed(const char* why);
  bool dtls_send(uint8_t type, ConstByteView payload);
  void update_description();

  TunnelEnvironment env_;
  OpenConnectTlsHooks hooks_;
  allocators::IAllocator& alloc_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  char error_text_[256] = {};
  char description_[128] = {};
  TunnelAddresses addresses_;
  TunnelStatistics stats_;
  Phase phase_ = Phase::Idle;

  // configuration
  String host_, path_, url_, user_agent_, platform_, group_select_, cookie_, webvpn_, location_;
  uint32_t requested_mtu_ = 1406;
  String certificate_pem_, private_key_pem_, key_password_;
  tls::ClientIdentity identity_;   // the client certificate and its key, loaded at start() (every TLS link presents it when asked)
  uint8_t offer_ = kOfferLzs | kOfferLz4;   // the compression offered (CSTP; DTLS the same without deflate)
  bool dtls_enabled_ = true, have_trust_ = false, has_pins_ = false, sso_enabled_ = true;
  char server_name_[256] = {};
  uint8_t trusted_fingerprint_[32] = {};
  bool trusted_fingerprint_set_ = false;
  const crypto::TrustStore* trust_ = nullptr;

  // HTTP
  UniquePointer<Link> link_, next_;
  Request request_kind_ = Request::None, next_kind_ = Request::None;
  uint64_t request_sent_ms_ = 0, next_sent_ms_ = 0;
  HttpHead head_;
  uint64_t response_length_ = 0;
  uint32_t status_ = 0;
  bool close_after_ = false;
  char reason_[96] = {};
  ByteBuffer body_;
  String request_;
  String authorization_;           // HTTP Basic credentials, once the server asked for them (base64 of user:password)
  bool www_basic_ = false;         // the last answer was a 401 that offers Basic authentication
  bool legacy_ = false, legacy_tried_ = false;   // the legacy sign-in (GET, bare <auth> forms posted as HTML forms)
  List<UniquePointer<Cookie>> cookies_;
  crypto::TrustStore ca_;
  uint32_t auth_rounds_ = 0, redirects_ = 0;
  bool password_used_ = false, cert_fail_ = false, group_restarted_ = false;

  // CSTP
  CstpParameters params_;
  CstpDeflate deflate_;
  PacketCompressor compressor_;
  Compression cstp_compression_ = Compression::None, dtls_compression_ = Compression::None;   // what the server agreed to, per channel
  ByteBuffer packet_;              // a CSTP packet being handled (copied out of the stream)
  ByteBuffer send_buffer_;         // a packet being compressed on its way out
  ByteBuffer inflated_;            // a packet that came compressed
  uint64_t last_rx_ms_ = 0, last_tx_ms_ = 0, dpd_sent_ms_ = 0, rekey_at_ms_ = 0, reconnect_deadline_ms_ = 0, reconnect_retry_ms_ = 0;
  uint64_t logout_deadline_ms_ = 0;
  uint8_t master_secret_[48] = {};
  bool ever_up_ = false;

  // DTLS
  UniquePointer<DtlsClient> dtls_;
  SharedPointer<IUdpSocket> udp_;
  ByteBuffer dtls_datagram_;
  bool dtls_up_ = false, dtls_server_bye_ = false;
  uint64_t dtls_started_ms_ = 0, dtls_retry_ms_ = 0, dtls_last_rx_ms_ = 0, dtls_last_tx_ms_ = 0, dtls_dpd_sent_ms_ = 0, dtls_rekey_at_ms_ = 0;
  uint8_t dtls_psk_[32] = {};

  // The host scan
  bool host_scan_enabled_ = true, host_scan_mac_ = true, scan_done_ = false;
  // scan_token_: the sign-in's host-scan-token (the sdesktop cookie of the wait page and the sign-in after it, and the auth-reply's
  // <host-scan-token>); report_token_: token.xml's (the cookie of scan.xml, as csd-post.sh sends it)
  String scan_token_, report_token_, scan_ticket_, scan_wait_, scan_form_path_;   // ... the ticket, the wait page, the sign-in's path
  uint64_t scan_wait_at_ms_ = 0;   // when to look at the wait page again (0: not waiting)
  uint32_t scan_polls_ = 0;
};

// ---------------------------------------------------------------- basics

bool OpenConnectTunnel::fail(TunnelError error, StringView why) {
  if (tunnel_finished(state_)) return false;
  error_ = error;
  (void)why.first(why.size() < sizeof error_text_ - 1 ? why.size() : sizeof error_text_ - 1).copy_to(ArrayView<char>(error_text_, sizeof error_text_));
  Line line;
  line << "failed (" << tunnel_error_name(error) << "): " << why;
  log(line.view());
  close_everything();
  wipe_secrets();
  state_ = TunnelState::Failed;
  phase_ = Phase::Done;
  return false;
}

void OpenConnectTunnel::wipe_secrets() {
  wipe_bytes(ByteView(master_secret_));
  wipe_bytes(ByteView(dtls_psk_));
  // (the cookie is the session: it goes when the tunnel does)
  for (uint64_t i = 0; i < cookie_.size(); ++i) cookie_.set(i, 0);
  cookie_.clear();
  for (uint64_t i = 0; i < key_password_.size(); ++i) key_password_.set(i, 0);
  key_password_.clear();
  for (uint64_t i = 0; i < private_key_pem_.size(); ++i) private_key_pem_.set(i, 0);
  private_key_pem_.clear();
  for (uint64_t i = 0; i < request_.size(); ++i) request_.set(i, 0);   // (it held the password)
  request_.clear();
  for (uint64_t i = 0; i < scan_token_.size(); ++i) scan_token_.set(i, 0);
  scan_token_.clear();
}

void OpenConnectTunnel::close_link(UniquePointer<Link>& link) {
  if (!link) return;
  if (link->socket) link->socket->abort();
  link = UniquePointer<Link>();
}

void OpenConnectTunnel::close_dtls() {
  if (dtls_) dtls_->close();
  dtls_ = UniquePointer<DtlsClient>();
  if (udp_) udp_->close();
  udp_ = SharedPointer<IUdpSocket>();
  dtls_up_ = false;
}

void OpenConnectTunnel::close_everything() {
  close_dtls();
  close_link(link_);
  close_link(next_);
}

void OpenConnectTunnel::update_description() {
  Line line;
  if (link_ && link_->tls) {
    line << (link_->tls->protocol_version() == 0x0304 ? "TLS 1.3 " : "TLS 1.2 ") << link_->tls->cipher_suite_name();
  }
  if (cstp_compression_ != Compression::None) line << ", " << compression_name(cstp_compression_);
  if (dtls_up_ && dtls_ && dtls_->suite()) {
    line << "; DTLS " << (dtls_->version() == DtlsClient::kDtls09 ? "0.9 " : "1.2 ") << dtls_->suite()->name;
    if (dtls_compression_ != Compression::None) line << ", " << compression_name(dtls_compression_);
  }
  const StringView v = line.view();
  (void)v.first(v.size() < sizeof description_ - 1 ? v.size() : sizeof description_ - 1).copy_to(ArrayView<char>(description_, sizeof description_));
}

// ---------------------------------------------------------------- start

bool OpenConnectTunnel::start() {
  if (state_ != TunnelState::Idle) return false;
  state_ = TunnelState::Connecting;
  if (!env_.transport || !env_.profile || !env_.sink || !env_.secrets || !env_.random) [[unlikely]]
    return fail(TunnelError::Internal, "the tunnel was not given what it needs");
  const VpnProfile& profile = *env_.profile;
  const VpnSettings& s = settings();
  const char* why = nullptr;
  if (!valid_profile(profile, &why)) [[unlikely]] return fail(TunnelError::Configuration, why ? why : "the profile is not valid");

  // The server and the group's path
  const StringView host = profile.host();
  if (host.empty() || !host_.assign(host)) [[unlikely]] return fail(TunnelError::Configuration, "no server");
  StringView path;
  {
    const StringView server = profile.server.view().trimmed();
    uint64_t after = server.starts_with('[') ? server.find(']') : 0;
    if (after == StringView::npos) after = 0;
    const uint64_t slash = server.find('/', after);
    if (slash != StringView::npos) path = server.substr(slash);
  }
  const StringView usergroup = s.get(openconnect_keys::kUserGroup).trimmed();
  if (!usergroup.empty()) path = usergroup;
  bool ok = true;
  if (path.empty() || !path.starts_with('/')) ok = path_.assign("/") && path_.append(path);
  else ok = path_.assign(path);
  for (char c : path_.view())
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) ok = false;
  if (!ok) [[unlikely]] return fail(TunnelError::Configuration, "the group path is not valid");
  // https://host[:port]/path, as the user connects to it
  Ipv6Address v6;
  const bool literal6 = parse_ipv6(host, &v6);
  ok = url_.assign("https://") && (literal6 ? url_.append("[") && url_.append(host) && url_.append("]") : url_.append(host));
  if (env_.port != 443) ok = ok && url_.append(":") && url_.append_uint(env_.port);
  ok = ok && url_.append(path_.view());
  // The certificate's name: remote_id, else the server's name (an address is checked against the certificate's addresses)
  StringView name = s.get(keys::kRemoteId).trimmed();
  if (name.empty()) name = env_.server_name.empty() ? host : env_.server_name;
  Ipv4Address v4;
  if (!parse_ipv4(name, &v4) && !parse_ipv6(name, &v6) && !name.copy_to(ArrayView<char>(server_name_, sizeof server_name_))) [[unlikely]]
    return fail(TunnelError::Configuration, "the server name is too long");

  // Client identity
  const StringView agent = s.get(openconnect_keys::kUserAgent).trimmed();
  ok = ok && user_agent_.assign(agent.empty() ? StringView(kDefaultUserAgent) : agent);
  for (char c : user_agent_.view())
    if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) ok = false;
  const StringView os = s.get(openconnect_keys::kOs).trimmed();
  StringView platform;
  if (os.empty() || os.equals_ignore_case("linux") || os.equals_ignore_case("linux-64")) platform = "linux-64";
  else if (os.equals_ignore_case("win") || os.equals_ignore_case("windows")) platform = "win";
  else if (os.equals_ignore_case("mac") || os.equals_ignore_case("mac-intel")) platform = "mac-intel";
  else if (os.equals_ignore_case("android")) platform = "android";
  else if (os.equals_ignore_case("ios") || os.equals_ignore_case("apple-ios")) platform = "apple-ios";
  else return fail(TunnelError::Configuration, "os must be win, linux, mac, android or ios");
  ok = ok && platform_.assign(platform);
  if (!ok) [[unlikely]] return fail(TunnelError::Configuration, "the user agent is not valid or memory ran out");
  const StringView mode = s.get(openconnect_keys::kCompression).trimmed();
  if (mode.empty() || mode.equals_ignore_case("stateless")) {
    offer_ = kOfferLzs | kOfferLz4;
  } else if (mode.equals_ignore_case("all") || mode.equals("1") || mode.equals_ignore_case("true") || mode.equals_ignore_case("yes") ||
             mode.equals_ignore_case("on")) {
    offer_ = kOfferLzs | kOfferLz4 | kOfferDeflate;
  } else if (mode.equals_ignore_case("none") || mode.equals("0") || mode.equals_ignore_case("false") || mode.equals_ignore_case("no") ||
             mode.equals_ignore_case("off")) {
    offer_ = 0;
  } else [[unlikely]] {
    return fail(TunnelError::Configuration, "compression must be stateless, all or none");
  }
  dtls_enabled_ = !s.get_bool(openconnect_keys::kDisableDtls, false);
  sso_enabled_ = s.get_bool(openconnect_keys::kSingleSignOn, true);
  host_scan_enabled_ = s.get_bool(openconnect_keys::kHostScan, true);
  host_scan_mac_ = s.get_bool(openconnect_keys::kHostScanMac, true);

  // Server identity: pins, the profile's CA, the system's roots
  const StringView pins = s.get(openconnect_keys::kServerCert);
  if (!pins.trimmed().empty()) {
    bool valid = true;
    (void)server_cert_matches(pins, ConstByteView(), &valid);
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
    wipe_secrets();   // (the identity holds the key now)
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

  // The legacy DTLS session's master secret, sent to the server in X-DTLS-Master-Secret
  if (!env_.random->fill(ByteView(master_secret_))) [[unlikely]] return fail(TunnelError::Internal, "no random numbers");
  Line line;
  line << "connecting to " << url_.view() << " as " << user_agent_.view();
  log(line.view());
  phase_ = Phase::Auth;
  return send_init();
}


// ---------------------------------------------------------------- links

bool OpenConnectTunnel::open_link(UniquePointer<Link>& link, bool insecure) {
  close_link(link);
  link = UniquePointer<Link>::make(alloc_, alloc_);
  if (!link) [[unlikely]] return false;
  TlsConfig config;
  config.server_name = server_name_[0] ? server_name_ : nullptr;
  config.random = env_.random;
  config.clock = env_.wall_clock;
  config.clock_context = env_.wall_clock_context;
  // With a pin or a fingerprint the user confirmed, or nothing to verify against, this tunnel checks the certificate itself.
  link->insecure = insecure || has_pins_ || trusted_fingerprint_set_ || !have_trust_;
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
  SharedPointer<ITcpSocket> made = SharedPointer<ITcpSocket>::make_as<TlsSocket>(alloc_, *env_.transport, alloc_, config);
  if (!made) [[unlikely]] return false;
  link->tls = static_cast<TlsSocket*>(made.get());
  link->socket = util::move(made);
  link->opened_ms = now();
  return link->socket->connect_ip(env_.server_address, env_.port);
}

bool OpenConnectTunnel::check_identity(Link& link) {
  const ConstByteView der = link.tls->server_certificate();
  if (der.empty()) [[unlikely]] return fail(TunnelError::ServerIdentity, "the server showed no certificate");
  if (has_pins_) {
    bool valid = true;
    if (!server_cert_matches(settings().get(openconnect_keys::kServerCert), der, &valid)) [[unlikely]]
      return fail(TunnelError::ServerIdentity, "the server's certificate does not match the servercert pin");
    return true;
  }
  if (!link.insecure) return true;   // (TlsSocket verified the chain and the name)
  uint8_t fingerprint[32];
  crypto::hash(crypto::HashKind::Sha256, der, fingerprint);
  if (trusted_fingerprint_set_) {
    if (!crypto::equal_constant_time(fingerprint, trusted_fingerprint_, 32)) [[unlikely]]
      return fail(TunnelError::ServerIdentity, "the server's certificate changed since it was accepted");
    return true;
  }
  Line key, description;
  key << "openconnect:" << host_.view() << ":" << static_cast<uint64_t>(env_.port);
  crypto::Certificate parsed;
  const bool parsed_ok = crypto::parse_certificate(der, &parsed) == crypto::CertStatus::Ok;
  description << "the certificate of " << host_.view() << (have_trust_ ? ", which no trusted authority vouches for" : ", with no authority configured to check it")
              << (parsed_ok && parsed.self_issued() ? " (self-signed)" : "");
  if (!env_.secrets->confirm_identity(key.view(), fingerprint, description.view())) [[unlikely]]
    return fail(TunnelError::ServerIdentity, "the server's certificate was not trusted");
  for (int i = 0; i < 32; ++i) trusted_fingerprint_[i] = fingerprint[i];
  trusted_fingerprint_set_ = true;
  log("the server's certificate was accepted by its fingerprint");
  return true;
}

bool OpenConnectTunnel::pump(UniquePointer<Link>& holder, bool fatal, TunnelError* error, const char** why) {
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
      // No configured authority vouches for the server: ask the user about its certificate (on a new connection that does not
      // verify, then check_identity()).
      Line line;
      line << "the server's certificate did not verify (" << crypto::cert_status_name(link.tls->certificate_status())
           << "); asking whether to trust it";
      log(line.view());
      if (!open_link(holder, true)) {
        *error = TunnelError::Unreachable;
        *why = "could not open a connection to the server";
        return fatal ? fail(*error, *why) : false;
      }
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

bool OpenConnectTunnel::queue_request(Link& link, StringView method, StringView path, StringView body, StringView content_type) {
  String& r = request_;
  r.clear();
  bool ok = r.append(method) && r.append(" ") && r.append(path) && r.append(" HTTP/1.1\r\nHost: ");
  Ipv6Address v6;
  if (parse_ipv6(host_.view(), &v6)) ok = ok && r.append("[") && r.append(host_.view()) && r.append("]");
  else ok = ok && r.append(host_.view());
  if (env_.port != 443) ok = ok && r.append(":") && r.append_uint(env_.port);
  ok = ok && r.append("\r\nUser-Agent: ") && r.append(user_agent_.view()) && r.append("\r\n");
  const bool connect = method.equals("CONNECT"), get = method.equals("GET");
  if (!connect) {
    ok = ok && r.append("Accept: */*\r\nAccept-Encoding: identity\r\nX-Transcend-Version: 1\r\n");
    if (!legacy_) ok = ok && r.append("X-Aggregate-Auth: 1\r\n");
    ok = ok && r.append("X-AnyConnect-Platform: ") && r.append(platform_.view()) && r.append("\r\nX-Support-HTTP-Auth: true\r\n");
    if (!authorization_.empty()) ok = ok && r.append("Authorization: Basic ") && r.append(authorization_.view()) && r.append("\r\n");
  }
  // Cookies: the session's once there is one, else those the server set while signing in
  if (!cookie_.empty()) {
    ok = ok && r.append("Cookie: webvpn=") && r.append(cookie_.view()) && r.append("\r\n");
  } else if (cookies_.count()) {
    ok = ok && r.append("Cookie: ");
    bool first = true;
    for (const UniquePointer<Cookie>& c : cookies_) {
      ok = ok && (first || r.append("; ")) && r.append(c->name.view()) && r.append("=") && r.append(c->value.view());
      first = false;
    }
    ok = ok && r.append("\r\n");
  }
  if (connect) return ok && link.out.append(r.view().bytes());
  if (get) {
    ok = ok && r.append("\r\n");
  } else {
    // (openconnect's types: XML for the aggregate sign-in, an HTML form post for the legacy one)
    if (!content_type.empty()) ok = ok && r.append("Content-Type: ") && r.append(content_type) && r.append("\r\n");
    else ok = ok && r.append(legacy_ ? StringView("Content-Type: application/x-www-form-urlencoded\r\n") : StringView("Content-Type: application/xml; charset=utf-8\r\n"));
    ok = ok &&
         r.append("Content-Length: ") && r.append_uint(body.size()) && r.append("\r\n\r\n") && r.append(body);
  }
  ok = ok && link.out.append(r.view().bytes());
  for (uint64_t i = 0; i < r.size(); ++i) r.set(i, 0);   // (it may hold the password)
  r.clear();
  return ok;
}

int OpenConnectTunnel::take_response(Link& link, bool connect) {
  const StringView text(link.in.view());
  const uint64_t head_end = find_head_end(text);
  if (head_end == 0) return link.in.size() > 64 * 1024 ? -1 : 0;
  if (!parse_http_head(text.first(head_end), &head_)) [[unlikely]] return -1;
  if (head_.status == 100) {   // (an interim answer: the real one follows)
    link.in.consume(head_end);
    return take_response(link, connect);
  }
  response_length_ = head_end;
  if (connect) return 1;   // (the headers are read before the head is consumed; the CSTP stream follows it)
  body_.clear();
  const ConstByteView rest = link.in.view().subview(head_end);
  if (head_.chunked) {
    uint64_t consumed = 0;
    const int r = decode_chunked(rest, &body_, kMaxBody, &consumed);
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
  // What is needed from the head after it is consumed
  status_ = head_.status;
  close_after_ = head_.close;
  const StringView reason = head_.reason;
  (void)reason.first(reason.size() < sizeof reason_ - 1 ? reason.size() : sizeof reason_ - 1).copy_to(ArrayView<char>(reason_, sizeof reason_));
  if (!location_.assign(head_.get("Location"))) [[unlikely]] return -1;
  www_basic_ = false;
  for (uint32_t i = 0; i < head_.header_count; ++i)
    if (head_.headers[i].name.equals_ignore_case("WWW-Authenticate") && head_.headers[i].value.trimmed().first(5).equals_ignore_case("Basic"))
      www_basic_ = true;
  remember_cookies();
  link.in.consume(response_length_);
  return 1;
}

void OpenConnectTunnel::remember_cookies() {
  for (uint32_t i = 0; i < head_.header_count; ++i) {
    if (!head_.headers[i].name.equals_ignore_case("Set-Cookie")) continue;
    StringView pair = head_.headers[i].value, rest, name, value;
    if (!pair.split_once(';', &pair, &rest)) pair = head_.headers[i].value;
    if (!pair.split_once('=', &name, &value)) continue;
    name = name.trimmed();
    value = value.trimmed();
    if (name.empty()) continue;
    if (name.equals("webvpn") && !value.empty()) {
      if (!webvpn_.assign(value)) [[unlikely]] continue;
    }
    UniquePointer<Cookie>* found = nullptr;
    uint64_t index = 0;
    for (uint64_t k = 0; k < cookies_.count(); ++k)
      if (cookies_[k]->name.view().equals(name)) {
        found = &cookies_[k];
        index = k;
      }
    if (value.empty()) {   // (a cookie the server clears)
      if (found) (void)cookies_.remove_at(index);
      continue;
    }
    if (found) {
      (void)(*found)->value.assign(value);
      continue;
    }
    if (cookies_.count() >= kMaxCookies) continue;
    UniquePointer<Cookie> c = UniquePointer<Cookie>::make(alloc_, alloc_);
    if (!c || !c->name.assign(name) || !c->value.assign(value)) [[unlikely]] continue;
    (void)cookies_.push_back(util::move(c));
  }
}

// ---------------------------------------------------------------- sign-in

bool OpenConnectTunnel::send_init() {
  if (!link_ || !link_->socket || link_->socket->failed() || link_->socket->peer_closed()) {
    if (!open_link(link_, false)) return tunnel_finished(state_) ? false : fail(TunnelError::Unreachable, "could not open a connection to the server");
  }
  String xml(alloc_);
  const ClientIdentity id{kVersion, platform_.view(), sso_enabled_};
  // (the legacy sign-in starts with a GET of the group's page)
  const bool queued = legacy_ ? queue_request(*link_, "GET", path_.view(), StringView())
                              : build_init_request(id, url_.view(), group_select_.view(), cert_fail_, &xml) && queue_request(*link_, "POST", path_.view(), xml.view());
  if (!queued) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  request_kind_ = Request::Init;
  request_sent_ms_ = now();
  return true;
}

bool OpenConnectTunnel::follow_redirect() {
  if (++redirects_ > kMaxRedirects) [[unlikely]] return fail(TunnelError::Protocol, "too many redirects");
  StringView target = location_.view().trimmed();
  if (target.starts_with("https://")) {
    StringView rest = target.substr(8), authority = rest, path;
    const uint64_t slash = rest.find('/');
    if (slash != StringView::npos) {
      authority = rest.first(slash);
      path = rest.substr(slash);
    }
    StringView host = authority, port;
    if (authority.starts_with('[')) {
      const uint64_t close = authority.find(']');
      host = close == StringView::npos ? authority : authority.substr(1, close - 1);
    } else if (authority.split_once(':', &host, &port)) {
    }
    if (!host.equals_ignore_case(host_.view())) [[unlikely]]
      return fail(TunnelError::Unsupported, "the server sends the sign-in to another server; connect to that one instead");
    target = path.empty() ? StringView("/") : path;
  } else if (target.starts_with("http://")) [[unlikely]] {
    return fail(TunnelError::Protocol, "the server redirects to plain HTTP");
  }
  if (!target.starts_with('/')) [[unlikely]] return fail(TunnelError::Protocol, "a redirect this client does not follow");
  if (!path_.assign(target)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  // group-access names the URL the user connected to; ASA redirects to the group's URL, which is then the one
  StringView base = url_.view();
  const uint64_t scheme_end = base.find("//");
  const uint64_t path_start = scheme_end == StringView::npos ? StringView::npos : base.find('/', scheme_end + 2);
  String url(alloc_);
  if (!url.assign(path_start == StringView::npos ? base : base.first(path_start)) || !url.append(path_.view()) || !url_.assign(url.view()))
    [[unlikely]]
    return fail(TunnelError::Internal, "out of memory");
  return send_init();
}

bool OpenConnectTunnel::choose_group(AuthMessage& form, bool* restarted) {
  *restarted = false;
  FormField* group = nullptr;
  for (UniquePointer<FormField>& f : form.fields)
    if (f->type == FieldType::Select && f->name.view().equals("group_list")) group = f.get();
  if (!group) return true;
  if (group->options.count() == 0) [[unlikely]] return fail(TunnelError::Protocol, "the server's group list is empty");
  const FormOption* selected = nullptr;
  for (const UniquePointer<FormOption>& o : group->options)
    if (o->selected && !selected) selected = o.get();
  auto find = [&](StringView wanted) -> const FormOption* {
    wanted = wanted.trimmed();
    for (const UniquePointer<FormOption>& o : group->options)
      if (o->value.view().equals_ignore_case(wanted) || o->label.view().equals_ignore_case(wanted)) return o.get();
    return nullptr;
  };
  const FormOption* chosen = nullptr;
  StringView wanted = group_select_.empty() ? settings().get(openconnect_keys::kGroup).trimmed() : group_select_.view();
  if (!wanted.empty()) {
    chosen = find(wanted);
    if (!chosen) [[unlikely]] {
      Line line;
      line << "the server has no group \"" << wanted << "\"; it offers:";
      for (const UniquePointer<FormOption>& o : group->options) line << " " << o->label.view();
      return fail(TunnelError::Configuration, line.view());
    }
  } else if (selected) {
    chosen = selected;
  } else if (group->options.count() == 1) {
    chosen = group->options[0].get();
  } else {
    Line prompt;
    prompt << (group->label.empty() ? StringView("Group:") : group->label.view());
    for (const UniquePointer<FormOption>& o : group->options) prompt << " " << o->label.view();
    String answer(alloc_);
    if (!env_.secrets->ask("Group", prompt.view(), false, &answer)) [[unlikely]] return fail(TunnelError::Cancelled, "no group was chosen");
    chosen = find(answer.view());
    if (!chosen) [[unlikely]] return fail(TunnelError::Configuration, "the group chosen is not one the server offers");
  }
  if (!group->value.assign(chosen->value.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  // A group other than the preselected one may ask for other fields: start again with it chosen (as openconnect does), once.
  // (the legacy form posts the group as one of its fields, so it needs no new start)
  if (selected && selected != chosen && !group_restarted_ && !legacy_) {
    group_restarted_ = true;
    if (!group_select_.assign(chosen->value.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    *restarted = true;
    return send_init();
  }
  return group_select_.assign(chosen->value.view()) || fail(TunnelError::Internal, "out of memory");
}

bool OpenConnectTunnel::answer_form(AuthMessage& form) {
  bool restarted = false;
  if (!choose_group(form, &restarted)) return false;
  if (restarted) return true;
  const StringView title = !form.message.empty() ? form.message.view() : !form.title.empty() ? form.title.view() : StringView("Sign in");
  // The chosen group's option: an ASA group may sign in twice (the second-auth fields are for it alone), need no user name and password
  // (noaaa), or name the second sign-in's user.
  const FormOption* group = nullptr;
  for (const UniquePointer<FormField>& f : form.fields)
    if (f->type == FieldType::Select && f->name.view().equals("group_list"))
      for (const UniquePointer<FormOption>& o : f->options)
        if (!group && o->value.view().equals(f->value.view())) group = o.get();
  const bool second_auth = group && group->second_auth, noaaa = group && group->noaaa;
  for (UniquePointer<FormField>& holder : form.fields) {
    FormField& f = *holder;
    const StringView name = f.name.view();
    const StringView label = f.label.empty() ? name : f.label.view();
    f.skipped = (f.second_auth && !second_auth) || (noaaa && !f.second_auth && (f.type == FieldType::Text || f.type == FieldType::Password));
    if (f.skipped) continue;
    if (name.equals("secondary_username") && group && !group->secondary_username.empty()) {
      // the group names the second user; the user may change it only where the server allows
      String answer(alloc_);
      if (group->secondary_username_editable && !env_.secrets->ask(title, label, false, &answer)) [[unlikely]]
        return fail(TunnelError::Cancelled, "the sign-in was cancelled");
      if (!f.value.assign(answer.view().trimmed().empty() ? group->secondary_username.view() : answer.view().trimmed())) [[unlikely]]
        return fail(TunnelError::Internal, "out of memory");
      continue;
    }
    switch (f.type) {
      case FieldType::Sso:
        if (!sign_in_sso(form, f, title)) return false;
        break;
      case FieldType::Text: {
        const bool username = name.equals("username") || name.equals("user") || (name.contains("user") && !name.contains("secondary"));
        const StringView user = settings().get(keys::kUser).trimmed();
        if (username && !user.empty()) {
          if (!f.value.assign(user)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
        } else if (!env_.secrets->ask(title, label, false, &f.value)) [[unlikely]] {
          return fail(TunnelError::Cancelled, "the sign-in was cancelled");
        }
        break;
      }
      case FieldType::Password:
        if (!password_used_ && !name.contains("secondary")) {
          // the profile's password, once: later password fields are one-time codes, second factors
          password_used_ = true;
          if (!env_.secrets->secret(secrets::kPassword, &f.value)) [[unlikely]] return fail(TunnelError::Cancelled, "no password was given");
        } else if (!env_.secrets->ask(title, label, true, &f.value)) [[unlikely]] {
          return fail(TunnelError::Cancelled, "the sign-in was cancelled");
        }
        break;
      case FieldType::Select:
        if (name.equals("group_list")) break;
        if (f.value.empty()) {
          const FormOption* pick = nullptr;
          for (const UniquePointer<FormOption>& o : f.options)
            if (o->selected && !pick) pick = o.get();
          if (!pick && f.options.count() == 1) pick = f.options[0].get();
          if (!pick) {
            Line prompt;
            prompt << label;
            for (const UniquePointer<FormOption>& o : f.options) prompt << " " << o->label.view();
            String answer(alloc_);
            if (!env_.secrets->ask(title, prompt.view(), false, &answer)) [[unlikely]] return fail(TunnelError::Cancelled, "the sign-in was cancelled");
            for (const UniquePointer<FormOption>& o : f.options)
              if (!pick && (o->value.view().equals_ignore_case(answer.view().trimmed()) || o->label.view().equals_ignore_case(answer.view().trimmed())))
                pick = o.get();
            if (!pick) [[unlikely]] return fail(TunnelError::Configuration, "the answer is not one of the server's choices");
          }
          if (!f.value.assign(pick->value.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
        }
        break;
      case FieldType::Hidden:
      case FieldType::Submit:
      case FieldType::Other:
        break;
    }
  }
  if (legacy_) return post_legacy_reply(form);
  String xml(alloc_);
  const ClientIdentity id{kVersion, platform_.view(), sso_enabled_};
  if (!build_auth_reply(id, form, group_select_.view(), &xml, scan_token_.view())) [[unlikely]]
    return fail(TunnelError::Protocol, "the server's form has a field name that cannot be answered");
  if (!link_ || !link_->socket || link_->socket->failed() || link_->socket->peer_closed()) {
    if (!open_link(link_, false)) return tunnel_finished(state_) ? false : fail(TunnelError::Unreachable, "could not open a connection to the server");
  }
  const bool ok = queue_request(*link_, "POST", path_.view(), xml.view());
  for (uint64_t i = 0; i < xml.size(); ++i) xml.set(i, 0);
  for (UniquePointer<FormField>& holder : form.fields)
    for (uint64_t i = 0; i < holder->value.size(); ++i) holder->value.set(i, 0);
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  request_kind_ = Request::Reply;
  request_sent_ms_ = now();
  ++auth_rounds_;
  return true;
}

bool OpenConnectTunnel::sign_in_sso(const AuthMessage& form, FormField& field, StringView title) {
  const StringView login = form.sso_login.view().trimmed(), final_url = form.sso_login_final.view().trimmed();
  const StringView cookie = form.sso_token_cookie.view().trimmed();
  if (!sso_enabled_) [[unlikely]]
    return fail(TunnelError::Unsupported, "the server signs in only through a web page (single sign-on), which the profile turns off (sso = 0)");
  if (login.empty() || final_url.empty() || cookie.empty()) [[unlikely]]
    return fail(TunnelError::Protocol, "the server asks for a single sign-on but does not say where (no sso-v2-login, -login-final or -token-cookie-name)");
  if (!login.starts_with("https://") || !final_url.starts_with("https://")) [[unlikely]]
    return fail(TunnelError::Protocol, "the server's single sign-on page is not an https:// address");
  Line line;
  line << "single sign-on in the web browser: " << login;
  log(line.view());
  String value(alloc_);
  switch (env_.secrets->web_sign_in(title, login, final_url, cookie, form.sso_error_cookie.view().trimmed(), &value)) {
    case WebSignInResult::Done:
      break;
    case WebSignInResult::Cancelled:
      return fail(TunnelError::Cancelled, "the single sign-on was cancelled");
    case WebSignInResult::Refused: {
      Line why;
      why << "the single sign-on failed" << (value.empty() ? StringView() : StringView(": ")) << value.view();
      return fail(TunnelError::Authentication, why.view());
    }
    case WebSignInResult::NoBrowser: {
      // openconnect's way without a browser of its own: the user signs in elsewhere and gives the token
      log("no web browser can show the single sign-on here: asking for its token");
      String prompt(alloc_);
      if (!prompt.append("Open ") || !prompt.append(login) || !prompt.append(" in a web browser and sign in. When it reaches ") || !prompt.append(final_url) ||
          !prompt.append(", copy the value of its cookie ") || !prompt.append(cookie) || !prompt.append(" here:")) [[unlikely]]
        return fail(TunnelError::Internal, "out of memory");
      if (!env_.secrets->ask(title, prompt.view(), true, &value)) [[unlikely]] return fail(TunnelError::Cancelled, "the single sign-on was cancelled");
      break;
    }
  }
  // (a pasted "name=value" is taken apart)
  StringView token = value.view().trimmed(), name, rest;
  if (token.split_once('=', &name, &rest) && name.trimmed().equals(cookie)) token = rest.trimmed();
  bool printable = !token.empty();
  for (char c : token) printable &= static_cast<uint8_t>(c) > 0x20 && c != 0x7F;
  const bool ok = printable && field.value.assign(token);
  for (uint64_t i = 0; i < value.size(); ++i) value.set(i, 0);
  if (!printable) [[unlikely]] return fail(TunnelError::Authentication, "the single sign-on gave no token");
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return true;
}

bool OpenConnectTunnel::post_legacy_reply(const AuthMessage& form) {
  // Where the form goes: its action (a path, or an https:// address on this server), else where it came from
  StringView action = form.form_action.view().trimmed();
  if (action.starts_with("https://")) {
    StringView rest = action.substr(8), authority = rest, path = "/";
    const uint64_t slash = rest.find('/');
    if (slash != StringView::npos) {
      authority = rest.first(slash);
      path = rest.substr(slash);
    }
    StringView host = authority, port;
    if (!authority.starts_with('[')) (void)authority.split_once(':', &host, &port);
    if (!host.equals_ignore_case(host_.view())) [[unlikely]]
      return fail(TunnelError::Unsupported, "the sign-in form is sent to another server; connect to that one instead");
    action = path;
  }
  if (action.empty()) action = path_.view();
  if (!action.starts_with('/')) [[unlikely]] return fail(TunnelError::Protocol, "the sign-in form's action is not an address on the server");
  for (char c : action)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) [[unlikely]] return fail(TunnelError::Protocol, "the sign-in form's action is not an address on the server");
  String body(alloc_), target(alloc_);
  if (!build_form_post(form, group_select_.view(), &body) || !target.assign(action)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  if (!link_ || !link_->socket || link_->socket->failed() || link_->socket->peer_closed()) {
    if (!open_link(link_, false)) return tunnel_finished(state_) ? false : fail(TunnelError::Unreachable, "could not open a connection to the server");
  }
  const bool ok = queue_request(*link_, "POST", target.view(), body.view());
  for (uint64_t i = 0; i < body.size(); ++i) body.set(i, 0);
  for (const UniquePointer<FormField>& holder : form.fields)
    for (uint64_t i = 0; i < holder->value.size(); ++i) holder->value.set(i, 0);
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  request_kind_ = Request::Reply;
  request_sent_ms_ = now();
  ++auth_rounds_;
  return true;
}

bool OpenConnectTunnel::handle_auth_response() {
  const Request answered = request_kind_;
  request_kind_ = Request::None;
  if (close_after_) close_link(link_);
  if (status_ >= 300 && status_ < 400 && !location_.empty()) return follow_redirect();
  if (status_ == 401 && www_basic_ && authorization_.empty() && answered == Request::Init) {
    // HTTP Basic authentication in front of the sign-in (X-Support-HTTP-Auth): the profile's user and password, once
    const StringView user = settings().get(keys::kUser).trimmed();
    String password(alloc_), pair(alloc_);
    if (user.empty() || user.contains(':')) [[unlikely]] return fail(TunnelError::Configuration, "the server wants HTTP authentication: the profile needs a user name");
    if (!env_.secrets->secret(secrets::kPassword, &password)) [[unlikely]] return fail(TunnelError::Cancelled, "no password was given");
    const bool ok = pair.append(user) && pair.push_back(':') && pair.append(password.view()) && append_base64(&authorization_, pair.view().bytes());
    for (uint64_t i = 0; i < password.size(); ++i) password.set(i, 0);
    for (uint64_t i = 0; i < pair.size(); ++i) pair.set(i, 0);
    if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    log("the server wants HTTP Basic authentication: sending the user and password");
    return send_init();
  }
  if (status_ == 401 || status_ == 403) [[unlikely]] {
    Line line;
    line << "the server refused the sign-in (" << static_cast<uint64_t>(status_) << " " << StringView(reason_) << ")";
    return fail(TunnelError::Authentication, line.view());
  }
  if (status_ != 200) [[unlikely]] {
    Line line;
    line << "the server answered the sign-in with " << static_cast<uint64_t>(status_) << " " << StringView(reason_);
    return fail(TunnelError::Protocol, line.view());
  }
  const StringView document(body_.view());
  AuthMessage message(alloc_);
  if (!parse_auth_message(document, &message, platform_.view())) [[unlikely]] {
    if (!legacy_tried_ && answered == Request::Init) {
      // As openconnect: a server that does not answer the XML sign-in gets the legacy one (a GET of the page, its forms posted)
      legacy_tried_ = legacy_ = true;
      log("the server does not answer the XML sign-in; trying the legacy sign-in");
      return send_init();
    }
    if (document.contains("<html") || document.contains("<HTML"))
      return fail(TunnelError::Unsupported, "the server offers only an HTML login page for web browsers, not the sign-in forms AnyConnect clients use");
    return fail(TunnelError::Protocol, "the server's sign-in answer is not AnyConnect XML");
  }
  if (message.legacy && !legacy_) {
    legacy_ = true;
    log("the server signs in with the legacy forms");
  }
  if (!message.profile_uri.empty()) {
    Line line;
    line << "the server offers an AnyConnect profile (" << message.profile_uri.view() << "); not downloaded: the connection's settings are used";
    log(line.view());
  }
  if (!message.banner.empty()) {
    Line line;
    line << "banner: " << message.banner.view();
    log(line.view());
  }
  if (message.success()) {
    const StringView token = message.session_token.empty() ? webvpn_.view() : message.session_token.view();
    if (token.empty()) [[unlikely]] return fail(TunnelError::Protocol, "the server signed us in but gave no session cookie");
    if (!cookie_.assign(token)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (!message.message.empty()) {
      Line line;
      line << "signed in: " << message.message.view();
      log(line.view());
    } else {
      log("signed in");
    }
    phase_ = Phase::Connect;
    if (!link_ || !link_->socket || link_->socket->failed() || link_->socket->peer_closed()) {
      if (!open_link(link_, false)) return tunnel_finished(state_) ? false : fail(TunnelError::Unreachable, "could not open a connection to the server");
    }
    return send_connect(*link_);
  }
  if (!message.error.empty()) [[unlikely]] {
    Line line;
    line << "the server refused the sign-in: " << message.error.view();
    return fail(TunnelError::Authentication, line.view());
  }
  if (message.auth_id.view().equals("failure")) [[unlikely]] {
    Line line;
    line << "the server refused the sign-in: " << (message.message.empty() ? StringView("failed") : message.message.view());
    return fail(TunnelError::Authentication, line.view());
  }
  if (message.client_cert_request) {
    if (certificate_pem_.empty() && !cert_fail_) {
      // as openconnect: say there is none, and the server offers the other ways to sign in
      log("the server asks for a client certificate; there is none, so signing in without");
      cert_fail_ = true;
      return send_init();
    }
    return fail(TunnelError::Authentication, "the server refused the client certificate");
  }
  if (message.multiple_cert) [[unlikely]]
    return fail(TunnelError::Unsupported, "the server wants the ASA multiple-certificate sign-in (a machine and a user certificate), which this client does not do");
  // (as openconnect: the scan runs when the answer names its start and wait addresses; once it has run, the answers' host-scan
  // elements are ignored - an ASA keeps sending them - and the sign-in's token stays the one each auth-reply carries)
  if (!scan_done_) {
    if (message.host_scan && !message.host_scan_base_uri.view().trimmed().empty() && !message.host_scan_wait_uri.view().trimmed().empty())
      return start_host_scan(message);
    if (!message.host_scan_token.empty() && !scan_token_.assign(message.host_scan_token.view().trimmed())) [[unlikely]]
      return fail(TunnelError::Internal, "out of memory");
  }
  if (!message.has_auth || (message.fields.count() == 0 && !message.authentication_complete)) [[unlikely]] {
    if (scan_done_ && message.host_scan)
      return fail(TunnelError::Authentication, "the server's policy does not accept this computer: after the host scan it asks for nothing but the scan again");
    return fail(TunnelError::Protocol, "the server's sign-in form has nothing to fill in");
  }
  if (auth_rounds_ >= kMaxAuthRounds) [[unlikely]] return fail(TunnelError::Authentication, "the server keeps asking: giving up");
  if (!message.message.empty()) {
    Line line;
    line << "server: " << message.message.view();
    log(line.view());
  }
  return answer_form(message);
}

// ---------------------------------------------------------------- the Cisco Secure Desktop host scan

bool OpenConnectTunnel::put_cookie(StringView name, StringView value) {
  for (UniquePointer<Cookie>& c : cookies_)
    if (c->name.view().equals(name)) return c->value.assign(value);
  UniquePointer<Cookie> c = UniquePointer<Cookie>::make(alloc_, alloc_);
  if (!c || !c->name.assign(name) || !c->value.assign(value)) [[unlikely]] return false;
  return cookies_.push_back(util::move(c));
}

bool OpenConnectTunnel::server_path(StringView address, String* out) const {
  StringView path = address.trimmed();
  if (path.starts_with("https://")) {
    StringView rest = path.substr(8), authority = rest;
    path = "/";
    const uint64_t slash = rest.find('/');
    if (slash != StringView::npos) {
      authority = rest.first(slash);
      path = rest.substr(slash);
    }
    StringView host = authority, port;
    if (authority.starts_with('[')) {
      const uint64_t close = authority.find(']');
      host = close == StringView::npos ? authority : authority.substr(1, close - 1);
    } else {
      (void)authority.split_once(':', &host, &port);
    }
    if (!host.equals_ignore_case(host_.view())) [[unlikely]] return false;
  }
  if (!path.starts_with('/')) [[unlikely]] return false;
  for (char c : path)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) [[unlikely]] return false;
  return out->assign(path);
}

bool OpenConnectTunnel::request_scan(Request kind, StringView method, StringView path, StringView body, StringView content_type) {
  if (!link_ || !link_->socket || link_->socket->failed() || link_->socket->peer_closed()) {
    if (!open_link(link_, false)) return tunnel_finished(state_) ? false : fail(TunnelError::Unreachable, "could not open a connection to the server");
  }
  if (!queue_request(*link_, method, path, body, content_type)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  request_kind_ = kind;
  request_sent_ms_ = now();
  return true;
}

bool OpenConnectTunnel::start_host_scan(const AuthMessage& message) {
  if (!host_scan_enabled_) [[unlikely]]
    return fail(TunnelError::Unsupported, "the server wants Cisco Secure Desktop's host scan before the sign-in, which the profile turns off (csd = 0)");
  if (!env_.endpoint) [[unlikely]]
    return fail(TunnelError::Unsupported, "the server wants Cisco Secure Desktop's host scan before the sign-in, and nothing here can say what this computer has");
  if (!server_path(message.host_scan_wait_uri.view(), &scan_wait_)) [[unlikely]]
    return fail(TunnelError::Unsupported, "the server's host scan waits on another server");
  if (!scan_form_path_.assign(path_.view()) || !scan_ticket_.assign(message.host_scan_ticket.view().trimmed()) ||
      !scan_token_.assign(message.host_scan_token.view().trimmed()) || !report_token_.assign(scan_token_.view())) [[unlikely]]
    return fail(TunnelError::Internal, "out of memory");
  for (char c : scan_token_.view())
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F || c == ';' || c == ',') [[unlikely]]
      return fail(TunnelError::Protocol, "the server's host scan token cannot be sent as a cookie");
  scan_polls_ = 0;
  // (openconnect's handle_auth_form drops every cookie before the scan; the sdesktop cookie is the one the scan adds)
  cookies_.clear();
  log("the server wants Cisco Secure Desktop's host scan: answering it with this computer's real state (no Cisco scanner is run)");
  if (scan_ticket_.empty()) {
    if (scan_token_.empty()) [[unlikely]] return fail(TunnelError::Protocol, "the server's host scan gives neither a token nor a ticket");
    return request_scan(Request::ScanData, "GET", "/CACHE/sdesktop/data.xml", StringView(), StringView());
  }
  // (the ticket is traded for the report's token, as csd-post.sh does; stub=0, as openconnect passes the scanner)
  String target(alloc_);
  if (!target.assign("/+CSCOE+/sdesktop/token.xml?ticket=") || !append_form_encoded(&target, scan_ticket_.view()) || !target.append("&stub=0")) [[unlikely]]
    return fail(TunnelError::Internal, "out of memory");
  return request_scan(Request::ScanToken, "GET", target.view(), StringView(), StringView());
}

bool OpenConnectTunnel::send_host_scan_report() {
  HostScanData data(alloc_);
  if (status_ == 404) {
    log("the server has no host scan list (data.xml): reporting the system alone");
  } else if (status_ != 200) [[unlikely]] {
    Line line;
    line << "the server answered the request for its host scan list with " << static_cast<uint64_t>(status_) << " " << StringView(reason_);
    return fail(TunnelError::Protocol, line.view());
  } else if (!parse_host_scan_data(StringView(body_.view()), &data)) [[unlikely]] {
    return fail(TunnelError::Protocol, "the server's host scan list (data.xml) is not one");
  }
  HostScanReportOptions options;
  options.mac_addresses = host_scan_mac_;
  options.now = env_.wall_seconds();
  HostScanReportStats stats;
  String report(alloc_);
  if (!build_host_scan_report(*env_.endpoint, data, options, &report, &stats)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  Line line;
  line << "host scan report: " << env_.endpoint->system_name() << " " << env_.endpoint->architecture() << ", " << static_cast<uint64_t>(stats.files)
       << " files, " << static_cast<uint64_t>(stats.registry) << " registry entries and " << static_cast<uint64_t>(stats.processes)
       << " programs checked (" << static_cast<uint64_t>(stats.present) << " present), no security products";
  if (stats.unanswered) line << "; " << static_cast<uint64_t>(stats.unanswered) << " checks not answered";
  line << (host_scan_mac_ ? "; MAC addresses included" : "; MAC addresses left out");
  log(line.view());
  if (!put_cookie("sdesktop", report_token_.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return request_scan(Request::ScanReport, "POST", "/+CSCOE+/sdesktop/scan.xml?reusebrowser=1", report.view(), "text/xml");
}

bool OpenConnectTunnel::handle_scan_response() {
  const Request answered = request_kind_;
  request_kind_ = Request::None;
  if (close_after_) close_link(link_);
  const StringView body(body_.view());
  switch (answered) {
    case Request::ScanToken:
      if (status_ != 200 || !parse_host_scan_token(body, &report_token_)) [[unlikely]]
        return fail(TunnelError::Protocol, "the server gave no host scan token (token.xml)");
      // (a sign-in that gave only a ticket: token.xml's token is the one there is)
      if (scan_token_.empty() && !scan_token_.assign(report_token_.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
      return request_scan(Request::ScanData, "GET", "/CACHE/sdesktop/data.xml", StringView(), StringView());
    case Request::ScanData:
      return send_host_scan_report();
    case Request::ScanReport: {
      if (status_ != 200) [[unlikely]] {
        Line line;
        line << "the server answered the host scan report with " << static_cast<uint64_t>(status_) << " " << StringView(reason_);
        return fail(status_ == 401 || status_ == 403 ? TunnelError::Authentication : TunnelError::Protocol, line.view());
      }
      String status(alloc_);
      const int result = parse_host_scan_status(body, &status);
      if (result == 0) [[unlikely]] {
        Line line;
        line << "the server refused the host scan report: " << status.view();
        return fail(TunnelError::Authentication, line.view());
      }
      log(result > 0 ? "the server took the host scan report" : "the server's answer to the host scan report has no status; waiting for its decision");
      if (!put_cookie("sdesktop", scan_token_.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
      return request_scan(Request::ScanWait, "GET", scan_wait_.view(), StringView(), StringView());
    }
    case Request::ScanWait: {
      // (openconnect asks for the wait page without following redirects: a redirect ends the wait - an ASA sends Location: / with
      // the sdesktop cookie once it has weighed the report)
      const bool redirected = status_ >= 300 && status_ < 400 && !location_.empty();
      if (!redirected) {
        if (status_ != 200) [[unlikely]] {
          Line line;
          line << "the server answered the host scan's wait page with " << static_cast<uint64_t>(status_) << " " << StringView(reason_);
          return fail(status_ == 401 || status_ == 403 ? TunnelError::Authentication : TunnelError::Protocol, line.view());
        }
        const HostScanWait answer = host_scan_wait_answer(body);
        if (answer == HostScanWait::Unknown) [[unlikely]]
          return fail(TunnelError::Protocol, "the host scan's wait page is neither XML nor a page that refreshes itself");
        if (answer == HostScanWait::Refresh) {   // (still weighing the report)
          if (++scan_polls_ > kMaxHostScanPolls) [[unlikely]] return fail(TunnelError::Timeout, "the server did not finish weighing the host scan report");
          scan_wait_at_ms_ = now() + kHostScanPollMs;
          return true;
        }
      }
      scan_done_ = true;
      if (!path_.assign(scan_form_path_.view())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
      log("host scan done: signing in again");
      return send_init();
    }
    default:
      return fail(TunnelError::Internal, "an answer to no request");
  }
}

// ---------------------------------------------------------------- CONNECT

bool OpenConnectTunnel::send_connect(Link& link) {
  if (!env_.random->fill(ByteView(master_secret_))) [[unlikely]] return fail(TunnelError::Internal, "no random numbers");
  if (!queue_request(link, "CONNECT", "/CSCOSSLC/tunnel", StringView())) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  String& r = request_;
  r.clear();
  uint64_t mtu = settings().get_uint(keys::kMtu, 0, 9000);
  if (mtu < 576) mtu = env_.server_address.v6 ? 1386 : 1406;
  bool ok = r.append("X-CSTP-Version: 1\r\nX-CSTP-Hostname: theorycraft\r\nX-CSTP-Base-MTU: 1500\r\nX-CSTP-MTU: ") && r.append_uint(mtu) &&
            r.append("\r\nX-CSTP-Address-Type: IPv6,IPv4\r\nX-CSTP-Full-IPv6-Capability: true\r\n");
  if (offer_) ok = ok && r.append("X-CSTP-Accept-Encoding: ") && append_accept_encoding(&r, offer_) && r.append("\r\n");
  // (a reconnect asks for the addresses it had)
  if (ever_up_ && params_.has_ipv4) {
    char text[24];
    IpPrefix host;
    host.address = IpAddress(addresses_.ipv4);
    host.length = 32;
    const uint32_t n = format_prefix(host, ArrayView<char>(text, sizeof text));
    ok = ok && n > 3 && r.append("X-CSTP-Address: ") && r.append(StringView(text, n - 3)) && r.append("\r\n");   // (without "/32")
  }
  if (ever_up_ && params_.has_ipv6) {
    char text[48];
    const uint32_t n = format_ipv6(addresses_.ipv6, ArrayView<char>(text, sizeof text));
    ok = ok && r.append("X-CSTP-Address: ") && r.append(StringView(text, n)) && r.append("\r\n");
  }
  if (dtls_enabled_) {
    ok = ok && r.append("X-DTLS-Master-Secret: ") && append_hex(&r, ConstByteView(master_secret_)) && r.append("\r\nX-DTLS-CipherSuite: ");
    if (hooks_.export_keying_material) ok = ok && r.append("PSK-NEGOTIATE:");
    ok = ok && r.append("AES256-SHA:AES128-SHA\r\nX-DTLS12-CipherSuite: ECDHE-RSA-AES256-GCM-SHA384:ECDHE-RSA-AES128-GCM-SHA256:"
                        "AES256-GCM-SHA384:AES128-GCM-SHA256:AES256-SHA256:AES128-SHA256:AES256-SHA:AES128-SHA\r\n");
    const uint8_t dtls_offer = offer_ & ~kOfferDeflate;
    if (dtls_offer) ok = ok && r.append("X-DTLS-Accept-Encoding: ") && append_accept_encoding(&r, dtls_offer) && r.append("\r\n");
  }
  ok = ok && r.append("\r\n") && link.out.append(r.view().bytes());
  for (uint64_t i = 0; i < r.size(); ++i) r.set(i, 0);
  r.clear();
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  requested_mtu_ = static_cast<uint32_t>(mtu);
  return true;
}

void OpenConnectTunnel::log_thunk(void* context, StringView line) { static_cast<OpenConnectTunnel*>(context)->log(line); }

bool OpenConnectTunnel::handle_connect_response(UniquePointer<Link>& holder, bool rekey) {
  Link& link = *holder;
  if (head_.status != 200) [[unlikely]] {
    Line line;
    if (head_.status == 401 || head_.status == 403) {
      line << "the server no longer accepts the session (" << static_cast<uint64_t>(head_.status) << " " << head_.reason << ")";
      return fail(TunnelError::Authentication, line.view());
    }
    line << "the server refused the tunnel: " << static_cast<uint64_t>(head_.status) << " " << head_.reason;
    return fail(TunnelError::Protocol, line.view());
  }
  CstpParameters p;
  for (uint32_t i = 0; i < head_.header_count; ++i) apply_connect_header(head_.headers[i].name, head_.headers[i].value, &p, &log_thunk, this);
  finish_connect_parameters(&p);
  link.in.consume(response_length_);
  auto offered = [](Compression c, uint8_t offer) {
    const uint8_t bit = c == Compression::Deflate ? kOfferDeflate : c == Compression::Lzs ? kOfferLzs : c == Compression::Lz4 ? kOfferLz4 : 0;
    return c == Compression::None || (offer & bit) != 0;
  };
  if (p.unknown_encoding || !offered(p.compression, offer_)) [[unlikely]]
    return fail(TunnelError::Protocol, "the server compresses with an encoding that was not offered");
  if (!p.has_ipv4 && !p.has_ipv6) [[unlikely]] return fail(TunnelError::Protocol, "the server gave this end no address");
  if (p.has_session_remaining && p.session_timeout_remaining == 0) [[unlikely]]
    return fail(TunnelError::Authentication, "the server's session has no time left; sign in again");
  if (p.dtls && !offered(p.dtls_compression, offer_ & ~kOfferDeflate)) [[unlikely]] {
    log("DTLS: the server compresses with an encoding that was not offered; using CSTP");
    p.dtls = false;
  } else if (p.unknown_dtls_encoding) [[unlikely]] {
    log("DTLS: the server compresses with an encoding not known here; using CSTP");
  }
  params_ = p;
  if (rekey) {
    close_link(link_);
    link_ = util::move(holder);
  }
  cstp_compression_ = params_.compression;
  dtls_compression_ = params_.dtls ? params_.dtls_compression : Compression::None;
  deflate_.reset();
  came_up(!ever_up_);
  return true;
}

void OpenConnectTunnel::came_up(bool first) {
  const uint64_t t = now();
  addresses_ = params_.addresses;
  uint32_t mtu = params_.mtu ? params_.mtu : requested_mtu_;
  if (dtls_enabled_ && params_.dtls && params_.dtls_mtu && params_.dtls_mtu < mtu) mtu = params_.dtls_mtu;
  if (mtu < 576) mtu = 576;
  if (mtu > kMaxInnerPacket) mtu = kMaxInnerPacket;
  addresses_.mtu = static_cast<uint16_t>(mtu);
  if (!params_.has_ipv4) addresses_.ipv4 = kAnyAddress;
  if (!params_.has_ipv6) addresses_.ipv6 = kIpv6Any;
  if (first) {
    ever_up_ = true;
    state_ = TunnelState::Up;
  } else {
    ++stats_.rekeys;
  }
  stats_.handshake_ms = t;
  phase_ = Phase::Up;
  last_rx_ms_ = last_tx_ms_ = t;
  dpd_sent_ms_ = 0;
  rekey_at_ms_ = params_.rekey_time && params_.rekey_method != RekeyMethod::None ? t + uint64_t{params_.rekey_time} * 1000 : 0;
  if (params_.rekey_method == RekeyMethod::Ssl && first)
    log("the server rekeys by TLS renegotiation, which this TLS does not do: a new tunnel is made instead");
  Line line;
  line << (first ? "tunnel up:" : "tunnel renewed:");
  if (params_.has_ipv4) line << " " << IpAddress(addresses_.ipv4) << "/" << static_cast<uint64_t>(addresses_.ipv4_prefix);
  if (params_.has_ipv6) line << " " << IpAddress(addresses_.ipv6) << "/" << static_cast<uint64_t>(addresses_.ipv6_prefix);
  line << ", MTU " << static_cast<uint64_t>(addresses_.mtu) << ", " << static_cast<uint64_t>(addresses_.route_count) << " routes, "
       << static_cast<uint64_t>(addresses_.excluded_count) << " excluded, " << static_cast<uint64_t>(addresses_.dns_count) << " DNS servers";
  if (addresses_.default_route) line << ", all traffic";
  if (params_.dpd) line << ", DPD " << uint64_t{params_.dpd} << " s";
  if (params_.keepalive) line << ", keepalive " << uint64_t{params_.keepalive} << " s";
  if (rekey_at_ms_) line << ", rekey every " << uint64_t{params_.rekey_time} << " s";
  if (cstp_compression_ != Compression::None) line << ", " << compression_name(cstp_compression_);
  if (dtls_compression_ != Compression::None) line << ", DTLS " << compression_name(dtls_compression_);
  log(line.view());
  if (params_.local_lan) log("the server allows local network access");
  if (params_.client_bypass && params_.has_ipv4 != params_.has_ipv6)
    log(params_.has_ipv4 ? "IPv6 goes around the tunnel (the server's client bypass)" : "IPv4 goes around the tunnel (the server's client bypass)");
  if (params_.has_session_remaining) {
    Line s;
    s << "the session has " << uint64_t{params_.session_timeout_remaining} << " s left";
    log(s.view());
  }
  if (params_.post_auth_xml) log("the server sent post-sign-in XML (its profile manifest); not followed");
  if (params_.session_timeout) {
    Line s;
    s << "the server ends the session after " << uint64_t{params_.session_timeout} << " s";
    log(s.view());
  }
  close_dtls();
  dtls_retry_ms_ = 0;
  if (dtls_enabled_ && params_.dtls) start_dtls();
  update_description();
}

// ---------------------------------------------------------------- CSTP

bool OpenConnectTunnel::cstp_ready(uint64_t payload) const {
  return link_ && link_->ready && phase_ != Phase::Reconnect && phase_ != Phase::Done && payload <= 0xFFFF && link_->out.size() <= kMaxQueued;
}

bool OpenConnectTunnel::cstp_send(uint8_t type, ConstByteView payload) {
  if (!cstp_ready(payload.size())) return false;
  uint8_t header[kCstpHeader];
  write_cstp_header(type, static_cast<uint16_t>(payload.size()), header);
  if (!link_->out.append(ConstByteView(header)) || !link_->out.append(payload)) [[unlikely]] return false;
  for (uint32_t n; link_->out.size() && (n = link_->socket->send(link_->out.view())) > 0;) link_->out.consume(n);
  last_tx_ms_ = now();
  return true;
}

void OpenConnectTunnel::deliver_inner(ConstByteView packet) {
  uint8_t first = 0;
  if (!packet.try_get(0, &first) || ((first >> 4) != 4 && (first >> 4) != 6) || packet.size() > kMaxInnerPacket) [[unlikely]] {
    ++stats_.packets_dropped;
    return;
  }
  ++stats_.packets_received;
  stats_.bytes_received += packet.size();
  env_.sink->deliver(packet);
}

void OpenConnectTunnel::handle_cstp(uint8_t type, ConstByteView payload) {
  last_rx_ms_ = now();
  dpd_sent_ms_ = 0;
  switch (type) {
    case kCstpData:
      deliver_inner(payload);
      return;
    case kCstpCompressed:
      if (cstp_compression_ == Compression::Deflate) {
        if (!deflate_.decompress(payload, &inflated_, kMaxInnerPacket)) [[unlikely]] {
          ++stats_.packets_dropped;
          start_reconnect("a compressed packet did not decompress (the stream is lost)");
          return;
        }
      } else if (cstp_compression_ == Compression::None || !PacketCompressor::decompress(cstp_compression_, payload, &inflated_, kMaxInnerPacket)) [[unlikely]] {
        // (LZS and LZ4 packets stand alone: a bad one is dropped and the next one is fine)
        ++stats_.packets_dropped;
        return;
      }
      deliver_inner(inflated_.view());
      return;
    case kCstpDpdRequest:
      (void)cstp_send(kCstpDpdResponse, payload);
      return;
    case kCstpDpdResponse:
    case kCstpKeepalive:
      return;
    case kCstpDisconnect:
    case kCstpTerminate: {
      Line line;
      line << (type == kCstpTerminate ? "the server ended the session" : "the server disconnected");
      ConstByteView reason = payload;
      uint8_t code = 0;
      if (reason.try_get(0, &code) && code == 0xB0) reason = reason.subview(1);
      if (!reason.empty()) line << ": " << StringView(reason);
      log(line.view());
      close_everything();
      wipe_secrets();
      state_ = TunnelState::Closed;
      phase_ = Phase::Done;
      return;
    }
    default: {
      Line line;
      line << "ignoring a CSTP packet of unknown type " << uint64_t{type};
      log(line.view());
      return;
    }
  }
}

void OpenConnectTunnel::serve_cstp() {
  if (!link_) return;
  TunnelError e = TunnelError::None;
  const char* why = "";
  if (!pump(link_, false, &e, &why)) {
    if (!tunnel_finished(state_)) start_reconnect(why);
    return;
  }
  while (link_ && phase_ == Phase::Up) {
    uint8_t type = 0;
    ConstByteView payload;
    uint64_t total = 0;
    const int r = read_cstp_packet(link_->in.view(), &type, &payload, &total);
    if (r == 0) break;
    if (r < 0) [[unlikely]] {
      start_reconnect("the server sent something that is not CSTP");
      return;
    }
    // (copied out: handling a packet may close the link it came on)
    packet_.clear();
    if (!packet_.append(payload)) [[unlikely]] {
      start_reconnect("out of memory");
      return;
    }
    link_->in.consume(total);
    handle_cstp(type, packet_.view());
  }
  if (link_ && phase_ == Phase::Up && link_->socket->peer_closed() && link_->in.size() == 0) start_reconnect("the server closed the connection");
}

void OpenConnectTunnel::start_reconnect(const char* why) {
  if (phase_ == Phase::Closing || phase_ == Phase::Done || tunnel_finished(state_)) return;
  Line line;
  line << "connection lost (" << why << "); connecting again with the session cookie";
  log(line.view());
  close_link(link_);
  close_link(next_);
  cstp_compression_ = Compression::None;
  deflate_.reset();
  const uint64_t t = now();
  uint64_t window = params_.disconnected_timeout ? uint64_t{params_.disconnected_timeout} : 60;
  window = window < 10 ? 10 : window > 300 ? 300 : window;
  reconnect_deadline_ms_ = t + window * 1000;
  reconnect_retry_ms_ = t;
  phase_ = Phase::Reconnect;
}

void OpenConnectTunnel::run_timers() {
  const uint64_t t = now();
  if (phase_ != Phase::Up) return;
  if (params_.dpd) {
    const uint64_t dpd = uint64_t{params_.dpd} * 1000;
    if (dpd_sent_ms_ == 0 && t - last_rx_ms_ >= dpd) {
      (void)cstp_send(kCstpDpdRequest, ConstByteView());
      dpd_sent_ms_ = t;
    } else if (dpd_sent_ms_ != 0 && t - dpd_sent_ms_ >= dpd) {
      start_reconnect("dead peer detection: the server stopped answering");
      return;
    }
  }
  if (params_.keepalive && t - last_tx_ms_ >= uint64_t{params_.keepalive} * 1000) (void)cstp_send(kCstpKeepalive, ConstByteView());
  // Rekey: a new tunnel with the cookie, made while the old one carries the packets
  if (rekey_at_ms_ && t >= rekey_at_ms_ && !next_) {
    rekey_at_ms_ = 0;
    log("rekey: making a new tunnel");
    if (!open_link(next_, false)) {
      if (tunnel_finished(state_)) return;
      close_link(next_);
      rekey_at_ms_ = t + 60000;
    } else if (!send_connect(*next_)) {
      return;
    } else {
      next_kind_ = Request::Connect;
      next_sent_ms_ = t;
    }
  }
  if (next_ && next_kind_ == Request::Connect) {
    TunnelError e = TunnelError::None;
    const char* why = "";
    bool failed = !pump(next_, false, &e, &why);
    if (tunnel_finished(state_)) return;
    if (!failed) {
      const int r = take_response(*next_, true);
      if (r > 0) {
        next_kind_ = Request::None;
        (void)handle_connect_response(next_, true);
        return;
      }
      failed = r < 0 || t - next_sent_ms_ > kRequestTimeoutMs;
      if (r < 0) why = "malformed answer";
      else if (failed) why = "no answer";
    }
    if (failed) {
      Line line;
      line << "rekey failed (" << why << "); trying again in a minute";
      log(line.view());
      close_link(next_);
      next_kind_ = Request::None;
      rekey_at_ms_ = t + 60000;
    }
  }
}

void OpenConnectTunnel::serve_reconnect() {
  const uint64_t t = now();
  if (t >= reconnect_deadline_ms_) {
    (void)fail(TunnelError::Timeout, "the server stopped answering and could not be reached again");
    return;
  }
  if (!link_) {
    if (t < reconnect_retry_ms_) return;
    reconnect_retry_ms_ = t + 2000;
    if (!open_link(link_, false)) {
      if (!tunnel_finished(state_)) close_link(link_);
      return;
    }
    if (!send_connect(*link_)) return;
    request_sent_ms_ = t;
    return;
  }
  TunnelError e = TunnelError::None;
  const char* why = "";
  if (!pump(link_, false, &e, &why)) {
    if (tunnel_finished(state_)) return;
    close_link(link_);
    return;
  }
  const int r = take_response(*link_, true);
  if (r < 0 || (r == 0 && t - request_sent_ms_ > kRequestTimeoutMs)) {
    close_link(link_);
    return;
  }
  if (r > 0) (void)handle_connect_response(link_, false);
}

// ---------------------------------------------------------------- DTLS

void OpenConnectTunnel::start_dtls() {
  close_dtls();
  DtlsClient::Config c;
  const StringView cipher(params_.dtls_cipher);
  if (cipher.equals_ignore_case("PSK-NEGOTIATE")) {
    if (!hooks_.export_keying_material || !link_ || !link_->tls) {
      log("DTLS: the server chose PSK-NEGOTIATE, which needs the TLS keying-material exporter; using CSTP");
      return;
    }
    c.mode = DtlsClient::Mode::Psk;
    c.version = DtlsClient::kDtls12;
    if (!hooks_.export_keying_material(hooks_.context, *link_->tls, "EXPORTER-openconnect-psk", ByteView(c.psk))) [[unlikely]] {
      log("DTLS: the TLS connection could not export the PSK; using CSTP");
      return;
    }
    if (params_.app_id_length) {
      for (uint32_t i = 0; i < params_.app_id_length; ++i) c.session_id[i] = params_.app_id[i];
      c.session_id_length = params_.app_id_length;
    } else {
      for (uint32_t i = 0; i < 32; ++i) c.session_id[i] = params_.session_id[i];
      c.session_id_length = params_.has_session_id ? 32 : 0;
    }
  } else {
    const DtlsSuiteInfo* suite = find_dtls_suite(cipher);
    if (!suite || suite->psk || !params_.has_session_id || (!params_.dtls12 && !suite->dtls09)) {
      Line line;
      line << "DTLS: the server chose " << cipher << ", which this client cannot use; using CSTP";
      log(line.view());
      return;
    }
    c.mode = DtlsClient::Mode::Resume;
    c.version = params_.dtls12 ? DtlsClient::kDtls12 : DtlsClient::kDtls09;
    c.suite = suite->id;
    for (uint32_t i = 0; i < 48; ++i) c.master_secret[i] = master_secret_[i];
    for (uint32_t i = 0; i < 32; ++i) c.session_id[i] = params_.session_id[i];
    c.session_id_length = 32;
  }
  udp_ = env_.transport->udp_open_families(0, env_.server_address.v6 ? IpFamilies::V6 : IpFamilies::V4);
  if (!udp_) udp_ = env_.transport->udp_open(0);
  dtls_ = UniquePointer<DtlsClient>::make(alloc_, *env_.random, *this, alloc_);
  const uint64_t t = now();
  dtls_started_ms_ = t;
  if (!udp_ || !dtls_ || !dtls_->start(c, t)) {
    wipe_bytes(ByteView(c.master_secret));
    wipe_bytes(ByteView(c.psk));
    dtls_failed(dtls_ ? dtls_->failure() : "no UDP socket");
    return;
  }
  wipe_bytes(ByteView(c.master_secret));
  wipe_bytes(ByteView(c.psk));
}

void OpenConnectTunnel::dtls_failed(const char* why) {
  Line line;
  line << "DTLS: " << why << "; packets go over CSTP";
  log(line.view());
  close_dtls();
  dtls_retry_ms_ = now() + kDtlsRetryMs;
  update_description();
}

bool OpenConnectTunnel::send_datagram(ConstByteView datagram) {
  if (!udp_) return false;
  dtls_last_tx_ms_ = now();
  return udp_->send_to_ip(env_.server_address, params_.dtls_port, datagram);
}

bool OpenConnectTunnel::dtls_send(uint8_t type, ConstByteView payload) {
  if (!dtls_up_ || !dtls_) return false;
  dtls_datagram_.clear();
  if (!dtls_datagram_.put8(type) || !dtls_datagram_.append(payload)) [[unlikely]] return false;
  return dtls_->send_application(dtls_datagram_.view());
}

void OpenConnectTunnel::deliver(ConstByteView data) {
  uint8_t type = 0;
  if (!data.try_get(0, &type)) return;
  dtls_last_rx_ms_ = now();
  dtls_dpd_sent_ms_ = 0;
  const ConstByteView payload = data.subview(1);
  switch (type) {
    case kCstpData:
      deliver_inner(payload);
      return;
    case kCstpDpdRequest:
      (void)dtls_send(kCstpDpdResponse, payload);
      return;
    case kCstpDpdResponse:
    case kCstpKeepalive:
      return;
    case kCstpDisconnect:
    case kCstpTerminate:
      dtls_server_bye_ = true;   // (handled after the DTLS client returns: it is still on the stack)
      return;
    case kCstpCompressed:
      if (dtls_compression_ == Compression::None || !PacketCompressor::decompress(dtls_compression_, payload, &inflated_, kMaxInnerPacket)) [[unlikely]] {
        ++stats_.packets_dropped;
        return;
      }
      deliver_inner(inflated_.view());
      return;
    default:
      ++stats_.packets_dropped;
      return;
  }
}

void OpenConnectTunnel::serve_dtls() {
  const uint64_t t = now();
  if (!dtls_ || !udp_) {
    if (dtls_enabled_ && params_.dtls && dtls_retry_ms_ && t >= dtls_retry_ms_ && phase_ == Phase::Up) {
      dtls_retry_ms_ = 0;
      log("DTLS: trying again");
      start_dtls();
    }
    return;
  }
  uint8_t buffer[2048];
  IpAddress from;
  uint16_t port = 0;
  uint32_t n = 0;
  while (dtls_ && udp_ && udp_->receive_from_ip(ByteView(buffer), &from, &port, &n)) {
    if (from != env_.server_address || port != params_.dtls_port) continue;
    dtls_->receive(ConstByteView(buffer, n), t);
    if (dtls_server_bye_) {
      dtls_server_bye_ = false;
      handle_cstp(kCstpDisconnect, ConstByteView());
      return;
    }
  }
  if (!dtls_) return;
  dtls_->tick(t);
  switch (dtls_->state()) {
    case DtlsClient::State::Failed:
      dtls_failed(dtls_->failure());
      return;
    case DtlsClient::State::Closed:
      dtls_failed("the server closed the DTLS session");
      return;
    case DtlsClient::State::Handshaking:
      if (t - dtls_started_ms_ > kDtlsAttemptMs) dtls_failed("the handshake timed out");
      return;
    case DtlsClient::State::Idle:
      return;
    case DtlsClient::State::Established:
      break;
  }
  if (!dtls_up_) {
    dtls_up_ = true;
    dtls_last_rx_ms_ = dtls_last_tx_ms_ = t;
    dtls_dpd_sent_ms_ = 0;
    dtls_rekey_at_ms_ = params_.dtls_rekey_time && params_.dtls_rekey_method != RekeyMethod::None ? t + uint64_t{params_.dtls_rekey_time} * 1000 : 0;
    Line line;
    line << "DTLS up: " << (dtls_->version() == DtlsClient::kDtls09 ? "DTLS 0.9 " : "DTLS 1.2 ") << dtls_->suite()->name
         << (dtls_->extended_master_secret() ? ", extended master secret" : "");
    log(line.view());
    update_description();
  }
  const uint64_t dpd = uint64_t{params_.dtls_dpd ? params_.dtls_dpd : params_.dpd} * 1000;
  if (dpd) {
    if (dtls_dpd_sent_ms_ == 0 && t - dtls_last_rx_ms_ >= dpd) {
      (void)dtls_send(kCstpDpdRequest, ConstByteView());
      dtls_dpd_sent_ms_ = t;
    } else if (dtls_dpd_sent_ms_ != 0 && t - dtls_dpd_sent_ms_ >= dpd) {
      dtls_failed("dead peer detection: no answer over DTLS");
      return;
    }
  }
  const uint64_t keepalive = uint64_t{params_.dtls_keepalive} * 1000;
  if (keepalive && t - dtls_last_tx_ms_ >= keepalive) (void)dtls_send(kCstpKeepalive, ConstByteView());
  if (dtls_rekey_at_ms_ && t >= dtls_rekey_at_ms_) {
    log("DTLS rekey: a new handshake");
    ++stats_.rekeys;
    start_dtls();
  }
}

// ---------------------------------------------------------------- the tunnel's calls

bool OpenConnectTunnel::send_packet(ConstByteView packet) {
  if (state_ != TunnelState::Up || packet.empty() || packet.size() > addresses_.mtu) {
    ++stats_.packets_dropped;
    return false;
  }
  bool sent = false;
  if (dtls_up_) {
    if (dtls_compression_ != Compression::None && compressor_.compress(dtls_compression_, packet, &send_buffer_))
      sent = dtls_send(kCstpCompressed, send_buffer_.view());
    else
      sent = dtls_send(kCstpData, packet);
  }
  if (!sent && phase_ == Phase::Up && cstp_ready(packet.size())) {
    if (cstp_compression_ == Compression::Deflate && deflate_.compress(packet, &send_buffer_) && send_buffer_.size() < packet.size()) {
      // (committed only now that it goes: the server's inflater must see every packet the stream counts)
      deflate_.commit(packet, &send_buffer_);
      sent = cstp_send(kCstpCompressed, send_buffer_.view());
      if (!sent) [[unlikely]] start_reconnect("out of memory (the compressed stream is lost)");
    } else if (cstp_compression_ != Compression::None && cstp_compression_ != Compression::Deflate &&
               compressor_.compress(cstp_compression_, packet, &send_buffer_)) {
      sent = cstp_send(kCstpCompressed, send_buffer_.view());
    } else {
      sent = cstp_send(kCstpData, packet);
    }
  }
  if (!sent) {
    ++stats_.packets_dropped;
    return false;
  }
  ++stats_.packets_sent;
  stats_.bytes_sent += packet.size();
  return true;
}

void OpenConnectTunnel::poll() {
  if (tunnel_finished(state_) || phase_ == Phase::Idle) return;
  TunnelError e = TunnelError::None;
  const char* why = "";
  const uint64_t t = now();
  switch (phase_) {
    case Phase::Auth: {
      if (scan_wait_at_ms_) {   // (the host scan's wait page: looked at again once a second)
        if (t < scan_wait_at_ms_) return;
        scan_wait_at_ms_ = 0;
        (void)request_scan(Request::ScanWait, "GET", scan_wait_.view(), StringView(), StringView());
        return;
      }
      if (!link_) return;
      if (!pump(link_, true, &e, &why)) return;
      if (!link_) return;
      const int r = take_response(*link_, false);
      if (r < 0) [[unlikely]] {
        (void)fail(TunnelError::Protocol, "the server's answer is not HTTP");
        return;
      }
      if (r > 0) {
        const bool scan = request_kind_ == Request::ScanToken || request_kind_ == Request::ScanData || request_kind_ == Request::ScanReport ||
                          request_kind_ == Request::ScanWait;
        (void)(scan ? handle_scan_response() : handle_auth_response());
        return;
      }
      if (link_->socket->peer_closed() && link_->in.size() == 0) {
        (void)fail(TunnelError::Protocol, "the server closed the connection without answering");
        return;
      }
      if (t - request_sent_ms_ > kRequestTimeoutMs + 30000) (void)fail(TunnelError::Timeout, "the server did not answer the sign-in");
      return;
    }
    case Phase::Connect: {
      if (!link_ || !pump(link_, true, &e, &why) || !link_) return;
      const int r = take_response(*link_, true);
      if (r < 0) [[unlikely]] {
        (void)fail(TunnelError::Protocol, "the server's answer to CONNECT is not HTTP");
        return;
      }
      if (r > 0) {
        if (!handle_connect_response(link_, false)) return;
        serve_cstp();   // (packets may have come right behind the head)
        return;
      }
      if (link_->socket->peer_closed()) {
        (void)fail(TunnelError::Protocol, "the server closed the connection instead of opening the tunnel");
        return;
      }
      if (t - request_sent_ms_ > kRequestTimeoutMs + 30000) (void)fail(TunnelError::Timeout, "the server did not open the tunnel");
      return;
    }
    case Phase::Up:
      serve_cstp();
      if (phase_ == Phase::Up) serve_dtls();
      if (phase_ == Phase::Up) run_timers();
      return;
    case Phase::Reconnect:
      serve_dtls();   // (DTLS may still carry packets while the TLS connection is made again)
      if (phase_ == Phase::Reconnect) serve_reconnect();
      return;
    case Phase::Closing: {
      if (link_ && !pump(link_, false, &e, &why)) close_link(link_);
      bool done = t >= logout_deadline_ms_;
      if (next_) {
        if (!pump(next_, false, &e, &why)) {
          done = true;
        } else {
          const int r = take_response(*next_, false);
          if (r != 0) {
            Line line;
            if (r > 0) line << "logged out (" << static_cast<uint64_t>(status_) << " " << StringView(reason_) << ")";
            else line << "the logout answer was not HTTP";
            log(line.view());
            done = true;
          }
        }
      } else {
        done = done || !link_ || link_->out.size() == 0;
      }
      if (done) {
        close_everything();
        wipe_secrets();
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

void OpenConnectTunnel::stop() {
  if (tunnel_finished(state_) || phase_ == Phase::Closing) return;
  const bool had_session = !cookie_.empty() && (phase_ == Phase::Up || phase_ == Phase::Reconnect);
  if (!had_session) {
    close_everything();
    wipe_secrets();
    state_ = TunnelState::Closed;
    phase_ = Phase::Done;
    return;
  }
  state_ = TunnelState::Closing;
  static constexpr char kBye[] = "\xB0" "Client requested disconnect";
  (void)cstp_send(kCstpDisconnect, StringView(kBye).bytes());
  close_dtls();
  phase_ = Phase::Closing;
  logout_deadline_ms_ = now() + kLogoutTimeoutMs;
  // The logout ends the session on the server for good (the cookie cannot be used again)
  String xml(alloc_);
  legacy_ = false;   // (the logout is the XML one, as openconnect sends it, whichever sign-in was used)
  if (open_link(next_, false) && build_logout(cookie_.view(), &xml) && queue_request(*next_, "POST", path_.view(), xml.view())) {
    next_kind_ = Request::Logout;
  } else {
    close_link(next_);
  }
}

UniquePointer<IVpnTunnel> make_openconnect_tunnel(const TunnelEnvironment& env, const OpenConnectTlsHooks& hooks) {
  if (!env.allocator) return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>::make_as<OpenConnectTunnel>(*env.allocator, env, hooks);
}

UniquePointer<IVpnTunnel> make_openconnect_tunnel(const TunnelEnvironment& env) {
  return make_openconnect_tunnel(env, default_openconnect_tls_hooks());
}

}  // namespace network::vpn
