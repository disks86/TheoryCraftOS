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

// Port mapping (src/Network/PortMapping) against routers that are objects in the test (tests/FakeGateway.hpp): the messages of PCP, NAT-PMP
// and UPnP IGD by themselves (exact bytes, every result code, answers cut short at every length and with every bit flipped), and PortMapper
// with a gateway of each kind: how it finds out what the gateway speaks, falls back from one protocol to the next, sends again when
// nothing comes back and gives up in bounded time (on a clock of the test's own), what it remembers, and several threads at once (run
// under the address and the thread sanitizer).
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeGateway.hpp"
#include "Network/PortMapping/NatPmp.hpp"
#include "Network/PortMapping/Pcp.hpp"
#include "Network/PortMapping/PortMapper.hpp"
#include "Network/PortMapping/Upnp.hpp"

using namespace network;
using fakegw::FakeGateway;
using fakegw::GatewayStack;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct CountingRandom final : crypto::IRandom {
  std::atomic<uint32_t> next{1};
  bool broken = false;
  bool fill(ByteView out) override {
    if (broken) return false;
    for (uint8_t& b : out) b = static_cast<uint8_t>(next.fetch_add(37));
    return true;
  }
};

static StringView view_of(const std::string& s) { return StringView(s.data(), s.size()); }
static std::string str(StringView s) { return std::string(s.data(), s.size()); }
static ConstByteView octets_of(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
static const Ipv4Address kExternal = Ipv4Address::make(203, 0, 113, 7);

// A machine behind a gateway, and a mapper.
struct World {
  TestAllocator allocator;
  FakeGateway gateway;
  GatewayStack stack{gateway, allocator};
  CountingRandom random;
  PortMapper mapper{allocator, random};
  explicit World(const char* speaks = "", uint64_t tick = 10) {
    const std::string s = speaks;
    gateway.pcp = s.find("pcp") != std::string::npos;
    gateway.natpmp = s.find("natpmp") != std::string::npos;
    gateway.upnp = s.find("upnp") != std::string::npos;
    gateway.igd_version = s.find("upnp2") != std::string::npos ? 2 : 1;
    stack.tick = tick;
  }
  PortMapStatus map(uint16_t port, PortMapping* out, uint16_t wanted = 0, uint32_t lifetime = 3600) { return mapper.map_tcp(stack, port, wanted, lifetime, out); }
  uint64_t now() { return stack.clock.load(); }
};

// ---------------------------------------------------------------------------------------------------------------------------------------- PCP's messages

static std::vector<uint8_t> pcp_map_answer(const pcp::MapRequest& request, uint8_t result, uint32_t lifetime, uint16_t external_port, Ipv4Address external) {
  std::vector<uint8_t> a{2, 0x81, 0, result};
  FakeGateway::put32(a, lifetime);
  FakeGateway::put32(a, 777);
  a.insert(a.end(), 12, 0);
  a.insert(a.end(), request.nonce, request.nonce + 12);
  a.push_back(request.protocol);
  a.insert(a.end(), 3, 0);
  FakeGateway::put16(a, request.internal_port);
  FakeGateway::put16(a, external_port);
  a.insert(a.end(), 10, 0);
  a.insert(a.end(), 2, 0xFF);
  a.insert(a.end(), external.octets, external.octets + 4);
  return a;
}

static void test_pcp_messages() {
  pcp::MapRequest request;
  for (int i = 0; i < 12; ++i) request.nonce[i] = static_cast<uint8_t>(0xA0 + i);
  request.internal_port = 50000;
  request.external_port = 50001;
  request.client = Ipv4Address::make(192, 168, 1, 50);
  request.lifetime_seconds = 3600;
  {   // the MAP request, byte for byte (RFC 6887, figures 2 and 9)
    uint8_t buffer[64];
    ByteWriter w{ByteView(buffer)};
    CHECK(pcp::write_map_request(w, request) && w.position() == 60);
    const uint8_t expected[60] = {2, 1, 0, 0, 0, 0, 0x0E, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 192, 168, 1, 50,
                                  0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 6, 0, 0, 0, 0xC3, 0x50, 0xC3, 0x51,
                                  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0, 0};
    CHECK(w.written().equals(ConstByteView(expected)));
    uint8_t small[59];
    ByteWriter too_small{ByteView(small)};
    CHECK(!pcp::write_map_request(too_small, request));
    ByteWriter a{ByteView(buffer)};
    CHECK(pcp::write_announce_request(a, request.client) && a.position() == 24 && buffer[0] == 2 && buffer[1] == 0 && buffer[23] == 50 && buffer[18] == 0xFF);
  }
  const std::vector<uint8_t> good = pcp_map_answer(request, 0, 1800, 50007, kExternal);
  {   // answers
    pcp::Response r;
    CHECK(pcp::parse_response(octets_of(good), &r) == pcp::ReplyKind::Pcp);
    CHECK(r.version == 2 && r.opcode == pcp::kOpcodeMap && r.result == 0 && r.lifetime_seconds == 1800 && r.epoch_seconds == 777 && r.has_map);
    CHECK(r.internal_port == 50000 && r.external_port == 50007 && r.external_is_ipv4 && r.external_address == kExternal && r.protocol == 6);
    CHECK(pcp::answers(r, request));
    pcp::MapRequest other = request;
    other.nonce[5] ^= 1;
    CHECK(!pcp::answers(r, other));
    other = request;
    other.internal_port = 50002;
    CHECK(!pcp::answers(r, other));
    // An IPv6 external address is not an IPv4 one.
    std::vector<uint8_t> v6 = good;
    v6[44] = 0x20;
    CHECK(pcp::parse_response(octets_of(v6), &r) == pcp::ReplyKind::Pcp && !r.external_is_ipv4);
    // An error with the header alone is the answer to whatever MAP request waits; a success must be whole.
    std::vector<uint8_t> error(good.begin(), good.begin() + 24);
    error[3] = pcp::kNotAuthorized;
    CHECK(pcp::parse_response(octets_of(error), &r) == pcp::ReplyKind::Pcp && !r.has_map && r.result == pcp::kNotAuthorized && pcp::answers(r, request));
    error[3] = 0;
    CHECK(pcp::parse_response(octets_of(error), &r) == pcp::ReplyKind::Invalid);
    // Options after the MAP part are passed over.
    std::vector<uint8_t> with_option = good;
    with_option.insert(with_option.end(), {2, 0, 0, 0});
    CHECK(pcp::parse_response(octets_of(with_option), &r) == pcp::ReplyKind::Pcp && r.external_port == 50007);
    // ANNOUNCE.
    std::vector<uint8_t> announce(good.begin(), good.begin() + 24);
    announce[1] = 0x80;
    CHECK(pcp::parse_response(octets_of(announce), &r) == pcp::ReplyKind::Pcp && r.opcode == pcp::kOpcodeAnnounce && r.epoch_seconds == 777 && !pcp::answers(r, request));
    // A request is no answer; nor is one that is not a multiple of four bytes, or over 1100.
    std::vector<uint8_t> bad = good;
    bad[1] = 1;
    CHECK(pcp::parse_response(octets_of(bad), &r) == pcp::ReplyKind::Invalid);
    bad = good;
    bad.push_back(0);
    CHECK(pcp::parse_response(octets_of(bad), &r) == pcp::ReplyKind::Invalid);
    bad = good;
    bad.resize(1104);
    CHECK(pcp::parse_response(octets_of(bad), &r) == pcp::ReplyKind::Invalid);
    bad.resize(1100);
    CHECK(pcp::parse_response(octets_of(bad), &r) == pcp::ReplyKind::Pcp);
    // NAT-PMP's "unsupported version", with and without its seconds; a NAT-PMP success is not that.
    const uint8_t natpmp[8] = {0, 0x81, 0, 1, 0, 0, 0, 9};
    CHECK(pcp::parse_response(ConstByteView(natpmp), &r) == pcp::ReplyKind::NatPmpOnly);
    CHECK(pcp::parse_response(ConstByteView(natpmp).first(4), &r) == pcp::ReplyKind::NatPmpOnly);
    CHECK(pcp::parse_response(ConstByteView(natpmp).first(3), &r) == pcp::ReplyKind::Invalid);
    const uint8_t natpmp_ok[12] = {0, 0x80, 0, 0, 0, 0, 0, 9, 1, 2, 3, 4};
    CHECK(pcp::parse_response(ConstByteView(natpmp_ok), &r) == pcp::ReplyKind::Invalid);
    // A PCP server of another version.
    std::vector<uint8_t> v1(good.begin(), good.begin() + 24);
    v1[0] = 1;
    v1[3] = pcp::kUnsupportedVersion;
    CHECK(pcp::parse_response(octets_of(v1), &r) == pcp::ReplyKind::OtherVersion && r.version == 1);
    v1[3] = 0;
    CHECK(pcp::parse_response(octets_of(v1), &r) == pcp::ReplyKind::Invalid);
    CHECK(pcp::parse_response(ConstByteView(), &r) == pcp::ReplyKind::Invalid);
  }
  // Cut short at every length: never the mapping, never anything read outside.
  for (size_t n = 0; n < good.size(); ++n) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + n);   // (its own allocation: the address sanitizer sees a read past it)
    pcp::Response r;
    const pcp::ReplyKind kind = pcp::parse_response(octets_of(cut), &r);
    CHECK(kind == pcp::ReplyKind::Invalid);
  }
  // Every bit flipped: an answer to this request still names this request's nonce and port, or it is not taken.
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = good;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    pcp::Response r;
    const pcp::ReplyKind kind = pcp::parse_response(octets_of(flipped), &r);
    if (kind != pcp::ReplyKind::Pcp || !pcp::answers(r, request)) continue;
    CHECK(bit / 8 < 24 || bit / 8 >= 37);   // (the nonce and the protocol are checked)
    CHECK(r.internal_port == request.internal_port);
  }
  {   // when to send again: doubling, a tenth either way
    CHECK(pcp::retransmit_ms(250, 0, 128) == 250 && pcp::retransmit_ms(250, 1, 128) == 500 && pcp::retransmit_ms(250, 2, 128) == 1000);
    CHECK(pcp::retransmit_ms(250, 0, 0) == 225 && pcp::retransmit_ms(250, 0, 255) >= 273 && pcp::retransmit_ms(250, 0, 255) <= 275);
    CHECK(pcp::retransmit_ms(250, 40, 128) == 250u << 6);
    for (int r = 0; r < 256; ++r) {
      const uint32_t t = pcp::retransmit_ms(3000, 1, static_cast<uint8_t>(r));
      CHECK(t >= 5400 && t <= 6600);
    }
  }
  {   // the epoch (section 8.5)
    pcp::EpochState e;
    CHECK(!pcp::epoch_lost(&e, 1000, 50) && e.known);
    CHECK(!pcp::epoch_lost(&e, 1010, 60));        // both moved ten seconds
    CHECK(!pcp::epoch_lost(&e, 1011, 63));        // within two seconds
    CHECK(!pcp::epoch_lost(&e, 1010, 63));        // a second back is allowed
    CHECK(pcp::epoch_lost(&e, 5, 70));            // back to the start: it lost its state
    CHECK(!pcp::epoch_lost(&e, 15, 80));
    CHECK(pcp::epoch_lost(&e, 16, 180));          // a hundred seconds here, one there: started again in between
    CHECK(pcp::epoch_lost(&e, 1016, 181));        // and the other way round
    CHECK(!pcp::epoch_lost(&e, 2016, 1181 + 60)); // a sixteenth of drift is allowed
    pcp::EpochState big;
    CHECK(!pcp::epoch_lost(&big, 0xFFFFFFFF, 10) && !pcp::epoch_lost(&big, 0xFFFFFFFF, 10) && pcp::epoch_lost(&big, 3, 14));
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- NAT-PMP's messages

static void test_natpmp_messages() {
  uint8_t buffer[16];
  {
    ByteWriter w{ByteView(buffer)};
    CHECK(natpmp::write_address_request(w) && w.position() == 2 && buffer[0] == 0 && buffer[1] == 0);
    ByteWriter m{ByteView(buffer)};
    const uint8_t expected[12] = {0, 2, 0, 0, 0xC3, 0x50, 0xC3, 0x51, 0, 0, 0x0E, 0x10};
    CHECK(natpmp::write_map_request(m, true, 50000, 50001, 3600) && m.written().equals(ConstByteView(expected)));
    ByteWriter u{ByteView(buffer)};
    CHECK(natpmp::write_map_request(u, false, 1, 2, 0) && buffer[1] == 1);
    uint8_t small[11];
    ByteWriter s{ByteView(small)};
    CHECK(!natpmp::write_map_request(s, true, 1, 2, 3));
  }
  const std::vector<uint8_t> address{0, 128, 0, 0, 0, 0, 0x30, 0x39, 203, 0, 113, 7};
  const std::vector<uint8_t> mapped{0, 130, 0, 0, 0, 0, 0x30, 0x39, 0xC3, 0x50, 0xC3, 0x57, 0, 0, 0x07, 0x08};
  natpmp::Response r;
  CHECK(natpmp::parse_response(octets_of(address), &r) && r.opcode == natpmp::kOpcodeAddress && r.result == 0 && r.epoch_seconds == 12345 && r.external_address == kExternal);
  CHECK(natpmp::parse_response(octets_of(mapped), &r) && r.opcode == natpmp::kOpcodeMapTcp && r.internal_port == 50000 && r.external_port == 50007 && r.lifetime_seconds == 1800);
  {   // errors end after the seconds; every code
    for (uint16_t code = 1; code <= 5; ++code) {
      const std::vector<uint8_t> error{0, 130, 0, static_cast<uint8_t>(code), 0, 0, 0, 1};
      CHECK(natpmp::parse_response(octets_of(error), &r) && r.result == code && r.opcode == natpmp::kOpcodeMapTcp && r.external_port == 0);
    }
    const std::vector<uint8_t> request{0, 2, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(!natpmp::parse_response(octets_of(request), &r));   // not an answer
    std::vector<uint8_t> v2 = mapped;
    v2[0] = 2;
    CHECK(!natpmp::parse_response(octets_of(v2), &r));
    std::vector<uint8_t> unknown = mapped;
    unknown[1] = 128 + 9;
    CHECK(!natpmp::parse_response(octets_of(unknown), &r));
  }
  for (const std::vector<uint8_t>* whole : {&address, &mapped}) {
    for (size_t n = 0; n < whole->size(); ++n) {
      std::vector<uint8_t> cut(whole->begin(), whole->begin() + n);
      CHECK(!natpmp::parse_response(octets_of(cut), &r));
    }
    for (size_t bit = 0; bit < whole->size() * 8; ++bit) {
      std::vector<uint8_t> flipped = *whole;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      if (!natpmp::parse_response(octets_of(flipped), &r)) continue;
      CHECK(bit / 8 >= 1);   // (the version is checked)
      CHECK(r.opcode <= 2);
    }
  }
  CHECK(!natpmp::epoch_went_back(100, 80, 170) && !natpmp::epoch_went_back(100, 80, 168) && natpmp::epoch_went_back(100, 80, 167) && natpmp::epoch_went_back(100, 80, 3));
  CHECK(!natpmp::epoch_went_back(100, 0, 100) && !natpmp::epoch_went_back(100, 0, 98) && natpmp::epoch_went_back(100, 0, 97));
}

// ---------------------------------------------------------------------------------------------------------------------------------------- UPnP's texts

static void test_upnp_texts() {
  TestAllocator allocator;
  {   // the search
    String search(allocator);
    CHECK(upnp::append_search(&search, "239.255.255.250:1900", upnp::search_target(1)));
    CHECK(str(search.view()) == "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\n"
                                "ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n");
    CHECK(upnp::search_target(0) == "urn:schemas-upnp-org:device:InternetGatewayDevice:2" && upnp::search_target(2) == "upnp:rootdevice" && upnp::search_target(3).empty());
    StringView location;
    CHECK(upnp::parse_search_response("HTTP/1.1 200 OK\r\nST: upnp:rootdevice\r\nLOCATION: http://192.168.1.1:5000/rootDesc.xml\r\n\r\n", &location) &&
          location == "http://192.168.1.1:5000/rootDesc.xml");
    CHECK(upnp::parse_search_response("HTTP/1.0 200 OK\nlocation:http://192.168.1.1/d.xml  \nST: x\n\n", &location) && location == "http://192.168.1.1/d.xml");
    CHECK(upnp::parse_search_response("HTTP/1.1 200\r\nLocation: http://a/\r\n", &location) && location == "http://a/");
    CHECK(!upnp::parse_search_response("HTTP/1.1 404 Not Found\r\nLOCATION: http://192.168.1.1/d.xml\r\n\r\n", &location));
    CHECK(!upnp::parse_search_response("HTTP/1.1 2000 OK\r\nLOCATION: http://192.168.1.1/d.xml\r\n\r\n", &location));
    CHECK(!upnp::parse_search_response("NOTIFY * HTTP/1.1\r\nLOCATION: http://192.168.1.1/d.xml\r\n\r\n", &location));
    CHECK(!upnp::parse_search_response("HTTP/1.1 200 OK\r\nST: upnp:rootdevice\r\n\r\nLOCATION: http://192.168.1.1/d.xml\r\n", &location));   // (after the headers)
    CHECK(!upnp::parse_search_response("HTTP/1.1 200 OK\r\nLOCATION:\r\n\r\n", &location) && !upnp::parse_search_response("", &location));
  }
  {   // service types
    CHECK(upnp::service_from_type("urn:schemas-upnp-org:service:WANIPConnection:1") == upnp::Service::WanIp1);
    CHECK(upnp::service_from_type(" urn:schemas-upnp-org:service:WANIPConnection:2\n") == upnp::Service::WanIp2);
    CHECK(upnp::service_from_type("urn:schemas-upnp-org:service:WANIPConnection:3") == upnp::Service::WanIp2);
    CHECK(upnp::service_from_type("urn:schemas-upnp-org:service:WANPPPConnection:1") == upnp::Service::WanPpp1);
    CHECK(upnp::service_from_type("urn:schemas-upnp-org:service:WANPPPConnection:2") == upnp::Service::WanPpp1);
    CHECK(upnp::service_from_type("urn:schemas-upnp-org:service:WANIPConnection:0") == upnp::Service::None);
    CHECK(upnp::service_from_type("urn:schemas-upnp-org:service:WANIPConnection") == upnp::Service::None);
    CHECK(upnp::service_from_type("urn:schemas-upnp-org:service:WANIPv6FirewallControl:1") == upnp::Service::None);
    CHECK(upnp::service_from_type("urn:schemas-upnp-org:service:Layer3Forwarding:1") == upnp::Service::None && upnp::service_from_type("") == upnp::Service::None);
    for (upnp::Service s : {upnp::Service::WanPpp1, upnp::Service::WanIp1, upnp::Service::WanIp2}) CHECK(upnp::service_from_type(upnp::service_type(s)) == s);
  }
  FakeGateway gateway;
  gateway.upnp = true;
  const std::string url = "http://192.168.1.1:5000/rootDesc.xml";
  {   // descriptions
    upnp::Description d(allocator);
    CHECK(upnp::parse_description(view_of(gateway.description()), view_of(url), &d) && d.count == 1 && d.service[0] == upnp::Service::WanIp1 &&
          d.control[0].view() == "http://192.168.1.1:5000/ctl/IPConn");
    gateway.url_base = true;
    gateway.igd_version = 2;
    CHECK(upnp::parse_description(view_of(gateway.description()), view_of(url), &d) && d.count == 1 && d.service[0] == upnp::Service::WanIp2 &&
          d.control[0].view() == "http://192.168.1.1:5000/ctl/IPConn");
    gateway.url_base = false;
    gateway.second_service_dead = true;   // two services: the better one first
    CHECK(upnp::parse_description(view_of(gateway.description()), view_of(url), &d) && d.count == 2 && d.service[0] == upnp::Service::WanIp2 &&
          d.control[0].view() == "http://192.168.1.1:5000/ctl/Dead" && d.service[1] == upnp::Service::WanIp1 && d.control[1].view() == "http://192.168.1.1:5000/ctl/IPConn");
    gateway.second_service_dead = false;
    gateway.foreign_control = true;       // a control URL on another host is not followed
    CHECK(!upnp::parse_description(view_of(gateway.description()), view_of(url), &d) && d.count == 0);
    gateway.foreign_control = false;
    gateway.ppp = true;
    CHECK(upnp::parse_description(view_of(gateway.description()), view_of(url), &d) && d.count == 1 && d.service[0] == upnp::Service::WanPpp1);
    // A URLBase on another host is not believed: the description's own URL is.
    const std::string other_base = "<root><URLBase>http://198.51.100.9:99/</URLBase><device><serviceList><service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1"
                                   "</serviceType><controlURL>c</controlURL></service></serviceList></device></root>";
    CHECK(upnp::parse_description(view_of(other_base), "http://192.168.1.1:5000/a/b.xml", &d) && d.control[0].view() == "http://192.168.1.1:5000/a/c");
    // More services than there is room for, no service, no XML, an https description, a description URL that is none.
    std::string many = "<root><device><serviceList>";
    for (int i = 0; i < 9; ++i) many += "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType><controlURL>/c" + std::to_string(i) + "</controlURL></service>";
    many += "</serviceList></device></root>";
    CHECK(upnp::parse_description(view_of(many), view_of(url), &d) && d.count == 4 && d.control[3].view() == "http://192.168.1.1:5000/c3");
    CHECK(!upnp::parse_description("<root><device><serviceList></serviceList></device></root>", view_of(url), &d));
    CHECK(!upnp::parse_description("<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType><controlURL> </controlURL></service>", view_of(url), &d));
    CHECK(!upnp::parse_description("not xml at all", view_of(url), &d) && !upnp::parse_description("", view_of(url), &d));
    gateway.ppp = false;
    CHECK(!upnp::parse_description(view_of(gateway.description()), "https://192.168.1.1/rootDesc.xml", &d));
    CHECK(!upnp::parse_description(view_of(gateway.description()), "rootDesc.xml", &d));
  }
  {   // SOAP requests
    String text(allocator);
    CHECK(upnp::append_soap_action(&text, upnp::Service::WanIp1, "AddPortMapping") && text.view() == "\"urn:schemas-upnp-org:service:WANIPConnection:1#AddPortMapping\"");
    text.clear();
    CHECK(upnp::append_add_port_mapping(&text, upnp::Service::WanIp1, false, 50001, 50000, Ipv4Address::make(192, 168, 1, 50), 3600));
    CHECK(str(text.view()) ==
          "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
          "<u:AddPortMapping xmlns:u=\"urn:schemas-upnp-org:service:WANIPConnection:1\"><NewRemoteHost></NewRemoteHost><NewExternalPort>50001</NewExternalPort>"
          "<NewProtocol>TCP</NewProtocol><NewInternalPort>50000</NewInternalPort><NewInternalClient>192.168.1.50</NewInternalClient><NewEnabled>1</NewEnabled>"
          "<NewPortMappingDescription>TheoryCraftOS</NewPortMappingDescription><NewLeaseDuration>3600</NewLeaseDuration></u:AddPortMapping></s:Body></s:Envelope>\r\n");
    text.clear();
    CHECK(upnp::append_add_port_mapping(&text, upnp::Service::WanIp2, true, 1, 2, Ipv4Address::make(10, 0, 0, 2), 0) &&
          text.view().contains("<u:AddAnyPortMapping xmlns:u=\"urn:schemas-upnp-org:service:WANIPConnection:2\">") && text.view().contains("<NewLeaseDuration>0</NewLeaseDuration>"));
    text.clear();
    CHECK(upnp::append_delete_port_mapping(&text, upnp::Service::WanPpp1, 50001) &&
          text.view().contains("<u:DeletePortMapping xmlns:u=\"urn:schemas-upnp-org:service:WANPPPConnection:1\"><NewRemoteHost></NewRemoteHost>"
                               "<NewExternalPort>50001</NewExternalPort><NewProtocol>TCP</NewProtocol></u:DeletePortMapping>"));
    text.clear();
    CHECK(upnp::append_get_external_address(&text, upnp::Service::WanIp1) && text.view().contains("<u:GetExternalIPAddress xmlns:u=\"urn:schemas-upnp-org:service:WANIPConnection:1\"></u:GetExternalIPAddress>"));
  }
  const std::string service = "urn:schemas-upnp-org:service:WANIPConnection:1";
  auto body_of = [](const std::string& answer) { return answer.substr(answer.find("\r\n\r\n") + 4); };
  const std::string address_reply = body_of(gateway.done("GetExternalIPAddress", service, "<NewExternalIPAddress>203.0.113.7</NewExternalIPAddress>"));
  const std::string any_reply = body_of(gateway.done("AddAnyPortMapping", service, "<NewReservedPort>50007</NewReservedPort>"));
  const std::string fault_reply = body_of(FakeGateway::fault(718));
  {   // SOAP answers
    upnp::SoapReply r;
    CHECK(upnp::parse_soap_reply(view_of(address_reply), "GetExternalIPAddress", allocator, &r) && r.answered && r.error_code == 0 && r.has_address && r.address == kExternal);
    CHECK(upnp::parse_soap_reply(view_of(address_reply), "AddPortMapping", allocator, &r) && !r.answered);   // (the answer to something else)
    CHECK(upnp::parse_soap_reply(view_of(any_reply), "AddAnyPortMapping", allocator, &r) && r.answered && r.has_reserved_port && r.reserved_port == 50007 && !r.has_address);
    CHECK(upnp::parse_soap_reply(view_of(fault_reply), "AddPortMapping", allocator, &r) && !r.answered && r.error_code == 718);
    const std::string empty_address = body_of(gateway.done("GetExternalIPAddress", service, "<NewExternalIPAddress></NewExternalIPAddress>"));
    CHECK(upnp::parse_soap_reply(view_of(empty_address), "GetExternalIPAddress", allocator, &r) && r.answered && !r.has_address);
    const std::string bad_values = body_of(gateway.done("AddAnyPortMapping", service, "<NewReservedPort>65536</NewReservedPort><NewExternalIPAddress>1.2.3</NewExternalIPAddress>"));
    CHECK(upnp::parse_soap_reply(view_of(bad_values), "AddAnyPortMapping", allocator, &r) && r.answered && !r.has_reserved_port && !r.has_address);
    const std::string bad_code = "<s:Envelope><s:Body><s:Fault><detail><UPnPError><errorCode>seven</errorCode></UPnPError></detail></s:Fault></s:Body></s:Envelope>";
    CHECK(upnp::parse_soap_reply(view_of(bad_code), "AddPortMapping", allocator, &r) && !r.answered && r.error_code == 0);
    CHECK(upnp::parse_soap_reply("", "AddPortMapping", allocator, &r) && !r.answered && r.error_code == 0);
  }
  // Cut short at every length and with every bit flipped: nothing read outside (the address sanitizer watches), nothing made up.
  const std::string description = gateway.description();
  const std::string search_reply = "HTTP/1.1 200 OK\r\nST: upnp:rootdevice\r\nLOCATION: http://192.168.1.1:5000/rootDesc.xml\r\n\r\n";
  for (size_t n = 0; n <= description.size(); ++n) {
    const std::vector<char> cut(description.begin(), description.begin() + n);
    upnp::Description d(allocator);
    const bool ok = upnp::parse_description(StringView(cut.data(), cut.size()), view_of(url), &d);
    // (only once the service's type and control URL are there in full)
    CHECK(ok == (n >= description.find("/ctl/IPConn</controlURL>") + 24));
    if (ok) CHECK(d.count == 1 && d.control[0].view() == "http://192.168.1.1:5000/ctl/IPConn");
  }
  for (size_t bit = 0; bit < description.size() * 8; ++bit) {
    std::vector<char> flipped(description.begin(), description.end());
    flipped[bit / 8] = static_cast<char>(flipped[bit / 8] ^ (1 << (bit % 8)));
    upnp::Description d(allocator);
    if (!upnp::parse_description(StringView(flipped.data(), flipped.size()), view_of(url), &d)) continue;
    for (uint32_t i = 0; i < d.count; ++i) CHECK(d.control[i].view().starts_with("http://192.168.1.1:") && d.service[i] != upnp::Service::None);
  }
  for (const std::string* whole : {&address_reply, &any_reply, &fault_reply}) {
    const char* action = whole == &address_reply ? "GetExternalIPAddress" : "AddAnyPortMapping";
    for (size_t n = 0; n <= whole->size(); ++n) {
      const std::vector<char> cut(whole->begin(), whole->begin() + n);
      upnp::SoapReply r;
      CHECK(upnp::parse_soap_reply(StringView(cut.data(), cut.size()), action, allocator, &r));
      CHECK(r.has_address == (whole == &address_reply && n >= whole->find("</NewExternalIPAddress>") + 23) && (!r.has_address || r.address == kExternal));
      CHECK(r.has_reserved_port == (whole == &any_reply && n >= whole->find("</NewReservedPort>") + 18) && (r.error_code != 0) == (whole == &fault_reply && n >= whole->find("</errorCode>") + 12));
    }
    for (size_t bit = 0; bit < whole->size() * 8; ++bit) {
      std::vector<char> flipped(whole->begin(), whole->end());
      flipped[bit / 8] = static_cast<char>(flipped[bit / 8] ^ (1 << (bit % 8)));
      upnp::SoapReply r;
      CHECK(upnp::parse_soap_reply(StringView(flipped.data(), flipped.size()), action, allocator, &r));
    }
  }
  for (size_t n = 0; n <= search_reply.size(); ++n) {
    const std::vector<char> cut(search_reply.begin(), search_reply.begin() + n);
    StringView location;
    if (upnp::parse_search_response(StringView(cut.data(), cut.size()), &location)) CHECK(view_of(url).starts_with(location) && !location.empty());
  }
  for (size_t bit = 0; bit < search_reply.size() * 8; ++bit) {
    std::vector<char> flipped(search_reply.begin(), search_reply.end());
    flipped[bit / 8] = static_cast<char>(flipped[bit / 8] ^ (1 << (bit % 8)));
    StringView location;
    (void)upnp::parse_search_response(StringView(flipped.data(), flipped.size()), &location);
  }
  CHECK(allocator.live == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the mapper and a PCP gateway

using PS = PortMapStatus;
using PP = PortMapProtocol;

static void test_pcp() {
  {
    World w("pcp");
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.valid() && m.protocol == PP::Pcp && m.external_address == kExternal && m.external_port == 50000 && m.internal_port == 50000 &&
          m.lifetime_seconds == 3600);
    CHECK(w.gateway.maps == 1 && w.gateway.forward(50000) == 50000 && w.mapper.known_protocol(w.stack) == PP::Pcp && w.gateway.searches == 0 && w.stack.tcp_sockets == 0);
    // What the gateway speaks is asked once.
    const int asked = w.gateway.pmp_datagrams;
    PortMapping second;
    CHECK(w.map(50001, &second, 50000) == PS::Ok && second.external_port == 50001 && second.internal_port == 50001);   // (50000 is taken: the gateway gives the next)
    CHECK(w.gateway.pmp_datagrams == asked + 1 && w.gateway.forward(50001) == 50001);
    // More time for it, with the nonce it was made with.
    CHECK(w.mapper.renew(&m, 7200) == PS::Ok && m.lifetime_seconds == 7200 && m.external_port == 50000 && w.gateway.renewals == 1 && w.gateway.maps == 2);
    PortMapping forged = m;
    forged.nonce[0] ^= 1;
    CHECK(w.mapper.renew(&forged, 7200) == PS::Refused && w.mapper.unmap(forged) == PS::Refused && w.gateway.forward(50000) == 50000);
    // Away with it; twice is as good as once.
    CHECK(w.mapper.unmap(m) == PS::Ok && w.gateway.unmaps == 1 && w.gateway.forward(50000) == 0 && w.gateway.forward(50001) == 50001);
    CHECK(w.mapper.unmap(m) == PS::Ok && w.gateway.unmaps == 1);
    CHECK(w.mapper.unmap(second) == PS::Ok && w.gateway.mapping_count() == 0);
    // The address alone: a mapping to the discard port for a moment.
    Ipv4Address address;
    CHECK(w.mapper.external_address(w.stack, &address) == PS::Ok && address == kExternal && w.gateway.mapping_count() == 0 && w.gateway.maps == 3 && w.gateway.unmaps == 3);
    CHECK(w.gateway.searches == 0 && w.gateway.http_requests == 0);
  }
  {   // the gateway gives less time, and another port than the one asked for
    World w("pcp");
    w.gateway.lifetime_cap = 120;
    w.gateway.taken = {40000, 40001};
    PortMapping m;
    CHECK(w.map(50000, &m, 40000) == PS::Ok && m.lifetime_seconds == 120 && m.external_port == 40002 && m.internal_port == 50000 && w.gateway.forward(40002) == 50000);
  }
  {   // what is not a request
    World w("pcp");
    PortMapping m;
    CHECK(w.map(0, &m) == PS::InvalidArgument && w.map(50000, &m, 0, 0) == PS::InvalidArgument && w.mapper.map_tcp(w.stack, 1, 1, 1, nullptr) == PS::InvalidArgument);
    CHECK(w.mapper.renew(&m, 60) == PS::InvalidArgument && w.mapper.renew(nullptr, 60) == PS::InvalidArgument && w.mapper.unmap(m) == PS::InvalidArgument);
    CHECK(w.mapper.external_address(w.stack, nullptr) == PS::InvalidArgument && w.gateway.pmp_datagrams == 0);
    CHECK(w.map(50000, &m) == PS::Ok && w.mapper.renew(&m, 0) == PS::InvalidArgument);
    w.stack.has_gateway = false;
    CHECK(w.map(50000, &m) == PS::NoGateway && !m.valid());
    w.stack.has_address = false;
    Ipv4Address address;
    CHECK(w.map(50000, &m) == PS::NoGateway && w.mapper.external_address(w.stack, &address) == PS::NoGateway);
  }
  // Every result code.
  const struct { uint8_t code; PS status; } codes[] = {
    {pcp::kUnsupportedVersion, PS::GatewayFailure}, {pcp::kNotAuthorized, PS::Refused}, {pcp::kMalformedRequest, PS::GatewayFailure}, {pcp::kUnsupportedOpcode, PS::GatewayFailure},
    {pcp::kUnsupportedOption, PS::GatewayFailure}, {pcp::kMalformedOption, PS::GatewayFailure}, {pcp::kNetworkFailure, PS::GatewayFailure}, {pcp::kNoResources, PS::NoResources},
    {pcp::kUnsupportedProtocol, PS::GatewayFailure}, {pcp::kUserExceededQuota, PS::NoResources}, {pcp::kCannotProvideExternal, PS::Conflict},
    {pcp::kAddressMismatch, PS::GatewayFailure}, {pcp::kExcessiveRemotePeers, PS::NoResources}, {99, PS::GatewayFailure}};
  for (const auto& c : codes) {
    World w("pcp");
    w.gateway.pcp_results = {c.code};
    PortMapping m;
    const PS status = w.map(50000, &m);
    if (status != c.status) printf("  PCP result %u gave %s\n", c.code, port_map_status_name(status));
    CHECK(status == c.status && !m.valid() && w.gateway.mapping_count() == 0 && w.mapper.known_protocol(w.stack) == PP::Pcp);
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::Pcp);   // (the next request is another matter)
  }
  {   // a gateway that sees another address than this machine's own (a second NAT in between): PCP cannot be used through it
    World w("pcp");
    w.stack.own = Ipv4Address::make(192, 168, 1, 50);
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok);
  }
  {   // PCP refuses, UPnP does not: the mapping comes from UPnP; next time PCP is asked first again
    World w("pcp upnp");
    w.gateway.pcp_results = {pcp::kNotAuthorized};
    PortMapping m, n;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::Upnp && w.gateway.forward(50000) == 50000);
    CHECK(w.map(50001, &n) == PS::Ok && n.protocol == PP::Pcp);
    CHECK(w.mapper.unmap(m) == PS::Ok && w.mapper.unmap(n) == PS::Ok && w.gateway.mapping_count() == 0 && w.gateway.unmaps == 2);
  }
  {   // a server without ANNOUNCE is a PCP server all the same
    World w("pcp");
    w.gateway.pcp_without_announce = true;
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::Pcp);
  }
  {   // answers with another nonce are not answers: as if the gateway had said nothing, and that is remembered
    World w("pcp");
    w.gateway.pcp_wrong_nonce = true;
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::NoProtocol && !m.valid() && w.mapper.known_protocol(w.stack) == PP::None);
    const int asked = w.gateway.pmp_datagrams;
    CHECK(w.map(50000, &m) == PS::NoProtocol && w.gateway.pmp_datagrams == asked);
  }
  {   // a success without an address is none
    World w("pcp");
    w.gateway.no_external_address = true;
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::GatewayFailure && !m.valid());
  }
  {   // no random numbers, no nonce, no PCP: the other protocols still serve
    World w("pcp upnp");
    w.random.broken = true;
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::Upnp);
    World alone("pcp");
    alone.random.broken = true;
    CHECK(alone.map(50000, &m) == PS::NoProtocol && alone.gateway.maps == 0);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- ... a NAT-PMP gateway

static void test_natpmp() {
  {
    World w("natpmp");
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::NatPmp && m.external_address == kExternal && m.external_port == 50000 && m.lifetime_seconds == 3600);
    CHECK(w.gateway.maps == 1 && w.gateway.pcp_requests >= 1 && w.mapper.known_protocol(w.stack) == PP::NatPmp && w.gateway.searches == 0);
    const int pcp_asked = w.gateway.pcp_requests, asked = w.gateway.pmp_datagrams;
    PortMapping second;
    CHECK(w.map(50001, &second, 50000) == PS::Ok && second.external_port == 50001);
    CHECK(w.gateway.pcp_requests == pcp_asked && w.gateway.pmp_datagrams == asked + 2);   // (the address, then the mapping; PCP is not tried again)
    CHECK(w.mapper.renew(&m, 600) == PS::Ok && m.lifetime_seconds == 600 && w.gateway.renewals == 1);
    CHECK(w.mapper.unmap(m) == PS::Ok && w.gateway.unmaps == 1 && w.gateway.forward(50000) == 0 && w.mapper.unmap(m) == PS::Ok && w.gateway.unmaps == 1);
    CHECK(w.mapper.unmap(second) == PS::Ok && w.gateway.mapping_count() == 0);
    Ipv4Address address;
    CHECK(w.mapper.external_address(w.stack, &address) == PS::Ok && address == kExternal && w.gateway.maps == 2);
  }
  const struct { uint16_t code; PS status; } codes[] = {{natpmp::kUnsupportedVersion, PS::GatewayFailure}, {natpmp::kNotAuthorized, PS::Refused}, {natpmp::kNetworkFailure, PS::GatewayFailure},
                                                        {natpmp::kOutOfResources, PS::NoResources}, {natpmp::kUnsupportedOpcode, PS::GatewayFailure}, {77, PS::GatewayFailure}};
  for (const auto& c : codes) {
    World w("natpmp");
    w.gateway.natpmp_results = {c.code};
    PortMapping m;
    const PS status = w.map(50000, &m);
    if (status != c.status) printf("  NAT-PMP result %u gave %s\n", c.code, port_map_status_name(status));
    CHECK(status == c.status && !m.valid() && w.gateway.mapping_count() == 0 && w.mapper.known_protocol(w.stack) == PP::NatPmp);
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::NatPmp);
  }
  {   // the gateway has no address on its outer side (code 3 to the question, or 0.0.0.0): no mapping is asked for
    World w("natpmp");
    w.gateway.natpmp_address_result = natpmp::kNetworkFailure;
    PortMapping m;
    Ipv4Address address;
    CHECK(w.map(50000, &m) == PS::GatewayFailure && w.gateway.maps == 0 && w.mapper.external_address(w.stack, &address) == PS::GatewayFailure);
    w.gateway.natpmp_address_result = 0;
    w.gateway.no_external_address = true;
    CHECK(w.map(50000, &m) == PS::GatewayFailure && w.gateway.maps == 0);
    w.gateway.no_external_address = false;
    CHECK(w.map(50000, &m) == PS::Ok);
  }
  {   // a gateway that spoke PCP answers a PCP request with NAT-PMP's "unsupported version" (it was replaced): NAT-PMP from then on
    World w("pcp");
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::Pcp);
    w.gateway.pcp = false;
    w.gateway.natpmp = true;
    w.gateway.mappings.clear();
    const int pcp_asked = w.gateway.pcp_requests;
    CHECK(w.map(50001, &m) == PS::Ok && m.protocol == PP::NatPmp && w.gateway.pcp_requests == pcp_asked + 1 && w.mapper.known_protocol(w.stack) == PP::NatPmp);
    CHECK(w.map(50002, &m) == PS::Ok && m.protocol == PP::NatPmp && w.gateway.pcp_requests == pcp_asked + 1);
  }
  {   // both: PCP
    World w("pcp natpmp");
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::Pcp);
  }
  {   // a PCP server of version 1 that also speaks NAT-PMP: NAT-PMP; one that does not: nothing
    World w("natpmp");
    w.gateway.pcp_version1 = true;
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::NatPmp);
    World old("");
    old.gateway.pcp_version1 = true;
    CHECK(old.map(50000, &m) == PS::NoProtocol && old.gateway.pcp_requests > 0);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- ... a UPnP gateway

static void test_upnp() {
  {
    World w("upnp");
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::Upnp && m.external_address == kExternal && m.external_port == 50000 && m.lifetime_seconds == 3600);
    CHECK(w.gateway.maps == 1 && w.gateway.forward(50000) == 50000 && w.gateway.descriptions == 1 && w.mapper.known_protocol(w.stack) == PP::Upnp);
    CHECK(w.gateway.count_action("GetExternalIPAddress") == 2 && w.gateway.count_action("AddPortMapping 50000>50000 3600") == 1 && w.gateway.count_action("AddAny") == 0);
    // Found once.
    const int searches = w.gateway.searches, asked = w.gateway.pmp_datagrams;
    PortMapping second;
    CHECK(w.map(50001, &second, 50000) == PS::Ok && second.external_port != 50000 && second.external_port >= 49152 && w.gateway.forward(second.external_port) == 50001);
    CHECK(w.gateway.searches == searches && w.gateway.descriptions == 1 && w.gateway.pmp_datagrams == asked && w.gateway.count_action("AddPortMapping") == 3);
    CHECK(w.mapper.renew(&m, 600) == PS::Ok && m.lifetime_seconds == 600 && w.gateway.renewals == 1 && w.gateway.count_action("AddPortMapping 50000>50000 600") == 1);
    CHECK(w.mapper.unmap(m) == PS::Ok && w.gateway.unmaps == 1 && w.gateway.forward(50000) == 0 && w.gateway.count_action("DeletePortMapping 50000") == 1);
    CHECK(w.mapper.unmap(m) == PS::Ok && w.gateway.unmaps == 1);   // (714: it is gone, which is what was wanted)
    w.gateway.upnp_delete_error = 606;
    CHECK(w.mapper.unmap(second) == PS::Refused && w.gateway.mapping_count() == 1);
    w.gateway.upnp_delete_error = 0;
    CHECK(w.mapper.unmap(second) == PS::Ok && w.gateway.mapping_count() == 0);
    Ipv4Address address;
    CHECK(w.mapper.external_address(w.stack, &address) == PS::Ok && address == kExternal);
  }
  {   // 718, the port is somebody else's: another port, until one is free; and not for ever
    World w("upnp");
    w.gateway.upnp_errors = {718, 729};
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.external_port != 50000 && m.external_port >= 49152 && w.gateway.forward(m.external_port) == 50000 &&
          w.gateway.count_action("AddPortMapping") == 3);
    World full("upnp");
    full.gateway.upnp_errors = {718, 718, 718, 718, 718, 718, 718, 718};
    CHECK(full.map(50000, &m) == PS::Conflict && !m.valid() && full.gateway.mapping_count() == 0 && full.gateway.count_action("AddPortMapping") == 6);
    CHECK(full.mapper.known_protocol(full.stack) == PP::Upnp);
    // A renewal does not move to another port.
    World r("upnp");
    CHECK(r.map(50000, &m) == PS::Ok);
    r.gateway.upnp_errors = {718};
    CHECK(r.mapper.renew(&m, 60) == PS::Conflict && m.lifetime_seconds == 3600 && m.external_port == 50000);
  }
  {   // 725, permanent leases only: a lease without end, which the mapping says
    World w("upnp");
    w.gateway.permanent_only = true;
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.lifetime_seconds == 0 && m.valid() && w.gateway.count_action("AddPortMapping 50000>50000 3600") == 1 &&
          w.gateway.count_action("AddPortMapping 50000>50000 0") == 1);
    const size_t asked = w.gateway.actions.size();
    CHECK(w.mapper.renew(&m, 600) == PS::Ok && w.gateway.actions.size() == asked);   // (nothing to renew)
    CHECK(w.mapper.unmap(m) == PS::Ok && w.gateway.mapping_count() == 0);
    World stubborn("upnp");
    stubborn.gateway.upnp_errors = {725, 725};
    CHECK(stubborn.map(50000, &m) == PS::GatewayFailure && stubborn.gateway.mapping_count() == 0);
  }
  {   // 724, the external port must be the internal one
    World w("upnp");
    w.gateway.same_port_only = true;
    PortMapping m;
    CHECK(w.map(50000, &m, 50001) == PS::Ok && m.external_port == 50000 && w.gateway.count_action("AddPortMapping 50001>50000") == 1);
    World taken("upnp");
    taken.gateway.same_port_only = true;
    taken.gateway.taken = {50000};
    CHECK(taken.map(50000, &m, 50001) == PS::Conflict && taken.gateway.mapping_count() == 0);
    World same("upnp");
    same.gateway.upnp_errors = {724};
    CHECK(same.map(50000, &m) == PS::Conflict);
  }
  const struct { uint32_t code; PS status; } codes[] = {{606, PS::Refused}, {728, PS::NoResources}, {501, PS::GatewayFailure}, {402, PS::GatewayFailure}, {401, PS::GatewayFailure},
                                                        {727, PS::Conflict}, {716, PS::Conflict}, {715, PS::GatewayFailure}, {726, PS::GatewayFailure}, {999, PS::GatewayFailure}};
  for (const auto& c : codes) {
    World w("upnp");
    w.gateway.upnp_errors = {c.code};
    PortMapping m;
    const PS status = w.map(50000, &m);
    if (status != c.status) printf("  UPnP error %u gave %s\n", c.code, port_map_status_name(status));
    CHECK(status == c.status && !m.valid() && w.gateway.mapping_count() == 0);
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::Upnp);
  }
  {   // IGD version 2: AddAnyPortMapping, which gives another port by itself
    World w("upnp2");
    w.gateway.taken = {50000, 50001};
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.external_port == 50002 && w.gateway.forward(50002) == 50000 && w.gateway.count_action("AddAnyPortMapping 50000>50000 3600") == 1 &&
          w.gateway.count_action("AddPortMapping") == 0);
    CHECK(w.mapper.renew(&m, 900) == PS::Ok && w.gateway.count_action("AddPortMapping 50002>50000 900") == 1 && w.gateway.renewals == 1 && m.external_port == 50002);
    CHECK(w.mapper.unmap(m) == PS::Ok && w.gateway.mapping_count() == 0);
    // ... a version 2 gateway that lacks the action: AddPortMapping.
    World lacking("upnp2");
    lacking.gateway.no_add_any = true;
    CHECK(lacking.map(50000, &m) == PS::Ok && m.external_port == 50000 && lacking.gateway.count_action("AddAnyPortMapping") == 1 && lacking.gateway.count_action("AddPortMapping") == 1);
    // ... and 725 to AddAnyPortMapping.
    World permanent("upnp2");
    permanent.gateway.permanent_only = true;
    CHECK(permanent.map(50000, &m) == PS::Ok && m.lifetime_seconds == 0 && permanent.gateway.count_action("AddAnyPortMapping 50000>50000 0") == 1);
  }
  {   // the ways a description can be
    PortMapping m;
    World ppp("upnp");
    ppp.gateway.ppp = true;
    CHECK(ppp.map(50000, &m) == PS::Ok && ppp.gateway.maps == 1);
    World base("upnp");
    base.gateway.url_base = true;
    CHECK(base.map(50000, &m) == PS::Ok);
    World elsewhere("upnp");   // its control URL leads to another machine: not followed
    elsewhere.gateway.foreign_control = true;
    CHECK(elsewhere.map(50000, &m) == PS::NoProtocol && elsewhere.gateway.descriptions == 1 && elsewhere.gateway.actions.empty());
    World two("upnp2");        // a service that is not connected before the one that is
    two.gateway.second_service_dead = true;
    CHECK(two.map(50000, &m) == PS::Ok && two.gateway.count_action("dead GetExternalIPAddress") == 1 && two.gateway.count_action("AddPortMapping 50000>50000") == 1 &&
          two.gateway.count_action("dead Add") == 0);
    World root("upnp");        // a gateway that answers the search for root devices only
    root.gateway.answers_rootdevice_only = true;
    CHECK(root.map(50000, &m) == PS::Ok);
    World port("upnp");        // search answers from another port than 1900
    port.gateway.ssdp_from_other_port = true;
    CHECK(port.map(50000, &m) == PS::Ok);
    World other("upnp");       // a search answer that sends to another machine is not believed
    other.gateway.mangle_ssdp = [](std::string& a) { a.replace(a.find("192.168.1.1"), 11, "192.168.1.9"); };
    CHECK(other.map(50000, &m) == PS::NoProtocol && other.gateway.descriptions == 0 && other.stack.tcp_sockets == 0);
    World secure("upnp");
    secure.gateway.mangle_ssdp = [](std::string& a) { a.replace(a.find("http://"), 7, "https://"); };
    CHECK(secure.map(50000, &m) == PS::NoProtocol && secure.stack.tcp_sockets == 0);
    World moved("upnp");       // the description is not where the answer says
    moved.gateway.mangle_ssdp = [](std::string& a) { a.replace(a.find("rootDesc"), 8, "nowhere!"); };
    CHECK(moved.map(50000, &m) == PS::NoProtocol && moved.gateway.http_requests == 1);
  }
  {   // a gateway that is not connected (no address, or an error to the question): not one to map through
    PortMapping m;
    World w("upnp");
    w.gateway.no_external_address = true;
    CHECK(w.map(50000, &m) == PS::NoProtocol && w.gateway.maps == 0);
    World e("upnp");
    e.gateway.upnp_address_error = 501;
    CHECK(e.map(50000, &m) == PS::NoProtocol && e.gateway.maps == 0);
  }
  {   // its HTTP server refuses, or never answers: bounded, and remembered
    PortMapping m;
    World refused("upnp");
    refused.gateway.http_dead = true;
    CHECK(refused.map(50000, &m) == PS::NoProtocol);
    World stalled("upnp", 5);
    stalled.gateway.http_stall = true;
    const uint64_t before = stalled.now();
    CHECK(stalled.map(50000, &m) == PS::NoProtocol);
    const uint64_t took = stalled.now() - before;
    if (took > 3500) printf("  a stalled description took %llu ms\n", static_cast<unsigned long long>(took));
    CHECK(took >= 2000 && took <= 3500);
    const int requests = stalled.gateway.http_requests, searches = stalled.gateway.searches;
    CHECK(stalled.map(50000, &m) == PS::NoProtocol && stalled.gateway.http_requests == requests && stalled.gateway.searches == searches);
    // It worked, and then no longer does: the call fails with Network, and the gateway is left alone for a while.
    World later("upnp");
    CHECK(later.map(50000, &m) == PS::Ok);
    later.gateway.http_dead = true;
    PortMapping n;
    CHECK(later.map(50001, &n) == PS::Network && !n.valid() && later.mapper.known_protocol(later.stack) == PP::None);
    const int sockets = later.stack.tcp_sockets;
    CHECK(later.map(50001, &n) == PS::NoProtocol && later.stack.tcp_sockets == sockets);
    CHECK(later.mapper.unmap(m) == PS::Network);
    later.gateway.http_dead = false;
    later.stack.clock += PortMapper::kForgetMs + 1000;
    CHECK(later.map(50001, &n) == PS::Ok && later.mapper.unmap(m) == PS::Ok && later.mapper.unmap(n) == PS::Ok && later.gateway.mapping_count() == 0);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- time

static void test_timing() {
  {   // nobody answers: a second and a third, once; then nothing is sent for a minute
    World w("", 1);
    PortMapping m;
    uint64_t before = w.now();
    CHECK(w.map(50000, &m) == PS::NoProtocol && !m.valid());
    uint64_t took = w.now() - before;
    CHECK(took >= PortMapper::kProbeSsdpMs && took <= PortMapper::kProbeSsdpMs + 100);
    CHECK(w.gateway.pmp_datagrams == 6 && w.gateway.pmp_times.size() == 6);   // PCP's and NAT-PMP's question, three times
    if (w.gateway.pmp_times.size() == 6) {
      const uint64_t t0 = w.gateway.pmp_times[0];
      CHECK(w.gateway.pmp_times[1] - t0 < 10 && w.gateway.pmp_times[2] - t0 >= 245 && w.gateway.pmp_times[2] - t0 < 270 && w.gateway.pmp_times[4] - t0 >= 595 && w.gateway.pmp_times[4] - t0 < 620);
    }
    before = w.now();
    Ipv4Address address;
    CHECK(w.map(50000, &m) == PS::NoProtocol && w.mapper.external_address(w.stack, &address) == PS::NoProtocol && w.gateway.pmp_datagrams == 6 && w.stack.udp_sockets == 1);
    CHECK(w.now() - before < 20);
    w.stack.clock += PortMapper::kForgetMs - 2000;
    CHECK(w.map(50000, &m) == PS::NoProtocol && w.gateway.pmp_datagrams == 6);
    w.stack.clock += 3000;
    CHECK(w.map(50000, &m) == PS::NoProtocol && w.gateway.pmp_datagrams == 12);
    // A gateway that has come to speak in the meantime is found when the minute is over, or when told to forget.
    w.gateway.natpmp = true;
    CHECK(w.map(50000, &m) == PS::NoProtocol);
    w.mapper.forget_gateways();
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::NatPmp);
  }
  {   // a gateway that answers does so at once: no waiting for the others
    World pcp_world("pcp", 1), natpmp_world("natpmp", 1), upnp_world("upnp", 1);
    PortMapping m;
    uint64_t before = pcp_world.now();
    CHECK(pcp_world.map(50000, &m) == PS::Ok && pcp_world.now() - before < 30);
    before = natpmp_world.now();
    CHECK(natpmp_world.map(50000, &m) == PS::Ok && natpmp_world.now() - before < 60);
    // (UPnP alone: PCP and NAT-PMP get half a second to answer first)
    before = upnp_world.now();
    CHECK(upnp_world.map(50000, &m) == PS::Ok);
    const uint64_t took = upnp_world.now() - before;
    CHECK(took >= PortMapper::kProbePmpMs / 2 && took <= PortMapper::kProbePmpMs / 2 + 200);
    before = upnp_world.now();
    CHECK(upnp_world.map(50001, &m) == PS::Ok && upnp_world.now() - before < 100);
  }
  {   // requests that are lost are sent again: after a quarter second, then half a second (a tenth either way), three times in all
    World w("pcp", 1);
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok);
    w.gateway.pmp_times.clear();
    w.gateway.drop_datagrams = 2;
    CHECK(w.map(50001, &m) == PS::Ok && m.external_port == 50001 && w.gateway.pmp_times.size() == 3);
    if (w.gateway.pmp_times.size() == 3) {
      const uint64_t first = w.gateway.pmp_times[1] - w.gateway.pmp_times[0], second = w.gateway.pmp_times[2] - w.gateway.pmp_times[1];
      CHECK(first >= 225 && first <= 285 && second >= 450 && second <= 560);
    }
    // All three lost: given up after a second more, and the gateway is taken to speak nothing for now.
    w.gateway.pmp_times.clear();
    w.gateway.drop_datagrams = 3;
    const uint64_t before = w.now();
    PortMapping n;
    CHECK(w.map(50002, &n) == PS::NoProtocol && !n.valid() && w.gateway.pmp_times.size() == 3);
    const uint64_t took = w.now() - before;
    CHECK(took >= 1575 + 1300 && took <= 1925 + 1300 + 100);   // (and UPnP was looked for, in vain)
    CHECK(w.map(50002, &n) == PS::NoProtocol && w.gateway.pmp_times.size() == 3 && w.mapper.known_protocol(w.stack) == PP::None);
    // A removal is sent twice; a renewal three times.
    w.gateway.pmp_times.clear();
    w.gateway.drop_datagrams = 9;
    CHECK(w.mapper.unmap(m) == PS::Network && w.gateway.pmp_times.size() == 2);
    CHECK(w.mapper.renew(&m, 60) == PS::Network && w.gateway.pmp_times.size() == 5 && m.lifetime_seconds == 3600);
    w.gateway.drop_datagrams = 0;
    CHECK(w.mapper.unmap(m) == PS::Ok);
  }
  {   // NAT-PMP's two requests, each sent again when lost
    World w("natpmp", 1);
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok);
    w.gateway.pmp_times.clear();
    w.gateway.drop_datagrams = 1;
    CHECK(w.map(50001, &m) == PS::Ok && w.gateway.pmp_times.size() == 3);   // address (lost), address, mapping
    w.gateway.pmp_times.clear();
    w.gateway.drop_datagrams = 3;
    CHECK(w.map(50002, &m) == PS::NoProtocol && w.gateway.pmp_times.size() == 3);
  }
  {   // the first questions too
    World w("natpmp", 1);
    w.gateway.drop_datagrams = 4;   // the first two rounds
    PortMapping m;
    CHECK(w.map(50000, &m) == PS::Ok && m.protocol == PP::NatPmp);
    World p("pcp", 1);
    p.gateway.drop_datagrams = 2;
    CHECK(p.map(50000, &m) == PS::Ok && m.protocol == PP::Pcp);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- a gateway that starts again

static void test_epoch() {
  for (const char* speaks : {"pcp", "natpmp"}) {
    World w(speaks);
    PortMapping first, second, third;
    CHECK(w.map(50000, &first) == PS::Ok && !w.mapper.lost(first));
    w.stack.clock += 100000;
    CHECK(w.map(50001, &second) == PS::Ok && !w.mapper.lost(first) && !w.mapper.lost(second));   // (its clock and this one moved alike)
    // It starts again: its table is empty and its epoch at the beginning. The next answer tells.
    w.gateway.mappings.clear();
    w.gateway.epoch_base = 0;
    w.stack.clock += 50000;
    CHECK(w.map(50002, &third) == PS::Ok && w.mapper.lost(first) && w.mapper.lost(second) && !w.mapper.lost(third));
    Ipv4Address address;
    CHECK(w.mapper.external_address(w.stack, &address) == PS::Ok && !w.mapper.lost(third));
    PortMapping none;
    CHECK(w.mapper.lost(none));
    // A renewal after that makes the mapping anew: it is no longer lost.
    CHECK(w.mapper.renew(&first, 600) == PS::Ok && !w.mapper.lost(first) && w.gateway.forward(first.external_port) == 50000);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- answers cut short and with bits flipped

static void check_mapping(PS status, const PortMapping& m) {
  if (status == PS::Ok) CHECK(m.valid() && m.external_port != 0 && !m.external_address.is_unspecified() && m.internal_port == 50000);
  else CHECK(!m.valid());
}

static void test_broken_answers() {
  // The datagrams of PCP and NAT-PMP: which one (by its second byte and length), cut at every length, every bit flipped.
  const struct { const char* speaks; uint8_t second; size_t size; } datagrams[] = {
    {"pcp", 0x81, 60}, {"pcp", 0x80, 24}, {"natpmp", 130, 16}, {"natpmp", 128, 12}, {"natpmp", 0x80, 8}};
  for (const auto& d : datagrams) {
    for (size_t n = 0; n < d.size; ++n) {
      World w(d.speaks, 50);
      w.gateway.mangle_udp = [&](std::vector<uint8_t>& a) { if (a.size() == d.size && a[1] == d.second) a.resize(n); };
      PortMapping m;
      const PS status = w.map(50000, &m);
      check_mapping(status, m);
      if (d.second != 0x80) CHECK(status != PS::Ok);   // (without a whole answer to the mapping request there is no mapping)
    }
    for (size_t bit = 0; bit < d.size * 8; ++bit) {
      World w(d.speaks, 50);
      w.gateway.mangle_udp = [&](std::vector<uint8_t>& a) { if (a.size() == d.size && a[1] == d.second) a[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8)); };
      PortMapping m;
      check_mapping(w.map(50000, &m), m);
    }
  }
  // The search answer.
  {
    World sample("upnp");
    std::string answer;
    sample.gateway.mangle_ssdp = [&](std::string& a) { answer = a; };
    PortMapping m;
    CHECK(sample.map(50000, &m) == PS::Ok && !answer.empty());
    for (size_t n = 0; n < answer.size(); n += 1) {
      World w("upnp", 50);
      w.gateway.mangle_ssdp = [&](std::string& a) { a.resize(n); };
      check_mapping(w.map(50000, &m), m);
    }
    for (size_t bit = 0; bit < answer.size() * 8; bit += 3) {
      World w("upnp", 50);
      w.gateway.mangle_ssdp = [&](std::string& a) { a[bit / 8] = static_cast<char>(a[bit / 8] ^ (1 << (bit % 8))); };
      check_mapping(w.map(50000, &m), m);
    }
  }
  // The HTTP answers: the description, and the answers to the three actions of a mapping.
  for (const char* what : {"description", "GetExternalIPAddress", "AddPortMapping", "AddAnyPortMapping", "fault"}) {
    const std::string name = what;
    const bool fault = name == "fault", any = name == "AddAnyPortMapping";
    const std::string target = fault ? "AddPortMapping" : name;
    auto prepare = [&](World& w) {
      if (fault) w.gateway.upnp_errors = {718};
    };
    World sample(any ? "upnp2" : "upnp");
    prepare(sample);
    size_t size = 0;
    sample.gateway.mangle_http = [&](const std::string& kind, std::string& a) { if (kind == target && size == 0) size = a.size(); };
    PortMapping m;
    CHECK(sample.map(50000, &m) == PS::Ok && size != 0);
    int cut_ok = 0;
    for (size_t n = 0; n < size; ++n) {
      World w(any ? "upnp2" : "upnp", 50);
      prepare(w);
      bool once = false;
      w.gateway.mangle_http = [&](const std::string& kind, std::string& a) {
        if (kind != target || once || n >= a.size()) return;
        once = true;   // (the first such answer: for an action, the one of the mapping request or, GetExternalIPAddress, of the first look)
        a.resize(n);
      };
      const PS status = w.map(50000, &m);
      check_mapping(status, m);
      cut_ok += status == PS::Ok;
    }
    // (A fault cut short is a failure of that request, after which nothing more is tried; the others cannot give a mapping at all.)
    CHECK(cut_ok == 0);
    for (size_t bit = 0; bit < size * 8; bit += 5) {
      World w(any ? "upnp2" : "upnp", 50);
      prepare(w);
      bool once = false;
      w.gateway.mangle_http = [&](const std::string& kind, std::string& a) {
        if (kind != target || once || bit / 8 >= a.size()) return;
        once = true;
        a[bit / 8] = static_cast<char>(a[bit / 8] ^ (1 << (bit % 8)));
      };
      check_mapping(w.map(50000, &m), m);
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- threads

static void test_threads() {
  constexpr int kThreads = 6, kRounds = 25;
  for (const char* speaks : {"pcp", "natpmp", "upnp", "upnp2", "pcp upnp"}) {
    World w(speaks, 1);
    std::atomic<int> failures{0}, started{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&, t] {
        ++started;
        while (started.load() < kThreads) std::this_thread::yield();   // (all of them ask the gateway what it speaks at the same moment)
        const uint16_t port = static_cast<uint16_t>(41000 + t);
        for (int round = 0; round < kRounds; ++round) {
          PortMapping m;
          if (w.map(port, &m) != PS::Ok || !m.valid() || m.external_address != kExternal || w.gateway.forward(m.external_port) != port) {
            ++failures;
            continue;
          }
          if (round % 4 == 1 && w.mapper.renew(&m, 900) != PS::Ok) ++failures;
          if (round % 6 == 2) {
            Ipv4Address address;
            if (w.mapper.external_address(w.stack, &address) != PS::Ok || address != kExternal) ++failures;
          }
          if (round % 8 == 3 && t == 0) w.mapper.forget_gateways();   // (in the middle of the others' calls: they find out again)
          if (w.mapper.lost(m)) ++failures;
          (void)w.mapper.known_protocol(w.stack);
          if (w.mapper.unmap(m) != PS::Ok) ++failures;
        }
      });
    }
    for (std::thread& t : threads) t.join();
    std::lock_guard<std::recursive_mutex> lock(w.gateway.m);
    if (failures.load() || !w.gateway.mappings.empty()) printf("  threads with %s: %d failures, %zu mappings left\n", speaks, failures.load(), w.gateway.mappings.size());
    CHECK(failures.load() == 0 && w.gateway.mappings.empty() && w.gateway.maps == w.gateway.unmaps && w.gateway.maps >= kThreads * kRounds);
  }
  {   // six threads and a gateway that speaks nothing: one of them finds out, the others take its word
    World w("", 1);
    std::vector<std::thread> threads;
    std::atomic<int> wrong{0};
    for (int t = 0; t < kThreads; ++t)
      threads.emplace_back([&, t] {
        PortMapping m;
        if (w.map(static_cast<uint16_t>(41000 + t), &m) != PS::NoProtocol) ++wrong;
      });
    for (std::thread& t : threads) t.join();
    CHECK(wrong.load() == 0 && w.gateway.pmp_datagrams == 6);
  }
}

int main() {
  test_pcp_messages();
  test_natpmp_messages();
  test_upnp_texts();
  test_pcp();
  test_natpmp();
  test_upnp();
  test_timing();
  test_epoch();
  test_broken_answers();
  test_threads();
  if (g_failed) {
    printf("PortMappingTest: %d FAILED\n", g_failed.load());
    return 1;
  }
  printf("PortMappingTest: all passed\n");
  return 0;
}
