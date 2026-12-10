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

// The AnyConnect / OpenConnect tunnel against an ocserv-like server written here: HTTPS (the test TLS 1.2 server of OpenConnectTestTls.hpp),
// the XML sign-in with a group list and a one-time code, CONNECT, CSTP with DPD, keepalives and deflate (the server's compressor is a
// separate fixed-Huffman encoder that reaches back into earlier packets), DTLS (legacy 0.9 and 1.2 resumption, PSK-NEGOTIATE), rekeying,
// reconnecting with the cookie, and the clean goodbye. Real TCP and UDP go through the tunnel both ways, IPv4 and IPv6 (VpnBed). Then the
// failures: wrong password, refused certificate, a pin, a cookie the server no longer takes, DTLS that never comes up, a dead server, and
// truncated or bit-flipped input to every parser. The Cisco Secure Desktop host scan: token.xml, data.xml, the report to scan.xml, the wait
// page, the legacy <csd> elements, a refused report and a policy that keeps the computer out, and SystemEndpointInfo over a file system.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <map>
#include <memory>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Media/Lz4.hpp"
#include "Media/Lzs.hpp"
#include "Media/Zlib.hpp"
#include "Network/Vpn/OpenConnect/AnyConnectDtls.hpp"
#include "Network/Vpn/EndpointInfo.hpp"
#include "Network/Vpn/OpenConnect/AnyConnectProtocol.hpp"
#include "Network/Vpn/OpenConnect/HostScan.hpp"
#include "Network/Vpn/OpenConnect/OpenConnect.hpp"
#include "OpenConnectTestTls.hpp"
#include "VpnHarness.hpp"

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
  static const char* d = "0123456789ABCDEF";
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}
static bool unhex(const std::string& h, uint8_t* out, size_t n) {
  if (h.size() != 2 * n) return false;
  for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(std::stoi(h.substr(2 * i, 2), nullptr, 16));
  return true;
}

// ---------------------------------------------------------------- the server's deflate (fixed Huffman, a 4 KiB window across packets)

struct TestDeflater {
  Bytes history;   // the last 4096 bytes sent compressed
  uint32_t adler = 1;
  uint64_t cross_matches = 0;   // matches that reached into an earlier packet
  struct BitOut {
    Bytes out;
    uint32_t acc = 0;
    int n = 0;
    void bits(uint32_t v, int c) {
      acc |= v << n;
      n += c;
      while (n >= 8) {
        out.push_back(static_cast<uint8_t>(acc));
        acc >>= 8;
        n -= 8;
      }
    }
    void huff(uint32_t code, int len) {   // Huffman codes go most significant bit first
      uint32_t r = 0;
      for (int i = 0; i < len; ++i) r |= ((code >> i) & 1) << (len - 1 - i);
      bits(r, len);
    }
    void align() {
      if (n) out.push_back(static_cast<uint8_t>(acc));
      acc = 0;
      n = 0;
    }
  };
  static void literal(BitOut& b, uint32_t c) {
    if (c < 144) b.huff(0x30 + c, 8);
    else b.huff(0x190 + c - 144, 9);
  }
  static void symbol(BitOut& b, uint32_t s) {
    if (s < 280) b.huff(s - 256, 7);
    else b.huff(0xC0 + s - 280, 8);
  }
  static void match(BitOut& b, uint32_t length, uint32_t distance) {
    static const uint32_t lbase[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint32_t lextra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint32_t dbase[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097};
    static const uint32_t dextra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11};
    int li = 28;
    while (lbase[li] > length) --li;
    symbol(b, 257 + li);
    b.bits(length - lbase[li], static_cast<int>(lextra[li]));
    int di = 24;
    while (dbase[di] > distance) --di;
    b.huff(static_cast<uint32_t>(di), 5);
    b.bits(distance - dbase[di], static_cast<int>(dextra[di]));
  }
  Bytes compress(const Bytes& packet) {
    Bytes data = history;
    const size_t start = data.size();
    data.insert(data.end(), packet.begin(), packet.end());
    BitOut b;
    b.bits(0, 1);   // not the last block
    b.bits(1, 2);   // fixed Huffman
    std::map<uint32_t, std::vector<size_t>> chains;
    auto key = [&](size_t i) { return uint32_t(data[i]) << 16 | uint32_t(data[i + 1]) << 8 | data[i + 2]; };
    for (size_t i = 0; i + 2 < start; ++i) chains[key(i)].push_back(i);
    size_t i = start;
    while (i < data.size()) {
      size_t best = 0, best_at = 0;
      if (i + 2 < data.size()) {
        auto it = chains.find(key(i));
        if (it != chains.end()) {
          const auto& v = it->second;
          for (size_t k = v.size(), tried = 0; k-- > 0 && tried < 32; ++tried) {
            const size_t j = v[k];
            if (i - j > 4096) break;
            size_t l = 0;
            while (i + l < data.size() && l < 258 && data[j + l] == data[i + l]) ++l;
            if (l > best) {
              best = l;
              best_at = j;
            }
          }
        }
      }
      if (best >= 3) {
        if (best_at < start) ++cross_matches;
        match(b, static_cast<uint32_t>(best), static_cast<uint32_t>(i - best_at));
        for (size_t k = 0; k < best; ++k)
          if (i + k + 2 < data.size()) chains[key(i + k)].push_back(i + k);
        i += best;
      } else {
        literal(b, data[i]);
        if (i + 2 < data.size()) chains[key(i)].push_back(i);
        ++i;
      }
    }
    symbol(b, 256);
    b.bits(0, 1);   // the sync flush: an empty stored block
    b.bits(0, 2);
    b.align();
    Bytes out = b.out;
    out.insert(out.end(), {0x00, 0x00, 0xFF, 0xFF});
    adler = media::adler32(octest::cv(packet), adler);
    octest::put8(out, adler >> 24);
    octest::put8(out, adler >> 16);
    octest::put8(out, adler >> 8);
    octest::put8(out, adler);
    history.insert(history.end(), packet.begin(), packet.end());
    if (history.size() > 4096) history.erase(history.begin(), history.end() - 4096);
    return out;
  }
};

// ---------------------------------------------------------------- the server

enum class DtlsMode { None, Legacy09, Legacy12, Psk };

struct OcServer {
  VpnBed& bed;
  TestAllocator alloc;
  TestRandom random{77};
  Bytes cert;
  uint8_t key[32];
  std::string name = "vpn.example.test";
  SharedPointer<ITcpSocket> listener;
  SharedPointer<IUdpSocket> udp;
  // behaviour
  std::string user = "alice", password = "secret", otp = "123456";
  bool otp_for_sales = true;
  bool fail_with_401 = false;
  bool sso = false;
  bool ask_cert = false;          // the sign-in form asks for a certificate (<client-cert-request/>) until one was shown at the TLS layer
  bool tls_request_cert = false;  // every TLS connection sends a CertificateRequest
  std::vector<uint8_t> client_cert_seen;   // the client certificate a connection proved it holds the key of
  bool reject_cookie = false;
  bool compress = false;           // compress what it sends when the client offers deflate
  anyconnect::Compression cstp_with = anyconnect::Compression::None;   // (else) the CSTP encoding it picks, when offered
  anyconnect::Compression dtls_with = anyconnect::Compression::None;   // the DTLS encoding it picks, when offered
  std::string accept_encoding, dtls_accept_encoding, reconnect_address;   // what the client's CONNECT said
  bool legacy_only = false;        // the XML sign-in is answered with an HTML page; GET gives bare <auth> forms posted as HTML forms
  bool html_only = false;          // every sign-in request gets an HTML page
  bool basic_auth = false;         // a 401 with WWW-Authenticate: Basic until the right Authorization comes
  bool host_scan = false;          // the sign-in wants the CSD host scan
  // The host scan's side (when host_scan): how the sign-in asks for it, and what the server makes of the report
  bool scan_legacy = false;        // in the legacy <csd> elements (token and ticket in <csd>, the addresses in <csdLinux>)
  bool scan_ticket_only = false;   // no token in the sign-in: the client trades the ticket for one at token.xml
  bool scan_no_data = false;       // data.xml is not there (404)
  // scan.xml answers a status other than TOKEN_SUCCESS. (No such status is published: TOKEN_INVALID is this test's own word; the
  // client takes any status but TOKEN_SUCCESS as a refusal.)
  bool scan_reject_report = false;
  bool scan_require_notepad = false;   // the policy (DAP) lets in only a computer whose report says notepad.exe exists
  int scan_wait_pages = 2;         // how many times the wait page refreshes before the decision
  // How the wait ends: a 302 to / with the sdesktop cookie (the ASA in the openconnect-devel log, 2015), an empty 200 (the ASAv in
  // sing-openconnect PR 2), an XML document (openconnect's check_response_type), or a page openconnect does not know (an error).
  enum class WaitEnd { Redirect, Empty, Xml, Unknown } scan_wait_end = WaitEnd::Redirect;
  std::string scan_token = "TOK";          // the sign-in's host-scan-token: the sdesktop cookie of the wait page and the sign-in after it
  std::string scan_report_token = "RTOK";  // token.xml's: the sdesktop cookie of scan.xml (csd-post.sh)
  std::string signin_scan_token() const { return scan_ticket_only ? scan_report_token : scan_token; }
  std::string scan_report, scan_cookie_seen, scan_content_type, scan_wait_cookie_seen;
  int scan_token_echoed = 0;       // auth-replies after the report that carried <host-scan-token> with the sign-in's token
  std::vector<std::string> scan_requests;
  bool scan_accepted = false;      // a report came with the token
  bool scan_clear = false;         // (the sign-in being answered came after an accepted report)
  bool multiple_cert = false;
  bool double_auth = false;        // a group "dual" that signs in twice (second-auth fields, a fixed secondary user)
  bool noaaa_group = false;        // a group "guest" with no user and password
  bool auth_complete = false;      // after the password: <authentication-complete/> with nothing to fill in
  bool awaiting_complete = false;
  bool root_error = false;         // a wrong password is answered with an <error> outside <auth>
  std::string sso_token;           // a SAML sign-in: the form has an sso field; the reply must carry this token
  bool session_over = false;       // a reconnect is told no session time is left
  bool bypass = false;             // only IPv4, with X-CSTP-Client-Bypass-Protocol: true
  std::string legacy_body, authorization_seen;
  int basic_challenges = 0, gets = 0;
  bool dead = false;               // stops answering anything
  bool drop_udp = false;           // DTLS datagrams vanish
  bool wrong_dtls_session = false; // the DTLS server expects another session id
  bool fuzz_cstp = false;          // flips bits in the CSTP it sends
  DtlsMode dtls_mode = DtlsMode::Legacy09;
  uint16_t legacy_suite = 0x002F;
  uint32_t dpd = 30, keepalive = 20, rekey = 0, disconnected = 10;
  uint32_t server_dpd_ms = 0;      // the server asks the client with DPD this often
  // what happened
  std::vector<std::string> requests;   // "POST /path", "CONNECT ..."
  std::string cookie;
  int connects = 0, disconnects = 0, logouts = 0, dpd_answers = 0, dpd_requests_seen = 0, keepalives_seen = 0, compressed_seen = 0, auth_rounds = 0;
  int dtls_packets_in = 0, cstp_packets_in = 0, init_with_group = 0, cert_fail_seen = 0;
  bool offered_psk = false, offered_deflate = false;
  std::string selected_group;
  Bytes last_psk;
  uint64_t last_dpd_sent = 0;

  struct Conn {
    SharedPointer<ITcpSocket> socket;
    std::unique_ptr<octest::TlsServer> tls;
    Bytes pending, app;
    bool cstp = false, closed = false, deflate = false;
    anyconnect::Compression comp = anyconnect::Compression::None;
    TestDeflater deflater;
    ByteBuffer inflate_window;
    uint32_t inflate_adler = 1;
    explicit Conn(allocators::IAllocator& a) : inflate_window(a) {}
  };
  std::vector<std::unique_ptr<Conn>> conns;
  Conn* tunnel = nullptr;
  std::unique_ptr<octest::DtlsServer> dtls;
  anyconnect::Compression dtls_comp = anyconnect::Compression::None;
  int dtls_compressed_in = 0, dtls_compressed_out = 0, compressed_out = 0;
  IpAddress client_udp;
  uint16_t client_udp_port = 0;

  explicit OcServer(VpnBed& b) : bed(b) {
    cert = octest::make_test_certificate(random, name.c_str(), key);
    listener = bed.lan.b.tcp_open();
    assert(listener && listener->listen(443));
    udp = bed.lan.b.udp_open(443);
    assert(udp);
  }

  void send_tls(Conn& c, const std::string& text) { c.tls->send_application(ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size())); }

  void respond(Conn& c, const std::string& status, const std::string& headers, const std::string& body) {
    send_tls(c, "HTTP/1.1 " + status + "\r\nContent-Type: text/xml\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + headers + "\r\n" + body);
  }

  static std::string between(const std::string& s, const std::string& a, const std::string& b) {
    const size_t i = s.find(a);
    if (i == std::string::npos) return "";
    const size_t j = s.find(b, i + a.size());
    return j == std::string::npos ? "" : s.substr(i + a.size(), j - i - a.size());
  }
  static std::string header(const std::string& head, const std::string& name) {
    size_t at = 0;
    while ((at = head.find("\r\n", at)) != std::string::npos) {
      at += 2;
      const size_t colon = head.find(':', at), end = head.find("\r\n", at);
      if (colon == std::string::npos || end == std::string::npos || colon > end) continue;
      std::string n = head.substr(at, colon - at);
      if (strcasecmp(n.c_str(), name.c_str()) == 0) {
        size_t v = colon + 1;
        while (v < end && head[v] == ' ') ++v;
        return head.substr(v, end - v);
      }
    }
    return "";
  }

  std::string form(const std::string& group, const std::string& error) {
    std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<config-auth client=\"vpn\" type=\"auth-request\" aggregate-auth-version=\"2\">\n"
                    "<opaque is-for=\"sg\"><tunnel-group>" + group + "</tunnel-group><config-hash>1595829378234</config-hash></opaque>\n";
    for (auto& c : conns)
      if (c->tls && !c->tls->client_certificate.empty()) client_cert_seen = c->tls->client_certificate;
    if (ask_cert && client_cert_seen.empty()) x += "<client-cert-request/>\n";
    if (multiple_cert) x += "<multiple-client-cert-request><hash-algorithm>sha256</hash-algorithm></multiple-client-cert-request>\n";
    // (an ASA keeps sending the host-scan elements after the report, sing-openconnect PR 2; openconnect ignores them then)
    if (host_scan && !scan_legacy)
      x += "<host-scan><host-scan-ticket>T1</host-scan-ticket>" + std::string(scan_ticket_only ? "" : "<host-scan-token>" + scan_token + "</host-scan-token>") +
           "<host-scan-base-uri>https://" + name + "/CACHE/sdesktop/install</host-scan-base-uri><host-scan-wait-uri>/+CSCOE+/sdesktop/wait.html</host-scan-wait-uri></host-scan>\n";
    if (root_error && !error.empty()) x += "<error>" + error + "</error>\n";
    x += "<auth id=\"main\"><title>Login</title><message>Please enter your username and password.</message>\n";
    if (host_scan && scan_legacy)
      x += "<csd token=\"" + scan_token + "\" ticket=\"T1\"/>\n<csdMac stuburl=\"/CACHE/stc/mac\" starturl=\"/CACHE/mac\" waiturl=\"/+CSCOE+/mac-wait.html\"/>\n"
           "<csdLinux stuburl=\"/CACHE/stc/linux\" starturl=\"/CACHE/sdesktop/install/binaries\" waiturl=\"https://" + name + "/+CSCOE+/sdesktop/wait.html\"/>\n";
    if (!error.empty() && !root_error) x += "<error id=\"88\" param1=\"\" param2=\"\">" + error + "</error>\n";
    if (!sso_token.empty())
      x += "<sso-v2-login>https://idp.example.test/saml?req=1</sso-v2-login>\n<sso-v2-login-final>https://" + name +
           "/+CSCOE+/saml_ac_login.html</sso-v2-login-final>\n<sso-v2-token-cookie-name>acSamlv2Token</sso-v2-token-cookie-name>\n"
           "<sso-v2-error-cookie-name>acSamlv2Error</sso-v2-error-cookie-name>\n<sso-v2-browser-mode>embedded</sso-v2-browser-mode>\n";
    x += "<form method=\"post\" action=\"/+webvpn+/index.html\">\n";
    if (sso || !sso_token.empty()) x += "<input type=\"sso\" name=\"sso-token\"/>\n";
    if (sso_token.empty())
      x += "<input type=\"text\" name=\"username\" label=\"Username:\"></input>\n<input type=\"password\" name=\"password\" label=\"Password:\"></input>\n";
    if (double_auth)
      x += "<input type=\"text\" name=\"secondary_username\" label=\"Second user:\" second-auth=\"1\"/>\n"
           "<input type=\"password\" name=\"secondary_password\" label=\"Second password:\" second-auth=\"1\"/>\n";
    x += "<input type=\"hidden\" name=\"realm\" value=\"corp &amp; co\"/>\n"
         "<select name=\"group_list\" label=\"GROUP:\">\n<option value=\"eng\"" + std::string(group == "eng" ? " selected=\"true\"" : "") +
         ">Engineering</option>\n<option value=\"sales\"" + std::string(group == "sales" ? " selected=\"true\"" : "") + ">Sales</option>\n";
    if (double_auth)
      x += "<option value=\"dual\" second-auth=\"1\" secondary_username=\"bob\"" + std::string(group == "dual" ? " selected=\"true\"" : "") + ">Dual</option>\n";
    if (noaaa_group) x += "<option value=\"guest\" noaaa=\"1\"" + std::string(group == "guest" ? " selected=\"true\"" : "") + ">Guest</option>\n";
    x += "</select>\n<input type=\"submit\" name=\"Login\" value=\"Login\"/>\n</form></auth>\n</config-auth>\n";
    return x;
  }

  static std::string form_value(const std::string& body, const std::string& name) {
    size_t at = 0;
    while (at <= body.size()) {
      size_t end = body.find('&', at);
      if (end == std::string::npos) end = body.size();
      const std::string pair = body.substr(at, end - at);
      const size_t eq = pair.find('=');
      if (eq != std::string::npos && pair.substr(0, eq) == name) {
        std::string v;
        const std::string raw = pair.substr(eq + 1);
        for (size_t i = 0; i < raw.size(); ++i) {
          if (raw[i] == '+') v += ' ';
          else if (raw[i] == '%' && i + 2 < raw.size()) {
            v += static_cast<char>(std::stoi(raw.substr(i + 1, 2), nullptr, 16));
            i += 2;
          } else v += raw[i];
        }
        return v;
      }
      at = end + 1;
    }
    return "\x01";   // (missing)
  }

  void cookie_reply(Conn& c) {
    uint8_t token[16];
    random.fill(ByteView(token, 16));
    cookie = hex_of(token, 16);
  }

  void handle_legacy(Conn& c, const std::string& line, const std::string& head, const std::string& body) {
    if (line.rfind("GET ", 0) == 0) {
      ++gets;
      respond(c, "200 OK", "",
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<auth id=\"main\"><title>Login</title><message>Please enter your username and password.</message>\n"
              "<form method=\"post\" action=\"/+webvpn+/index.html\">\n<input type=\"text\" name=\"username\" label=\"Username:\"/>\n"
              "<input type=\"password\" name=\"password\" label=\"Password:\"/>\n<input type=\"hidden\" name=\"realm\" value=\"corp &amp; co\"/>\n"
              "<select name=\"group_list\" label=\"GROUP:\"><option value=\"eng\" selected=\"true\">Engineering</option><option value=\"sales\">Sales</option></select>\n"
              "<input type=\"submit\" name=\"Login\" value=\"Login\"/></form></auth>\n");
      return;
    }
    legacy_body = body;
    if (line.find("/+webvpn+/index.html") == std::string::npos || header(head, "Content-Type") != "application/x-www-form-urlencoded" ||
        !header(head, "X-Aggregate-Auth").empty()) {
      respond(c, "400 Bad Request", "", "");
      return;
    }
    if (form_value(body, "username") != user || form_value(body, "password") != password || form_value(body, "realm") != "corp & co" ||
        form_value(body, "group_list") != "sales") {
      respond(c, "200 OK", "", "<auth id=\"main\"><error>Login failed.</error><form><input type=\"text\" name=\"username\"/></form></auth>");
      return;
    }
    selected_group = "sales";
    cookie_reply(c);
    respond(c, "200 OK", "Set-Cookie: webvpn=" + cookie + "; Secure\r\n", "<auth id=\"success\"><title>SSL VPN Service</title></auth>");
  }

  void handle_request(Conn& c, const std::string& head, const std::string& body) {
    const std::string line = head.substr(0, head.find("\r\n"));
    requests.push_back(line);
    if (line.rfind("CONNECT ", 0) == 0) return handle_connect(c, head);
    if (basic_auth) {
      authorization_seen = header(head, "Authorization");
      static const char* b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      const std::string pair = user + ":" + password;
      std::string want = "Basic ";
      for (size_t i = 0; i < pair.size(); i += 3) {
        const uint32_t v = uint32_t(uint8_t(pair[i])) << 16 | (i + 1 < pair.size() ? uint32_t(uint8_t(pair[i + 1])) << 8 : 0) | (i + 2 < pair.size() ? uint8_t(pair[i + 2]) : 0);
        want += b64[v >> 18];
        want += b64[(v >> 12) & 63];
        want += i + 1 < pair.size() ? b64[(v >> 6) & 63] : '=';
        want += i + 2 < pair.size() ? b64[v & 63] : '=';
      }
      if (authorization_seen != want) {
        ++basic_challenges;
        send_tls(c, "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"vpn\"\r\nContent-Length: 0\r\n\r\n");
        return;
      }
    }
    if (html_only || (legacy_only && header(head, "X-Aggregate-Auth") == "1" && body.find("type=\"logout\"") == std::string::npos)) {
      const std::string page = "<html><body><form action=\"/+webvpn+/login\"></form></body></html>";
      send_tls(c, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " + std::to_string(page.size()) + "\r\n\r\n" + page);
      return;
    }
    if (legacy_only && body.find("type=\"logout\"") == std::string::npos) return handle_legacy(c, line, head, body);
    if (line.find(" /+CSCOE+/sdesktop/") != std::string::npos || line.find(" /CACHE/sdesktop/") != std::string::npos) return handle_scan(c, line, head, body);
    if (header(head, "X-Aggregate-Auth") != "1" || header(head, "X-Transcend-Version") != "1") {
      respond(c, "400 Bad Request", "", "");
      return;
    }
    if (body.find("type=\"logout\"") != std::string::npos) {
      if (between(body, "<session-token>", "</session-token>") == cookie && !cookie.empty()) {
        ++logouts;
        cookie.clear();
      }
      respond(c, "200 OK", "", "<?xml version=\"1.0\"?><config-auth client=\"vpn\" type=\"complete\"><logout>ok</logout></config-auth>");
      return;
    }
    if (body.find("type=\"init\"") != std::string::npos) {
      if (body.find("<group-access>https://" + name + "/corp</group-access>") == std::string::npos) {
        respond(c, "400 Bad Request", "", "");
        return;
      }
      if (body.find("<client-cert-fail/>") != std::string::npos) {
        ++cert_fail_seen;
        ask_cert = false;
      }
      selected_group = between(body, "<group-select>", "</group-select>");
      if (!selected_group.empty()) ++init_with_group;
      scan_clear = scan_accepted && header(head, "Cookie").find("sdesktop=" + signin_scan_token()) != std::string::npos;
      if (host_scan && scan_clear && scan_require_notepad &&
          scan_report.find("endpoint.file[\"10001\"].exists=\"true\";") == std::string::npos) {
        respond(c, "200 OK", "", form(selected_group.empty() ? "eng" : selected_group, "Login denied, unauthorized connection mechanism, contact your administrator."));
        return;
      }
      respond(c, "200 OK", "Set-Cookie: webvpncontext=00@" + (selected_group.empty() ? std::string("eng") : selected_group) + "; path=/\r\n",
              form(selected_group.empty() ? "eng" : selected_group, ""));
      return;
    }
    if (body.find("type=\"auth-reply\"") != std::string::npos) {
      ++auth_rounds;
      if (body.find("<config-hash>1595829378234</config-hash>") == std::string::npos || header(head, "Cookie").find("webvpncontext=") == std::string::npos) {
        respond(c, "400 Bad Request", "", "");
        return;
      }
      const std::string group = between(body, "<group-select>", "</group-select>");
      if (header(head, "Content-Type") != "application/xml; charset=utf-8" ||
          body.find("<capabilities>\n<auth-method>single-sign-on-v2</auth-method>") == std::string::npos) {
        respond(c, "400 Bad Request", "", "");
        return;
      }
      if (host_scan && scan_accepted) {
        // (an ASA whose auth-reply lacks the host-scan-token answers error 13, sing-openconnect PR 2)
        if (between(body, "<host-scan-token>", "</host-scan-token>") != signin_scan_token() ||
            (body.find("</group-select>\n<host-scan-token>") == std::string::npos && body.find("</auth>\n<host-scan-token>") == std::string::npos)) {
          respond(c, "200 OK", "", form(group, "Cisco Secure Desktop not installed on the client"));
          return;
        }
        ++scan_token_echoed;
      }
      if (!sso_token.empty()) {
        if (between(body, "<sso-token>", "</sso-token>") != sso_token || body.find("<username>") != std::string::npos) {
          respond(c, "200 OK", "", form(group, "SSO failed."));
          return;
        }
      } else if (group == "guest" && noaaa_group) {
        if (body.find("<username>") != std::string::npos || body.find("<password>") != std::string::npos) {
          respond(c, "400 Bad Request", "", "");
          return;
        }
      } else if (awaiting_complete) {
        awaiting_complete = false;
      } else if (body.find("<password>") != std::string::npos && body.find("<username>") != std::string::npos) {
        // (the second-auth fields go with the dual group only, and then they must be right)
        const bool second = body.find("<secondary_username>") != std::string::npos;
        if (second != (group == "dual") || (second && (between(body, "<secondary_username>", "</secondary_username>") != "bob" ||
                                                      between(body, "<secondary_password>", "</secondary_password>") != "second"))) {
          respond(c, "200 OK", "", form(group, "Login failed."));
          return;
        }
        if (between(body, "<username>", "</username>") != user || between(body, "<password>", "</password>") != password ||
            between(body, "<realm>", "</realm>") != "corp &amp; co") {
          if (fail_with_401) respond(c, "401 Unauthorized", "", "");
          else respond(c, "200 OK", "", form(group, "Login failed."));
          return;
        }
        if (auth_complete) {
          auth_complete = false;
          awaiting_complete = true;
          respond(c, "200 OK", "",
                  "<?xml version=\"1.0\"?>\n<config-auth client=\"vpn\" type=\"auth-request\">\n<opaque is-for=\"sg\"><config-hash>1595829378234</config-hash></opaque>\n"
                  "<auth id=\"main\"><message>Checking...</message><authentication-complete/></auth></config-auth>\n");
          return;
        }
        if (group == "sales" && otp_for_sales) {
          respond(c, "200 OK", "",
                  "<?xml version=\"1.0\"?>\n<config-auth client=\"vpn\" type=\"auth-request\">\n<opaque is-for=\"sg\"><config-hash>1595829378234</config-hash></opaque>\n"
                  "<auth id=\"challenge\"><message>Enter the code from your token.</message>\n<form>\n"
                  "<input type=\"password\" name=\"secondary_password\" label=\"OTP:\"/>\n</form></auth></config-auth>\n");
          return;
        }
      } else if (between(body, "<secondary_password>", "</secondary_password>") != otp) {
        respond(c, "200 OK", "", form(group, "Wrong code."));
        return;
      }
      selected_group = group;
      cookie_reply(c);
      respond(c, "200 OK", "Set-Cookie: webvpn=" + cookie + "; Secure\r\n",
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<config-auth client=\"vpn\" type=\"complete\" aggregate-auth-version=\"2\">\n"
              "<session-id>1</session-id>\n<session-token>" + cookie + "</session-token>\n"
              "<auth id=\"success\"><message id=\"0\" param1=\"\" param2=\"\">Success</message><banner>Welcome to the test network.</banner></auth>\n"
              "</config-auth>\n");
      return;
    }
    respond(c, "400 Bad Request", "", "");
  }

  // The ASA's host scan pages (see HostScan.hpp).
  void handle_scan(Conn& c, const std::string& line, const std::string& head, const std::string& body) {
    scan_requests.push_back(line.substr(0, line.rfind(' ')));
    auto page = [&](const std::string& type, const std::string& text) {
      send_tls(c, "HTTP/1.1 200 OK\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(text.size()) + "\r\n\r\n" + text);
    };
    if (line.rfind("GET /+CSCOE+/sdesktop/token.xml?ticket=T1&stub=0 ", 0) == 0) {
      page("text/xml", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<hostscan><token>" + scan_report_token + "</token></hostscan>\n");
      return;
    }
    if (line.rfind("GET /CACHE/sdesktop/data.xml ", 0) == 0) {
      if (scan_no_data) {
        send_tls(c, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
        return;
      }
      page("text/xml", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<data>\n<hostscan>\n"
                       "<field name=\"File: 10001\" value=\"'File','10001','C:\\Windows\\System32\\notepad.exe'\"/>\n"
                       "<field name=\"File: 10002\" value=\"'File','10002','/etc/hosts'\"/>\n"
                       "<field name=\"Registry: 10003\" value=\"'Registry','10003','HKEY_LOCAL_MACHINE\\SOFTWARE\\Corp\\Agent\\Version'\"/>\n"
                       "<field name=\"Process: 10004\" value=\"'Process','10004','vpnagent.exe'\"/>\n"
                       "<field name=\"Other: 10005\" value=\"'Antivirus','10005','Any'\"/>\n"
                       "<field name=\"Bad\" value=\"File,10006\"/>\n"
                       "</hostscan>\n</data>\n");
      return;
    }
    if (line.rfind("POST /+CSCOE+/sdesktop/scan.xml?reusebrowser=1 ", 0) == 0) {
      scan_cookie_seen = header(head, "Cookie");
      scan_content_type = header(head, "Content-Type");
      scan_report = body;
      const bool token_ok = scan_cookie_seen.find("sdesktop=" + scan_report_token) != std::string::npos;
      scan_accepted = token_ok && !scan_reject_report;
      page("text/xml", std::string("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\" ?><hostscan><status>") +
                           (scan_accepted ? "TOKEN_SUCCESS" : "TOKEN_INVALID") + "</status></hostscan>");
      return;
    }
    if (line.rfind("GET /+CSCOE+/sdesktop/wait.html ", 0) == 0) {
      scan_wait_cookie_seen = header(head, "Cookie");
      if (scan_wait_pages > 0) {
        --scan_wait_pages;
        page("text/html", "<html><head><meta http-equiv=\"refresh\" content=\"1\"></head><body>Please wait...</body></html>");
        return;
      }
      switch (scan_wait_end) {
        case WaitEnd::Redirect:
          send_tls(c, "HTTP/1.1 302 Found\r\nLocation: /\r\nSet-Cookie: sdesktop=" + signin_scan_token() + "; path=/; secure\r\nContent-Length: 0\r\n\r\n");
          return;
        case WaitEnd::Empty:
          page("text/html", "");
          return;
        case WaitEnd::Xml:
          page("text/xml", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<hostscan/>\n");
          return;
        case WaitEnd::Unknown:
          page("text/html", "<html><body>Something else</body></html>");
          return;
      }
    }
    respond(c, "404 Not Found", "", "");
  }

  void handle_connect(Conn& c, const std::string& head) {
    const std::string got = header(head, "Cookie");
    if (cookie.empty() || reject_cookie || got != "webvpn=" + cookie) {
      send_tls(c, "HTTP/1.1 401 Cookie is not acceptable\r\nContent-Length: 0\r\n\r\n");
      return;
    }
    ++connects;
    if (tunnel && tunnel != &c) tunnel->closed = true;   // (a new tunnel replaces the old one, as ocserv does)
    tunnel = &c;
    c.cstp = true;
    accept_encoding = header(head, "X-CSTP-Accept-Encoding");
    dtls_accept_encoding = header(head, "X-DTLS-Accept-Encoding");
    reconnect_address = header(head, "X-CSTP-Address");
    offered_deflate = accept_encoding.find("deflate") != std::string::npos;
    offered_psk = header(head, "X-DTLS-CipherSuite").find("PSK-NEGOTIATE") != std::string::npos;
    c.deflate = compress && offered_deflate;
    c.comp = c.deflate ? anyconnect::Compression::Deflate : anyconnect::Compression::None;
    if (!c.deflate && cstp_with != anyconnect::Compression::None && accept_encoding.find(anyconnect::compression_name(cstp_with)) != std::string::npos)
      c.comp = cstp_with;
    c.deflate = c.comp == anyconnect::Compression::Deflate;
    std::string h = "HTTP/1.1 200 CONNECTED\r\nX-CSTP-Version: 1\r\nX-CSTP-Server-Name: ocserv-test\r\nX-CSTP-Address: 10.99.0.2\r\n"
                    "X-CSTP-Netmask: 255.255.255.0\r\n";
    if (!bypass) h += "X-CSTP-Address-IP6: fd99::2/64\r\n";
    else h += "X-CSTP-Client-Bypass-Protocol: true\r\nX-CSTP-Split-Exclude: 0.0.0.0/255.255.255.255\r\n";
    if (session_over && connects > 1) h += "X-CSTP-Session-Timeout-Remaining: 0\r\n";
    h += "X-CSTP-DNS: 10.99.0.1\r\nX-CSTP-DNS: fd99::1\r\n"
                    "X-CSTP-Default-Domain: corp.example\r\nX-CSTP-Split-Include: 10.99.0.0/255.255.255.0\r\nX-CSTP-Split-Include: 172.16.0.0/12\r\n"
                    "X-CSTP-Split-Include-IP6: fd99::/64\r\nX-CSTP-Split-Exclude: 10.99.0.200/255.255.255.255\r\nX-CSTP-Split-DNS: corp.example\r\n"
                    "X-CSTP-Banner: Authorized use only\r\nX-CSTP-MTU: 1400\r\nX-CSTP-Base-MTU: 1500\r\n";
    h += "X-CSTP-DPD: " + std::to_string(dpd) + "\r\nX-CSTP-Keepalive: " + std::to_string(keepalive) + "\r\n";
    h += "X-CSTP-Disconnected-Timeout: " + std::to_string(disconnected) + "\r\nX-CSTP-Idle-Timeout: none\r\nX-CSTP-Session-Timeout: 86400\r\n";
    if (rekey) h += "X-CSTP-Rekey-Time: " + std::to_string(rekey) + "\r\nX-CSTP-Rekey-Method: new-tunnel\r\n";
    if (c.comp != anyconnect::Compression::None) h += std::string("X-CSTP-Content-Encoding: ") + anyconnect::compression_name(c.comp) + "\r\n";
    dtls_comp = anyconnect::Compression::None;
    if (dtls_with != anyconnect::Compression::None && dtls_accept_encoding.find(anyconnect::compression_name(dtls_with)) != std::string::npos)
      dtls_comp = dtls_with;
    dtls.reset();
    const std::string master_hex = header(head, "X-DTLS-Master-Secret");
    uint8_t master[48];
    if (dtls_mode != DtlsMode::None && unhex(master_hex, master, 48)) {
      uint8_t sid[32];
      random.fill(ByteView(sid, 32));
      dtls = std::make_unique<octest::DtlsServer>(random);
      uint8_t expected[32];
      memcpy(expected, sid, 32);
      if (wrong_dtls_session) expected[0] ^= 1;
      h += "X-DTLS-Port: 443\r\nX-DTLS-Keepalive: 20\r\nX-DTLS-DPD: 30\r\nX-DTLS-MTU: 1390\r\nX-DTLS-Rekey-Method: none\r\n";
      if (dtls_comp != anyconnect::Compression::None) h += std::string("X-DTLS-Content-Encoding: ") + anyconnect::compression_name(dtls_comp) + "\r\n";
      if (dtls_mode == DtlsMode::Legacy09) {
        h += "X-DTLS-Session-ID: " + hex_of(sid, 32) + "\r\nX-DTLS-CipherSuite: " + (legacy_suite == 0x002F ? "AES128-SHA" : "AES256-SHA") + "\r\n";
        dtls->configure_resume(0x0100, legacy_suite, expected, master);
      } else if (dtls_mode == DtlsMode::Legacy12) {
        h += "X-DTLS-Session-ID: " + hex_of(sid, 32) + "\r\nX-DTLS12-CipherSuite: AES256-GCM-SHA384\r\n";
        dtls->send_hello_verify = true;
        dtls->configure_resume(0xFEFD, 0x009D, expected, master);
      } else if (offered_psk) {
        uint8_t psk[32];
        c.tls->export_keying_material("EXPORTER-openconnect-psk", nullptr, 0, false, psk, 32);
        last_psk.assign(psk, psk + 32);
        const Bytes app_id(sid, sid + 16);
        Bytes want = app_id;
        if (wrong_dtls_session) want[0] ^= 1;
        h += "X-DTLS-App-ID: " + hex_of(app_id.data(), app_id.size()) + "\r\nX-DTLS-CipherSuite: PSK-NEGOTIATE\r\n";
        dtls->configure_psk(psk, want);
      } else {
        dtls.reset();
      }
    }
    send_tls(c, h + "\r\n");
  }

  void send_cstp(Conn& c, uint8_t type, const Bytes& payload) {
    Bytes frame = {'S', 'T', 'F', 1, static_cast<uint8_t>(payload.size() >> 8), static_cast<uint8_t>(payload.size()), type, 0};
    frame.insert(frame.end(), payload.begin(), payload.end());
    if (fuzz_cstp && frame.size() > 8) frame[8 + (frame.size() * 7) % (frame.size() - 8)] ^= 0x10;
    c.tls->send_application(octest::cv(frame));
  }

  void handle_cstp(Conn& c, uint8_t type, const Bytes& payload) {
    switch (type) {
      case 0:
        ++cstp_packets_in;
        bed.tunnel_b.deliver(octest::cv(payload));
        break;
      case 8: {
        ++compressed_seen;
        if (c.comp == anyconnect::Compression::Lzs || c.comp == anyconnect::Compression::Lz4) {
          ByteBuffer out(alloc);
          const bool ok = c.comp == anyconnect::Compression::Lzs ? media::lzs_decompress(octest::cv(payload), &out, 65536)
                                                                  : media::lz4_block_decompress(octest::cv(payload), &out, 65536);
          CHECK(ok && payload.size() < out.size());
          CHECK(out.size() >= anyconnect::PacketCompressor::kMinPacket);
          bed.tunnel_b.deliver(out.view());
          break;
        }
        CHECK(c.comp == anyconnect::Compression::Deflate);
        assert(payload.size() > 4);
        ByteBuffer out(alloc);
        out.append(c.inflate_window.view());
        const uint64_t history = out.size();
        const bool ok = media::inflate_message(ConstByteView(payload.data(), payload.size() - 4), &out, 65536, history);
        CHECK(ok);
        const ConstByteView packet = out.view().subview(history);
        c.inflate_adler = media::adler32(packet, c.inflate_adler);
        const uint32_t sum = uint32_t(payload[payload.size() - 4]) << 24 | uint32_t(payload[payload.size() - 3]) << 16 | uint32_t(payload[payload.size() - 2]) << 8 |
                             payload[payload.size() - 1];
        CHECK(sum == c.inflate_adler);
        bed.tunnel_b.deliver(packet);
        const uint64_t keep = out.size() < 4096 ? out.size() : 4096;
        c.inflate_window.clear();
        c.inflate_window.append(out.view().subview(out.size() - keep));
        break;
      }
      case 3:
        ++dpd_requests_seen;
        send_cstp(c, 4, payload);
        break;
      case 4:
        ++dpd_answers;
        break;
      case 5:
        ++disconnects;
        c.closed = true;
        if (tunnel == &c) tunnel = nullptr;
        break;
      case 7:
        ++keepalives_seen;
        break;
      default:
        break;
    }
  }

  void serve_conn(Conn& c) {
    uint8_t buffer[8192];
    for (uint32_t n; (n = c.socket->receive(ByteView(buffer))) > 0;) {
      if (!c.tls->receive(ConstByteView(buffer, n))) c.closed = true;
    }
    Bytes got = c.tls->take_application();
    c.app.insert(c.app.end(), got.begin(), got.end());
    for (;;) {
      if (c.closed) break;
      if (!c.cstp) {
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
        if (c.app.size() < 8) break;
        if (c.app[0] != 'S' || c.app[1] != 'T' || c.app[2] != 'F' || c.app[3] != 1) {
          c.closed = true;
          break;
        }
        const size_t n = size_t(c.app[4]) << 8 | c.app[5];
        if (c.app.size() < 8 + n) break;
        const uint8_t type = c.app[6];
        const Bytes payload(c.app.begin() + 8, c.app.begin() + 8 + n);
        c.app.erase(c.app.begin(), c.app.begin() + 8 + n);
        handle_cstp(c, type, payload);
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

  void poll() {
    if (dead) return;
    for (SharedPointer<ITcpSocket> s; (s = listener->accept());) {
      auto c = std::make_unique<Conn>(alloc);
      c->socket = s;
      c->tls = std::make_unique<octest::TlsServer>(random, cert, key);
      c->tls->request_certificate = tls_request_cert;
      conns.push_back(std::move(c));
    }
    for (auto& c : conns)
      if (!c->socket->failed()) serve_conn(*c);
    // DTLS
    uint8_t buffer[4096];
    IpAddress from;
    uint16_t port = 0;
    uint32_t n = 0;
    while (udp->receive_from_ip(ByteView(buffer), &from, &port, &n)) {
      if (drop_udp || !dtls) continue;
      client_udp = from;
      client_udp_port = port;
      dtls->receive(ConstByteView(buffer, n), bed.lan.clock.us / 1000);
    }
    if (dtls) {
      dtls->tick(bed.lan.clock.us / 1000);
      for (const Bytes& d : dtls->take_datagrams())
        if (client_udp_port && !drop_udp) udp->send_to_ip(client_udp, client_udp_port, octest::cv(d));
      for (const Bytes& a : dtls->take_application()) {
        if (a.empty()) continue;
        const Bytes payload(a.begin() + 1, a.end());
        if (a[0] == 0) {
          ++dtls_packets_in;
          bed.tunnel_b.deliver(octest::cv(payload));
        } else if (a[0] == 8) {
          ++dtls_packets_in;
          ++dtls_compressed_in;
          ByteBuffer out(alloc);
          const bool ok = dtls_comp == anyconnect::Compression::Lzs ? media::lzs_decompress(octest::cv(payload), &out, 65536)
                        : dtls_comp == anyconnect::Compression::Lz4 ? media::lz4_block_decompress(octest::cv(payload), &out, 65536)
                                                                    : false;
          CHECK(ok);
          if (ok) bed.tunnel_b.deliver(out.view());
        } else if (a[0] == 3) {
          Bytes answer = {4};
          dtls->send_application(octest::cv(answer));
        } else if (a[0] == 5) {
          ++disconnects;
        }
      }
      for (const Bytes& d : dtls->take_datagrams())
        if (client_udp_port && !drop_udp) udp->send_to_ip(client_udp, client_udp_port, octest::cv(d));
    }
    const uint64_t now = bed.lan.clock.us / 1000;
    if (server_dpd_ms && tunnel && now - last_dpd_sent >= server_dpd_ms) {
      last_dpd_sent = now;
      send_cstp(*tunnel, 3, Bytes());
      serve_conn(*tunnel);
    }
  }

  Bytes packet_;
  // An inner packet for the client: over DTLS when it is up, else CSTP (compressed when agreed).
  bool send_packet(ConstByteView p) {
    if (dead) return false;
    const Bytes packet(p.data(), p.data() + p.size());
    auto stateless = [&](anyconnect::Compression kind, Bytes* out) {
      if (packet.size() < 40 || kind == anyconnect::Compression::None) return false;
      ByteBuffer b(alloc);
      bool ok = false;
      if (kind == anyconnect::Compression::Lzs) {
        auto z = std::make_unique<media::LzsCompressor>();
        ok = z->compress(octest::cv(packet), &b);
      } else if (kind == anyconnect::Compression::Lz4) {
        auto z = std::make_unique<media::Lz4Compressor>();
        ok = z->compress(octest::cv(packet), &b);
      }
      if (!ok || b.size() >= packet.size()) return false;
      out->assign(b.view().data(), b.view().data() + b.size());
      return true;
    };
    if (dtls && dtls->established() && !drop_udp) {
      Bytes d = {0}, z;
      if (stateless(dtls_comp, &z)) {
        d[0] = 8;
        packet_ = z;
        ++dtls_compressed_out;
      } else {
        packet_ = packet;
      }
      d.insert(d.end(), packet_.begin(), packet_.end());
      dtls->send_application(octest::cv(d));
      for (const Bytes& out : dtls->take_datagrams()) udp->send_to_ip(client_udp, client_udp_port, octest::cv(out));
      return true;
    }
    if (!tunnel) return false;
    Bytes z;
    if (tunnel->deflate) {
      send_cstp(*tunnel, 8, tunnel->deflater.compress(packet));
      ++compressed_out;
    } else if (stateless(tunnel->comp, &z)) {
      send_cstp(*tunnel, 8, z);
      ++compressed_out;
    } else {
      send_cstp(*tunnel, 0, packet);
    }
    serve_conn(*tunnel);
    return true;
  }

  void server_disconnect() {
    if (!tunnel) return;
    send_cstp(*tunnel, 5, Bytes{0xB0, 'b', 'y', 'e'});
    serve_conn(*tunnel);
  }
  void drop_tcp() {
    if (!tunnel) return;
    tunnel->socket->abort();
    tunnel->closed = true;
    tunnel = nullptr;
  }
};

static std::string read_file(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// ---------------------------------------------------------------- a connection through the bed

struct Fixture {
  VpnBed bed;
  OcServer server{bed};
  TestAllocator a;
  VpnProfile profile{a};
  UniquePointer<IVpnTunnel> client;
  OpenConnectTlsHooks hooks;

  // psk_hook: the hooks a real tunnel gets (the TLS exporter, so PSK-NEGOTIATE is offered); otherwise none
  explicit Fixture(bool psk_hook = false) {
    profile.protocol = VpnProtocol::OpenConnect;
    (void)profile.name.assign("Office");
    (void)profile.server.assign("vpn.example.test/corp");
    (void)profile.settings.set(keys::kUser, "alice");
    (void)profile.settings.set(openconnect_keys::kGroup, "Sales");
    bed.secrets.secrets["password"] = "secret";
    bed.secrets.answers["OTP:"] = "123456";
    if (psk_hook) hooks = default_openconnect_tls_hooks();   // the real exporter (TlsSocket), checked against the server's own
  }
  bool connect(int max_ms = 20000) {
    client = make_openconnect_tunnel(bed.environment(profile), hooks);
    bed.client = client.get();
    bed.server_poll = [this] { server.poll(); };
    bed.server_send = [this](ConstByteView p) { return server.send_packet(p); };
    if (!client || !client->start()) return false;
    const bool up = bed.run_until([&] { return client->state() == TunnelState::Up || tunnel_finished(client->state()); }, max_ms);
    if (!up || client->state() != TunnelState::Up) return false;
    bed.bring_up(client->addresses());
    return true;
  }
  bool dtls_up(int max_ms = 15000) {
    return bed.run_until([&] { return str(client->description()).find("DTLS") != std::string::npos; }, max_ms);
  }
  void finish() {
    if (client) {
      client->stop();
      bed.run_until([&] { return tunnel_finished(client->state()); }, 10000);
    }
  }
};

// ---------------------------------------------------------------- the whole way, legacy DTLS 0.9

static void test_full_legacy09() {
  Fixture f;
  f.server.rekey = 20;
  f.server.server_dpd_ms = 3000;
  CHECK(f.connect());
  if (f.client->state() != TunnelState::Up) return;
  // TOFU: no CA, the fingerprint was confirmed once
  CHECK(f.bed.secrets.identities.size() == 1 && f.bed.secrets.identities[0] == "openconnect:vpn.example.test:443");
  // the group: Sales was chosen over the preselected Engineering, which restarted the sign-in; then password, then the code
  CHECK(f.server.init_with_group == 1 && f.server.selected_group == "sales");
  CHECK(f.server.auth_rounds == 2);
  bool asked_otp = false;
  for (auto& q : f.bed.secrets.asked) asked_otp |= q == "ask:OTP:";
  CHECK(asked_otp);
  // what the server gave
  const TunnelAddresses& t = f.client->addresses();
  CHECK(t.ipv4 == Ipv4Address::make(10, 99, 0, 2) && t.ipv4_prefix == 24);
  CHECK(t.ipv6 == Ipv6Address::make(0xFD99, 0, 0, 0, 0, 0, 0, 2) && t.ipv6_prefix == 64);
  CHECK(t.dns_count == 2 && t.route_count == 3 && t.excluded_count == 1 && !t.default_route);
  CHECK(str(t.domain_view()) == "corp.example");
  CHECK(t.mtu == 1390);
  CHECK(has_log(f.bed.logs, "banner: Authorized use only") && has_log(f.bed.logs, "Welcome to the test network"));
  // DTLS 0.9 comes up and carries the packets
  CHECK(f.dtls_up());
  CHECK(str(f.client->description()).find("DTLS 0.9 AES128-SHA") != std::string::npos);
  CHECK(f.bed.echo(30000));
  CHECK(f.bed.echo(20000, true));
  CHECK(f.bed.udp_round_trip(1300));
  CHECK(f.server.dtls_packets_in > 10);
  // the server's DPD over CSTP is answered
  f.bed.run_until([&] { return f.server.dpd_answers >= 2; }, 10000);
  CHECK(f.server.dpd_answers >= 2);
  // rekey under traffic: a new tunnel (CONNECT with the cookie) while packets flow
  const int connects = f.server.connects;
  CHECK(f.bed.run_until([&] { return f.client->statistics().rekeys >= 1; }, 30000));
  CHECK(f.server.connects == connects + 1);
  CHECK(f.dtls_up());
  CHECK(f.bed.echo(20000));
  CHECK(f.bed.echo(10000, true));
  // stop: DISCONNECT and the logout
  f.finish();
  CHECK(f.client->state() == TunnelState::Closed);
  CHECK(f.server.disconnects >= 1 && f.server.logouts == 1);
  for (auto& r : f.server.requests) CHECK(r.find("HTTP/1.1") != std::string::npos);
}

// ---------------------------------------------------------------- DTLS 1.2 (resumption with a cookie exchange), AES256-SHA on 0.9

static void test_dtls12_resume() {
  Fixture f;
  f.server.dtls_mode = DtlsMode::Legacy12;
  (void)f.profile.settings.set(openconnect_keys::kGroup, "");   // (the preselected group, no restart)
  f.server.otp_for_sales = false;
  CHECK(f.connect());
  if (f.client->state() != TunnelState::Up) return;
  CHECK(f.server.init_with_group == 0 && f.server.auth_rounds == 1);
  CHECK(f.dtls_up());
  CHECK(str(f.client->description()).find("DTLS 1.2 AES256-GCM-SHA384") != std::string::npos);
  CHECK(f.bed.echo(20000) && f.bed.echo(20000, true));
  CHECK(f.server.dtls_packets_in > 10);
  f.finish();

  Fixture g;
  g.server.legacy_suite = 0x0035;
  CHECK(g.connect());
  CHECK(g.dtls_up());
  CHECK(str(g.client->description()).find("DTLS 0.9 AES256-SHA") != std::string::npos);
  CHECK(g.bed.echo(10000));
  g.finish();
}

// ---------------------------------------------------------------- PSK-NEGOTIATE, and deflate on CSTP

static void test_psk_and_deflate() {
  Fixture f(true);
  f.server.dtls_mode = DtlsMode::Psk;
  CHECK(f.connect());
  if (f.client->state() != TunnelState::Up) return;
  CHECK(f.server.offered_psk);
  CHECK(f.dtls_up());
  CHECK(str(f.client->description()).find("DTLS 1.2 PSK-AES") != std::string::npos);
  CHECK(has_log(f.bed.logs, "extended master secret"));
  CHECK(f.bed.echo(20000) && f.bed.echo(20000, true));
  CHECK(f.bed.udp_round_trip(1350));
  f.finish();

  // Without the exporter PSK-NEGOTIATE is not offered (the server then gives no DTLS here): all over CSTP
  Fixture n;
  n.server.dtls_mode = DtlsMode::Psk;
  CHECK(n.connect());
  CHECK(!n.server.offered_psk);
  CHECK(n.bed.echo(10000));
  n.finish();

  // deflate ("all"), DTLS off: both directions compressed, the packets of each reaching back into earlier ones
  Fixture d;
  d.server.compress = true;
  (void)d.profile.settings.set(openconnect_keys::kDisableDtls, "1");
  (void)d.profile.settings.set(openconnect_keys::kCompression, "all");
  CHECK(d.connect());
  if (d.client->state() != TunnelState::Up) return;
  CHECK(d.server.offered_deflate);
  CHECK(str(d.client->description()).find("deflate") != std::string::npos);
  CHECK(d.bed.echo(300));
  CHECK(d.bed.echo(3000));
  CHECK(d.bed.echo(30000, true));
  CHECK(d.server.compressed_seen > 10);
  CHECK(d.server.tunnel && d.server.tunnel->deflater.cross_matches > 0);
  CHECK(d.server.dtls_packets_in == 0);
  d.finish();

  // compression off in the profile: not offered
  Fixture o;
  o.server.compress = true;
  (void)o.profile.settings.set(openconnect_keys::kCompression, "0");
  CHECK(o.connect());
  CHECK(!o.server.offered_deflate && o.server.accept_encoding.empty() && o.server.dtls_accept_encoding.empty());
  CHECK(o.bed.echo(5000));
  o.finish();

  // the default (openconnect's "stateless"): deflate is not offered, so a server that wants it sends plain packets
  Fixture s;
  s.server.compress = true;
  (void)s.profile.settings.set(openconnect_keys::kDisableDtls, "1");
  CHECK(s.connect());
  CHECK(!s.server.offered_deflate && s.server.accept_encoding == "oc-lz4,lzs");
  CHECK(s.bed.echo(5000) && s.server.compressed_seen == 0);
  s.finish();
}

// ---------------------------------------------------------------- LZS and LZ4 on CSTP and DTLS

static void test_stateless_compression() {
  using anyconnect::Compression;
  for (Compression kind : {Compression::Lzs, Compression::Lz4}) {
    // CSTP (DTLS off)
    Fixture f;
    f.server.cstp_with = kind;
    (void)f.profile.settings.set(openconnect_keys::kDisableDtls, "1");
    CHECK(f.connect());
    if (f.client->state() != TunnelState::Up) continue;
    CHECK(f.server.accept_encoding == "oc-lz4,lzs" && f.server.dtls_accept_encoding.empty());
    CHECK(str(f.client->description()).find(anyconnect::compression_name(kind)) != std::string::npos);
    CHECK(f.bed.echo(3000) && f.bed.echo(20000, true));
    CHECK(f.server.compressed_seen > 5 && f.server.compressed_out > 5);
    CHECK(f.server.cstp_packets_in > 0);   // (the small ones go as they are)
    f.finish();

    // DTLS (legacy 0.9 and PSK): the datagrams compressed the same way, CSTP plain
    for (DtlsMode mode : {DtlsMode::Legacy09, DtlsMode::Psk}) {
      Fixture d(mode == DtlsMode::Psk);
      d.server.dtls_mode = mode;
      d.server.dtls_with = kind;
      CHECK(d.connect());
      if (d.client->state() != TunnelState::Up) continue;
      CHECK(d.server.dtls_accept_encoding == "oc-lz4,lzs");
      CHECK(d.dtls_up());
      CHECK(d.bed.echo(3000) && d.bed.echo(20000, true));
      CHECK(d.server.dtls_compressed_in > 5 && d.server.dtls_compressed_out > 5);
      const std::string want = std::string(", ") + anyconnect::compression_name(kind);
      CHECK(str(d.client->description()).rfind(want) == str(d.client->description()).size() - want.size());
      d.finish();
    }
  }
  {  // "all" offers deflate too, on CSTP only
    Fixture f;
    (void)f.profile.settings.set(openconnect_keys::kCompression, "all");
    CHECK(f.connect());
    CHECK(f.server.accept_encoding == "oc-lz4,lzs,deflate" && f.server.dtls_accept_encoding == "oc-lz4,lzs");
    f.finish();
  }
  {  // a setting that is not one
    Fixture f;
    (void)f.profile.settings.set(openconnect_keys::kCompression, "zip");
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Configuration);
  }
}

// ---------------------------------------------------------------- the other sign-in forms

static void test_sign_in_forms() {
  {  // the legacy sign-in: the XML is answered with HTML, so a GET and the bare <auth> form posted as an HTML form
    Fixture f;
    f.server.legacy_only = true;
    CHECK(f.connect());
    CHECK(f.server.gets == 1 && has_log(f.bed.logs, "trying the legacy sign-in"));
    CHECK(f.server.legacy_body.find("username=alice&password=secret&realm=corp+%26+co&group_list=sales") == 0);
    CHECK(f.server.legacy_body.find("Login") == std::string::npos);
    CHECK(f.bed.echo(5000));
    f.finish();
    CHECK(f.server.logouts == 1);
  }
  {  // only a web page: Unsupported, saying so
    Fixture f;
    f.server.html_only = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Unsupported && str(f.client->error_text()).find("HTML login page") != std::string::npos);
  }
  {  // HTTP Basic authentication in front of the sign-in
    Fixture f;
    f.server.basic_auth = true;
    CHECK(f.connect());
    CHECK(f.server.basic_challenges == 1 && f.server.authorization_seen.rfind("Basic ", 0) == 0);
    f.finish();
    Fixture w;
    w.server.basic_auth = true;
    w.bed.secrets.secrets["password"] = "wrong";
    CHECK(!w.connect());
    CHECK(w.client->error() == TunnelError::Authentication && w.server.basic_challenges == 2);
  }
  {  // a host scan, and the multiple-certificate sign-in: Unsupported, saying which
    Fixture f;
    f.server.host_scan = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Unsupported && str(f.client->error_text()).find("host scan") != std::string::npos);
    Fixture m;
    m.server.multiple_cert = true;
    CHECK(!m.connect());
    CHECK(m.client->error() == TunnelError::Unsupported && str(m.client->error_text()).find("multiple-certificate") != std::string::npos);
  }
  {  // a group that signs in twice: the second user comes from the group, the second password is asked
    Fixture f;
    f.server.double_auth = true;
    (void)f.profile.settings.set(openconnect_keys::kGroup, "Dual");
    f.bed.secrets.answers["Second password:"] = "second";
    CHECK(f.connect());
    CHECK(f.server.selected_group == "dual");
    bool asked_user = false;
    for (auto& q : f.bed.secrets.asked) asked_user |= q == "ask:Second user:";
    CHECK(!asked_user);
    f.finish();
    // the preselected group does not: the second-auth fields stay out of the reply
    Fixture e;
    e.server.double_auth = true;
    e.server.otp_for_sales = false;
    (void)e.profile.settings.set(openconnect_keys::kGroup, "");
    CHECK(e.connect());
    CHECK(e.server.selected_group == "eng");
    e.finish();
  }
  {  // a group without user and password
    Fixture f;
    f.server.noaaa_group = true;
    (void)f.profile.settings.set(openconnect_keys::kGroup, "guest");
    CHECK(f.connect());
    CHECK(f.server.selected_group == "guest");
    bool asked_password = false;
    for (auto& q : f.bed.secrets.asked) asked_password |= q == "password";
    CHECK(!asked_password);
    f.finish();
  }
  {  // <authentication-complete/>: posted with nothing to fill in
    Fixture f;
    f.server.auth_complete = true;
    f.server.otp_for_sales = false;
    CHECK(f.connect());
    CHECK(f.server.auth_rounds == 2);
    f.finish();
  }
  {  // an <error> outside <auth>
    Fixture f;
    f.server.root_error = true;
    f.bed.secrets.secrets["password"] = "wrong";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication && str(f.client->error_text()).find("Login failed.") != std::string::npos);
  }
}

// ---------------------------------------------------------------- SAML single sign-on

static void test_single_sign_on() {
  const std::string asked = "https://idp.example.test/saml?req=1|https://vpn.example.test/+CSCOE+/saml_ac_login.html|acSamlv2Token|acSamlv2Error";
  {  // the browser signs in and gives the token
    Fixture f;
    f.server.sso_token = "C0FFEE42";
    f.server.otp_for_sales = false;
    f.bed.secrets.web_result = WebSignInResult::Done;
    f.bed.secrets.web_value = "C0FFEE42";
    CHECK(f.connect());
    CHECK(f.bed.secrets.web_asked.size() == 1 && f.bed.secrets.web_asked[0] == asked);
    bool asked_password = false;
    for (auto& q : f.bed.secrets.asked) asked_password |= q == "password";
    CHECK(!asked_password);
    CHECK(f.bed.echo(3000));
    f.finish();
  }
  {  // no browser: the token is asked for (a pasted "name=value" is taken apart)
    Fixture f;
    f.server.sso_token = "C0FFEE42";
    f.server.otp_for_sales = false;
    f.bed.secrets.answers["Please enter your username and password."] = " acSamlv2Token=C0FFEE42 ";
    CHECK(f.connect());
    CHECK(has_log(f.bed.logs, "asking for its token"));
    f.finish();
  }
  {  // cancelled, refused, a wrong token, and turned off
    Fixture c;
    c.server.sso_token = "C0FFEE42";
    c.bed.secrets.web_result = WebSignInResult::Cancelled;
    CHECK(!c.connect());
    CHECK(c.client->error() == TunnelError::Cancelled);
    Fixture r;
    r.server.sso_token = "C0FFEE42";
    r.bed.secrets.web_result = WebSignInResult::Refused;
    r.bed.secrets.web_value = "account locked";
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Authentication && str(r.client->error_text()).find("account locked") != std::string::npos);
    Fixture w;
    w.server.sso_token = "C0FFEE42";
    w.bed.secrets.web_result = WebSignInResult::Done;
    w.bed.secrets.web_value = "BADBAD";
    CHECK(!w.connect());
    CHECK(w.client->error() == TunnelError::Authentication && str(w.client->error_text()).find("SSO failed.") != std::string::npos);
    Fixture o;
    o.server.sso_token = "C0FFEE42";
    o.bed.secrets.web_result = WebSignInResult::Done;
    (void)o.profile.settings.set(openconnect_keys::kSingleSignOn, "0");
    CHECK(!o.connect());
    CHECK(o.client->error() == TunnelError::Unsupported && o.bed.secrets.web_asked.empty());
  }
}

// ---------------------------------------------------------------- what the CONNECT answer may say

static void test_connect_options() {
  {  // IPv4 only, client bypass: IPv6 goes around the tunnel; local LAN access is allowed
    Fixture f;
    f.server.bypass = true;
    (void)f.profile.settings.set(openconnect_keys::kDisableDtls, "1");
    CHECK(f.connect());
    const TunnelAddresses& t = f.client->addresses();
    bool v6_out = false;
    for (uint32_t i = 0; i < t.excluded_count; ++i) v6_out |= t.excluded[i].address.v6 && t.excluded[i].length == 0;
    CHECK(v6_out && t.excluded_count == 2);
    CHECK(has_log(f.bed.logs, "IPv6 goes around the tunnel") && has_log(f.bed.logs, "allows local network access"));
    CHECK(f.bed.echo(3000));
    f.finish();
  }
  {  // a reconnect asks for the address it had; a session with no time left ends it
    Fixture f;
    (void)f.profile.settings.set(openconnect_keys::kDisableDtls, "1");
    CHECK(f.connect());
    CHECK(f.server.reconnect_address.empty());
    f.server.drop_tcp();
    CHECK(f.bed.run_until([&] { return f.client->statistics().rekeys == 1; }, 15000));
    CHECK(f.server.reconnect_address == "10.99.0.2");
    f.finish();
    Fixture o;
    o.server.session_over = true;
    (void)o.profile.settings.set(openconnect_keys::kDisableDtls, "1");
    CHECK(o.connect());
    o.server.drop_tcp();
    CHECK(o.bed.run_until([&] { return tunnel_finished(o.client->state()); }, 15000));
    CHECK(o.client->state() == TunnelState::Failed && o.client->error() == TunnelError::Authentication);
  }
}

// ---------------------------------------------------------------- server identity

static void test_identity() {
  {  // the profile's CA vouches for the server: nothing asked
    Fixture f;
    (void)f.profile.settings.set(keys::kCaCertificate, StringView(octest::pem_of(f.server.cert).c_str()));
    CHECK(f.connect());
    CHECK(f.bed.secrets.identities.empty());
    f.finish();
  }
  {  // a CA that does not match: TOFU, refused
    Fixture f;
    TestRandom other(9);
    uint8_t k[32];
    const Bytes stranger = octest::make_test_certificate(other, "other.example", k);
    (void)f.profile.settings.set(keys::kCaCertificate, StringView(octest::pem_of(stranger).c_str()));
    f.bed.secrets.trust_identities = false;
    CHECK(!f.connect());
    CHECK(f.client->state() == TunnelState::Failed && f.client->error() == TunnelError::ServerIdentity);
    CHECK(f.bed.secrets.identities.size() == 1);
  }
  {  // pins: sha256 of the certificate, pin-sha256 of the key; a wrong one fails without asking
    Fixture f;
    uint8_t h[32];
    crypto::hash(crypto::HashKind::Sha256, octest::cv(f.server.cert), h);
    (void)f.profile.settings.set(openconnect_keys::kServerCert, StringView(("sha256:" + hex_of(h, 32)).c_str()));
    CHECK(f.connect());
    CHECK(f.bed.secrets.identities.empty());
    f.finish();

    Fixture p;
    ConstByteView spki;
    CHECK(anyconnect::certificate_spki(octest::cv(p.server.cert), &spki));
    crypto::hash(crypto::HashKind::Sha256, spki, h);
    static const char* b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string pin = "pin-sha256:";
    for (int i = 0; i < 32; i += 3) {
      const uint32_t v = uint32_t(h[i]) << 16 | (i + 1 < 32 ? uint32_t(h[i + 1]) << 8 : 0) | (i + 2 < 32 ? h[i + 2] : 0);
      pin += b64[v >> 18];
      pin += b64[(v >> 12) & 63];
      pin += i + 1 < 32 ? b64[(v >> 6) & 63] : '=';
      pin += i + 2 < 32 ? b64[v & 63] : '=';
    }
    (void)p.profile.settings.set(openconnect_keys::kServerCert, StringView(pin.c_str()));
    CHECK(p.connect());
    CHECK(p.bed.secrets.identities.empty());
    p.finish();

    Fixture w;
    h[0] ^= 1;
    (void)w.profile.settings.set(openconnect_keys::kServerCert, StringView(hex_of(h, 32).c_str()));
    CHECK(!w.connect());
    CHECK(w.client->error() == TunnelError::ServerIdentity && w.bed.secrets.identities.empty());

    Fixture bad;
    (void)bad.profile.settings.set(openconnect_keys::kServerCert, "sha256:zz");
    CHECK(!bad.connect());
    CHECK(bad.client->error() == TunnelError::Configuration);
  }
}

// ---------------------------------------------------------------- sign-in failures

static void test_auth_failures() {
  {
    Fixture f;
    f.bed.secrets.secrets["password"] = "wrong";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication);
    CHECK(str(f.client->error_text()).find("Login failed.") != std::string::npos);
  }
  {
    Fixture f;
    f.server.fail_with_401 = true;
    f.bed.secrets.secrets["password"] = "wrong";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication);
  }
  {  // a wrong one-time code
    Fixture f;
    f.bed.secrets.answers["OTP:"] = "000000";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication && str(f.client->error_text()).find("Wrong code.") != std::string::npos);
  }
  {  // the user does not answer the code
    Fixture f;
    f.bed.secrets.answers.clear();
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Cancelled);
  }
  {  // a group the server does not have
    Fixture f;
    (void)f.profile.settings.set(openconnect_keys::kGroup, "Marketing");
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Configuration);
  }
  {  // a single sign-on field without the addresses it needs
    Fixture f;
    f.server.sso = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Protocol);
  }
  {  // the server asks for a certificate; there is none: <client-cert-fail/> and the password form
    Fixture f;
    f.server.ask_cert = true;
    CHECK(f.connect());
    CHECK(f.server.cert_fail_seen >= 1);
    f.finish();
  }
  {  // a client certificate the profile names, with a key that does not belong to it
    Fixture f;
    (void)f.profile.settings.set(keys::kClientCertificate, StringView(read_file("tests/data/openvpn/client-ec.pem").c_str()));
    f.bed.secrets.secrets["private_key"] = read_file("tests/data/openvpn/client-p384.key");
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Configuration);
  }
  {  // an encrypted key and the wrong password for it
    Fixture f;
    (void)f.profile.settings.set(keys::kClientCertificate, StringView(read_file("tests/data/openvpn/client-ec.pem").c_str()));
    f.bed.secrets.secrets["private_key"] = read_file("tests/data/openvpn/client-ec-pkcs8-3des.key");
    f.bed.secrets.secrets["key_password"] = "wrong";
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication);
  }
  {  // the server no longer takes the cookie
    Fixture f;
    f.server.reject_cookie = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication);
    CHECK(str(f.client->error_text()).find("no longer accepts") != std::string::npos);
  }
  {  // an os the protocol does not know
    Fixture f;
    (void)f.profile.settings.set(openconnect_keys::kOs, "beos");
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Configuration);
  }
}

// ---------------------------------------------------------------- DTLS failing, the connection failing

static void test_failures_and_recovery() {
  {  // UDP blocked: CSTP carries everything after the DTLS attempt gives up
    Fixture f;
    f.server.drop_udp = true;
    CHECK(f.connect());
    CHECK(f.bed.echo(10000));   // (CSTP while DTLS is still trying)
    CHECK(f.bed.run_until([&] { return has_log(f.bed.logs, "DTLS: the handshake timed out"); }, 20000));
    CHECK(f.bed.echo(20000) && f.bed.echo(10000, true));
    CHECK(f.server.dtls_packets_in == 0 && f.server.cstp_packets_in > 10);
    f.finish();
  }
  {  // the DTLS server refuses the session: fall back at once
    Fixture f;
    f.server.wrong_dtls_session = true;
    CHECK(f.connect());
    CHECK(f.bed.run_until([&] { return has_log(f.bed.logs, "DTLS: the server refused"); }, 5000));
    CHECK(f.bed.echo(10000));
    f.finish();
    Fixture p(true);
    p.server.dtls_mode = DtlsMode::Psk;
    p.server.wrong_dtls_session = true;
    CHECK(p.connect());
    CHECK(p.bed.run_until([&] { return has_log(p.bed.logs, "DTLS: the server refused"); }, 5000));
    CHECK(p.bed.echo(10000));
    p.finish();
  }
  {  // the TCP connection drops: back with the cookie, no new sign-in
    Fixture f;
    (void)f.profile.settings.set(openconnect_keys::kDisableDtls, "1");
    CHECK(f.connect());
    CHECK(f.bed.echo(5000));
    const int rounds = f.server.auth_rounds;
    f.server.drop_tcp();
    CHECK(f.bed.run_until([&] { return f.client->statistics().rekeys == 1; }, 15000));
    CHECK(f.server.connects == 2);
    CHECK(f.server.auth_rounds == rounds);
    CHECK(f.client->state() == TunnelState::Up && f.client->statistics().rekeys == 1);
    CHECK(f.bed.echo(10000) && f.bed.echo(5000, true));
    f.finish();
  }
  {  // the server dies: DPD notices, reconnecting fails, the tunnel fails with Timeout
    Fixture f;
    f.server.dpd = 2;
    f.server.disconnected = 10;
    CHECK(f.connect());
    CHECK(f.dtls_up());
    f.server.dead = true;
    CHECK(f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 40000));
    CHECK(f.client->state() == TunnelState::Failed && f.client->error() == TunnelError::Timeout);
    CHECK(has_log(f.bed.logs, "dead peer detection"));
  }
  {  // the server says goodbye
    Fixture f;
    CHECK(f.connect());
    f.server.server_disconnect();
    CHECK(f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 5000));
    CHECK(f.client->state() == TunnelState::Closed && has_log(f.bed.logs, "the server disconnected: bye"));
  }
  {  // damaged CSTP from the server: never a crash; the client drops what is not IP and starts again when the framing breaks
    Fixture f;
    (void)f.profile.settings.set(openconnect_keys::kDisableDtls, "1");
    CHECK(f.connect());
    f.server.fuzz_cstp = true;
    f.bed.echo(3000, false, 5000);
    f.server.fuzz_cstp = false;
    f.bed.run_until([&] { return tunnel_finished(f.client->state()); }, 3000);
    CHECK(f.client->state() == TunnelState::Up || f.client->state() == TunnelState::Failed);
  }
  {  // stop before it is up
    Fixture f;
    f.client = make_openconnect_tunnel(f.bed.environment(f.profile), f.hooks);
    CHECK(f.client->start());
    f.client->stop();
    CHECK(f.client->state() == TunnelState::Closed);
  }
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

static void test_parsers() {
  using namespace anyconnect;
  TestAllocator a;
  // the auth form
  VpnBed bed;
  OcServer server(bed);
  const std::string form = server.form("eng", "");
  {
    AuthMessage m(a);
    CHECK(parse_auth_message(StringView(form.c_str()), &m));
    CHECK(str(m.type.view()) == "auth-request" && str(m.auth_id.view()) == "main" && m.fields.count() == 5);
    CHECK(str(m.fields[2]->value.view()) == "corp & co");
    CHECK(m.fields[3]->type == FieldType::Select && m.fields[3]->options.count() == 2 && m.fields[3]->options[0]->selected &&
          str(m.fields[3]->options[1]->label.view()) == "Sales");
    CHECK(str(m.opaque.view()).find("<config-hash>1595829378234</config-hash>") != std::string::npos);
    // the reply escapes and echoes
    (void)m.fields[0]->value.assign("a<b");
    (void)m.fields[1]->value.assign("p&w");
    (void)m.fields[3]->value.assign("eng");
    String reply(a);
    CHECK(build_auth_reply(ClientIdentity{"v9.12", "linux-64"}, m, "", &reply));
    const std::string r = str(reply.view());
    CHECK(r.find("<username>a&lt;b</username>") != std::string::npos && r.find("<password>p&amp;w</password>") != std::string::npos &&
          r.find("<group-select>eng</group-select>") != std::string::npos && r.find("<Login>") == std::string::npos);
    CHECK(r.find("host-scan-token") == std::string::npos);
    // the host scan's token goes last, after <group-select> (openconnect's xmlpost_append_form_opts)
    CHECK(build_auth_reply(ClientIdentity{"v9.12", "linux-64"}, m, "", &reply, "ABC"));
    CHECK(str(reply.view()).find("<group-select>eng</group-select>\n<host-scan-token>ABC</host-scan-token>\n</config-auth>") != std::string::npos);
  }
  fuzz(form, 3000, [&](const std::string& s) {
    AuthMessage m(a);
    if (parse_auth_message(StringView(s.data(), s.size()), &m)) {
      String reply(a);
      (void)build_auth_reply(ClientIdentity{"v", "p"}, m, "", &reply);
      (void)build_form_post(m, "g", &reply);
    }
  });
  // the other forms: SAML, groups that sign in twice, a host scan, the profile manifest, a bare legacy <auth>
  server.sso_token = "T";
  server.double_auth = server.noaaa_group = server.host_scan = true;
  const std::string rich = server.form("dual", "").substr(0, server.form("dual", "").size() - 15) +
                           "<config client=\"vpn\" type=\"private\"><vpn-profile-manifest><vpn rev=\"1.0\"><file type=\"profile\" service-type=\"user\">"
                           "<uri>/CACHE/stc/profiles/corp.xml</uri><hash type=\"sha1\">00</hash></file></vpn></vpn-profile-manifest></config>\n</config-auth>\n";
  {
    AuthMessage m(a);
    CHECK(parse_auth_message(StringView(rich.c_str()), &m));
    CHECK(str(m.sso_login.view()) == "https://idp.example.test/saml?req=1" && str(m.sso_token_cookie.view()) == "acSamlv2Token");
    CHECK(str(m.sso_login_final.view()).find("saml_ac_login.html") != std::string::npos && str(m.sso_browser_mode.view()) == "embedded");
    CHECK(m.host_scan && str(m.host_scan_ticket.view()) == "T1" && str(m.host_scan_wait_uri.view()) == "/+CSCOE+/sdesktop/wait.html");
    CHECK(str(m.profile_uri.view()) == "/CACHE/stc/profiles/corp.xml");
    CHECK(str(m.form_method.view()) == "post" && str(m.form_action.view()) == "/+webvpn+/index.html");
    const FormField* group = nullptr;
    int second = 0;
    for (auto& f : m.fields) {
      if (f->name.view().equals("group_list")) group = f.get();
      second += f->second_auth;
    }
    CHECK(second == 2 && group && group->options.count() == 4);
    if (group && group->options.count() == 4) {
      CHECK(group->options[2]->second_auth && str(group->options[2]->secondary_username.view()) == "bob" && group->options[2]->selected);
      CHECK(group->options[3]->noaaa && !group->options[3]->second_auth);
    }
    (void)m.fields[0]->value.assign("tok");
    String reply(a);
    CHECK(build_auth_reply(ClientIdentity{"v9.12", "win"}, m, "", &reply));
    CHECK(str(reply.view()).find("<sso-token>tok</sso-token>") != std::string::npos);
    CHECK(str(reply.view()).find("<capabilities>\n<auth-method>single-sign-on-v2</auth-method>\n</capabilities>") != std::string::npos);
    m.fields[0]->skipped = true;
    CHECK(build_auth_reply(ClientIdentity{"v9.12", "win", false}, m, "", &reply));
    CHECK(str(reply.view()).find("sso-token") == std::string::npos && str(reply.view()).find("capabilities") == std::string::npos);
  }
  fuzz(rich, 2000, [&](const std::string& s) {
    AuthMessage m(a);
    (void)parse_auth_message(StringView(s.data(), s.size()), &m);
  });
  const std::string legacy = "<?xml version=\"1.0\"?><auth id=\"main\"><message>Hi</message><form method=\"post\" action=\"/x\">"
                             "<input type=\"text\" name=\"username\"/><input type=\"password\" name=\"pass word\"/>"
                             "<select name=\"group_list\"><option>A &amp; B</option></select></form></auth>";
  {
    AuthMessage m(a);
    CHECK(parse_auth_message(StringView(legacy.c_str()), &m) && m.legacy && m.has_auth && m.fields.count() == 3);
    (void)m.fields[0]->value.assign("al ice@x");
    (void)m.fields[1]->value.assign("p=&%");
    (void)m.fields[2]->value.assign("A & B");
    String post(a);
    CHECK(build_form_post(m, "", &post));
    CHECK(str(post.view()) == "username=al+ice%40x&pass+word=p%3D%26%25&group_list=A+%26+B");
    CHECK(build_form_post(m, "C", &post) && str(post.view()).find("&group_list=C") != std::string::npos);
    String b64(a);
    CHECK(append_base64(&b64, StringView("alice:secret").bytes()) && str(b64.view()) == "YWxpY2U6c2VjcmV0");
    b64.clear();
    CHECK(append_base64(&b64, StringView("ab").bytes()) && str(b64.view()) == "YWI=");
  }
  fuzz(legacy, 2000, [&](const std::string& s) {
    AuthMessage m(a);
    String post(a);
    if (parse_auth_message(StringView(s.data(), s.size()), &m)) (void)build_form_post(m, "", &post);
  });
  // HTTP heads and chunked bodies
  const std::string head = "HTTP/1.1 200 OK\r\nContent-Length: 12\r\nSet-Cookie: webvpn=ABC; path=/\r\nConnection: close\r\n\r\n";
  {
    HttpHead h;
    CHECK(find_head_end(StringView(head.c_str())) == head.size());
    CHECK(parse_http_head(StringView(head.c_str()), &h) && h.status == 200 && h.has_length && h.content_length == 12 && h.close);
    StringView v;
    CHECK(set_cookie_value(h.get("set-cookie"), "webvpn", &v) && str(v) == "ABC");
    CHECK(!parse_http_head("SSH-2.0-x\r\n\r\n", &h));
  }
  fuzz(head, 2000, [&](const std::string& s) {
    HttpHead h;
    (void)parse_http_head(StringView(s.data(), s.size()), &h);
  });
  const std::string chunked = "5\r\nhello\r\n7;ext=1\r\n, world\r\n0\r\nX-Trailer: 1\r\n\r\n";
  {
    ByteBuffer out(a);
    uint64_t used = 0;
    CHECK(decode_chunked(StringView(chunked.c_str()).bytes(), &out, 100, &used) == 1 && used == chunked.size());
    CHECK(str(StringView(out.view())) == "hello, world");
    out.clear();
    CHECK(decode_chunked(StringView(chunked.c_str()).bytes(), &out, 5, &used) == -1);
    CHECK(decode_chunked(StringView("ffffffffffffffffff\r\n").bytes(), &out, 1000, &used) == -1);
  }
  fuzz(chunked, 2000, [&](const std::string& s) {
    ByteBuffer out(a);
    uint64_t used = 0;
    const int r = decode_chunked(StringView(s.data(), s.size()).bytes(), &out, 1000, &used);
    CHECK(r != 1 || used <= s.size());
  });
  // CONNECT headers
  {
    CstpParameters p;
    apply_connect_header("X-CSTP-Address", "10.1.2.3", &p, nullptr, nullptr);
    apply_connect_header("X-CSTP-Netmask", "255.255.0.0", &p, nullptr, nullptr);
    apply_connect_header("X-CSTP-Split-Exclude", "192.168.0.0/24", &p, nullptr, nullptr);
    apply_connect_header("X-CSTP-Address-IP6", "2001:db8::5/64", &p, nullptr, nullptr);
    apply_connect_header("x-dtls-session-id", "00112233445566778899AABBCCDDEEFF00112233445566778899aabbccddeeff", &p, nullptr, nullptr);
    apply_connect_header("X-DTLS-Port", "4443", &p, nullptr, nullptr);
    apply_connect_header("X-DTLS-CipherSuite", "AES128-SHA", &p, nullptr, nullptr);
    apply_connect_header("X-CSTP-MTU", "nonsense", &p, nullptr, nullptr);
    finish_connect_parameters(&p);
    CHECK(p.has_ipv4 && p.addresses.ipv4_prefix == 16 && p.has_ipv6 && p.addresses.ipv6_prefix == 64);
    CHECK(p.addresses.default_route && p.addresses.excluded_count == 1 && p.addresses.excluded[0].length == 24);
    CHECK(p.dtls && p.has_session_id && p.dtls_port == 4443 && p.session_id[31] == 0xFF && p.bad_header && p.mtu == 0);
    CstpParameters q;
    apply_connect_header("X-CSTP-Address", "10.1.2.3", &q, nullptr, nullptr);
    apply_connect_header("X-CSTP-Address-IP6", "fd00::2/64", &q, nullptr, nullptr);
    apply_connect_header("X-CSTP-Split-Include", "10.0.0.0/8", &q, nullptr, nullptr);
    finish_connect_parameters(&q);
    CHECK(!q.addresses.default_route && q.addresses.route_count == 2 && q.addresses.routes[1].address.v6 && q.addresses.routes[1].length == 0);
    // compression, the DTLS 1.2 names, local LAN access, client bypass, the session left
    CstpParameters c;
    apply_connect_header("X-CSTP-Address", "10.1.2.3", &c, nullptr, nullptr);
    apply_connect_header("X-CSTP-Content-Encoding", "oc-lz4", &c, nullptr, nullptr);
    apply_connect_header("X-DTLS12-Content-Encoding", "lzs", &c, nullptr, nullptr);
    apply_connect_header("X-DTLS12-MTU", "1300", &c, nullptr, nullptr);
    apply_connect_header("X-CSTP-Split-Exclude", "0.0.0.0/255.255.255.255", &c, nullptr, nullptr);
    apply_connect_header("X-CSTP-Client-Bypass-Protocol", "true", &c, nullptr, nullptr);
    apply_connect_header("X-CSTP-Session-Timeout-Remaining", "3600", &c, nullptr, nullptr);
    apply_connect_header("X-CSTP-Post-Auth-XML", "<config-auth/>", &c, nullptr, nullptr);
    finish_connect_parameters(&c);
    CHECK(c.compression == Compression::Lz4 && c.dtls_compression == Compression::Lzs && c.dtls_mtu == 1300 && !c.unknown_dtls_encoding);
    CHECK(c.local_lan && c.client_bypass && c.addresses.excluded_count == 1 && c.addresses.excluded[0].address.v6 && c.addresses.excluded[0].length == 0);
    CHECK(c.has_session_remaining && c.session_timeout_remaining == 3600 && c.post_auth_xml && !c.bad_header);
    CstpParameters d;
    apply_connect_header("X-CSTP-Content-Encoding", "bzip2", &d, nullptr, nullptr);
    apply_connect_header("X-DTLS-Content-Encoding", "deflate", &d, nullptr, nullptr);
    CHECK(d.unknown_encoding && d.unknown_dtls_encoding && d.compression == Compression::None);
    String accept(a);
    CHECK(append_accept_encoding(&accept, kOfferLzs | kOfferLz4 | kOfferDeflate) && str(accept.view()) == "oc-lz4,lzs,deflate");
    accept.clear();
    CHECK(append_accept_encoding(&accept, kOfferLzs) && str(accept.view()) == "lzs");
  }
  const char* names[] = {"X-CSTP-Address", "X-CSTP-Netmask", "X-CSTP-Address-IP6", "X-CSTP-DNS", "X-CSTP-Split-Include", "X-CSTP-Split-Exclude-IP6",
                         "X-CSTP-Default-Domain", "X-DTLS-Session-ID", "X-DTLS-App-ID", "X-DTLS-Port", "X-CSTP-MTU", "X-DTLS-CipherSuite",
                         "X-CSTP-Split-Exclude", "X-CSTP-Session-Timeout-Remaining", "X-DTLS12-Content-Encoding", "X-CSTP-Content-Encoding"};
  const char* values[] = {"10.99.0.2", "255.255.255.0", "fd99::2/64", "10.99.0.1", "10.0.0.0/255.0.0.0", "fd00::/8", "corp.example",
                          "00112233445566778899AABBCCDDEEFF00112233445566778899aabbccddeeff", "0011", "443", "1400", "AES256-SHA",
                          "0.0.0.0/255.255.255.255", "3600", "oc-lz4", "lzs"};
  for (int i = 0; i < 16; ++i) {
    fuzz(values[i], 300, [&](const std::string& s) {
      CstpParameters p;
      apply_connect_header(names[i], StringView(s.data(), s.size()), &p, nullptr, nullptr);
      finish_connect_parameters(&p);
    });
  }
  // CSTP framing
  {
    uint8_t h[kCstpHeader];
    write_cstp_header(kCstpData, 3, h);
    Bytes stream(h, h + 8);
    stream.insert(stream.end(), {1, 2, 3});
    uint8_t type = 9;
    ConstByteView payload;
    uint64_t total = 0;
    CHECK(read_cstp_packet(octest::cv(stream), &type, &payload, &total) == 1 && type == 0 && payload.size() == 3 && total == 11);
    CHECK(read_cstp_packet(ConstByteView(stream.data(), 10), &type, &payload, &total) == 0);
    stream[0] = 'X';
    CHECK(read_cstp_packet(octest::cv(stream), &type, &payload, &total) == -1);
  }
  // deflate: ours round-trips through media's inflate; the test encoder's cross-packet stream through ours; damage is refused
  {
    CstpDeflate sender(a), receiver(a);
    TestDeflater server_side;
    Bytes last;
    CstpDeflate ours(a);   // (decompresses the sender's stream)
    size_t first_size = 0, last_size = 0;
    for (int i = 0; i < 40; ++i) {
      Bytes packet(200 + i * 30);
      for (size_t k = 0; k < packet.size(); ++k) packet[k] = static_cast<uint8_t>((k % 50) + (i % 3));
      ByteBuffer compressed(a), out(a);
      CHECK(sender.compress(octest::cv(packet), &compressed));
      if (i % 7 == 3) {   // (one not sent after all: the stream must not count it)
        CHECK(sender.compress(octest::cv(packet), &compressed));
      }
      sender.commit(octest::cv(packet), &compressed);
      // the sync flush ends every packet, then the checksum
      CHECK(compressed.size() > 8 && compressed.view()[compressed.size() - 8] == 0 && compressed.view()[compressed.size() - 7] == 0 &&
            compressed.view()[compressed.size() - 6] == 0xFF && compressed.view()[compressed.size() - 5] == 0xFF);
      ByteBuffer plain(a);
      CHECK(ours.decompress(compressed.view(), &plain, 65536));
      CHECK(plain.size() == packet.size() && memcmp(plain.view().data(), packet.data(), packet.size()) == 0);
      if (i == 0) first_size = compressed.size();
      last_size = compressed.size();
      const Bytes theirs = server_side.compress(packet);
      CHECK(receiver.decompress(octest::cv(theirs), &out, 65536));
      CHECK(out.size() == packet.size() && memcmp(out.view().data(), packet.data(), packet.size()) == 0);
      last = theirs;
    }
    CHECK(server_side.cross_matches > 10);
    CHECK(last_size < first_size);   // (a later, longer packet costs less: it reaches back into the ones before)
    {  // the stream deflater alone: a skipped (uncommitted) message, incompressible data stored, matches across messages
      media::StreamDeflater z(a, 12);
      ByteBuffer history(a), msg(a);
      uint32_t seed = 7;
      for (int i = 0; i < 30; ++i) {
        Bytes m(i % 5 == 4 ? 1500 : 100 + i * 11);
        for (size_t k = 0; k < m.size(); ++k) {
          seed = seed * 1103515245 + 12345;
          m[k] = i % 5 == 4 ? static_cast<uint8_t>(seed >> 16) : static_cast<uint8_t>("the quick brown fox "[k % 20]);
        }
        CHECK(z.compress(octest::cv(m), &msg));
        if (i % 6 == 5) continue;   // (never sent)
        z.commit();
        if (i % 5 == 4) CHECK(msg.size() <= m.size() + 10);
        ByteBuffer out(a);
        CHECK(out.append(history.view()));
        const uint64_t h = out.size();
        CHECK(media::inflate_message(msg.view(), &out, 1 << 20, h));   // (no checksum: that is CstpDeflate's)
        CHECK(out.size() - h == m.size() && memcmp(out.view().data() + h, m.data(), m.size()) == 0);
        const uint64_t keep = out.size() < 4096 ? out.size() : 4096;
        history.clear();
        CHECK(history.append(out.view().subview(out.size() - keep)));
      }
      Bytes huge(media::StreamDeflater::kMaxInput + 1);
      CHECK(!z.compress(octest::cv(huge), &msg));
    }
    {  // LZS and LZ4 packets: round trips, short packets left alone, damage refused without a crash
      anyconnect::PacketCompressor pc(a);
      for (anyconnect::Compression kind : {anyconnect::Compression::Lzs, anyconnect::Compression::Lz4}) {
        Bytes packet(1200);
        for (size_t k = 0; k < packet.size(); ++k) packet[k] = static_cast<uint8_t>(k % 37 == 0 ? k : 'a' + k % 7);
        ByteBuffer z(a), back(a);
        CHECK(pc.compress(kind, octest::cv(packet), &z) && z.size() < packet.size());
        CHECK(anyconnect::PacketCompressor::decompress(kind, z.view(), &back, 16384));
        CHECK(back.size() == packet.size() && memcmp(back.view().data(), packet.data(), packet.size()) == 0);
        CHECK(!anyconnect::PacketCompressor::decompress(kind, z.view(), &back, 1000));   // (larger than allowed)
        CHECK(!anyconnect::PacketCompressor::decompress(kind, ConstByteView(), &back, 16384));
        const Bytes small(39, 'x');
        CHECK(!pc.compress(kind, octest::cv(small), &z));
        CHECK(!pc.compress(anyconnect::Compression::Deflate, octest::cv(packet), &z));
        std::string good(z.view().data(), z.view().data() + z.size());
        fuzz(good, 1500, [&](const std::string& f) {
          ByteBuffer o(a);
          if (anyconnect::PacketCompressor::decompress(kind, StringView(f.data(), f.size()).bytes(), &o, 16384)) CHECK(o.size() <= 16384);
        });
      }
    }
    CstpDeflate broken(a);
    ByteBuffer out(a);
    CHECK(!broken.decompress(octest::cv(last), &out, 65536));   // (a stream that starts in the middle: the matches reach into nothing)
    std::string good(last.begin(), last.end());
    fuzz(good, 1000, [&](const std::string& s) {
      CstpDeflate d(a);
      ByteBuffer o(a);
      (void)d.decompress(StringView(s.data(), s.size()).bytes(), &o, 65536);
    });
  }
  // pins
  {
    bool valid = true;
    CHECK(!server_cert_matches("pin-sha256:!!!", octest::cv(server.cert), &valid) && !valid);
    CHECK(!server_cert_matches("sha1:00", octest::cv(server.cert), &valid) && !valid);
    uint8_t h[20];
    crypto::hash(crypto::HashKind::Sha1, octest::cv(server.cert), h);
    std::string colons;
    for (int i = 0; i < 20; ++i) colons += (i ? ":" : "") + hex_of(h + i, 1);
    CHECK(server_cert_matches(StringView(("junk-line-ignored\n" + colons).c_str()), octest::cv(server.cert), &valid) && !valid);
    std::string der(server.cert.begin(), server.cert.end());
    fuzz(der, 500, [&](const std::string& s) {
      ConstByteView spki;
      (void)certificate_spki(StringView(s.data(), s.size()).bytes(), &spki);
    });
  }
}

// ---------------------------------------------------------------- the DTLS client against the test server, and its damage

struct Pipe final : anyconnect::IDtlsTransport {
  std::vector<Bytes> out, app;
  bool send_datagram(ConstByteView d) override {
    out.emplace_back(d.data(), d.data() + d.size());
    return true;
  }
  void deliver(ConstByteView d) override { app.emplace_back(d.data(), d.data() + d.size()); }
};

static void test_dtls_direct() {
  using namespace anyconnect;
  TestAllocator a;
  struct Case {
    DtlsClient::Mode mode;
    uint16_t version, suite;
    bool hello_verify;
  } cases[] = {{DtlsClient::Mode::Resume, 0x0100, 0x002F, false}, {DtlsClient::Mode::Resume, 0x0100, 0x0035, false},
               {DtlsClient::Mode::Resume, 0xFEFD, 0x009C, true},  {DtlsClient::Mode::Resume, 0xFEFD, 0x003D, false},
               {DtlsClient::Mode::Resume, 0xFEFD, 0x003C, false}, {DtlsClient::Mode::Psk, 0xFEFD, 0, true}};
  for (const Case& c : cases) {
    TestRandom cr(5), sr(6);
    Pipe pipe;
    DtlsClient client(cr, pipe, a);
    octest::DtlsServer server(sr);
    server.send_hello_verify = c.hello_verify;
    DtlsClient::Config config;
    config.mode = c.mode;
    config.version = c.version;
    config.suite = c.suite;
    for (int i = 0; i < 48; ++i) config.master_secret[i] = static_cast<uint8_t>(i * 3);
    for (int i = 0; i < 32; ++i) config.session_id[i] = static_cast<uint8_t>(0xA0 + i);
    config.session_id_length = c.mode == DtlsClient::Mode::Psk ? 16 : 32;
    for (int i = 0; i < 32; ++i) config.psk[i] = static_cast<uint8_t>(i);
    if (c.mode == DtlsClient::Mode::Psk) server.configure_psk(config.psk, Bytes(config.session_id, config.session_id + 16));
    else server.configure_resume(c.version, c.suite, config.session_id, config.master_secret);
    CHECK(client.start(config, 0));
    std::vector<Bytes> server_flights;
    uint64_t now = 0;
    for (int round = 0; round < 50 && client.state() == DtlsClient::State::Handshaking; ++round) {
      ++now;
      for (Bytes& d : pipe.out) server.receive(octest::cv(d), now);
      pipe.out.clear();
      for (Bytes& d : server.take_datagrams()) {
        server_flights.push_back(d);
        client.receive(octest::cv(d), now);
      }
    }
    for (Bytes& d : pipe.out) server.receive(octest::cv(d), now);
    pipe.out.clear();
    CHECK(client.state() == DtlsClient::State::Established && server.established());
    // a lost final flight: the server repeats its flight, the client answers again
    if (c.mode == DtlsClient::Mode::Resume && !server_flights.empty()) {
      client.receive(octest::cv(server_flights.back()), now);
      CHECK(pipe.out.size() == 1);
      pipe.out.clear();
    }
    // data both ways; replays and flipped bits dropped
    const Bytes hello = {0, 'h', 'i'};
    CHECK(client.send_application(octest::cv(hello)));
    CHECK(pipe.out.size() == 1);
    server.receive(octest::cv(pipe.out[0]), now);
    auto got = server.take_application();
    CHECK(got.size() == 1 && got[0] == hello);
    server.receive(octest::cv(pipe.out[0]), now);   // replayed
    CHECK(server.take_application().empty());
    pipe.out.clear();
    server.send_application(octest::cv(hello));
    std::vector<Bytes> dg = server.take_datagrams();
    CHECK(dg.size() == 1);
    Bytes flipped = dg[0];
    flipped[flipped.size() - 3] ^= 4;
    client.receive(octest::cv(flipped), now);
    CHECK(pipe.app.empty() && client.records_dropped() >= 1);
    const uint64_t replays = client.replays_dropped();
    client.receive(octest::cv(dg[0]), now);
    client.receive(octest::cv(dg[0]), now);
    CHECK(pipe.app.size() == 1 && pipe.app[0] == hello && client.replays_dropped() == replays + 1);
    // fuzz: damaged server datagrams of every kind never crash
    for (int i = 0; i < 400; ++i) {
      Bytes d = server_flights.empty() ? dg[0] : server_flights[rnd() % server_flights.size()];
      if (rnd() & 1) d.resize(rnd() % (d.size() + 1));
      else if (!d.empty()) d[rnd() % d.size()] ^= static_cast<uint8_t>(1u << (rnd() % 8));
      client.receive(octest::cv(d), now);
    }
    client.close();
    CHECK(client.state() == DtlsClient::State::Closed);
  }
  // a fresh handshake under fuzz: never a crash, never Established on garbage
  for (int i = 0; i < 300; ++i) {
    TestRandom cr(11), sr(12);
    Pipe pipe;
    DtlsClient client(cr, pipe, a);
    octest::DtlsServer server(sr);
    DtlsClient::Config config;
    config.version = 0x0100;
    config.suite = 0x002F;
    config.session_id_length = 32;
    server.configure_resume(0x0100, 0x002F, config.session_id, config.master_secret);
    CHECK(client.start(config, 0));
    server.receive(octest::cv(pipe.out[0]), 1);
    for (Bytes d : server.take_datagrams()) {
      if (rnd() & 1) d.resize(rnd() % (d.size() + 1));
      else d[rnd() % d.size()] ^= static_cast<uint8_t>(1u << (rnd() % 8));
      client.receive(octest::cv(d), 1);
    }
    // (damage to fields nothing checks, such as a record's sequence number, still gives a working session: then both ends agree)
    if (client.state() == DtlsClient::State::Established) {
      for (Bytes& d : pipe.out) server.receive(octest::cv(d), 2);
      pipe.out.clear();
      CHECK(server.established());
      const Bytes ping = {0, 1, 2, 3};
      CHECK(client.send_application(octest::cv(ping)));
      for (Bytes& d : pipe.out) server.receive(octest::cv(d), 2);
      auto got = server.take_application();
      CHECK(got.size() == 1 && got[0] == ping);
    }
  }
  // bad configurations
  {
    TestRandom cr(1);
    Pipe pipe;
    DtlsClient client(cr, pipe, a);
    DtlsClient::Config config;
    config.version = 0x0100;
    config.suite = 0x009D;   // (GCM is not in DTLS 0.9)
    CHECK(!client.start(config, 0) && client.state() == DtlsClient::State::Failed);
  }
  CHECK(find_dtls_suite("aes256-gcm-sha384") && find_dtls_suite("AES256-GCM-SHA384")->id == 0x009D && !find_dtls_suite("RC4-MD5"));
}

// ---------------------------------------------------------------- client certificates

static void test_client_certificate() {
  const std::string cert = read_file("tests/data/openvpn/client-ec.pem");
  CHECK(!cert.empty());
  // The server asks at the TLS layer and in the sign-in form: the certificate (with a CertificateVerify the server checks) satisfies it
  for (const char* key_file : {"tests/data/openvpn/client-ec.key", "tests/data/openvpn/client-ec-pkcs8-3des.key"}) {
    Fixture f;
    f.server.tls_request_cert = true;
    f.server.ask_cert = true;
    (void)f.profile.settings.set(keys::kClientCertificate, StringView(cert.c_str()));
    f.bed.secrets.secrets["private_key"] = read_file(key_file);
    f.bed.secrets.secrets["key_password"] = "hunter2";
    CHECK(f.connect());
    if (f.client->state() != TunnelState::Up) continue;
    CHECK(!f.server.client_cert_seen.empty());
    CHECK(f.server.cert_fail_seen == 0);
    CHECK(f.bed.echo(10000));
    f.finish();
  }
  {  // the TLS layer asks, the profile has no certificate: an empty Certificate, and the password sign-in
    Fixture f;
    f.server.tls_request_cert = true;
    CHECK(f.connect());
    CHECK(f.server.client_cert_seen.empty());
    if (f.client->state() == TunnelState::Up) f.finish();
  }
}

// ---------------------------------------------------------------- the Cisco Secure Desktop host scan

// What the client computer has, for the host scan: a few files, registry entries and programs, and its adapters.
struct FakeEndpoint final : IEndpointInfo {
  std::map<std::string, EndpointFile> files;
  std::map<std::string, std::pair<EndpointRegistry::Kind, std::string>> registry_entries;
  std::vector<std::string> processes;
  std::vector<hardware::MacAddress> macs{hardware::MacAddress{{0x02, 0x52, 0x54, 0x00, 0x12, 0xAB}}};
  std::vector<std::string> asked;
  bool broken = false;   // nothing can be checked
  StringView system_name() const override { return kEndpointSystemName; }
  StringView architecture() const override { return kEndpointArchitecture; }
  StringView host_name() const override { return kEndpointHostName; }
  uint32_t mac_addresses(ArrayView<hardware::MacAddress> out) const override {
    uint32_t n = 0;
    for (const auto& m : macs)
      if (n < out.size()) out[n++] = m;
    return n;
  }
  bool file(StringView path, EndpointFile* out) override {
    asked.push_back("file:" + str(path));
    *out = EndpointFile();
    if (broken) return false;
    auto it = files.find(str(path));
    if (it != files.end()) *out = it->second;
    return true;
  }
  bool registry(StringView path, EndpointRegistry* out) override {
    asked.push_back("registry:" + str(path));
    out->kind = EndpointRegistry::Kind::Missing;
    out->text.clear();
    if (broken) return false;
    auto it = registry_entries.find(str(path));
    if (it == registry_entries.end()) return true;
    out->kind = it->second.first;
    if (out->kind == EndpointRegistry::Kind::Number) out->number = std::stoull(it->second.second);
    else (void)out->text.assign(StringView(it->second.second.c_str()));
    return true;
  }
  bool process(StringView name, bool* running) override {
    asked.push_back("process:" + str(name));
    *running = false;
    if (broken) return false;
    for (const auto& p : processes) *running |= strcasecmp(p.c_str(), str(name).c_str()) == 0;
    return true;
  }
};

static bool has(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

static void test_host_scan() {
  {  // the newer sign-in (<host-scan> with a token and a ticket): token.xml, data.xml, the report, the wait page twice, its redirect,
     // then the sign-in again with the cookie and the token in each auth-reply (the host-scan elements that keep coming ignored)
    Fixture f;
    FakeEndpoint e;
    EndpointFile notepad;
    notepad.exists = true;
    notepad.size = 1234;
    notepad.modified = 1700000000;
    notepad.has_crc32 = true;
    notepad.crc32 = 0x1234ABCD;
    e.files["C:\\Windows\\System32\\notepad.exe"] = notepad;
    f.bed.endpoint = &e;
    f.server.host_scan = true;
    f.server.otp_for_sales = false;
    CHECK(f.connect());
    const std::vector<std::string> want = {"GET /+CSCOE+/sdesktop/token.xml?ticket=T1&stub=0", "GET /CACHE/sdesktop/data.xml",
                                           "POST /+CSCOE+/sdesktop/scan.xml?reusebrowser=1", "GET /+CSCOE+/sdesktop/wait.html",
                                           "GET /+CSCOE+/sdesktop/wait.html", "GET /+CSCOE+/sdesktop/wait.html"};
    CHECK(f.server.scan_requests == want);
    const std::string& r = f.server.scan_report;
    // (scan.xml gets token.xml's token, the wait page and the sign-in the sign-in's; no cookie from before the scan goes along)
    CHECK(f.server.scan_content_type == "text/xml" && f.server.scan_cookie_seen == "sdesktop=RTOK");
    CHECK(f.server.scan_wait_cookie_seen == "sdesktop=TOK" && f.server.scan_token_echoed >= 1);
    CHECK(has(r, "endpoint.os.version=\"TheoryCraftOS\";\n") && has(r, "endpoint.os.architecture=\"") && has(r, "endpoint.device.hostname=\"tcos\";\n"));
    CHECK(has(r, "endpoint.device.protection=\"none\";\n") && has(r, "endpoint.device.MAC[\"0252.5400.12AB\"]=\"true\";\n"));
    CHECK(has(r, "endpoint.file[\"10001\"]={};\nendpoint.file[\"10001\"].path=\"C:\\Windows\\System32\\notepad.exe\";\n"
                 "endpoint.file[\"10001\"].name=\"notepad.exe\";\nendpoint.file[\"10001\"].exists=\"true\";\n"));
    CHECK(has(r, "endpoint.file[\"10001\"].timestamp=\"1700000000\";\n") && has(r, "endpoint.file[\"10001\"].crc32=\"0x1234abcd\";\n"));
    CHECK(has(r, "endpoint.file[\"10002\"].exists=\"false\";\n") && !has(r, "endpoint.file[\"10002\"].timestamp"));
    CHECK(has(r, "endpoint.registry[\"10003\"]={};\nendpoint.registry[\"10003\"].exists=\"false\";\n") && !has(r, "registry[\"10003\"].path"));
    CHECK(has(r, "endpoint.process[\"10004\"].name=\"vpnagent.exe\";\nendpoint.process[\"10004\"].exists=\"false\";\n"));
    // nothing claimed that is not there: no security products, ports or scanner versions; the unknown and malformed checks unanswered
    CHECK(!has(r, "endpoint.fw") && !has(r, "endpoint.av") && !has(r, "endpoint.as") && !has(r, "port") && !has(r, "protection_version"));
    CHECK(!has(r, "10005") && !has(r, "10006"));
    CHECK(has_log(f.bed.logs, "host scan report: TheoryCraftOS") && has_log(f.bed.logs, "(1 present)") && has_log(f.bed.logs, "2 checks not answered"));
    CHECK(has_log(f.bed.logs, "host scan done"));
    CHECK(e.asked.size() == 4);
    CHECK(f.bed.echo(5000));
    f.finish();
  }
  {  // only a ticket: traded for the token at token.xml first; the registry and the program are there
    Fixture f;
    FakeEndpoint e;
    e.registry_entries["HKEY_LOCAL_MACHINE\\SOFTWARE\\Corp\\Agent\\Version"] = {EndpointRegistry::Kind::Number, "7"};
    e.processes = {"VPNAGENT.EXE"};
    f.bed.endpoint = &e;
    f.server.host_scan = f.server.scan_ticket_only = true;
    f.server.otp_for_sales = false;
    f.server.scan_wait_pages = 0;
    CHECK(f.connect());
    CHECK(!f.server.scan_requests.empty() && f.server.scan_requests[0] == "GET /+CSCOE+/sdesktop/token.xml?ticket=T1&stub=0");
    const std::string& r = f.server.scan_report;
    CHECK(has(r, "endpoint.registry[\"10003\"].exists=\"true\";\nendpoint.registry[\"10003\"].type=\"dword\";\nendpoint.registry[\"10003\"].value=\"7\";\n"));
    CHECK(has(r, "endpoint.process[\"10004\"].exists=\"true\";\n"));
    f.finish();
  }
  {  // the legacy <csd> elements: this end's <csdLinux> (an https:// wait address on the server), not <csdMac>; MAC addresses left out
    Fixture f;
    FakeEndpoint e;
    f.bed.endpoint = &e;
    f.server.host_scan = f.server.scan_legacy = true;
    f.server.otp_for_sales = false;
    (void)f.profile.settings.set(openconnect_keys::kHostScanMac, "0");
    CHECK(f.connect());
    CHECK(f.server.scan_requests.size() >= 4 && f.server.scan_requests[3] == "GET /+CSCOE+/sdesktop/wait.html");
    CHECK(!has(f.server.scan_report, "device.MAC") && has(f.server.scan_report, "endpoint.os.version"));
    f.finish();
  }
  {  // no data.xml: the system alone is reported
    Fixture f;
    FakeEndpoint e;
    f.bed.endpoint = &e;
    f.server.host_scan = f.server.scan_no_data = true;
    f.server.otp_for_sales = false;
    CHECK(f.connect());
    CHECK(has(f.server.scan_report, "endpoint.os.version") && !has(f.server.scan_report, "endpoint.file") && e.asked.empty());
    CHECK(has_log(f.bed.logs, "no host scan list"));
    f.finish();
  }
  {  // the profile turns the scan off, or nothing can say what the computer has: Unsupported, saying which
    Fixture f;
    FakeEndpoint e;
    f.bed.endpoint = &e;
    f.server.host_scan = true;
    (void)f.profile.settings.set(openconnect_keys::kHostScan, "0");
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Unsupported && has(str(f.client->error_text()), "csd = 0") && f.server.scan_requests.empty());
    Fixture n;
    n.server.host_scan = true;
    CHECK(!n.connect());
    CHECK(n.client->error() == TunnelError::Unsupported && has(str(n.client->error_text()), "host scan"));
  }
  {  // the server refuses the report (TOKEN_INVALID)
    Fixture f;
    FakeEndpoint e;
    f.bed.endpoint = &e;
    f.server.host_scan = f.server.scan_reject_report = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication && has(str(f.client->error_text()), "TOKEN_INVALID"));
  }
  {  // the policy keeps out a computer without notepad.exe: the server's own message
    Fixture f;
    FakeEndpoint e;
    f.bed.endpoint = &e;
    f.server.host_scan = f.server.scan_require_notepad = true;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Authentication && has(str(f.client->error_text()), "Login denied, unauthorized connection mechanism"));
    CHECK(has(f.server.scan_report, "endpoint.file[\"10001\"].exists=\"false\";"));
  }
  {  // the wait ends with an empty page or an XML document: signed in; a page that is neither: refused as openconnect does
    for (auto end : {OcServer::WaitEnd::Empty, OcServer::WaitEnd::Xml}) {
      Fixture f;
      FakeEndpoint e;
      f.bed.endpoint = &e;
      f.server.host_scan = true;
      f.server.otp_for_sales = false;
      f.server.scan_wait_pages = 1;
      f.server.scan_wait_end = end;
      CHECK(f.connect());
      int reports = 0;
      for (const auto& q : f.server.scan_requests) reports += q.rfind("POST", 0) == 0;
      CHECK(reports == 1 && f.server.scan_token_echoed >= 1);
      f.finish();
    }
    Fixture f;
    FakeEndpoint e;
    f.bed.endpoint = &e;
    f.server.host_scan = true;
    f.server.scan_wait_pages = 0;
    f.server.scan_wait_end = OcServer::WaitEnd::Unknown;
    CHECK(!f.connect());
    CHECK(f.client->error() == TunnelError::Protocol && has(str(f.client->error_text()), "neither XML nor a page that refreshes itself"));
  }
  {  // checks that cannot be made are left out of the report, never answered with a guess
    Fixture f;
    FakeEndpoint e;
    e.broken = true;
    f.bed.endpoint = &e;
    f.server.host_scan = true;
    f.server.otp_for_sales = false;
    CHECK(f.connect());
    CHECK(!has(f.server.scan_report, "endpoint.file") && !has(f.server.scan_report, "endpoint.registry") && !has(f.server.scan_report, "endpoint.process"));
    CHECK(has_log(f.bed.logs, "6 checks not answered"));
    f.finish();
  }
}

// The host scan's documents and report: what they say, and truncated or bit-flipped input.
static void test_host_scan_parsers() {
  using namespace anyconnect;
  TestAllocator a;
  const std::string data =
      "<?xml version=\"1.0\"?>\n<data><ignored/><hostscan>\n<field name=\"a\" value=\"'File','1','C:\\a.txt'\"/>\n"
      "<field name=\"b\" value=\" 'Registry' , '2' , 'HKLM\\SOFTWARE\\It''s' \"/>\n<field name=\"c\" value=\"'Process','3','x.exe','extra'\"/>\n"
      "<field name=\"d\" value=\"'Antivirus','4','Any'\"/>\n<field name=\"e\" value=\"'File','5'\"/>\n<field name=\"f\" value=\"File,6,x\"/>\n"
      "<field name=\"g\"/>\n<field name=\"h\" value=\"'File','','x'\"/>\n<field name=\"i\" value=\"'File','7','x',\"/>\n"
      "<field name=\"j\" value=\"'File','8','x\"/>\n<field name=\"k\" value=\"'Process','9','a&amp;b'\"/>\n</hostscan></data>\n";
  {
    HostScanData d(a);
    CHECK(parse_host_scan_data(StringView(data.c_str()), &d));
    CHECK(d.checks.count() == 5 && d.malformed == 6 && d.dropped == 0);
    if (d.checks.count() == 5) {
      CHECK(d.checks[0]->kind == HostScanCheck::Kind::File && str(d.checks[0]->id.view()) == "1" && str(d.checks[0]->value.view()) == "C:\\a.txt");
      CHECK(d.checks[1]->kind == HostScanCheck::Kind::Registry && str(d.checks[1]->value.view()) == "HKLM\\SOFTWARE\\It's");
      CHECK(d.checks[2]->kind == HostScanCheck::Kind::Process && str(d.checks[2]->value.view()) == "x.exe");
      CHECK(d.checks[3]->kind == HostScanCheck::Kind::Other);
      CHECK(str(d.checks[4]->value.view()) == "a&b");
    }
    HostScanData none(a);
    CHECK(!parse_host_scan_data("<html><body>no</body></html>", &none) && !parse_host_scan_data("", &none));
    CHECK(parse_host_scan_data("<data/>", &none) && none.checks.count() == 0);
  }
  {  // a value that cannot be written between the report's quotes is not answered
    HostScanData d(a);
    CHECK(parse_host_scan_data("<data><hostscan><field value=\"'File','1','C:\\&quot;x'\"/><field value=\"'File','2&#10;','C:\\y'\"/>"
                               "<field value=\"'Process','3','ok.exe'\"/></hostscan></data>",
                               &d));
    FakeEndpoint e;
    e.macs.clear();
    String report(a);
    HostScanReportStats stats;
    CHECK(build_host_scan_report(e, d, HostScanReportOptions(), &report, &stats));
    CHECK(stats.unanswered == 2 && stats.processes == 1 && e.asked.size() == 1);
    CHECK(!has(str(report.view()), "endpoint.file") && has(str(report.view()), "endpoint.process[\"3\"]"));
  }
  {  // lastmodified needs a clock; a file without a time has neither
    HostScanData d(a);
    CHECK(parse_host_scan_data("<data><hostscan><field value=\"'File','1','/a'\"/><field value=\"'File','2','/b'\"/></hostscan></data>", &d));
    FakeEndpoint e;
    EndpointFile timed;
    timed.exists = true;
    timed.modified = 1000;
    e.files["/a"] = timed;
    EndpointFile untimed;
    untimed.exists = true;
    e.files["/b"] = untimed;
    HostScanReportOptions o;
    o.now = 1600;
    String report(a);
    HostScanReportStats stats;
    CHECK(build_host_scan_report(e, d, o, &report, &stats));
    const std::string r = str(report.view());
    CHECK(has(r, "endpoint.file[\"1\"].lastmodified=\"600\";\nendpoint.file[\"1\"].timestamp=\"1000\";\n"));
    CHECK(!has(r, "endpoint.file[\"2\"].lastmodified") && !has(r, "endpoint.file[\"2\"].timestamp") && stats.present == 2);
  }
  {  // token.xml and scan.xml's answers, the wait page
    String t(a);
    CHECK(parse_host_scan_token("<?xml version=\"1.0\"?><hostscan><token> ABC123 </token></hostscan>", &t) && str(t.view()) == "ABC123");
    CHECK(!parse_host_scan_token("<hostscan><token>a b</token></hostscan>", &t) && !parse_host_scan_token("<hostscan/>", &t) &&
          !parse_host_scan_token("<html/>", &t) && !parse_host_scan_token("<hostscan><token>x;y</token></hostscan>", &t));
    String st(a);
    CHECK(parse_host_scan_status("<hostscan><status>TOKEN_SUCCESS</status></hostscan>", &st) == 1);
    CHECK(parse_host_scan_status("<hostscan><status>TOKEN_INVALID</status></hostscan>", &st) == 0 && str(st.view()) == "TOKEN_INVALID");
    CHECK(parse_host_scan_status("<hostscan/>", &st) == -1 && parse_host_scan_status("not xml", &st) == -1);
    CHECK(host_scan_wait_answer("<html><META HTTP-EQUIV=\"Refresh\" content=\"1\"></html>") == HostScanWait::Refresh);
    CHECK(host_scan_wait_answer("<?xml version=\"1.0\"?><hostscan/>") == HostScanWait::Done && host_scan_wait_answer("") == HostScanWait::Done &&
          host_scan_wait_answer(" \r\n") == HostScanWait::Done);
    // (as openconnect: only the double-quoted form refreshes, and only a body that starts with <?xml is XML)
    CHECK(host_scan_wait_answer("<html>done</html>") == HostScanWait::Unknown && host_scan_wait_answer("<meta http-equiv=refresh>") == HostScanWait::Unknown &&
          host_scan_wait_answer(" <?xml version=\"1.0\"?><a/>") == HostScanWait::Unknown);
  }
  {  // the legacy <csd> elements, for each platform
    VpnBed bed;
    OcServer server(bed);
    server.host_scan = server.scan_legacy = true;
    const std::string legacy = server.form("eng", "");
    AuthMessage linux_m(a), win_m(a), mac_m(a);
    CHECK(parse_auth_message(StringView(legacy.c_str()), &linux_m) && linux_m.host_scan && linux_m.host_scan_legacy);
    CHECK(str(linux_m.host_scan_token.view()) == "TOK" && str(linux_m.host_scan_ticket.view()) == "T1");
    CHECK(str(linux_m.host_scan_wait_uri.view()) == "https://vpn.example.test/+CSCOE+/sdesktop/wait.html");
    CHECK(parse_auth_message(StringView(legacy.c_str()), &mac_m, "mac-intel") && mac_m.host_scan && str(mac_m.host_scan_wait_uri.view()) == "/+CSCOE+/mac-wait.html");
    CHECK(parse_auth_message(StringView(legacy.c_str()), &win_m, "win") && !win_m.host_scan && str(win_m.host_scan_token.view()) == "TOK");
    fuzz(legacy, 1500, [&](const std::string& s) {
      AuthMessage m(a);
      (void)parse_auth_message(StringView(s.data(), s.size()), &m);
    });
  }
  // truncated and bit-flipped documents: never read outside them; whatever parses makes a report
  FakeEndpoint e;
  fuzz(data, 3000, [&](const std::string& s) {
    HostScanData d(a);
    if (parse_host_scan_data(StringView(s.data(), s.size()), &d)) {
      CHECK(d.checks.count() <= HostScanData::kMaxChecks);
      String report(a);
      HostScanReportStats stats;
      CHECK(build_host_scan_report(e, d, HostScanReportOptions(), &report, &stats));
      for (char c : report.view()) CHECK(c == '\n' || static_cast<uint8_t>(c) >= 0x20);
    }
  });
  e.asked.clear();
  const std::string token = "<?xml version=\"1.0\"?>\n<hostscan><token>ABCDEF0123</token><status>TOKEN_SUCCESS</status></hostscan>\n";
  fuzz(token, 2000, [&](const std::string& s) {
    String t(a), st(a);
    if (parse_host_scan_token(StringView(s.data(), s.size()), &t)) for (char c : t.view()) CHECK(static_cast<uint8_t>(c) > 0x20 && c != ';');
    (void)parse_host_scan_status(StringView(s.data(), s.size()), &st);
    (void)host_scan_wait_answer(StringView(s.data(), s.size()));
  });
  // more checks than a report takes
  std::string many = "<data><hostscan>";
  for (uint32_t i = 0; i < HostScanData::kMaxChecks + 5; ++i) many += "<field value=\"'Process','" + std::to_string(i) + "','p'\"/>";
  many += "</hostscan></data>";
  HostScanData d(a);
  CHECK(parse_host_scan_data(StringView(many.c_str()), &d) && d.checks.count() == HostScanData::kMaxChecks && d.dropped == 5);
}

// SystemEndpointInfo over a file system: Windows paths (any case, %variables%), POSIX paths, the registry and the programs through hooks.
static bool fake_key_exists(void*, EndpointRegistryRoot root, StringView key) {
  return root == EndpointRegistryRoot::LocalMachine && key.equals_ignore_case("SOFTWARE\\Corp");
}
static bool fake_value(void*, EndpointRegistryRoot root, StringView key, StringView name, uint32_t* type, ByteBuffer* data) {
  if (root != EndpointRegistryRoot::LocalMachine || !key.equals_ignore_case("SOFTWARE\\Corp")) return false;
  if (name.equals("Level")) {
    *type = 4;
    const uint8_t v[4] = {42, 0, 0, 0};
    return data->append(ConstByteView(v, 4));
  }
  if (name.equals("Name")) {
    *type = 1;
    const uint8_t v[] = {'A', 0, 'b', 0, 0, 0};
    return data->append(ConstByteView(v, sizeof v));
  }
  if (name.equals("Blob")) {
    *type = 3;
    return true;
  }
  return false;
}
static bool fake_running(void*, StringView name) { return name.equals_ignore_case("explorer.exe"); }

static void test_system_endpoint() {
  TestAllocator a;
  filesystem::RamFileSystem fs(a);
  for (const char* d : {"/Windows", "/Windows/Windows", "/Windows/Windows/System32", "/Windows/Program Files", "/Linux", "/Linux/etc", "/Linux/root"})
    CHECK(fs.create_directory(d) == filesystem::Status::Ok);
  auto write = [&](const char* path, const std::string& text) {
    UniquePointer<filesystem::IFile> file;
    CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok && file);
    uint64_t n = 0;
    if (file) CHECK(file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()), &n) == filesystem::Status::Ok && n == text.size());
  };
  write("/Windows/Windows/System32/NOTEPAD.EXE", "123456789");
  write("/Linux/etc/hosts", "127.0.0.1 localhost\n");
  const StringView environment[] = {"SystemRoot=C:\\Windows", "ProgramFiles=C:\\Program Files"};
  EndpointHooks hooks;
  hooks.registry_key_exists = fake_key_exists;
  hooks.registry_value = fake_value;
  hooks.process_running = fake_running;
  SystemEndpointInfo info(a, &fs, nullptr, ArrayView<const StringView>(environment, 2), hooks);
  EndpointFile f;
  CHECK(info.file("C:\\Windows\\System32\\notepad.exe", &f) && f.exists && f.size == 9 && f.has_crc32 && f.crc32 == 0xCBF43926u);
  CHECK(info.file("%SystemRoot%\\system32\\Notepad.exe", &f) && f.exists);
  CHECK(info.file("c:/windows/system32/notepad.exe", &f) && f.exists);
  CHECK(info.file("/etc/hosts", &f) && f.exists && f.size == 20);
  CHECK(info.file("/ETC/HOSTS", &f) && !f.exists);                       // (Linux names keep their case)
  CHECK(info.file("D:\\Windows\\System32\\notepad.exe", &f) && !f.exists); // (no D: drive)
  CHECK(info.file("%NoSuchVariable%\\notepad.exe", &f) && !f.exists);
  CHECK(info.file("C:\\Windows\\..\\..\\Linux\\etc\\hosts", &f) && !f.exists);
  CHECK(info.file("\\\\server\\share\\x", &f) && !f.exists && info.file("relative.txt", &f) && !f.exists);
  CHECK(info.file("C:\\Windows\\System32", &f) && !f.exists);              // (a folder is not the file asked about)
  CHECK(info.file("%ProgramFiles%\\Corp\\agent.exe", &f) && !f.exists);
  CHECK(info.mac_addresses(ArrayView<hardware::MacAddress>()) == 0);
  EndpointRegistry r(a);
  CHECK(info.registry("HKEY_LOCAL_MACHINE\\SOFTWARE\\Corp", &r) && r.kind == EndpointRegistry::Kind::Key);
  CHECK(info.registry("HKLM\\SOFTWARE\\Corp\\Level", &r) && r.kind == EndpointRegistry::Kind::Number && r.number == 42);
  CHECK(info.registry("HKLM\\SOFTWARE\\Corp\\Name", &r) && r.kind == EndpointRegistry::Kind::Text && str(r.text.view()) == "Ab");
  CHECK(info.registry("HKLM\\SOFTWARE\\Corp\\Blob", &r) && r.kind == EndpointRegistry::Kind::Other);
  CHECK(info.registry("HKLM\\SOFTWARE\\Corp\\Missing", &r) && r.kind == EndpointRegistry::Kind::Missing);
  CHECK(info.registry("HKCU\\SOFTWARE\\Corp", &r) && r.kind == EndpointRegistry::Kind::Missing);
  CHECK(info.registry("HKEY_NOWHERE\\x", &r) && r.kind == EndpointRegistry::Kind::Missing);
  bool running = false;
  CHECK(info.process("EXPLORER.EXE", &running) && running && info.process("vpnagent.exe", &running) && !running);
  // without the kernel's hooks or a file system nothing can be said
  SystemEndpointInfo bare(a, nullptr, nullptr, ArrayView<const StringView>(), EndpointHooks());
  CHECK(!bare.file("C:\\x", &f) && !bare.registry("HKLM\\x", &r) && !bare.process("x", &running));
  // the path mapping alone, fuzzed
  String out(a);
  bool found = false;
  CHECK(endpoint_system_path("C:\\Program Files\\A", ArrayView<const StringView>(), &out, &found) && found && str(out.view()) == "/Windows/Program Files/A");
  CHECK(endpoint_system_path("~/.ssh/config", ArrayView<const StringView>(), &out, &found) && found && str(out.view()) == "/Linux/root/.ssh/config");
  CHECK(endpoint_system_path("C:", ArrayView<const StringView>(), &out, &found) && found && str(out.view()) == "/Windows");
  CHECK(endpoint_system_path("C:foo", ArrayView<const StringView>(), &out, &found) && !found);
  fuzz("%SystemRoot%\\System32\\..\\x/./y", 2000, [&](const std::string& s) {
    if (endpoint_system_path(StringView(s.data(), s.size()), ArrayView<const StringView>(environment, 2), &out, &found) && found) {
      CHECK(out.view().starts_with("/Windows") || out.view().starts_with("/Linux"));
      CHECK(!out.view().contains("/../") && !out.view().ends_with("/.."));
    }
  });
}

int main(int argc, char** argv) {
  // (a test name as the argument runs that one alone)
  const struct {
    const char* name;
    void (*run)();
  } tests[] = {{"parsers", test_parsers},         {"dtls", test_dtls_direct},          {"legacy09", test_full_legacy09},
               {"dtls12", test_dtls12_resume},    {"psk", test_psk_and_deflate},       {"identity", test_identity},
               {"auth", test_auth_failures},      {"failures", test_failures_and_recovery},
               {"certificate", test_client_certificate}, {"stateless", test_stateless_compression}, {"forms", test_sign_in_forms},
               {"sso", test_single_sign_on},      {"options", test_connect_options},   {"hostscan", test_host_scan},
               {"hostscanparsers", test_host_scan_parsers}, {"endpoint", test_system_endpoint}};
  for (const auto& t : tests)
    if (argc < 2 || strcmp(argv[1], t.name) == 0) t.run();
  if (g_failures) {
    std::fprintf(stderr, "VpnOpenConnectTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnOpenConnectTest: all passed\n");
  return 0;
}
