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
// readers on several threads while a writer keeps replacing the rules (built with the address sanitizer and with ThreadSanitizer).
#include <atomic>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "Network/Dns/DnsMessage.hpp"
#include "Network/Dns/DnsServerRules.hpp"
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
  test_threads();
  if (g_failures) {
    std::fprintf(stderr, "DnsSplitTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("DnsSplitTest: all passed\n");
  return 0;
}
