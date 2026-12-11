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

// The CSD host scan's documents and report (see HostScan.hpp).
//
// Where each part of the format comes from:
//
//   [csd-post]  openconnect, trojans/csd-post.sh (gitlab.com/openconnect/openconnect), the reference reimplementation of the scan's
//               HTTP side. Only its format is followed: its values are fixed answers, these are this computer's.
//   [oc]        openconnect, auth.c (parse_host_scan_node, parse_auth_node, run_csd_script, cstp_obtain_cookie, check_response_type,
//               xmlpost_append_form_opts) and http.c (do_https_request).
//   [dap]       Cisco ASA Series VPN ASDM Configuration Guide, "Dynamic Access Policies", the table of endpoint attributes (the 7.2 and
//               7.17 editions), and Cisco Defense Orchestrator's "Add a registry endpoint attribute to a DAP record" (exists or not).
//   [list]      openconnect-devel, "help with upgraded Cisco AnyConnect VPN" (2015): a log of an ASA's host scan exchange (scan.xml's
//               TOKEN_SUCCESS; the wait page answering Location: / with Set-Cookie: sdesktop=...).
//   [sing]      SagerNet/sing-openconnect pull request 2 (2026): an ASAv's answers (TOKEN_SUCCESS, then an empty 200 from the wait
//               page), the client tested against openconnect 9.21.
//
//   data.xml: <data><hostscan><field value="'Type','ID','Value'"/>, one quoted triple per field             [csd-post]
//   token.xml?ticket=<ticket>&stub=0 answered <hostscan><token>                                             [csd-post], stub 0 [oc]
//   POST scan.xml?reusebrowser=1, Content-Type: text/xml, Cookie: sdesktop=<token.xml's token>              [csd-post]
//   each line endpoint.<name>="<value>"; and endpoint.<group>["<id>"]={}; before an entry's fields          [csd-post]
//   endpoint.os.version, .os.architecture, .policy.location ("Default"), .device.protection ("none"),
//     .device.hostname, in that order                                                                       [csd-post], [dap]
//   endpoint.device.MAC["XXXX.XXXX.XXXX"]="true";                                                          [csd-post], [dap] format
//   file: {} path name exists; when it exists also lastmodified (seconds since the change), timestamp (the
//     change, seconds since 1970) and crc32 ("0x" and the hex digits) when known; a missing file has
//     exists="false" and nothing after it                                                                   [csd-post], [dap]
//   process: {} name exists                                                                                 [csd-post], [dap]
//   registry: exists, type ("dword" or "string"), value                                                     [dap]
//   scan.xml's answer <hostscan><status>TOKEN_SUCCESS</status></hostscan>                                    [list], [sing]
//   the wait page: refresh page / XML / redirect / empty; Cookie: sdesktop=<the sign-in's token>            [oc], [list], [sing]
//
// With no public source, chosen here and said so:
//   - a registry entry's {} line, the order of its lines and the formatting of its value: csd-post.sh skips registry checks, and no
//     published trace shows Cisco's own lines for one. The {} line is written as for files and processes; a dword in decimal
//     (ASDM asks for the value to compare without saying its base), a REG_QWORD as a dword, an expandable string as a string; a
//     value of another type (binary, multi-string) or a key gets exists alone.
//   - crc32's digits: csd-post.sh writes "0x" and whatever its crc32 tool prints (Archive::Zip's prints eight lower-case digits); the
//     same eight digits are written here.
//   - statuses of scan.xml other than TOKEN_SUCCESS: none is published (a reply in [list]'s thread is said to report
//     TOKEN_SUCCESS whatever the report holds); any other is taken as a refusal of the report.
//   - an empty 200 from the wait page: openconnect's http.c calls an empty body an error, while [sing] reports an ASAv sending it once
//     the report is weighed and openconnect 9.21 going on to the sign-in; it is taken as the end of the wait, as [sing] does.
//   - endpoint.os.servicepack is left out: csd-post.sh writes uname -r there, and this kernel has no release number to give.
#include "Network/Vpn/OpenConnect/HostScan.hpp"
#include "Presentation/Xml.hpp"

namespace network::vpn::anyconnect {

namespace {

namespace xml = presentation::xml;

constexpr uint64_t kMaxItem = 4096;

// "'File','10001','C:\x'": the quoted items (a quote inside one is written twice). False if the text is not such a list.
[[nodiscard]] bool split_quoted(StringView text, String* items, uint32_t capacity, uint32_t* count, bool* ok) {
  *count = 0;
  *ok = false;
  uint64_t at = 0;
  const auto skip_blanks = [&] {
    while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\r' || text[at] == '\n')) ++at;
  };
  skip_blanks();
  while (at < text.size()) {
    if (text[at] != '\'') return true;
    ++at;
    String item(items[0].allocator());
    bool closed = false;
    while (at < text.size()) {
      const char c = text[at++];
      if (c != '\'') {
        if (!item.push_back(c)) [[unlikely]] return false;
        continue;
      }
      char next = 0;
      if (text.try_get(at, &next) && next == '\'') {   // ('' inside an item)
        ++at;
        if (!item.push_back('\'')) [[unlikely]] return false;
        continue;
      }
      closed = true;
      break;
    }
    if (!closed || item.size() > kMaxItem) return true;
    if (*count < capacity && !items[*count].assign(item.view())) [[unlikely]] return false;
    ++*count;
    skip_blanks();
    if (at == text.size()) break;
    if (text[at] != ',') return true;
    ++at;
    skip_blanks();
    if (at == text.size()) return true;   // (a trailing comma)
  }
  *ok = *count > 0;
  return true;
}

// A name or value that fits between the report's double quotes: no quote, no control character.
bool writable(StringView text) {
  bool good = true;
  for (char c : text) good &= c != '"' && static_cast<uint8_t>(c) >= 0x20 && c != 0x7F;
  return good;
}

bool contains_ignore_case(StringView haystack, StringView needle) {
  if (needle.size() > haystack.size()) return false;
  for (uint64_t i = 0; i + needle.size() <= haystack.size(); ++i)
    if (haystack.substr(i, needle.size()).equals_ignore_case(needle)) return true;
  return false;
}

struct Report {
  String* out;
  bool ok = true;
  void raw(StringView t) { ok = ok && out->append(t); }
  void number(uint64_t v) { ok = ok && out->append_uint(v); }
  // endpoint.<group>["<id>"].<field>="<value>";   (field "" : endpoint.<group>["<id>"]={};)
  void entry(StringView group, StringView id, StringView field, StringView value) {
    raw("endpoint.");
    raw(group);
    raw("[\"");
    raw(id);
    raw("\"]");
    if (field.empty()) {
      raw("={};\n");
      return;
    }
    raw(".");
    raw(field);
    raw("=\"");
    raw(value);
    raw("\";\n");
  }
  void line(StringView key, StringView value) {
    raw("endpoint.");
    raw(key);
    raw("=\"");
    raw(value);
    raw("\";\n");
  }
};

void append_hex(String* out, uint64_t value, uint32_t digits, bool* ok) {
  static constexpr char kDigits[] = "0123456789abcdef";
  for (uint32_t i = digits; i > 0; --i) *ok = *ok && out->push_back(kDigits[(value >> (4 * (i - 1))) & 15]);
}

}  // namespace

bool parse_host_scan_data(StringView document, HostScanData* out) {
  allocators::IAllocator& a = out->allocator;
  xml::Reader r(document);
  while (r.next() != xml::Event::Start) {
    if (r.event() == xml::Event::Eof) return false;
  }
  if (!r.is("data")) return false;
  const uint32_t depth = r.depth();
  while (r.next_child(depth)) {
    if (!r.is("hostscan")) {
      r.skip_element();
      continue;
    }
    const uint32_t scan_depth = r.depth();
    while (r.next_child(scan_depth)) {
      if (!r.is("field")) {
        r.skip_element();
        continue;
      }
      StringView raw;
      if (!r.attribute_local("value", &raw)) {
        ++out->malformed;
        r.skip_element();
        continue;
      }
      String value(a);
      if (!xml::append_decoded(&value, raw)) [[unlikely]] return false;
      r.skip_element();
      String items[3] = {String(a), String(a), String(a)};
      uint32_t count = 0;
      bool ok = false;
      if (!split_quoted(value.view(), items, 3, &count, &ok)) [[unlikely]] return false;
      if (!ok || count < 3 || items[1].empty()) {
        ++out->malformed;
        continue;
      }
      if (out->checks.count() >= HostScanData::kMaxChecks) {
        ++out->dropped;
        continue;
      }
      UniquePointer<HostScanCheck> check = UniquePointer<HostScanCheck>::make(a, a);
      if (!check) [[unlikely]] return false;
      const StringView kind = items[0].view();
      check->kind = kind.equals_ignore_case("File") ? HostScanCheck::Kind::File : kind.equals_ignore_case("Registry") ? HostScanCheck::Kind::Registry
                  : kind.equals_ignore_case("Process") ? HostScanCheck::Kind::Process : HostScanCheck::Kind::Other;
      if (!check->id.assign(items[1].view()) || !check->value.assign(items[2].view()) || !out->checks.push_back(util::move(check))) [[unlikely]]
        return false;
    }
  }
  return true;
}

bool parse_host_scan_token(StringView document, String* token) {
  token->clear();
  xml::Reader r(document);
  while (r.next() != xml::Event::Start) {
    if (r.event() == xml::Event::Eof) return false;
  }
  if (!r.is("hostscan")) return false;
  const uint32_t depth = r.depth();
  String text(token->allocator());
  while (r.next_child(depth)) {
    if (!r.is("token")) {
      r.skip_element();
      continue;
    }
    text.clear();
    if (!r.read_text(&text) || !token->assign(text.view().trimmed())) [[unlikely]] return false;
    bool printable = !token->empty();
    for (char c : token->view()) printable &= static_cast<uint8_t>(c) > 0x20 && c != 0x7F && c != ';' && c != ',';
    if (!printable) token->clear();
    return printable;
  }
  return false;
}

int parse_host_scan_status(StringView document, String* status) {
  status->clear();
  xml::Reader r(document);
  while (r.next() != xml::Event::Start) {
    if (r.event() == xml::Event::Eof) return -1;
  }
  if (!r.is("hostscan")) return -1;
  const uint32_t depth = r.depth();
  String text(status->allocator());
  while (r.next_child(depth)) {
    if (!r.is("status")) {
      r.skip_element();
      continue;
    }
    if (!r.read_text(&text) || !status->assign(text.view().trimmed())) [[unlikely]] return -1;
    return status->view().equals("TOKEN_SUCCESS") ? 1 : 0;
  }
  return -1;
}

HostScanWait host_scan_wait_answer(StringView body) {
  if (body.starts_with("<?xml")) return HostScanWait::Done;   // (openconnect compares the first five bytes, without skipping blanks)
  if (contains_ignore_case(body, "http-equiv=\"refresh\"")) return HostScanWait::Refresh;
  return body.trimmed().empty() ? HostScanWait::Done : HostScanWait::Unknown;
}

bool build_host_scan_report(IEndpointInfo& endpoint, const HostScanData& data, const HostScanReportOptions& options, String* out,
                            HostScanReportStats* stats) {
  allocators::IAllocator& a = out->allocator();
  *stats = HostScanReportStats();
  stats->unanswered = data.malformed + data.dropped;
  out->clear();
  Report x{out};
  // The system, as it is: its name (it has no release number to give as a service pack) and its processor
  x.line("os.version", endpoint.system_name());
  x.line("os.architecture", endpoint.architecture());
  x.line("policy.location", "Default");     // (no prelogin policy was evaluated here: the default location, as csd-post.sh says)
  x.line("device.protection", "none");      // (no Cisco Secure Desktop vault or cache cleaner runs here)
  if (writable(endpoint.host_name())) x.line("device.hostname", endpoint.host_name());
  if (options.mac_addresses) {
    hardware::MacAddress macs[16];
    const uint32_t n = endpoint.mac_addresses(ArrayView<hardware::MacAddress>(macs, 16));
    for (uint32_t i = 0; i < n; ++i) {
      String text(a);
      bool ok = true;
      for (uint32_t k = 0; k < 6; ++k) {
        if (k == 2 || k == 4) ok = ok && text.push_back('.');
        append_hex(&text, macs[i].bytes[k], 2, &ok);
      }
      // (Cisco writes them as three groups of four upper-case hex digits)
      for (uint64_t k = 0; k < text.size(); ++k) {
        const char c = text.view()[k];
        if (uint32_t(c - 'a') < 6) text.set(k, static_cast<char>(c - 32));
      }
      if (!ok) [[unlikely]] return false;
      x.raw("endpoint.device.MAC[\"");
      x.raw(text.view());
      x.raw("\"]=\"true\";\n");
    }
  }
  EndpointRegistry registry(a);
  for (const UniquePointer<HostScanCheck>& holder : data.checks) {
    const HostScanCheck& check = *holder;
    const StringView id = check.id.view(), value = check.value.view();
    if (!writable(id) || !writable(value) || check.kind == HostScanCheck::Kind::Other) {
      ++stats->unanswered;
      continue;
    }
    switch (check.kind) {
      case HostScanCheck::Kind::File: {
        EndpointFile f;
        if (!endpoint.file(value, &f)) {
          ++stats->unanswered;
          break;
        }
        ++stats->files;
        stats->present += f.exists;
        StringView name = value;
        const uint64_t slash = value.rfind('\\'), slash2 = value.rfind('/');
        const uint64_t cut = slash == StringView::npos ? slash2 : slash2 == StringView::npos ? slash : (slash > slash2 ? slash : slash2);
        if (cut != StringView::npos) name = value.substr(cut + 1);
        x.entry("file", id, "", "");
        x.entry("file", id, "path", value);
        x.entry("file", id, "name", name);
        x.entry("file", id, "exists", f.exists ? "true" : "false");
        if (!f.exists) break;
        String number(a);
        if (f.modified) {
          if (options.now >= f.modified) {
            x.ok = x.ok && number.append_uint(options.now - f.modified);
            x.entry("file", id, "lastmodified", number.view());
          }
          number.clear();
          x.ok = x.ok && number.append_uint(f.modified);
          x.entry("file", id, "timestamp", number.view());
        }
        if (f.has_crc32) {
          number.clear();
          x.ok = x.ok && number.append("0x");
          append_hex(&number, f.crc32, 8, &x.ok);
          x.entry("file", id, "crc32", number.view());
        }
        break;
      }
      case HostScanCheck::Kind::Registry: {
        if (!endpoint.registry(value, &registry)) {
          ++stats->unanswered;
          break;
        }
        ++stats->registry;
        const bool exists = registry.kind != EndpointRegistry::Kind::Missing;
        stats->present += exists;
        x.entry("registry", id, "", "");
        x.entry("registry", id, "exists", exists ? "true" : "false");
        if (registry.kind == EndpointRegistry::Kind::Number) {
          String number(a);
          x.ok = x.ok && number.append_uint(registry.number);
          x.entry("registry", id, "type", "dword");
          x.entry("registry", id, "value", number.view());
        } else if (registry.kind == EndpointRegistry::Kind::Text && writable(registry.text.view())) {
          x.entry("registry", id, "type", "string");
          x.entry("registry", id, "value", registry.text.view());
        }
        break;
      }
      case HostScanCheck::Kind::Process: {
        bool running = false;
        if (!endpoint.process(value, &running)) {
          ++stats->unanswered;
          break;
        }
        ++stats->processes;
        stats->present += running;
        x.entry("process", id, "", "");
        x.entry("process", id, "name", value);
        x.entry("process", id, "exists", running ? "true" : "false");
        break;
      }
      case HostScanCheck::Kind::Other:
        break;
    }
    if (!x.ok) [[unlikely]] return false;
  }
  return x.ok;
}

}  // namespace network::vpn::anyconnect
