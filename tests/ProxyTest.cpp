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

// Host-side tests for the proxy connector (SOCKS5, SOCKS4a, HTTP CONNECT): the requests byte for byte, the reply parsers with whole, cut short
// and bit-flipped replies, and whole conversations with scripted proxies on a fake network.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FakeNet.hpp"
#include "Network/Proxy/ProxyConnector.hpp"

using namespace network;
using namespace fakenet;
using filesystem::Status;
using proxy::Parse;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static std::vector<uint8_t> vec(const ByteBuffer& b) { return std::vector<uint8_t>(b.view().data(), b.view().data() + b.size()); }
static std::string str(const ByteBuffer& b) { return std::string(reinterpret_cast<const char*>(b.view().data()), b.size()); }
static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
static std::vector<uint8_t> B(std::initializer_list<int> list) {
  std::vector<uint8_t> v;
  for (int x : list) v.push_back(static_cast<uint8_t>(x));
  return v;
}
static std::vector<uint8_t> operator+(std::vector<uint8_t> a, const std::vector<uint8_t>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

// Every proper prefix of a complete reply must ask for more (never Done), and reading on by `need` must arrive at the full length exactly.
template <typename F>
static void check_prefixes(const std::vector<uint8_t>& whole, F parse) {
  for (size_t cut = 0; cut < whole.size(); ++cut) {
    std::vector<uint8_t> part(whole.begin(), whole.begin() + cut);
    uint32_t need = 0;
    const Parse p = parse(view(part), &need);
    CHECK(p == Parse::NeedMore);
    CHECK(need >= 1 && cut + need <= whole.size());
  }
  // Following `need` from nothing reaches Done without passing the end.
  size_t have = 0;
  for (int guard = 0; guard < 100000; ++guard) {
    std::vector<uint8_t> part(whole.begin(), whole.begin() + have);
    uint32_t need = 0;
    const Parse p = parse(view(part), &need);
    if (p == Parse::Done) break;
    CHECK(p == Parse::NeedMore);
    if (p != Parse::NeedMore || have + need > whole.size()) { CHECK(false); break; }
    have += need;
  }
  CHECK(have == whole.size());
}

// Every single bit flip: the parser must not crash, and must never ask for more than a bounded amount.
template <typename F>
static void check_bit_flips(const std::vector<uint8_t>& whole, F parse) {
  for (size_t i = 0; i < whole.size() * 8; ++i) {
    std::vector<uint8_t> bad = whole;
    bad[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
    for (size_t cut = 0; cut <= bad.size(); ++cut) {
      std::vector<uint8_t> part(bad.begin(), bad.begin() + cut);
      uint32_t need = 0;
      const Parse p = parse(view(part), &need);
      if (p == Parse::NeedMore) CHECK(need >= 1 && need <= 300);
    }
  }
}

static void test_socks5_messages() {
  TestAllocator a;
  {
    ByteBuffer b(a);
    CHECK(proxy::socks5_greeting(false, &b) && vec(b) == B({5, 1, 0}));
    b.clear();
    CHECK(proxy::socks5_greeting(true, &b) && vec(b) == B({5, 2, 0, 2}));
    b.clear();
    CHECK(proxy::socks5_login("joe", "pw", &b) && vec(b) == B({1, 3, 'j', 'o', 'e', 2, 'p', 'w'}));
    b.clear();
    CHECK(proxy::socks5_login("joe", "", &b) && vec(b) == B({1, 3, 'j', 'o', 'e', 0}));
    b.clear();
    CHECK(!proxy::socks5_login("", "pw", &b));
    std::string longname(256, 'x');
    CHECK(!proxy::socks5_login(StringView(longname.data(), longname.size()), "pw", &b));
    CHECK(!proxy::socks5_login("joe", StringView(longname.data(), longname.size()), &b));
    b.clear();
    CHECK(proxy::socks5_connect("example.org", 22, &b) && vec(b) == B({5, 1, 0, 3, 11}) + octets_of("example.org") + B({0, 22}));
    b.clear();
    CHECK(proxy::socks5_connect("192.0.2.7", 2222, &b) && vec(b) == B({5, 1, 0, 1, 192, 0, 2, 7, 0x08, 0xAE}));
    b.clear();
    CHECK(proxy::socks5_connect("2001:db8::1", 443, &b) &&
          vec(b) == B({5, 1, 0, 4, 0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0x01, 0xBB}));
    b.clear();
    CHECK(!proxy::socks5_connect("", 22, &b));
    CHECK(!proxy::socks5_connect(StringView(longname.data(), longname.size()), 22, &b));
    CHECK(!proxy::socks5_connect("a b", 22, &b));
    std::string name255(255, 'y');
    b.clear();
    CHECK(proxy::socks5_connect(StringView(name255.data(), name255.size()), 1, &b) && b.size() == 5 + 255 + 2 && b.view()[4] == 255);
  }
  // The method reply.
  {
    uint8_t method = 9;
    uint32_t need = 0;
    CHECK(proxy::parse_socks5_method(view(B({5, 2})), &method, &need) == Parse::Done && method == 2);
    CHECK(proxy::parse_socks5_method(view(B({5, 0xFF})), &method, &need) == Parse::Done && method == 0xFF);
    CHECK(proxy::parse_socks5_method(view(B({4, 0})), &method, &need) == Parse::Bad);
    CHECK(proxy::parse_socks5_method(view(B({5, 0, 0})), &method, &need) == Parse::Bad);
    check_prefixes(B({5, 0}), [&](ConstByteView v, uint32_t* n) { return proxy::parse_socks5_method(v, &method, n); });
    check_bit_flips(B({5, 0}), [&](ConstByteView v, uint32_t* n) { return proxy::parse_socks5_method(v, &method, n); });
    bool accepted = false;
    CHECK(proxy::parse_socks5_login(view(B({1, 0})), &accepted, &need) == Parse::Done && accepted);
    CHECK(proxy::parse_socks5_login(view(B({1, 1})), &accepted, &need) == Parse::Done && !accepted);
    CHECK(proxy::parse_socks5_login(view(B({1, 0xFF})), &accepted, &need) == Parse::Done && !accepted);
    CHECK(proxy::parse_socks5_login(view(B({5, 0})), &accepted, &need) == Parse::Bad);
    check_prefixes(B({1, 0}), [&](ConstByteView v, uint32_t* n) { return proxy::parse_socks5_login(v, &accepted, n); });
    // Every flipped bit of an accepting reply either is refused as malformed or reads as "not accepted".
    for (int bit = 0; bit < 16; ++bit) {
      std::vector<uint8_t> bad = B({1, 0});
      bad[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
      accepted = true;
      const Parse p = proxy::parse_socks5_login(view(bad), &accepted, &need);
      CHECK(p == Parse::Bad || (p == Parse::Done && !accepted));
    }
  }
  // The reply to CONNECT, with each kind of bound address.
  {
    uint8_t code = 99;
    uint32_t need = 0;
    const std::vector<uint8_t> v4 = B({5, 0, 0, 1, 10, 0, 0, 1, 0x1F, 0x90});
    const std::vector<uint8_t> v6 = B({5, 0, 0, 4, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0, 80});
    const std::vector<uint8_t> name = B({5, 0, 0, 3, 5, 'p', 'r', 'o', 'x', 'y', 0, 80});
    const std::vector<uint8_t> empty_name = B({5, 4, 0, 3, 0, 0, 0});
    auto parse = [&](ConstByteView v, uint32_t* n) { return proxy::parse_socks5_reply(v, &code, n); };
    CHECK(parse(view(v4), &need) == Parse::Done && code == 0);
    CHECK(parse(view(v6), &need) == Parse::Done && code == 0);
    CHECK(parse(view(name), &need) == Parse::Done && code == 0);
    CHECK(parse(view(empty_name), &need) == Parse::Done && code == 4);
    check_prefixes(v4, parse);
    check_prefixes(v6, parse);
    check_prefixes(name, parse);
    check_prefixes(empty_name, parse);
    check_bit_flips(v4, parse);
    check_bit_flips(v6, parse);
    check_bit_flips(name, parse);
    CHECK(parse(view(B({4, 0, 0, 1, 1})), &need) == Parse::Bad);              // not version 5
    CHECK(parse(view(B({5, 0, 1, 1, 1})), &need) == Parse::Bad);              // the reserved byte
    CHECK(parse(view(B({5, 0, 0, 2, 1})), &need) == Parse::Bad);              // no such address type
    CHECK(parse(view(v4 + B({0})), &need) == Parse::Bad);                     // too long
    CHECK(parse(view(B({6})), &need) == Parse::Bad);                          // wrong at the first byte already
    // A flipped bit in a successful reply never turns into a different success: the code is 0 only for the reply as it was sent.
    for (size_t i = 8; i < 16; ++i) {
      std::vector<uint8_t> bad = v4;
      bad[1] ^= static_cast<uint8_t>(1u << (i - 8));
      code = 0;
      CHECK(parse(view(bad), &need) == Parse::Done && code != 0 && proxy::socks5_status(code) != Status::Ok);
    }
    CHECK(proxy::socks5_status(0) == Status::Ok);
    CHECK(proxy::socks5_status(1) == Status::Network);
    CHECK(proxy::socks5_status(2) == Status::AccessDenied);
    CHECK(proxy::socks5_status(3) == Status::Network);
    CHECK(proxy::socks5_status(4) == Status::NotFound);
    CHECK(proxy::socks5_status(5) == Status::Network);
    CHECK(proxy::socks5_status(6) == Status::Network);
    CHECK(proxy::socks5_status(7) == Status::Unsupported);
    CHECK(proxy::socks5_status(8) == Status::Unsupported);
    CHECK(proxy::socks5_status(200) == Status::Network);
  }
  CHECK(a.live == 0);
}

static void test_socks4_messages() {
  TestAllocator a;
  {
    ByteBuffer b(a);
    CHECK(proxy::socks4a_connect("example.org", 22, "joe", &b) &&
          vec(b) == B({4, 1, 0, 22, 0, 0, 0, 1, 'j', 'o', 'e', 0}) + octets_of("example.org") + B({0}));
    b.clear();
    CHECK(proxy::socks4a_connect("192.0.2.7", 2222, "", &b) && vec(b) == B({4, 1, 0x08, 0xAE, 192, 0, 2, 7, 0}));
    b.clear();
    CHECK(proxy::socks4a_connect("::1", 22, "", &b) && vec(b) == B({4, 1, 0, 22, 0, 0, 0, 1, 0, ':', ':', '1', 0}));   // (as a name: the protocol has no IPv6)
    b.clear();
    CHECK(!proxy::socks4a_connect("", 22, "", &b));
    CHECK(!proxy::socks4a_connect("host", 22, StringView("a\0b", 3), &b));
    CHECK(!proxy::socks4a_connect(StringView("ho\0st", 5), 22, "", &b));
  }
  uint8_t code = 0;
  uint32_t need = 0;
  auto parse = [&](ConstByteView v, uint32_t* n) { return proxy::parse_socks4_reply(v, &code, n); };
  const std::vector<uint8_t> granted = B({0, 90, 0, 0, 0, 0, 0, 0}), rejected = B({0, 91, 1, 2, 3, 4, 5, 6});
  CHECK(parse(view(granted), &need) == Parse::Done && code == 90);
  CHECK(parse(view(rejected), &need) == Parse::Done && code == 91);
  check_prefixes(granted, parse);
  check_bit_flips(granted, parse);
  CHECK(parse(view(B({4, 90, 0, 0, 0, 0, 0, 0})), &need) == Parse::Bad);
  CHECK(parse(view(granted + B({0})), &need) == Parse::Bad);
  for (int bit = 0; bit < 8; ++bit) {   // a flipped bit in the code is never "granted"
    std::vector<uint8_t> bad = granted;
    bad[1] ^= static_cast<uint8_t>(1 << bit);
    CHECK(parse(view(bad), &need) == Parse::Done && proxy::socks4_status(code) != Status::Ok);
  }
  CHECK(proxy::socks4_status(90) == Status::Ok);
  CHECK(proxy::socks4_status(91) == Status::AccessDenied);
  CHECK(proxy::socks4_status(92) == Status::LoginFailed);
  CHECK(proxy::socks4_status(93) == Status::LoginFailed);
  CHECK(proxy::socks4_status(0) == Status::Network);
  CHECK(a.live == 0);
}

static void test_http_messages() {
  TestAllocator a;
  {
    ByteBuffer b(a);
    CHECK(proxy::http_connect("example.org", 22, "", "", &b));
    CHECK(vec(b) == octets_of("CONNECT example.org:22 HTTP/1.1\r\nHost: example.org:22\r\nProxy-Connection: keep-alive\r\n\r\n"));
    b.clear();
    CHECK(proxy::http_connect("2001:db8::1", 443, "", "", &b));
    CHECK(vec(b) == octets_of("CONNECT [2001:db8::1]:443 HTTP/1.1\r\nHost: [2001:db8::1]:443\r\nProxy-Connection: keep-alive\r\n\r\n"));
    b.clear();
    CHECK(proxy::http_connect("h", 1, "Aladdin", "open sesame", &b));   // (the example of RFC 7617)
    CHECK(vec(b) == octets_of("CONNECT h:1 HTTP/1.1\r\nHost: h:1\r\nProxy-Connection: keep-alive\r\nProxy-Authorization: Basic QWxhZGRpbjpvcGVuIHNlc2FtZQ==\r\n\r\n"));
    b.clear();
    CHECK(proxy::http_connect("h", 1, "a", "", &b));        // base64 with two padding characters
    CHECK(str(b).find("Basic YTo=\r\n") != std::string::npos);
    b.clear();
    CHECK(proxy::http_connect("h", 1, "ab", "c", &b));      // base64 without padding ("ab:c" is 4 bytes -> one padding)
    CHECK(str(b).find("Basic YWI6Yw==\r\n") != std::string::npos);
    b.clear();
    CHECK(proxy::http_connect("h", 1, "abc", "de", &b));    // 6 bytes: no padding
    CHECK(str(b).find("Basic YWJjOmRl\r\n") != std::string::npos);
    b.clear();
    CHECK(!proxy::http_connect("h\r\nX: y", 1, "", "", &b));          // nothing that would add a header line
    CHECK(!proxy::http_connect("h", 1, "u\r\nX: y", "p", &b));
    CHECK(!proxy::http_connect("h", 1, "u", "p\ny", &b));
    CHECK(!proxy::http_connect("h", 1, "u:v", "p", &b));              // (Basic cannot carry a colon in the user name)
    CHECK(!proxy::http_connect("", 1, "", "", &b));
  }
  uint32_t status = 0, need = 0;
  auto parse = [&](ConstByteView v, uint32_t* n) { return proxy::parse_http_reply(v, &status, n); };
  const std::vector<uint8_t> ok = octets_of("HTTP/1.1 200 Connection established\r\nVia: 1.1 proxy\r\nX-Long: aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\r\n\r\n");
  CHECK(parse(view(ok), &need) == Parse::Done && status == 200);
  check_prefixes(ok, parse);
  check_bit_flips(ok, parse);
  CHECK(parse(view(octets_of("HTTP/1.0 200 OK\r\n\r\n")), &need) == Parse::Done && status == 200);
  CHECK(parse(view(octets_of("HTTP/1.1 204\r\n\r\n")), &need) == Parse::Done && status == 204);
  CHECK(parse(view(octets_of("HTTP/1.1 200 OK\n\n")), &need) == Parse::Done && status == 200);           // bare line feeds
  CHECK(parse(view(octets_of("HTTP/1.1 200 OK\nA: b\n\r\n")), &need) == Parse::Done && status == 200);
  CHECK(parse(view(octets_of("HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=\"x\"\r\n\r\n")), &need) == Parse::Done && status == 407);
  CHECK(parse(view(octets_of("HTTP/1.1 200 OK\r\n\r\nSSH-2.0-x")), &need) == Parse::Bad);                // more than the head: the caller reads one byte at a time
  CHECK(parse(view(octets_of("SSH-2.0-OpenSSH\r\n")), &need) == Parse::Bad);                             // not a proxy at all
  CHECK(parse(view(octets_of("HTTP/2 200\r\n\r\n")), &need) == Parse::Bad);
  CHECK(parse(view(octets_of("HTTP/1.1 20x OK\r\n\r\n")), &need) == Parse::Bad);
  CHECK(parse(view(octets_of("HTTP/1.1  200 OK\r\n\r\n")), &need) == Parse::Bad);
  CHECK(parse(view(octets_of("HTTP/1.1 2000 OK\r\n\r\n")), &need) == Parse::Bad);
  CHECK(parse(view(octets_of("H")), &need) == Parse::NeedMore && need == 1);
  CHECK(parse(view(octets_of("X")), &need) == Parse::Bad);
  {
    std::vector<uint8_t> endless = octets_of("HTTP/1.1 200 OK\r\n");   // a head that never ends is given up on
    while (endless.size() < 8192) endless.push_back('a');
    CHECK(parse(view(endless), &need) == Parse::Bad);
    endless.resize(8191);
    CHECK(parse(view(endless), &need) == Parse::NeedMore);
  }
  // A flipped bit in the status code of a 200 reply either is refused or gives another number: never 200 from a different reply.
  for (size_t bit = 9 * 8; bit < 12 * 8; ++bit) {
    std::vector<uint8_t> bad = ok;
    bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    status = 0;
    const Parse p = parse(view(bad), &need);
    CHECK(p == Parse::Bad || (p == Parse::Done && status != 200));
  }
  CHECK(proxy::http_status(200, false) == Status::Ok);
  CHECK(proxy::http_status(299, false) == Status::Ok);
  CHECK(proxy::http_status(199, false) == Status::Network);
  CHECK(proxy::http_status(300, false) == Status::Network);
  CHECK(proxy::http_status(407, false) == Status::LoginRequired);
  CHECK(proxy::http_status(407, true) == Status::LoginFailed);
  CHECK(proxy::http_status(403, false) == Status::AccessDenied);
  CHECK(proxy::http_status(404, false) == Status::NotFound);
  CHECK(proxy::http_status(405, false) == Status::Unsupported);
  CHECK(proxy::http_status(502, false) == Status::Network);
  CHECK(proxy::http_status(504, false) == Status::Network);
  CHECK(a.live == 0);
}

// What the server behind the proxy says first, and an echo of what it is sent: shows that the tunnel carries exactly the server's bytes.
struct GreetingServer final : IPeer {
  void on_connect(std::vector<uint8_t>& out) override {
    const std::vector<uint8_t> hello = octets_of("SSH-2.0-behind\r\n");
    out.insert(out.end(), hello.begin(), hello.end());
  }
  bool on_data(const std::vector<uint8_t>& data, std::vector<uint8_t>& out) override {
    out.insert(out.end(), data.begin(), data.end());
    return true;
  }
};

struct Conversation {
  Status status = Status::Network;
  bool mismatch = false, finished = false;
  std::string greeting;      // what could be read from the socket afterwards
  std::string echoed;
  std::vector<std::string> connects;
};

static Conversation converse(TestAllocator& a, const ProxySettings& settings, const char* host, uint16_t port, std::vector<ScriptedPeer::Step> steps,
                             size_t piece = 3, bool stutter = true, bool tunnel = true) {
  Conversation c;
  FakeNetwork net(a);
  net.piece = piece;
  net.stutter = stutter;
  const std::string where = std::string(settings.host.view().data(), settings.host.view().size()) + ":" + std::to_string(settings.effective_port());
  net.serve(where, [&]() {
    auto peer = std::make_unique<ScriptedPeer>();
    peer->steps = steps;
    peer->mismatch = &c.mismatch;
    peer->finished = &c.finished;
    if (tunnel) peer->then = std::make_unique<GreetingServer>();
    return peer;
  });
  SharedPointer<ITcpSocket> socket;
  INetworkStack* stack = nullptr;
  c.status = proxy_connect(net, settings, host, port, 5000, &socket, &stack);
  c.connects = net.connects;
  if (c.status == Status::Ok) {
    CHECK(socket && stack == &net.stack);
    uint8_t buffer[64];
    for (int i = 0; i < 200 && c.greeting.size() < 16; ++i) {
      const uint32_t n = socket->receive(ByteView(buffer, sizeof buffer));
      c.greeting.append(reinterpret_cast<const char*>(buffer), n);
    }
    const std::vector<uint8_t> ping = octets_of("ping");
    socket->send(view(ping));
    for (int i = 0; i < 200 && c.echoed.size() < 4; ++i) {
      const uint32_t n = socket->receive(ByteView(buffer, sizeof buffer));
      c.echoed.append(reinterpret_cast<const char*>(buffer), n);
    }
  } else {
    CHECK(!socket);
  }
  return c;
}

static void test_conversations() {
  TestAllocator a;
  {
    const std::vector<uint8_t> connect_name = B({5, 1, 0, 3, 11}) + octets_of("example.org") + B({0, 22});
    const std::vector<uint8_t> granted = B({5, 0, 0, 1, 10, 0, 0, 1, 0x1F, 0x90});
    ProxySettings s(a);
    s.kind = ProxyKind::Socks5;
    CHECK(s.host.assign("proxy.test"));
    // SOCKS5 without a login, the reply in pieces of every size.
    for (size_t piece : {size_t{1}, size_t{2}, size_t{3}, size_t{5}, size_t{1000}}) {
      Conversation c = converse(a, s, "example.org", 22, {{B({5, 1, 0}), B({5, 0})}, {connect_name, granted}}, piece, piece % 2 == 1);
      CHECK(c.status == Status::Ok && !c.mismatch && c.finished);
      CHECK(c.greeting == "SSH-2.0-behind\r\n" && c.echoed == "ping");
      CHECK(c.connects.size() == 1 && c.connects[0] == "proxy.test:1080");
    }
    // A bound address that is a name or IPv6 is read off whole, so that the server's greeting starts where it should.
    {
      Conversation c = converse(a, s, "example.org", 22, {{B({5, 1, 0}), B({5, 0})}, {connect_name, B({5, 0, 0, 3, 4, 'b', 'n', 'd', '!', 1, 2})}});
      CHECK(c.status == Status::Ok && c.greeting == "SSH-2.0-behind\r\n");
      c = converse(a, s, "example.org", 22, {{B({5, 1, 0}), B({5, 0})}, {connect_name, B({5, 0, 0, 4, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 1, 2})}});
      CHECK(c.status == Status::Ok && c.greeting == "SSH-2.0-behind\r\n");
    }
    // The proxy wants a login and there is none.
    {
      Conversation c = converse(a, s, "example.org", 22, {{B({5, 1, 0}), B({5, 0xFF})}});
      CHECK(c.status == Status::LoginRequired && !c.mismatch);
    }
    // What the proxy says about the target.
    const struct { int code; Status status; } kReplies[] = {{1, Status::Network}, {2, Status::AccessDenied}, {3, Status::Network}, {4, Status::NotFound},
                                                             {5, Status::Network}, {6, Status::Network}, {7, Status::Unsupported}, {8, Status::Unsupported}};
    for (const auto& r : kReplies) {
      Conversation c = converse(a, s, "example.org", 22, {{B({5, 1, 0}), B({5, 0})}, {connect_name, B({5, r.code, 0, 1, 0, 0, 0, 0, 0, 0})}});
      CHECK(c.status == r.status && !c.mismatch);
    }
    // With a login: accepted, refused, and a proxy that takes neither method.
    CHECK(s.user.assign("joe") && s.password.assign("secret"));
    s.port = 1081;
    const std::vector<uint8_t> login = B({1, 3, 'j', 'o', 'e', 6, 's', 'e', 'c', 'r', 'e', 't'});
    {
      Conversation c = converse(a, s, "192.0.2.7", 2222, {{B({5, 2, 0, 2}), B({5, 2})}, {login, B({1, 0})}, {B({5, 1, 0, 1, 192, 0, 2, 7, 0x08, 0xAE}), granted}});
      CHECK(c.status == Status::Ok && !c.mismatch && c.finished && c.greeting == "SSH-2.0-behind\r\n");
      CHECK(c.connects.size() == 1 && c.connects[0] == "proxy.test:1081");
      c = converse(a, s, "example.org", 22, {{B({5, 2, 0, 2}), B({5, 2})}, {login, B({1, 1})}});
      CHECK(c.status == Status::LoginFailed && !c.mismatch);
      c = converse(a, s, "example.org", 22, {{B({5, 2, 0, 2}), B({5, 0xFF})}});
      CHECK(c.status == Status::Unsupported && !c.mismatch);
      c = converse(a, s, "example.org", 22, {{B({5, 2, 0, 2}), B({5, 0})}, {connect_name, granted}});   // (a proxy that asks for no login after all)
      CHECK(c.status == Status::Ok && !c.mismatch);
      c = converse(a, s, "example.org", 22, {{B({5, 2, 0, 2}), B({5, 1})}});                            // a method nobody offered (GSSAPI)
      CHECK(c.status == Status::Network);
    }
    // Replies that are cut short (the proxy closes) or are not SOCKS5.
    {
      Conversation c = converse(a, s, "example.org", 22, {{B({5, 2, 0, 2}), B({5})}}, 3, true, false);
      CHECK(c.status == Status::Network);
      c = converse(a, s, "example.org", 22, {{B({5, 2, 0, 2}), B({5, 0})}, {connect_name, B({5, 0, 0, 1, 10, 0})}}, 3, true, false);
      CHECK(c.status == Status::Network);
      c = converse(a, s, "example.org", 22, {{B({5, 2, 0, 2}), octets_of("HTTP/1.1 400 Bad Request\r\n\r\n")}}, 3, true, false);
      CHECK(c.status == Status::Network);
      c = converse(a, s, "example.org", 22, {{B({5, 2, 0, 2}), B({5, 0})}, {connect_name, B({5, 0, 0, 9, 0, 0, 0, 0, 0, 0})}});
      CHECK(c.status == Status::Network);
    }
    // A name the protocol cannot carry never reaches the proxy's CONNECT.
    {
      std::string longname(300, 'n');
      Conversation c = converse(a, s, longname.c_str(), 22, {{B({5, 2, 0, 2}), B({5, 0})}});
      CHECK(c.status == Status::InvalidArgument);
    }
  }
  {
    ProxySettings s(a);
    s.kind = ProxyKind::Socks4a;
    CHECK(s.host.assign("10.1.1.1") && s.user.assign("joe"));
    const std::vector<uint8_t> request = B({4, 1, 0, 22, 0, 0, 0, 1, 'j', 'o', 'e', 0}) + octets_of("example.org") + B({0});
    Conversation c = converse(a, s, "example.org", 22, {{request, B({0, 90, 0, 0, 0, 0, 0, 0})}});
    CHECK(c.status == Status::Ok && !c.mismatch && c.finished && c.greeting == "SSH-2.0-behind\r\n" && c.echoed == "ping");
    CHECK(c.connects.size() == 1 && c.connects[0] == "10.1.1.1:1080");
    c = converse(a, s, "example.org", 22, {{request, B({0, 91, 0, 0, 0, 0, 0, 0})}});
    CHECK(c.status == Status::AccessDenied);
    c = converse(a, s, "example.org", 22, {{request, B({0, 93, 0, 0, 0, 0, 0, 0})}});
    CHECK(c.status == Status::LoginFailed);
    c = converse(a, s, "example.org", 22, {{request, B({0, 90, 0, 0})}}, 3, true, false);
    CHECK(c.status == Status::Network);
    c = converse(a, s, "example.org", 22, {{request, B({5, 90, 0, 0, 0, 0, 0, 0})}});
    CHECK(c.status == Status::Network);
  }
  {
    ProxySettings s(a);
    s.kind = ProxyKind::HttpConnect;
    CHECK(s.host.assign("web.proxy"));
    const std::vector<uint8_t> request = octets_of("CONNECT example.org:22 HTTP/1.1\r\nHost: example.org:22\r\nProxy-Connection: keep-alive\r\n\r\n");
    for (size_t piece : {size_t{1}, size_t{4}, size_t{1000}}) {
      Conversation c = converse(a, s, "example.org", 22, {{request, octets_of("HTTP/1.1 200 Connection established\r\nVia: 1.1 web.proxy\r\n\r\n")}}, piece);
      CHECK(c.status == Status::Ok && !c.mismatch && c.finished);
      CHECK(c.greeting == "SSH-2.0-behind\r\n" && c.echoed == "ping");
      CHECK(c.connects.size() == 1 && c.connects[0] == "web.proxy:8080");
    }
    Conversation c = converse(a, s, "example.org", 22, {{request, octets_of("HTTP/1.0 204 No Content\n\n")}});   // any 2xx, bare line feeds
    CHECK(c.status == Status::Ok && c.greeting == "SSH-2.0-behind\r\n");
    c = converse(a, s, "example.org", 22, {{request, octets_of("HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=\"p\"\r\n\r\n")}});
    CHECK(c.status == Status::LoginRequired);
    c = converse(a, s, "example.org", 22, {{request, octets_of("HTTP/1.1 403 Forbidden\r\n\r\n")}});
    CHECK(c.status == Status::AccessDenied);
    c = converse(a, s, "example.org", 22, {{request, octets_of("HTTP/1.1 502 Bad Gateway\r\n\r\n")}});
    CHECK(c.status == Status::Network);
    c = converse(a, s, "example.org", 22, {{request, octets_of("HTTP/1.1 200 OK\r\nX: y\r\n")}}, 3, true, false);   // cut short
    CHECK(c.status == Status::Network);
    c = converse(a, s, "example.org", 22, {{request, octets_of("SSH-2.0-direct\r\n")}});                            // not a proxy
    CHECK(c.status == Status::Network);
    CHECK(s.user.assign("Aladdin") && s.password.assign("open sesame"));
    s.port = 3128;
    const std::vector<uint8_t> with_login =
        octets_of("CONNECT example.org:22 HTTP/1.1\r\nHost: example.org:22\r\nProxy-Connection: keep-alive\r\nProxy-Authorization: Basic QWxhZGRpbjpvcGVuIHNlc2FtZQ==\r\n\r\n");
    c = converse(a, s, "example.org", 22, {{with_login, octets_of("HTTP/1.1 200 OK\r\n\r\n")}});
    CHECK(c.status == Status::Ok && !c.mismatch && c.greeting == "SSH-2.0-behind\r\n");
    CHECK(c.connects.size() == 1 && c.connects[0] == "web.proxy:3128");
    c = converse(a, s, "example.org", 22, {{with_login, octets_of("HTTP/1.1 407 Proxy Authentication Required\r\n\r\n")}});
    CHECK(c.status == Status::LoginFailed);
  }
  // No proxy: the connection goes straight to the server. A proxy that is not there: Network.
  {
    FakeNetwork net(a);
    net.serve("server.test:22", []() { return std::make_unique<GreetingServer>(); });
    ProxySettings none(a);
    SharedPointer<ITcpSocket> socket;
    INetworkStack* stack = nullptr;
    CHECK(proxy_connect(net, none, "server.test", 22, 1000, &socket, &stack) == Status::Ok && socket && stack == &net.stack);
    CHECK(net.connects.size() == 1 && net.connects[0] == "server.test:22");
    socket = SharedPointer<ITcpSocket>();
    CHECK(proxy_connect(net, none, "nowhere.test", 22, 1000, &socket, &stack) == Status::Network && !socket);
    ProxySettings gone(a);
    gone.kind = ProxyKind::Socks5;
    CHECK(gone.host.assign("no.proxy"));
    CHECK(proxy_connect(net, gone, "server.test", 22, 1000, &socket, &stack) == Status::Network && !socket);
    CHECK(net.connects.back() == "no.proxy:1080");   // (the server is never connected to past a proxy that is down)
    ProxySettings nameless(a);
    nameless.kind = ProxyKind::HttpConnect;
    CHECK(proxy_connect(net, nameless, "server.test", 22, 1000, &socket, &stack) == Status::InvalidArgument);
    // A proxy that accepts the connection and never answers: the wait ends.
    struct Silent final : IPeer {
      bool on_data(const std::vector<uint8_t>&, std::vector<uint8_t>&) override { return true; }
    };
    net.serve("mute.proxy:1080", []() { return std::make_unique<Silent>(); });
    ProxySettings mute(a);
    mute.kind = ProxyKind::Socks5;
    CHECK(mute.host.assign("mute.proxy"));
    CHECK(proxy_connect(net, mute, "server.test", 22, 300, &socket, &stack) == Status::Network && !socket);
  }
  // Settings are copied whole.
  {
    ProxySettings s(a), copy(a);
    s.kind = ProxyKind::HttpConnect;
    s.port = 99;
    CHECK(s.host.assign("h") && s.user.assign("u") && s.password.assign("p"));
    CHECK(copy.assign(s));
    CHECK(copy.kind == ProxyKind::HttpConnect && copy.port == 99 && copy.host.equals("h") && copy.user.equals("u") && copy.password.equals("p"));
    CHECK(copy.effective_port() == 99);
    copy.port = 0;
    CHECK(copy.effective_port() == 8080);
    copy.kind = ProxyKind::Socks4a;
    CHECK(copy.effective_port() == 1080);
  }
  CHECK(a.live == 0);
}

int main() {
  test_socks5_messages();
  test_socks4_messages();
  test_http_messages();
  test_conversations();
  if (g_failed) {
    printf("ProxyTest: %d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  printf("ProxyTest: all %d checks passed\n", g_checks);
  return 0;
}
