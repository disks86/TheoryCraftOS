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

// Cisco Secure Desktop's host scan, answered without Cisco's scanner as openconnect's csd-post.sh does, but with this computer's real
// state (EndpointInfo.hpp). The exchange, and the source each part follows (HostScan.cpp's header lists them element by element):
//
//   GET  /+CSCOE+/sdesktop/token.xml?ticket=T&stub=0   <hostscan><token>K</token></hostscan>              (csd-post.sh; openconnect
//                                                       passes the scanner -stub 0)
//   GET  /CACHE/sdesktop/data.xml                       <data><hostscan><field value="'File','10001','C:\x.exe'"/>... (csd-post.sh)
//   POST /+CSCOE+/sdesktop/scan.xml?reusebrowser=1      the report (Content-Type: text/xml, Cookie: sdesktop=K; csd-post.sh): one
//                                                       endpoint.* line per fact, answered <hostscan><status>TOKEN_SUCCESS</status>
//                                                       </hostscan> (openconnect-devel 2015, sing-openconnect PR 2)
//   GET  the wait address (host-scan-wait-uri)          with Cookie: sdesktop=<the sign-in's token> (openconnect run_csd_script):
//                                                       an HTML page with http-equiv="refresh" while the server weighs the report,
//                                                       looked at again a second later; a redirect, an XML document or an empty
//                                                       page ends the wait (openconnect cstp_obtain_cookie, sing-openconnect PR 2)
//   the sign-in again                                   the first request to the sign-in's address, with the sdesktop cookie; each
//                                                       auth-reply then carries <host-scan-token> (openconnect
//                                                       xmlpost_append_form_opts), and later <host-scan> elements are ignored.
//
// It claims no antivirus, firewall or antispyware product (endpoint.av / .fw / .as are left out: there are none), no open ports and no
// Cisco scanner version.
#pragma once
#include "Network/Vpn/EndpointInfo.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::vpn::anyconnect {

// One thing data.xml asks about.
struct HostScanCheck {
  explicit HostScanCheck(allocators::IAllocator& a) : id(a), value(a) {}
  enum class Kind : uint8_t { File, Registry, Process, Other };
  Kind kind = Kind::Other;
  String id;      // the policy's name for it ("10001"), the key of its endpoint.* lines
  String value;   // the path, registry path or program name
};

struct HostScanData {
  explicit HostScanData(allocators::IAllocator& a) : allocator(a), checks(a) {}
  allocators::IAllocator& allocator;
  static constexpr uint32_t kMaxChecks = 1024;
  List<UniquePointer<HostScanCheck>> checks;
  uint32_t malformed = 0;   // <field>s whose value is not a list of quoted items (not answered)
  uint32_t dropped = 0;     // fields past kMaxChecks (not answered)
};

// Reads data.xml. False if the document is not <data> (garbage, an HTML page) or memory ran out. A <data> without <hostscan> has no
// checks.
[[nodiscard]] bool parse_host_scan_data(StringView xml, HostScanData* out);
// token.xml: the token in <hostscan><token>. False if there is none.
[[nodiscard]] bool parse_host_scan_token(StringView xml, String* token);
// scan.xml's answer: 1 for <status>TOKEN_SUCCESS</status>, 0 for another status (in *status), -1 if the answer has no <hostscan><status>.
int parse_host_scan_status(StringView xml, String* status);
// What the wait address's answer (a 200) says, as openconnect's check_response_type reads it: a body that starts with "<?xml" ends the
// wait; one that does not but has http-equiv="refresh" (any case) is the page that refreshes itself; an empty one ends the wait too (an
// ASA's answer once the report is weighed, sing-openconnect PR 2); anything else is not an answer openconnect knows.
enum class HostScanWait : uint8_t { Refresh, Done, Unknown };
HostScanWait host_scan_wait_answer(StringView body);

struct HostScanReportOptions {
  bool mac_addresses = true;   // endpoint.device.MAC[...] for each physical adapter
  uint64_t now = 0;            // seconds since 1970, for a file's lastmodified (0: no clock; only its timestamp is given)
};
struct HostScanReportStats {
  uint32_t files = 0, registry = 0, processes = 0;
  uint32_t present = 0;        // of those, how many are there
  uint32_t unanswered = 0;     // checks left out: an unknown kind, a name or value that cannot be written, or one that could not be checked
};

// The report for `data` from `endpoint`. False if memory ran out.
[[nodiscard]] bool build_host_scan_report(IEndpointInfo& endpoint, const HostScanData& data, const HostScanReportOptions& options, String* out,
                                          HostScanReportStats* stats);

}  // namespace network::vpn::anyconnect
