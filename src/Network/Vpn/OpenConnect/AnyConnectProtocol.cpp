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

#include "Network/Vpn/OpenConnect/AnyConnectProtocol.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "Crypto/X509.hpp"
#include "Media/Zlib.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Presentation/Xml.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::anyconnect {

namespace xml = presentation::xml;

namespace {


int hex_value(char c) {
  if (uint32_t(c - '0') < 10) return c - '0';
  const char l = static_cast<char>(c | 0x20);
  if (uint32_t(l - 'a') < 6) return l - 'a' + 10;
  return -1;
}

bool parse_seconds(StringView text, uint32_t* out) {
  uint64_t v = 0;
  if (!text.trimmed().parse_uint(&v)) [[unlikely]] return false;
  *out = v > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(v);
  return true;
}

// "10.0.0.0/255.0.0.0" or "10.0.0.0/8" (or an address alone: a host).
bool parse_ipv4_route(StringView text, IpPrefix* out) {
  StringView address = text.trimmed(), mask;
  if (!address.split_once('/', &address, &mask)) {
    mask = StringView();
  }
  Ipv4Address a;
  if (!parse_ipv4(address, &a)) [[unlikely]] return false;
  uint8_t length = 32;
  if (!mask.empty()) {
    Ipv4Address m;
    uint64_t bits = 0;
    if (parse_ipv4(mask, &m)) {
      if (!netmask_length(m, &length)) [[unlikely]] return false;
    } else if (mask.parse_uint(&bits) && bits <= 32) {
      length = static_cast<uint8_t>(bits);
    } else [[unlikely]] {
      return false;
    }
  }
  out->address = IpAddress(a);
  out->length = length;
  out->normalize();
  return true;
}

bool parse_ipv6_route(StringView text, IpPrefix* out) {
  IpPrefix p;
  if (!parse_prefix(text.trimmed(), &p) || !p.address.v6) [[unlikely]] return false;
  p.normalize();
  *out = p;
  return true;
}

// An address with an optional prefix length, without clearing the host bits ("fd00::5/64").
bool parse_ipv6_address(StringView text, Ipv6Address* address, uint8_t* length) {
  StringView a = text.trimmed(), l;
  uint64_t bits = 128;
  if (a.split_once('/', &a, &l) && (!l.parse_uint(&bits) || bits > 128)) [[unlikely]] return false;
  if (!parse_ipv6(a, address)) [[unlikely]] return false;
  *length = static_cast<uint8_t>(bits);
  return true;
}

bool parse_any_address(StringView text, IpAddress* out) {
  Ipv4Address v4;
  Ipv6Address v6;
  text = text.trimmed();
  if (parse_ipv4(text, &v4)) {
    *out = IpAddress(v4);
    return true;
  }
  if (parse_ipv6(text, &v6)) {
    *out = IpAddress(v6);
    return true;
  }
  return false;
}

RekeyMethod parse_rekey(StringView v) {
  v = v.trimmed();
  if (v.equals_ignore_case("new-tunnel")) return RekeyMethod::NewTunnel;
  if (v.equals_ignore_case("ssl")) return RekeyMethod::Ssl;
  return RekeyMethod::None;
}

// A name the reply may use as an element name: letters, digits, '_', '-', '.', not starting with a digit, '-' or '.'.
bool valid_element_name(StringView name) {
  if (name.empty() || name.size() > 64) return false;
  const char c0 = name[0];
  if (uint32_t(c0 - '0') < 10 || c0 == '-' || c0 == '.') return false;
  for (char c : name) {
    const bool ok = uint32_t((c | 0x20) - 'a') < 26 || uint32_t(c - '0') < 10 || c == '_' || c == '-' || c == '.';
    if (!ok) return false;
  }
  return true;
}

// A new element at the end of `list`; null if memory ran out.
template <class T>
T* add(List<UniquePointer<T>>& list, allocators::IAllocator& a) {
  UniquePointer<T> made = UniquePointer<T>::make(a, a);
  T* raw = made.get();
  if (!raw || !list.push_back(util::move(made))) [[unlikely]] return nullptr;
  return raw;
}

[[nodiscard]] bool attribute_text(const xml::Reader& r, StringView name, String* out) {
  StringView raw;
  out->clear();
  if (!r.attribute_local(name, &raw)) return true;
  return xml::append_decoded(out, raw);
}

[[nodiscard]] bool append_line(String* out, const String& line) {
  if (line.empty()) return true;
  if (!out->empty() && !out->push_back('\n')) [[unlikely]] return false;
  return out->append(line.view());
}

FieldType field_type(StringView t) {
  if (t.equals_ignore_case("text") || t.equals_ignore_case("username") || t.equals_ignore_case("email")) return FieldType::Text;
  if (t.equals_ignore_case("password")) return FieldType::Password;
  if (t.equals_ignore_case("hidden")) return FieldType::Hidden;
  if (t.equals_ignore_case("submit") || t.equals_ignore_case("reset")) return FieldType::Submit;
  if (t.equals_ignore_case("sso")) return FieldType::Sso;
  return FieldType::Other;
}

bool attribute_is(const xml::Reader& r, StringView name, StringView value) {
  StringView raw;
  return r.attribute_local(name, &raw) && raw.trimmed().equals_ignore_case(value);
}

// The element's text, trimmed, into *out (replacing what it held).
[[nodiscard]] bool read_trimmed(xml::Reader& r, String* out, allocators::IAllocator& a) {
  String text(a);
  if (!r.read_text(&text)) [[unlikely]] return false;
  return out->assign(text.view().trimmed());
}

[[nodiscard]] bool parse_form(xml::Reader& r, AuthMessage* out, allocators::IAllocator& a) {
  if (!attribute_text(r, "method", &out->form_method) || !attribute_text(r, "action", &out->form_action)) [[unlikely]] return false;
  const uint32_t depth = r.depth();
  while (r.next_child(depth)) {
    const bool input = r.is("input"), select = r.is("select");
    if (!input && !select) {
      r.skip_element();
      continue;
    }
    FormField* f = add(out->fields, a);
    if (!f) [[unlikely]] return false;
    String type(a);
    if (!attribute_text(r, "name", &f->name) || !attribute_text(r, "label", &f->label) || !attribute_text(r, "type", &type)) [[unlikely]]
      return false;
    f->second_auth = attribute_is(r, "second-auth", "1");
    if (input) {
      f->type = field_type(type.view());
      if (!attribute_text(r, "value", &f->value)) [[unlikely]] return false;
      r.skip_element();
      continue;
    }
    f->type = FieldType::Select;
    const uint32_t select_depth = r.depth();
    while (r.next_child(select_depth)) {
      if (!r.is("option")) {
        r.skip_element();
        continue;
      }
      FormOption* o = add(f->options, a);
      if (!o) [[unlikely]] return false;
      StringView raw;
      o->selected = r.attribute_local("selected", &raw) && (raw.equals_ignore_case("true") || raw.equals_ignore_case("selected"));
      o->second_auth = attribute_is(r, "second-auth", "1");
      o->noaaa = attribute_is(r, "noaaa", "1");
      o->secondary_username_editable = attribute_is(r, "secondary_username_editable", "true");
      if (!attribute_text(r, "secondary_username", &o->secondary_username)) [[unlikely]] return false;
      const bool has_value = r.attribute_local("value", &raw);
      if (has_value && !xml::append_decoded(&o->value, raw)) [[unlikely]] return false;
      if (!read_trimmed(r, &o->label, a)) [[unlikely]] return false;
      if (!has_value && !o->value.assign(o->label.view())) [[unlikely]] return false;
    }
  }
  return true;
}

// The legacy Cisco Secure Desktop elements (openconnect's parse_auth_node): <csd token=".." ticket=".."/>, and the platform's own
// element - <csd> for "win", <csdMac> for "mac-intel", <csdLinux> otherwise - with stuburl, starturl and waiturl. The scan is wanted when
// the platform's element names a start and a wait address.
bool is_csd_element(const xml::Reader& r) { return r.is("csd") || r.is("csdLinux") || r.is("csdMac"); }

[[nodiscard]] bool parse_csd(xml::Reader& r, AuthMessage* out, StringView platform, allocators::IAllocator& a) {
  String value(a);
  if (r.is("csd")) {
    if (!attribute_text(r, "token", &value)) [[unlikely]] return false;
    if (!value.empty() && out->host_scan_token.empty() && !out->host_scan_token.assign(value.view().trimmed())) [[unlikely]] return false;
    if (!attribute_text(r, "ticket", &value)) [[unlikely]] return false;
    if (!value.empty() && out->host_scan_ticket.empty() && !out->host_scan_ticket.assign(value.view().trimmed())) [[unlikely]] return false;
  }
  const StringView own = platform.equals("win") ? StringView("csd") : platform.equals("mac-intel") ? StringView("csdMac") : StringView("csdLinux");
  if (r.is(own)) {
    String start(a), wait(a);
    if (!attribute_text(r, "starturl", &start) || !attribute_text(r, "waiturl", &wait)) [[unlikely]] return false;
    if (!start.empty() && !wait.empty()) {
      if (!out->host_scan_base_uri.assign(start.view().trimmed()) || !out->host_scan_wait_uri.assign(wait.view().trimmed())) [[unlikely]] return false;
      out->host_scan = true;
      out->host_scan_legacy = true;
    }
  }
  r.skip_element();
  return true;
}

[[nodiscard]] bool parse_auth(xml::Reader& r, AuthMessage* out, StringView platform, allocators::IAllocator& a) {
  out->has_auth = true;
  if (!attribute_text(r, "id", &out->auth_id)) [[unlikely]] return false;
  const uint32_t depth = r.depth();
  String text(a);
  while (r.next_child(depth)) {
    String* target = r.is("title") ? &out->title : r.is("message") ? &out->message : r.is("error") ? &out->error
                   : r.is("banner") ? &out->banner : nullptr;
    String* sso = r.is("sso-v2-login") ? &out->sso_login : r.is("sso-v2-login-final") ? &out->sso_login_final
                : r.is("sso-v2-token-cookie-name") ? &out->sso_token_cookie : r.is("sso-v2-error-cookie-name") ? &out->sso_error_cookie
                : r.is("sso-v2-browser-mode") ? &out->sso_browser_mode : nullptr;
    if (target) {
      text.clear();
      if (!r.read_text(&text)) [[unlikely]] return false;
      String trimmed(a);
      if (!trimmed.assign(text.view().trimmed()) || !append_line(target, trimmed)) [[unlikely]] return false;
    } else if (sso) {
      if (!read_trimmed(r, sso, a)) [[unlikely]] return false;
    } else if (r.is("form")) {
      if (!parse_form(r, out, a)) [[unlikely]] return false;
    } else if (r.is("client-cert-request")) {
      out->client_cert_request = true;
      r.skip_element();
    } else if (r.is("authentication-complete")) {
      out->authentication_complete = true;
      r.skip_element();
    } else if (is_csd_element(r)) {
      if (!parse_csd(r, out, platform, a)) [[unlikely]] return false;
    } else {
      r.skip_element();
    }
  }
  return true;
}

[[nodiscard]] bool parse_host_scan(xml::Reader& r, AuthMessage* out, allocators::IAllocator& a) {
  out->host_scan = true;
  const uint32_t depth = r.depth();
  while (r.next_child(depth)) {
    String* target = r.is("host-scan-ticket") ? &out->host_scan_ticket : r.is("host-scan-token") ? &out->host_scan_token
                   : r.is("host-scan-base-uri") ? &out->host_scan_base_uri : r.is("host-scan-wait-uri") ? &out->host_scan_wait_uri : nullptr;
    if (!target) {
      r.skip_element();
      continue;
    }
    if (!read_trimmed(r, target, a)) [[unlikely]] return false;
  }
  return true;
}

// <config><vpn-profile-manifest><vpn rev="1.0"><file type="profile" service-type="user"><uri>...</uri>: the profile's address.
[[nodiscard]] bool parse_config(xml::Reader& r, AuthMessage* out, allocators::IAllocator& a) {
  const uint32_t depth = r.depth();
  while (r.next_child(depth)) {
    if (r.is("uri")) {
      if (!read_trimmed(r, &out->profile_uri, a)) [[unlikely]] return false;
    } else if (r.is("vpn-profile-manifest") || r.is("vpn") || r.is("file")) {
      if (!parse_config(r, out, a)) [[unlikely]] return false;
    } else {
      r.skip_element();
    }
  }
  return true;
}

// The raw <opaque ...>...</opaque> element (an empty view if there is none).
StringView raw_opaque(StringView xml) {
  uint64_t at = 0;
  while ((at = xml.find("<opaque", at)) != StringView::npos) {
    char next = 0;
    if (xml.try_get(at + 7, &next) && (next == '>' || next == ' ' || next == '\t' || next == '\r' || next == '\n' || next == '/')) break;
    at += 7;
  }
  if (at == StringView::npos) return StringView();
  const uint64_t close = xml.find("</opaque>", at);
  if (close != StringView::npos) return xml.substr(at, close + 9 - at);
  const uint64_t tag_end = xml.find('>', at);
  if (tag_end == StringView::npos || tag_end == 0 || xml[tag_end - 1] != '/') return StringView();
  return xml.substr(at, tag_end + 1 - at);
}

struct XmlOut {
  String* out;
  bool ok = true;
  void raw(StringView t) { ok = ok && out->append(t); }
  void text(StringView t) { ok = ok && xml::append_escaped(out, t); }
  void element(StringView name, StringView value) {
    raw("<");
    raw(name);
    raw(">");
    text(value);
    raw("</");
    raw(name);
    raw(">\n");
  }
};

void open_config_auth(XmlOut& x, const char* type) {
  x.raw("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<config-auth client=\"vpn\" type=\"");
  x.raw(type);
  x.raw("\" aggregate-auth-version=\"2\">\n");
}

void identity(XmlOut& x, const ClientIdentity& client) {
  x.raw("<version who=\"vpn\">");
  x.text(client.version);
  x.raw("</version>\n");
  x.element("device-id", client.platform);
  // (what openconnect offers: SAML sign-in through a web browser)
  if (client.sso) x.raw("<capabilities>\n<auth-method>single-sign-on-v2</auth-method>\n</capabilities>\n");
}

// The fields a reply answers: not buttons, not types unknown here, not those of another group.
bool replied(const FormField& f) { return !f.skipped && f.type != FieldType::Submit && f.type != FieldType::Other; }

}  // namespace

// ---------------------------------------------------------------- HTTP

StringView HttpHead::get(StringView name) const {
  for (uint32_t i = 0; i < header_count; ++i)
    if (headers[i].name.equals_ignore_case(name)) return headers[i].value;
  return StringView();
}

uint64_t find_head_end(StringView text) {
  const uint64_t at = text.find("\r\n\r\n");
  return at == StringView::npos ? 0 : at + 4;
}

bool parse_http_head(StringView head, HttpHead* out) {
  *out = HttpHead{};
  StringView rest = head, line;
  if (!rest.next_token('\n', &line)) [[unlikely]] return false;
  line = line.trimmed();
  StringView version, status_text;
  if (!line.split_once(' ', &version, &status_text) || !version.starts_with("HTTP/1.")) [[unlikely]] return false;
  StringView code = status_text, reason;
  if (!status_text.split_once(' ', &code, &reason)) reason = StringView();
  uint64_t status = 0;
  if (code.size() != 3 || !code.parse_uint(&status)) [[unlikely]] return false;
  out->status = static_cast<uint32_t>(status);
  out->reason = reason.trimmed();
  while (rest.next_token('\n', &line)) {
    line = line.trimmed();
    if (line.empty()) break;
    StringView name, value;
    if (!line.split_once(':', &name, &value) || name.empty()) [[unlikely]] return false;
    if (out->header_count >= HttpHead::kMaxHeaders) [[unlikely]] return false;
    HttpHeader& h = out->headers[out->header_count++];
    h.name = name.trimmed();
    h.value = value.trimmed();
    if (h.name.equals_ignore_case("Content-Length")) {
      uint64_t n = 0;
      if (!h.value.parse_uint(&n)) [[unlikely]] return false;
      out->has_length = true;
      out->content_length = n;
    } else if (h.name.equals_ignore_case("Transfer-Encoding")) {
      out->chunked = h.value.contains("chunked");
    } else if (h.name.equals_ignore_case("Connection")) {
      out->close = h.value.equals_ignore_case("close");
    }
  }
  if (version.equals("HTTP/1.0") && !out->get("Connection").equals_ignore_case("keep-alive")) out->close = true;
  return true;
}

int decode_chunked(ConstByteView in, ByteBuffer* out, uint64_t max_body, uint64_t* consumed) {
  const uint64_t start = out->size();
  uint64_t at = 0;
  for (;;) {
    // the size line
    uint64_t end = at;
    while (end < in.size() && in[end] != '\n') ++end;
    if (end >= in.size()) {
      out->truncate(start);
      return 0;
    }
    uint64_t size = 0;
    uint64_t digits = 0;
    for (uint64_t i = at; i < end; ++i) {
      const int v = hex_value(static_cast<char>(in[i]));
      if (v < 0) break;
      if (size > (max_body >> 4)) [[unlikely]] {
        out->truncate(start);
        return -1;
      }
      size = size << 4 | static_cast<uint64_t>(v);
      ++digits;
    }
    if (digits == 0) [[unlikely]] {
      out->truncate(start);
      return -1;
    }
    at = end + 1;
    if (size == 0) {
      // trailers, up to an empty line
      for (;;) {
        uint64_t e = at;
        while (e < in.size() && in[e] != '\n') ++e;
        if (e >= in.size()) {
          out->truncate(start);
          return 0;
        }
        const bool empty = e == at || (e == at + 1 && in[at] == '\r');
        at = e + 1;
        if (empty) {
          *consumed = at;
          return 1;
        }
      }
    }
    if (size > max_body - (out->size() - start)) [[unlikely]] {
      out->truncate(start);
      return -1;
    }
    if (in.size() - at < size + 2) {
      out->truncate(start);
      return 0;
    }
    if (!out->append(in.subview(at, size))) [[unlikely]] {
      out->truncate(start);
      return -1;
    }
    at += size;
    if (in[at] == '\r') ++at;
    if (at >= in.size() || in[at] != '\n') [[unlikely]] {
      out->truncate(start);
      return -1;
    }
    ++at;
  }
}

bool set_cookie_value(StringView header, StringView name, StringView* value) {
  StringView first = header, rest;
  if (!header.split_once(';', &first, &rest)) first = header;
  StringView n, v;
  if (!first.split_once('=', &n, &v) || !n.trimmed().equals(name)) return false;
  *value = v.trimmed();
  return true;
}

// ---------------------------------------------------------------- the XML authentication

bool AuthMessage::success() const {
  return type.view().equals("complete") || auth_id.view().equals("success");
}

bool parse_auth_message(StringView document, AuthMessage* out, StringView platform) {
  allocators::IAllocator& a = out->type.allocator();
  xml::Reader r(document);
  while (r.next() != xml::Event::Start) {
    if (r.event() == xml::Event::Eof) return false;
  }
  if (r.is("auth")) {   // (the legacy sign-in: a bare <auth> form)
    out->legacy = true;
    if (!parse_auth(r, out, platform, a)) [[unlikely]] return false;
    return true;
  }
  if (!r.is("config-auth")) return false;
  if (!attribute_text(r, "type", &out->type)) [[unlikely]] return false;
  const uint32_t depth = r.depth();
  String text(a);
  while (r.next_child(depth)) {
    if (r.is("auth")) {
      if (!parse_auth(r, out, platform, a)) [[unlikely]] return false;
    } else if (is_csd_element(r)) {
      if (!parse_csd(r, out, platform, a)) [[unlikely]] return false;
    } else if (r.is("error")) {
      text.clear();
      String trimmed(a);
      if (!r.read_text(&text) || !trimmed.assign(text.view().trimmed()) || !append_line(&out->error, trimmed)) [[unlikely]] return false;
    } else if (r.is("host-scan")) {
      if (!parse_host_scan(r, out, a)) [[unlikely]] return false;
    } else if (r.is("config")) {
      if (!parse_config(r, out, a)) [[unlikely]] return false;
    } else if (r.is("session-token") || r.is("session-id")) {
      String* target = r.is("session-token") ? &out->session_token : &out->session_id;
      text.clear();
      if (!r.read_text(&text) || !target->assign(text.view().trimmed())) [[unlikely]] return false;
    } else if (r.is("client-cert-request")) {
      out->client_cert_request = true;
      r.skip_element();
    } else if (r.is("multiple-client-cert-request")) {
      out->multiple_cert = true;
      r.skip_element();
    } else {
      r.skip_element();
    }
  }
  return out->opaque.assign(raw_opaque(document));
}

bool build_init_request(const ClientIdentity& client, StringView group_access, StringView group_select, bool cert_fail, String* out) {
  out->clear();
  XmlOut x{out};
  open_config_auth(x, "init");
  identity(x, client);
  if (!group_select.empty()) x.element("group-select", group_select);
  if (cert_fail) x.raw("<client-cert-fail/>\n");
  x.element("group-access", group_access);
  x.raw("</config-auth>\n");
  return x.ok;
}

bool build_auth_reply(const ClientIdentity& client, const AuthMessage& form, StringView group_select, String* out, StringView host_scan_token) {
  out->clear();
  XmlOut x{out};
  open_config_auth(x, "auth-reply");
  identity(x, client);
  x.raw("<session-token/>\n<session-id/>\n");
  if (!form.opaque.empty()) {
    x.raw(form.opaque.view());
    x.raw("\n");
  }
  x.raw("<auth>\n");
  StringView group = group_select;
  for (const UniquePointer<FormField>& field : form.fields) {
    const FormField& f = *field;
    if (!replied(f)) continue;
    if (f.type == FieldType::Select && f.name.view().equals("group_list")) {
      group = f.value.view();
      continue;
    }
    if (!valid_element_name(f.name.view())) [[unlikely]] return false;
    x.element(f.name.view(), f.value.view());
  }
  x.raw("</auth>\n");
  if (!group.empty()) x.element("group-select", group);
  if (!host_scan_token.empty()) x.element("host-scan-token", host_scan_token);
  x.raw("</config-auth>\n");
  return x.ok;
}

bool append_form_encoded(String* out, StringView text) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  for (char c : text) {
    const uint8_t b = static_cast<uint8_t>(c);
    const bool plain = uint32_t((b | 0x20) - 'a') < 26 || uint32_t(b - '0') < 10 || c == '-' || c == '.' || c == '_' || c == '~';
    bool ok;
    if (plain) {
      ok = out->push_back(c);
    } else if (c == ' ') {
      ok = out->push_back('+');
    } else {
      const char escaped[3] = {'%', kDigits[b >> 4], kDigits[b & 15]};
      ok = out->append(StringView(escaped, 3));
    }
    if (!ok) [[unlikely]] return false;
  }
  return true;
}

bool build_form_post(const AuthMessage& form, StringView group_select, String* out) {
  out->clear();
  bool ok = true, first = true, group_sent = false;
  for (const UniquePointer<FormField>& field : form.fields) {
    const FormField& f = *field;
    if (!replied(f) || f.name.empty()) continue;
    const bool group = f.type == FieldType::Select && f.name.view().equals("group_list");
    group_sent |= group;
    const StringView value = group && !group_select.empty() ? group_select : f.value.view();
    ok = ok && (first || out->push_back('&')) && append_form_encoded(out, f.name.view()) && out->push_back('=') && append_form_encoded(out, value);
    first = false;
  }
  if (!group_sent && !group_select.empty())
    ok = ok && (first || out->push_back('&')) && out->append("group_list=") && append_form_encoded(out, group_select);
  return ok;
}

bool build_logout(StringView session_token, String* out) {
  out->clear();
  XmlOut x{out};
  open_config_auth(x, "logout");
  x.element("session-token", session_token);
  x.raw("</config-auth>\n");
  return x.ok;
}

// ---------------------------------------------------------------- the CONNECT answer

const char* compression_name(Compression compression) {
  switch (compression) {
    case Compression::Deflate: return "deflate";
    case Compression::Lzs: return "lzs";
    case Compression::Lz4: return "oc-lz4";
    case Compression::None: break;
  }
  return "identity";
}

bool append_accept_encoding(String* out, uint8_t offer) {
  bool ok = true, first = true;
  auto one = [&](uint8_t bit, const char* name) {
    if (!(offer & bit)) return;
    ok = ok && (first || out->push_back(',')) && out->append(name);
    first = false;
  };
  one(kOfferLz4, "oc-lz4");
  one(kOfferLzs, "lzs");
  one(kOfferDeflate, "deflate");
  return ok;
}

void apply_connect_header(StringView name, StringView value, CstpParameters* p, void (*log)(void*, StringView), void* context) {
  value = value.trimmed();
  // X-DTLS12-* says for DTLS 1.2 what X-DTLS-* says (openconnect reads both the same); only the cipher suite tells the versions apart.
  char dtls_name[64];
  if (name.size() > 9 && name.size() < sizeof dtls_name && name.first(9).equals_ignore_case("X-DTLS12-") &&
      !name.substr(9).equals_ignore_case("CipherSuite")) {
    const StringView prefix = "X-DTLS-";
    uint64_t n = 0;
    for (char c : prefix) dtls_name[n++] = c;
    for (char c : name.substr(9)) dtls_name[n++] = c;
    name = StringView(dtls_name, n);
  }
  TunnelAddresses& t = p->addresses;
  auto say = [&](StringView prefix, StringView what) {
    if (!log) return;
    char line[320];
    uint64_t n = 0;
    for (char c : prefix)
      if (n < sizeof line) line[n++] = c;
    for (char c : what)
      if (n < sizeof line) line[n++] = (static_cast<uint8_t>(c) < 0x20) ? ' ' : c;
    log(context, StringView(line, n));
  };
  auto bad = [&] {
    p->bad_header = true;
    say("ignoring a header whose value does not parse: ", name);
  };
  auto seconds = [&](uint32_t* field) {
    if (value.equals_ignore_case("none")) {
      *field = 0;
    } else if (!parse_seconds(value, field)) [[unlikely]] {
      bad();
    }
  };
  if (name.equals_ignore_case("X-CSTP-Address")) {
    Ipv4Address a;
    if (parse_ipv4(value, &a)) {
      t.ipv4 = a;
      p->has_ipv4 = true;
    } else {
      // (ocserv sends the IPv6 address here too when the tunnel has only IPv6)
      Ipv6Address v6;
      uint8_t length = 128;
      if (parse_ipv6_address(value, &v6, &length)) {
        if (!p->has_ipv6) {
          t.ipv6 = v6;
          t.ipv6_prefix = length;
          p->has_ipv6 = true;
        }
      } else [[unlikely]] {
        bad();
      }
    }
  } else if (name.equals_ignore_case("X-CSTP-Netmask")) {
    Ipv4Address m;
    uint8_t length = 32;
    if (!parse_ipv4(value, &m) || !netmask_length(m, &length)) [[unlikely]] bad();
    else t.ipv4_prefix = length;
  } else if (name.equals_ignore_case("X-CSTP-Address-IP6")) {
    Ipv6Address v6;
    uint8_t length = 128;
    if (!parse_ipv6_address(value, &v6, &length)) [[unlikely]] {
      bad();
    } else {
      t.ipv6 = v6;
      t.ipv6_prefix = length;
      p->has_ipv6 = true;
    }
  } else if (name.equals_ignore_case("X-CSTP-DNS") || name.equals_ignore_case("X-CSTP-DNS-IP6")) {
    IpAddress d;
    if (!parse_any_address(value, &d)) [[unlikely]] bad();
    else if (!t.add_dns(d)) say("more DNS servers than are kept; ignoring ", value);
  } else if (name.equals_ignore_case("X-CSTP-Default-Domain")) {
    StringView first = value, rest;
    if (!first.split_once(' ', &first, &rest)) (void)first.split_once(',', &first, &rest);
    if (!t.set_domain(first.trimmed())) [[unlikely]] bad();
    else if (first.size() != value.size()) say("search domains (the first is used): ", value);
  } else if (name.equals_ignore_case("X-CSTP-Split-Include") || name.equals_ignore_case("X-CSTP-Split-Exclude")) {
    const bool include = name.equals_ignore_case("X-CSTP-Split-Include");
    IpPrefix prefix;
    if (!parse_ipv4_route(value, &prefix)) [[unlikely]] {
      // (some servers put IPv6 ranges in the IPv4 headers)
      if (!parse_ipv6_route(value, &prefix)) {
        bad();
        return;
      }
    }
    if (include) {
      prefix.address.v6 ? ++p->ipv6_includes : ++p->ipv4_includes;
      if (!t.add_route(prefix)) say("more routes than are kept; ignoring ", value);
    } else if (prefix.address.is_unspecified() && prefix.length == (prefix.address.v6 ? 128 : 32)) {
      // (the ASA's way of saying "local LAN access" is allowed: exclude the computer's own network)
      p->local_lan = true;
    } else if (!t.add_excluded(prefix)) {
      say("more excluded ranges than are kept; ignoring ", value);
    }
  } else if (name.equals_ignore_case("X-CSTP-Split-Include-IP6") || name.equals_ignore_case("X-CSTP-Split-Exclude-IP6")) {
    const bool include = name.equals_ignore_case("X-CSTP-Split-Include-IP6");
    IpPrefix prefix;
    if (!parse_ipv6_route(value, &prefix)) [[unlikely]] {
      bad();
      return;
    }
    if (!include && prefix.address.is_unspecified() && prefix.length == 128) {
      p->local_lan = true;
    } else if (include) {
      ++p->ipv6_includes;
      if (!t.add_route(prefix)) say("more routes than are kept; ignoring ", value);
    } else if (!t.add_excluded(prefix)) {
      say("more excluded ranges than are kept; ignoring ", value);
    }
  } else if (name.equals_ignore_case("X-CSTP-Split-DNS")) {
    ++p->split_dns_count;
    say("split DNS domain: ", value);
    if (t.domain[0] == 0 && !t.set_domain(value)) [[unlikely]] bad();
  } else if (name.equals_ignore_case("X-CSTP-MTU")) {
    seconds(&p->mtu);
  } else if (name.equals_ignore_case("X-CSTP-Base-MTU")) {
    seconds(&p->base_mtu);
  } else if (name.equals_ignore_case("X-CSTP-Keepalive")) {
    seconds(&p->keepalive);
  } else if (name.equals_ignore_case("X-CSTP-DPD")) {
    seconds(&p->dpd);
  } else if (name.equals_ignore_case("X-CSTP-Rekey-Time")) {
    seconds(&p->rekey_time);
  } else if (name.equals_ignore_case("X-CSTP-Rekey-Method")) {
    p->rekey_method = parse_rekey(value);
  } else if (name.equals_ignore_case("X-CSTP-Idle-Timeout")) {
    seconds(&p->idle_timeout);
  } else if (name.equals_ignore_case("X-CSTP-Session-Timeout")) {
    seconds(&p->session_timeout);
  } else if (name.equals_ignore_case("X-CSTP-Session-Timeout-Remaining")) {
    p->has_session_remaining = !value.equals_ignore_case("none");
    seconds(&p->session_timeout_remaining);
  } else if (name.equals_ignore_case("X-CSTP-Disconnected-Timeout")) {
    seconds(&p->disconnected_timeout);
  } else if (name.equals_ignore_case("X-CSTP-Lease-Duration")) {
    seconds(&p->lease);
  } else if (name.equals_ignore_case("X-CSTP-Content-Encoding")) {
    if (value.equals_ignore_case("deflate")) p->compression = Compression::Deflate;
    else if (value.equals_ignore_case("lzs")) p->compression = Compression::Lzs;
    else if (value.equals_ignore_case("oc-lz4")) p->compression = Compression::Lz4;
    else if (!value.equals_ignore_case("identity") && !value.empty()) p->unknown_encoding = true;
  } else if (name.equals_ignore_case("X-CSTP-Tunnel-All-DNS")) {
    p->tunnel_all_dns = value.equals_ignore_case("true");
  } else if (name.equals_ignore_case("X-CSTP-Client-Bypass-Protocol")) {
    p->client_bypass = value.equals_ignore_case("true");
  } else if (name.equals_ignore_case("X-CSTP-NBNS")) {
    say("WINS server (not used): ", value);
  } else if (name.equals_ignore_case("X-CSTP-MSIE-Proxy-PAC-URL")) {
    say("the server names a proxy configuration (not used): ", value);
  } else if (name.equals_ignore_case("X-CSTP-Post-Auth-XML")) {
    p->post_auth_xml = true;   // (it holds the session cookie: not logged)
  } else if (name.equals_ignore_case("X-CSTP-Disable-Always-On-VPN")) {
    if (value.equals_ignore_case("false")) say("the server's policy is Always-On VPN: ", "the profile's reconnect and kill switch settings apply");
  } else if (name.equals_ignore_case("X-CSTP-Banner")) {
    say("banner: ", value);
  } else if (name.equals_ignore_case("X-DTLS-Session-ID")) {
    if (hex_decode(value, ByteView(p->session_id)) == 32) p->has_session_id = true;
    else [[unlikely]] bad();
  } else if (name.equals_ignore_case("X-DTLS-App-ID")) {
    const int64_t n = hex_decode(value, ByteView(p->app_id));
    if (n > 0) p->app_id_length = static_cast<uint32_t>(n);
    else [[unlikely]] bad();
  } else if (name.equals_ignore_case("X-DTLS-Port")) {
    uint32_t port = 0;
    if (!parse_seconds(value, &port) || port == 0 || port > 65535) [[unlikely]] bad();
    else p->dtls_port = static_cast<uint16_t>(port);
  } else if (name.equals_ignore_case("X-DTLS-Keepalive")) {
    seconds(&p->dtls_keepalive);
  } else if (name.equals_ignore_case("X-DTLS-DPD")) {
    seconds(&p->dtls_dpd);
  } else if (name.equals_ignore_case("X-DTLS-MTU")) {
    seconds(&p->dtls_mtu);
  } else if (name.equals_ignore_case("X-DTLS-Rekey-Time")) {
    seconds(&p->dtls_rekey_time);
  } else if (name.equals_ignore_case("X-DTLS-Rekey-Method")) {
    p->dtls_rekey_method = parse_rekey(value);
  } else if (name.equals_ignore_case("X-DTLS-CipherSuite") || name.equals_ignore_case("X-DTLS12-CipherSuite")) {
    if (!value.copy_to(ArrayView<char>(p->dtls_cipher, sizeof p->dtls_cipher))) [[unlikely]] {
      bad();
      p->dtls_cipher[0] = 0;
    } else {
      p->dtls12 = name.equals_ignore_case("X-DTLS12-CipherSuite");
    }
  } else if (name.equals_ignore_case("X-DTLS-Content-Encoding")) {
    // (deflate is never used on DTLS: its stream would not survive a lost datagram)
    if (value.equals_ignore_case("lzs")) p->dtls_compression = Compression::Lzs;
    else if (value.equals_ignore_case("oc-lz4")) p->dtls_compression = Compression::Lz4;
    else if (!value.equals_ignore_case("identity") && !value.empty()) p->unknown_dtls_encoding = true;
  }
}

void finish_connect_parameters(CstpParameters* p) {
  TunnelAddresses& t = p->addresses;
  if (p->ipv4_includes == 0 && p->ipv6_includes == 0) {
    t.default_route = true;
  } else {
    // AnyConnect: a family the server gave an address for but no split-include ranges goes wholly through the tunnel.
    if (p->has_ipv4 && p->ipv4_includes == 0) {
      IpPrefix all;
      all.address = IpAddress(kAnyAddress);
      (void)t.add_route(all);
    }
    if (p->has_ipv6 && p->ipv6_includes == 0) {
      IpPrefix all;
      all.address = IpAddress(kIpv6Any);
      (void)t.add_route(all);
    }
  }
  // X-CSTP-Client-Bypass-Protocol: the family the server gave no address for goes around the tunnel instead of nowhere.
  if (p->client_bypass && (p->has_ipv4 != p->has_ipv6)) {
    IpPrefix all;
    all.address = p->has_ipv4 ? IpAddress(kIpv6Any) : IpAddress(kAnyAddress);
    (void)t.add_excluded(all);
  }
  p->dtls = p->dtls_port != 0 && p->dtls_cipher[0] != 0 && (p->has_session_id || p->app_id_length != 0) && !p->unknown_dtls_encoding;
}

// ---------------------------------------------------------------- CSTP framing

void write_cstp_header(uint8_t type, uint16_t payload_length, uint8_t out[kCstpHeader]) {
  out[0] = 'S';
  out[1] = 'T';
  out[2] = 'F';
  out[3] = 1;
  out[4] = static_cast<uint8_t>(payload_length >> 8);
  out[5] = static_cast<uint8_t>(payload_length);
  out[6] = type;
  out[7] = 0;
}

int read_cstp_packet(ConstByteView stream, uint8_t* type, ConstByteView* payload, uint64_t* total) {
  if (stream.size() < kCstpHeader) return 0;
  if (stream[0] != 'S' || stream[1] != 'T' || stream[2] != 'F' || stream[3] != 1) [[unlikely]] return -1;
  const uint64_t length = uint64_t{stream[4]} << 8 | stream[5];
  if (stream.size() - kCstpHeader < length) return 0;
  *type = stream[6];
  *payload = stream.subview(kCstpHeader, length);
  *total = kCstpHeader + length;
  return 1;
}

void CstpDeflate::reset() {
  deflater_.reset();
  window_.clear();
  scratch_.clear();
  send_adler_ = receive_adler_ = 1;
}

bool CstpDeflate::compress(ConstByteView packet, ByteBuffer* out) {
  if (!deflater_.compress(packet, out, 6)) [[unlikely]] return false;
  const uint8_t room[4] = {};   // (the checksum, written by commit())
  return out->append(ConstByteView(room));
}

void CstpDeflate::commit(ConstByteView packet, ByteBuffer* out) {
  deflater_.commit();
  send_adler_ = media::adler32(packet, send_adler_);
  ByteView tail = out->writable_view();
  if (tail.size() < 4) [[unlikely]] return;
  tail = tail.subview(tail.size() - 4);
  tail[0] = static_cast<uint8_t>(send_adler_ >> 24);
  tail[1] = static_cast<uint8_t>(send_adler_ >> 16);
  tail[2] = static_cast<uint8_t>(send_adler_ >> 8);
  tail[3] = static_cast<uint8_t>(send_adler_);
}

bool CstpDeflate::decompress(ConstByteView payload, ByteBuffer* out, uint32_t max_packet) {
  out->clear();
  if (payload.size() < 4) [[unlikely]] return false;
  const ConstByteView data = payload.first(payload.size() - 4);
  ByteReader tail(payload.subview(payload.size() - 4));
  const uint32_t sum = tail.be32();
  const uint64_t history = window_.size();
  if (!out->append(window_.view())) [[unlikely]] return false;
  if (!media::inflate_message(data, out, max_packet, history)) [[unlikely]] return false;
  const ConstByteView packet = out->view().subview(history);
  receive_adler_ = media::adler32(packet, receive_adler_);
  if (receive_adler_ != sum) [[unlikely]] return false;
  // The window: the last kWindow bytes of everything decompressed.
  const uint64_t keep = out->size() < kWindow ? out->size() : kWindow;
  window_.clear();
  scratch_.clear();
  if (!window_.append(out->view().subview(out->size() - keep)) || !scratch_.append(packet)) [[unlikely]] return false;
  out->clear();
  return out->append(scratch_.view());
}

bool PacketCompressor::compress(Compression kind, ConstByteView packet, ByteBuffer* out) {
  if (packet.size() < kMinPacket) return false;
  bool ok = false;
  if (kind == Compression::Lzs) {
    if (!lzs_) lzs_ = UniquePointer<media::LzsCompressor>::make(allocator_);
    ok = lzs_ && packet.size() <= media::LzsCompressor::kMaxInput && lzs_->compress(packet, out);
  } else if (kind == Compression::Lz4) {
    if (!lz4_) lz4_ = UniquePointer<media::Lz4Compressor>::make(allocator_);
    ok = lz4_ && packet.size() <= media::Lz4Compressor::kMaxInput && lz4_->compress(packet, out);
  }
  return ok && out->size() < packet.size();
}

bool PacketCompressor::decompress(Compression kind, ConstByteView payload, ByteBuffer* out, uint32_t max_packet) {
  out->clear();
  if (payload.empty()) [[unlikely]] return false;
  if (kind == Compression::Lzs) return media::lzs_decompress(payload, out, max_packet) && out->size() > 0;
  if (kind == Compression::Lz4) return media::lz4_block_decompress(payload, out, max_packet) && out->size() > 0;
  return false;
}

// ---------------------------------------------------------------- server certificate pins

bool certificate_spki(ConstByteView der, ConstByteView* spki) {
  // A DER element's tag and the view of its contents (definite lengths only).
  auto element = [](ByteReader& r, uint8_t* tag, ConstByteView* content, ConstByteView* whole) {
    const uint64_t start = r.position();
    *tag = r.u8();
    uint64_t length = r.u8();
    if (length & 0x80) {
      const uint32_t bytes = length & 0x7F;
      if (bytes == 0 || bytes > 4) return false;
      length = 0;
      for (uint32_t i = 0; i < bytes; ++i) length = length << 8 | r.u8();
    }
    *content = r.take(length);
    if (!r.ok()) return false;
    if (whole) *whole = r.whole().subview(start, r.position() - start);
    return true;
  };
  ByteReader top(der);
  uint8_t tag = 0;
  ConstByteView cert, tbs;
  if (!element(top, &tag, &cert, nullptr) || tag != 0x30) return false;
  ByteReader c(cert);
  if (!element(c, &tag, &tbs, nullptr) || tag != 0x30) return false;
  ByteReader t(tbs);
  ConstByteView item, whole;
  // [0] version (optional), serial, signature, issuer, validity, subject, subjectPublicKeyInfo
  uint32_t index = 0;
  while (t.remaining()) {
    if (!element(t, &tag, &item, &whole)) return false;
    if (index == 0 && tag == 0xA0) continue;
    if (index == 5) {
      if (tag != 0x30) return false;
      *spki = whole;
      return true;
    }
    ++index;
  }
  return false;
}

bool server_cert_matches(StringView pins, ConstByteView certificate_der, bool* valid) {
  *valid = true;
  uint64_t cursor = 0;
  StringView line;
  bool matched = false;
  while (VpnSettings::next_line(pins, &cursor, &line)) {
    uint8_t want[32], have[32];
    uint32_t size = 0;
    if (line.starts_with("pin-sha256:")) {
      const StringView b64 = line.substr(11);
      if (crypto::base64_decode(b64.data(), b64.size(), want, sizeof want) != 32) [[unlikely]] {
        *valid = false;
        continue;
      }
      ConstByteView spki;
      if (!certificate_spki(certificate_der, &spki)) continue;
      crypto::hash(crypto::HashKind::Sha256, spki, have);
      size = 32;
    } else {
      StringView hex = line;
      crypto::HashKind kind = crypto::HashKind::Sha256;
      bool explicit_kind = false;
      if (hex.starts_with("sha256:")) {
        hex = hex.substr(7);
        explicit_kind = true;
      } else if (hex.starts_with("sha1:")) {
        hex = hex.substr(5);
        kind = crypto::HashKind::Sha1;
        explicit_kind = true;
      }
      char digits[130];
      uint64_t n = 0;
      bool ok = true;
      for (char ch : hex) {
        if (ch == ':') continue;
        if (n >= sizeof digits) {
          ok = false;
          break;
        }
        digits[n++] = ch;
      }
      const int64_t got = ok ? hex_decode(StringView(digits, n), ByteView(want)) : -1;
      if (!explicit_kind && got == 20) kind = crypto::HashKind::Sha1;
      if (got != static_cast<int64_t>(crypto::hash_size(kind))) [[unlikely]] {
        *valid = false;
        continue;
      }
      crypto::hash(kind, certificate_der, have);
      size = crypto::hash_size(kind);
    }
    matched |= crypto::equal_constant_time(want, have, size);
  }
  return matched;
}

// ---------------------------------------------------------------- helpers

int64_t hex_decode(StringView text, ByteView out) {
  text = text.trimmed();
  if (text.size() % 2 != 0 || text.size() / 2 > out.size()) [[unlikely]] return -1;
  for (uint64_t i = 0; i < text.size(); i += 2) {
    const int hi = hex_value(text[i]), lo = hex_value(text[i + 1]);
    if ((hi | lo) < 0) [[unlikely]] return -1;
    out[i / 2] = static_cast<uint8_t>(hi << 4 | lo);
  }
  return static_cast<int64_t>(text.size() / 2);
}

bool append_hex(String* out, ConstByteView bytes) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  for (uint8_t b : bytes) {
    const char pair[2] = {kDigits[b >> 4], kDigits[b & 15]};
    if (!out->append(StringView(pair, 2))) [[unlikely]] return false;
  }
  return true;
}

bool append_base64(String* out, ConstByteView bytes) {
  static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (uint64_t i = 0; i < bytes.size(); i += 3) {
    const uint64_t left = bytes.size() - i;
    const uint32_t v = uint32_t{bytes[i]} << 16 | (left > 1 ? uint32_t{bytes[i + 1]} << 8 : 0) | (left > 2 ? uint32_t{bytes[i + 2]} : 0);
    const char quad[4] = {kAlphabet[v >> 18], kAlphabet[(v >> 12) & 63], left > 1 ? kAlphabet[(v >> 6) & 63] : '=', left > 2 ? kAlphabet[v & 63] : '='};
    if (!out->append(StringView(quad, 4))) [[unlikely]] return false;
  }
  return true;
}

}  // namespace network::vpn::anyconnect
