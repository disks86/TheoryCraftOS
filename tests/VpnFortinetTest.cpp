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

// The Fortinet SSL VPN tunnel against a FortiGate written here from the protocol (as openconnect's fortinet.c and openfortivpn speak it):
// HTTPS (the TLS 1.2 test server of OpenConnectTestTls.hpp) with /remote/login, /remote/logincheck and its two-factor answers (FortiToken
// "tokeninfo", FortiToken Mobile push, the older HTML form), single sign-on by a pasted cookie or id, a client certificate alone,
// /remote/index, /remote/fortisslvpn and the XML configuration; then PPP (VpnPppPeer, no sign-in, no compression) in the 6-byte framing over
// TLS (GET /remote/sslvpn-tunnel) or over DTLS 1.2 with a certificate and the clthello / svrhello exchange, falling back to TLS; reopening
// the tunnel with the cookie; and /remote/logout. Real TCP and UDP cross it (VpnBed). Then the failures, every parser truncated and
// bit-flipped, and the tunnel run by VpnManager.
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Network/HostTrust.hpp"
#include "Network/NetworkStackSet.hpp"
#include "Network/Vpn/Fortinet/Fortinet.hpp"
#include "Network/Vpn/Fortinet/FortinetProtocol.hpp"
#include "Network/Vpn/Ppp/PppSettings.hpp"
#include "Network/Vpn/VpnManager.hpp"
#include "Network/Vpn/VpnProfiles.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "OpenConnectTestTls.hpp"
#include "VpnHarness.hpp"
#include "VpnPppPeer.hpp"

using namespace network;
using namespace network::vpn;
using namespace vpntest;
using octest::Bytes;

static int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

static std::string str(StringView v) { return std::string(v.data(), v.size()); }
static bool has_log(const LogSink& logs, const char* needle) {
  for (const std::string& l : logs.lines)
    if (l.find(needle) != std::string::npos) return true;
  return false;
}
static std::string hex_of(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}
static std::string read_file(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
static std::string url_decode(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
      i += 2;
    } else {
      out += s[i] == '+' ? ' ' : s[i];
    }
  }
  return out;
}
static std::map<std::string, std::string> form_of(const std::string& body) {
  std::map<std::string, std::string> m;
  size_t at = 0;
  while (at <= body.size()) {
    size_t amp = body.find('&', at);
    if (amp == std::string::npos) amp = body.size();
    const std::string pair = body.substr(at, amp - at);
    const size_t eq = pair.find('=');
    if (eq != std::string::npos) m[url_decode(pair.substr(0, eq))] = url_decode(pair.substr(eq + 1));
    at = amp + 1;
  }
  return m;
}

// ---------------------------------------------------------------- a FortiGate

enum class TwoFactor { None, Token, Push, Html };
enum class Carrier { None, Tls, Dtls };

struct FortiGate {
  VpnBed& bed;
  TestAllocator alloc;
  TestRandom random{91};
  Bytes cert, other_cert;
  uint8_t key[32], other_key[32];
  std::string name = "vpn.example.test";
  SharedPointer<ITcpSocket> listener;
  SharedPointer<IUdpSocket> udp;
  // behaviour
  std::string user = "alice", password = "secret", realm = "staff", otp = "654321", sso_id = "a1b2c3";
  TwoFactor two_factor = TwoFactor::None;
  bool wrong_password_405 = false;     // a refused password as HTTP 405 (else "ret=0")
  bool certificate_sign_in = false;    // /remote/login sets the cookie for a connection that showed a client certificate
  bool tls_request_cert = false;
  bool offer_dtls = true, dtls_refuse = false, drop_udp = false, dtls_wrong_cert = false;
  bool reconnect_without_reauth = true;
  bool xml_404 = false, bad_xml = false, bad_logincheck = false, hostcheck = false, hostcheck_index = false, refuse_tunnel = false, bad_frames = false, dead = false;
  uint32_t client_hello_timeout = 10;
  std::string html_action = "/remote/logincheck";   // where the second factor's HTML form posts
  std::string login_location;          // GET /remote/login answers 302 with this Location (another server)
  bool script_redirect_once = false;   // FortiOS 7.4: the first sign-in page is a script that sends the browser on (top.location="...")
  bool frame_guard = false;            // the sign-in page has a script that names its own address (not a redirect)
  // what happened
  std::vector<std::string> requests;
  std::vector<std::map<std::string, std::string>> logincheck_forms;
  std::string cookie, last_user_agent, last_host;
  std::vector<std::string> cookie_headers;   // the Cookie header of each request ("" for none)
  Bytes client_cert_seen;
  int logouts = 0, tls_tunnels = 0, dtls_tunnels = 0, dtls_hellos = 0, lcp_compression_asked = 0, bad_headers = 0, frames_tls = 0, frames_dtls = 0;
  int tunnel_requests_rejected = 0;

  struct Conn {
    SharedPointer<ITcpSocket> socket;
    std::unique_ptr<octest::TlsServer> tls;
    Bytes pending, app;
    bool tunnel = false, closed = false;
  };
  std::vector<std::unique_ptr<Conn>> conns;
  Conn* tunnel = nullptr;
  std::unique_ptr<octest::DtlsServer> dtls;
  bool dtls_open = false;   // the svrhello was sent: frames follow
  IpAddress client_udp;
  uint16_t client_udp_port = 0;
  std::unique_ptr<PppPeer> peer;
  Carrier carrier = Carrier::None;

  explicit FortiGate(VpnBed& b, const char* host = "vpn.example.test", uint16_t port = 443) : bed(b), name(host) {
    cert = octest::make_test_certificate(random, name.c_str(), key);
    other_cert = octest::make_test_certificate(random, name.c_str(), other_key);
    listener = bed.lan.b.tcp_open();
    assert(listener && listener->listen(port));
    udp = bed.lan.b.udp_open(port);
    assert(udp);
  }
  uint64_t now() const { return bed.lan.clock.us / 1000; }

  static std::string header(const std::string& head, const std::string& n) {
    size_t at = 0;
    while ((at = head.find("\r\n", at)) != std::string::npos) {
      at += 2;
      const size_t colon = head.find(':', at), end = head.find("\r\n", at);
      if (colon == std::string::npos || end == std::string::npos || colon > end) continue;
      if (strcasecmp(head.substr(at, colon - at).c_str(), n.c_str()) == 0) {
        size_t v = colon + 1;
        while (v < end && head[v] == ' ') ++v;
        return head.substr(v, end - v);
      }
    }
    return "";
  }
  void send_tls(Conn& c, const std::string& text) { c.tls->send_application(ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size())); }
  void respond(Conn& c, const std::string& status, const std::string& headers, const std::string& body, const char* type = "text/html") {
    send_tls(c, "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + headers + "\r\n" + body);
  }
  bool has_session(const std::string& head) const { return !cookie.empty() && header(head, "Cookie").find("SVPNCOOKIE=" + cookie) != std::string::npos; }
  std::string new_session() {
    uint8_t token[24];
    random.fill(ByteView(token, sizeof token));
    cookie = hex_of(token, sizeof token);
    return "Set-Cookie: SVPNCOOKIE=" + cookie + "; path=/; secure; httponly\r\n";
  }

  std::string config_xml(bool v6) const {
    std::string x = "<?xml version='1.0' encoding='utf-8'?>\n<sslvpn-tunnel ver='2' dtls='" + std::string(offer_dtls ? "1" : "0") +
                    "' patch='1'>\n<dtls-config heartbeat-interval='10' heartbeat-fail-count='10' heartbeat-idle-timeout='10' client-hello-timeout='" +
                    std::to_string(client_hello_timeout) + "' />\n<tunnel-method value='ppp' />\n<tunnel-method value='tun' />\n"
                    "<fos platform='FG100F' major='7' minor='2' patch='5' build='1517' branch='1517' />\n"
                    "<auth-timeout val='28800' />\n<idle-timeout val='300' />\n<auth-ses tun-connect-without-reauth='" +
                    std::string(reconnect_without_reauth ? "1" : "0") + "' check-src-ip='1' tun-user-ses-timeout='30' />\n"
                    "<client-config save-password='off' keep-alive='off' auto-connect='off' />\n"
                    "<ipv4>\n<dns ip='10.99.0.53' />\n<dns ip='10.99.0.54' domain='corp.example' />\n"
                    "<split-dns domains='intranet.example,lab.example' dnsserver1='10.99.0.55' dnsserver2='' />\n"
                    "<split-dns domains='*.dev.example; Build.Dev.Example.' dnsserver1='10.99.0.56' dnsserver2='10.99.0.57' />\n"
                    "<split-dns dnsserver1='10.99.0.58' />\n"
                    "<assigned-addr ipv4='10.99.0.2' />\n<split-tunnel-info>\n<addr ip='10.99.0.0' mask='255.255.255.0' />\n"
                    "<addr ip='172.16.0.0' mask='255.240.0.0' />\n</split-tunnel-info>\n<split-tunnel-info negate='1'>\n"
                    "<addr ip='10.99.0.200' mask='255.255.255.255' />\n</split-tunnel-info>\n</ipv4>\n";
    if (v6)
      x += "<ipv6>\n<dns ipv6='fd99::53' />\n<assigned-addr ipv6='fd99::2' prefix-len='64' />\n<split-tunnel-info>\n"
           "<addr ipv6='fd99::' prefix-len='64' />\n</split-tunnel-info>\n</ipv6>\n";
    return x + "<idle-timeout val='300' />\n</sslvpn-tunnel>\n";
  }

  void handle_logincheck(Conn& c, const std::string& body) {
    const auto f = form_of(body);
    logincheck_forms.push_back(f);
    auto get = [&](const char* k) {
      auto it = f.find(k);
      return it == f.end() ? std::string() : it->second;
    };
    if (bad_logincheck) return respond(c, "200 OK", "", "this is not an answer");
    if (get("realm") != realm) return respond(c, "200 OK", "", "ret=0,redir=/remote/login?&err=sslvpn_login_permission_denied");
    // the second factor's answer
    if (f.count("code") || f.count("ftmpush") || (two_factor == TwoFactor::Html && f.count("magic"))) {
      bool ok = false;
      if (two_factor == TwoFactor::Html) ok = get("magic") == "1-777" && get("reqid") == "9" && get("credential") == otp && get("username") == user;
      else if (two_factor == TwoFactor::Push && get("ftmpush") == "1") ok = get("reqid") == "5" && get("polid") == "1-1-26" && get("grp") == "staff";
      else ok = get("reqid") == "5" && get("polid") == "1-1-26" && get("grp") == "staff" && get("portal") == "full-access" && get("magic") == "1-12345" &&
                get("code") == otp && get("peer") == "alice-peer";
      if (!ok) return respond(c, "200 OK", "", "ret=0,redir=/remote/login");
      return respond(c, "200 OK", new_session(), "ret=1,redir=/remote/fortisslvpn_xml");
    }
    if (get("username") != user || get("credential") != password) {
      if (wrong_password_405) return respond(c, "405 Method Not Allowed", "", "");
      return respond(c, "200 OK", "", "ret=0,redir=/remote/login?&err=sslvpn_login_permission_denied");
    }
    if (hostcheck) return respond(c, "200 OK", new_session(), "ret=1,redir=/remote/hostcheck_install?auth_type=1&user=alice");
    switch (two_factor) {
      case TwoFactor::Token:
        return respond(c, "200 OK", "",
                       "ret=2,reqid=5,polid=1-1-26,grp=staff,portal=full-access,peer=alice-peer,magic=1-12345,tokeninfo=,chal_msg=Enter the code, "
                       "from your FortiToken:");
      case TwoFactor::Push:
        return respond(c, "200 OK", "", "ret=2,reqid=5,polid=1-1-26,grp=staff,portal=full-access,peer=alice-peer,magic=1-12345,tokeninfo=ftm_push,chal_msg=");
      case TwoFactor::Html:
        return respond(c, "401 Unauthorized", "",
                       "<html><body><FORM action=\"" + html_action + "\" method=\"post\" name=\"f\">Please enter the code sent by <b>e-mail</b>"
                       "<INPUT type=\"hidden\" name=\"magic\" value=\"1-777\"><input type=hidden name=reqid value=9>"
                       "<input type=\"hidden\" name=\"username\" value=\"alice\"><input type=\"password\" name=\"credential\" size=\"20\">"
                       "<input type=\"submit\" value=\"OK\"></form></body></html>");
      case TwoFactor::None: break;
    }
    return respond(c, "200 OK", new_session(), "ret=1,redir=/remote/fortisslvpn_xml");
  }

  void handle_request(Conn& c, const std::string& head, const std::string& body) {
    const std::string line = head.substr(0, head.find("\r\n"));
    requests.push_back(line);
    last_user_agent = header(head, "User-Agent");
    last_host = header(head, "Host");
    cookie_headers.push_back(header(head, "Cookie"));
    const size_t sp = line.find(' '), sp2 = line.rfind(' ');
    const std::string method = line.substr(0, sp), path = line.substr(sp + 1, sp2 - sp - 1);
    if (line.substr(sp2 + 1) != "HTTP/1.1") return respond(c, "400 Bad Request", "", "");
    for (auto& k : conns)
      if (k->tls && !k->tls->client_certificate.empty()) client_cert_seen = k->tls->client_certificate;
    if (path.rfind("/remote/login", 0) == 0 && method == "GET") {
      if (path.find("realm=" + realm) == std::string::npos) return respond(c, "200 OK", "", "<html>no realm</html>");
      if (certificate_sign_in && !c.tls->client_certificate.empty()) return respond(c, "200 OK", new_session(), "<html>signed in</html>");
      if (!login_location.empty()) return respond(c, "302 Found", "Location: " + login_location + "\r\n", "");
      if (script_redirect_once) {
        script_redirect_once = false;
        return respond(c, "200 OK", "", "<html><head><script language=\"javascript\">top.location=\"/remote/login/?realm=" + realm +
                                            "&lang=en\";</script></head></html>");
      }
      if (frame_guard)
        return respond(c, "200 OK", "", "<html><script>if (top != self) top.location=\"/remote/login\";</script><form>login</form></html>");
      return respond(c, "200 OK", "Set-Cookie: SVPNTMPCOOKIE=tmp1; path=/\r\n",
                     "<html><head><script>var x=1;</script></head><body><form>login</form></body></html>");
    }
    if (path == "/remote/logincheck" && method == "POST") return handle_logincheck(c, body);
    if (path.rfind("/remote/saml/auth_id?id=", 0) == 0) {
      if (path.substr(24) == sso_id) return respond(c, "200 OK", new_session(), "<html>ok</html>");
      return respond(c, "200 OK", "", "<html>expired</html>");
    }
    if (path == "/remote/logout") {
      if (has_session(head)) {
        ++logouts;
        cookie.clear();
      }
      return respond(c, "200 OK", "Set-Cookie: SVPNCOOKIE=; path=/; expires=Thu, 01 Jan 1970 00:00:00 GMT\r\n", "<html>bye</html>");
    }
    if (!has_session(head)) {
      if (path == "/remote/sslvpn-tunnel") {
        ++tunnel_requests_rejected;
        return send_tls(c, "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n");
      }
      return respond(c, "302 Found", "Location: /remote/login?lang=en\r\n", "");
    }
    if (path == "/remote/index" && hostcheck_index) return respond(c, "302 Found", "Location: /remote/hostcheck_install?auth_type=1&user=alice\r\n", "");
    if (path == "/remote/index") return respond(c, "200 OK", "", "<html>portal</html>");
    if (path == "/remote/fortisslvpn") return respond(c, "200 OK", "", "<html>allocated</html>");
    if (path.rfind("/remote/fortisslvpn_xml", 0) == 0) {
      if (xml_404) return respond(c, "404 Not Found", "", "");
      if (bad_xml) return respond(c, "200 OK", "", "<sslvpn-tunnel><ipv4><assigned-addr ipv4='10.99.0.999'/></ipv4></sslvpn-tunnel>", "text/xml");
      return respond(c, "200 OK", "", config_xml(path.find("dual_stack=1") != std::string::npos), "text/xml");
    }
    if (path == "/remote/sslvpn-tunnel") {
      if (refuse_tunnel) return send_tls(c, "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n");
      if (tunnel && tunnel != &c) tunnel->closed = true;
      tunnel = &c;
      c.tunnel = true;
      ++tls_tunnels;
      start_peer(Carrier::Tls);
      return;
    }
    respond(c, "404 Not Found", "", "");
  }

  void start_peer(Carrier how) {
    carrier = how;
    peer = std::make_unique<PppPeer>();
    peer->auth = PppPeer::Auth::None;
    peer->compress = false;
    peer->mppe = PppPeer::Mppe::Off;
    peer->send = [this](const std::vector<uint8_t>& f) { frame_out(f); };
    peer->deliver = [this](const uint8_t* p, size_t n) { bed.tunnel_b.deliver(ConstByteView(p, n)); };
    peer->start(now());
  }
  void frame_out(const std::vector<uint8_t>& f) {
    Bytes frame;
    octest::put16(frame, f.size() + 6);
    octest::put16(frame, bad_frames ? 0x5051 : 0x5050);
    octest::put16(frame, f.size());
    frame.insert(frame.end(), f.begin(), f.end());
    if (carrier == Carrier::Dtls && dtls) {
      dtls->send_application(octest::cv(frame));
      flush_dtls();
    } else if (carrier == Carrier::Tls && tunnel) {
      tunnel->tls->send_application(octest::cv(frame));
    }
  }
  void frame_in(const uint8_t* p, size_t n) {
    // FortiGates refuse PFC and ACFC: the client must not ask for them
    if (n >= 8 && p[0] == 0xFF && p[1] == 0x03 && p[2] == 0xC0 && p[3] == 0x21 && p[4] == 1) {
      for (size_t at = 8; at + 2 <= n && p[at + 1] >= 2; at += p[at + 1]) lcp_compression_asked += p[at] == 7 || p[at] == 8;
    }
    if (peer) peer->input(p, n);
  }
  // Frames from a byte stream (TLS) or a record (DTLS): false when one is not Fortinet's.
  bool frames(Bytes& in, bool dtls_record) {
    while (in.size() >= 6) {
      const size_t total = size_t(in[0]) << 8 | in[1], magic = size_t(in[2]) << 8 | in[3], length = size_t(in[4]) << 8 | in[5];
      if (magic != 0x5050 || total != length + 6) {
        ++bad_headers;
        return false;
      }
      if (in.size() < total) return !dtls_record;
      dtls_record ? ++frames_dtls : ++frames_tls;
      frame_in(in.data() + 6, length);
      in.erase(in.begin(), in.begin() + total);
    }
    return true;
  }

  void flush(Conn& c) {
    Bytes out = c.tls->take_output();
    c.pending.insert(c.pending.end(), out.begin(), out.end());
    while (!c.pending.empty()) {
      const uint32_t n = c.socket->send(ConstByteView(c.pending.data(), c.pending.size()));
      if (!n) break;
      c.pending.erase(c.pending.begin(), c.pending.begin() + n);
    }
  }
  void serve_conn(Conn& c) {
    uint8_t buffer[8192];
    for (uint32_t n; (n = c.socket->receive(ByteView(buffer))) > 0;)
      if (!c.tls->receive(ConstByteView(buffer, n))) c.closed = true;
    Bytes got = c.tls->take_application();
    c.app.insert(c.app.end(), got.begin(), got.end());
    while (!c.closed) {
      if (c.tunnel) {
        if (!frames(c.app, false)) c.closed = true;
        break;
      }
      const std::string text(c.app.begin(), c.app.end());
      const size_t end = text.find("\r\n\r\n");
      if (end == std::string::npos) break;
      const std::string head = text.substr(0, end + 2);
      const std::string length = header(head, "Content-Length");
      const size_t body_length = length.empty() ? 0 : std::stoul(length);
      if (text.size() < end + 4 + body_length) break;
      const std::string body = text.substr(end + 4, body_length);
      c.app.erase(c.app.begin(), c.app.begin() + end + 4 + body_length);
      handle_request(c, head, body);
    }
    flush(c);
    if (c.closed) {
      if (c.pending.empty()) c.socket->close();
      if (tunnel == &c) {
        tunnel = nullptr;
        if (carrier == Carrier::Tls) carrier = Carrier::None;
      }
    } else if (c.socket->peer_closed() && c.app.empty()) {
      c.socket->close();
      c.closed = true;
      if (tunnel == &c) tunnel = nullptr;
    }
  }

  void flush_dtls() {
    if (!dtls) return;
    for (const Bytes& d : dtls->take_datagrams())
      if (client_udp_port && !drop_udp) udp->send_to_ip(client_udp, client_udp_port, octest::cv(d));
  }
  void serve_dtls() {
    uint8_t buffer[4096];
    IpAddress from;
    uint16_t port = 0;
    uint32_t n = 0;
    while (udp->receive_from_ip(ByteView(buffer), &from, &port, &n)) {
      if (drop_udp || !offer_dtls) continue;
      if (!dtls || port != client_udp_port) {   // (a new attempt comes from a new port)
        dtls = std::make_unique<octest::DtlsServer>(random);
        dtls->configure_certificate(dtls_wrong_cert ? other_cert : cert, dtls_wrong_cert ? other_key : key);
        dtls_open = false;
        client_udp = from;
        client_udp_port = port;
      }
      dtls->receive(ConstByteView(buffer, n), now());
    }
    if (!dtls) return;
    dtls->tick(now());
    flush_dtls();
    for (const Bytes& a : dtls->take_application()) {
      if (!dtls_open) {
        ++dtls_hellos;
        static const char kHello[] = "GFtype\0clthello\0SVPNCOOKIE\0";
        const std::string expect = std::string(kHello, sizeof kHello - 1) + cookie + std::string(1, '\0');
        const bool ok = a.size() == expect.size() + 2 && (size_t(a[0]) << 8 | a[1]) == a.size() && std::string(a.begin() + 2, a.end()) == expect && !cookie.empty();
        static const char kAnswer[] = "GFtype\0svrhello\0handshake\0";
        std::string answer = std::string(kAnswer, sizeof kAnswer - 1) + (ok && !dtls_refuse ? "ok" : "fail") + std::string(1, '\0');
        Bytes record;
        octest::put16(record, answer.size() + 2);
        record.insert(record.end(), answer.begin(), answer.end());
        dtls->send_application(octest::cv(record));
        flush_dtls();
        if (ok && !dtls_refuse) {
          dtls_open = true;
          ++dtls_tunnels;
          start_peer(Carrier::Dtls);
        }
        continue;
      }
      Bytes in = a;
      if (!frames(in, true) || !in.empty()) ++bad_headers;
    }
    flush_dtls();
  }

  void poll() {
    if (dead) return;
    for (SharedPointer<ITcpSocket> s; (s = listener->accept());) {
      auto c = std::make_unique<Conn>();
      c->socket = s;
      c->tls = std::make_unique<octest::TlsServer>(random, cert, key);
      c->tls->request_certificate = tls_request_cert;
      conns.push_back(std::move(c));
    }
    for (auto& c : conns)
      if (!c->socket->failed() && !(c->closed && c->pending.empty())) serve_conn(*c);
    serve_dtls();
    if (peer) peer->poll(now());
    if (tunnel) flush(*tunnel);
  }

  bool send_packet(ConstByteView p) {
    if (dead || !peer) return false;
    const bool ok = peer->send_ip(p.data(), p.size());
    if (tunnel) flush(*tunnel);
    return ok;
  }
  void drop_tls_tunnel() {
    if (!tunnel) return;
    tunnel->socket->abort();
    tunnel->closed = true;
    tunnel = nullptr;
    carrier = Carrier::None;
  }
  void close_dtls() {
    if (!dtls) return;
    dtls->close();
    flush_dtls();
    dtls.reset();
    dtls_open = false;
    carrier = Carrier::None;
  }
  bool requested(const std::string& prefix) const {
    for (const std::string& r : requests)
      if (r.rfind(prefix, 0) == 0) return true;
    return false;
  }
};

// TCP through the tunnel and back: VpnBed::echo(), but with an echo that keeps what its connection cannot take yet (over TLS the way back
// is a TCP stream and fills up; the bed's echo would drop those bytes and the comparison would fail for the test's sake, not the tunnel's).
static bool echo(VpnBed& bed, uint32_t total, bool v6 = false, int max_ms = 120000) {
  SharedPointer<ITcpSocket> listener = bed.inner_b.tcp_open(), conn = bed.inner_a.tcp_open(), accepted;
  static uint16_t port = 7000;
  ++port;
  if (!listener || !listener->listen(port) || !conn) return false;
  const IpAddress target = v6 ? IpAddress(bed.inner_b.configuration6().global) : IpAddress(bed.inner_b.configuration().address);
  if (!conn->connect_ip(target, port)) return false;
  std::vector<uint8_t> sent(total), got, held;
  for (uint32_t i = 0; i < total; ++i) sent[i] = static_cast<uint8_t>(i * 7 + (i >> 9));
  uint32_t offset = 0;
  const bool done = bed.run_until([&] {
    if (conn->failed()) return true;
    if (!accepted) accepted = listener->accept();
    if (accepted) {
      uint8_t buffer[4096];
      for (uint32_t n; held.size() < 65536 && (n = accepted->receive(ByteView(buffer))) > 0;) held.insert(held.end(), buffer, buffer + n);
      for (uint32_t n; !held.empty() && (n = accepted->send(ConstByteView(held.data(), held.size()))) > 0;) held.erase(held.begin(), held.begin() + n);
    }
    if (conn->is_connected() && offset < total) offset += conn->send(ConstByteView(sent.data() + offset, total - offset));
    uint8_t buffer[4096];
    for (uint32_t n; (n = conn->receive(ByteView(buffer))) > 0;) got.insert(got.end(), buffer, buffer + n);
    return got.size() >= total;
  }, max_ms);
  conn->close();
  if (accepted) accepted->close();
  listener->close();
  return done && !conn->failed() && got == sent;
}

// ---------------------------------------------------------------- a connection through the bed

// Names the tunnel looks up (another server it is sent to) and the moves it makes there.
struct TestLocator final : IServerLocator {
  network::INetworkStack* stack = nullptr;
  std::map<std::string, IpAddress> names;
  std::vector<IpAddress> moves;
  bool resolve(StringView name, IpAddress* out) override {
    auto it = names.find(std::string(name.data(), name.size()));
    if (it == names.end()) return false;
    *out = it->second;
    return true;
  }
  network::INetworkStack* move_server(const IpAddress& server) override {
    moves.push_back(server);
    return stack;
  }
};

struct Fixture {
  VpnBed bed;
  FortiGate server{bed};
  FortiGate* other = nullptr;   // a second server the sign-in may be sent to (polled too; the tunnel's packets go to it once it has one)
  TestLocator locator;
  TestAllocator a;
  VpnProfile profile{a};
  UniquePointer<IVpnTunnel> client;

  Fixture() {
    profile.protocol = VpnProtocol::Fortinet;
    (void)profile.name.assign("Office");
    (void)profile.server.assign("vpn.example.test");
    (void)profile.settings.set(keys::kUser, "alice");
    (void)profile.settings.set(fortinet_keys::kRealm, "staff");
    bed.secrets.secrets["password"] = "secret";
  }
  bool start() {
    locator.stack = &bed.lan.a;
    TunnelEnvironment env = bed.environment(profile);
    env.locator = &locator;
    client = make_tunnel(env);
    bed.client = client.get();
    bed.server_poll = [this] {
      server.poll();
      if (other) other->poll();
    };
    bed.server_send = [this](ConstByteView p) { return other && other->peer ? other->send_packet(p) : server.send_packet(p); };
    return client && client->start();
  }
  bool connect(int max_ms = 30000) {
    if (!start()) return false;
    const bool up = bed.run_until([&] { return client->state() == TunnelState::Up || tunnel_finished(client->state()); }, max_ms);
    if (!up || client->state() != TunnelState::Up) return false;
    bed.bring_up(client->addresses());
    return true;
  }
  bool fails(TunnelError expected, int max_ms = 30000) {
    if (start()) bed.run_until([&] { return tunnel_finished(client->state()); }, max_ms);
    const bool ok = client && client->state() == TunnelState::Failed && client->error() == expected;
    if (!ok && client)
      std::fprintf(stderr, "  expected error %d, got state %d error %d (%s)\n", int(expected), int(client->state()), int(client->error()),
                   str(client->error_text()).c_str());
    return ok;
  }
  bool over_dtls() const { return str(client->description()).find("over DTLS") != std::string::npos; }
  void finish() {
    if (!client) return;
    client->stop();
    bed.run_until([&] { return tunnel_finished(client->state()); }, 10000);
  }
};

// ---------------------------------------------------------------- the whole way over DTLS, then TLS

static void test_dtls_tunnel() {
  Fixture f;
  CHECK(f.connect());
  if (f.client->state() != TunnelState::Up) return;
  // TOFU: no CA, the fingerprint was confirmed once
  CHECK(f.bed.secrets.identities.size() == 1 && f.bed.secrets.identities[0] == "fortinet:vpn.example.test:443");
  // the sign-in: /remote/login with the realm, logincheck with the fields openfortivpn sends, the cookie, the configuration
  CHECK(f.server.requested("GET /remote/login?lang=en&realm=staff "));
  CHECK(f.server.logincheck_forms.size() == 1);
  if (!f.server.logincheck_forms.empty()) {
    auto& form = f.server.logincheck_forms[0];
    CHECK(form["username"] == "alice" && form["credential"] == "secret" && form["realm"] == "staff" && form["ajax"] == "1");
  }
  CHECK(f.server.requested("GET /remote/index ") && f.server.requested("GET /remote/fortisslvpn ") &&
        f.server.requested("GET /remote/fortisslvpn_xml?dual_stack=1 "));
  CHECK(f.server.last_user_agent == "Mozilla/5.0 SV1" && f.server.last_host == "vpn.example.test");
  // DTLS: the certificate handshake, clthello / svrhello, then PPP in the framing; no compression asked
  CHECK(f.over_dtls());
  CHECK(f.server.dtls_tunnels == 1 && f.server.tls_tunnels == 0 && f.server.dtls_hellos == 1);
  CHECK(f.server.lcp_compression_asked == 0);
  CHECK(str(f.client->description()).find("PPP over DTLS 1.2") != std::string::npos);
  // what the XML gave, over what PPP gave
  const TunnelAddresses& t = f.client->addresses();
  CHECK(t.ipv4 == Ipv4Address::make(10, 99, 0, 2));
  CHECK(t.dns_count >= 2 && t.dns[0] == IpAddress(Ipv4Address::make(10, 99, 0, 53)) && t.dns[1] == IpAddress(Ipv4Address::make(10, 99, 0, 54)));
  CHECK(t.route_count == 3 && t.excluded_count == 1 && !t.default_route);
  CHECK(str(t.domain_view()) == "corp.example");
  CHECK(t.dns_rule_count == 2 && t.dns_rules[1].dns_count == 2 && has_log(f.bed.logs, "split DNS: 2 rules"));
  CHECK(!t.ipv6.is_unspecified());
  CHECK(has_log(f.bed.logs, "FortiOS 7.2.5 build 1517"));
  // traffic both ways, IPv4 and IPv6, TCP and UDP
  CHECK(echo(f.bed, 30000));
  CHECK(echo(f.bed, 15000, true));
  CHECK(f.bed.udp_round_trip(1200));
  CHECK(f.server.frames_dtls > 20 && f.server.frames_tls == 0 && f.server.bad_headers == 0);
  // the server closes DTLS: the tunnel goes over to TLS with the same cookie, and carries on
  f.server.close_dtls();
  CHECK(f.bed.run_until([&] { return f.server.tls_tunnels == 1 && f.client->state() == TunnelState::Up && !f.over_dtls() &&
                                     str(f.client->description()).find("over TLS") != std::string::npos; }, 20000));
  CHECK(f.bed.run_until([&] { return f.server.peer && f.server.peer->ipcp.open; }, 10000));
  f.bed.bring_up(f.client->addresses());
  CHECK(echo(f.bed, 20000));
  CHECK(f.server.frames_tls > 5);
  // stop: LCP Terminate, then the sign-out
  f.finish();
  CHECK(f.client->state() == TunnelState::Closed);
  CHECK(f.server.peer && f.server.peer->terminated);
  CHECK(f.server.logouts == 1 && f.server.cookie.empty());
}

// ---------------------------------------------------------------- PPP over TLS, two-factor sign-ins

static void test_tls_tunnel_and_token() {
  {  // FortiToken: "tokeninfo" with the server's question, asked through the prompter; DTLS turned off
    Fixture f;
    f.server.two_factor = TwoFactor::Token;
    (void)f.profile.settings.set(fortinet_keys::kDtls, "0");
    f.bed.secrets.answers["Enter the code, from your FortiToken:"] = "654321";
    CHECK(f.connect());
    if (f.client->state() == TunnelState::Up) {
      CHECK(f.server.logincheck_forms.size() == 2);
      if (f.server.logincheck_forms.size() == 2) {
        auto& form = f.server.logincheck_forms[1];
        CHECK(form["code"] == "654321" && form["magic"] == "1-12345" && form["reqid"] == "5" && form["code2"] == "" && !form.count("credential"));
      }
      CHECK(f.server.tls_tunnels == 1 && f.server.dtls_hellos == 0 && !f.over_dtls());
      CHECK(f.server.lcp_compression_asked == 0);
      CHECK(echo(f.bed, 40000));
      CHECK(echo(f.bed, 10000, true));
      CHECK(f.server.frames_tls > 20 && f.server.bad_headers == 0);
      // the TLS connection drops; the server allows reopening it with the cookie
      f.server.drop_tls_tunnel();
      CHECK(f.bed.run_until([&] { return f.server.tls_tunnels == 2 && f.server.peer && f.server.peer->ipcp.open; }, 20000));
      CHECK(f.client->state() == TunnelState::Up);
      f.bed.bring_up(f.client->addresses());
      CHECK(echo(f.bed, 10000));
      f.finish();
      CHECK(f.client->state() == TunnelState::Closed && f.server.logouts == 1);
    }
  }
  {  // the TLS connection drops and the server does not allow reopening it: the connection ends (the manager starts again)
    Fixture f;
    f.server.reconnect_without_reauth = false;
    f.server.offer_dtls = false;
    CHECK(f.connect());
    if (f.client->state() == TunnelState::Up) {
      f.server.drop_tls_tunnel();
      CHECK(f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 20000));
      CHECK(f.client->state() == TunnelState::Failed && f.client->error() == TunnelError::Timeout);
      CHECK(f.server.tls_tunnels == 1);
    }
  }
  {  // FortiToken Mobile push: an empty answer sends ftmpush=1
    Fixture f;
    f.server.two_factor = TwoFactor::Push;
    f.bed.secrets.answers["One-time code"] = "";
    CHECK(f.connect());
    CHECK(f.server.logincheck_forms.size() == 2 && f.server.logincheck_forms.back()["ftmpush"] == "1");
    if (f.client->state() == TunnelState::Up) f.finish();
  }
  {  // the HTML form (HTTP 401): its hidden fields are kept, the password field is the code
    Fixture f;
    f.server.two_factor = TwoFactor::Html;
    f.bed.secrets.answers["Please enter the code sent by e-mail"] = "654321";
    CHECK(f.connect());
    CHECK(f.server.logincheck_forms.size() == 2);
    if (f.client->state() == TunnelState::Up) f.finish();
  }
  {  // a wrong code: Authentication
    Fixture f;
    f.server.two_factor = TwoFactor::Token;
    f.bed.secrets.answers["One-time code"] = "000000";
    CHECK(f.fails(TunnelError::Authentication));
  }
  {  // no code given: Cancelled
    Fixture f;
    f.server.two_factor = TwoFactor::Token;
    CHECK(f.fails(TunnelError::Cancelled));
  }
}

// ---------------------------------------------------------------- DTLS that does not come up

static void test_dtls_fallback() {
  {  // UDP is blocked: TLS after the server's client-hello-timeout
    Fixture f;
    f.server.drop_udp = true;
    f.server.client_hello_timeout = 3;
    CHECK(f.connect(30000));
    CHECK(f.server.tls_tunnels == 1 && f.server.dtls_tunnels == 0);
    CHECK(has_log(f.bed.logs, "PPP over TLS"));
    if (f.client->state() == TunnelState::Up) {
      CHECK(echo(f.bed, 10000));
      f.finish();
    }
  }
  {  // the server answers the clthello with a status other than ok
    Fixture f;
    f.server.dtls_refuse = true;
    CHECK(f.connect());
    CHECK(f.server.dtls_hellos == 1 && f.server.tls_tunnels == 1);
    CHECK(has_log(f.bed.logs, "refused the tunnel over DTLS (fail)"));
    if (f.client->state() == TunnelState::Up) f.finish();
  }
  {  // DTLS shows another certificate than HTTPS did: refused, TLS instead
    Fixture f;
    f.server.dtls_wrong_cert = true;
    CHECK(f.connect());
    CHECK(f.server.dtls_hellos == 0 && f.server.tls_tunnels == 1);
    CHECK(has_log(f.bed.logs, "DTLS certificate was refused"));
    if (f.client->state() == TunnelState::Up) f.finish();
  }
}

// ---------------------------------------------------------------- the server's identity

static void test_identity() {
  {  // the profile's CA vouches for the server: nothing asked, and DTLS checks its certificate the same way
    Fixture f;
    (void)f.profile.settings.set(keys::kCaCertificate, StringView(octest::pem_of(f.server.cert).c_str()));
    CHECK(f.connect());
    CHECK(f.bed.secrets.identities.empty());
    CHECK(f.server.dtls_tunnels == 1);
    if (f.client->state() == TunnelState::Up) f.finish();
  }
  {  // a CA that did not sign it: ServerIdentity, nothing asked
    Fixture f;
    TestRandom other(9);
    uint8_t k[32];
    const Bytes stranger = octest::make_test_certificate(other, "other.example", k);
    (void)f.profile.settings.set(keys::kCaCertificate, StringView(octest::pem_of(stranger).c_str()));
    CHECK(f.fails(TunnelError::ServerIdentity));
    CHECK(f.bed.secrets.identities.empty() && f.server.logincheck_forms.empty());
  }
  {  // the user does not trust the fingerprint
    Fixture f;
    f.bed.secrets.trust_identities = false;
    CHECK(f.fails(TunnelError::ServerIdentity));
    CHECK(f.bed.secrets.identities.size() == 1 && f.server.logincheck_forms.empty());
  }
  {  // a pin that matches: nothing asked; one that does not: ServerIdentity
    Fixture f;
    uint8_t h[32];
    crypto::hash(crypto::HashKind::Sha256, octest::cv(f.server.cert), h);
    (void)f.profile.settings.set(fortinet_keys::kServerCert, StringView(("sha256:" + hex_of(h, 32)).c_str()));
    CHECK(f.connect());
    CHECK(f.bed.secrets.identities.empty());
    if (f.client->state() == TunnelState::Up) f.finish();
    Fixture p;
    h[0] ^= 1;
    (void)p.profile.settings.set(fortinet_keys::kServerCert, StringView(("sha256:" + hex_of(h, 32)).c_str()));
    CHECK(p.fails(TunnelError::ServerIdentity));
  }
}

// ---------------------------------------------------------------- a sign-in sent to another server

static void test_other_server() {
  const IpAddress kOther(Ipv4Address::make(10, 0, 0, 2));   // (the second server listens on the same machine, on another port)
  {  // the second factor's form posts to another server: the sign-in, and the whole session after it, go on there
    Fixture f;
    FortiGate otp(f.bed, "otp.example.test", 8443);
    f.other = &otp;
    f.locator.names["otp.example.test"] = kOther;
    f.server.two_factor = otp.two_factor = TwoFactor::Html;
    f.server.html_action = "https://otp.example.test:8443/remote/logincheck";
    f.bed.secrets.answers["Please enter the code sent by e-mail"] = "654321";
    CHECK(f.connect());
    CHECK(f.server.logincheck_forms.size() == 1 && otp.logincheck_forms.size() == 1 && otp.logincheck_forms[0]["magic"] == "1-777");
    // its certificate is checked on its own (no trust configured here: the user is asked about each), and the first one's cookies stay there
    CHECK(f.bed.secrets.identities.size() == 2 && f.bed.secrets.identities[0] == "fortinet:vpn.example.test:443" &&
          f.bed.secrets.identities[1] == "fortinet:otp.example.test:8443");
    CHECK(!otp.cookie_headers.empty() && otp.cookie_headers[0].find("SVPNTMPCOOKIE") == std::string::npos);
    CHECK(f.locator.moves.size() == 1 && f.locator.moves[0] == kOther);
    CHECK(otp.requested("GET /remote/index ") && otp.requested("GET /remote/fortisslvpn_xml") && !f.server.requested("GET /remote/index "));
    CHECK(otp.last_host == "otp.example.test:8443" && otp.dtls_tunnels == 1 && f.server.dtls_tunnels == 0);
    CHECK(has_log(f.bed.logs, "the sign-in goes on at otp.example.test:8443"));
    CHECK(echo(f.bed, 8000));
    if (f.client->state() == TunnelState::Up) f.finish();
    CHECK(otp.logouts == 1 && f.server.logouts == 0);
  }
  {  // a redirect of the sign-in page to another server: followed the same way
    Fixture f;
    FortiGate other(f.bed, "portal.example.test", 10443);
    f.other = &other;
    f.locator.names["portal.example.test"] = kOther;
    f.server.login_location = "https://portal.example.test:10443/remote/login?realm=staff";
    CHECK(f.connect());
    CHECK(other.logincheck_forms.size() == 1 && f.server.logincheck_forms.empty() && other.tls_tunnels + other.dtls_tunnels == 1);
    if (f.client->state() == TunnelState::Up) f.finish();
  }
  {  // a servercert pin of the first server does not stand for the second: ServerIdentity
    Fixture f;
    FortiGate otp(f.bed, "otp.example.test", 8443);
    f.other = &otp;
    f.locator.names["otp.example.test"] = kOther;
    f.server.two_factor = otp.two_factor = TwoFactor::Html;
    f.server.html_action = "https://otp.example.test:8443/remote/logincheck";
    f.bed.secrets.answers["Please enter the code sent by e-mail"] = "654321";
    uint8_t h[32];
    crypto::hash(crypto::HashKind::Sha256, octest::cv(f.server.cert), h);
    (void)f.profile.settings.set(fortinet_keys::kServerCert, StringView(("sha256:" + hex_of(h, 32)).c_str()));
    CHECK(f.fails(TunnelError::ServerIdentity));
    CHECK(otp.logincheck_forms.empty());
  }
  {  // the user does not trust the second server's certificate: ServerIdentity, nothing posted to it
    Fixture f;
    FortiGate otp(f.bed, "otp.example.test", 8443);
    f.other = &otp;
    f.locator.names["otp.example.test"] = kOther;
    f.server.two_factor = TwoFactor::Html;
    f.server.html_action = "https://otp.example.test:8443/remote/logincheck";
    f.bed.secrets.answers["Please enter the code sent by e-mail"] = "654321";
    int asked = 0;
    f.bed.each_step = [&] { f.bed.secrets.trust_identities = (asked = int(f.bed.secrets.identities.size())) < 1; };
    CHECK(f.fails(TunnelError::ServerIdentity));
    CHECK(asked == 2 && otp.logincheck_forms.empty());
  }
  {  // a name that does not resolve: Unreachable; plain HTTP: Protocol
    Fixture f;
    f.server.two_factor = TwoFactor::Html;
    f.server.html_action = "https://nowhere.example.test/remote/logincheck";
    f.bed.secrets.answers["Please enter the code sent by e-mail"] = "654321";
    CHECK(f.fails(TunnelError::Unreachable));
    Fixture g;
    g.server.two_factor = TwoFactor::Html;
    g.server.html_action = "http://otp.example.test/remote/logincheck";
    g.bed.secrets.answers["Please enter the code sent by e-mail"] = "654321";
    CHECK(g.fails(TunnelError::Protocol));
    Fixture h;
    h.server.two_factor = TwoFactor::Html;
    h.server.html_action = "javascript:submit()";
    h.bed.secrets.answers["Please enter the code sent by e-mail"] = "654321";
    CHECK(h.fails(TunnelError::Protocol));
  }
  {  // the same server written out in full: no move
    Fixture f;
    f.server.two_factor = TwoFactor::Html;
    f.server.html_action = "https://VPN.example.test/remote/logincheck";
    f.bed.secrets.answers["Please enter the code sent by e-mail"] = "654321";
    CHECK(f.connect());
    CHECK(f.locator.moves.empty() && f.server.logincheck_forms.size() == 2);
    if (f.client->state() == TunnelState::Up) f.finish();
  }
  {  // FortiOS 7.4: the sign-in page is a script that sends the browser on; followed
    Fixture f;
    f.server.script_redirect_once = true;
    CHECK(f.connect());
    CHECK(f.server.requested("GET /remote/login/?realm=staff&lang=en ") && f.server.logincheck_forms.size() == 1);
    CHECK(has_log(f.bed.logs, "script redirect"));
    if (f.client->state() == TunnelState::Up) f.finish();
  }
  {  // a script that names the page's own address (a frame guard) is not a redirect
    Fixture f;
    f.server.frame_guard = true;
    CHECK(f.connect());
    int logins = 0;
    for (const std::string& r : f.server.requests) logins += r.rfind("GET /remote/login", 0) == 0;
    CHECK(logins == 1 && f.server.logincheck_forms.size() == 1);
    if (f.client->state() == TunnelState::Up) f.finish();
  }
}

// ---------------------------------------------------------------- other sign-ins

static void test_sign_in_methods() {
  {  // single sign-on in the desktop's browser: /remote/saml/start, ending at the portal with SVPNCOOKIE set
    Fixture f;
    (void)f.profile.settings.set(fortinet_keys::kAuth, "saml");
    f.server.cookie = "browser0cookie";
    f.bed.secrets.web_result = WebSignInResult::Done;
    f.bed.secrets.web_value = "browser0cookie";
    CHECK(f.connect());
    CHECK(f.bed.secrets.web_asked.size() == 1 &&
          f.bed.secrets.web_asked[0] == "https://vpn.example.test/remote/saml/start|https://vpn.example.test/sslvpn/portal.html|SVPNCOOKIE|");
    CHECK(f.server.logincheck_forms.empty());
    for (auto& q : f.bed.secrets.asked) CHECK(q.find("saml/start") == std::string::npos);   // (nothing to paste)
    if (f.client->state() == TunnelState::Up) f.finish();
    CHECK(f.server.logouts == 1);
  }
  {  // the user closes the browser
    Fixture f;
    (void)f.profile.settings.set(fortinet_keys::kAuth, "saml");
    f.bed.secrets.web_result = WebSignInResult::Cancelled;
    CHECK(f.fails(TunnelError::Cancelled));
  }
  {  // single sign-on without a browser: the pasted cookie
    Fixture f;
    (void)f.profile.settings.set(fortinet_keys::kAuth, "saml");
    f.server.cookie = "pasted0cookie0value";
    f.bed.secrets.answers["Single sign-on"] = "SVPNCOOKIE=pasted0cookie0value";
    CHECK(f.connect());
    CHECK(f.server.logincheck_forms.empty());
    bool asked = false;
    for (auto& q : f.bed.secrets.asked) asked |= q.find("/remote/saml/start?redirect=1") != std::string::npos;
    CHECK(asked);
    if (f.client->state() == TunnelState::Up) f.finish();
    CHECK(f.server.logouts == 1);
  }
  {  // single sign-on: the address the browser ended at, whose id the server exchanges for the cookie
    Fixture f;
    (void)f.profile.settings.set(fortinet_keys::kAuth, "saml");
    f.bed.secrets.answers["Single sign-on"] = "https://vpn.example.test/remote/saml/auth_id?id=a1b2c3";
    CHECK(f.connect());
    CHECK(f.server.requested("GET /remote/saml/auth_id?id=a1b2c3 "));
    if (f.client->state() == TunnelState::Up) f.finish();
  }
  {  // single sign-on: an id the server no longer knows
    Fixture f;
    (void)f.profile.settings.set(fortinet_keys::kAuth, "saml");
    f.bed.secrets.answers["Single sign-on"] = "id=zzz";
    CHECK(f.fails(TunnelError::Authentication));
  }
  {  // a client certificate alone
    const std::string cert = read_file("tests/data/openvpn/client-ec.pem");
    CHECK(!cert.empty());
    Fixture f;
    f.server.certificate_sign_in = true;
    f.server.tls_request_cert = true;
    (void)f.profile.settings.set(fortinet_keys::kAuth, "certificate");
    (void)f.profile.settings.set(keys::kClientCertificate, StringView(cert.c_str()));
    f.bed.secrets.secrets["private_key"] = read_file("tests/data/openvpn/client-ec.key");
    CHECK(f.connect());
    CHECK(!f.server.client_cert_seen.empty() && f.server.logincheck_forms.empty());
    if (f.client->state() == TunnelState::Up) {
      CHECK(echo(f.bed, 5000));
      f.finish();
    }
  }
}

// ---------------------------------------------------------------- failures

static void test_failures() {
  {  // a wrong password, as ret=0 and as HTTP 405
    Fixture f;
    f.bed.secrets.secrets["password"] = "wrong";
    CHECK(f.fails(TunnelError::Authentication));
    Fixture g;
    g.server.wrong_password_405 = true;
    g.bed.secrets.secrets["password"] = "wrong";
    CHECK(g.fails(TunnelError::Authentication));
  }
  {  // no password
    Fixture f;
    f.bed.secrets.secrets.clear();
    CHECK(f.fails(TunnelError::Cancelled));
  }
  {  // a logincheck answer that is not one
    Fixture f;
    f.server.bad_logincheck = true;
    CHECK(f.fails(TunnelError::Protocol));
  }
  {  // a configuration that does not parse
    Fixture f;
    f.server.bad_xml = true;
    CHECK(f.fails(TunnelError::Protocol));
  }
  {  // an old FortiOS without the XML: PPP's addresses, everything through the tunnel
    Fixture f;
    f.server.xml_404 = true;
    CHECK(f.connect());
    if (f.client->state() == TunnelState::Up) {
      CHECK(f.client->addresses().default_route && f.server.tls_tunnels == 1);
      CHECK(f.client->addresses().ipv4 == Ipv4Address::make(10, 99, 0, 2));
      f.finish();
    }
  }
  {  // the host check FortiClient runs (after the sign-in, or when the portal is opened): its result format is undocumented, so it is
     // not answered (no hostcheck_validate is posted), and the error says why
    Fixture f;
    f.server.hostcheck = true;
    CHECK(f.fails(TunnelError::Unsupported));
    CHECK(str(f.client->error_text()).find("host check") != std::string::npos && str(f.client->error_text()).find("not documented") != std::string::npos);
    CHECK(!f.server.requested("POST /remote/hostcheck_validate"));
    Fixture i;
    i.server.hostcheck_index = true;
    CHECK(i.fails(TunnelError::Unsupported));
    CHECK(str(i.client->error_text()).find("host check") != std::string::npos && !i.server.requested("POST /remote/hostcheck_validate"));
  }
  {  // the tunnel refused (HTTP 403)
    Fixture f;
    f.server.refuse_tunnel = true;
    f.server.offer_dtls = false;
    CHECK(f.fails(TunnelError::Authentication));
  }
  {  // frames that are not Fortinet's
    Fixture f;
    f.server.bad_frames = true;
    f.server.offer_dtls = false;
    CHECK(f.fails(TunnelError::Protocol));
  }
  {  // a server that does not answer
    Fixture f;
    f.server.dead = true;
    CHECK(f.start());
    f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 60000);
    CHECK(f.client->state() == TunnelState::Failed);
    CHECK(f.client->error() == TunnelError::Unreachable || f.client->error() == TunnelError::Timeout);
  }
  {  // a profile without a user name, and a bad auth method
    Fixture f;
    (void)f.profile.settings.remove(keys::kUser);
    CHECK(f.start() == false && f.client->error() == TunnelError::Configuration);
    Fixture g;
    (void)g.profile.settings.set(fortinet_keys::kAuth, "kerberos");
    CHECK(g.start() == false && g.client->error() == TunnelError::Configuration);
  }
  {  // stop() while signing in: no session, nothing to sign out of
    Fixture f;
    CHECK(f.start());
    f.bed.run_until([&] { return f.server.requested("GET /remote/login"); }, 5000);
    f.client->stop();
    CHECK(f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 10000));
    CHECK(f.client->state() == TunnelState::Closed);
  }
}

// ---------------------------------------------------------------- the parsers, against truncation and bit flips

static uint32_t g_seed = 4242;
static uint32_t rnd() {
  g_seed = g_seed * 1103515245 + 12345;
  return g_seed >> 8;
}
template <class F>
static void fuzz(const std::string& good, int rounds, F&& f) {
  for (size_t cut = 0; cut <= good.size(); cut += 1 + good.size() / 300) f(good.substr(0, cut));
  for (int i = 0; i < rounds; ++i) {
    std::string s = good;
    const int flips = 1 + rnd() % 3;
    for (int k = 0; k < flips && !s.empty(); ++k) s[rnd() % s.size()] ^= static_cast<char>(1u << (rnd() % 8));
    f(s);
  }
}
static StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }

static void test_parsers() {
  using namespace fortinet;
  TestAllocator a;
  // form encoding
  {
    String s(a);
    CHECK(append_form_field(&s, "username", "al ice") && append_form_field(&s, "credential", "p&ss=w%rd/~._-") && append_form_field(&s, "realm", ""));
    CHECK(str(s.view()) == "username=al%20ice&credential=p%26ss%3Dw%25rd%2F~._-&realm=");
  }
  // logincheck answers
  {
    LoginReply r;
    CHECK(parse_login_reply("ret=1,redir=/remote/fortisslvpn_xml\n", &r) && r.ret == 1 && str(r.redir) == "/remote/fortisslvpn_xml" && !r.has_tokeninfo);
    CHECK(parse_login_reply("ret=2,reqid=5,polid=1-1-26,grp=staff,portal=full,peer=p,magic=1-9,tokeninfo=ftm_push,chal_msg=Code, please", &r));
    CHECK(r.ret == 2 && r.has_tokeninfo && r.ftm_push() && str(r.reqid) == "5" && str(r.magic) == "1-9" && str(r.chal_msg) == "Code, please");
    CHECK(!parse_login_reply("<html>", &r) && !parse_login_reply("ret=x", &r) && !parse_login_reply("redir=/x", &r) && !parse_login_reply("", &r));
    const std::string good = "ret=2,reqid=1234,polid=1-1-26,grp=g,portal=p,peer=x,magic=1-abc,tokeninfo=,chal_msg=Enter, code";
    fuzz(good, 3000, [&](const std::string& s) {
      LoginReply q;
      if (parse_login_reply(sv(s), &q)) CHECK(q.has_ret);
    });
  }
  // the HTML form
  {
    HtmlForm form(a);
    const std::string html =
        "<html><body><FORM action='/remote/logincheck' method=post>Enter the <i>code</i>:<input type=hidden name=magic value=\"1-7\">"
        "<input name='code' type=password><input type=submit value=Go></form></body></html>";
    CHECK(parse_html_form(sv(html), &form));
    CHECK(str(form.action) == "/remote/logincheck" && str(form.method) == "post" && form.input_count == 3);
    CHECK(str(form.prompt.view()) == "Enter the code :" || str(form.prompt.view()) == "Enter the code:");
    CHECK(str(form.inputs[0].type) == "hidden" && str(form.inputs[0].name) == "magic" && str(form.inputs[0].value) == "1-7");
    CHECK(str(form.inputs[1].type) == "password" && str(form.inputs[1].name) == "code");
    CHECK(!parse_html_form("<html>no form</html>", &form));
    fuzz(html, 3000, [&](const std::string& s) {
      HtmlForm g(a);
      if (parse_html_form(sv(s), &g)) CHECK(g.input_count <= HtmlForm::kMaxInputs);
    });
  }
  // the configuration
  {
    VpnBed bed;
    FortiGate gate(bed);
    const std::string xml = gate.config_xml(true);
    TunnelConfig c;
    CHECK(parse_tunnel_config(sv(xml), &c));
    CHECK(c.dtls && c.has_ipv4 && c.has_ipv6 && c.addresses.ipv4 == Ipv4Address::make(10, 99, 0, 2));
    CHECK(c.addresses.ipv6 == Ipv6Address::make(0xFD99, 0, 0, 0, 0, 0, 0, 2) && c.addresses.ipv6_prefix == 64);
    CHECK(c.addresses.dns_count == 3 && c.addresses.route_count == 3 && c.addresses.excluded_count == 1 && !c.addresses.default_route);
    CHECK(str(c.addresses.domain_view()) == "corp.example" && c.addresses.domain_count() == 1);
    // every <split-dns> rule kept, each with its domains and its servers (one with no domain is left out)
    CHECK(c.split_dns_rules == 3 && c.split_dns_dropped == 1 && c.addresses.dns_rule_count == 2);
    {
      const TunnelAddresses::DnsRule& r0 = c.addresses.dns_rules[0];
      const TunnelAddresses::DnsRule& r1 = c.addresses.dns_rules[1];
      CHECK(r0.domain_count() == 2 && str(r0.domain_at(0)) == "intranet.example" && str(r0.domain_at(1)) == "lab.example");
      CHECK(r0.dns_count == 1 && r0.dns[0] == IpAddress(Ipv4Address::make(10, 99, 0, 55)));
      CHECK(r1.domain_count() == 2 && str(r1.domain_at(0)) == "dev.example" && str(r1.domain_at(1)) == "build.dev.example");
      CHECK(r1.dns_count == 2 && r1.dns[0] == IpAddress(Ipv4Address::make(10, 99, 0, 56)) && r1.dns[1] == IpAddress(Ipv4Address::make(10, 99, 0, 57)));
    }
    // several DNS suffixes on <dns domain=...>: all of them are resolved inside the tunnel
    CHECK(parse_tunnel_config("<sslvpn-tunnel><ipv4><dns ip='10.0.0.1' domain='a.example;b.example c.example'/></ipv4></sslvpn-tunnel>", &c));
    CHECK(c.addresses.domain_count() == 3 && str(c.addresses.domain_at(0)) == "a.example" && str(c.addresses.domain_at(2)) == "c.example");
    // a rule with domains but no server: its domains go to the tunnel's own servers
    CHECK(parse_tunnel_config("<sslvpn-tunnel><ipv4><dns ip='10.0.0.1'/><split-dns domains='n.example'/></ipv4></sslvpn-tunnel>", &c));
    CHECK(c.addresses.dns_rule_count == 0 && c.addresses.domain_count() == 1 && str(c.addresses.domain_at(0)) == "n.example" && c.split_dns_dropped == 0);
    // IPv6 split DNS servers
    CHECK(parse_tunnel_config("<sslvpn-tunnel><ipv6><split-dns domains='v6.example' dnsserver1='fd00::53'/></ipv6></sslvpn-tunnel>", &c));
    CHECK(c.addresses.dns_rule_count == 1 && c.addresses.dns_rules[0].dns[0] == IpAddress(Ipv6Address::make(0xFD00, 0, 0, 0, 0, 0, 0, 0x53)));
    // a server that is not an address: the document is refused
    CHECK(!parse_tunnel_config("<sslvpn-tunnel><ipv4><split-dns domains='x.example' dnsserver1='10.1.1'/></ipv4></sslvpn-tunnel>", &c));
    CHECK(parse_tunnel_config(sv(xml), &c));
    CHECK(c.idle_timeout == 300 && c.auth_timeout == 28800 && c.client_hello_timeout == 10 && c.reconnect_without_reauth && c.check_source_ip);
    CHECK(c.ppp_method && c.tun_method && std::string(c.fos_version) == "FortiOS 7.2.5 build 1517");
    // no split routes: the default route; split DNS's servers fill in for missing ones, and its domain is a rule (not the search domain)
    CHECK(parse_tunnel_config("<sslvpn-tunnel><ipv4><assigned-addr ipv4='10.1.2.3'/><split-dns domains='x.example' dnsserver1='10.1.1.1'/></ipv4></sslvpn-tunnel>", &c));
    CHECK(c.addresses.default_route && !c.dtls && c.addresses.dns_count == 1 && c.addresses.domain_count() == 0 && c.addresses.dns_rule_count == 1);
    CHECK(!parse_tunnel_config("<html/>", &c) && !parse_tunnel_config("", &c));
    CHECK(!parse_tunnel_config("<sslvpn-tunnel><ipv4><assigned-addr ipv4='1.2.3'/></ipv4></sslvpn-tunnel>", &c));
    fuzz(xml, 4000, [&](const std::string& s) {
      TunnelConfig d;
      if (parse_tunnel_config(sv(s), &d)) {
        CHECK(d.addresses.route_count <= TunnelAddresses::kMaxRoutes && d.addresses.dns_count <= TunnelAddresses::kMaxDns);
        CHECK(d.addresses.dns_rule_count <= TunnelAddresses::kMaxDnsRules);
        for (uint32_t r = 0; r < d.addresses.dns_rule_count; ++r) {
          const TunnelAddresses::DnsRule& rule = d.addresses.dns_rules[r];
          CHECK(rule.dns_count >= 1 && rule.dns_count <= TunnelAddresses::kMaxDns && rule.domain_count() >= 1);
          CHECK(rule.domain_bytes <= TunnelAddresses::kMaxDomainBytes);
          for (uint32_t i = 0, n = rule.domain_count(); i < n; ++i) CHECK(!rule.domain_at(i).empty());
        }
      }
    });
  }
  // addresses the server sends the client to
  {
    StringView host, path;
    uint16_t port = 0;
    CHECK(parse_https_url("https://otp.example.test:8443/remote/logincheck?x=1", &host, &port, &path));
    CHECK(str(host) == "otp.example.test" && port == 8443 && str(path) == "/remote/logincheck?x=1");
    CHECK(parse_https_url("HTTPS://vpn.example.test", &host, &port, &path) && str(host) == "vpn.example.test" && port == 443 && str(path) == "/");
    CHECK(parse_https_url("https://[fd00::1]:10443/a", &host, &port, &path) && str(host) == "fd00::1" && port == 10443 && str(path) == "/a");
    CHECK(parse_https_url("https://10.1.2.3/", &host, &port, &path) && str(host) == "10.1.2.3" && port == 443);
    for (const char* bad : {"http://a.example/", "https://", "https://:443/", "https://a.example:0/", "https://a.example:65536/", "https://a.example:/x",
                            "https://user@a.example/", "https://a b.example/", "https://a.example/x y", "https://[fd00::1/", "https://[zz::1]/",
                            "https://[fd00::1]x/", "ftp://a.example/", "/remote/login", "https://a.example?x", "https://a\x01.example/"})
      CHECK(!parse_https_url(bad, &host, &port, &path));
    StringView target;
    CHECK(script_redirect("<script>top.location=\"/remote/login?lang=en\";</script>", &target) && str(target) == "/remote/login?lang=en");
    CHECK(!script_redirect("<html>top.location=\"\"</html>", &target) && !script_redirect("<html>top.location=\"/a", &target));
    CHECK(!script_redirect("<html>no script</html>", &target) && !script_redirect("top.location=\"/a b\"", &target));
    const std::string url = "https://otp.example.test:8443/remote/logincheck?a=1";
    fuzz(url, 3000, [&](const std::string& s) {
      StringView h, p;
      uint16_t n = 0;
      if (parse_https_url(sv(s), &h, &n, &p)) CHECK(!h.empty() && n != 0 && p.starts_with('/'));
    });
    const std::string page = "<html><script>top.location=\"https://a.example/remote/login\";</script></html>";
    fuzz(page, 3000, [&](const std::string& s) {
      StringView t;
      if (script_redirect(sv(s), &t)) CHECK(!t.empty() && t.find('"') == StringView::npos);
    });
  }
  // framing
  {
    uint8_t h[kFrameHeader];
    write_frame_header(300, h);
    CHECK(h[0] == 0x01 && h[1] == 0x32 && h[2] == 0x50 && h[3] == 0x50 && h[4] == 0x01 && h[5] == 0x2C);
    Bytes stream(h, h + 6);
    for (int i = 0; i < 300; ++i) stream.push_back(uint8_t(i));
    ConstByteView ppp;
    uint64_t total = 0;
    CHECK(read_frame(octest::cv(stream), &ppp, &total) == 1 && total == 306 && ppp.size() == 300 && ppp[299] == uint8_t(299));
    for (size_t cut = 0; cut < stream.size(); ++cut) CHECK(read_frame(ConstByteView(stream.data(), cut), &ppp, &total) == 0);
    for (int i = 0; i < 2000; ++i) {
      Bytes s = stream;
      s[rnd() % 6] ^= static_cast<uint8_t>(1u << (rnd() % 8));
      const int r = read_frame(octest::cv(s), &ppp, &total);
      if (r == 1) CHECK(total <= s.size() && ppp.size() + 6 == total);
    }
  }
  // the DTLS hellos
  {
    ByteBuffer b(a);
    CHECK(build_client_hello("abc", &b));
    static const char kWant[] = "\x00\x21GFtype\0clthello\0SVPNCOOKIE\0abc\0";
    CHECK(b.size() == sizeof kWant - 1 && memcmp(b.view().data(), kWant, b.size()) == 0);
    CHECK(!build_client_hello("", &b));
    static const char kOk[] = "\x00\x1fGFtype\0svrhello\0handshake\0ok\0";
    const std::string ok(kOk, sizeof kOk - 1);
    StringView status;
    CHECK(parse_server_hello(ConstByteView(reinterpret_cast<const uint8_t*>(ok.data()), ok.size()), &status) == 1 && str(status) == "ok");
    std::string fail = ok;
    fail.replace(fail.size() - 3, 2, "no");
    CHECK(parse_server_hello(ConstByteView(reinterpret_cast<const uint8_t*>(fail.data()), fail.size()), &status) == 0);
    fuzz(ok, 2000, [&](const std::string& s) {
      StringView st;
      const int r = parse_server_hello(ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()), &st);
      if (r == 1) CHECK(s.size() == ok.size());
    });
  }
  // single sign-on answers and Set-Cookie
  {
    StringView cookie, id;
    CHECK(parse_sso_answer(" SVPNCOOKIE=abc123; path=/ ", &cookie, &id) && str(cookie) == "abc123" && id.empty());
    CHECK(parse_sso_answer("abc123", &cookie, &id) && str(cookie) == "abc123");
    CHECK(parse_sso_answer("https://h/remote/saml/auth_id?id=XYZ&x=1", &cookie, &id) && str(id) == "XYZ" && cookie.empty());
    CHECK(parse_sso_answer("id=Q", &cookie, &id) && str(id) == "Q");
    CHECK(!parse_sso_answer("", &cookie, &id) && !parse_sso_answer("two words", &cookie, &id) && !parse_sso_answer("https://h/remote/login", &cookie, &id));
    fuzz("https://vpn.example.test/remote/saml/auth_id?id=0123456789abcdef", 2000, [&](const std::string& s) {
      StringView c2, i2;
      if (parse_sso_answer(sv(s), &c2, &i2)) CHECK(!c2.empty() || !i2.empty());
    });
    StringView v;
    CHECK(svpn_cookie("SVPNCOOKIE=xyz; path=/; secure", &v) && str(v) == "xyz");
    CHECK(svpn_cookie("SVPNCOOKIE=; expires=Thu, 01 Jan 1970", &v) && v.empty());
    CHECK(!svpn_cookie("OTHER=1", &v));
  }
}

// ---------------------------------------------------------------- run by the manager

struct ManagerPrompter final : IVpnPrompter {
  VpnProfiles* vault = nullptr;
  int identities = 0, secrets_asked = 0, asks = 0;
  bool unlock_vault(bool create) override { return create ? vault->set_master("", "vault pw") : vault->unlock("vault pw"); }
  bool ask_secret(StringView, StringView, String* value, bool* remember) override {
    ++secrets_asked;
    *remember = true;
    return value->assign("s3cret");
  }
  bool ask(StringView, StringView, StringView, bool, String* answer) override {
    ++asks;
    return answer->assign("123456");
  }
  bool confirm_identity(StringView, StringView, const uint8_t (&)[32], StringView, bool) override {
    ++identities;
    return true;
  }
};


struct ManagerBed {
  VpnBed bed;
  FortiGate server{bed};
  TestAllocator a;
  FakeClock clock;
  Wire wire;
  FakeNic eth{&wire, 0, 1}, other{&wire, 1, 2};
  NetworkStackSet stacks{clock, a};
  TestRandom random{5};
  VpnProfiles profiles{a, nullptr};
  HostTrust known{a};
  VpnManager manager{a, stacks, profiles, random, nullptr, known};
  ManagerPrompter prompter;
  IVpnTunnel* tunnel = nullptr;

  ManagerBed() {
    wire.clock = &clock;
    eth.peer = &other;
    other.peer = &eth;
    profiles.set_random(&random);
    profiles.set_vault_rounds(10);
    assert(stacks.add(eth));
    IpConfiguration lan;
    lan.address = Ipv4Address::make(192, 168, 1, 10);
    lan.netmask = Ipv4Address::make(255, 255, 255, 0);
    lan.gateway = Ipv4Address::make(192, 168, 1, 1);
    stacks.at(0)->configure(lan);
    prompter.vault = &profiles;
    manager.set_prompter(&prompter);
    manager.set_tunnel_factory(&ManagerBed::make, this);
    bed.server_poll = [this] { server.poll(); };
    bed.server_send = [this](ConstByteView p) { return server.send_packet(p); };
    server.password = "s3cret";
    server.otp = "123456";
    server.two_factor = TwoFactor::Token;
  }
  ~ManagerBed() {
    manager.stop();
    stacks.clear();
  }
  // The manager's environment, with the FortiGate's network in place of the physical one (the bed's LAN, where the server is).
  static UniquePointer<IVpnTunnel> make(const TunnelEnvironment& env, void* self) {
    ManagerBed& m = *static_cast<ManagerBed*>(self);
    TunnelEnvironment e = env;
    e.transport = &m.bed.lan.a;
    e.server_address = IpAddress(Ipv4Address::make(10, 0, 0, 2));
    e.server_name = "vpn.example.test";
    e.port = 443;
    UniquePointer<IVpnTunnel> t = make_tunnel(e);
    m.tunnel = t.get();
    return t;
  }
  bool run_until(const std::function<bool()>& done, int max_ms) {
    for (int i = 0; i < max_ms; ++i) {
      if (done()) return true;
      manager.step();
      stacks.poll();
      bed.step();
      clock.us += 1000;
    }
    return done();
  }
  VpnState state() { return manager.status().state; }
};

static void test_manager() {
  ManagerBed m;
  VpnProfile p(m.a);
  p.protocol = VpnProtocol::Fortinet;
  CHECK(p.name.assign("FortiGate") && p.server.assign("203.0.113.5"));
  CHECK(p.settings.set(keys::kUser, "alice") && p.settings.set(fortinet_keys::kRealm, "staff"));
  const char* why = nullptr;
  CHECK(valid_profile(p, &why));
  const uint32_t id = m.profiles.add(p);
  CHECK(id != 0);
  m.manager.connect(id);
  CHECK(m.run_until([&] { return m.state() == VpnState::Connected; }, 40000));
  const VpnStatus s = m.manager.status();
  CHECK(std::string(s.description).find("Fortinet") != std::string::npos);
  CHECK(s.addresses.ipv4 == Ipv4Address::make(10, 99, 0, 2) && !s.full_tunnel);
  CHECK(m.prompter.identities == 1 && m.prompter.secrets_asked >= 1 && m.prompter.asks == 1);
  CHECK(m.server.logincheck_forms.size() == 2);
  // split DNS: each <split-dns> rule's domains are resolved inside the tunnel by that rule's servers
  CHECK(s.addresses.dns_rule_count == 2 && m.manager.tunnel_stack_index() >= 0);
  NetworkStack* vpn = m.stacks.at(static_cast<uint32_t>(m.manager.tunnel_stack_index()));
  CHECK(vpn && vpn->dns_resolver().domain_server_rules() == 4);
  CHECK(m.stacks.dns_stack("x.build.dev.example") == vpn && m.stacks.dns_stack("www.lab.example") == vpn && m.stacks.dns_stack("corp.example") == vpn);
  CHECK(m.stacks.dns_stack("example.com") != vpn && vpn->dns().has_domain_server("a.intranet.example") && !vpn->dns().has_domain_server("corp.example"));
  m.manager.disconnect();
  CHECK(m.run_until([&] { return m.state() == VpnState::Disconnected; }, 20000));
  CHECK(vpn->dns_resolver().domain_server_rules() == 0 && !vpn->dns().has_domain_server("a.intranet.example"));
  // (the sign-out itself is not checked here: the manager gives the goodbye a moment of its own polling, in which this test cannot run
  // the FortiGate; the direct tests above check it)
  // the type: name, key, port
  CHECK(std::string(protocol_name(VpnProtocol::Fortinet)) == "Fortinet SSL VPN" && protocol_default_port(VpnProtocol::Fortinet) == 443);
  VpnProtocol parsed = VpnProtocol::WireGuard;
  CHECK(parse_protocol("fortinet", &parsed) && parsed == VpnProtocol::Fortinet);
}

int main(int argc, char** argv) {
  // (a test name as the argument runs that one alone)
  const struct {
    const char* name;
    void (*run)();
  } tests[] = {{"parsers", test_parsers},    {"dtls", test_dtls_tunnel},       {"tls", test_tls_tunnel_and_token}, {"fallback", test_dtls_fallback},
               {"identity", test_identity},  {"sign-in", test_sign_in_methods}, {"failures", test_failures},
               {"other-server", test_other_server},        {"manager", test_manager}};
  for (const auto& t : tests)
    if (argc < 2 || strcmp(argv[1], t.name) == 0) t.run();
  if (g_failures) {
    std::fprintf(stderr, "VpnFortinetTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnFortinetTest: all passed\n");
  return 0;
}
