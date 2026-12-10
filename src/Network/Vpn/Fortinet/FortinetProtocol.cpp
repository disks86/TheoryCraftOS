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

#include "Network/Vpn/Fortinet/FortinetProtocol.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Presentation/Xml.hpp"

namespace network::vpn::fortinet {

namespace xml = presentation::xml;

namespace {

constexpr char kHex[] = "0123456789ABCDEF";
// "GFtype\0clthello\0SVPNCOOKIE\0" and "GFtype\0svrhello\0handshake\0", the NULs among them.
constexpr uint8_t kClientHello[] = {'G', 'F', 't', 'y', 'p', 'e', 0, 'c', 'l', 't', 'h', 'e', 'l', 'l', 'o', 0,
                                    'S', 'V', 'P', 'N', 'C', 'O', 'O', 'K', 'I', 'E', 0};
constexpr uint8_t kServerHello[] = {'G', 'F', 't', 'y', 'p', 'e', 0, 's', 'v', 'r', 'h', 'e', 'l', 'l', 'o', 0,
                                    'h', 'a', 'n', 'd', 's', 'h', 'a', 'k', 'e', 0};

uint32_t load_be16(ConstByteView v, uint64_t at) { return (uint32_t{v[at]} << 8) | v[at + 1]; }

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }
char lower(char c) { return uint32_t(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }

// Where `needle` (lower-case) first appears in `text` at or after `from`, any case; npos if nowhere.
uint64_t find_ci(StringView text, StringView needle, uint64_t from) {
  if (needle.size() > text.size()) return StringView::npos;
  for (uint64_t i = from; i + needle.size() <= text.size(); ++i) {
    bool same = true;
    for (uint64_t k = 0; k < needle.size() && same; ++k) same = lower(text[i + k]) == needle[k];
    if (same) return i;
  }
  return StringView::npos;
}

// The attributes of an HTML tag, `tag` being the text between the tag's name and its '>'.
bool tag_attribute(StringView tag, StringView name, StringView* value) {
  uint64_t at = 0;
  while (at < tag.size()) {
    while (at < tag.size() && (is_space(tag[at]) || tag[at] == '/')) ++at;
    const uint64_t name_start = at;
    while (at < tag.size() && !is_space(tag[at]) && tag[at] != '=' && tag[at] != '/') ++at;
    const StringView attribute = tag.substr(name_start, at - name_start);
    while (at < tag.size() && is_space(tag[at])) ++at;
    StringView found;
    if (at < tag.size() && tag[at] == '=') {
      ++at;
      while (at < tag.size() && is_space(tag[at])) ++at;
      if (at < tag.size() && (tag[at] == '"' || tag[at] == '\'')) {
        const char quote = tag[at++];
        const uint64_t start = at;
        while (at < tag.size() && tag[at] != quote) ++at;
        found = tag.substr(start, at - start);
        if (at < tag.size()) ++at;
      } else {
        const uint64_t start = at;
        while (at < tag.size() && !is_space(tag[at])) ++at;
        found = tag.substr(start, at - start);
      }
    }
    if (attribute.empty()) {
      if (at == name_start) ++at;   // (a stray character: move on)
      continue;
    }
    if (attribute.equals_ignore_case(name)) {
      *value = found;
      return true;
    }
  }
  return false;
}

// The end of the tag that starts at `open` ('<'): the position of its '>' outside quotes, or npos.
uint64_t tag_end(StringView html, uint64_t open) {
  char quote = 0;
  for (uint64_t i = open + 1; i < html.size(); ++i) {
    const char c = html[i];
    if (quote) {
      if (c == quote) quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '>') {
      return i;
    }
  }
  return StringView::npos;
}

// Appends text with tags removed and runs of spaces joined into one.
[[nodiscard]] bool append_plain(String* out, StringView html) {
  bool in_tag = false, space = !out->empty();
  String piece(out->allocator());
  for (char c : html) {
    if (in_tag) {
      in_tag = c != '>';
      continue;
    }
    if (c == '<') {
      in_tag = true;
      space = true;
      continue;
    }
    if (is_space(c)) {
      space = true;
      continue;
    }
    if (space && !piece.empty() && !piece.push_back(' ')) [[unlikely]] return false;
    space = false;
    if (!piece.push_back(c)) [[unlikely]] return false;
  }
  return xml::append_decoded(out, piece.view());
}

[[nodiscard]] bool attribute_uint(const xml::Reader& r, StringView name, uint32_t* out) {
  int64_t v = 0;
  if (!r.attribute_int(name, &v)) return true;   // (absent or not a number: left as it was)
  *out = v < 0 ? 0 : v > 0xFFFFFFFF ? 0xFFFFFFFFu : static_cast<uint32_t>(v);
  return true;
}

bool attribute_flag(const xml::Reader& r, StringView name) {
  StringView v;
  return r.attribute_local(name, &v) && (v.trimmed().equals("1") || v.trimmed().equals_ignore_case("on") || v.trimmed().equals_ignore_case("yes"));
}

// The next name of a list ("a.example,b.example", ';' or spaces between them) from *at on. False when there is none left.
bool next_name(StringView list, uint64_t* at, StringView* name) {
  uint64_t i = *at;
  while (i < list.size() && (list[i] == ',' || list[i] == ';' || is_space(list[i]))) ++i;
  const uint64_t start = i;
  while (i < list.size() && list[i] != ',' && list[i] != ';' && !is_space(list[i])) ++i;
  *at = i;
  *name = list.substr(start, i - start);
  return i > start;
}

// The servers of every <split-dns> rule, which stand in for the tunnel's DNS servers when the configuration names none.
struct SplitDns {
  static constexpr uint32_t kMax = 9;
  IpAddress servers[kMax];
  uint32_t count = 0;
};

[[nodiscard]] bool add_route(TunnelConfig* out, const IpPrefix& prefix, bool excluded) {
  const bool added = excluded ? out->addresses.add_excluded(prefix) : out->addresses.add_route(prefix);
  out->routes_dropped += !added;
  return true;
}

// <ipv4> or <ipv6>: the reader stands at its Start.
[[nodiscard]] bool parse_family(xml::Reader& r, bool v6, TunnelConfig* out, SplitDns* split) {
  const uint32_t depth = r.depth();
  StringView v;
  while (r.next_child(depth)) {
    if (r.is("dns")) {
      if (r.attribute_local(v6 ? "ipv6" : "ip", &v)) {
        IpAddress a;
        a.v6 = v6;
        const bool ok = v6 ? parse_ipv6(v.trimmed(), &a.ipv6) : parse_ipv4(v.trimmed(), &a.ipv4);
        if (!ok) [[unlikely]] return false;
        (void)out->addresses.add_dns(a);   // (a fifth server is left out)
      }
      // (the DNS suffixes: every one of them is resolved inside the tunnel, the first is the search domain)
      if (r.attribute_local("domain", &v)) {
        uint64_t at = 0;
        for (StringView name; next_name(v, &at, &name);) (void)out->addresses.add_domain(name);
      }
    } else if (r.is("split-dns")) {
      // <split-dns domains="a.example,b.example" dnsserver1="10.0.0.1" dnsserver2="10.0.0.2"/>: one rule, its domains to its servers
      // (FortiOS lists dnsserver1 to dnsserver9; openconnect stops at the first one missing, which FortiOS never leaves out).
      ++out->split_dns_rules;
      IpAddress servers[SplitDns::kMax];
      uint32_t server_count = 0;
      for (uint32_t i = 1; i <= SplitDns::kMax; ++i) {
        char attribute[] = "dnsserver0";
        attribute[9] = static_cast<char>('0' + i);
        if (!r.attribute_local(attribute, &v) || v.trimmed().empty()) continue;
        IpAddress a;
        a.v6 = v6;
        const bool ok = v6 ? parse_ipv6(v.trimmed(), &a.ipv6) : parse_ipv4(v.trimmed(), &a.ipv4);
        if (!ok) [[unlikely]] return false;
        servers[server_count++] = a;
        if (split->count < SplitDns::kMax) split->servers[split->count++] = a;
      }
      StringView domains;
      if (!r.attribute_local("domains", &domains) || domains.trimmed().empty()) {
        ++out->split_dns_dropped;   // (servers for no domain: they stand in for the tunnel's own, below)
      } else if (server_count == 0) {
        // (domains with no server of their own: resolved inside the tunnel by its own servers)
        uint64_t at = 0;
        bool kept = false;
        for (StringView name; next_name(domains, &at, &name);) kept |= out->addresses.add_domain(name);
        out->split_dns_dropped += !kept;
      } else if (!out->addresses.add_dns_rule(domains, ArrayView<const IpAddress>(servers, server_count))) {
        ++out->split_dns_dropped;
      }
    } else if (r.is("assigned-addr")) {
      if (!v6 && r.attribute_local("ipv4", &v)) {
        if (!parse_ipv4(v.trimmed(), &out->addresses.ipv4)) [[unlikely]] return false;
        out->addresses.ipv4_prefix = 32;
        out->has_ipv4 = true;
      } else if (v6 && r.attribute_local("ipv6", &v)) {
        if (!parse_ipv6(v.trimmed(), &out->addresses.ipv6)) [[unlikely]] return false;
        uint32_t length = 128;
        if (!attribute_uint(r, "prefix-len", &length) || length > 128) [[unlikely]] return false;
        out->addresses.ipv6_prefix = static_cast<uint8_t>(length);
        out->has_ipv6 = true;
      }
    } else if (r.is("split-tunnel-info")) {
      const bool excluded = attribute_flag(r, "negate");
      const uint32_t info = r.depth();
      while (r.next_child(info)) {
        if (!r.is("addr")) continue;
        IpPrefix p;
        if (v6) {
          uint32_t length = 128;
          if (!r.attribute_local("ipv6", &v) || !parse_ipv6(v.trimmed(), &p.address.ipv6) || !attribute_uint(r, "prefix-len", &length) || length > 128)
            [[unlikely]] {
            ++out->routes_dropped;
            continue;
          }
          p.address.v6 = true;
          p.length = static_cast<uint8_t>(length);
        } else {
          StringView mask_text;
          Ipv4Address mask;
          uint8_t length = 32;
          if (!r.attribute_local("ip", &v) || !parse_ipv4(v.trimmed(), &p.address.ipv4) || !r.attribute_local("mask", &mask_text) ||
              !parse_ipv4(mask_text.trimmed(), &mask) || !netmask_length(mask, &length)) [[unlikely]] {
            ++out->routes_dropped;
            continue;
          }
          p.length = length;
        }
        p.normalize();
        if (!add_route(out, p, excluded)) [[unlikely]] return false;
      }
    }
  }
  return true;
}

[[nodiscard]] bool is_cookie_text(StringView text) {
  if (text.empty() || text.size() > 4096) return false;
  for (char c : text)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F || c == ';' || c == ',' || c == '"' || c == '\\') return false;
  return true;
}

}  // namespace

// ---------------------------------------------------------------- requests

bool append_form_value(String* out, StringView value) {
  for (char c : value) {
    const uint8_t b = static_cast<uint8_t>(c);
    const bool plain = uint32_t((b | 0x20) - 'a') < 26 || uint32_t(b - '0') < 10 || b == '-' || b == '_' || b == '.' || b == '~';
    if (plain) {
      if (!out->push_back(c)) [[unlikely]] return false;
      continue;
    }
    const char escaped[3] = {'%', kHex[b >> 4], kHex[b & 15]};
    if (!out->append(StringView(escaped, 3))) [[unlikely]] return false;
  }
  return true;
}

bool append_form_field(String* out, StringView name, StringView value) {
  if (!out->empty() && !out->push_back('&')) [[unlikely]] return false;
  return out->append(name) && out->push_back('=') && append_form_value(out, value);
}

// ---------------------------------------------------------------- the logincheck answer

bool parse_login_reply(StringView body, LoginReply* out) {
  *out = LoginReply();
  body = body.trimmed();
  uint64_t at = 0;
  while (at < body.size()) {
    const StringView rest = body.substr(at);
    if (rest.starts_with("chal_msg=")) {   // (the message, to the end, commas and all)
      out->chal_msg = rest.substr(9);
      break;
    }
    const uint64_t comma = rest.find(',');
    const StringView pair = comma == StringView::npos ? rest : rest.first(comma);
    at += pair.size() + 1;
    if (pair.trimmed().empty()) continue;
    StringView name, value;
    if (!pair.split_once('=', &name, &value)) [[unlikely]] return false;
    name = name.trimmed();
    if (name.equals("ret")) {
      uint64_t n = 0;
      if (value.empty() || value.size() > 9 || !value.parse_uint(&n)) [[unlikely]] return false;
      out->ret = static_cast<uint32_t>(n);
      out->has_ret = true;
    } else if (name.equals("redir")) {
      out->redir = value;
    } else if (name.equals("reqid")) {
      out->reqid = value;
    } else if (name.equals("polid")) {
      out->polid = value;
    } else if (name.equals("grp")) {
      out->grp = value;
    } else if (name.equals("portal")) {
      out->portal = value;
    } else if (name.equals("peer")) {
      out->peer = value;
    } else if (name.equals("magic")) {
      out->magic = value;
    } else if (name.equals("tokeninfo")) {
      out->tokeninfo = value;
      out->has_tokeninfo = true;
    }
  }
  return out->has_ret;
}

// ---------------------------------------------------------------- the HTML form

bool parse_html_form(StringView html, HtmlForm* out) {
  out->action = out->method = StringView();
  out->prompt.clear();
  out->input_count = 0;
  const uint64_t form = find_ci(html, "<form", 0);
  if (form == StringView::npos) return false;
  const uint64_t form_end = tag_end(html, form);
  if (form_end == StringView::npos) return false;
  const StringView form_tag = html.substr(form + 5, form_end - form - 5);
  (void)tag_attribute(form_tag, "action", &out->action);
  (void)tag_attribute(form_tag, "method", &out->method);
  uint64_t close = find_ci(html, "</form", form_end);
  if (close == StringView::npos) close = html.size();
  uint64_t at = form_end + 1;
  bool prompted = false;
  while (at < close) {
    const uint64_t input = find_ci(html, "<input", at);
    if (input == StringView::npos || input >= close) break;
    if (!prompted) {
      if (!append_plain(&out->prompt, html.substr(at, input - at))) [[unlikely]] return false;
      prompted = true;
    }
    const uint64_t end = tag_end(html, input);
    if (end == StringView::npos) break;
    if (out->input_count >= HtmlForm::kMaxInputs) [[unlikely]] return false;
    HtmlInput& field = out->inputs[out->input_count++];
    const StringView tag = html.substr(input + 6, end - input - 6);
    (void)tag_attribute(tag, "type", &field.type);
    (void)tag_attribute(tag, "name", &field.name);
    (void)tag_attribute(tag, "value", &field.value);
    if (field.type.empty()) field.type = "text";
    at = end + 1;
  }
  if (!prompted && !append_plain(&out->prompt, html.substr(form_end + 1, close - form_end - 1))) [[unlikely]] return false;
  if (out->prompt.size() > 400) out->prompt.truncate(400);
  return true;
}

// ---------------------------------------------------------------- the configuration

bool parse_tunnel_config(StringView text, TunnelConfig* out) {
  *out = TunnelConfig();
  xml::Reader r(text);
  for (;;) {
    const xml::Event e = r.next();
    if (e == xml::Event::Eof) return false;
    if (e == xml::Event::Start) break;
  }
  if (!r.is("sslvpn-tunnel")) return false;
  out->dtls = attribute_flag(r, "dtls");
  SplitDns split;
  const uint32_t depth = r.depth();
  StringView v;
  while (r.next_child(depth)) {
    if (r.is("dtls-config")) {
      if (!attribute_uint(r, "heartbeat-interval", &out->heartbeat_interval) || !attribute_uint(r, "heartbeat-fail-count", &out->heartbeat_fail_count) ||
          !attribute_uint(r, "heartbeat-idle-timeout", &out->heartbeat_idle_timeout) ||
          !attribute_uint(r, "client-hello-timeout", &out->client_hello_timeout)) [[unlikely]]
        return false;
    } else if (r.is("tunnel-method")) {
      if (r.attribute_local("value", &v)) {
        out->ppp_method |= v.trimmed().equals_ignore_case("ppp");
        out->tun_method |= v.trimmed().equals_ignore_case("tun");
      }
    } else if (r.is("fos")) {
      // "FortiOS 7.2.5 build 1517" from major, minor, patch and build (numbers only)
      uint32_t parts[4] = {0, 0, 0, 0};
      static constexpr const char* kParts[4] = {"major", "minor", "patch", "build"};
      bool any = false;
      for (uint32_t i = 0; i < 4; ++i) {
        int64_t n = 0;
        if (r.attribute_int(kParts[i], &n) && n >= 0 && n < 1000000) {
          parts[i] = static_cast<uint32_t>(n);
          any = true;
        }
      }
      if (any) {
        uint32_t n = 0;
        auto put = [&](StringView s) {
          for (char c : s)
            if (n + 1 < sizeof out->fos_version) out->fos_version[n++] = c;
        };
        auto number = [&](uint32_t value) {
          char digits[8];
          uint32_t k = 0;
          do {
            digits[k++] = static_cast<char>('0' + value % 10);
            value /= 10;
          } while (value && k < sizeof digits);
          while (k) put(StringView(&digits[--k], 1));
        };
        put("FortiOS ");
        number(parts[0]);
        put(".");
        number(parts[1]);
        put(".");
        number(parts[2]);
        put(" build ");
        number(parts[3]);
        out->fos_version[n] = 0;
      }
    } else if (r.is("auth-timeout")) {
      if (!attribute_uint(r, "val", &out->auth_timeout)) [[unlikely]] return false;
    } else if (r.is("idle-timeout")) {
      if (!attribute_uint(r, "val", &out->idle_timeout)) [[unlikely]] return false;
    } else if (r.is("auth-ses")) {
      out->reconnect_without_reauth = attribute_flag(r, "tun-connect-without-reauth");
      out->check_source_ip = attribute_flag(r, "check-src-ip");
      if (!attribute_uint(r, "tun-user-ses-timeout", &out->user_session_timeout)) [[unlikely]] return false;
    } else if (r.is("ipv4")) {
      if (!parse_family(r, false, out, &split)) return false;
    } else if (r.is("ipv6")) {
      if (!parse_family(r, true, out, &split)) return false;
    }
  }
  if (r.too_deep()) [[unlikely]] return false;
  // Split DNS: each rule's domains go to its servers (TunnelAddresses::dns_rules); the rules' servers also stand in for the tunnel's own
  // when the configuration names none, as openfortivpn writes them to resolv.conf.
  if (out->addresses.dns_count == 0)
    for (uint32_t i = 0; i < split.count; ++i) (void)out->addresses.add_dns(split.servers[i]);
  // No split routes: everything goes through the tunnel (excluded ones apart).
  out->addresses.default_route = out->addresses.route_count == 0;
  return true;
}

// ---------------------------------------------------------------- framing

void write_frame_header(uint16_t ppp_length, uint8_t out[kFrameHeader]) {
  const uint32_t total = uint32_t{ppp_length} + kFrameHeader;
  out[0] = static_cast<uint8_t>(total >> 8);
  out[1] = static_cast<uint8_t>(total);
  out[2] = static_cast<uint8_t>(kFrameMagic >> 8);
  out[3] = static_cast<uint8_t>(kFrameMagic);
  out[4] = static_cast<uint8_t>(ppp_length >> 8);
  out[5] = static_cast<uint8_t>(ppp_length);
}

int read_frame(ConstByteView stream, ConstByteView* ppp, uint64_t* total) {
  if (stream.size() < kFrameHeader) return 0;
  const uint32_t whole = load_be16(stream, 0), magic = load_be16(stream, 2), length = load_be16(stream, 4);
  if (magic != kFrameMagic || whole != length + kFrameHeader) [[unlikely]] return -1;
  if (stream.size() < whole) return 0;
  *ppp = stream.subview(kFrameHeader, length);
  *total = whole;
  return 1;
}

// ---------------------------------------------------------------- DTLS

bool build_client_hello(StringView cookie, ByteBuffer* out) {
  out->clear();
  if (cookie.empty() || cookie.contains('\0')) [[unlikely]] return false;
  const uint64_t total = 2 + sizeof kClientHello + cookie.size() + 1;
  if (total > 0xFFFF) [[unlikely]] return false;
  const uint8_t length[2] = {static_cast<uint8_t>(total >> 8), static_cast<uint8_t>(total)};
  return out->append(ConstByteView(length)) && out->append(ConstByteView(kClientHello)) && out->append(cookie.bytes()) && out->put8(0);
}

int parse_server_hello(ConstByteView record, StringView* status) {
  if (record.size() < 2 + sizeof kServerHello || load_be16(record, 0) != record.size()) return -1;
  for (uint32_t i = 0; i < sizeof kServerHello; ++i)
    if (record[2 + i] != kServerHello[i]) return -1;
  const ConstByteView rest = record.subview(2 + sizeof kServerHello);
  uint64_t n = 0;
  while (n < rest.size() && rest[n] != 0) ++n;
  *status = StringView(rest.first(n));
  return status->equals("ok") ? 1 : 0;
}

// ---------------------------------------------------------------- single sign-on

bool parse_sso_answer(StringView answer, StringView* cookie, StringView* auth_id) {
  *cookie = *auth_id = StringView();
  answer = answer.trimmed();
  if (answer.empty()) return false;
  // An address (or its query) with id=...
  uint64_t id = StringView::npos;
  for (uint64_t at = answer.find("id="); at != StringView::npos; at = answer.find("id=", at + 1)) {
    if (at == 0 || answer[at - 1] == '?' || answer[at - 1] == '&') {
      id = at + 3;
      break;
    }
  }
  if (id != StringView::npos) {
    uint64_t end = id;
    while (end < answer.size() && answer[end] != '&' && answer[end] != '#') ++end;
    const StringView value = answer.substr(id, end - id);
    if (!is_cookie_text(value)) return false;
    *auth_id = value;
    return true;
  }
  if (answer.contains("://")) return false;   // an address without the id: nothing to use
  StringView value = answer;
  if (answer.size() > 11 && StringView(answer.first(11)).equals_ignore_case("SVPNCOOKIE=")) {
    value = answer.substr(11);
    StringView before, after;
    if (value.split_once(';', &before, &after)) value = before;
    value = value.trimmed();
  }
  if (!is_cookie_text(value)) return false;
  *cookie = value;
  return true;
}

bool parse_https_url(StringView url, StringView* host, uint16_t* port, StringView* path) {
  url = url.trimmed();
  if (url.size() < 9 || !url.first(8).equals_ignore_case("https://")) return false;
  for (char c : url)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) [[unlikely]] return false;
  const StringView rest = url.substr(8);
  *path = StringView("/");
  uint64_t end = 0;
  while (end < rest.size() && rest[end] != '/' && rest[end] != '?' && rest[end] != '#') ++end;
  const StringView authority = rest.first(end);
  if (end < rest.size()) {
    if (rest[end] == '/') *path = rest.substr(end);
    else if (rest[end] == '?') [[unlikely]] return false;   // ("https://host?query": never sent by a FortiGate)
  }
  if (authority.empty() || authority.find('@') != StringView::npos) [[unlikely]] return false;
  StringView h = authority, port_text;
  if (authority.starts_with('[')) {
    const uint64_t close = authority.find(']');
    if (close == StringView::npos || close < 2) [[unlikely]] return false;
    h = authority.substr(1, close - 1);
    const StringView after = authority.substr(close + 1);
    if (!after.empty()) {
      if (!after.starts_with(':')) [[unlikely]] return false;
      port_text = after.substr(1);
      if (port_text.empty()) [[unlikely]] return false;
    }
    Ipv6Address v6;
    if (!parse_ipv6(h, &v6)) [[unlikely]] return false;
  } else {
    const uint64_t colon = authority.find(':');
    if (colon != StringView::npos) {
      h = authority.first(colon);
      port_text = authority.substr(colon + 1);
      if (port_text.empty()) [[unlikely]] return false;
    }
    for (char c : h)
      if (!(uint32_t((c | 0x20) - 'a') < 26 || uint32_t(c - '0') < 10 || c == '-' || c == '.' || c == '_')) [[unlikely]] return false;
  }
  if (h.empty()) [[unlikely]] return false;
  uint64_t n = 443;
  if (!port_text.empty() && (!port_text.parse_uint(&n) || n == 0 || n > 65535)) [[unlikely]] return false;
  *host = h;
  *port = static_cast<uint16_t>(n);
  return true;
}

bool script_redirect(StringView html, StringView* target) {
  static constexpr StringView kMarker("top.location=\"");
  const uint64_t at = html.find(kMarker);
  if (at == StringView::npos) return false;
  const StringView rest = html.substr(at + kMarker.size());
  const uint64_t end = rest.find('"');
  if (end == StringView::npos || end == 0) [[unlikely]] return false;
  const StringView found = rest.first(end);
  for (char c : found)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) [[unlikely]] return false;
  *target = found;
  return true;
}

bool svpn_cookie(StringView set_cookie, StringView* value) {
  StringView first = set_cookie, rest;
  if (!set_cookie.split_once(';', &first, &rest)) first = set_cookie;
  StringView name, v;
  if (!first.split_once('=', &name, &v) || !name.trimmed().equals("SVPNCOOKIE")) return false;
  *value = v.trimmed();
  return true;
}

}  // namespace network::vpn::fortinet
