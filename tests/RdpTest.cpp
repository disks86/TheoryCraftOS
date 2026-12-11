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
#include "Network/RemoteDesktop/Rdp/RdpLicensing.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSession.hpp"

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

// --- the server ----------------------------------------------------------------------------------------------------------------------------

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
  std::string user = "alice", domain = "CORP", password = "S3cret!";
  // Damage: the server message (counting from the first after the TLS handshake) to damage, how, and the connection is closed after it.
  int damage_index = -1;
  enum class Damage { Truncate, FlipBit, Garbage } damage = Damage::Truncate;
  uint32_t damage_seed = 0;
  // Display control (MS-RDPEDISP over MS-RDPEDYC) after the first finalization: the client is asked for a size, sends the monitor layout,
  // and the server reactivates at that size.
  bool display = false;
};

struct Results {
  bool tls_done = false, nla_done = false, info_ok = false, confirm_ok = false, license_done = false;
  int confirm_actives = 0, finalizations = 0;
  uint32_t requested_protocols = 0;
  std::string cookie, info_user, info_domain, info_password, nla_user, nla_password, license_user, license_machine;
  std::vector<std::string> input;   // the client's input events as text, in order
  std::string clipboard_from_client;
  int clipboard_format_lists = 0;
  bool closed_by_server = false;
  std::string error;   // what the server found wrong with the client
  int messages_sent = 0;
  std::vector<std::string> channel_names;   // the static channels the client asked for, in order
  uint32_t dvc_version = 0;                 // the client's DYNVC_CAPS_RSP
  uint32_t dvc_create_status = 0xFFFFFFFF;  // its Create Response for display control
  uint32_t layout_width = 0, layout_height = 0, layouts = 0, layout_flags = 0;
};

struct RsaKey {
  Bytes blob;
  crypto::RsaKeyParts parts;
};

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
  uint16_t user_id = 7, io = 1003, clip = 0, dynvc_id = 0;
  uint16_t demanded_width = 800, demanded_height = 600;
  int activations = 0;
  bool exercised = false, clip_data_asked = false, info_seen = false, in_licensing = false;
  // Licensing
  uint8_t server_random[32], client_random[32], mac_salt[16], licensing_key[16];
  Bytes challenge = {'T', 'E', 'S', 'T', 0};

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
  void mcs(uint16_t channel, const Bytes& payload) {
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
    m.push_back(0);
    le16(m, 0);
    add(m, body);
    share_control(7, m);
  }
  void fast_path(uint8_t code, const Bytes& data) {
    Bytes update = {code};
    le16(update, uint32_t(data.size()));
    add(update, data);
    Bytes m = {0x00};
    be16(m, 0x8000 | uint32_t(update.size() + 3));
    add(m, update);
    emit(m);
  }
  // Static virtual channel data, in one chunk.
  void channel(uint16_t id, const Bytes& data) {
    Bytes m;
    le32(m, uint32_t(data.size()));
    le32(m, 0x03 | 0x10);   // FIRST | LAST | SHOW_PROTOCOL
    add(m, data);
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
    if (!secure) {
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
    if (m.size() < 11 || m[5] != 0xE0) return error("no X.224 Connection Request");
    std::string text(m.begin() + 11, m.end());
    const size_t crlf = text.find("\r\n");
    if (text.rfind("Cookie: mstshash=", 0) == 0 && crlf != std::string::npos) results.cookie = text.substr(17, crlf - 17);
    if (m.size() >= 8 && m[m.size() - 8] == 1) results.requested_protocols = get32(&m[m.size() - 4]);
    Bytes cc = {0x00, 0xD0, 0, 0, 0x12, 0x34, 0};
    if (config.negotiation_failure) {
      add(cc, {3, 0, 8, 0});
      le32(cc, uint32_t(config.negotiation_failure));
    } else if (!config.no_negotiation) {
      add(cc, {2, 0x1F, 8, 0});
      le32(cc, config.select);
    }
    cc[0] = uint8_t(cc.size() - 1);
    Bytes v = {3, 0};
    be16(v, uint32_t(cc.size() + 4));
    add(v, cc);
    add(*end->out, v);
    if (config.negotiation_failure || config.no_negotiation) {
      closing = true;
      return;
    }
    secure = true;
    nla = config.select == 2 || config.select == 8;
    if (nla) {
      const ConstByteView key = CredSspClient::subject_public_key(ConstByteView(pki.server_der.data(), pki.server_der.size()));
      credssp = std::make_unique<credssp_test::CredSspTestServer>(config.user, config.domain, config.password, Bytes(key.data(), key.data() + key.size()));
    }
  }

  void take_apart() {
    while (!closing && !stream.empty()) {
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
        const Bytes data(p.begin() + at, p.end());
        if (channel == io) return io_data(data);
        if (clip && channel == clip) return clipboard_data(data);
        if (dynvc_id && channel == dynvc_id) return dynvc_data(data);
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
    for (size_t b = at; b + 4 <= p.size();) {
      const uint32_t type = get16(&p[b]), n = get16(&p[b + 2]);
      if (n < 4 || b + n > p.size()) return error("a client data block of the wrong length");
      if (type == 0xC001) {
        core = get16(&p[b + 8]) >= 200 && get16(&p[b + 10]) >= 200 && n >= 216 && get32(&p[b + 212]) == config.select;
      }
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
    for (size_t i = 0; i < results.channel_names.size(); ++i) {
      if (results.channel_names[i] == "cliprdr") clip = uint16_t(1004 + i);
      if (results.channel_names[i] == "drdynvc") dynvc_id = uint16_t(1004 + i);
    }
    // Server data: SC_CORE, SC_SECURITY (no encryption), SC_NET.
    Bytes blocks;
    le16(blocks, 0x0C01), le16(blocks, 16), le32(blocks, 0x00080004), le32(blocks, config.select), le32(blocks, 0);
    le16(blocks, 0x0C02), le16(blocks, 12), le32(blocks, 0), le32(blocks, 0);
    le16(blocks, 0x0C03), le16(blocks, uint32_t(8 + 2 * channels + (channels & 1 ? 2 : 0))), le16(blocks, io), le16(blocks, uint32_t(channels));
    for (int i = 0; i < channels; ++i) le16(blocks, uint32_t(1004 + i));
    if (channels & 1) le16(blocks, 0);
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
    const uint32_t cb_domain = get16(&d[12]), cb_user = get16(&d[14]), cb_password = get16(&d[16]);
    size_t at = 22;
    if (at + cb_domain + 2 + cb_user + 2 + cb_password + 2 > d.size()) return error("a Client Info PDU with the wrong lengths");
    results.info_domain = from_utf16(&d[at], cb_domain);
    at += cb_domain + 2;
    results.info_user = from_utf16(&d[at], cb_user);
    at += cb_user + 2;
    results.info_password = from_utf16(&d[at], cb_password);
    results.info_ok = (flags & 0x10) && (flags & 0x00020000);
    // Licensing.
    if (config.licensing == Licensing::Skip) return demand_active(800, 600);
    if (config.licensing == Licensing::ValidClient) {
      Bytes alert = {0xFF, 0x83, 16, 0};
      le32(alert, 7);   // STATUS_VALID_CLIENT
      le32(alert, 2);   // ST_NO_TRANSITION
      le16(alert, 4), le16(alert, 0);
      license(alert);
      return demand_active(800, 600);
    }
    in_licensing = true;
    license_request();
  }

  void license(const Bytes& message) {
    Bytes m;
    le16(m, 0x0080);
    le16(m, 0);
    add(m, message);
    mcs(io, m);
  }

  void license_request() {
    random.fill(ByteView(server_random, 32));
    // A proprietary certificate with the RSA key (2.2.1.4.3.1).
    const ConstByteView n = license_key->parts.modulus, e = license_key->parts.exponent;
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
      return demand_active(800, 600);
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
    Bytes m;
    le32(m, 0x000103EA);
    le16(m, 4);
    le16(m, uint32_t(caps.size() + 4));
    add(m, {'R', 'D', 'P', 0});
    le16(m, uint32_t(count)), le16(m, 0);
    add(m, caps);
    le32(m, 0);   // sessionId
    share_control(1, m);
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
    bool bitmap_ok = false, input_ok = false, general_ok = false, order_ok = false;
    for (uint32_t i = 0; i < sets; ++i) {
      if (at + 4 > d.size()) return error("a Confirm Active with too few capability sets");
      const uint32_t type = get16(&d[at]), n = get16(&d[at + 2]);
      if (n < 4 || at + n > d.size()) return error("a capability set of the wrong length");
      seen |= 1u << (type & 31);
      if (type == 1) general_ok = n == 24 && (get16(&d[at + 14]) & 0x0001);
      if (type == 2) bitmap_ok = n == 28 && get16(&d[at + 12]) == expected_width() && get16(&d[at + 14]) == expected_height();
      if (type == 3) order_ok = n == 88 && std::all_of(d.begin() + long(at) + 36, d.begin() + long(at) + 68, [](uint8_t b) { return b == 0; });
      if (type == 13) input_ok = n == 88 && (get16(&d[at + 4]) & 0x0001);
      at += n;
    }
    if (at != d.size()) return error("bytes after the capability sets");
    const uint32_t wanted = (1u << 1) | (1u << 2) | (1u << 3) | (1u << 8) | (1u << 13) | (1u << 20);
    results.confirm_ok = (seen & wanted) == wanted && general_ok && bitmap_ok && input_ok && order_ok;
    if (!results.confirm_ok) printf("  confirm active: sets %x general %d bitmap %d input %d order %d\n", seen, general_ok, bitmap_ok, input_ok, order_ok);
    ++results.confirm_actives;
  }
  uint16_t expected_width() const { return demanded_width; }
  uint16_t expected_height() const { return demanded_height; }

  void font_list() {
    ++results.finalizations;
    // The server's finalization: Synchronize, Control Cooperate, Control Granted Control, Font Map.
    share_data(31, {1, 0, 0xEA, 0x03});
    share_data(20, {4, 0, 0, 0, 0, 0, 0, 0});
    Bytes granted = {2, 0};
    le16(granted, user_id + 1001);
    le32(granted, 0x03EA);
    share_data(20, granted);
    share_data(40, {0, 0, 0, 0, 3, 0, 4, 0});
    ++activations;
    if (config.reactivate && activations == 1) {
      share_control(6, {0, 0, 0, 0, 1, 0, 0});   // Deactivate All (shareId, lengthSourceDescriptor, source)
      return demand_active(1024, 768);
    }
    if (config.display) {
      if (activations == 1) return display_control();
      return finish();   // (the reactivation at the layout's size)
    }
    if (!config.exercise) return finish();
    updates();
  }

  void updates() {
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
        if (!exercised) exercise();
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

  void finish() {
    if (config.final_error) {
      Bytes e;
      le32(e, config.final_error);
      share_data(47, e);
    }
    closing = true;
  }
};

struct Host final : ISessionHost {
  std::vector<std::pair<std::string, std::string>> answers;   // (user, password) for each question
  int asked = 0, identity_asked = 0, changes = 0;
  bool asked_failed = false;
  void session_changed() override { ++changes; }
  bool ask_credentials(CredentialFields, bool failed, Credentials* credentials) override {
    asked_failed |= failed;
    if (size_t(asked) >= answers.size()) {
      ++asked;
      return false;
    }
    const auto& a = answers[size_t(asked++)];
    return credentials->user.assign(StringView(a.first.data(), a.first.size())) && credentials->password.assign(StringView(a.second.data(), a.second.size()));
  }
  bool ask_identity(const IdentityQuestion&) override {
    ++identity_asked;
    return false;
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
    UniquePointer<RemoteSession> session = make_rdp_session(run.a, env, run.host);
    CHECK(bool(session));
    net.serve("rdp.test:3389", [&]() {
      auto server = std::make_unique<RdpServer>(run.a, run.pki, config, run.results);
      server->session = session.get();
      server->license_key = g_rsa;
      return std::unique_ptr<fakenet::IPeer>(std::move(server));
    });
    SessionSettings settings;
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
    (void)session->run(settings);
    {
      std::lock_guard<std::mutex> lock(m);
      over = true;
    }
    cv.notify_all();
    watchdog.join();
    if (resizer.joinable()) resizer.join();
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
  }
}

uint32_t pixel(const Run& r, uint32_t x, uint32_t y) { return x < r.width && y < r.height ? r.pixels[size_t(y) * r.width + x] : 0xDEADBEEF; }

void test_full_session() {
  Run run;
  run.pki.make("rdp.test", run.random);
  Config config;
  run_session(run, config);
  const Results& r = run.results;
  if (!r.error.empty()) printf("  server: %s\n", r.error.c_str());
  CHECK(r.error.empty());
  CHECK(r.requested_protocols == (1 | 2 | 8));
  CHECK(r.cookie == "alice");
  CHECK(r.tls_done);
  CHECK(r.info_ok && r.info_user == "alice" && r.info_domain == "CORP" && r.info_password == "S3cret!");
  CHECK(r.confirm_actives == 2 && r.confirm_ok && r.finalizations == 2);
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
  CHECK(run.have_cursor && !run.cursor_hidden && run.cursor_w == 2 && run.cursor_h == 2 && run.cursor_hot == 101);
  CHECK(run.bell);
  // The clipboard both ways.
  CHECK(run.clipboard == "h\xC3\xA9llo\nworld");
  CHECK(r.clipboard_from_client == "local\r\ntext");
  // The input, in order.
  const std::vector<std::string> expected = {
      "key 1E down", "key 1E up", "key 1D down ext1", "key 45 down", "key 4B down ext", "mouse 0800 5,6", "mouse 9000 5,6", "mouse 1000 5,6",
      "mousex 8001 1023,0", "mouse 0388 5,6", "unicode D83D down", "unicode D83D up", "unicode DE00 down", "unicode DE00 up",
      "key 1D down", "key 38 down", "key 53 down ext", "key 53 up ext", "key 38 up", "key 1D up", "sync 5", "refresh 0,0-1023,767", "hide", "show"};
  std::vector<std::string> got;
  for (const auto& e : r.input)
    if (e.rfind("slow input", 0) != 0) got.push_back(e);
  CHECK(got == expected);
  if (got != expected)
    for (size_t i = 0; i < got.size(); ++i) printf("  input %zu: %s\n", i, got[i].c_str());
  CHECK(run.a.live == 0);
}

// Display control: the server opens drdynvc and the display control channel; a size asked for (twice, as a drag does) is sent once, the last,
// and brought within the limits (an even width), and the server's reactivation at that size resizes the framebuffer.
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
  {
    Run run;
    run.pki.make("rdp.test", run.random);
    Config config;
    config.no_negotiation = true;
    run_session(run, config);
    CHECK(run.error == SessionError::Unsupported && run.detail.find("Standard RDP Security") != std::string::npos);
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

}  // namespace

int main() {
  CounterRandom random;
  static RsaKey key;
  key.blob.resize(crypto::rsa_generated_blob_size(512, 65537));
  CHECK(crypto::rsa_generate(512, 65537, random, ByteView(key.blob.data(), key.blob.size())));
  CHECK(crypto::rsa_parse_blob(ConstByteView(key.blob.data(), key.blob.size()), &key.parts));
  g_rsa = &key;

  printf("full session\n");
  test_full_session();
  printf("display control\n");
  test_display_control();
  printf("network level authentication\n");
  test_nla();
  printf("licensing\n");
  test_licensing();
  printf("refusals\n");
  test_refusals();
  printf("damage\n");
  test_damage();
  if (g_failed) {
    printf("RdpTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RdpTest: all passed\n");
  return 0;
}
