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

// The GlobalProtect tunnel against a portal and gateway written here from the protocol (as openconnect's gpst.c and
// auth-globalprotect.c speak it): the portal's prelogin and getconfig with its gateway list and priority rules, the gateway's prelogin,
// login.esp with a two-factor challenge, the JNLP, getconfig.esp with the ESP keys, the HIP check and report, ESP over UDP 4501 with the
// ICMP probe, the HTTPS tunnel when ESP does not answer, new keys, reconnecting, and logout.esp. Real TCP and UDP go through the tunnel
// both ways (VpnBed), IPv4 and IPv6. Then the failures: a wrong password, a server certificate that is not trusted, a pin, malformed XML,
// a cookie the gateway no longer takes; SAML by pasting the cookie, a client certificate; and truncated or bit-flipped input to every
// parser.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include "Crypto/Crypto.hpp"
#include "Network/Vpn/GlobalProtect/GlobalProtect.hpp"
#include "Network/Vpn/GlobalProtect/GpProtocol.hpp"
#include "Network/Vpn/Ipsec/Esp.hpp"
#include "Network/Vpn/OpenConnect/AnyConnectProtocol.hpp"
#include "OpenConnectTestTls.hpp"
#include "VpnHarness.hpp"

using namespace network;
using namespace network::vpn;
using namespace vpntest;
using octest::Bytes;
namespace gp = network::vpn::globalprotect;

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
static std::string base64(const std::string& in) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < in.size(); i += 3) {
    const uint32_t v = uint32_t(uint8_t(in[i])) << 16 | (i + 1 < in.size() ? uint32_t(uint8_t(in[i + 1])) << 8 : 0) |
                       (i + 2 < in.size() ? uint8_t(in[i + 2]) : 0);
    out += t[v >> 18];
    out += t[(v >> 12) & 63];
    out += i + 1 < in.size() ? t[(v >> 6) & 63] : '=';
    out += i + 2 < in.size() ? t[v & 63] : '=';
  }
  return out;
}

// x-www-form-urlencoded, decoded (the server's own reading, apart from the client's encoder)
static std::map<std::string, std::string> parse_form(const std::string& body) {
  std::map<std::string, std::string> out;
  auto decode = [](const std::string& s) {
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
      if (s[i] == '+') r += ' ';
      else if (s[i] == '%' && i + 2 < s.size()) {
        r += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
        i += 2;
      } else r += s[i];
    }
    return r;
  };
  size_t at = 0;
  while (at <= body.size()) {
    size_t end = body.find('&', at);
    if (end == std::string::npos) end = body.size();
    const std::string pair = body.substr(at, end - at);
    const size_t eq = pair.find('=');
    if (!pair.empty()) out[decode(pair.substr(0, eq))] = eq == std::string::npos ? "" : decode(pair.substr(eq + 1));
    at = end + 1;
  }
  return out;
}
static bool form_has(const std::string& body, const std::string& name) { return parse_form(body).count(name) != 0; }

// The 16-byte GPST header, written here from the format (magic, EtherType, length, 01 00 00 00, zeros)
static Bytes gpst_frame(uint16_t ethertype, const Bytes& payload) {
  Bytes f = {0x1A, 0x2B, 0x3C, 0x4D, uint8_t(ethertype >> 8), uint8_t(ethertype), uint8_t(payload.size() >> 8), uint8_t(payload.size()),
             uint8_t(ethertype ? 1 : 0), 0, 0, 0, 0, 0, 0, 0};
  f.insert(f.end(), payload.begin(), payload.end());
  return f;
}

static uint16_t ones_sum(const uint8_t* p, size_t n, uint32_t sum = 0) {
  for (size_t i = 0; i + 1 < n; i += 2) sum += uint32_t(p[i]) << 8 | p[i + 1];
  if (n & 1) sum += uint32_t(p[n - 1]) << 8;
  while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
  return static_cast<uint16_t>(~sum);
}

// ---------------------------------------------------------------- the server

enum class EspCipher { Cbc128Sha1, Cbc256Sha256, Gcm256, GcmNoSalt, Md5 };

struct GpServer {
  VpnBed& bed;
  TestAllocator alloc;
  TestRandom random{77};
  Bytes cert;
  uint8_t key[32];
  SharedPointer<ITcpSocket> listener;
  SharedPointer<IUdpSocket> udp;
  // behaviour
  std::string user = "alice", password = "secret", otp = "424242", input_str = "a1b2c3";
  bool is_portal = true;           // /global-protect/ is there; else it answers "portal does not exist"
  bool portal_challenge = false;   // the portal asks a second factor (XML <challenge>)
  bool gateway_challenge = true;   // the gateway asks a second factor (JavaScript respStatus = "Challenge")
  bool portal_512 = true;          // a wrong password at the portal: HTTP 512 (else respStatus "Error")
  bool hip_needed = true;          // the HIP check asks for a report until one came with the right md5
  bool tie = false;                // both gateways have the same priority
  bool same_host_gateway = false;  // the portal lists itself as the only gateway
  bool cert_sign_in = false;       // the gateway takes the TLS client certificate instead of a password
  bool saml = false;               // the gateway signs in by SAML
  std::string saml_cookie = "PLC-77";
  bool malformed_config = false;   // getconfig's answer is broken XML
  bool reject_tunnel = false;      // the tunnel GET is answered with 502
  bool drop_udp = false;           // ESP datagrams vanish
  bool dead = false;
  bool tls_request_cert = false;
  EspCipher cipher = EspCipher::Cbc128Sha1;
  uint32_t timeout = 0;            // getconfig's <timeout> (0: the default 3600)
  bool portal_expired = false;     // the portal shows its change-password form until a new password comes
  bool gateway_expired = false;    // the same at the gateway
  bool refuse_first_new = false;   // the first new password is not good enough: the form again
  bool internal_policy = false;    // the portal names an internal host and lists internal gateways
  std::string internal_type = "tunnel";   // the connection type an internal gateway gives
  bool internal_list = true;       // (with internal_policy) the portal lists the internal gateway
  std::string hip_interval = "600"; // the portal's hip-report-interval
  std::string hip_client_ip = "10.99.0.2";   // the client-ip the HIP check must carry (the tunnel's; the physical one without a tunnel)
  bool expire_session = false;     // the HIP check is answered 512: the gateway forgot the authcookie
  bool v6_esp = false;             // getconfig names gw-address-v6 (2001:db8::2) as well: the probe is ICMPv6 and ESP goes over IPv6
  // what happened
  std::vector<std::string> requests;   // "POST /path host"
  std::string cookie;                  // the authcookie
  std::string last_preferred_ip, last_os, last_clientos, last_report, check_md5, report_md5;
  int portal_logins = 0, gateway_logins = 0, getconfigs = 0, hip_checks = 0, hip_reports = 0, logouts = 0, tunnels = 0;
  int probes = 0, esp_in = 0, gpst_in = 0, keepalives = 0, challenges = 0, prelogins = 0;
  std::string gateway_user_seen, prelogin_cookie_seen, portal_cookie_seen;
  std::string gateway_passwd_seen, login_internal_seen, getconfig_internal_seen, hmac_offered, login_client_ip_seen, hip_client_ip_seen;
  int change_forms = 0, password_changes = 0, probes6 = 0;
  Bytes client_cert_seen;

  struct Conn {
    SharedPointer<ITcpSocket> socket;
    std::unique_ptr<octest::TlsServer> tls;
    Bytes pending, app;
    bool tunnel = false, closed = false;
  };
  std::vector<std::unique_ptr<Conn>> conns;
  Conn* tunnel = nullptr;
  // ESP: c2s opened here, s2c sealed here
  ipsec::EspSa esp_in_sa, esp_out_sa;
  bool esp_keys = false, esp_learned = false;
  IpAddress client_udp;
  uint16_t client_udp_port = 0;

  explicit GpServer(VpnBed& b) : bed(b) {
    cert = octest::make_test_certificate(random, "vpn.example.test", key);
    listener = bed.lan.b.tcp_open();
    assert(listener && listener->listen(443));
    udp = bed.lan.b.udp_open(4501);
    assert(udp);
  }

  void send_tls(Conn& c, const std::string& text) { c.tls->send_application(ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size())); }
  void respond(Conn& c, const std::string& status, const std::string& body) {
    send_tls(c, "HTTP/1.1 " + status + "\r\nContent-Type: application/xml; charset=UTF-8\r\nContent-Length: " + std::to_string(body.size()) +
                    "\r\n\r\n" + body);
  }
  static std::string header(const std::string& head, const std::string& name) {
    size_t at = 0;
    while ((at = head.find("\r\n", at)) != std::string::npos) {
      at += 2;
      const size_t colon = head.find(':', at), end = head.find("\r\n", at);
      if (colon == std::string::npos || end == std::string::npos || colon > end) continue;
      if (strcasecmp(head.substr(at, colon - at).c_str(), name.c_str()) == 0) {
        size_t v = colon + 1;
        while (v < end && head[v] == ' ') ++v;
        return head.substr(v, end - v);
      }
    }
    return "";
  }

  std::string prelogin(bool portal) {
    ++prelogins;
    if (portal && !is_portal)
      return "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n<prelogin-response><status>Error</status><msg>GlobalProtect portal does not exist</msg>"
             "</prelogin-response>\n";
    std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n<prelogin-response>\n<status>Success</status>\n<ccusername>" +
                    std::string(cert_sign_in ? "alice" : "") + "</ccusername>\n<autosubmit>false</autosubmit>\n<msg></msg>\n"
                    "<authentication-message>Enter login credentials</authentication-message>\n<username-label>Username</username-label>\n"
                    "<password-label>Password</password-label>\n<panos-version>1</panos-version>\n<region>US</region>\n";
    if (saml && !portal)
      x += "<saml-auth-method>REDIRECT</saml-auth-method>\n<saml-request>" + base64("https://idp.example.test/sso?SAMLRequest=abc") +
           "</saml-request>\n";
    return x + "</prelogin-response>\n";
  }

  // The login page with its change-password form shown (PAN-OS's login.esp: isChangePasswdForm, changePasswordMsg, the form's
  // passwd, new-passwd and confirm-new-passwd fields)
  std::string change_password_page(const std::string& why) {
    ++change_forms;
    return "<html><head><script type=\"text/javascript\">\nvar respStatus = \"Error\";\nvar respMsg = \"Password expired\";\n"
           "var isChangePasswdForm = 1;\nvar changePasswordMsg = \"" + why + "\";\nvar in_change_passwd = 0;\n"
           "function submitClicked() { if (isChangePasswdForm == 1) { in_change_passwd = 1; } }\n</script></head><body>"
           "<form name=\"login\" method=\"post\"><input name=\"passwd\"><div id=\"dNewPassword\"><input name=\"new-passwd\"></div>"
           "<input name=\"confirm-new-passwd\"><input type=\"hidden\" name=\"inputStr\" value=\"\"></form></body></html>";
  }
  // A login that carries the change: the old password and the new one twice. True if it changed the password; *page set to the form
  // again when the request is not right (or the first new password is refused).
  bool take_new_password(const std::map<std::string, std::string>& f, std::string* page) {
    auto get = [&](const char* k) { auto it = f.find(k); return it == f.end() ? std::string() : it->second; };
    if (get("new-passwd").empty()) return false;
    if (get("passwd") != password || get("new-passwd") != get("confirm-new-passwd")) {
      *page = change_password_page("The passwords you entered did not match!");
      return false;
    }
    if (refuse_first_new) {
      refuse_first_new = false;
      *page = change_password_page("The new password does not meet the complexity requirements.");
      return false;
    }
    password = get("new-passwd");
    ++password_changes;
    return true;
  }

  std::string policy() {
    std::string gw;
    if (same_host_gateway) {
      gw = "<entry name=\"vpn.example.test\"><description>Main</description></entry>";
    } else {
      gw = "<entry name=\"gw1.example.test\"><priority-rule><entry name=\"Any\"><priority>2</priority></entry></priority-rule>"
           "<description>East &amp; North</description></entry>"
           "<entry name=\"gw2.example.test:443\"><priority-rule><entry name=\"US\"><priority>" + std::string(tie ? "2" : "1") +
           "</priority></entry><entry name=\"Any\"><priority>3</priority></entry></priority-rule><description>West</description></entry>";
    }
    return "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n<policy><portal-name>corp-portal</portal-name><portal-config-version>4100</portal-config-version>"
           "<version>6.0</version><client-role>global-protect-full</client-role><agent-user-override-key>****</agent-user-override-key>"
           "<root-ca><entry name=\"x\"><cert>MII</cert></entry></root-ca>"
           + std::string(internal_policy ? "<internal-host-detection><ip-address>10.0.0.53</ip-address><host>dc1.corp.example</host>"
                                           "<ipv6-address></ipv6-address><ipv6-host></ipv6-host></internal-host-detection>" : "") +
           "<gateways><cutoff-time>5</cutoff-time>" +
           std::string(internal_policy && internal_list ? "<internal><list><entry name=\"gwi.example.test\"><priority-rule><entry name=\"Any\"><priority>1</priority>"
                                                          "</entry></priority-rule><description>Inside</description></entry></list></internal>" : "") +
           "<external><list>" + gw + "</list></external></gateways>"
           "<hip-collection><max-wait-time>20</max-wait-time><hip-report-interval>" + hip_interval + "</hip-report-interval></hip-collection>"
           "<portal-userauthcookie>PUAC-1</portal-userauthcookie><portal-prelogonuserauthcookie>empty</portal-prelogonuserauthcookie>"
           "</policy>\n";
  }

  std::string jnlp(const std::string& host = "") {
    uint8_t token[16];
    random.fill(ByteView(token, 16));
    cookie = hex_of(token, 16);
    const char* args[] = {"(null)", nullptr, "persist-xyz", "GW-West", "alice", "LDAP-corp", "vsys1", "corp.example", "(null)", "",
                          "", "", "tunnel", "-1", "4100", "10.99.0.2", "", "", "fd99::2"};
    std::string x = "<?xml version=\"1.0\" encoding=\"utf-8\"?> <jnlp> <application-desc> ";
    const bool inside = host.rfind("gwi.", 0) == 0;
    for (const char* a : args) {
      std::string v = a ? a : cookie;
      if (inside && v == "tunnel") v = internal_type;
      x += "<argument>" + v + "</argument> ";
    }
    return x + "</application-desc></jnlp>\n";
  }

  std::string ipsec_block() {
    const char* enc = "aes-128-cbc";
    const char* hmac = "sha1";
    uint32_t ebits = 128, abits = 160;
    ipsec::Suite s;
    s.encryption = ipsec::Encryption::AesCbc;
    s.key_bits = 128;
    s.integrity = ipsec::Integrity::HmacSha1_96;
    switch (cipher) {
      case EspCipher::Cbc128Sha1: break;
      case EspCipher::Cbc256Sha256:
        enc = "aes-256-cbc", hmac = "sha256", ebits = 256, abits = 256;
        s.key_bits = 256;
        s.integrity = ipsec::Integrity::HmacSha256_128;
        break;
      case EspCipher::Gcm256:
      case EspCipher::GcmNoSalt:
        enc = "aes-256-gcm", hmac = "sha256", ebits = cipher == EspCipher::Gcm256 ? 288 : 256, abits = 0;
        s.encryption = ipsec::Encryption::AesGcm16;
        s.key_bits = 256;
        s.integrity = ipsec::Integrity::None;
        break;
      case EspCipher::Md5:
        hmac = "md5", abits = 128;
        s.integrity = ipsec::Integrity::HmacMd5_96;   // (RFC 2403)
        break;
    }
    uint8_t ce[36], se[36], ca[32], sa[32];
    random.fill(ByteView(ce));
    random.fill(ByteView(se));
    random.fill(ByteView(ca));
    random.fill(ByteView(sa));
    uint8_t spis[8];
    random.fill(ByteView(spis));
    const uint32_t c2s = (uint32_t(spis[0]) << 24 | uint32_t(spis[1]) << 16 | uint32_t(spis[2]) << 8 | spis[3]) | 0x1000;
    const uint32_t s2c = (uint32_t(spis[4]) << 24 | uint32_t(spis[5]) << 16 | uint32_t(spis[6]) << 8 | spis[7]) | 0x1000;
    esp_in_sa.wipe();
    esp_out_sa.wipe();
    esp_keys = false;
    esp_learned = false;
    if (cipher != EspCipher::GcmNoSalt) {
      const ConstByteView no;
      const bool aead = s.encryption == ipsec::Encryption::AesGcm16;
      esp_keys = esp_in_sa.init(s, c2s, ConstByteView(ce, ebits / 8), aead ? no : ConstByteView(ca, abits / 8), 64) &&
                 esp_out_sa.init(s, s2c, ConstByteView(se, ebits / 8), aead ? no : ConstByteView(sa, abits / 8), 0);
      assert(esp_keys);
    }
    auto hexspi = [](uint32_t v) {
      char b[16];
      std::snprintf(b, sizeof b, "0x%08x", v);
      return std::string(b);
    };
    std::string x = "<ipsec><udp-port>4501</udp-port><ipsec-mode>esp-tunnel</ipsec-mode><enc-algo>" + std::string(enc) + "</enc-algo><hmac-algo>" +
                    hmac + "</hmac-algo><c2s-spi>" + hexspi(c2s) + "</c2s-spi><s2c-spi>" + hexspi(s2c) + "</s2c-spi>";
    x += "<akey-s2c><bits>" + std::to_string(abits) + "</bits><val>" + hex_of(sa, abits / 8) + "</val></akey-s2c>";
    x += "<ekey-s2c><bits>" + std::to_string(ebits) + "</bits><val>" + hex_of(se, ebits / 8) + "</val></ekey-s2c>";
    x += "<akey-c2s><bits>" + std::to_string(abits) + "</bits><val>" + hex_of(ca, abits / 8) + "</val></akey-c2s>";
    x += "<ekey-c2s><bits>" + std::to_string(ebits) + "</bits><val>" + hex_of(ce, ebits / 8) + "</val></ekey-c2s></ipsec>";
    return x;
  }

  std::string gateway_config() {
    if (malformed_config) return "<?xml version=\"1.0\"?><response status=\"success\"><ip-address>10.99.0.2</ip-addr";
    return "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n<response status=\"success\"><need-tunnel>yes</need-tunnel>"
           "<ssl-tunnel-url>/ssl-tunnel-connect.sslvpn</ssl-tunnel-url><portal>GW-West</portal><user>alice</user>"
           "<lifetime>86400</lifetime><timeout>" + std::to_string(timeout ? timeout : 3600) + "</timeout><disconnect-on-idle>3600</disconnect-on-idle>"
           "<bw-c2s>1000</bw-c2s><bw-s2c>1000</bw-s2c><gw-address>10.0.0.2</gw-address>" +
           std::string(v6_esp ? "<gw-address-v6>2001:db8::2</gw-address-v6>" : "") + "<ip-address>10.99.0.2</ip-address>"
           "<netmask>255.255.255.0</netmask><ip-address-v6>fd99::2/64</ip-address-v6><mtu>1400</mtu>"
           "<dns><member>10.99.0.1</member></dns><dns-v6><member>fd99::1</member></dns-v6><wins><member>10.99.0.5</member></wins>"
           "<dns-suffix><member>corp.example</member><member>lab.example</member></dns-suffix>"
           "<default-gateway>10.99.0.1</default-gateway><no-direct-access-to-local-network>no</no-direct-access-to-local-network>"
           "<access-routes><member>10.99.0.0/24</member><member>172.16.0.0/12</member></access-routes>"
           "<access-routes-v6><member>fd99::/64</member></access-routes-v6>"
           "<exclude-access-routes><member>10.99.0.200/32</member></exclude-access-routes>" + ipsec_block() + "</response>\n";
  }

  bool session_ok(const std::map<std::string, std::string>& f) {
    auto get = [&](const char* k) { auto it = f.find(k); return it == f.end() ? std::string() : it->second; };
    return !cookie.empty() && get("authcookie") == cookie && get("user") == user && get("portal") == "GW-West" && get("domain") == "corp.example" &&
           get("computer") == "tcos";
  }

  void handle_request(Conn& c, const std::string& head, const std::string& body) {
    const std::string line = head.substr(0, head.find("\r\n"));
    const std::string path = line.substr(line.find(' ') + 1, line.rfind(' ') - line.find(' ') - 1);
    const std::string host = header(head, "Host");
    requests.push_back(line.substr(0, line.find(' ')) + " " + path.substr(0, path.find('?')) + " " + host);
    if (line.rfind("GET /ssl-tunnel-connect.sslvpn?", 0) == 0) return handle_tunnel(c, path);
    const auto f = parse_form(body);
    auto get = [&](const char* k) { auto it = f.find(k); return it == f.end() ? std::string() : it->second; };
    if (header(head, "Content-Type") != "application/x-www-form-urlencoded") {
      respond(c, "400 Bad Request", "");
      return;
    }
    const std::string p = path.substr(0, path.find('?'));
    if (p == "/global-protect/prelogin.esp" || p == "/ssl-vpn/prelogin.esp") {
      last_clientos = path.substr(path.find("clientos=") + 9);
      if (p[1] == 'g' && !is_portal) respond(c, "200 OK", prelogin(true));
      else respond(c, "200 OK", prelogin(p[1] == 'g'));
      return;
    }
    if (p == "/global-protect/getconfig.esp") {
      if (!is_portal) {
        respond(c, "404 Not Found", "");
        return;
      }
      if (get("jnlpReady") != "jnlpReady" || get("clientVer") != "4100" || get("server") != "vpn.example.test" || get("computer") != "tcos") {
        respond(c, "400 Bad Request", "");
        return;
      }
      last_os = get("os-version");
      bool changed_now = false;
      if (portal_expired) {
        std::string page;
        if (take_new_password(f, &page)) {
          portal_expired = false;
          changed_now = true;
        } else {
          if (page.empty()) {
            if (get("user") != user || get("passwd") != password) {
              respond(c, "512 Custom error", "");
              return;
            }
            page = change_password_page("Your password has expired. Please change it.");
          }
          respond(c, "200 OK", page);
          return;
        }
      }
      if (portal_challenge && get("inputStr") == input_str) {
        if (get("passwd") != otp) {
          respond(c, "512 Custom error", "");
          return;
        }
      } else if (!changed_now && (get("user") != user || get("passwd") != password)) {
        if (portal_512) respond(c, "512 Custom error", "");
        else respond(c, "200 OK", "<html><script>var respStatus = \"Error\";\nvar respMsg = \"Invalid username or password\";\n</script></html>");
        return;
      } else if (portal_challenge && !changed_now) {
        ++challenges;
        respond(c, "200 OK", "<?xml version=\"1.0\"?><challenge><user>alice</user><inputstr>" + input_str +
                                 "</inputstr><respmsg>Enter the portal code</respmsg></challenge>");
        return;
      }
      ++portal_logins;
      respond(c, "200 OK", policy());
      return;
    }
    if (p == "/ssl-vpn/login.esp") {
      if (get("jnlpReady") != "jnlpReady" || get("clientVer") != "4100" || get("ok") != "Login") {
        respond(c, "400 Bad Request", "");
        return;
      }
      gateway_user_seen = get("user");
      gateway_passwd_seen = get("passwd");
      login_internal_seen = get("internal");
      login_client_ip_seen = get("client-ip");
      portal_cookie_seen = get("portal-userauthcookie");
      prelogin_cookie_seen = get("prelogin-cookie");
      for (auto& k : conns)
        if (k->tls && !k->tls->client_certificate.empty()) client_cert_seen = k->tls->client_certificate;
      bool changed_now = false;
      if (gateway_expired && !saml && !cert_sign_in) {
        std::string page;
        if (take_new_password(f, &page)) {
          gateway_expired = false;
          changed_now = true;
        } else {
          if (page.empty()) {
            if (get("user") != user || get("passwd") != password) {
              respond(c, "200 OK", "<html><script>var respStatus = \"Error\";\nvar respMsg = \"Invalid username or password\";\n</script></html>");
              return;
            }
            page = change_password_page("Password expired");
          }
          respond(c, "200 OK", page);
          return;
        }
      }
      bool ok;
      if (saml) ok = get("user") == user && get("prelogin-cookie") == saml_cookie;
      else if (cert_sign_in) ok = get("user") == user && !client_cert_seen.empty();
      else if (gateway_challenge && get("inputStr") == input_str) ok = get("passwd") == otp;
      else ok = changed_now || (get("user") == user && (get("passwd") == password || get("portal-userauthcookie") == "PUAC-1"));
      if (!ok) {
        respond(c, "200 OK", "<html><script>var respStatus = \"Error\";\nvar respMsg = \"Authentication failed: Invalid username or password \";\n</script></html>");
        return;
      }
      if (gateway_challenge && !saml && !cert_sign_in && get("inputStr") != input_str && get("new-passwd").empty()) {
        ++challenges;
        respond(c, "200 OK", "<html><head></head><body><script type=\"text/javascript\">var respStatus = \"Challenge\";\n"
                             "var respMsg = \"Enter the code from your token\";\nthisForm.inputStr.value = \"" + input_str + "\";\n</script></body></html>");
        return;
      }
      ++gateway_logins;
      respond(c, "200 OK", jnlp(host));
      return;
    }
    if (p == "/ssl-vpn/getconfig.esp") {
      if (!session_ok(f) || get("client-type") != "1" || get("protocol-version") != "p1" || get("hmac-algo").find("sha1") == std::string::npos) {
        respond(c, "200 OK", "<response status=\"error\"><error>Invalid authentication cookie</error></response>");
        return;
      }
      ++getconfigs;
      last_preferred_ip = get("preferred-ip");
      getconfig_internal_seen = get("internal");
      hmac_offered = get("hmac-algo");
      respond(c, "200 OK", gateway_config());
      return;
    }
    if (p == "/ssl-vpn/hipreportcheck.esp") {
      hip_client_ip_seen = get("client-ip");
      if (expire_session) {
        respond(c, "512 Custom error", "");
        return;
      }
      if (!session_ok(f) || get("client-role") != "global-protect-full" || get("client-ip") != hip_client_ip) {
        respond(c, "200 OK", "<response status=\"error\"><error>Invalid authentication cookie</error></response>");
        return;
      }
      ++hip_checks;
      check_md5 = get("md5");
      const bool needed = hip_needed && report_md5 != check_md5;
      respond(c, "200 OK", "<response status=\"success\"><hip-report-needed>" + std::string(needed ? "yes" : "no") + "</hip-report-needed></response>");
      return;
    }
    if (p == "/ssl-vpn/hipreport.esp") {
      if (!session_ok(f)) {
        respond(c, "200 OK", "<response status=\"error\"><error>Invalid authentication cookie</error></response>");
        return;
      }
      ++hip_reports;
      last_report = get("report");
      const size_t a = last_report.find("<md5-sum>"), b = last_report.find("</md5-sum>");
      if (a != std::string::npos && b != std::string::npos) report_md5 = last_report.substr(a + 9, b - a - 9);
      respond(c, "200 OK", "<response status=\"success\"></response>");
      return;
    }
    if (p == "/ssl-vpn/logout.esp") {
      if (session_ok(f)) {
        ++logouts;
        cookie.clear();
      }
      respond(c, "200 OK", "<?xml version=\"1.0\" encoding=\"UTF-8\" ?><response status=\"success\"><logout>ok</logout></response>");
      return;
    }
    respond(c, "404 Not Found", "");
  }

  void handle_tunnel(Conn& c, const std::string& path) {
    const auto f = parse_form(path.substr(path.find('?') + 1));
    auto get = [&](const char* k) { auto it = f.find(k); return it == f.end() ? std::string() : it->second; };
    if (reject_tunnel || cookie.empty() || get("authcookie") != cookie || get("user") != user || f.size() != 2) {
      send_tls(c, "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n");
      return;
    }
    ++tunnels;
    if (tunnel && tunnel != &c) tunnel->closed = true;
    tunnel = &c;
    c.tunnel = true;
    // (the gateway forgets the ESP keys once the HTTPS tunnel is used)
    esp_keys = false;
    esp_learned = false;
    send_tls(c, "START_TUNNEL");
  }

  void serve_conn(Conn& c) {
    uint8_t buffer[8192];
    for (uint32_t n; (n = c.socket->receive(ByteView(buffer))) > 0;)
      if (!c.tls->receive(ConstByteView(buffer, n))) c.closed = true;
    Bytes got = c.tls->take_application();
    c.app.insert(c.app.end(), got.begin(), got.end());
    while (!c.closed) {
      if (!c.tunnel) {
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
      } else {
        if (c.app.size() < 16) break;
        if (c.app[0] != 0x1A || c.app[1] != 0x2B || c.app[2] != 0x3C || c.app[3] != 0x4D) {
          c.closed = true;
          break;
        }
        const uint16_t type = uint16_t(c.app[4]) << 8 | c.app[5];
        const size_t n = size_t(c.app[6]) << 8 | c.app[7];
        if (c.app.size() < 16 + n) break;
        const Bytes payload(c.app.begin() + 16, c.app.begin() + 16 + n);
        c.app.erase(c.app.begin(), c.app.begin() + 16 + n);
        if (type == 0 && n == 0) {
          ++keepalives;
          c.tls->send_application(octest::cv(gpst_frame(0, Bytes())));   // (the gateway answers a keepalive with one)
        } else if (type == 0x0800 || type == 0x86DD) {
          ++gpst_in;
          bed.tunnel_b.deliver(octest::cv(payload));
        }
      }
    }
    Bytes out = c.tls->take_output();
    c.pending.insert(c.pending.end(), out.begin(), out.end());
    while (!c.pending.empty()) {
      const uint32_t n = c.socket->send(ConstByteView(c.pending.data(), c.pending.size()));
      if (!n) break;
      c.pending.erase(c.pending.begin(), c.pending.begin() + n);
    }
    if (c.closed) {
      if (c.pending.empty()) c.socket->close();
      if (tunnel == &c) tunnel = nullptr;
    }
  }

  // An ICMP echo request to the gateway's address with the probe's payload: answered with the echo reply
  // An ICMPv6 echo request to the gateway's IPv6 address (gw-address-v6) from the tunnel's IPv6 address, with the probe's payload
  bool answer_probe6(const Bytes& ip) {
    if (ip.size() != 40 + 8 + 16 || (ip[0] >> 4) != 6 || ip[6] != 58 || ip[40] != 128) return false;
    static const char magic[] = "monitor\x00\x00pan ha ";
    if (memcmp(ip.data() + 48, magic, 16) != 0) return false;
    Ipv6Address gw, from, tunnel;
    parse_ipv6("2001:db8::2", &gw);
    parse_ipv6("fd99::2", &tunnel);
    memcpy(from.bytes, ip.data() + 8, 16);
    CHECK(memcmp(ip.data() + 24, gw.bytes, 16) == 0 && memcmp(from.bytes, tunnel.bytes, 16) == 0);
    CHECK((uint16_t(ip[4]) << 8 | ip[5]) == 24 && ip[7] == 128);
    // the checksum over the pseudo-header (RFC 8200 8.1) and the message
    auto icmp6_sum = [](const Bytes& p) {
      uint32_t sum = 0;
      Bytes pseudo(p.begin() + 8, p.begin() + 40);
      const uint8_t tail[8] = {0, 0, 0, uint8_t(p.size() - 40), 0, 0, 0, 58};
      pseudo.insert(pseudo.end(), tail, tail + 8);
      pseudo.insert(pseudo.end(), p.begin() + 40, p.end());
      return ones_sum(pseudo.data(), pseudo.size(), sum);
    };
    CHECK(icmp6_sum(ip) == 0);
    CHECK((uint16_t(ip[44]) << 8 | ip[45]) == 0x4747);
    ++probes;
    ++probes6;
    Bytes r = ip;
    for (int i = 0; i < 16; ++i) std::swap(r[8 + i], r[24 + i]);
    r[40] = 129;
    r[42] = r[43] = 0;
    const uint16_t cs = icmp6_sum(r);
    r[42] = uint8_t(cs >> 8), r[43] = uint8_t(cs);
    send_esp(r);
    return true;
  }

  bool answer_probe(const Bytes& ip) {
    if (answer_probe6(ip)) return true;
    if (ip.size() < 20 + 8 + 16 || (ip[0] >> 4) != 4) return false;
    const size_t h = size_t(ip[0] & 15) * 4;
    if (ip[9] != 1 || ip[16] != 10 || ip[17] != 0 || ip[18] != 0 || ip[19] != 2 || ip[h] != 8) return false;
    static const char magic[] = "monitor\x00\x00pan ha ";
    if (memcmp(ip.data() + h + 8, magic, 16) != 0) return false;
    CHECK(ip[12] == 10 && ip[13] == 99 && ip[14] == 0 && ip[15] == 2);   // (from the tunnel address)
    CHECK(ones_sum(ip.data(), h) == 0 && ones_sum(ip.data() + h, ip.size() - h) == 0);
    CHECK((uint16_t(ip[h + 4]) << 8 | ip[h + 5]) == 0x4747);
    ++probes;
    Bytes r = ip;
    for (int i = 0; i < 4; ++i) std::swap(r[12 + i], r[16 + i]);
    r[10] = r[11] = 0;
    const uint16_t hs = ones_sum(r.data(), h);
    r[10] = uint8_t(hs >> 8), r[11] = uint8_t(hs);
    r[h] = 0;
    r[h + 2] = r[h + 3] = 0;
    const uint16_t cs = ones_sum(r.data() + h, r.size() - h);
    r[h + 2] = uint8_t(cs >> 8), r[h + 3] = uint8_t(cs);
    send_esp(r);
    return true;
  }

  bool send_esp(const Bytes& ip) {
    if (!esp_keys || !esp_learned || drop_udp) return false;
    uint8_t out[20000];
    uint32_t n = 0;
    if (!esp_out_sa.seal((ip[0] >> 4) == 6 ? ipsec::kNextHeaderIpv6 : ipsec::kNextHeaderIpv4, octest::cv(ip), ByteView(out), &n)) return false;
    return udp->send_to_ip(client_udp, client_udp_port, ConstByteView(out, n));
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
      if (!c->socket->failed()) serve_conn(*c);
    uint8_t buffer[20000];
    IpAddress from;
    uint16_t port = 0;
    uint32_t n = 0;
    while (udp->receive_from_ip(ByteView(buffer), &from, &port, &n)) {
      if (drop_udp || !esp_keys) continue;
      uint8_t next = 0;
      ConstByteView payload;
      if (esp_in_sa.open(ByteView(buffer, n), &next, &payload) != ipsec::EspSa::Opened::Ok) continue;
      client_udp = from;
      client_udp_port = port;
      esp_learned = true;
      const Bytes ip(payload.data(), payload.data() + payload.size());
      if (answer_probe(ip)) continue;
      ++esp_in;
      bed.tunnel_b.deliver(payload);
    }
  }

  // An inner packet for the client: over ESP once the client's probe came, else the HTTPS tunnel.
  bool send_packet(ConstByteView p) {
    if (dead) return false;
    const Bytes packet(p.data(), p.data() + p.size());
    if (send_esp(packet)) return true;
    if (!tunnel) return false;
    tunnel->tls->send_application(octest::cv(gpst_frame((packet[0] >> 4) == 6 ? 0x86DD : 0x0800, packet)));
    serve_conn(*tunnel);
    return true;
  }

  void drop_tcp() {
    if (!tunnel) return;
    tunnel->socket->abort();
    tunnel->closed = true;
    tunnel = nullptr;
  }
  int count(const std::string& what) const {
    int n = 0;
    for (auto& r : requests) n += r.find(what) != std::string::npos;
    return n;
  }
};

// What the manager does for the gateway the portal names: names from a table, the moves counted.
struct TestLocator final : IServerLocator {
  INetworkStack* stack = nullptr;
  std::map<std::string, IpAddress> names;
  std::vector<IpAddress> moves;
  std::vector<std::string> resolved;
  std::vector<std::pair<IpAddress, std::string>> ptr;   // reverse lookups: an address's PTR name
  std::vector<IpAddress> reversed;
  bool resolve_address(const IpAddress& address, String* name) override {
    reversed.push_back(address);
    for (auto& [a, n] : ptr)
      if (a == address) return name->assign(StringView(n.data(), n.size()));
    return false;
  }
  bool resolve(StringView name, IpAddress* out) override {
    resolved.push_back(str(name));
    auto it = names.find(str(name));
    if (it == names.end()) return false;
    *out = it->second;
    return true;
  }
  INetworkStack* move_server(const IpAddress& server) override {
    moves.push_back(server);
    return stack;
  }
};

// ---------------------------------------------------------------- a connection through the bed

struct Fixture {
  VpnBed bed;
  GpServer server{bed};
  TestAllocator a;
  VpnProfile profile{a};
  TestLocator locator;
  bool use_locator = true;
  IpAddress server_address = IpAddress(Ipv4Address::make(10, 0, 0, 2));
  UniquePointer<IVpnTunnel> client;

  Fixture() {
    profile.protocol = VpnProtocol::GlobalProtect;
    (void)profile.name.assign("Office");
    (void)profile.server.assign("vpn.example.test");
    (void)profile.settings.set(keys::kUser, "alice");
    bed.secrets.secrets["password"] = "secret";
    bed.secrets.answers["Enter the code from your token"] = "424242";
    bed.secrets.answers["Enter the portal code"] = "424242";
    locator.stack = &bed.lan.a;
    locator.names["gw1.example.test"] = IpAddress(Ipv4Address::make(10, 0, 0, 2));
    locator.names["gw2.example.test"] = IpAddress(Ipv4Address::make(10, 0, 0, 2));
    locator.names["gwi.example.test"] = IpAddress(Ipv4Address::make(10, 0, 0, 2));
  }
  bool connect(int max_ms = 20000) {
    TunnelEnvironment env = bed.environment(profile, server_address);
    if (use_locator) env.locator = &locator;
    client = make_tunnel(env);   // (the factory the manager uses)
    bed.client = client.get();
    bed.server_poll = [this] { server.poll(); };
    bed.server_send = [this](ConstByteView p) { return server.send_packet(p); };
    if (!client || !client->start()) return false;
    const bool up = bed.run_until([&] { return client->state() == TunnelState::Up || tunnel_finished(client->state()); }, max_ms);
    if (!up || client->state() != TunnelState::Up) return false;
    bed.bring_up(client->addresses());
    return true;
  }
  // Up to the point where the tunnel says this computer is inside (no tunnel).
  bool connect_inside(int max_ms = 20000) {
    TunnelEnvironment env = bed.environment(profile, server_address);
    if (use_locator) env.locator = &locator;
    client = make_tunnel(env);
    bed.client = client.get();
    bed.server_poll = [this] { server.poll(); };
    bed.server_send = [this](ConstByteView p) { return server.send_packet(p); };
    if (!client || !client->start()) return false;
    bed.run_until([&] { return client->state() == TunnelState::Inside || tunnel_finished(client->state()); }, max_ms);
    return client->state() == TunnelState::Inside;
  }
  bool on(const char* what, int max_ms = 15000) {
    return bed.run_until([&] { return str(client->description()).find(what) != std::string::npos; }, max_ms);
  }
  void finish() {
    if (client) {
      client->stop();
      bed.run_until([&] { return tunnel_finished(client->state()); }, 10000);
    }
  }
};

// ---------------------------------------------------------------- the whole way: portal, gateway, challenge, HIP, ESP

static void test_full_esp() {
  Fixture f;
  CHECK(f.connect());
  if (f.client->state() != TunnelState::Up) return;
  // the portal, then the gateway it ranks first for this region (gw2: priority 1 for US), found through the locator
  CHECK(f.server.portal_logins == 1 && f.server.gateway_logins == 1 && f.server.challenges == 1);
  CHECK(f.server.count("POST /global-protect/prelogin.esp vpn.example.test") == 1);
  CHECK(f.server.count("POST /global-protect/getconfig.esp vpn.example.test") == 1);
  CHECK(f.server.count("POST /ssl-vpn/prelogin.esp gw2.example.test") == 1);
  CHECK(f.server.count("POST /ssl-vpn/login.esp gw2.example.test") == 2);   // (the password, then the code)
  CHECK(f.locator.moves.size() == 1 && f.locator.resolved.size() == 1 && f.locator.resolved[0] == "gw2.example.test");
  CHECK(f.server.portal_cookie_seen == "PUAC-1");
  CHECK(f.server.last_clientos == "Linux");
  CHECK(f.server.last_os.find("TheoryCraftOS") == 0);
  // TOFU: the portal's and the gateway's certificates, each once
  CHECK(f.bed.secrets.identities.size() == 2 && f.bed.secrets.identities[0] == "globalprotect:vpn.example.test:443" &&
        f.bed.secrets.identities[1] == "globalprotect:gw2.example.test:443");
  bool asked_code = false;
  for (auto& q : f.bed.secrets.asked) asked_code |= q == "ask:Enter the code from your token";
  CHECK(asked_code);
  // what the gateway gave
  const TunnelAddresses& t = f.client->addresses();
  CHECK(t.ipv4 == Ipv4Address::make(10, 99, 0, 2) && t.ipv4_prefix == 24);
  CHECK(t.ipv6 == Ipv6Address::make(0xFD99, 0, 0, 0, 0, 0, 0, 2) && t.ipv6_prefix == 64);
  CHECK(t.dns_count == 2 && t.route_count == 3 && t.excluded_count == 1 && !t.default_route);
  CHECK(str(t.domain_view()) == "corp.example");
  CHECK(t.mtu == 1400);
  // the HIP check asked for a report: it went, with the md5 of the check, and says what this computer is and has
  CHECK(f.server.hip_checks == 1 && f.server.hip_reports == 1);
  CHECK(!f.server.check_md5.empty() && f.server.report_md5 == f.server.check_md5);
  CHECK(f.server.last_report.find("<os>TheoryCraftOS") != std::string::npos);
  CHECK(f.server.last_report.find("<entry name=\"firewall\">") != std::string::npos);
  CHECK(f.server.last_report.find("<list/>") != std::string::npos);
  CHECK(f.server.last_report.find("<user-name>alice</user-name>") != std::string::npos);
  CHECK(f.server.last_report.find("10.99.0.2") != std::string::npos);
  // ESP: the probe answered, then traffic both ways over UDP 4501
  CHECK(str(f.client->description()).find("ESP AES-CBC-128") != std::string::npos || str(f.client->description()).find("ESP ") != std::string::npos);
  CHECK(f.server.probes >= 1 && f.server.tunnels == 0);
  CHECK(f.bed.echo(30000));
  CHECK(f.bed.echo(20000, true));
  CHECK(f.bed.udp_round_trip(1300));
  CHECK(f.server.esp_in > 10 && f.server.gpst_in == 0);
  // the probes are ESP's keepalive: 25 quiet seconds stay up
  const int probes = f.server.probes;
  f.bed.run_until([] { return false; }, 25000);
  CHECK(f.server.probes >= probes + 2);
  CHECK(f.client->state() == TunnelState::Up && str(f.client->description()).find("ESP") != std::string::npos);
  CHECK(f.bed.echo(5000));
  // stop: logout.esp with the session
  f.finish();
  CHECK(f.client->state() == TunnelState::Closed);
  CHECK(f.server.logouts == 1);
  for (auto& r : f.server.requests) CHECK(r.find("HTTP") == std::string::npos);
}

// ---------------------------------------------------------------- the HTTPS tunnel: ESP refused, ESP silent, ESP off, keys renewed

static void test_https_tunnel() {
  {  // ESP never answers the probe: after 5 seconds the HTTPS tunnel
    Fixture f;
    f.server.drop_udp = true;
    CHECK(f.connect());
    if (f.client->state() != TunnelState::Up) return;
    CHECK(str(f.client->description()).find("HTTPS tunnel") != std::string::npos);
    CHECK(f.server.tunnels == 1);
    CHECK(has_log(f.bed.logs, "did not answer the probe"));
    CHECK(f.bed.echo(30000));
    CHECK(f.bed.echo(20000, true));
    CHECK(f.bed.udp_round_trip(1350));
    CHECK(f.server.gpst_in > 10 && f.server.esp_in == 0);
    // keepalives every 10 seconds, answered
    f.bed.run_until([] { return false; }, 25000);
    CHECK(f.server.keepalives >= 2 && f.client->state() == TunnelState::Up);
    f.finish();
    CHECK(f.server.logouts == 1);
  }
  {  // ESP off in the profile
    Fixture f;
    (void)f.profile.settings.set(globalprotect_keys::kUseEsp, "0");
    CHECK(f.connect());
    CHECK(f.server.probes == 0 && f.server.tunnels == 1);
    CHECK(f.bed.echo(10000));
    f.finish();
  }
  {  // AES-GCM without its salt: not used, the HTTPS tunnel at once
    Fixture f;
    f.server.cipher = EspCipher::GcmNoSalt;
    CHECK(f.connect());
    CHECK(f.server.probes == 0 && f.server.tunnels == 1);
    CHECK(has_log(f.bed.logs, "4-byte salt"));
    CHECK(f.bed.echo(5000));
    f.finish();
  }
  {  // AES-256-CBC with SHA-256, AES-256-GCM, and AES-128-CBC with HMAC-MD5-96 (offered as openconnect does): ESP
    for (EspCipher c : {EspCipher::Cbc256Sha256, EspCipher::Gcm256, EspCipher::Md5}) {
      Fixture f;
      f.server.cipher = c;
      CHECK(f.connect());
      CHECK(f.on("ESP"));
      CHECK(f.server.tunnels == 0);
      CHECK(f.server.hmac_offered == "sha1,md5,sha256");
      if (c == EspCipher::Md5) CHECK(f.on("HMAC-MD5-96"));
      CHECK(f.bed.echo(20000) && f.bed.echo(10000, true));
      CHECK(f.bed.udp_round_trip(1350));
      CHECK(f.server.esp_in > 10);
      f.finish();
    }
  }
  {  // ESP goes silent while up: the HTTPS tunnel takes over
    Fixture f;
    CHECK(f.connect());
    CHECK(f.on("ESP"));
    CHECK(f.bed.echo(5000));
    f.server.drop_udp = true;
    CHECK(f.on("HTTPS tunnel", 45000));
    CHECK(f.client->state() == TunnelState::Up && f.server.tunnels == 1);
    CHECK(f.bed.echo(20000));
    f.finish();
  }
  {  // new keys a minute before <timeout>: getconfig again, a new SA, under traffic
    Fixture f;
    f.server.timeout = 90;
    CHECK(f.connect());
    CHECK(f.on("ESP"));
    const int configs = f.server.getconfigs;
    CHECK(f.bed.run_until([&] { return f.client->statistics().rekeys >= 1; }, 50000));   // (at 45 seconds)
    CHECK(f.server.getconfigs == configs + 1);
    CHECK(f.server.last_preferred_ip == "10.99.0.2");
    CHECK(f.on("ESP"));
    CHECK(f.bed.echo(20000));
    CHECK(f.server.hip_reports == 1);   // (the report with the same md5 is not wanted twice)
    f.finish();
  }
}

// ---------------------------------------------------------------- reconnecting

static void test_reconnect() {
  Fixture f;
  (void)f.profile.settings.set(globalprotect_keys::kUseEsp, "0");
  CHECK(f.connect());
  if (f.client->state() != TunnelState::Up) return;
  CHECK(f.bed.echo(5000));
  // the tunnel's TCP is cut: getconfig with the session again, and a new tunnel
  const int configs = f.server.getconfigs;
  f.server.drop_tcp();
  CHECK(f.bed.run_until([&] { return has_log(f.bed.logs, "tunnel up again"); }, 60000));
  CHECK(f.server.tunnels == 2);
  CHECK(f.server.getconfigs == configs + 1 && f.server.gateway_logins == 1);
  CHECK(f.server.last_preferred_ip == "10.99.0.2");
  CHECK(f.client->state() == TunnelState::Up);
  CHECK(f.bed.echo(10000));
  // the gateway goes away for good: the reconnect window ends with Timeout
  f.server.drop_tcp();
  f.server.dead = true;
  CHECK(f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 200000));
  CHECK(f.client->state() == TunnelState::Failed && f.client->error() == TunnelError::Timeout);
}

// ---------------------------------------------------------------- portal and gateway choices

static void test_choices() {
  {  // the profile names the gateway (by its description)
    Fixture f;
    (void)f.profile.settings.set(globalprotect_keys::kGateway, "East & North");
    CHECK(f.connect());
    CHECK(f.server.count("POST /ssl-vpn/login.esp gw1.example.test") == 2);
    CHECK(f.bed.echo(5000));
    f.finish();
  }
  {  // a tie in priority: the user picks, by number
    Fixture f;
    f.server.tie = true;
    f.bed.secrets.answers["Gateway"] = "1";
    CHECK(f.connect());
    CHECK(f.server.count("POST /ssl-vpn/login.esp gw1.example.test") == 2);
    bool asked = false;
    for (auto& q : f.bed.secrets.asked) asked |= q.find("ask:Gateway: 1 East & North; 2 West;") == 0;
    CHECK(asked);
    f.finish();
  }
  {  // a gateway the portal does not list
    Fixture f;
    (void)f.profile.settings.set(globalprotect_keys::kGateway, "gw9.example.test");
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Configuration);
    CHECK(str(f.client->error_text()).find("gw1.example.test") != std::string::npos);
  }
  {  // no locator to find the gateway by name
    Fixture f;
    f.use_locator = false;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Unreachable);
  }
  {  // the server is no portal: it is signed in to as a gateway; with connect_to = portal that is an error
    Fixture f;
    f.server.is_portal = false;
    CHECK(f.connect());
    CHECK(f.server.portal_logins == 0 && f.server.gateway_logins == 1);
    CHECK(f.server.count("POST /ssl-vpn/login.esp vpn.example.test") == 2);
    CHECK(f.server.portal_cookie_seen.empty());
    CHECK(f.bed.echo(10000));
    f.finish();

    Fixture p;
    p.server.is_portal = false;
    (void)p.profile.settings.set(globalprotect_keys::kConnectTo, "portal");
    CHECK(!p.connect());
    CHECK(p.client->error() == TunnelError::Configuration);
  }
  {  // connect_to = gateway: no portal request at all; reported as Windows
    Fixture f;
    (void)f.profile.settings.set(globalprotect_keys::kConnectTo, "gateway");
    (void)f.profile.settings.set(globalprotect_keys::kOs, "Windows");
    CHECK(f.connect());
    CHECK(f.server.count("/global-protect/") == 0 && f.server.last_clientos == "Windows");
    f.finish();
  }
  {  // the portal's own second factor (XML <challenge>), and the portal as its own gateway
    Fixture f;
    f.server.portal_challenge = true;
    f.server.same_host_gateway = true;
    f.server.gateway_challenge = false;
    f.use_locator = false;
    CHECK(f.connect());
    CHECK(f.server.challenges == 1 && f.server.portal_logins == 1 && f.server.gateway_logins == 1);
    CHECK(f.bed.secrets.identities.size() == 1);   // (one host)
    CHECK(f.bed.echo(5000));
    f.finish();
  }
  {  // hip_report = 0: none sent, the connection goes on; and a gateway that wants none
    Fixture f;
    (void)f.profile.settings.set(globalprotect_keys::kHipReport, "0");
    CHECK(f.connect());
    CHECK(f.server.hip_checks == 1 && f.server.hip_reports == 0);
    CHECK(has_log(f.bed.logs, "hip_report = 0"));
    f.finish();
    Fixture g;
    g.server.hip_needed = false;
    CHECK(g.connect());
    CHECK(g.server.hip_checks == 1 && g.server.hip_reports == 0);
    g.finish();
  }
}

// ---------------------------------------------------------------- identity

static void test_identity() {
  {  // the profile's CA vouches for the server: nothing asked
    Fixture f;
    f.server.same_host_gateway = true;
    (void)f.profile.settings.set(keys::kCaCertificate, StringView(octest::pem_of(f.server.cert).c_str()));
    CHECK(f.connect());
    CHECK(f.bed.secrets.identities.empty());
    f.finish();
  }
  {  // a CA that does not match, and the user does not trust it: ServerIdentity
    Fixture f;
    TestRandom other(9);
    uint8_t k[32];
    const Bytes stranger = octest::make_test_certificate(other, "other.example", k);
    (void)f.profile.settings.set(keys::kCaCertificate, StringView(octest::pem_of(stranger).c_str()));
    f.bed.secrets.trust_identities = false;
    CHECK(!f.connect());
    CHECK(f.client->state() == TunnelState::Failed && f.client->error() == TunnelError::ServerIdentity);
    CHECK(f.bed.secrets.identities.size() == 1 && f.server.portal_logins == 0);
  }
  {  // pins: the certificate's sha256 matches; a wrong one fails without asking; a broken one is a configuration error
    Fixture f;
    f.server.same_host_gateway = true;
    uint8_t h[32];
    crypto::hash(crypto::HashKind::Sha256, octest::cv(f.server.cert), h);
    (void)f.profile.settings.set(globalprotect_keys::kServerCert, StringView(("sha256:" + hex_of(h, 32)).c_str()));
    CHECK(f.connect());
    CHECK(f.bed.secrets.identities.empty());
    f.finish();

    Fixture w;
    h[0] ^= 1;
    (void)w.profile.settings.set(globalprotect_keys::kServerCert, StringView(("sha256:" + hex_of(h, 32)).c_str()));
    CHECK(!w.connect());
    CHECK(w.client->error() == TunnelError::ServerIdentity && w.bed.secrets.identities.empty());

    Fixture bad;
    (void)bad.profile.settings.set(globalprotect_keys::kServerCert, "sha256:zz");
    CHECK(!bad.connect());
    CHECK(bad.client->error() == TunnelError::Configuration);
  }
}

// ---------------------------------------------------------------- failures

static void test_failures() {
  {  // a wrong password at the portal (512) and at a gateway (respStatus Error)
    Fixture f;
    f.bed.secrets.secrets["password"] = "wrong";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication);

    Fixture g;
    g.server.portal_512 = false;
    g.bed.secrets.secrets["password"] = "wrong";
    CHECK(!g.connect());
    CHECK(g.client->error() == TunnelError::Authentication);
    CHECK(str(g.client->error_text()).find("Invalid username or password") != std::string::npos);

    Fixture h;
    h.server.is_portal = false;
    h.bed.secrets.secrets["password"] = "wrong";
    CHECK(!h.connect());
    CHECK(h.client->error() == TunnelError::Authentication);
    CHECK(str(h.client->error_text()).find("Authentication failed") != std::string::npos);
  }
  {  // the wrong code for the challenge
    Fixture f;
    f.bed.secrets.answers["Enter the code from your token"] = "000000";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication);
  }
  {  // no password and no certificate: Cancelled; the challenge not answered: Cancelled
    Fixture f;
    f.bed.secrets.secrets.erase("password");
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Cancelled);
    Fixture g;
    g.bed.secrets.answers.clear();
    CHECK(!g.connect());
    CHECK(g.client->error() == TunnelError::Cancelled);
  }
  {  // malformed XML from getconfig.esp
    Fixture f;
    f.server.malformed_config = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Protocol);
  }
  {  // the gateway refuses the tunnel (502)
    Fixture f;
    f.server.drop_udp = true;
    f.server.reject_tunnel = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication);
  }
  {  // the session cookie is no longer taken when reconnecting: Authentication
    Fixture f;
    (void)f.profile.settings.set(globalprotect_keys::kUseEsp, "0");
    CHECK(f.connect());
    f.server.cookie = "stale";
    f.server.drop_tcp();
    CHECK(f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 60000));
    CHECK(f.client->error() == TunnelError::Authentication);
  }
  {  // nobody answers
    Fixture f;
    f.server.dead = true;
    CHECK(!f.connect(80000));
    CHECK(tunnel_finished(f.client->state()));
    CHECK(f.client->error() == TunnelError::Timeout || f.client->error() == TunnelError::Unreachable);
  }
  {  // bad settings
    Fixture f;
    (void)f.profile.settings.set(globalprotect_keys::kConnectTo, "neither");
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Configuration);
    Fixture g;
    (void)g.profile.settings.set(globalprotect_keys::kOs, "beos");
    CHECK(!g.connect());
    CHECK(g.client->error() == TunnelError::Configuration);
  }
}

// ---------------------------------------------------------------- SAML and a client certificate

static void test_saml_and_certificate() {
  {  // SAML at the gateway: the address shown, the prelogin-cookie pasted as name=value with the user
    Fixture f;
    f.server.is_portal = false;
    f.server.saml = true;
    f.bed.secrets.answers["Single sign-on"] = "saml-username=alice&prelogin-cookie=PLC-77";
    (void)f.profile.settings.set(keys::kUser, "");
    f.bed.secrets.secrets.erase("password");
    CHECK(f.connect());
    CHECK(f.server.prelogin_cookie_seen == "PLC-77" && f.server.gateway_user_seen == "alice");
    bool shown = false;
    for (auto& q : f.bed.secrets.asked) shown |= q.find("https://idp.example.test/sso?SAMLRequest=abc") != std::string::npos;
    CHECK(shown);
    CHECK(f.bed.echo(5000));
    f.finish();
  }
  {  // the globalprotectcallback: address pasted whole
    Fixture f;
    f.server.is_portal = false;
    f.server.saml = true;
    f.bed.secrets.answers["Single sign-on"] =
        "globalprotectcallback:" + base64("<html><!-- <saml-auth-status>1</saml-auth-status><prelogin-cookie>PLC-77</prelogin-cookie>"
                                          "<saml-username>alice</saml-username> --></html>");
    CHECK(f.connect());
    CHECK(f.server.prelogin_cookie_seen == "PLC-77");
    f.finish();
  }
  {  // a browser: it opens the identity provider and comes back with the server's final page, whose comment holds the cookie
    Fixture f;
    f.server.is_portal = false;
    f.server.saml = true;
    (void)f.profile.settings.set(keys::kUser, "");
    f.bed.secrets.secrets.erase("password");
    f.bed.secrets.web_result = WebSignInResult::Done;
    f.bed.secrets.web_value = "<html><!-- <saml-auth-status>1</saml-auth-status><prelogin-cookie>PLC-77</prelogin-cookie>"
                              "<saml-username>alice</saml-username><saml-slo>no</saml-slo> --></html>";
    CHECK(f.connect());
    CHECK(f.bed.secrets.web_asked.size() == 1 &&
          f.bed.secrets.web_asked[0] ==
              "response:https://idp.example.test/sso?SAMLRequest=abc|https://vpn.example.test/|<saml-auth-status>|saml-auth-status");
    CHECK(f.server.prelogin_cookie_seen == "PLC-77" && f.server.gateway_user_seen == "alice");
    for (auto& q : f.bed.secrets.asked) CHECK(q.rfind("ask:", 0) != 0);   // (nothing asked in words)
    f.finish();
  }
  {  // the result only in the final response's headers (the page says nothing): read from there
    Fixture f;
    f.server.is_portal = false;
    f.server.saml = true;
    (void)f.profile.settings.set(keys::kUser, "");
    f.bed.secrets.secrets.erase("password");
    f.bed.secrets.web_result = WebSignInResult::Done;
    f.bed.secrets.web_value = "<html><body>Login Successful!</body></html>";
    f.bed.secrets.web_headers = "Content-Type: text/html\r\nSAML-Auth-Status: 1\r\nsaml-username: alice\r\nprelogin-cookie: PLC-77\r\n"
                                "saml-slo: no\r\n";
    CHECK(f.connect());
    CHECK(f.server.prelogin_cookie_seen == "PLC-77" && f.server.gateway_user_seen == "alice");
    for (auto& q : f.bed.secrets.asked) CHECK(q.rfind("ask:", 0) != 0);
    CHECK(f.bed.echo(5000));
    f.finish();
  }
  {  // headers and page together: the header wins; a refusal in the headers with its message
    Fixture f;
    f.server.is_portal = false;
    f.server.saml = true;
    f.bed.secrets.web_result = WebSignInResult::Done;
    f.bed.secrets.web_value = "<html><!-- <saml-auth-status>1</saml-auth-status><prelogin-cookie>WRONG</prelogin-cookie> --></html>";
    f.bed.secrets.web_headers = "prelogin-cookie: PLC-77\r\n";
    CHECK(f.connect());
    CHECK(f.server.prelogin_cookie_seen == "PLC-77");
    f.finish();
    Fixture g;
    g.server.is_portal = false;
    g.server.saml = true;
    g.bed.secrets.web_result = WebSignInResult::Done;
    g.bed.secrets.web_value = "<html></html>";
    g.bed.secrets.web_headers = "saml-auth-status: -1\r\nsaml-message: Account disabled\r\n";
    CHECK(!g.connect());
    CHECK(g.client->error() == TunnelError::Authentication && str(g.client->error_text()).find("Account disabled") != std::string::npos);
  }
  {  // the final page says the sign-in failed; the browser is closed
    Fixture f;
    f.server.is_portal = false;
    f.server.saml = true;
    f.bed.secrets.web_result = WebSignInResult::Done;
    f.bed.secrets.web_value = "<html><!-- <saml-auth-status>-1</saml-auth-status><saml-message>User not assigned</saml-message> --></html>";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication && str(f.client->error_text()).find("User not assigned") != std::string::npos);
    Fixture g;
    g.server.is_portal = false;
    g.server.saml = true;
    g.bed.secrets.web_result = WebSignInResult::Cancelled;
    CHECK(!g.connect());
    CHECK(g.client->error() == TunnelError::Cancelled);
  }
  {  // nothing usable pasted
    Fixture f;
    f.server.is_portal = false;
    f.server.saml = true;
    f.bed.secrets.answers["Single sign-on"] = "no cookie here=";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication);
  }
  {  // a client certificate, the user name from it, no password
    const std::string cert = read_file("tests/data/openvpn/client-ec.pem");
    CHECK(!cert.empty());
    Fixture f;
    f.server.is_portal = false;
    f.server.cert_sign_in = true;
    f.server.tls_request_cert = true;
    (void)f.profile.settings.set(keys::kUser, "");
    (void)f.profile.settings.set(keys::kClientCertificate, StringView(cert.c_str()));
    f.bed.secrets.secrets.erase("password");
    f.bed.secrets.secrets["private_key"] = read_file("tests/data/openvpn/client-ec.key");
    CHECK(f.connect());
    CHECK(!f.server.client_cert_seen.empty() && f.server.gateway_user_seen == "alice");
    CHECK(f.bed.echo(5000));
    f.finish();
  }
}

// ---------------------------------------------------------------- an expired password changed in place

static void test_password_change() {
  {  // the gateway shows its change-password form: the new password twice, sent with the old one; the vault's copy replaced
    Fixture f;
    f.server.is_portal = false;
    f.server.gateway_challenge = false;
    f.server.gateway_expired = true;
    f.bed.secrets.answers["New VPN password"] = "n3w-Secret!";
    f.bed.secrets.answers["Confirm the new VPN password"] = "n3w-Secret!";
    CHECK(f.connect());
    CHECK(f.server.change_forms == 1 && f.server.password_changes == 1 && f.server.password == "n3w-Secret!");
    CHECK(f.server.gateway_passwd_seen == "secret");   // (the old one in passwd, the new one in new-passwd and confirm-new-passwd)
    CHECK(f.bed.secrets.secrets["password"] == "n3w-Secret!");
    CHECK(std::find(f.bed.secrets.updated.begin(), f.bed.secrets.updated.end(), "password") != f.bed.secrets.updated.end());
    bool reason = false;
    for (auto& q : f.bed.secrets.asked) reason |= q.find("Password expired") != std::string::npos;
    CHECK(reason);
    CHECK(has_log(f.bed.logs, "the password was changed"));
    CHECK(f.bed.echo(5000));
    f.finish();
  }
  {  // at the portal, whose first new password is refused (the form again, with why): asked again; the gateway then gets the new one
    Fixture f;
    f.server.portal_expired = true;
    f.server.refuse_first_new = true;
    f.server.gateway_challenge = false;
    f.bed.secrets.answers["New VPN password"] = "An0ther-one";
    f.bed.secrets.answers["Confirm the new VPN password"] = "An0ther-one";
    CHECK(f.connect());
    CHECK(f.server.change_forms == 2 && f.server.password_changes == 1 && f.server.password == "An0ther-one");
    CHECK(f.server.gateway_passwd_seen == "An0ther-one");
    bool why = false;
    for (auto& q : f.bed.secrets.asked) why |= q.find("complexity requirements") != std::string::npos;
    CHECK(why);
    f.finish();
  }
  {  // the two typed passwords differ every time: given up after three tries
    Fixture f;
    f.server.is_portal = false;
    f.server.gateway_expired = true;
    f.bed.secrets.answers["New VPN password"] = "one";
    f.bed.secrets.answers["Confirm the new VPN password"] = "two";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Cancelled && f.server.password_changes == 0);
    int asked = 0;
    for (auto& q : f.bed.secrets.asked) asked += q.find("New password for alice") != std::string::npos;
    CHECK(asked == 3);
  }
  {  // no new password given: cancelled, nothing saved
    Fixture f;
    f.server.is_portal = false;
    f.server.gateway_expired = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Cancelled && f.bed.secrets.updated.empty() && f.server.password == "secret");
  }
}

// ---------------------------------------------------------------- internal host detection and internal gateways

static void test_internal_gateways() {
  const IpAddress dc = IpAddress(Ipv4Address::make(10, 0, 0, 53));
  auto reversed_dc = [&](const Fixture& f) { return std::find(f.locator.reversed.begin(), f.locator.reversed.end(), dc) != f.locator.reversed.end(); };
  for (const char* name : {"dc1.corp.example", "dc1.corp.example."}) {  // the PTR record of the address names the host: inside, internal=yes
    Fixture f;
    f.server.internal_policy = true;
    f.locator.ptr.push_back({dc, name});
    f.locator.names["dc1.corp.example"] = IpAddress(Ipv4Address::make(198, 51, 100, 7));   // (a forward lookup would say otherwise: not asked)
    CHECK(f.connect());
    CHECK(f.server.count("POST /ssl-vpn/login.esp gwi.example.test") >= 1 && f.server.count("gw2.example.test") == 0);
    CHECK(f.server.login_internal_seen == "yes" && f.server.getconfig_internal_seen == "yes");
    CHECK(f.server.login_client_ip_seen == "10.0.0.1");   // (an internal gateway is told the physical address)
    CHECK(reversed_dc(f));
    CHECK(std::find(f.locator.resolved.begin(), f.locator.resolved.end(), "dc1.corp.example") == f.locator.resolved.end());
    CHECK(has_log(f.bed.logs, "inside the company network") && has_log(f.bed.logs, "internal gateway gwi.example.test"));
    CHECK(f.bed.echo(5000));
    f.finish();
  }
  for (int variant = 0; variant < 4; ++variant) {  // another name, the case differs, no name, detection off: outside, the external gateways
    Fixture f;
    f.server.internal_policy = true;
    if (variant == 0) f.locator.ptr.push_back({dc, "dc2.corp.example"});
    if (variant == 1) f.locator.ptr.push_back({dc, "DC1.Corp.Example"});
    if (variant == 3) {
      f.locator.ptr.push_back({dc, "dc1.corp.example"});
      (void)f.profile.settings.set(globalprotect_keys::kInternalHostDetection, "0");
    }
    CHECK(f.connect());
    CHECK(f.server.count("POST /ssl-vpn/login.esp gw2.example.test") >= 1 && f.server.count("gwi.example.test") == 0);
    CHECK(f.server.login_internal_seen == "no" && f.server.getconfig_internal_seen == "no" && f.server.login_client_ip_seen.empty());
    CHECK(reversed_dc(f) == (variant != 3));
    if (variant == 0) CHECK(has_log(f.bed.logs, "names dc2.corp.example, not dc1.corp.example"));
    if (variant == 1) CHECK(has_log(f.bed.logs, "the case differs"));
    if (variant == 2) CHECK(has_log(f.bed.logs, "found no name"));
    f.finish();
  }
  {  // inside, and the internal gateway gives no tunnel: signed in for user identification and HIP, no getconfig, the physical address
    Fixture f;
    f.server.internal_policy = true;
    f.server.internal_type = "notunnel";
    f.server.hip_interval = "120";            // (the next check a minute before: after 60 s)
    f.server.hip_client_ip = "10.0.0.1";
    f.locator.ptr.push_back({dc, "dc1.corp.example"});
    CHECK(f.connect_inside());
    CHECK(f.client->state() == TunnelState::Inside && f.client->error() == TunnelError::None);
    CHECK(f.server.count("POST /ssl-vpn/login.esp gwi.example.test") >= 1 && f.server.login_internal_seen == "yes" &&
          f.server.login_client_ip_seen == "10.0.0.1");
    CHECK(f.server.getconfigs == 0 && f.server.tunnels == 0 && f.server.probes == 0);
    CHECK(f.server.hip_checks == 1 && f.server.hip_reports == 1 && f.server.hip_client_ip_seen == "10.0.0.1");
    CHECK(f.server.last_report.find("10.0.0.1") != std::string::npos && f.server.last_report.find("10.99.0.2") == std::string::npos);
    CHECK(f.client->addresses().ipv4.is_unspecified() && f.client->addresses().route_count == 0);
    CHECK(str(f.client->description()).find("inside the corporate network") != std::string::npos &&
          str(f.client->description()).find("gwi.example.test") != std::string::npos);
    uint8_t packet[40] = {0x45};
    CHECK(!f.client->send_packet(ConstByteView(packet, sizeof packet)));   // (nothing to carry)
    // the HIP check again after the interval (less a minute); the report is not wanted twice
    f.bed.run_until([&] { return f.server.hip_checks >= 2; }, 70000);
    CHECK(f.server.hip_checks == 2 && f.server.hip_reports == 1 && f.client->state() == TunnelState::Inside);
    // stop: logout.esp ends the session
    f.finish();
    CHECK(f.client->state() == TunnelState::Closed && f.server.logouts == 1);
  }
  {  // the same, and the gateway forgets the session: the next HIP check ends it (the manager signs in again)
    Fixture f;
    f.server.internal_policy = true;
    f.server.internal_type = "notunnel";
    f.server.hip_interval = "120";
    f.server.hip_client_ip = "10.0.0.1";
    f.locator.ptr.push_back({dc, "dc1.corp.example"});
    CHECK(f.connect_inside());
    f.server.expire_session = true;
    f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 70000);
    CHECK(f.client->state() == TunnelState::Failed && f.client->error() == TunnelError::Timeout &&
          str(f.client->error_text()).find("no longer knows the session") != std::string::npos);
  }
  {  // inside, and the portal lists no internal gateways: inside, signed in nowhere, nothing to log out of
    Fixture f;
    f.server.internal_policy = true;
    f.server.internal_list = false;
    f.locator.ptr.push_back({dc, "dc1.corp.example"});
    CHECK(f.connect_inside());
    CHECK(f.server.gateway_logins == 0 && f.server.count("/ssl-vpn/") == 0 && f.server.portal_logins == 1);
    CHECK(str(f.client->description()).find("no internal gateway") != std::string::npos);
    f.bed.run_until([] { return false; }, 2000);
    CHECK(f.client->state() == TunnelState::Inside && f.server.hip_checks == 0);
    f.finish();
    CHECK(f.client->state() == TunnelState::Closed && f.server.logouts == 0);
  }
}

// ---------------------------------------------------------------- ESP over IPv6, probed with ICMPv6

static void test_esp_ipv6() {
  Fixture f;
  f.bed.lan.a.set_manual_ipv6(true);
  f.bed.lan.b.set_manual_ipv6(true);
  Ipv6Address a6, b6;
  parse_ipv6("2001:db8::1", &a6);
  parse_ipv6("2001:db8::2", &b6);
  f.bed.lan.a.configure6(a6, 64, kIpv6Any, kIpv6Any);
  f.bed.lan.b.configure6(b6, 64, kIpv6Any, kIpv6Any);
  f.server_address = IpAddress(b6);
  f.locator.names["gw1.example.test"] = IpAddress(b6);
  f.locator.names["gw2.example.test"] = IpAddress(b6);
  f.server.v6_esp = true;
  CHECK(f.connect());
  CHECK(f.on("ESP"));
  CHECK(f.server.tunnels == 0 && f.server.probes6 >= 1);
  CHECK(f.server.esp_learned && f.server.client_udp.v6 && f.server.client_udp.ipv6 == a6);
  CHECK(has_log(f.bed.logs, "probing 2001:db8::2"));
  CHECK(f.bed.echo(20000) && f.bed.echo(10000, true));
  CHECK(f.bed.udp_round_trip(1300));
  CHECK(f.server.esp_in > 10);
  // keepalive probes go on over IPv6 while up
  const int probes = f.server.probes6;
  f.bed.run_until([] { return false; }, 25000);
  CHECK(f.server.probes6 > probes && f.client->state() == TunnelState::Up && str(f.client->description()).find("ESP") != std::string::npos);
  f.finish();
  CHECK(f.server.logouts == 1);
}

// ---------------------------------------------------------------- the parsers, alone and under fuzz

static uint32_t g_seed = 12345;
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
  TestAllocator a;
  VpnBed bed;
  GpServer server(bed);

  // form encoding
  {
    String s(a);
    CHECK(gp::append_form(&s, "user", "a b&c=d/é~") && gp::append_form(&s, "x", ""));
    CHECK(str(s.view()) == "user=a+b%26c%3Dd%2F%C3%A9~&x=");
    String d(a);
    CHECK(gp::append_decoded_form(&d, "a+b%26c%3d") && str(d.view()) == "a b&c=");
    String e(a);
    CHECK(!gp::append_decoded_form(&e, "bad%2") && !gp::append_decoded_form(&e, "bad%zz"));
    gp::Options o(a);
    CHECK(o.set("authcookie", "c1") && o.set("portal", "P") && o.set("user", "u") && o.set("portal", "Q") && o.count() == 3);
    String out(a);
    CHECK(o.append_to(&out) && str(out.view()) == "authcookie=c1&portal=Q&user=u");
    String only(a);
    CHECK(o.append_to(&only, "user,authcookie") && str(only.view()) == "authcookie=c1&user=u");
    CHECK(o.set("portal", "") && o.count() == 2 && !o.has("portal"));
  }
  // hip_token: MD5 of the session without authcookie and the preferred addresses
  {
    gp::Options o(a);
    CHECK(o.set("authcookie", "secret") && o.set("portal", "GW") && o.set("user", "alice") && o.set("domain", "corp") &&
          o.set("preferred-ip", "10.0.0.9") && o.set("computer", "tcos"));
    char token[33];
    CHECK(gp::hip_token(o, token));
    const std::string expected_input = "portal=GW&user=alice&domain=corp&computer=tcos";
    uint8_t md5[16];
    crypto::hash(crypto::HashKind::Md5, ConstByteView(reinterpret_cast<const uint8_t*>(expected_input.data()), expected_input.size()), md5);
    CHECK(std::string(token, 32) == hex_of(md5, 16));
  }

  // prelogin
  const std::string pre = server.prelogin(false);
  {
    gp::Prelogin p(a);
    CHECK(gp::parse_prelogin(sv(pre), &p) && p.success() && str(p.region.view()) == "US" && str(p.username_label.view()) == "Username");
    server.saml = true;
    const std::string saml = server.prelogin(false);
    server.saml = false;
    gp::Prelogin q(a);
    CHECK(gp::parse_prelogin(sv(saml), &q) && str(q.saml_method.view()) == "REDIRECT");
    String url(a);
    CHECK(gp::saml_url(q.saml_method.view(), q.saml_request.view(), &url) && str(url.view()) == "https://idp.example.test/sso?SAMLRequest=abc");
    String post(a);
    CHECK(gp::saml_url("POST", "PGZvcm0+", &post) && str(post.view()) == "data:text/html;base64,PGZvcm0+");
    String bad(a);
    CHECK(!gp::saml_url("REDIRECT", sv(base64("javascript:alert(1)")), &bad));
    fuzz(saml, 3000, [&](const std::string& s) {
      gp::Prelogin r(a);
      if (gp::parse_prelogin(sv(s), &r)) {
        String u(a);
        (void)gp::saml_url(r.saml_method.view(), r.saml_request.view(), &u);
      }
      gp::Answer ans(a);
      CHECK(gp::classify_answer(sv(s), &ans));
    });
  }
  // answers: XML errors, challenges, JavaScript
  {
    const std::string js = "<html><script>var respStatus = \"Challenge\";\nvar respMsg = \"Enter \\\"the\\\" code\";\nthisForm.inputStr.value = \"x9\";\n</script></html>";
    gp::Answer ans(a);
    CHECK(gp::classify_answer(sv(js), &ans) && ans.kind == gp::AnswerKind::Challenge && str(ans.message.view()) == "Enter \"the\" code" &&
          str(ans.input.view()) == "x9");
    const std::string xml = "<challenge><user>u</user><inputstr>i1</inputstr><respmsg>Code &amp; PIN</respmsg></challenge>";
    CHECK(gp::classify_answer(sv(xml), &ans) && ans.kind == gp::AnswerKind::Challenge && str(ans.input.view()) == "i1" &&
          str(ans.message.view()) == "Code & PIN");
    const std::string err = "<response status=\"error\"><error>GlobalProtect gateway does not exist</error></response>";
    CHECK(gp::classify_answer(sv(err), &ans) && ans.kind == gp::AnswerKind::Error && gp::error_means_no_such_server(ans.message.view()));
    CHECK(gp::error_means_refused("Invalid authentication cookie") && !gp::error_means_refused("hello"));
    CHECK(gp::classify_answer(sv(server.policy()), &ans) && ans.kind == gp::AnswerKind::Document);
    for (const std::string& good : {js, xml, err})
      fuzz(good, 2000, [&](const std::string& s) {
        gp::Answer r(a);
        CHECK(gp::classify_answer(sv(s), &r));
      });
  }
  // the JNLP
  {
    const std::string j = server.jnlp();
    gp::Options session(a), info(a);
    const char* why = nullptr;
    CHECK(gp::parse_login(sv(j), &session, &info, &why));
    CHECK(str(session.get("authcookie")) == server.cookie && str(session.get("portal")) == "GW-West" && str(session.get("user")) == "alice" &&
          str(session.get("domain")) == "corp.example" && str(session.get("preferred-ip")) == "10.99.0.2" &&
          str(session.get("preferred-ipv6")) == "fd99::2");
    CHECK(str(info.get("connection-type")) == "tunnel" && str(info.get("clientVer")) == "4100" && !info.has("password-expiration-days"));
    CHECK(!session.has("persistent-cookie") && str(info.get("persistent-cookie")) == "persist-xyz");
    gp::Options s2(a), i2(a);
    CHECK(!gp::parse_login("<html/>", &s2, &i2, &why) && why);
    fuzz(j, 3000, [&](const std::string& s) {
      gp::Options x(a), y(a);
      const char* w = nullptr;
      if (gp::parse_login(sv(s), &x, &y, &w)) CHECK(x.has("authcookie") && x.has("user"));
      else CHECK(w != nullptr);
    });
  }
  // the portal's policy
  {
    const std::string p = server.policy();
    gp::PortalConfig c(a);
    CHECK(gp::parse_portal_config(sv(p), "US", &c));
    CHECK(c.gateways.count() == 2 && str(c.gateways[0]->name.view()) == "gw1.example.test" && str(c.gateways[0]->description.view()) == "East & North");
    CHECK(c.gateways[0]->has_priority && c.gateways[0]->priority == 2 && c.gateways[1]->priority == 1);
    CHECK(str(c.userauthcookie.view()) == "PUAC-1" && c.prelogon_cookie.empty() && c.hip_interval == 600 && str(c.portal_name.view()) == "corp-portal");
    gp::PortalConfig d(a);
    CHECK(gp::parse_portal_config(sv(p), "EU", &d) && d.gateways[1]->priority == 3);
    gp::PortalConfig e(a);
    CHECK(!gp::parse_portal_config("<response/>", "", &e));
    fuzz(p, 3000, [&](const std::string& s) {
      gp::PortalConfig r(a);
      if (gp::parse_portal_config(sv(s), "US", &r))
        for (auto& g : r.gateways) CHECK(g->name.size() < s.size());
    });
    CHECK(c.internal_gateways.count() == 0 && c.internal_checks.count() == 0);
  }
  // internal host detection and the internal gateways
  {
    server.internal_policy = true;
    const std::string p = server.policy();
    server.internal_policy = false;
    gp::PortalConfig c(a);
    CHECK(gp::parse_portal_config(sv(p), "US", &c));
    CHECK(c.gateways.count() == 2 && c.internal_gateways.count() == 1 && str(c.internal_gateways[0]->name.view()) == "gwi.example.test" &&
          str(c.internal_gateways[0]->description.view()) == "Inside" && c.internal_gateways[0]->priority == 1);
    CHECK(c.internal_checks.count() == 1 && str(c.internal_checks[0]->host.view()) == "dc1.corp.example" &&
          c.internal_checks[0]->address == IpAddress(Ipv4Address::make(10, 0, 0, 53)));
    // IPv6 targets (in the same block, or in a -v6 block); incomplete, loopback, multicast or badly named ones left out
    const std::string v6 =
        "<policy><internal-host-detection><ip-address>127.0.0.1</ip-address><host>x.example</host><ipv6-address>2001:db8::35</ipv6-address>"
        "<ipv6-host>dc6.corp.example</ipv6-host></internal-host-detection></policy>";
    gp::PortalConfig d(a);
    CHECK(gp::parse_portal_config(sv(v6), "", &d) && d.internal_checks.count() == 1 && d.internal_checks[0]->address.v6 &&
          str(d.internal_checks[0]->host.view()) == "dc6.corp.example");
    const std::string other =
        "<policy><internal-host-detection><ip-address>10.1.2.3</ip-address><host></host></internal-host-detection>"
        "<internal-host-detection-v6><ip-address>ff02::1</ip-address><host>m.example</host></internal-host-detection-v6>"
        "<internal-host-detection-v6><ip-address>fd00::9</ip-address><host>bad name</host></internal-host-detection-v6>"
        "<internal-host-detection-v6><ip-address>fd00::9</ip-address><host>ok-host.example</host></internal-host-detection-v6></policy>";
    gp::PortalConfig e(a);
    CHECK(gp::parse_portal_config(sv(other), "", &e) && e.internal_checks.count() == 1 && str(e.internal_checks[0]->host.view()) == "ok-host.example");
    fuzz(p, 3000, [&](const std::string& s) {
      gp::PortalConfig r(a);
      if (!gp::parse_portal_config(sv(s), "US", &r)) return;
      CHECK(r.internal_checks.count() <= 2 && r.internal_gateways.count() <= 64);
      for (auto& k : r.internal_checks) CHECK(!k->host.empty() && k->host.size() <= 253);
      for (auto& g : r.internal_gateways) CHECK(!g->name.empty() && g->name.size() < s.size());
    });
  }
  // the gateway's configuration, every cipher
  for (EspCipher cipher : {EspCipher::Cbc128Sha1, EspCipher::Cbc256Sha256, EspCipher::Gcm256, EspCipher::GcmNoSalt, EspCipher::Md5}) {
    server.cipher = cipher;
    const std::string good = server.gateway_config();
    gp::GatewayConfig c;
    CHECK(gp::parse_gateway_config(sv(good), a, &c));
    CHECK(c.has_ipv4 && c.has_ipv6 && c.addresses.ipv4_prefix == 24 && c.addresses.ipv6_prefix == 64 && c.mtu == 1400 && c.timeout == 3600);
    CHECK(c.has_gw_v4 && c.gw_v4 == Ipv4Address::make(10, 0, 0, 2) && c.tunnel_path_ok && !c.bad_value);
    CHECK(c.addresses.dns_count == 2 && c.addresses.route_count == 3 && c.addresses.excluded_count == 1 && c.suffix_count == 2 && c.wins_count == 1);
    CHECK(c.esp.present && c.esp.port == 4501);
    CHECK(c.esp.usable == (cipher != EspCipher::GcmNoSalt));
    if (cipher == EspCipher::Md5) CHECK(c.esp.integrity == ipsec::Integrity::HmacMd5_96 && c.esp.c2s_integrity_bytes == 16);
    if (cipher == EspCipher::Gcm256) CHECK(c.esp.encryption == ipsec::Encryption::AesGcm16 && c.esp.c2s_encryption_bytes == 36);
    if (cipher == EspCipher::Cbc256Sha256) CHECK(c.esp.integrity == ipsec::Integrity::HmacSha256_128 && c.esp.c2s_integrity_bytes == 32);
    fuzz(good, cipher == EspCipher::Cbc128Sha1 ? 4000 : 500, [&](const std::string& s) {
      gp::GatewayConfig r;
      if (gp::parse_gateway_config(sv(s), a, &r) && r.esp.usable) {
        CHECK(r.esp.c2s_encryption_bytes == ipsec::encryption_key_bytes(r.esp.encryption, r.esp.key_bits));
        CHECK(r.esp.c2s_spi >= 256 && r.esp.s2c_spi >= 256);
        ipsec::Suite suite;
        suite.encryption = r.esp.encryption;
        suite.key_bits = r.esp.key_bits;
        suite.integrity = r.esp.integrity;
        ipsec::EspSa sa;
        CHECK(sa.init(suite, r.esp.c2s_spi, ConstByteView(r.esp.c2s_encryption, r.esp.c2s_encryption_bytes),
                      ConstByteView(r.esp.c2s_integrity, r.esp.c2s_integrity_bytes), 0));
      }
      r.esp.wipe();
    });
  }
  server.cipher = EspCipher::Cbc128Sha1;
  {  // several addresses: the first of each version is the primary one, the others go beside it with the same netmask
    const std::string several =
        "<response status=\"success\"><ip-address>10.80.0.5</ip-address><ip-address>10.80.0.6</ip-address>"
        "<ip-address-v6>fd80::5/64</ip-address-v6><ip-address-v6>fd80::6/64</ip-address-v6><netmask>255.255.0.0</netmask></response>";
    gp::GatewayConfig c;
    CHECK(gp::parse_gateway_config(sv(several), a, &c));
    CHECK(c.has_ipv4 && c.has_ipv6 && !c.bad_value && c.addresses.ipv4 == Ipv4Address::make(10, 80, 0, 5) && c.addresses.ipv4_prefix == 16);
    CHECK(c.addresses.address_count() == 4 && c.addresses.extra_address_count == 2);
    CHECK(c.addresses.address_at(1) == (InterfaceAddress{IpAddress(Ipv4Address::make(10, 80, 0, 6)), 16}));
    CHECK(c.addresses.address_at(3).address.v6 && c.addresses.address_at(3).prefix_length == 64);
  }
  {
    gp::GatewayConfig c;
    CHECK(!gp::parse_gateway_config("<response status=\"error\"><error>x</error></response>", a, &c));
    CHECK(!gp::parse_gateway_config("<policy/>", a, &c));
    server.malformed_config = true;
    gp::GatewayConfig m;
    const bool parsed = gp::parse_gateway_config(sv(server.gateway_config()), a, &m);
    CHECK(!parsed);
    server.malformed_config = false;
  }
  // the HIP check
  {
    const std::string yes = "<response status=\"success\"><hip-report-needed>yes</hip-report-needed></response>";
    CHECK(gp::parse_hip_check(sv(yes), a) == 1);
    CHECK(gp::parse_hip_check("<response status=\"success\"><hip-report-needed>no</hip-report-needed></response>", a) == 0);
    CHECK(gp::parse_hip_check("<response status=\"error\"/>", a) == -1);
    fuzz(yes, 2000, [&](const std::string& s) { const int r = gp::parse_hip_check(sv(s), a); CHECK(r >= -1 && r <= 1); });
    gp::HipHost host;
    host.md5 = "0123456789abcdef0123456789abcdef";
    host.user = "a<b";
    host.domain = "corp";
    host.host_name = "tcos";
    host.host_id = "id";
    host.os = "TheoryCraftOS x86_64";
    host.os_vendor = "TheoryCraftOS";
    host.client_version = "6.3.0-33";
    host.ipv4 = IpAddress(Ipv4Address::make(10, 99, 0, 2));
    host.unix_time = 86400 * 365;
    String report(a);
    CHECK(gp::build_hip_report(host, &report));
    const std::string r = str(report.view());
    CHECK(r.find("<user-name>a&lt;b</user-name>") != std::string::npos && r.find("<generate-time>01/01/1971 00:00:00</generate-time>") != std::string::npos);
    CHECK(r.find("<entry name=\"anti-malware\">") != std::string::npos && r.find("<entry name=\"disk-encryption\">") != std::string::npos);
    // the report is well-formed XML (it parses as one)
    gp::Answer ans(a);
    CHECK(gp::classify_answer(report.view(), &ans) && ans.kind == gp::AnswerKind::Document);
  }
  // the SAML paste
  {
    String name(a), cookie(a), user(a);
    CHECK(gp::parse_saml_paste("abc123", "prelogin-cookie", &name, &cookie, &user) && str(name.view()) == "prelogin-cookie" &&
          str(cookie.view()) == "abc123" && user.empty());
    CHECK(gp::parse_saml_paste("saml-username=bob; portal-userauthcookie=P1", "prelogin-cookie", &name, &cookie, &user) &&
          str(name.view()) == "portal-userauthcookie" && str(cookie.view()) == "P1" && str(user.view()) == "bob");
    CHECK(gp::parse_saml_paste("<saml-username>eve</saml-username><prelogin-cookie>C2</prelogin-cookie>", "x", &name, &cookie, &user) &&
          str(cookie.view()) == "C2" && str(user.view()) == "eve");
    CHECK(!gp::parse_saml_paste("", "prelogin-cookie", &name, &cookie, &user));
    fuzz("<saml-username>eve</saml-username><prelogin-cookie>C2</prelogin-cookie>", 2000, [&](const std::string& s) {
      String n(a), c(a), u(a);
      if (gp::parse_saml_paste(sv(s), "prelogin-cookie", &n, &c, &u)) CHECK(!c.empty() && c.size() <= s.size());
    });
  }
  // the SAML result: from the headers, the page, or both (the header first); the cookie asked for first
  {
    gp::SamlResult r(a);
    CHECK(gp::read_saml_result("<html>ok</html>", "Content-Type: text/html\r\nSAML-AUTH-STATUS: 1\r\nsaml-username:  bob \r\nportal-userauthcookie: PC9\r\n",
                               "portal-userauthcookie", &r));
    CHECK(r.succeeded() && str(r.user.view()) == "bob" && str(r.cookie_name.view()) == "portal-userauthcookie" && str(r.cookie.view()) == "PC9");
    CHECK(gp::read_saml_result("<!-- <saml-auth-status>1</saml-auth-status><prelogin-cookie>PL</prelogin-cookie><portal-userauthcookie>PU"
                               "</portal-userauthcookie> -->",
                               "saml-username: carol\r\n", "portal-userauthcookie", &r));
    CHECK(r.succeeded() && str(r.user.view()) == "carol" && str(r.cookie_name.view()) == "portal-userauthcookie" && str(r.cookie.view()) == "PU");
    CHECK(gp::read_saml_result("", "saml-auth-status: 1\r\nportal-userauthcookie: empty\r\nprelogin-cookie: PL2\r\n", "portal-userauthcookie", &r));
    CHECK(str(r.cookie_name.view()) == "prelogin-cookie" && str(r.cookie.view()) == "PL2");
    CHECK(gp::read_saml_result("<saml-auth-status>-1</saml-auth-status><saml-message>No access</saml-message>", "", "prelogin-cookie", &r));
    CHECK(!r.succeeded() && str(r.message.view()) == "No access" && r.cookie.empty());
    CHECK(gp::read_saml_result("", "", "prelogin-cookie", &r) && !r.succeeded() && r.status.empty());
    // (a value with a control character is no value)
    CHECK(gp::read_saml_result("", "saml-auth-status: 1\r\nprelogin-cookie: a\x01b\r\n", "prelogin-cookie", &r) && r.cookie.empty());
    const std::string page = "<html><!-- <saml-auth-status>1</saml-auth-status><saml-username>eve</saml-username><prelogin-cookie>C2</prelogin-cookie> --></html>";
    const std::string headers = "Server: x\r\nsaml-auth-status: 1\r\nsaml-username: eve\r\nprelogin-cookie: C3\r\n";
    fuzz(page, 2000, [&](const std::string& s) {
      gp::SamlResult q(a);
      CHECK(gp::read_saml_result(sv(s), "", "prelogin-cookie", &q));
      CHECK(q.cookie.size() <= s.size() && q.user.size() <= s.size());
    });
    fuzz(headers, 2000, [&](const std::string& s) {
      gp::SamlResult q(a);
      CHECK(gp::read_saml_result(sv(page), sv(s), "prelogin-cookie", &q));
      CHECK(!q.cookie.empty());   // (the page still has one)
    });
  }
  // the change-password form
  {
    gp::Answer ans(a);
    const std::string form = server.change_password_page("Your password has expired.");
    CHECK(gp::classify_answer(sv(form), &ans) && ans.kind == gp::AnswerKind::PasswordChange && str(ans.message.view()) == "Your password has expired.");
    // the plain login page (the form hidden) is not one; a respMsg stands in for an empty changePasswordMsg
    CHECK(gp::classify_answer("<html><script>var respStatus = \"Error\";\nvar respMsg = \"Bad\";\nvar isChangePasswdForm = 0;\n"
                              "if (isChangePasswdForm == 1) {}</script></html>", &ans) && ans.kind == gp::AnswerKind::Error);
    CHECK(gp::classify_answer("<html><script>if (isChangePasswdForm == 1) {}\nvar isChangePasswdForm = \"1\";\nvar respMsg = \"Password expired\";\n"
                              "var changePasswordMsg = \"\";\nthisForm.inputStr.value = \"ab12\";</script></html>", &ans) &&
          ans.kind == gp::AnswerKind::PasswordChange && str(ans.message.view()) == "Password expired" && str(ans.input.view()) == "ab12");
    CHECK(gp::classify_answer("var xisChangePasswdForm = 1;", &ans) && ans.kind == gp::AnswerKind::Document);
    fuzz(form, 3000, [&](const std::string& s) {
      gp::Answer r(a);
      CHECK(gp::classify_answer(sv(s), &r));
      CHECK(r.message.size() <= s.size() && r.input.size() <= s.size());
    });
  }
  // GPST framing
  {
    const Bytes payload = {0x45, 0, 0, 20, 1, 2, 3, 4, 64, 17, 0, 0, 10, 0, 0, 1, 10, 0, 0, 2};
    Bytes stream = gpst_frame(0x0800, payload);
    const Bytes ka = gpst_frame(0, Bytes());
    stream.insert(stream.end(), ka.begin(), ka.end());
    uint8_t mine[16];
    gp::write_gpst_header(0x0800, 20, mine);
    CHECK(Bytes(mine, mine + 16) == Bytes(stream.begin(), stream.begin() + 16));
    gp::write_gpst_keepalive(mine);
    CHECK(Bytes(mine, mine + 16) == ka);
    uint16_t type = 1;
    ConstByteView got;
    uint64_t total = 0;
    CHECK(gp::read_gpst_packet(octest::cv(stream), &type, &got, &total) == 1 && type == 0x0800 && total == 36 && got.size() == 20);
    CHECK(gp::read_gpst_packet(octest::cv(stream).subview(36), &type, &got, &total) == 1 && type == 0 && got.empty() && total == 16);
    for (size_t cut = 0; cut < 36; ++cut) CHECK(gp::read_gpst_packet(octest::cv(stream).first(cut), &type, &got, &total) == 0);
    fuzz(std::string(stream.begin(), stream.end()), 3000, [&](const std::string& s) {
      const ConstByteView v(reinterpret_cast<const uint8_t*>(s.data()), s.size());
      uint16_t t = 0;
      ConstByteView p;
      uint64_t n = 0;
      if (gp::read_gpst_packet(v, &t, &p, &n) == 1) CHECK(n <= s.size() && p.size() + 16 == n);
    });
  }
  // the probe: what is built is what the gateway answers (IPv4 and IPv6); damaged replies are not taken
  for (bool v6 : {false, true}) {
    const IpAddress src = v6 ? IpAddress(Ipv6Address::make(0xFD99, 0, 0, 0, 0, 0, 0, 2)) : IpAddress(Ipv4Address::make(10, 99, 0, 2));
    const IpAddress gw = v6 ? IpAddress(Ipv6Address::make(0x2001, 0xDB8, 0, 0, 0, 0, 0, 2)) : IpAddress(Ipv4Address::make(10, 0, 0, 2));
    uint8_t probe[96];
    uint32_t n = 0;
    CHECK(gp::build_esp_probe(src, gw, 7, ByteView(probe), &n) && n == (v6 ? 64u : 44u));
    CHECK(!gp::build_esp_probe(src, gw, 7, ByteView(probe).first(n - 1), &n));
    CHECK(!gp::is_probe_reply(ConstByteView(probe, n), gw));   // (a request is no reply)
    Bytes reply(probe, probe + n);
    const size_t h = v6 ? 40 : 20, alen = v6 ? 16 : 4, at = v6 ? 8 : 12;
    for (size_t i = 0; i < alen; ++i) std::swap(reply[at + i], reply[at + alen + i]);
    reply[h] = v6 ? 129 : 0;
    CHECK(gp::is_probe_reply(octest::cv(reply), gw));
    CHECK(!gp::is_probe_reply(octest::cv(reply), src));
    if (!v6) CHECK(ones_sum(probe, 20) == 0 && ones_sum(probe + 20, n - 20) == 0);
    fuzz(std::string(reply.begin(), reply.end()), 1000, [&](const std::string& s) {
      (void)gp::is_probe_reply(ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()), gw);
    });
  }
}

int main(int argc, char** argv) {
  // (a test name as the argument runs that one alone)
  const struct {
    const char* name;
    void (*run)();
  } tests[] = {{"parsers", test_parsers},   {"esp", test_full_esp},        {"https", test_https_tunnel}, {"reconnect", test_reconnect},
               {"choices", test_choices},   {"identity", test_identity},   {"failures", test_failures},  {"saml", test_saml_and_certificate},
               {"password", test_password_change}, {"internal", test_internal_gateways}, {"esp6", test_esp_ipv6}};
  for (const auto& t : tests)
    if (argc < 2 || strcmp(argv[1], t.name) == 0) t.run();
  if (g_failures) {
    std::fprintf(stderr, "VpnGlobalProtectTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnGlobalProtectTest: all passed\n");
  return 0;
}
