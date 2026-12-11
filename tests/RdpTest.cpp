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

// The RDP client (RdpSession) against a server written here from MS-RDPBCGR, MS-RDPELE and MS-RDPECLIP: X.224 negotiation, TLS 1.3 (the
// test TLS server), CredSSP with NTLM (CredSspTestServer), MCS and GCC, the Client Info PDU, licensing (the "valid client" error alert, and
// the whole exchange with an RSA key and a proprietary certificate), the capability exchange and finalization, a Deactivate All and the
// reactivation at a new size, fast-path and slow-path bitmap updates (uncompressed and interleaved), pointers and the pointer cache, the bell,
// the clipboard both ways, every kind of input (fast path) and the slow-path Refresh Rect and Suppress Output, and the server's error info
// at the end. Then the server's messages truncated and with bits flipped, one at a time: the client must end the session cleanly.
//
// Standard RDP Security (MS-RDPBCGR 5.3) the way the server sees it, written here from the specification and not with RdpSecurity: the
// server's proprietary certificate or X.509 chain, the client random decrypted with the server's private key, the session keys of 40, 56
// and 128-bit RC4 and of FIPS, every client PDU's MAC checked (the salted MAC once the capabilities say so), the key updates after 4096
// packets both ways, the fast path encrypted both ways. Server redirection (2.2.13) in both forms with the routing token, the cluster data,
// the credentials, the target's certificate, RDSTLS, LB_NOREDIRECT and the TsvUrl, and the loop limit. Automatic reconnection (5.5): the
// cookie, the client's answer to it checked with HMAC-MD5, the backoff, the Auto-Reconnect Status PDU.
#include "RdpBulkReference.hpp"
#include "RdpRfxReference.hpp"
#include <algorithm>
#include <memory>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "CredSspTestServer.hpp"
#include "FakeNet.hpp"
using namespace network;   // (VpnTlsServer.hpp names ITcpSocket unqualified)
#include "VpnTlsServer.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Rc4.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"
#include "Network/RemoteDesktop/Rdp/CredSsp.hpp"
#include "Network/RemoteDesktop/Rdp/RdpAutoReconnect.hpp"
#include "Network/RemoteDesktop/Rdp/RdpLicensing.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRail.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRedirection.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSecurity.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSession.hpp"
#include "Network/RemoteDesktop/Rdp/RdpPersistentCache.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"

using namespace network;
using namespace network::remote;
using namespace network::remote::rdp;
using Bytes = std::vector<uint8_t>;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    return aligned_alloc(alignment < 16 ? 16 : alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

struct CounterRandom final : crypto::IRandom {
  uint64_t state = 0x9E3779B97F4A7C15ull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      b = static_cast<uint8_t>(state);
    }
    return true;
  }
};

uint64_t test_time(void*) { return 1800000000; }   // 2027

// --- little helpers ---------------------------------------------------------------------------------------------------------------------

void le16(Bytes& v, uint32_t x) { v.push_back(uint8_t(x)), v.push_back(uint8_t(x >> 8)); }
void le32(Bytes& v, uint32_t x) { le16(v, x & 0xFFFF), le16(v, x >> 16); }
void be16(Bytes& v, uint32_t x) { v.push_back(uint8_t(x >> 8)), v.push_back(uint8_t(x)); }
void add(Bytes& v, const Bytes& more) { v.insert(v.end(), more.begin(), more.end()); }
uint32_t get16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t get32(const uint8_t* p) { return get16(p) | (get16(p + 2) << 16); }
void per_length(Bytes& v, size_t n) {
  if (n < 0x80) v.push_back(uint8_t(n));
  else be16(v, 0x8000 | uint32_t(n));
}
void ber_length(Bytes& v, size_t n) {
  if (n < 0x80) v.push_back(uint8_t(n));
  else if (n < 0x100) v.push_back(0x81), v.push_back(uint8_t(n));
  else v.push_back(0x82), be16(v, uint32_t(n));
}
Bytes utf16(const std::string& s) {
  Bytes v;
  for (char c : s) le16(v, uint8_t(c));
  return v;
}
std::string from_utf16(const uint8_t* p, size_t bytes) {
  std::string s;
  for (size_t i = 0; i + 1 < bytes; i += 2) {
    const uint32_t c = get16(p + i);
    if (!c) break;
    s += char(c);
  }
  return s;
}

Bytes digest(crypto::HashKind kind, const Bytes& v) {
  uint8_t out[64];
  crypto::hash(kind, ConstByteView(v.data(), v.size()), out);
  return Bytes(out, out + (kind == crypto::HashKind::Md5 ? 16 : kind == crypto::HashKind::Sha1 ? 20 : 32));
}
Bytes repeat(uint8_t b, size_t n) { return Bytes(n, b); }
Bytes cat(const Bytes& a, const Bytes& b) {
  Bytes v = a;
  add(v, b);
  return v;
}
std::string base64(const Bytes& v) {
  static const char k[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string s;
  for (size_t i = 0; i < v.size(); i += 3) {
    const uint32_t n = (uint32_t(v[i]) << 16) | (i + 1 < v.size() ? uint32_t(v[i + 1]) << 8 : 0) | (i + 2 < v.size() ? v[i + 2] : 0);
    s += k[n >> 18], s += k[(n >> 12) & 63];
    s += i + 1 < v.size() ? k[(n >> 6) & 63] : '=';
    s += i + 2 < v.size() ? k[n & 63] : '=';
  }
  return s;
}
// DER, for the X.509 certificate of the server's key.
Bytes der(uint8_t tag, const Bytes& content) {
  Bytes v = {tag};
  ber_length(v, content.size());
  add(v, content);
  return v;
}
Bytes der_unsigned(ConstByteView big_endian) {
  Bytes c;
  if (big_endian.size() && (big_endian[0] & 0x80)) c.push_back(0);
  c.insert(c.end(), big_endian.data(), big_endian.data() + big_endian.size());
  return der(0x02, c);
}

// --- Standard RDP Security, the server's end, from MS-RDPBCGR 5.3.5 - 5.3.7 ---------------------------------------------------------------
struct ServerSecurity {
  uint32_t method = 0;
  size_t n = 0;   // key bytes: 8 (40 and 56 bits) or 16
  Bytes mac_key, enc_key, dec_key, enc_initial, dec_initial;
  crypto::Rc4 enc, dec;
  uint32_t enc_uses = 0, dec_uses = 0, enc_total = 0, dec_total = 0;
  int enc_updates = 0, dec_updates = 0;
  // FIPS
  crypto::TripleDes enc_des, dec_des;
  uint8_t enc_iv[8], dec_iv[8];
  Bytes hmac_key;

  bool fips() const { return method == 0x10; }
  static Bytes salted_hash(const Bytes& s, const std::string& i, const Bytes& cr, const Bytes& sr) {
    Bytes inner(i.begin(), i.end());
    add(inner, s), add(inner, cr), add(inner, sr);
    return digest(crypto::HashKind::Md5, cat(s, digest(crypto::HashKind::Sha1, inner)));
  }
  static void salt(Bytes& k, uint32_t method) {
    if (method == 0x01) k[0] = 0xD1, k[1] = 0x26, k[2] = 0x9E;   // 40 bits: 0xD1269E + the last 40 bits of the first 64
    if (method == 0x08) k[0] = 0xD1;                             // 56 bits
  }
  // 5.3.5.2: the 168 bits as 24 groups of 7, each the top bits of a byte (in the bit order of the bytes reversed), with odd parity.
  static Bytes fips_expand(const Bytes& in) {
    auto reverse = [](uint8_t b) {
      uint8_t r = 0;
      for (int i = 0; i < 8; ++i) r = uint8_t(r | (((b >> i) & 1) << (7 - i)));
      return r;
    };
    std::vector<int> bits;
    for (uint8_t b : in) {
      const uint8_t r = reverse(b);
      for (int i = 7; i >= 0; --i) bits.push_back((r >> i) & 1);
    }
    Bytes out;
    for (int i = 0; i < 24; ++i) {
      uint8_t v = 0;
      for (int j = 0; j < 7; ++j) v = uint8_t(v | (bits[size_t(i * 7 + j)] << (7 - j)));
      v = reverse(v);
      int ones = 0;
      for (int j = 1; j < 8; ++j) ones += (v >> j) & 1;
      out.push_back(uint8_t((v & 0xFE) | (ones % 2 == 0 ? 1 : 0)));
    }
    return out;
  }
  void setup(uint32_t m, const Bytes& cr, const Bytes& sr) {
    method = m;
    if (fips()) {
      Bytes et = digest(crypto::HashKind::Sha1, cat(Bytes(cr.end() - 16, cr.end()), Bytes(sr.end() - 16, sr.end())));
      Bytes dt = digest(crypto::HashKind::Sha1, cat(Bytes(cr.begin(), cr.begin() + 16), Bytes(sr.begin(), sr.begin() + 16)));
      hmac_key = digest(crypto::HashKind::Sha1, cat(dt, et));
      et.push_back(et[0]), dt.push_back(dt[0]);
      const Bytes client_encrypt = fips_expand(et), client_decrypt = fips_expand(dt);
      (void)enc_des.set_key(ConstByteView(client_decrypt.data(), 24));   // (what the client decrypts with, the server encrypts with)
      (void)dec_des.set_key(ConstByteView(client_encrypt.data(), 24));
      static const uint8_t kIv[8] = {0x12, 0x34, 0x56, 0x78, 0x90, 0xAB, 0xCD, 0xEF};
      memcpy(enc_iv, kIv, 8), memcpy(dec_iv, kIv, 8);
      return;
    }
    const Bytes pre = cat(Bytes(cr.begin(), cr.begin() + 24), Bytes(sr.begin(), sr.begin() + 24));
    Bytes master, blob;
    for (const char* l : {"A", "BB", "CCC"}) add(master, salted_hash(pre, l, cr, sr));
    for (const char* l : {"X", "YY", "ZZZ"}) add(blob, salted_hash(master, l, cr, sr));
    auto final_hash = [&](size_t at) { return digest(crypto::HashKind::Md5, cat(cat(Bytes(blob.begin() + long(at), blob.begin() + long(at) + 16), cr), sr)); };
    n = m == 0x02 ? 16 : 8;
    const Bytes client_decrypt = final_hash(16), client_encrypt = final_hash(32);
    mac_key.assign(blob.begin(), blob.begin() + long(n));
    enc_key.assign(client_decrypt.begin(), client_decrypt.begin() + long(n));
    dec_key.assign(client_encrypt.begin(), client_encrypt.begin() + long(n));
    salt(mac_key, m), salt(enc_key, m), salt(dec_key, m);
    enc_initial = enc_key, dec_initial = dec_key;
    (void)enc.set_key(ConstByteView(enc_key.data(), n));
    (void)dec.set_key(ConstByteView(dec_key.data(), n));
  }
  // 5.3.6.1 and 5.3.6.1.1.
  static Bytes mac(const Bytes& key, const Bytes& data, const uint32_t* count) {
    Bytes inner = cat(key, repeat(0x36, 40));
    le32(inner, uint32_t(data.size()));
    add(inner, data);
    if (count) le32(inner, *count);
    const Bytes md5 = digest(crypto::HashKind::Md5, cat(cat(key, repeat(0x5C, 48)), digest(crypto::HashKind::Sha1, inner)));
    return Bytes(md5.begin(), md5.begin() + 8);
  }
  // 5.3.7.
  static void update(Bytes& key, const Bytes& initial, uint32_t method) {
    const Bytes sha = digest(crypto::HashKind::Sha1, cat(cat(initial, repeat(0x36, 40)), key));
    Bytes temp = digest(crypto::HashKind::Md5, cat(cat(initial, repeat(0x5C, 48)), sha));
    temp.resize(key.size());
    crypto::Rc4 rc4;
    (void)rc4.set_key(ConstByteView(temp.data(), temp.size()));
    Bytes fresh = temp;
    rc4.apply(ByteView(fresh.data(), fresh.size()));
    salt(fresh, method);
    key = fresh;
  }
  Bytes fips_signature(const Bytes& data, uint32_t count) const {
    Bytes d = data;
    le32(d, count);
    uint8_t out[20];
    crypto::hmac(crypto::HashKind::Sha1, ConstByteView(hmac_key.data(), hmac_key.size()), ConstByteView(d.data(), d.size()), out);
    return Bytes(out, out + 8);
  }
  // Encrypts `data` in place; the signature, and (FIPS) the padding.
  Bytes encrypt(Bytes& data, bool salted, uint8_t* padding) {
    *padding = 0;
    if (fips()) {
      const Bytes signature = fips_signature(data, enc_total++);
      *padding = uint8_t((8 - data.size() % 8) % 8);
      data.resize(data.size() + *padding, 0);
      for (size_t at = 0; at < data.size(); at += 8) {
        uint8_t x[8];
        for (int i = 0; i < 8; ++i) x[i] = data[at + size_t(i)] ^ enc_iv[i];
        enc_des.encrypt_block(x, &data[at]);
        memcpy(enc_iv, &data[at], 8);
      }
      return signature;
    }
    if (enc_uses == 4096) {
      update(enc_key, enc_initial, method);
      (void)enc.set_key(ConstByteView(enc_key.data(), n));
      enc_uses = 0;
      ++enc_updates;
    }
    const Bytes signature = mac(mac_key, data, salted ? &enc_total : nullptr);
    enc.apply(ByteView(data.data(), data.size()));
    ++enc_uses, ++enc_total;
    return signature;
  }
  // Decrypts `data` in place (FIPS: cuts the padding off) and checks the signature.
  bool decrypt(Bytes& data, const uint8_t* signature, uint8_t padding, bool salted) {
    if (fips()) {
      if (data.size() % 8 || padding > 7 || padding > data.size()) return false;
      for (size_t at = 0; at < data.size(); at += 8) {
        uint8_t c[8], p[8];
        memcpy(c, &data[at], 8);
        dec_des.decrypt_block(c, p);
        for (int i = 0; i < 8; ++i) data[at + size_t(i)] = p[i] ^ dec_iv[i];
        memcpy(dec_iv, c, 8);
      }
      data.resize(data.size() - padding);
      return fips_signature(data, dec_total++) == Bytes(signature, signature + 8);
    }
    if (dec_uses == 4096) {
      update(dec_key, dec_initial, method);
      (void)dec.set_key(ConstByteView(dec_key.data(), n));
      dec_uses = 0;
      ++dec_updates;
    }
    dec.apply(ByteView(data.data(), data.size()));
    const Bytes want = mac(mac_key, data, salted ? &dec_total : nullptr);
    ++dec_uses, ++dec_total;
    return want == Bytes(signature, signature + 8);
  }
};

struct RsaKey;
Bytes proprietary_certificate(const RsaKey& key);
Bytes x509_chain(const RsaKey& key);

// --- the server ----------------------------------------------------------------------------------------------------------------------------

struct RedirectSpec {
  bool enabled = false, after_activation = false, standard_form = false;
  uint32_t flags = 0, session_id = 0;
  std::string address, fqdn, netbios, tsv_url, user, domain;
  std::vector<std::string> addresses;
  Bytes lb_info, password, guid;
};

// RDP_SERVER_REDIRECTION_PACKET (2.2.13.1), the fields in their order; `certificate` (DER) for LB_TARGET_CERTIFICATE.
Bytes redirection_packet(const RedirectSpec& r, const Bytes& certificate) {
  auto counted = [](const Bytes& b) {
    Bytes v;
    le32(v, uint32_t(b.size()));
    add(v, b);
    return v;
  };
  auto counted_text = [&](const std::string& s) {
    Bytes u = utf16(s);
    le16(u, 0);
    return counted(u);
  };
  Bytes p;
  le16(p, 0x0400), le16(p, 0), le32(p, r.session_id), le32(p, r.flags);
  if (r.flags & 0x0001) add(p, counted_text(r.address));
  if (r.flags & 0x0002) add(p, counted(r.lb_info));
  if (r.flags & 0x0004) add(p, counted_text(r.user));
  if (r.flags & 0x0008) add(p, counted_text(r.domain));
  if (r.flags & 0x0010) add(p, counted(r.password));
  if (r.flags & 0x0100) add(p, counted_text(r.fqdn));
  if (r.flags & 0x0200) add(p, counted_text(r.netbios));
  if (r.flags & 0x1000) add(p, counted_text(r.tsv_url));
  if (r.flags & 0x8000) add(p, counted(r.guid));
  if (r.flags & 0x10000) {   // a Target Certificate Container with the certificate, in base64, as UTF-16
    Bytes container;
    le32(container, 32), le32(container, 1), le32(container, uint32_t(certificate.size()));
    add(container, certificate);
    Bytes text = utf16(base64(container));
    le16(text, 0);
    add(p, counted(text));
  }
  if (r.flags & 0x0800) {
    Bytes a;
    le32(a, uint32_t(r.addresses.size()));
    for (const std::string& s : r.addresses) add(a, counted_text(s));
    add(p, counted(a));
  }
  add(p, Bytes(8, 0));   // Pad
  p[2] = uint8_t(p.size()), p[3] = uint8_t(p.size() >> 8);
  return p;
}

// The server's end of the connection: what the TLS server sends goes to the reply being made.
struct ServerEnd final : ITcpSocket {
  Bytes* out = nullptr;
  Bytes inbox;
  size_t at = 0;
  TcpState state() const override { return TcpState::Established; }
  bool connect(Ipv4Address, uint16_t) override { return true; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override {
    if (!out) return 0;
    out->insert(out->end(), data.data(), data.data() + data.size());
    return uint32_t(data.size());
  }
  uint32_t receive(ByteView buffer) override {
    size_t n = inbox.size() - at;
    if (n > buffer.size()) n = buffer.size();
    for (size_t i = 0; i < n; ++i) buffer[i] = inbox[at + i];
    at += n;
    if (at == inbox.size()) inbox.clear(), at = 0;
    return uint32_t(n);
  }
  uint32_t available() const override { return uint32_t(inbox.size() - at); }
  uint32_t unsent_or_unacknowledged() const override { return 0; }
  bool is_connected() const override { return true; }
  bool peer_closed() const override { return false; }
  bool failed() const override { return false; }
  void close() override {}
  void abort() override {}
  uint16_t local_port() const override { return 3389; }
  Ipv4Address remote_address() const override { return Ipv4Address::make(10, 0, 0, 1); }
  uint16_t remote_port() const override { return 40000; }
};

enum class Licensing { ValidClient, Full, Skip };

struct Config {
  uint32_t select = 1;             // the protocol the server picks (1 TLS, 2 CredSSP, 8 CredSSP with the early authorization result)
  int negotiation_failure = 0;     // non-zero: answer with this RDP_NEG_FAILURE code
  bool no_negotiation = false;     // answer as a server of Standard RDP Security only (a Connection Confirm with nothing after it)
  Licensing licensing = Licensing::ValidClient;
  bool reactivate = true;          // a Deactivate All and a second Demand Active at 1024 x 768 after the first finalization
  bool exercise = true;            // updates, the clipboard and the input
  uint32_t final_error = 0x0C;     // the error info sent before closing (0: none)
  uint32_t early_authorization = 0;   // HYBRID_EX: what the Early User Authorization Result says
  uint32_t password_status = 0;    // NLA: the right password is refused with this NTSTATUS (STATUS_PASSWORD_EXPIRED...)
  std::string user = "alice", domain = "CORP", password = "S3cret!";
  // Damage: the server message (counting from the first after the TLS handshake) to damage, how, and the connection is closed after it.
  int damage_index = -1;
  enum class Damage { Truncate, FlipBit, Garbage } damage = Damage::Truncate;
  uint32_t damage_seed = 0;
  int compression = -1;            // 0 to 3: the updates from the first bitmap on are bulk compressed with this type, the clipboard channel with RDP 5.0
  // Standard RDP Security (select 0, or no_negotiation, or negotiation_failure 2 and then select 0): the method and level the server picks.
  uint32_t method = 0x02, level = 2;
  bool x509 = false;               // the server's key in an X.509 chain (else a proprietary certificate)
  bool license_encrypt = false;    // licensing PDUs encrypted both ways (SEC_LICENSE_ENCRYPT_CS)
  bool server_salted = true;       // the server signs with the salted MAC
  bool flood = false;              // more than 4096 packets each way, so that the keys are updated
  // Automatic reconnection.
  bool arc = false;                // the logon notifications and the auto-reconnect cookie after the activation
  uint32_t session_id = 0x1234;
  bool arc_reject = false;         // a reconnection gets the Auto-Reconnect Status PDU (and no new cookie)
  int drop_connections = 0;        // the first n connections are dropped after the activation
  std::vector<int> fail_connections;   // these connections are closed at once
  // Redirection.
  using Redirect = RedirectSpec;
  Redirect redirect;
  uint32_t rdstls_result = 0;
  // Display control (MS-RDPEDISP over MS-RDPEDYC) after the first finalization: the client is asked for a size, sends the monitor layout,
  // and the server reactivates at that size.
  bool display = false;
  // The graphics pipeline (MS-RDPEGFX) after the first finalization: capabilities, Reset Graphics, a surface with a fill in a frame, and the
  // session ends once that frame is acknowledged.
  bool graphics = false;
  // The message channel and multitransport after the first finalization: an RTT Measure Request, a Heartbeat, a Bandwidth Measure
  // Start / Stop, and an Initiate Multitransport Request for a reliable tunnel (which, with no UDP in the test's network, the client must
  // refuse with E_ABORT and go on over TCP).
  bool multitransport = false;
  // RemoteApp (MS-RDPERP) after the first finalization: the Handshake on "rail", the client's start sequence checked, the Execute Result, then
  // windows (a main window with its icon, an owned popup), a notification icon with a balloon, the desktop's z-order and Min Max Info as orders
  // and PDUs; the client's Activate, System Command, Window Move and Notify Event are recorded, and its SC_CLOSE deletes the windows and ends.
  bool rail = false;
  bool rail_caps = true;           // the Demand Active has the Remote Programs and Window List capabilities
  uint16_t exec_result = 0;        // what the Execute Result says
  // The client has the system's files: its revision 2 bitmap caches are persistent. The Cache Bitmap (Revision 2) of the drawing orders
  // carries kPersistentKey; with persistent_memblt a MemBlt of cache 0 entry 0 (never cached in this session: the first key listed) follows.
  bool persistent = false, persistent_memblt = false;
};
constexpr uint64_t kPersistentKey = 0x8877665544332211ull;

struct Results {
  bool tls_done = false, nla_done = false, info_ok = false, confirm_ok = false, license_done = false;
  bool msgchannel_block = false;            // the client sent TS_UD_CS_MCS_MSGCHANNEL
  uint32_t multitransport_flags = 0;        // and TS_UD_CS_MULTITRANSPORT's flags
  Bytes rtt_response, bandwidth_results;    // its Auto-Detect Responses on the message channel
  int mt_responses = 0;
  uint32_t mt_request_id = 0, mt_hr = 0;    // its Initiate Multitransport Response
  int confirm_actives = 0, finalizations = 0;
  uint32_t requested_protocols = 0;
  std::string cookie, info_user, info_domain, info_password, nla_user, nla_password, license_user, license_machine;
  std::vector<std::string> input;   // the client's input events as text, in order
  std::string clipboard_from_client;
  int clipboard_format_lists = 0;
  bool closed_by_server = false;
  std::string error;   // what the server found wrong with the client
  int messages_sent = 0;
  int compressed_sent = 0;          // updates and channel PDUs the server sent bulk compressed
  bool channel_compression = false; // the client's Virtual Channel capability says VCCAPS_COMPR_SC
  // Standard RDP Security, redirection, automatic reconnection (of the last connection, but `connections`).
  int connections = 0;
  std::string routing_token;
  uint32_t client_methods = 0xFFFFFFFF, cluster_flags = 0, cluster_session = 0;
  bool exchange_ok = false, client_salted = false;
  Bytes info_password_raw;
  int arc_seen = 0, arc_ok = 0;
  uint32_t enc_total = 0, dec_total = 0;
  int enc_updates = 0, dec_updates = 0;
  bool rdstls_done = false;
  std::string rdstls_user, rdstls_domain;
  Bytes rdstls_guid, rdstls_password;
  int flood_keys = 0;
  std::vector<std::string> channel_names;   // the static channels the client asked for, in order
  uint32_t dvc_version = 0;                 // the client's DYNVC_CAPS_RSP
  uint32_t dvc_create_status = 0xFFFFFFFF;  // its Create Response for display control
  uint32_t layout_width = 0, layout_height = 0, layouts = 0, layout_flags = 0;
  uint32_t early_flags = 0, high_color_depth = 0;   // the client core data's earlyCapabilityFlags and highColorDepth
  int gfx_cap_sets = 0;                             // RDPGFX_CAPS_ADVERTISE: the capability sets
  bool gfx_has_106 = false, gfx_import_offer = false;
  uint32_t gfx_create_status = 0xFFFFFFFF, gfx_ack_frame = 0, gfx_ack_total = 0;
  int gfx_acks = 0;
  int persistent_key_lists = 0;     // Persistent Key List PDUs (the revision 2 bitmap caches)
  int gdiplus_errors = 0;           // GDI+ Error PDUs (pduType2 49), and whether each had flags GDIPLUS_ERR_FLUSH_AND_DISABLE_DRAWGDIPLUS
  bool gdiplus_error_flags_ok = true;
  std::vector<uint64_t> persistent_keys;   // the keys they listed, cache 0's first
  uint32_t persistent_totals[5] = {};
  // RemoteApp.
  uint32_t info_flags = 0;
  bool rail_caps_ok = false;        // the Confirm Active's Remote Programs and Window List capabilities as this client offers them
  std::vector<uint16_t> rail_pdus;  // the client's rail PDUs, by type, in order
  bool rail_start_ok = false;       // Handshake, Client Information and the system parameters before the Client Execute
  std::string rail_exe, rail_dir, rail_args;
  uint16_t rail_exec_flags = 0;
  uint32_t rail_work_right = 0, rail_work_bottom = 0;
  std::vector<std::string> rail_commands;   // "activate 10 1", "syscommand 10 F020", "move 10 120,60-520,360", "notify 10 1 400"
};

struct RsaKey {
  Bytes blob;
  crypto::RsaKeyParts parts;
};

// A proprietary certificate with the RSA key (2.2.1.4.3.1).
Bytes proprietary_certificate(const RsaKey& rsa) {
  const ConstByteView n = rsa.parts.modulus, e = rsa.parts.exponent;
  Bytes key;
  le32(key, 0x31415352);
  le32(key, uint32_t(n.size() + 8));
  le32(key, uint32_t(n.size() * 8));
  le32(key, uint32_t(n.size() - 1));
  uint32_t exponent = 0;
  for (uint8_t b : e) exponent = (exponent << 8) | b;
  le32(key, exponent);
  for (size_t i = 0; i < n.size(); ++i) key.push_back(n[n.size() - 1 - i]);
  add(key, Bytes(8, 0));
  Bytes cert;
  le32(cert, 0x80000001);   // version 1, temporary (as a server that made its own key says)
  le32(cert, 1), le32(cert, 1);
  le16(cert, 6), le16(cert, uint32_t(key.size()));
  add(cert, key);
  le16(cert, 8), le16(cert, 72);
  add(cert, Bytes(72, 0x5A));   // (the signature with Microsoft's published key: the client does not check it)
  return cert;
}

// An X.509 certificate for the key (made here: subject and issuer "TS", signature not valid, which nobody checks).
Bytes rsa_certificate(const RsaKey& rsa) {
  const Bytes rsa_oid = {0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01};
  const Bytes sha256_rsa = {0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0B};
  const Bytes null = {0x05, 0x00};
  const Bytes algorithm = der(0x30, cat(rsa_oid, null)), signature_algorithm = der(0x30, cat(sha256_rsa, null));
  const Bytes name = der(0x30, der(0x31, der(0x30, cat({0x06, 0x03, 0x55, 0x04, 0x03}, der(0x0C, {'T', 'S'})))));
  const std::string from = "250101000000Z", to = "350101000000Z";
  const Bytes validity = der(0x30, cat(der(0x17, Bytes(from.begin(), from.end())), der(0x17, Bytes(to.begin(), to.end()))));
  Bytes bits = {0};
  add(bits, der(0x30, cat(der_unsigned(rsa.parts.modulus), der_unsigned(rsa.parts.exponent))));
  const Bytes spki = der(0x30, cat(algorithm, der(0x03, bits)));
  Bytes tbs_content = der(0xA0, der(0x02, {2}));
  add(tbs_content, der(0x02, {0x01}));
  add(tbs_content, signature_algorithm), add(tbs_content, name), add(tbs_content, validity), add(tbs_content, name), add(tbs_content, spki);
  Bytes signature = {0};
  add(signature, Bytes(64, 0x33));
  return der(0x30, cat(cat(der(0x30, tbs_content), signature_algorithm), der(0x03, signature)));
}

// An X.509 chain (dwVersion 2): a certificate for the issuer, then the server's (the last one has the key).
Bytes x509_chain(const RsaKey& rsa) {
  const Bytes leaf = rsa_certificate(rsa);
  Bytes chain;
  le32(chain, 0x80000002), le32(chain, 2);
  le32(chain, uint32_t(leaf.size())), add(chain, leaf);
  le32(chain, uint32_t(leaf.size())), add(chain, leaf);
  return chain;
}

struct RdpServer final : fakenet::IPeer {
  TestAllocator& a;
  const vpntest::TestPki& pki;
  CounterRandom random;
  Config config;
  Results& results;
  RemoteSession* session = nullptr;
  const RsaKey* license_key = nullptr;

  SharedPointer<ServerEnd> end;
  vpntest::TlsServer tls;
  bool secure = false, closing = false, nla = false, nla_finished = false;
  std::unique_ptr<credssp_test::CredSspTestServer> credssp;
  Bytes plain, stream;   // the bytes before TLS; the application data being taken apart
  uint16_t user_id = 7, io = 1003, clip = 0, dynvc_id = 0, rail_id = 0;
  uint16_t demanded_width = 800, demanded_height = 600;
  int activations = 0;
  bool exercised = false, clip_data_asked = false, info_seen = false, in_licensing = false;
  // Standard RDP Security, RDSTLS, the connection's number
  bool rdp = false, exchanged = false, caps_sent = false;
  uint32_t selected = 0;
  int index = 0;
  Bytes sec_client_random = Bytes(32, 0), sec_server_random = Bytes(32, 0);
  ServerSecurity sec;
  bool rdstls = false, rdstls_caps = false, rdstls_done = false;
  // Licensing
  uint8_t server_random[32], client_random[32], mac_salt[16], licensing_key[16];
  Bytes challenge = {'T', 'E', 'S', 'T', 0};
  // Bulk compression (once the updates start).
  bool compressing = false;
  bulkref::Mppc mppc8{false}, mppc64{true}, channel_mppc{true};
  bulkref::Ncrush ncrush;
  bulkref::Xcrush xcrush;
  bulkref::Packet compress(const Bytes& data) {
    switch (config.compression) {
      case 0: return mppc8.compress(data);
      case 1: return mppc64.compress(data);
      case 2: return ncrush.compress(data);
      default: return xcrush.compress(data);
    }
  }

  int key_pdus = 0;   // the Persistent Key List PDUs of this connection
  RdpServer(TestAllocator& alloc, const vpntest::TestPki& p, const Config& c, Results& r) : a(alloc), pki(p), config(c), results(r) {
    end = SharedPointer<ServerEnd>::make(a);
    tls.tcp = SharedPointer<ITcpSocket>(end);
    tls.pki = &pki;
    tls.random = &random;
    random.state ^= c.damage_seed * 0x100000001B3ull;
  }

  void error(const std::string& why) {
    if (results.error.empty()) results.error = why;
    closing = true;
  }

  // Every RDP message the server sends after the handshake (they are counted for the damage runs).
  void emit(Bytes m) {
    const int index = results.messages_sent++;
    if (index == config.damage_index) {
      switch (config.damage) {
        case Config::Damage::Truncate: m.resize(m.size() * (config.damage_seed % 7 + 1) / 8); break;
        case Config::Damage::FlipBit: {
          const size_t bit = (config.damage_seed * 2654435761u) % (m.size() * 8);
          m[bit / 8] ^= uint8_t(1u << (bit % 8));
          break;
        }
        case Config::Damage::Garbage:
          for (size_t i = m.size() / 3; i < m.size(); ++i) m[i] = uint8_t(random.state >> (i % 8)), random.state = random.state * 6364136223846793005ull + 1;
          break;
      }
      closing = true;
    }
    if (index > config.damage_index && config.damage_index >= 0) return;   // (nothing after the damaged message)
    if (secure) tls.send(m.data(), m.size());
    else add(*end->out, m);
  }

  // --- framing
  Bytes tpkt(const Bytes& x224_payload) {
    Bytes v = {3, 0};
    be16(v, uint32_t(x224_payload.size() + 7));
    add(v, {2, 0xF0, 0x80});
    add(v, x224_payload);
    return v;
  }
  bool encrypting() const { return rdp && config.method != 0; }
  bool server_encrypts() const { return encrypting() && config.level >= 2; }
  bool salted_out() const { return config.server_salted && !sec.fips(); }
  // The security header the PDU needs and the data encrypted: none with TLS (but the basic header of a licensing PDU), the basic header with
  // ENCRYPTION_LEVEL_LOW, the non-FIPS or FIPS header otherwise.
  Bytes protect(const Bytes& payload, uint16_t flags) {
    const bool licensing = (flags & 0x0080) != 0;
    if (!server_encrypts() || !exchanged || (licensing && !config.license_encrypt)) {
      if (!flags && !(encrypting() && exchanged)) return payload;
      Bytes v;
      le16(v, flags), le16(v, 0);
      add(v, payload);
      return v;
    }
    Bytes data = payload;
    uint8_t padding = 0;
    const Bytes signature = sec.encrypt(data, salted_out(), &padding);
    Bytes v;
    le16(v, flags | 0x0008 | (salted_out() ? 0x0800 : 0)), le16(v, 0);
    if (sec.fips()) le16(v, 0x10), v.push_back(1), v.push_back(padding);
    add(v, signature);
    add(v, data);
    return v;
  }
  void mcs(uint16_t channel, const Bytes& payload, uint16_t flags = 0) { mcs_raw(channel, protect(payload, flags)); }
  void mcs_raw(uint16_t channel, const Bytes& payload) {
    Bytes m = {26 << 2};
    be16(m, 1);   // initiator: the server's MCS user
    be16(m, channel);
    m.push_back(0x70);
    per_length(m, payload.size());
    add(m, payload);
    emit(tpkt(m));
  }
  void share_control(uint16_t type, const Bytes& body) {
    Bytes m;
    le16(m, uint32_t(body.size() + 6));
    le16(m, type | 0x10);
    le16(m, 0x03EA);
    add(m, body);
    mcs(io, m);
  }
  void share_data(uint8_t type2, const Bytes& body) {
    Bytes m;
    le32(m, 0x000103EA);
    m.push_back(0);
    m.push_back(1);
    le16(m, uint32_t(body.size() + 4));
    m.push_back(type2);
    if (compressing) {
      const bulkref::Packet p = compress(body);
      results.compressed_sent += (p.flags & 0x20) != 0;
      m.push_back(p.flags);
      le16(m, uint32_t(p.data.size() + 18));
      add(m, p.data);
    } else {
      m.push_back(0);
      le16(m, 0);
      add(m, body);
    }
    share_control(7, m);
  }
  void fast_path(uint8_t code, const Bytes& data) {
    Bytes update = {code};
    if (compressing) {
      const bulkref::Packet p = compress(data);
      results.compressed_sent += (p.flags & 0x20) != 0;
      update[0] |= 0x80;   // FASTPATH_OUTPUT_COMPRESSION_USED
      update.push_back(p.flags);
      le16(update, uint32_t(p.data.size()));
      add(update, p.data);
    } else {
      le16(update, uint32_t(data.size()));
      add(update, data);
    }
    if (server_encrypts()) {   // (the FIPS information, the signature, the updates encrypted)
      uint8_t padding = 0;
      const Bytes signature = sec.encrypt(update, salted_out(), &padding);
      Bytes tail;
      if (sec.fips()) le16(tail, 0x10), tail.push_back(1), tail.push_back(padding);
      add(tail, signature);
      add(tail, update);
      Bytes m = {uint8_t(0x80 | (salted_out() ? 0x40 : 0))};
      be16(m, 0x8000 | uint32_t(tail.size() + 3));
      add(m, tail);
      return emit(m);
    }
    Bytes m = {0x00};
    be16(m, 0x8000 | uint32_t(update.size() + 3));
    add(m, update);
    emit(m);
  }
  // Static virtual channel data, in one chunk.
  void channel(uint16_t id, const Bytes& data) {
    Bytes m;
    le32(m, uint32_t(data.size()));
    if (compressing) {
      const bulkref::Packet p = channel_mppc.compress(data);
      results.compressed_sent += (p.flags & 0x20) != 0;
      le32(m, 0x03 | 0x10 | uint32_t(p.flags) << 16);   // CHANNEL_PACKET_* and the type in bits 16 to 23
      add(m, p.data);
    } else {
      le32(m, 0x03 | 0x10);   // FIRST | LAST | SHOW_PROTOCOL
      add(m, data);
    }
    mcs(id, m);
  }
  void clipboard(uint16_t type, uint16_t flags, const Bytes& body) {
    Bytes m;
    le16(m, type);
    le16(m, flags);
    le32(m, uint32_t(body.size()));
    add(m, body);
    channel(clip, m);
  }

  // --- the conversation
  void on_connect(Bytes&) override {}

  bool on_data(const Bytes& data, Bytes& out) override {
    end->out = &out;
    if (rdp) {   // (Standard RDP Security: no TLS)
      add(stream, data);
      take_apart();
    } else if (!secure) {
      add(plain, data);
      if (plain.size() >= 4 && plain.size() >= size_t((plain[2] << 8) | plain[3])) {
        connection_request(plain);
        plain.clear();
      }
    } else {
      add(end->inbox, data);
      tls.poll();
      if (tls.state == vpntest::TlsServer::State::Failed) error("TLS: " + tls.failure);
      if (tls.state == vpntest::TlsServer::State::Open) results.tls_done = true;
      if (rdstls && !rdstls_caps && tls.state == vpntest::TlsServer::State::Open) {   // RDSTLS Capabilities (2.2.17.1)
        Bytes caps;
        le16(caps, 1), le16(caps, 1), le16(caps, 1), le16(caps, 1);
        tls.send(caps.data(), caps.size());
        rdstls_caps = true;
      }
      add(stream, tls.app_in);
      tls.app_in.clear();
      take_apart();
    }
    end->out = nullptr;
    if (closing) results.closed_by_server = true;
    return !closing;
  }

  void connection_request(const Bytes& m) {
    // TPKT, X.224 CR (LI, E0, dst, src, class), the cookie line, the RDP_NEG_REQ.
    index = results.connections++;
    if (std::find(config.fail_connections.begin(), config.fail_connections.end(), index) != config.fail_connections.end()) {
      closing = true;
      return;
    }
    if (m.size() < 11 || m[5] != 0xE0) return error("no X.224 Connection Request");
    std::string text(m.begin() + 11, m.end());
    const size_t crlf = text.find("\r\n");
    results.cookie.clear();
    results.routing_token.clear();
    if (text.rfind("Cookie: mstshash=", 0) == 0 && crlf != std::string::npos) results.cookie = text.substr(17, crlf - 17);
    else if (crlf != std::string::npos && crlf + 2 + 8 == text.size()) results.routing_token = text.substr(0, crlf);   // (a routing token, 2.2.1.1)
    const bool asked = m.size() >= 8 && m[m.size() - 8] == 1;
    const uint32_t requested = asked ? get32(&m[m.size() - 4]) : 0;
    if (asked) results.requested_protocols = requested;
    // SSL_NOT_ALLOWED_BY_SERVER, until the client asks for Standard RDP Security alone.
    const bool refuse = config.negotiation_failure && !(config.negotiation_failure == 2 && asked && requested == 0);
    selected = config.negotiation_failure == 2 || config.no_negotiation ? 0 : config.select;
    Bytes cc = {0x00, 0xD0, 0, 0, 0x12, 0x34, 0};
    if (refuse) {
      add(cc, {3, 0, 8, 0});
      le32(cc, uint32_t(config.negotiation_failure));
    } else if (!config.no_negotiation) {
      if (selected && !(requested & selected)) return error("the client did not offer the protocol the server picks");
      add(cc, {2, 0x1F, 8, 0});
      le32(cc, selected);
    }
    cc[0] = uint8_t(cc.size() - 1);
    Bytes v = {3, 0};
    be16(v, uint32_t(cc.size() + 4));
    add(v, cc);
    add(*end->out, v);
    if (refuse) {
      closing = true;
      return;
    }
    if (selected == 0) {   // Standard RDP Security
      if (config.negotiation_failure == 2 && requested != 0) return error("the client offered more than Standard RDP Security after the server refused TLS");
      rdp = true;
      return;
    }
    rdstls = selected == 4;
    secure = true;
    nla = config.select == 2 || config.select == 8;
    if (nla) {
      const ConstByteView key = CredSspClient::subject_public_key(ConstByteView(pki.server_der.data(), pki.server_der.size()));
      credssp = std::make_unique<credssp_test::CredSspTestServer>(config.user, config.domain, config.password, Bytes(key.data(), key.data() + key.size()));
      credssp->password_status = config.password_status;
    }
  }

  void take_apart() {
    while (!closing && !stream.empty()) {
      if (rdstls && !rdstls_done) {   // the Authentication Request with Password Credentials (2.2.17.2)
        size_t at = 6;
        Bytes fields[4];
        for (Bytes& field : fields) {
          if (stream.size() < at + 2) return;
          const size_t n = get16(&stream[at]);
          if (stream.size() < at + 2 + n) return;
          field.assign(stream.begin() + long(at) + 2, stream.begin() + long(at + 2 + n));
          at += 2 + n;
        }
        if (get16(&stream[0]) != 1 || get16(&stream[2]) != 2 || get16(&stream[4]) != 1) return error("not an RDSTLS Authentication Request");
        stream.erase(stream.begin(), stream.begin() + long(at));
        results.rdstls_guid = fields[0];
        results.rdstls_user = from_utf16(fields[1].data(), fields[1].size());
        results.rdstls_domain = from_utf16(fields[2].data(), fields[2].size());
        results.rdstls_password = fields[3];
        if (fields[1].size() < 2 || fields[1][fields[1].size() - 1] != 0 || fields[1][fields[1].size() - 2] != 0) return error("an RDSTLS user name without its zero");
        Bytes response;
        le16(response, 1), le16(response, 4), le16(response, 1), le32(response, config.rdstls_result);
        tls.send(response.data(), response.size());
        rdstls_done = results.rdstls_done = true;
        if (config.rdstls_result) closing = true;
        continue;
      }
      if (nla && !nla_finished) {
        // One TSRequest (DER SEQUENCE).
        if (stream.size() < 2) return;
        size_t header = 2, length = stream[1];
        if (length & 0x80) {
          const size_t n = length & 0x7F;
          if (stream.size() < 2 + n) return;
          length = 0;
          for (size_t i = 0; i < n; ++i) length = (length << 8) | stream[2 + i];
          header += n;
        }
        if (stream.size() < header + length) return;
        Bytes request(stream.begin(), stream.begin() + header + length);
        stream.erase(stream.begin(), stream.begin() + header + length);
        Bytes reply;
        const bool ok = credssp->receive(request, reply);
        if (!reply.empty()) tls.send(reply.data(), reply.size());
        if (!ok) {
          closing = true;   // (a refused password: the server closes, after its errorCode if it sent one)
          return;
        }
        if (credssp->done) {
          nla_finished = true;
          results.nla_done = true;
          results.nla_user = credssp->got_user;
          results.nla_password = credssp->got_password;
          if (config.select == 8) {
            Bytes result;
            le32(result, config.early_authorization);
            tls.send(result.data(), result.size());
            if (config.early_authorization) closing = true;
          }
        }
        continue;
      }
      if (stream[0] == 3) {
        if (stream.size() < 4) return;
        const size_t length = (stream[2] << 8) | stream[3];
        if (length < 7) return error("a short TPKT");
        if (stream.size() < length) return;
        Bytes pdu(stream.begin() + 7, stream.begin() + length);
        if (stream[4] != 2 || stream[5] != 0xF0) return error("not X.224 data");
        stream.erase(stream.begin(), stream.begin() + length);
        mcs_pdu(pdu);
      } else {
        if (stream.size() < 2) return;
        size_t length = stream[1], header = 2;
        if (length & 0x80) {
          if (stream.size() < 3) return;
          length = ((length & 0x7F) << 8) | stream[2];
          header = 3;
        }
        if (stream.size() < length) return;
        Bytes pdu(stream.begin(), stream.begin() + length);
        stream.erase(stream.begin(), stream.begin() + length);
        if (encrypting() && exchanged) {   // (the FIPS information, the signature, then numEvents and the events encrypted)
          if (!(pdu[0] & 0x80)) return error("fast-path input that is not encrypted");
          size_t at = header;
          uint8_t padding = 0;
          if (sec.fips()) {
            if (pdu.size() < at + 4 || get16(&pdu[at]) != 0x10 || pdu[at + 2] != 1) return error("a fast-path input FIPS header that is not valid");
            padding = pdu[at + 3];
            at += 4;
          }
          if (pdu.size() < at + 8) return error("a short fast-path input PDU");
          const Bytes signature(pdu.begin() + long(at), pdu.begin() + long(at) + 8);
          Bytes data(pdu.begin() + long(at) + 8, pdu.end());
          const bool salted = (pdu[0] & 0x40) != 0;
          if (salted && !caps_sent) return error("the salted MAC before the capabilities said so");
          results.client_salted |= salted;
          if (!sec.decrypt(data, signature.data(), padding, salted)) return error("a fast-path input PDU whose MAC is wrong");
          Bytes p(pdu.begin(), pdu.begin() + long(header));
          add(p, data);
          fast_path_input(p, header);
          continue;
        }
        fast_path_input(pdu, header);
      }
    }
  }

  void mcs_pdu(const Bytes& p) {
    if (p.empty()) return error("an empty MCS PDU");
    if (p[0] == 0x7F) return connect_initial(p);
    const uint8_t choice = p[0] >> 2;
    switch (choice) {
      case 1: return;   // Erect Domain Request
      case 10: {        // Attach User Request
        Bytes m = {uint8_t((11 << 2) | 2), 0};
        be16(m, user_id);
        return emit(tpkt(m));
      }
      case 14: {        // Channel Join Request
        if (p.size() < 5) return error("a short Channel Join Request");
        const uint16_t channel = uint16_t((p[3] << 8) | p[4]);
        Bytes m = {uint8_t((15 << 2) | 2), 0};
        be16(m, user_id);
        be16(m, channel);
        be16(m, channel);
        return emit(tpkt(m));
      }
      case 25: {        // Send Data Request
        if (p.size() < 7) return error("a short Send Data Request");
        if (((p[1] << 8) | p[2]) != user_id) return error("the wrong MCS initiator");
        const uint16_t channel = uint16_t((p[3] << 8) | p[4]);
        size_t at = 6, length = p[6];
        if (length & 0x80) length = ((length & 0x7F) << 8) | p[7], at = 8;
        else at = 7;
        if (p.size() != at + length) return error("an MCS length that does not match");
        const Bytes raw(p.begin() + long(at), p.end());
        if (encrypting() && !exchanged) {
          if (channel != io) return error("data before the Security Exchange PDU");
          return security_exchange(raw);
        }
        Bytes data;
        if (!unwrap(raw, &data)) return;
        if (channel == io) return io_data(data);
        if (clip && channel == clip) return clipboard_data(data);
        if (dynvc_id && channel == dynvc_id) return dynvc_data(data);
        if (config.multitransport && channel == kMessageChannel) return message_channel_data(data);
        if (rail_id && channel == rail_id) return rail_data(data);
        if (channel >= 1004 && channel < 1004 + results.channel_names.size()) return;   // (the other channels: not this test's)
        return error("data on an unknown channel");
      }
      case 8:   // Disconnect Provider Ultimatum
        closing = true;
        return;
      default:
        return error("an unexpected MCS PDU");
    }
  }

  // A client PDU with Standard RDP Security: decrypted and its MAC checked. The Client Info and licensing PDUs keep a basic header in front.
  bool unwrap(const Bytes& d, Bytes* out) {
    if (!encrypting()) {
      *out = d;
      return true;
    }
    if (d.size() < 4) return error("a PDU without its security header"), false;
    const uint32_t flags = get16(&d[0]);
    if (!(flags & 0x0008)) {
      if ((flags & 0x0080) && !config.license_encrypt) {   // (a licensing PDU in the clear, as the server did not ask for them encrypted)
        *out = d;
        return true;
      }
      return error("a client PDU that is not encrypted"), false;
    }
    if ((flags & 0x0080) && !config.license_encrypt) return error("an encrypted licensing PDU the server did not ask for"), false;
    size_t at = 4;
    uint8_t padding = 0;
    if (sec.fips()) {
      if (d.size() < 8 || get16(&d[4]) != 0x10 || d[6] != 1) return error("a FIPS security header that is not valid"), false;
      padding = d[7];
      at = 8;
    }
    if (d.size() < at + 8) return error("a short security header"), false;
    const bool salted = (flags & 0x0800) != 0;
    if (salted && !caps_sent) return error("the salted MAC before the capabilities said so"), false;
    results.client_salted |= salted;
    Bytes data(d.begin() + long(at) + 8, d.end());
    if (!sec.decrypt(data, &d[at], padding, salted)) return error("a client PDU whose MAC is wrong"), false;
    out->clear();
    if (flags & (0x0040 | 0x0080)) le16(*out, flags & ~0x0808u), le16(*out, 0);
    add(*out, data);
    return true;
  }

  // The Security Exchange PDU (2.2.1.10): the client random, little-endian, encrypted with the server's key and followed by 8 zero bytes.
  void security_exchange(const Bytes& d) {
    if (d.size() < 8 || get16(&d[0]) != (0x0001 | 0x0200) || get16(&d[2]) != 0) return error("no Security Exchange PDU");
    const size_t k = license_key->parts.modulus.size();
    if (get32(&d[4]) != k + 8 || d.size() != 8 + k + 8) return error("a Security Exchange PDU of the wrong length");
    if (!std::all_of(d.end() - 8, d.end(), [](uint8_t b) { return b == 0; })) return error("the Security Exchange PDU's padding is not zero");
    Bytes ciphertext(k), plaintext(k);
    for (size_t i = 0; i < k; ++i) ciphertext[i] = d[8 + k - 1 - i];
    const int64_t got = crypto::rsa_decrypt(crypto::RsaEncryption::None, crypto::HashKind::Sha1, ConstByteView(), license_key->parts,
                                            ConstByteView(ciphertext.data(), k), ByteView(plaintext.data(), k));
    if (got != int64_t(k)) return error("the client random does not decrypt");
    for (size_t i = 0; i + 32 < k; ++i)
      if (plaintext[i]) return error("the client random is not 32 bytes");
    for (size_t i = 0; i < 32; ++i) sec_client_random[i] = plaintext[k - 1 - i];
    sec.setup(config.method, sec_client_random, sec_server_random);
    exchanged = results.exchange_ok = true;
  }

  void record() {
    results.enc_total = sec.enc_total, results.dec_total = sec.dec_total;
    results.enc_updates = sec.enc_updates, results.dec_updates = sec.dec_updates;
  }

  void send_redirect() {
    const Config::Redirect& r = config.redirect;
    const Bytes p = redirection_packet(r, pki.server_der);
    if (r.standard_form) return mcs(io, p, 0x0400);   // (2.2.13.2.1: behind the security header, encrypted)
    Bytes b = {0, 0};
    add(b, p);
    share_control(10, b);                            // (2.2.13.3.1)
  }

  void after_licensing() {
    if (config.arc_reject && index > 0) share_data(50, {0, 0, 0, 0});   // the Auto-Reconnect Status PDU: the cookie was not taken
    if (config.redirect.enabled && !config.redirect.after_activation) {
      send_redirect();
      closing = true;
      return;
    }
    demand_active(800, 600);
  }

  void logon_notifications() {
    // TS_LOGON_INFO_VERSION_2 (the session's identifier), then TS_LOGON_INFO_EXTENDED with the auto-reconnect cookie.
    Bytes v2;
    le32(v2, 1), le16(v2, 1), le32(v2, 18), le32(v2, config.session_id);
    const Bytes domain = cat(utf16("CORP"), {0, 0}), user = cat(utf16("alice"), {0, 0});
    le32(v2, uint32_t(domain.size())), le32(v2, uint32_t(user.size()));
    add(v2, Bytes(558, 0)), add(v2, domain), add(v2, user);
    share_data(38, v2);
    if (config.arc_reject && index > 0) return;
    Bytes ex;
    le32(ex, 3), le16(ex, 38), le32(ex, 1), le32(ex, 28);
    le32(ex, 28), le32(ex, 1), le32(ex, config.session_id);
    for (int i = 0; i < 16; ++i) ex.push_back(uint8_t(0xA0 + i));   // ArcRandomBits
    add(ex, Bytes(570, 0));
    share_data(38, ex);
  }

  void connect_initial(const Bytes& p) {
    // Find the client data blocks after "Duca" and its PER length.
    static const uint8_t kDuca[] = {'D', 'u', 'c', 'a'};
    auto it = std::search(p.begin(), p.end(), kDuca, kDuca + 4);
    if (it == p.end()) return error("no GCC Conference Create Request");
    size_t at = size_t(it - p.begin()) + 4;
    size_t length = p[at++];
    if (length & 0x80) length = ((length & 0x7F) << 8) | p[at++];
    if (at + length != p.size()) return error("the GCC user data length does not match");
    bool core = false;
    int channels = 0;
    results.channel_names.clear();   // (of this connection)
    for (size_t b = at; b + 4 <= p.size();) {
      const uint32_t type = get16(&p[b]), n = get16(&p[b + 2]);
      if (n < 4 || b + n > p.size()) return error("a client data block of the wrong length");
      if (type == 0xC001) {
        core = get16(&p[b + 8]) >= 200 && get16(&p[b + 10]) >= 200 && n >= 216 && get32(&p[b + 212]) == selected;
        if (n >= 146) results.high_color_depth = get16(&p[b + 140]), results.early_flags = get16(&p[b + 144]);
      }
      if (type == 0xC002 && n >= 12) results.client_methods = get32(&p[b + 4]);
      if (type == 0xC006 && n == 8) results.msgchannel_block = true;
      if (type == 0xC00A && n == 8) results.multitransport_flags = get32(&p[b + 4]);
      if (type == 0xC004 && n >= 12) results.cluster_flags = get32(&p[b + 4]), results.cluster_session = get32(&p[b + 8]);
      if (type == 0xC003) {
        channels = int(get32(&p[b + 4]));
        if (channels < 1 || channels > 8 || n != 8 + 12 * uint32_t(channels)) return error("a client network data block of the wrong length");
        for (int i = 0; i < channels; ++i) {
          const char* name = reinterpret_cast<const char*>(&p[b + 8 + 12 * size_t(i)]);
          results.channel_names.push_back(std::string(name, strnlen(name, 8)));
        }
      }
      b += n;
    }
    if (!core) return error("no valid client core data");
    if (results.client_methods != (rdp ? 0x1Bu : 0u)) return error("the wrong encryption methods in the client security data");
    for (size_t i = 0; i < results.channel_names.size(); ++i) {
      if (results.channel_names[i] == "cliprdr") clip = uint16_t(1004 + i);
      if (results.channel_names[i] == "drdynvc") dynvc_id = uint16_t(1004 + i);
      if (results.channel_names[i] == "rail") rail_id = uint16_t(1004 + i);
    }
    // Server data: SC_CORE, SC_SECURITY (with Standard RDP Security: the method, the level, the server random and the certificate), SC_NET.
    Bytes blocks;
    le16(blocks, 0x0C01), le16(blocks, 16), le32(blocks, 0x00080004), le32(blocks, selected), le32(blocks, 0);
    if (encrypting()) {
      random.fill(ByteView(sec_server_random.data(), 32));
      const Bytes cert = config.x509 ? x509_chain(*license_key) : proprietary_certificate(*license_key);
      Bytes s;
      le32(s, config.method), le32(s, config.level), le32(s, 32), le32(s, uint32_t(cert.size()));
      add(s, sec_server_random), add(s, cert);
      le16(blocks, 0x0C02), le16(blocks, uint32_t(s.size() + 4)), add(blocks, s);
    } else {
      le16(blocks, 0x0C02), le16(blocks, 12), le32(blocks, rdp ? config.method : 0), le32(blocks, rdp ? config.level : 0);
    }
    le16(blocks, 0x0C03), le16(blocks, uint32_t(8 + 2 * channels + (channels & 1 ? 2 : 0))), le16(blocks, io), le16(blocks, uint32_t(channels));
    for (int i = 0; i < channels; ++i) le16(blocks, uint32_t(1004 + i));
    if (channels & 1) le16(blocks, 0);
    if (config.multitransport && results.msgchannel_block) {   // SC_MCS_MSGCHANNEL and SC_MULTITRANSPORT (UDPFECR | UDPFECL | SOFTSYNC)
      le16(blocks, 0x0C04), le16(blocks, 6), le16(blocks, kMessageChannel);
      le16(blocks, 0x0C08), le16(blocks, 8), le32(blocks, 0x205);
    }
    Bytes ccr = {0x14, 0x76, 0x0A, 0x01, 0x01, 0x00, 0x01, 0xC0, 0x00, 'M', 'c', 'D', 'n'};
    per_length(ccr, blocks.size());
    add(ccr, blocks);
    Bytes gcc = {0x00, 0x05, 0x00, 0x14, 0x7C, 0x00, 0x01};
    per_length(gcc, ccr.size());
    add(gcc, ccr);
    Bytes body = {0x0A, 0x01, 0x00, 0x02, 0x01, 0x00};
    Bytes params = {0x02, 0x01, 0x22, 0x02, 0x01, 0x03, 0x02, 0x01, 0x00, 0x02, 0x01, 0x01, 0x02, 0x01, 0x00, 0x02, 0x01, 0x01, 0x02, 0x03, 0x00, 0xFF, 0xF8, 0x02, 0x01, 0x02};
    body.push_back(0x30);
    ber_length(body, params.size());
    add(body, params);
    body.push_back(0x04);
    ber_length(body, gcc.size());
    add(body, gcc);
    Bytes m = {0x7F, 0x66};
    ber_length(m, body.size());
    add(m, body);
    emit(tpkt(m));
  }

  void io_data(const Bytes& d) {
    // (The security header comes only before the share control PDUs: the Client Info PDU, then the licensing PDUs.)
    if (!info_seen) {
      info_seen = true;
      if (d.size() < 4 || get16(&d[0]) != 0x0040) return error("no Client Info PDU");
      return client_info(d);
    }
    if (in_licensing) {
      if (d.size() < 4 || get16(&d[0]) != 0x0080) return error("no licensing PDU");
      return license_pdu(Bytes(d.begin() + 4, d.end()));
    }
    // Share control PDUs.
    if (d.size() < 6) return error("a short share control PDU");
    const uint32_t total = get16(&d[0]), type = get16(&d[2]) & 0x0F;
    if (total != d.size()) return error("a share control length that does not match");
    if (type == 3) return confirm_active(d);
    if (type != 7) return error("an unexpected share control PDU");
    if (d.size() < 18) return error("a short share data PDU");
    if (get32(&d[6]) != 0x000103EA) return error("the wrong share ID");
    if (get16(&d[12]) != d.size() - 14) return error("the wrong uncompressedLength");
    const uint8_t type2 = d[14];
    const Bytes body(d.begin() + 18, d.end());
    switch (type2) {
      case 31: return;                       // Synchronize
      case 20: return;                       // Control (cooperate, request control)
      case 39: return font_list();
      case 49:                               // GDI+ Error PDU (MS-RDPEGDI 2.2.2.3.4): flags
        ++results.gdiplus_errors;
        results.gdiplus_error_flags_ok &= body.size() == 4 && get32(&body[0]) == 1;
        return;
      case 43: {                             // Persistent Key List (2.2.1.17.1): the entries of this PDU, the totals, the first and last flags, keys
        if (body.size() < 24) return error("a short Persistent Key List");
        uint32_t here = 0, sum = 0;
        for (int c = 0; c < 5; ++c) {
          here += get16(&body[size_t(c) * 2]);
          sum += get16(&body[10 + size_t(c) * 2]);
          if (key_pdus && get16(&body[10 + size_t(c) * 2]) != results.persistent_totals[c]) return error("Persistent Key List totals that change");
          results.persistent_totals[c] = get16(&body[10 + size_t(c) * 2]);
        }
        const bool first = key_pdus == 0;   // (of this connection)
        if (first) results.persistent_keys.clear();
        if (body.size() != 24 + size_t(here) * 8 || here > 169 || sum > 262144 || ((body[20] & 1) != 0) != first) return error("a Persistent Key List that is not valid");
        for (uint32_t k = 0; k < here; ++k) results.persistent_keys.push_back(get32(&body[24 + k * 8]) | uint64_t(get32(&body[28 + k * 8])) << 32);
        if ((body[20] & 2) && results.persistent_keys.size() != sum) return error("a last Persistent Key List before all the keys");
        ++results.persistent_key_lists;
        ++key_pdus;
        return;
      }
      case 28: return slow_path_input(body);
      case 33: {                             // Refresh Rect
        char b[64];
        snprintf(b, sizeof b, "refresh %u,%u-%u,%u", get16(&body[4]), get16(&body[6]), get16(&body[8]), get16(&body[10]));
        results.input.push_back(b);
        return;
      }
      case 35:                               // Suppress Output
        results.input.push_back(body[0] ? "show" : "hide");
        shown |= body[0] != 0;
        return maybe_finish();
      default:
        return error("an unexpected share data PDU " + std::to_string(type2));
    }
  }

  void client_info(const Bytes& d) {
    if (d.size() < 26) return error("a short Client Info PDU");
    const uint32_t flags = get32(&d[8]);
    results.info_flags = flags;
    const uint32_t cb_domain = get16(&d[12]), cb_user = get16(&d[14]), cb_password = get16(&d[16]), cb_shell = get16(&d[18]), cb_dir = get16(&d[20]);
    size_t at = 22;
    if (at + cb_domain + 2 + cb_user + 2 + cb_password + 2 + cb_shell + 2 + cb_dir + 2 > d.size()) return error("a Client Info PDU with the wrong lengths");
    results.info_domain = from_utf16(&d[at], cb_domain);
    at += cb_domain + 2;
    results.info_user = from_utf16(&d[at], cb_user);
    at += cb_user + 2;
    results.info_password = from_utf16(&d[at], cb_password);
    results.info_password_raw.assign(d.begin() + long(at), d.begin() + long(at + cb_password));
    at += cb_password + 2 + cb_shell + 2 + cb_dir + 2;
    results.info_ok = (flags & 0x10) && (flags & 0x00020000) && (flags & 0x80) /* COMPRESSION */ && ((flags >> 9) & 0xF) == 3 /* RDP 6.1 */;
    // TS_EXTENDED_INFO_PACKET: the address, the directory, the time zone, the session, the performance flags, the auto-reconnect cookie.
    if (at + 4 > d.size()) return error("a Client Info PDU without the extended information");
    at += 4 + get16(&d[at + 2]);
    if (at + 2 > d.size()) return error("a short extended information");
    at += 2 + get16(&d[at]);
    at += 172 + 8;
    if (at + 2 > d.size()) return error("a short extended information");
    const uint32_t cb_cookie = get16(&d[at]);
    at += 2;
    if (at + cb_cookie != d.size()) return error("the extended information's length does not match");
    if (cb_cookie) {
      ++results.arc_seen;
      // ARC_CS_PRIVATE_PACKET (2.2.4.3): HMAC-MD5 over the client random (zeros with TLS), keyed with ArcRandomBits.
      uint8_t arc_random[16], verifier[16];
      for (int i = 0; i < 16; ++i) arc_random[i] = uint8_t(0xA0 + i);
      const Bytes cr = encrypting() ? sec_client_random : Bytes(32, 0);
      crypto::hmac(crypto::HashKind::Md5, ConstByteView(arc_random, 16), ConstByteView(cr.data(), 32), verifier);
      if (cb_cookie == 28 && get32(&d[at]) == 28 && get32(&d[at + 4]) == 1 && get32(&d[at + 8]) == config.session_id && memcmp(&d[at + 12], verifier, 16) == 0)
        ++results.arc_ok;
    }
    // Licensing.
    if (config.licensing == Licensing::Skip) return after_licensing();
    if (config.licensing == Licensing::ValidClient) {
      Bytes alert = {0xFF, 0x83, 16, 0};
      le32(alert, 7);   // STATUS_VALID_CLIENT
      le32(alert, 2);   // ST_NO_TRANSITION
      le16(alert, 4), le16(alert, 0);
      license(alert);
      return after_licensing();
    }
    in_licensing = true;
    license_request();
  }

  void license(const Bytes& message) { mcs(io, message, uint16_t(0x0080 | (encrypting() && config.license_encrypt ? 0x0200 : 0))); }

  void license_request() {
    random.fill(ByteView(server_random, 32));
    const Bytes cert = proprietary_certificate(*license_key);
    Bytes m = {0x01, 0x83, 0, 0};
    add(m, Bytes(server_random, server_random + 32));
    le32(m, 0x00060000);   // ProductInfo
    const Bytes company = utf16("Microsoft Corporation"), product = utf16("A02");
    le32(m, uint32_t(company.size())), add(m, company);
    le32(m, uint32_t(product.size())), add(m, product);
    le16(m, 0x000D), le16(m, 4), le32(m, 1);   // KeyExchangeList: RSA
    le16(m, 0x0003), le16(m, uint32_t(cert.size())), add(m, cert);
    le32(m, 1);   // one scope
    const std::string scope = "microsoft.com";
    le16(m, 0x000E), le16(m, uint32_t(scope.size() + 1)), add(m, Bytes(scope.begin(), scope.end())), m.push_back(0);
    m[2] = uint8_t(m.size()), m[3] = uint8_t(m.size() >> 8);
    license(m);
  }

  static bool blob(const Bytes& d, size_t* at, Bytes* out) {
    if (*at + 4 > d.size()) return false;
    const size_t n = get16(&d[*at + 2]);
    if (*at + 4 + n > d.size()) return false;
    out->assign(d.begin() + long(*at) + 4, d.begin() + long(*at + 4 + n));
    *at += 4 + n;
    return true;
  }

  Bytes encrypt(const Bytes& plain) {
    Bytes v = plain;
    crypto::Rc4 rc4;
    (void)rc4.set_key(ConstByteView(licensing_key, 16));
    rc4.apply(ByteView(v.data(), v.size()));
    return v;
  }

  void license_pdu(const Bytes& m) {
    if (m.size() < 4 || get16(&m[2]) != m.size()) return error("a licensing PDU with the wrong length");
    if (m[0] == 0x13) {   // New License Request
      if (m.size() < 44 || get32(&m[4]) != 1) return error("a short New License Request");
      memcpy(client_random, &m[12], 32);
      size_t at = 44;
      Bytes secret, user, machine;
      if (!blob(m, &at, &secret) || !blob(m, &at, &user) || !blob(m, &at, &machine)) return error("a New License Request with the wrong blobs");
      const size_t k = license_key->parts.modulus.size();
      if (secret.size() != k + 8) return error("an encrypted premaster secret of the wrong size");
      Bytes ciphertext(k), plaintext(k);
      for (size_t i = 0; i < k; ++i) ciphertext[i] = secret[k - 1 - i];
      const int64_t got = crypto::rsa_decrypt(crypto::RsaEncryption::None, crypto::HashKind::Sha1, ConstByteView(), license_key->parts,
                                              ConstByteView(ciphertext.data(), k), ByteView(plaintext.data(), k));
      if (got != int64_t(k)) return error("the premaster secret does not decrypt");
      uint8_t premaster[48];
      for (int i = 0; i < 48; ++i) premaster[i] = plaintext[k - 1 - i];
      for (size_t i = 0; i + 48 < k; ++i)
        if (plaintext[i]) return error("the premaster secret is not 48 bytes");
      RdpLicensing::derive_keys(premaster, client_random, server_random, mac_salt, licensing_key);
      results.license_user = std::string(user.begin(), user.end() - 1);
      results.license_machine = std::string(machine.begin(), machine.end() - 1);
      // Platform Challenge.
      Bytes c = {0x02, 0x83, 0, 0};
      le32(c, 0);
      const Bytes encrypted = encrypt(challenge);
      le16(c, 9), le16(c, uint32_t(encrypted.size())), add(c, encrypted);
      uint8_t mac[16];
      RdpLicensing::mac(mac_salt, ConstByteView(challenge.data(), challenge.size()), mac);
      add(c, Bytes(mac, mac + 16));
      c[2] = uint8_t(c.size()), c[3] = uint8_t(c.size() >> 8);
      return license(c);
    }
    if (m[0] == 0x15) {   // Platform Challenge Response
      size_t at = 4;
      Bytes response, hardware;
      if (!blob(m, &at, &response) || !blob(m, &at, &hardware) || at + 16 != m.size()) return error("a Platform Challenge Response with the wrong blobs");
      response = encrypt(response);   // (RC4 both ways, each with a fresh key stream)
      hardware = encrypt(hardware);
      Bytes both = response;
      add(both, hardware);
      uint8_t mac[16];
      RdpLicensing::mac(mac_salt, ConstByteView(both.data(), both.size()), mac);
      if (memcmp(mac, &m[at], 16) != 0) return error("the Platform Challenge Response's MAC is wrong");
      if (response.size() != 8 + challenge.size() || get16(&response[0]) != 0x0100 || get16(&response[6]) != challenge.size() ||
          !std::equal(challenge.begin(), challenge.end(), response.begin() + 8))
        return error("the Platform Challenge Response does not hold the challenge");
      if (hardware.size() != 20) return error("the hardware ID is not 20 bytes");
      // New License.
      Bytes info;
      le32(info, 0x00060000);
      const Bytes scope = {'m', 's', 0}, company = utf16("Microsoft Corporation"), product = utf16("A02"), licence(40, 0x77);
      le32(info, uint32_t(scope.size())), add(info, scope);
      le32(info, uint32_t(company.size())), add(info, company);
      le32(info, uint32_t(product.size())), add(info, product);
      le32(info, uint32_t(licence.size())), add(info, licence);
      Bytes l = {0x03, 0x83, 0, 0};
      const Bytes encrypted = encrypt(info);
      le16(l, 9), le16(l, uint32_t(encrypted.size())), add(l, encrypted);
      RdpLicensing::mac(mac_salt, ConstByteView(info.data(), info.size()), mac);
      add(l, Bytes(mac, mac + 16));
      l[2] = uint8_t(l.size()), l[3] = uint8_t(l.size() >> 8);
      license(l);
      results.license_done = true;
      in_licensing = false;
      return after_licensing();
    }
    error("an unexpected licensing PDU");
  }

  void demand_active(uint16_t width, uint16_t height) {
    demanded_width = width;
    demanded_height = height;
    Bytes caps;
    int count = 0;
    auto cap = [&](uint16_t type, const Bytes& body) {
      le16(caps, type), le16(caps, uint32_t(body.size() + 4)), add(caps, body);
      ++count;
    };
    Bytes general;
    le16(general, 1), le16(general, 3), le16(general, 0x200), le16(general, 0), le16(general, 0), le16(general, 0x041D), le16(general, 0), le16(general, 0),
        le16(general, 0), general.push_back(1), general.push_back(1);
    cap(1, general);
    Bytes bitmap;
    le16(bitmap, 32), le16(bitmap, 1), le16(bitmap, 1), le16(bitmap, 1), le16(bitmap, width), le16(bitmap, height), le16(bitmap, 0), le16(bitmap, 1),
        le16(bitmap, 1), bitmap.push_back(0), bitmap.push_back(0), le16(bitmap, 1), le16(bitmap, 0);
    cap(2, bitmap);
    Bytes pointer;
    le16(pointer, 1), le16(pointer, 25), le16(pointer, 25);
    cap(8, pointer);
    Bytes input;
    le16(input, 0x0001 | 0x0004 | 0x0010 | 0x0020 | 0x0100), le16(input, 0), le32(input, 0x409), le32(input, 4), le32(input, 0), le32(input, 12);
    add(input, Bytes(64, 0));
    cap(13, input);
    Bytes large;
    le16(large, 1);
    cap(27, large);
    cap(18, {1, 0, 0, 0});   // Bitmap Cache Host Support: TS_BITMAPCACHE_REV2
    if (config.rail && config.rail_caps) {
      cap(23, {0x81, 0, 0, 0});           // TS_RAIL_LEVEL_SUPPORTED | HANDSHAKE_EX_SUPPORTED
      cap(24, {2, 0, 0, 0, 3, 12, 0});    // TS_WINDOW_LEVEL_SUPPORTED_EX, 3 icon caches of 12
    }
    Bytes m;
    le32(m, 0x000103EA);
    le16(m, 4);
    le16(m, uint32_t(caps.size() + 4));
    add(m, {'R', 'D', 'P', 0});
    le16(m, uint32_t(count)), le16(m, 0);
    add(m, caps);
    le32(m, 0);   // sessionId
    share_control(1, m);
    caps_sent = true;
  }

  void confirm_active(const Bytes& d) {
    // shareId, originatorId, lengthSourceDescriptor, lengthCombinedCapabilities, source, numberCapabilities, pad, sets.
    if (d.size() < 18 || get32(&d[6]) != 0x000103EA || get16(&d[10]) != 0x03EA) return error("a Confirm Active with the wrong share ID");
    const size_t source = get16(&d[12]), combined = get16(&d[14]);
    if (16 + source + combined != d.size()) return error("a Confirm Active with the wrong lengths");
    size_t at = 16 + source;
    const uint32_t sets = get16(&d[at]);
    at += 4;
    uint32_t seen = 0;
    bool bitmap_ok = false, input_ok = false, general_ok = false, order_ok = false, surface_ok = false, codecs_ok = false, caches_ok = true;
    for (uint32_t i = 0; i < sets; ++i) {
      if (at + 4 > d.size()) return error("a Confirm Active with too few capability sets");
      const uint32_t type = get16(&d[at]), n = get16(&d[at + 2]);
      if (n < 4 || at + n > d.size()) return error("a capability set of the wrong length");
      seen |= 1u << (type & 31);
      if (type == 1) general_ok = n == 24 && (get16(&d[at + 14]) & 0x0001);
      if (type == 2) bitmap_ok = n == 28 && get16(&d[at + 12]) == expected_width() && get16(&d[at + 14]) == expected_height();
      if (type == 3) {   // orderFlags, the orderSupport array (every primary order but DrawNineGrid and MultiDrawNineGrid), orderSupportExFlags
        // (with DrawNineGrid 7 and MultiDrawNineGrid 9)
        static const uint8_t kSupport[32] = {1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1};
        order_ok = n == 88 && get16(&d[at + 34]) == (0x02 | 0x08 | 0x20 | 0x80) && std::equal(kSupport, kSupport + 32, d.begin() + long(at) + 36) &&
                   get16(&d[at + 70]) == (0x02 | 0x04) && get32(&d[at + 76]) == 480 * 480;
      }
      if (type == 4) caches_ok = false;   // (revision 1: the server asked for revision 2)
      // (persistent: PERSISTENT_KEYS_EXPECTED_FLAG and bit 31 of each cell cache)
      if (type == 19)
        caches_ok &= n == 40 && get16(&d[at + 4]) == (config.persistent ? 1 : 0) && d[at + 7] == 3 &&
                     get32(&d[at + 8]) == (600 | (config.persistent ? 0x80000000u : 0)) && get32(&d[at + 16]) == (1024 | (config.persistent ? 0x80000000u : 0));
      // TS_DRAW_GDIPLUS_CAPABILITYSET: supported, cache level one, the caches at the specification's maxima.
      if (type == 22)
        caches_ok &= n == 40 && get32(&d[at + 4]) == 1 && get32(&d[at + 12]) == 1 && get16(&d[at + 16]) == 10 && get16(&d[at + 18]) == 5 &&
                     get16(&d[at + 20]) == 5 && get16(&d[at + 22]) == 10 && get16(&d[at + 24]) == 2 && get16(&d[at + 26]) == 512 &&
                     get16(&d[at + 28]) == 2048 && get16(&d[at + 30]) == 1024 && get16(&d[at + 32]) == 64 && get16(&d[at + 34]) == 4096 &&
                     get16(&d[at + 36]) == 256 && get16(&d[at + 38]) == 128;
      if (type == 21) caches_ok &= n == 12 && get32(&d[at + 4]) == 2 && get16(&d[at + 8]) == 2560 && get16(&d[at + 10]) == 256;   // DrawNineGrid cache
      if (type == 15) caches_ok &= n == 8 && get32(&d[at + 4]) == 2;                       // BRUSH_COLOR_FULL
      if (type == 16) caches_ok &= n == 52 && get16(&d[at + 48]) == 3;                     // GLYPH_SUPPORT_ENCODE
      if (type == 17) caches_ok &= n == 12 && get32(&d[at + 4]) == 1 && get16(&d[at + 10]) == 500;   // offscreen bitmaps
      if (type == 10) caches_ok &= n == 8 && get16(&d[at + 4]) == 6;                       // six colour tables
      if (type == 13) input_ok = n == 88 && (get16(&d[at + 4]) & 0x0001);
      if (type == 28) surface_ok = n == 12 && get32(&d[at + 4]) == (0x02 | 0x10 | 0x40);
      if (type == 29) codecs_ok = n == 4 + 1 + 2 * 19 + 3 + 49 && d[at + 4] == 2 && d[at + 4 + 17] == 1 && d[at + 4 + 1 + 19 + 3 + 16] == 3;
      if (type == 20) results.channel_compression = n >= 8 && (get32(&d[at + 4]) & 0x01);
      if (type == 23) results.rail_caps_ok = n == 8 && get32(&d[at + 4]) == rail::kRailLevelOffered;
      if (type == 24) results.rail_caps_ok &= n == 11 && get32(&d[at + 4]) == 2 && d[at + 8] == 3 && get16(&d[at + 9]) == 12;
      at += n;
    }
    if (at != d.size()) return error("bytes after the capability sets");
    const uint32_t wanted = (1u << 1) | (1u << 2) | (1u << 3) | (1u << 8) | (1u << 10) | (1u << 13) | (1u << 15) | (1u << 16) | (1u << 17) | (1u << 19) |
                            (1u << 20) | (1u << 21) | (1u << 22);
    results.confirm_ok = (seen & wanted) == wanted && general_ok && bitmap_ok && input_ok && order_ok && surface_ok && codecs_ok && caches_ok;
    if (!results.confirm_ok)
      printf("  confirm active: sets %x general %d bitmap %d input %d order %d surface %d codecs %d caches %d\n", seen, general_ok, bitmap_ok, input_ok, order_ok,
             surface_ok, codecs_ok, caches_ok);
    ++results.confirm_actives;
  }
  static std::vector<uint32_t> surface_picture(uint32_t w, uint32_t h) {
    std::vector<uint32_t> v(size_t(w) * h);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) v[size_t(y) * w + x] = 0xFF000000u | ((x * 2) & 0xFF) << 16 | ((y * 3) & 0xFF) << 8 | 0x80;
    return v;
  }
  uint16_t expected_width() const { return demanded_width; }
  uint16_t expected_height() const { return demanded_height; }

  static constexpr uint16_t kMessageChannel = 1020;
  void message_channel_data(const Bytes& d) {
    if (d.size() < 4) return error("a message channel PDU without its security header");
    const uint32_t flags = get16(&d[0]);
    const Bytes body(d.begin() + 4, d.end());
    if (flags == 0x2000 && body.size() == 6) results.rtt_response = body;
    else if (flags == 0x2000) results.bandwidth_results = body;
    else if (flags == 0x0004 && body.size() == 8) ++results.mt_responses, results.mt_request_id = get32(&body[0]), results.mt_hr = get32(&body[4]);
    else error("an unexpected message channel PDU");
  }
  void message_channel_requests() {
    mcs(kMessageChannel, {6, 0, 0x21, 0x00, 0x01, 0x10}, 0x1000);              // RTT Measure Request (connect-time), sequence 0x21
    mcs(kMessageChannel, {0, 60, 3, 200}, 0x4000);                             // Heartbeat: every 60 s
    mcs(kMessageChannel, {6, 0, 0x22, 0x00, 0x14, 0x00}, 0x1000);              // Bandwidth Measure Start (continuous)
    mcs(kMessageChannel, {6, 0, 0x23, 0x00, 0x29, 0x04}, 0x1000);              // Bandwidth Measure Stop
    Bytes rq;
    le32(rq, 0x77), le16(rq, 1), le16(rq, 0);
    for (int i = 0; i < 16; ++i) rq.push_back(uint8_t(i));
    mcs(kMessageChannel, rq, 0x0002);                                          // Initiate Multitransport Request (UDPFECR)
  }

  void font_list() {
    ++results.finalizations;
    if (config.multitransport && activations == 0) message_channel_requests();
    // The server's finalization: Synchronize, Control Cooperate, Control Granted Control, Font Map.
    share_data(31, {1, 0, 0xEA, 0x03});
    share_data(20, {4, 0, 0, 0, 0, 0, 0, 0});
    Bytes granted = {2, 0};
    le16(granted, user_id + 1001);
    le32(granted, 0x03EA);
    share_data(20, granted);
    share_data(40, {0, 0, 0, 0, 3, 0, 4, 0});
    ++activations;
    if (config.arc && activations == 1) logon_notifications();
    if (config.redirect.enabled && config.redirect.after_activation && activations == 1) send_redirect();
    if (index < config.drop_connections) {   // (the connection breaks: no error info, no ultimatum)
      record();
      closing = true;
      return;
    }
    if (config.reactivate && activations == 1) {
      share_control(6, {0, 0, 0, 0, 1, 0, 0});   // Deactivate All (shareId, lengthSourceDescriptor, source)
      return demand_active(1024, 768);
    }
    if (config.graphics && activations == 1) return graphics();
    if (config.rail && activations == 1) return rail_handshake();
    if (config.display) {
      if (activations == 1) return display_control();
      return finish();   // (the reactivation at the layout's size)
    }
    if (!config.exercise) return finish();
    updates();
  }

  void updates() {
    compressing = config.compression >= 0;
    // A fast-path bitmap update: 4 x 2 uncompressed at 32 bits per pixel, bottom row first.
    Bytes bitmap;
    le16(bitmap, 1), le16(bitmap, 1);
    le16(bitmap, 10), le16(bitmap, 20), le16(bitmap, 13), le16(bitmap, 21), le16(bitmap, 4), le16(bitmap, 2), le16(bitmap, 32), le16(bitmap, 0), le16(bitmap, 32);
    for (int y = 1; y >= 0; --y)
      for (int x = 0; x < 4; ++x) add(bitmap, {uint8_t(0x10 * x), uint8_t(0x40 * y), 0x80, 0});   // B G R x
    fast_path(1, bitmap);
    // A slow-path bitmap update: 4 x 2 interleaved at 16 bits per pixel without the compression header, one colour run of 8 (red).
    Bytes slow;
    le16(slow, 1), le16(slow, 1);
    le16(slow, 100), le16(slow, 50), le16(slow, 103), le16(slow, 51), le16(slow, 4), le16(slow, 2), le16(slow, 16), le16(slow, 0x0401), le16(slow, 3);
    add(slow, {0x68, 0x00, 0xF8});
    share_data(2, slow);
    // A colour pointer (24 bpp, 2 x 2, opaque blue), hidden, then brought back from the cache.
    Bytes pointer;
    le16(pointer, 0), le16(pointer, 1), le16(pointer, 1), le16(pointer, 2), le16(pointer, 2), le16(pointer, 4), le16(pointer, 12);
    for (int i = 0; i < 2; ++i) add(pointer, {0xFF, 0, 0, 0xFF, 0, 0});
    add(pointer, {0, 0, 0, 0});
    fast_path(9, pointer);
    fast_path(5, {});
    fast_path(10, {0, 0});
    share_data(34, {0xE8, 3, 0, 0, 0xC8, 0, 0, 0});   // Play Sound
    // Surface commands: a frame of RemoteFX (100 x 70 at (200, 100), image mode, RLGR3), NSCodec (40 x 30 at (320, 100), bottom-up, colour
    // loss 2 and subsampling) and an uncompressed picture (4 x 2 at (380, 100), bottom-up), between frame markers.
    {
      Bytes cmds;
      le16(cmds, 4), le16(cmds, 0), le32(cmds, 77);   // Frame Marker: begin frame 77
      auto bits = [&](uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t codec, const Bytes& data) {
        le16(cmds, 1), le16(cmds, x), le16(cmds, y), le16(cmds, x + w), le16(cmds, y + h);
        cmds.push_back(32), cmds.push_back(0), cmds.push_back(0), cmds.push_back(codec);
        le16(cmds, w), le16(cmds, h), le32(cmds, uint32_t(data.size()));
        add(cmds, data);
      };
      bits(200, 100, 100, 70, 3, rfxref::encode_picture(surface_picture(100, 70), 100, 70, {{0, 0, 100, 70}}, true, true));
      std::vector<uint32_t> nsc = surface_picture(40, 30), flipped(nsc.size());
      for (uint32_t y = 0; y < 30; ++y) std::copy(nsc.begin() + (29 - y) * 40, nsc.begin() + (30 - y) * 40, flipped.begin() + y * 40);
      bits(320, 100, 40, 30, 1, rfxref::nsc_encode(flipped, 40, 30, 2, true));
      Bytes raw;
      for (int y = 1; y >= 0; --y)
        for (int x = 0; x < 4; ++x) add(raw, {uint8_t(0x20 * x), uint8_t(0x70 * y), 0x33, 0xFF});
      bits(380, 100, 4, 2, 0, raw);
      le16(cmds, 4), le16(cmds, 1), le32(cmds, 77);   // end frame 77
      fast_path(4, cmds);
    }
    // Drawing orders, fast-path: an OpaqueRect, a revision 2 Cache Bitmap and its MemBlt, a revision 2 Cache Glyph and a GlyphIndex.
    {
      Bytes o;
      le16(o, 5);
      o.push_back(0x09), o.push_back(0x0A), o.push_back(0x7F);   // TS_STANDARD | TS_TYPE_CHANGE, OpaqueRect, all seven fields
      le16(o, 500), le16(o, 300), le16(o, 40), le16(o, 20), add(o, {0x11, 0x22, 0x33});
      Bytes bmp;   // 2 x 2 at 32 bits, bottom row first: blue, white; red, green
      if (config.persistent) le32(bmp, uint32_t(kPersistentKey)), le32(bmp, uint32_t(kPersistentKey >> 32));   // (CBR2_PERSISTENT_KEY_PRESENT)
      bmp.push_back(2), bmp.push_back(2), bmp.push_back(16), bmp.push_back(5);
      add(bmp, {0xFF, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0xFF, 0, 0, 0xFF, 0, 0});
      o.push_back(0x03), le16(o, uint32_t(bmp.size() - 7)), le16(o, 0 | 6 << 3 | (config.persistent ? 0x02 << 7 : 0)), o.push_back(4), add(o, bmp);   // cache 0, CBR2_32BPP
      o.push_back(0x09), o.push_back(0x0D), le16(o, 0x01FF);    // MemBlt, all nine fields
      le16(o, 0), le16(o, 550), le16(o, 300), le16(o, 2), le16(o, 2), o.push_back(0xCC), le16(o, 0), le16(o, 0), le16(o, 5);
      if (config.persistent_memblt) {   // A MemBlt of cache 0 entry 0 at (600, 300): the fields that change, nLeftRect and cacheIndex.
        o.push_back(0x01), le16(o, 0x0102), le16(o, 600), le16(o, 0);
        ++o[0];
      }
      const Bytes glyph = {1, 0, 0, 8, 2, 0xFF, 0x81, 0, 0};    // index 1 at (0, 0), 8 x 2
      o.push_back(0x03), le16(o, uint32_t(glyph.size() - 7)), le16(o, 3 | 1 << 8), o.push_back(3), add(o, glyph);   // cache 3, one glyph
      // GlyphIndex: cacheId, BackColor (the text), the background rectangle (inclusive), X, Y, the glyph with its offset.
      o.push_back(0x09), o.push_back(0x1B), o.push_back(0xD1), o.push_back(0x03), o.push_back(0x38);
      o.push_back(3), add(o, {0xFF, 0xFF, 0xFF}), le16(o, 560), le16(o, 300), le16(o, 567), le16(o, 301), le16(o, 560), le16(o, 300);
      add(o, {2, 1, 0});
      fast_path(0, o);
      // GDI+ remoting: a Draw GDI+ End with an EmfPlusFillRects (8-byte record header, a solid colour, 10 x 5 at (600, 340)), then one whose
      // cbTotalEmfSize is wrong: the client answers that with the GDI+ Error PDU and draws no more GDI+ (the second rectangle stays out).
      const auto gdip = [&](float x, uint32_t emf_extra) {
        Bytes rec;
        le16(rec, 0x400A), le16(rec, 0x8000), le32(rec, 32);
        const float f[4] = {x, 340, 10, 5};
        le32(rec, 0xFF445566), le32(rec, 1);
        for (float v : f) {
          uint32_t bits;
          memcpy(&bits, &v, 4);
          le32(rec, bits);
        }
        Bytes g;
        le16(g, 1);
        g.push_back(0x07 << 2 | 0x02), g.push_back(0), le16(g, uint32_t(rec.size())), le32(g, uint32_t(rec.size())), le32(g, uint32_t(rec.size()) + emf_extra);
        add(g, rec);
        fast_path(0, g);
      };
      gdip(600, 0);
      gdip(620, 4);
      // Slow-path: a LineTo (R2_COPYPEN, red).
      Bytes slow;
      le16(slow, 0), le16(slow, 0), le16(slow, 1), le16(slow, 0);
      slow.push_back(0x09), slow.push_back(0x09), le16(slow, 0x035E);
      le16(slow, 500), le16(slow, 330), le16(slow, 520), le16(slow, 330), slow.push_back(13), slow.push_back(1), add(slow, {0xFF, 0, 0});
      share_data(2, slow);
    }
    if (clip) {
      clipboard(7, 0, {1, 0, 0, 0, 1, 0, 12, 0, 2, 0, 0, 0, 0x02 | 0x04 | 0x08, 0, 0, 0});   // capabilities: version 2, long format names (and more)
      clipboard(1, 0, {});                                                                    // Monitor Ready
    }
  }

  // --- dynamic virtual channels and display control
  void dynvc(const Bytes& pdu) { channel(dynvc_id, pdu); }
  void display_control() {
    if (!dynvc_id) return error("no drdynvc channel");
    dynvc({0x50, 0x00, 0x03, 0x00, 0, 0, 0, 0, 0, 0, 0, 0});   // DYNVC_CAPS_VERSION3
    Bytes create = {0x10, 3};                                   // DYNVC_CREATE_REQ, a 1-byte ChannelId
    const std::string name = "Microsoft::Windows::RDS::DisplayControl";
    create.insert(create.end(), name.begin(), name.end());
    create.push_back(0);
    dynvc(create);
  }
  // The graphics pipeline on dynamic channel 4.
  void graphics() {
    if (!dynvc_id) return error("no drdynvc channel");
    dynvc({0x50, 0x00, 0x03, 0x00, 0, 0, 0, 0, 0, 0, 0, 0});
    Bytes create = {0x10, 4};
    const std::string name = "Microsoft::Windows::RDS::Graphics";
    create.insert(create.end(), name.begin(), name.end());
    create.push_back(0);
    dynvc(create);
  }
  static void gfx_pdu(Bytes& out, uint16_t command, const Bytes& body) {
    le16(out, command), le16(out, 0), le32(out, uint32_t(8 + body.size()));
    add(out, body);
  }
  void graphics_data(const Bytes& m) {
    // The client's PDUs, not compressed (one each here).
    if (m.size() < 8 || get32(&m[4]) != m.size()) return error("a graphics PDU of the wrong length");
    const uint16_t command = uint16_t(get16(&m[0]));
    const Bytes body(m.begin() + 8, m.end());
    if (command == 0x12) {   // RDPGFX_CAPS_ADVERTISE
      if (body.size() < 2) return error("a short caps advertise");
      results.gfx_cap_sets = int(get16(&body[0]));
      for (size_t at = 2; at + 8 <= body.size();) {
        results.gfx_has_106 |= get32(&body[at]) == 0x000A0600;
        at += 8 + get32(&body[at + 4]);
      }
      // Caps Confirm (10.6, the small cache), Reset Graphics to 640 x 480, a 64 x 32 surface at (100, 50) filled in frame 9, as one
      // RDP_SEGMENTED_DATA of one segment, not compressed.
      Bytes pdus, b;
      le32(b, 0x000A0600), le32(b, 4), le32(b, 0x02);
      gfx_pdu(pdus, 0x13, b);
      b.clear();
      le32(b, 640), le32(b, 480), le32(b, 1), le32(b, 0), le32(b, 0), le32(b, 639), le32(b, 479), le32(b, 1);
      b.resize(332, 0);
      gfx_pdu(pdus, 0x0E, b);
      Bytes msg = {0x30, 4, 0xE0, 0x04};
      add(msg, pdus);
      dynvc(msg);
      pdus.clear(), b.clear();
      le16(b, 1), le16(b, 64), le16(b, 32), b.push_back(0x20);   // Create Surface, XRGB
      gfx_pdu(pdus, 0x09, b);
      b.clear();
      le16(b, 1), le16(b, 0), le32(b, 100), le32(b, 50);         // Map Surface To Output
      gfx_pdu(pdus, 0x0F, b);
      b.clear();
      le32(b, 0), le32(b, 9);                                     // Start Frame
      gfx_pdu(pdus, 0x0B, b);
      b.clear();
      le16(b, 1), le32(b, 0x00336699), le16(b, 2);                // Solid Fill: the surface, then a square inside it
      le16(b, 0), le16(b, 0), le16(b, 64), le16(b, 32);
      le16(b, 8), le16(b, 4), le16(b, 16), le16(b, 12);
      gfx_pdu(pdus, 0x04, b);
      b.clear();
      le32(b, 9);                                                 // End Frame
      gfx_pdu(pdus, 0x0C, b);
      msg = {0x30, 4, 0xE0, 0x04};
      add(msg, pdus);
      return dynvc(msg);
    }
    if (command == 0x10) {   // RDPGFX_CACHE_IMPORT_OFFER: empty
      if (body.size() != 2 || get16(&body[0]) != 0) return error("a cache import offer that is not empty");
      results.gfx_import_offer = true;
      return;
    }
    if (command == 0x0D) {   // RDPGFX_FRAME_ACKNOWLEDGE
      if (body.size() != 12) return error("a frame acknowledge of the wrong size");
      ++results.gfx_acks;
      results.gfx_ack_frame = get32(&body[4]), results.gfx_ack_total = get32(&body[8]);
      return finish();
    }
    error("an unexpected graphics PDU");
  }
  void dynvc_data(const Bytes& d) {
    if (d.size() < 9) return error("a short drdynvc chunk");
    const uint32_t total = get32(&d[0]), flags = get32(&d[4]);
    if ((flags & 3) != 3 || total != d.size() - 8) return error("a drdynvc message in pieces");
    const Bytes m(d.begin() + 8, d.end());
    const uint8_t command = m[0] >> 4;
    if (command == 5) {   // DYNVC_CAPS_RSP
      if (m.size() != 4) return error("a DYNVC_CAPS_RSP of the wrong size");
      results.dvc_version = get16(&m[2]);
      return;
    }
    if (command == 1 && m.size() == 6 && m[1] == 4) {   // the graphics pipeline's DYNVC_CREATE_RSP
      results.gfx_create_status = get32(&m[2]);
      return;
    }
    if (command == 3 && m.size() >= 2 && m[1] == 4) return graphics_data(Bytes(m.begin() + 2, m.end()));
    if (command == 1) {   // DYNVC_CREATE_RSP
      if (m.size() != 6 || m[1] != 3) return error("a DYNVC_CREATE_RSP of the wrong size");
      results.dvc_create_status = get32(&m[2]);
      // DISPLAYCONTROL_CAPS_PDU: 16 monitors, 8192 x 8192 each.
      Bytes caps = {0x30, 3};
      le32(caps, 5), le32(caps, 20), le32(caps, 16), le32(caps, 8192), le32(caps, 8192);
      return dynvc(caps);
    }
    if (command == 3) {   // DYNVC_DATA: the Monitor Layout PDU
      if (m.size() < 2 || m[1] != 3) return error("dynamic channel data on another channel");
      const Bytes pdu(m.begin() + 2, m.end());
      if (pdu.size() != 56 || get32(&pdu[0]) != 2 || get32(&pdu[4]) != 56 || get32(&pdu[8]) != 40 || get32(&pdu[12]) != 1) return error("a monitor layout that is not valid");
      ++results.layouts;
      results.layout_flags = get32(&pdu[16]);
      results.layout_width = get32(&pdu[28]);
      results.layout_height = get32(&pdu[32]);
      if (get32(&pdu[20]) != 0 || get32(&pdu[24]) != 0 || get32(&pdu[48]) != 100 || get32(&pdu[52]) != 100) return error("a monitor layout with the wrong fields");
      // The server resizes its desktop: a Deactivate All and the capability exchange at the new size.
      share_control(6, {0, 0, 0, 0, 1, 0, 0});
      return demand_active(uint16_t(results.layout_width), uint16_t(results.layout_height));
    }
    error("an unexpected drdynvc PDU");
  }

  void clipboard_data(const Bytes& d) {
    if (d.size() < 8) return error("a short channel PDU");
    const uint32_t total = get32(&d[0]), flags = get32(&d[4]);
    if ((flags & 3) != 3 || total != d.size() - 8) return error("a clipboard message in pieces");
    const Bytes m(d.begin() + 8, d.end());
    if (m.size() < 8 || get32(&m[4]) != m.size() - 8) return error("a clipboard message with the wrong length");
    const uint32_t type = get16(&m[0]), msg_flags = get16(&m[2]);
    const Bytes body(m.begin() + 8, m.end());
    switch (type) {
      case 7:   // Clipboard Capabilities
        if (body.size() < 16 || get16(&body[0]) != 1 || get16(&body[4]) != 1 || get32(&body[8]) != 2) return error("the wrong clipboard capabilities");
        return;
      case 2:   // Format List
        ++results.clipboard_format_lists;
        clipboard(3, 1, {});   // the response
        if (!body.empty()) {   // the client has text: ask for it
          if (get32(&body[0]) != 13) return error("a format list without CF_UNICODETEXT");
          clipboard(4, 0, {13, 0, 0, 0});
          return;
        }
        if (!exercised) config.flood ? flood() : exercise();
        return;
      case 3:   // Format List Response
        if (msg_flags != 1) return error("the client refused the format list");
        return;
      case 4:   // Format Data Request (the server's text)
        if (body.size() != 4 || get32(&body[0]) != 13) return error("a data request for another format");
        clip_data_asked = true;
        {
          Bytes text = utf16("h\xE9llo\r\nworld");
          text[2] = 0xE9;   // (U+00E9)
          le16(text, 0);
          clipboard(5, 1, text);
        }
        return;
      case 5:   // Format Data Response (the client's text)
        if (msg_flags != 1) return error("the client's data response failed");
        results.clipboard_from_client = from_utf16(body.data(), body.size());
        return maybe_finish();
      default:
        return error("an unexpected clipboard message " + std::to_string(type));
    }
  }

  void exercise() {
    exercised = true;
    // The server's clipboard has text.
    Bytes list;
    le32(list, 13);
    le16(list, 0);
    clipboard(2, 0, list);
    // Input from the user, all queued now and sent by the session's thread in order.
    session->key(0x04, true, 0);
    session->key(0x04, false, 0);
    session->key(0x48, true, 0);    // Pause
    session->key(0x50, true, 0);    // Left arrow (extended)
    session->pointer(5, 6, 0);
    session->pointer(5, 6, button::kLeft);
    session->pointer(5, 6, 0);
    session->pointer(9999, -5, button::kBack);
    session->wheel(5, 6, 0, -1, 0);
    session->type_character(0x1F600);
    session->send_ctrl_alt_del();
    session->sync_locks(true, false, true);
    session->set_clipboard("local\ntext");
    session->refresh();
    session->set_visible(false);
    session->set_visible(true);
  }

  // More than 4096 packets each way: the keys are updated in both directions.
  void flood() {
    exercised = true;
    for (int i = 0; i < 4200; ++i) fast_path(3, {});   // (Synchronize updates)
    Bytes bitmap;   // one pixel at 200,100 after the update
    le16(bitmap, 1), le16(bitmap, 1);
    le16(bitmap, 200), le16(bitmap, 100), le16(bitmap, 200), le16(bitmap, 100), le16(bitmap, 1), le16(bitmap, 1), le16(bitmap, 32), le16(bitmap, 0), le16(bitmap, 4);
    add(bitmap, {0x11, 0x22, 0x33, 0});
    fast_path(1, bitmap);
    flood_keys();
  }
  void flood_keys() {
    for (int i = 0; i < 2000; ++i) session->key(0x04, true, 0), session->key(0x04, false, 0);
  }

  void fast_path_input(const Bytes& p, size_t header) {
    uint32_t count = (p[0] >> 2) & 0x0F;
    size_t at = header;
    if (count == 0) count = p[at++];
    for (uint32_t i = 0; i < count; ++i) {
      if (at >= p.size()) return error("a short fast-path input PDU");
      const uint8_t e = p[at++], code = e >> 5, flags = e & 0x1F;
      char b[80];
      switch (code) {
        case 0:   // scancode
          snprintf(b, sizeof b, "key %02X%s%s%s", p[at], flags & 1 ? " up" : " down", flags & 2 ? " ext" : "", flags & 4 ? " ext1" : "");
          at += 1;
          if (config.flood) {
            const int keys = ++results.flood_keys;
            if (keys == 4000) flood_keys();
            if (keys == 8000) finish();
            continue;
          }
          break;
        case 1:
        case 2:
          snprintf(b, sizeof b, "%s %04X %u,%u", code == 1 ? "mouse" : "mousex", get16(&p[at]), get16(&p[at + 2]), get16(&p[at + 4]));
          at += 6;
          break;
        case 3:
          snprintf(b, sizeof b, "sync %u", flags);
          break;
        case 4:
          snprintf(b, sizeof b, "unicode %04X%s", get16(&p[at]), flags & 1 ? " up" : " down");
          at += 2;
          break;
        default:
          return error("an unknown fast-path input event");
      }
      results.input.push_back(b);
    }
    if (at != p.size()) error("bytes after the fast-path input events");
  }

  void slow_path_input(const Bytes& body) { results.input.push_back("slow input " + std::to_string(get16(&body[0]))); }

  // The exercise is over when the view was shown again and both clipboards went across.
  bool shown = false;
  void maybe_finish() {
    if (shown && clip_data_asked && !results.clipboard_from_client.empty()) finish();
  }

  // --- RemoteApp
  void rail_send(uint16_t type, const Bytes& body) {
    Bytes m;
    le16(m, type), le16(m, uint32_t(body.size() + 4));
    add(m, body);
    channel(rail_id, m);
  }
  void rail_handshake() {
    if (!rail_id) return error("no rail channel");
    Bytes b;
    le32(b, 9600), le32(b, rail::kHandshakeExSnapArrange);
    rail_send(rail::kHandshakeEx, b);
  }
  // Windowing orders, in one fast-path orders update.
  void window_orders(const std::vector<Bytes>& bodies) {
    Bytes u;
    le16(u, uint32_t(bodies.size()));
    for (const Bytes& body : bodies) {
      u.push_back(uint8_t(0x02 | (rail::kAltSecWindow << 2)));   // TS_SECONDARY (alternate) of type TS_ALTSEC_WINDOW
      le16(u, uint32_t(body.size() + 3));
      add(u, body);
    }
    fast_path(0, u);
  }
  static void rail_text(Bytes& v, const std::string& s) {
    le16(v, uint32_t(s.size() * 2));
    for (char c : s) le16(v, uint8_t(c));
  }
  static Bytes rail_window(uint32_t id, uint32_t owner, uint32_t style, uint32_t ex_style, const std::string& title, int32_t x, int32_t y, uint32_t w, uint32_t h) {
    using namespace rail;
    Bytes v;
    le32(v, kTypeWindow | kStateNew | kFieldOwner | kFieldStyle | kFieldShow | kFieldTitle | kFieldWindowOffset | kFieldWindowSize | kFieldVisibleOffset |
                kFieldVisibility);
    le32(v, id), le32(v, owner), le32(v, style), le32(v, ex_style);
    v.push_back(kShowNormal);
    rail_text(v, title);
    le32(v, uint32_t(x)), le32(v, uint32_t(y)), le32(v, w), le32(v, h);
    le32(v, uint32_t(x)), le32(v, uint32_t(y));
    le16(v, 1), le16(v, 0), le16(v, 0), le16(v, w), le16(v, h);
    return v;
  }
  void rail_windows() {
    using namespace rail;
    std::vector<Bytes> orders;
    orders.push_back(rail_window(0x10, 0, 0x16CF0000, 0x00040100, "Untitled - Notepad", 100, 50, 400, 300));
    // Its icon: 2 x 2 at 32 bits per pixel with alpha (bottom-up), cached in cache 0, entry 1.
    Bytes icon;
    le32(icon, kTypeWindow | kOrderIcon);
    le32(icon, 0x10);
    le16(icon, 1), icon.push_back(0), icon.push_back(32), le16(icon, 2), le16(icon, 2), le16(icon, 8), le16(icon, 16);
    add(icon, Bytes(8, 0));
    add(icon, {0, 0, 0xFF, 0xFF, 0, 0xFF, 0, 0xFF, 0xFF, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    orders.push_back(icon);
    // The same picture as the big icon, from the cache.
    Bytes cached;
    le32(cached, kTypeWindow | kOrderCachedIcon | kFieldIconBig);
    le32(cached, 0x10);
    le16(cached, 1), cached.push_back(0);
    orders.push_back(cached);
    // A menu: a popup tool window owned by the main one.
    orders.push_back(rail_window(0x11, 0x10, 0x96000000, 0x00000188, "", 110, 80, 150, 120));
    // A notification icon with a tooltip and a balloon.
    Bytes tray;
    le32(tray, kTypeNotify | kStateNew | kFieldNotifyVersion | kFieldNotifyTip | kFieldNotifyInfoTip | kFieldNotifyState | kOrderIcon);
    le32(tray, 0x10), le32(tray, 1), le32(tray, 4);
    rail_text(tray, "Notepad helper");
    le32(tray, 5000), le32(tray, kBalloonInfo);
    rail_text(tray, "Saved");
    rail_text(tray, "Notepad");
    le32(tray, 0);
    le16(tray, 0xFFFF), tray.push_back(0xFF), tray.push_back(24), le16(tray, 1), le16(tray, 1), le16(tray, 2), le16(tray, 4);
    add(tray, {0, 0}), add(tray, {0x10, 0x20, 0x30, 0});
    orders.push_back(tray);
    // The desktop: the main window active, the popup on top of it.
    Bytes desk;
    le32(desk, kTypeDesktop | kFieldDesktopHooked | kFieldDesktopActiveWindow | kFieldDesktopZOrder);
    le32(desk, 0x10);
    desk.push_back(2), le32(desk, 0x11), le32(desk, 0x10);
    orders.push_back(desk);
    window_orders(orders);
    // What the main window may be sized to.
    Bytes mm;
    le32(mm, 0x10);
    for (int v : {1280, 720, 0, 0, 120, 90, 1000, 700}) le16(mm, uint32_t(v));
    rail_send(kMinMaxInfo, mm);
  }
  void rail_data(const Bytes& d) {
    using namespace rail;
    if (d.size() < 8) return error("a short channel PDU");
    const uint32_t total = get32(&d[0]), flags = get32(&d[4]);
    if ((flags & 3) != 3 || total != d.size() - 8) return error("a rail message in pieces");
    for (size_t at = 8; at < d.size();) {
      if (at + 4 > d.size()) return error("a short rail header");
      const uint16_t type = uint16_t(get16(&d[at])), length = uint16_t(get16(&d[at + 2]));
      if (length < 4 || at + length > d.size()) return error("a rail PDU of the wrong length");
      const Bytes b(d.begin() + long(at) + 4, d.begin() + long(at) + length);
      at += length;
      results.rail_pdus.push_back(type);
      char text[96];
      switch (type) {
        case kExec: {
          if (b.size() < 8) return error("a short Client Execute");
          const size_t e = get16(&b[2]), w = get16(&b[4]), g = get16(&b[6]);
          if (8 + e + w + g != b.size()) return error("a Client Execute of the wrong lengths");
          results.rail_exec_flags = uint16_t(get16(&b[0]));
          results.rail_exe = from_utf16(&b[8], e);
          results.rail_dir = from_utf16(&b[8 + e], w);
          results.rail_args = from_utf16(&b[8 + e + w], g);
          // Before it: Handshake, Client Information, the system parameters (high contrast, 4 flags, work area, taskbar, display), Language/IME.
          const std::vector<uint16_t> start = {kHandshake, kClientStatus, kSysParam, kSysParam, kSysParam, kSysParam, kSysParam, kSysParam, kSysParam,
                                               kSysParam, kLanguageImeInfo, kExec};
          results.rail_start_ok = results.rail_pdus == start;
          Bytes r;
          le16(r, results.rail_exec_flags), le16(r, config.exec_result), le32(r, config.exec_result ? 0x80070002 : 0), le16(r, 0);
          rail_text(r, results.rail_exe);
          rail_send(kExecResult, r);
          if (config.exec_result == 0) rail_windows();
          break;
        }
        case kSysParam:
          if (b.size() >= 12 && get32(&b[0]) == kSpiSetWorkArea) results.rail_work_right = get16(&b[8]), results.rail_work_bottom = get16(&b[10]);
          break;
        case kActivate:
          if (b.size() != 5) return error("an Activate of the wrong length");
          snprintf(text, sizeof text, "activate %X %u", get32(&b[0]), b[4]);
          results.rail_commands.push_back(text);
          break;
        case kSysCommand:
          if (b.size() != 6) return error("a System Command of the wrong length");
          snprintf(text, sizeof text, "syscommand %X %X", get32(&b[0]), get16(&b[4]));
          results.rail_commands.push_back(text);
          if (get16(&b[4]) == kScClose) {   // the program closes: its windows and its icon go, and the session ends
            std::vector<Bytes> orders;
            Bytes gone;
            le32(gone, kTypeNotify | kStateDeleted), le32(gone, 0x10), le32(gone, 1);
            orders.push_back(gone);
            for (uint32_t id : {0x11u, 0x10u}) {
              gone.clear();
              le32(gone, kTypeWindow | kStateDeleted), le32(gone, id);
              orders.push_back(gone);
            }
            window_orders(orders);
            return finish();
          }
          break;
        case kWindowMove: {
          if (b.size() != 12) return error("a Window Move of the wrong length");
          const int l = int16_t(get16(&b[4])), t = int16_t(get16(&b[6])), r = int16_t(get16(&b[8])), bt = int16_t(get16(&b[10]));
          snprintf(text, sizeof text, "move %X %d,%d-%d,%d", get32(&b[0]), l, t, r, bt);
          results.rail_commands.push_back(text);
          // The server moves it, and says so.
          Bytes moved;
          le32(moved, kTypeWindow | kFieldWindowOffset | kFieldWindowSize);
          le32(moved, get32(&b[0]));
          le32(moved, uint32_t(l)), le32(moved, uint32_t(t)), le32(moved, uint32_t(r - l)), le32(moved, uint32_t(bt - t));
          window_orders({moved});
          break;
        }
        case kNotifyEvent:
          if (b.size() != 12) return error("a Notify Event of the wrong length");
          snprintf(text, sizeof text, "notify %X %u %X", get32(&b[0]), get32(&b[4]), get32(&b[8]));
          results.rail_commands.push_back(text);
          break;
        case kHandshake:
        case kClientStatus:
        case kLanguageImeInfo:
          break;
        default:
          snprintf(text, sizeof text, "rail %X", type);
          results.rail_commands.push_back(text);
          break;
      }
    }
  }

  void finish() {
    record();
    if (config.final_error) {
      Bytes e;
      le32(e, config.final_error);
      share_data(47, e);
    }
    closing = true;
  }
};

// A KDC or a password service (krb_test's) behind a TCP connection: RFC 4120 7.2.2's four-byte length before each message.
struct KdcPeer final : fakenet::IPeer {
  krb_test::FakeKdc* kdc = nullptr;
  krb_test::FakeKpasswd* kpasswd = nullptr;
  std::vector<uint8_t> got;
  bool on_data(const std::vector<uint8_t>& data, std::vector<uint8_t>& out) override {
    got.insert(got.end(), data.begin(), data.end());
    if (got.size() < 4) return true;
    const size_t n = size_t(got[0]) << 24 | size_t(got[1]) << 16 | size_t(got[2]) << 8 | got[3];
    if (got.size() < 4 + n) return true;
    const Bytes request(got.begin() + 4, got.begin() + 4 + long(n));
    const Bytes answer = kpasswd ? kpasswd->handle(request) : kdc->handle(request);
    const size_t m = answer.size();
    out.insert(out.end(), {uint8_t(m >> 24), uint8_t(m >> 16), uint8_t(m >> 8), uint8_t(m)});
    out.insert(out.end(), answer.begin(), answer.end());
    return false;
  }
};

struct Host final : ISessionHost {
  std::vector<std::string> new_passwords;   // the answers to the password-change questions
  std::vector<std::string> refusals;        // what each password-change question said
  int password_asked = 0;
  bool ask_new_password(const PasswordChangeQuestion& q, String* out) override {
    refusals.emplace_back(q.refusal.data(), q.refusal.size());
    if (size_t(password_asked) >= new_passwords.size()) {
      ++password_asked;
      return false;
    }
    const std::string& p = new_passwords[size_t(password_asked++)];
    return out->assign(StringView(p.data(), p.size()));
  }
  std::vector<std::pair<std::string, std::string>> answers;   // (user, password) for each question
  int asked = 0, identity_asked = 0, changes = 0;
  bool asked_failed = false;
  bool accept_identity = false, key_only = false, saw_reconnecting = false;
  std::vector<std::string> identity_hosts;
  RemoteSession* session = nullptr;
  void session_changed() override {
    ++changes;
    if (session && session->state() == SessionState::Reconnecting) saw_reconnecting = true;
  }
  bool ask_credentials(CredentialFields, bool failed, Credentials* credentials) override {
    asked_failed |= failed;
    if (size_t(asked) >= answers.size()) {
      ++asked;
      return false;
    }
    const auto& a = answers[size_t(asked++)];
    return credentials->user.assign(StringView(a.first.data(), a.first.size())) && credentials->password.assign(StringView(a.second.data(), a.second.size()));
  }
  bool ask_identity(const IdentityQuestion& q) override {
    ++identity_asked;
    key_only |= q.key_only;
    identity_hosts.emplace_back(q.host.data(), q.host.size());
    return accept_identity;
  }
};

struct Run {
  TestAllocator a;
  vpntest::TestPki pki;
  CounterRandom random;
  RsaKey rsa;
  Results results;
  Host host;
  SessionState state = SessionState::Idle;
  SessionError error = SessionError::None;
  std::string detail, security, clipboard;
  uint32_t width = 0, height = 0;
  std::vector<uint32_t> pixels;
  RemoteCursor* cursor = nullptr;
  uint32_t cursor_w = 0, cursor_h = 0, cursor_hot = 0;
  bool cursor_hidden = true, have_cursor = false, bell = false;
  std::vector<std::pair<std::string, Config>> extra;   // more servers: "host:port" and how they behave
  krb_test::TestDomain* domain = nullptr;   // the domain's KDC at test:88 and its password service at test:464 (the realm of rdp.test)
  std::vector<std::string> connects;
  uint32_t session_id = 0, redirections = 0, reconnections = 0, method = 0, level = 0;
  // RemoteApp: what the interface's side saw of the windows (the model's), and what it was left with.
  struct Rail {
    bool exec_answered = false, windows_seen = false, moved = false;
    RemoteExecResult exec;
    std::string exec_exe, title, tip, balloon_title, balloon_text, app_failure;
    uint32_t popup_owner = 0, popup_style = 0, active = 0, server_build = 0, handshake_flags = 0, icon_w = 0, big_w = 0, tray_icon_w = 0;
    uint32_t small_pixel = 0;
    std::vector<uint32_t> order;   // bottom first
    uint32_t windows_left = 99;
    uint64_t tray_left = 99;
  } rail;
  filesystem::IFileSystem* files = nullptr;   // the system's files (none: no persistent bitmap caches)
};

RsaKey* g_rsa = nullptr;

void run_session(Run& run, const Config& config, const char* user = "CORP\\alice", const char* password = "S3cret!") {
  {
    fakenet::FakeNetwork net(run.a);
    crypto::TrustStore roots(run.a);
    CHECK(roots.add(ConstByteView(run.pki.ca_der.data(), run.pki.ca_der.size())));
    SessionEnvironment env;
    env.network = &net;
    env.random = &run.random;
    env.roots = &roots;
    env.unix_seconds = &test_time;
    env.files = run.files;
    UniquePointer<RemoteSession> session = make_rdp_session(run.a, env, run.host);
    CHECK(bool(session));
    net.serve("rdp.test:3389", [&]() {
      auto server = std::make_unique<RdpServer>(run.a, run.pki, config, run.results);
      server->session = session.get();
      server->license_key = g_rsa;
      return std::unique_ptr<fakenet::IPeer>(std::move(server));
    });
    for (const auto& e : run.extra) {
      const Config* c = &e.second;
      net.serve(e.first, [&run, &session, c]() {
        auto server = std::make_unique<RdpServer>(run.a, run.pki, *c, run.results);
        server->session = session.get();
        server->license_key = g_rsa;
        return std::unique_ptr<fakenet::IPeer>(std::move(server));
      });
    }
    if (run.domain) {
      run.domain->kdc.now = int64_t(test_time(nullptr));
      // (found first by the computer's DNS domain for "CORP"; once the KDC names its realm, by that realm's name)
      for (const char* host : {"test", "corp.example.com"}) {
        net.serve(std::string(host) + ":88", [&run]() {
          auto peer = std::make_unique<KdcPeer>();
          peer->kdc = &run.domain->kdc;
          return std::unique_ptr<fakenet::IPeer>(std::move(peer));
        });
        net.serve(std::string(host) + ":464", [&run]() {
          auto peer = std::make_unique<KdcPeer>();
          peer->kpasswd = &run.domain->kpasswd;
          return std::unique_ptr<fakenet::IPeer>(std::move(peer));
        });
      }
    }
    run.host.session = session.get();
    // RemoteApp: the model, as the Remote Desktop window keeps it (it outlives the session).
    std::unique_ptr<RemoteApps> apps;
    if (config.rail) {
      apps = std::make_unique<RemoteApps>(run.a);
      CHECK(apps->set_program("||notepad", "%HOMEDRIVE%%HOMEPATH%", "C:\\notes.txt", false));
      RemoteApps::Parameters p = apps->parameters();
      p.display = rail::Rect{0, 0, 1280, 720}, p.work = rail::Rect{0, 0, 1280, 680}, p.taskbar = rail::Rect{0, 680, 1280, 720};
      apps->set_parameters(p);
      apps->attach(session.get(), &session->framebuffer(), nullptr, nullptr);   // (input goes through the model to the session, as from the frames)
    }
    SessionSettings settings;
    settings.remote_apps = apps.get();
    settings.host = "rdp.test";
    settings.user = user;
    settings.password = password;
    settings.width = 1280;
    settings.height = 720;
    // A watchdog: a session that has not ended after 30 seconds is a hang (a failure), and is ended so the test goes on.
    std::mutex m;
    std::condition_variable cv;
    bool over = false, timed_out = false;
    std::thread watchdog([&] {
      std::unique_lock<std::mutex> lock(m);
      if (!cv.wait_for(lock, std::chrono::seconds(30), [&] { return over; })) {
        timed_out = true;
        session->disconnect();
      }
    });
    std::thread resizer;
    if (config.display)
      resizer = std::thread([&] {
        // As the window does: once the session can resize, the view's size, asked for twice (a drag), then a third that settles.
        for (int i = 0; i < 3000; ++i) {
          {
            std::lock_guard<std::mutex> lock(m);
            if (over) return;
          }
          if (session->state() == SessionState::Connected && session->can_resize()) {
            // (back to back: the fake stack's clock moves a millisecond each time it is read, so a pause here could outlast the settling
            // time; the settling itself is tested with a clock of its own in RdpChannelsTest)
            (void)session->request_size(1100, 700);
            (void)session->request_size(1281, 801);
            return;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
      });
    std::thread railer;
    if (config.rail)
      railer = std::thread([&] {
        // As the desktop does: waits for the windows, reads them, then works them through the model.
        RemoteApps& model = *apps;
        Run::Rail& out = run.rail;
        auto done = [&] {
          std::lock_guard<std::mutex> lock(m);
          return over;
        };
        auto wait_for = [&](auto&& ready) {
          for (int i = 0; i < 2000 && !done(); ++i) {
            if (ready()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
          }
          return false;
        };
        RemoteWindowInfo info;
        if (!wait_for([&] { return model.exec_answered(&out.exec, nullptr); })) return;
        out.exec_answered = true;
        String text(run.a);
        (void)model.exec_answered(&out.exec, &text);
        out.exec_exe.assign(text.view().data(), text.size());
        out.server_build = model.server_build();
        out.handshake_flags = model.handshake_flags();
        if (out.exec.result != 0) {   // (the window tells the user and ends the session)
          session->disconnect();
          return;
        }
        if (!wait_for([&] { return model.window_count() == 2 && model.window(0x10, &info, nullptr) && info.has_min_max; })) return;
        out.windows_seen = true;
        (void)model.window(0x10, &info, &text);
        out.title.assign(text.view().data(), text.size());
        RemoteWindowInfo popup;
        (void)model.window(0x11, &popup, nullptr);
        out.popup_owner = popup.owner, out.popup_style = popup.style;
        out.active = model.active_window();
        List<uint32_t> ids(run.a);
        model.windows(&ids);
        for (uint32_t id : ids) out.order.push_back(id);
        List<uint32_t> px(run.a);
        uint32_t w = 0, h = 0;
        if (model.icon(0x10, false, &px, &w, &h)) out.icon_w = w, out.small_pixel = px[0];
        if (model.icon(0x10, true, &px, &w, &h)) out.big_w = w;
        String tip(run.a), title(run.a), body(run.a);
        if (model.notify_icon(0x10, 1, &tip, &px, &w, &h)) out.tip.assign(tip.view().data(), tip.size()), out.tray_icon_w = w;
        uint32_t bw = 0, bi = 0, timeout = 0, flags = 0;
        if (model.take_balloon(&bw, &bi, &title, &body, &timeout, &flags))
          out.balloon_title.assign(title.view().data(), title.size()), out.balloon_text.assign(body.view().data(), body.size());
        // The frame's buttons and drags: activate, minimize, a move, a move smaller than the window may be (limited by Min Max Info), a click on
        // the notification icon, then close.
        // (the keyboard and the mouse of an active frame go to the session in the remote desktop's coordinates)
        model.key(0x04, true, 0);
        model.key(0x04, false, 0);
        model.pointer(130, 70, 0);
        bool ok = model.activate(0x10, true) && model.system_command(0x10, rail::kScMinimize) && model.move_window(0x10, rail::Rect{120, 60, 520, 360});
        ok = ok && wait_for([&] { return model.window(0x10, &info, nullptr) && info.x == 120; });
        out.moved = ok;
        ok = ok && model.move_window(0x10, rail::Rect{120, 60, 170, 80}) && model.notify_event(0x10, 1, rail::kNinSelect) &&
             model.system_command(0x10, rail::kScClose);
        if (!ok) out.app_failure = "a request could not be queued";
      });
    (void)session->run(settings);
    {
      std::lock_guard<std::mutex> lock(m);
      over = true;
    }
    cv.notify_all();
    watchdog.join();
    if (resizer.joinable()) resizer.join();
    if (railer.joinable()) railer.join();
    if (apps) {
      apps->detach();
      run.rail.windows_left = apps->window_count();
      List<RemoteNotifyIcon> tray(run.a);
      apps->notify_icons(&tray);
      run.rail.tray_left = tray.count();
    }
    CHECK(!timed_out);
    if (timed_out) printf("  the session hung (damage index %d)\n", config.damage_index);
    run.state = session->state();
    run.error = session->error();
    String text(run.a);
    if (session->copy_detail(&text)) run.detail.assign(text.view().data(), text.size());
    if (session->copy_security(&text)) run.security.assign(text.view().data(), text.size());
    if (session->take_clipboard(&text)) run.clipboard.assign(text.view().data(), text.size());
    run.bell = session->take_bell();
    {
      RemoteFramebuffer& fb = session->framebuffer();
      kernel::ScopedMutex lock(fb.mutex());
      run.width = fb.width();
      run.height = fb.height();
      run.pixels.clear();
      for (uint32_t y = 0; y < run.height; ++y) {
        const ArrayView<const uint32_t> row = static_cast<const RemoteFramebuffer&>(fb).span(0, y, run.width);
        run.pixels.insert(run.pixels.end(), row.data(), row.data() + row.size());
      }
    }
    RemoteCursor cursor(run.a);
    run.have_cursor = session->copy_cursor(&cursor);
    run.cursor_w = cursor.width;
    run.cursor_h = cursor.height;
    run.cursor_hidden = cursor.hidden;
    run.cursor_hot = cursor.hot_x * 100 + cursor.hot_y;
    const RdpSession* rdp = static_cast<const RdpSession*>(session.get());
    run.session_id = rdp->session_id();
    run.redirections = rdp->redirection_count();
    run.reconnections = rdp->reconnection_count();
    run.method = rdp->encryption_method();
    run.level = rdp->encryption_level();
    run.connects = net.connects;
    run.host.session = nullptr;
  }
}

uint32_t pixel(const Run& r, uint32_t x, uint32_t y) { return x < r.width && y < r.height ? r.pixels[size_t(y) * r.width + x] : 0xDEADBEEF; }

// The input of the exercise, in order.
bool input_as_expected(const Results& r) {
  const std::vector<std::string> expected = {
      "key 1E down", "key 1E up", "key 1D down ext1", "key 45 down", "key 4B down ext", "mouse 0800 5,6", "mouse 9000 5,6", "mouse 1000 5,6",
      "mousex 8001 1023,0", "mouse 0388 5,6", "unicode D83D down", "unicode D83D up", "unicode DE00 down", "unicode DE00 up",
      "key 1D down", "key 38 down", "key 53 down ext", "key 53 up ext", "key 38 up", "key 1D up", "sync 5", "refresh 0,0-1023,767", "hide", "show"};
  std::vector<std::string> got;
  for (const auto& e : r.input)
    if (e.rfind("slow input", 0) != 0) got.push_back(e);
  if (got != expected)
    for (size_t i = 0; i < got.size(); ++i) printf("  input %zu: %s\n", i, got[i].c_str());
  return got == expected;
}

void test_full_session(int compression) {
  if (compression < 0) printf("full session\n");
  else printf("full session, bulk compression type %d\n", compression);
  Run run;
  run.pki.make("rdp.test", run.random);
  Config config;
  config.compression = compression;
  run_session(run, config);
  const Results& r = run.results;
  if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
  CHECK(r.error.empty());
  CHECK(r.requested_protocols == (1 | 2 | 8));
  CHECK(r.cookie == "alice");
  CHECK(r.tls_done);
  CHECK(r.info_ok && r.info_user == "alice" && r.info_domain == "CORP" && r.info_password == "S3cret!");
  CHECK(r.confirm_actives == 2 && r.confirm_ok && r.finalizations == 2);
  CHECK(r.channel_compression);
  CHECK(compression < 0 ? r.compressed_sent == 0 : r.compressed_sent > 3);
  CHECK(run.state == SessionState::Disconnected);
  CHECK(run.error == SessionError::None);   // (the user signed out: the session ended normally)
  CHECK(run.detail == "The user signed out.");
  CHECK(run.security == "TLS 1.3");
  CHECK(run.host.identity_asked == 0);
  // The reactivation's size, and the pictures.
  CHECK(run.width == 1024 && run.height == 768);
  CHECK(pixel(run, 10, 20) == 0xFF800000 && pixel(run, 13, 20) == 0xFF800030);
  CHECK(pixel(run, 10, 21) == 0xFF804000 && pixel(run, 13, 21) == 0xFF804030);
  CHECK(pixel(run, 14, 20) == 0xFF000000 && pixel(run, 9, 20) == 0xFF000000);
  CHECK((pixel(run, 100, 50) & 0xFFF8FFFF) == 0xFFF80000 && (pixel(run, 103, 51) & 0xFFF8FFFF) == 0xFFF80000);
  CHECK(pixel(run, 104, 50) == 0xFF000000);
  // The surface commands' pictures.
  {
    const std::vector<uint32_t> rfx = RdpServer::surface_picture(100, 70), nsc = RdpServer::surface_picture(40, 30);
    int rfx_worst = 0, nsc_worst = 0;
    auto diff = [](uint32_t a, uint32_t b) {
      int w = 0;
      for (int s = 0; s < 24; s += 8) w = std::max(w, abs(int((a >> s) & 0xFF) - int((b >> s) & 0xFF)));
      return w;
    };
    for (uint32_t y = 0; y < 70; ++y)
      for (uint32_t x = 0; x < 100; ++x) rfx_worst = std::max(rfx_worst, diff(pixel(run, 200 + x, 100 + y), rfx[y * 100 + x]));
    for (uint32_t y = 0; y < 30; ++y)
      for (uint32_t x = 0; x < 40; ++x) nsc_worst = std::max(nsc_worst, diff(pixel(run, 320 + x, 100 + y), nsc[y * 40 + x]));
    if (rfx_worst > 24 || nsc_worst > 12) printf("  surface bits: RemoteFX differs by %d, NSCodec by %d\n", rfx_worst, nsc_worst);
    CHECK(rfx_worst <= 24 && nsc_worst <= 12);
    CHECK(pixel(run, 300, 100) == 0xFF000000 && pixel(run, 200, 170) == 0xFF000000);
    CHECK(pixel(run, 380, 100) == 0xFF330000 && pixel(run, 383, 100) == 0xFF330060 && pixel(run, 380, 101) == 0xFF337000);
  }
  // The drawing orders' pictures, and the empty Persistent Key List of the first activation (none in a deactivation-reactivation).
  CHECK(r.persistent_key_lists == 1 && r.persistent_keys.empty());
  // GDI+: the first rectangle drawn (pixel centres within [600, 610) x [340, 345)), the second refused and reported once.
  CHECK(pixel(run, 600, 340) == 0xFF445566 && pixel(run, 609, 344) == 0xFF445566 && pixel(run, 610, 340) == 0xFF000000 && pixel(run, 600, 345) == 0xFF000000);
  CHECK(pixel(run, 620, 340) == 0xFF000000);
  CHECK(r.gdiplus_errors == 1 && r.gdiplus_error_flags_ok);
  CHECK(pixel(run, 500, 300) == 0xFF112233 && pixel(run, 539, 319) == 0xFF112233 && pixel(run, 540, 300) == 0xFF000000 && pixel(run, 500, 320) == 0xFF000000);
  CHECK(pixel(run, 550, 300) == 0xFFFF0000 && pixel(run, 551, 300) == 0xFF00FF00 && pixel(run, 550, 301) == 0xFF0000FF && pixel(run, 551, 301) == 0xFFFFFFFF);
  CHECK(pixel(run, 560, 300) == 0xFFFFFFFF && pixel(run, 567, 300) == 0xFFFFFFFF && pixel(run, 560, 301) == 0xFFFFFFFF && pixel(run, 567, 301) == 0xFFFFFFFF);
  CHECK(pixel(run, 561, 301) == 0xFF000000 && pixel(run, 566, 301) == 0xFF000000 && pixel(run, 568, 300) == 0xFF000000);
  CHECK(pixel(run, 500, 330) == 0xFFFF0000 && pixel(run, 519, 330) == 0xFFFF0000 && pixel(run, 520, 330) == 0xFF000000 && pixel(run, 500, 331) == 0xFF000000);
  CHECK(run.have_cursor && !run.cursor_hidden && run.cursor_w == 2 && run.cursor_h == 2 && run.cursor_hot == 101);
  CHECK(run.bell);
  // The clipboard both ways.
  CHECK(run.clipboard == "h\xC3\xA9llo\nworld");
  CHECK(r.clipboard_from_client == "local\r\ntext");
  CHECK(input_as_expected(r));
  CHECK(run.a.live == 0);
}

// The message channel: the client offers it and multitransport (with Soft-Sync), answers the RTT and bandwidth requests there, takes the
// heartbeat, and refuses the multitransport request with E_ABORT, once, as the test's network has no UDP; the session goes on over TCP.
void test_multitransport_fallback() {
  Config config;
  config.multitransport = true;
  Run run;
  run.pki.make("rdp.test", run.random);
  run_session(run, config);
  const Results& r = run.results;
  CHECK(r.msgchannel_block && r.multitransport_flags == 0x205);
  CHECK((r.early_flags & 0x0480) == 0x0480);   // (SUPPORT_NETCHAR_AUTODETECT, SUPPORT_HEARTBEAT_PDU)
  CHECK(r.rtt_response == Bytes({6, 1, 0x21, 0x00, 0x00, 0x00}));
  CHECK(r.bandwidth_results.size() == 14 && r.bandwidth_results[0] == 0x0E && r.bandwidth_results[2] == 0x23 && r.bandwidth_results[4] == 0x0B);
  CHECK(r.mt_responses == 1 && r.mt_request_id == 0x77 && r.mt_hr == 0x80004004u);
  if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
  CHECK(r.error.empty() && r.finalizations == 2);
  CHECK(run.state == SessionState::Disconnected && run.error == SessionError::None);
}

// Display control: the server opens drdynvc and the display control channel; a size asked for (twice, as a drag does) is sent once, the last,
// and brought within the limits (an even width), and the server's reactivation at that size resizes the framebuffer.
// The persistent bitmap caches with the system's files: a first session keeps the picture with a key; the next one lists that key in its
// Persistent Key List and draws the picture from disk when the server names entry 0. Without files (every other test) nothing is listed.
void test_persistent_caches() {
  TestAllocator fa;
  filesystem::RamFileSystem fs(fa);
  for (int round = 0; round < 2; ++round) {
    Run run;
    run.pki.make("rdp.test", run.random);
    run.files = &fs;
    Config config;
    config.persistent = true;
    config.persistent_memblt = round == 1;
    run_session(run, config);
    const Results& r = run.results;
    if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
    CHECK(r.error.empty() && r.confirm_ok);
    CHECK(r.persistent_key_lists == 1);   // (not again in the deactivation-reactivation)
    if (round == 0) {
      CHECK(r.persistent_keys.empty());
    } else {
      CHECK(r.persistent_keys == std::vector<uint64_t>({kPersistentKey}) && r.persistent_totals[0] == 1);
      CHECK(pixel(run, 600, 300) == 0xFFFF0000 && pixel(run, 601, 300) == 0xFF00FF00 && pixel(run, 600, 301) == 0xFF0000FF);
    }
    CHECK(run.a.live == 0);
  }
  PersistentBitmapStore store(fa, fs, "rdp.test", 3389);
  List<uint32_t> kept(fa);
  CHECK(store.load() && store.list(0, 32, &kept) && kept.count() == 1 && store.entry(kept[0]).key == kPersistentKey);
}

void test_display_control() {
  Run run;
  run.pki.make("rdp.test", run.random);
  Config config;
  config.reactivate = false;
  config.exercise = false;
  config.display = true;
  run_session(run, config);
  const Results& r = run.results;
  if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
  CHECK(r.error.empty());
  CHECK(r.channel_names == std::vector<std::string>({"cliprdr", "drdynvc"}));
  CHECK(r.dvc_version == 3);
  CHECK(r.dvc_create_status == 0);
  CHECK(r.layouts == 1 && r.layout_flags == 1);
  CHECK(r.layout_width == 1280 && r.layout_height == 801);
  CHECK(r.confirm_actives == 2 && r.confirm_ok && r.finalizations == 2);
  CHECK(run.width == 1280 && run.height == 801);
  CHECK(run.error == SessionError::None);
  CHECK(run.a.live == 0);
}

// The graphics pipeline: offered in the core data (32 bits per pixel), the channel opened, a frame drawn into the framebuffer and acknowledged.
void test_graphics() {
  Run run;
  run.pki.make("rdp.test", run.random);
  Config config;
  config.reactivate = false;
  config.exercise = false;
  config.graphics = true;
  run_session(run, config);
  const Results& r = run.results;
  if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
  CHECK(r.error.empty());
  CHECK((r.early_flags & 0x0102) == 0x0102 && r.high_color_depth == 24);   // (GFX, and a 32-bit session: highColorDepth stays 24)
  CHECK(r.gfx_create_status == 0 && r.gfx_cap_sets == 10 && r.gfx_has_106 && r.gfx_import_offer);
  CHECK(r.gfx_acks == 1 && r.gfx_ack_frame == 9 && r.gfx_ack_total == 1);
  CHECK(run.width == 640 && run.height == 480);
  auto at = [&](uint32_t x, uint32_t y) { return run.pixels.size() == size_t(run.width) * run.height ? run.pixels[size_t(y) * run.width + x] & 0xFFFFFF : 0xFFFFFFFFu; };
  CHECK(at(100, 50) == 0x336699 && at(163, 81) == 0x336699 && at(108, 54) == 0x336699 && at(99, 50) != 0x336699 && at(164, 81) != 0x336699);
  CHECK(run.error == SessionError::None);
  CHECK(run.a.live == 0);
}

// RemoteApp end to end: the capabilities, INFO_RAIL, the channel, the start sequence and the Client Execute, the windows, icons and the tray
// icon in the model, and the frame's requests on the wire.
void test_remote_app() {
  {
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.reactivate = false;
    config.exercise = false;
    config.rail = true;
    run_session(run, config);
    const Results& r = run.results;
    if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
    CHECK(r.error.empty());
    CHECK(r.channel_names == std::vector<std::string>({"cliprdr", "drdynvc", "rail"}));
    CHECK((r.info_flags & rail::kInfoRail) && !(r.info_flags & 0x20));   // INFO_RAIL, and no INFO_MAXIMIZESHELL
    CHECK(r.rail_caps_ok && r.confirm_ok);
    CHECK(r.rail_start_ok);
    CHECK(r.rail_exe == "||notepad" && r.rail_dir == "%HOMEDRIVE%%HOMEPATH%" && r.rail_args == "C:\\notes.txt");
    CHECK(r.rail_exec_flags == (rail::kExecExpandWorkingDir | rail::kExecExpandArguments | rail::kExecTranslateFiles));
    CHECK(r.rail_work_right == 1280 && r.rail_work_bottom == 680);
    const Run::Rail& x = run.rail;
    CHECK(x.exec_answered && x.exec.result == 0 && x.exec_exe == "||notepad" && x.server_build == 9600 && x.handshake_flags == rail::kHandshakeExSnapArrange);
    CHECK(x.windows_seen && x.title == "Untitled - Notepad" && x.popup_owner == 0x10 && x.popup_style == 0x96000000 && x.active == 0x10);
    CHECK(x.order == std::vector<uint32_t>({0x10, 0x11}));
    CHECK(x.icon_w == 2 && x.big_w == 2 && x.small_pixel == 0xFF0000FFu);
    CHECK(x.tip == "Notepad helper" && x.tray_icon_w == 1 && x.balloon_title == "Notepad" && x.balloon_text == "Saved");
    CHECK(x.moved && x.app_failure.empty());
    const std::vector<std::string> expected = {"activate 10 1", "syscommand 10 F020", "move 10 120,60-520,360", "move 10 120,60-240,150", "notify 10 1 400",
                                               "syscommand 10 F060"};
    if (r.rail_commands != expected)
      for (const std::string& c : r.rail_commands) printf("  rail: %s\n", c.c_str());
    CHECK(r.rail_commands == expected);
    auto sent = [&](const char* what) { return std::find(r.input.begin(), r.input.end(), std::string(what)) != r.input.end(); };
    if (!sent("key 1E down") || !sent("key 1E up") || !sent("mouse 0800 130,70"))
      for (const std::string& c : r.input) printf("  input: %s\n", c.c_str());
    CHECK(sent("key 1E down") && sent("key 1E up") && sent("mouse 0800 130,70"));
    CHECK(x.windows_left == 0 && x.tray_left == 0);
    CHECK(run.error == SessionError::None);
    CHECK(run.a.live == 0);
  }
  // The program is refused: the result reaches the interface, which ends the session.
  {
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.reactivate = false;
    config.exercise = false;
    config.rail = true;
    config.exec_result = rail::kExecNotInAllowList;
    config.final_error = 0;
    run_session(run, config);
    CHECK(run.results.error.empty());
    CHECK(run.rail.exec_answered && run.rail.exec.result == rail::kExecNotInAllowList && run.rail.exec.raw == 0x80070002);
    CHECK(!run.rail.windows_seen && run.error == SessionError::Cancelled);
    CHECK(run.a.live == 0);
  }
  // A server without RemoteApp: the session ends as unsupported, saying why.
  {
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.reactivate = false;
    config.exercise = false;
    config.rail = true;
    config.rail_caps = false;
    run_session(run, config);
    CHECK(run.error == SessionError::Unsupported && run.detail.find("RemoteApp") != std::string::npos);
    CHECK(!run.rail.exec_answered);
    CHECK(run.a.live == 0);
  }
}

void test_nla() {
  {   // CredSSP with the right password
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.select = 2;
    config.reactivate = false;
    config.exercise = false;
    run_session(run, config);
    if (!run.results.error.empty()) printf("  server: %s\n", run.results.error.c_str());
    CHECK(run.results.nla_done && run.results.nla_user == "alice" && run.results.nla_password == "S3cret!");
    CHECK(run.results.info_ok && run.results.confirm_ok);
    CHECK(run.error == SessionError::None && run.detail == "The user signed out.");
    CHECK(run.security == "TLS 1.3, Network Level Authentication");
    CHECK(run.a.live == 0);
  }
  {   // A wrong password, asked again, then the right one (a new connection)
    Run run;
    run.pki.make("rdp.test", run.random);
    run.host.answers = {{"CORP\\alice", "S3cret!"}};
    Config config;
    config.select = 2;
    config.reactivate = false;
    config.exercise = false;
    run_session(run, config, "CORP\\alice", "wrong");
    CHECK(run.host.asked == 1 && run.host.asked_failed);
    CHECK(run.results.nla_done && run.error == SessionError::None);
    CHECK(run.a.live == 0);
  }
  {   // A wrong password and the user gives up
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.select = 2;
    run_session(run, config, "CORP\\alice", "wrong");
    CHECK(run.host.asked == 1);
    CHECK(run.error == SessionError::AuthenticationFailed || run.error == SessionError::Cancelled);
    CHECK(run.a.live == 0);
  }
  {   // HYBRID_EX with the early authorization result: allowed, then refused
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.select = 8;
    config.reactivate = false;
    config.exercise = false;
    run_session(run, config);
    CHECK(run.results.nla_done && run.error == SessionError::None);
    Run refused;
    refused.pki.make("rdp.test", refused.random);
    config.early_authorization = 5;   // ACCESS_DENIED
    run_session(refused, config);
    CHECK(refused.error == SessionError::ServerDenied);
    CHECK(run.a.live == 0 && refused.a.live == 0);
  }
}

// An expired password (MS-CSSP's errorCode STATUS_PASSWORD_EXPIRED, or the domain's KDC_ERR_KEY_EXPIRED): changed through the domain's
// password service and the sign-in made again with the new one; refused by the domain's rules and asked again; no domain to change it.
void test_expired_password() {
  {   // The KDC says the password has expired: the new one is set through kpasswd, then NTLM signs in with it (no ticket for rdp.test).
    Run run;
    run.pki.make("rdp.test", run.random);
    krb_test::TestDomain domain;
    domain.kdc.users["alice"].error = 23;   // KDC_ERR_KEY_EXPIRED
    domain.kpasswd.min_length = 8;
    domain.kpasswd.complex = true;
    run.domain = &domain;
    run.host.new_passwords = {"short", "N3w-Passw0rd"};
    Config config;
    config.select = 2;
    config.reactivate = false;
    config.exercise = false;
    config.password = "N3w-Passw0rd";   // (the server knows the new one)
    run_session(run, config);
    if (!run.results.error.empty()) printf("  server: %s\n", run.results.error.c_str());
    CHECK(run.host.password_asked == 2 && run.host.asked == 0 && run.host.refusals.size() == 2 && run.host.refusals[0].empty());
    CHECK(run.host.refusals.size() == 2 && run.host.refusals[1].find("at least 8 characters") != std::string::npos);
    CHECK(domain.kpasswd.requests == 2 && domain.kdc.users["alice"].password == "N3w-Passw0rd" && domain.kdc.users["alice"].error == 0);
    CHECK(run.results.nla_done && run.results.nla_password == "N3w-Passw0rd" && run.error == SessionError::None);
    CHECK(run.a.live == 0);
  }
  {   // The server says so (NTLM): the same change through the domain's KDC, then the new password.
    Run run;
    run.pki.make("rdp.test", run.random);
    krb_test::TestDomain domain;
    domain.kdc.services.erase("TERMSRV/rdp.corp.example.com");
    run.domain = &domain;
    run.host.new_passwords = {"N3w-Passw0rd"};
    Config config;
    config.select = 2;
    config.reactivate = false;
    config.exercise = false;
    config.password_status = 0xC0000224;   // STATUS_PASSWORD_MUST_CHANGE
    run_session(run, config);
    CHECK(run.host.password_asked == 1 && domain.kpasswd.requests == 1 && domain.kdc.users["alice"].password == "N3w-Passw0rd");
    // (this test server knows only the old password: the new one is refused there, the sign-in is asked for, and the user gives up)
    CHECK(run.host.asked == 1 && run.host.asked_failed && run.error == SessionError::AuthenticationFailed);
    CHECK(run.a.live == 0);
  }
  {   // No domain to change it through: the user is told to change it on the remote computer, and not asked for a new one.
    Run run;
    run.pki.make("rdp.test", run.random);
    run.host.new_passwords = {"N3w-Passw0rd"};
    Config config;
    config.select = 2;
    config.password_status = 0xC0000071;   // STATUS_PASSWORD_EXPIRED
    run_session(run, config);
    CHECK(run.host.password_asked == 0 && run.error == SessionError::ServerDenied && run.detail.find("on the remote computer") != std::string::npos);
    CHECK(run.a.live == 0);
  }
  {   // The user cancels the change.
    Run run;
    run.pki.make("rdp.test", run.random);
    krb_test::TestDomain domain;
    domain.kdc.users["alice"].error = 23;
    run.domain = &domain;
    Config config;
    config.select = 2;
    run_session(run, config);
    CHECK(run.host.password_asked == 1 && domain.kpasswd.requests == 0 && run.error == SessionError::NoCredentials);
    CHECK(run.a.live == 0);
  }
}

void test_licensing() {
  Run run;
  run.pki.make("rdp.test", run.random);
  Config config;
  config.licensing = Licensing::Full;
  config.reactivate = false;
  config.exercise = false;
  run_session(run, config);
  if (!run.results.error.empty()) printf("  server: %s\n", run.results.error.c_str());
  CHECK(run.results.error.empty());
  CHECK(run.results.license_done && run.results.license_user == "alice" && run.results.license_machine == "TheoryCraftOS");
  CHECK(run.results.confirm_ok && run.error == SessionError::None);
  CHECK(run.a.live == 0);

  // The key derivation against itself the other way round and the MAC's construction (MS-RDPBCGR 5.3.6.1), computed here by hand.
  uint8_t premaster[48], cr[32], sr[32], salt[16], key[16], salt2[16], key2[16];
  for (int i = 0; i < 48; ++i) premaster[i] = uint8_t(i * 7);
  for (int i = 0; i < 32; ++i) cr[i] = uint8_t(i), sr[i] = uint8_t(0xFF - i);
  RdpLicensing::derive_keys(premaster, cr, sr, salt, key);
  RdpLicensing::derive_keys(premaster, cr, sr, salt2, key2);
  CHECK(memcmp(salt, salt2, 16) == 0 && memcmp(key, key2, 16) == 0 && memcmp(salt, key, 16) != 0);
  {
    // MasterSecret = PremasterHash("A") | ("BB") | ("CCC"); SessionKeyBlob the same from it; MACSaltKey its first 16 bytes.
    auto salted = [](const uint8_t* s, size_t sn, const char* i, const uint8_t* r1, const uint8_t* r2, uint8_t out[16]) {
      Bytes inner(i, i + strlen(i));
      inner.insert(inner.end(), s, s + sn);
      inner.insert(inner.end(), r1, r1 + 32);
      inner.insert(inner.end(), r2, r2 + 32);
      uint8_t sha[20];
      crypto::hash(crypto::HashKind::Sha1, ConstByteView(inner.data(), inner.size()), sha);
      Bytes outer(s, s + sn);
      outer.insert(outer.end(), sha, sha + 20);
      crypto::hash(crypto::HashKind::Md5, ConstByteView(outer.data(), outer.size()), out);
    };
    uint8_t master[48], blob[48];
    salted(premaster, 48, "A", cr, sr, master), salted(premaster, 48, "BB", cr, sr, master + 16), salted(premaster, 48, "CCC", cr, sr, master + 32);
    salted(master, 48, "A", sr, cr, blob), salted(master, 48, "BB", sr, cr, blob + 16), salted(master, 48, "CCC", sr, cr, blob + 32);
    CHECK(memcmp(blob, salt, 16) == 0);
    Bytes final_input(blob + 16, blob + 32);
    final_input.insert(final_input.end(), cr, cr + 32);
    final_input.insert(final_input.end(), sr, sr + 32);
    uint8_t want_key[16];
    crypto::hash(crypto::HashKind::Md5, ConstByteView(final_input.data(), final_input.size()), want_key);
    CHECK(memcmp(want_key, key, 16) == 0);
    // MAC = MD5(salt | pad2 | SHA1(salt | pad1 | length | data)).
    const Bytes data = {'a', 'b', 'c'};
    Bytes inner(salt, salt + 16);
    inner.insert(inner.end(), 40, 0x36);
    inner.insert(inner.end(), {3, 0, 0, 0});
    add(inner, data);
    uint8_t sha[20], want_mac[16], got_mac[16];
    crypto::hash(crypto::HashKind::Sha1, ConstByteView(inner.data(), inner.size()), sha);
    Bytes outer(salt, salt + 16);
    outer.insert(outer.end(), 48, 0x5C);
    outer.insert(outer.end(), sha, sha + 20);
    crypto::hash(crypto::HashKind::Md5, ConstByteView(outer.data(), outer.size()), want_mac);
    RdpLicensing::mac(salt, ConstByteView(data.data(), data.size()), got_mac);
    CHECK(memcmp(want_mac, got_mac, 16) == 0);
  }

  // Licensing PDUs that are truncated or damaged fail (or are taken) without reading past them.
  TestAllocator a;
  {
    CounterRandom random;
    for (uint32_t round = 0; round < 3000; ++round) {
      RdpLicensing l(a, random);
      CHECK(l.set_client("alice", "PC"));
      Bytes m = {uint8_t(round % 3 == 0 ? 0x01 : round % 3 == 1 ? 0xFF : 0x02), 0x83, 0, 0};
      for (uint32_t i = 0; i < 60 + round % 200; ++i) m.push_back(uint8_t(random.state >> (i % 56))), random.fill(ByteView(&m.back(), 1));
      m[2] = uint8_t(m.size()), m[3] = uint8_t(m.size() >> 8);
      ByteBuffer out(a);
      (void)l.receive(ConstByteView(m.data(), round % 5 == 0 ? m.size() / 2 : m.size()), &out);
    }
  }
  CHECK(a.live == 0);
}

void test_refusals() {
  {
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.negotiation_failure = 5;   // HYBRID_REQUIRED_BY_SERVER
    run_session(run, config);
    CHECK(run.error == SessionError::Unsupported && run.detail.find("Network Level Authentication") != std::string::npos);
  }
  {   // A server of Standard RDP Security whose key the user does not accept.
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.no_negotiation = true;
    run_session(run, config);
    CHECK(run.host.identity_asked == 1 && run.host.key_only && run.error == SessionError::IdentityRejected);
    CHECK(!run.results.exchange_ok && run.a.live == 0);
  }
  {   // An error info the user did not cause ends the session as a refusal, with the server's reason.
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.reactivate = false;
    config.exercise = false;
    config.final_error = 0x05;   // another user connected
    run_session(run, config);
    CHECK(run.error == SessionError::ServerDenied && run.detail == "Another user connected to the session.");
  }
  {   // A certificate no root vouches for is a question for the user; refusing it ends the session.
    Run run;
    run.pki.make("other.test", run.random);
    Config config;
    run_session(run, config);
    CHECK(run.host.identity_asked == 1 && run.error == SessionError::IdentityRejected);
  }
}

// The server's messages, one at a time, cut short or damaged, then the connection closed: the client ends the session without reading out of
// bounds, leaking or hanging.
void test_damage() {
  Run clean;
  clean.pki.make("rdp.test", clean.random);
  Config base;
  run_session(clean, base);
  const int messages = clean.results.messages_sent;
  CHECK(messages > 20);
  int runs = 0;
  for (int index = 0; index < messages; ++index)
    for (int kind = 0; kind < 3; ++kind)
      for (uint32_t seed = 1; seed <= (kind == 1 ? 6u : 2u); ++seed) {
        Run run;
        run.pki.make("rdp.test", run.random);
        Config config;
        config.compression = index % 5 - 1;   // (the damaged message may be compressed, with each of the types)
        config.damage_index = index;
        config.damage = Config::Damage(kind);
        config.damage_seed = seed * 31 + uint32_t(index);
        run_session(run, config);
        CHECK(run.state == SessionState::Disconnected);
        CHECK(run.a.live == 0);
        ++runs;
      }
  printf("  %d damaged sessions over %d messages\n", runs, messages);
}

// --- Standard RDP Security ----------------------------------------------------------------------------------------------------------

Bytes bytes_of(const std::string& s) { return Bytes(s.begin(), s.end()); }
ConstByteView view(const Bytes& v) { return ConstByteView(v.data(), v.size()); }

// A whole session with Standard RDP Security, the key accepted by the user.
void check_standard(Run& run, Config config, const char* security, bool exercise = true) {
  run.pki.make("rdp.test", run.random);
  run.host.accept_identity = true;
  config.exercise = exercise;
  config.reactivate = exercise;
  run_session(run, config);
  const Results& r = run.results;
  if (!r.error.empty()) printf("  server (method %x): %s\n", config.method, r.error.c_str());
  CHECK(r.error.empty());
  CHECK(!r.tls_done && r.exchange_ok == (config.method != 0));
  CHECK(run.security == security);
  if (run.security != security) printf("  security: %s (%s)\n", run.security.c_str(), run.detail.c_str());
  CHECK(run.host.identity_asked == (config.method ? 1 : 0) && run.host.key_only == (config.method != 0));
  CHECK(config.method == 0 || run.host.identity_hosts == std::vector<std::string>{"rdp.test"});
  CHECK(run.method == config.method && run.level == config.level);
  CHECK(r.client_methods == 0x1B);
  CHECK(r.info_ok && r.info_user == "alice" && r.info_domain == "CORP" && r.info_password == "S3cret!");
  CHECK(run.error == SessionError::None && run.detail == "The user signed out.");
  if (exercise) {
    CHECK(r.confirm_actives == 2 && r.finalizations == 2 && r.confirm_ok);
    CHECK(input_as_expected(r));
    CHECK(run.clipboard == "h\xC3\xA9llo\nworld" && r.clipboard_from_client == "local\r\ntext");
    CHECK(run.width == 1024 && run.height == 768);
    CHECK(pixel(run, 10, 20) == 0xFF800000 && pixel(run, 13, 21) == 0xFF804030);
    CHECK((pixel(run, 100, 50) & 0xFFF8FFFF) == 0xFFF80000);
    CHECK(run.bell && run.have_cursor);
    CHECK(r.client_salted == (config.method != 0 && config.method != 0x10));   // (the salted MAC once the capabilities said both ends do it)
  }
  CHECK(run.a.live == 0);
}

void test_standard_security() {
  {   // A server of RDP 4 or 5: no negotiation response; RC4 40-bit
    Run run;
    Config c;
    c.no_negotiation = true;
    c.method = 0x01;
    check_standard(run, c, "Standard RDP Security (RC4 40-bit)");
  }
  {   // SSL_NOT_ALLOWED_BY_SERVER: a second connection offers Standard RDP Security alone; RC4 56-bit
    Run run;
    Config c;
    c.negotiation_failure = 2;
    c.method = 0x08;
    check_standard(run, c, "Standard RDP Security (RC4 56-bit)");
    CHECK(run.results.connections == 2 && run.connects.size() == 2 && run.results.requested_protocols == 0);
  }
  {   // The server picks PROTOCOL_RDP from what was offered; RC4 128-bit
    Run run;
    Config c;
    c.select = 0;
    c.method = 0x02;
    check_standard(run, c, "Standard RDP Security (RC4 128-bit)");
    CHECK(run.results.requested_protocols == (1 | 2 | 8));
  }
  {   // FIPS (Triple DES, HMAC-SHA-1), the key in an X.509 chain
    Run run;
    Config c;
    c.select = 0;
    c.method = 0x10;
    c.level = 4;
    c.x509 = true;
    check_standard(run, c, "Standard RDP Security (FIPS: Triple DES)");
  }
  {   // ENCRYPTION_LEVEL_LOW: only the client's PDUs are encrypted
    Run run;
    Config c;
    c.select = 0;
    c.level = 1;
    check_standard(run, c, "Standard RDP Security (RC4 128-bit, only what this computer sends)");
  }
  {   // ENCRYPTION_METHOD_NONE: nothing is encrypted and there is no key to ask about
    Run run;
    Config c;
    c.select = 0;
    c.method = 0;
    c.level = 0;
    check_standard(run, c, "Standard RDP Security, not encrypted");
  }
  {   // The whole licensing exchange, its PDUs encrypted too (SEC_LICENSE_ENCRYPT_CS)
    Run run;
    Config c;
    c.select = 0;
    c.licensing = Licensing::Full;
    c.license_encrypt = true;
    check_standard(run, c, "Standard RDP Security (RC4 128-bit)", false);
    CHECK(run.results.license_done && run.results.license_user == "alice");
  }
  {   // ...and in the clear with FIPS (the server did not say it takes them encrypted)
    Run run;
    Config c;
    c.select = 0;
    c.method = 0x10;
    c.level = 3;
    c.licensing = Licensing::Full;
    check_standard(run, c, "Standard RDP Security (FIPS: Triple DES)", false);
    CHECK(run.results.license_done);
  }
  {   // The user does not accept the key: nothing is sent with it
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c;
    c.select = 0;
    run_session(run, c);   // (the user refuses the key)
    CHECK(run.host.identity_asked == 1 && run.error == SessionError::IdentityRejected && !run.results.exchange_ok);
  }
}

// More than 4096 packets each way: both ends update their keys (5.3.7) and the session goes on.
void test_key_updates() {
  for (uint32_t method : {0x02u, 0x01u}) {
    Run run;
    run.pki.make("rdp.test", run.random);
    run.host.accept_identity = true;
    Config c;
    c.select = 0;
    c.method = method;
    c.flood = true;
    c.reactivate = false;
    run_session(run, c);
    const Results& r = run.results;
    if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
    CHECK(r.error.empty() && run.error == SessionError::None);
    CHECK(r.flood_keys == 8000);
    CHECK(r.enc_total > 4200 && r.dec_total > 8000 && r.enc_updates >= 1 && r.dec_updates >= 1);
    CHECK(pixel(run, 200, 100) == 0xFF332211);
    CHECK(run.a.live == 0);
  }
}

// RdpSecurity's pieces against the ones written here from the specification, then both ends talking.
void test_security_pieces() {
  CounterRandom random;
  auto fill = [&](Bytes& v) { random.fill(ByteView(v.data(), v.size())); };
  for (int round = 0; round < 40; ++round) {
    Bytes key(round % 2 ? 16 : 8), data(size_t(round * 13));
    fill(key), fill(data);
    uint8_t got[8];
    RdpSecurity::mac(view(key), view(data), nullptr, got);
    CHECK(Bytes(got, got + 8) == ServerSecurity::mac(key, data, nullptr));
    const uint32_t count = uint32_t(round) * 1000;
    RdpSecurity::mac(view(key), view(data), &count, got);
    CHECK(Bytes(got, got + 8) == ServerSecurity::mac(key, data, &count));
    for (uint32_t method : {0x01u, 0x08u, 0x02u}) {
      Bytes initial(method == 0x02 ? 16 : 8), current(initial.size());
      fill(initial), fill(current);
      ServerSecurity::salt(initial, method), ServerSecurity::salt(current, method);
      Bytes a = current, b = current;
      ServerSecurity::update(a, initial, method);
      RdpSecurity::update_key(view(initial), ByteView(b.data(), b.size()), method);
      CHECK(a == b && a != current);
    }
    Bytes in(21);
    fill(in);
    uint8_t out[24];
    RdpSecurity::fips_expand_key(in.data(), out);
    CHECK(Bytes(out, out + 24) == ServerSecurity::fips_expand(in));
  }
  TestAllocator a;
  for (uint32_t method : {0x01u, 0x08u, 0x02u, 0x10u}) {
    Bytes cr(32), sr(32);
    fill(cr), fill(sr);
    RdpSecurity client;
    CHECK(client.establish(method, view(cr), view(sr)));
    ServerSecurity server;
    server.setup(method, cr, sr);
    bool ok = true;
    for (uint32_t i = 0; i < 9000 && ok; ++i) {
      const bool salted = method != 0x10 && (i & 1);
      Bytes plain(i % 41);
      fill(plain);
      {   // client to server
        ByteBuffer b(a);
        uint8_t signature[8], padding = 0;
        ok = ok && b.append(view(plain)) && client.encrypt(&b, 0, salted, signature, &padding);
        Bytes wire(b.view().data(), b.view().data() + b.size());
        ok = ok && wire.size() % (method == 0x10 ? 8 : 1) == 0 && server.decrypt(wire, signature, padding, salted) && wire == plain;
      }
      {   // server to client
        Bytes data = plain;
        uint8_t padding = 0;
        const Bytes signature = server.encrypt(data, salted, &padding);
        ByteBuffer b(a);
        uint64_t length = 0;
        ok = ok && b.append(view(data)) && client.decrypt(b.writable_view(), signature.data(), padding, salted, &length) && length == plain.size() &&
             Bytes(b.view().data(), b.view().data() + length) == plain;
      }
    }
    CHECK(ok);
    CHECK(client.encrypted_count() == 9000 && client.decrypted_count() == 9000);
    CHECK(method == 0x10 || (server.enc_updates == 2 && server.dec_updates == 2));
    {   // A changed byte: the signature does not match
      ByteBuffer b(a);
      uint8_t signature[8], padding = 0;
      CHECK(b.append(text_bytes("sixteen bytes!!!")) && client.encrypt(&b, 0, false, signature, &padding));
      Bytes wire(b.view().data(), b.view().data() + b.size());
      wire[3] ^= 0x20;
      CHECK(!server.decrypt(wire, signature, padding, false));
      Bytes data = bytes_of("from the server");
      const Bytes good = server.encrypt(data, false, &padding);
      Bytes bad = good;
      bad[0] ^= 1;
      ByteBuffer c(a);
      uint64_t length = 0;
      CHECK(c.append(view(data)) && !client.decrypt(c.writable_view(), bad.data(), padding, false, &length));
    }
  }
  CHECK(!RdpSecurity().establish(0x04, view(Bytes(32)), view(Bytes(32))));   // (not a method)
  CHECK(a.live == 0);
}

// The parsers of the new PDUs: what they find, and truncated or with a bit flipped, they fail (or take it) without reading past the end.
void test_parsers() {
  TestAllocator a;
  for (const Bytes& cert : {proprietary_certificate(*g_rsa), x509_chain(*g_rsa)}) {
    ServerKey key;
    CHECK(parse_server_certificate(view(cert), &key));
    const ConstByteView n = g_rsa->parts.modulus;
    CHECK(key.modulus_bytes == n.size() && memcmp(key.modulus, n.data(), n.size()) == 0 && key.exponent[1] == 0x01 && key.exponent[3] == 0x01);
    CHECK(key.x509 == (cert[0] == 0x02));
    for (size_t size = 0; size < cert.size(); ++size) {
      ServerKey k;
      CHECK(!parse_server_certificate(view(cert).first(size), &k));
    }
    for (size_t bit = 0; bit < cert.size() * 8; ++bit) {
      Bytes damaged = cert;
      damaged[bit / 8] ^= uint8_t(1u << (bit % 8));
      ServerKey k;
      (void)parse_server_certificate(view(damaged), &k);
    }
  }
  {   // A Server Redirection Packet with every field.
    RedirectSpec r;
    r.flags = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x100 | 0x200 | 0x800 | 0x1000 | 0x2000 | 0x4000 | 0x8000 | 0x10000;
    r.session_id = 0x01020304;
    r.address = "10.0.0.9", r.fqdn = "target.farm.test", r.netbios = "TARGET", r.tsv_url = "tsv://x", r.user = "bob", r.domain = "FARM";
    r.addresses = {"10.0.0.9", "fe80::1"};
    r.lb_info = bytes_of("Cookie: msts=1\r\n"), r.password = Bytes(40, 0x5A), r.guid = cat(utf16("ez5n2WaJ0kGtMY8ku8Bngg=="), {0, 0});
    const Bytes der_cert = rsa_certificate(*g_rsa);
    const Bytes p = redirection_packet(r, der_cert);
    Redirection got(a);
    CHECK(parse_redirection_packet(view(p), &got) == RedirectionParse::Ok);
    CHECK(got.session_id == 0x01020304 && got.flags == r.flags);
    CHECK(got.target_address.view().equals("10.0.0.9") && got.target_fqdn.view().equals("target.farm.test") && got.target_netbios.view().equals("TARGET"));
    CHECK(got.tsv_url.view().equals("tsv://x") && got.user.view().equals("bob") && got.domain.view().equals("FARM"));
    CHECK(got.target_addresses.count() == 2 && got.target_addresses[1].view().equals("fe80::1"));
    CHECK(Bytes(got.load_balance_info.view().data(), got.load_balance_info.view().data() + got.load_balance_info.size()) == r.lb_info);
    CHECK(Bytes(got.password.view().data(), got.password.view().data() + got.password.size()) == r.password);
    CHECK(Bytes(got.guid.view().data(), got.guid.view().data() + got.guid.size()) == r.guid);
    CHECK(Bytes(got.target_certificate.view().data(), got.target_certificate.view().data() + got.target_certificate.size()) == der_cert);
    for (size_t size = 0; size < p.size(); ++size) {
      Redirection t(a);
      const RedirectionParse result = parse_redirection_packet(view(p).first(size), &t);
      CHECK(size >= p.size() - 8 ? result == RedirectionParse::Ok : result == RedirectionParse::Malformed);   // (the Pad may be missing)
    }
    for (size_t bit = 0; bit < p.size() * 8; bit += 3) {
      Bytes damaged = p;
      damaged[bit / 8] ^= uint8_t(1u << (bit % 8));
      Redirection t(a);
      (void)parse_redirection_packet(view(damaged), &t);
    }
    Redirection copy(a);
    CHECK(copy.assign(got) && copy.target_addresses.count() == 2 && copy.password.size() == 40);
    // RDSTLS: the request from it, and the server's PDUs.
    ByteBuffer request(a);
    CHECK(rdstls_write_password_request(got, "bob", "FARM", &request));
    Bytes want;
    le16(want, 1), le16(want, 2), le16(want, 1), le16(want, uint32_t(r.guid.size())), add(want, r.guid);
    const Bytes user = cat(utf16("bob"), {0, 0}), domain = cat(utf16("FARM"), {0, 0});
    le16(want, uint32_t(user.size())), add(want, user), le16(want, uint32_t(domain.size())), add(want, domain), le16(want, 40), add(want, r.password);
    CHECK(Bytes(request.view().data(), request.view().data() + request.size()) == want);
  }
  {
    const Bytes caps = {1, 0, 1, 0, 1, 0, 1, 0}, response = {1, 0, 4, 0, 1, 0, 0x2E, 0x05, 0, 0};
    uint32_t result = 0;
    CHECK(rdstls_parse_capabilities(view(caps)) && rdstls_parse_response(view(response), &result) && result == 0x52E);
    for (size_t size = 0; size < caps.size(); ++size) CHECK(!rdstls_parse_capabilities(view(caps).first(size)));
    for (size_t size = 0; size < response.size(); ++size) CHECK(!rdstls_parse_response(view(response).first(size), &result));
    Bytes other = caps;
    other[2] = 2;
    CHECK(!rdstls_parse_capabilities(view(other)));
  }
  {   // Save Session Info in its four forms.
    Bytes logon;
    le32(logon, 0), le32(logon, 10);
    Bytes domain = cat(utf16("CORP"), {0, 0});
    domain.resize(52, 0);
    add(logon, domain), le32(logon, 12);
    Bytes user = cat(utf16("alice"), {0, 0});
    user.resize(512, 0);
    add(logon, user), le32(logon, 0x1234);
    Bytes v2;
    le32(v2, 1), le16(v2, 1), le32(v2, 18), le32(v2, 0x5678), le32(v2, 10), le32(v2, 12), add(v2, Bytes(558, 0)), add(v2, cat(utf16("CORP"), {0, 0})),
        add(v2, cat(utf16("alice"), {0, 0}));
    Bytes plain;
    le32(plain, 2), add(plain, Bytes(576, 0));
    Bytes ex;
    le32(ex, 3), le16(ex, 50), le32(ex, 3), le32(ex, 28), le32(ex, 28), le32(ex, 1), le32(ex, 0x9ABC);
    for (int i = 0; i < 16; ++i) ex.push_back(uint8_t(i));
    le32(ex, 8), le32(ex, 0xFFFFFFFE), le32(ex, 0x9ABC);   // LOGON_MSG_SESSION_CONTINUE and the session
    const size_t ex_fields = ex.size();
    add(ex, Bytes(570, 0));
    const Bytes* forms[] = {&logon, &v2, &plain, &ex};
    for (const Bytes* form : forms) {
      LogonInfo info(a);
      CHECK(parse_save_session_info(view(*form), &info) == LogonInfoParse::Ok);
      if (form == &logon) CHECK(info.has_session_id && info.session_id == 0x1234 && info.user.view().equals("alice") && info.domain.view().equals("CORP"));
      if (form == &v2) CHECK(info.has_session_id && info.session_id == 0x5678 && info.user.view().equals("alice") && info.domain.view().equals("CORP"));
      if (form == &plain) CHECK(!info.has_session_id && !info.has_cookie);
      if (form == &ex) {
        CHECK(info.has_cookie && info.cookie.valid && info.cookie.logon_id == 0x9ABC && info.cookie.random[15] == 15);
        CHECK(info.has_errors && info.error_type == 0xFFFFFFFE && info.has_session_id && info.session_id == 0x9ABC);
        ByteBuffer packet(a);
        const Bytes zeros(32, 0);
        CHECK(write_arc_client_packet(info.cookie, view(zeros), &packet) && packet.size() == 28);
        uint8_t verifier[16];
        crypto::hmac(crypto::HashKind::Md5, ConstByteView(info.cookie.random, 16), view(zeros), verifier);
        CHECK(memcmp(packet.view().data() + 12, verifier, 16) == 0 && get32(packet.view().data()) == 28 && get32(packet.view().data() + 8) == 0x9ABC);
      }
      const size_t needed = form == &plain ? 4 : form == &ex ? ex_fields : form->size();
      for (size_t size = 0; size < form->size(); ++size) {
        LogonInfo t(a);
        const LogonInfoParse result = parse_save_session_info(view(*form).first(size), &t);
        CHECK(size >= needed ? result == LogonInfoParse::Ok : result == LogonInfoParse::Malformed);
      }
      for (size_t bit = 0; bit < form->size() * 8; bit += 5) {
        Bytes damaged = *form;
        damaged[bit / 8] ^= uint8_t(1u << (bit % 8));
        LogonInfo t(a);
        (void)parse_save_session_info(view(damaged), &t);
      }
    }
    Bytes other = plain;
    other[0] = 4;
    LogonInfo t(a);
    CHECK(parse_save_session_info(view(other), &t) == LogonInfoParse::Malformed);
  }
  CHECK(a.live == 0);
}

// --- server redirection ---------------------------------------------------------------------------------------------------------------

Config quiet() {
  Config c;
  c.reactivate = false;
  c.exercise = false;
  return c;
}

void test_redirection() {
  const Bytes password = cat(utf16("pw2"), {0, 0});
  {   // A broker (TLS, the enhanced form) sends the session to a target: its first address does not answer, the next does.
    Run run;
    run.pki.make("rdp.test", run.random);
    Config broker = quiet();
    RedirectSpec& r = broker.redirect;
    r.enabled = true;
    r.flags = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x100 | 0x800 | 0x10000;
    r.session_id = 42;
    r.address = "nowhere.test", r.addresses = {"nowhere.test", "target.test"}, r.fqdn = "target.test";
    r.lb_info = bytes_of("Cookie: msts=3640205228.15629.0000\r\n");
    r.user = "bob", r.domain = "FARM", r.password = password;
    run.extra = {{"target.test:3389", quiet()}};
    run_session(run, broker);
    const Results& s = run.results;
    if (!s.error.empty()) printf("  server: %s\n", s.error.c_str());
    CHECK(s.error.empty() && run.error == SessionError::None && run.detail == "The user signed out.");
    CHECK(run.redirections == 1 && s.connections == 2);
    CHECK(run.connects == (std::vector<std::string>{"rdp.test:3389", "nowhere.test:3389", "target.test:3389"}));
    CHECK(s.routing_token == "Cookie: msts=3640205228.15629.0000" && s.cookie.empty());
    CHECK(s.cluster_flags == (0x15u | 0x02u) && s.cluster_session == 42);
    CHECK(s.info_user == "bob" && s.info_domain == "FARM" && s.info_password == "pw2");
    CHECK(run.host.identity_asked == 0);   // (the target's certificate, for another name, is the one the broker named)
    CHECK(run.session_id == 42 && run.security == "TLS 1.3");
    CHECK(run.a.live == 0);
  }
  {   // Without the certificate in the packet the target's is a question (refused here).
    Run run;
    run.pki.make("rdp.test", run.random);
    Config broker = quiet();
    broker.redirect.enabled = true;
    broker.redirect.flags = 0x1;
    broker.redirect.address = "target.test";
    run.extra = {{"target.test:3389", quiet()}};
    run_session(run, broker);
    CHECK(run.host.identity_asked == 1 && run.host.identity_hosts == std::vector<std::string>{"target.test"} && run.error == SessionError::IdentityRejected);
    CHECK(run.results.cluster_flags == 0x15u);   // (no session named)
  }
  for (uint32_t result : {0u, 0x52Eu}) {   // An encrypted password for the target: RDSTLS, and the password cookie in the Client Info PDU
    Run run;
    run.pki.make("rdp.test", run.random);
    run.host.accept_identity = true;
    Config broker = quiet();
    RedirectSpec& r = broker.redirect;
    r.enabled = true;
    r.flags = 0x1 | 0x4 | 0x8 | 0x10 | 0x4000 | 0x8000;
    r.address = "target.test", r.user = "bob", r.domain = "FARM";
    r.password = Bytes(62, 0);
    for (size_t i = 0; i < 62; ++i) r.password[i] = uint8_t(i * 37 + 1);
    add(r.password, {0, 0});
    r.guid = cat(utf16("ez5n2WaJ0kGtMY8ku8Bngg=="), {0, 0});
    Config target = quiet();
    target.select = 4;
    target.rdstls_result = result;
    run.extra = {{"target.test:3389", target}};
    run_session(run, broker);
    const Results& s = run.results;
    CHECK((s.requested_protocols & 4) && s.rdstls_done);
    CHECK(s.rdstls_user == "bob" && s.rdstls_domain == "FARM" && s.rdstls_guid == r.guid && s.rdstls_password == r.password);
    if (result == 0) {
      if (!s.error.empty()) printf("  server: %s\n", s.error.c_str());
      CHECK(s.error.empty() && run.error == SessionError::None && run.security == "TLS 1.3, RDSTLS");
      CHECK(s.info_password_raw == Bytes(r.password.begin(), r.password.end() - 2));
    } else {
      CHECK(run.error == SessionError::AuthenticationFailed);
    }
    CHECK(run.a.live == 0);
  }
  {   // LB_NOREDIRECT: the session is where it should be and goes on.
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c = quiet();
    c.redirect.enabled = true;
    c.redirect.after_activation = true;
    c.redirect.flags = 0x80 | 0x2;
    c.redirect.session_id = 7;
    c.redirect.lb_info = bytes_of("token");
    run_session(run, c);
    CHECK(run.results.connections == 1 && run.redirections == 0 && run.session_id == 7 && run.error == SessionError::None);
  }
  {   // A broker that sends the session back to itself, again and again: a loop, ended after kMaxRedirections.
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c = quiet();
    c.redirect.enabled = true;
    c.redirect.flags = 0x2;
    c.redirect.lb_info = bytes_of("again\r\n");
    run_session(run, c);
    CHECK(run.results.connections == int(RdpSession::kMaxRedirections) + 1 && run.redirections == RdpSession::kMaxRedirections);
    CHECK(run.error == SessionError::ServerDenied && run.results.routing_token == "again");
  }
  {   // A target that wants a smart card: the real error
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c = quiet();
    c.redirect.enabled = true;
    c.redirect.flags = 0x1 | 0x40;
    c.redirect.address = "target.test";
    run_session(run, c);
    CHECK(run.error == SessionError::Unsupported && run.detail.find("smart card") != std::string::npos && run.results.connections == 1);
  }
  {   // The standard security form: a broker of Standard RDP Security to a target of FIPS
    Run run;
    run.pki.make("rdp.test", run.random);
    run.host.accept_identity = true;
    Config broker = quiet();
    broker.select = 0;
    broker.redirect.enabled = true;
    broker.redirect.standard_form = true;
    broker.redirect.flags = 0x1 | 0x4;
    broker.redirect.address = "target.test";
    broker.redirect.user = "bob";
    Config target = quiet();
    target.select = 0;
    target.method = 0x10;
    target.level = 4;
    run.extra = {{"target.test:3389", target}};
    run_session(run, broker);
    if (!run.results.error.empty()) printf("  server: %s\n", run.results.error.c_str());
    CHECK(run.results.error.empty() && run.error == SessionError::None && run.results.connections == 2);
    CHECK(run.host.identity_hosts == (std::vector<std::string>{"rdp.test", "target.test"}) && run.host.key_only);
    CHECK(run.results.info_user == "bob" && run.security == "Standard RDP Security (FIPS: Triple DES)");
  }
  for (bool same : {true, false}) {   // A TsvUrl in the routing token: the target confirms it, or names another and is not followed
    Run run;
    run.pki.make("rdp.test", run.random);
    run.host.accept_identity = true;
    Config broker = quiet();
    broker.redirect.enabled = true;
    broker.redirect.flags = 0x1 | 0x2;
    broker.redirect.address = "target.test";
    broker.redirect.lb_info = bytes_of("tsv://MS Terminal Services Plugin.1.Farm1");
    Config target = quiet();
    target.redirect.enabled = true;
    target.redirect.after_activation = true;
    target.redirect.flags = 0x80 | 0x1000;
    target.redirect.tsv_url = same ? "tsv://MS Terminal Services Plugin.1.Farm1" : "tsv://MS Terminal Services Plugin.1.Other";
    run.extra = {{"target.test:3389", target}};
    run_session(run, broker);
    CHECK(run.results.routing_token == "tsv://MS Terminal Services Plugin.1.Farm1");
    CHECK(same ? run.error == SessionError::None : run.error == SessionError::Protocol);
  }
}

// --- automatic reconnection -------------------------------------------------------------------------------------------------------------

void test_auto_reconnect() {
  for (bool standard : {false, true}) {   // Dropped after the activation: reconnected, the cookie answered (over zeros with TLS)
    Run run;
    run.pki.make("rdp.test", run.random);
    run.host.accept_identity = true;
    Config c = quiet();
    c.arc = true;
    c.drop_connections = 1;
    if (standard) c.select = 0;
    run_session(run, c);
    const Results& r = run.results;
    if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
    CHECK(r.error.empty() && run.error == SessionError::None && run.detail == "The user signed out.");
    CHECK(r.connections == 2 && r.arc_seen == 1 && r.arc_ok == 1 && run.reconnections == 1);
    CHECK(run.host.saw_reconnecting && run.session_id == 0x1234);
    CHECK(run.host.identity_asked == (standard ? 1 : 0));   // (the key accepted once is accepted again in the session)
    CHECK(run.a.live == 0);
  }
  {   // The first attempt fails; the next one, after a pause, works. (The host tests' kernel::sleep_us does not wait: the pauses are not timed here.)
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c = quiet();
    c.arc = true;
    c.drop_connections = 1;
    c.fail_connections = {1};
    run_session(run, c);
    CHECK(run.error == SessionError::None && run.results.connections == 3 && run.results.arc_ok == 1 && run.reconnections == 2);
  }
  {   // The server does not take the cookie: the Auto-Reconnect Status PDU, the usual sign-in, and no reconnection when it drops again
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c = quiet();
    c.arc = true;
    c.arc_reject = true;
    c.drop_connections = 2;
    run_session(run, c);
    CHECK(run.results.connections == 2 && run.results.arc_seen == 1 && run.reconnections == 1 && run.error == SessionError::None);
  }
  {   // The user signed out (error info): the session is over, not reconnected
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c = quiet();
    c.arc = true;
    run_session(run, c);
    CHECK(run.results.connections == 1 && run.reconnections == 0 && run.detail == "The user signed out.");
  }
  {   // No cookie: a dropped connection ends the session
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c = quiet();
    c.drop_connections = 1;
    run_session(run, c);
    CHECK(run.results.connections == 1 && run.reconnections == 0);
  }
  {   // Every attempt fails: the session ends after kMaxReconnectAttempts with the failure
    Run run;
    run.pki.make("rdp.test", run.random);
    Config c = quiet();
    c.arc = true;
    c.drop_connections = 1;
    c.fail_connections = {1, 2, 3, 4, 5};
    run_session(run, c);
    CHECK(run.results.connections == 1 + int(RdpSession::kMaxReconnectAttempts) && run.error == SessionError::ServerClosed);
    CHECK(run.state == SessionState::Disconnected && run.a.live == 0);
  }
}

// The damage runs again with Standard RDP Security (fewer of them): every damaged message is a MAC that does not match, or a PDU that
// does not parse.
void test_standard_damage() {
  for (uint32_t method : {0x02u, 0x10u}) {
    Run clean;
    clean.pki.make("rdp.test", clean.random);
    clean.host.accept_identity = true;
    Config base;
    base.select = 0;
    base.method = method;
    base.level = method == 0x10 ? 4 : 2;
    run_session(clean, base);
    const int messages = clean.results.messages_sent;
    CHECK(messages > 20 && clean.error == SessionError::None);
    int runs = 0;
    for (int index = 0; index < messages; ++index)
      for (int kind = 0; kind < 3; ++kind) {
        if (method == 0x10 && kind != 1) continue;
        Run run;
        run.pki.make("rdp.test", run.random);
        run.host.accept_identity = true;
        Config config = base;
        config.damage_index = index;
        config.damage = Config::Damage(kind);
        config.damage_seed = 7 + uint32_t(index);
        run_session(run, config);
        CHECK(run.state == SessionState::Disconnected);
        CHECK(run.a.live == 0);
        ++runs;
      }
    printf("  %d damaged sessions over %d messages (method %x)\n", runs, messages, method);
  }
}

}  // namespace

int main() {
  CounterRandom random;
  static RsaKey key;
  key.blob.resize(crypto::rsa_generated_blob_size(512, 65537));
  CHECK(crypto::rsa_generate(512, 65537, random, ByteView(key.blob.data(), key.blob.size())));
  CHECK(crypto::rsa_parse_blob(ConstByteView(key.blob.data(), key.blob.size()), &key.parts));
  g_rsa = &key;

  for (int compression = -1; compression <= 3; ++compression) test_full_session(compression);
  printf("message channel and multitransport\n");
  test_multitransport_fallback();
  printf("persistent bitmap caches\n");
  test_persistent_caches();
  printf("display control\n");
  test_display_control();
  test_graphics();
  printf("remote app\n");
  test_remote_app();
  printf("network level authentication\n");
  test_nla();
  test_expired_password();
  printf("licensing\n");
  test_licensing();
  printf("refusals\n");
  test_refusals();
  printf("damage\n");
  test_damage();
  printf("security pieces\n");
  test_security_pieces();
  printf("parsers\n");
  test_parsers();
  printf("standard rdp security\n");
  test_standard_security();
  printf("key updates\n");
  test_key_updates();
  printf("redirection\n");
  test_redirection();
  printf("automatic reconnection\n");
  test_auto_reconnect();
  printf("standard rdp security damage\n");
  test_standard_damage();
  if (g_failed) {
    printf("RdpTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RdpTest: all passed\n");
  return 0;
}
