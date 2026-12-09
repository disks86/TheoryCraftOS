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

// A NAT router for host tests of port mapping (PortMapper): it speaks PCP, NAT-PMP and UPnP IGD as it is told to, keeps the mappings it
// gave, counts what it was asked, and can be made to fail in the ways the protocols name. FakeGateway is the router itself (datagrams in,
// datagrams out; an HTTP request in, its answer out); GatewayUdpSocket, GatewayTcpSocket and GatewayStack put it behind the kernel's
// network interfaces. Usable from several threads.
#pragma once
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/INetworkStack.hpp"

namespace fakegw {

using namespace network;

struct FakeGateway {
  std::recursive_mutex m;
  // What it is like.
  Ipv4Address address = Ipv4Address::make(192, 168, 1, 1);     // on the inside
  Ipv4Address external = Ipv4Address::make(203, 0, 113, 7);    // on the outside
  uint16_t http_port = 5000;
  bool pcp = false, natpmp = false, upnp = false;
  bool pcp_version1 = false;          // PCP, but version 1 only: "unsupported version" to everything else
  int igd_version = 1;                // 1: WANIPConnection:1 with AddPortMapping; 2: WANIPConnection:2 with AddAnyPortMapping too
  bool ppp = false;                   // the service is WANPPPConnection:1
  bool second_service_dead = false;   // (version 2) a WANIPConnection:2 that is not connected stands before the real WANIPConnection:1
  bool url_base = false;              // the description has a URLBase, and the control URL is relative to it
  bool foreign_control = false;       // the control URL is on another host (a description that must not be followed)
  bool answers_rootdevice_only = false;
  bool ssdp_from_other_port = false;  // search answers come from another port than 1900
  std::string description_path = "/rootDesc.xml", control_path = "/ctl/IPConn";
  std::function<uint64_t()> clock_ms; // for the epoch (none: always the same)
  uint32_t epoch_base = 5000;
  uint32_t lifetime_cap = 0;          // mappings get at most this many seconds (0: what was asked)
  std::set<uint16_t> taken;           // external ports somebody else has
  // Faults.
  bool dead = false;                  // nothing is answered at all
  uint32_t drop_datagrams = 0;        // the next n datagrams to port 5351 are lost
  bool http_dead = false;             // connections to the HTTP port are refused
  bool http_stall = false;            // HTTP requests are never answered
  std::deque<uint8_t> pcp_results;    // the result codes of the next MAP requests (0: as it would be)
  std::deque<uint16_t> natpmp_results;      // ... of the next NAT-PMP mapping requests
  uint16_t natpmp_address_result = 0;       // ... of every NAT-PMP address request
  bool no_external_address = false;         // the outside has no address (0.0.0.0 / an empty NewExternalIPAddress)
  std::deque<uint32_t> upnp_errors;         // the error codes of the next AddPortMapping / AddAnyPortMapping requests (0: none)
  uint32_t upnp_address_error = 0, upnp_delete_error = 0;
  bool permanent_only = false;        // 725 to a lease that is not 0
  bool same_port_only = false;        // 724 unless the external port is the internal one
  bool no_add_any = false;            // 401 to AddAnyPortMapping (a version 2 gateway that lacks it)
  bool pcp_without_announce = false;  // ANNOUNCE is answered UNSUPP_OPCODE
  bool pcp_wrong_nonce = false;       // answers carry another nonce
  std::function<void(std::vector<uint8_t>&)> mangle_udp;                  // every answer from port 5351
  std::function<void(std::string&)> mangle_ssdp;                          // every search answer
  std::function<void(const std::string& what, std::string&)> mangle_http; // every HTTP answer; what: "description" or the action
  // What happened.
  struct Entry {
    Ipv4Address client;
    uint16_t internal = 0;
    uint32_t lifetime = 0;
    std::array<uint8_t, 12> nonce{};
    int protocol = 0;   // 1 PCP, 2 NAT-PMP, 3 UPnP
  };
  std::map<uint16_t, Entry> mappings;   // by external port
  int maps = 0, renewals = 0, unmaps = 0, pmp_datagrams = 0, pcp_requests = 0, natpmp_requests = 0, searches = 0, http_requests = 0, descriptions = 0;
  std::vector<std::string> actions;     // the SOAP actions asked for, with their arguments ("AddPortMapping 50000>50000 3600")
  std::vector<uint64_t> pmp_times;      // when each datagram to port 5351 came (clock_ms)

  struct Reply {
    uint16_t from_port;
    std::vector<uint8_t> bytes;
  };

  size_t mapping_count() {
    std::lock_guard<std::recursive_mutex> lock(m);
    return mappings.size();
  }
  // The internal port a connection to `external_port` from the outside is sent on to (0: none).
  uint16_t forward(uint16_t external_port) {
    std::lock_guard<std::recursive_mutex> lock(m);
    auto found = mappings.find(external_port);
    return found == mappings.end() ? 0 : found->second.internal;
  }
  int count_action(const std::string& prefix) {
    std::lock_guard<std::recursive_mutex> lock(m);
    int n = 0;
    for (const std::string& a : actions) n += a.compare(0, prefix.size(), prefix) == 0;
    return n;
  }
  uint32_t epoch() { return epoch_base + static_cast<uint32_t>(clock_ms ? clock_ms() / 1000 : 0); }

  static void put16(std::vector<uint8_t>& out, uint32_t v) { out.push_back(static_cast<uint8_t>(v >> 8)); out.push_back(static_cast<uint8_t>(v)); }
  static void put32(std::vector<uint8_t>& out, uint32_t v) { put16(out, v >> 16); put16(out, v & 0xFFFF); }
  static uint32_t get16(const std::vector<uint8_t>& in, size_t at) { return static_cast<uint32_t>(in[at]) << 8 | in[at + 1]; }
  static uint32_t get32(const std::vector<uint8_t>& in, size_t at) { return get16(in, at) << 16 | get16(in, at + 2); }

  uint16_t free_port(uint16_t wanted) {
    uint16_t port = wanted ? wanted : 1024;
    while (taken.count(port) || mappings.count(port)) port = port == 65535 ? 1024 : static_cast<uint16_t>(port + 1);
    return port;
  }
  std::map<uint16_t, Entry>::iterator find_internal(Ipv4Address client, uint16_t internal) {
    for (auto it = mappings.begin(); it != mappings.end(); ++it)
      if (it->second.client == client && it->second.internal == internal) return it;
    return mappings.end();
  }

  std::vector<uint8_t> pcp_header(uint8_t version, uint8_t opcode, uint8_t result, uint32_t lifetime) {
    std::vector<uint8_t> out{version, static_cast<uint8_t>(0x80 | opcode), 0, result};
    put32(out, lifetime);
    put32(out, epoch());
    out.insert(out.end(), 12, 0);
    return out;
  }

  std::vector<Reply> on_pmp(Ipv4Address from, const std::vector<uint8_t>& data) {
    std::vector<Reply> replies;
    ++pmp_datagrams;
    pmp_times.push_back(clock_ms ? clock_ms() : 0);
    if (drop_datagrams > 0) {
      --drop_datagrams;
      return replies;
    }
    if (data.size() < 2) return replies;
    std::vector<uint8_t> out;
    const uint8_t version = data[0], opcode = data[1];
    if (version == 2 || version == 1) {
      ++pcp_requests;
      if (pcp_version1 && version != 1) {
        out = pcp_header(1, opcode, 1, 0);
      } else if (!pcp) {
        if (!natpmp) return replies;
        out = {0, static_cast<uint8_t>(0x80 | opcode), 0, 1};   // NAT-PMP: unsupported version
        put32(out, epoch());
      } else if (data.size() < 24 || (data.size() & 3)) {
        out = pcp_header(2, opcode, 3, 0);
      } else if (opcode == 0) {
        out = pcp_header(2, 0, pcp_without_announce ? 4 : 0, 0);
      } else if (opcode != 1 || data.size() < 60) {
        out = pcp_header(2, opcode, opcode != 1 ? 4 : 3, 0);
      } else {
        const uint32_t lifetime = get32(data, 4);
        const Ipv4Address client = Ipv4Address::make(data[20], data[21], data[22], data[23]);
        std::array<uint8_t, 12> nonce;
        std::copy(data.begin() + 24, data.begin() + 36, nonce.begin());
        const uint16_t internal = static_cast<uint16_t>(get16(data, 40)), suggested = static_cast<uint16_t>(get16(data, 42));
        uint8_t result = 0;
        uint32_t given = lifetime_cap && lifetime > lifetime_cap ? lifetime_cap : lifetime;
        uint16_t external = 0;
        if (!pcp_results.empty()) {
          result = pcp_results.front();
          pcp_results.pop_front();
        }
        if (result == 0 && client != from) result = 12;
        if (result == 0 && data[36] != 6) result = 9;
        auto found = find_internal(client, internal);
        if (result == 0 && found != mappings.end() && found->second.nonce != nonce) result = 2;
        if (result == 0) {
          if (lifetime == 0) {
            if (found != mappings.end()) {
              mappings.erase(found);
              ++unmaps;
            }
          } else if (found != mappings.end()) {
            external = found->first;
            found->second.lifetime = given;
            ++renewals;
          } else {
            external = free_port(suggested ? suggested : internal);
            Entry e;
            e.client = client;
            e.internal = internal;
            e.lifetime = given;
            e.nonce = nonce;
            e.protocol = 1;
            mappings[external] = e;
            ++maps;
          }
        }
        out = pcp_header(2, 1, result, result ? 30 : given);
        if (pcp_wrong_nonce) nonce[3] ^= 0x40;
        out.insert(out.end(), nonce.begin(), nonce.end());
        out.push_back(data[36]);
        out.insert(out.end(), 3, 0);
        put16(out, internal);
        put16(out, result ? suggested : external);
        if (result || lifetime == 0) {
          out.insert(out.end(), data.begin() + 44, data.begin() + 60);
        } else {
          out.insert(out.end(), 10, 0);
          out.insert(out.end(), 2, 0xFF);
          const Ipv4Address shown = no_external_address ? kAnyAddress : external_address();
          out.insert(out.end(), shown.octets, shown.octets + 4);
        }
      }
    } else if (version == 0) {
      ++natpmp_requests;
      if (!natpmp) {
        if (!pcp) return replies;
        out = pcp_header(2, opcode, 1, 0);   // a PCP server without NAT-PMP: unsupported version
      } else if (opcode == 0) {
        out = {0, 128};
        put16(out, natpmp_address_result);
        put32(out, epoch());
        if (natpmp_address_result == 0) {
          const Ipv4Address shown = no_external_address ? kAnyAddress : external_address();
          out.insert(out.end(), shown.octets, shown.octets + 4);
        }
      } else if (opcode != 2 || data.size() < 12) {
        out = {0, static_cast<uint8_t>(128 | opcode)};
        put16(out, 5);
        put32(out, epoch());
      } else {
        const uint16_t internal = static_cast<uint16_t>(get16(data, 4)), suggested = static_cast<uint16_t>(get16(data, 6));
        const uint32_t lifetime = get32(data, 8);
        uint16_t result = 0, external = 0;
        uint32_t given = lifetime_cap && lifetime > lifetime_cap ? lifetime_cap : lifetime;
        if (!natpmp_results.empty()) {
          result = natpmp_results.front();
          natpmp_results.pop_front();
        }
        if (result == 0) {
          auto found = find_internal(from, internal);
          if (lifetime == 0) {
            if (found != mappings.end()) {
              mappings.erase(found);
              ++unmaps;
            }
          } else if (found != mappings.end()) {
            external = found->first;
            found->second.lifetime = given;
            ++renewals;
          } else {
            external = free_port(suggested ? suggested : internal);
            Entry e;
            e.client = from;
            e.internal = internal;
            e.lifetime = given;
            e.protocol = 2;
            mappings[external] = e;
            ++maps;
          }
        }
        out = {0, 130};
        put16(out, result);
        put32(out, epoch());
        if (result == 0) {
          put16(out, internal);
          put16(out, external);
          put32(out, given);
        }
      }
    } else {
      return replies;
    }
    if (mangle_udp) mangle_udp(out);
    replies.push_back(Reply{5351, out});
    return replies;
  }
  Ipv4Address external_address() const { return external; }

  static std::string address_text(Ipv4Address a) {
    return std::to_string(a.octets[0]) + "." + std::to_string(a.octets[1]) + "." + std::to_string(a.octets[2]) + "." + std::to_string(a.octets[3]);
  }
  std::string service_type() const {
    return ppp ? "urn:schemas-upnp-org:service:WANPPPConnection:1" : igd_version >= 2 ? "urn:schemas-upnp-org:service:WANIPConnection:2" : "urn:schemas-upnp-org:service:WANIPConnection:1";
  }

  std::vector<Reply> on_search(const std::vector<uint8_t>& data) {
    std::vector<Reply> replies;
    const std::string text(data.begin(), data.end());
    if (!upnp || text.compare(0, 9, "M-SEARCH ") != 0 || text.find("\"ssdp:discover\"") == std::string::npos) return replies;
    ++searches;
    const size_t at = text.find("\r\nST:");
    if (at == std::string::npos) return replies;
    size_t start = at + 5;
    while (start < text.size() && text[start] == ' ') ++start;
    const std::string target = text.substr(start, text.find("\r\n", start) - start);
    const bool known = target == "upnp:rootdevice" ||
                       (!answers_rootdevice_only && (target == "urn:schemas-upnp-org:device:InternetGatewayDevice:1" ||
                                                     (igd_version >= 2 && target == "urn:schemas-upnp-org:device:InternetGatewayDevice:2")));
    if (!known) return replies;
    std::string answer = "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nST: " + target + "\r\nUSN: uuid:00000000-0000-0000-0000-000000000001::" + target +
                         "\r\nEXT:\r\nSERVER: Fake/1.0 UPnP/1.1 FakeGateway/1.0\r\nLocation: http://" + address_text(address) + ":" + std::to_string(http_port) +
                         description_path + "\r\n\r\n";
    if (mangle_ssdp) mangle_ssdp(answer);
    replies.push_back(Reply{static_cast<uint16_t>(ssdp_from_other_port ? 40123 : 1900), std::vector<uint8_t>(answer.begin(), answer.end())});
    return replies;
  }

  // A datagram from `from` to port `to_port` of the gateway (or of the SSDP group): what comes back.
  std::vector<Reply> on_datagram(Ipv4Address from, uint16_t to_port, const std::vector<uint8_t>& data) {
    std::lock_guard<std::recursive_mutex> lock(m);
    if (dead) return {};
    if (to_port == 5351) return on_pmp(from, data);
    if (to_port == 1900) return on_search(data);
    return {};
  }

  std::string description() {
    const std::string v = std::to_string(igd_version >= 2 ? 2 : 1);
    auto service = [](const std::string& type, const std::string& control) {
      return "<service><serviceType>" + type + "</serviceType><serviceId>urn:upnp-org:serviceId:X</serviceId><controlURL>" + control +
             "</controlURL><eventSubURL>/evt</eventSubURL><SCPDURL>/scpd.xml</SCPDURL></service>";
    };
    std::string control = url_base ? control_path.substr(1) : control_path;
    if (foreign_control) control = "http://198.51.100.9:5000" + control_path;
    std::string x = "<?xml version=\"1.0\"?>\r\n<!-- a gateway -->\r\n<root xmlns=\"urn:schemas-upnp-org:device-1-0\"><specVersion><major>1</major><minor>0</minor></specVersion>";
    if (url_base) x += "<URLBase>http://" + address_text(address) + ":" + std::to_string(http_port) + "/</URLBase>";
    x += "<device><deviceType>urn:schemas-upnp-org:device:InternetGatewayDevice:" + v + "</deviceType><friendlyName>Fake &amp; Router</friendlyName><serviceList>" +
         service("urn:schemas-upnp-org:service:Layer3Forwarding:1", "/ctl/L3F") + "</serviceList><deviceList><device><deviceType>urn:schemas-upnp-org:device:WANDevice:" + v +
         "</deviceType><serviceList>" + service("urn:schemas-upnp-org:service:WANCommonInterfaceConfig:1", "/ctl/CmnIfCfg") +
         "</serviceList><deviceList><device><deviceType>urn:schemas-upnp-org:device:WANConnectionDevice:" + v + "</deviceType><serviceList>";
    if (second_service_dead) x += service("urn:schemas-upnp-org:service:WANIPConnection:2", "/ctl/Dead");
    x += service(second_service_dead ? "urn:schemas-upnp-org:service:WANIPConnection:1" : service_type(), control);
    x += "</serviceList></device></deviceList></device></deviceList></device></root>\r\n";
    return x;
  }

  static std::string http_answer(const std::string& status, const std::string& body) {
    return "HTTP/1.1 " + status + "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
  }
  static std::string fault(uint32_t code) {
    return http_answer("500 Internal Server Error",
                       "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
                       "<s:Body><s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail><UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>" +
                           std::to_string(code) + "</errorCode><errorDescription>No</errorDescription></UPnPError></detail></s:Fault></s:Body></s:Envelope>\r\n");
  }
  std::string done(const std::string& action, const std::string& service, const std::string& arguments) {
    return http_answer("200 OK", "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                                 "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" + action + "Response xmlns:u=\"" + service + "\">" + arguments +
                                     "</u:" + action + "Response></s:Body></s:Envelope>\r\n");
  }
  static std::string argument(const std::string& body, const std::string& name) {
    const std::string open = "<" + name + ">";
    const size_t at = body.find(open);
    if (at == std::string::npos) return "";
    const size_t end = body.find("</" + name + ">", at);
    return end == std::string::npos ? "" : body.substr(at + open.size(), end - at - open.size());
  }

  // True once `buffered` holds a whole HTTP request.
  static bool http_complete(const std::string& buffered) {
    const size_t head = buffered.find("\r\n\r\n");
    if (head == std::string::npos) return false;
    size_t length = 0;
    const size_t at = buffered.find("Content-Length:");
    if (at != std::string::npos && at < head) length = strtoul(buffered.c_str() + at + 15, nullptr, 10);
    return buffered.size() >= head + 4 + length;
  }

  std::string soap(const std::string& service, const std::string& action, const std::string& body) {
    if (service != service_type() && !(second_service_dead && service == "urn:schemas-upnp-org:service:WANIPConnection:1")) return fault(401);
    if (body.find("<u:" + action + " xmlns:u=\"" + service + "\">") == std::string::npos) return fault(402);
    if (action == "GetExternalIPAddress") {
      actions.push_back(action);
      if (upnp_address_error) return fault(upnp_address_error);
      return done(action, service, "<NewExternalIPAddress>" + (no_external_address ? std::string() : address_text(external)) + "</NewExternalIPAddress>");
    }
    if (action == "AddPortMapping" || action == "AddAnyPortMapping") {
      const bool any = action == "AddAnyPortMapping";
      const std::string external_text = argument(body, "NewExternalPort"), internal_text = argument(body, "NewInternalPort"), lease_text = argument(body, "NewLeaseDuration");
      actions.push_back(action + " " + external_text + ">" + internal_text + " " + lease_text);
      Ipv4Address client;
      if (external_text.empty() || internal_text.empty() || lease_text.empty() || argument(body, "NewProtocol") != "TCP" || argument(body, "NewEnabled") != "1" ||
          !parse_ipv4(StringView(argument(body, "NewInternalClient").c_str()), &client) || !argument(body, "NewRemoteHost").empty())
        return fault(402);
      if (any && (igd_version < 2 || no_add_any)) return fault(401);
      if (!upnp_errors.empty()) {
        const uint32_t error = upnp_errors.front();
        upnp_errors.pop_front();
        if (error) return fault(error);
      }
      uint16_t external = static_cast<uint16_t>(atoi(external_text.c_str()));
      const uint16_t internal = static_cast<uint16_t>(atoi(internal_text.c_str()));
      const uint32_t lease = static_cast<uint32_t>(strtoul(lease_text.c_str(), nullptr, 10));
      if (permanent_only && lease != 0) return fault(725);
      if (same_port_only && external != internal) return fault(724);
      auto found = mappings.find(external);
      const bool mine = found != mappings.end() && found->second.client == client && found->second.internal == internal;
      if (!mine && (taken.count(external) || found != mappings.end())) {
        if (!any) return fault(718);
        external = free_port(external);
      }
      if (mine) {
        found->second.lifetime = lease;
        ++renewals;
      } else {
        Entry e;
        e.client = client;
        e.internal = internal;
        e.lifetime = lease;
        e.protocol = 3;
        mappings[external] = e;
        ++maps;
      }
      return done(action, service, any ? "<NewReservedPort>" + std::to_string(external) + "</NewReservedPort>" : "");
    }
    if (action == "DeletePortMapping") {
      const std::string external_text = argument(body, "NewExternalPort");
      actions.push_back(action + " " + external_text);
      if (upnp_delete_error) return fault(upnp_delete_error);
      auto found = mappings.find(static_cast<uint16_t>(atoi(external_text.c_str())));
      if (found == mappings.end() || argument(body, "NewProtocol") != "TCP") return fault(714);
      mappings.erase(found);
      ++unmaps;
      return done(action, service, "");
    }
    return fault(401);
  }

  // A whole HTTP request: the answer ("" when none comes).
  std::string on_http(const std::string& request) {
    std::lock_guard<std::recursive_mutex> lock(m);
    ++http_requests;
    if (http_stall || dead) return "";
    const size_t line_end = request.find("\r\n"), head = request.find("\r\n\r\n");
    const std::string line = request.substr(0, line_end), body = head == std::string::npos ? "" : request.substr(head + 4);
    std::string answer, what;
    if (request.find("\r\nHost: " + address_text(address) + ":" + std::to_string(http_port) + "\r\n") == std::string::npos) {
      answer = http_answer("400 Bad Request", "");
    } else if (line == "GET " + description_path + " HTTP/1.1") {
      ++descriptions;
      what = "description";
      answer = http_answer("200 OK", description());
    } else if (line == "POST " + control_path + " HTTP/1.1" || (second_service_dead && line == "POST /ctl/Dead HTTP/1.1")) {
      // SOAPAction: "service#action"
      const size_t at = request.find("\r\nSOAPAction: \"");
      const size_t hash = at == std::string::npos ? at : request.find('#', at), quote = hash == std::string::npos ? hash : request.find('"', hash);
      if (quote == std::string::npos || quote > head || request.find("\r\nContent-Type: text/xml") == std::string::npos) {
        answer = http_answer("400 Bad Request", "");
      } else {
        const std::string service = request.substr(at + 15, hash - at - 15);
        what = request.substr(hash + 1, quote - hash - 1);
        if (line == "POST /ctl/Dead HTTP/1.1") {
          actions.push_back("dead " + what);
          answer = what == "GetExternalIPAddress" ? done(what, service, "<NewExternalIPAddress></NewExternalIPAddress>") : fault(501);
        } else {
          answer = soap(service, what, body);
        }
      }
    } else {
      answer = http_answer("404 Not Found", "");
    }
    if (mangle_http) mangle_http(what, answer);
    return answer;
  }
};

// A UDP socket of a machine behind the gateway: what is sent to the gateway (or to the SSDP group) is answered at once.
struct GatewayUdpSocket final : IUdpSocket {
  struct Datagram {
    Ipv4Address from;
    uint16_t port;
    std::vector<uint8_t> bytes;
  };
  FakeGateway& gateway;
  Ipv4Address local;
  std::mutex m;
  std::deque<Datagram> inbox;
  bool closed = false;
  GatewayUdpSocket(FakeGateway& g, Ipv4Address own) : gateway(g), local(own) {}
  uint16_t local_port() const override { return 40001; }
  bool send_to(Ipv4Address address, uint16_t port, ConstByteView data) override {
    const bool group = address == Ipv4Address::make(239, 255, 255, 250);
    if (address != gateway.address && !group) return true;   // (nobody there)
    const std::vector<FakeGateway::Reply> replies = gateway.on_datagram(local, port, std::vector<uint8_t>(data.data(), data.data() + data.size()));
    std::lock_guard<std::mutex> lock(m);
    if (closed) return false;
    for (const FakeGateway::Reply& r : replies) inbox.push_back(Datagram{gateway.address, r.from_port, r.bytes});
    return true;
  }
  bool receive_from(ByteView buffer, Ipv4Address* from_address, uint16_t* from_port, uint32_t* length) override {
    std::lock_guard<std::mutex> lock(m);
    if (inbox.empty()) return false;
    const Datagram& d = inbox.front();
    const size_t n = d.bytes.size() < buffer.size() ? d.bytes.size() : static_cast<size_t>(buffer.size());
    for (size_t i = 0; i < n; ++i) buffer[i] = d.bytes[i];
    if (from_address) *from_address = d.from;
    if (from_port) *from_port = d.port;
    if (length) *length = static_cast<uint32_t>(d.bytes.size());
    inbox.pop_front();
    return true;
  }
  uint32_t pending() const override { return static_cast<uint32_t>(inbox.size()); }
  void close() override {
    std::lock_guard<std::mutex> lock(m);
    closed = true;
    inbox.clear();
  }
};

// A TCP connection to the gateway's HTTP server.
struct GatewayTcpSocket final : ITcpSocket {
  FakeGateway& gateway;
  std::string request, rx;
  bool connected = false, failed_flag = false, eof = false, closed = false;
  explicit GatewayTcpSocket(FakeGateway& g) : gateway(g) {}
  TcpState state() const override { return connected && !failed_flag ? TcpState::Established : TcpState::Closed; }
  bool connect(Ipv4Address address, uint16_t port) override {
    std::lock_guard<std::recursive_mutex> lock(gateway.m);
    if (address == gateway.address && port == gateway.http_port && gateway.upnp && !gateway.http_dead && !gateway.dead) connected = true;
    else failed_flag = true;
    return true;
  }
  bool connect_ip(const IpAddress& address, uint16_t port) override {
    if (address.v6) {
      failed_flag = true;
      return true;
    }
    return connect(address.ipv4, port);
  }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override {
    if (!connected || failed_flag || closed) return 0;
    request.append(reinterpret_cast<const char*>(data.data()), data.size());
    if (!eof && FakeGateway::http_complete(request)) {
      const std::string answer = gateway.on_http(request);
      if (!answer.empty()) {
        rx += answer;
        eof = true;
      }
    }
    return static_cast<uint32_t>(data.size());
  }
  uint32_t receive(ByteView buffer) override {
    const size_t n = rx.size() < buffer.size() ? rx.size() : static_cast<size_t>(buffer.size());
    for (size_t i = 0; i < n; ++i) buffer[i] = static_cast<uint8_t>(rx[i]);
    rx.erase(0, n);
    return static_cast<uint32_t>(n);
  }
  uint32_t available() const override { return static_cast<uint32_t>(rx.size()); }
  uint32_t unsent_or_unacknowledged() const override { return 0; }
  bool is_connected() const override { return connected && !failed_flag; }
  bool peer_closed() const override { return eof && rx.empty(); }
  bool failed() const override { return failed_flag; }
  void close() override { closed = true; }
  void abort() override { failed_flag = true; }
  uint16_t local_port() const override { return 40002; }
  Ipv4Address remote_address() const override { return gateway.address; }
  uint16_t remote_port() const override { return gateway.http_port; }
};

// The gateway's HTTP server for a test network of the listener-and-endpoint kind (tests/FtpTest.cpp): L is that network's listener
// interface, E its endpoint interface, S its socket (with deliver() and end()).
template <typename L, typename E, typename S>
struct GatewayHttpListener final : L {
  struct End final : E {
    FakeGateway& gateway;
    std::string request;
    bool answered = false;
    explicit End(FakeGateway& g) : gateway(g) {}
    void on_bytes(S& socket, const std::string& bytes) override {
      request += bytes;
      if (answered || !FakeGateway::http_complete(request)) return;
      const std::string answer = gateway.on_http(request);
      if (answer.empty()) return;
      answered = true;
      socket.deliver(answer);
      socket.end();
    }
  };
  FakeGateway& gateway;
  explicit GatewayHttpListener(FakeGateway& g) : gateway(g) {}
  std::shared_ptr<E> on_connect(S&) override { return std::make_shared<End>(gateway); }
};

struct GatewayNoResolver final : IDnsResolver {
  struct Query final : IDnsQuery {
    DnsStatus status() const override { return DnsStatus::NotFound; }
    Ipv4Address address() const override { return kAnyAddress; }
    uint32_t ttl_seconds() const override { return 0; }
  };
  allocators::IAllocator& allocator;
  explicit GatewayNoResolver(allocators::IAllocator& a) : allocator(a) {}
  SharedPointer<IDnsQuery> query(StringView) override { return SharedPointer<IDnsQuery>::make_as<Query>(allocator); }
  void clear_cache() override {}
  uint32_t cache_size() const override { return 0; }
};

// The interface of a machine at 192.168.1.50 behind the gateway. The clock moves by `tick` milliseconds at every look, so that a wait
// for an answer that does not come ends after as many looks as it has milliseconds.
struct GatewayStack final : INetworkStack {
  FakeGateway& gateway;
  allocators::IAllocator& allocator;
  kernel::RecursiveMutex stack_mutex;
  GatewayNoResolver resolver;
  mutable std::atomic<uint64_t> clock{100000};
  std::atomic<uint64_t> tick{1};
  Ipv4Address own = Ipv4Address::make(192, 168, 1, 50);
  bool has_gateway = true, has_address = true;
  std::atomic<int> udp_sockets{0}, tcp_sockets{0};
  GatewayStack(FakeGateway& g, allocators::IAllocator& a) : gateway(g), allocator(a), resolver(a) {
    gateway.clock_ms = [this] { return clock.load(); };
  }
  kernel::RecursiveMutex& mutex() override { return stack_mutex; }
  void poll() override {}
  uint64_t now_ms() const override { return clock.fetch_add(tick.load()); }
  IpConfiguration configuration() const override {
    IpConfiguration c;
    if (has_address) {
      c.address = own;
      c.netmask = Ipv4Address::make(255, 255, 255, 0);
      if (has_gateway) c.gateway = gateway.address;
    }
    return c;
  }
  void configure(const IpConfiguration&) override {}
  void start_dhcp() override {}
  const IDhcpClient& dhcp() const override { abort(); }
  bool wait_for_address(uint32_t) override { return true; }
  bool resolve(StringView name, uint32_t, Ipv4Address* address) override { return parse_ipv4(name, address); }
  IDnsResolver& dns() override { return resolver; }
  bool ping(Ipv4Address, uint32_t, uint32_t*) override { return false; }
  SharedPointer<IUdpSocket> udp_open(uint16_t) override {
    ++udp_sockets;
    return SharedPointer<IUdpSocket>::make_as<GatewayUdpSocket>(allocator, gateway, own);
  }
  SharedPointer<ITcpSocket> tcp_open() override {
    ++tcp_sockets;
    return SharedPointer<ITcpSocket>::make_as<GatewayTcpSocket>(allocator, gateway);
  }
};

}  // namespace fakegw
