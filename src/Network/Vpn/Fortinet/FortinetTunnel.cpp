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

// The FortiGate SSL VPN client (see Fortinet.hpp for the protocol): the HTTPS sign-in, the configuration, and PPP in Fortinet's framing over
// DTLS or TLS.
#include "Crypto/Crypto.hpp"
#include "Crypto/X509.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Network/Vpn/Fortinet/Fortinet.hpp"
#include "Network/Vpn/Fortinet/FortinetProtocol.hpp"
#include "Network/Vpn/OpenConnect/AnyConnectDtls.hpp"
#include "Network/Vpn/OpenConnect/AnyConnectProtocol.hpp"
#include "Network/Vpn/Ppp/LogLine.hpp"
#include "Network/Vpn/Ppp/PppEngine.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "ObjectContainer/List.hpp"
#include "Presentation/Xml.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

using namespace fortinet;
using anyconnect::DtlsClient;
using ppp::LogLine;

namespace {

constexpr const char* kDefaultUserAgent = "Mozilla/5.0 SV1";
constexpr uint64_t kMaxBody = 1024 * 1024;              // a sign-in page or configuration larger than this is not one
constexpr uint64_t kMaxQueued = 512 * 1024;             // tunnel bytes waiting for TCP room before data frames are dropped
constexpr uint64_t kRequestTimeoutMs = 30000;
constexpr uint64_t kDtlsAttemptMs = 10000;              // DTLS handshake and svrhello, unless the server's client-hello-timeout says less
constexpr uint64_t kLogoutTimeoutMs = 5000;
constexpr uint64_t kReopenWindowMs = 60000;
constexpr uint32_t kMaxReopens = 3;                     // tunnel connections opened again within kReopenWindowMs
constexpr uint32_t kMaxAuthRounds = 8, kMaxRedirects = 5, kMaxCookies = 16;
// FortiClient's host check (a redirect to /remote/hostcheck_install after the sign-in, answered by a POST to the page's action,
// /remote/hostcheck_validate, of hostcheck=...&check_virtual_desktop=...) is not answered. The checks - antivirus and firewall through
// Windows' Security Center, the portal's custom registry, file and process checks - are run by FortiClient, and the result it posts
// ("1000,10.0.15063" with the MAC addresses: a status code whose meaning Fortinet does not document, the Windows version) is undocumented:
// openfortivpn only replays values copied from a Windows FortiClient (its pull request #713 says the first field's meaning is unknown), and
// Fortinet's troubleshooting note (community article 194898) shows the gateway logging it as it came. Sending any value would state a result
// this computer never produced, so the connection fails with Unsupported, saying why.
constexpr const char* kHostCheckUnsupported =
    "the server wants FortiClient's host check, whose result only Fortinet's FortiClient produces (its format is not documented)";
constexpr uint32_t kTlsOverhead = 29;                   // a TLS AEAD record: header, explicit nonce or type byte, tag
constexpr uint32_t kMaxFrame = 0xFFFF - kFrameHeader;

void wipe_string(String& s) {
  s.wipe();
  s.clear();
}

bool is_ip_literal(StringView host) {
  if (host.empty()) return false;
  bool colon = false, other = false;
  for (char c : host) {
    colon |= c == ':';
    other |= !(uint32_t(c - '0') < 10 || c == '.');
  }
  return colon || !other;
}

// A byte stream read from the front.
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
    // (what was queued may be a request with the password: overwritten before it is dropped)
    for (uint8_t& b : buffer_.writable_view()) {
      volatile uint8_t* p = &b;
      *p = 0;
    }
    buffer_.clear();
    start_ = 0;
  }

 private:
  void compact() {
    const uint64_t n = size();
    ByteView all = buffer_.writable_view();
    for (uint64_t i = 0; i < n; ++i) all[i] = all[start_ + i];   // (an overlapping move toward the front)
    for (uint64_t i = n; i < all.size(); ++i) all[i] = 0;
    buffer_.truncate(n);
    start_ = 0;
  }
  ByteBuffer buffer_;
  uint64_t start_ = 0;
};

// One HTTPS connection to the server.
struct Link {
  explicit Link(allocators::IAllocator& a) : in(a), out(a) {}
  SharedPointer<ITcpSocket> socket;
  TlsSocket* tls = nullptr;
  ByteQueue in, out;
  bool insecure = false;   // the certificate is checked here (pin, fingerprint), not by TlsSocket
  bool ready = false;      // TLS is up and the server's identity accepted
  bool presented_certificate = false;
};

struct Cookie {
  explicit Cookie(allocators::IAllocator& a) : name(a), value(a) {}
  String name, value;
};

enum class Request : uint8_t { None, Login, LoginCheck, TwoFactor, HtmlForm, SamlId, Index, Allocate, Config, Logout };
enum class Auth : uint8_t { Password, Certificate, Saml };
enum class Carrier : uint8_t { None, Tls, Dtls };

}  // namespace

class FortinetTunnel final : public IVpnTunnel, public ppp::IPppLink, public anyconnect::IDtlsTransport {
 public:
  explicit FortinetTunnel(const TunnelEnvironment& env)
      : env_(env), alloc_(*env.allocator), host_(alloc_), host_header_(alloc_), user_(alloc_), realm_(alloc_), user_agent_(alloc_),
        cookie_(alloc_), location_(alloc_), request_(alloc_), certificate_pem_(alloc_), private_key_pem_(alloc_), key_password_(alloc_),
        identity_(alloc_), ca_(alloc_), https_leaf_(alloc_), body_(alloc_), cookies_(alloc_), login_path_(alloc_), dtls_datagram_(alloc_), frame_(alloc_) {}

  // (destroyed through UniquePointer::make_as's destroyer for this class: IVpnTunnel's destructor is protected and not virtual)
  ~FortinetTunnel() {
    close_everything();
    wipe_secrets();
  }

  bool start() override;
  void poll() override;
  bool send_packet(ConstByteView ip_packet) override;
  void stop() override;
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return StringView(error_text_, error_length_); }
  const TunnelAddresses& addresses() const override { return addresses_; }
  TunnelStatistics statistics() const override {
    TunnelStatistics s = base_stats_;
    if (engine_) engine_->statistics(&s);
    s.packets_dropped += dropped_;
    return s;
  }
  uint32_t poll_interval_ms() const override { return 10; }
  StringView description() const override { return StringView(description_, description_length_); }

  // ppp::IPppLink
  bool send_frame(ConstByteView frame) override;
  // anyconnect::IDtlsTransport
  bool send_datagram(ConstByteView datagram) override;
  void deliver(ConstByteView application_data) override;

 private:
  enum class Step : uint8_t { Idle, Http, Dtls, Tunnel, Logout, Done };

  uint64_t now() const { return env_.transport->now_ms(); }
  const VpnSettings& settings() const { return env_.profile->settings; }
  void log(StringView line) { env_.sink->log(LogLine("Fortinet: ").s(line).view()); }
  bool fail(TunnelError error, StringView why);
  void finish_closed(StringView why);
  void wipe_secrets();
  void close_link(UniquePointer<Link>& link);
  void close_dtls();
  void close_everything();
  void set_description();

  // ---- HTTPS
  bool open_link(UniquePointer<Link>& link, bool insecure);
  bool check_identity(Link& link);
  // Moves bytes and completes TLS. False when the link failed (*error and *why say how).
  bool pump(UniquePointer<Link>& link, TunnelError* error, const char** why);
  bool send_request(Request kind, StringView method, StringView path, StringView body);
  bool append_request(Link& link, StringView method, StringView path, StringView body);
  int take_response(Link& link);
  void remember_cookies();
  bool redirected_to_login() const;
  // The server's name for SNI, the certificate check and the Host header. False if it does not fit or memory ran out.
  bool set_server_name(StringView host);
  // Goes on at another server (`host`, `port`) for the rest of the session; see the definition. False (failed) if it cannot be reached.
  bool move_to(StringView host, uint16_t port);
  // Follows an address the server sent the client to (a redirect, a script's top.location, a form's action): an absolute https address
  // moves to that server, a path stays on this one, a relative path is under /remote/. False (failed) if it cannot be followed.
  bool follow(StringView target, String* path);
  void serve_http();
  void handle_response();

  // ---- sign-in
  bool begin_sign_in();
  bool send_login(StringView path);   // GET of a sign-in page (login_path_ remembers which)
  bool send_logincheck();
  bool handle_logincheck(Request kind);
  bool answer_token(const LoginReply& reply);
  bool answer_html_form();
  bool ask_sso();
  bool have_cookie();
  bool after_sign_in();
  bool handle_config();

  // ---- the tunnel
  void start_tunnel();
  void start_dtls();
  void serve_dtls();
  void dtls_fallback(StringView why);
  bool open_tls_tunnel();
  void serve_tls_tunnel();
  bool start_ppp(Carrier carrier);
  void serve_ppp();
  void update_addresses();
  void carrier_lost(StringView why);
  // The sign-out; keep_tunnel: the tunnel stays open until the server answers it (stop(), with PPP's Terminate-Request on its way).
  void begin_logout(bool keep_tunnel = false);
  bool queue_frame_bytes(ConstByteView header, ConstByteView frame, bool control);

  TunnelEnvironment env_;
  allocators::IAllocator& alloc_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  char error_text_[256] = {};
  uint32_t error_length_ = 0;
  char description_[192] = {};
  uint32_t description_length_ = 0;
  TunnelAddresses addresses_;
  TunnelStatistics base_stats_;
  uint64_t dropped_ = 0;
  Step step_ = Step::Idle;

  // configuration
  String host_, host_header_, user_, realm_, user_agent_, cookie_, location_, request_;
  Auth auth_ = Auth::Password;
  bool dtls_allowed_ = true, has_pins_ = false, have_trust_ = false;
  String certificate_pem_, private_key_pem_, key_password_;
  tls::ClientIdentity identity_;
  crypto::TrustStore ca_;
  const crypto::TrustStore* trust_ = nullptr;
  char server_name_[256] = {};
  uint8_t trusted_fingerprint_[32] = {};
  bool trusted_fingerprint_set_ = false;
  ByteBuffer https_leaf_;   // the HTTPS server's certificate when it was accepted by a pin or a fingerprint (DTLS must show the same)
  ppp::PppConfig ppp_config_;
  uint16_t link_mtu_ = 0;   // the PPP link's MTU, once set (see start_ppp())

  // HTTP
  UniquePointer<Link> link_;
  Request request_kind_ = Request::None;
  uint64_t request_deadline_ = 0;
  anyconnect::HttpHead head_;
  uint32_t status_ = 0;
  bool close_after_ = false;
  ByteBuffer body_;
  List<UniquePointer<Cookie>> cookies_;
  uint32_t auth_rounds_ = 0, redirects_ = 0, server_moves_ = 0;
  LoginReply last_reply_;
  String login_path_;

  // the tunnel
  TunnelConfig config_;
  bool have_config_ = false;
  Carrier carrier_ = Carrier::None;
  UniquePointer<Link> tunnel_;
  bool tunnel_request_sent_ = false, tunnel_frames_seen_ = false;
  UniquePointer<ppp::PppEngine> engine_;
  UniquePointer<DtlsClient> dtls_;
  SharedPointer<IUdpSocket> udp_;
  TlsConfig dtls_tls_config_;
  bool dtls_hello_sent_ = false, dtls_ready_ = false;
  uint64_t dtls_deadline_ = 0;
  ByteBuffer dtls_datagram_, frame_;
  uint32_t reopens_ = 0;
  uint64_t reopen_window_start_ = 0;
};

// ---------------------------------------------------------------- basics

bool FortinetTunnel::fail(TunnelError error, StringView why) {
  if (tunnel_finished(state_)) return false;
  error_ = error;
  const uint64_t n = why.size() < sizeof error_text_ ? why.size() : sizeof error_text_;
  for (uint64_t i = 0; i < n; ++i) error_text_[i] = why[i];
  error_length_ = static_cast<uint32_t>(n);
  log(why);
  if (engine_ && !engine_->finished()) engine_->lower_down(error, why);
  close_everything();
  wipe_secrets();
  step_ = Step::Done;
  state_ = TunnelState::Failed;
  return false;
}

void FortinetTunnel::finish_closed(StringView why) {
  if (tunnel_finished(state_)) return;
  if (!why.empty()) log(why);
  if (engine_ && !engine_->finished()) engine_->lower_down(TunnelError::None, StringView());
  close_everything();
  wipe_secrets();
  step_ = Step::Done;
  state_ = TunnelState::Closed;
}

void FortinetTunnel::wipe_secrets() {
  wipe_string(cookie_);
  wipe_string(request_);
  wipe_string(key_password_);
  wipe_string(private_key_pem_);
  for (UniquePointer<Cookie>& c : cookies_) wipe_string(c->value);
  cookies_.clear();
  for (uint8_t& b : body_.writable_view()) b = 0;
  body_.clear();
}

void FortinetTunnel::close_link(UniquePointer<Link>& link) {
  if (!link) return;
  if (link->socket) link->socket->abort();
  link->in.clear();
  link->out.clear();
  link = UniquePointer<Link>();
}

void FortinetTunnel::close_dtls() {
  if (dtls_) dtls_->close();
  dtls_ = UniquePointer<DtlsClient>();
  if (udp_) udp_->close();
  udp_ = SharedPointer<IUdpSocket>();
  dtls_ready_ = dtls_hello_sent_ = false;
}

void FortinetTunnel::close_everything() {
  close_dtls();
  close_link(tunnel_);
  close_link(link_);
}

void FortinetTunnel::set_description() {
  LogLine line("Fortinet");
  const Link* https = tunnel_ ? tunnel_.get() : link_.get();
  if (https && https->tls && https->tls->handshake_complete())
    line.s(", ").s(https->tls->protocol_version() == 0x0304 ? "TLS 1.3 " : "TLS 1.2 ").s(https->tls->cipher_suite_name());
  if (carrier_ == Carrier::Dtls && dtls_ && dtls_->suite()) line.s(", PPP over DTLS 1.2 ").s(dtls_->suite()->name);
  else if (carrier_ == Carrier::Tls) line.s(", PPP over TLS");
  const StringView text = line.view();
  description_length_ = static_cast<uint32_t>(text.size() < sizeof description_ ? text.size() : sizeof description_);
  for (uint32_t i = 0; i < description_length_; ++i) description_[i] = text[i];
}

// ---------------------------------------------------------------- start

bool FortinetTunnel::start() {
  state_ = TunnelState::Connecting;
  if (!env_.transport || !env_.profile || !env_.sink || !env_.secrets || !env_.random || !env_.allocator) [[unlikely]] {
    error_ = TunnelError::Internal;
    state_ = TunnelState::Failed;
    return false;
  }
  const VpnSettings& s = settings();
  const char* why = nullptr;
  if (!valid_profile(*env_.profile, &why)) [[unlikely]] return fail(TunnelError::Configuration, why ? why : "the profile is not valid");
  const StringView host = env_.server_name.empty() ? env_.profile->host() : env_.server_name;
  if (env_.port == 0) env_.port = 443;
  if (!set_server_name(host)) [[unlikely]] return fail(TunnelError::Configuration, "the server has no usable name");
  bool ok = true;
  const StringView agent = s.get(fortinet_keys::kUserAgent).trimmed();
  ok = ok && user_agent_.assign(agent.empty() ? StringView(kDefaultUserAgent) : agent);
  ok = ok && user_.assign(s.get(keys::kUser).trimmed()) && realm_.assign(s.get(fortinet_keys::kRealm).trimmed());
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  for (char c : user_agent_.view())
    if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) [[unlikely]] return fail(TunnelError::Configuration, "user_agent has control characters");
  const StringView auth = s.get(fortinet_keys::kAuth).trimmed();
  if (auth.empty() || auth.equals_ignore_case("password")) auth_ = Auth::Password;
  else if (auth.equals_ignore_case("certificate")) auth_ = Auth::Certificate;
  else if (auth.equals_ignore_case("saml") || auth.equals_ignore_case("sso")) auth_ = Auth::Saml;
  else return fail(TunnelError::Configuration, "auth must be password, certificate or saml");
  if (auth_ == Auth::Password && user_.empty()) return fail(TunnelError::Configuration, "no user name is set (user)");
  dtls_allowed_ = s.get_bool(fortinet_keys::kDtls, true);

  // PPP: no sign-in (the HTTPS session is the sign-in), no MPPE (TLS encrypts), no header compression (FortiGates refuse it)
  ppp::PppConfig defaults;
  defaults.auth = 0;
  defaults.mppe = ppp::MppePolicy::Refuse;
  defaults.header_compression = false;
  if (!ppp::config_from_settings(s, defaults, false, &ppp_config_, &why)) return fail(TunnelError::Configuration, why);
  ppp_config_.auth = 0;
  ppp_config_.mppe = ppp::MppePolicy::Refuse;
  ppp_config_.header_compression = false;

  // The server's identity: pins, the profile's CA, the system's roots, else the user's word for its fingerprint
  const StringView pins = s.get(fortinet_keys::kServerCert);
  if (!pins.trimmed().empty()) {
    bool valid = true;
    (void)anyconnect::server_cert_matches(pins, ConstByteView(), &valid);
    if (!valid) [[unlikely]] return fail(TunnelError::Configuration, "servercert is not a pin (pin-sha256:..., sha256:..., sha1:... or hex)");
    has_pins_ = true;
  }
  const StringView ca = s.get(keys::kCaCertificate);
  if (!ca.trimmed().empty()) {
    if (ca_.add_pem(ca.data(), ca.size()) == 0) [[unlikely]] return fail(TunnelError::Configuration, "the ca setting holds no certificate that can be read");
    trust_ = &ca_;
  } else if (env_.trust && env_.trust->count() > 0) {
    trust_ = env_.trust;
  }
  have_trust_ = trust_ != nullptr;

  // A client certificate (shown to the server whenever it asks, on every connection, and over DTLS)
  const StringView certificate = s.get(keys::kClientCertificate);
  if (!certificate.trimmed().empty()) {
    if (!certificate_pem_.assign(certificate)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (!env_.secrets->secret(secrets::kPrivateKey, &private_key_pem_)) [[unlikely]]
      return fail(TunnelError::Cancelled, "no private key for the client certificate");
    if (tls::ClientIdentity::key_is_encrypted(private_key_pem_.view()) && !env_.secrets->secret(secrets::kKeyPassword, &key_password_)) [[unlikely]]
      return fail(TunnelError::Cancelled, "no password for the encrypted private key");
    const tls::KeyLoadStatus loaded = identity_.load(certificate_pem_.view(), private_key_pem_.view(), key_password_.view());
    wipe_string(private_key_pem_);
    wipe_string(key_password_);
    switch (loaded) {
      case tls::KeyLoadStatus::Ok: break;
      case tls::KeyLoadStatus::NeedPassword:
      case tls::KeyLoadStatus::WrongPassword: return fail(TunnelError::Authentication, "the password of the client certificate's key is not right");
      case tls::KeyLoadStatus::Unsupported: return fail(TunnelError::Unsupported, "the client certificate's key is of a kind that cannot be used");
      case tls::KeyLoadStatus::OutOfMemory: return fail(TunnelError::Internal, "out of memory");
      case tls::KeyLoadStatus::Malformed:
        return fail(TunnelError::Configuration, "the client certificate or its key cannot be read, or they do not belong together");
    }
  } else if (auth_ == Auth::Certificate) {
    return fail(TunnelError::Configuration, "signing in with a certificate needs one (cert)");
  }

  LogLine line("connecting to ");
  line.s(host_header_.view()).s(" (").ip(env_.server_address).s(")");
  if (!realm_.empty()) line.s(", realm ").s(realm_.view());
  log(line.view());
  step_ = Step::Http;
  return begin_sign_in();
}

// ---------------------------------------------------------------- HTTPS links

bool FortinetTunnel::open_link(UniquePointer<Link>& link, bool insecure) {
  close_link(link);
  link = UniquePointer<Link>::make(alloc_, alloc_);
  if (!link) [[unlikely]] return false;
  TlsConfig config;
  config.server_name = server_name_[0] ? server_name_ : nullptr;
  config.random = env_.random;
  config.clock = env_.wall_clock;
  config.clock_context = env_.wall_clock_context;
  // With a pin, a fingerprint the user confirmed, or nothing to verify against, this tunnel checks the certificate itself.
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
  return link->socket->connect_ip(env_.server_address, env_.port);
}

bool FortinetTunnel::check_identity(Link& link) {
  const ConstByteView der = link.tls->server_certificate();
  if (der.empty()) [[unlikely]] return fail(TunnelError::ServerIdentity, "the server showed no certificate");
  if (has_pins_) {
    bool valid = true;
    if (!anyconnect::server_cert_matches(settings().get(fortinet_keys::kServerCert), der, &valid)) [[unlikely]]
      return fail(TunnelError::ServerIdentity, "the server's certificate does not match the servercert pin");
  } else if (link.insecure) {
    uint8_t fingerprint[32];
    crypto::hash(crypto::HashKind::Sha256, der, fingerprint);
    if (trusted_fingerprint_set_) {
      if (!crypto::equal_constant_time(fingerprint, trusted_fingerprint_, 32)) [[unlikely]]
        return fail(TunnelError::ServerIdentity, "the server's certificate changed since it was accepted");
    } else {
      LogLine key("fortinet:"), description("the certificate of ");
      key.s(host_.view()).s(":").u(env_.port);
      crypto::Certificate parsed;
      const bool parsed_ok = crypto::parse_certificate(der, &parsed) == crypto::CertStatus::Ok;
      description.s(host_.view()).s(have_trust_ ? ", which no trusted authority vouches for" : ", with no authority configured to check it")
          .s(parsed_ok && parsed.self_issued() ? " (self-signed)" : "");
      if (!env_.secrets->confirm_identity(key.view(), fingerprint, description.view())) [[unlikely]]
        return fail(TunnelError::ServerIdentity, "the server's certificate was not trusted");
      for (int i = 0; i < 32; ++i) trusted_fingerprint_[i] = fingerprint[i];
      trusted_fingerprint_set_ = true;
      log("the server's certificate was accepted by its fingerprint");
    }
  }
  // (kept for DTLS, which must show the same certificate when this one was accepted by a pin or a fingerprint)
  if (link.insecure && https_leaf_.size() == 0 && !https_leaf_.append(der)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return true;
}

bool FortinetTunnel::pump(UniquePointer<Link>& holder, TunnelError* error, const char** why) {
  Link& link = *holder;
  ITcpSocket& socket = *link.socket;
  for (uint32_t n; link.out.size() && (n = socket.send(link.out.view())) > 0;) link.out.consume(n);
  uint8_t buffer[16384];
  for (uint32_t n; (n = socket.receive(ByteView(buffer))) > 0;) {
    if (!link.in.append(ConstByteView(buffer, n))) [[unlikely]] {
      *error = TunnelError::Internal;
      *why = "out of memory";
      return false;
    }
  }
  if (!link.ready && link.tls->handshake_complete()) {
    if (!check_identity(link)) {
      *error = error_;
      *why = "";
      return false;
    }
    link.ready = true;
    for (uint32_t n; link.out.size() && (n = socket.send(link.out.view())) > 0;) link.out.consume(n);
  }
  if (!socket.failed()) return true;
  if (!link.ready) {
    const TlsError e = link.tls->error();
    if (e == TlsError::Certificate && !link.insecure) {
      // No configured authority vouches for the server. With the profile's own CA that is the end; with the system's roots the user is
      // asked about the certificate (on a new connection that does not verify, then check_identity()).
      if (trust_ == &ca_) {
        *error = TunnelError::ServerIdentity;
        *why = "the server's certificate is not signed by the configured certificate authority (ca), or is not for this server";
        return false;
      }
      LogLine line("the server's certificate did not verify (");
      line.s(crypto::cert_status_name(link.tls->certificate_status())).s("); asking whether to trust it");
      log(line.view());
      ByteQueue pending(alloc_);
      if (!pending.append(link.out.view())) [[unlikely]] {
        *error = TunnelError::Internal;
        *why = "out of memory";
        return false;
      }
      if (!open_link(holder, true) || !holder->out.append(pending.view())) {
        *error = TunnelError::Unreachable;
        *why = "could not open a connection to the server";
        return false;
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
    return false;
  }
  *error = TunnelError::Unreachable;
  *why = "the connection to the server was lost";
  return false;
}

bool FortinetTunnel::append_request(Link& link, StringView method, StringView path, StringView body) {
  String& r = request_;
  r.clear();
  const bool post = method.equals("POST");
  bool ok = r.append(method) && r.append(" ") && r.append(path) && r.append(" HTTP/1.1\r\nHost: ") && r.append(host_header_.view()) &&
            r.append("\r\nUser-Agent: ") && r.append(user_agent_.view()) &&
            r.append("\r\nAccept: */*\r\nAccept-Encoding: identity\r\nPragma: no-cache\r\nCache-Control: no-store, no-cache, must-revalidate\r\n"
                     "If-Modified-Since: Sat, 1 Jan 2000 00:00:00 GMT\r\n");
  // Cookies: the session's once there is one, else those the server set while signing in
  if (!cookie_.empty()) {
    ok = ok && r.append("Cookie: SVPNCOOKIE=") && r.append(cookie_.view()) && r.append("\r\n");
  } else if (cookies_.count()) {
    ok = ok && r.append("Cookie: ");
    bool first = true;
    for (const UniquePointer<Cookie>& c : cookies_) {
      ok = ok && (first || r.append("; ")) && r.append(c->name.view()) && r.append("=") && r.append(c->value.view());
      first = false;
    }
    ok = ok && r.append("\r\n");
  }
  if (post) {
    ok = ok && r.append("Content-Type: application/x-www-form-urlencoded\r\nContent-Length: ") && r.append_uint(body.size()) && r.append("\r\n\r\n") &&
         r.append(body);
  } else {
    ok = ok && r.append("\r\n");
  }
  ok = ok && link.out.append(r.view().bytes());
  wipe_string(r);   // (it may hold the password or the cookie)
  return ok;
}

bool FortinetTunnel::send_request(Request kind, StringView method, StringView path, StringView body) {
  if (!link_ || !link_->socket || link_->socket->failed() || link_->socket->peer_closed() || close_after_) {
    close_after_ = false;
    if (!open_link(link_, false)) return fail(TunnelError::Unreachable, "could not open a connection to the server");
  }
  if (!append_request(*link_, method, path, body)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  request_kind_ = kind;
  request_deadline_ = now() + kRequestTimeoutMs;
  return true;
}

int FortinetTunnel::take_response(Link& link) {
  const StringView text(link.in.view());
  const uint64_t head_end = anyconnect::find_head_end(text);
  if (head_end == 0) return link.in.size() > 64 * 1024 ? -1 : 0;
  if (!anyconnect::parse_http_head(text.first(head_end), &head_)) [[unlikely]] return -1;
  if (head_.status == 100) {   // (an interim answer: the real one follows)
    link.in.consume(head_end);
    return take_response(link);
  }
  uint64_t length = head_end;
  body_.clear();
  const ConstByteView rest = link.in.view().subview(head_end);
  if (head_.chunked) {
    uint64_t consumed = 0;
    const int r = anyconnect::decode_chunked(rest, &body_, kMaxBody, &consumed);
    if (r <= 0) return r;
    length += consumed;
  } else if (head_.has_length) {
    if (head_.content_length > kMaxBody) [[unlikely]] return -1;
    if (rest.size() < head_.content_length) return 0;
    if (!body_.append(rest.first(head_.content_length))) [[unlikely]] return -1;
    length += head_.content_length;
  } else if (head_.status == 204 || head_.status == 304 || (head_.status >= 300 && head_.status < 400)) {
    // (no body)
  } else {
    if (!link.socket->peer_closed()) return rest.size() > kMaxBody ? -1 : 0;
    if (!body_.append(rest)) [[unlikely]] return -1;
    length += rest.size();
    head_.close = true;
  }
  status_ = head_.status;
  close_after_ = head_.close;
  if (!location_.assign(head_.get("Location").trimmed())) [[unlikely]] return -1;
  remember_cookies();
  link.in.consume(length);
  return 1;
}

void FortinetTunnel::remember_cookies() {
  for (uint32_t i = 0; i < head_.header_count; ++i) {
    if (!head_.headers[i].name.equals_ignore_case("Set-Cookie")) continue;
    StringView pair = head_.headers[i].value, rest, name, value;
    if (!pair.split_once(';', &pair, &rest)) pair = head_.headers[i].value;
    if (!pair.split_once('=', &name, &value)) continue;
    name = name.trimmed();
    value = value.trimmed();
    if (name.empty()) continue;
    bool bad = false;
    for (char c : value) bad |= static_cast<uint8_t>(c) < 0x20 || c == 0x7F;
    for (char c : name) bad |= static_cast<uint8_t>(c) <= 0x20 || c == 0x7F || c == '=';
    if (bad) continue;
    uint64_t index = 0;
    bool found = false;
    for (uint64_t k = 0; k < cookies_.count(); ++k)
      if (cookies_[k]->name.view().equals(name)) {
        index = k;
        found = true;
      }
    if (value.empty()) {   // (a cookie the server clears)
      if (found) {
        wipe_string(cookies_[index]->value);
        (void)cookies_.remove_at(index);
      }
      continue;
    }
    if (found) {
      wipe_string(cookies_[index]->value);
      (void)cookies_[index]->value.assign(value);
      continue;
    }
    if (cookies_.count() >= kMaxCookies) continue;
    UniquePointer<Cookie> c = UniquePointer<Cookie>::make(alloc_, alloc_);
    if (!c || !c->name.assign(name) || !c->value.assign(value)) [[unlikely]] continue;
    (void)cookies_.push_back(util::move(c));
  }
}

bool FortinetTunnel::set_server_name(StringView host) {
  if (host.empty() || host.size() >= sizeof server_name_ || !host_.assign(host)) [[unlikely]] return false;
  for (char& c : server_name_) c = 0;
  if (!is_ip_literal(host) && !host.copy_to(ArrayView<char>(server_name_, sizeof server_name_))) [[unlikely]] return false;
  Ipv6Address v6;
  host_header_.clear();
  bool ok = parse_ipv6(host, &v6) ? host_header_.assign("[") && host_header_.append(host) && host_header_.append("]") : host_header_.assign(host);
  if (env_.port != 443) ok = ok && host_header_.append(":") && host_header_.append_uint(env_.port);
  return ok;
}

// The sign-in goes on at another server: a redirect to it, or a form (the second factor's) that posts there. Followed as openconnect
// follows a redirect to another host (http.c, handle_redirect: the new host and port, the connection closed, the cookies cleared) and as
// a browser running FortiClient's web sign-in would: the cookies of the sign-in so far belong to the first server and are not sent to the
// second; the second is reached over the physical network (kept out of the tunnel's routes, IServerLocator::move_server) and its
// certificate is checked as the first one's was - the profile's CA or the system's roots for its own name, the servercert pin, else the
// user confirms its fingerprint (asked anew: a fingerprint accepted for the first server does not stand for it). The session cookie it
// sets is its own, so the rest of the session (the configuration, the tunnel, DTLS, the sign-out) goes to it too.
bool FortinetTunnel::move_to(StringView host, uint16_t port) {
  if (host.equals_ignore_case(host_.view()) && port == env_.port) return true;
  if (++server_moves_ > kMaxRedirects) [[unlikely]] return fail(TunnelError::Protocol, "the server sent the sign-in to other servers too many times");
  IpAddress target;
  Ipv4Address v4;
  Ipv6Address v6;
  if (parse_ipv4(host, &v4)) target = IpAddress(v4);
  else if (parse_ipv6(host, &v6)) target = IpAddress(v6);
  else if (!env_.locator || !env_.locator->resolve(host, &target)) [[unlikely]] {
    LogLine why("the server sent the sign-in to ");
    why.s(host).s(", which was not found");
    return fail(TunnelError::Unreachable, why.view());
  }
  INetworkStack* stack = env_.locator ? env_.locator->move_server(target) : env_.transport;
  if (!stack) [[unlikely]] return fail(TunnelError::Unreachable, "no network reaches the server the sign-in was sent to");
  close_link(link_);
  env_.transport = stack;
  env_.server_address = target;
  env_.port = port;
  if (!set_server_name(host)) [[unlikely]] return fail(TunnelError::Protocol, "the server sent the sign-in to a name this client cannot use");
  // (what was learnt of the first server does not hold for this one)
  trusted_fingerprint_set_ = false;
  for (uint8_t& b : trusted_fingerprint_) b = 0;
  https_leaf_.clear();
  for (UniquePointer<Cookie>& c : cookies_) wipe_string(c->value);
  cookies_.clear();
  LogLine line("the sign-in goes on at ");
  line.s(host_header_.view()).s(" (").ip(target).s(")");
  log(line.view());
  return true;
}

bool FortinetTunnel::follow(StringView target, String* path) {
  target = target.trimmed();
  StringView host, rest;
  uint16_t port = 0;
  bool ok;
  if (parse_https_url(target, &host, &port, &rest)) {
    if (!move_to(host, port)) return false;
    ok = path->assign(rest);
  } else if (target.size() >= 5 && target.first(5).equals_ignore_case("http:")) {
    return fail(TunnelError::Protocol, "the server sends the client to plain HTTP");
  } else if (target.size() >= 6 && target.first(6).equals_ignore_case("https:")) {
    return fail(TunnelError::Protocol, "the server sends the client to an address that is not valid");
  } else if (target.starts_with("//") || target.find(':') < (target.find('/') < target.find('?') ? target.find('/') : target.find('?'))) {
    // (a network-path reference, or another scheme - "javascript:", "ftp:" - before any slash or query)
    return fail(TunnelError::Protocol, "the server sends the client to an address this client does not follow");
  } else if (target.starts_with('/')) {
    ok = path->assign(target);
  } else {
    ok = path->assign("/remote/") && path->append(target);
  }
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  for (char c : path->view())
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) [[unlikely]] return fail(TunnelError::Protocol, "the server sends the client to an address this client does not follow");
  return true;
}

// The answer sends the browser back to the sign-in page: the session (or the cookie given) is not, or no longer, valid.
bool FortinetTunnel::redirected_to_login() const {
  return status_ >= 300 && status_ < 400 && location_.view().contains("/remote/login");
}

// The session cookie, once the server set it (or the user gave it): true.
bool FortinetTunnel::have_cookie() {
  if (!cookie_.empty()) return true;
  for (uint64_t k = 0; k < cookies_.count(); ++k) {
    if (!cookies_[k]->name.view().equals("SVPNCOOKIE") || cookies_[k]->value.empty()) continue;
    if (!cookie_.assign(cookies_[k]->value.view())) [[unlikely]] return false;
    return true;
  }
  return false;
}

void FortinetTunnel::serve_http() {
  if (!link_) return;
  TunnelError e = TunnelError::None;
  const char* why = "";
  if (!pump(link_, &e, &why)) {
    if (tunnel_finished(state_)) return;
    if (step_ == Step::Logout) return finish_closed("the server did not answer the sign-out");
    if (request_kind_ != Request::None) {
      // (the connection failed under a request: send_request() opens a new connection when the old one was closed before it)
      fail(e, why);
    } else {
      close_link(link_);
    }
    return;
  }
  if (request_kind_ == Request::None) {
    // (nothing asked: whatever the server sends is not for anyone; a close is fine)
    if (link_->socket->peer_closed() && link_->in.size() == 0) close_link(link_);
    return;
  }
  const int r = take_response(*link_);
  if (r < 0) {
    if (step_ == Step::Logout) return finish_closed("the server's answer to the sign-out was not HTTP");
    fail(TunnelError::Protocol, "the server's answer is not HTTP the client can read");
    return;
  }
  if (r == 0) {
    if (link_->socket->peer_closed() && link_->in.size() == 0) {
      if (step_ == Step::Logout) return finish_closed("the server closed the connection on the sign-out");
      fail(TunnelError::Protocol, "the server closed the connection without answering");
      return;
    }
    if (now() >= request_deadline_) {
      if (step_ == Step::Logout) return finish_closed("the server did not answer the sign-out in time");
      fail(TunnelError::Timeout, "the server did not answer in time");
    }
    return;
  }
  handle_response();
}

// ---------------------------------------------------------------- sign-in

bool FortinetTunnel::begin_sign_in() {
  // GET /remote/login checks that a FortiGate answers (and, with a certificate alone, may already set the cookie).
  String path(alloc_);
  bool ok = path.assign("/remote/login?lang=en");
  if (!realm_.empty()) ok = ok && append_form_field(&path, "realm", realm_.view());
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return send_login(path.view());
}

bool FortinetTunnel::send_login(StringView path) {
  if (!login_path_.assign(path)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return send_request(Request::Login, "GET", path, StringView());
}

bool FortinetTunnel::send_logincheck() {
  if (++auth_rounds_ > kMaxAuthRounds) [[unlikely]] return fail(TunnelError::Authentication, "the server asked for too many sign-in steps");
  String body(alloc_);
  bool ok = true;
  if (auth_ == Auth::Password) {
    String password(alloc_);
    if (!env_.secrets->secret(secrets::kPassword, &password)) return fail(TunnelError::Cancelled, "no password was given");
    ok = append_form_field(&body, "ajax", "1") && append_form_field(&body, "username", user_.view()) &&
         append_form_field(&body, "realm", realm_.view()) && append_form_field(&body, "credential", password.view());
    wipe_string(password);
  } else {
    // (a certificate alone, with the user name if there is one: openfortivpn's request without a password)
    ok = append_form_field(&body, "username", user_.view()) && append_form_field(&body, "realm", realm_.view()) &&
         append_form_field(&body, "ajax", "1") && append_form_field(&body, "redir", "/remote/index") &&
         append_form_field(&body, "just_logged_in", "1");
  }
  const bool sent = ok && send_request(Request::LoginCheck, "POST", "/remote/logincheck", body.view());
  wipe_string(body);
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return sent;
}

bool FortinetTunnel::ask_sso() {
  // A browser window of the desktop's, at the server's SAML start page; the FortiGate sets SVPNCOOKIE when the identity provider sends the
  // browser back, and ends at the portal (openconnect's fortinet sso_login / sso_login_final / sso_token_cookie).
  {
    LogLine login("https://"), final_url("https://");
    login.s(host_header_.view()).s("/remote/saml/start");
    final_url.s(host_header_.view()).s("/sslvpn/portal.html");
    String value(alloc_);
    const WebSignInResult r = env_.secrets->web_sign_in("Single sign-on", login.view(), final_url.view(), "SVPNCOOKIE", StringView(), &value);
    if (r == WebSignInResult::Cancelled) {
      wipe_string(value);
      return fail(TunnelError::Cancelled, "the single sign-on was cancelled");
    }
    if (r == WebSignInResult::Refused) {
      wipe_string(value);
      return fail(TunnelError::Authentication, "the identity provider refused the single sign-on");
    }
    if (r == WebSignInResult::Done) {
      StringView cookie, id;
      const bool usable = parse_sso_answer(value.view(), &cookie, &id) && !cookie.empty() && cookie_.assign(cookie);
      wipe_string(value);
      if (!usable) [[unlikely]] return fail(TunnelError::Authentication, "the browser's sign-in ended without a session cookie");
      log("signed in with the single sign-on in the browser");
      return after_sign_in();
    }
    // (NoBrowser: the user signs in elsewhere and pastes the result)
  }
  LogLine prompt("Sign in at https://");
  prompt.s(host_header_.view()).s("/remote/saml/start?redirect=1 in a web browser, then paste the SVPNCOOKIE cookie, or the address the browser was sent to at the end:");
  String answer(alloc_);
  if (!env_.secrets->ask("Single sign-on", prompt.view(), true, &answer)) return fail(TunnelError::Cancelled, "the single sign-on was cancelled");
  StringView cookie, id;
  if (!parse_sso_answer(answer.view(), &cookie, &id)) {
    wipe_string(answer);
    return fail(TunnelError::Authentication, "what was pasted is neither a session cookie nor a sign-in address with an id");
  }
  if (!cookie.empty()) {
    const bool ok = cookie_.assign(cookie);
    wipe_string(answer);
    if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    log("signed in with the session cookie from the single sign-on");
    return after_sign_in();
  }
  String path(alloc_);
  const bool ok = path.assign("/remote/saml/auth_id?id=") && append_form_value(&path, id);
  wipe_string(answer);
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  const bool sent = send_request(Request::SamlId, "GET", path.view(), StringView());
  wipe_string(path);
  return sent;
}

bool FortinetTunnel::answer_token(const LoginReply& reply) {
  if (++auth_rounds_ > kMaxAuthRounds) [[unlikely]] return fail(TunnelError::Authentication, "the server asked for too many sign-in steps");
  // The question: the server's own text, else one for the kind of token.
  const bool push = reply.ftm_push();
  String prompt(alloc_);
  bool ok = true;
  if (!reply.chal_msg.trimmed().empty()) {
    ok = prompt.append(reply.chal_msg.trimmed());
    if (push) ok = ok && prompt.append(" (or leave it empty and approve the sign-in on FortiToken Mobile)");
  } else if (push) {
    ok = prompt.assign("Approve the sign-in on FortiToken Mobile and leave this empty, or type the code:");
  } else if (reply.tokeninfo.contains("email")) {
    ok = prompt.assign("The code sent by e-mail:");
  } else if (reply.tokeninfo.contains("sms")) {
    ok = prompt.assign("The code sent by text message:");
  } else {
    ok = prompt.assign("FortiToken code:");
  }
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  String code(alloc_);
  if (!env_.secrets->ask("One-time code", prompt.view(), false, &code)) return fail(TunnelError::Cancelled, "no one-time code was given");
  const StringView entered = code.view().trimmed();
  if (entered.empty() && !push) return fail(TunnelError::Cancelled, "no one-time code was given");
  String body(alloc_);
  ok = append_form_field(&body, "username", user_.view()) && append_form_field(&body, "realm", realm_.view()) &&
       append_form_field(&body, "reqid", reply.reqid) && append_form_field(&body, "polid", reply.polid) && append_form_field(&body, "grp", reply.grp) &&
       append_form_field(&body, "portal", reply.portal) && append_form_field(&body, "peer", reply.peer);
  if (entered.empty()) {
    ok = ok && append_form_field(&body, "ftmpush", "1");
    log("waiting for the sign-in to be approved on FortiToken Mobile");
  } else {
    ok = ok && append_form_field(&body, "magic", reply.magic) && append_form_field(&body, "code", entered) && append_form_field(&body, "code2", "");
  }
  wipe_string(code);
  const bool sent = ok && send_request(Request::TwoFactor, "POST", "/remote/logincheck", body.view());
  wipe_string(body);
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  // (FortiToken Mobile push waits for the user's phone: allow it longer)
  if (sent && entered.empty()) request_deadline_ = now() + 4 * kRequestTimeoutMs;
  return sent;
}

bool FortinetTunnel::answer_html_form() {
  if (++auth_rounds_ > kMaxAuthRounds) [[unlikely]] return fail(TunnelError::Authentication, "the server asked for too many sign-in steps");
  HtmlForm form(alloc_);
  const StringView html(body_.view());
  if (!parse_html_form(html, &form)) return fail(TunnelError::Protocol, "the server asked for more (HTTP 401) without a form to answer");
  String body(alloc_), value(alloc_);
  bool ok = true, asked = false, has_realm = false;
  for (uint32_t i = 0; i < form.input_count && ok; ++i) {
    const HtmlInput& input = form.inputs[i];
    if (input.name.empty() || input.type.equals_ignore_case("submit") || input.type.equals_ignore_case("button") ||
        input.type.equals_ignore_case("reset"))
      continue;
    value.clear();
    has_realm |= input.name.equals("realm");
    if (input.type.equals_ignore_case("hidden") || !input.value.empty()) {
      ok = presentation::xml::append_decoded(&value, input.value);
    } else if (input.name.equals("username")) {
      ok = value.assign(user_.view());
    } else {
      // The one-time code (or whatever else the form asks the user)
      const StringView prompt = form.prompt.empty() ? StringView("One-time password:") : form.prompt.view();
      if (!env_.secrets->ask("One-time code", prompt, input.type.equals_ignore_case("password"), &value)) {
        wipe_string(value);
        wipe_string(body);
        return fail(TunnelError::Cancelled, "no one-time code was given");
      }
      asked = true;
    }
    String name(alloc_);
    ok = ok && presentation::xml::append_decoded(&name, input.name) && append_form_field(&body, name.view(), value.view());
    wipe_string(value);
  }
  if (!realm_.empty() && !has_realm) ok = ok && append_form_field(&body, "realm", realm_.view());
  if (!ok) [[unlikely]] {
    wipe_string(body);
    return fail(TunnelError::Internal, "out of memory");
  }
  if (!asked) {
    wipe_string(body);
    return fail(TunnelError::Protocol, "the server's form asks for nothing this client can answer");
  }
  // Where it goes: an absolute path, a path relative to /remote/, or an address on this server or on another one (which the rest of the
  // session then goes to: move_to()). No action: /remote/logincheck, where openconnect always posts.
  String path(alloc_);
  String action(alloc_);
  if (!presentation::xml::append_decoded(&action, form.action.trimmed())) [[unlikely]] {
    wipe_string(body);
    return fail(TunnelError::Internal, "out of memory");
  }
  if (action.view().trimmed().empty()) {
    ok = path.assign("/remote/logincheck");
  } else if (!follow(action.view(), &path)) {
    wipe_string(body);
    return false;
  }
  // (an address that is the host alone: the sign-in's own place)
  if (path.view().equals("/") && action.view().trimmed().starts_with("https://")) ok = path.assign("/remote/logincheck");
  if (!ok) [[unlikely]] {
    wipe_string(body);
    return fail(TunnelError::Internal, "out of memory");
  }
  const bool sent = send_request(Request::HtmlForm, "POST", path.view(), body.view());
  wipe_string(body);
  return sent;
}

bool FortinetTunnel::handle_logincheck(Request kind) {
  // (FortiClient's host check comes as a redirect after the sign-in, the cookie already set: this computer cannot answer it)
  if (status_ == 200 && parse_login_reply(StringView(body_.view()), &last_reply_) && last_reply_.redir.contains("hostcheck"))
    return fail(TunnelError::Unsupported, kHostCheckUnsupported);
  if (have_cookie()) {
    log(kind == Request::LoginCheck ? "signed in" : "signed in with the second factor");
    return after_sign_in();
  }
  const StringView text(body_.view());
  if (status_ == 401) return answer_html_form();
  if (status_ == 405 || status_ == 403)
    return fail(TunnelError::Authentication, kind == Request::LoginCheck ? "the server did not accept the sign-in (invalid credentials)"
                                                                          : "the server did not accept the one-time code");
  if (status_ != 200) {
    LogLine why("the server answered the sign-in with HTTP ");
    why.u(status_);
    return fail(TunnelError::Protocol, why.view());
  }
  if (!parse_login_reply(text, &last_reply_)) {
    // An HTML page (the sign-in form again, with an error) instead of the "ret=" answer: refused.
    if (presentation::xml::Reader(text).next() != presentation::xml::Event::Eof && text.contains("<"))
      return fail(TunnelError::Authentication, "the server did not accept the sign-in");
    return fail(TunnelError::Protocol, "the server's answer to the sign-in cannot be read");
  }
  if (last_reply_.redir.contains("hostcheck")) return fail(TunnelError::Unsupported, kHostCheckUnsupported);
  if (last_reply_.has_tokeninfo) return answer_token(last_reply_);
  if (last_reply_.ret == 0)
    return fail(TunnelError::Authentication, kind == Request::LoginCheck ? "the server did not accept the user name or the password"
                                                                         : "the server did not accept the one-time code");
  if (last_reply_.ret == 1) return fail(TunnelError::Protocol, "the server says the sign-in succeeded but set no session cookie");
  LogLine why("the server answered the sign-in with ret=");
  why.u(last_reply_.ret).s(", which this client does not know");
  return fail(TunnelError::Authentication, why.view());
}

bool FortinetTunnel::after_sign_in() {
  auth_rounds_ = 0;
  redirects_ = 0;
  // (the cookies of the sign-in are not needed any more: from now on only the session's is sent)
  for (UniquePointer<Cookie>& c : cookies_) wipe_string(c->value);
  cookies_.clear();
  return send_request(Request::Index, "GET", "/remote/index", StringView());
}

bool FortinetTunnel::handle_config() {
  if (redirected_to_login()) return fail(TunnelError::Authentication, "the server no longer takes the session (it sends the client back to the sign-in)");
  if (status_ == 404) {
    // An old FortiOS without the XML configuration: PPP's own (IPCP's address and DNS servers), and everything through the tunnel.
    log("the server has no XML configuration (fortisslvpn_xml); using what PPP gives");
    have_config_ = false;
    return true;
  }
  if (status_ != 200) {
    LogLine why("the server refused the tunnel's configuration (HTTP ");
    why.u(status_).s(")");
    return fail(status_ == 401 || status_ == 403 ? TunnelError::Authentication : TunnelError::Protocol, why.view());
  }
  if (!parse_tunnel_config(StringView(body_.view()), &config_)) return fail(TunnelError::Protocol, "the server's tunnel configuration cannot be read");
  have_config_ = true;
  LogLine line("configuration: ");
  if (config_.fos_version[0]) line.s(StringView(config_.fos_version)).s(", ");
  if (config_.has_ipv4) line.s("address ").ip(IpAddress(config_.addresses.ipv4)).s(", ");
  if (config_.has_ipv6) line.s("IPv6 ").ip(IpAddress(config_.addresses.ipv6)).s("/").u(config_.addresses.ipv6_prefix).s(", ");
  line.u(config_.addresses.dns_count).s(" DNS, ").u(config_.addresses.route_count).s(" routes, ").u(config_.addresses.excluded_count).s(" excluded");
  if (config_.addresses.default_route) line.s(", everything through the tunnel");
  line.s(config_.dtls ? ", DTLS offered" : ", no DTLS");
  log(line.view());
  if (config_.routes_dropped) log(LogLine("routes left out (too many, or unreadable): ").u(config_.routes_dropped).view());
  if (config_.split_dns_rules) {
    LogLine split("split DNS: ");
    split.u(config_.addresses.dns_rule_count).s(config_.addresses.dns_rule_count == 1 ? " rule" : " rules");
    for (uint32_t r = 0; r < config_.addresses.dns_rule_count && r < TunnelAddresses::kMaxDnsRules; ++r) {
      const TunnelAddresses::DnsRule& rule = config_.addresses.dns_rules[r];
      split.s(r ? "; " : " (");
      for (uint32_t d = 0, n = rule.domain_count(); d < n; ++d) split.s(d ? "," : "").s(rule.domain_at(d));
      split.s(" ->");
      for (uint32_t k = 0; k < rule.dns_count && k < TunnelAddresses::kMaxDns; ++k) split.s(" ").ip(rule.dns[k]);
    }
    if (config_.addresses.dns_rule_count) split.s(")");
    if (config_.split_dns_dropped) split.s(", ").u(config_.split_dns_dropped).s(" left out (no domain, no server or no room)");
    log(split.view());
  }
  if (config_.auth_timeout) log(LogLine("the session lasts ").u(config_.auth_timeout).s(" seconds").view());
  if (config_.idle_timeout) log(LogLine("the server ends the session after ").u(config_.idle_timeout).s(" idle seconds").view());
  if (config_.tun_method && !config_.ppp_method) log("the server lists only the \"tun\" tunnel method; PPP is used, as every FortiGate takes");
  return true;
}

void FortinetTunnel::handle_response() {
  const Request kind = request_kind_;
  request_kind_ = Request::None;
  if (close_after_) close_link(link_);
  switch (kind) {
    case Request::Login: {
      if (status_ >= 300 && status_ < 400 && !location_.empty()) {
        if (++redirects_ > kMaxRedirects) [[unlikely]] return (void)fail(TunnelError::Protocol, "too many redirects");
        String path(alloc_);
        if (!follow(location_.view(), &path)) return;
        (void)send_login(path.view());
        return;
      }
      if (status_ == 404) return (void)fail(TunnelError::Unsupported, "the server has no FortiGate SSL VPN sign-in (/remote/login)");
      if (status_ != 200) {
        LogLine why("the server's sign-in page answered HTTP ");
        why.u(status_);
        return (void)fail(status_ == 401 || status_ == 403 ? TunnelError::Authentication : TunnelError::Protocol, why.view());
      }
      if (have_cookie()) {
        log("signed in with the client certificate");
        return (void)after_sign_in();
      }
      // FortiOS 7.4 and later: a page whose script sends the browser on (top.location="/remote/login?..."), followed like a redirect
      // (a script that sends the page to the path it already is at - a frame guard - is not a redirect: the sign-in goes on)
      StringView script_target;
      if (script_redirect(StringView(body_.view()), &script_target)) {
        String path(alloc_), target(alloc_);
        StringView here = login_path_.view(), there = script_target, query;
        (void)here.split_once('?', &here, &query);
        (void)there.split_once('?', &there, &query);
        if (!here.equals(there)) {
          if (++redirects_ > kMaxRedirects) [[unlikely]] return (void)fail(TunnelError::Protocol, "too many redirects");
          if (!target.assign(script_target)) [[unlikely]] return (void)fail(TunnelError::Internal, "out of memory");
          if (!follow(target.view(), &path)) return;
          log("the sign-in page sends the client on (a FortiOS 7.4 script redirect)");
          (void)send_login(path.view());
          return;
        }
      }
      if (auth_ == Auth::Saml) return (void)ask_sso();
      if (auth_ == Auth::Certificate && user_.empty())
        return (void)fail(TunnelError::Authentication, "the server did not sign in with the client certificate alone (it may want a user name)");
      return (void)send_logincheck();
    }
    case Request::LoginCheck:
    case Request::TwoFactor:
    case Request::HtmlForm: return (void)handle_logincheck(kind);
    case Request::SamlId:
      if (have_cookie()) {
        log("signed in with the single sign-on");
        return (void)after_sign_in();
      }
      return (void)fail(TunnelError::Authentication, "the server did not take the single sign-on's id (it may have expired)");
    case Request::Index:
      if (redirected_to_login() || status_ == 401 || status_ == 403)
        return (void)fail(TunnelError::Authentication, "the server did not take the session cookie");
      if (location_.view().contains("hostcheck") || StringView(body_.view()).contains("hostcheck_install"))
        return (void)fail(TunnelError::Unsupported, kHostCheckUnsupported);
      (void)send_request(Request::Allocate, "GET", "/remote/fortisslvpn", StringView());
      return;
    case Request::Allocate: {
      if (redirected_to_login()) return (void)fail(TunnelError::Authentication, "the server did not take the session cookie");
      if (status_ == 401 || status_ == 403) return (void)fail(TunnelError::Authentication, "the server allows this user no SSL VPN tunnel");
      if (status_ >= 400) log(LogLine("the tunnel allocation (/remote/fortisslvpn) answered HTTP ").u(status_).view());
      const bool v6 = ppp_config_.ipv6;
      (void)send_request(Request::Config, "GET", v6 ? StringView("/remote/fortisslvpn_xml?dual_stack=1") : StringView("/remote/fortisslvpn_xml"),
                         StringView());
      return;
    }
    case Request::Config:
      if (!handle_config()) return;
      start_tunnel();
      return;
    case Request::Logout:
      log(status_ >= 200 && status_ < 400 ? "signed out" : "the sign-out was not accepted");
      finish_closed(StringView());
      return;
    case Request::None: return;
  }
}

// ---------------------------------------------------------------- the tunnel

void FortinetTunnel::start_tunnel() {
  if (dtls_allowed_ && have_config_ && config_.dtls) return start_dtls();
  if (!dtls_allowed_ && have_config_ && config_.dtls) log("DTLS is offered but turned off (dtls 0): PPP over TLS");
  (void)open_tls_tunnel();
}

void FortinetTunnel::start_dtls() {
  close_dtls();
  step_ = Step::Dtls;
  dtls_tls_config_ = TlsConfig();
  dtls_tls_config_.server_name = server_name_[0] ? server_name_ : nullptr;
  dtls_tls_config_.random = env_.random;
  dtls_tls_config_.clock = env_.wall_clock;
  dtls_tls_config_.clock_context = env_.wall_clock_context;
  dtls_tls_config_.trust = trust_;
  dtls_tls_config_.verify_certificates = https_leaf_.size() == 0;
  if (env_.server_address.v6) {
    dtls_tls_config_.has_server_ipv6 = true;
    dtls_tls_config_.server_ipv6 = env_.server_address.ipv6;
  } else {
    dtls_tls_config_.server_ipv4 = env_.server_address.ipv4.value();
  }
  if (identity_.loaded()) dtls_tls_config_.client_identity = &identity_;
  DtlsClient::Config c;
  c.mode = DtlsClient::Mode::Certificate;
  c.version = DtlsClient::kDtls12;
  c.tls = &dtls_tls_config_;
  c.peer_ipv4 = env_.server_address.v6 ? 0 : env_.server_address.ipv4.value();
  c.pinned_leaf = https_leaf_.view();
  udp_ = env_.transport->udp_open_families(0, env_.server_address.v6 ? IpFamilies::V6 : IpFamilies::V4);
  if (!udp_) udp_ = env_.transport->udp_open(0);
  dtls_ = UniquePointer<DtlsClient>::make(alloc_, *env_.random, *this, alloc_);
  const uint64_t t = now();
  const uint64_t limit = have_config_ && config_.client_hello_timeout ? uint64_t{config_.client_hello_timeout} * 1000 : kDtlsAttemptMs;
  dtls_deadline_ = t + (limit < kDtlsAttemptMs ? limit : kDtlsAttemptMs);
  if (!udp_ || !dtls_ || !dtls_->start(c, t)) return dtls_fallback(dtls_ ? StringView(dtls_->failure()) : StringView("no UDP socket"));
  log("DTLS: connecting");
}

bool FortinetTunnel::send_datagram(ConstByteView datagram) {
  if (!udp_) return false;
  return udp_->send_to_ip(env_.server_address, env_.port, datagram);
}

void FortinetTunnel::deliver(ConstByteView record) {
  if (!dtls_ready_) {
    StringView status;
    const int r = parse_server_hello(record, &status);
    if (r == 1) {
      dtls_ready_ = true;
      LogLine line("DTLS: up (");
      line.s(dtls_->suite() ? dtls_->suite()->name : "").s(")");
      log(line.view());
      if (!start_ppp(Carrier::Dtls)) return;
      return;
    }
    LogLine why;
    if (r == 0) why.s("the server refused the tunnel over DTLS (").s(status).s(")");
    else why.s("the server's DTLS answer is not a svrhello");
    // (from within the DTLS client's receive(): it is closed after it returns, in serve_dtls())
    dtls_ready_ = false;
    dtls_hello_sent_ = false;
    dtls_deadline_ = 1;   // (falls back at once)
    log(why.view());
    return;
  }
  // PPP frames, each with its header (one or more in a record)
  ConstByteView rest = record;
  while (!rest.empty()) {
    ConstByteView ppp;
    uint64_t total = 0;
    if (read_frame(rest, &ppp, &total) != 1) [[unlikely]] {
      ++dropped_;
      return;
    }
    if (engine_ && !ppp.empty()) engine_->input(ppp, now());
    rest = rest.subview(total);
  }
}

void FortinetTunnel::serve_dtls() {
  if (!dtls_ || !udp_) return;
  const uint64_t t = now();
  uint8_t buffer[2048];
  IpAddress from;
  uint16_t port = 0;
  uint32_t n = 0;
  while (dtls_ && udp_ && udp_->receive_from_ip(ByteView(buffer), &from, &port, &n)) {
    if (from != env_.server_address || port != env_.port) continue;
    dtls_->receive(ConstByteView(buffer, n), t);
    if (tunnel_finished(state_)) return;
  }
  if (!dtls_) return;
  dtls_->tick(t);
  const DtlsClient::State s = dtls_->state();
  if (s == DtlsClient::State::Failed || s == DtlsClient::State::Closed) {
    LogLine why;
    if (s == DtlsClient::State::Closed) why.s("the server closed the DTLS session");
    else why.s(dtls_->failure());
    if (dtls_->certificate_refused()) why.s(" (the DTLS certificate was refused)");
    if (step_ == Step::Logout) return close_dtls();
    if (carrier_ == Carrier::Dtls) return carrier_lost(why.view());
    return dtls_fallback(why.view());
  }
  if (s == DtlsClient::State::Established && !dtls_hello_sent_ && !dtls_ready_ && dtls_deadline_ != 1) {
    if (!have_cookie() || !build_client_hello(cookie_.view(), &dtls_datagram_) || !dtls_->send_application(dtls_datagram_.view())) {
      for (uint8_t& b : dtls_datagram_.writable_view()) b = 0;
      return dtls_fallback("the DTLS hello could not be sent");
    }
    for (uint8_t& b : dtls_datagram_.writable_view()) b = 0;
    dtls_datagram_.clear();
    dtls_hello_sent_ = true;
  }
  if (!dtls_ready_ && t >= dtls_deadline_) return dtls_fallback(dtls_deadline_ == 1 ? StringView("the server refused DTLS") : StringView("DTLS did not come up in time"));
}

void FortinetTunnel::dtls_fallback(StringView why) {
  LogLine line("DTLS: ");
  line.s(why).s("; PPP over TLS");
  log(line.view());
  close_dtls();
  (void)open_tls_tunnel();
}

bool FortinetTunnel::open_tls_tunnel() {
  step_ = Step::Tunnel;
  tunnel_request_sent_ = tunnel_frames_seen_ = false;
  if (!have_cookie()) [[unlikely]] return fail(TunnelError::Internal, "no session cookie");
  if (!open_link(tunnel_, false)) return fail(TunnelError::Unreachable, "could not open a connection to the server");
  String& r = request_;
  r.clear();
  const bool ok = r.append("GET /remote/sslvpn-tunnel HTTP/1.1\r\nHost: ") && r.append(host_header_.view()) && r.append("\r\nUser-Agent: ") &&
                  r.append(user_agent_.view()) && r.append("\r\nCookie: SVPNCOOKIE=") && r.append(cookie_.view()) && r.append("\r\n\r\n") &&
                  tunnel_->out.append(r.view().bytes());
  wipe_string(r);
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return true;
}

void FortinetTunnel::serve_tls_tunnel() {
  if (!tunnel_) return;
  TunnelError e = TunnelError::None;
  const char* why = "";
  if (!pump(tunnel_, &e, &why)) {
    if (tunnel_finished(state_)) return;
    if (step_ == Step::Logout) return close_link(tunnel_);
    if (carrier_ == Carrier::Tls && engine_ && engine_->running()) return carrier_lost(why);
    fail(e, why);
    return;
  }
  // Once the request is out (TLS up), the PPP link starts: the server answers with frames, or with HTTP if it refuses.
  if (tunnel_->ready && !tunnel_request_sent_ && tunnel_->out.size() == 0) {
    tunnel_request_sent_ = true;
    if (!start_ppp(Carrier::Tls)) return;
  }
  ByteQueue& in = tunnel_->in;
  if (!tunnel_frames_seen_ && in.size() >= 5) {
    if (StringView(in.view().first(5)).equals("HTTP/")) {
      const StringView text(in.view());
      const uint64_t end = anyconnect::find_head_end(text);
      if (end == 0 && in.size() < 4096 && !tunnel_->socket->peer_closed()) return;
      if (end && anyconnect::parse_http_head(text.first(end), &head_)) {
        LogLine line("the server refused the tunnel (HTTP ");
        line.u(head_.status).s(")");
        return (void)fail(head_.status == 401 || head_.status == 403 ? TunnelError::Authentication : TunnelError::Protocol, line.view());
      }
      return (void)fail(TunnelError::Protocol, "the server refused the tunnel");
    }
    tunnel_frames_seen_ = true;
  }
  while (tunnel_frames_seen_ && tunnel_) {
    ConstByteView ppp;
    uint64_t total = 0;
    const int r = read_frame(in.view(), &ppp, &total);
    if (r == 0) break;
    if (r < 0) [[unlikely]] return (void)fail(TunnelError::Protocol, "the server sent something that is not a Fortinet PPP frame");
    if (engine_ && !ppp.empty()) engine_->input(ppp, now());
    if (tunnel_finished(state_) || !tunnel_) return;
    in.consume(total);
  }
  if (tunnel_ && tunnel_->socket->peer_closed() && in.size() == 0) {
    if (step_ == Step::Logout) return close_link(tunnel_);
    if (carrier_ == Carrier::Tls && engine_ && engine_->running()) return carrier_lost("the server closed the tunnel's connection");
    if (engine_ && engine_->phase() == ppp::PppEngine::Phase::Closed) return;   // (serve_ppp() sees it)
    fail(TunnelError::Protocol, "the server closed the tunnel's connection before PPP was up");
  }
}

bool FortinetTunnel::start_ppp(Carrier carrier) {
  // The largest PPP frame that fits one 1500-byte IP packet with what goes around it, over TLS and, when it is used, over DTLS: the smaller
  // of the two, and never more than before, so the tunnel's MTU stays the same when DTLS goes over to TLS (the network stack above keeps
  // the MTU it was given when the tunnel came up).
  const uint32_t ip = env_.server_address.v6 ? 40 : 20;
  const uint32_t tls_around = ip + 20 + kTlsOverhead + kFrameHeader;
  const uint32_t dtls_around = ip + 8 + (dtls_ ? dtls_->overhead() : 64) + kFrameHeader;
  const uint32_t around = carrier == Carrier::Dtls && dtls_around > tls_around ? dtls_around : tls_around;
  uint16_t mtu = static_cast<uint16_t>(1500 - around);
  if (link_mtu_ && link_mtu_ < mtu) mtu = link_mtu_;
  link_mtu_ = mtu;
  ppp::PppConfig config = ppp_config_;
  config.link_mtu = mtu;
  if (engine_) engine_->statistics(&base_stats_);
  engine_ = UniquePointer<ppp::PppEngine>::make(alloc_, alloc_, config, *this, *env_.sink, *env_.secrets, *env_.random);
  carrier_ = carrier;
  if (!engine_) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  // (FortiGates do not ask PPP to sign in; the name is only what LCP would send if one did)
  if (!engine_->start(user_.empty() ? StringView("fortinet") : user_.view(), now())) return fail(engine_->error(), engine_->error_text());
  set_description();
  return true;
}

bool FortinetTunnel::queue_frame_bytes(ConstByteView header, ConstByteView frame, bool control) {
  if (!tunnel_) return false;
  if (!control && tunnel_->out.size() > kMaxQueued) {
    ++dropped_;
    return false;
  }
  if (!tunnel_->out.append(header) || !tunnel_->out.append(frame)) [[unlikely]] {
    ++dropped_;
    return false;
  }
  for (uint32_t n; tunnel_->out.size() && (n = tunnel_->socket->send(tunnel_->out.view())) > 0;) tunnel_->out.consume(n);
  return true;
}

bool FortinetTunnel::send_frame(ConstByteView frame) {
  if (frame.size() > kMaxFrame || frame.empty()) [[unlikely]] {
    ++dropped_;
    return false;
  }
  uint8_t header[kFrameHeader];
  write_frame_header(static_cast<uint16_t>(frame.size()), header);
  if (carrier_ == Carrier::Dtls) {
    if (!dtls_ || !dtls_ready_) return false;
    frame_.clear();
    if (!frame_.append(ConstByteView(header)) || !frame_.append(frame)) [[unlikely]] return false;
    return dtls_->send_application(frame_.view());
  }
  if (carrier_ != Carrier::Tls || !tunnel_request_sent_) return false;
  // Control protocols (LCP, IPCP, IPV6CP: 0x8000 and up) are never dropped for a full queue; data is.
  const ConstByteView body = frame.size() >= 2 && frame[0] == 0xFF && frame[1] == 0x03 ? frame.subview(2) : frame;
  const bool control = body.size() >= 1 && (body[0] & 0x80) != 0;
  return queue_frame_bytes(ConstByteView(header), frame, control);
}

// What the tunnel gives: PPP's addresses, with the XML configuration's routes, DNS servers, domain and IPv6 address over them.
void FortinetTunnel::update_addresses() {
  if (!engine_) return;
  const TunnelAddresses& p = engine_->addresses();
  TunnelAddresses a = p;
  if (have_config_) {
    const TunnelAddresses& x = config_.addresses;
    a.dns_count = 0;
    for (uint32_t i = 0; i < x.dns_count; ++i) (void)a.add_dns(x.dns[i]);
    for (uint32_t i = 0; i < p.dns_count; ++i) (void)a.add_dns(p.dns[i]);
    a.route_count = a.excluded_count = 0;
    for (uint32_t i = 0; i < x.route_count; ++i) (void)a.add_route(x.routes[i]);
    for (uint32_t i = 0; i < x.excluded_count; ++i) (void)a.add_excluded(x.excluded[i]);
    a.default_route = x.default_route;
    for (uint32_t i = 0, n = x.domain_count(); i < n; ++i) (void)a.add_domain(x.domain_at(i));
    a.dns_rule_count = 0;
    for (uint32_t i = 0; i < x.dns_rule_count && i < TunnelAddresses::kMaxDnsRules; ++i) a.dns_rules[a.dns_rule_count++] = x.dns_rules[i];
    if (config_.has_ipv6 && a.ipv6.is_unspecified()) {
      a.ipv6 = x.ipv6;
      a.ipv6_prefix = x.ipv6_prefix;
    }
  } else {
    a.default_route = true;
  }
  addresses_ = a;
}

void FortinetTunnel::serve_ppp() {
  if (!engine_) return;
  const uint64_t t = now();
  engine_->poll(t);
  if (step_ == Step::Logout) return;   // (stopping: the Terminate-Request goes out while the sign-out is under way)
  if (engine_->running()) update_addresses();
  switch (engine_->phase()) {
    case ppp::PppEngine::Phase::Running:
      {
        if (state_ == TunnelState::Connecting) {
          state_ = TunnelState::Up;
          set_description();
          LogLine line("up: ");
          line.ip(IpAddress(addresses_.ipv4));
          if (!addresses_.ipv6.is_unspecified()) line.s(", ").ip(IpAddress(addresses_.ipv6));
          line.s(", MTU ").u(addresses_.mtu).s(carrier_ == Carrier::Dtls ? ", over DTLS" : ", over TLS");
          log(line.view());
        }
      }
      return;
    case ppp::PppEngine::Phase::Failed:
      if (state_ == TunnelState::Up && engine_->error() == TunnelError::Timeout) return carrier_lost(engine_->error_text());
      fail(engine_->error(), engine_->error_text());
      return;
    case ppp::PppEngine::Phase::Closed:
      log("the server ended the PPP link");
      if (state_ == TunnelState::Up) state_ = TunnelState::Closing;
      return begin_logout();
    default:
      return;
  }
}

// The tunnel's connection (TLS, or DTLS) was lost while up: opened again with the cookie when the server allows that.
void FortinetTunnel::carrier_lost(StringView why) {
  const uint64_t t = now();
  if (t - reopen_window_start_ > kReopenWindowMs) {
    reopen_window_start_ = t;
    reopens_ = 0;
  }
  const bool dtls = carrier_ == Carrier::Dtls;
  const bool allowed = have_config_ && config_.reconnect_without_reauth && reopens_ < kMaxReopens;
  if (!allowed && !dtls) {
    LogLine line(why);
    line.s(have_config_ && config_.reconnect_without_reauth ? " (it dropped too often)" : "");
    fail(TunnelError::Timeout, line.view());
    return;
  }
  if (!allowed) {
    // (DTLS lost: TLS is the fallback the server always has, opened with the same session)
    LogLine line("DTLS: ");
    line.s(why).s("; PPP over TLS");
    log(line.view());
  } else {
    LogLine line(why);
    line.s("; opening the tunnel again");
    log(line.view());
  }
  ++reopens_;
  // (the old link's PPP is over: its counts are kept, and a new engine starts on the new connection)
  if (engine_) {
    engine_->statistics(&base_stats_);
    engine_ = UniquePointer<ppp::PppEngine>();
  }
  close_dtls();
  close_link(tunnel_);
  carrier_ = Carrier::None;
  (void)open_tls_tunnel();
}

void FortinetTunnel::begin_logout(bool keep_tunnel) {
  if (!keep_tunnel) {
    if (engine_ && !engine_->finished()) engine_->lower_down(TunnelError::None, StringView());
    close_dtls();
    close_link(tunnel_);
    carrier_ = Carrier::None;
  }
  if (!have_cookie()) return finish_closed("closed");
  state_ = TunnelState::Closing;
  step_ = Step::Logout;
  close_after_ = true;   // (a new connection: the old one may be in any state)
  if (!send_request(Request::Logout, "GET", "/remote/logout", StringView())) return finish_closed("closed");
  request_deadline_ = now() + kLogoutTimeoutMs;
}

void FortinetTunnel::poll() {
  if (tunnel_finished(state_) || state_ == TunnelState::Idle) return;
  serve_http();
  if (tunnel_finished(state_)) return;
  serve_dtls();
  if (tunnel_finished(state_)) return;
  serve_tls_tunnel();
  if (tunnel_finished(state_)) return;
  if (step_ == Step::Tunnel || step_ == Step::Dtls || step_ == Step::Logout) serve_ppp();
}

bool FortinetTunnel::send_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up || !engine_ || !engine_->running()) return false;
  return engine_->send_ip(ip_packet, now());
}

void FortinetTunnel::stop() {
  if (tunnel_finished(state_)) return;
  if (state_ == TunnelState::Idle) {
    state_ = TunnelState::Closed;
    return;
  }
  if (step_ == Step::Logout) return;
  state_ = TunnelState::Closing;
  request_kind_ = Request::None;
  // LCP Terminate-Request over the tunnel and, at the same time, the sign-out on a new HTTPS connection (a goodbye must fit in the moment
  // the manager gives it); the tunnel is closed once the server answers the sign-out.
  const bool ppp_up = engine_ && !engine_->finished();
  if (ppp_up) engine_->close(now());
  begin_logout(ppp_up);
}

UniquePointer<IVpnTunnel> make_fortinet_tunnel(const TunnelEnvironment& env) {
  if (!env.allocator) return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>(UniquePointer<FortinetTunnel>::make(*env.allocator, env));
}

}  // namespace network::vpn
