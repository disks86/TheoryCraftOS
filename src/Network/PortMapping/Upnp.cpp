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

#include "Network/PortMapping/Upnp.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Http/HttpUrl.hpp"
#include "Presentation/Xml.hpp"

namespace network::upnp {

namespace xml = presentation::xml;

namespace {

constexpr StringView kServicePrefix = "urn:schemas-upnp-org:service:";

struct KnownService {
  StringView name;      // after the prefix, before ":version"
  Service first;        // version 1
  Service highest;      // the highest version there is a value for
};
constexpr KnownService kKnownServices[] = {
  {"WANIPConnection", Service::WanIp1, Service::WanIp2},
  {"WANPPPConnection", Service::WanPpp1, Service::WanPpp1},
};

constexpr StringView kSearchTargets[kSearchTargetCount] = {
  "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
  "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
  "upnp:rootdevice",
};

[[nodiscard]] bool append_address(String* out, Ipv4Address address) {
  bool ok = true;
  for (uint32_t i = 0; i < 4; ++i) ok = ok && (i == 0 || out->push_back('.')) && out->append_uint(address.octets[i]);
  return ok;
}

[[nodiscard]] bool append_envelope_start(String* out, Service service, StringView action) {
  return out->append("<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                     "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:") &&
         out->append(action) && out->append(" xmlns:u=\"") && out->append(service_type(service)) && out->append("\">");
}

[[nodiscard]] bool append_envelope_end(String* out, StringView action) {
  return out->append("</u:") && out->append(action) && out->append("></s:Body></s:Envelope>\r\n");
}

[[nodiscard]] bool append_number_argument(String* out, StringView name, uint64_t value) {
  return out->push_back('<') && out->append(name) && out->push_back('>') && out->append_uint(value) && out->append("</") && out->append(name) && out->push_back('>');
}

// A decimal number of at most `most`, and nothing else (blanks around it aside).
[[nodiscard]] bool parse_number(StringView text, uint64_t most, uint64_t* value) {
  text = text.trimmed();
  return text.size() <= 10 && text.parse_uint(value) && *value <= most;
}

}  // namespace

StringView service_type(Service service) {
  switch (service) {
    case Service::WanPpp1: return "urn:schemas-upnp-org:service:WANPPPConnection:1";
    case Service::WanIp1: return "urn:schemas-upnp-org:service:WANIPConnection:1";
    case Service::WanIp2: return "urn:schemas-upnp-org:service:WANIPConnection:2";
    case Service::None: break;
  }
  return StringView();
}

Service service_from_type(StringView type) {
  type = type.trimmed();
  if (!type.starts_with(kServicePrefix)) return Service::None;
  StringView name, version_text;
  if (!type.without_prefix(kServicePrefix.size()).split_once(':', &name, &version_text)) return Service::None;
  uint64_t version = 0;
  if (!parse_number(version_text, 1000, &version) || version == 0) return Service::None;
  for (const KnownService& known : kKnownServices)
    if (name.equals(known.name)) return version == 1 ? known.first : known.highest;
  return Service::None;
}

StringView search_target(uint32_t index) { return index < kSearchTargetCount ? kSearchTargets[index] : StringView(); }

bool append_search(String* out, StringView host, StringView target) {
  return out->append("M-SEARCH * HTTP/1.1\r\nHOST: ") && out->append(host) && out->append("\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: ") && out->append(target) &&
         out->append("\r\n\r\n");
}

bool parse_search_response(StringView datagram, StringView* location) {
  *location = StringView();
  StringView rest = datagram, line;
  if (!rest.next_token('\n', &line)) return false;
  // "HTTP/1.1 200 OK"
  StringView version, status;
  line = line.trimmed();
  if (!line.split_once(' ', &version, &status) || !version.starts_with("HTTP/1.")) return false;
  status = status.trimmed();
  if (!status.starts_with("200") || (status.size() > 3 && status[3] != ' ')) return false;
  while (rest.next_token('\n', &line)) {
    line = line.trimmed();
    if (line.empty()) break;   // the end of the headers
    StringView name, value;
    if (!line.split_once(':', &name, &value)) continue;
    if (name.trimmed().equals_ignore_case("LOCATION") && location->empty()) *location = value.trimmed();
  }
  return !location->empty();
}

bool parse_description(StringView text, StringView url, Description* out) {
  out->count = 0;
  allocators::IAllocator& allocator = out->control[0].allocator();
  HttpUrl from(allocator);
  if (!parse_http_url(url, &from) || from.https) [[unlikely]] return false;
  // The services first (and URLBase, which may stand anywhere among the root's children), then the URLs.
  String base_text(allocator), type(allocator), control(allocator);
  Service found[Description::kMaxServices] = {};
  String found_control[Description::kMaxServices] = {String(allocator), String(allocator), String(allocator), String(allocator)};
  uint32_t found_count = 0;
  xml::Reader reader(text);
  while (reader.next() != xml::Event::Eof) {
    if (reader.event() != xml::Event::Start) continue;
    if (reader.is("URLBase") && base_text.empty()) {
      if (!reader.read_text(&base_text)) [[unlikely]] return false;
      if (reader.event() != xml::Event::End) base_text.clear();   // (the document ends inside it: half a URL is none)
      continue;
    }
    if (!reader.is("service")) continue;
    type.clear();
    control.clear();
    const uint32_t depth = reader.depth();
    while (reader.next_child(depth)) {
      String* into = reader.is("serviceType") ? &type : reader.is("controlURL") ? &control : nullptr;
      if (!into) continue;
      into->clear();
      if (!reader.read_text(into)) [[unlikely]] return false;
      if (reader.event() != xml::Event::End) into->clear();   // (cut short in the middle of it)
    }
    const Service service = service_from_type(type.view());
    if (service == Service::None || control.view().trimmed().empty() || found_count == Description::kMaxServices) continue;
    found[found_count] = service;
    if (!found_control[found_count].assign(control.view().trimmed())) [[unlikely]] return false;
    ++found_count;
  }
  HttpUrl base(allocator);
  const bool has_base = !base_text.view().trimmed().empty() && parse_http_url(base_text.view().trimmed(), &base) && !base.https &&
                        base.host.view().equals_ignore_case(from.host.view());
  // Best first (there are at most four: a selection each time).
  for (uint32_t wanted = static_cast<uint32_t>(Service::WanIp2); wanted >= static_cast<uint32_t>(Service::WanPpp1); --wanted) {
    for (uint32_t i = 0; i < found_count; ++i) {
      if (static_cast<uint32_t>(found[i]) != wanted) continue;
      HttpUrl resolved(allocator);
      if (!resolve_http_reference(has_base ? base : from, found_control[i].view(), &resolved)) continue;
      if (resolved.https || !resolved.host.view().equals_ignore_case(from.host.view())) continue;
      out->control[out->count].clear();
      if (!resolved.assign_text(&out->control[out->count])) [[unlikely]] return false;
      out->service[out->count] = found[i];
      ++out->count;
    }
  }
  return out->count > 0;
}

bool append_soap_action(String* out, Service service, StringView action) {
  return out->push_back('"') && out->append(service_type(service)) && out->push_back('#') && out->append(action) && out->push_back('"');
}

bool append_get_external_address(String* out, Service service) {
  return append_envelope_start(out, service, "GetExternalIPAddress") && append_envelope_end(out, "GetExternalIPAddress");
}

bool append_add_port_mapping(String* out, Service service, bool any, uint16_t external_port, uint16_t internal_port, Ipv4Address client, uint32_t lease_seconds) {
  const StringView action = any ? "AddAnyPortMapping" : "AddPortMapping";
  return append_envelope_start(out, service, action) && out->append("<NewRemoteHost></NewRemoteHost>") && append_number_argument(out, "NewExternalPort", external_port) &&
         out->append("<NewProtocol>TCP</NewProtocol>") && append_number_argument(out, "NewInternalPort", internal_port) && out->append("<NewInternalClient>") &&
         append_address(out, client) && out->append("</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>TheoryCraftOS</NewPortMappingDescription>") &&
         append_number_argument(out, "NewLeaseDuration", lease_seconds) && append_envelope_end(out, action);
}

bool append_delete_port_mapping(String* out, Service service, uint16_t external_port) {
  return append_envelope_start(out, service, "DeletePortMapping") && out->append("<NewRemoteHost></NewRemoteHost>") &&
         append_number_argument(out, "NewExternalPort", external_port) && out->append("<NewProtocol>TCP</NewProtocol>") && append_envelope_end(out, "DeletePortMapping");
}

bool parse_soap_reply(StringView text, StringView action, allocators::IAllocator& allocator, SoapReply* out) {
  *out = SoapReply();
  String value(allocator);
  xml::Reader reader(text);
  while (reader.next() != xml::Event::Eof) {
    if (reader.event() != xml::Event::Start) continue;
    const StringView name = reader.local();
    if (name.size() == action.size() + 8 && name.starts_with(action) && name.ends_with("Response")) {
      out->answered = true;
      continue;
    }
    const bool is_error = name.equals("errorCode"), is_address = name.equals("NewExternalIPAddress"), is_port = name.equals("NewReservedPort");
    if (!is_error && !is_address && !is_port) continue;
    value.clear();
    if (!reader.read_text(&value)) [[unlikely]] return false;
    if (reader.event() != xml::Event::End) break;   // the document ends inside the value: half a number is none
    uint64_t number = 0;
    if (is_error) {
      if (out->error_code == 0 && parse_number(value.view(), 0xFFFFFFFFu, &number)) out->error_code = static_cast<uint32_t>(number);
    } else if (is_address) {
      Ipv4Address address;
      if (!out->has_address && parse_ipv4(value.view().trimmed(), &address)) {
        out->address = address;
        out->has_address = true;
      }
    } else if (!out->has_reserved_port && parse_number(value.view(), 65535, &number)) {
      out->reserved_port = static_cast<uint16_t>(number);
      out->has_reserved_port = true;
    }
  }
  return true;
}

}  // namespace network::upnp
