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

// The texts of UPnP Internet Gateway Device port mapping (the WANIPConnection:1 and WANPPPConnection:1 services of IGD version 1, and
// WANIPConnection:2 of version 2): the SSDP search that finds the gateway's description (UPnP Device Architecture 1.1, section 1.3), the
// description's XML (which names the service's control URL), and the SOAP requests and answers of GetExternalIPAddress, AddPortMapping,
// AddAnyPortMapping (version 2) and DeletePortMapping, with the error codes they fail with. Only the texts: PortMapper.cpp sends them
// (the search over UDP, the rest with the HTTP client). Everything read here comes from the network and is untrusted.
#pragma once
#include "Network/NetworkTypes.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace network::upnp {

constexpr uint16_t kSsdpPort = 1900;
constexpr Ipv4Address kSsdpGroup = Ipv4Address::make(239, 255, 255, 250);

// The services that map ports, the better one having the higher value.
enum class Service : uint8_t { None, WanPpp1, WanIp1, WanIp2 };
// "urn:schemas-upnp-org:service:WANIPConnection:1" and so on ("" for None).
StringView service_type(Service service);
// The service a serviceType names: None for anything else. A version above the ones known counts as the highest known (a later version of
// a service has all that the earlier ones have).
Service service_from_type(StringView type);

// What a search asks for: gateways of version 2 and 1 (a version 2 gateway answers both), and every root device (for the ones that
// answer nothing else).
constexpr uint32_t kSearchTargetCount = 3;
StringView search_target(uint32_t index);

// An M-SEARCH request for `target`, addressed to `host` ("239.255.255.250:1900", or the gateway itself): appended to `out`.
[[nodiscard]] bool append_search(String* out, StringView host, StringView target);
// An answer to a search: true for a "200 OK" that names where the device's description is (*location, a view into the datagram).
[[nodiscard]] bool parse_search_response(StringView datagram, StringView* location);

// The port mapping services a device description offers, best first, with their control URLs in full ("http://192.168.1.1:5000/ctl/IPConn").
struct Description {
  static constexpr uint32_t kMaxServices = 4;
  explicit Description(allocators::IAllocator& a) : control{String(a), String(a), String(a), String(a)} {}
  uint32_t count = 0;
  Service service[kMaxServices] = {};
  String control[kMaxServices];
};
// Reads a description fetched from `url`. Control URLs are taken relative to the description's URLBase if it has one on the same host,
// else to `url`; one that leads to another host, or is not http, is left out (a description must not be able to send requests
// elsewhere). False if there is no port mapping service in it, or memory ran out.
[[nodiscard]] bool parse_description(StringView xml, StringView url, Description* out);

// --- SOAP. The body of a request for `service` (appended to `out`), and the value of its SOAPAction header.
[[nodiscard]] bool append_soap_action(String* out, Service service, StringView action);
[[nodiscard]] bool append_get_external_address(String* out, Service service);
// `any`: AddAnyPortMapping (WANIPConnection:2), which picks another external port by itself when the one asked for is taken.
// lease 0: until removed.
[[nodiscard]] bool append_add_port_mapping(String* out, Service service, bool any, uint16_t external_port, uint16_t internal_port, Ipv4Address client, uint32_t lease_seconds);
[[nodiscard]] bool append_delete_port_mapping(String* out, Service service, uint16_t external_port);

// Error codes of the actions (UPnP Device Architecture 3.3.2, IGD's WANIPConnection 2.4.16 and following).
constexpr uint32_t kErrorInvalidAction = 401, kErrorInvalidArguments = 402, kErrorActionFailed = 501, kErrorNotImplemented = 602, kErrorNotAuthorized = 606,
                   kErrorNoSuchEntry = 714, kErrorWildcardNotPermittedInSource = 715, kErrorWildcardNotPermittedInExternalPort = 716,
                   kErrorConflictInMappingEntry = 718, kErrorSamePortValuesRequired = 724, kErrorOnlyPermanentLeases = 725,
                   kErrorRemoteHostOnlyWildcard = 726, kErrorExternalPortOnlyWildcard = 727, kErrorNoPortMapsAvailable = 728,
                   kErrorConflictWithOtherMechanisms = 729;

struct SoapReply {
  bool answered = false;            // the body holds the action's response element
  uint32_t error_code = 0;          // of a fault (0: none)
  bool has_address = false;         // NewExternalIPAddress, an IPv4 address
  Ipv4Address address = kAnyAddress;
  bool has_reserved_port = false;   // NewReservedPort
  uint16_t reserved_port = 0;
};
// Reads the answer to `action`. False only when memory ran out: a body that is not an answer leaves `answered` false and no error code.
[[nodiscard]] bool parse_soap_reply(StringView xml, StringView action, allocators::IAllocator& allocator, SoapReply* out);

}  // namespace network::upnp
