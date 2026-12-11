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

// Reverse DNS lookups (IDnsResolver::query_ptr): the in-addr.arpa and ip6.arpa names (RFC 1035 3.5, RFC 3596 2.5, the RFC's own example),
// PTR answers with name compression, CNAME chains to the PTR record (RFC 2317's classless delegation), targets that are no host name, NXDOMAIN
// against NODATA, truncated and bit-flipped answers; the resolver on a LAN (IPv4 and IPv6 addresses, the cache and its TTL, split DNS by the
// reverse name, server failures); and lookups from several threads while another drives the network (ASan and ThreadSanitizer).
#include <atomic>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "Network/Dns/DnsMessage.hpp"
#include "Network/Dns/DnsServerRules.hpp"
#include "NetworkHarness.hpp"

using namespace network;

static std::atomic<int> g_failures{0};
#define CHECK(c)                                                                \
  do {                                                                          \
    if (!(c)) {                                                                 \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #c);       \
      ++g_failures;                                                             \
    }                                                                           \
  } while (0)

static IpAddress v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { return IpAddress(Ipv4Address::make(a, b, c, d)); }
static uint32_t g_seed = 0x2468ACE;
static uint32_t rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 17;
  g_seed ^= g_seed << 5;
  return g_seed;
}

static std::string reverse_of(const IpAddress& a) {
  char text[80];
  const uint32_t n = reverse_lookup_name(a, ArrayView<char>(text));
  return std::string(text, n);
}

// ---------------------------------------------------------------- the names

static void test_names() {
  CHECK(reverse_of(v4(192, 0, 2, 5)) == "5.2.0.192.in-addr.arpa");
  CHECK(reverse_of(v4(10, 0, 0, 1)) == "1.0.0.10.in-addr.arpa");
  CHECK(reverse_of(v4(0, 0, 0, 0)) == "0.0.0.0.in-addr.arpa");
  CHECK(reverse_of(v4(255, 100, 9, 10)) == "10.9.100.255.in-addr.arpa");
  // RFC 3596 2.5's example: 4321:0:1:2:3:4:567:89ab
  CHECK(reverse_of(IpAddress(Ipv6Address::make(0x4321, 0, 1, 2, 3, 4, 0x567, 0x89ab))) ==
        "b.a.9.8.7.6.5.0.4.0.0.0.3.0.0.0.2.0.0.0.1.0.0.0.0.0.0.0.1.2.3.4.ip6.arpa");
  CHECK(reverse_of(IpAddress(kIpv6Loopback)).size() == 72);
  // an IPv4-mapped address is its IPv4 address's name; an IPv4-compatible one (::a.b.c.d) is not mapped
  CHECK(reverse_of(IpAddress(Ipv6Address::make(0, 0, 0, 0, 0, 0xFFFF, 0xC000, 0x0205))) == "5.2.0.192.in-addr.arpa");
  CHECK(reverse_of(IpAddress(Ipv6Address::make(0, 0, 0, 0, 0, 0, 0xC000, 0x0205))).ends_with("ip6.arpa"));
  CHECK(unmapped_address(IpAddress(Ipv6Address::make(0, 0, 0, 0, 0, 0xFFFF, 0x0A00, 1))) == v4(10, 0, 0, 1));
  // a buffer too small for the name and its zero
  char small[22];
  CHECK(reverse_lookup_name(v4(192, 0, 2, 5), ArrayView<char>(small)) == 0);
  char exact[23];
  CHECK(reverse_lookup_name(v4(192, 0, 2, 5), ArrayView<char>(exact)) == 22 && exact[22] == 0);
  char six[72];
  CHECK(reverse_lookup_name(IpAddress(kIpv6Loopback), ArrayView<char>(six)) == 0);
  // host names
  CHECK(dns::is_host_name("host.example.") && dns::is_host_name("a_b-c.example") && dns::is_host_name("x"));
  CHECK(!dns::is_host_name("") && !dns::is_host_name(".") && !dns::is_host_name("a..b") && !dns::is_host_name(".a") && !dns::is_host_name("a b"));
  CHECK(!dns::is_host_name("a\x01" "b") && !dns::is_host_name("caf\xc3\xa9"));
}

// ---------------------------------------------------------------- messages

// A DNS message, written field by field.
struct Message {
  std::vector<uint8_t> b;
  void u8(uint8_t v) { b.push_back(v); }
  void u16(uint16_t v) { b.push_back(uint8_t(v >> 8)), b.push_back(uint8_t(v)); }
  void u32(uint32_t v) { u16(uint16_t(v >> 16)), u16(uint16_t(v)); }
  // labels of a dotted name, then a pointer to `pointer` (if not 0) or the root
  void name(const std::string& dotted, uint16_t pointer = 0) {
    size_t at = 0;
    while (at < dotted.size()) {
      size_t dot = dotted.find('.', at);
      if (dot == std::string::npos) dot = dotted.size();
      u8(uint8_t(dot - at));
      b.insert(b.end(), dotted.begin() + long(at), dotted.begin() + long(dot));
      at = dot + 1;
    }
    if (pointer) u16(uint16_t(0xC000 | pointer));
    else u8(0);
  }
  size_t size() const { return b.size(); }
  void set16(size_t at, uint16_t v) { b[at] = uint8_t(v >> 8), b[at + 1] = uint8_t(v); }
};

// The header and the question (`qname`, PTR, IN). The question's name starts at offset 12.
static Message start_answer(uint16_t id, const std::string& qname, uint16_t answers, uint16_t flags = 0x8180, uint16_t type = dns::kTypePtr) {
  Message m;
  m.u16(id), m.u16(flags), m.u16(1), m.u16(answers), m.u16(0), m.u16(0);
  m.name(qname);
  m.u16(type), m.u16(dns::kClassIn);
  return m;
}
// A record: owner (a pointer), type, IN, ttl, then the data written by `data` (its length filled in).
static void record(Message& m, uint16_t owner_pointer, uint16_t type, uint32_t ttl, const std::function<void(Message&)>& data) {
  m.u16(uint16_t(0xC000 | owner_pointer)), m.u16(type), m.u16(dns::kClassIn), m.u32(ttl);
  const size_t length_at = m.size();
  m.u16(0);
  data(m);
  m.set16(length_at, uint16_t(m.size() - length_at - 2));
}

static dns::ParseResult parse(const Message& m, uint16_t id, const std::string& name, dns::Answer* answer, uint16_t type = dns::kTypePtr) {
  return dns::parse_response(ConstByteView(m.b.data(), m.b.size()), id, StringView(name.data(), name.size()), answer, type);
}

static void test_messages() {
  const std::string q = "5.2.0.192.in-addr.arpa";
  dns::Answer a{};
  // one PTR record, its owner a pointer to the question
  {
    Message m = start_answer(0x1234, q, 1);
    record(m, 12, dns::kTypePtr, 300, [](Message& r) { r.name("www.example.com"); });
    CHECK(parse(m, 0x1234, q, &a) == dns::ParseResult::Answer && std::string(a.host) == "www.example.com" && a.ttl == 300);
    CHECK(parse(m, 0x1235, q, &a) == dns::ParseResult::Invalid);                 // another ID
    CHECK(parse(m, 0x1234, "6.2.0.192.in-addr.arpa", &a) == dns::ParseResult::Invalid);   // another question
    CHECK(parse(m, 0x1234, q, &a, dns::kTypeA) == dns::ParseResult::Invalid);    // another type
    CHECK(parse(m, 0x1234, "5.2.0.192.IN-ADDR.ARPA.", &a) == dns::ParseResult::Answer);   // (any case, a trailing dot)
  }
  // two PTR records, the second's target compressed against the first's: the first is the answer
  {
    Message m = start_answer(7, q, 2);
    const uint16_t first_target = uint16_t(m.size() + 12);
    record(m, 12, dns::kTypePtr, 60, [](Message& r) { r.name("mail.example.com"); });
    record(m, 12, dns::kTypePtr, 60, [&](Message& r) { r.name("smtp", uint16_t(first_target + 5)); });   // "smtp" + "example.com"
    CHECK(parse(m, 7, q, &a) == dns::ParseResult::Answer && std::string(a.host) == "mail.example.com");
  }
  // RFC 2317: the name is a CNAME into the classless zone "0/26.2.0.192.in-addr.arpa", whose PTR follows; the smaller TTL counts
  {
    Message m = start_answer(9, q, 2);
    const uint16_t cname_target = uint16_t(m.size() + 12);
    record(m, 12, dns::kTypeCname, 3600, [](Message& r) { r.name("5.0/26", 14); });   // 14: "2.0.192.in-addr.arpa" inside the question
    record(m, cname_target, dns::kTypePtr, 120, [](Message& r) { r.name("host.customer.example"); });
    CHECK(parse(m, 9, q, &a) == dns::ParseResult::Answer && std::string(a.host) == "host.customer.example" && a.ttl == 120);
  }
  // a CNAME to a name whose PTR is not in the answer: no record
  {
    Message m = start_answer(10, q, 1);
    record(m, 12, dns::kTypeCname, 3600, [](Message& r) { r.name("5.0/26", 14); });
    CHECK(parse(m, 10, q, &a) == dns::ParseResult::NoAddress);
  }
  // a PTR record of another owner is not the answer
  {
    Message m = start_answer(11, q, 1);
    record(m, 14, dns::kTypePtr, 60, [](Message& r) { r.name("wrong.example"); });
    CHECK(parse(m, 11, q, &a) == dns::ParseResult::NoAddress);
  }
  // targets that are no host name are passed over; a good one after them is taken
  {
    Message m = start_answer(12, q, 3);
    record(m, 12, dns::kTypePtr, 60, [](Message& r) { r.name("bad host.example"); });
    record(m, 12, dns::kTypePtr, 60, [](Message& r) { r.u8(3), r.u8('a'), r.u8('.'), r.u8('b'), r.name("example"); });   // a label holding a dot
    record(m, 12, dns::kTypePtr, 60, [](Message& r) { r.name("good.example"); });
    CHECK(parse(m, 12, q, &a) == dns::ParseResult::Answer && std::string(a.host) == "good.example");
    Message only_bad = start_answer(13, q, 1);
    record(only_bad, 12, dns::kTypePtr, 60, [](Message& r) { r.u8(0); });   // the root: no host
    CHECK(parse(only_bad, 13, q, &a) == dns::ParseResult::NoAddress);
  }
  // NXDOMAIN, NODATA, SERVFAIL, truncated
  CHECK(parse(start_answer(14, q, 0, 0x8183), 14, q, &a) == dns::ParseResult::NoSuchName);
  CHECK(parse(start_answer(15, q, 0, 0x8180), 15, q, &a) == dns::ParseResult::NoAddress);
  CHECK(parse(start_answer(16, q, 0, 0x8182), 16, q, &a) == dns::ParseResult::ServerError);
  CHECK(parse(start_answer(17, q, 0, 0x8380), 17, q, &a) == dns::ParseResult::Truncated);
  // malformed: a pointer loop in the target, a target running past its record, a record running past the message
  {
    Message m = start_answer(18, q, 1);
    const uint16_t here = uint16_t(m.size() + 12);
    record(m, 12, dns::kTypePtr, 60, [&](Message& r) { r.u16(uint16_t(0xC000 | here)); });
    CHECK(parse(m, 18, q, &a) == dns::ParseResult::Invalid);
    Message past = start_answer(19, q, 1);
    record(past, 12, dns::kTypePtr, 60, [](Message& r) { r.name("long.example"); });
    past.set16(past.size() - 14 - 2, 5);   // rdlength 5: the name goes on past it
    past.u16(0);                          // (so that the record's end still lies inside the message)
    CHECK(parse(past, 19, q, &a) != dns::ParseResult::Answer);
    Message cut = start_answer(20, q, 1);
    record(cut, 12, dns::kTypePtr, 60, [](Message& r) { r.name("x.example"); });
    cut.set16(cut.size() - 11 - 2, 200);
    CHECK(parse(cut, 20, q, &a) == dns::ParseResult::Invalid);
  }
  // IPv6: the 72-character question, compressed owner
  {
    const std::string q6 = reverse_of(IpAddress(Ipv6Address::make(0x2001, 0xdb8, 0, 0, 0, 0, 0, 1)));
    Message m = start_answer(21, q6, 1);
    record(m, 12, dns::kTypePtr, 30, [](Message& r) { r.name("v6host.example.net"); });
    CHECK(parse(m, 21, q6, &a) == dns::ParseResult::Answer && std::string(a.host) == "v6host.example.net");
  }
}

// Every truncation and thousands of bit flips of a PTR answer with compression and a CNAME: nothing reads outside the message (ASan), and whatever is
// taken as an answer is a host name.
static void test_damage() {
  const std::string q = "5.2.0.192.in-addr.arpa";
  Message m = start_answer(0x4242, q, 2);
  const uint16_t cname_target = uint16_t(m.size() + 12);
  record(m, 12, dns::kTypeCname, 3600, [](Message& r) { r.name("5.0/26", 14); });
  const uint16_t ptr_target = uint16_t(m.size() + 12);
  record(m, cname_target, dns::kTypePtr, 120, [](Message& r) { r.name("host.customer.example"); });
  record(m, 12, dns::kTypePtr, 1, [&](Message& r) { r.name("alias", uint16_t(ptr_target + 5)); });   // (a third record past the count)
  dns::Answer a{};
  CHECK(parse(m, 0x4242, q, &a) == dns::ParseResult::Answer && std::string(a.host) == "host.customer.example");
  for (size_t cut = 0; cut < m.size(); ++cut) {
    Message t;
    t.b.assign(m.b.begin(), m.b.begin() + long(cut));
    dns::Answer x{};
    const dns::ParseResult r = parse(t, 0x4242, q, &x);
    CHECK(r != dns::ParseResult::Answer || (cut >= 12 && dns::is_host_name(StringView(x.host))));
  }
  int answers = 0;
  for (int i = 0; i < 20000; ++i) {
    Message t = m;
    for (int k = 0, flips = 1 + int(rnd() % 4); k < flips; ++k) t.b[rnd() % t.size()] ^= uint8_t(1u << (rnd() % 8));
    dns::Answer x{};
    if (parse(t, 0x4242, q, &x) == dns::ParseResult::Answer) {
      ++answers;
      CHECK(dns::is_host_name(StringView(x.host)));
    }
  }
  CHECK(answers > 0);
}

// ---------------------------------------------------------------- the resolver on a LAN

// A DNS server on stack B: answers PTR questions from `records` (name -> host; "=cname:<target>" for a CNAME then the target's PTR),
// NXDOMAIN for names in `missing`, NODATA for names in `empty`, SERVFAIL for names in `broken`, else nothing at all.
struct PtrServer {
  SharedPointer<IUdpSocket> udp;
  std::map<std::string, std::string> records;
  std::map<std::string, int> asked;
  std::vector<std::string> missing, empty, broken;
  uint32_t ttl = 60;
  std::mutex lock;   // (the threads test reads `asked`)
  void start(NetworkStack& b) {
    udp = b.udp_open(53);
    CHECK(udp);
  }
  static bool has(const std::vector<std::string>& list, const std::string& name) {
    for (const std::string& s : list)
      if (s == name) return true;
    return false;
  }
  void poll() {
    uint8_t in[512];
    IpAddress from;
    uint16_t port = 0;
    uint32_t n = 0;
    while (udp->receive_from_ip(ByteView(in, sizeof in), &from, &port, &n)) {
      if (n < 17 || n > sizeof in) continue;
      std::string name;
      size_t o = 12;
      while (o < n && in[o]) {
        if (!name.empty()) name += '.';
        name.append(reinterpret_cast<const char*>(&in[o + 1]), in[o]);
        o += in[o] + 1u;
      }
      if (o + 5 > n) continue;
      const uint16_t type = uint16_t(in[o + 1] << 8 | in[o + 2]);
      const uint16_t id = uint16_t(in[0] << 8 | in[1]);
      {
        std::lock_guard<std::mutex> g(lock);
        ++asked[name];
      }
      if (type != dns::kTypePtr) continue;
      Message m;
      if (has(missing, name)) m = start_answer(id, name, 0, 0x8183);
      else if (has(empty, name)) m = start_answer(id, name, 0, 0x8180);
      else if (has(broken, name)) m = start_answer(id, name, 0, 0x8182);
      else {
        auto it = records.find(name);
        if (it == records.end()) continue;   // silence
        if (it->second.rfind("=cname:", 0) == 0) {
          const std::string target = it->second.substr(7);
          m = start_answer(id, name, 2);
          const uint16_t at = uint16_t(m.size() + 12);
          record(m, 12, dns::kTypeCname, ttl, [&](Message& r) { r.name(target); });
          record(m, at, dns::kTypePtr, ttl, [&](Message& r) { r.name(records[target]); });
        } else {
          m = start_answer(id, name, 1);
          record(m, 12, dns::kTypePtr, ttl, [&](Message& r) { r.name(it->second); });
        }
      }
      (void)udp->send_to_ip(from, port, ConstByteView(m.b.data(), m.b.size()));
    }
  }
  int count(const std::string& name) {
    std::lock_guard<std::mutex> g(lock);
    return asked[name];
  }
};

static std::string host_of(const SharedPointer<IDnsQuery>& q) {
  char name[256];
  const uint32_t n = q->host_name(ArrayView<char>(name));
  return std::string(name, n);
}

static void test_resolver() {
  Lan lan;
  lan.configure_static();
  IpConfiguration c = lan.a.configuration();
  c.dns = Ipv4Address::make(10, 0, 0, 2);
  lan.a.configure(c);
  PtrServer server;
  server.start(lan.b);
  const IpAddress six = IpAddress(Ipv6Address::make(0x2001, 0xdb8, 0, 0, 0, 0, 0, 0x42));
  server.records["5.2.0.192.in-addr.arpa"] = "=cname:5.0/26.2.0.192.in-addr.arpa";
  server.records["5.0/26.2.0.192.in-addr.arpa"] = "web.customer.example";
  server.records["9.0.0.10.in-addr.arpa"] = "printer.lan.example";
  server.records[reverse_of(six)] = "v6.lan.example";
  server.missing.push_back("1.1.1.10.in-addr.arpa");
  server.empty.push_back("2.2.2.10.in-addr.arpa");
  server.broken.push_back("3.3.3.10.in-addr.arpa");
  DnsResolver& resolver = lan.a.dns_resolver();
  auto wait = [&](SharedPointer<IDnsQuery>& q, int max_ms) {
    for (int ms = 0; q->status() == DnsStatus::Pending && ms < max_ms; ++ms) {
      lan.step();
      server.poll();
    }
  };

  SharedPointer<IDnsQuery> q = resolver.query_ptr(v4(10, 0, 0, 9));
  CHECK(q);
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::Resolved && host_of(q) == "printer.lan.example" && q->ttl_seconds() == 60);
  CHECK(q->address() == kAnyAddress);
  // too small a buffer for the name: 0
  char tiny[8];
  CHECK(q->host_name(ArrayView<char>(tiny)) == 0);
  // the classless delegation's CNAME
  q = resolver.query_ptr(v4(192, 0, 2, 5));
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::Resolved && host_of(q) == "web.customer.example");
  // IPv6, and an IPv4-mapped address that is the IPv4 one's (answered from the cache: the server is not asked again)
  q = resolver.query_ptr(six);
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::Resolved && host_of(q) == "v6.lan.example");
  q = resolver.query_ptr(IpAddress(Ipv6Address::make(0, 0, 0, 0, 0, 0xFFFF, 0x0A00, 0x0009)));
  CHECK(q->status() == DnsStatus::Resolved && host_of(q) == "printer.lan.example" && server.count("9.0.0.10.in-addr.arpa") == 1);
  // the cache: until the TTL runs out (60 s), then asked again
  lan.clock.us += 30ull * 1000 * 1000;
  q = resolver.query_ptr(v4(10, 0, 0, 9));
  CHECK(q->status() == DnsStatus::Resolved && host_of(q) == "printer.lan.example" && q->ttl_seconds() <= 30 && server.count("9.0.0.10.in-addr.arpa") == 1);
  lan.clock.us += 31ull * 1000 * 1000;
  q = resolver.query_ptr(v4(10, 0, 0, 9));
  CHECK(q->status() == DnsStatus::Pending);
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::Resolved && server.count("9.0.0.10.in-addr.arpa") == 2);
  // a forward query of the reverse name is another record type: not answered from the PTR cache
  SharedPointer<IDnsQuery> forward = resolver.query("9.0.0.10.in-addr.arpa");
  CHECK(forward && forward->status() == DnsStatus::Pending && forward->host_name(ArrayView<char>(tiny)) == 0);
  // NXDOMAIN and NODATA (cached as such), SERVFAIL (not cached)
  q = resolver.query_ptr(v4(10, 1, 1, 1));
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::NotFound && q->no_such_name() && host_of(q).empty());
  q = resolver.query_ptr(v4(10, 1, 1, 1));
  CHECK(q->status() == DnsStatus::NotFound && q->no_such_name() && server.count("1.1.1.10.in-addr.arpa") == 1);
  q = resolver.query_ptr(v4(10, 2, 2, 2));
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::NotFound && !q->no_such_name());
  q = resolver.query_ptr(v4(10, 2, 2, 2));
  CHECK(q->status() == DnsStatus::NotFound && !q->no_such_name() && server.count("2.2.2.10.in-addr.arpa") == 1);
  q = resolver.query_ptr(v4(10, 3, 3, 3));
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::Failed && !q->no_such_name());
  // no answer at all: three tries, then Failed
  q = resolver.query_ptr(v4(10, 4, 4, 4));
  wait(q, 20000);
  CHECK(q->status() == DnsStatus::Failed && server.count("4.4.4.10.in-addr.arpa") == 3);
  // a TTL of 0: answered, not cached
  server.ttl = 0;
  server.records["8.0.0.10.in-addr.arpa"] = "nocache.lan.example";
  q = resolver.query_ptr(v4(10, 0, 0, 8));
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::Resolved && host_of(q) == "nocache.lan.example");
  q = resolver.query_ptr(v4(10, 0, 0, 8));
  CHECK(q->status() == DnsStatus::Pending);
  wait(q, 5000);
  CHECK(server.count("8.0.0.10.in-addr.arpa") == 2);
  server.ttl = 60;
}

// Split DNS: a VPN's rule for a reverse zone sends the PTR questions under it to its servers, the rest to the configuration's server.
static void test_split() {
  Lan lan;
  lan.configure_static();
  IpConfiguration c = lan.a.configuration();
  c.dns = Ipv4Address::make(10, 0, 0, 9);   // (nobody there)
  lan.a.configure(c);
  PtrServer server;
  server.start(lan.b);
  server.records["7.1.16.172.in-addr.arpa"] = "intranet.corp.example";
  server.records["7.1.17.172.in-addr.arpa"] = "elsewhere.example";
  DnsResolver& resolver = lan.a.dns_resolver();
  DnsServerRules rules;
  const IpAddress corp[] = {v4(10, 0, 0, 2)};
  CHECK(rules.add("16.172.in-addr.arpa", ArrayView<const IpAddress>(corp, 1)));
  CHECK(resolver.set_domain_servers(rules));
  CHECK(resolver.has_domain_server(StringView(reverse_of(v4(172, 16, 1, 7)).c_str())) && !resolver.has_domain_server("7.1.17.172.in-addr.arpa"));
  auto wait = [&](SharedPointer<IDnsQuery>& q, int max_ms) {
    for (int ms = 0; q->status() == DnsStatus::Pending && ms < max_ms; ++ms) {
      lan.step();
      server.poll();
    }
  };
  SharedPointer<IDnsQuery> q = resolver.query_ptr(v4(172, 16, 1, 7));
  wait(q, 5000);
  CHECK(q->status() == DnsStatus::Resolved && host_of(q) == "intranet.corp.example");
  q = resolver.query_ptr(v4(172, 17, 1, 7));
  wait(q, 20000);
  CHECK(q->status() == DnsStatus::Failed && server.count("7.1.17.172.in-addr.arpa") == 0);
  // the rules gone: the cached answer goes with them
  CHECK(resolver.set_domain_servers(DnsServerRules{}));
  q = resolver.query_ptr(v4(172, 16, 1, 7));
  CHECK(q->status() == DnsStatus::Pending);
}

// ---------------------------------------------------------------- threads

// Four threads look up addresses (each its own and shared ones, repeatedly, so that cached and fresh lookups mix) while a fifth drives the LAN
// and the server, holding the stacks' locks as the network's service thread does.
static void test_threads() {
  Lan lan;
  lan.configure_static();
  IpConfiguration c = lan.a.configuration();
  c.dns = Ipv4Address::make(10, 0, 0, 2);
  lan.a.configure(c);
  PtrServer server;
  server.start(lan.b);
  for (int i = 1; i <= 40; ++i) server.records[std::to_string(i) + ".0.20.10.in-addr.arpa"] = "host" + std::to_string(i) + ".example";
  DnsResolver& resolver = lan.a.dns_resolver();
  std::atomic<bool> stop{false};
  std::atomic<int> resolved{0}, wrong{0};
  std::thread driver([&] {
    while (!stop.load(std::memory_order_acquire)) {
      kernel::ScopedRecursiveMutex ga(lan.a.mutex());
      kernel::ScopedRecursiveMutex gb(lan.b.mutex());
      lan.step();
      server.poll();
    }
  });
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&, t] {
      for (int round = 0; round < 3; ++round) {
        for (int i = 1 + t; i <= 40; i += 2) {
          SharedPointer<IDnsQuery> q = resolver.query_ptr(v4(10, 20, 0, uint8_t(i)));
          if (!q) {
            ++wrong;
            continue;
          }
          for (int spin = 0; q->status() == DnsStatus::Pending && spin < 2000000; ++spin) std::this_thread::yield();
          if (q->status() == DnsStatus::Resolved && host_of(q) == "host" + std::to_string(i) + ".example") ++resolved;
          else ++wrong;
          if (round == 2 && t == 0) resolver.clear_cache();   // (while the others read)
          (void)resolver.cache_size();
          // (the test allocator is not thread-safe, unlike the kernel's: the last reference, which frees the query, is dropped under the stack's lock)
          kernel::ScopedRecursiveMutex guard(lan.a.mutex());
          q.reset();
        }
      }
    });
  }
  for (std::thread& r : readers) r.join();
  stop.store(true, std::memory_order_release);
  driver.join();
  std::printf("threads: %d resolved, %d wrong\n", resolved.load(), wrong.load());
  CHECK(wrong == 0 && resolved == 3 * (20 + 20 + 19 + 19));   // (three rounds of each thread's addresses)
}

int main() {
  test_names();
  test_messages();
  test_damage();
  test_resolver();
  test_split();
  test_threads();
  if (g_failures) {
    std::fprintf(stderr, "DnsPtrTest: %d failures\n", g_failures.load());
    return 1;
  }
  std::printf("DnsPtrTest: all passed\n");
  return 0;
}
