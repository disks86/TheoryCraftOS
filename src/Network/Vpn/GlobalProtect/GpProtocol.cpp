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

#include "Network/Vpn/GlobalProtect/GpProtocol.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/X509.hpp"
#include "Network/Checksum.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Presentation/Xml.hpp"

namespace network::vpn::globalprotect {

namespace xml = presentation::xml;

namespace {

constexpr char kHex[] = "0123456789abcdef";

int hex_value(char c) {
  if (static_cast<uint32_t>(c - '0') < 10) return c - '0';
  const char l = static_cast<char>(c | 0x20);
  if (static_cast<uint32_t>(l - 'a') < 6) return l - 'a' + 10;
  return -1;
}

bool unreserved(char c) {
  const uint8_t u = static_cast<uint8_t>(c);
  return static_cast<uint32_t>(u - '0') < 10 || static_cast<uint32_t>((u | 0x20) - 'a') < 26 || c == '-' || c == '_' || c == '.' || c == '~';
}

void put16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}
void put32(uint8_t* p, uint32_t v) {
  put16(p, v >> 16);
  put16(p + 2, v);
}
uint32_t get16(ConstByteView v, uint64_t at) { return (uint32_t{v[at]} << 8) | v[at + 1]; }
uint32_t get32(ConstByteView v, uint64_t at) { return (get16(v, at) << 16) | get16(v, at + 2); }

// Moves to the document's root element; false if there is none (not XML).
bool to_root(xml::Reader& r) {
  for (;;) {
    const xml::Event e = r.next();
    if (e == xml::Event::Eof) return false;
    if (e == xml::Event::Start) return true;
  }
}

// The reader ended the loop over an element's children at that element's End, not at the end of the input: the document was not cut
// short. (Reader is lenient and ends a truncated document as if it were complete.)
bool closed(const xml::Reader& r) { return r.event() == xml::Event::End && !r.too_deep(); }

// The text of the element the reader stands at, trimmed, into *out (replacing it).
bool take_text(xml::Reader& r, String* out) {
  out->clear();
  String raw(out->allocator());
  if (!r.read_text(&raw)) [[unlikely]] return false;
  return out->assign(raw.view().trimmed());
}

bool parse_number(StringView s, uint32_t* out) {
  s = s.trimmed();
  uint64_t v = 0;
  if (s.empty() || s.size() > 10 || !s.parse_uint(&v) || v > 0xFFFFFFFFull) return false;
  *out = static_cast<uint32_t>(v);
  return true;
}

bool parse_address(StringView s, IpAddress* out) {
  s = s.trimmed();
  Ipv4Address v4;
  Ipv6Address v6;
  if (parse_ipv4(s, &v4)) {
    *out = IpAddress(v4);
    return true;
  }
  if (parse_ipv6(s, &v6)) {
    *out = IpAddress(v6);
    return true;
  }
  return false;
}

// A JavaScript string after `name` and '=' ("var respStatus = \"Challenge\";"), with \-escapes undone. False if it is not there.
bool js_string(StringView body, StringView name, String* out) {
  out->clear();
  const uint64_t at = body.find(name);
  if (at == StringView::npos) return false;
  uint64_t i = at + name.size();
  while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
  if (i >= body.size() || body[i] != '=') return false;
  ++i;
  while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
  if (i >= body.size() || (body[i] != '"' && body[i] != '\'')) return false;
  const char quote = body[i++];
  for (; i < body.size(); ++i) {
    char c = body[i];
    if (c == quote) return true;
    if (c == '\n') return false;
    if (c == '\\' && i + 1 < body.size()) {
      c = body[++i];
      if (c == 'n') c = '\n';
      else if (c == 't') c = '\t';
    }
    if (!out->push_back(c)) [[unlikely]] return false;
  }
  return false;   // (no closing quote)
}

// The value of a JavaScript assignment "name = 1;" (a number, or a number in quotes): the first place `name` stands alone (not as part of a
// longer name) followed by a single '='. False if there is none or the value is not a number.
bool js_number(StringView body, StringView name, uint32_t* out) {
  auto identifier = [](char c) { return uint32_t((c | 0x20) - 'a') < 26 || uint32_t(c - '0') < 10 || c == '_' || c == '$'; };
  for (uint64_t from = 0; from < body.size();) {
    const uint64_t at = body.substr(from).find(name);
    if (at == StringView::npos) return false;
    const uint64_t start = from + at;
    from = start + 1;
    uint64_t i = start + name.size();
    if ((start > 0 && (identifier(body[start - 1]) || body[start - 1] == '.')) || (i < body.size() && identifier(body[i]))) continue;
    while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
    if (i >= body.size() || body[i] != '=' || (i + 1 < body.size() && body[i + 1] == '=')) continue;
    ++i;
    while (i < body.size() && (body[i] == ' ' || body[i] == '\t' || body[i] == '"' || body[i] == '\'')) ++i;
    uint64_t end = i;
    while (end < body.size() && end - i < 10 && uint32_t(body[end] - '0') < 10) ++end;
    if (end == i) return false;
    uint64_t v = 0;
    if (!body.substr(i, end - i).parse_uint(&v) || v > 0xFFFFFFFFull) return false;
    *out = static_cast<uint32_t>(v);
    return true;
  }
  return false;
}

// The text between "<name>" and the next "</" anywhere in `text` (the SAML result's page carries it inside an HTML comment, where an XML
// reader does not look), trimmed; false if it is not there.
bool raw_tag(StringView text, StringView name, StringView* value) {
  for (uint64_t from = 0; from < text.size();) {
    const uint64_t at = text.substr(from).find(name);
    if (at == StringView::npos) return false;
    const uint64_t start = from + at;
    from = start + 1;
    if (start == 0 || text[start - 1] != '<' || start + name.size() >= text.size() || text[start + name.size()] != '>') continue;
    const uint64_t open = start + name.size() + 1;
    const uint64_t close = text.substr(open).find("</");
    if (close == StringView::npos) return false;
    *value = text.substr(open, close).trimmed();
    return true;
  }
  return false;
}

// The value of the first header called `name` (any case) in "Name: value\r\n" lines, trimmed; false if there is none.
bool header_line(StringView headers, StringView name, StringView* value) {
  StringView rest = headers;
  while (!rest.empty()) {
    const uint64_t end = rest.find('\n');
    StringView line = end == StringView::npos ? rest : rest.first(end);
    rest = end == StringView::npos ? StringView() : rest.substr(end + 1);
    StringView n, v;
    if (!line.split_once(':', &n, &v)) continue;
    if (n.trimmed().equals_ignore_case(name)) {
      *value = v.trimmed();
      return true;
    }
  }
  return false;
}

bool hex_key(StringView text, uint32_t bits, uint8_t* out, uint32_t capacity, uint32_t* length) {
  text = text.trimmed();
  if (text.starts_with("0x") || text.starts_with("0X")) text = text.substr(2);
  if ((bits & 7) != 0 || bits / 8 > capacity || text.size() != uint64_t{bits} / 4) return false;
  for (uint32_t i = 0; i < bits / 8; ++i) {
    const int hi = hex_value(text[2 * i]), lo = hex_value(text[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>(hi << 4 | lo);
  }
  *length = bits / 8;
  return true;
}

bool parse_spi(StringView text, uint32_t* out) {
  text = text.trimmed();
  if (text.starts_with("0x") || text.starts_with("0X")) text = text.substr(2);
  if (text.empty() || text.size() > 8) return false;
  uint32_t v = 0;
  for (char c : text) {
    const int d = hex_value(c);
    if (d < 0) return false;
    v = v << 4 | static_cast<uint32_t>(d);
  }
  if (v < 256) return false;   // (RFC 4303 2.1: 1..255 are reserved, 0 is never sent)
  *out = v;
  return true;
}

// <ekey-c2s><bits>128</bits><val>hex</val></ekey-c2s>
bool read_key(xml::Reader& r, allocators::IAllocator& a, uint8_t* out, uint32_t capacity, uint32_t* length) {
  const uint32_t depth = r.depth();
  uint32_t bits = 0;
  bool have_bits = false;
  String value(a);
  while (r.next_child(depth)) {
    String t(value.allocator());
    if (r.is("bits")) {
      if (!take_text(r, &t)) [[unlikely]] return false;
      have_bits = parse_number(t.view(), &bits);
    } else if (r.is("val")) {
      if (!take_text(r, &value)) [[unlikely]] return false;
    }
  }
  const bool ok = have_bits && hex_key(value.view(), bits, out, capacity, length);
  value.wipe();
  return ok;
}

}  // namespace

// ---------------------------------------------------------------- form encoding

bool append_encoded(String* out, StringView text) {
  for (char c : text) {
    bool ok;
    if (unreserved(c)) {
      ok = out->push_back(c);
    } else if (c == ' ') {
      ok = out->push_back('+');
    } else {
      const uint8_t u = static_cast<uint8_t>(c);
      const char e[3] = {'%', static_cast<char>("0123456789ABCDEF"[u >> 4]), static_cast<char>("0123456789ABCDEF"[u & 15])};
      ok = out->append(StringView(e, 3));
    }
    if (!ok) [[unlikely]] return false;
  }
  return true;
}

bool append_form(String* out, StringView name, StringView value) {
  if (!out->empty() && !out->push_back('&')) [[unlikely]] return false;
  return append_encoded(out, name) && out->push_back('=') && append_encoded(out, value);
}

bool append_decoded_form(String* out, StringView text) {
  for (uint64_t i = 0; i < text.size(); ++i) {
    char c = text[i];
    if (c == '+') {
      c = ' ';
    } else if (c == '%') {
      if (i + 2 >= text.size()) [[unlikely]] return false;
      const int hi = hex_value(text[i + 1]), lo = hex_value(text[i + 2]);
      if (hi < 0 || lo < 0) [[unlikely]] return false;
      c = static_cast<char>(hi << 4 | lo);
      i += 2;
    }
    if (!out->push_back(c)) [[unlikely]] return false;
  }
  return true;
}

// ---------------------------------------------------------------- options

bool Options::listed(StringView list, StringView name) {
  StringView token;
  while (list.next_token(',', &token))
    if (token.trimmed().equals(name)) return true;
  return false;
}

bool Options::set(StringView name, StringView value) {
  for (uint64_t i = 0; i < items_.count(); ++i) {
    if (!items_[i]->name.view().equals(name)) continue;
    if (value.empty()) {
      items_[i]->value.wipe();
      return items_.remove_at(i);
    }
    items_[i]->value.wipe();
    return items_[i]->value.assign(value);
  }
  if (value.empty()) return true;
  UniquePointer<Item> item = UniquePointer<Item>::make(allocator_, allocator_);
  if (!item || !item->name.assign(name) || !item->value.assign(value)) [[unlikely]] return false;
  return items_.push_back(util::move(item));
}

StringView Options::get(StringView name) const {
  for (const UniquePointer<Item>& item : items_)
    if (item->name.view().equals(name)) return item->value.view();
  return StringView();
}

bool Options::append_to(String* out, StringView only, StringView except) const {
  for (const UniquePointer<Item>& item : items_) {
    const StringView name = item->name.view();
    if (!only.empty() && !listed(only, name)) continue;
    if (!except.empty() && listed(except, name)) continue;
    if (!append_form(out, name, item->value.view())) [[unlikely]] return false;
  }
  return true;
}

bool Options::assign(const Options& other) {
  wipe();
  for (const UniquePointer<Item>& item : other.items_)
    if (!set(item->name.view(), item->value.view())) [[unlikely]] return false;
  return true;
}

void Options::wipe() {
  for (UniquePointer<Item>& item : items_) item->value.wipe();
  items_.clear();
}

// ---------------------------------------------------------------- answers

bool element_text(StringView document, StringView name, String* out) {
  out->clear();
  xml::Reader r(document);
  for (;;) {
    const xml::Event e = r.next();
    if (e == xml::Event::Eof) return true;
    if (e == xml::Event::Start && r.is(name)) return take_text(r, out);
  }
}

bool parse_prelogin(StringView document, Prelogin* out) {
  xml::Reader r(document);
  if (!to_root(r) || !r.is("prelogin-response")) return false;
  const uint32_t depth = r.depth();
  while (r.next_child(depth)) {
    String* target = r.is("status") ? &out->status
                     : r.is("msg") ? &out->message
                     : r.is("authentication-message") ? &out->auth_message
                     : r.is("username-label") ? &out->username_label
                     : r.is("password-label") ? &out->password_label
                     : r.is("region") ? &out->region
                     : r.is("saml-auth-method") ? &out->saml_method
                     : r.is("saml-request") ? &out->saml_request
                     : r.is("ccusername") ? &out->cc_username
                     : nullptr;
    if (target && !take_text(r, target)) [[unlikely]] return false;
  }
  return closed(r) && !out->status.empty();
}

bool classify_answer(StringView body, Answer* out) {
  out->kind = AnswerKind::Document;
  out->message.clear();
  out->input.clear();
  xml::Reader r(body);
  bool html = false;
  if (to_root(r)) {
    if (r.is("response")) {
      StringView status;
      const bool error_status = r.attribute_local("status", &status) && status.trimmed().equals_ignore_case("error");
      const uint32_t depth = r.depth();
      bool has_error = false;
      while (r.next_child(depth)) {
        if (r.is("error")) {
          has_error = true;
          if (!take_text(r, &out->message)) [[unlikely]] return false;
        }
      }
      if (error_status || has_error) {
        out->kind = AnswerKind::Error;
        if (out->message.empty() && !out->message.assign("the server answered with an error")) [[unlikely]] return false;
      }
      return true;
    }
    if (r.is("prelogin-response")) {
      Prelogin p(out->message.allocator());
      if (!parse_prelogin(body, &p)) return true;
      if (!p.success()) {
        out->kind = AnswerKind::Error;
        return out->message.assign(p.message.empty() ? StringView("the server refused the sign-in") : p.message.view());
      }
      return true;
    }
    if (r.is("challenge")) {
      const uint32_t depth = r.depth();
      while (r.next_child(depth)) {
        if (r.is("respmsg") && !take_text(r, &out->message)) [[unlikely]] return false;
        if (r.is("inputstr") && !take_text(r, &out->input)) [[unlikely]] return false;
      }
      out->kind = AnswerKind::Challenge;
      return true;
    }
    html = r.is("html");
    if (!html) return true;
  }
  // The old pages: JavaScript, bare or in an HTML body. The login page shows its change-password form (passwd, new-passwd,
  // confirm-new-passwd) when the server sets isChangePasswdForm to 1: the password has expired, whatever respStatus says.
  uint32_t change = 0;
  if (js_number(body, "isChangePasswdForm", &change) && change == 1) {
    out->kind = AnswerKind::PasswordChange;
    if (!js_string(body, "changePasswordMsg", &out->message) || out->message.view().trimmed().empty()) (void)js_string(body, "respMsg", &out->message);
    (void)js_string(body, "inputStr.value", &out->input);
    return true;
  }
  String status(out->message.allocator());
  if (!js_string(body, "respStatus", &status)) return true;
  (void)js_string(body, "respMsg", &out->message);
  (void)js_string(body, "inputStr.value", &out->input);
  if (status.view().trimmed().equals_ignore_case("Challenge")) {
    out->kind = AnswerKind::Challenge;
  } else if (status.view().trimmed().equals_ignore_case("Error")) {
    out->kind = AnswerKind::Error;
    if (out->message.empty() && !out->message.assign("the server refused the sign-in")) [[unlikely]] return false;
  }
  return true;
}

bool error_means_no_such_server(StringView error) {
  return error.contains("portal does not exist") || error.contains("gateway does not exist");
}

bool error_means_refused(StringView error) {
  return error.contains("Invalid authentication cookie") || error.contains("Portal name not found") ||
         error.contains("Valid client certificate is required") || error.contains("Allow Automatic Restoration of SSL VPN is disabled");
}

bool parse_login(StringView document, Options* session, Options* info, const char** why) {
  // (index in <application-desc>, its name; `save`: part of the session sent back with every request)
  static constexpr struct {
    const char* name;
    bool save;
  } kArgs[] = {{nullptr, false},
               {"authcookie", true},
               {"persistent-cookie", false},
               {"portal", true},
               {"user", true},
               {"authentication-source", false},
               {"configuration", false},
               {"domain", true},
               {nullptr, false},
               {nullptr, false},
               {nullptr, false},
               {nullptr, false},
               {"connection-type", false},
               {"password-expiration-days", false},
               {"clientVer", false},
               {"preferred-ip", true},
               {"portal-userauthcookie", false},
               {"portal-prelogonuserauthcookie", false},
               {"preferred-ipv6", true}};
  *why = nullptr;
  xml::Reader r(document);
  if (!to_root(r) || !r.is("jnlp")) {
    *why = "the gateway's sign-in answer is no JNLP";
    return false;
  }
  const uint32_t root = r.depth();
  bool found = false;
  while (!found && r.next_child(root)) {
    if (!r.is("application-desc")) continue;
    found = true;
    const uint32_t depth = r.depth();
    uint32_t index = 0;
    String value(session->allocator());
    while (r.next_child(depth)) {
      if (!r.is("argument")) continue;
      if (!take_text(r, &value)) [[unlikely]] {
        *why = "out of memory";
        return false;
      }
      const StringView v = value.view();
      if (index < sizeof kArgs / sizeof kArgs[0] && kArgs[index].name && !v.empty() && !v.equals("(null)") && !v.equals("-1")) {
        Options* target = kArgs[index].save ? session : info;
        if (!target->set(kArgs[index].name, v)) [[unlikely]] {
          *why = "out of memory";
          return false;
        }
      }
      value.wipe();
      ++index;
    }
    if (!closed(r)) {
      *why = "the gateway's JNLP is cut short";
      return false;
    }
  }
  if (!found) {
    *why = "the gateway's JNLP has no arguments";
    return false;
  }
  if (!session->has("authcookie")) {
    *why = "the gateway signed in but gave no authcookie";
    return false;
  }
  if (!session->has("user")) {
    *why = "the gateway's answer names no user";
    return false;
  }
  if (!info->has("connection-type") || !info->has("clientVer")) {
    *why = "the gateway's answer lacks the connection type or the client version";
    return false;
  }
  return true;
}

namespace {

// One <entry name="host[:port]"> of a gateway list, with its description and its priority for `region` (a priority-rule for the region
// wins over one for "Any", which wins over the entry's own <priority>). The reader stands at the entry. Null with *ok true: an entry
// without a name (left out); *ok false: out of memory.
UniquePointer<PortalGateway> read_gateway_entry(xml::Reader& r, StringView region, allocators::IAllocator& a, bool* ok) {
  *ok = true;
  StringView raw;
  if (!r.attribute_local("name", &raw)) return UniquePointer<PortalGateway>();
  UniquePointer<PortalGateway> g = UniquePointer<PortalGateway>::make(a, a);
  String name(a), t(a);
  if (!g || !xml::append_decoded(&name, raw) || !g->name.assign(name.view().trimmed())) [[unlikely]] {
    *ok = false;
    return UniquePointer<PortalGateway>();
  }
  bool region_matched = false;
  const uint32_t d4 = r.depth();
  while (r.next_child(d4)) {
    if (r.is("description")) {
      if (!take_text(r, &g->description)) [[unlikely]] {
        *ok = false;
        return UniquePointer<PortalGateway>();
      }
    } else if (r.is("priority")) {
      if (!take_text(r, &t)) [[unlikely]] {
        *ok = false;
        return UniquePointer<PortalGateway>();
      }
      uint32_t v = 0;
      if (!region_matched && !g->has_priority && parse_number(t.view(), &v)) {
        g->priority = v;
        g->has_priority = true;
      }
    } else if (r.is("priority-rule")) {
      const uint32_t d5 = r.depth();
      while (r.next_child(d5)) {
        if (!r.is("entry")) continue;
        StringView rule_raw;
        String rule(a);
        if (!r.attribute_local("name", &rule_raw) || !xml::append_decoded(&rule, rule_raw)) continue;
        const bool exact = !region.empty() && rule.view().trimmed().equals_ignore_case(region.trimmed());
        const bool any = rule.view().trimmed().equals_ignore_case("Any");
        if (!exact && !any) continue;
        const uint32_t d6 = r.depth();
        while (r.next_child(d6)) {
          if (!r.is("priority")) continue;
          if (!take_text(r, &t)) [[unlikely]] {
            *ok = false;
            return UniquePointer<PortalGateway>();
          }
          uint32_t v = 0;
          if (!parse_number(t.view(), &v)) continue;
          // a rule for this region wins over "Any"; the first of each counts
          if (exact && !region_matched) {
            g->priority = v;
            g->has_priority = true;
            region_matched = true;
          } else if (any && !region_matched && !g->has_priority) {
            g->priority = v;
            g->has_priority = true;
          }
        }
      }
    }
  }
  if (g->name.empty()) return UniquePointer<PortalGateway>();
  return g;
}

// A host name as the detection may name one: letters, digits, '-', '_' and '.', at most 253 characters.
bool detection_host_ok(StringView host) {
  if (host.empty() || host.size() > 253) return false;
  for (char c : host)
    if (!(uint32_t((c | 0x20) - 'a') < 26 || uint32_t(c - '0') < 10 || c == '-' || c == '_' || c == '.')) return false;
  return true;
}

// An address the detection may name: not unspecified, loopback or multicast.
bool detection_address_ok(const IpAddress& a) {
  if (a.v6) {
    bool loopback = a.ipv6.bytes[15] == 1;
    for (uint32_t i = 0; i < 15; ++i) loopback &= a.ipv6.bytes[i] == 0;
    return !a.ipv6.is_unspecified() && !loopback && a.ipv6.bytes[0] != 0xFF;
  }
  const uint8_t first = a.ipv4.octets[0];
  return !a.ipv4.is_unspecified() && first != 127 && (first & 0xF0) != 0xE0;
}

// Adds one detection target when both halves are there and valid (and none of that family is there yet). False if memory ran out.
bool add_detection(StringView address, StringView host, PortalConfig* out, allocators::IAllocator& a) {
  IpAddress ip;
  address = address.trimmed();
  host = host.trimmed();
  if (address.empty() || host.empty() || !parse_address(address, &ip) || !detection_address_ok(ip) || !detection_host_ok(host)) return true;
  for (const UniquePointer<InternalHostCheck>& c : out->internal_checks)
    if (c->address.v6 == ip.v6) return true;
  UniquePointer<InternalHostCheck> check = UniquePointer<InternalHostCheck>::make(a, a);
  if (!check || !check->host.assign(host)) [[unlikely]] return false;
  check->address = ip;
  return out->internal_checks.push_back(util::move(check));
}

}  // namespace

bool parse_portal_config(StringView document, StringView region, PortalConfig* out) {
  constexpr uint32_t kMaxGateways = 64;
  allocators::IAllocator& a = out->portal_name.allocator();
  xml::Reader r(document);
  if (!to_root(r) || !r.is("policy")) return false;
  const uint32_t root = r.depth();
  String t(a);
  while (r.next_child(root)) {
    if (r.is("portal-name")) {
      if (!take_text(r, &out->portal_name)) [[unlikely]] return false;
    } else if (r.is("portal-userauthcookie") || r.is("portal-prelogonuserauthcookie")) {
      String& target = r.is("portal-userauthcookie") ? out->userauthcookie : out->prelogon_cookie;
      if (!take_text(r, &target)) [[unlikely]] return false;
      if (target.view().equals_ignore_case("empty")) target.clear();
    } else if (r.is("hip-collection")) {
      const uint32_t d = r.depth();
      while (r.next_child(d))
        if (r.is("hip-report-interval")) {
          if (!take_text(r, &t)) [[unlikely]] return false;
          uint32_t v = 0;
          if (parse_number(t.view(), &v)) out->hip_interval = v;
        }
    } else if (r.is("internal-host-detection") || r.is("internal-host-detection-v6")) {
      // <ip-address> and <host> (and in the first, <ipv6-address> and <ipv6-host>)
      String ip4(a), host4(a), ip6(a), host6(a);
      const uint32_t d = r.depth();
      while (r.next_child(d)) {
        String* target = r.is("ip-address") ? &ip4 : r.is("host") ? &host4 : r.is("ipv6-address") ? &ip6 : r.is("ipv6-host") ? &host6 : nullptr;
        if (target && !take_text(r, target)) [[unlikely]] return false;
      }
      if (!add_detection(ip4.view(), host4.view(), out, a) || !add_detection(ip6.view(), host6.view(), out, a)) [[unlikely]] return false;
    } else if (r.is("gateways")) {
      const uint32_t d = r.depth();
      while (r.next_child(d)) {
        const bool external = r.is("external");
        if (!external && !r.is("internal")) continue;
        List<UniquePointer<PortalGateway>>& list = external ? out->gateways : out->internal_gateways;
        const uint32_t d2 = r.depth();
        while (r.next_child(d2)) {
          if (!r.is("list")) continue;
          const uint32_t d3 = r.depth();
          while (r.next_child(d3)) {
            if (!r.is("entry")) continue;
            bool ok = true;
            UniquePointer<PortalGateway> g = read_gateway_entry(r, region, a, &ok);
            if (!ok) [[unlikely]] return false;
            if (!g || list.count() >= kMaxGateways) continue;
            if (!list.push_back(util::move(g))) [[unlikely]] return false;
          }
        }
      }
    }
  }
  return closed(r);
}

void EspParameters::wipe() {
  ipsec::wipe_bytes(ByteView(c2s_encryption));
  ipsec::wipe_bytes(ByteView(s2c_encryption));
  ipsec::wipe_bytes(ByteView(c2s_integrity));
  ipsec::wipe_bytes(ByteView(s2c_integrity));
  c2s_encryption_bytes = s2c_encryption_bytes = c2s_integrity_bytes = s2c_integrity_bytes = 0;
  present = usable = false;
}

bool parse_gateway_config(StringView document, allocators::IAllocator& a, GatewayConfig* out) {
  xml::Reader r(document);
  if (!to_root(r) || !r.is("response")) return false;
  StringView status;
  if (r.attribute_local("status", &status) && status.trimmed().equals_ignore_case("error")) return false;
  const uint32_t root = r.depth();
  String t(a);
  IpAddress address;
  bool have_netmask = false;
  Ipv4Address netmask;
  uint32_t include_count = 0;
  bool include_all = false;
  EspParameters& esp = out->esp;
  bool esp_seen = false, esp_mode_ok = true, enc_known = true, hmac_known = true;
  bool c2s_spi = false, s2c_spi = false, ekey_c2s = false, ekey_s2c = false, akey_c2s = false, akey_s2c = false;
  while (r.next_child(root)) {
    if (r.is("error")) return false;
    if (r.is("ip-address")) {
      if (!take_text(r, &t)) [[unlikely]] return false;
      // (a gateway that assigns several addresses repeats the element: the first is the primary one, the others go beside it)
      if (parse_ipv4(t.view(), &address.ipv4) && !address.ipv4.is_unspecified()) {
        if (!out->addresses.add_address(IpAddress(address.ipv4), 32)) out->bad_value = true;   // (more than an adapter holds)
        out->has_ipv4 = true;
      } else if (!t.empty()) {
        out->bad_value = true;
      }
    } else if (r.is("ip-address-v6")) {
      if (!take_text(r, &t)) [[unlikely]] return false;
      IpPrefix p;
      if (parse_prefix(t.view(), &p) && p.address.v6 && !t.empty()) {
        // "fd00::5" (a host) or "fd00::5/64": the address as given, the prefix length with it
        StringView host = t.view(), length;
        (void)t.view().split_once('/', &host, &length);
        Ipv6Address v6;
        if (parse_ipv6(host.trimmed(), &v6)) {
          if (!out->addresses.add_address(IpAddress(v6), p.length)) out->bad_value = true;
          out->has_ipv6 = true;
        }
      } else if (!t.empty()) {
        out->bad_value = true;
      }
    } else if (r.is("netmask")) {
      if (!take_text(r, &t)) [[unlikely]] return false;
      have_netmask = parse_ipv4(t.view(), &netmask);
      if (!have_netmask && !t.empty()) out->bad_value = true;
    } else if (r.is("mtu")) {
      if (!take_text(r, &t)) [[unlikely]] return false;
      if (!parse_number(t.view(), &out->mtu)) out->mtu = 0;
    } else if (r.is("lifetime") || r.is("timeout") || r.is("disconnect-on-idle")) {
      uint32_t* target = r.is("lifetime") ? &out->lifetime : r.is("timeout") ? &out->timeout : &out->idle;
      if (!take_text(r, &t)) [[unlikely]] return false;
      if (!parse_number(t.view(), target)) *target = 0;
    } else if (r.is("gw-address")) {
      if (!take_text(r, &t)) [[unlikely]] return false;
      out->has_gw_v4 = parse_ipv4(t.view(), &out->gw_v4);
    } else if (r.is("gw-address-v6")) {
      if (!take_text(r, &t)) [[unlikely]] return false;
      out->has_gw_v6 = parse_ipv6(t.view(), &out->gw_v6);
    } else if (r.is("ssl-tunnel-url")) {
      if (!take_text(r, &t)) [[unlikely]] return false;
      out->tunnel_path_ok = t.empty() || t.view().equals("/ssl-tunnel-connect.sslvpn");
    } else if (r.is("dns") || r.is("dns-v6") || r.is("wins") || r.is("dns-suffix")) {
      const bool dns = r.is("dns") || r.is("dns-v6"), wins = r.is("wins");
      const uint32_t d = r.depth();
      while (r.next_child(d)) {
        if (!r.is("member")) continue;
        if (!take_text(r, &t)) [[unlikely]] return false;
        if (t.empty()) continue;
        if (dns) {
          IpAddress server;
          if (parse_address(t.view(), &server)) (void)out->addresses.add_dns(server);
          else out->bad_value = true;
        } else if (wins) {
          ++out->wins_count;
        } else {
          if (out->suffix_count == 0 && !out->addresses.set_domain(t.view())) out->bad_value = true;
          ++out->suffix_count;
        }
      }
    } else if (r.is("access-routes") || r.is("access-routes-v6") || r.is("exclude-access-routes") || r.is("exclude-access-routes-v6")) {
      const bool exclude = r.name().starts_with('e');
      const uint32_t d = r.depth();
      while (r.next_child(d)) {
        if (!r.is("member")) continue;
        if (!take_text(r, &t)) [[unlikely]] return false;
        if (t.empty()) continue;
        IpPrefix p;
        if (!parse_prefix(t.view(), &p)) {
          out->bad_value = true;
          continue;
        }
        if (exclude) {
          (void)out->addresses.add_excluded(p);
        } else if (p.length == 0) {
          include_all = true;
          ++include_count;
        } else {
          (void)out->addresses.add_route(p);
          ++include_count;
        }
      }
    } else if (r.is("ipsec")) {
      esp_seen = true;
      const uint32_t d = r.depth();
      while (r.next_child(d)) {
        if (r.is("udp-port")) {
          if (!take_text(r, &t)) [[unlikely]] return false;
          uint32_t port = 0;
          if (parse_number(t.view(), &port) && port > 0 && port < 65536) esp.port = static_cast<uint16_t>(port);
          else esp_mode_ok = false;
        } else if (r.is("ipsec-mode")) {
          if (!take_text(r, &t)) [[unlikely]] return false;
          if (!t.view().equals_ignore_case("esp-tunnel")) esp_mode_ok = false;
        } else if (r.is("enc-algo")) {
          if (!take_text(r, &t)) [[unlikely]] return false;
          const StringView e = t.view();
          if (e.equals("aes128") || e.equals("aes-128-cbc")) {
            esp.encryption = ipsec::Encryption::AesCbc;
            esp.key_bits = 128;
          } else if (e.equals("aes256") || e.equals("aes-256-cbc")) {
            esp.encryption = ipsec::Encryption::AesCbc;
            esp.key_bits = 256;
          } else if (e.equals("aes-128-gcm")) {
            esp.encryption = ipsec::Encryption::AesGcm16;
            esp.key_bits = 128;
          } else if (e.equals("aes-256-gcm")) {
            esp.encryption = ipsec::Encryption::AesGcm16;
            esp.key_bits = 256;
          } else {
            enc_known = false;
          }
        } else if (r.is("hmac-algo")) {
          if (!take_text(r, &t)) [[unlikely]] return false;
          const StringView h = t.view();
          if (h.equals("sha1")) esp.integrity = ipsec::Integrity::HmacSha1_96;
          else if (h.equals("sha256")) esp.integrity = ipsec::Integrity::HmacSha256_128;
          else if (h.equals("md5")) esp.integrity = ipsec::Integrity::HmacMd5_96;   // (RFC 2403)
          else if (!h.empty() && !h.equals("none")) hmac_known = false;
        } else if (r.is("c2s-spi") || r.is("s2c-spi")) {
          const bool c2s = r.is("c2s-spi");
          if (!take_text(r, &t)) [[unlikely]] return false;
          if (c2s) c2s_spi = parse_spi(t.view(), &esp.c2s_spi);
          else s2c_spi = parse_spi(t.view(), &esp.s2c_spi);
        } else if (r.is("ekey-c2s")) {
          ekey_c2s = read_key(r, a, esp.c2s_encryption, EspParameters::kMaxKey, &esp.c2s_encryption_bytes);
        } else if (r.is("ekey-s2c")) {
          ekey_s2c = read_key(r, a, esp.s2c_encryption, EspParameters::kMaxKey, &esp.s2c_encryption_bytes);
        } else if (r.is("akey-c2s")) {
          akey_c2s = read_key(r, a, esp.c2s_integrity, EspParameters::kMaxKey, &esp.c2s_integrity_bytes);
        } else if (r.is("akey-s2c")) {
          akey_s2c = read_key(r, a, esp.s2c_integrity, EspParameters::kMaxKey, &esp.s2c_integrity_bytes);
        }
      }
    }
  }
  if (!closed(r)) {   // (cut short: routes or keys may be missing)
    out->esp.wipe();
    return false;
  }
  if (out->has_ipv4) {
    uint8_t length = 32;
    if (have_netmask && !netmask_length(netmask, &length)) {
      out->bad_value = true;
      length = 32;
    }
    out->addresses.ipv4_prefix = length;   // (the one netmask: every IPv4 address's)
    for (uint32_t i = 0; i < out->addresses.extra_address_count && i < TunnelAddresses::kMaxExtraAddresses; ++i)
      if (!out->addresses.extra_addresses[i].address.v6) out->addresses.extra_addresses[i].prefix_length = length;
  }
  if (include_all || include_count == 0) out->addresses.default_route = true;
  if (out->mtu) out->addresses.mtu = static_cast<uint16_t>(out->mtu > 0xFFFF ? 0xFFFF : out->mtu);
  // ESP: everything there, and algorithms with keys of the right lengths
  if (esp_seen) {
    esp.present = c2s_spi && s2c_spi && ekey_c2s && ekey_s2c;
    const bool aead = ipsec::is_aead(esp.encryption);
    if (!esp.present) {
      esp.why = "the gateway's ESP parameters are incomplete";
    } else if (!esp_mode_ok) {
      esp.why = "the gateway wants an ESP mode other than esp-tunnel over UDP";
    } else if (!enc_known || esp.encryption == ipsec::Encryption::None) {
      esp.why = "the gateway chose an ESP cipher this end does not have";
    } else if (!aead && (!hmac_known || esp.integrity == ipsec::Integrity::None || !akey_c2s || !akey_s2c)) {
      esp.why = "the gateway's ESP integrity algorithm or keys are missing or unknown";
    } else if (esp.c2s_encryption_bytes != ipsec::encryption_key_bytes(esp.encryption, esp.key_bits) ||
               esp.s2c_encryption_bytes != ipsec::encryption_key_bytes(esp.encryption, esp.key_bits)) {
      esp.why = aead ? "the gateway's AES-GCM keys do not carry the 4-byte salt" : "the gateway's ESP keys are not of the cipher's length";
    } else if (!aead && (esp.c2s_integrity_bytes != ipsec::integrity_key_bytes(esp.integrity) ||
                         esp.s2c_integrity_bytes != ipsec::integrity_key_bytes(esp.integrity))) {
      esp.why = "the gateway's ESP integrity keys are not of the algorithm's length";
    } else {
      esp.usable = true;
      if (aead) esp.integrity = ipsec::Integrity::None;
    }
  }
  return true;
}

int parse_hip_check(StringView document, allocators::IAllocator& a) {
  xml::Reader r(document);
  if (!to_root(r) || !r.is("response")) return -1;
  StringView status;
  if (r.attribute_local("status", &status) && status.trimmed().equals_ignore_case("error")) return -1;
  const uint32_t depth = r.depth();
  String t(a);
  while (r.next_child(depth)) {
    if (!r.is("hip-report-needed")) continue;
    if (!take_text(r, &t)) [[unlikely]] return -1;
    if (t.view().equals_ignore_case("yes")) return 1;
    if (t.view().equals_ignore_case("no")) return 0;
    return -1;
  }
  return -1;
}

bool hip_token(const Options& session, char out[33]) {
  String text(session.allocator());
  if (!session.append_to(&text, StringView(), "authcookie,preferred-ip,preferred-ipv6")) [[unlikely]] return false;
  uint8_t md5[16];
  crypto::hash(crypto::HashKind::Md5, text.view().bytes(), md5);
  for (uint32_t i = 0; i < 16; ++i) {
    out[2 * i] = kHex[md5[i] >> 4];
    out[2 * i + 1] = kHex[md5[i] & 15];
  }
  out[32] = 0;
  return true;
}

namespace {

bool element(String* out, const char* indent, const char* name, StringView value) {
  return out->append(indent) && out->append("<") && out->append(name) && out->append(">") && xml::append_escaped(out, value) &&
         out->append("</") && out->append(name) && out->append(">\n");
}

uint32_t format_address(const IpAddress& a, char (&text)[48]) {
  if (a.v6) return format_ipv6(a.ipv6, ArrayView<char>(text, sizeof text));
  IpPrefix p;
  p.address = a;
  p.length = 32;
  const uint32_t n = format_prefix(p, ArrayView<char>(text, sizeof text));
  return n > 3 ? n - 3 : 0;   // (without "/32")
}

// "MM/DD/YYYY HH:MM:SS" (the HIP report's generate-time) from seconds since 1970, UTC.
void format_time(uint64_t t, char (&out)[20]) {
  const uint64_t days = t / 86400, seconds = t % 86400;
  // days from civil, inverted (H. Hinnant's algorithm)
  const int64_t z = static_cast<int64_t>(days) + 719468;
  const int64_t era = z / 146097;
  const uint64_t doe = static_cast<uint64_t>(z - era * 146097);
  const uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const uint64_t mp = (5 * doy + 2) / 153;
  const uint64_t d = doy - (153 * mp + 2) / 5 + 1;
  const uint64_t m = mp < 10 ? mp + 3 : mp - 9;
  const uint64_t y = static_cast<uint64_t>(static_cast<int64_t>(yoe) + era * 400) + (m <= 2);
  const uint64_t parts[6] = {m, d, y, seconds / 3600, seconds / 60 % 60, seconds % 60};
  uint32_t n = 0;
  for (uint32_t i = 0; i < 6; ++i) {
    if (i == 2) {
      const uint64_t year = parts[2] % 10000;
      out[n++] = static_cast<char>('0' + year / 1000);
      out[n++] = static_cast<char>('0' + year / 100 % 10);
      out[n++] = static_cast<char>('0' + year / 10 % 10);
      out[n++] = static_cast<char>('0' + year % 10);
    } else {
      out[n++] = static_cast<char>('0' + parts[i] / 10 % 10);
      out[n++] = static_cast<char>('0' + parts[i] % 10);
    }
    out[n++] = i == 0 || i == 1 ? '/' : i == 2 ? ' ' : i < 5 ? ':' : '\0';
  }
}

}  // namespace

bool build_hip_report(const HipHost& host, String* out) {
  char v4[48] = {}, v6[48] = {}, when[20] = {};
  const uint32_t n4 = host.ipv4.is_unspecified() ? 0 : format_address(host.ipv4, v4);
  const uint32_t n6 = host.ipv6.is_unspecified() ? 0 : format_address(host.ipv6, v6);
  format_time(host.unix_time, when);
  bool ok = out->append("<hip-report name=\"hip-report\">\n") && element(out, "\t", "md5-sum", host.md5) && element(out, "\t", "user-name", host.user) &&
            element(out, "\t", "domain", host.domain) && element(out, "\t", "host-name", host.host_name) &&
            element(out, "\t", "host-id", host.host_id) && element(out, "\t", "ip-address", StringView(v4, n4)) &&
            element(out, "\t", "ipv6-address", StringView(v6, n6)) && element(out, "\t", "generate-time", StringView(when)) &&
            element(out, "\t", "hip-report-version", "4") && out->append("\t<categories>\n\t\t<entry name=\"host-info\">\n") &&
            element(out, "\t\t\t", "client-version", host.client_version) && element(out, "\t\t\t", "os", host.os) &&
            element(out, "\t\t\t", "os-vendor", host.os_vendor) && element(out, "\t\t\t", "domain", host.domain) &&
            element(out, "\t\t\t", "host-name", host.host_name) && element(out, "\t\t\t", "host-id", host.host_id) &&
            out->append("\t\t\t<network-interface>\n\t\t\t\t<entry name=\"vpn0\">\n\t\t\t\t\t<description>VPN tunnel</description>\n");
  if (n4) ok = ok && out->append("\t\t\t\t\t<ip-address>\n\t\t\t\t\t\t<entry name=\"") && xml::append_escaped(out, StringView(v4, n4), true) &&
               out->append("\"/>\n\t\t\t\t\t</ip-address>\n");
  if (n6) ok = ok && out->append("\t\t\t\t\t<ipv6-address>\n\t\t\t\t\t\t<entry name=\"") && xml::append_escaped(out, StringView(v6, n6), true) &&
               out->append("\"/>\n\t\t\t\t\t</ipv6-address>\n");
  ok = ok && out->append("\t\t\t\t</entry>\n\t\t\t</network-interface>\n\t\t</entry>\n");
  // The security products this computer runs: none of these kinds is installed, and the report says so.
  static constexpr const char* kCategories[] = {"anti-malware", "disk-backup", "disk-encryption", "firewall", "patch-management", "data-loss-prevention"};
  for (const char* category : kCategories)
    ok = ok && out->append("\t\t<entry name=\"") && out->append(category) && out->append("\">\n\t\t\t<list/>\n\t\t</entry>\n");
  return ok && out->append("\t</categories>\n</hip-report>\n");
}

// ---------------------------------------------------------------- SAML

void SamlResult::wipe() {
  status.wipe();
  message.wipe();
  user.wipe();
  cookie_name.wipe();
  cookie.wipe();
}

bool read_saml_result(StringView page, StringView headers, StringView cookie_name, SamlResult* out) {
  out->wipe();
  // (a value with control characters or blanks inside is not one: cookies and user names have none)
  auto clean = [](StringView v) {
    v = v.trimmed();
    for (char c : v)
      if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) return StringView();
    return v;
  };
  auto take = [&](StringView name, StringView* value) {
    StringView v;
    if (header_line(headers, name, &v) && !clean(v).empty()) {
      *value = clean(v);
      return true;
    }
    if (raw_tag(page, name, &v) && !clean(v).empty()) {
      *value = clean(v);
      return true;
    }
    return false;
  };
  StringView v;
  if (take("saml-auth-status", &v) && !out->status.assign(v)) [[unlikely]] return false;
  if (take("saml-username", &v) && !out->user.assign(v)) [[unlikely]] return false;
  if (raw_tag(page, "saml-message", &v) || header_line(headers, "saml-message", &v)) {
    if (!out->message.assign(v.trimmed())) [[unlikely]] return false;
  }
  const StringView other = cookie_name.equals("prelogin-cookie") ? StringView("portal-userauthcookie") : StringView("prelogin-cookie");
  const StringView names[] = {cookie_name, other};
  for (StringView name : names) {
    if (name.empty() || !take(name, &v)) continue;
    if (v.equals_ignore_case("empty")) continue;   // (a portal says "empty" for no cookie)
    if (!out->cookie_name.assign(name) || !out->cookie.assign(v)) [[unlikely]] return false;
    break;
  }
  return true;
}

bool saml_url(StringView method, StringView request, String* out) {
  out->clear();
  request = request.trimmed();
  if (request.empty()) return false;
  if (method.trimmed().equals_ignore_case("POST")) {
    for (char c : request) {
      const bool b64 = unreserved(c) || c == '+' || c == '/' || c == '=' || c == '\r' || c == '\n';
      if (!b64 || c == '-' || c == '.' || c == '~') return false;
    }
    return out->append("data:text/html;base64,") && out->append(request);
  }
  if (!method.trimmed().equals_ignore_case("REDIRECT")) return false;
  constexpr uint64_t kMaxUrl = 16 * 1024;
  if (request.size() > kMaxUrl * 4 / 3 + 4) return false;
  uint8_t decoded[kMaxUrl];
  const int64_t n = crypto::base64_decode(request.data(), request.size(), decoded, sizeof decoded);
  if (n <= 0) return false;
  const StringView url(reinterpret_cast<const char*>(decoded), static_cast<uint64_t>(n));   // (bytes as the characters they are)
  if (!url.starts_with("https://")) return false;
  for (char c : url)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) return false;
  return out->assign(url);
}

bool parse_saml_paste(StringView text, StringView default_name, String* cookie_name, String* cookie, String* user) {
  cookie_name->clear();
  cookie->clear();
  text = text.trimmed();
  auto clean = [](StringView v) {
    v = v.trimmed();
    for (char c : v)
      if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) return StringView();
    return v;
  };
  auto tag = [&](StringView name, StringView* value) {
    const uint64_t at = text.find(name);
    if (at == StringView::npos || at == 0 || text[at - 1] != '<' || at + name.size() >= text.size() || text[at + name.size()] != '>') return false;
    const uint64_t start = at + name.size() + 1;
    const uint64_t end = text.find("</", start);
    if (end == StringView::npos) return false;
    *value = clean(text.substr(start, end - start));
    return true;
  };
  StringView v;
  if (text.contains('<')) {
    if (tag("saml-username", &v) && !v.empty() && !user->assign(v)) [[unlikely]] return false;
    static constexpr const char* kCookies[] = {"prelogin-cookie", "portal-userauthcookie"};
    for (const char* name : kCookies)
      if (cookie->empty() && tag(name, &v) && !v.empty())
        if (!cookie_name->assign(name) || !cookie->assign(v)) [[unlikely]] return false;
    return !cookie->empty();
  }
  bool pairs = false;
  StringView rest = text, item;
  while (!rest.empty()) {
    uint64_t cut = rest.size();
    static constexpr char kSeparators[] = {'&', ';', '\n'};
    for (char separator : kSeparators) {
      const uint64_t at = rest.find(separator);
      if (at < cut) cut = at;
    }
    item = rest.first(cut);
    rest = cut < rest.size() ? rest.substr(cut + 1) : StringView();
    StringView name, value;
    if (!item.split_once('=', &name, &value)) continue;
    pairs = true;
    name = name.trimmed();
    String decoded(cookie->allocator());
    if (!append_decoded_form(&decoded, value.trimmed())) continue;
    const StringView d = clean(decoded.view());
    if (d.empty()) continue;
    if (name.equals("saml-username") || name.equals("user")) {
      if (!user->assign(d)) [[unlikely]] return false;
    } else if ((name.equals("prelogin-cookie") || name.equals("portal-userauthcookie")) && cookie->empty()) {
      if (!cookie_name->assign(name) || !cookie->assign(d)) [[unlikely]] return false;
    }
  }
  if (pairs) return !cookie->empty();
  v = clean(text);
  if (v.empty()) return false;
  return cookie_name->assign(default_name) && cookie->assign(v);
}

// ---------------------------------------------------------------- the HTTPS tunnel

void write_gpst_header(uint16_t ethertype, uint16_t payload_length, uint8_t out[kGpstHeader]) {
  put32(out, kGpstMagic);
  put16(out + 4, ethertype);
  put16(out + 6, payload_length);
  out[8] = 1;   // (a little-endian 1, then zeros)
  for (uint32_t i = 9; i < kGpstHeader; ++i) out[i] = 0;
}

void write_gpst_keepalive(uint8_t out[kGpstHeader]) {
  put32(out, kGpstMagic);
  for (uint32_t i = 4; i < kGpstHeader; ++i) out[i] = 0;
}

int read_gpst_packet(ConstByteView stream, uint16_t* ethertype, ConstByteView* payload, uint64_t* total) {
  if (stream.size() < 4) return 0;
  if (get32(stream, 0) != kGpstMagic) [[unlikely]] return -1;
  if (stream.size() < kGpstHeader) return 0;
  const uint32_t type = get16(stream, 4), length = get16(stream, 6);
  if (type == 0 && length != 0) [[unlikely]] return -1;
  if (stream.size() - kGpstHeader < length) return 0;
  *ethertype = static_cast<uint16_t>(type);
  *payload = stream.subview(kGpstHeader, length);
  *total = uint64_t{kGpstHeader} + length;
  return 1;
}

// ---------------------------------------------------------------- the ESP probe

const uint8_t kProbeMagic[16] = {'m', 'o', 'n', 'i', 't', 'o', 'r', 0, 0, 'p', 'a', 'n', ' ', 'h', 'a', ' '};

bool build_esp_probe(const IpAddress& source, const IpAddress& gateway, uint16_t sequence, ByteView out, uint32_t* length) {
  if (source.v6 != gateway.v6) [[unlikely]] return false;
  const uint32_t ip = source.v6 ? 40 : 20, icmp = 8 + sizeof kProbeMagic, total = ip + icmp;
  if (out.size() < total) [[unlikely]] return false;
  ByteView packet = out.first(total);
  packet.fill(0);
  uint8_t* p = packet.data();
  uint8_t* m = p + ip;
  m[0] = source.v6 ? 128 : 8;   // echo request
  put16(m + 4, 0x4747);         // (the identifier the Windows client uses)
  put16(m + 6, sequence);
  (void)packet.subview(ip + 8, sizeof kProbeMagic).copy_from(ConstByteView(kProbeMagic));
  if (source.v6) {
    p[0] = 0x60;
    put16(p + 4, icmp);
    p[6] = 58;    // ICMPv6
    p[7] = 128;   // hop limit
    (void)packet.subview(8, 16).copy_from(ConstByteView(source.ipv6.bytes));
    (void)packet.subview(24, 16).copy_from(ConstByteView(gateway.ipv6.bytes));
    put16(m + 2, checksum_finish(checksum_add(pseudo_header_sum(source.ipv6, gateway.ipv6, 58, icmp), packet.subview(ip))));
  } else {
    p[0] = 0x45;
    put16(p + 2, total);
    put16(p + 4, 0x4747);
    p[8] = 64;   // TTL
    p[9] = 1;    // ICMP
    (void)packet.subview(12, 4).copy_from(ConstByteView(source.ipv4.octets));
    (void)packet.subview(16, 4).copy_from(ConstByteView(gateway.ipv4.octets));
    put16(p + 10, checksum_finish(checksum_add(0, packet.first(20))));
    put16(m + 2, checksum_finish(checksum_add(0, packet.subview(ip))));
  }
  *length = total;
  return true;
}

bool is_probe_reply(ConstByteView packet, const IpAddress& gateway) {
  uint8_t first = 0;
  if (!packet.try_get(0, &first)) return false;
  uint64_t at = 0;
  if (!gateway.v6) {
    if (first >> 4 != 4) return false;
    at = uint64_t{first & 15u} * 4;
    if (at < 20 || packet.size() < at + 8 + sizeof kProbeMagic) return false;
    if (packet[9] != 1 || !packet.subview(12, 4).equals(ConstByteView(gateway.ipv4.octets)) || packet[at] != 0) return false;
  } else {
    if (first >> 4 != 6) return false;
    at = 40;
    if (packet.size() < at + 8 + sizeof kProbeMagic) return false;
    if (packet[6] != 58 || !packet.subview(8, 16).equals(ConstByteView(gateway.ipv6.bytes)) || packet[at] != 129) return false;
  }
  return packet.subview(at + 8, sizeof kProbeMagic).equals(ConstByteView(kProbeMagic));
}

}  // namespace network::vpn::globalprotect
