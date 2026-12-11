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

// Host tests for the VNC viewer (src/Network/RemoteDesktop/Vnc): a fake RFB server in the test (RFC 6143) that speaks versions 3.3, 3.7 and
// 3.8, the security types None, VNC authentication, VeNCrypt (with X.509 TLS from tests/VpnTlsServer.hpp and anonymous TLS from
// tests/VncAnonTlsServer.hpp) and the old anonymous "TLS" type, and sends pictures in every encoding the viewer asks for, each built here from
// the specification; the extended mouse buttons and the Extended Clipboard both ways; then damaged copies of the same messages. Against a real
// server (QEMU's): tests/vnc_live.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "Audio/AudioMixer.hpp"
#include "FakeNet.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"
#include "Media/Zlib.hpp"
#include "Network/RemoteDesktop/RemoteKeys.hpp"
#include "Network/RemoteDesktop/Vnc/VncSession.hpp"
using namespace network;
#include "VpnTlsServer.hpp"
#include "VncAnonTlsServer.hpp"
#include "Crypto/Ffdh.hpp"
using namespace network::remote;
using fakenet::FakeNetwork;
using Bytes = std::vector<uint8_t>;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

static TestAllocator g_alloc;
static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

struct XorShiftRandom final : crypto::IRandom {
  uint64_t s = 0x9E3779B97F4A7C15ull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      s ^= s << 13;
      s ^= s >> 7;
      s ^= s << 17;
      b = static_cast<uint8_t>(s >> 24);
    }
    return true;
  }
};

// ---- bytes

static void be16(Bytes& b, uint32_t v) { b.insert(b.end(), {uint8_t(v >> 8), uint8_t(v)}); }
static void be32(Bytes& b, uint32_t v) { b.insert(b.end(), {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}); }
static void add(Bytes& b, const Bytes& more) { b.insert(b.end(), more.begin(), more.end()); }
static void add(Bytes& b, const std::string& s) { b.insert(b.end(), s.begin(), s.end()); }
static uint32_t get_be32(const Bytes& b, size_t at) { return (uint32_t{b[at]} << 24) | (uint32_t{b[at + 1]} << 16) | (uint32_t{b[at + 2]} << 8) | b[at + 3]; }
static uint32_t get_be16(const Bytes& b, size_t at) { return (uint32_t{b[at]} << 8) | b[at + 1]; }

// A pixel of the default format (32 bits, little-endian, 0x00RRGGBB).
static void pixel32(Bytes& b, uint32_t argb) { b.insert(b.end(), {uint8_t(argb), uint8_t(argb >> 8), uint8_t(argb >> 16), 0}); }
static void cpixel(Bytes& b, uint32_t argb) { b.insert(b.end(), {uint8_t(argb), uint8_t(argb >> 8), uint8_t(argb >> 16)}); }
static void tpixel(Bytes& b, uint32_t argb) { b.insert(b.end(), {uint8_t(argb >> 16), uint8_t(argb >> 8), uint8_t(argb)}); }

static void rect(Bytes& b, uint32_t x, uint32_t y, uint32_t w, uint32_t h, int32_t encoding) {
  be16(b, x);
  be16(b, y);
  be16(b, w);
  be16(b, h);
  be32(b, static_cast<uint32_t>(encoding));
}
static Bytes update_header(uint32_t count) {
  Bytes b = {0, 0};
  be16(b, count);
  return b;
}

// A zlib stream over many pieces, as a VNC server's: the header first, then each piece ends with a sync flush.
struct Deflater {
  bool started = false;
  Bytes piece(const Bytes& data) {
    Bytes out;
    if (!started) out = {0x78, 0x9C}, started = true;
    ByteBuffer d(g_alloc);
    if (!media::deflate_message(ConstByteView(data.data(), data.size()), &d, 6, g_alloc)) abort();
    out.insert(out.end(), d.view().data(), d.view().data() + d.size());
    out.insert(out.end(), {0, 0, 0xFF, 0xFF});
    return out;
  }
};

// Tight's compact length.
static void compact(Bytes& b, uint32_t n) {
  b.push_back(uint8_t((n & 0x7F) | (n > 0x7F ? 0x80 : 0)));
  if (n > 0x7F) {
    b.push_back(uint8_t(((n >> 7) & 0x7F) | (n > 0x3FFF ? 0x80 : 0)));
    if (n > 0x3FFF) b.push_back(uint8_t(n >> 14));
  }
}

// ---- pictures

struct Picture {
  uint32_t w = 0, h = 0;
  std::vector<uint32_t> p;
  Picture(uint32_t width, uint32_t height, uint32_t fill = 0xFF000000u) : w(width), h(height), p(size_t{width} * height, fill) {}
  uint32_t& at(uint32_t x, uint32_t y) { return p[size_t{y} * w + x]; }
  uint32_t at(uint32_t x, uint32_t y) const { return p[size_t{y} * w + x]; }
};

static uint32_t noise(uint32_t x, uint32_t y) {
  uint32_t v = x * 0x9E3779B1u ^ (y + 0x7F4A7C15u) * 0x85EBCA77u;
  v ^= v >> 15;
  v *= 0x2C1B3C6Du;
  v ^= v >> 12;
  return 0xFF000000u | (v & 0xFFFFFFu);
}

static bool same_as(RemoteSession& s, const Picture& expected, uint32_t ox = 0, uint32_t oy = 0) {
  RemoteFramebuffer& fb = s.framebuffer();
  kernel::ScopedMutex lock(fb.mutex());
  if (ox + expected.w > fb.width() || oy + expected.h > fb.height()) return false;
  for (uint32_t y = 0; y < expected.h; ++y) {
    ArrayView<const uint32_t> row = static_cast<const RemoteFramebuffer&>(fb).span(ox, oy + y, expected.w);
    for (uint32_t x = 0; x < expected.w; ++x)
      if (row[x] != expected.at(x, y)) {
        printf("  pixel (%u, %u) is %08x, expected %08x\n", ox + x, oy + y, row[x], expected.at(x, y));
        return false;
      }
  }
  return true;
}

// ---- the server

// The server's half of a TLS connection: TlsServer reads what the client sent from `rx` and writes into the peer's answer.
struct ServerEnd final : ITcpSocket {
  Bytes rx;
  Bytes* out = nullptr;
  TcpState state() const override { return TcpState::Established; }
  bool connect(Ipv4Address, uint16_t) override { return true; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override {
    out->insert(out->end(), data.data(), data.data() + data.size());
    return static_cast<uint32_t>(data.size());
  }
  uint32_t receive(ByteView buffer) override {
    const size_t n = rx.size() < buffer.size() ? rx.size() : buffer.size();
    for (size_t i = 0; i < n; ++i) buffer[i] = rx[i];
    rx.erase(rx.begin(), rx.begin() + n);
    return static_cast<uint32_t>(n);
  }
  uint32_t available() const override { return static_cast<uint32_t>(rx.size()); }
  uint32_t unsent_or_unacknowledged() const override { return 0; }
  bool is_connected() const override { return true; }
  bool peer_closed() const override { return false; }
  bool failed() const override { return false; }
  void close() override {}
  void abort() override {}
  uint16_t local_port() const override { return 5900; }
  Ipv4Address remote_address() const override { return Ipv4Address::make(10, 0, 0, 1); }
  uint16_t remote_port() const override { return 40000; }
};

// What the fake server does and what it saw. Shared by every connection the client makes.
struct Script {
  std::string version = "RFB 003.008\n";
  Bytes types = {1};               // 3.7 and 3.8: the security types offered
  uint32_t type33 = 1;             // 3.3: the one the server decides on
  std::string refuse;              // 3.7+: refuse the connection with this reason (an empty list)
  std::string password;            // VNC authentication
  std::vector<uint32_t> subtypes;  // VeNCrypt
  std::string user;                // VeNCrypt Plain
  const vpntest::TestPki* pki = nullptr;
  crypto::IRandom* random = nullptr;
  Bytes inner_types = {2};         // the old "TLS" type (18): the types offered inside TLS
  // anonymous TLS (VeNCrypt TLSNone/TLSVnc/TLSPlain, type 18): how the server is set up
  std::function<void(vnctest::AnonTlsServer&)> anon_setup;
  bool extended_buttons = false;   // the server said it has ExtendedMouseButtons (an update of the script's carries the rectangle)
  // TigerVNC's extensions: the server has continuous updates (an EndOfContinuousUpdates answers a SetEncodings that asks for them) and fences
  // (a ServerFence with these flags and payload answers one that asks for them); the client's fences that ask are answered (with the flags
  // the server knows, which `fence_echo_mask` says) unless `fence_echo` is off; enabling continuous updates sends every update the script has
  // left at once.
  bool continuous = false, fence = false, fence_echo = true;
  uint32_t first_fence_flags = vnc::fence::kRequest | vnc::fence::kBlockBefore, fence_echo_mask = 7;
  Bytes first_fence_payload = {1, 2, 3};
  bool cu_on = false;              // the client has them enabled
  int incremental_while_cu = 0;    // incremental requests while they were on (which the server ignores and the client should not send)
  bool anon_for_certificates = false;   // the anonymous TLS server for the X.509 subtypes too (to see what a certificate connection offers)
  // What the server answers a client message with (the Extended Clipboard's Provide to a Request, ...): bytes said after it, before anything else.
  std::function<Bytes(const Bytes&)> reply;
  uint32_t fail_result = 1;        // the SecurityResult for a wrong password (2: too many attempts)
  uint16_t width = 64, height = 48;
  std::string name = "Test desktop";
  std::vector<Bytes> updates;      // one per update request
  size_t next_update = 0;
  bool close_after_updates = false;          // close right after the last one is sent (damaged-data runs)
  std::function<bool(const Script&)> close_when;   // else: close when an update is asked for and none is left, or when this says so

  int connections = 0;
  std::string client_version;
  Bytes chosen_types;
  std::vector<uint32_t> chosen_subtypes;
  int auth_good = 0, auth_bad = 0;
  std::vector<std::string> plain_seen;
  int shared = -1;
  std::vector<Bytes> messages;     // what the client sent after ClientInit
  std::string error;               // something the client did that it should not have
  // what the anonymous TLS server saw
  std::vector<uint16_t> anon_client_suites;
  bool anon_client_tls13 = false, anon_client_alert = false;
  std::string anon_failure;
  uint32_t inner_chosen = 0;

  size_t count(uint8_t type) const {
    size_t n = 0;
    for (auto& m : messages) n += m[0] == type;
    return n;
  }
};

// A ServerFence (or the client's, the same layout): padding, the flags, the payload's length and the payload.
static Bytes server_fence_message(uint32_t flags, const Bytes& payload) {
  Bytes b = {248, 0, 0, 0};
  be32(b, flags);
  b.push_back(uint8_t(payload.size()));
  add(b, payload);
  return b;
}

static void vnc_response(const std::string& password, const uint8_t challenge[16], uint8_t out[16]) {
  // The key as VNC servers make it: each password byte mirrored (bit 0 becomes bit 7), written independently of the client's loop.
  static const uint8_t mirror[16] = {0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE, 0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF};
  uint8_t key[8] = {};
  for (size_t i = 0; i < 8 && i < password.size(); ++i) {
    const uint8_t c = static_cast<uint8_t>(password[i]);
    key[i] = static_cast<uint8_t>((mirror[c & 15] << 4) | mirror[c >> 4]);
  }
  crypto::Des des;
  des.set_key(key);
  des.encrypt_block(challenge, out);
  des.encrypt_block(challenge + 8, out + 8);
}

struct VncPeer final : fakenet::IPeer {
  enum class Stage { Version, Choice, VncResponse, VeVersion, VeSubtype, Tls, InnerChoice, Plain, Init, Messages };
  Script& s;
  Stage stage = Stage::Version;
  Bytes in;
  Bytes* out = nullptr;
  uint32_t minor = 0;
  uint8_t challenge[16];
  uint32_t subtype = 0;
  SharedPointer<ServerEnd> end;
  std::unique_ptr<vpntest::TlsServer> tls;
  std::unique_ptr<vnctest::AnonTlsServer> anon;
  bool type18 = false;

  explicit VncPeer(Script& script) : s(script) {
    for (int i = 0; i < 16; ++i) challenge[i] = static_cast<uint8_t>(0x30 + i * 7 + script.connections);
  }
  ~VncPeer() {
    if (anon) {
      s.anon_client_suites = anon->client_suites;
      s.anon_client_tls13 = anon->client_offered_tls13;
      s.anon_client_alert = anon->client_sent_alert;
      s.anon_failure = anon->failure;
    }
  }

  void say(const Bytes& b) {
    if (tls && tls->state == vpntest::TlsServer::State::Open) tls->send(b.data(), b.size());
    else if (anon && anon->state == vnctest::AnonTlsServer::State::Open) anon->send(b.data(), b.size());
    else out->insert(out->end(), b.begin(), b.end());
  }
  void start_anon() {
    end = SharedPointer<ServerEnd>::make(g_alloc);
    end->out = out;
    anon = std::make_unique<vnctest::AnonTlsServer>();
    anon->tcp = SharedPointer<ITcpSocket>(end);
    anon->random = s.random;
    if (s.anon_setup) s.anon_setup(*anon);
    stage = Stage::Tls;
  }
  void result(uint32_t r, const std::string& reason) {
    Bytes b;
    be32(b, r);
    if (r && minor >= 8) {
      be32(b, static_cast<uint32_t>(reason.size()));
      add(b, reason);
    }
    say(b);
  }
  void on_connect(Bytes& o) override {
    ++s.connections;
    out = &o;
    say(Bytes(s.version.begin(), s.version.end()));
  }
  bool on_data(const Bytes& data, Bytes& o) override {
    out = &o;
    if (end) end->out = &o;
    if (tls) {
      end->rx.insert(end->rx.end(), data.begin(), data.end());
      const bool was_open = tls->state == vpntest::TlsServer::State::Open;
      tls->poll();
      if (tls->state == vpntest::TlsServer::State::Failed) {
        s.error = "TLS: " + tls->failure;
        return false;
      }
      if (tls->state != vpntest::TlsServer::State::Open) return true;
      in.insert(in.end(), tls->app_in.begin(), tls->app_in.end());
      tls->app_in.clear();
      if (!was_open && !tls_opened()) return false;
    } else if (anon) {
      end->rx.insert(end->rx.end(), data.begin(), data.end());
      const bool was_open = anon->state == vnctest::AnonTlsServer::State::Open;
      anon->poll();
      if (anon->state == vnctest::AnonTlsServer::State::Failed || anon->state == vnctest::AnonTlsServer::State::Closed) {
        s.anon_failure = anon->failure;
        return false;
      }
      if (anon->state != vnctest::AnonTlsServer::State::Open) return true;
      in.insert(in.end(), anon->app_in.begin(), anon->app_in.end());
      anon->app_in.clear();
      if (!was_open && !tls_opened()) return false;
    } else {
      in.insert(in.end(), data.begin(), data.end());
    }
    return process();
  }
  bool pending = false;   // an update request is waiting for an update the script has not made yet

  bool tls_opened() {
    if (type18) {   // the list of types again, inside TLS
      Bytes b = {uint8_t(s.inner_types.size())};
      add(b, s.inner_types);
      say(b);
      stage = Stage::InnerChoice;
    } else if (subtype == kVncX509None() || subtype == vnc::kVencryptTlsNone) {
      result(0, "");
      stage = Stage::Init;
    } else if (subtype == vnc::kVencryptX509Vnc || subtype == vnc::kVencryptTlsVnc) {
      say(Bytes(challenge, challenge + 16));
      stage = Stage::VncResponse;
    } else {
      stage = Stage::Plain;
    }
    return true;
  }
  static uint32_t kVncX509None() { return vnc::kVencryptX509None; }
  Bytes take(size_t n) {
    Bytes b(in.begin(), in.begin() + n);
    in.erase(in.begin(), in.begin() + n);
    return b;
  }
  void send_update() {
    if (s.next_update < s.updates.size()) say(s.updates[s.next_update++]);
  }

  bool process() {
    for (;;) {
      switch (stage) {
        case Stage::Version: {
          if (in.size() < 12) return true;
          const Bytes v = take(12);
          s.client_version.assign(v.begin(), v.end());
          minor = v[10] - '0';
          if (minor == 3) {
            Bytes b;
            be32(b, s.type33);
            if (s.type33 == 0) {
              be32(b, static_cast<uint32_t>(s.refuse.size()));
              add(b, s.refuse);
              say(b);
              return false;
            }
            say(b);
            if (s.type33 == vnc::kSecurityVnc) {
              say(Bytes(challenge, challenge + 16));
              stage = Stage::VncResponse;
            } else {
              stage = Stage::Init;
            }
            break;
          }
          if (!s.refuse.empty()) {
            Bytes b = {0};
            be32(b, static_cast<uint32_t>(s.refuse.size()));
            add(b, s.refuse);
            say(b);
            return false;
          }
          Bytes b = {uint8_t(s.types.size())};
          add(b, s.types);
          say(b);
          stage = Stage::Choice;
          break;
        }
        case Stage::Choice: {
          if (in.empty()) return true;
          const uint8_t type = take(1)[0];
          s.chosen_types.push_back(type);
          bool offered = false;
          for (uint8_t t : s.types) offered |= t == type;
          if (!offered) {
            s.error = "chose a type that was not offered";
            return false;
          }
          if (type == vnc::kSecurityNone) {
            if (minor >= 8) result(0, "");
            stage = Stage::Init;
          } else if (type == vnc::kSecurityTls) {   // anonymous TLS at once
            type18 = true;
            start_anon();
            if (!in.empty()) {
              s.error = "data before the TLS handshake";
              return false;
            }
            return true;
          } else if (type == vnc::kSecurityVnc) {
            say(Bytes(challenge, challenge + 16));
            stage = Stage::VncResponse;
          } else {
            say({0, 2});
            stage = Stage::VeVersion;
          }
          break;
        }
        case Stage::VeVersion: {
          if (in.size() < 2) return true;
          const Bytes v = take(2);
          if (v[0] != 0 || v[1] != 2) {
            s.error = "VeNCrypt version";
            return false;
          }
          Bytes b = {0, uint8_t(s.subtypes.size())};
          for (uint32_t t : s.subtypes) be32(b, t);
          say(b);
          stage = Stage::VeSubtype;
          break;
        }
        case Stage::VeSubtype: {
          if (in.size() < 4) return true;
          subtype = get_be32(take(4), 0);
          s.chosen_subtypes.push_back(subtype);
          if (subtype == vnc::kVencryptPlain) {
            stage = Stage::Plain;
            break;
          }
          say({1});
          if (subtype == vnc::kVencryptTlsNone || subtype == vnc::kVencryptTlsVnc || subtype == vnc::kVencryptTlsPlain || s.anon_for_certificates) {
            start_anon();
          } else {
            end = SharedPointer<ServerEnd>::make(g_alloc);
            end->out = out;
            tls = std::make_unique<vpntest::TlsServer>();
            tls->tcp = SharedPointer<ITcpSocket>(end);
            tls->pki = s.pki;
            tls->random = s.random;
            stage = Stage::Tls;
          }
          if (!in.empty()) {
            s.error = "data before the TLS handshake";
            return false;
          }
          return true;
        }
        case Stage::Tls: return true;
        case Stage::InnerChoice: {
          if (in.empty()) return true;
          const uint8_t type = take(1)[0];
          s.inner_chosen = type;
          if (std::find(s.inner_types.begin(), s.inner_types.end(), type) == s.inner_types.end()) {
            s.error = "chose a type inside TLS that was not offered";
            return false;
          }
          if (type == vnc::kSecurityNone) {
            if (minor >= 8) result(0, "");
            stage = Stage::Init;
          } else {
            say(Bytes(challenge, challenge + 16));
            stage = Stage::VncResponse;
          }
          break;
        }
        case Stage::Plain: {
          if (in.size() < 8) return true;
          const uint32_t ul = get_be32(in, 0), pl = get_be32(in, 4);
          if (in.size() < 8 + size_t{ul} + pl) return true;
          take(8);
          const Bytes u = take(ul), p = take(pl);
          const std::string user(u.begin(), u.end()), password(p.begin(), p.end());
          s.plain_seen.push_back(user + ":" + password);
          if (user == s.user && password == s.password) {
            ++s.auth_good;
            result(0, "");
            stage = Stage::Init;
            break;
          }
          ++s.auth_bad;
          result(s.fail_result, "Authentication failed");
          return false;
        }
        case Stage::VncResponse: {
          if (in.size() < 16) return true;
          const Bytes r = take(16);
          uint8_t expected[16];
          vnc_response(s.password, challenge, expected);
          if (memcmp(expected, r.data(), 16) == 0) {
            ++s.auth_good;
            result(0, "");
            stage = Stage::Init;
            break;
          }
          ++s.auth_bad;
          result(s.fail_result, s.fail_result == 2 ? "Too many authentication failures" : "Authentication failed");
          return false;
        }
        case Stage::Init: {
          if (in.empty()) return true;
          s.shared = take(1)[0];
          Bytes b;
          be16(b, s.width);
          be16(b, s.height);
          // The server's own format: 32 bits, big-endian (the client sets its own).
          add(b, Bytes{32, 24, 1, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0});
          be32(b, static_cast<uint32_t>(s.name.size()));
          add(b, s.name);
          say(b);
          stage = Stage::Messages;
          break;
        }
        case Stage::Messages: {
          if (in.empty()) return true;
          size_t length = 0;
          switch (in[0]) {
            case 0: length = 20; break;
            case 2:
              if (in.size() < 4) return true;
              length = 4 + 4 * size_t{get_be16(in, 2)};
              break;
            case 3: length = 10; break;
            case 4: length = 8; break;
            case 5:
              if (in.size() < 2) return true;
              length = 6;
              if (in[1] & 0x80) {   // the extended PointerEvent: a byte more
                if (!s.extended_buttons) {
                  s.error = "an extended PointerEvent before the server said it has them";
                  return false;
                }
                length = 7;
              }
              break;
            case 6: {
              if (in.size() < 8) return true;
              const uint32_t l = get_be32(in, 4);
              length = 8 + size_t{(l & 0x80000000u) ? 0u - l : l};   // (the Extended Clipboard's negative length)
              break;
            }
            case 251:
              if (in.size() < 8) return true;
              length = 8 + 16 * size_t{in[6]};
              break;
            case 255:
              if (in.size() < 2) return true;
              if (in[1] == 1) {   // audio: enable and disable, or the format
                if (in.size() < 4) return true;
                length = get_be16(in, 2) == vnc::qemu_audio::kSetFormat ? 10 : 4;
                break;
              }
              if (in[1] != 0) {
                s.error = "an unknown QEMU message";
                return false;
              }
              length = 12;
              break;
            case 150: length = 10; break;
            case 248:
              if (in.size() < 9) return true;
              length = 9 + size_t{in[8]};
              break;
            default:
              s.error = "an unknown client message " + std::to_string(in[0]);
              return false;
          }
          if (in.size() < length) return true;
          const Bytes m = take(length);
          s.messages.push_back(m);
          if (m[0] == 2) {   // SetEncodings: the extensions' first messages
            bool cu = false, fence = false;
            for (size_t i = 4; i + 4 <= m.size(); i += 4) {
              cu |= static_cast<int32_t>(get_be32(m, i)) == vnc::kContinuousUpdates;
              fence |= static_cast<int32_t>(get_be32(m, i)) == vnc::kFence;
            }
            if (cu && s.continuous) say({150});
            if (fence && s.fence) say(server_fence_message(s.first_fence_flags, s.first_fence_payload));
          } else if (m[0] == 150) {   // EnableContinuousUpdates
            s.cu_on = m[1] != 0;
            if (!s.cu_on) say({150});
            else while (s.next_update < s.updates.size()) send_update();
          } else if (m[0] == 248) {   // a fence of the client's
            const uint32_t flags = get_be32(m, 4);
            if ((flags & vnc::fence::kRequest) && s.fence_echo)
              say(server_fence_message(flags & s.fence_echo_mask & ~vnc::fence::kRequest, Bytes(m.begin() + 9, m.end())));
          } else if (m[0] == 3 && m[1] == 1 && s.cu_on) {
            ++s.incremental_while_cu;
          }
          if (s.reply) {
            const Bytes answer = s.reply(m);
            if (!answer.empty()) say(answer);
          }
          if (s.close_when && s.close_when(s)) return false;
          if (m[0] == 3) {
            if (s.next_update >= s.updates.size() && !s.close_when) return false;
            pending = s.next_update >= s.updates.size();
            send_update();
            if (s.close_after_updates && s.next_update >= s.updates.size()) return false;
          } else if (pending && s.next_update < s.updates.size()) {   // (the script made one meanwhile, e.g. the answer to SetDesktopSize)
            pending = false;
            send_update();
          }
          break;
        }
      }
    }
  }
};

// ---- the program's side

struct Host final : ISessionHost {
  RemoteSession* session = nullptr;
  std::vector<std::string> passwords;   // answers to credential questions, in turn
  std::string user;
  int asked = 0, failed_asks = 0, identity_asks = 0, changes = 0;
  CredentialFields last_fields = CredentialFields::Password;
  bool accept_identity = true;
  std::function<void()> changed;
  void session_changed() override {
    ++changes;
    if (changed) changed();
  }
  bool ask_credentials(CredentialFields fields, bool failed, Credentials* c) override {
    last_fields = fields;
    failed_asks += failed;
    if (asked >= static_cast<int>(passwords.size())) return false;
    const std::string& p = passwords[asked++];
    return c->user.assign(StringView(user.data(), user.size())) && c->password.assign(StringView(p.data(), p.size()));
  }
  bool ask_identity(const IdentityQuestion&) override {
    ++identity_asks;
    return accept_identity;
  }
};

static uint64_t test_clock(void*) { return 1800000000ull; }   // 2027

struct Rig {
  FakeNetwork net{g_alloc};
  XorShiftRandom random;
  Host host;
  Script script;
  SessionEnvironment env;
  UniquePointer<RemoteSession> session;
  SessionSettings settings;
  Rig() {
    env.network = &net;
    env.random = &random;
    env.unix_seconds = test_clock;
    script.random = &random;
    net.serve("vnc.test:5900", [this] { return std::make_unique<VncPeer>(script); });
    settings.host = "vnc.test";
  }
  VncSession& vnc() { return static_cast<VncSession&>(*session); }
  void run() {
    session = make_vnc_session(g_alloc, env, host);
    host.session = session.get();
    if (!session) abort();
    session->run(settings);
    if (!script.error.empty()) printf("  server: %s\n", script.error.c_str());
    if (getenv("VNC_DEBUG"))
      printf("  [run] error %d: %s (live %d) updates %d/%d sent %d msgs %d\n", int(session->error()), detail().c_str(), g_alloc.live, int(vnc().statistics().updates),
             int(script.updates.size()), int(script.next_update), int(script.messages.size()));
  }
  std::string detail() {
    String d(g_alloc);
    (void)session->copy_detail(&d);
    return std::string(d.view().data(), d.view().size());
  }
  std::string security() {
    String d(g_alloc);
    (void)session->copy_security(&d);
    return std::string(d.view().data(), d.view().size());
  }
  std::string title() {
    String d(g_alloc);
    (void)session->copy_title(&d);
    return std::string(d.view().data(), d.view().size());
  }
};

// The messages the client sends first after ClientInit: SetPixelFormat for 32 bits, then SetEncodings.
static Bytes pixel_format_message_32() { return {0, 0, 0, 0, 32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0}; }

// ---- tests

static void test_decoders_unit() {
  using namespace vnc;
  // Pixel formats.
  PixelFormat f;
  CHECK(f.valid() && f.bytes() == 4 && f.cpixel_bytes() == 3 && f.tight_rgb());
  const uint8_t p32[4] = {0x56, 0x34, 0x12, 0x00};
  CHECK(f.to_argb(ConstByteView(p32, 4)) == 0xFF123456u);
  CHECK(f.cpixel_to_argb(ConstByteView(p32, 3)) == 0xFF123456u);
  const uint8_t tp[3] = {0x12, 0x34, 0x56};
  CHECK(f.tpixel_to_argb(ConstByteView(tp, 3)) == 0xFF123456u);
  PixelFormat g = PixelFormat::rgb565();
  CHECK(g.valid() && g.bytes() == 2 && g.cpixel_bytes() == 2 && !g.tight_rgb());
  const uint8_t red565[2] = {0x00, 0xF8}, white565[2] = {0xFF, 0xFF}, green565[2] = {0xE0, 0x07};
  CHECK(g.to_argb(ConstByteView(red565, 2)) == 0xFFFF0000u && g.to_argb(ConstByteView(white565, 2)) == 0xFFFFFFFFu && g.to_argb(ConstByteView(green565, 2)) == 0xFF00FF00u);
  PixelFormat h = PixelFormat::bgr233();
  const uint8_t blue233 = 0xC0, red233 = 0x07, white233 = 0xFF;
  CHECK(h.valid() && h.to_argb(ConstByteView(&blue233, 1)) == 0xFF0000FFu && h.to_argb(ConstByteView(&red233, 1)) == 0xFFFF0000u &&
        h.to_argb(ConstByteView(&white233, 1)) == 0xFFFFFFFFu);
  PixelFormat be = f;
  be.big_endian = true;
  const uint8_t pbe[4] = {0x00, 0x12, 0x34, 0x56};
  CHECK(be.to_argb(ConstByteView(pbe, 4)) == 0xFF123456u && be.cpixel_to_argb(ConstByteView(pbe + 1, 3)) == 0xFF123456u);
  PixelFormat bad = f;
  bad.red_max = 200;
  CHECK(!bad.valid());
  bad = f;
  bad.red_shift = 30;
  CHECK(!bad.valid());
  bad = f;
  bad.bits_per_pixel = 24;
  CHECK(!bad.valid());
  uint8_t wire[16];
  g.write(wire);
  PixelFormat back;
  CHECK(PixelFormat::read(ConstByteView(wire, 16), &back) && back.bits_per_pixel == 16 && back.green_max == 63 && back.red_shift == 11);
  CHECK(!PixelFormat::read(ConstByteView(wire, 15), &back));

  // Text.
  ByteBuffer t(g_alloc);
  const uint8_t latin[] = {'c', 'a', 'f', 0xE9, 0xFF};
  CHECK(latin1_to_utf8(ConstByteView(latin, 5), &t) && t.size() == 7 && t.view()[3] == 0xC3 && t.view()[4] == 0xA9 && t.view()[5] == 0xC3 && t.view()[6] == 0xBF);
  ByteBuffer u(g_alloc);
  const char* mixed = "na\xC3\xAFve \xE2\x82\xAC\xF0\x9F\x98\x80\xFF!";
  CHECK(utf8_to_latin1(ConstByteView(reinterpret_cast<const uint8_t*>(mixed), strlen(mixed)), &u));
  CHECK(u.size() == 10 && memcmp(u.view().data(), "na\xEFve ?" "?" "?!", 10) == 0);
  CHECK(is_valid_utf8(ConstByteView(reinterpret_cast<const uint8_t*>("caf\xC3\xA9"), 5)));
  CHECK(!is_valid_utf8(ConstByteView(latin, 5)));
  CHECK(!is_valid_utf8(ConstByteView(reinterpret_cast<const uint8_t*>("\xED\xA0\x80"), 3)));   // (a surrogate)
  CHECK(!is_valid_utf8(ConstByteView(reinterpret_cast<const uint8_t*>("\xC0\xAF"), 2)));       // (overlong)

  // The zlib stream: a piece whose match reaches back into the piece before (a fixed-Huffman block, length 4, distance 4).
  ZlibStream z(g_alloc);
  Deflater d;
  const Bytes first = d.piece({1, 2, 3, 4, 5, 6, 7, 8});
  CHECK(z.inflate(ConstByteView(first.data(), first.size()), 100) && z.output().size() == 8 && z.output()[7] == 8);
  // BFINAL 0, BTYPE 01; symbol 258 (length 4) = 0000010; distance code 3 (distance 4) = 00011; end of block 0000000; then an empty stored
  // block (000, padding, 00 00 FF FF).
  Bytes bits;
  uint32_t acc = 0, nbits = 0;
  auto put = [&](uint32_t v, uint32_t n, bool msb_first) {
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t bit = msb_first ? (v >> (n - 1 - i)) & 1 : (v >> i) & 1;
      acc |= bit << nbits;
      if (++nbits == 8) bits.push_back(uint8_t(acc)), acc = 0, nbits = 0;
    }
  };
  put(0, 1, false);
  put(1, 2, false);
  put(2, 7, true);
  put(3, 5, true);
  put(0, 7, true);
  put(0, 1, false);
  put(0, 2, false);
  if (nbits) bits.push_back(uint8_t(acc)), acc = 0, nbits = 0;
  bits.insert(bits.end(), {0, 0, 0xFF, 0xFF});
  CHECK(z.inflate(ConstByteView(bits.data(), bits.size()), 100) && z.output().size() == 4 && z.output()[0] == 5 && z.output()[3] == 8);
  CHECK(!z.inflate(ConstByteView(bits.data(), bits.size() - 3), 100));
  ZlibStream z2(g_alloc);
  const Bytes bad_header = {0x78, 0x9D, 1, 0, 0xFE, 0xFF, 9};
  CHECK(!z2.inflate(ConstByteView(bad_header.data(), bad_header.size()), 100));
  const Bytes dict_header = {0x78, 0xBB, 0, 0, 0, 1};
  CHECK(!z2.inflate(ConstByteView(dict_header.data(), dict_header.size()), 100));
  // Output past max_output fails.
  ZlibStream z3(g_alloc);
  Deflater d3;
  const Bytes big = d3.piece(Bytes(1000, 7));
  CHECK(!z3.inflate(ConstByteView(big.data(), big.size()), 999));

  // ZRLE: subencodings 17 and 129 are not defined; a palette index past the palette is damage.
  uint32_t out[4];
  uint64_t used = 0;
  const Bytes undefined17 = {17}, undefined129 = {129};
  CHECK(!decode_zrle(ConstByteView(undefined17.data(), 1), 2, 2, f, ArrayView<uint32_t>(out, 4), &used));
  CHECK(!decode_zrle(ConstByteView(undefined129.data(), 1), 2, 2, f, ArrayView<uint32_t>(out, 4), &used));
  const Bytes bad_index = {3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 0xF0, 0xF0};   // index 3 of a 3-colour palette
  CHECK(!decode_zrle(ConstByteView(bad_index.data(), bad_index.size()), 2, 2, f, ArrayView<uint32_t>(out, 4), &used));
  const Bytes long_run = {128, 1, 2, 3, 4};   // a run of 5 in a 4-pixel tile
  CHECK(!decode_zrle(ConstByteView(long_run.data(), long_run.size()), 2, 2, f, ArrayView<uint32_t>(out, 4), &used));
  const Bytes runs = {128, 1, 2, 3, 3};   // a run of 4
  CHECK(decode_zrle(ConstByteView(runs.data(), runs.size()), 2, 2, f, ArrayView<uint32_t>(out, 4), &used) && used == 5 && out[3] == 0xFF030201u);
  CHECK(!decode_zrle(ConstByteView(runs.data(), runs.size()), 2, 2, f, ArrayView<uint32_t>(out, 3), &used));

  // Tight filters: a gradient of a constant picture is all zeros after the first pixel; palette indices past the palette fail.
  uint32_t px[6];
  const Bytes grad = {10, 20, 30, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  CHECK(tight_unfilter(ConstByteView(grad.data(), grad.size()), 3, 2, f, kTightGradient, ArrayView<const uint32_t>(), ArrayView<uint32_t>(px, 6), g_alloc));
  for (uint32_t v : px) CHECK(v == 0xFF0A141Eu);
  const uint32_t pal[3] = {0xFF000001u, 0xFF000002u, 0xFF000003u};
  const Bytes indices = {0, 1, 2, 3, 0, 1};
  CHECK(!tight_unfilter(ConstByteView(indices.data(), 6), 3, 2, f, kTightPalette, ArrayView<const uint32_t>(pal, 3), ArrayView<uint32_t>(px, 6), g_alloc));
  CHECK(!tight_unfilter(ConstByteView(indices.data(), 5), 3, 2, f, kTightPalette, ArrayView<const uint32_t>(pal, 3), ArrayView<uint32_t>(px, 6), g_alloc));
  CHECK(!tight_unfilter(ConstByteView(indices.data(), 6), 3, 2, f, 3, ArrayView<const uint32_t>(pal, 3), ArrayView<uint32_t>(px, 6), g_alloc));
  CHECK(tight_data_size(9, 2, f, kTightPalette, 2) == 4 && tight_data_size(9, 2, f, kTightPalette, 3) == 18 && tight_data_size(9, 2, f, kTightCopy, 0) == 54);

  // The VNC authentication response matches the server-side computation, and only the first 8 characters count.
  uint8_t challenge[16], a[16], b[16];
  for (int i = 0; i < 16; ++i) challenge[i] = uint8_t(i * 17 + 3);
  vnc_auth_response("secret", challenge, a);
  vnc_response("secret", challenge, b);
  CHECK(memcmp(a, b, 16) == 0);
  vnc_auth_response("12345678", challenge, a);
  vnc_auth_response("12345678 and more", challenge, b);
  CHECK(memcmp(a, b, 16) == 0);
  vnc_auth_response("12345679", challenge, b);
  CHECK(memcmp(a, b, 16) != 0);
}

static void test_versions_and_security() {
  // 3.8 with None: SecurityResult, ClientInit (shared), the name as the title; SetPixelFormat, SetEncodings, a full update request.
  {
    Rig r;
    r.run();
    CHECK(r.script.client_version == "RFB 003.008\n" && r.script.chosen_types == Bytes{1} && r.script.shared == 1);
    CHECK(r.vnc().minor_version() == 8 && r.vnc().security_type() == vnc::kSecurityNone);
    CHECK(r.title() == "Test desktop" && r.security() == "No authentication, not encrypted");
    CHECK(r.script.messages.size() == 3);
    if (r.script.messages.size() == 3) {
      CHECK(r.script.messages[0] == pixel_format_message_32());
      const Bytes& e = r.script.messages[1];
      CHECK(e[0] == 2 && get_be16(e, 2) == 19 && static_cast<int32_t>(get_be32(e, 4)) == vnc::kTight && static_cast<int32_t>(get_be32(e, 8)) == vnc::kZrle);
      bool cursor = false, ext = false, qemu = false, quality = false, fence = false, cu = false, audio = false;
      for (size_t i = 4; i < e.size(); i += 4) {
        const int32_t v = static_cast<int32_t>(get_be32(e, i));
        fence |= v == vnc::kFence;
        cu |= v == vnc::kContinuousUpdates;
        audio |= v == vnc::kQemuAudio;   // (not without a mixer)
        cursor |= v == vnc::kCursor;
        ext |= v == vnc::kExtendedDesktopSize;
        qemu |= v == vnc::kQemuExtendedKey;
        quality |= v >= vnc::kQualityLevel0 && v <= vnc::kQualityLevel0 + 9;
      }
      CHECK(cursor && ext && qemu && quality && fence && cu && !audio);
      CHECK((r.script.messages[2] == Bytes{3, 0, 0, 0, 0, 0, 0, 64, 0, 48}));
    }
    CHECK(r.session->state() == SessionState::Disconnected && r.session->error() == SessionError::ServerClosed);
    CHECK(r.session->framebuffer().width() == 64 && r.session->framebuffer().height() == 48);
  }
  // Not shared; 3.7 with None (no SecurityResult); a Latin-1 name.
  {
    Rig r;
    r.settings.shared = false;
    r.script.version = "RFB 003.007\n";
    r.script.name = "Caf\xE9";
    r.run();
    CHECK(r.script.client_version == "RFB 003.007\n" && r.script.shared == 0 && r.vnc().minor_version() == 7 && r.title() == "Caf\xC3\xA9");
    CHECK(r.script.messages.size() == 3 && r.script.error.empty());
  }
  // 3.3: the server decides; also the odd versions servers send (3.5 -> 3.3, 3.889 -> 3.8, 4.1 -> 3.8, 5.0 -> 3.8).
  for (const char* v : {"RFB 003.003\n", "RFB 003.005\n"}) {
    Rig r;
    r.script.version = v;
    r.run();
    CHECK(r.script.client_version == "RFB 003.003\n" && r.vnc().minor_version() == 3 && r.script.messages.size() == 3);
  }
  for (const char* v : {"RFB 003.889\n", "RFB 004.001\n", "RFB 005.000\n"}) {
    Rig r;
    r.script.version = v;
    r.run();
    CHECK(r.script.client_version == "RFB 003.008\n" && r.script.messages.size() == 3);
  }
  // Not a VNC server; too old.
  {
    Rig r;
    r.script.version = "SSH-2.0-Open\n";
    r.run();
    CHECK(r.session->error() == SessionError::Protocol && r.script.client_version.empty());
  }
  {
    Rig r;
    r.script.version = "RFB 002.000\n";
    r.run();
    CHECK(r.session->error() == SessionError::Unsupported);
  }
  // Refusals with reasons: 3.3 (type 0) and 3.8 (an empty list).
  {
    Rig r;
    r.script.version = "RFB 003.003\n";
    r.script.type33 = 0;
    r.script.refuse = "Too many viewers";
    r.run();
    CHECK(r.session->error() == SessionError::ServerDenied && r.detail() == "Too many viewers");
  }
  {
    Rig r;
    r.script.refuse = "Only one viewer at a time";
    r.run();
    CHECK(r.session->error() == SessionError::ServerDenied && r.detail() == "Only one viewer at a time");
  }
  // Nothing in common.
  {
    Rig r;
    r.script.types = {16, 30};   // Tight, Apple's
    r.run();
    CHECK(r.session->error() == SessionError::Unsupported && r.script.chosen_types.empty());
  }
  // VNC authentication with the password given, over 3.8; None preferred when both are offered.
  {
    Rig r;
    r.script.types = {2, 1};
    r.script.password = "unused";
    r.run();
    CHECK(r.script.chosen_types == Bytes{1});
  }
  {
    Rig r;
    r.script.types = {2};
    r.script.password = "s3cret";
    r.settings.password = "s3cret";
    r.run();
    CHECK(r.script.auth_good == 1 && r.host.asked == 0 && r.script.messages.size() == 3);
    CHECK(r.security() == "VNC authentication, not encrypted");
  }
  // No password given: asked for (a password only).
  {
    Rig r;
    r.script.version = "RFB 003.003\n";
    r.script.type33 = 2;
    r.script.password = "pw";
    r.host.passwords = {"pw"};
    r.run();
    CHECK(r.host.asked == 1 && r.host.last_fields == CredentialFields::Password && r.script.auth_good == 1 && r.script.messages.size() == 3);
  }
  // A wrong password: the server's reason, a new connection, asked again with `failed`; then the right one.
  {
    Rig r;
    r.script.types = {2};
    r.script.password = "right";
    r.settings.password = "wrong";
    r.host.passwords = {"also wrong", "right"};
    r.run();
    CHECK(r.script.connections == 3 && r.script.auth_bad == 2 && r.script.auth_good == 1 && r.host.asked == 2 && r.host.failed_asks == 2);
    CHECK(r.script.messages.size() == 3 && r.session->error() == SessionError::ServerClosed);
  }
  // Three refusals end it; cancelling the question ends it too.
  {
    Rig r;
    r.script.types = {2};
    r.script.password = "right";
    r.settings.password = "a";
    r.host.passwords = {"b", "c", "d"};
    r.run();
    CHECK(r.script.connections == 3 && r.script.auth_bad == 3 && r.session->error() == SessionError::AuthenticationFailed && r.detail() == "Authentication failed");
  }
  {
    Rig r;
    r.script.types = {2};
    r.script.password = "right";
    r.settings.password = "a";
    r.run();
    CHECK(r.script.connections == 1 && r.session->error() == SessionError::NoCredentials);
  }
  {
    Rig r;
    r.script.version = "RFB 003.007\n";   // (3.7: no reason)
    r.script.types = {2};
    r.script.password = "right";
    r.host.passwords = {"nope"};
    r.run();
    CHECK(r.session->error() == SessionError::NoCredentials && r.script.auth_bad == 1);
  }
  // "Too many attempts" is not a password question.
  {
    Rig r;
    r.script.types = {2};
    r.script.password = "right";
    r.script.fail_result = 2;
    r.settings.password = "a";
    r.host.passwords = {"right"};
    r.run();
    CHECK(r.script.connections == 1 && r.session->error() == SessionError::ServerDenied && r.detail() == "Too many authentication failures");
  }
}

static void test_vencrypt() {
  vpntest::TestPki pki;
  XorShiftRandom pki_random;
  pki.make("vnc.test", pki_random, "Test VNC CA");
  crypto::TrustStore roots(g_alloc);
  CHECK(roots.add(ConstByteView(pki.ca_der.data(), pki.ca_der.size())));
  // X509None over TLS 1.3, the certificate checked against the roots.
  {
    Rig r;
    r.env.roots = &roots;
    r.script.pki = &pki;
    r.script.types = {19, 2, 1};
    r.script.subtypes = {vnc::kVencryptTlsNone, vnc::kVencryptX509None, vnc::kVencryptPlain};
    r.run();
    CHECK(r.script.chosen_types == Bytes{19} && r.script.chosen_subtypes == std::vector<uint32_t>{vnc::kVencryptX509None});
    CHECK(r.script.messages.size() == 3 && r.host.identity_asks == 0 && r.security() == "TLS 1.3, VeNCrypt X509None");
  }
  // X509Vnc: VNC authentication inside TLS; with no roots the identity is the user's question.
  {
    Rig r;
    r.script.pki = &pki;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptX509Vnc, vnc::kVencryptPlain};
    r.script.password = "tlspw";
    r.host.passwords = {"tlspw"};
    r.run();
    CHECK(r.script.chosen_subtypes == std::vector<uint32_t>{vnc::kVencryptX509Vnc} && r.host.identity_asks == 1 && r.script.auth_good == 1);
    CHECK(r.script.messages.size() == 3 && r.security() == "TLS 1.3, VeNCrypt X509Vnc");
  }
  // The identity refused.
  {
    Rig r;
    r.script.pki = &pki;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptX509None};
    r.host.accept_identity = false;
    r.run();
    CHECK(r.session->error() == SessionError::IdentityRejected && r.script.messages.empty());
  }
  // X509Plain: user and password, a wrong one first.
  {
    Rig r;
    r.env.roots = &roots;
    r.script.pki = &pki;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptX509Plain};
    r.script.user = "alice";
    r.script.password = "pw";
    r.host.user = "alice";
    r.host.passwords = {"bad", "pw"};
    r.run();
    CHECK(r.script.connections == 2 && (r.script.plain_seen == std::vector<std::string>{"alice:bad", "alice:pw"}) && r.host.last_fields == CredentialFields::UserAndPassword);
    CHECK(r.host.failed_asks == 1 && r.script.messages.size() == 3);
  }
  // Plain alone (no TLS) is taken when the server offers nothing else.
  {
    Rig r;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptPlain};
    r.script.user = "bob";
    r.script.password = "pw";
    r.settings.user = "bob";
    r.settings.password = "pw";
    r.run();
    CHECK(r.script.chosen_subtypes == std::vector<uint32_t>{vnc::kVencryptPlain} && r.script.auth_good == 1 && r.security() == "VeNCrypt Plain, not encrypted");
  }
  // VeNCrypt with only Plain while the server's list also has VNC authentication: a new connection takes that (Plain would show the password).
  {
    Rig r;
    r.script.types = {19, 2};
    r.script.subtypes = {vnc::kVencryptPlain};
    r.script.password = "pw";
    r.settings.password = "pw";
    r.run();
    CHECK(r.script.connections == 2 && r.script.chosen_types == (Bytes{19, 2}) && r.script.auth_good == 1 && r.script.messages.size() == 3);
  }
  // VeNCrypt with nothing this viewer has.
  {
    Rig r;
    r.script.types = {19};
    r.script.subtypes = {300, 301};
    r.run();
    CHECK(r.session->error() == SessionError::Unsupported && r.script.connections == 1);
  }
}

// ---- anonymous TLS

static bool all_anonymous(const std::vector<uint16_t>& suites) {
  for (uint16_t id : suites) {
    const tls::CipherSuite* suite = tls::find_suite(id);
    if (!suite || !suite->anonymous()) return false;
  }
  return !suites.empty();
}

// A ServerKeyExchange body of DH_anon with the given prime, generator and public value.
static Bytes dh_params(const Bytes& p, const Bytes& g, const Bytes& ys) {
  Bytes b;
  be16(b, static_cast<uint32_t>(p.size()));
  add(b, p);
  be16(b, static_cast<uint32_t>(g.size()));
  add(b, g);
  be16(b, static_cast<uint32_t>(ys.size()));
  add(b, ys);
  return b;
}

static void test_anonymous_tls() {
  const Bytes modp1024(vnctest::kTestModp1024, vnctest::kTestModp1024 + sizeof vnctest::kTestModp1024);
  // Every anonymous suite, VeNCrypt TLSNone; the prime of 2048 bits, and one of 1024 (libvncserver's, Vino's).
  struct Case {
    uint16_t suite;
    uint16_t group;
    bool small_prime;
  };
  const Case cases[] = {{0x00a6, 0, false}, {0x00a7, 0, false}, {0x006c, 0, false}, {0x006d, 0, true}, {0x0034, 0, true}, {0x003a, 0, false},
                        {0xc018, vnctest::AnonTlsServer::kX25519, false}, {0xc019, vnctest::AnonTlsServer::kP256, false}};
  for (const Case& c : cases) {
    Rig r;
    r.script.types = {19, 1};
    r.script.subtypes = {vnc::kVencryptTlsNone, vnc::kVencryptPlain};
    r.script.anon_setup = [&](vnctest::AnonTlsServer& t) {
      t.suite = c.suite;
      if (c.group) t.group = c.group;
      if (c.small_prime) t.dh_p = modp1024;
    };
    r.run();
    const bool ok = r.script.chosen_subtypes == std::vector<uint32_t>{vnc::kVencryptTlsNone} && r.script.messages.size() == 3 && r.host.identity_asks == 0 &&
                    r.security() == "Anonymous TLS 1.2 (identity not verified), VeNCrypt TLSNone" && all_anonymous(r.script.anon_client_suites) &&
                    !r.script.anon_client_tls13 && r.script.anon_failure.empty();
    if (!ok) printf("  suite %04x: %s / %s / %s\n", c.suite, r.security().c_str(), r.detail().c_str(), r.script.anon_failure.c_str());
    CHECK(ok);
    // What the client offered: every anonymous suite, nothing else.
    CHECK(r.script.anon_client_suites.size() == 8);
  }
  // TLSVnc: VNC authentication inside; TLSPlain: user and password inside.
  {
    Rig r;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptTlsVnc};
    r.script.password = "secret";
    r.host.passwords = {"secret"};
    r.run();
    CHECK(r.script.auth_good == 1 && r.script.messages.size() == 3 && r.security() == "Anonymous TLS 1.2 (identity not verified), VeNCrypt TLSVnc");
  }
  {
    Rig r;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptTlsPlain, vnc::kVencryptPlain};
    r.script.user = "carol";
    r.script.password = "pw";
    r.settings.user = "carol";
    r.host.user = "carol";
    r.host.passwords = {"pw"};
    r.settings.password = "wrong";
    r.run();
    CHECK(r.script.connections == 2 && (r.script.plain_seen == std::vector<std::string>{"carol:wrong", "carol:pw"}) && r.script.messages.size() == 3);
    CHECK(r.security() == "Anonymous TLS 1.2 (identity not verified), VeNCrypt TLSPlain");
  }
  // X.509 is taken over anonymous TLS when the server has both (above in test_vencrypt too), and anonymous TLS over None.
  {
    Rig r;
    r.script.types = {1, 19};
    r.script.subtypes = {vnc::kVencryptTlsVnc, vnc::kVencryptTlsNone};
    r.run();
    CHECK(r.script.chosen_types == Bytes{19} && r.script.chosen_subtypes == std::vector<uint32_t>{vnc::kVencryptTlsNone} && r.script.messages.size() == 3);
  }
  // The old "TLS" type (18): anonymous TLS at once, then the list again inside, VNC authentication or None; preferred to the plain types.
  {
    Rig r;
    r.script.types = {2, 18};
    r.script.inner_types = {2};
    r.script.password = "pw18";
    r.host.passwords = {"bad", "pw18"};
    r.run();
    CHECK(r.script.chosen_types == (Bytes{18, 18}) && r.script.connections == 2 && r.script.auth_good == 1 && r.script.auth_bad == 1 && r.script.messages.size() == 3);
    CHECK(r.security() == "Anonymous TLS 1.2 (identity not verified), VNC authentication" && r.vnc().security_type() == 18 && r.vnc().inner_security_type() == 2);
  }
  for (const char* version : {"RFB 003.007\n", "RFB 003.008\n"}) {
    Rig r;
    r.script.version = version;
    r.script.types = {18};
    r.script.inner_types = {5, 1};
    r.run();
    CHECK(r.script.inner_chosen == 1 && r.script.messages.size() == 3 && r.security() == "Anonymous TLS 1.2 (identity not verified), no authentication");
  }
  {
    Rig r;
    r.script.types = {18};
    r.script.inner_types = {5, 16};
    r.run();
    CHECK(r.session->error() == SessionError::Unsupported && r.script.messages.empty());
  }

  // What the client refuses: the TLS fails and nothing of the session is sent.
  auto refused = [&](const char* what, std::function<void(vnctest::AnonTlsServer&)> setup) {
    Rig r;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptTlsNone};
    r.script.anon_setup = setup;
    r.run();
    const bool ok = r.session->error() == SessionError::Tls && r.script.messages.empty() && r.session->state() == SessionState::Disconnected;
    if (!ok) printf("  not refused: %s (error %d, %s)\n", what, int(r.session->error()), r.detail().c_str());
    CHECK(ok);
  };
  const Bytes p2048(vnctest::kTestModp2048, vnctest::kTestModp2048 + sizeof vnctest::kTestModp2048);
  Bytes p_minus_1 = p2048;
  p_minus_1.back() = 0xFE;
  Bytes p_even = p2048;
  p_even.back() = 0xFE;
  const Bytes small(modp1024.begin() + 64, modp1024.end());   // 512 bits
  Bytes huge(1025, 0xFF);                                     // 8200 bits
  Bytes big_ys = p2048;
  big_ys.back() = 0xFF;   // (p itself)
  const Bytes ys(p2048.size(), 0x5A);
  refused("a 512-bit prime", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.edit_key_exchange = [&](Bytes& b) { b = dh_params(small, {2}, Bytes(64, 0x33)); }; });
  refused("a prime over 8192 bits", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.edit_key_exchange = [&](Bytes& b) { b = dh_params(huge, {2}, Bytes(1025, 0x33)); }; });
  refused("an even modulus", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.edit_key_exchange = [&](Bytes& b) { b = dh_params(p_even, {2}, ys); }; });
  refused("Ys = 0", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.edit_key_exchange = [&](Bytes& b) { b = dh_params(p2048, {2}, {0}); }; });
  refused("Ys = 1", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.edit_key_exchange = [&](Bytes& b) { b = dh_params(p2048, {2}, Bytes{0, 0, 1}); }; });
  refused("Ys = p - 1", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.edit_key_exchange = [&](Bytes& b) { b = dh_params(p2048, {2}, p_minus_1); }; });
  refused("Ys = p", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.edit_key_exchange = [&](Bytes& b) { b = dh_params(p2048, {2}, big_ys); }; });
  refused("g = 1", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.edit_key_exchange = [&](Bytes& b) { b = dh_params(p2048, {1}, ys); }; });
  // An RFC 7919 prime is that group (TlsSocket::key_exchange_group names it): taken with generator 2, refused with any other (RFC 7919's
  // groups have g = 2); and every truncation and some bits of its ServerKeyExchange are refused.
  {
    const ConstByteView ffdhe = crypto::ffdh_prime(crypto::FfdhGroup::Ffdhe2048);
    const Bytes ffdhe2048(ffdhe.data(), ffdhe.data() + ffdhe.size());
    Rig r;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptTlsNone};
    r.script.anon_setup = [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.dh_p = ffdhe2048; };
    r.run();
    if (r.script.messages.size() != 3) printf("  ffdhe2048: error %d, %s / %s\n", int(r.session->error()), r.detail().c_str(), r.script.anon_failure.c_str());
    CHECK(r.script.messages.size() == 3 && r.script.anon_failure.empty());
    refused("an FFDHE prime with g = 5", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a6, t.dh_p = ffdhe2048, t.dh_g = {5}; });
    const size_t length = 2 + 256 + 2 + 1 + 2 + 256;
    for (size_t cut = 0; cut < length; cut += 37)
      refused("a short FFDHE ServerKeyExchange", [&](vnctest::AnonTlsServer& t) {
        t.suite = 0x00a6, t.dh_p = ffdhe2048, t.edit_key_exchange = [cut](Bytes& b) { b.resize(cut); };
      });
    for (size_t bit = 0; bit < length * 8; bit += 211)
      refused("a damaged FFDHE ServerKeyExchange", [&](vnctest::AnonTlsServer& t) {
        t.suite = 0x00a6, t.dh_p = ffdhe2048, t.edit_key_exchange = [bit](Bytes& b) {
          if (bit / 8 < b.size()) b[bit / 8] ^= uint8_t(1u << (bit % 8));
        };
      });
  }
  refused("a CertificateRequest", [&](vnctest::AnonTlsServer& t) { t.suite = 0x00a7, t.send_certificate_request = true; });
  refused("a wrong Finished", [&](vnctest::AnonTlsServer& t) { t.suite = 0x0034, t.flip_finished = true; });
  refused("an unknown curve", [&](vnctest::AnonTlsServer& t) { t.suite = 0xc018, t.edit_key_exchange = [&](Bytes& b) { b[2] = 0x55; }; });
  refused("an ECDH_anon key exchange with a signature after it", [&](vnctest::AnonTlsServer& t) {
    t.suite = 0xc018, t.edit_key_exchange = [&](Bytes& b) { add(b, Bytes{4, 3, 0, 2, 1, 2}); };
  });
  // Every truncation and every bit of the ServerKeyExchange (DH_anon over the 1024-bit group, and ECDH_anon): refused, never a session.
  for (uint16_t suite : {uint16_t(0x00a6), uint16_t(0xc019)}) {
    size_t length = suite == 0x00a6 ? 2 + 128 + 2 + 1 + 2 + 128 : 1 + 2 + 1 + 32;
    for (size_t cut = 0; cut < length; cut += suite == 0x00a6 ? 7 : 1)
      refused("a short ServerKeyExchange", [&](vnctest::AnonTlsServer& t) {
        t.suite = suite, t.dh_p = modp1024, t.edit_key_exchange = [cut](Bytes& b) { b.resize(cut); };
      });
    for (size_t bit = 0; bit < length * 8; bit += suite == 0x00a6 ? 29 : 3)
      refused("a damaged ServerKeyExchange", [&](vnctest::AnonTlsServer& t) {
        t.suite = suite, t.dh_p = modp1024, t.edit_key_exchange = [bit](Bytes& b) {
          if (bit / 8 < b.size()) b[bit / 8] ^= uint8_t(1u << (bit % 8));
        };
      });
  }
  // A certificate connection is never given anonymous suites, and never takes one: X509None's TLS against the anonymous server, which picks one
  // whatever was offered.
  {
    Rig r;
    r.script.types = {19};
    r.script.subtypes = {vnc::kVencryptX509None};
    r.script.anon_for_certificates = true;
    r.script.anon_setup = [](vnctest::AnonTlsServer& t) { t.pick_unoffered = true; };
    r.run();
    CHECK(r.session->error() == SessionError::Tls && r.script.messages.empty());
    bool any_anonymous = false;
    for (uint16_t id : r.script.anon_client_suites) {
      const tls::CipherSuite* suite = tls::find_suite(id);
      any_anonymous |= suite && suite->anonymous();
    }
    CHECK(!r.script.anon_client_suites.empty() && !any_anonymous);
  }
}

// ---- encodings

// The picture every encoding test draws: noise on the left, blocks of colour on the right, 70 x 40 (partial Hextile and ZRLE tiles).
static Picture test_picture(uint32_t w = 70, uint32_t h = 40) {
  Picture p(w, h);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) p.at(x, y) = x < w / 3 ? noise(x, y) : 0xFF000000u | ((x / 8) * 0x203040u + (y / 6) * 0x0A0B0Cu) % 0x1000000u;
  return p;
}

static Bytes encode_raw(const Picture& p, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
  Bytes b;
  rect(b, x0, y0, w, h, vnc::kRaw);
  for (uint32_t y = y0; y < y0 + h; ++y)
    for (uint32_t x = x0; x < x0 + w; ++x) pixel32(b, p.at(x, y));
  return b;
}

static Bytes encode_hextile(const Picture& p) {
  Bytes b;
  rect(b, 0, 0, p.w, p.h, vnc::kHextile);
  uint32_t last_bg = 0, last_fg = 0;
  bool have_bg = false, have_fg = false;
  for (uint32_t ty = 0; ty < p.h; ty += 16)
    for (uint32_t tx = 0; tx < p.w; tx += 16) {
      const uint32_t tw = std::min(16u, p.w - tx), th = std::min(16u, p.h - ty);
      const uint32_t bg = p.at(tx, ty);
      std::vector<std::pair<uint32_t, uint32_t>> others;   // (index, colour)
      bool one_fg = true;
      for (uint32_t y = 0; y < th; ++y)
        for (uint32_t x = 0; x < tw; ++x)
          if (p.at(tx + x, ty + y) != bg) {
            if (!others.empty() && others[0].second != p.at(tx + x, ty + y)) one_fg = false;
            others.push_back({y * 16 + x, p.at(tx + x, ty + y)});
          }
      if (others.size() > 255) {   // raw
        b.push_back(1);
        for (uint32_t y = 0; y < th; ++y)
          for (uint32_t x = 0; x < tw; ++x) pixel32(b, p.at(tx + x, ty + y));
        have_bg = have_fg = false;   // (a raw tile leaves them undefined)
        continue;
      }
      uint8_t sub = 0;
      Bytes body;
      if (!have_bg || bg != last_bg) sub |= 2, pixel32(body, bg), last_bg = bg, have_bg = true;
      if (!others.empty()) {
        sub |= 8;
        if (one_fg) {
          if (!have_fg || others[0].second != last_fg) sub |= 4, pixel32(body, others[0].second), last_fg = others[0].second, have_fg = true;
        } else {
          sub |= 16;
        }
        body.push_back(uint8_t(others.size()));
        for (auto& o : others) {
          if (!one_fg) pixel32(body, o.second);
          body.push_back(uint8_t(((o.first % 16) << 4) | (o.first / 16)));
          body.push_back(0x00);   // 1 x 1
        }
      }
      b.push_back(sub);
      add(b, body);
    }
  return b;
}

static void zrle_run(Bytes& b, uint32_t length) {
  for (length -= 1; length >= 255; length -= 255) b.push_back(255);
  b.push_back(uint8_t(length));
}

// ZRLE with the subencoding chosen per tile from `modes` (in turn), falling back to raw where it does not fit the tile.
static Bytes zrle_data(const Picture& p, const std::vector<int>& modes) {
  Bytes d;
  size_t tile = 0;
  for (uint32_t ty = 0; ty < p.h; ty += 64)
    for (uint32_t tx = 0; tx < p.w; tx += 64, ++tile) {
      const uint32_t tw = std::min(64u, p.w - tx), th = std::min(64u, p.h - ty);
      std::vector<uint32_t> px;
      for (uint32_t y = 0; y < th; ++y)
        for (uint32_t x = 0; x < tw; ++x) px.push_back(p.at(tx + x, ty + y));
      std::vector<uint32_t> palette;
      for (uint32_t c : px)
        if (std::find(palette.begin(), palette.end(), c) == palette.end() && palette.size() <= 127) palette.push_back(c);
      auto index = [&](uint32_t c) { return uint32_t(std::find(palette.begin(), palette.end(), c) - palette.begin()); };
      int mode = modes[tile % modes.size()];
      if (mode == 1 && palette.size() != 1) mode = 0;
      if (mode == 2 && (palette.size() < 2 || palette.size() > 16)) mode = 0;
      if (mode == 130 && (palette.size() < 2 || palette.size() > 127)) mode = 0;
      if (mode == 0) {
        d.push_back(0);
        for (uint32_t c : px) cpixel(d, c);
      } else if (mode == 1) {
        d.push_back(1);
        cpixel(d, px[0]);
      } else if (mode == 2) {
        d.push_back(uint8_t(palette.size()));
        for (uint32_t c : palette) cpixel(d, c);
        const uint32_t bits = palette.size() == 2 ? 1 : palette.size() <= 4 ? 2 : 4;
        for (uint32_t y = 0; y < th; ++y) {
          uint32_t acc = 0, n = 0;
          for (uint32_t x = 0; x < tw; ++x) {
            acc = (acc << bits) | index(px[y * tw + x]);
            n += bits;
            if (n == 8) d.push_back(uint8_t(acc)), acc = 0, n = 0;
          }
          if (n) d.push_back(uint8_t(acc << (8 - n)));
        }
      } else if (mode == 128) {
        d.push_back(128);
        for (size_t i = 0; i < px.size();) {
          size_t j = i;
          while (j < px.size() && px[j] == px[i]) ++j;
          cpixel(d, px[i]);
          zrle_run(d, uint32_t(j - i));
          i = j;
        }
      } else {
        d.push_back(uint8_t(128 + palette.size()));
        for (uint32_t c : palette) cpixel(d, c);
        for (size_t i = 0; i < px.size();) {
          size_t j = i;
          while (j < px.size() && px[j] == px[i]) ++j;
          if (j - i == 1) {
            d.push_back(uint8_t(index(px[i])));
          } else {
            d.push_back(uint8_t(0x80 | index(px[i])));
            zrle_run(d, uint32_t(j - i));
          }
          i = j;
        }
      }
    }
  return d;
}

// A picture for ZRLE whose 64 x 64 tiles suit each subencoding in turn.
static Picture zrle_picture() {
  Picture p(200, 100);
  const uint32_t pal20[20] = {0xFF100000, 0xFF200000, 0xFF300000, 0xFF400000, 0xFF500000, 0xFF600000, 0xFF700000, 0xFF800000, 0xFF900000, 0xFFA00000,
                              0xFF001000, 0xFF002000, 0xFF003000, 0xFF004000, 0xFF005000, 0xFF006000, 0xFF007000, 0xFF008000, 0xFF009000, 0xFF00A000};
  for (uint32_t y = 0; y < p.h; ++y)
    for (uint32_t x = 0; x < p.w; ++x) {
      const uint32_t t = x / 64 + (y / 64) * 4, lx = x % 64, ly = y % 64, i = ly * 64 + lx;
      uint32_t c;
      switch (t) {
        case 1: c = 0xFF123456u; break;
        case 2: c = (lx / 3) & 1 ? 0xFFFFFFFFu : 0xFF000080u; break;
        case 3: c = pal20[(lx + ly) % 4]; break;
        case 4: c = pal20[(lx * 7 + ly) % 10]; break;
        case 5: c = noise(i / 37, 5); break;
        case 6: c = i % 50 == 0 ? pal20[19] : pal20[(i / 13) % 19]; break;
        default: c = noise(x, y); break;
      }
      p.at(x, y) = c;
    }
  return p;
}

// A run of the session where the server answers the update requests with `updates`.
static void run_updates(Rig& r, std::vector<Bytes> updates) {
  r.script.updates = std::move(updates);
  r.run();
}

static void test_encodings() {
  const Picture pic = test_picture();
  // Raw, in two rectangles.
  {
    Rig r;
    r.script.width = 70;
    r.script.height = 40;
    Bytes u = update_header(2);
    add(u, encode_raw(pic, 0, 0, 70, 25));
    add(u, encode_raw(pic, 0, 25, 70, 15));
    run_updates(r, {u});
    CHECK(same_as(*r.session, pic) && r.vnc().statistics().updates == 1 && r.vnc().statistics().rectangles == 2);
    CHECK(r.script.count(3) == 2 && r.script.messages.back()[1] == 1);   // (then an incremental request)
  }
  // CopyRect (overlapping) and RRE.
  {
    Rig r;
    r.script.width = 70;
    r.script.height = 40;
    Picture expected = pic;
    for (uint32_t y = 0; y < 20; ++y)
      for (uint32_t x = 0; x < 30; ++x) expected.at(x + 5, y + 3) = pic.at(x, y);
    Bytes u = update_header(2);
    add(u, encode_raw(pic, 0, 0, 70, 40));
    rect(u, 5, 3, 30, 20, vnc::kCopyRect);
    be16(u, 0);
    be16(u, 0);
    Bytes v = update_header(1);
    rect(v, 40, 10, 20, 12, vnc::kRre);
    be32(v, 2);
    pixel32(v, 0xFF0000FFu);
    pixel32(v, 0xFF00FF00u);
    be16(v, 1), be16(v, 2), be16(v, 3), be16(v, 4);
    pixel32(v, 0xFFFF0000u);
    be16(v, 19), be16(v, 11), be16(v, 1), be16(v, 1);
    for (uint32_t y = 10; y < 22; ++y)
      for (uint32_t x = 40; x < 60; ++x) expected.at(x, y) = 0xFF0000FFu;
    for (uint32_t y = 12; y < 16; ++y)
      for (uint32_t x = 41; x < 44; ++x) expected.at(x, y) = 0xFF00FF00u;
    expected.at(59, 21) = 0xFFFF0000u;
    run_updates(r, {u, v});
    CHECK(same_as(*r.session, expected) && r.script.error.empty());
    CHECK(r.vnc().statistics().encodings_seen == 0x7u);   // Raw, CopyRect, RRE
  }
  // Hextile.
  {
    Rig r;
    r.script.width = 70;
    r.script.height = 40;
    Bytes u = update_header(1);
    add(u, encode_hextile(pic));
    run_updates(r, {u});
    CHECK(same_as(*r.session, pic));
  }
  // Zlib: one stream over two rectangles in two updates.
  {
    Rig r;
    r.script.width = 70;
    r.script.height = 40;
    Deflater z;
    std::vector<Bytes> updates;
    for (uint32_t half = 0; half < 2; ++half) {
      Bytes raw;
      for (uint32_t y = half * 20; y < half * 20 + 20; ++y)
        for (uint32_t x = 0; x < 70; ++x) pixel32(raw, pic.at(x, y));
      const Bytes piece = z.piece(raw);
      Bytes u = update_header(1);
      rect(u, 0, half * 20, 70, 20, vnc::kZlib);
      be32(u, uint32_t(piece.size()));
      add(u, piece);
      updates.push_back(u);
    }
    run_updates(r, updates);
    CHECK(same_as(*r.session, pic));
  }
  // ZRLE: every subencoding, the stream going on into a second update.
  {
    Rig r;
    const Picture zp = zrle_picture();
    r.script.width = 200;
    r.script.height = 100;
    Deflater z;
    const Bytes first = z.piece(zrle_data(zp, {0, 1, 2, 2, 2, 128, 130, 0}));
    Bytes u = update_header(1);
    rect(u, 0, 0, 200, 100, vnc::kZrle);
    be32(u, uint32_t(first.size()));
    add(u, first);
    // The second: the whole picture again, every tile as palette RLE or plain RLE where it can.
    const Bytes second = z.piece(zrle_data(zp, {130, 128}));
    Bytes v = update_header(1);
    rect(v, 0, 0, 200, 100, vnc::kZrle);
    be32(v, uint32_t(second.size()));
    add(v, second);
    r.script.updates = {u};
    r.run();
    CHECK(same_as(*r.session, zp));
    Rig r2;
    r2.script.width = 200;
    r2.script.height = 100;
    run_updates(r2, {u, v});
    CHECK(same_as(*r2.session, zp));
  }
  // Tight: fill, copy (small and zlib), palette (2 and many), gradient, JPEG, stream resets.
  {
    Rig r;
    r.script.width = 70;
    r.script.height = 40;
    Picture expected(70, 40);
    std::vector<Bytes> updates;
    Deflater streams[4];
    // fill
    {
      Bytes u = update_header(1);
      rect(u, 0, 0, 70, 40, vnc::kTight);
      u.push_back(0x80);
      tpixel(u, 0xFF336699u);
      for (uint32_t& c : expected.p) c = 0xFF336699u;
      updates.push_back(u);
    }
    // copy filter, stream 0 (no explicit filter), and a 3-pixel one sent as it is
    {
      Bytes u = update_header(2);
      rect(u, 0, 0, 20, 10, vnc::kTight);
      u.push_back(0x00);
      Bytes data;
      for (uint32_t y = 0; y < 10; ++y)
        for (uint32_t x = 0; x < 20; ++x) tpixel(data, pic.at(x, y)), expected.at(x, y) = pic.at(x, y);
      const Bytes piece = streams[0].piece(data);
      compact(u, uint32_t(piece.size()));
      add(u, piece);
      rect(u, 30, 0, 3, 1, vnc::kTight);
      u.push_back(0x40);   // stream 0, explicit filter
      u.push_back(0);                                     // copy
      for (uint32_t x = 0; x < 3; ++x) tpixel(u, pic.at(x, 39)), expected.at(30 + x, 0) = pic.at(x, 39);
      updates.push_back(u);
    }
    // palette of 2 (bit rows) on stream 1 and of 5 (bytes) on stream 2, gradient on stream 3
    {
      Bytes u = update_header(3);
      rect(u, 0, 10, 13, 8, vnc::kTight);
      u.push_back(0x50);   // stream 1, filter follows
      u.push_back(1);
      u.push_back(1);
      tpixel(u, 0xFF000000u);
      tpixel(u, 0xFFFFFFFFu);
      Bytes bits;
      for (uint32_t y = 0; y < 8; ++y) {
        uint32_t acc = 0;
        for (uint32_t x = 0; x < 13; ++x) {
          const uint32_t bit = (x + y) % 3 == 0;
          acc |= bit << (15 - x);
          expected.at(x, 10 + y) = bit ? 0xFFFFFFFFu : 0xFF000000u;
        }
        bits.push_back(uint8_t(acc >> 8));
        bits.push_back(uint8_t(acc));
      }
      const Bytes piece1 = streams[1].piece(bits);
      compact(u, uint32_t(piece1.size()));
      add(u, piece1);

      rect(u, 20, 10, 30, 8, vnc::kTight);
      u.push_back(0x60);   // stream 2
      u.push_back(1);
      u.push_back(4);
      const uint32_t pal5[5] = {0xFF010203u, 0xFF102030u, 0xFFA0B0C0u, 0xFFFFFF00u, 0xFF00FFFFu};
      for (uint32_t c : pal5) tpixel(u, c);
      Bytes idx;
      for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t x = 0; x < 30; ++x) idx.push_back(uint8_t((x * y + x) % 5)), expected.at(20 + x, 10 + y) = pal5[(x * y + x) % 5];
      const Bytes piece2 = streams[2].piece(idx);
      compact(u, uint32_t(piece2.size()));
      add(u, piece2);

      rect(u, 0, 20, 64, 20, vnc::kTight);
      u.push_back(0x70);   // stream 3
      u.push_back(2);      // gradient
      Bytes residual;
      for (uint32_t y = 0; y < 20; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
          const uint32_t c = pic.at(x, 20 + y);
          expected.at(x, 20 + y) = c;
          for (int ch = 2; ch >= 0; --ch) {
            auto v = [&](uint32_t xx, uint32_t yy) { return int(pic.at(xx, 20 + yy) >> (ch * 8) & 255); };
            int pred = (x ? v(x - 1, y) : 0) + (y ? v(x, y - 1) : 0) - (x && y ? v(x - 1, y - 1) : 0);
            pred = pred < 0 ? 0 : pred > 255 ? 255 : pred;
            residual.push_back(uint8_t((int(c >> (ch * 8) & 255) - pred) & 255));
          }
        }
      const Bytes piece3 = streams[3].piece(residual);
      compact(u, uint32_t(piece3.size()));
      add(u, piece3);
      updates.push_back(u);
    }
    // stream 0 reset (a new zlib header) together with a second piece on stream 1 that goes on from the first
    {
      Bytes u = update_header(2);
      rect(u, 40, 0, 30, 9, vnc::kTight);
      u.push_back(0x01);   // reset stream 0, then use it
      Bytes data;
      for (uint32_t y = 0; y < 9; ++y)
        for (uint32_t x = 0; x < 30; ++x) tpixel(data, noise(x, y + 99)), expected.at(40 + x, y) = noise(x, y + 99);
      streams[0] = Deflater();
      const Bytes piece = streams[0].piece(data);
      compact(u, uint32_t(piece.size()));
      add(u, piece);
      rect(u, 50, 20, 13, 8, vnc::kTight);
      u.push_back(0x50);
      u.push_back(1);
      u.push_back(1);
      tpixel(u, 0xFF00FF00u);
      tpixel(u, 0xFFFF00FFu);
      Bytes bits;
      for (uint32_t y = 0; y < 8; ++y) {
        bits.push_back(0xAA);
        bits.push_back(0xA8);
        for (uint32_t x = 0; x < 13; ++x) expected.at(50 + x, 20 + y) = x % 2 == 0 ? 0xFFFF00FFu : 0xFF00FF00u;
      }
      const Bytes piece1 = streams[1].piece(bits);
      compact(u, uint32_t(piece1.size()));
      add(u, piece1);
      updates.push_back(u);
    }
    // JPEG: what the JPEG decoder makes of the file
    Bytes jpeg_file;
    {
      std::vector<uint8_t> bgra;
      for (uint32_t y = 0; y < 16; ++y)
        for (uint32_t x = 0; x < 24; ++x) {
          const uint32_t c = pic.at(x + 30, y + 20);
          bgra.insert(bgra.end(), {uint8_t(c), uint8_t(c >> 8), uint8_t(c >> 16), 255});
        }
      hardware::VideoFrame frame;
      frame.format.width = 24;
      frame.format.height = 16;
      frame.plane[0] = bgra.data();
      frame.stride[0] = 24 * 4;
      hardware::JpegEncoder enc(g_alloc);
      CHECK(enc.encode(frame, 90));
      jpeg_file.assign(enc.output().data(), enc.output().data() + enc.output().size());
      hardware::JpegDecoder dec(g_alloc);
      std::vector<uint32_t> decoded(24 * 16);
      CHECK(dec.decode(ConstByteView(jpeg_file.data(), jpeg_file.size())) && dec.output_bgra(decoded.data(), 24));
      for (uint32_t y = 0; y < 16; ++y)
        for (uint32_t x = 0; x < 24; ++x) expected.at(x + 30, y + 20) = decoded[y * 24 + x];
      Bytes u = update_header(1);
      rect(u, 30, 20, 24, 16, vnc::kTight);
      u.push_back(0x90);
      compact(u, uint32_t(jpeg_file.size()));
      add(u, jpeg_file);
      updates.push_back(u);
    }
    run_updates(r, updates);
    CHECK(same_as(*r.session, expected) && r.vnc().statistics().updates == updates.size());
    CHECK(r.script.error.empty());
  }
}

static void test_pixel_formats() {
  // 16 and 8 bits: the client says so, and the server's pixels are read in that format. Pure colours map exactly.
  const uint32_t colours[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
  for (uint8_t depth : {16, 8}) {
    Rig r;
    r.settings.color_depth = depth;
    r.script.width = 4;
    r.script.height = 1;
    Bytes u = update_header(1);
    rect(u, 0, 0, 4, 1, vnc::kRaw);
    if (depth == 16) {
      for (uint16_t v : {uint16_t(0xF800), uint16_t(0x07E0), uint16_t(0x001F), uint16_t(0xFFFF)}) u.insert(u.end(), {uint8_t(v), uint8_t(v >> 8)});
    } else {
      for (uint8_t v : {uint8_t(0x07), uint8_t(0x38), uint8_t(0xC0), uint8_t(0xFF)}) u.push_back(v);
    }
    run_updates(r, {u});
    Picture expected(4, 1);
    for (int i = 0; i < 4; ++i) expected.p[i] = colours[i];
    CHECK(same_as(*r.session, expected));
    CHECK(!r.script.messages.empty() && r.script.messages[0][4] == depth && r.script.messages[0][7] == 1);
    // No JPEG quality level below 24 bits.
    bool quality = false;
    if (r.script.messages.size() > 1)
      for (size_t i = 4; i < r.script.messages[1].size(); i += 4) {
        const int32_t v = static_cast<int32_t>(get_be32(r.script.messages[1], i));
        quality |= v >= vnc::kQualityLevel0 && v <= vnc::kQualityLevel0 + 9;
      }
    CHECK(!quality);
  }
  // The encodings a viewer chose instead.
  {
    Rig r;
    r.session = make_vnc_session(g_alloc, r.env, r.host);
    const int32_t mine[] = {vnc::kZrle, vnc::kRaw, vnc::kLastRect};
    static_cast<VncSession&>(*r.session).set_encodings(ArrayView<const int32_t>(mine, 3));
    r.session->run(r.settings);
    CHECK(r.script.messages.size() >= 2 && r.script.messages[1] == (Bytes{2, 0, 0, 3, 0, 0, 0, 16, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0x20}));
  }
}

static void test_pseudo_encodings_and_messages() {
  // Cursor (alpha from the mask), hidden cursor, DesktopSize (a full request follows), LastRect, bell, cut text, colour map.
  {
    Rig r;
    Bytes u = update_header(1);
    rect(u, 1, 1, 3, 2, vnc::kCursor);
    for (int i = 0; i < 6; ++i) pixel32(u, 0xFF000000u | uint32_t(i * 0x111111));
    u.insert(u.end(), {0xA0, 0x60});   // row 0: x 0 and 2; row 1: x 1 and 2
    Bytes v = {2};                     // bell
    add(v, Bytes{3, 0, 0, 0});         // server cut text
    be32(v, 5);
    add(v, Bytes{'c', 'a', 'f', 0xE9, '!'});
    add(v, Bytes{1, 0, 0, 2, 0, 2});   // colour map entries 2 and 3
    add(v, Bytes{0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0});
    add(v, update_header(0xFFFF));     // LastRect ends this one
    rect(v, 0, 0, 100, 50, vnc::kDesktopSize);
    rect(v, 0, 0, 0, 0, vnc::kLastRect);
    Bytes w = update_header(1);
    rect(w, 0, 0, 0, 0, vnc::kCursor);
    uint64_t serial_before_hide = 0;
    bool cursor_ok = false, bell = false;
    std::string clip;
    r.host.changed = [&] {
      if (!r.host.session) return;
      RemoteCursor c(g_alloc);
      if (r.script.next_update == 1 && r.host.session->copy_cursor(&c) && !c.hidden && c.width == 3 && c.height == 2 && c.hot_x == 1 && c.hot_y == 1) {
        cursor_ok = c.pixels[0] == 0xFF000000u && c.pixels[1] == 0 && c.pixels[2] == 0xFF222222u && c.pixels[3] == 0 && c.pixels[4] == 0xFF444444u &&
                    c.pixels[5] == 0xFF555555u;
        serial_before_hide = r.host.session->cursor_serial();
      }
      bell |= r.host.session->take_bell();
      String text(g_alloc);
      if (r.host.session->take_clipboard(&text)) clip.assign(text.view().data(), text.view().size());
    };
    run_updates(r, {u, v, w});
    CHECK(cursor_ok && bell && clip == "caf\xC3\xA9!");
    RemoteCursor c(g_alloc);
    CHECK(r.session->cursor_serial() > serial_before_hide && (!r.session->copy_cursor(&c) || c.hidden));
    CHECK(r.session->framebuffer().width() == 100 && r.session->framebuffer().height() == 50);
    // The request after the resize is a full one, for the new size.
    CHECK(r.script.count(3) == 4 && r.script.messages.size() >= 5);
    if (r.script.messages.size() >= 5) {
      const Bytes& after_resize = r.script.messages[4];
      CHECK((after_resize == Bytes{3, 0, 0, 0, 0, 0, 0, 100, 0, 50}));
    }
  }
  // Clipboard turned off: the server's text is not taken.
  {
    Rig r;
    r.settings.clipboard = false;
    Bytes v = {3, 0, 0, 0};
    be32(v, 2);
    add(v, Bytes{'h', 'i'});
    add(v, update_header(0));
    run_updates(r, {v});
    String text(g_alloc);
    CHECK(!r.session->take_clipboard(&text) && r.script.error.empty());
  }
  // ExtendedDesktopSize: the screens are kept; SetDesktopSize asks for a new size with the server's screen id; the answer resizes.
  {
    Rig r;
    Bytes u = update_header(1);
    rect(u, 0, 0, 64, 48, vnc::kExtendedDesktopSize);
    add(u, Bytes{1, 0, 0, 0});
    be32(u, 0x1234);
    be16(u, 0), be16(u, 0), be16(u, 64), be16(u, 48);
    be32(u, 0);
    Bytes v = update_header(1);
    rect(v, 1, 0, 800, 600, vnc::kExtendedDesktopSize);
    add(v, Bytes{1, 0, 0, 0});
    be32(v, 0x1234);
    be16(v, 0), be16(v, 0), be16(v, 800), be16(v, 600);
    be32(v, 0);
    bool asked = false;
    r.settings.width = r.settings.height = 0;   // (keep the server's size: the program asks below)
    r.script.updates = {u};
    r.host.changed = [&] {
      if (!asked && r.host.session && r.host.session->can_resize()) {
        asked = true;
        CHECK(r.host.session->request_size(800, 600));
      }
    };
    // The server answers the SetDesktopSize with the second update when it comes.
    r.script.close_when = [&](const Script& s) {
      if (s.messages.back()[0] == 251 && s.next_update == 1) {
        r.script.updates.push_back(v);
        return false;
      }
      return s.next_update >= 2 && s.count(3) >= 3;
    };
    r.run();
    CHECK(asked && r.script.count(251) == 1);
    for (const Bytes& m : r.script.messages)
      if (m[0] == 251) {
        CHECK(m.size() == 24 && get_be16(m, 2) == 800 && get_be16(m, 4) == 600 && m[6] == 1 && get_be32(m, 8) == 0x1234 && get_be16(m, 16) == 800 && get_be16(m, 18) == 600);
      }
    CHECK(r.session->framebuffer().width() == 800 && r.session->framebuffer().height() == 600);
  }
  // The settings' size is asked for once the server says it can change its size; not again, and not when it is the size already.
  for (uint32_t want : {1024u, 64u}) {
    Rig r;
    r.settings.width = want;
    r.settings.height = want == 64 ? 48 : 768;
    Bytes u = update_header(1);
    rect(u, 0, 0, 64, 48, vnc::kExtendedDesktopSize);
    add(u, Bytes{1, 0, 0, 0});
    be32(u, 7);
    be16(u, 0), be16(u, 0), be16(u, 64), be16(u, 48);
    be32(u, 0);
    run_updates(r, {u, u});
    CHECK(r.script.count(251) == (want == 64 ? 0u : 1u));
    for (const Bytes& m : r.script.messages)
      if (m[0] == 251) CHECK(get_be16(m, 2) == 1024 && get_be16(m, 4) == 768 && get_be32(m, 8) == 7);
  }
  // A refused SetDesktopSize (reason 1, status 1) keeps the size.
  {
    Rig r;
    Bytes u = update_header(1);
    rect(u, 1, 1, 640, 480, vnc::kExtendedDesktopSize);
    add(u, Bytes{0, 0, 0, 0});
    run_updates(r, {u});
    CHECK(r.session->framebuffer().width() == 64 && (r.vnc().statistics().encodings_seen & (1u << 9)) && r.script.error.empty());
  }
}

static void test_input() {
  // Keys (the release sends what the press sent), pointer buttons, the wheel, a character, Ctrl+Alt+Del, the clipboard.
  {
    Rig r;
    bool queued = false;
    r.script.close_when = [](const Script& s) { return s.count(6) >= 1; };
    r.host.changed = [&] {
      RemoteSession* s = r.host.session;
      if (queued || !s || s->state() != SessionState::Connected) return;
      queued = true;
      s->key(hardware::key::kA, true, hardware::modifier::kLeftShift);
      s->key(hardware::key::kA, false, 0);
      s->pointer(10, 20, button::kLeft | button::kRight);
      s->pointer(-5, 500, 0);
      s->wheel(3, 4, button::kMiddle, 2, -1);
      s->type_character(0x20AC);
      s->send_ctrl_alt_del();
      s->set_clipboard("na\xC3\xAFve \xE2\x82\xAC");
    };
    r.run();
    std::vector<Bytes> input;
    for (const Bytes& m : r.script.messages)
      if (m[0] == 4 || m[0] == 5 || m[0] == 6 || m[0] == 255) input.push_back(m);
    const std::vector<Bytes> expected = {
        {4, 1, 0, 0, 0, 0, 0, 'A'}, {4, 0, 0, 0, 0, 0, 0, 'A'},
        {5, 5, 0, 10, 0, 20}, {5, 0, 0, 0, 0, 47},
        {5, 10, 0, 3, 0, 4}, {5, 2, 0, 3, 0, 4}, {5, 10, 0, 3, 0, 4}, {5, 2, 0, 3, 0, 4}, {5, 34, 0, 3, 0, 4}, {5, 2, 0, 3, 0, 4},
        {4, 1, 0, 0, 0x01, 0, 0x20, 0xAC}, {4, 0, 0, 0, 0x01, 0, 0x20, 0xAC},
        {4, 1, 0, 0, 0, 0, 0xFF, 0xE3}, {4, 1, 0, 0, 0, 0, 0xFF, 0xE9}, {4, 1, 0, 0, 0, 0, 0xFF, 0xFF},
        {4, 0, 0, 0, 0, 0, 0xFF, 0xFF}, {4, 0, 0, 0, 0, 0, 0xFF, 0xE9}, {4, 0, 0, 0, 0, 0, 0xFF, 0xE3},
        {6, 0, 0, 0, 0, 0, 0, 7, 'n', 'a', 0xEF, 'v', 'e', ' ', '?'}};
    CHECK(input.size() == expected.size());
    for (size_t i = 0; i < input.size() && i < expected.size(); ++i)
      if (input[i] != expected[i]) {
        printf("  input message %zu differs\n", i);
        ++g_failed;
      }
  }
  // QEMU's extended key events once the server announced them, and the lock keys brought in line with its LEDs.
  {
    Rig r;
    Bytes u = update_header(2);
    rect(u, 0, 0, 0, 0, vnc::kQemuExtendedKey);
    rect(u, 0, 0, 0, 0, vnc::kQemuLedState);
    u.push_back(2);   // num lock on
    bool queued = false;
    r.script.updates = {u};
    r.host.changed = [&] {
      RemoteSession* s = r.host.session;
      if (queued || !s || r.vnc().statistics().updates < 1) return;
      queued = true;
      s->key(hardware::key::kDelete, true, 0);
      s->key(hardware::key::kDelete, false, 0);
      s->sync_locks(true, false, false);   // caps on, num off: both toggled
      s->sync_locks(true, false, false);   // (again before the server's LED state: nothing more pressed)
      s->key(hardware::key::kA, true, 0);
    };
    r.script.close_when = [](const Script& s) { return s.count(255) >= 7; };
    r.run();
    std::vector<Bytes> keys;
    for (const Bytes& m : r.script.messages)
      if (m[0] == 255) keys.push_back(m);
    CHECK(keys.size() == 7);
    if (keys.size() == 7) {
      CHECK(get_be32(keys[6], 8) == 0x1E);   // (A's key code: the second sync pressed nothing)
      CHECK((keys[0] == Bytes{255, 0, 0, 1, 0, 0, 0xFF, 0xFF, 0, 0, 0, 0xD3}) && (keys[1] == Bytes{255, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0, 0xD3}));
      CHECK(get_be32(keys[2], 8) == 0x3A && keys[2][3] == 1 && get_be32(keys[3], 8) == 0x3A && keys[3][3] == 0);
      CHECK(get_be32(keys[4], 8) == 0x45 && get_be32(keys[5], 8) == 0x45);
    }
  }
  // Without QEMU's LED state the server's locks are unknown: a sync presses nothing.
  {
    Rig r;
    r.script.updates = {update_header(0)};
    bool queued = false;
    r.script.close_when = [](const Script& s) { return s.count(4) >= 1; };
    r.host.changed = [&] {
      RemoteSession* s = r.host.session;
      if (queued || !s || r.vnc().statistics().updates < 1) return;
      queued = true;
      s->sync_locks(true, true, true);
      s->key(hardware::key::kA + 1, true, 0);   // (B)
    };
    r.run();
    std::vector<Bytes> keys;
    for (const Bytes& m : r.script.messages)
      if (m[0] == 4 || m[0] == 255) keys.push_back(m);
    CHECK((keys == std::vector<Bytes>{{4, 1, 0, 0, 0, 0, 0, 'b'}}));
  }
  // View only: nothing is sent.
  {
    Rig r;
    r.settings.view_only = true;
    r.host.changed = [&] {
      if (r.host.session && r.host.session->state() == SessionState::Connected) r.host.session->key(hardware::key::kA, true, 0);
    };
    r.run();
    CHECK(r.script.count(4) == 0);
  }
}

// ---- the extended mouse buttons

static std::vector<Bytes> pointer_messages(const Script& s) {
  std::vector<Bytes> out;
  for (const Bytes& m : s.messages)
    if (m[0] == 5) out.push_back(m);
  return out;
}

static void test_extended_buttons() {
  // The server never answered ExtendedMouseButtons: back and forward are not sent (bit 7 of the mask stays 0), the other buttons are.
  {
    Rig r;
    r.script.updates = {update_header(0)};
    bool queued = false;
    r.script.close_when = [](const Script& s) { return s.count(5) >= 3; };
    r.host.changed = [&] {
      RemoteSession* s = r.host.session;
      if (queued || !s || r.vnc().statistics().updates < 1) return;
      queued = true;
      s->pointer(1, 2, button::kBack);
      s->pointer(1, 2, button::kForward | button::kLeft);
      s->pointer(1, 2, 0);
    };
    r.run();
    CHECK(!r.vnc().extended_mouse_buttons() && r.script.error.empty());
    CHECK((pointer_messages(r.script) == std::vector<Bytes>{{5, 0, 0, 1, 0, 2}, {5, 1, 0, 1, 0, 2}, {5, 0, 0, 1, 0, 2}}));
    // (the pseudo-encoding was asked for)
    bool asked = false;
    for (size_t i = 4; r.script.messages.size() > 1 && i + 4 <= r.script.messages[1].size(); i += 4)
      asked |= static_cast<int32_t>(get_be32(r.script.messages[1], i)) == vnc::kExtendedMouseButtons;
    CHECK(asked);
  }
  // Its empty rectangle came: the extended PointerEvent while back or forward is held (bit 7 set, the extra byte: bit 0 back, bit 1 forward),
  // the plain one otherwise; the wheel with back held too.
  {
    Rig r;
    Bytes u = update_header(1);
    rect(u, 0, 0, 0, 0, vnc::kExtendedMouseButtons);
    r.script.updates = {u};
    r.script.extended_buttons = true;
    bool queued = false;
    r.script.close_when = [](const Script& s) { return s.count(5) >= 5; };
    r.host.changed = [&] {
      RemoteSession* s = r.host.session;
      if (queued || !s || r.vnc().statistics().updates < 1) return;
      queued = true;
      s->pointer(1, 2, button::kBack);
      s->pointer(1, 2, button::kForward | button::kLeft);
      s->pointer(1, 2, 0);
      s->wheel(1, 2, button::kBack, 1, 0);
    };
    r.run();
    CHECK(r.vnc().extended_mouse_buttons() && r.script.error.empty() && (r.vnc().statistics().encodings_seen & (1u << 13)));
    const std::vector<Bytes> expected = {{5, 0x80, 0, 1, 0, 2, 1}, {5, 0x81, 0, 1, 0, 2, 2}, {5, 0, 0, 1, 0, 2}, {5, 0x88, 0, 1, 0, 2, 1}, {5, 0x80, 0, 1, 0, 2, 1}};
    CHECK(pointer_messages(r.script) == expected);
  }
  // Not asked for (a settings' encoding list without it): the rectangle is a protocol error.
  {
    Rig r;
    const int32_t list[] = {vnc::kRaw};
    Bytes u = update_header(1);
    rect(u, 0, 0, 0, 0, vnc::kExtendedMouseButtons);
    r.script.updates = {u};
    r.session = make_vnc_session(g_alloc, r.env, r.host);
    static_cast<VncSession&>(*r.session).set_encodings(ArrayView<const int32_t>(list, 1));
    r.host.session = r.session.get();
    r.session->run(r.settings);
    CHECK(r.session->error() == SessionError::Protocol);
  }
}

// ---- the Extended Clipboard

// A ServerCutText of the extended form: minus the length, the flags, the data.
static Bytes server_clip(uint32_t flags, const Bytes& payload) {
  Bytes b = {3, 0, 0, 0};
  be32(b, 0u - static_cast<uint32_t>(4 + payload.size()));
  be32(b, flags);
  add(b, payload);
  return b;
}
static Bytes clip_caps(std::vector<uint32_t> sizes) {
  Bytes b;
  for (uint32_t size : sizes) be32(b, size);
  return b;
}
// Provide data: each (size, data) pair inside one zlib stream; `whole`: a complete stream with its Adler-32 (libvncserver's), else TigerVNC's,
// which ends with a sync flush.
static Bytes clip_provide(const std::vector<Bytes>& formats, bool whole) {
  Bytes plain;
  for (const Bytes& f : formats) {
    be32(plain, static_cast<uint32_t>(f.size()));
    add(plain, f);
  }
  if (!whole) return Deflater().piece(plain);
  ByteBuffer z(g_alloc);
  if (!media::deflate(ConstByteView(plain.data(), plain.size()), &z, 6, g_alloc)) abort();
  return Bytes(z.view().data(), z.view().data() + z.size());
}
static Bytes text0(const std::string& s) {
  Bytes b(s.begin(), s.end());
  b.push_back(0);
  return b;
}
// The client's extended ClientCutText messages: (flags, data).
static std::vector<std::pair<uint32_t, Bytes>> client_clips(const Script& s) {
  std::vector<std::pair<uint32_t, Bytes>> out;
  for (const Bytes& m : s.messages)
    if (m[0] == 6 && (get_be32(m, 4) & 0x80000000u) && m.size() >= 12) out.push_back({get_be32(m, 8), Bytes(m.begin() + 12, m.end())});
  return out;
}
static Bytes inflated(const Bytes& z) {
  ByteBuffer out(g_alloc);
  if (!media::inflate(ConstByteView(z.data(), z.size()), &out, 1u << 24)) return {0xEE};
  return Bytes(out.view().data(), out.view().data() + out.size());
}

static void test_extended_clipboard() {
  using namespace vnc;
  constexpr uint32_t kAll = clip::kCaps | clip::kRequest | clip::kPeek | clip::kNotify | clip::kProvide;
  // The server's caps answered with ours (text only); its text arrives in both zlib styles, UTF-8 with CR LF and a NUL, other formats skipped.
  {
    Rig r;
    Bytes u = server_clip(kAll | clip::kText | clip::kRtf | clip::kHtml, clip_caps({1u << 20, 0, 0}));
    add(u, server_clip(clip::kProvide | clip::kText, clip_provide({text0("Gr\xC3\xBC\xC3\x9F" "e \xE6\x97\xA5\xE6\x9C\xAC\r\nzwei")}, true)));
    add(u, update_header(0));
    Bytes v = server_clip(clip::kProvide | clip::kText | clip::kHtml, clip_provide({text0("\xD0\xB2\xD1\x82\xD0\xBE\xD1\x80\xD0\xBE\xD0\xB9"), text0("<b>x</b>")}, false));
    add(v, update_header(0));
    std::vector<std::string> got;
    r.host.changed = [&] {
      String text(g_alloc);
      if (r.host.session && r.host.session->take_clipboard(&text)) got.emplace_back(text.view().data(), text.view().size());
    };
    run_updates(r, {u, v});
    CHECK(r.vnc().extended_clipboard() && r.script.error.empty());
    CHECK((got == std::vector<std::string>{"Gr\xC3\xBC\xC3\x9F" "e \xE6\x97\xA5\xE6\x9C\xAC\nzwei", "\xD0\xB2\xD1\x82\xD0\xBE\xD1\x80\xD0\xBE\xD0\xB9"}));
    const auto sent = client_clips(r.script);
    CHECK(sent.size() == 1 && sent[0].first == (kAll | clip::kText) && sent[0].second == clip_caps({16u << 20}));
  }
  // Notify: the client asks for the text, the server's Provide brings it.
  {
    Rig r;
    Bytes u = server_clip(clip::kCaps | clip::kRequest | clip::kNotify | clip::kProvide | clip::kText, clip_caps({0}));
    add(u, server_clip(clip::kNotify | clip::kText | clip::kRtf, {}));
    add(u, update_header(0));
    r.script.reply = [](const Bytes& m) {
      if (m[0] == 6 && m.size() == 12 && get_be32(m, 8) == (clip::kRequest | clip::kText))
        return server_clip(clip::kProvide | clip::kText, clip_provide({text0("\xE2\x82\xAC 5")}, true));
      return Bytes();
    };
    std::string got;
    r.script.close_when = [&](const Script& s) { return s.count(6) >= 2 && !got.empty(); };
    r.host.changed = [&] {
      String text(g_alloc);
      if (r.host.session && r.host.session->take_clipboard(&text)) got.assign(text.view().data(), text.view().size());
    };
    r.script.updates = {u, update_header(0), update_header(0)};
    r.run();
    CHECK(got == "\xE2\x82\xAC 5");
    const auto sent = client_clips(r.script);
    CHECK(sent.size() == 2 && sent[1].first == (clip::kRequest | clip::kText) && sent[1].second.empty());
  }
  // This end's clipboard: as a Provide when the server takes text of that size unasked (CR LF, NUL, zlib)...
  {
    Rig r;
    Bytes u = server_clip(kAll | clip::kText, clip_caps({1u << 20}));
    add(u, update_header(0));
    r.script.updates = {u};
    bool queued = false;
    r.script.close_when = [](const Script& s) { return s.count(6) >= 2; };
    r.host.changed = [&] {
      if (queued || !r.host.session || r.vnc().statistics().updates < 1) return;
      queued = true;
      r.host.session->set_clipboard("na\xC3\xAFve \xE2\x82\xAC\nx");
    };
    r.run();
    const auto sent = client_clips(r.script);
    CHECK(sent.size() == 2);
    if (sent.size() == 2) {
      CHECK(sent[1].first == (clip::kProvide | clip::kText));
      Bytes expected;
      be32(expected, 14);
      add(expected, text0("na\xC3\xAFve \xE2\x82\xAC\r\nx"));
      CHECK(inflated(sent[1].second) == expected);
    }
    CHECK(r.script.count(6) == 2);   // (no Latin-1 message besides)
  }
  // ...else a Notify, and the Provide when the server asks; a Peek is answered with a Notify of the text, a Request for RTF only with a
  // Provide of no format.
  {
    Rig r;
    Bytes u = server_clip(kAll | clip::kText, clip_caps({0}));
    add(u, update_header(0));
    r.script.updates = {u, update_header(0)};
    bool queued = false;
    r.script.reply = [](const Bytes& m) {
      if (m[0] == 6 && m.size() == 12 && get_be32(m, 8) == (clip::kNotify | clip::kText)) {
        Bytes b = server_clip(clip::kRequest | clip::kText, {});
        add(b, server_clip(clip::kPeek, {}));
        add(b, server_clip(clip::kRequest | clip::kRtf, {}));
        return b;
      }
      return Bytes();
    };
    r.script.close_when = [](const Script& s) { return s.count(6) >= 5; };
    r.host.changed = [&] {
      if (queued || !r.host.session || r.vnc().statistics().updates < 1) return;
      queued = true;
      r.host.session->set_clipboard("one\ntwo");
    };
    r.run();
    const auto sent = client_clips(r.script);
    CHECK(sent.size() == 5);
    if (sent.size() == 5) {
      CHECK(sent[1].first == (clip::kNotify | clip::kText) && sent[1].second.empty());
      Bytes expected;
      be32(expected, 9);
      add(expected, text0("one\r\ntwo"));
      CHECK(sent[2].first == (clip::kProvide | clip::kText) && inflated(sent[2].second) == expected);
      CHECK(sent[3].first == (clip::kNotify | clip::kText) && sent[3].second.empty());
      CHECK(sent[4].first == clip::kProvide && inflated(sent[4].second).empty());
    }
  }
  // A Peek with nothing on this end's clipboard: a Notify of no format.
  {
    Rig r;
    Bytes u = server_clip(kAll | clip::kText, clip_caps({0}));
    add(u, server_clip(clip::kPeek, {}));
    add(u, update_header(0));
    r.script.updates = {u};
    r.script.close_when = [](const Script& s) { return s.count(6) >= 2; };
    r.run();
    const auto sent = client_clips(r.script);
    CHECK(sent.size() == 2 && sent.size() == 2 && sent[1].first == clip::kNotify);
  }
  // Caps without text: the Latin-1 message, as without the extension.
  {
    Rig r;
    Bytes u = server_clip(kAll | clip::kRtf, clip_caps({1000}));
    add(u, update_header(0));
    r.script.updates = {u};
    bool queued = false;
    r.script.close_when = [](const Script& s) { return s.count(6) >= 2; };
    r.host.changed = [&] {
      if (queued || !r.host.session || r.vnc().statistics().updates < 1) return;
      queued = true;
      r.host.session->set_clipboard("caf\xC3\xA9");
    };
    r.run();
    CHECK(r.script.messages.size() >= 1 && (r.script.messages.back() == Bytes{6, 0, 0, 0, 0, 0, 0, 4, 'c', 'a', 'f', 0xE9}));
  }
  // Positive lengths stay Latin-1 with the extension on.
  {
    Rig r;
    Bytes u = server_clip(kAll | clip::kText, clip_caps({100}));
    add(u, Bytes{3, 0, 0, 0, 0, 0, 0, 2, 0xE9, '!'});
    add(u, update_header(0));
    std::string got;
    r.host.changed = [&] {
      String text(g_alloc);
      if (r.host.session && r.host.session->take_clipboard(&text)) got.assign(text.view().data(), text.view().size());
    };
    run_updates(r, {u});
    CHECK(got == "\xC3\xA9!");
  }
  // Refused: the extended form not asked for (the clipboard is not shared), an action before the caps, caps cut short, damaged data.
  auto refused = [](const char* what, bool clipboard, const Bytes& message) {
    Rig r;
    r.settings.clipboard = clipboard;
    Bytes u = message;
    add(u, update_header(0));
    run_updates(r, {u});
    const bool ok = r.session->error() == SessionError::Protocol;
    if (!ok) printf("  not refused: %s (error %d)\n", what, int(r.session->error()));
    CHECK(ok);
  };
  refused("not asked for", false, server_clip(kAll | clip::kText, clip_caps({100})));
  refused("before the caps", true, server_clip(clip::kProvide | clip::kText, clip_provide({text0("x")}, true)));
  refused("short caps", true, server_clip(kAll | clip::kText | clip::kHtml, clip_caps({100})));
  {
    Bytes m = server_clip(kAll | clip::kText, clip_caps({100}));
    add(m, server_clip(clip::kProvide | clip::kText, clip_provide({Bytes(10, 'a')}, true)));
    m[16 + 11] |= uint8_t(clip::kRtf);   // (the Provide's flags name RTF too: its data has no pair for it)
    Rig r;
    Bytes u = m;
    add(u, update_header(0));
    run_updates(r, {u});
    CHECK(r.session->error() == SessionError::Protocol);
  }
  {
    Bytes too_long = {3, 0, 0, 0};
    be32(too_long, 0u - (32u << 20));
    refused("a message too long", true, too_long);
    Bytes too_short = {3, 0, 0, 0};
    be32(too_short, 0u - 2u);
    add(too_short, Bytes{0, 0});
    refused("a message shorter than its flags", true, too_short);
  }

  // The decoder on its own: every truncation of a Provide's stream fails (but the Adler-32's, which is not looked at), and so does a size
  // that runs past the data; bit flips never read or write out of bounds.
  {
    const Bytes text = text0("caf\xC3\xA9 \xE2\x82\xAC\r\nline two, and some more of it to make a longer stream");
    for (bool whole : {true, false}) {
      const Bytes z = clip_provide({text, text0("{\\rtf1 x}")}, whole);
      ByteBuffer out(g_alloc);
      bool has = false;
      CHECK(decode_clipboard_provide(ConstByteView(z.data(), z.size()), clip::kText | clip::kRtf, 1u << 20, g_alloc, &out, &has) && has &&
            out.size() == text.size() - 2);
      CHECK(!decode_clipboard_provide(ConstByteView(z.data(), z.size()), clip::kText | clip::kRtf | clip::kHtml, 1u << 20, g_alloc, &out, &has));
      CHECK(!decode_clipboard_provide(ConstByteView(z.data(), z.size()), clip::kText | clip::kRtf, 20, g_alloc, &out, &has));
      for (size_t cut = 0; cut < z.size(); ++cut) {
        const bool ok = decode_clipboard_provide(ConstByteView(z.data(), cut), clip::kText | clip::kRtf, 1u << 20, g_alloc, &out, &has);
        // (once every pair is out, what is left is the end of the stream: the last block's end code and the Adler-32, or the sync
        // flush's empty block, which are not needed)
        if (ok && cut < z.size() - (whole ? 6 : 5)) {
          printf("  a Provide cut at %zu of %zu decoded\n", cut, z.size());
          ++g_failed;
        }
      }
      for (size_t bit = 0; bit < z.size() * 8; ++bit) {
        Bytes d = z;
        d[bit / 8] ^= uint8_t(1u << (bit % 8));
        (void)decode_clipboard_provide(ConstByteView(d.data(), d.size()), clip::kText | clip::kRtf, 1u << 20, g_alloc, &out, &has);
      }
    }
    // Text that is not UTF-8 is taken as Latin-1; caps cut short fail.
    const Bytes latin = clip_provide({Bytes{'c', 'a', 'f', 0xE9, 0}}, true);
    ByteBuffer out(g_alloc);
    bool has = false;
    CHECK(decode_clipboard_provide(ConstByteView(latin.data(), latin.size()), clip::kText, 1u << 20, g_alloc, &out, &has) && out.size() == 5);
    ClipboardCaps caps;
    const Bytes two = clip_caps({7, 9});
    CHECK(parse_clipboard_caps(ConstByteView(two.data(), two.size()), clip::kText | clip::kDib, &caps) && caps.max_size(0) == 7 && caps.max_size(3) == 9);
    for (size_t cut = 0; cut < two.size(); ++cut) CHECK(!parse_clipboard_caps(ConstByteView(two.data(), cut), clip::kText | clip::kDib, &caps));
    // What this end makes decodes again.
    ByteBuffer message(g_alloc);
    CHECK(encode_clipboard_provide(ConstByteView(reinterpret_cast<const uint8_t*>("a\nb"), 3), true, g_alloc, &message));
    CHECK(message.size() > 12 && message.view()[0] == 6 && get_be32(Bytes(message.view().data(), message.view().data() + 12), 4) == 0u - uint32_t(message.size() - 8));
    CHECK(decode_clipboard_provide(message.view().subview(12), clip::kText, 1u << 20, g_alloc, &out, &has) && has && out.size() == 3 && out.view()[1] == '\n');
    // Text that has CR LF already: no second CR, and the size says so.
    CHECK(encode_clipboard_provide(ConstByteView(reinterpret_cast<const uint8_t*>("a\r\nb\nc"), 6), true, g_alloc, &message));
    Bytes crlf;
    be32(crlf, 8);
    add(crlf, text0("a\r\nb\r\nc"));
    CHECK(inflated(Bytes(message.view().data() + 12, message.view().data() + message.size())) == crlf);
  }
  // Damaged Provide messages in a session: every truncation (the server then closes) and bit flips end it cleanly.
  {
    Bytes caps = server_clip(kAll | clip::kText, clip_caps({100}));
    const Bytes provide = server_clip(clip::kProvide | clip::kText, clip_provide({text0("damage me \xE2\x82\xAC")}, false));
    for (size_t cut = 0; cut < provide.size(); ++cut) {
      Rig r;
      Bytes u = caps;
      u.insert(u.end(), provide.begin(), provide.begin() + cut);
      r.script.updates = {u};
      r.script.close_after_updates = true;
      r.run();
      CHECK(r.session->state() == SessionState::Disconnected);
    }
    for (size_t bit = 64; bit < provide.size() * 8; bit += 3) {
      Rig r;
      Bytes p = provide;
      p[bit / 8] ^= uint8_t(1u << (bit % 8));
      Bytes u = caps;
      add(u, p);
      add(u, update_header(0));
      r.script.updates = {u};
      r.script.close_after_updates = true;
      r.run();
      CHECK(r.session->state() == SessionState::Disconnected);
    }
  }
}

// Damaged pictures: every truncation of an update and many bit flips end the session cleanly (no sanitizer report, no hang).
static void test_damage() {
  const Picture pic = test_picture(40, 24);
  std::vector<Bytes> updates;
  {
    Bytes u = update_header(1);
    add(u, encode_hextile(pic));
    updates.push_back(u);
  }
  {
    Deflater z;
    const Bytes piece = z.piece(zrle_data(pic, {0, 2, 128, 130}));
    Bytes u = update_header(1);
    rect(u, 0, 0, 40, 24, vnc::kZrle);
    be32(u, uint32_t(piece.size()));
    add(u, piece);
    updates.push_back(u);
  }
  {
    Deflater z[4];
    Bytes u = update_header(3);
    rect(u, 0, 0, 40, 12, vnc::kTight);
    u.push_back(0x70);
    u.push_back(2);
    Bytes residual(40 * 12 * 3, 1);
    const Bytes p3 = z[3].piece(residual);
    compact(u, uint32_t(p3.size()));
    add(u, p3);
    rect(u, 0, 12, 40, 12, vnc::kTight);
    u.push_back(0x60);
    u.push_back(1);
    u.push_back(2);
    for (int i = 0; i < 3; ++i) tpixel(u, 0xFF000000u | uint32_t(i * 0x404040));
    const Bytes p2 = z[2].piece(Bytes(40 * 12, 1));
    compact(u, uint32_t(p2.size()));
    add(u, p2);
    rect(u, 0, 0, 2, 2, vnc::kCursor);
    for (int i = 0; i < 4; ++i) pixel32(u, 0xFFFFFFFFu);
    u.insert(u.end(), {0xC0, 0x40});
    updates.push_back(u);
  }
  {
    Bytes u = update_header(3);
    rect(u, 0, 0, 40, 24, vnc::kRre);
    be32(u, 1);
    pixel32(u, 1);
    pixel32(u, 2);
    be16(u, 1), be16(u, 1), be16(u, 5), be16(u, 5);
    rect(u, 0, 0, 40, 24, vnc::kExtendedDesktopSize);
    add(u, Bytes{1, 0, 0, 0});
    for (int i = 0; i < 16; ++i) u.push_back(0);
    rect(u, 0, 0, 3, 3, vnc::kCopyRect);
    be16(u, 10), be16(u, 10);
    updates.push_back(u);
  }
  int runs = 0, clean = 0;
  for (const Bytes& good : updates) {
    for (size_t cut = 4; cut < good.size(); cut += 1 + good.size() / 60) {
      Rig r;
      r.script.width = 40;
      r.script.height = 24;
      r.script.close_after_updates = true;
      run_updates(r, {Bytes(good.begin(), good.begin() + cut)});
      ++runs;
      CHECK(r.session->state() == SessionState::Disconnected && r.session->error() != SessionError::None);
    }
    uint64_t seed = 12345;
    for (int flip = 0; flip < 120; ++flip) {
      Bytes bad = good;
      seed = seed * 6364136223846793005ull + 1442695040888963407ull;
      const size_t at = 4 + (seed >> 33) % (bad.size() - 4);
      bad[at] ^= uint8_t(1u << ((seed >> 20) & 7));
      if (flip % 3 == 0) bad[4 + (seed >> 40) % (bad.size() - 4)] ^= 0x80;
      Rig r;
      r.script.width = 40;
      r.script.height = 24;
      r.script.close_after_updates = true;
      run_updates(r, {bad});
      ++runs;
      clean += r.session->error() == SessionError::ServerClosed;
      CHECK(r.session->state() == SessionState::Disconnected);
    }
  }
  // Rectangles outside the screen, unknown encodings and server messages, a CopyRect from outside, a cursor too large.
  auto expect_protocol = [&](const Bytes& u) {
    Rig r;
    r.script.close_after_updates = true;
    run_updates(r, {u});
    CHECK(r.session->error() == SessionError::Protocol);
  };
  {
    Bytes u = update_header(1);
    rect(u, 60, 0, 10, 1, vnc::kRaw);
    expect_protocol(u);
  }
  {
    Bytes u = update_header(1);
    rect(u, 0, 0, 1, 1, 99);
    expect_protocol(u);
  }
  expect_protocol(Bytes{7});
  {
    Bytes u = update_header(1);
    rect(u, 0, 0, 10, 10, vnc::kCopyRect);
    be16(u, 60);
    be16(u, 0);
    expect_protocol(u);
  }
  {
    Bytes u = update_header(1);
    rect(u, 0, 0, 2000, 2, vnc::kCursor);
    expect_protocol(u);
  }
  printf("  damage: %d runs, %d of the flipped ones still decoded\n", runs, clean);
}

// ---- TigerVNC's Fence and ContinuousUpdates, QEMU audio

// The client's fences (message 248) as the server saw them.
static std::vector<Bytes> client_fences(const Script& s) {
  std::vector<Bytes> out;
  for (const Bytes& m : s.messages)
    if (m[0] == 248) out.push_back(m);
  return out;
}
static std::vector<Bytes> messages_of(const Script& s, uint8_t type) {
  std::vector<Bytes> out;
  for (const Bytes& m : s.messages)
    if (m[0] == type) out.push_back(m);
  return out;
}
static Bytes raw_fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t argb) {
  Bytes u = update_header(1);
  rect(u, x, y, w, h, vnc::kRaw);
  for (uint32_t i = 0; i < w * h; ++i) pixel32(u, argb);
  return u;
}
static uint32_t pixel_at(RemoteSession& s, uint32_t x, uint32_t y) {
  kernel::ScopedMutex lock(s.framebuffer().mutex());
  ArrayView<const uint32_t> row = static_cast<const RemoteFramebuffer&>(s.framebuffer()).span(x, y, 1);
  return row.empty() ? 0 : row[0];
}

static void test_fence() {
  using namespace vnc::fence;
  // Every combination of the four flags, with unknown bits besides and payloads of 0 to 64 bytes: a request is answered at once with the same
  // payload and the flags this end honours (BlockBefore, BlockAfter, SyncNext; unknown ones and Request cleared); anything else is not answered.
  for (uint32_t combo = 0; combo < 16; ++combo) {
    const uint32_t flags = (combo & 7) | ((combo & 8) ? kRequest : 0) | (combo % 3 == 0 ? 0x00F00008u : 0);
    Rig r;
    Bytes payload;
    for (uint32_t i = 0; i < combo * 4 + (combo == 15 ? 4 : 0); ++i) payload.push_back(uint8_t(i * 7 + combo));
    Bytes u = server_fence_message(flags, payload);
    add(u, update_header(0));
    run_updates(r, {u});
    const std::vector<Bytes> answers = client_fences(r.script);
    CHECK(r.script.error.empty() && r.session->error() == SessionError::ServerClosed && r.vnc().fence_supported());
    if (flags & kRequest) {
      Bytes expected = server_fence_message(flags & 7, payload);
      CHECK(answers.size() == 1 && answers[0] == expected && r.vnc().statistics().fences_answered == 1);
    } else {
      CHECK(answers.empty() && r.vnc().statistics().fences_answered == 0);
    }
  }
  // 65 bytes of payload: not valid.
  {
    Rig r;
    Bytes u = server_fence_message(kRequest, Bytes(64, 1));
    u[8] = 65;
    u.push_back(1);
    run_updates(r, {u});
    CHECK(r.session->error() == SessionError::Protocol && client_fences(r.script).empty());
  }
  // Not asked for (a settings' encoding list without it): a fence is a message of an unknown type.
  {
    Rig r;
    const int32_t list[] = {vnc::kRaw};
    r.script.updates = {server_fence_message(kRequest, {})};
    r.session = make_vnc_session(g_alloc, r.env, r.host);
    static_cast<VncSession&>(*r.session).set_encodings(ArrayView<const int32_t>(list, 1));
    r.host.session = r.session.get();
    r.session->run(r.settings);
    CHECK(r.session->error() == SessionError::Protocol && client_fences(r.script).empty());
  }
  // BlockBefore: when the answer comes, what came before the fence has been drawn.
  {
    Rig r;
    Bytes u = raw_fill(0, 0, 4, 4, 0xFF123456u);
    add(u, server_fence_message(kRequest | kBlockBefore, {9}));
    add(u, raw_fill(0, 0, 4, 4, 0xFF654321u));
    uint32_t seen = 0;
    r.script.reply = [&](const Bytes& m) {
      if (m[0] == 248) seen = pixel_at(*r.session, 1, 1);
      return Bytes();
    };
    r.script.close_when = [](const Script& s) { return s.count(3) >= 3; };
    run_updates(r, {u});
    CHECK(seen == 0xFF123456u && pixel_at(*r.session, 1, 1) == 0xFF654321u);
  }
  // BlockAfter: nothing after the fence is acted on before the answer has gone (the bell and the clipboard text after it come later).
  {
    Rig r;
    Bytes u = server_fence_message(kRequest | kBlockAfter, {1, 2});
    u.push_back(2);   // bell
    add(u, Bytes{3, 0, 0, 0});
    be32(u, 2);
    add(u, Bytes{'o', 'k'});
    add(u, update_header(0));
    bool bell_before = true, clip_before = true;
    r.script.reply = [&](const Bytes& m) {
      if (m[0] == 248) {
        String text(g_alloc);
        bell_before = r.session->take_bell();
        clip_before = r.session->take_clipboard(&text);
      }
      return Bytes();
    };
    r.script.close_when = [](const Script& s) { return s.count(3) >= 2; };
    run_updates(r, {u});
    String text(g_alloc);
    CHECK(!bell_before && !clip_before && r.session->take_bell() && r.session->take_clipboard(&text));
    CHECK(client_fences(r.script).size() == 1 && get_be32(client_fences(r.script)[0], 4) == kBlockAfter);
  }
  // SyncNext: the message after the fence (a new desktop size) takes effect after the answer, not before it.
  {
    Rig r;
    Bytes u = server_fence_message(kRequest | kSyncNext | kBlockAfter, {});
    add(u, update_header(1));
    rect(u, 0, 0, 80, 60, vnc::kDesktopSize);
    uint32_t width_at_answer = 0;
    r.script.reply = [&](const Bytes& m) {
      if (m[0] == 248) {
        kernel::ScopedMutex lock(r.session->framebuffer().mutex());
        width_at_answer = r.session->framebuffer().width();
      }
      return Bytes();
    };
    r.script.close_when = [](const Script& s) { return s.count(3) >= 2; };
    run_updates(r, {u});
    CHECK(width_at_answer == 64 && r.session->framebuffer().width() == 80);
    CHECK(client_fences(r.script).size() == 1 && get_be32(client_fences(r.script)[0], 4) == (kSyncNext | kBlockAfter));
  }
  // An answer to nothing this end sent (no Request, another payload) is ignored.
  {
    Rig r;
    Bytes u = server_fence_message(kBlockBefore, {'T', 'C', 'O', 'S', 0, 0, 0, 9});
    add(u, update_header(0));
    run_updates(r, {u});
    CHECK(r.script.error.empty() && r.session->error() == SessionError::ServerClosed && r.vnc().statistics().fence_round_trips == 0);
  }
}

static void test_continuous_updates() {
  using namespace vnc::fence;
  // The server has both: its fence is answered; after the first update continuous updates are enabled for the framebuffer and the rest comes
  // unasked; this end's fence (Request|BlockBefore, 8 bytes) measures the round trip.
  {
    Rig r;
    r.script.continuous = r.script.fence = true;
    r.script.close_when = [](const Script& s) { return client_fences(s).size() >= 2 && s.cu_on; };
    run_updates(r, {raw_fill(0, 0, 2, 2, 0xFF0000FFu), raw_fill(2, 2, 2, 2, 0xFF00FF00u), raw_fill(4, 4, 2, 2, 0xFFFF0000u)});
    const VncSession::Statistics st = r.vnc().statistics();
    CHECK(r.script.error.empty() && r.session->error() == SessionError::ServerClosed);
    CHECK(r.vnc().continuous_updates_supported() && r.vnc().continuous_updates() && r.vnc().fence_supported());
    CHECK(st.updates == 3 && r.script.count(3) == 1 && r.script.incremental_while_cu == 0);
    CHECK(pixel_at(*r.session, 5, 5) == 0xFFFF0000u && pixel_at(*r.session, 3, 3) == 0xFF00FF00u);
    const std::vector<Bytes> enables = messages_of(r.script, 150);
    CHECK((enables == std::vector<Bytes>{{150, 1, 0, 0, 0, 0, 0, 64, 0, 48}}));
    const std::vector<Bytes> fences = client_fences(r.script);
    CHECK(fences.size() == 2);
    if (fences.size() == 2) {
      CHECK(fences[0] == server_fence_message(kBlockBefore, {1, 2, 3}));   // (the answer to the server's)
      CHECK(fences[1].size() == 17 && get_be32(fences[1], 4) == (kRequest | kBlockBefore) && fences[1][8] == 8 && fences[1][9] == 'T' && get_be32(fences[1], 13) == 1);
    }
    CHECK(st.fences_answered == 1 && st.fence_round_trips == 1 && st.round_trip_ms < 10000);
    // (the enable came after the first update and before the rest)
    size_t enable_at = 0, request_at = 0;
    for (size_t i = 0; i < r.script.messages.size(); ++i) {
      if (r.script.messages[i][0] == 150) enable_at = i;
      if (r.script.messages[i][0] == 3) request_at = i;
    }
    CHECK(request_at < enable_at);
  }
  // Without the server's EndOfContinuousUpdates they are never enabled: every update is asked for.
  {
    Rig r;
    r.script.fence = true;
    run_updates(r, {raw_fill(0, 0, 1, 1, 1), raw_fill(0, 0, 1, 1, 2)});
    CHECK(r.script.count(150) == 0 && r.script.count(3) == 3 && !r.vnc().continuous_updates());
  }
  // A new desktop size: they are enabled again for the new area, and a full update is asked for (which servers answer while they are on).
  {
    Rig r;
    r.script.continuous = r.script.fence = true;
    Bytes resize = update_header(1);
    rect(resize, 0, 0, 100, 50, vnc::kDesktopSize);
    r.script.close_when = [](const Script& s) { return s.count(150) >= 2 && s.count(3) >= 2; };
    run_updates(r, {raw_fill(0, 0, 1, 1, 1), resize});
    const std::vector<Bytes> enables = messages_of(r.script, 150);
    CHECK((enables == std::vector<Bytes>{{150, 1, 0, 0, 0, 0, 0, 64, 0, 48}, {150, 1, 0, 0, 0, 0, 0, 100, 0, 50}}));
    const std::vector<Bytes> requests = messages_of(r.script, 3);
    CHECK(requests.size() == 2 && requests.back() == (Bytes{3, 0, 0, 0, 0, 0, 0, 100, 0, 50}) && r.script.incremental_while_cu == 0);
  }
  // The view hidden: they are disabled (the server's EndOfContinuousUpdates is the expected answer, no request follows); shown: enabled again.
  {
    Rig r;
    r.script.continuous = r.script.fence = true;
    bool toggled = false;
    r.host.changed = [&] {
      if (toggled || !r.host.session || !r.vnc().continuous_updates()) return;
      toggled = true;
      r.host.session->set_visible(false);
      r.host.session->set_visible(true);
    };
    r.script.close_when = [](const Script& s) { return s.count(150) >= 3; };
    run_updates(r, {raw_fill(0, 0, 1, 1, 1), raw_fill(0, 0, 1, 1, 2)});
    const std::vector<Bytes> enables = messages_of(r.script, 150);
    CHECK(toggled && enables.size() == 3);
    if (enables.size() == 3) CHECK(enables[0][1] == 1 && enables[1][1] == 0 && enables[2][1] == 1 && get_be16(enables[1], 6) == 64);
    CHECK(r.script.count(3) == 1 && r.vnc().continuous_updates() && r.script.error.empty());
  }
  // The server ends them unasked: updates are asked for again, and they are not enabled again.
  {
    Rig r;
    r.script.continuous = r.script.fence = true;
    r.script.reply = [](const Bytes& m) { return m[0] == 150 ? Bytes{150} : Bytes(); };
    r.script.close_when = [](const Script& s) { return s.count(3) >= 2; };
    run_updates(r, {raw_fill(0, 0, 1, 1, 1)});
    const std::vector<Bytes> requests = messages_of(r.script, 3);
    CHECK(requests.size() == 2 && requests.back()[1] == 1 && r.script.count(150) == 1 && !r.vnc().continuous_updates());
  }
  // Flow control: with this end's fence unanswered and more than kMaxInputInFlight bytes of input out, movements are folded into the latest; a
  // button press sends the held one first; the fence's answer confirms the input, and a new fence follows for what went after it.
  {
    Rig r;
    r.script.continuous = r.script.fence = true;
    r.script.fence_echo = false;
    bool queued = false;
    r.host.changed = [&] {
      if (queued || !r.host.session || !r.vnc().continuous_updates()) return;
      queued = true;
      // (each movement on its own: the session's queue folds movements that follow each other while they wait in it)
      for (int x = 0; x < 600; ++x) {
        r.host.session->pointer(x % 64, 1, 0);
        r.host.session->set_visible(true);
      }
      r.host.session->pointer(5, 6, button::kLeft);
    };
    r.script.reply = [&](const Bytes& m) {
      if (m[0] == 150) return Bytes{2};   // (a bell: the host hears of the change and queues the movements)
      if (m[0] == 5 && (m[1] & 1)) {   // the press: now the client's fence is answered
        const std::vector<Bytes> f = client_fences(r.script);
        return server_fence_message(get_be32(f.back(), 4) & ~kRequest, Bytes(f.back().begin() + 9, f.back().end()));
      }
      return Bytes();
    };
    r.script.close_when = [](const Script& s) { return client_fences(s).size() >= 3; };
    run_updates(r, {raw_fill(0, 0, 1, 1, 1)});
    const std::vector<Bytes> pointers = pointer_messages(r.script);
    const VncSession::Statistics st = r.vnc().statistics();
    const size_t moves = pointers.size() - 1;
    if (getenv("VNC_DEBUG")) printf("  flow: %zu pointer messages, %llu coalesced, %zu fences\n", pointers.size(), (unsigned long long)st.pointer_coalesced, client_fences(r.script).size());
    CHECK(pointers.size() > 2 && moves * 6 <= VncSession::kMaxInputInFlight + 12 && moves + st.pointer_coalesced == 601);
    if (pointers.size() > 2) {
      CHECK((pointers[pointers.size() - 2] == Bytes{5, 0, 0, 599 % 64, 0, 1}));   // the held movement, the latest one
      CHECK((pointers.back() == Bytes{5, 1, 0, 5, 0, 6}));
    }
    const std::vector<Bytes> fences = client_fences(r.script);
    CHECK(fences.size() == 3 && st.fence_round_trips == 1);
    if (fences.size() == 3) CHECK(get_be32(fences[2], 13) == get_be32(fences[1], 13) + 1);
  }
}

struct NullAudioDevice final : hardware::IAudioDevice {
  uint64_t written = 0;
  const char* name() const override { return "fake"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t write(ConstByteView pcm) override {
    written += pcm.size();
    return uint32_t(pcm.size());
  }
  uint32_t queued_bytes() override { return 0; }
  uint32_t free_bytes() override { return 1 << 20; }
  void set_volume(uint8_t) override {}
  uint8_t volume() const override { return 100; }
  void set_muted(bool) override {}
  bool muted() const override { return false; }
  hardware::AudioStatistics statistics() override { return {}; }
};

static Bytes audio_ack() {
  Bytes u = update_header(1);
  rect(u, 0, 0, 64, 48, vnc::kQemuAudio);
  return u;
}
static Bytes audio_message(uint16_t operation, const Bytes& data = {}) {
  Bytes b = {255, 1};
  be16(b, operation);
  if (operation == vnc::qemu_audio::kData) {
    be32(b, uint32_t(data.size()));
    add(b, data);
  }
  return b;
}

static void test_qemu_audio() {
  NullAudioDevice device;
  audio::AudioMixer mixer(device, g_alloc);
  CHECK(mixer.initialize());
  // The server's empty rectangle: the format (S16, stereo, the mixer's rate), then capture on; a stream begins, its data plays, it ends.
  {
    Rig r;
    r.env.mixer = &mixer;
    Bytes u = audio_ack();
    Bytes v = audio_message(vnc::qemu_audio::kBegin);
    Bytes pcm;
    for (int i = 0; i < 400; ++i) pcm.push_back(uint8_t(i * 13));
    add(v, audio_message(vnc::qemu_audio::kData, pcm));
    add(v, audio_message(vnc::qemu_audio::kData, Bytes(16, 0)));
    add(v, audio_message(vnc::qemu_audio::kEnd));
    add(v, update_header(0));
    run_updates(r, {u, v});
    const std::vector<Bytes> qemu = messages_of(r.script, 255);
    CHECK((qemu == std::vector<Bytes>{{255, 1, 0, 2, 3, 2, 0, 0, 0xBB, 0x80}, {255, 1, 0, 0}}));
    const VncSession::Statistics st = r.vnc().statistics();
    CHECK(r.vnc().audio_enabled() && st.audio_streams == 1 && st.audio_bytes == 416 && (st.encodings_seen & (1u << 14)) && r.script.error.empty());
    CHECK(r.session->error() == SessionError::ServerClosed);
    bool asked = false;
    for (size_t i = 4; r.script.messages.size() > 1 && i + 4 <= r.script.messages[1].size(); i += 4)
      asked |= static_cast<int32_t>(get_be32(r.script.messages[1], i)) == vnc::kQemuAudio;
    CHECK(asked);
  }
  // Data before a begin (QEMU sends one, but a stream may be enabled late): it plays too.
  {
    Rig r;
    r.env.mixer = &mixer;
    Bytes v = audio_message(vnc::qemu_audio::kData, Bytes(8, 1));
    add(v, update_header(0));
    run_updates(r, {audio_ack(), v});
    CHECK(r.vnc().statistics().audio_bytes == 8 && r.session->error() == SessionError::ServerClosed);
  }
  // Sound turned off in the settings, or no mixer: not asked for, and the rectangle or a message is a protocol error.
  for (int variant = 0; variant < 2; ++variant) {
    Rig r;
    r.env.mixer = variant == 0 ? &mixer : nullptr;
    r.settings.sound = variant != 0;
    run_updates(r, {audio_ack()});
    CHECK(r.session->error() == SessionError::Protocol && r.script.count(255) == 0 && !r.vnc().audio_enabled());
    Rig q;
    q.env.mixer = variant == 0 ? &mixer : nullptr;
    q.settings.sound = variant != 0;
    run_updates(q, {audio_message(vnc::qemu_audio::kBegin)});
    CHECK(q.session->error() == SessionError::Protocol);
  }
  // Damaged: data that is not whole frames, more than 1 MiB, an unknown operation, an unknown QEMU submessage.
  for (const Bytes& bad : {audio_message(vnc::qemu_audio::kData, Bytes(6, 0)), Bytes{255, 1, 0, 2, 0, 0x10, 0, 4}, Bytes{255, 1, 0, 7}, Bytes{255, 0, 0, 0}}) {
    Rig r;
    r.env.mixer = &mixer;
    Bytes v = bad;
    add(v, Bytes(64, 0));
    r.script.close_after_updates = true;
    run_updates(r, {audio_ack(), v});
    CHECK(r.session->error() == SessionError::Protocol);
  }
}

// The new server messages cut short at every byte and with bits flipped: the session ends cleanly (no sanitizer report, no hang). (The server's
// audio rectangle comes first, whole, so that the audio messages are taken.)
static void test_extension_damage() {
  NullAudioDevice device;
  audio::AudioMixer mixer(device, g_alloc);
  CHECK(mixer.initialize());
  Bytes good = {150};
  add(good, server_fence_message(vnc::fence::kRequest | vnc::fence::kSyncNext, Bytes(64, 0x5A)));
  add(good, audio_message(vnc::qemu_audio::kBegin));
  add(good, audio_message(vnc::qemu_audio::kData, Bytes(64, 3)));
  add(good, audio_message(vnc::qemu_audio::kEnd));
  add(good, server_fence_message(vnc::fence::kBlockBefore, {'T', 'C', 'O', 'S', 0, 0, 0, 1}));
  add(good, raw_fill(0, 0, 2, 2, 0xFF111111u));
  {   // (whole, it decodes: the fence is answered, the sound played, the picture drawn, continuous updates enabled and this end's fence sent)
    Rig r;
    r.env.mixer = &mixer;
    r.script.close_when = [](const Script& s) { return client_fences(s).size() >= 2; };
    run_updates(r, {audio_ack(), good});
    const VncSession::Statistics st = r.vnc().statistics();
    CHECK(r.session->error() == SessionError::ServerClosed && st.audio_bytes == 64 && st.audio_streams == 1 && st.fences_answered == 1);
    CHECK(pixel_at(*r.session, 1, 1) == 0xFF111111u && r.vnc().continuous_updates() && r.script.count(150) == 1);
  }
  int runs = 0, protocol = 0;
  for (size_t cut = 0; cut < good.size(); ++cut) {
    Rig r;
    r.env.mixer = &mixer;
    r.script.close_after_updates = true;
    run_updates(r, {audio_ack(), Bytes(good.begin(), good.begin() + cut)});
    ++runs;
    CHECK(r.session->state() == SessionState::Disconnected && r.session->error() != SessionError::None);
  }
  uint64_t seed = 777;
  for (int flip = 0; flip < 300; ++flip) {
    Bytes bad = good;
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    bad[(seed >> 33) % bad.size()] ^= uint8_t(1u << ((seed >> 20) & 7));
    if (flip % 3 == 0) bad[(seed >> 40) % bad.size()] ^= 0x80;
    Rig r;
    r.env.mixer = &mixer;
    r.script.close_after_updates = true;
    run_updates(r, {audio_ack(), bad});
    ++runs;
    protocol += r.session->error() == SessionError::Protocol;
    CHECK(r.session->state() == SessionState::Disconnected && r.session->error() != SessionError::None);
  }
  printf("  extension damage: %d runs, %d of the flipped ones refused as not valid\n", runs, protocol);
}

// A cancelled session (disconnect() from the host while it waits for the server) ends with Cancelled.
static void test_cancel() {
  Rig r;
  r.script.close_when = [](const Script&) { return false; };
  r.host.changed = [&] {
    if (r.host.session && r.host.session->state() == SessionState::Connected) r.host.session->disconnect();
  };
  r.run();
  CHECK(r.session->error() == SessionError::Cancelled);
}

int main() {
  for (void (*test)() : {test_decoders_unit, test_versions_and_security, test_vencrypt, test_encodings, test_pixel_formats, test_pseudo_encodings_and_messages,
                         test_input, test_anonymous_tls, test_extended_buttons, test_extended_clipboard, test_damage, test_fence,
                         test_continuous_updates, test_qemu_audio, test_extension_damage, test_cancel}) {
    test();
    CHECK(g_alloc.live == 0);   // (everything a test made is gone)
  }
  if (g_failed) {
    printf("%d checks failed\n", g_failed);
    return 1;
  }
  printf("VncTest: all passed\n");
  return 0;
}
