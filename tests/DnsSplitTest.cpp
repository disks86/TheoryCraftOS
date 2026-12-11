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

// Split DNS by domain (Network/Dns/DnsServerRules.hpp, DnsResolver::set_domain_servers): the rules' table (longest domain wins, names
// checked, truncated and bit-flipped domains), the resolver sending each name to its rule's servers over a two-stack LAN (one after
// another per attempt, an answer from any taken, the configuration's server for the rest, the cache dropped when the rules change), and
// readers on several threads while a writer keeps replacing the rules (built with the address sanitizer and with ThreadSanitizer). Also
// SRV records (RFC 2782): parsing real-shaped, truncated and bit-flipped answers, the resolver's query_srv() and its order, and
// IServerNetwork's lookup_service() and udp_exchange() against a DNS server and a UDP peer on the other stack.
#include <atomic>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "Network/Dns/DnsMessage.hpp"
#include "Network/Dns/DnsServerRules.hpp"
#include "Network/ServerNetwork.hpp"
#include "Utility/ByteBuffer.hpp"
#include "NetworkHarness.hpp"

using namespace network;

static int g_failures = 0;
#define CHECK(c)                                                                \
  do {                                                                          \
    if (!(c)) {                                                                 \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #c);       \
      ++g_failures;                                                             \
    }                                                                           \
  } while (0)

static IpAddress v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { return IpAddress(Ipv4Address::make(a, b, c, d)); }
static std::string str(StringView s) { return std::string(s.data(), s.size()); }
static uint32_t g_seed = 0x1234567;
static uint32_t rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 17;
  g_seed ^= g_seed << 5;
  return g_seed;
}

// ---------------------------------------------------------------- the table

static void test_rules() {
  DnsServerRules r;
  const IpAddress corp[] = {v4(10, 0, 0, 1), v4(10, 0, 0, 2)}, lab[] = {v4(10, 1, 0, 1)}, none[] = {IpAddress()};
  CHECK(r.add("corp.example", ArrayView<const IpAddress>(corp, 2)));
  CHECK(r.add("*.Lab.Corp.Example.", ArrayView<const IpAddress>(lab, 1)));
  CHECK(r.count == 2 && str(r.rules[1].domain_view()) == "lab.corp.example");
  // the longest domain decides; a name that only ends the same way is not under it
  const DnsServerRules::Rule* m = r.match("a.lab.corp.example");
  CHECK(m && m->server_count == 1 && m->servers[0] == lab[0]);
  m = r.match("WWW.corp.example.");
  CHECK(m && m->server_count == 2 && m->servers[1] == corp[1]);
  CHECK(r.match("corp.example") == &r.rules[0] && r.match("lab.corp.example") == &r.rules[1]);
  CHECK(!r.match("xcorp.example") && !r.match("example") && !r.match("") && !r.match("corp.example.org"));
  // the same domain again: its servers merged, no new rule
  const IpAddress more[] = {v4(10, 0, 0, 2), v4(10, 0, 0, 3), v4(10, 0, 0, 4), v4(10, 0, 0, 5)};
  CHECK(r.add(".corp.example", ArrayView<const IpAddress>(more, 4)) && r.count == 2 && r.rules[0].server_count == DnsServerRules::kMaxServers);
  // refused: no server, not a name
  CHECK(!r.add("other.example", ArrayView<const IpAddress>(none, 1)) && !r.add("other.example", ArrayView<const IpAddress>()));
  const std::string long_label = std::string(64, 'x') + ".example";
  for (const char* bad : {"", ".", "*.", "a..b", "a b.example", long_label.c_str()}) CHECK(!r.add(bad, ArrayView<const IpAddress>(lab, 1)));
  CHECK(r.count == 2);
  // full
  DnsServerRules f;
  for (uint32_t i = 0; i < DnsServerRules::kMaxRules; ++i) CHECK(f.add(("d" + std::to_string(i) + ".example").c_str(), ArrayView<const IpAddress>(lab, 1)));
  CHECK(!f.add("one-more.example", ArrayView<const IpAddress>(lab, 1)) && f.count == DnsServerRules::kMaxRules);
  CHECK(f.match("x.d31.example") == &f.rules[31]);
  // the 253-character limit of a name
  std::string longest;
  while (longest.size() < 250) longest += "abcdefghi.";
  longest += "ab";   // 252
  CHECK(DnsServerRules().add(longest.c_str(), ArrayView<const IpAddress>(lab, 1)));
  CHECK(!DnsServerRules().add((longest + "cd").c_str(), ArrayView<const IpAddress>(lab, 1)));
  // name_under
  CHECK(dns_name_under("a.b.example", ".b.example") && dns_name_under("B.EXAMPLE.", "b.example") && !dns_name_under("ab.example", "b.example"));
  CHECK(!dns_name_under("b.example", "") && !dns_name_under("example", "b.example"));
  // truncated and bit-flipped domains: whatever is taken is a valid lower-case name, and every name under it matches it
  const std::string good = "Build.Lab.Corp.Example";
  for (size_t cut = 0; cut <= good.size(); ++cut) {
    DnsServerRules t;
    if (t.add(good.substr(0, cut).c_str(), ArrayView<const IpAddress>(lab, 1))) CHECK(t.match(("x." + good.substr(0, cut)).c_str()) == &t.rules[0]);
  }
  for (int i = 0; i < 5000; ++i) {
    std::string s = good;
    for (int k = 0, flips = 1 + int(rnd() % 3); k < flips; ++k) s[rnd() % s.size()] ^= static_cast<char>(1u << (rnd() % 8));
    DnsServerRules t;
    if (!t.add(StringView(s.data(), s.size()), ArrayView<const IpAddress>(lab, 1))) continue;
    CHECK(t.count == 1 && t.rules[0].domain_length > 0 && t.rules[0].domain_length < DnsServerRules::kMaxDomainBytes);
    const std::string d = str(t.rules[0].domain_view());
    for (char c : d) CHECK(!(c >= 'A' && c <= 'Z') && c != ' ');
    CHECK(t.match(("host." + d).c_str()) == &t.rules[0] && t.match(d.c_str()) == &t.rules[0]);
  }
}

// ---------------------------------------------------------------- the resolver on a LAN

// A DNS server on stack B: answers A questions with 10.9.<names asked>.<length of the name>, counts the names it was asked.
struct SplitDnsServer {
  SharedPointer<IUdpSocket> udp;
  std::map<std::string, int> asked;
  void start(NetworkStack& b) {
    udp = b.udp_open(53);
    CHECK(udp);
  }
  void poll() {
    uint8_t q[512];
    IpAddress from;
    uint16_t port = 0;
    uint32_t n = 0;
    while (udp->receive_from_ip(ByteView(q, sizeof q), &from, &port, &n)) {
      if (n < 17 || n > sizeof q) continue;
      std::string name;
      size_t o = 12;
      while (o < n && q[o]) {
        if (!name.empty()) name += '.';
        name.append(reinterpret_cast<const char*>(&q[o + 1]), q[o]);
        o += q[o] + 1u;
      }
      const size_t qend = o + 5;
      if (qend > n) continue;
      ++asked[name];
      std::vector<uint8_t> r(q, q + qend);
      r[2] = 0x81, r[3] = 0x80, r[7] = 1;
      r[6] = r[8] = r[9] = r[10] = r[11] = 0;
      const uint8_t rr[] = {0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 10, 9, static_cast<uint8_t>(asked.size()), static_cast<uint8_t>(name.size())};
      r.insert(r.end(), rr, rr + sizeof rr);
      (void)udp->send_to_ip(from, port, ConstByteView(r.data(), r.size()));
    }
  }
};

static void test_resolver() {
  Lan lan;
  lan.configure_static();
  // The configuration's server (10.0.0.9) does not exist; the rules name the real one (10.0.0.2), one behind a server that does not
  // exist either (10.0.0.7, asked first).
  IpConfiguration c = lan.a.configuration();
  c.dns = Ipv4Address::make(10, 0, 0, 9);
  lan.a.configure(c);
  SplitDnsServer server;
  server.start(lan.b);
  DnsResolver& resolver = lan.a.dns_resolver();
  DnsServerRules rules;
  const IpAddress lab[] = {v4(10, 0, 0, 7), v4(10, 0, 0, 2)}, deep[] = {v4(10, 0, 0, 2)};
  CHECK(rules.add("lab.example", ArrayView<const IpAddress>(lab, 2)) && rules.add("deep.lab.example", ArrayView<const IpAddress>(deep, 1)));
  CHECK(resolver.set_domain_servers(rules) && resolver.domain_server_rules() == 2);
  CHECK(resolver.has_domain_server("a.deep.lab.example") && resolver.has_domain_server("LAB.example") && !resolver.has_domain_server("example.com"));

  // (steps until the query is done; returns how long that took on the stack's clock, in milliseconds)
  auto wait = [&](SharedPointer<IDnsQuery>& q, int max_ms) {
    const uint64_t start = lan.clock.us;
    for (int ms = 0; q->status() == DnsStatus::Pending && ms < max_ms; ++ms) {
      lan.step();
      server.poll();
    }
    return int((lan.clock.us - start) / 1000);
  };
  // the longest rule: its one server, at once
  SharedPointer<IDnsQuery> q = resolver.query("x.deep.lab.example");
  CHECK(q);
  int took = wait(q, 10000);
  CHECK(q->status() == DnsStatus::Resolved && took < 500 && q->address() == Ipv4Address::make(10, 9, 1, 18));
  // the shorter one: the first server does not answer, the second is asked a second later
  q = resolver.query("y.lab.example");
  took = wait(q, 10000);
  CHECK(q->status() == DnsStatus::Resolved && took >= 900 && took < 2500 && server.asked["y.lab.example"] == 1);
  // a name no rule covers goes to the configuration's server, which is not there: nothing reaches the rules' server
  q = resolver.query("www.example.com");
  took = wait(q, 20000);
  CHECK(q->status() == DnsStatus::Failed && server.asked.count("www.example.com") == 0);
  // cached under the rules; a change of rules drops the cache: the same name now goes to the configuration's (absent) server
  q = resolver.query("X.Deep.Lab.Example");
  CHECK(q->status() == DnsStatus::Resolved && server.asked["x.deep.lab.example"] == 1);
  CHECK(resolver.set_domain_servers(DnsServerRules{}) && resolver.domain_server_rules() == 0 && !resolver.has_domain_server("x.deep.lab.example"));
  q = resolver.query("x.deep.lab.example");
  CHECK(q->status() == DnsStatus::Pending);
  took = wait(q, 20000);
  CHECK(q->status() == DnsStatus::Failed && server.asked["x.deep.lab.example"] == 1);
  // an answer to a query asked under the old rules, arriving after they changed, is not cached
  CHECK(resolver.set_domain_servers(rules));
  q = resolver.query("late.deep.lab.example");
  CHECK(resolver.set_domain_servers(DnsServerRules{}));
  took = wait(q, 10000);
  CHECK(q->status() == DnsStatus::Resolved && resolver.cache_size() == 0);
}

// ---------------------------------------------------------------- SRV records (RFC 2782) and the one-shot UDP exchange

// Builds DNS messages the way servers lay them out: names written as labels, optionally ending in a compression pointer.
struct DnsWriter {
  std::vector<uint8_t> m;
  void u8(uint8_t v) { m.push_back(v); }
  void u16(uint16_t v) { m.push_back(uint8_t(v >> 8)); m.push_back(uint8_t(v)); }
  void u32(uint32_t v) { u16(uint16_t(v >> 16)); u16(uint16_t(v)); }
  // `labels` dotted ("" for none), then a pointer to `pointer` (0: end with the root label instead).
  void name(const std::string& labels, uint16_t pointer = 0) {
    size_t s = 0;
    while (s < labels.size()) {
      size_t e = labels.find('.', s);
      if (e == std::string::npos) e = labels.size();
      u8(uint8_t(e - s));
      m.insert(m.end(), labels.begin() + long(s), labels.begin() + long(e));
      s = e + 1;
    }
    if (pointer) u16(uint16_t(0xC000 | pointer));
    else u8(0);
  }
  void header(uint16_t id, uint16_t flags, uint16_t answers) {
    u16(id); u16(flags); u16(1); u16(answers); u16(0); u16(0);
  }
  // A record's fixed part; returns the offset of its RDLENGTH, patched by end_rdata().
  size_t record(uint16_t owner_pointer, const std::string& owner, uint16_t type, uint32_t ttl) {
    if (owner_pointer) u16(uint16_t(0xC000 | owner_pointer));
    else name(owner);
    u16(type); u16(1); u32(ttl);
    const size_t at = m.size();
    u16(0);
    return at;
  }
  void end_rdata(size_t at) {
    const size_t n = m.size() - at - 2;
    m[at] = uint8_t(n >> 8);
    m[at + 1] = uint8_t(n);
  }
  void srv(uint16_t owner_pointer, uint32_t ttl, uint16_t priority, uint16_t weight, uint16_t port, const std::string& target, uint16_t pointer = 0) {
    const size_t at = record(owner_pointer, "", dns::kTypeSrv, ttl);
    u16(priority); u16(weight); u16(port);
    name(target, pointer);
    end_rdata(at);
  }
};

// The question "_kerberos._tcp.corp.example" sits at offset 12: "_tcp.corp.example" at 22, "corp.example" at 27.
constexpr uint16_t kCorp = 27;

// A real-shaped answer: SRV records of the alias the name points to (the CNAME last, after them), compressed targets, an A record and an
// SRV record of some other name mixed in.
static std::vector<uint8_t> srv_answer(uint16_t id, const std::string& qname = "_kerberos._tcp.corp.example") {
  DnsWriter w;
  w.header(id, 0x8180, 6);
  w.name(qname);
  w.u16(dns::kTypeSrv); w.u16(1);
  // the alias "_kerberos.dc.corp.example" is spelled out as the owner of the first record (an A record, ignored); the SRV owners and
  // the CNAME at the end point at it
  const uint16_t alias = uint16_t(w.m.size());
  w.name("_kerberos.dc", kCorp);                 // owner "_kerberos.dc.corp.example"
  w.u16(dns::kTypeA); w.u16(1); w.u32(60); w.u16(4); w.u8(10); w.u8(0); w.u8(0); w.u8(9);   // its A record: ignored
  w.srv(alias, 600, 10, 5, 88, "kdc1", kCorp);
  w.srv(alias, 300, 0, 10, 88, "kdc2.corp.example");
  w.srv(alias, 900, 10, 50, 750, "kdc3", kCorp);
  size_t at = w.record(0, "other.example", dns::kTypeSrv, 5);   // another name's record: ignored (and its TTL does not count)
  w.u16(0); w.u16(0); w.u16(1); w.name("x.example");
  w.end_rdata(at);
  at = w.record(12, "", dns::kTypeCname, 120);   // the name asked for is an alias
  w.name("", alias);
  w.end_rdata(at);
  return w.m;
}

static std::vector<uint8_t> simple_reply(uint16_t id, const std::string& qname, uint16_t flags, uint16_t qtype = dns::kTypeSrv) {
  DnsWriter w;
  w.header(id, flags, 0);
  w.name(qname);
  w.u16(qtype); w.u16(1);
  return w.m;
}

static void test_srv_parse() {
  SrvRecord out[8];
  uint32_t count = 99, ttl = 99;
  const char* const qname = "_kerberos._tcp.corp.example";
  const std::vector<uint8_t> good = srv_answer(0x4242);
  const ConstByteView view(good.data(), good.size());
  CHECK(dns::parse_srv_response(view, 0x4242, "_Kerberos._TCP.Corp.Example.", ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Answer);
  CHECK(count == 3 && ttl == 120);
  CHECK(str(out[0].target_view()) == "kdc1.corp.example" && out[0].priority == 10 && out[0].weight == 5 && out[0].port == 88);
  CHECK(str(out[1].target_view()) == "kdc2.corp.example" && out[1].priority == 0 && out[1].weight == 10);
  CHECK(str(out[2].target_view()) == "kdc3.corp.example" && out[2].port == 750 && out[2].weight == 50);
  // records past the room given are dropped
  CHECK(dns::parse_srv_response(view, 0x4242, qname, ArrayView<SrvRecord>(out, 2), &count, &ttl) == dns::ParseResult::Answer && count == 2);
  // not our question
  CHECK(dns::parse_srv_response(view, 0x4243, qname, ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Invalid);
  CHECK(dns::parse_srv_response(view, 0x4242, "_kerberos._udp.corp.example", ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Invalid);
  {
    std::vector<uint8_t> a_question = simple_reply(7, qname, 0x8180, dns::kTypeA);
    CHECK(dns::parse_srv_response(ConstByteView(a_question.data(), a_question.size()), 7, qname, ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Invalid);
  }
  // NXDOMAIN, no records, SERVFAIL, truncated
  for (const auto& [flags, want] : std::vector<std::pair<uint16_t, dns::ParseResult>>{{0x8183, dns::ParseResult::NoSuchName}, {0x8180, dns::ParseResult::NoAddress},
                                                                                       {0x8182, dns::ParseResult::ServerError}, {0x8380, dns::ParseResult::Truncated}}) {
    const std::vector<uint8_t> r = simple_reply(9, qname, flags);
    CHECK(dns::parse_srv_response(ConstByteView(r.data(), r.size()), 9, qname, ArrayView<SrvRecord>(out), &count, &ttl) == want && count == 0);
  }
  // the target ".": the service is not offered here
  {
    DnsWriter w;
    w.header(5, 0x8180, 1);
    w.name(qname);
    w.u16(dns::kTypeSrv); w.u16(1);
    w.srv(12, 3600, 0, 0, 0, "");
    CHECK(dns::parse_srv_response(ConstByteView(w.m.data(), w.m.size()), 5, qname, ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::NoAddress && count == 0);
    // ... while next to a real record it is just skipped
    w.m[7] = 2;
    w.srv(12, 3600, 1, 0, 88, "kdc", kCorp);
    CHECK(dns::parse_srv_response(ConstByteView(w.m.data(), w.m.size()), 5, qname, ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Answer && count == 1 &&
          str(out[0].target_view()) == "kdc.corp.example");
  }
  // a CNAME loop, a record whose RDLENGTH disagrees with its target, an SRV record too short for its fields
  {
    DnsWriter w;
    w.header(6, 0x8180, 1);
    w.name(qname);
    w.u16(dns::kTypeSrv); w.u16(1);
    const size_t at = w.record(12, "", dns::kTypeCname, 60);
    w.name("", 12);
    w.end_rdata(at);
    CHECK(dns::parse_srv_response(ConstByteView(w.m.data(), w.m.size()), 6, qname, ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Invalid);
  }
  {
    DnsWriter w;
    w.header(6, 0x8180, 1);
    w.name(qname);
    w.u16(dns::kTypeSrv); w.u16(1);
    const size_t rdlength = w.m.size() + 10;   // (after the owner pointer, type, class and TTL)
    w.srv(12, 60, 0, 0, 88, "kdc", kCorp);
    w.u8(0);
    w.m[rdlength + 1] += 1;   // RDLENGTH one longer than the record's fields and target (the extra byte is the one just added)
    CHECK(dns::parse_srv_response(ConstByteView(w.m.data(), w.m.size()), 6, qname, ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Invalid);
  }
  {
    DnsWriter w;
    w.header(6, 0x8180, 1);
    w.name(qname);
    w.u16(dns::kTypeSrv); w.u16(1);
    const size_t at = w.record(12, "", dns::kTypeSrv, 60);
    w.u16(1); w.u16(2);
    w.end_rdata(at);
    CHECK(dns::parse_srv_response(ConstByteView(w.m.data(), w.m.size()), 6, qname, ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Invalid);
  }
  // every truncation of the good answer is refused
  for (size_t cut = 0; cut < good.size(); ++cut) {
    std::vector<uint8_t> t(good.begin(), good.begin() + long(cut));   // (a copy of exactly that size, for the address sanitizer)
    CHECK(dns::parse_srv_response(ConstByteView(t.data(), t.size()), 0x4242, qname, ArrayView<SrvRecord>(out), &count, &ttl) == dns::ParseResult::Invalid);
  }
  // random bit flips: no crash, and whatever is taken is well-formed
  int answered = 0;
  for (int i = 0; i < 5000; ++i) {
    std::vector<uint8_t> f = good;
    for (int k = 0, flips = 1 + int(rnd() % 3); k < flips; ++k) f[rnd() % f.size()] ^= uint8_t(1u << (rnd() % 8));
    SrvRecord few[2];
    if (dns::parse_srv_response(ConstByteView(f.data(), f.size()), 0x4242, qname, ArrayView<SrvRecord>(few), &count, &ttl) != dns::ParseResult::Answer) continue;
    ++answered;
    CHECK(count <= 2);
    for (uint32_t r = 0; r < count; ++r) {
      bool terminated = false;
      for (char c : few[r].target) terminated |= c == '\0';
      CHECK(terminated && few[r].target_view().size() > 0 && few[r].target_view().size() <= dns::kMaxTextName);
    }
  }
  CHECK(answered > 0);
}

// A DNS server on stack B for the SRV tests: SRV answers for a few service names, A records for the KDC names.
struct SrvDnsServer {
  SharedPointer<IUdpSocket> udp;
  std::map<std::string, int> asked;
  void start(NetworkStack& b) {
    udp = b.udp_open(53);
    CHECK(udp);
  }
  void poll() {
    uint8_t q[512];
    IpAddress from;
    uint16_t port = 0;
    uint32_t n = 0;
    while (udp->receive_from_ip(ByteView(q, sizeof q), &from, &port, &n)) {
      if (n < 17 || n > sizeof q) continue;
      std::string name;
      size_t o = 12;
      while (o < n && q[o]) {
        if (!name.empty()) name += '.';
        name.append(reinterpret_cast<const char*>(&q[o + 1]), q[o]);
        o += q[o] + 1u;
      }
      if (o + 5 > n) continue;
      const uint16_t id = uint16_t((q[0] << 8) | q[1]), qtype = uint16_t((q[o + 1] << 8) | q[o + 2]);
      ++asked[name];
      std::vector<uint8_t> r;
      if (qtype == dns::kTypeSrv && name == "_kerberos._tcp.corp.example") {
        r = srv_answer(id, name);
      } else if (qtype == dns::kTypeSrv && name == "_many._tcp.corp.example") {
        // twelve records, priority (i * 7) % 4, weight i: the best eight are priority 0 (weights 8, 4, 0), 1 (11, 7, 3) and 2 (10, 6)
        DnsWriter w;
        w.header(id, 0x8180, 12);
        w.name(name);
        w.u16(dns::kTypeSrv); w.u16(1);
        for (int i = 0; i < 12; ++i) w.srv(12, 60, uint16_t((i * 7) % 4), uint16_t(i), uint16_t(1000 + i), "host" + std::to_string(i), 23);   // ("corp.example" in this question)
        r = w.m;
      } else if (qtype == dns::kTypeSrv && name == "_ldap._tcp.corp.example") {
        DnsWriter w;
        w.header(id, 0x8180, 1);
        w.name(name);
        w.u16(dns::kTypeSrv); w.u16(1);
        w.srv(12, 60, 0, 0, 0, "");
        r = w.m;
      } else if (qtype == dns::kTypeA && name == "kdc.corp.example") {
        DnsWriter w;
        w.header(id, 0x8180, 1);
        w.name(name);
        w.u16(dns::kTypeA); w.u16(1);
        const size_t at = w.record(12, "", dns::kTypeA, 60);
        w.u8(10); w.u8(0); w.u8(0); w.u8(2);
        w.end_rdata(at);
        r = w.m;
      } else {
        r = simple_reply(id, name, 0x8183, qtype);
      }
      (void)udp->send_to_ip(from, port, ConstByteView(r.data(), r.size()));
    }
  }
};

static void test_srv_resolver() {
  Lan lan;
  lan.configure_static();
  IpConfiguration c = lan.a.configuration();
  c.dns = Ipv4Address::make(10, 0, 0, 2);
  lan.a.configure(c);
  SrvDnsServer server;
  server.start(lan.b);
  IDnsResolver& resolver = lan.a.dns();
  auto wait = [&](SharedPointer<IDnsQuery>& q) {
    for (int ms = 0; q->status() == DnsStatus::Pending && ms < 10000; ++ms) {
      lan.step();
      server.poll();
    }
  };
  SrvRecord out[DnsResolver::kMaxSrvRecords + 2];
  SharedPointer<IDnsQuery> q = resolver.query_srv("_kerberos._tcp.corp.example");
  CHECK(q);
  wait(q);
  CHECK(q->status() == DnsStatus::Resolved && q->ttl_seconds() == 120);
  uint32_t n = q->srv_records(ArrayView<SrvRecord>(out));
  // sorted: priority ascending, then weight descending
  CHECK(n == 3 && str(out[0].target_view()) == "kdc2.corp.example" && str(out[1].target_view()) == "kdc3.corp.example" && str(out[2].target_view()) == "kdc1.corp.example");
  CHECK(q->srv_records(ArrayView<SrvRecord>(out, 1)) == 1 && str(out[0].target_view()) == "kdc2.corp.example");
  CHECK(q->address() == kAnyAddress);
  // not cached: asked again
  q = resolver.query_srv("_kerberos._tcp.corp.example");
  CHECK(q->status() == DnsStatus::Pending);
  wait(q);
  CHECK(q->status() == DnsStatus::Resolved && server.asked["_kerberos._tcp.corp.example"] == 2);
  // more records than are kept: the best eight
  q = resolver.query_srv("_many._tcp.corp.example");
  wait(q);
  n = q->srv_records(ArrayView<SrvRecord>(out));
  CHECK(q->status() == DnsStatus::Resolved && n == DnsResolver::kMaxSrvRecords);
  for (uint32_t i = 1; i < n; ++i) CHECK(out[i - 1].priority < out[i].priority || (out[i - 1].priority == out[i].priority && out[i - 1].weight > out[i].weight));
  CHECK(out[0].priority == 0 && out[0].weight == 8 && out[n - 1].priority == 2 && out[n - 1].weight == 6);
  // "." and NXDOMAIN: not found; an address has no SRV records; a malformed name is refused
  q = resolver.query_srv("_ldap._tcp.corp.example");
  wait(q);
  CHECK(q->status() == DnsStatus::NotFound && q->srv_records(ArrayView<SrvRecord>(out)) == 0);
  q = resolver.query_srv("_none._tcp.corp.example");
  wait(q);
  CHECK(q->status() == DnsStatus::NotFound);
  q = resolver.query_srv("10.0.0.2");
  CHECK(q && q->status() == DnsStatus::NotFound);
  CHECK(!resolver.query_srv("_kerberos.._tcp") && !resolver.query_srv(""));
  // an A query of the same stack still works, and its records are not SRV ones
  q = resolver.query("kdc.corp.example");
  wait(q);
  CHECK(q->status() == DnsStatus::Resolved && q->address() == Ipv4Address::make(10, 0, 0, 2) && q->srv_records(ArrayView<SrvRecord>(out)) == 0);

  // The blocking interface: the server runs whenever stack A waits.
  auto previous = lan.nic_a.on_idle;
  bool in_server = false;
  // A UDP peer on B: answers "reply:" + the request from port 88, after a stray datagram from port 89 (which must be ignored).
  SharedPointer<IUdpSocket> kdc = lan.b.udp_open(88), stray = lan.b.udp_open(89);
  CHECK(kdc && stray);
  int requests = 0;
  lan.nic_a.on_idle = [&] {
    if (previous) previous();
    if (in_server) return;
    in_server = true;
    server.poll();
    uint8_t buffer[2000];
    IpAddress from;
    uint16_t port = 0;
    uint32_t length = 0;
    while (kdc->receive_from_ip(ByteView(buffer, sizeof buffer), &from, &port, &length)) {
      ++requests;
      // (a request too long to be echoed whole is answered with its length)
      std::string reply = length > 1400 ? "big:" + std::to_string(length) : "reply:" + std::string(reinterpret_cast<const char*>(buffer), length);
      (void)stray->send_to_ip(from, port, ConstByteView(reinterpret_cast<const uint8_t*>("stray"), 5));
      (void)kdc->send_to_ip(from, port, ConstByteView(reinterpret_cast<const uint8_t*>(reply.data()), reply.size()));
    }
    in_server = false;
  };
  SingleStackNetwork network(lan.a);
  IServerNetwork& net = network;
  n = net.lookup_service("_kerberos._tcp.corp.example", 3000, ArrayView<SrvRecord>(out));
  CHECK(n == 3 && str(out[0].target_view()) == "kdc2.corp.example" && out[0].port == 88);
  CHECK(net.lookup_service("_ldap._tcp.corp.example", 3000, ArrayView<SrvRecord>(out)) == 0);
  CHECK(net.lookup_service("bad..name", 3000, ArrayView<SrvRecord>(out)) == 0);

  ByteBuffer reply(lan.alloc);
  CHECK(reply.append(ConstByteView(reinterpret_cast<const uint8_t*>("old|"), 4)));
  const uint8_t request[] = {'A', 'S', '-', 'R', 'E', 'Q'};
  CHECK(net.udp_exchange("10.0.0.2", 88, ConstByteView(request), 2000, &reply) == filesystem::Status::Ok);
  CHECK(std::string(reinterpret_cast<const char*>(reply.view().data()), reply.size()) == "old|reply:AS-REQ" && requests == 1);
  // by name (the A record), and a large request
  std::vector<uint8_t> big(1472, 0x5A);
  reply.clear();
  CHECK(net.udp_exchange("kdc.corp.example", 88, ConstByteView(big.data(), big.size()), 2000, &reply) == filesystem::Status::Ok);
  CHECK(std::string(reinterpret_cast<const char*>(reply.view().data()), reply.size()) == "big:1472" && requests == 2);
  // refused: too long, empty, a name that does not resolve; no answer in time leaves `reply` as it was
  big.push_back(0);
  reply.clear();
  CHECK(net.udp_exchange("10.0.0.2", 88, ConstByteView(big.data(), big.size()), 2000, &reply) == filesystem::Status::InvalidArgument);
  CHECK(net.udp_exchange("10.0.0.2", 88, ConstByteView(), 2000, &reply) == filesystem::Status::InvalidArgument);
  CHECK(net.udp_exchange("nowhere.corp.example", 88, ConstByteView(request), 2000, &reply) == filesystem::Status::Network);
  CHECK(net.udp_exchange("10.0.0.2", 99, ConstByteView(request), 50, &reply) == filesystem::Status::Network && reply.size() == 0);
  CHECK(requests == 2);
  lan.nic_a.on_idle = previous;
}

// ---------------------------------------------------------------- threads

// Readers on several threads look names up while a writer keeps replacing the rules. Version v of the rules sends "*.lab.example" to
// 10.v.1.1 and 10.v.1.2 and "*.example" to 10.v.2.1: a reader must always get both servers of one version, and the longest rule.
static void test_threads() {
  Lan lan;
  DnsResolver& resolver = lan.a.dns_resolver();
  DnsServerRuleSet set(lan.alloc);
  std::atomic<bool> stop{false};
  std::atomic<long> reads{0}, bad{0};
  auto make = [](uint8_t v) {
    DnsServerRules r;
    const IpAddress lab[] = {v4(10, v, 1, 1), v4(10, v, 1, 2)}, wide[] = {v4(10, v, 2, 1)};
    (void)r.add("example", ArrayView<const IpAddress>(wide, 1));
    (void)r.add("lab.example", ArrayView<const IpAddress>(lab, 2));
    return r;
  };
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&, t] {
      IpAddress out[DnsServerRules::kMaxServers];
      while (!stop.load(std::memory_order_acquire)) {
        const uint32_t n = set.servers_for(t & 1 ? "host.lab.example" : "HOST.LAB.EXAMPLE.", out);
        if (n == 2) {
          bad += out[0].ipv4.octets[1] != out[1].ipv4.octets[1] || out[0].ipv4.octets[2] != 1 || out[1].ipv4.octets[3] != 2;
        } else {
          bad += n != 0;   // (none only before the first version, or while the empty one is in force)
        }
        const uint32_t w = set.servers_for("www.example", out);
        bad += w > 1 || (w == 1 && out[0].ipv4.octets[2] != 2);
        bad += set.covers("unrelated.test");
        // the resolver's own rules, replaced by the writer too
        (void)resolver.has_domain_server("a.lab.example");
        ++reads;
      }
    });
  }
  std::thread writer([&] {
    for (int i = 0; i < 3000; ++i) {
      const DnsServerRules r = i % 10 == 9 ? DnsServerRules{} : make(static_cast<uint8_t>(i % 250 + 1));
      if (!set.publish(r)) ++bad;
      if (!resolver.set_domain_servers(r)) ++bad;
    }
    stop.store(true, std::memory_order_release);
  });
  writer.join();
  for (std::thread& t : readers) t.join();
  CHECK(bad == 0 && reads > 0 && set.generation() == 3000);
  // a second writer racing the first: writers wait for each other, every publication counts
  std::thread w1([&] {
    for (int i = 0; i < 500; ++i) (void)set.publish(make(1));
  });
  std::thread w2([&] {
    for (int i = 0; i < 500; ++i) set.clear();
  });
  w1.join();
  w2.join();
  CHECK(set.generation() >= 3500);
}

int main() {
  test_rules();
  test_resolver();
  test_srv_parse();
  test_srv_resolver();
  test_threads();
  if (g_failures) {
    std::fprintf(stderr, "DnsSplitTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("DnsSplitTest: all passed\n");
  return 0;
}
